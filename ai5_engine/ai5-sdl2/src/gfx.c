/* Copyright (C) 2023 Nunuhara Cabbage <nunuhara@haniwa.technology>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://gnu.org/licenses/>.
 */

#include <stdlib.h>
#include <stdatomic.h>
#include <limits.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <time.h>
#include <SDL.h>

#include "nulib.h"
#include "nulib/file.h"
#include "ai5/cg.h"

#include "ai5.h"
#include "ai5_platform.h"
#include "ai5_android.h"
#include "ai5_bridge.h"
#if defined(ELFHUB_IOS) || defined(ELFHUB_SWITCH)
#include "elfhub_platform.h"
#endif
#include "cursor.h"
#include "game.h"
#include "gfx_private.h"
#include "input.h"
#include "vm.h"

extern atomic_bool g_app_backgrounded;
#ifdef ELFHUB_IOS
static atomic_bool g_gfx_app_paused = false;
static bool g_ios_hooks_registered = false;
#endif
#ifdef ELFHUB_SWITCH
static bool g_switch_runtime_inited = false;
#endif
static atomic_bool g_gfx_needs_texture_rebuild = false;
static atomic_uint g_gfx_context_epoch = 0;
static atomic_bool g_gfx_reset_draw_color = false;
static SDL_mutex *g_gfx_render_mutex = NULL;
static bool g_gfx_event_watch_registered = false;
static SDL_threadID g_gfx_thread_id = 0;

static pthread_mutex_t g_shot_mutex = PTHREAD_MUTEX_INITIALIZER;
static atomic_bool g_shot_pending = false;
static char g_shot_path[1024] = "";

#define GFX_MAX_DEFERRED_TEXTURES 16
static SDL_Texture *g_gfx_deferred_textures[GFX_MAX_DEFERRED_TEXTURES];
static unsigned g_gfx_deferred_texture_count = 0;

bool gfx_is_backgrounded(void)
{
#ifdef ELFHUB_IOS
	return atomic_load(&g_app_backgrounded) || atomic_load(&g_gfx_app_paused);
#else
	return atomic_load(&g_app_backgrounded);
#endif
}

#ifdef ELFHUB_IOS
static void ai5_ios_background_hook(int background)
{
	bool bg = (background != 0);
	atomic_store(&g_gfx_app_paused, bg);
	atomic_store(&g_app_backgrounded, bg);
	ai5_audio_set_paused(bg ? 1 : 0);
	if (bg) {
		if (g_gfx_render_mutex) {
			SDL_LockMutex(g_gfx_render_mutex);
			SDL_UnlockMutex(g_gfx_render_mutex);
		}
	} else {
		atomic_fetch_add(&g_gfx_context_epoch, 1);
		atomic_store(&g_gfx_needs_texture_rebuild, true);
		gfx_screen_dirty();
	}
}
#endif

unsigned gfx_context_epoch(void)
{
	return atomic_load(&g_gfx_context_epoch);
}

static void gfx_flush_deferred_textures_locked(void);

bool gfx_render_begin(void)
{
	if (gfx_is_backgrounded() || !gfx.renderer)
		return false;
	if (g_gfx_render_mutex)
		SDL_LockMutex(g_gfx_render_mutex);
	if (gfx_is_backgrounded() || !gfx.renderer) {
		if (g_gfx_render_mutex)
			SDL_UnlockMutex(g_gfx_render_mutex);
		return false;
	}
	gfx_flush_deferred_textures_locked();
	if (atomic_exchange(&g_gfx_reset_draw_color, false))
		SDL_SetRenderDrawColor(gfx.renderer, 0, 0, 0, SDL_ALPHA_OPAQUE);
	return true;
}

void gfx_render_end(void)
{
	if (g_gfx_render_mutex)
		SDL_UnlockMutex(g_gfx_render_mutex);
}

static int SDLCALL gfx_event_watch(void *userdata, SDL_Event *event);

void gfx_unregister_event_watch(void)
{
	if (g_gfx_event_watch_registered) {
		SDL_DelEventWatch(gfx_event_watch, NULL);
		g_gfx_event_watch_registered = false;
	}
}

void gfx_unregister_ios_hooks(void)
{
#ifdef ELFHUB_IOS
	if (g_ios_hooks_registered) {
		elfhub_ios_set_background_hook(NULL);
		elfhub_ios_set_audio_retry_hook(NULL);
		g_ios_hooks_registered = false;
	}
#endif
}

void gfx_reset_logical_size(void)
{
	if (gfx_is_backgrounded() || !gfx.renderer || !gfx_view.w || !gfx_view.h)
		return;
	if (g_gfx_render_mutex)
		SDL_LockMutex(g_gfx_render_mutex);
	if (!gfx_is_backgrounded() && gfx.renderer && gfx_view.w && gfx_view.h) {
		if (SDL_RenderSetLogicalSize(gfx.renderer, gfx_view.w, gfx_view.h) < 0)
			WARNING("SDL_RenderSetLogicalSize: %s", SDL_GetError());
	}
	if (g_gfx_render_mutex)
		SDL_UnlockMutex(g_gfx_render_mutex);
}

static void gfx_flush_deferred_textures_locked(void)
{
	if (gfx_is_backgrounded() || !gfx.renderer)
		return;
	for (unsigned i = 0; i < g_gfx_deferred_texture_count; i++) {
		if (g_gfx_deferred_textures[i]) {
			SDL_DestroyTexture(g_gfx_deferred_textures[i]);
			g_gfx_deferred_textures[i] = NULL;
		}
	}
	g_gfx_deferred_texture_count = 0;
}

static void gfx_destroy_texture_safe_locked(SDL_Texture *tex)
{
	if (!tex)
		return;
	if (!gfx_is_backgrounded() && gfx.renderer) {
		SDL_DestroyTexture(tex);
		return;
	}
	if (g_gfx_deferred_texture_count < GFX_MAX_DEFERRED_TEXTURES) {
		g_gfx_deferred_textures[g_gfx_deferred_texture_count++] = tex;
	} else {
		WARNING("Deferred texture destroy queue full; skipping destroy while backgrounded");
	}
}

static int SDLCALL gfx_event_watch(void *userdata, SDL_Event *event)
{
	(void)userdata;
	if (!event)
		return 1;
	switch (event->type) {
	case SDL_APP_WILLENTERBACKGROUND:
	case SDL_APP_DIDENTERBACKGROUND:
		atomic_store(&g_app_backgrounded, true);
		mixer_pause(true);
		if (g_gfx_render_mutex) {
			SDL_LockMutex(g_gfx_render_mutex);
			SDL_UnlockMutex(g_gfx_render_mutex);
		}
		break;
	case SDL_APP_DIDENTERFOREGROUND:
		atomic_fetch_add(&g_gfx_context_epoch, 1);
		atomic_store(&g_gfx_needs_texture_rebuild, true);
		atomic_store(&g_app_backgrounded, false);
		break;
	case SDL_APP_TERMINATING:
		atomic_store(&g_ai5_quit_requested, true);
		break;
	default:
		break;
	}
	return 1;
}

#define gfx_decode_direct(color) _gfx_decode_direct(color, __func__)
static inline SDL_Color _gfx_decode_direct(uint32_t color, const char *func)
{
	if (game->bpp == 16)
		return gfx_decode_bgr555(color);
	if (game->bpp == 24)
		return game_is_cai5(game->id) ? gfx_decode_rgb(color) : gfx_decode_bgr(color);
	VM_ERROR("Invalid bpp for %s", func);
}

void gfx_error_message(const char *message)
{
#ifdef ELFHUB_SWITCH
	elfhub_switch_set_launch_error(message);
#endif
#ifdef AI5_EMBEDDED
	sys_warning("Fatal Error - AI5-SDL2: %s\n", message);
	const char *log_path = getenv("ELFHUB_CRASH_LOG_PATH");
	if (log_path && log_path[0] && message && message[0]) {
		FILE *fp = fopen(log_path, "w");
		if (fp) {
			time_t now = time(NULL);
			struct tm utc_tm;
			char ts[32] = "1970-01-01T00:00:00Z";
			if (gmtime_r(&now, &utc_tm))
				strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%SZ", &utc_tm);
			fprintf(fp, "Timestamp: %s\n[AI5WIN VM Error] %s\n", ts, message);
			fflush(fp);
			fclose(fp);
		}
	}
#else
	SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Fatal Error - AI5-SDL2", message, gfx.window);
#endif
}

void gfx_warning_message(const char *message)
{
#ifdef AI5_EMBEDDED
	sys_warning("Warning - AI5-SDL2: %s\n", message);
#else
	SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "Warning - AI5-SDL2", message, gfx.window);
#endif
}

bool gfx_confirm_quit(void)
{
#ifdef AI5_EMBEDDED
	return true;
#else
	static const SDL_MessageBoxButtonData buttons[] = {
		{ SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "OK" },
		{ SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancel" },
	};
	const SDL_MessageBoxData mbox = {
		SDL_MESSAGEBOX_INFORMATION,
		NULL,
		"Really Quit? - AI5-SDL2",
		"Are you sure you want to quit?\n"
		"Any unsaved progress will be lost.\n"
		"Quit game?",
		SDL_arraysize(buttons),
		buttons,
		NULL
	};
	int result = 1;
	if (SDL_ShowMessageBox(&mbox, &result))
		WARNING("Error displaying message box: %s", SDL_GetError());
	return result;
#endif
}

struct gfx gfx = {0};
struct gfx_view gfx_view = { 640, 400 };

void gfx_dirty(unsigned surface, int x, int y, int w, int h)
{
	if (unlikely(surface >= GFX_NR_SURFACES || !gfx.surface[surface].s))
		return;
	gfx.surface[surface].dirty = true;
	SDL_Rect r = { x, y, w, h };
	SDL_UnionRect(&gfx.surface[surface].damaged, &r, &gfx.surface[surface].damaged);
}

bool gfx_is_dirty(unsigned surface)
{
	if (unlikely(surface >= GFX_NR_SURFACES || !gfx.surface[surface].s))
		return false;
	return gfx.surface[surface].dirty;
}

void gfx_clean(unsigned surface)
{
	if (unlikely(surface >= GFX_NR_SURFACES))
		return;
	gfx.surface[surface].dirty = false;
	gfx.surface[surface].damaged = (SDL_Rect){0};
}

void gfx_screen_dirty(void)
{
	if (unlikely(gfx.screen >= GFX_NR_SURFACES || !gfx.surface[gfx.screen].s))
		return;
	gfx.surface[gfx.screen].dirty = true;
	gfx.surface[gfx.screen].damaged = gfx.surface[gfx.screen].src;
}

void gfx_whole_surface_dirty(unsigned surface)
{
	if (unlikely(surface >= GFX_NR_SURFACES || !gfx.surface[surface].s))
		return;
	struct gfx_surface *s = &gfx.surface[surface];
	gfx_dirty(surface, s->src.x, s->src.y, s->src.w, s->src.h);
}

void gfx_overlay_enable(int n)
{
	if (unlikely(n < 0 || n >= GFX_NR_OVERLAYS))
		return;
	gfx.overlay[n].enabled = true;
	gfx_screen_dirty();
}

void gfx_overlay_disable(int n)
{
	if (unlikely(n < 0 || n >= GFX_NR_OVERLAYS))
		return;
	gfx.overlay[n].enabled = false;
	gfx_screen_dirty();
}

SDL_Surface *gfx_get_surface(unsigned i)
{
	if (unlikely(i >= GFX_NR_SURFACES || !gfx.surface[i].s)) {
		WARNING("Invalid surface index: %u", i);
		i = 0;
	}
	return gfx.surface[i].s;
}

static SDL_Surface *gfx_screen(void)
{
	return gfx.surface[gfx.screen].s;
}

unsigned gfx_current_surface(void)
{
	return gfx.screen;
}

static SDL_Surface *gfx_create_surface(unsigned w, unsigned h, uint8_t r, uint8_t g, uint8_t b)
{
	SDL_Surface *s;
	SDL_CTOR(SDL_CreateRGBSurfaceWithFormat, s, 0, w, h,
			game->bpp == 8 ? GFX_INDEXED_BPP : GFX_DIRECT_BPP,
			game->bpp == 8 ? GFX_INDEXED_FORMAT : GFX_DIRECT_FORMAT);
	SDL_CALL(SDL_FillRect, s, NULL, SDL_MapRGB(s->format, r, g, b));
	return s;
}

static SDL_Texture *gfx_create_texture_try(unsigned w, unsigned h)
{
	if (!gfx.renderer || !gfx.display || !w || !h)
		return NULL;
	SDL_Texture *t = SDL_CreateTexture(gfx.renderer, gfx.display->format->format,
			SDL_TEXTUREACCESS_STREAMING, w, h);
	if (!t)
		WARNING("SDL_CreateTexture(%ux%u): %s", w, h, SDL_GetError());
	return t;
}

static SDL_Texture *gfx_create_texture(unsigned w, unsigned h)
{
	SDL_Texture *t;
	SDL_CTOR(SDL_CreateTexture, t, gfx.renderer, gfx.display->format->format,
			SDL_TEXTUREACCESS_STREAMING, w, h);
	return t;
}

SDL_Surface *gfx_get_overlay(int n)
{
	if (unlikely(n < 0 || n >= GFX_NR_OVERLAYS)) {
		WARNING("Invalid overlay index: %d", n);
		n = 0;
	}
	if (gfx.overlay[n].s)
		return gfx.overlay[n].s;
	SDL_Surface *s;
	SDL_CTOR(SDL_CreateRGBSurfaceWithFormat, s, 0, gfx_view.w, gfx_view.h,
			32, SDL_PIXELFORMAT_RGBA32);
	SDL_CALL(SDL_FillRect, s, NULL, SDL_MapRGBA(s->format, 0, 0, 0, 0));
	gfx.overlay[n].s = s;
	return s;
}

void gfx_window_toggle_fullscreen(void)
{
	uint32_t flag = SDL_WINDOW_FULLSCREEN_DESKTOP;
	bool fullscreen = SDL_GetWindowFlags(gfx.window) & flag;
	SDL_SetWindowFullscreen(gfx.window, fullscreen ? 0 : flag);
}

void gfx_window_increase_integer_size(void)
{
	int w, h;
	SDL_GetWindowSize(gfx.window, &w, &h);

	int i = 1;
	int target_w, target_h;
	do {
		target_w = gfx_view.w * i;
		target_h = gfx_view.h * i;
		i++;
	} while (target_w <= w && target_h <= h);

	SDL_SetWindowSize(gfx.window, target_w, target_h);
}

void gfx_window_decrease_integer_size(void)
{
	int w, h;
	SDL_GetWindowSize(gfx.window, &w, &h);

	int i = 1;
	int target_w, target_h;
	do {
		target_w = gfx_view.w * i;
		target_h = gfx_view.h * i;
		i++;
	} while (target_w < w && target_h < h);

	i = max(1, i - 2);
	SDL_SetWindowSize(gfx.window, gfx_view.w * i, gfx_view.h * i);
}

struct cg *gfx_surface_to_cg(SDL_Surface *s)
{
	struct cg *cg = xcalloc(1, sizeof(struct cg));
	cg->metrics.w = s->w;
	cg->metrics.h = s->h;
	cg->metrics.bpp = 24;
	cg->ref = 1;

	cg->pixels = xcalloc(cg->metrics.w * cg->metrics.h, 4);
	if (game->bpp == 8) {
		for (int row = 0; row < cg->metrics.h; row++) {
			uint8_t *src = s->pixels + s->pitch * row;
			uint8_t *dst = cg->pixels + cg->metrics.w * 4 * row;
			for (int col = 0; col < cg->metrics.w; col++, src++, dst += 4) {
				SDL_Color *c = &gfx.palette[*src];
				dst[0] = c->r;
				dst[1] = c->g;
				dst[2] = c->b;
				dst[3] = 255;
			}
		}
	} else {
		for (int row = 0; row < cg->metrics.h; row++) {
			uint8_t *src = s->pixels + s->pitch * row;
			uint8_t *dst = cg->pixels + cg->metrics.w * 4 * row;
			for (int col = 0; col < cg->metrics.w; col++, src += 3, dst += 4) {
				memcpy(dst, src, 3);
				dst[3] = 255;
			}
		}
	}
	return cg;
}

void gfx_screenshot(void)
{
	time_t t = time(NULL);
	struct tm *tm = localtime(&t);
	char dir[1024];
	char name[1280];
	char stamp[128];
	strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S.png", tm);
	if (config.save_dir && config.save_dir[0])
		snprintf(dir, sizeof(dir), "%s/Screenshots", config.save_dir);
	else
		snprintf(dir, sizeof(dir), "Screenshots");
	snprintf(name, sizeof(name), "%s/%s", dir, stamp);

	if (mkdir_p(dir) < 0) {
		WARNING("mkdir_p: %s", strerror(errno));
		return;
	}

	SDL_Surface *source = gfx_screen();
	SDL_Surface *composed = NULL;
	if (game->id == GAME_KAWARAZAKIKE) {
		composed = SDL_ConvertSurface(source, source->format, 0);
		if (composed) {
			for (int i = 0; i < GFX_NR_OVERLAYS; i++) {
				if (gfx.overlay[i].s && gfx.overlay[i].enabled &&
						SDL_BlitSurface(gfx.overlay[i].s, NULL, composed, NULL) < 0)
					WARNING("SDL_BlitSurface(overlay %d): %s", i, SDL_GetError());
			}
			source = composed;
		} else {
			WARNING("SDL_ConvertSurface: %s", SDL_GetError());
		}
	}
	struct cg *cg = gfx_surface_to_cg(source);
	if (composed)
		SDL_FreeSurface(composed);
	FILE *f = file_open_utf8(name, "wb");
	if (!f) {
		WARNING("file_open_utf8: %s", strerror(errno));
		cg_free(cg);
		return;
	}
	cg_write(cg, f, CG_TYPE_PNG);
	fclose(f);
	cg_free(cg);
	NOTICE("Saved screenshot to \"%s\"", name);
}

static bool gfx_save_screenshot_path(const char *path)
{
	if (!path || !path[0]) {
		gfx_screenshot();
		return true;
	}
	if (!game || gfx.screen >= GFX_NR_SURFACES)
		return false;
	SDL_Surface *source = gfx_screen();
	if (!source)
		return false;

	const char *slash = strrchr(path, '/');
	if (slash && slash > path) {
		size_t dlen = (size_t)(slash - path);
		if (dlen < 1024) {
			char dir[1024];
			memcpy(dir, path, dlen);
			dir[dlen] = '\0';
			if (mkdir_p(dir) < 0)
				WARNING("mkdir_p(\"%s\"): %s", dir, strerror(errno));
		}
	}

	SDL_Surface *composed = NULL;
	if (game->id == GAME_KAWARAZAKIKE) {
		composed = SDL_ConvertSurface(source, source->format, 0);
		if (composed) {
			for (int i = 0; i < GFX_NR_OVERLAYS; i++) {
				if (gfx.overlay[i].s && gfx.overlay[i].enabled &&
						SDL_BlitSurface(gfx.overlay[i].s, NULL, composed, NULL) < 0)
					WARNING("SDL_BlitSurface(overlay %d): %s", i, SDL_GetError());
			}
			source = composed;
		}
	}

	struct cg *cg = gfx_surface_to_cg(source);
	if (composed)
		SDL_FreeSurface(composed);
	if (!cg)
		return false;

	char tmp_path[1280];
	int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
	if (tn <= 0 || (size_t)tn >= sizeof(tmp_path)) {
		cg_free(cg);
		return false;
	}

	bool ok = false;
	const char *ext = file_extension(path);
	if (ext && !strcasecmp(ext, "bmp")) {
		SDL_Surface *bmp_s = SDL_CreateRGBSurfaceWithFormatFrom(
				cg->pixels, cg->metrics.w, cg->metrics.h,
				32, cg->metrics.w * 4, SDL_PIXELFORMAT_RGBA32);
		if (bmp_s) {
			ok = (SDL_SaveBMP(bmp_s, tmp_path) == 0);
			SDL_FreeSurface(bmp_s);
		}
	} else {
		FILE *f = file_open_utf8(tmp_path, "wb");
		if (f) {
			cg_write(cg, f, CG_TYPE_PNG);
			ok = (ferror(f) == 0);
			if (fclose(f) != 0)
				ok = false;
		}
	}
	cg_free(cg);

	if (ok) {
		if (!file_replace(tmp_path, path)) {
			remove(tmp_path);
			ok = false;
		}
	} else {
		remove(tmp_path);
	}

	if (ok)
		NOTICE("Saved screenshot to \"%s\"", path);
	else
		WARNING("Failed to save screenshot to \"%s\"", path);
	return ok;
}

void gfx_request_screenshot(const char *path)
{
	if (gfx.renderer && g_gfx_thread_id != 0 && SDL_ThreadID() == g_gfx_thread_id) {
		gfx_save_screenshot_path(path);
		return;
	}
	pthread_mutex_lock(&g_shot_mutex);
	if (path && path[0]) {
		snprintf(g_shot_path, sizeof(g_shot_path), "%s", path);
	} else {
		g_shot_path[0] = '\0';
	}
	atomic_store(&g_shot_pending, true);
	pthread_mutex_unlock(&g_shot_mutex);
}

void gfx_process_pending_screenshot(void)
{
	if (!atomic_load(&g_shot_pending))
		return;
	char local_path[1024];
	pthread_mutex_lock(&g_shot_mutex);
	bool pending = atomic_exchange(&g_shot_pending, false);
	if (pending)
		snprintf(local_path, sizeof(local_path), "%s", g_shot_path);
	pthread_mutex_unlock(&g_shot_mutex);
	if (pending)
		gfx_save_screenshot_path(local_path);
}

int ai5_get_canvas_size(int *out_w, int *out_h)
{
	if ((!gfx.window && !gfx.renderer) || gfx_view.w == 0 || gfx_view.h == 0)
		return 0;
	if (out_w)
		*out_w = (int)gfx_view.w;
	if (out_h)
		*out_h = (int)gfx_view.h;
	return 1;
}

void gfx_present_renderer(void)
{
	if (!gfx.renderer)
		return;
#ifdef ELFHUB_SWITCH
	elfhub_switch_runtime_present_overlay(gfx.renderer);
#endif
	SDL_RenderPresent(gfx.renderer);
}

#ifdef ELFHUB_SWITCH
void gfx_present_overlay_frame(void)
{
	if (!gfx_render_begin())
		return;
	SDL_RenderClear(gfx.renderer);
	if (gfx.texture)
		SDL_RenderCopy(gfx.renderer, gfx.texture, NULL, NULL);
	elfhub_switch_runtime_present_overlay(gfx.renderer);
	SDL_RenderPresent(gfx.renderer);
	gfx_render_end();
}
#endif

static void gfx_init_window(void)
{
	// free old surfaces/texture
	for (int i = 0; i < GFX_NR_SURFACES; i++) {
		if (gfx.surface[i].s) {
			SDL_FreeSurface(gfx.surface[i].s);
			gfx.surface[i].s = NULL;
		}
		free(gfx.surface[i].alpha);
		gfx.surface[i].alpha = NULL;
	}
	SDL_FreeSurface(gfx.display);
	SDL_FreeSurface(gfx.scaled_display);
	SDL_DestroyTexture(gfx.texture);

	// recreate and initialize surfaces/texture
	for (int i = 0; i < GFX_NR_SURFACES; i++) {
		unsigned w = game->surface_sizes[i].w;
		unsigned h = game->surface_sizes[i].h;
		if (!w || !h) {
			for (; i < GFX_NR_SURFACES; i++) {
				gfx.surface[i].s = NULL;
				gfx.surface[i].alpha = NULL;
			}
			break;
		}

		gfx.surface[i].s = gfx_create_surface(w, h, 0, 0, 0);
		if (game_is_cai5(game->id)) {
			gfx.surface[i].alpha = xmalloc((size_t)w * h);
			memset(gfx.surface[i].alpha, 0xff, (size_t)w * h);
		} else {
			gfx.surface[i].alpha = NULL;
		}
		gfx.surface[i].src = (SDL_Rect) { 0, 0, w, h };
		gfx.surface[i].dst = (SDL_Rect) { 0, 0, w, h };
		gfx.surface[i].scaled = false;
		gfx.surface[i].dirty = false;
		gfx.surface[i].damaged = (SDL_Rect) {0};
	}
	gfx.surface[gfx.screen].src.w = gfx_view.w;
	gfx.surface[gfx.screen].src.h = gfx_view.h;
	gfx_screen_dirty();

	SDL_CTOR(SDL_CreateRGBSurfaceWithFormat, gfx.display, 0, gfx_view.w, gfx_view.h,
			GFX_DIRECT_BPP, GFX_DIRECT_FORMAT);
	SDL_CTOR(SDL_CreateRGBSurfaceWithFormat, gfx.scaled_display, 0, gfx_view.w,
			gfx_view.h, GFX_DIRECT_BPP, GFX_DIRECT_FORMAT);
	SDL_CALL(SDL_FillRect, gfx.display, NULL, SDL_MapRGB(gfx.display->format, 0, 0, 0));
	SDL_CALL(SDL_FillRect, gfx.scaled_display, NULL,
			SDL_MapRGB(gfx.scaled_display->format, 0, 0, 0));

	gfx.texture = gfx_create_texture(gfx_view.w, gfx_view.h);
}

void gfx_set_icon(void)
{
	SDL_Surface *icon = icon_get(0);
	if (!icon) {
		WARNING("Failed to load window icon");
		return;
	}
	SDL_SetWindowIcon(gfx.window, icon);
}

static void gfx_recreate_texture_locked(void)
{
	if (!gfx.renderer || !gfx.display || !gfx_view.w || !gfx_view.h)
		return;
	if (gfx_is_backgrounded()) {
		atomic_store(&g_gfx_needs_texture_rebuild, true);
		return;
	}
	gfx_flush_deferred_textures_locked();
	cursor_invalidate_textures();
	atomic_fetch_add(&g_gfx_context_epoch, 1);
	if (gfx.texture) {
		SDL_DestroyTexture(gfx.texture);
		gfx.texture = NULL;
	}
	if (SDL_RenderSetLogicalSize(gfx.renderer, gfx_view.w, gfx_view.h) < 0)
		WARNING("SDL_RenderSetLogicalSize: %s", SDL_GetError());
	if (atomic_exchange(&g_gfx_reset_draw_color, false))
		SDL_SetRenderDrawColor(gfx.renderer, 0, 0, 0, SDL_ALPHA_OPAQUE);
	gfx.texture = gfx_create_texture_try(gfx_view.w, gfx_view.h);
	if (!gfx.texture)
		atomic_store(&g_gfx_needs_texture_rebuild, true);
	else
		atomic_store(&g_gfx_needs_texture_rebuild, false);
	gfx_screen_dirty();
}

void gfx_recreate_texture(void)
{
	if (g_gfx_render_mutex)
		SDL_LockMutex(g_gfx_render_mutex);
	gfx_recreate_texture_locked();
	if (g_gfx_render_mutex)
		SDL_UnlockMutex(g_gfx_render_mutex);
}

void gfx_fini(void)
{
	gfx_unregister_event_watch();
	gfx_unregister_ios_hooks();
	g_gfx_thread_id = 0;
	atomic_store(&g_shot_pending, false);
#ifdef ELFHUB_IOS
	if (gfx.window)
		elfhub_ios_end_window(gfx.window);
	atomic_store(&g_gfx_app_paused, false);
#endif
#ifdef ELFHUB_SWITCH
	if (g_switch_runtime_inited) {
		elfhub_switch_runtime_fini();
		g_switch_runtime_inited = false;
	}
#endif
	atomic_store(&g_app_backgrounded, false);
	atomic_store(&g_gfx_needs_texture_rebuild, false);
	atomic_store(&g_gfx_reset_draw_color, false);
	atomic_fetch_add(&g_gfx_context_epoch, 1);
	if (g_gfx_render_mutex) {
		SDL_LockMutex(g_gfx_render_mutex);
		SDL_UnlockMutex(g_gfx_render_mutex);
		SDL_DestroyMutex(g_gfx_render_mutex);
		g_gfx_render_mutex = NULL;
	}
	/* Any deferred textures are owned by gfx.renderer and freed by SDL_DestroyRenderer. */
	memset(g_gfx_deferred_textures, 0, sizeof(g_gfx_deferred_textures));
	g_gfx_deferred_texture_count = 0;
	gfx.hidden = false;
	gfx.screen = 0;
	memset(gfx.palette, 0, sizeof(gfx.palette));
	memset(&gfx.text, 0, sizeof(gfx.text));
	if (gfx.display || gfx.window || gfx.renderer) {
		cursor_invalidate_textures();
		for (int i = 0; i < GFX_NR_SURFACES; i++) {
			if (gfx.surface[i].s) {
				SDL_FreeSurface(gfx.surface[i].s);
				gfx.surface[i].s = NULL;
			}
			free(gfx.surface[i].alpha);
			gfx.surface[i].alpha = NULL;
			gfx.surface[i].dirty = false;
			gfx.surface[i].scaled = false;
		}
		if (gfx.display) {
			SDL_FreeSurface(gfx.display);
			gfx.display = NULL;
		}
		if (gfx.scaled_display) {
			SDL_FreeSurface(gfx.scaled_display);
			gfx.scaled_display = NULL;
		}
		for (int i = 0; i < GFX_NR_OVERLAYS; i++) {
			if (gfx.overlay[i].s) {
				SDL_FreeSurface(gfx.overlay[i].s);
				gfx.overlay[i].s = NULL;
			}
			gfx.overlay[i].enabled = false;
		}
		if (gfx.texture) {
			SDL_DestroyTexture(gfx.texture);
			gfx.texture = NULL;
		}
		if (gfx.renderer) {
			SDL_DestroyRenderer(gfx.renderer);
			gfx.renderer = NULL;
		}
		if (gfx.window) {
			SDL_DestroyWindow(gfx.window);
			gfx.window = NULL;
		}
	}
	input_reset();
	if (SDL_WasInit(0) != 0)
		SDL_Quit();
}

void gfx_init(const char *name)
{
	char title[2048];
	if (name) {
		snprintf(title, 2048, "%s - AI5-SDL2", name);
	} else {
		strcpy(title, "AI5-SDL2");
	}
	// XXX: shuusaku view size differs from surface[0] size
	if (game->view.w && game->view.h) {
		gfx_view.w = game->view.w;
		gfx_view.h = game->view.h;
	} else {
		gfx_view.w = game->surface_sizes[0].w;
		gfx_view.h = game->surface_sizes[0].h;
	}
	atomic_store(&g_app_backgrounded, false);
#ifdef ELFHUB_IOS
	atomic_store(&g_gfx_app_paused, false);
#endif
	atomic_store(&g_gfx_needs_texture_rebuild, false);
	atomic_store(&g_gfx_reset_draw_color, false);
	memset(g_gfx_deferred_textures, 0, sizeof(g_gfx_deferred_textures));
	g_gfx_deferred_texture_count = 0;
	g_gfx_thread_id = SDL_ThreadID();
	SDL_CALL(SDL_Init, SDL_INIT_VIDEO | SDL_INIT_TIMER);
#ifndef USE_SDL_MIXER
	if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0)
		WARNING("SDL_InitSubSystem(SDL_INIT_AUDIO): %s (continuing silent)", SDL_GetError());
#endif
#if !defined(ELFHUB_IOS) && !defined(ELFHUB_SWITCH)
	if (config.controller.enabled)
		SDL_CALL(SDL_InitSubSystem, SDL_INIT_GAMECONTROLLER);
#endif
	if (!g_gfx_render_mutex)
		g_gfx_render_mutex = SDL_CreateMutex();
	if (!g_gfx_event_watch_registered) {
		SDL_AddEventWatch(gfx_event_watch, NULL);
		g_gfx_event_watch_registered = true;
	}
	SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
#ifdef ELFHUB_IOS
	SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#ifdef SDL_HINT_IOS_HIDE_HOME_INDICATOR
	SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");
#endif
#endif
#ifdef AI5_EMBEDDED
#ifdef SDL_HINT_TOUCH_MOUSE_EVENTS
	SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
#endif
#ifdef ELFHUB_IOS
	Uint32 win_flags = SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_ALLOW_HIGHDPI;
#else
	Uint32 win_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_FULLSCREEN_DESKTOP;
#endif
#else
	Uint32 win_flags = SDL_WINDOW_RESIZABLE;
#endif
	SDL_CTOR(SDL_CreateWindow, gfx.window, title,
			SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, gfx_view.w, gfx_view.h,
			win_flags);
	gfx.window_id = SDL_GetWindowID(gfx.window);
	SDL_CTOR(SDL_CreateRenderer, gfx.renderer, gfx.window, -1, 0);
	SDL_CALL(SDL_SetRenderDrawColor, gfx.renderer, 0, 0, 0, SDL_ALPHA_OPAQUE);
	SDL_CALL(SDL_RenderSetLogicalSize, gfx.renderer, gfx_view.w, gfx_view.h);
#ifdef ELFHUB_IOS
	/* Attach UIWindow and runtime overlay AFTER SDL_CreateRenderer so the overlay
	 * sits on top of SDL's Metal/GL render view instead of being buried beneath it. */
	elfhub_ios_set_background_hook(ai5_ios_background_hook);
	elfhub_ios_set_audio_retry_hook(ai5_audio_retry_device);
	g_ios_hooks_registered = true;
	elfhub_ios_begin_window(gfx.window);
#endif
	gfx_init_window();
#ifdef ELFHUB_SWITCH
	elfhub_switch_runtime_init("ai5win", name ? name : "AI5WIN",
			gfx.window, gfx.renderer, (int)gfx_view.w, (int)gfx_view.h);
	g_switch_runtime_inited = true;
#endif
#ifndef AI5_EMBEDDED
	atexit(gfx_fini);
#endif
}

void gfx_update(void)
{
	struct gfx_surface *screen = &gfx.surface[gfx.screen];
	bool screen_dirty = screen->dirty;
	bool cur_dirty = cursor_is_dirty();
	bool sw_overlay_dirty = false;
#ifdef ELFHUB_SWITCH
	if (!screen_dirty && !cur_dirty)
		sw_overlay_dirty = elfhub_switch_runtime_overlay_dirty();
#endif
	if (gfx_is_backgrounded() || gfx.hidden || (!screen_dirty && !cur_dirty && !sw_overlay_dirty)
			|| !gfx.renderer || !gfx.display)
		return;

	if (g_gfx_render_mutex)
		SDL_LockMutex(g_gfx_render_mutex);
	if (gfx_is_backgrounded() || !gfx.renderer || !gfx.display) {
		if (g_gfx_render_mutex)
			SDL_UnlockMutex(g_gfx_render_mutex);
		return;
	}

	gfx_flush_deferred_textures_locked();

	bool rebuilt = false;
	if (atomic_exchange(&g_gfx_needs_texture_rebuild, false) || !gfx.texture) {
		gfx_recreate_texture_locked();
		if (!gfx.texture) {
			if (g_gfx_render_mutex)
				SDL_UnlockMutex(g_gfx_render_mutex);
			return;
		}
		screen->damaged = screen->src;
		screen_dirty = true;
		rebuilt = true;
	}

	bool ok = true;
	if (screen_dirty) {
		SDL_Rect dst_r = screen->damaged;
		// XXX: only shuusaku uses this...
		dst_r.y -= screen->src.y;
		SDL_Rect blit_dst = dst_r;
		if (SDL_BlitSurface(screen->s, &screen->damaged, gfx.display, &blit_dst) < 0)
			WARNING("SDL_BlitSurface(screen): %s", SDL_GetError());
		SDL_Rect upd_r;
		SDL_Rect disp_bounds = { 0, 0, gfx.display->w, gfx.display->h };
		bool has_upd = SDL_IntersectRect(&dst_r, &disp_bounds, &upd_r)
			&& upd_r.w > 0 && upd_r.h > 0;
		if (has_upd) {
			for (int i = 0; i < GFX_NR_OVERLAYS; i++) {
				if (gfx.overlay[i].s && gfx.overlay[i].enabled) {
					SDL_Rect ov_src = upd_r;
					SDL_Rect ov_dst = upd_r;
					if (SDL_BlitSurface(gfx.overlay[i].s, &ov_src, gfx.display, &ov_dst) < 0)
						WARNING("SDL_BlitSurface(overlay %d): %s", i, SDL_GetError());
				}
			}
		}

		if (screen->scaled) {
			SDL_Rect src = screen->src;
			SDL_Rect dst = screen->dst;
			SDL_FillRect(gfx.scaled_display, NULL, 0);
			SDL_BlitScaled(gfx.display, &src, gfx.scaled_display, &dst);
			if (SDL_UpdateTexture(gfx.texture, NULL, gfx.scaled_display->pixels,
					gfx.scaled_display->pitch) < 0) {
				WARNING("SDL_UpdateTexture(scaled): %s; recreating texture", SDL_GetError());
				gfx_recreate_texture_locked();
				if (!gfx.texture || SDL_UpdateTexture(gfx.texture, NULL,
						gfx.scaled_display->pixels, gfx.scaled_display->pitch) < 0) {
					WARNING("SDL_UpdateTexture(scaled retry): %s", SDL_GetError());
					ok = false;
				}
			}
		} else if (rebuilt) {
			if (SDL_UpdateTexture(gfx.texture, NULL, gfx.display->pixels,
					gfx.display->pitch) < 0) {
				WARNING("SDL_UpdateTexture(full): %s", SDL_GetError());
				atomic_store(&g_gfx_needs_texture_rebuild, true);
				ok = false;
			}
		} else if (has_upd) {
			uint8_t *p = (uint8_t*)gfx.display->pixels + upd_r.y * gfx.display->pitch
				+ upd_r.x * gfx.display->format->BytesPerPixel;
			if (SDL_UpdateTexture(gfx.texture, &upd_r, p, gfx.display->pitch) < 0) {
				WARNING("SDL_UpdateTexture: %s; recreating texture", SDL_GetError());
				gfx_recreate_texture_locked();
				if (!gfx.texture || SDL_UpdateTexture(gfx.texture, NULL,
						gfx.display->pixels, gfx.display->pitch) < 0) {
					WARNING("SDL_UpdateTexture(retry): %s", SDL_GetError());
					ok = false;
				}
			}
		}
	}

	if (ok) {
		if (atomic_exchange(&g_gfx_reset_draw_color, false))
			SDL_SetRenderDrawColor(gfx.renderer, 0, 0, 0, SDL_ALPHA_OPAQUE);
		if (SDL_RenderClear(gfx.renderer) < 0) {
			WARNING("SDL_RenderClear: %s", SDL_GetError());
			atomic_store(&g_gfx_needs_texture_rebuild, true);
			ok = false;
		} else if (SDL_RenderCopy(gfx.renderer, gfx.texture, NULL, NULL) < 0) {
			WARNING("SDL_RenderCopy: %s", SDL_GetError());
			atomic_store(&g_gfx_needs_texture_rebuild, true);
			ok = false;
		} else {
			cursor_render_software(gfx.renderer);
			gfx_present_renderer();
		}
	}

	if (g_gfx_render_mutex)
		SDL_UnlockMutex(g_gfx_render_mutex);

	if (ok) {
		if (screen_dirty)
			gfx_clean(gfx.screen);
		if (cur_dirty)
			cursor_clear_dirty();
	}
}

void gfx_display_freeze(void)
{
	GFX_LOG("gfx_display_freeze");
	gfx.hidden = true;
}

void gfx_display_unfreeze(void)
{
	GFX_LOG("gfx_display_unfreeze");
	gfx.hidden = false;
	gfx_screen_dirty();
}

#define FADE_FRAME_TIME (16 * config.transition_speed)

static bool gfx_fade_present_step(SDL_Texture **mask_p, uint8_t alpha,
		bool include_screen, unsigned fade_epoch)
{
	if (g_gfx_render_mutex)
		SDL_LockMutex(g_gfx_render_mutex);
	if (gfx_is_backgrounded() || !gfx.renderer) {
		if (*mask_p) {
			gfx_destroy_texture_safe_locked(*mask_p);
			*mask_p = NULL;
		}
		if (g_gfx_render_mutex)
			SDL_UnlockMutex(g_gfx_render_mutex);
		return false;
	}
	gfx_flush_deferred_textures_locked();
	if (atomic_load(&g_gfx_context_epoch) != fade_epoch
			|| atomic_load(&g_gfx_needs_texture_rebuild) || !gfx.texture) {
		if (*mask_p) {
			gfx_destroy_texture_safe_locked(*mask_p);
			*mask_p = NULL;
		}
		if (atomic_load(&g_gfx_needs_texture_rebuild) || !gfx.texture)
			gfx_recreate_texture_locked();
		if (g_gfx_render_mutex)
			SDL_UnlockMutex(g_gfx_render_mutex);
		return false;
	}
	if (atomic_exchange(&g_gfx_reset_draw_color, false))
		SDL_SetRenderDrawColor(gfx.renderer, 0, 0, 0, SDL_ALPHA_OPAQUE);
	bool ok = true;
	if (*mask_p && SDL_SetTextureAlphaMod(*mask_p, alpha) < 0) {
		WARNING("SDL_SetTextureAlphaMod: %s", SDL_GetError());
		ok = false;
	}
	if (ok && SDL_RenderClear(gfx.renderer) < 0) {
		WARNING("SDL_RenderClear: %s", SDL_GetError());
		atomic_store(&g_gfx_needs_texture_rebuild, true);
		ok = false;
	}
	if (ok && include_screen && gfx.texture
			&& SDL_RenderCopy(gfx.renderer, gfx.texture, NULL, NULL) < 0) {
		WARNING("SDL_RenderCopy(screen): %s", SDL_GetError());
		atomic_store(&g_gfx_needs_texture_rebuild, true);
		ok = false;
	}
	if (ok && *mask_p && SDL_RenderCopy(gfx.renderer, *mask_p, NULL, NULL) < 0) {
		WARNING("SDL_RenderCopy(mask): %s", SDL_GetError());
		atomic_store(&g_gfx_needs_texture_rebuild, true);
		ok = false;
	}
	if (ok)
		gfx_present_renderer();
	if (g_gfx_render_mutex)
		SDL_UnlockMutex(g_gfx_render_mutex);
	return ok;
}

void _gfx_display_fade_out(uint32_t vm_color, unsigned ms, bool(*cb)(void))
{
	GFX_LOG("gfx_display_fade_out(%u,%u)", vm_color, ms);
	if (gfx.hidden)
		return;
	gfx.hidden = true;

	// create mask texture with solid color
	SDL_Color c;
	if (game->bpp == 8) {
		c = gfx.palette[vm_color & 0xFF];
	} else {
		c = gfx_decode_direct(vm_color);
	}
	if (!gfx.display || !gfx.renderer)
		return;
	SDL_FillRect(gfx.display, NULL, SDL_MapRGB(gfx.display->format, c.r, c.g, c.b));

	SDL_Texture *mask = NULL;
	unsigned fade_epoch = 0;
	if (!gfx_is_backgrounded()) {
		if (g_gfx_render_mutex)
			SDL_LockMutex(g_gfx_render_mutex);
		if (!gfx_is_backgrounded() && gfx.renderer) {
			gfx_flush_deferred_textures_locked();
			if (atomic_exchange(&g_gfx_needs_texture_rebuild, false) || !gfx.texture)
				gfx_recreate_texture_locked();
			mask = gfx_create_texture_try(gfx_view.w, gfx_view.h);
			if (mask) {
				if (SDL_UpdateTexture(mask, NULL, gfx.display->pixels, gfx.display->pitch) < 0
						|| SDL_SetTextureBlendMode(mask, SDL_BLENDMODE_BLEND) < 0) {
					WARNING("Failed to initialize fade mask texture: %s", SDL_GetError());
					gfx_destroy_texture_safe_locked(mask);
					mask = NULL;
				}
			}
			fade_epoch = atomic_load(&g_gfx_context_epoch);
		}
		if (g_gfx_render_mutex)
			SDL_UnlockMutex(g_gfx_render_mutex);
	}
	if (!mask)
		return;

	if (ms > 0 && config.transition_speed > 0.0) {
		double denom = (ms * config.transition_speed) / FADE_FRAME_TIME;
		int step = denom > 0.0 ? max(1, (int)roundf(256.f / (float)denom)) : 256;
		vm_timer_t timer = vm_timer_create();
		for (int i = 0; i < 256; i += step) {
			if (!gfx_fade_present_step(&mask, (uint8_t)i, true, fade_epoch))
				break;

			vm_peek();
			vm_timer_tick(&timer, FADE_FRAME_TIME);
			if (cb && !cb())
				break;
		}
	}

	if (mask) {
		gfx_fade_present_step(&mask, 255, false, fade_epoch);
		if (mask) {
			if (g_gfx_render_mutex)
				SDL_LockMutex(g_gfx_render_mutex);
			gfx_destroy_texture_safe_locked(mask);
			mask = NULL;
			if (g_gfx_render_mutex)
				SDL_UnlockMutex(g_gfx_render_mutex);
		}
	}
}

void gfx_display_fade_out(uint32_t vm_color, unsigned ms)
{
	_gfx_display_fade_out(vm_color, ms, NULL);
}

void _gfx_display_fade_in(unsigned ms, bool(*cb)(void))
{
	GFX_LOG("gfx_display_fade_in(%u)", ms);

	if (!gfx.display || !gfx.renderer) {
		gfx.hidden = false;
		gfx_screen_dirty();
		return;
	}

	SDL_Texture *mask = NULL;
	unsigned fade_epoch = 0;
	if (!gfx_is_backgrounded()) {
		if (g_gfx_render_mutex)
			SDL_LockMutex(g_gfx_render_mutex);
		if (!gfx_is_backgrounded() && gfx.renderer) {
			gfx_flush_deferred_textures_locked();
			if (atomic_exchange(&g_gfx_needs_texture_rebuild, false) || !gfx.texture)
				gfx_recreate_texture_locked();
			mask = gfx_create_texture_try(gfx_view.w, gfx_view.h);
			if (mask) {
				if (SDL_UpdateTexture(mask, NULL, gfx.display->pixels, gfx.display->pitch) < 0
						|| SDL_SetTextureBlendMode(mask, SDL_BLENDMODE_BLEND) < 0) {
					WARNING("Failed to initialize fade-in mask texture: %s", SDL_GetError());
					gfx_destroy_texture_safe_locked(mask);
					mask = NULL;
				}
			}
			SDL_BlitSurface(gfx.surface[gfx.screen].s, &gfx.surface[gfx.screen].src,
					gfx.display, NULL);
			if (gfx.texture && SDL_UpdateTexture(gfx.texture, NULL,
					gfx.display->pixels, gfx.display->pitch) < 0) {
				WARNING("SDL_UpdateTexture(fade_in): %s", SDL_GetError());
				atomic_store(&g_gfx_needs_texture_rebuild, true);
				if (mask) {
					gfx_destroy_texture_safe_locked(mask);
					mask = NULL;
				}
			}
			fade_epoch = atomic_load(&g_gfx_context_epoch);
		}
		if (g_gfx_render_mutex)
			SDL_UnlockMutex(g_gfx_render_mutex);
	}

	if (mask && ms > 0 && config.transition_speed > 0.0) {
		double denom = (ms * config.transition_speed) / FADE_FRAME_TIME;
		int step = denom > 0.0 ? max(1, (int)roundf(256.f / (float)denom)) : 256;
		vm_timer_t timer = vm_timer_create();
		for (int i = 255; i >= 0; i -= step) {
			if (!gfx_fade_present_step(&mask, (uint8_t)i, true, fade_epoch))
				break;

			vm_peek();
			vm_timer_tick(&timer, FADE_FRAME_TIME);
			if (cb && !cb())
				break;
		}
	}

	if (mask) {
		if (g_gfx_render_mutex)
			SDL_LockMutex(g_gfx_render_mutex);
		if (!gfx_is_backgrounded() && gfx.renderer && gfx.texture
				&& atomic_load(&g_gfx_context_epoch) == fade_epoch
				&& !atomic_load(&g_gfx_needs_texture_rebuild)) {
			if (atomic_exchange(&g_gfx_reset_draw_color, false))
				SDL_SetRenderDrawColor(gfx.renderer, 0, 0, 0, SDL_ALPHA_OPAQUE);
			if (SDL_RenderClear(gfx.renderer) == 0
					&& SDL_RenderCopy(gfx.renderer, gfx.texture, NULL, NULL) == 0)
				gfx_present_renderer();
			else
				atomic_store(&g_gfx_needs_texture_rebuild, true);
		}
		gfx_destroy_texture_safe_locked(mask);
		mask = NULL;
		if (g_gfx_render_mutex)
			SDL_UnlockMutex(g_gfx_render_mutex);
	}

	gfx.hidden = false;
	gfx_screen_dirty();
}

void gfx_display_fade_in(unsigned ms)
{
	_gfx_display_fade_in(ms, NULL);
}

void gfx_display_hide(uint32_t color)
{
	GFX_LOG("gfx_hide_screen");
	SDL_Color c = { 0, 0, 0, SDL_ALPHA_OPAQUE };
	if (game->bpp != 8)
		c = gfx_decode_direct(color);

	// fill screen with color and prevent updates
	if (g_gfx_render_mutex)
		SDL_LockMutex(g_gfx_render_mutex);
	if (gfx.display)
		SDL_FillRect(gfx.display, NULL, SDL_MapRGB(gfx.display->format, c.r, c.g, c.b));
	if (!gfx_is_backgrounded() && gfx.renderer) {
		/* Keep widescreen letterbox bars opaque black; fill only the logical
		 * viewport with the hide color so letterbox bars stay black. */
		SDL_SetRenderDrawColor(gfx.renderer, 0, 0, 0, SDL_ALPHA_OPAQUE);
		bool ok = (SDL_RenderClear(gfx.renderer) == 0);
		if (ok && (c.r || c.g || c.b)) {
			SDL_Rect vp = { 0, 0, (int)gfx_view.w, (int)gfx_view.h };
			SDL_SetRenderDrawColor(gfx.renderer, c.r, c.g, c.b, SDL_ALPHA_OPAQUE);
			if (SDL_RenderFillRect(gfx.renderer, &vp) < 0) {
				WARNING("SDL_RenderFillRect(hide): %s", SDL_GetError());
				ok = false;
			}
			SDL_SetRenderDrawColor(gfx.renderer, 0, 0, 0, SDL_ALPHA_OPAQUE);
		}
		if (!ok) {
			WARNING("SDL_RenderClear(hide): %s", SDL_GetError());
			atomic_store(&g_gfx_needs_texture_rebuild, true);
			atomic_store(&g_gfx_reset_draw_color, true);
		} else {
			gfx_present_renderer();
			atomic_store(&g_gfx_reset_draw_color, false);
		}
	} else {
		atomic_store(&g_gfx_reset_draw_color, true);
	}
	if (g_gfx_render_mutex)
		SDL_UnlockMutex(g_gfx_render_mutex);
	gfx.hidden = true;
}

void gfx_display_unhide(void)
{
	GFX_LOG("gfx_unhide_screen");
	// allow updates
	gfx.hidden = false;
	gfx_screen_dirty();
	// restore clear color
	if (gfx.renderer && !gfx_is_backgrounded()) {
		if (g_gfx_render_mutex)
			SDL_LockMutex(g_gfx_render_mutex);
		if (gfx.renderer && !gfx_is_backgrounded()) {
			SDL_SetRenderDrawColor(gfx.renderer, 0, 0, 0, SDL_ALPHA_OPAQUE);
			atomic_store(&g_gfx_reset_draw_color, false);
		} else {
			atomic_store(&g_gfx_reset_draw_color, true);
		}
		if (g_gfx_render_mutex)
			SDL_UnlockMutex(g_gfx_render_mutex);
	} else {
		atomic_store(&g_gfx_reset_draw_color, true);
	}
}

static void read_palette(SDL_Color *dst, const uint8_t *src, unsigned n)
{
	for (int i = 0; i < n; i++) {
		dst[i].b = src[i*4+0];
		dst[i].g = src[i*4+1];
		dst[i].r = src[i*4+2];
		dst[i].a = 255;
	}
}

void gfx_palette_copy(uint8_t *dst, unsigned start, unsigned n)
{
	if (unlikely(start >= 256 || !dst))
		return;
	if (unlikely(n > 256 - start))
		n = 256 - start;
	for (unsigned i = start; i < start + n; i++, dst += 4) {
		dst[0] = gfx.palette[i].b;
		dst[1] = gfx.palette[i].g;
		dst[2] = gfx.palette[i].r;
		dst[3] = 255;
	}
}

void _gfx_update_palette(int start, int n)
{
	if (game->bpp != 8)
		return;
	if (unlikely(start < 0 || start >= 256 || n <= 0))
		return;
	if (unlikely(start + n > 256))
		n = 256 - start;
	SDL_Surface *scr = gfx_screen();
	if (unlikely(!scr || !scr->format || !scr->format->palette))
		return;
	GFX_LOG("gfx_update_palette(%d, %d)", start, n);
	SDL_CALL(SDL_SetPaletteColors, scr->format->palette, gfx.palette+start, start, n);
}

void gfx_update_palette(int start, int n)
{
	_gfx_update_palette(start, n);
	gfx_screen_dirty();
}

void _gfx_palette_set(const uint8_t *data, unsigned start, unsigned n)
{
	if (unlikely(start >= 256)) {
		WARNING("Invalid palette start: %u", start);
		return;
	}
	if (unlikely(start + n > 256)) {
		WARNING("Palette range out of bounds: %u + %u", start, n);
		n = 256 - start;
	}
	GFX_LOG("gfx_palette_set (%u, %u)", start, n);
	read_palette(gfx.palette + start, data, n);
}

void gfx_palette_set(const uint8_t *data, unsigned start, unsigned n)
{
	_gfx_palette_set(data, start, n);
	gfx_update_palette(start, n);
}

void gfx_palette_set_color(uint8_t c, uint8_t r, uint8_t g, uint8_t b)
{
	gfx.palette[c].r = r;
	gfx.palette[c].g = g;
	gfx.palette[c].b = b;
	gfx_update_palette(0, 256);
}

static void pal_set_color(uint8_t *pal, uint8_t i, uint8_t r, uint8_t g, uint8_t b)
{
	pal[i*4+0] = b;
	pal[i*4+1] = g;
	pal[i*4+2] = r;
	pal[i*4+3] = 0;
}

static void gfx_dump_surface_direct(SDL_Surface *s, const char *filename)
{
	struct cg *cg = gfx_surface_to_cg(s);
	FILE *f = file_open_utf8(filename, "wb");
	if (!f) {
		WARNING("file_open_utf8(\"%s\"): %s", filename, strerror(errno));
		cg_free(cg);
		return;
	}
	cg_write(cg, f, CG_TYPE_PNG);
	fclose(f);
	cg_free(cg);
}

/*
 * Write a surface to a PNG file.
 */
void gfx_dump_surface(unsigned i, const char *filename)
{
	SDL_Surface *s = gfx_get_surface(i);
	if (game->bpp > 8) {
		gfx_dump_surface_direct(s, filename);
		return;
	}

	struct cg *cg = xcalloc(1, sizeof(struct cg));
	cg->metrics.w = s->w;
	cg->metrics.h = s->h;
	cg->metrics.bpp = 8;
	cg->ref = 1;

	cg->palette = xcalloc(4, 256);
#if 1
	for (int i = 0; i < 256; i++) {
		pal_set_color(cg->palette, i, gfx.palette[i].r, gfx.palette[i].g, gfx.palette[i].b);
	}
#else
	for (int i = 0; i < 16; i++) {
		pal_set_color(cg->palette, i, i*16, i*16, i*16);
	}
	for (int i = 16; i < 128; i++) {
		pal_set_color(cg->palette, i, 0, i * 2, 0);
	}
	for (int i = 128; i < 256; i++) {
		pal_set_color(cg->palette, i, 0, 0, (i - 128) * 2);
	}
#endif

	cg->pixels = xcalloc(cg->metrics.w, cg->metrics.h);
	for (int row = 0; row < cg->metrics.h; row++) {
		uint8_t *src = s->pixels + s->pitch * row;
		uint8_t *dst = cg->pixels + cg->metrics.w * row;
		memcpy(dst, src, cg->metrics.w);
	}

	FILE *f = file_open_utf8(filename, "wb");
	if (!f) {
		WARNING("file_open_utf8(\"%s\"): %s", filename, strerror(errno));
		cg_free(cg);
		return;
	}
	cg_write(cg, f, CG_TYPE_PNG);
	fclose(f);
	cg_free(cg);
}

static uint8_t u8_interp(uint8_t a, uint8_t b, float rate)
{
	int d = b - a;
	return a + d * rate;
}

// crossfade the given color indices
static void _gfx_palette_crossfade_colors(SDL_Color *new, SDL_Color *old, uint8_t *colors,
		unsigned nr_colors, unsigned max_color, unsigned ms,
		bool (*cb)(float,void*), void *data)
{
	ms *= config.transition_speed;

	// interpolate between new and old palette over given ms
	unsigned start_t = vm_get_ticks();
	unsigned t = 0;
	while (t < ms) {
		float rate = (float)t / (float)ms;
		for (int i = 0; i < nr_colors; i++) {
			uint8_t c = colors[i];
			gfx.palette[c].r = u8_interp(old[c].r, new[c].r, rate);
			gfx.palette[c].g = u8_interp(old[c].g, new[c].g, rate);
			gfx.palette[c].b = u8_interp(old[c].b, new[c].b, rate);
		}
		gfx_update_palette(0, max_color + 1);

		// update
		vm_peek();
		SDL_Delay(FADE_FRAME_TIME);
		t = vm_get_ticks() - start_t;

		if (cb && !cb(rate, data))
			break;
	}

	for (int i = 0; i < nr_colors; i++) {
		uint8_t c = colors[i];
		gfx.palette[c].r = new[c].r;
		gfx.palette[c].g = new[c].g;
		gfx.palette[c].b = new[c].b;
	}
	gfx_update_palette(0, max_color+1);
	gfx_update();
}

void gfx_crossfade_colors(uint8_t *pal, uint8_t *colors_in, unsigned nr_colors_in,
		unsigned ms, bool (*cb)(float,void*), void *data)
{
	SDL_Surface *scr = gfx_screen();
	if (unlikely(!pal || !colors_in || !scr || !scr->format || !scr->format->palette))
		return;

	SDL_Color new[256];
	read_palette(new, pal, 256);

	SDL_Color old[256];
	memset(old, 0, sizeof(old));
	int ncolors = min(256, scr->format->palette->ncolors);
	if (ncolors > 0)
		memcpy(old, scr->format->palette->colors, (size_t)ncolors * sizeof(SDL_Color));
	memcpy(gfx.palette, old, sizeof(old));

	uint8_t colors[256];
	bool seen[256] = {0};
	unsigned nr_colors = 0;
	unsigned max_color = 0;
	for (unsigned i = 0; i < nr_colors_in && nr_colors < 256; i++) {
		uint8_t c = colors_in[i];
		if (seen[c])
			continue;
		seen[c] = true;
		if (old[c].r != new[c].r || old[c].g != new[c].g || old[c].b != new[c].b) {
			colors[nr_colors++] = c;
			max_color = max(max_color, (unsigned)c);
		}
	}
	if (unlikely(nr_colors == 0))
		return;

	_gfx_palette_crossfade_colors(new, old, colors, nr_colors, max_color, ms, cb, data);
}

void _gfx_palette_crossfade(SDL_Color *new, unsigned start, unsigned n, unsigned ms)
{
	if (unlikely(start >= 256)) {
		WARNING("Invalid palette crossfade start: %u", start);
		return;
	}
	if (unlikely(start + n > 256)) {
		WARNING("Palette crossfade range out of bounds: %u + %u", start, n);
		n = 256 - start;
	}
	SDL_Surface *scr = gfx_screen();
	if (unlikely(!new || !scr || !scr->format || !scr->format->palette))
		return;
	SDL_Color old[256];
	memset(old, 0, sizeof(old));
	int ncolors = min(256, scr->format->palette->ncolors);
	if (ncolors > 0)
		memcpy(old, scr->format->palette->colors, (size_t)ncolors * sizeof(SDL_Color));
	memcpy(gfx.palette, old, sizeof(old));

	// get a list of palette indices that need to be interpolated
	uint8_t colors[256];
	unsigned nr_colors = 0;
	unsigned max_color = 0;
	for (unsigned i = start; i < start + n && nr_colors < 256; i++) {
		if (old[i].r != new[i].r || old[i].g != new[i].g || old[i].b != new[i].b) {
			colors[nr_colors++] = (uint8_t)i;
			max_color = max(max_color, i);
		}
	}
	if (unlikely(nr_colors == 0))
		return;

	_gfx_palette_crossfade_colors(new, old, colors, nr_colors, max_color, ms, NULL, NULL);
}

// crossfade a given range of colors
void gfx_palette_crossfade(const uint8_t *data, unsigned start, unsigned n, unsigned ms)
{
	GFX_LOG("gfx_palette_crossfade[%u] (...)", ms);
	SDL_Color new[256];
	read_palette(new, data, 256);
	_gfx_palette_crossfade(new, start, n, ms);
}

void gfx_palette_crossfade_to(uint8_t r, uint8_t g, uint8_t b, unsigned start, unsigned n,
		unsigned ms)
{
	GFX_LOG("gfx_palette_crossfade_to[%u] (%u,%u,%u)", ms, r, g, b);
	SDL_Color new[256];
	for (int i = 0; i < 256; i++) {
		new[i].r = r;
		new[i].g = g;
		new[i].b = b;
		new[i].a = 255;
	}
	_gfx_palette_crossfade(new, start, n, ms);
}

void gfx_set_screen_surface(unsigned i)
{
	GFX_LOG("gfx_set_screen_surface %u", i);
	if (unlikely(i >= GFX_NR_SURFACES || !gfx.surface[i].s))
		VM_ERROR("Invalid surface number: %u", i);
	gfx.screen = i;
	gfx_update_palette(0, 256);
}

/*
 * XXX: AI5WIN.EXE doesn't clip. If the rectangle exceeds the bounds of the destination
 *      surface, it just writes to buggy addresses.
 */
bool gfx_copy_clip(SDL_Surface *src, SDL_Rect *src_r, SDL_Surface *dst, SDL_Point *dst_p)
{
	if (unlikely(!src || !dst || src->w <= 0 || src->h <= 0 || dst->w <= 0 || dst->h <= 0))
		return false;
	if (unlikely(src_r->w <= 0 || src_r->h <= 0))
		return false;

	int64_t sx = src_r->x;
	int64_t sy = src_r->y;
	int64_t dx = dst_p->x;
	int64_t dy = dst_p->y;
	int64_t w = src_r->w;
	int64_t h = src_r->h;

	if (unlikely(sx < 0)) {
		w += sx;
		dx -= sx;
		sx = 0;
	}
	if (unlikely(sy < 0)) {
		h += sy;
		dy -= sy;
		sy = 0;
	}
	if (unlikely(dx < 0)) {
		w += dx;
		sx -= dx;
		dx = 0;
	}
	if (unlikely(dy < 0)) {
		h += dy;
		sy -= dy;
		dy = 0;
	}
	if (unlikely(w <= 0 || h <= 0 || sx >= src->w || sy >= src->h
			|| dx >= dst->w || dy >= dst->h)) {
		return false;
	}
	if (unlikely(sx + w > src->w)) {
		w = (int64_t)src->w - sx;
	}
	if (unlikely(sy + h > src->h)) {
		h = (int64_t)src->h - sy;
	}
	if (unlikely(dx + w > dst->w)) {
		w = (int64_t)dst->w - dx;
	}
	if (unlikely(dy + h > dst->h)) {
		h = (int64_t)dst->h - dy;
	}
	if (unlikely(w <= 0 || h <= 0))
		return false;

	src_r->x = (int)sx;
	src_r->y = (int)sy;
	src_r->w = (int)w;
	src_r->h = (int)h;
	dst_p->x = (int)dx;
	dst_p->y = (int)dy;
	return true;
}

bool gfx_fill_clip(SDL_Surface *s, SDL_Rect *r)
{
	if (unlikely(!s || s->w <= 0 || s->h <= 0))
		return false;
	if (unlikely(r->w <= 0 || r->h <= 0))
		return false;

	int64_t x = r->x;
	int64_t y = r->y;
	int64_t w = r->w;
	int64_t h = r->h;

	if (unlikely(x < 0)) {
		w += x;
		x = 0;
	}
	if (unlikely(y < 0)) {
		h += y;
		y = 0;
	}
	if (unlikely(w <= 0 || h <= 0 || x >= s->w || y >= s->h))
		return false;
	if (unlikely(x + w > s->w)) {
		w = (int64_t)s->w - x;
	}
	if (unlikely(y + h > s->h)) {
		h = (int64_t)s->h - y;
	}
	if (unlikely(w <= 0 || h <= 0))
		return false;

	r->x = (int)x;
	r->y = (int)y;
	r->w = (int)w;
	r->h = (int)h;
	return true;
}

static bool gfx_copy_begin(SDL_Surface *src, SDL_Rect *src_r, SDL_Surface *dst,
		SDL_Point *dst_p)
{
	if (!gfx_copy_clip(src, src_r, dst, dst_p)) {
		WARNING("Invalid copy");
		return false;
	}

	if (SDL_MUSTLOCK(src))
		SDL_CALL(SDL_LockSurface, src);
	if (SDL_MUSTLOCK(dst))
		SDL_CALL(SDL_LockSurface, dst);
	return true;
}

static bool gfx_fill_begin(SDL_Surface *dst, SDL_Rect *r)
{
	if (!gfx_fill_clip(dst, r)) {
		WARNING("Invalid fill");
		return false;
	}

	if (SDL_MUSTLOCK(dst))
		SDL_CALL(SDL_LockSurface, dst);
	return true;
}

static void gfx_copy_end(SDL_Surface *src, SDL_Surface *dst)
{
	if (SDL_MUSTLOCK(src))
		SDL_UnlockSurface(src);
	if (SDL_MUSTLOCK(dst))
		SDL_UnlockSurface(dst);
}

static void gfx_fill_end(SDL_Surface *dst)
{
	if (SDL_MUSTLOCK(dst))
		SDL_UnlockSurface(dst);
}

#define PIXEL_P(s, x, y, byte_pp) \
	((s)->pixels + (y) * (s)->pitch + (x) * (byte_pp))
#define INDEXED_PIXEL_P(s, x, y) PIXEL_P(s, x, y, 1)
#define DIRECT_PIXEL_P(s, x, y) PIXEL_P(s, x, y, 3)

#define indexed_foreach_row2(src_row, dst_row, src, src_r, dst, dst_p, ...) \
	for (int ifer2_row = 0; ifer2_row < (src_r)->h; ifer2_row++) { \
		uint8_t *src_row = INDEXED_PIXEL_P(src, (src_r)->x, (src_r)->y + ifer2_row); \
		uint8_t *dst_row = INDEXED_PIXEL_P(dst, (dst_p)->x, (dst_p)->y + ifer2_row); \
		__VA_ARGS__ \
	}

#define indexed_foreach_px2(src_px, dst_px, src, src_r, dst, dst_p, ...) \
	for (int ifep2_row = 0; ifep2_row < (src_r)->h; ifep2_row++) { \
		uint8_t *src_px = INDEXED_PIXEL_P(src, (src_r)->x, (src_r)->y + ifep2_row); \
		uint8_t *dst_px = INDEXED_PIXEL_P(dst, (dst_p)->x, (dst_p)->y + ifep2_row); \
		for (int ifep2_col = 0; ifep2_col < (src_r)->w; ifep2_col++, src_px++, dst_px++) { \
			__VA_ARGS__ \
		} \
	}

#define indexed_foreach_px(px, dst, dst_r, ...) \
	for (int ifep_row = 0; ifep_row < (dst_r)->h; ifep_row++) { \
		uint8_t *px = INDEXED_PIXEL_P(dst, (dst_r)->x, (dst_r)->y + ifep_row); \
		for (int ifep_col = 0; ifep_col < (dst_r)->w; ifep_col++, px++) { \
			__VA_ARGS__ \
		} \
	}

#define direct_foreach_px2(src_px, dst_px, src, src_r, dst, dst_p, ...) \
	for (int dfep2_row = 0; dfep2_row < (src_r)->h; dfep2_row++) { \
		uint8_t *src_px = DIRECT_PIXEL_P(src, (src_r)->x, (src_r)->y + dfep2_row); \
		uint8_t *dst_px = DIRECT_PIXEL_P(dst, (dst_p)->x, (dst_p)->y + dfep2_row); \
		for (int dfep2_col = 0; dfep2_col < (src_r)->w; dfep2_col++, src_px += 3, dst_px += 3) { \
			__VA_ARGS__ \
		} \
	}

#define direct_foreach_px(px, dst, dst_r, ...) \
	for (int dfep_row = 0; dfep_row < (dst_r)->h; dfep_row++) { \
		uint8_t *px = DIRECT_PIXEL_P(dst, (dst_r)->x, (dst_r)->y + dfep_row); \
		for (int dfep_col = 0; dfep_col < (dst_r)->w; dfep_col++, px += 3) { \
			__VA_ARGS__ \
		} \
	}

static void gfx_indexed_copy(int src_x, int src_y, int w, int h, SDL_Surface *src, int dst_x,
		int dst_y, SDL_Surface *dst)
{
	SDL_Rect src_r = { src_x, src_y, w, h };
	SDL_Point dst_p = { dst_x, dst_y };
	if (!gfx_copy_begin(src, &src_r, dst, &dst_p))
		return;

	indexed_foreach_row2(src_row, dst_row, src, &src_r, dst, &dst_p,
		memcpy(dst_row, src_row, src_r.w);
	);

	gfx_copy_end(src, dst);
}

static void gfx_direct_copy(int src_x, int src_y, int w, int h, SDL_Surface *src, int dst_x,
		int dst_y, SDL_Surface *dst)
{
	SDL_Rect src_r = { src_x, src_y, w, h };
	SDL_Rect dst_r = { dst_x, dst_y, w, h };
	SDL_CALL(SDL_BlitSurface, src, &src_r, dst, &dst_r);
}

void gfx_copy(int src_x, int src_y, int w, int h, unsigned src_i, int dst_x, int dst_y,
		unsigned dst_i)
{
	GFX_LOG("gfx_copy %u(%d,%d) -> %u(%d,%d) @ (%d,%d)",
			src_i, src_x, src_y, dst_i, dst_x, dst_y, w, h);
	SDL_Surface *src = gfx_get_surface(src_i);
	SDL_Surface *dst = gfx_get_surface(dst_i);
	if (game->bpp == 8)
		gfx_indexed_copy(src_x, src_y, w, h, src, dst_x, dst_y, dst);
	else
		gfx_direct_copy(src_x, src_y, w, h, src, dst_x, dst_y, dst);
	gfx_dirty(dst_i, dst_x, dst_y, w, h);
}

void _gfx_indexed_copy_masked(int src_x, int src_y, int w, int h, SDL_Surface *src,
		int dst_x, int dst_y, SDL_Surface *dst, uint8_t mask_color)
{
	SDL_Rect src_r = { src_x, src_y, w, h };
	SDL_Point dst_p = { dst_x, dst_y };
	if (!gfx_copy_begin(src, &src_r, dst, &dst_p))
		return;

	indexed_foreach_px2(src_px, dst_px, src, &src_r, dst, &dst_p,
		if (*src_px != mask_color)
			*dst_px = *src_px;
	);

	gfx_copy_end(src, dst);
}

// copy_masked, but only if dst pixel color is greater than threshold
void gfx_indexed_copy_masked_dst_gt(int src_x, int src_y, int w, int h, unsigned src_i,
		int dst_x, int dst_y, unsigned dst_i, uint8_t mask_color, uint8_t threshold)
{
	GFX_LOG("gfx_indexed_copy_masked_dst_gt[%u,%u] %u(%d,%d) -> %u(%d,%d) @ (%d,%d)", mask_color,
			threshold, src_i, src_x, src_y, dst_i, dst_x, dst_y, w, h);

	SDL_Surface *src = gfx_get_surface(src_i);
	SDL_Surface *dst = gfx_get_surface(dst_i);

	SDL_Rect src_r = { src_x, src_y, w, h };
	SDL_Point dst_p = { dst_x, dst_y };
	if (!gfx_copy_begin(src, &src_r, dst, &dst_p))
		return;

	indexed_foreach_px2(src_px, dst_px, src, &src_r, dst, &dst_p,
		if (*src_px != mask_color && *dst_px > threshold)
			*dst_px = *src_px;
	);

	gfx_copy_end(src, dst);

}

static void gfx_direct_copy_masked(int src_x, int src_y, int w, int h, SDL_Surface *src,
		int dst_x, int dst_y, SDL_Surface *dst, uint32_t mask_color)
{
	SDL_Color mask = gfx_decode_direct(mask_color);
	SDL_Rect src_r = { src_x, src_y, w, h };
	SDL_Rect dst_r = { dst_x, dst_y, w, h };
	SDL_CALL(SDL_SetColorKey, src, SDL_TRUE, SDL_MapRGB(src->format, mask.r, mask.g, mask.b));
	SDL_CALL(SDL_BlitSurface, src, &src_r, dst, &dst_r);
	SDL_CALL(SDL_SetColorKey, src, SDL_FALSE, 0);
}

void gfx_copy_masked(int src_x, int src_y, int w, int h, unsigned src_i, int dst_x,
		int dst_y, unsigned dst_i, uint32_t mask_color)
{
	GFX_LOG("gfx_copy_masked[%u] %u(%d,%d) -> %u(%d,%d) @ (%d,%d)", mask_color,
			src_i, src_x, src_y, dst_i, dst_x, dst_y, w, h);
	SDL_Surface *src = gfx_get_surface(src_i);
	SDL_Surface *dst = gfx_get_surface(dst_i);
	if (game->bpp == 8)
		_gfx_indexed_copy_masked(src_x, src_y, w, h, src, dst_x, dst_y, dst, mask_color);
	else
		gfx_direct_copy_masked(src_x, src_y, w, h, src, dst_x, dst_y, dst, mask_color);
	gfx_dirty(dst_i, dst_x, dst_y, w, h);
}

static void gfx_indexed_copy_swap(int src_x, int src_y, int w, int h, SDL_Surface *src,
		int dst_x, int dst_y, SDL_Surface *dst)
{
	SDL_Rect src_r = { src_x, src_y, w, h };
	SDL_Point dst_p = { dst_x, dst_y };
	if (!gfx_copy_begin(src, &src_r, dst, &dst_p))
		return;

	indexed_foreach_px2(src_px, dst_px, src, &src_r, dst, &dst_p,
		uint8_t tmp = *dst_px;
		*dst_px = *src_px;
		*src_px = tmp;
	);

	gfx_copy_end(src, dst);
}

static void gfx_direct_copy_swap(int src_x, int src_y, int w, int h, SDL_Surface *src,
		int dst_x, int dst_y, SDL_Surface *dst)
{
	SDL_Rect src_r = { src_x, src_y, w, h };
	SDL_Point dst_p = { dst_x, dst_y };
	if (!gfx_copy_begin(src, &src_r, dst, &dst_p))
		return;

	direct_foreach_px2(src_px, dst_px, src, &src_r, dst, &dst_p,
		uint8_t c[GFX_DIRECT_BPP / 8];
		memcpy(c, dst_px, GFX_DIRECT_BPP / 8);
		memcpy(dst_px, src_px, GFX_DIRECT_BPP / 8);
		memcpy(src_px, c, GFX_DIRECT_BPP / 8);
	);

	gfx_copy_end(src, dst);
}

void gfx_copy_swap(int src_x, int src_y, int w, int h, unsigned src_i, int dst_x,
		int dst_y, unsigned dst_i)
{
	GFX_LOG("gfx_copy_swap %u(%d,%d) -> %u(%d,%d) @ (%d,%d)",
			src_i, src_x, src_y, dst_i, dst_x, dst_y, w, h);
	SDL_Surface *src = gfx_get_surface(src_i);
	SDL_Surface *dst = gfx_get_surface(dst_i);
	if (game->bpp == 8)
		gfx_indexed_copy_swap(src_x, src_y, w, h, src, dst_x, dst_y, dst);
	else
		gfx_direct_copy_swap(src_x, src_y, w, h, src, dst_x, dst_y, dst);
	gfx_dirty(src_i, src_x, src_y, w, h);
	gfx_dirty(dst_i, dst_x, dst_y, w, h);
}

static void gfx_indexed_compose(int fg_x, int fg_y, int w, int h, SDL_Surface *fg, int bg_x,
		int bg_y, SDL_Surface *bg, int dst_x, int dst_y, SDL_Surface *dst,
		uint8_t mask_color)
{
	gfx_indexed_copy(bg_x, bg_y, w, h, bg, dst_x, dst_y, dst);
	_gfx_indexed_copy_masked(fg_x, fg_y, w, h, fg, dst_x, dst_y, dst, mask_color);
}

static void gfx_direct_compose(int fg_x, int fg_y, int w, int h, SDL_Surface *fg, int bg_x,
		int bg_y, SDL_Surface *bg, int dst_x, int dst_y, SDL_Surface *dst,
		uint16_t mask_color)
{
	gfx_direct_copy(bg_x, bg_y, w, h, bg, dst_x, dst_y, dst);
	gfx_direct_copy_masked(fg_x, fg_y, w, h, fg, dst_x, dst_y, dst, mask_color);
}

void gfx_compose(int fg_x, int fg_y, int w, int h, unsigned fg_i, int bg_x, int bg_y,
		unsigned bg_i, int dst_x, int dst_y, unsigned dst_i, uint16_t mask_color)
{
	GFX_LOG("gfx_compose[%u] %u(%d,%d) + %u(%d,%d) -> %u(%d,%d) @ (%d,%d)", mask_color,
			fg_i, fg_x, fg_y, bg_i, bg_x, bg_y, dst_i, dst_x, dst_y, w, h);
	SDL_Surface *fg = gfx_get_surface(fg_i);
	SDL_Surface *bg = gfx_get_surface(bg_i);
	SDL_Surface *dst = gfx_get_surface(dst_i);
	if (game->bpp == 8)
		gfx_indexed_compose(fg_x, fg_y, w, h, fg, bg_x, bg_y, bg, dst_x, dst_y, dst,
				mask_color);
	else
		gfx_direct_compose(fg_x, fg_y, w, h, fg, bg_x, bg_y, bg, dst_x, dst_y, dst,
				mask_color);
	gfx_dirty(dst_i, dst_x, dst_y, w, h);
}

void gfx_blend(int src_x, int src_y, int w, int h, unsigned src_i, int dst_x, int dst_y,
		unsigned dst_i, uint8_t alpha)
{
	GFX_LOG("gfx_blend %u(%d,%d) -> %u(%d,%d) @ (%d,%d) @ %u",
			src_i, src_x, src_y, dst_i, dst_x, dst_y, w, h, alpha);
	if (game->bpp == 8)
		VM_ERROR("Invalid bpp for gfx_blend");

	SDL_Surface *src = gfx_get_surface(src_i);
	SDL_Surface *dst = gfx_get_surface(dst_i);
	SDL_Rect src_r = { src_x, src_y, w, h };
	SDL_Rect dst_r = { dst_x, dst_y, w, h };

	SDL_CALL(SDL_SetSurfaceBlendMode, src, SDL_BLENDMODE_BLEND);
	SDL_CALL(SDL_SetSurfaceAlphaMod, src, alpha);
	SDL_CALL(SDL_BlitSurface, src, &src_r, dst, &dst_r);
	SDL_CALL(SDL_SetSurfaceAlphaMod, src, 255);
	SDL_CALL(SDL_SetSurfaceBlendMode, src, SDL_BLENDMODE_NONE);

	gfx_dirty(dst_i, dst_x, dst_y, w, h);
}

_Static_assert(GFX_DIRECT_FORMAT == SDL_PIXELFORMAT_RGB24);
static void alpha_blend_to(uint8_t *bg, uint8_t *fg, uint8_t *dst, uint8_t alpha)
{
	uint32_t a = (uint32_t)alpha + 1;
	uint32_t inv_a = 256 - (uint32_t)alpha;
	dst[0] = (uint8_t)((a * fg[0] + inv_a * bg[0]) >> 8);
	dst[1] = (uint8_t)((a * fg[1] + inv_a * bg[1]) >> 8);
	dst[2] = (uint8_t)((a * fg[2] + inv_a * bg[2]) >> 8);
}

static void alpha_blend(uint8_t *bg, uint8_t *fg, uint8_t alpha)
{
	alpha_blend_to(bg, fg, bg, alpha);
}

void gfx_blend_masked(int src_x, int src_y, int w, int h, unsigned src_i, int dst_x,
		int dst_y, unsigned dst_i, uint8_t *mask)
{
	GFX_LOG("gfx_blend_masked %u(%d,%d) -> %u(%d,%d) @ (%d,%d)",
			src_i, src_x, src_y, dst_i, dst_x, dst_y, w, h);
	if (game->bpp == 8)
		VM_ERROR("Invalid bpp for gfx_blend_masked");
	SDL_Surface *src = gfx_get_surface(src_i);
	SDL_Surface *dst = gfx_get_surface(dst_i);
	SDL_Rect src_r = { src_x, src_y, w, h };
	SDL_Point dst_p = { dst_x, dst_y };
	// FIXME: mask pointer not adjusted here
	if (!gfx_copy_begin(src, &src_r, dst, &dst_p))
		return;

	direct_foreach_px2(src_px, dst_px, src, &src_r, dst, &dst_p,
		// FIXME: handle all mask types
		if (*mask == 0) {
			// nothing
		} else if (*mask > 15) {
			memcpy(dst_px, src_px, GFX_DIRECT_BPP / 8);
		} else {
			alpha_blend(dst_px, src_px, *mask * 16 - 8);
		}
		mask++;
	);

	gfx_copy_end(src, dst);
	gfx_dirty(dst_i, dst_x, dst_y, w, h);
}

void gfx_blend_with_mask_color_to(int a_x, int a_y, int w, int h, unsigned a_i, int b_x,
		int b_y, unsigned b_i, int dst_x, int dst_y, unsigned dst_i, int mask_w,
		int mask_h, uint8_t *mask)
{
	GFX_LOG("gfx_blend_with_mask_color_to %u(%d,%d) + %u(%d,%d) -> %u(%d,%d) @ (%d,%d)",
			a_i, a_x, a_y, b_i, b_x, b_y, dst_i, dst_x, dst_y, w, h);
	if (unlikely(w <= 0 || h <= 0 || mask_w <= 0 || mask_h <= 0 || !mask))
		return;
	SDL_Surface *a = gfx_get_surface(a_i);
	SDL_Surface *b = gfx_get_surface(b_i);
	SDL_Surface *dst = gfx_get_surface(dst_i);
	if (unlikely(a_x < 0 || a_y < 0 || a_x + w > a->w || a_y + h > a->h))
		return;
	if (unlikely(a_x + w > mask_w || a_y + h > mask_h))
		return;
	if (unlikely(b_x < 0 || b_y < 0 || b_x + w > b->w || b_y + h > b->h))
		return;
	if (unlikely(dst_x < 0 || dst_y < 0 || dst_x + w > dst->w || dst_y + h > dst->h))
		return;

	if (SDL_MUSTLOCK(a))
		SDL_CALL(SDL_LockSurface, a);
	if (SDL_MUSTLOCK(b))
		SDL_CALL(SDL_LockSurface, b);
	if (SDL_MUSTLOCK(dst))
		SDL_CALL(SDL_LockSurface, dst);

	for (int row = 0; row < h; row++) {
		uint8_t *src_px = DIRECT_PIXEL_P(a, a_x, a_y + row);
		uint8_t *new_px = DIRECT_PIXEL_P(b, b_x, b_y + row);
		uint8_t *dst_px = DIRECT_PIXEL_P(dst, dst_x, dst_y + row);
		uint8_t *mask_px = mask + (a_y + row) * mask_w + a_x;
		for (int col = 0; col < w; col++, src_px += 3, new_px += 3, dst_px += 3, mask_px++) {
			// FIXME: handle all mask types
			if (*mask_px == 0) {
				memcpy(dst_px, src_px, GFX_DIRECT_BPP / 8);
			} else if (*mask_px > 7) {
				memcpy(dst_px, new_px, GFX_DIRECT_BPP / 8);
			} else {
				alpha_blend_to(src_px, new_px, dst_px, *mask_px * 32 - 16);
			}
		}
	}

	if (SDL_MUSTLOCK(a))
		SDL_UnlockSurface(a);
	if (SDL_MUSTLOCK(b))
		SDL_UnlockSurface(b);
	if (SDL_MUSTLOCK(dst))
		SDL_UnlockSurface(dst);
	gfx_dirty(dst_i, dst_x, dst_y, w, h);
}

void gfx_invert_colors(int x, int y, int w, int h, unsigned i)
{
	GFX_LOG("gfx_invert_colors %u(%d,%d) @ (%d,%d)", i, x, y, w, h);
	if (game->bpp != 8)
		VM_ERROR("Invalid bpp for gfx_invert_colors");
	SDL_Surface *s = gfx_get_surface(i);
	SDL_Rect r = { x, y, w, h };
	if (!gfx_fill_begin(s, &r))
		return;

	indexed_foreach_px(p, s, &r,
		*p ^= 0xf;
	);

	gfx_fill_end(s);
	gfx_dirty(i, x, y, w, h);
}

static void gfx_indexed_fill(int x, int y, int w, int h, SDL_Surface *dst, uint8_t c)
{
	SDL_Rect rect = { x, y, w, h };
	SDL_CALL(SDL_FillRect, dst, &rect, c);
}

static void gfx_direct_fill(int x, int y, int w, int h, SDL_Surface *dst, uint32_t color)
{
	SDL_Color c = gfx_decode_direct(color);
	SDL_Rect rect = { x, y, w, h };
	SDL_CALL(SDL_FillRect, dst, &rect, SDL_MapRGB(dst->format, c.r, c.g, c.b));
}

void gfx_fill(int x, int y, int w, int h, unsigned i, uint32_t c)
{
	GFX_LOG("gfx_fill[%u] %u(%d,%d) @ (%d,%d)", c, i, x, y, w, h);
	SDL_Surface *dst = gfx_get_surface(i);
	if (game->bpp == 8)
		gfx_indexed_fill(x, y, w, h, dst, c);
	else
		gfx_direct_fill(x, y, w, h, dst, c);
	gfx_dirty(i, x, y, w, h);
}

static void gfx_indexed_swap_colors(SDL_Rect r, SDL_Surface *dst, uint8_t c1,
		uint8_t c2)
{
	if (!gfx_fill_begin(dst, &r))
		return;

	indexed_foreach_px(p, dst, &r,
		if (*p == c1)
			*p = c2;
		else if (*p == c2)
			*p = c1;
	);

	gfx_fill_end(dst);
}

// XXX: we assume pixel format is RGB24
//      this must change if alpha channel is needed in the future
_Static_assert(GFX_DIRECT_FORMAT == SDL_PIXELFORMAT_RGB24);
static uint32_t gfx_direct_get_pixel(uint8_t *p)
{
	if (SDL_BYTEORDER == SDL_BIG_ENDIAN)
		return (p[0] << 16) | (p[1] << 8) | p[2];
	else
		return p[0] | (p[1] << 8) | (p[2] << 16);
}

static void gfx_direct_set_pixel(uint8_t *dst, uint32_t c)
{
	dst[0] = c & 0xff;
	dst[1] = (c >> 8) & 0xff;
	dst[2] = (c >> 16) & 0xff;
}

static void gfx_direct_swap_colors(SDL_Rect r, SDL_Surface *dst, uint32_t _c1,
		uint32_t _c2)
{
	if (!gfx_fill_begin(dst, &r))
		return;

	// transcode color to RGB24
	SDL_Color color1 = gfx_decode_direct(_c1);
	SDL_Color color2 = gfx_decode_direct(_c2);
	uint32_t c1 = color1.r | (color1.g << 8) | (color1.b << 16);
	uint32_t c2 = color2.r | (color2.g << 8) | (color2.b << 16);

	direct_foreach_px(p, dst, &r,
		uint32_t c = gfx_direct_get_pixel(p);
		if (c == c2)
			gfx_direct_set_pixel(p, c1);
		else
			gfx_direct_set_pixel(p, c2);
	);

	gfx_fill_end(dst);
}

void gfx_swap_colors(int x, int y, int w, int h, unsigned i, uint32_t c1, uint32_t c2)
{
	GFX_LOG("gfx_swap_colors[%u,%u] %u(%d,%d) @ (%d,%d)", c1, c2, i, x, y, w, h);
	SDL_Surface *s = gfx_get_surface(i);
	SDL_Rect r = { x, y, w, h };
	if (game->bpp == 8)
		gfx_indexed_swap_colors(r, s, c1, c2);
	else
		gfx_direct_swap_colors(r, s, c1, c2);
	gfx_dirty(i, x, y, w, h);
}

void gfx_blend_fill(int x, int y, int w, int h, unsigned i, uint32_t c, uint8_t rate)
{
	GFX_LOG("gfx_blend_fill[%u,%u] %u(%d,%d) @ (%d,%d)", c, rate, i, x, y, w, h);
	SDL_Surface *s = gfx_get_surface(i);
	SDL_Rect r = { x, y, w, h };
	if (game->bpp == 8)
		VM_ERROR("Invalid bpp for gfx_blend_fill");

	if (!gfx_fill_begin(s, &r))
		return;

	uint32_t a = (uint32_t)rate + 1;
	uint32_t inv_a = 256 - (uint32_t)rate;
	SDL_Color color = gfx_decode_direct(c);
	uint32_t cr = (uint32_t)color.r * a;
	uint32_t cg = (uint32_t)color.g * a;
	uint32_t cb = (uint32_t)color.b * a;
	direct_foreach_px(p, s, &r,
		p[0] = (uint8_t)((cr + inv_a * p[0]) >> 8);
		p[1] = (uint8_t)((cg + inv_a * p[1]) >> 8);
		p[2] = (uint8_t)((cb + inv_a * p[2]) >> 8);
	);

	gfx_fill_end(s);
	gfx_dirty(i, x, y, w, h);
}

static void gfx_indexed_draw_cg(SDL_Surface *s, struct cg *cg)
{
	unsigned screen_w = s->w;
	unsigned screen_h = s->h;
	unsigned cg_x = cg->metrics.x;
	unsigned cg_y = cg->metrics.y;
	unsigned cg_w = cg->metrics.w;
	unsigned cg_h = cg->metrics.h;
	if (unlikely(cg_x >= screen_w || cg_y >= screen_h)) {
		WARNING("CG origin (%u,%u) outside surface (%u,%u)", cg_x, cg_y, screen_w, screen_h);
		return;
	}
	unsigned copy_w = cg_w;
	unsigned copy_h = cg_h;
	if (unlikely(cg_x + copy_w > screen_w)) {
		WARNING("CG width (%u+%u) exceeds surface width (%u); clipping", cg_x, copy_w, screen_w);
		copy_w = screen_w - cg_x;
	}
	if (unlikely(cg_y + copy_h > screen_h)) {
		WARNING("CG height (%u+%u) exceeds surface height (%u); clipping", cg_y, copy_h, screen_h);
		copy_h = screen_h - cg_y;
	}

	uint8_t *base = (uint8_t*)s->pixels + (size_t)cg_y * s->pitch + cg_x;
	for (unsigned row = 0; row < copy_h; row++) {
		uint8_t *dst = base + (size_t)row * s->pitch;
		uint8_t *src = cg->pixels + (size_t)row * cg_w;
		memcpy(dst, src, copy_w);
	}
}

static void gfx_direct_draw_cg_at(struct gfx_surface *dst_surf, struct cg *cg,
		int dst_x, int dst_y)
{
	SDL_Surface *dst = dst_surf->s;
	if (!dst || dst->w <= 0 || dst->h <= 0 || cg->metrics.w == 0 || cg->metrics.h == 0
			|| cg->metrics.w > INT_MAX || cg->metrics.h > INT_MAX)
		return;

	int64_t sx = 0, sy = 0;
	int64_t dx = dst_x, dy = dst_y;
	int64_t w = cg->metrics.w;
	int64_t h = cg->metrics.h;
	if (dx < 0) { sx -= dx; w += dx; dx = 0; }
	if (dy < 0) { sy -= dy; h += dy; dy = 0; }
	if (w <= 0 || h <= 0 || dx >= dst->w || dy >= dst->h)
		return;
	if (dx + w > dst->w) w = (int64_t)dst->w - dx;
	if (dy + h > dst->h) h = (int64_t)dst->h - dy;
	if (w <= 0 || h <= 0)
		return;

	int src_x = (int)sx, src_y = (int)sy;
	int x = (int)dx, y = (int)dy;
	int cw = (int)w, ch = (int)h;

	if (dst_surf->alpha) {
		if (SDL_MUSTLOCK(dst))
			SDL_CALL(SDL_LockSurface, dst);
		bool has_a = cg->metrics.has_alpha;
		for (int row = 0; row < ch; row++) {
			const uint8_t *src = cg->pixels + ((size_t)(src_y + row) * cg->metrics.w + (size_t)src_x) * 4;
			uint8_t *rgb = (uint8_t*)dst->pixels + (size_t)(y + row) * dst->pitch + (size_t)x * 3;
			uint8_t *alp = dst_surf->alpha + (size_t)(y + row) * dst->w + (size_t)x;
			for (int col = 0; col < cw; col++, src += 4, rgb += 3) {
				rgb[0] = src[0];
				rgb[1] = src[1];
				rgb[2] = src[2];
				alp[col] = has_a ? src[3] : 0xff;
			}
		}
		if (SDL_MUSTLOCK(dst))
			SDL_UnlockSurface(dst);
		return;
	}
	SDL_Surface *src;
	SDL_CTOR(SDL_CreateRGBSurfaceWithFormatFrom, src, cg->pixels, cg->metrics.w,
			cg->metrics.h, 32, cg->metrics.w * 4, SDL_PIXELFORMAT_RGBA32);
	SDL_Rect src_r = { src_x, src_y, cw, ch };
	SDL_Rect dst_r = { x, y, cw, ch };
	SDL_CALL(SDL_BlitSurface, src, &src_r, dst, &dst_r);
	SDL_FreeSurface(src);
}

static void gfx_direct_draw_cg(SDL_Surface *dst, struct cg *cg)
{
	SDL_Surface *src;
	SDL_CTOR(SDL_CreateRGBSurfaceWithFormatFrom, src, cg->pixels, cg->metrics.w,
			cg->metrics.h, 32, cg->metrics.w * 4, SDL_PIXELFORMAT_RGBA32);
	SDL_Rect dst_r = { cg->metrics.x, cg->metrics.y, cg->metrics.w, cg->metrics.h };
	SDL_CALL(SDL_BlitSurface, src, NULL, dst, &dst_r);
	SDL_FreeSurface(src);
}

static uint8_t  g_rgb555_pal_lut[32768];
static uint64_t g_rgb555_pal_valid[32768 / 64];
static SDL_Color g_rgb555_pal_snap[256];
static bool g_rgb555_pal_ready = false;

static void gfx_direct_to_indexed_draw_cg(SDL_Surface *s, struct cg *cg)
{
	unsigned screen_w = s->w;
	unsigned screen_h = s->h;
	unsigned cg_x = cg->metrics.x;
	unsigned cg_y = cg->metrics.y;
	unsigned cg_w = cg->metrics.w;
	unsigned cg_h = cg->metrics.h;
	if (unlikely(cg_x >= screen_w || cg_y >= screen_h))
		return;
	unsigned copy_w = (cg_x + cg_w > screen_w) ? (screen_w - cg_x) : cg_w;
	unsigned copy_h = (cg_y + cg_h > screen_h) ? (screen_h - cg_y) : cg_h;

	if (!g_rgb555_pal_ready || memcmp(g_rgb555_pal_snap, gfx.palette, sizeof(g_rgb555_pal_snap)) != 0) {
		memcpy(g_rgb555_pal_snap, gfx.palette, sizeof(g_rgb555_pal_snap));
		memset(g_rgb555_pal_valid, 0, sizeof(g_rgb555_pal_valid));
		g_rgb555_pal_ready = true;
	}

	uint8_t *base = (uint8_t*)s->pixels + (size_t)cg_y * s->pitch + cg_x;
	for (unsigned row = 0; row < copy_h; row++) {
		uint8_t *dst = base + (size_t)row * s->pitch;
		const uint8_t *src = cg->pixels + (size_t)row * cg_w * 4;
		for (unsigned col = 0; col < copy_w; col++, src += 4) {
			unsigned r5 = src[0] >> 3;
			unsigned g5 = src[1] >> 3;
			unsigned b5 = src[2] >> 3;
			unsigned key = (r5 << 10) | (g5 << 5) | b5;
			uint64_t bit = 1ULL << (key & 63u);
			if (unlikely(!(g_rgb555_pal_valid[key >> 6] & bit))) {
				int qr = (int)((r5 << 3) | (r5 >> 2));
				int qg = (int)((g5 << 3) | (g5 >> 2));
				int qb = (int)((b5 << 3) | (b5 >> 2));
				uint8_t best = 0;
				int best_dist = 0x7fffffff;
				for (int p = 0; p < 256; p++) {
					int dr = qr - (int)gfx.palette[p].r;
					int dg = qg - (int)gfx.palette[p].g;
					int db = qb - (int)gfx.palette[p].b;
					int d = dr * dr + dg * dg + db * db;
					if (d < best_dist) {
						best_dist = d;
						best = (uint8_t)p;
						if (d == 0)
							break;
					}
				}
				g_rgb555_pal_lut[key] = best;
				g_rgb555_pal_valid[key >> 6] |= bit;
			}
			dst[col] = g_rgb555_pal_lut[key];
		}
	}
}

void gfx_draw_cg_at(unsigned i, struct cg *cg, int dst_x, int dst_y)
{
	if (unlikely(!cg || !cg->pixels))
		return;
	if (unlikely(i >= GFX_NR_SURFACES || !gfx.surface[i].s))
		i = 0;
	GFX_LOG("gfx_draw_cg_at[%u] (%d,%d,%u,%u)", i, dst_x, dst_y,
			cg->metrics.w, cg->metrics.h);
	SDL_Surface *s = gfx_get_surface(i);

	if (game->bpp == 8) {
		struct cg tmp = *cg;
		tmp.metrics.x = dst_x < 0 ? 0 : (unsigned)dst_x;
		tmp.metrics.y = dst_y < 0 ? 0 : (unsigned)dst_y;
		if (SDL_MUSTLOCK(s))
			SDL_CALL(SDL_LockSurface, s);
		if (!cg->palette) {
			WARNING("Drawing direct-color CG to indexed surface; quantizing to palette");
			gfx_direct_to_indexed_draw_cg(s, &tmp);
		} else {
			gfx_indexed_draw_cg(s, &tmp);
		}
		if (SDL_MUSTLOCK(s))
			SDL_UnlockSurface(s);
	} else {
		if (cg->palette) {
			WARNING("Drawing indexed CG to direct-color surface; depalettizing");
			struct cg *rgba = cg_depalettize_copy(cg);
			gfx_direct_draw_cg_at(&gfx.surface[i], rgba, dst_x, dst_y);
			cg_free(rgba);
		} else {
			gfx_direct_draw_cg_at(&gfx.surface[i], cg, dst_x, dst_y);
		}
	}

	gfx_dirty(i, dst_x, dst_y, cg->metrics.w, cg->metrics.h);
}

void gfx_draw_cg(unsigned i, struct cg *cg)
{
	if (unlikely(!cg || !cg->pixels))
		return;
	gfx_draw_cg_at(i, cg, (int)cg->metrics.x, (int)cg->metrics.y);
}

static inline uint32_t gfx_div255_u(uint32_t x)
{
	uint32_t t = x + 128u;
	return (t + (t >> 8)) >> 8;
}

// Blend src_i onto dst_i through an alpha plane laid out like src_i.
static void gfx_copy_alpha_blend(int src_x, int src_y, int w, int h, unsigned src_i,
		const uint8_t *src_alpha, int dst_x, int dst_y, unsigned dst_i)
{
	struct gfx_surface *ss = &gfx.surface[src_i];
	struct gfx_surface *ds = &gfx.surface[dst_i];
	if (unlikely(ss->s->format->BytesPerPixel != 3 || ds->s->format->BytesPerPixel != 3))
		return;
	SDL_Rect src_r = { src_x, src_y, w, h };
	SDL_Point dst_p = { dst_x, dst_y };
	if (!gfx_copy_begin(ss->s, &src_r, ds->s, &dst_p))
		return;
	for (int row = 0; row < src_r.h; row++) {
		const uint8_t *sp = (const uint8_t*)ss->s->pixels + (size_t)(src_r.y + row) * ss->s->pitch + src_r.x * 3;
		const uint8_t *sa = src_alpha + (size_t)(src_r.y + row) * ss->s->w + src_r.x;
		uint8_t *dp = (uint8_t*)ds->s->pixels + (size_t)(dst_p.y + row) * ds->s->pitch + dst_p.x * 3;
		uint8_t *da = ds->alpha ? (ds->alpha + (size_t)(dst_p.y + row) * ds->s->w + dst_p.x) : NULL;
		for (int col = 0; col < src_r.w; col++, sp += 3, dp += 3) {
			uint8_t a = sa[col];
			if (a == 0)
				continue;
			if (a == 255) {
				dp[0] = sp[0];
				dp[1] = sp[1];
				dp[2] = sp[2];
				if (da) da[col] = 255;
			} else {
				uint32_t inv = 255u - a;
				dp[0] = (uint8_t)gfx_div255_u(sp[0] * (uint32_t)a + dp[0] * inv);
				dp[1] = (uint8_t)gfx_div255_u(sp[1] * (uint32_t)a + dp[1] * inv);
				dp[2] = (uint8_t)gfx_div255_u(sp[2] * (uint32_t)a + dp[2] * inv);
				if (da) {
					uint32_t oa = a + gfx_div255_u(da[col] * inv);
					da[col] = oa > 255u ? 255u : (uint8_t)oa;
				}
			}
		}
	}
	gfx_copy_end(ss->s, ds->s);
	gfx_dirty(dst_i, dst_p.x, dst_p.y, src_r.w, src_r.h);
}

void gfx_copy_alpha(int src_x, int src_y, int w, int h, unsigned src_i, int dst_x,
		int dst_y, unsigned dst_i)
{
	if (unlikely(src_i >= GFX_NR_SURFACES || dst_i >= GFX_NR_SURFACES))
		return;
	struct gfx_surface *ss = &gfx.surface[src_i];
	struct gfx_surface *ds = &gfx.surface[dst_i];
	if (unlikely(!ss->s || !ds->s))
		return;
	if (!ss->alpha) {
		gfx_copy(src_x, src_y, w, h, src_i, dst_x, dst_y, dst_i);
		return;
	}
	gfx_copy_alpha_blend(src_x, src_y, w, h, src_i, ss->alpha, dst_x, dst_y, dst_i);
}

void gfx_copy_alpha_plane(int src_x, int src_y, int w, int h, unsigned src_i,
		const uint8_t *alpha, int dst_x, int dst_y, unsigned dst_i)
{
	if (unlikely(src_i >= GFX_NR_SURFACES || dst_i >= GFX_NR_SURFACES || !alpha))
		return;
	if (unlikely(!gfx.surface[src_i].s || !gfx.surface[dst_i].s))
		return;
	gfx_copy_alpha_blend(src_x, src_y, w, h, src_i, alpha, dst_x, dst_y, dst_i);
}

void gfx_copy_with_alpha(int src_x, int src_y, int w, int h, unsigned src_i, int dst_x,
		int dst_y, unsigned dst_i)
{
	if (unlikely(src_i >= GFX_NR_SURFACES || dst_i >= GFX_NR_SURFACES))
		return;
	struct gfx_surface *ss = &gfx.surface[src_i];
	struct gfx_surface *ds = &gfx.surface[dst_i];
	if (unlikely(!ss->s || !ds->s))
		return;
	gfx_copy(src_x, src_y, w, h, src_i, dst_x, dst_y, dst_i);
	if (!ss->alpha || !ds->alpha)
		return;
	SDL_Rect src_r = { src_x, src_y, w, h };
	SDL_Point dst_p = { dst_x, dst_y };
	if (!gfx_copy_clip(ss->s, &src_r, ds->s, &dst_p))
		return;
	for (int row = 0; row < src_r.h; row++) {
		const uint8_t *sa = ss->alpha + (size_t)(src_r.y + row) * ss->s->w + src_r.x;
		uint8_t *da = ds->alpha + (size_t)(dst_p.y + row) * ds->s->w + dst_p.x;
		memmove(da, sa, (size_t)src_r.w);
	}
}

void gfx_copy_masked_with_alpha(int src_x, int src_y, int w, int h, unsigned src_i,
		int dst_x, int dst_y, unsigned dst_i, uint32_t mask_color)
{
	if (unlikely(src_i >= GFX_NR_SURFACES || dst_i >= GFX_NR_SURFACES))
		return;
	struct gfx_surface *ss = &gfx.surface[src_i];
	struct gfx_surface *ds = &gfx.surface[dst_i];
	if (unlikely(!ss->s || !ds->s))
		return;
	SDL_Rect src_r = { src_x, src_y, w, h };
	SDL_Point dst_p = { dst_x, dst_y };
	if (!gfx_copy_begin(ss->s, &src_r, ds->s, &dst_p))
		return;
	SDL_Color mask = gfx_decode_direct(mask_color);
	for (int row = 0; row < src_r.h; row++) {
		const uint8_t *sp = (const uint8_t*)ss->s->pixels + (size_t)(src_r.y + row) * ss->s->pitch + src_r.x * 3;
		const uint8_t *sa = ss->alpha ? (ss->alpha + (size_t)(src_r.y + row) * ss->s->w + src_r.x) : NULL;
		uint8_t *dp = (uint8_t*)ds->s->pixels + (size_t)(dst_p.y + row) * ds->s->pitch + dst_p.x * 3;
		uint8_t *da = ds->alpha ? (ds->alpha + (size_t)(dst_p.y + row) * ds->s->w + dst_p.x) : NULL;
		for (int col = 0; col < src_r.w; col++, sp += 3, dp += 3) {
			if (sp[0] == mask.r && sp[1] == mask.g && sp[2] == mask.b)
				continue;
			dp[0] = sp[0];
			dp[1] = sp[1];
			dp[2] = sp[2];
			if (da)
				da[col] = sa ? sa[col] : 0xff;
		}
	}
	gfx_copy_end(ss->s, ds->s);
	gfx_dirty(dst_i, dst_p.x, dst_p.y, src_r.w, src_r.h);
}

void gfx_alpha_fill(int x, int y, int w, int h, unsigned i, uint8_t a)
{
	if (unlikely(i >= GFX_NR_SURFACES || !gfx.surface[i].s || !gfx.surface[i].alpha))
		return;
	SDL_Rect r = { x, y, w, h };
	if (!gfx_fill_clip(gfx.surface[i].s, &r))
		return;
	for (int row = 0; row < r.h; row++) {
		memset(gfx.surface[i].alpha + (size_t)(r.y + row) * gfx.surface[i].s->w + r.x, a, (size_t)r.w);
	}
}

void gfx_fill_clear_alpha(int x, int y, int w, int h, unsigned i, uint32_t c)
{
	gfx_fill(x, y, w, h, i, c);
	gfx_alpha_fill(x, y, w, h, i, 0x00);
}

void gfx_direct_crossfade(unsigned from_i, unsigned to_i, unsigned dst_i, uint8_t alpha)
{
	if (unlikely(from_i >= GFX_NR_SURFACES || to_i >= GFX_NR_SURFACES || dst_i >= GFX_NR_SURFACES))
		return;
	SDL_Surface *fs = gfx.surface[from_i].s;
	SDL_Surface *ts = gfx.surface[to_i].s;
	SDL_Surface *ds = gfx.surface[dst_i].s;
	if (unlikely(!fs || !ts || !ds))
		return;
	int w = min(min(fs->w, ts->w), ds->w);
	int h = min(min(fs->h, ts->h), ds->h);
	if (w <= 0 || h <= 0)
		return;
	if (SDL_MUSTLOCK(fs)) SDL_CALL(SDL_LockSurface, fs);
	if (SDL_MUSTLOCK(ts)) SDL_CALL(SDL_LockSurface, ts);
	if (SDL_MUSTLOCK(ds)) SDL_CALL(SDL_LockSurface, ds);
	uint32_t a = alpha;
	uint32_t inv = 255u - a;
	for (int row = 0; row < h; row++) {
		const uint8_t *fp = (const uint8_t*)fs->pixels + (size_t)row * fs->pitch;
		const uint8_t *tp = (const uint8_t*)ts->pixels + (size_t)row * ts->pitch;
		uint8_t *dp = (uint8_t*)ds->pixels + (size_t)row * ds->pitch;
		size_t nbytes = (size_t)w * 3;
		for (size_t k = 0; k < nbytes; k++) {
			dp[k] = (uint8_t)gfx_div255_u(tp[k] * a + fp[k] * inv);
		}
	}
	if (SDL_MUSTLOCK(ds)) SDL_UnlockSurface(ds);
	if (SDL_MUSTLOCK(ts)) SDL_UnlockSurface(ts);
	if (SDL_MUSTLOCK(fs)) SDL_UnlockSurface(fs);
	gfx_dirty(dst_i, 0, 0, w, h);
}

void gfx_alpha_blit_to_rgba32(int src_x, int src_y, int w, int h, unsigned src_i,
		int dst_x, int dst_y, SDL_Surface *dst_rgba, bool replace)
{
	if (unlikely(!dst_rgba || src_i >= GFX_NR_SURFACES || !gfx.surface[src_i].s))
		return;
	struct gfx_surface *ss = &gfx.surface[src_i];
	SDL_Rect src_r = { src_x, src_y, w, h };
	SDL_Point dst_p = { dst_x, dst_y };
	if (!gfx_copy_clip(ss->s, &src_r, dst_rgba, &dst_p))
		return;
	if (SDL_MUSTLOCK(ss->s)) SDL_CALL(SDL_LockSurface, ss->s);
	if (SDL_MUSTLOCK(dst_rgba)) SDL_CALL(SDL_LockSurface, dst_rgba);
	for (int row = 0; row < src_r.h; row++) {
		const uint8_t *sp = (const uint8_t*)ss->s->pixels + (size_t)(src_r.y + row) * ss->s->pitch + src_r.x * 3;
		const uint8_t *sa = ss->alpha ? (ss->alpha + (size_t)(src_r.y + row) * ss->s->w + src_r.x) : NULL;
		uint8_t *dp = (uint8_t*)dst_rgba->pixels + (size_t)(dst_p.y + row) * dst_rgba->pitch + dst_p.x * 4;
		for (int col = 0; col < src_r.w; col++, sp += 3, dp += 4) {
			uint8_t a = sa ? sa[col] : 0xff;
			if (replace) {
				dp[0] = sp[0];
				dp[1] = sp[1];
				dp[2] = sp[2];
				dp[3] = a;
			} else if (a == 255) {
				dp[0] = sp[0];
				dp[1] = sp[1];
				dp[2] = sp[2];
				dp[3] = 255;
			} else if (a > 0) {
				uint32_t da = dp[3];
				if (da == 0) {
					dp[0] = sp[0];
					dp[1] = sp[1];
					dp[2] = sp[2];
					dp[3] = a;
				} else {
					uint32_t inv = 255u - a;
					uint32_t out_a = a + (da * inv + 127u) / 255u;
					if (out_a > 0) {
						dp[0] = (uint8_t)((sp[0] * (uint32_t)a * 255u + dp[0] * da * inv + out_a * 127u) / (out_a * 255u));
						dp[1] = (uint8_t)((sp[1] * (uint32_t)a * 255u + dp[1] * da * inv + out_a * 127u) / (out_a * 255u));
						dp[2] = (uint8_t)((sp[2] * (uint32_t)a * 255u + dp[2] * da * inv + out_a * 127u) / (out_a * 255u));
						dp[3] = out_a > 255u ? 255u : (uint8_t)out_a;
					}
				}
			}
		}
	}
	if (SDL_MUSTLOCK(dst_rgba)) SDL_UnlockSurface(dst_rgba);
	if (SDL_MUSTLOCK(ss->s)) SDL_UnlockSurface(ss->s);
}

void gfx_masked_blit_to_rgba32(int src_x, int src_y, int w, int h, unsigned src_i,
		int dst_x, int dst_y, SDL_Surface *dst_rgba, uint32_t mask_color)
{
	if (unlikely(!dst_rgba || src_i >= GFX_NR_SURFACES || !gfx.surface[src_i].s))
		return;
	struct gfx_surface *ss = &gfx.surface[src_i];
	SDL_Rect src_r = { src_x, src_y, w, h };
	SDL_Point dst_p = { dst_x, dst_y };
	if (!gfx_copy_clip(ss->s, &src_r, dst_rgba, &dst_p))
		return;
	SDL_Color mask = gfx_decode_direct(mask_color);
	if (SDL_MUSTLOCK(ss->s)) SDL_CALL(SDL_LockSurface, ss->s);
	if (SDL_MUSTLOCK(dst_rgba)) SDL_CALL(SDL_LockSurface, dst_rgba);
	for (int row = 0; row < src_r.h; row++) {
		const uint8_t *sp = (const uint8_t*)ss->s->pixels + (size_t)(src_r.y + row) * ss->s->pitch + src_r.x * 3;
		uint8_t *dp = (uint8_t*)dst_rgba->pixels + (size_t)(dst_p.y + row) * dst_rgba->pitch + dst_p.x * 4;
		for (int col = 0; col < src_r.w; col++, sp += 3, dp += 4) {
			if (sp[0] == mask.r && sp[1] == mask.g && sp[2] == mask.b)
				continue;
			dp[0] = sp[0];
			dp[1] = sp[1];
			dp[2] = sp[2];
			dp[3] = 255;
		}
	}
	if (SDL_MUSTLOCK(dst_rgba)) SDL_UnlockSurface(dst_rgba);
	if (SDL_MUSTLOCK(ss->s)) SDL_UnlockSurface(ss->s);
}
