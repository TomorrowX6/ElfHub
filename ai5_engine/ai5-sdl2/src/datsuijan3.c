/* Copyright (C) 2026 ElfHub Contributors
 *
 * Elf All Stars Datsuijan 3 (エルフオールスターズ脱衣雀3) native subsystems:
 *   - SYS[21] / UTIL[500]: CMesWindow (waku.gcc dialogue box overlay on surf[2])
 *   - SYS[25]: Cached GCC loader / cache invalidator
 *   - SYS[28]: Return to Title / Quit / Config
 *   - SYS[42]: Town Map engine (TOWN.MAP/CCD/OBA/POS/EVE + MAP_PT0x_OBJ.ATL + MAP.A6)
 *   - UTIL[10]: CMahjonggCharSelect (part02.gcc + s_*.gcc + charselect.a6) + CYesNoDlg
 *   - UTIL[11/20/21/22/23/30/51/70/80/90/100/110/1200/1300/1400/1500/10000]
 */

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <SDL.h>

#include "nulib.h"
#include "nulib/little_endian.h"
#include "ai5/arc.h"
#include "ai5/cg.h"
#include "ai5/mes.h"

#include "ai5.h"
#include "ai5_android.h"
#include "asset.h"
#include "audio.h"
#include "cursor.h"
#include "datsuijan3.h"
#include "game.h"
#include "gfx_private.h"
#include "input.h"
#include "memory.h"
#include "sys.h"
#include "vm_private.h"

#define DJ3_VIEW_W 800
#define DJ3_VIEW_H 600

/* ======================== Low-level RGBA32 / Surface Helpers ======================== */

static inline uint8_t *dj3_raw_ptr(uint32_t off, size_t min_sz)
{
	if ((uint64_t)off + min_sz > sizeof(struct memory))
		return NULL;
	return memory_raw + off;
}

static inline void dj3_clamp_blit(int *sx, int *sy, int *w, int *h, int *dx, int *dy,
		int sw, int sh, int dw, int dh)
{
	if (*sx < 0) { *dx -= *sx; *w += *sx; *sx = 0; }
	if (*sy < 0) { *dy -= *sy; *h += *sy; *sy = 0; }
	if (*dx < 0) { *sx -= *dx; *w += *dx; *dx = 0; }
	if (*dy < 0) { *sy -= *dy; *h += *dy; *dy = 0; }
	if (*sx + *w > sw) *w = sw - *sx;
	if (*sy + *h > sh) *h = sh - *sy;
	if (*dx + *w > dw) *w = dw - *dx;
	if (*dy + *h > dh) *h = dh - *dy;
}

/* Alpha-blend a cg (RGBA32) rect onto an RGB24 gfx surface */
static void dj3_blit_cg_alpha_to_surf(const struct cg *cg, int sx, int sy, int w, int h,
		unsigned dst_i, int dx, int dy)
{
	if (!cg || !cg->pixels || dst_i >= GFX_NR_SURFACES || !gfx.surface[dst_i].s)
		return;
	SDL_Surface *ds = gfx.surface[dst_i].s;
	dj3_clamp_blit(&sx, &sy, &w, &h, &dx, &dy,
			(int)cg->metrics.w, (int)cg->metrics.h, ds->w, ds->h);
	if (w <= 0 || h <= 0)
		return;
	if (SDL_MUSTLOCK(ds))
		SDL_LockSurface(ds);
	for (int r = 0; r < h; r++) {
		const uint8_t *sp = cg->pixels + ((size_t)(sy + r) * cg->metrics.w + sx) * 4;
		uint8_t *dp = (uint8_t *)ds->pixels + (size_t)(dy + r) * ds->pitch + dx * 3;
		for (int c = 0; c < w; c++, sp += 4, dp += 3) {
			unsigned a = sp[3];
			if (a == 255) {
				dp[0] = sp[0];
				dp[1] = sp[1];
				dp[2] = sp[2];
			} else if (a > 0) {
				unsigned ia = 255 - a;
				dp[0] = (uint8_t)((sp[0] * a + dp[0] * ia) / 255);
				dp[1] = (uint8_t)((sp[1] * a + dp[1] * ia) / 255);
				dp[2] = (uint8_t)((sp[2] * a + dp[2] * ia) / 255);
			}
		}
	}
	if (SDL_MUSTLOCK(ds))
		SDL_UnlockSurface(ds);
	gfx_dirty(dst_i, dx, dy, w, h);
}

/* Alpha-blend a cg (RGBA32) rect onto an RGBA32 overlay surface */
static void dj3_blit_cg_to_rgba32(const struct cg *cg, int sx, int sy, int w, int h,
		SDL_Surface *ov, int dx, int dy, bool opaque_copy)
{
	if (!cg || !cg->pixels || !ov)
		return;
	dj3_clamp_blit(&sx, &sy, &w, &h, &dx, &dy,
			(int)cg->metrics.w, (int)cg->metrics.h, ov->w, ov->h);
	if (w <= 0 || h <= 0)
		return;
	if (SDL_MUSTLOCK(ov))
		SDL_LockSurface(ov);
	for (int r = 0; r < h; r++) {
		const uint8_t *sp = cg->pixels + ((size_t)(sy + r) * cg->metrics.w + sx) * 4;
		uint8_t *dp = (uint8_t *)ov->pixels + (size_t)(dy + r) * ov->pitch + dx * 4;
		for (int c = 0; c < w; c++, sp += 4, dp += 4) {
			if (opaque_copy) {
				dp[0] = sp[0];
				dp[1] = sp[1];
				dp[2] = sp[2];
				dp[3] = sp[3];
			} else {
				unsigned sa = sp[3];
				if (sa == 255) {
					dp[0] = sp[0];
					dp[1] = sp[1];
					dp[2] = sp[2];
					dp[3] = 255;
				} else if (sa > 0) {
					unsigned da = dp[3];
					unsigned out_a = sa + (da * (255 - sa)) / 255;
					if (out_a > 0) {
						dp[0] = (uint8_t)((sp[0] * sa + dp[0] * da * (255 - sa) / 255) / out_a);
						dp[1] = (uint8_t)((sp[1] * sa + dp[1] * da * (255 - sa) / 255) / out_a);
						dp[2] = (uint8_t)((sp[2] * sa + dp[2] * da * (255 - sa) / 255) / out_a);
						dp[3] = (uint8_t)out_a;
					}
				}
			}
		}
	}
	if (SDL_MUSTLOCK(ov))
		SDL_UnlockSurface(ov);
}

/* Colorkey-blit a cg rect (ignoring #00FF00) onto an RGBA32 overlay surface */
static void dj3_blit_cg_key_to_rgba32(const struct cg *cg, int sx, int sy, int w, int h,
		SDL_Surface *ov, int dx, int dy)
{
	if (!cg || !cg->pixels || !ov)
		return;
	dj3_clamp_blit(&sx, &sy, &w, &h, &dx, &dy,
			(int)cg->metrics.w, (int)cg->metrics.h, ov->w, ov->h);
	if (w <= 0 || h <= 0)
		return;
	if (SDL_MUSTLOCK(ov))
		SDL_LockSurface(ov);
	for (int r = 0; r < h; r++) {
		const uint8_t *sp = cg->pixels + ((size_t)(sy + r) * cg->metrics.w + sx) * 4;
		uint8_t *dp = (uint8_t *)ov->pixels + (size_t)(dy + r) * ov->pitch + dx * 4;
		for (int c = 0; c < w; c++, sp += 4, dp += 4) {
			if (sp[0] == 0 && sp[1] == 255 && sp[2] == 0)
				continue;
			dp[0] = sp[0];
			dp[1] = sp[1];
			dp[2] = sp[2];
			dp[3] = 255;
		}
	}
	if (SDL_MUSTLOCK(ov))
		SDL_UnlockSurface(ov);
}

/* Copy opaque RGB24 from a gfx surface onto an RGBA32 overlay (with alpha=255) */
static void dj3_blit_surf_opaque_to_rgba32(unsigned src_i, int sx, int sy, int w, int h,
		SDL_Surface *ov, int dx, int dy)
{
	if (src_i >= GFX_NR_SURFACES || !gfx.surface[src_i].s || !ov)
		return;
	SDL_Surface *ss = gfx.surface[src_i].s;
	dj3_clamp_blit(&sx, &sy, &w, &h, &dx, &dy, ss->w, ss->h, ov->w, ov->h);
	if (w <= 0 || h <= 0)
		return;
	if (SDL_MUSTLOCK(ss)) SDL_LockSurface(ss);
	if (SDL_MUSTLOCK(ov)) SDL_LockSurface(ov);
	for (int r = 0; r < h; r++) {
		const uint8_t *sp = (const uint8_t *)ss->pixels + (size_t)(sy + r) * ss->pitch + sx * 3;
		uint8_t *dp = (uint8_t *)ov->pixels + (size_t)(dy + r) * ov->pitch + dx * 4;
		for (int c = 0; c < w; c++, sp += 3, dp += 4) {
			dp[0] = sp[0];
			dp[1] = sp[1];
			dp[2] = sp[2];
			dp[3] = 255;
		}
	}
	if (SDL_MUSTLOCK(ov)) SDL_UnlockSurface(ov);
	if (SDL_MUSTLOCK(ss)) SDL_UnlockSurface(ss);
}

static uint16_t dj3_a6_hit_buf(const uint8_t *buf, size_t size, int mx, int my)
{
	if (!buf || size < 10)
		return 0xffff;
	for (size_t off = 0; off + 10 <= size; off += 10) {
		uint16_t id = le_get16(buf, off);
		if (id == 0xffff)
			break;
		int x1 = le_get16(buf, off + 2);
		int y1 = le_get16(buf, off + 4);
		int x2 = le_get16(buf, off + 6);
		int y2 = le_get16(buf, off + 8);
		if (mx >= x1 && mx <= x2 && my >= y1 && my <= y2)
			return id;
	}
	return 0xffff;
}

static bool dj3_a6_find_center(const uint8_t *buf, size_t size, uint16_t target_id,
		int *out_x, int *out_y)
{
	if (!buf || size < 10)
		return false;
	for (size_t off = 0; off + 10 <= size; off += 10) {
		uint16_t id = le_get16(buf, off);
		if (id == 0xffff)
			break;
		if (id == target_id) {
			int x1 = le_get16(buf, off + 2);
			int y1 = le_get16(buf, off + 4);
			int x2 = le_get16(buf, off + 6);
			int y2 = le_get16(buf, off + 8);
			*out_x = x1 + (x2 - x1) / 2;
			*out_y = y1 + (y2 - y1) / 2;
			return true;
		}
	}
	return false;
}

/* ======================== Module 1: CMesWindow (SYS[21] + UTIL[500]) ======================== */

static struct {
	bool visible;
	int btn_state; /* 0=normal, 1=top-left icon lit, 2=bottom-right icon lit */
	struct cg *waku;
	bool waku_tried;
} dj3_meswnd = {0};

static void dj3_meswnd_ensure_waku(void)
{
	if (!dj3_meswnd.waku && !dj3_meswnd.waku_tried) {
		dj3_meswnd.waku_tried = true;
		dj3_meswnd.waku = asset_cg_load("waku.gcc");
	}
}

static void dj3_meswnd_render(void)
{
	if (!dj3_meswnd.visible) {
		if (gfx.overlay[0].s) {
			SDL_Rect r = { 16, 440, 768, 160 };
			SDL_FillRect(gfx.overlay[0].s, &r,
					SDL_MapRGBA(gfx.overlay[0].s->format, 0, 0, 0, 0));
			gfx_dirty(gfx.screen, 16, 440, 768, 160);
		}
		gfx_overlay_disable(0);
		return;
	}

	dj3_meswnd_ensure_waku();

	/* AI5WIN.exe 0x4800e0: if f4[10] == 1, copy surf[2] (0,0,800,160) -> (0,160,800,160) */
	if (mem_get_var4(10) == 1) {
		gfx_copy_with_alpha(0, 0, 800, 160, 2, 0, 160, 2);
	}

	SDL_Surface *ov = gfx_get_overlay(0);
	SDL_Rect box = { 16, 440, 768, 160 };
	SDL_FillRect(ov, &box, SDL_MapRGBA(ov->format, 0, 0, 0, 0));

	int r_col = d2008_ini_get_public("Msg", "Red", 0);
	int g_col = d2008_ini_get_public("Msg", "Green", 0);
	int b_col = d2008_ini_get_public("Msg", "Blue", 0);
	int a_col = d2008_ini_get_public("Msg", "Alpha", 128);
	if (r_col < 0) r_col = 0;
	if (r_col > 255) r_col = 255;
	if (g_col < 0) g_col = 0;
	if (g_col > 255) g_col = 255;
	if (b_col < 0) b_col = 0;
	if (b_col > 255) b_col = 255;
	if (a_col < 0) a_col = 0;
	if (a_col > 255) a_col = 255;

	/* Layer 1: Tinted translucent background masked by waku.gcc bottom half (0, 160, 768, 159) */
	if (dj3_meswnd.waku && dj3_meswnd.waku->pixels) {
		const struct cg *wk = dj3_meswnd.waku;
		if (SDL_MUSTLOCK(ov)) SDL_LockSurface(ov);
		int mh = min(160, (int)wk->metrics.h - 160);
		int mw = min(768, (int)wk->metrics.w);
		for (int row = 0; row < mh; row++) {
			const uint8_t *sp = wk->pixels + ((size_t)(160 + row) * wk->metrics.w) * 4;
			uint8_t *dp = (uint8_t *)ov->pixels + (size_t)(440 + row) * ov->pitch + 16 * 4;
			for (int col = 0; col < mw; col++, sp += 4, dp += 4) {
				unsigned ma = sp[3];
				/* In waku.gcc bottom half, interior is opaque #00FF00 with alpha 255 */
				if (ma > 0) {
					dp[0] = (uint8_t)r_col;
					dp[1] = (uint8_t)g_col;
					dp[2] = (uint8_t)b_col;
					dp[3] = (uint8_t)((a_col * ma) / 255);
				}
			}
		}
		if (SDL_MUSTLOCK(ov)) SDL_UnlockSurface(ov);

		/* Layer 2: waku.gcc border frame (0, 0, 768, 160) -> (16, 440) */
		dj3_blit_cg_to_rgba32(wk, 0, 0, 768, 160, ov, 16, 440, false);

		/* Corner button icons from x=768 (28x28 each, colorkey #00FF00) */
		if (dj3_meswnd.btn_state == 1) {
			dj3_blit_cg_key_to_rgba32(wk, 768, 84, 28, 28, ov, 16 + 0, 440 + 0);
			dj3_blit_cg_key_to_rgba32(wk, 768, 0, 28, 28, ov, 16 + 740, 440 + 132);
		} else if (dj3_meswnd.btn_state == 2) {
			dj3_blit_cg_key_to_rgba32(wk, 768, 56, 28, 28, ov, 16 + 0, 440 + 0);
			dj3_blit_cg_key_to_rgba32(wk, 768, 28, 28, 28, ov, 16 + 740, 440 + 132);
		} else {
			dj3_blit_cg_key_to_rgba32(wk, 768, 56, 28, 28, ov, 16 + 0, 440 + 0);
			dj3_blit_cg_key_to_rgba32(wk, 768, 0, 28, 28, ov, 16 + 740, 440 + 132);
		}
	} else {
		SDL_FillRect(ov, &box, SDL_MapRGBA(ov->format,
				(uint8_t)r_col, (uint8_t)g_col, (uint8_t)b_col, (uint8_t)a_col));
	}

	/* Layer 3: Text from surf[2] (0, 160, 768, 160) -> (16, 440); fallback to y=0 if y=160 empty */
	int text_src_y = 160;
	if (gfx.surface[2].alpha && gfx.surface[2].s && gfx.surface[2].s->h >= 320) {
		bool has_y160 = false;
		const uint8_t *ap = gfx.surface[2].alpha;
		int w2 = gfx.surface[2].s->w;
		for (int row = 160; row < 320 && !has_y160; row += 4) {
			const uint8_t *ar = ap + (size_t)row * w2;
			for (int col = 0; col < 768 && col < w2; col += 4) {
				if (ar[col] > 0) { has_y160 = true; break; }
			}
		}
		if (!has_y160)
			text_src_y = 0;
	}
	gfx_alpha_blit_to_rgba32(0, text_src_y, 768, 160, 2, 16, 440, ov, false);

	gfx_overlay_enable(0);
	gfx_dirty(gfx.screen, 16, 440, 768, 160);
	gfx_update();
}

void dj3_on_surface2_text_dirty(void)
{
	if (dj3_meswnd.visible) {
		dj3_meswnd_render();
	}
}

void dj3_sys_msgbox(struct param_list *params)
{
	if (params->nr_params < 1)
		return;
	uint32_t op = vm_expr_param(params, 0);
	uint32_t win_id = params->nr_params > 1 ? vm_expr_param(params, 1) : 5;
	if (win_id != 5)
		return;
	switch (op) {
	case 0: /* Show */
		dj3_meswnd.visible = true;
		dj3_meswnd_render();
		break;
	case 1: /* Hide */
		dj3_meswnd.visible = false;
		dj3_meswnd_render();
		break;
	case 2: /* Redraw */
		if (dj3_meswnd.visible)
			dj3_meswnd_render();
		break;
	default:
		break;
	}
}

/* ======================== Module 2: CYesNoDlg ======================== */

bool dj3_yesno_dialog(const char *gcc_name)
{
	struct cg *cg = asset_cg_load(gcc_name);
	if (!cg) {
		WARNING("dj3_yesno_dialog: failed to load \"%s\"", gcc_name);
		return true;
	}

	audio_se_play("janse3_34.wav", 0);

	bool prev_ov0 = gfx.overlay[0].enabled;
	SDL_Surface *ov = gfx_get_overlay(1);
	uint32_t clear = SDL_MapRGBA(ov->format, 0, 0, 0, 0);
	SDL_FillRect(ov, NULL, clear);

	/* Dialog rect: (144, 240, 512x120); YES=(160,304)-(368,352), NO=(432,304)-(640,352) */
	const int dlg_x = 144, dlg_y = 240;
	int hover = -1; /* 0=YES, 1=NO, -1=none */
	int pressed = -1;
	bool prev_lmb = input_down(INPUT_ACTIVATE);
	bool prev_rmb = input_down(INPUT_CANCEL);
	bool prev_left = input_down(INPUT_LEFT);
	bool prev_right = input_down(INPUT_RIGHT);
	bool dirty = true;
	bool result = false;

	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);
	prev_lmb = false;
	prev_rmb = false;

	while (!vm_restart_requested()) {
		vm_peek();
		unsigned ux = 0, uy = 0;
		cursor_get_pos(&ux, &uy);
		int mx = (int)ux, my = (int)uy;

		bool left = input_down(INPUT_LEFT);
		bool right = input_down(INPUT_RIGHT) || input_down(INPUT_DOWN);
		if (left && !prev_left) {
			cursor_set_pos(264, 328);
			mx = 264; my = 328;
		} else if (right && !prev_right) {
			cursor_set_pos(536, 328);
			mx = 536; my = 328;
		}
		prev_left = left;
		prev_right = right;

		int new_hover = -1;
		if (mx >= 160 && mx <= 368 && my >= 304 && my <= 352)
			new_hover = 0;
		else if (mx >= 432 && mx <= 640 && my >= 304 && my <= 352)
			new_hover = 1;

		bool lmb = input_down(INPUT_ACTIVATE);
		bool rmb = input_down(INPUT_CANCEL);

		if (rmb && !prev_rmb) {
			_input_wait_until_up(INPUT_CANCEL);
			result = false;
			break;
		}

		if (lmb && !prev_lmb) {
			if (new_hover >= 0) {
				pressed = new_hover;
				dirty = true;
			}
		} else if (!lmb && prev_lmb) {
			if (pressed >= 0 && pressed == new_hover) {
				result = (pressed == 0);
				break;
			}
			if (pressed != -1) {
				pressed = -1;
				dirty = true;
			}
		}

		if (new_hover != hover) {
			hover = new_hover;
			dirty = true;
		}
		prev_lmb = lmb;
		prev_rmb = rmb;

		if (dirty) {
			SDL_Rect dr = { dlg_x, dlg_y, 512, 120 };
			SDL_FillRect(ov, &dr, clear);
			dj3_blit_cg_to_rgba32(cg, 0, 0, 512, 120, ov, dlg_x, dlg_y, true);
			int st0 = (pressed == 0) ? 2 : (hover == 0 ? 1 : 0);
			int st1 = (pressed == 1) ? 2 : (hover == 1 ? 1 : 0);
			dj3_blit_cg_to_rgba32(cg, 0, 120 + st0 * 48, 208, 48, ov, 160, 304, false);
			dj3_blit_cg_to_rgba32(cg, 208, 120 + st1 * 48, 208, 48, ov, 432, 304, false);
			gfx_overlay_enable(1);
			gfx_dirty(gfx.screen, dlg_x, dlg_y, 512, 120);
			gfx_update();
			dirty = false;
		}
		vm_delay(16);
	}

	SDL_Rect dr = { dlg_x, dlg_y, 512, 120 };
	SDL_FillRect(ov, &dr, clear);
	gfx_overlay_disable(1);
	if (prev_ov0)
		gfx_overlay_enable(0);
	gfx_dirty(gfx.screen, dlg_x, dlg_y, 512, 120);
	gfx_update();
	cg_free(cg);
	return result;
}

/* ======================== Module 3: SYS[25] & SYS[28] ======================== */

static struct {
	bool valid;
	char name[128];
	uint16_t x, y, w, h;
} dj3_cg_cache[GFX_NR_SURFACES];

void dj3_sys_load_cg_cached(struct param_list *params)
{
	if (params->nr_params < 1)
		return;
	uint32_t mode = (params->params[0].type == MES_PARAM_EXPRESSION)
			? vm_expr_param(params, 0) : 0;
	unsigned dst_i = mem_get_sysvar16(mes_sysvar16_dst_surface);
	if (dst_i >= GFX_NR_SURFACES)
		dst_i = 0;

	if (mode == 1) {
		dj3_cg_cache[dst_i].valid = false;
		dj3_cg_cache[dst_i].name[0] = '\0';
		return;
	}
	if (mode == 2) {
		if (params->nr_params >= 2 && params->params[1].type == MES_PARAM_STRING) {
			const char *nm = vm_string_param(params, 1);
			snprintf(dj3_cg_cache[dst_i].name, sizeof(dj3_cg_cache[dst_i].name), "%s", nm ? nm : "");
			dj3_cg_cache[dst_i].x = params->nr_params > 2 ? (uint16_t)vm_expr_param(params, 2) : 0;
			dj3_cg_cache[dst_i].y = params->nr_params > 3 ? (uint16_t)vm_expr_param(params, 3) : 0;
			dj3_cg_cache[dst_i].w = params->nr_params > 4 ? (uint16_t)vm_expr_param(params, 4) : 0;
			dj3_cg_cache[dst_i].h = params->nr_params > 5 ? (uint16_t)vm_expr_param(params, 5) : 0;
			dj3_cg_cache[dst_i].valid = true;
		}
		return;
	}

	/* mode == 0: load GCC if not already cached in slot */
	const char *nm = NULL;
	unsigned nm_idx = 0;
	if (params->params[0].type == MES_PARAM_STRING) {
		nm = vm_string_param(params, 0);
		nm_idx = 0;
	} else if (params->nr_params > 1 && params->params[1].type == MES_PARAM_STRING) {
		nm = vm_string_param(params, 1);
		nm_idx = 1;
	}
	if (!nm || !nm[0])
		return;

	if (dj3_cg_cache[dst_i].valid && !strcasecmp(dj3_cg_cache[dst_i].name, nm)) {
		mem_set_sysvar16(mes_sysvar16_cg_x, dj3_cg_cache[dst_i].x);
		mem_set_sysvar16(mes_sysvar16_cg_y, dj3_cg_cache[dst_i].y);
		mem_set_sysvar16(mes_sysvar16_cg_w, dj3_cg_cache[dst_i].w);
		mem_set_sysvar16(mes_sysvar16_cg_h, dj3_cg_cache[dst_i].h);
		return;
	}

	struct cg *cg = asset_cg_load(nm);
	if (!cg) {
		WARNING("dj3 SYS[25]: failed to load \"%s\"", nm);
		return;
	}
	int dx = (params->nr_params >= nm_idx + 3) ? (int)vm_expr_param(params, nm_idx + 1) : (int)cg->metrics.x;
	int dy = (params->nr_params >= nm_idx + 3) ? (int)vm_expr_param(params, nm_idx + 2) : (int)cg->metrics.y;
	if (cg->metrics.has_alpha && dst_i != 0 && gfx.surface[dst_i].alpha && gfx.surface[dst_i].s) {
		memset(gfx.surface[dst_i].alpha, 0,
				(size_t)gfx.surface[dst_i].s->w * (size_t)gfx.surface[dst_i].s->h);
	}
	gfx_draw_cg_at(dst_i, cg, dx, dy);
	mem_set_sysvar16(mes_sysvar16_cg_x, (uint16_t)dx);
	mem_set_sysvar16(mes_sysvar16_cg_y, (uint16_t)dy);
	mem_set_sysvar16(mes_sysvar16_cg_w, (uint16_t)cg->metrics.w);
	mem_set_sysvar16(mes_sysvar16_cg_h, (uint16_t)cg->metrics.h);

	dj3_cg_cache[dst_i].valid = true;
	snprintf(dj3_cg_cache[dst_i].name, sizeof(dj3_cg_cache[dst_i].name), "%s", nm);
	dj3_cg_cache[dst_i].x = (uint16_t)dx;
	dj3_cg_cache[dst_i].y = (uint16_t)dy;
	dj3_cg_cache[dst_i].w = (uint16_t)cg->metrics.w;
	dj3_cg_cache[dst_i].h = (uint16_t)cg->metrics.h;
	cg_free(cg);
}

static uint16_t dj3_system_menu_dialog(void)
{
	static const char *const labels[6] = {
		"SAVE",
		"LOAD",
		"CONFIG",
		"BACKLOG",
		"HIDE WINDOW",
		"CANCEL",
	};
	static const uint16_t ret_vals[6] = { 1, 2, 3, 4, 5, 0 };

	bool prev_ov0 = gfx.overlay[0].enabled;
	SDL_Surface *ov = gfx_get_overlay(1);
	uint32_t clear = SDL_MapRGBA(ov->format, 0, 0, 0, 0);
	SDL_FillRect(ov, NULL, clear);

	const int panel_w = 280;
	const int item_h = 44;
	const int pad = 16;
	const int panel_h = pad * 2 + 6 * item_h;
	const int panel_x = (DJ3_VIEW_W - panel_w) / 2;
	const int panel_y = (DJ3_VIEW_H - panel_h) / 2;

	SDL_Rect item_r[6];
	for (int i = 0; i < 6; i++) {
		item_r[i] = (SDL_Rect){ panel_x + pad, panel_y + pad + i * item_h,
				panel_w - pad * 2, item_h - 6 };
	}

	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);

	int sel = 0;
	int prev_sel = -1;
	int pressed = -1;
	bool dirty = true;
	bool prev_lmb = false, prev_rmb = false;
	bool prev_up = false, prev_down = false;
	uint16_t result = 0;

	while (!vm_restart_requested()) {
		vm_peek();
		unsigned ux = 0, uy = 0;
		cursor_get_pos(&ux, &uy);
		int mx = (int)ux, my = (int)uy;

		int hit = -1;
		for (int i = 0; i < 6; i++) {
			if (mx >= item_r[i].x && mx < item_r[i].x + item_r[i].w &&
			    my >= item_r[i].y && my < item_r[i].y + item_r[i].h) {
				hit = i;
				sel = i;
				break;
			}
		}

		bool up = input_down(INPUT_UP);
		bool down = input_down(INPUT_DOWN);
		if (up && !prev_up) {
			sel = (sel + 5) % 6;
			dirty = true;
		} else if (down && !prev_down) {
			sel = (sel + 1) % 6;
			dirty = true;
		}
		prev_up = up;
		prev_down = down;

		bool lmb = input_down(INPUT_ACTIVATE);
		bool rmb = input_down(INPUT_CANCEL);
		if (rmb && !prev_rmb) {
			_input_wait_until_up(INPUT_CANCEL);
			result = 0;
			break;
		}
		if (lmb && !prev_lmb) {
			if (hit >= 0) {
				pressed = hit;
				dirty = true;
			} else if (mx < panel_x || mx >= panel_x + panel_w ||
			           my < panel_y || my >= panel_y + panel_h) {
				_input_wait_until_up(INPUT_ACTIVATE);
				result = 0;
				break;
			} else {
				/* Keyboard ENTER (cursor stationary inside panel) */
				_input_wait_until_up(INPUT_ACTIVATE);
				result = ret_vals[sel];
				break;
			}
		} else if (!lmb && prev_lmb) {
			if (pressed >= 0 && pressed == hit) {
				result = ret_vals[pressed];
				break;
			}
			if (pressed != -1) {
				pressed = -1;
				dirty = true;
			}
		}
		prev_lmb = lmb;
		prev_rmb = rmb;

		if (dirty || sel != prev_sel) {
			SDL_FillRect(ov, NULL, clear);
			SDL_Rect bg_r = { panel_x, panel_y, panel_w, panel_h };
			SDL_FillRect(ov, &bg_r, SDL_MapRGBA(ov->format, 22, 28, 44, 238));
			SDL_Color white = { 255, 255, 255, 255 };
			SDL_Color yellow = { 255, 240, 120, 255 };
			for (int i = 0; i < 6; i++) {
				bool hi = (sel == i);
				uint8_t cr = hi ? 185 : (i == 5 ? 72 : 48);
				uint8_t cg = hi ? 105 : (i == 5 ? 52 : 76);
				uint8_t cb = hi ? 135 : (i == 5 ? 64 : 114);
				SDL_FillRect(ov, &item_r[i], SDL_MapRGBA(ov->format, cr, cg, cb, 235));
				int tw = ui_measure_text(labels[i]);
				int tx = item_r[i].x + (item_r[i].w - tw) / 2;
				int ty = item_r[i].y + (item_r[i].h - 16) / 2;
				ui_draw_text(ov, tx, ty, labels[i], hi ? yellow : white);
			}
			gfx_overlay_enable(1);
			gfx_screen_dirty();
			gfx_update();
			prev_sel = sel;
			dirty = false;
		}
		vm_delay(16);
	}

	SDL_FillRect(ov, NULL, clear);
	gfx_overlay_disable(1);
	if (prev_ov0)
		gfx_overlay_enable(0);
	gfx_screen_dirty();
	gfx_update();
	return result;
}

void dj3_sys_exit_state(struct param_list *params)
{
	uint32_t mode = params->nr_params > 0 ? vm_expr_param(params, 0) : 3;
	if (mode == 0) {
		/* Return to Title */
		if (dj3_yesno_dialog("yesno_03.gcc")) {
			d2008_reset_scene_state_for_jump();
			vm_load_mes("main.mes");
			vm_flag_on(FLAG_RETURN);
		}
	} else if (mode == 1) {
		/* Quit game */
		if (dj3_yesno_dialog("yesno_02.gcc")) {
			sys_exit(0);
		}
	} else if (mode == 2) {
		/* Config toggle: cycle DispEffect or no-op safely */
		int cur = d2008_ini_get_public("DispEffect", "IsPlay", 1);
		d2008_ini_set_public("DispEffect", "IsPlay", (cur + 1) % 3);
	} else if (mode == 3) {
		/* LIBLARY.LIB DEFSUB(4) right-click in-game menu -> var16[18] = 0..5 */
		mem_set_var16(18, dj3_system_menu_dialog());
	}
}

/* ======================== Module 4: SYS[42] Town Map Engine ======================== */

#define TM_MAX_OBA    20
#define TM_MAX_OBA_FR 48
#define TM_MAX_CHR    16
#define TM_MAX_POS    64
#define TM_MAX_EVE    32
#define TM_DIRS       8

struct tm_rect {
	int l, t, r, b;
};

struct tm_pt {
	int x, y;
};

struct tm_oba {
	int map_x, map_y;
	struct tm_rect frames[TM_MAX_OBA_FR];
	int nr_frames;
	int cur_frame;
	bool animating;
};

struct tm_chr_anim {
	struct tm_pt *frames;
	int count;
	int cur;
};

struct tm_chr {
	uint32_t flags;
	int w, h;
	int x, y;         /* pixel coords on 800x1200 */
	int dir;          /* 0..7 */
	struct tm_rect col; /* collision rect relative to (x,y) */
	uint16_t event_id;
	struct tm_chr_anim anim[TM_DIRS];
};

struct tm_eve {
	uint16_t event_id;
	int gl, gt, gr, gb;
	uint32_t dir_mask;
};

static struct {
	bool active;
	int grid_w, grid_h;
	int cell_w, cell_h;
	int map_w, map_h;
	int view_w, view_h;
	int dst_x, dst_y;
	int cam_gx, cam_gy;
	uint8_t *walk_bits;
	size_t walk_bits_sz;

	uint8_t *atl;
	int atl_w, atl_h;

	struct tm_oba oba[TM_MAX_OBA];
	int nr_oba;

	struct tm_chr chr[TM_MAX_CHR];
	int nr_chr;

	struct tm_pt pos[TM_MAX_POS];
	int nr_pos;

	struct tm_eve eve[TM_MAX_EVE];
	int nr_eve;

	int step_speed;
	bool path_block_npc;
	uint32_t last_anim_tick;
} dj3_tm = {0};

static const int tm_dx[8] = {  0, -1, -1, -1,  0,  1,  1,  1 };
static const int tm_dy[8] = { -1, -1,  0,  1,  1,  1,  0, -1 };

static void dj3_tm_free(void)
{
	free(dj3_tm.walk_bits);
	free(dj3_tm.atl);
	for (int i = 0; i < dj3_tm.nr_chr; i++) {
		for (int d = 0; d < TM_DIRS; d++) {
			free(dj3_tm.chr[i].anim[d].frames);
		}
	}
	memset(&dj3_tm, 0, sizeof(dj3_tm));
}

static bool dj3_tm_cell_blocked(int gx, int gy)
{
	if (!dj3_tm.walk_bits || gx < 0 || gy < 0 || gx >= dj3_tm.grid_w || gy >= dj3_tm.grid_h)
		return true;
	size_t idx = (size_t)gy * (size_t)(dj3_tm.grid_w / 8) + (size_t)(gx >> 3);
	if (idx >= dj3_tm.walk_bits_sz)
		return true;
	return (dj3_tm.walk_bits[idx] & (1u << (gx & 7))) != 0;
}

static void dj3_tm_update_camera(const struct tm_chr *c)
{
	if (!c || (c->flags & 0x21u) != 0x21u)
		return;
	int vw = dj3_tm.view_w > 0 ? dj3_tm.view_w : DJ3_VIEW_W;
	int vh = dj3_tm.view_h > 0 ? dj3_tm.view_h : DJ3_VIEW_H;
	int mw = dj3_tm.map_w > 0 ? dj3_tm.map_w : 800;
	int mh = dj3_tm.map_h > 0 ? dj3_tm.map_h : 1200;
	int cw = dj3_tm.cell_w > 0 ? dj3_tm.cell_w : 4;
	int ch = dj3_tm.cell_h > 0 ? dj3_tm.cell_h : 4;

	int cx = c->x - (vw - c->w) / 2;
	int cy = c->y - (vh - c->h) / 2;
	if (cx < 0) cx = 0;
	if (cx > mw - vw) cx = mw - vw;
	if (cy < 0) cy = 0;
	if (cy > mh - vh) cy = mh - vh;
	if (cx < 0) cx = 0;
	if (cy < 0) cy = 0;
	dj3_tm.cam_gx = cx / cw;
	dj3_tm.cam_gy = cy / ch;
}

/* Draw building frame into surf[7] (ATL == 0x00, behind chars) and surf[6] (ATL == 0xFF, front) */
static void dj3_tm_draw_oba_frame(int idx, int frame)
{
	if (idx < 0 || idx >= dj3_tm.nr_oba)
		return;
	struct tm_oba *o = &dj3_tm.oba[idx];
	if (frame < 0 || frame >= o->nr_frames)
		return;
	SDL_Surface *s11 = gfx.surface[11].s;
	uint8_t *a11 = gfx.surface[11].alpha;
	SDL_Surface *s7 = gfx.surface[7].s;
	uint8_t *a7 = gfx.surface[7].alpha;
	SDL_Surface *s6 = gfx.surface[6].s;
	uint8_t *a6 = gfx.surface[6].alpha;
	if (!s11 || !s7 || !s6 || !a7 || !a6)
		return;

	struct tm_rect fr = o->frames[frame];
	int w = fr.r - fr.l;
	int h = fr.b - fr.t;
	if (w <= 0 || h <= 0)
		return;

	int sx = fr.l, sy = fr.t;
	int dx = o->map_x, dy = o->map_y;
	dj3_clamp_blit(&sx, &sy, &w, &h, &dx, &dy, s11->w, s11->h, s7->w, s7->h);
	if (w <= 0 || h <= 0)
		return;

	if (SDL_MUSTLOCK(s11)) SDL_LockSurface(s11);
	if (SDL_MUSTLOCK(s7))  SDL_LockSurface(s7);
	if (SDL_MUSTLOCK(s6))  SDL_LockSurface(s6);

	for (int r = 0; r < h; r++) {
		int src_y = sy + r;
		int dst_y = dy + r;
		const uint8_t *sp = (const uint8_t *)s11->pixels + (size_t)src_y * s11->pitch + sx * 3;
		const uint8_t *sap = a11 ? (a11 + (size_t)src_y * s11->w + sx) : NULL;
		const uint8_t *atlp = (dj3_tm.atl && src_y < dj3_tm.atl_h)
				? (dj3_tm.atl + (size_t)src_y * dj3_tm.atl_w + sx) : NULL;
		uint8_t *dp7 = (uint8_t *)s7->pixels + (size_t)dst_y * s7->pitch + dx * 3;
		uint8_t *ap7 = a7 + (size_t)dst_y * s7->w + dx;
		uint8_t *dp6 = (uint8_t *)s6->pixels + (size_t)dst_y * s6->pitch + dx * 3;
		uint8_t *ap6 = a6 + (size_t)dst_y * s6->w + dx;

		for (int c = 0; c < w; c++, sp += 3, dp7 += 3, dp6 += 3) {
			uint8_t sa = sap ? sap[c] : 255;
			uint8_t depth = (atlp && (sx + c) < dj3_tm.atl_w) ? atlp[c] : 0;
			if (depth == 0xff) {
				dp6[0] = sp[0]; dp6[1] = sp[1]; dp6[2] = sp[2];
				ap6[c] = sa;
				ap7[c] = 0;
			} else {
				dp7[0] = sp[0]; dp7[1] = sp[1]; dp7[2] = sp[2];
				ap7[c] = sa;
				ap6[c] = 0;
			}
		}
	}

	if (SDL_MUSTLOCK(s6))  SDL_UnlockSurface(s6);
	if (SDL_MUSTLOCK(s7))  SDL_UnlockSurface(s7);
	if (SDL_MUSTLOCK(s11)) SDL_UnlockSurface(s11);
}

static void dj3_tm_render(unsigned dst_surf)
{
	if (!dj3_tm.active || dst_surf >= GFX_NR_SURFACES || !gfx.surface[dst_surf].s)
		return;
	int vw = dj3_tm.view_w > 0 ? dj3_tm.view_w : DJ3_VIEW_W;
	int vh = dj3_tm.view_h > 0 ? dj3_tm.view_h : DJ3_VIEW_H;
	int cw = dj3_tm.cell_w > 0 ? dj3_tm.cell_w : 4;
	int ch = dj3_tm.cell_h > 0 ? dj3_tm.cell_h : 4;
	int cam_x = dj3_tm.cam_gx * cw;
	int cam_y = dj3_tm.cam_gy * ch;

	/* 1. Ground BG surf[9] opaque */
	gfx_copy(cam_x, cam_y, vw, vh, 9, dj3_tm.dst_x, dj3_tm.dst_y, dst_surf);

	/* 2. Building back layer surf[7] alpha */
	gfx_copy_alpha(cam_x, cam_y, vw, vh, 7, dj3_tm.dst_x, dj3_tm.dst_y, dst_surf);

	/* 3. Y-sorted active characters from surf[8] */
	int order[TM_MAX_CHR];
	int nr_vis = 0;
	for (int i = 0; i < dj3_tm.nr_chr; i++) {
		if (dj3_tm.chr[i].flags & 1u)
			order[nr_vis++] = i;
	}
	for (int i = 1; i < nr_vis; i++) {
		int k = order[i];
		int ky = dj3_tm.chr[k].y + dj3_tm.chr[k].h;
		int j = i - 1;
		while (j >= 0 && (dj3_tm.chr[order[j]].y + dj3_tm.chr[order[j]].h) > ky) {
			order[j + 1] = order[j];
			j--;
		}
		order[j + 1] = k;
	}
	for (int i = 0; i < nr_vis; i++) {
		struct tm_chr *c = &dj3_tm.chr[order[i]];
		int d = (c->dir >= 0 && c->dir < TM_DIRS) ? c->dir : 0;
		struct tm_chr_anim *an = &c->anim[d];
		if (an->count == 0)
			an = &c->anim[0];
		if (an->count > 0) {
			int fr = an->cur % an->count;
			struct tm_pt pt = an->frames[fr];
			int sx = pt.x, sy = pt.y, w = c->w, h = c->h;
			int dx = c->x - cam_x + dj3_tm.dst_x;
			int dy = c->y - cam_y + dj3_tm.dst_y;
			if (dx + w > 0 && dy + h > 0 && dx < vw && dy < vh) {
				if (dx < 0) { sx -= dx; w += dx; dx = 0; }
				if (dy < 0) { sy -= dy; h += dy; dy = 0; }
				if (dx + w > vw) w = vw - dx;
				if (dy + h > vh) h = vh - dy;
				if (w > 0 && h > 0) {
					gfx_copy_alpha(sx, sy, w, h, 8, dx, dy, dst_surf);
				}
			}
		}
	}

	/* 4. Static foreground objects surf[10] alpha */
	gfx_copy_alpha(cam_x, cam_y, vw, vh, 10, dj3_tm.dst_x, dj3_tm.dst_y, dst_surf);

	/* 5. Building front/roof layer surf[6] alpha */
	gfx_copy_alpha(cam_x, cam_y, vw, vh, 6, dj3_tm.dst_x, dj3_tm.dst_y, dst_surf);

	if (dst_surf == 0)
		gfx_update();

	/* 6. Tick animating buildings & auto-animating characters (throttled to ~60ms) */
	uint32_t now = SDL_GetTicks();
	if (now - dj3_tm.last_anim_tick >= 50) {
		dj3_tm.last_anim_tick = now;
		for (int i = 0; i < dj3_tm.nr_oba; i++) {
			if (dj3_tm.oba[i].animating && dj3_tm.oba[i].nr_frames > 1) {
				dj3_tm.oba[i].cur_frame++;
				if (dj3_tm.oba[i].cur_frame >= dj3_tm.oba[i].nr_frames)
					dj3_tm.oba[i].cur_frame = 1;
				dj3_tm_draw_oba_frame(i, dj3_tm.oba[i].cur_frame);
			}
		}
		for (int i = 0; i < dj3_tm.nr_chr; i++) {
			if ((dj3_tm.chr[i].flags & 0x41u) == 0x41u) {
				int d = dj3_tm.chr[i].dir;
				struct tm_chr_anim *an = (dj3_tm.chr[i].anim[d].count > 0)
						? &dj3_tm.chr[i].anim[d] : &dj3_tm.chr[i].anim[0];
				if (an->count > 0)
					an->cur = (an->cur + 1) % an->count;
			}
		}
	}
}

static bool dj3_tm_chr_wall_hit(const struct tm_chr *c, int nx, int ny)
{
	int cw = dj3_tm.cell_w > 0 ? dj3_tm.cell_w : 4;
	int ch = dj3_tm.cell_h > 0 ? dj3_tm.cell_h : 4;
	int gx1 = (nx + c->col.l) / cw;
	int gy1 = (ny + c->col.t) / ch;
	int gx2 = (nx + c->col.r - 1) / cw;
	int gy2 = (ny + c->col.b - 1) / ch;
	if (gx1 < 0 || gy1 < 0 || gx2 >= dj3_tm.grid_w || gy2 >= dj3_tm.grid_h)
		return true;
	for (int gy = gy1; gy <= gy2; gy++) {
		for (int gx = gx1; gx <= gx2; gx++) {
			if (dj3_tm_cell_blocked(gx, gy))
				return true;
		}
	}
	return false;
}

static uint16_t dj3_tm_check_eve(const struct tm_chr *c)
{
	int cw = dj3_tm.cell_w > 0 ? dj3_tm.cell_w : 4;
	int ch = dj3_tm.cell_h > 0 ? dj3_tm.cell_h : 4;
	int gx_l = (c->x + c->col.l) / cw;
	int gy_t = (c->y + c->col.t) / ch;
	int gx_r = (c->x + c->col.r) / cw;
	int gy_b = (c->y + c->col.b) / ch;
	uint32_t dbit = 1u << (c->dir & 7);
	for (int i = 0; i < dj3_tm.nr_eve; i++) {
		const struct tm_eve *e = &dj3_tm.eve[i];
		if ((e->dir_mask & dbit) == 0)
			continue;
		if (e->gl <= gx_l && e->gr >= gx_r && (e->gt == gy_t || e->gb == gy_b))
			return e->event_id;
		/* Also allow overlap on entrance band for smoother approach */
		if (gx_r >= e->gl && gx_l <= e->gr && gy_b >= e->gt && gy_t <= e->gb)
			return e->event_id;
	}
	return 0xffff;
}

static uint16_t dj3_tm_check_npc_hit(int self_idx, int nx, int ny)
{
	const struct tm_chr *me = &dj3_tm.chr[self_idx];
	int al = nx + me->col.l, at = ny + me->col.t;
	int ar = nx + me->col.r, ab = ny + me->col.b;
	for (int i = 0; i < dj3_tm.nr_chr; i++) {
		if (i == self_idx)
			continue;
		const struct tm_chr *o = &dj3_tm.chr[i];
		if ((o->flags & 0x11u) != 0x11u)
			continue;
		int bl = o->x + o->col.l, bt = o->y + o->col.t;
		int br = o->x + o->col.r, bb = o->y + o->col.b;
		if (al < br && ar > bl && at < bb && ab > bt)
			return o->event_id;
	}
	return 0xffff;
}

static int dj3_tm_get_step_speed(void)
{
	int mv = d2008_ini_get_public("Map", "MoveSpeed", 1);
	int spd = (mv == 0) ? 1 : (mv == 2 ? 5 : 3);
	if (dj3_tm.step_speed > 0)
		spd = dj3_tm.step_speed;
	if (input_down(INPUT_SHIFT))
		spd *= 2;
	return spd;
}

/* Single 4-px grid step in dir 0..7; returns event_id (<65520), 65520=moved, 65534=blocked */
static uint16_t dj3_tm_step_one(int idx, int dir)
{
	if (idx < 0 || idx >= dj3_tm.nr_chr)
		return 65535;
	struct tm_chr *c = &dj3_tm.chr[idx];
	c->dir = dir & 7;
	int cw = dj3_tm.cell_w > 0 ? dj3_tm.cell_w : 4;
	int ch = dj3_tm.cell_h > 0 ? dj3_tm.cell_h : 4;
	int nx = c->x + tm_dx[c->dir] * cw;
	int ny = c->y + tm_dy[c->dir] * ch;

	if (c->flags & 0x08u) {
		uint16_t npc = dj3_tm_check_npc_hit(idx, nx, ny);
		if (npc != 0xffff)
			return npc;
	}
	if ((c->flags & 0x02u) && dj3_tm_chr_wall_hit(c, nx, ny)) {
		/* Wall hit: still check event trigger when facing a building door! */
		if (c->flags & 0x04u) {
			uint16_t ev = dj3_tm_check_eve(c);
			if (ev != 0xffff)
				return ev;
		}
		return 65534;
	}

	c->x = nx;
	c->y = ny;
	struct tm_chr_anim *an = (c->anim[c->dir].count > 0) ? &c->anim[c->dir] : &c->anim[0];
	if (an->count > 0)
		an->cur = (an->cur + 1) % an->count;
	dj3_tm_update_camera(c);

	if (c->flags & 0x04u) {
		uint16_t ev = dj3_tm_check_eve(c);
		if (ev != 0xffff)
			return ev;
	}
	if (c->flags & 0x08u) {
		uint16_t npc = dj3_tm_check_npc_hit(idx, c->x, c->y);
		if (npc != 0xffff)
			return npc;
	}
	return 65520;
}

/* BFS shortest path on 200x300 grid for chr[idx] hitbox top-left to (dst_gx, dst_gy).
 * Returns path length in steps (written to out_dirs[0..len-1], max max_len). */
static int dj3_tm_bfs_path(int idx, int dst_gx, int dst_gy, bool block_npc,
		uint8_t *out_dirs, int max_len)
{
	if (idx < 0 || idx >= dj3_tm.nr_chr || !dj3_tm.walk_bits)
		return 0;
	const struct tm_chr *c = &dj3_tm.chr[idx];
	int gw = dj3_tm.grid_w, gh = dj3_tm.grid_h;
	int cw = dj3_tm.cell_w > 0 ? dj3_tm.cell_w : 4;
	int ch = dj3_tm.cell_h > 0 ? dj3_tm.cell_h : 4;
	int total = (gw > 0 && gh > 0 && (int64_t)gw * gh <= 100000) ? gw * gh : 0;
	if (total <= 0)
		return 0;

	int sx = (c->x + c->col.l) / cw;
	int sy = (c->y + c->col.t) / ch;
	int bw = max(1, (c->col.r - c->col.l + cw - 1) / cw);
	int bh = max(1, (c->col.b - c->col.t + ch - 1) / ch);
	if (bw > gw) bw = gw;
	if (bh > gh) bh = gh;

	if (sx >= gw) sx = gw - 1;
	if (sy >= gh) sy = gh - 1;
	if (sx < 0) sx = 0;
	if (sy < 0) sy = 0;
	if (dst_gx >= gw - bw) dst_gx = gw - bw;
	if (dst_gy >= gh - bh) dst_gy = gh - bh;
	if (dst_gx < 0) dst_gx = 0;
	if (dst_gy < 0) dst_gy = 0;
	if (sx == dst_gx && sy == dst_gy)
		return 0;

	/* Build blocked-origin lookup table (1 = character top-left cannot stand here) */
	uint8_t *blk = xcalloc(1, (size_t)total);
	if (c->flags & 0x02u) {
		for (int gy = 0; gy < gh; gy++) {
			for (int gx = 0; gx < gw; gx++) {
				if (dj3_tm_cell_blocked(gx, gy)) {
					/* Any origin (ox, oy) whose footprint covers (gx, gy) is blocked */
					int ox0 = max(0, gx - bw + 1);
					int oy0 = max(0, gy - bh + 1);
					for (int oy = oy0; oy <= gy; oy++) {
						for (int ox = ox0; ox <= gx; ox++) {
							blk[oy * gw + ox] = 1;
						}
					}
				}
			}
		}
	}
	if (block_npc) {
		for (int i = 0; i < dj3_tm.nr_chr; i++) {
			if (i == idx) continue;
			const struct tm_chr *o = &dj3_tm.chr[i];
			if ((o->flags & 0x81u) != 0x81u) continue;
			int x1 = max(0, (o->x + o->col.l) / cw - bw + 1);
			int y1 = max(0, (o->y + o->col.t) / ch - bh + 1);
			int x2 = min(gw - 1, (o->x + o->col.r - 1) / cw);
			int y2 = min(gh - 1, (o->y + o->col.b - 1) / ch);
			for (int oy = y1; oy <= y2; oy++)
				for (int ox = x1; ox <= x2; ox++)
					blk[oy * gw + ox] = 1;
		}
	}

	/* Ensure start and nearest walkable destination are valid */
	blk[sy * gw + sx] = 0;
	if (blk[dst_gy * gw + dst_gx]) {
		int best_d = 999999, bx = dst_gx, by = dst_gy;
		for (int rad = 1; rad <= 20 && best_d == 999999; rad++) {
			for (int dy = -rad; dy <= rad; dy++) {
				for (int dx = -rad; dx <= rad; dx++) {
					if (abs(dx) != rad && abs(dy) != rad) continue;
					int tx = dst_gx + dx, ty = dst_gy + dy;
					if (tx >= 0 && ty >= 0 && tx < gw - bw && ty < gh - bh && !blk[ty * gw + tx]) {
						int dd = dx * dx + dy * dy;
						if (dd < best_d) { best_d = dd; bx = tx; by = ty; }
					}
				}
			}
		}
		dst_gx = bx;
		dst_gy = by;
		blk[dst_gy * gw + dst_gx] = 0;
	}

	int32_t *parent = xmalloc((size_t)total * sizeof(int32_t));
	uint8_t *pdir = xmalloc((size_t)total);
	int32_t *queue = xmalloc((size_t)total * sizeof(int32_t));
	memset(parent, -1, (size_t)total * sizeof(int32_t));

	int start_i = sy * gw + sx;
	int goal_i = dst_gy * gw + dst_gx;
	int qh = 0, qt = 0;
	parent[start_i] = start_i;
	queue[qt++] = start_i;

	int best_i = start_i;
	int best_h = abs(sx - dst_gx) + abs(sy - dst_gy);

	/* 8-direction BFS (cardinal first for cleaner paths) */
	static const int dir_order[8] = { 0, 2, 4, 6, 1, 3, 5, 7 };
	bool found = false;
	while (qh < qt) {
		int cur = queue[qh++];
		if (cur == goal_i) {
			found = true;
			best_i = cur;
			break;
		}
		int cx = cur % gw, cy = cur / gw;
		int hdist = abs(cx - dst_gx) + abs(cy - dst_gy);
		if (hdist < best_h) {
			best_h = hdist;
			best_i = cur;
		}
		for (int k = 0; k < 8; k++) {
			int d = dir_order[k];
			int nx = cx + tm_dx[d], ny = cy + tm_dy[d];
			if (nx < 0 || ny < 0 || nx >= gw || ny >= gh)
				continue;
			int ni = ny * gw + nx;
			if (parent[ni] != -1 || blk[ni])
				continue;
			/* Prevent diagonal corner-cutting through walls */
			if (tm_dx[d] != 0 && tm_dy[d] != 0) {
				if (blk[cy * gw + nx] || blk[ny * gw + cx])
					continue;
			}
			parent[ni] = cur;
			pdir[ni] = (uint8_t)d;
			queue[qt++] = ni;
		}
	}

	int end_i = found ? goal_i : best_i;
	int len = 0;
	if (end_i != start_i) {
		/* Reconstruct reversed path */
		int tmp_cap = 2048;
		uint8_t *rev = xmalloc((size_t)tmp_cap);
		int cur = end_i;
		while (cur != start_i && len < tmp_cap) {
			rev[len++] = pdir[cur];
			cur = parent[cur];
		}
		int copy_n = min(len, max_len);
		for (int i = 0; i < copy_n; i++) {
			out_dirs[i] = rev[len - 1 - i];
		}
		len = copy_n;
		free(rev);
	}

	free(blk);
	free(parent);
	free(pdir);
	free(queue);
	return len;
}

static uint16_t dj3_tm_walk_path(int idx, int dst_gx, int dst_gy, bool block_npc, int max_frames)
{
	uint8_t path[1024];
	int len = dj3_tm_bfs_path(idx, dst_gx, dst_gy, block_npc, path, 1024);
	if (len <= 0)
		return 65520;

	int pos = 0;
	int frames = 0;
	uint16_t res = 65520;
	while (pos < len && !vm_restart_requested()) {
		int spd = dj3_tm_get_step_speed();
		bool stop = false;
		for (int s = 0; s < spd && pos < len; s++) {
			uint16_t r = dj3_tm_step_one(idx, path[pos++]);
			if (r < 65520) {
				res = r;
				stop = true;
				break;
			}
			if (r == 65534) {
				stop = true;
				break;
			}
		}
		dj3_tm_render(0);
		vm_peek();
		frames++;
		if (stop)
			break;
		if (max_frames > 0 && frames >= max_frames)
			break;
		if (max_frames < 0 && input_down(INPUT_CANCEL)) {
			_input_wait_until_up(INPUT_CANCEL);
			break;
		}
		vm_delay(32);
	}
	return res;
}

void dj3_sys_town_map(struct param_list *params)
{
	if (params->nr_params < 1) {
		mem_set_var16(18, 65535);
		return;
	}
	uint32_t sub = vm_expr_param(params, 0);
	switch (sub) {
	case 0: /* Init */
		dj3_tm_free();
		dj3_tm.active = true;
		dj3_tm.view_w = DJ3_VIEW_W;
		dj3_tm.view_h = DJ3_VIEW_H;
		dj3_tm.cell_w = 4;
		dj3_tm.cell_h = 4;
		dj3_tm.path_block_npc = true;
		break;
	case 1: /* Free */
		dj3_tm_free();
		break;
	case 2: { /* Load TOWN.MAP */
		const char *fn = vm_string_param(params, 1);
		struct archive_data *d = asset_data_load(fn);
		if (d && d->size >= 24) {
			dj3_tm.grid_w = (int)le_get32(d->data, 0);
			dj3_tm.grid_h = (int)le_get32(d->data, 4);
			dj3_tm.cell_w = (int)le_get32(d->data, 8);
			dj3_tm.cell_h = (int)le_get32(d->data, 12);
			dj3_tm.map_w  = (int)le_get32(d->data, 16);
			dj3_tm.map_h  = (int)le_get32(d->data, 20);
			free(dj3_tm.walk_bits);
			dj3_tm.walk_bits_sz = d->size - 24;
			dj3_tm.walk_bits = xmalloc(dj3_tm.walk_bits_sz);
			memcpy(dj3_tm.walk_bits, d->data + 24, dj3_tm.walk_bits_sz);
		}
		if (d) archive_data_release(d);
		break;
	}
	case 3: { /* Load TOWN.CCD */
		const char *fn = vm_string_param(params, 1);
		struct archive_data *d = asset_data_load(fn);
		if (d && d->size >= 4) {
			size_t p = 0;
			int cnt = (int)le_get32(d->data, p); p += 4;
			if (cnt > TM_MAX_CHR) cnt = TM_MAX_CHR;
			dj3_tm.nr_chr = cnt;
			for (int i = 0; i < cnt && p + 8 <= d->size; i++) {
				struct tm_chr *c = &dj3_tm.chr[i];
				c->w = (int)le_get32(d->data, p); p += 4;
				c->h = (int)le_get32(d->data, p); p += 4;
				for (int dir = 0; dir < TM_DIRS && p + 8 <= d->size; dir++) {
					size_t start_p = p;
					int nfr = 0;
					while (p + 8 <= d->size) {
						int32_t sx = (int32_t)le_get32(d->data, p);
						int32_t sy = (int32_t)le_get32(d->data, p + 4);
						p += 8;
						if (sx < 0 || sy < 0)
							break;
						nfr++;
					}
					free(c->anim[dir].frames);
					c->anim[dir].frames = NULL;
					c->anim[dir].count = nfr;
					c->anim[dir].cur = 0;
					if (nfr > 0) {
						c->anim[dir].frames = xmalloc((size_t)nfr * sizeof(struct tm_pt));
						for (int f = 0; f < nfr; f++) {
							c->anim[dir].frames[f].x = (int32_t)le_get32(d->data, start_p + (size_t)f * 8);
							c->anim[dir].frames[f].y = (int32_t)le_get32(d->data, start_p + (size_t)f * 8 + 4);
						}
					}
				}
			}
		}
		if (d) archive_data_release(d);
		break;
	}
	case 4: { /* Load TOWN.OBA */
		const char *fn = vm_string_param(params, 1);
		struct archive_data *d = asset_data_load(fn);
		if (d && d->size >= 4) {
			size_t p = 0;
			int cnt = (int)le_get32(d->data, p); p += 4;
			if (cnt > TM_MAX_OBA) cnt = TM_MAX_OBA;
			dj3_tm.nr_oba = cnt;
			for (int i = 0; i < cnt && p + 8 <= d->size; i++) {
				struct tm_oba *o = &dj3_tm.oba[i];
				o->map_x = (int32_t)le_get32(d->data, p); p += 4;
				o->map_y = (int32_t)le_get32(d->data, p); p += 4;
				o->nr_frames = 0;
				o->cur_frame = 0;
				o->animating = false;
				while (p + 16 <= d->size) {
					int32_t l = (int32_t)le_get32(d->data, p);
					int32_t t = (int32_t)le_get32(d->data, p + 4);
					int32_t r = (int32_t)le_get32(d->data, p + 8);
					int32_t b = (int32_t)le_get32(d->data, p + 12);
					p += 16;
					if (l >= r || t >= b)
						break;
					if (o->nr_frames < TM_MAX_OBA_FR) {
						o->frames[o->nr_frames++] = (struct tm_rect){ l, t, r, b };
					}
				}
			}
		}
		if (d) archive_data_release(d);
		break;
	}
	case 5: { /* Load TOWN.POS */
		const char *fn = vm_string_param(params, 1);
		struct archive_data *d = asset_data_load(fn);
		if (d && d->size >= 4) {
			int cnt = (int)le_get32(d->data, 0);
			if (cnt > TM_MAX_POS) cnt = TM_MAX_POS;
			dj3_tm.nr_pos = 0;
			for (int i = 0; i < cnt && (size_t)(4 + (i + 1) * 8) <= d->size; i++) {
				dj3_tm.pos[i].x = (int32_t)le_get32(d->data, 4 + i * 8);
				dj3_tm.pos[i].y = (int32_t)le_get32(d->data, 4 + i * 8 + 4);
				dj3_tm.nr_pos++;
			}
		}
		if (d) archive_data_release(d);
		break;
	}
	case 6: { /* Load TOWN.EVE */
		const char *fn = vm_string_param(params, 1);
		struct archive_data *d = asset_data_load(fn);
		if (d && d->size >= 4) {
			int cnt = (int)le_get32(d->data, 0);
			if (cnt > TM_MAX_EVE) cnt = TM_MAX_EVE;
			dj3_tm.nr_eve = 0;
			for (int i = 0; i < cnt && (size_t)(4 + (i + 1) * 24) <= d->size; i++) {
				size_t off = 4 + (size_t)i * 24;
				struct tm_eve *e = &dj3_tm.eve[i];
				e->event_id = (uint16_t)le_get32(d->data, off + 0);
				e->gl = (int32_t)le_get32(d->data, off + 4);
				e->gt = (int32_t)le_get32(d->data, off + 8);
				e->gr = (int32_t)le_get32(d->data, off + 12);
				e->gb = (int32_t)le_get32(d->data, off + 16);
				e->dir_mask = le_get32(d->data, off + 20);
				dj3_tm.nr_eve++;
			}
		}
		if (d) archive_data_release(d);
		break;
	}
	case 7: { /* Load MAP_PT0x_OBJ.ATL */
		const char *fn = vm_string_param(params, 1);
		struct archive_data *d = asset_data_load(fn);
		if (d && d->size > 8) {
			int w = (int)le_get32(d->data, 0);
			int h = (int)le_get32(d->data, 4);
			size_t expected = (size_t)w * (size_t)h;
			if (w > 0 && h > 0 && expected <= d->size - 8) {
				free(dj3_tm.atl);
				dj3_tm.atl_w = w;
				dj3_tm.atl_h = h;
				dj3_tm.atl = xmalloc(expected);
				memcpy(dj3_tm.atl, d->data + 8, expected);
			}
		}
		if (d) archive_data_release(d);
		break;
	}
	case 8: /* Render to dst_surf */
		dj3_tm_render(params->nr_params > 1 ? vm_expr_param(params, 1) : 0);
		break;
	case 9: /* Set view size */
		dj3_tm.view_w = (int)vm_expr_param(params, 1);
		dj3_tm.view_h = (int)vm_expr_param(params, 2);
		break;
	case 10: /* Set dst origin */
		dj3_tm.dst_x = (int)vm_expr_param(params, 1);
		dj3_tm.dst_y = (int)vm_expr_param(params, 2);
		break;
	case 11: /* Set step speed */
		dj3_tm.step_speed = (int)vm_expr_param(params, 1);
		break;
	case 12: /* Draw all 14 buildings frame 0 into surf[7]/surf[6] */
		if (gfx.surface[6].alpha && gfx.surface[6].s)
			memset(gfx.surface[6].alpha, 0, (size_t)gfx.surface[6].s->w * gfx.surface[6].s->h);
		if (gfx.surface[7].alpha && gfx.surface[7].s)
			memset(gfx.surface[7].alpha, 0, (size_t)gfx.surface[7].s->w * gfx.surface[7].s->h);
		for (int i = 0; i < dj3_tm.nr_oba; i++) {
			dj3_tm.oba[i].cur_frame = 0;
			dj3_tm.oba[i].animating = false;
			dj3_tm_draw_oba_frame(i, 0);
		}
		break;
	case 13: { /* Set chr facing dir */
		int idx = (int)vm_expr_param(params, 1);
		int dir = (int)vm_expr_param(params, 2) & 7;
		if (idx >= 0 && idx < dj3_tm.nr_chr) {
			if (dj3_tm.chr[idx].dir != dir) {
				dj3_tm.chr[idx].dir = dir;
				dj3_tm.chr[idx].anim[dir].cur = 0;
			}
		}
		break;
	}
	case 14: { /* Lookup event target grid pos -> v16[23], v16[24], v16[3] */
		uint16_t ev_id = (uint16_t)vm_expr_param(params, 1);
		int cw = dj3_tm.cell_w > 0 ? dj3_tm.cell_w : 4;
		int bw = (dj3_tm.nr_chr > 0) ? (dj3_tm.chr[0].col.r - dj3_tm.chr[0].col.l) / cw : 5;
		for (int i = 0; i < dj3_tm.nr_eve; i++) {
			if (dj3_tm.eve[i].event_id == ev_id) {
				const struct tm_eve *e = &dj3_tm.eve[i];
				int tx = e->gl + ((e->gr - e->gl) - bw) / 2;
				int ty = e->gt;
				uint16_t fdir = 0;
				if (e->dir_mask & 1u) fdir = 0;
				else if (e->dir_mask & 4u) fdir = 2;
				else if (e->dir_mask & 16u) fdir = 4;
				else if (e->dir_mask & 64u) fdir = 6;
				mem_set_var16(23, (uint16_t)max(0, tx));
				mem_set_var16(24, (uint16_t)max(0, ty));
				mem_set_var16(3, fdir);
				break;
			}
		}
		break;
	}
	case 15: { /* Test TOWN.EVE at chr[idx] -> v16[18] */
		int idx = (int)vm_expr_param(params, 1);
		uint16_t hit = (idx >= 0 && idx < dj3_tm.nr_chr) ? dj3_tm_check_eve(&dj3_tm.chr[idx]) : 0xffff;
		mem_set_var16(18, hit);
		break;
	}
	case 16: { /* Get chr[idx] dir -> v16[3] */
		int idx = (int)vm_expr_param(params, 1);
		mem_set_var16(3, (idx >= 0 && idx < dj3_tm.nr_chr) ? (uint16_t)dj3_tm.chr[idx].dir : 0);
		break;
	}
	case 17: { /* Test NPC collision at chr[idx] -> v16[18] */
		int idx = (int)vm_expr_param(params, 1);
		uint16_t hit = (idx >= 0 && idx < dj3_tm.nr_chr)
				? dj3_tm_check_npc_hit(idx, dj3_tm.chr[idx].x, dj3_tm.chr[idx].y) : 0xffff;
		mem_set_var16(18, hit);
		break;
	}
	case 18: { /* Get TOWN.POS[pos_id] -> v16[23], v16[24] */
		int pid = (int)vm_expr_param(params, 1);
		if (pid >= 0 && pid < dj3_tm.nr_pos) {
			mem_set_var16(23, (uint16_t)dj3_tm.pos[pid].x);
			mem_set_var16(24, (uint16_t)dj3_tm.pos[pid].y);
		}
		break;
	}
	case 20: { /* Set chr flags */
		int idx = (int)vm_expr_param(params, 1);
		if (idx >= 0 && idx < dj3_tm.nr_chr)
			dj3_tm.chr[idx].flags = vm_expr_param(params, 2);
		break;
	}
	case 21: { /* Set chr event_id */
		int idx = (int)vm_expr_param(params, 1);
		if (idx >= 0 && idx < dj3_tm.nr_chr)
			dj3_tm.chr[idx].event_id = (uint16_t)vm_expr_param(params, 2);
		break;
	}
	case 22: { /* Place chr at TOWN.POS[pos_id] */
		int idx = (int)vm_expr_param(params, 1);
		int pid = (int)vm_expr_param(params, 2);
		int dir = (int)vm_expr_param(params, 3) & 7;
		if (idx >= 0 && idx < dj3_tm.nr_chr && pid >= 0 && pid < dj3_tm.nr_pos) {
			dj3_tm.chr[idx].x = dj3_tm.pos[pid].x;
			dj3_tm.chr[idx].y = dj3_tm.pos[pid].y;
			dj3_tm.chr[idx].dir = dir;
			dj3_tm_update_camera(&dj3_tm.chr[idx]);
		}
		break;
	}
	case 23: { /* Place chr at (x, y) */
		int idx = (int)vm_expr_param(params, 1);
		int x = (int)vm_expr_param(params, 2);
		int y = (int)vm_expr_param(params, 3);
		int dir = (int)vm_expr_param(params, 4) & 7;
		if (idx >= 0 && idx < dj3_tm.nr_chr) {
			dj3_tm.chr[idx].x = x;
			dj3_tm.chr[idx].y = y;
			dj3_tm.chr[idx].dir = dir;
			dj3_tm_update_camera(&dj3_tm.chr[idx]);
		}
		break;
	}
	case 24: { /* Set chr collision rect */
		int idx = (int)vm_expr_param(params, 1);
		if (idx >= 0 && idx < dj3_tm.nr_chr) {
			dj3_tm.chr[idx].col.l = (int)vm_expr_param(params, 2);
			dj3_tm.chr[idx].col.t = (int)vm_expr_param(params, 3);
			dj3_tm.chr[idx].col.r = (int)vm_expr_param(params, 4);
			dj3_tm.chr[idx].col.b = (int)vm_expr_param(params, 5);
		}
		break;
	}
	case 30: case 31: case 32: case 33: case 34: case 35: case 36: case 37: {
		int dir = (int)(sub - 30);
		int idx = (int)vm_expr_param(params, 1);
		int steps = (int)vm_expr_param(params, 2);
		int spd = dj3_tm_get_step_speed();
		for (int s = 0; s < steps * spd; s++) {
			uint16_t r = dj3_tm_step_one(idx, dir);
			if (r < 65520 || r == 65534)
				break;
		}
		break;
	}
	case 38: { /* Main map input poll & keyboard walk -> v16[18] */
		int idx = params->nr_params > 1 ? (int)vm_expr_param(params, 1) : 0;
		vm_peek();
		if (input_down(INPUT_ACTIVATE)) {
			mem_set_var16(18, 65521);
			return;
		}
		if (input_down(INPUT_CANCEL)) {
			mem_set_var16(18, 65522);
			return;
		}
		bool u = input_down(INPUT_UP);
		bool d = input_down(INPUT_DOWN);
		bool l = input_down(INPUT_LEFT);
		bool r = input_down(INPUT_RIGHT);
		int dir = -1;
		if (u && l) dir = 1;
		else if (u && r) dir = 7;
		else if (d && l) dir = 3;
		else if (d && r) dir = 5;
		else if (u) dir = 0;
		else if (l) dir = 2;
		else if (d) dir = 4;
		else if (r) dir = 6;
		if (dir >= 0) {
			int spd = dj3_tm_get_step_speed();
			uint16_t res = 65520;
			for (int s = 0; s < spd; s++) {
				uint16_t sr = dj3_tm_step_one(idx, dir);
				if (sr < 65520) { res = sr; break; }
				if (sr == 65534) break;
			}
			mem_set_var16(18, res);
			return;
		}
		mem_set_var16(18, 65535);
		break;
	}
	case 39: { /* Left-click step toward screen (sx, sy) -> v16[18] */
		int idx = (int)vm_expr_param(params, 1);
		int sx = (int)vm_expr_param(params, 2);
		int sy = (int)vm_expr_param(params, 3);
		int cw = dj3_tm.cell_w > 0 ? dj3_tm.cell_w : 4;
		int ch = dj3_tm.cell_h > 0 ? dj3_tm.cell_h : 4;
		int gx = sx / cw + dj3_tm.cam_gx;
		int gy = sy / ch + dj3_tm.cam_gy;
		if (idx >= 0 && idx < dj3_tm.nr_chr) {
			gx -= (dj3_tm.chr[idx].col.r - dj3_tm.chr[idx].col.l) / (2 * cw);
			gy -= (dj3_tm.chr[idx].col.b - dj3_tm.chr[idx].col.t) / (2 * ch);
		}
		uint16_t res = dj3_tm_walk_path(idx, gx, gy, false, 1);
		mem_set_var16(18, res);
		break;
	}
	case 40: { /* Auto-walk to grid (gx, gy) -> v16[18] */
		int gx = (int)vm_expr_param(params, 1);
		int gy = (int)vm_expr_param(params, 2);
		int idx = (int)vm_expr_param(params, 3);
		uint16_t res = dj3_tm_walk_path(idx, gx, gy, false, -1);
		mem_set_var16(18, res);
		break;
	}
	case 41: { /* Right-click auto-walk to screen (sx, sy) avoiding NPCs -> v16[18] */
		int idx = (int)vm_expr_param(params, 1);
		int sx = (int)vm_expr_param(params, 2);
		int sy = (int)vm_expr_param(params, 3);
		int cw = dj3_tm.cell_w > 0 ? dj3_tm.cell_w : 4;
		int ch = dj3_tm.cell_h > 0 ? dj3_tm.cell_h : 4;
		int gx = sx / cw + dj3_tm.cam_gx;
		int gy = sy / ch + dj3_tm.cam_gy;
		if (idx >= 0 && idx < dj3_tm.nr_chr) {
			gx -= (dj3_tm.chr[idx].col.r - dj3_tm.chr[idx].col.l) / (2 * cw);
			gy -= (dj3_tm.chr[idx].col.b - dj3_tm.chr[idx].col.t) / (2 * ch);
		}
		uint16_t res = dj3_tm_walk_path(idx, gx, gy, true, -1);
		mem_set_var16(18, res);
		break;
	}
	case 50: { /* Hit-test MAP.A6 at screen (sx, sy) -> v16[18] */
		int sx = (int)vm_expr_param(params, 1);
		int sy = (int)vm_expr_param(params, 2);
		if (sx < 0 || sx >= DJ3_VIEW_W || sy < 0 || sy >= DJ3_VIEW_H) {
			mem_set_var16(18, 65535);
			return;
		}
		int cw = dj3_tm.cell_w > 0 ? dj3_tm.cell_w : 4;
		int ch = dj3_tm.cell_h > 0 ? dj3_tm.cell_h : 4;
		int wx = (sx / cw + dj3_tm.cam_gx) * cw;
		int wy = (sy / ch + dj3_tm.cam_gy) * ch;
		uint32_t a6_off = mem_get_sysvar32(3);
		uint8_t *a6 = dj3_raw_ptr(a6_off, 10);
		uint16_t id = a6 ? dj3_a6_hit_buf(a6, sizeof(struct memory) - a6_off, wx, wy) : 65535;
		mem_set_var16(18, id);
		break;
	}
	case 51: { /* Stop hover animation on building bldg_id */
		int b = (int)vm_expr_param(params, 1);
		if (b >= 0 && b < dj3_tm.nr_oba) {
			dj3_tm.oba[b].animating = false;
			dj3_tm.oba[b].cur_frame = 0;
			dj3_tm_draw_oba_frame(b, 0);
		}
		break;
	}
	case 52: { /* Start hover animation on building bldg_id */
		int b = (int)vm_expr_param(params, 1);
		if (b >= 0 && b < dj3_tm.nr_oba && dj3_tm.oba[b].nr_frames > 1) {
			dj3_tm.oba[b].animating = true;
			dj3_tm.oba[b].cur_frame = 1;
			dj3_tm_draw_oba_frame(b, 1);
		}
		break;
	}
	case 53: /* Stop hover animation on all buildings */
		for (int i = 0; i < dj3_tm.nr_oba; i++) {
			if (dj3_tm.oba[i].animating || dj3_tm.oba[i].cur_frame != 0) {
				dj3_tm.oba[i].animating = false;
				dj3_tm.oba[i].cur_frame = 0;
				dj3_tm_draw_oba_frame(i, 0);
			}
		}
		break;
	default:
		/* sub > 53 (e.g. SYS[42](130, ...)) is an explicit no-op in AI5WIN.exe 0x4a4c3d */
		break;
	}
}

/* ======================== Module 5: UTIL[10] CMahjonggCharSelect ======================== */

static struct {
	int parlour_id;
	int top_slot[3];    /* 0=上家(left), 1=対面(mid), 2=下家(right): char_id 0..5 or -1 */
	int bottom_slot[6]; /* indexed by char_id 0..5: char_id if in bottom tray, else -1 */
	bool forced_match;
	uint8_t a6_buf[256];
	size_t a6_sz;
} dj3_cs = { .parlour_id = 0, .top_slot = { -1, -1, -1 }, .bottom_slot = { -1, -1, -1, -1, -1, -1 } };

static inline uint32_t dj3_cs_flag_base(int parlour, int char_id)
{
	return (uint32_t)(parlour * 600 + (char_id + 1) * 100);
}

static inline uint8_t dj3_cs_get_flag(int char_id, int off)
{
	return mem_get_var4(dj3_cs_flag_base(dj3_cs.parlour_id, char_id) + (uint32_t)off);
}

static inline void dj3_cs_set_flag(int char_id, int off, uint8_t val)
{
	mem_set_var4(dj3_cs_flag_base(dj3_cs.parlour_id, char_id) + (uint32_t)off, val);
}

static bool dj3_cs_girls_unlocked(void)
{
	if (dj3_cs.parlour_id == 6)
		return true;
	return dj3_cs_get_flag(3, 1) != 0
			|| dj3_cs_get_flag(4, 1) != 0
			|| dj3_cs_get_flag(5, 1) != 0;
}

static bool dj3_cs_all_top_filled(void)
{
	return dj3_cs.top_slot[0] >= 0 && dj3_cs.top_slot[1] >= 0 && dj3_cs.top_slot[2] >= 0;
}

static bool dj3_cs_is_char_removable(int c)
{
	if (c < 0 || c > 5)
		return false;
	if (dj3_cs_get_flag(c, 10) == 1)
		return false; /* mandatory event */
	if (c >= 3 && dj3_cs_get_flag(c, 1) == 0)
		return false; /* undefeated guy */
	if (dj3_cs.parlour_id == 6)
		return false; /* Special parlour seated girls stay seated */
	if (!dj3_cs_girls_unlocked())
		return false; /* no guy defeated yet */
	return true;
}

/* Bottom tray screen X by char_id: guys 3,4,5 on left; girls 0,1,2 on right */
static const int dj3_cs_bot_x[6] = { 404, 532, 660, 20, 148, 276 };

static void dj3_cs_draw_bottom_slot(unsigned dst, int char_id, int state)
{
	if (char_id < 0 || char_id > 5)
		return;
	int bx = dj3_cs_bot_x[char_id];
	int by = 440;
	/* Restore clean background from surf[9] first */
	gfx_copy(bx, by, 120, 144, 9, bx, by, dst);
	if (dj3_cs.bottom_slot[char_id] < 0)
		return;

	unsigned csurf = (unsigned)(3 + char_id);
	/* Small portrait (120x144, opaque copy) */
	gfx_copy(state * 120, 360, 120, 144, csurf, bx, by, dst);
	/* Small nameplate (88x32, alpha) */
	gfx_copy_alpha(360, 416, 88, 32, csurf, bx + 16, 552, dst);
	/* Clothing counter 4/4 (32x32, alpha, girls only) */
	if (char_id < 3) {
		gfx_copy_alpha(360, 448, 32, 32, csurf, bx + 84, 440, dst);
	}
}

static void dj3_cs_draw_top_slot(unsigned dst, int seat, int hover_badge)
{
	if (seat < 0 || seat > 2)
		return;
	static const int bust_sx[3] = {   0, 240, 464 };
	static const int bust_dx[3] = {   0, 288, 560 };
	static const int bust_w[3]  = { 240, 224, 240 };
	static const int name_dx[3] = {  48, 320, 592 };
	static const int name_dy[3] = { 352, 354, 352 };
	static const int badg_sx[3] = { 256, 352, 448 };
	static const int badg_dx[3] = {  80, 352, 624 };

	/* Restore clean frame+BG area from surf[9] */
	gfx_copy(bust_dx[seat], 64, bust_w[seat], 360, 9, bust_dx[seat], 64, dst);

	int c = dj3_cs.top_slot[seat];
	if (c >= 0 && c <= 5) {
		unsigned csurf = (unsigned)(3 + c);
		gfx_copy_alpha(bust_sx[seat], 0, bust_w[seat], 360, csurf, bust_dx[seat], 64, dst);
		gfx_copy_alpha(360, 360, 160, 56, csurf, name_dx[seat], name_dy[seat], dst);
	}
	/* Seat badge 上家/対面/下家 */
	gfx_copy_alpha(badg_sx[seat], hover_badge ? 904 : 856, 96, 48, 1, badg_dx[seat], 64, dst);
}

static void dj3_cs_draw_buttons(unsigned dst, int start_state, int exit_state)
{
	/* Restore header area behind buttons from surf[9] */
	gfx_copy(256, 0, 288, 64, 9, 256, 0, dst);
	gfx_copy(552, 0, 192, 64, 9, 552, 0, dst);

	int ss = dj3_cs_all_top_filled() ? start_state : 3;
	int es = dj3_cs.forced_match ? 3 : exit_state;
	gfx_copy_alpha(256, 600 + ss * 64, 288, 64, 1, 256, 0, dst);
	gfx_copy_alpha(544, 600 + es * 64, 192, 64, 1, 552, 0, dst);
}

static void dj3_cs_redraw_all(unsigned dst, uint16_t hover_id, int start_st, int exit_st)
{
	gfx_copy(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 9, 0, 0, dst);
	bool unlocked = dj3_cs_girls_unlocked();
	int max_c = (dj3_cs.parlour_id == 6) ? 3 : 6;
	for (int c = 0; c < max_c; c++) {
		int lo = (c < 3) ? (c + 3) : (c - 3);
		int st = 0;
		if (c < 3 && !unlocked)
			st = 2;
		else if (hover_id == (uint16_t)lo)
			st = 1;
		dj3_cs_draw_bottom_slot(dst, c, st);
	}
	for (int s = 0; s < 3; s++) {
		int hb = (hover_id == (uint16_t)(0x0100 + s)) ? 1 : 0;
		dj3_cs_draw_top_slot(dst, s, hb);
	}
	dj3_cs_draw_buttons(dst, start_st, exit_st);
	if (dst == 0)
		gfx_update();
}

static void dj3_cs_call_voice_proc(int char_id)
{
	unsigned pno = (unsigned)(10 + char_id);
	if (pno < VM_MAX_PROCEDURES && vm.procedures[pno].code) {
		vm_call_procedure(pno);
	}
}

static void dj3_cs_init(int parlour_id)
{
	dj3_cs.parlour_id = (parlour_id >= 0 && parlour_id <= 7) ? parlour_id : 0;
	for (int i = 0; i < 3; i++) dj3_cs.top_slot[i] = -1;
	for (int i = 0; i < 6; i++) dj3_cs.bottom_slot[i] = -1;
	dj3_cs.forced_match = false;

	/* Load CHARSELECT.A6 */
	dj3_cs.a6_sz = 0;
	struct archive_data *a6 = asset_data_load("charselect.a6");
	if (a6) {
		dj3_cs.a6_sz = min(a6->size, sizeof(dj3_cs.a6_buf));
		memcpy(dj3_cs.a6_buf, a6->data, dj3_cs.a6_sz);
		archive_data_release(a6);
	}

	/* Build clean cached background on surf[9]:
	 * surf[0] currently holds bg_x02.gcc (from DEFPROC(28) CALLSUB(10)), surf[1] holds part02.gcc */
	gfx_copy(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 0, 0, 0, 9);
	gfx_copy_alpha(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 1, 0, 0, 9);
	gfx_copy_alpha(0, 600 + dj3_cs.parlour_id * 64, 256, 64, 1, 0, 0, 9);

	/* Initial character placement (AI5WIN.exe 0x47b460) */
	if (dj3_cs.parlour_id == 6) {
		for (int c = 0; c < 3; c++) {
			if (dj3_cs_get_flag(c, 10) == 1) {
				dj3_cs.top_slot[1] = c;
				dj3_cs.forced_match = true;
			} else {
				dj3_cs.bottom_slot[c] = c;
			}
		}
	} else if (!dj3_cs_girls_unlocked()) {
		/* No guy defeated yet: guys 3,4,5 forced into seats 0,1,2; girls 0,1,2 locked in bottom */
		dj3_cs.top_slot[0] = 3;
		dj3_cs.top_slot[1] = 4;
		dj3_cs.top_slot[2] = 5;
		dj3_cs.bottom_slot[0] = 0;
		dj3_cs.bottom_slot[1] = 1;
		dj3_cs.bottom_slot[2] = 2;
	} else {
		static const int seat_order[3] = { 1, 0, 2 };
		int next_s = 0;
		for (int c = 0; c < 6; c++) {
			if (dj3_cs_get_flag(c, 10) == 1 && next_s < 3) {
				dj3_cs.top_slot[seat_order[next_s++]] = c;
				dj3_cs.forced_match = true;
			} else if (c >= 3 && dj3_cs_get_flag(c, 1) == 0 && next_s < 3) {
				dj3_cs.top_slot[seat_order[next_s++]] = c;
			} else {
				dj3_cs.bottom_slot[c] = c;
			}
		}
	}

	/* Compose initial frame on staging surf[13] and crossfade to surf[0] */
	dj3_cs_redraw_all(13, 0xffff, 0, 0);
	gfx_copy(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 0, 0, 0, 14);
	for (unsigned a = 32; a < 256; a += 32) {
		gfx_direct_crossfade(14, 13, 0, (uint8_t)a);
		vm_peek();
		if (vm_restart_requested())
			break;
		vm_delay(16);
	}
	gfx_copy(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 13, 0, 0, 0);
	gfx_update();
}

/* Floating drag overlay helper: tracks pointer until release, returns final (mx, my) & moved_px */
static void dj3_cs_drag_loop(int char_id, int start_x, int start_y,
		int *out_x, int *out_y, int *out_dist)
{
	SDL_Surface *ov = gfx_get_overlay(1);
	uint32_t clear = SDL_MapRGBA(ov->format, 0, 0, 0, 0);
	int mx = start_x, my = start_y;
	int max_dist = 0;
	uint16_t prev_top_hover = 0xffff;

	while (!vm_restart_requested() && input_down(INPUT_ACTIVATE)) {
		vm_peek();
		unsigned ux = 0, uy = 0;
		cursor_get_pos(&ux, &uy);
		mx = (int)ux;
		my = (int)uy;
		int d = abs(mx - start_x) + abs(my - start_y);
		if (d > max_dist) max_dist = d;

		uint16_t hit = dj3_a6_hit_buf(dj3_cs.a6_buf, dj3_cs.a6_sz, mx, my);
		uint16_t top_h = ((hit & 0xff00u) == 0x0100u) ? hit : 0xffff;
		if (top_h != prev_top_hover) {
			for (int s = 0; s < 3; s++) {
				dj3_cs_draw_top_slot(0, s, top_h == (uint16_t)(0x0100 + s));
			}
			prev_top_hover = top_h;
		}

		SDL_FillRect(ov, NULL, clear);
		dj3_blit_surf_opaque_to_rgba32((unsigned)(3 + char_id), 0, 360, 120, 144,
				ov, mx - 60, my - 72);
		gfx_overlay_enable(1);
		gfx_screen_dirty();
		gfx_update();
		vm_delay(16);
	}

	SDL_FillRect(ov, NULL, clear);
	gfx_overlay_disable(1);
	gfx_screen_dirty();
	gfx_update();
	*out_x = mx;
	*out_y = my;
	*out_dist = max_dist;
}

static void dj3_cs_domodal(void)
{
	uint16_t hover = 0xffff;
	bool prev_lmb = false;
	bool prev_rmb = false;

	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);

	dj3_cs_redraw_all(0, 0xffff, 0, 0);

	while (!vm_restart_requested()) {
		vm_peek();
		unsigned ux = 0, uy = 0;
		cursor_get_pos(&ux, &uy);
		int mx = (int)ux, my = (int)uy;
		uint16_t hit = dj3_a6_hit_buf(dj3_cs.a6_buf, dj3_cs.a6_sz, mx, my);

		if (hit != hover) {
			hover = hit;
			int st_s = (hover == 0x0200) ? 1 : 0;
			int ex_s = (hover == 0x0201) ? 1 : 0;
			dj3_cs_redraw_all(0, hover, st_s, ex_s);
		}

		bool lmb = input_down(INPUT_ACTIVATE);
		bool rmb = input_down(INPUT_CANCEL);

		/* Leave parlour via RMB / Esc */
		if (rmb && !prev_rmb) {
			_input_wait_until_up(INPUT_CANCEL);
			if (!dj3_cs.forced_match) {
				if (dj3_yesno_dialog("yesno_01.gcc")) {
					mem_set_var16(18, 0);
					return;
				}
				dj3_cs_redraw_all(0, hover, 0, 0);
			}
		}

		if (lmb && !prev_lmb) {
			if (hit == 0x0200 && dj3_cs_all_top_filled()) {
				/* 対局開始 */
				dj3_cs_draw_buttons(0, 2, 0);
				gfx_update();
				_input_wait_until_up(INPUT_ACTIVATE);
				/* Write global char IDs in counter-clockwise seat order:
				 * f4[3] = 上家(seat 0), f4[2] = 対面(seat 1), f4[1] = 下家(seat 2) */
				uint8_t base = (uint8_t)(mem_get_var4(4) * 6);
				mem_set_var4(3, (uint8_t)(base + dj3_cs.top_slot[0] + 1));
				mem_set_var4(2, (uint8_t)(base + dj3_cs.top_slot[1] + 1));
				mem_set_var4(1, (uint8_t)(base + dj3_cs.top_slot[2] + 1));
				if (dj3_yesno_dialog("yesno_00.gcc")) {
					mem_set_var16(18, 1);
					return;
				}
				dj3_cs_redraw_all(0, hover, 0, 0);
			} else if (hit == 0x0201 && !dj3_cs.forced_match) {
				/* 雀荘を出る */
				dj3_cs_draw_buttons(0, 0, 2);
				gfx_update();
				_input_wait_until_up(INPUT_ACTIVATE);
				if (dj3_yesno_dialog("yesno_01.gcc")) {
					mem_set_var16(18, 0);
					return;
				}
				dj3_cs_redraw_all(0, hover, 0, 0);
			} else if ((hit & 0xff00u) == 0x0000u && (hit & 0xffu) < 6) {
				/* Bottom slot click/drag */
				int lo = hit & 0xff;
				int cid = (lo < 3) ? (lo + 3) : (lo - 3);
				if (cid >= 0 && cid < 6 && dj3_cs.bottom_slot[cid] >= 0) {
					if (cid < 3 && !dj3_cs_girls_unlocked()) {
						/* Locked girl -> refusal voice */
						_input_wait_until_up(INPUT_ACTIVATE);
						dj3_cs_call_voice_proc(cid);
					} else {
						dj3_cs.bottom_slot[cid] = -1;
						dj3_cs_draw_bottom_slot(0, cid, 0);
						gfx_update();
						int fx = mx, fy = my, dist = 0;
						dj3_cs_drag_loop(cid, mx, my, &fx, &fy, &dist);
						uint16_t drop = dj3_a6_hit_buf(dj3_cs.a6_buf, dj3_cs.a6_sz, fx, fy);

						int target_seat = -1;
						if ((drop & 0xff00u) == 0x0100u && (drop & 0xffu) < 3) {
							target_seat = drop & 0xff;
						} else if (dist <= 16) {
							/* Touch-friendly tap: auto-place into first empty seat (or replace last removable seat) */
							static const int pref[3] = { 1, 0, 2 };
							for (int k = 0; k < 3; k++) {
								if (dj3_cs.top_slot[pref[k]] < 0) {
									target_seat = pref[k];
									break;
								}
							}
							if (target_seat < 0) {
								for (int k = 2; k >= 0; k--) {
									if (dj3_cs_is_char_removable(dj3_cs.top_slot[pref[k]])) {
										target_seat = pref[k];
										break;
									}
								}
							}
						}

						bool placed = false;
						if (target_seat >= 0) {
							int prev_c = dj3_cs.top_slot[target_seat];
							if (prev_c < 0) {
								dj3_cs.top_slot[target_seat] = cid;
								placed = true;
							} else if (dj3_cs_is_char_removable(prev_c)) {
								dj3_cs.bottom_slot[prev_c] = prev_c;
								dj3_cs.top_slot[target_seat] = cid;
								placed = true;
							}
						}
						if (!placed) {
							dj3_cs.bottom_slot[cid] = cid;
						}
						dj3_cs_redraw_all(0, 0xffff, 0, 0);
						if (placed) {
							dj3_cs_call_voice_proc(cid);
						}
					}
				}
			} else if ((hit & 0xff00u) == 0x0100u && (hit & 0xffu) < 3) {
				/* Top seat click/drag */
				int src_s = hit & 0xff;
				int cid = dj3_cs.top_slot[src_s];
				if (cid >= 0) {
					if (dj3_cs.parlour_id != 6 && cid >= 3
							&& dj3_cs_get_flag(cid, 1) == 0
							&& dj3_cs_get_flag(cid, 3) == 0) {
						/* First click on undefeated guy: complaint voice */
						_input_wait_until_up(INPUT_ACTIVATE);
						mem_set_var16(18, 0);
						dj3_cs_call_voice_proc(cid);
					} else {
						dj3_cs.top_slot[src_s] = -1;
						dj3_cs_draw_top_slot(0, src_s, 0);
						gfx_update();
						int fx = mx, fy = my, dist = 0;
						dj3_cs_drag_loop(cid, mx, my, &fx, &fy, &dist);
						uint16_t drop = dj3_a6_hit_buf(dj3_cs.a6_buf, dj3_cs.a6_sz, fx, fy);

						if ((drop & 0xff00u) == 0x0100u && (drop & 0xffu) < 3) {
							int dst_s = drop & 0xff;
							if (dst_s == src_s) {
								/* Quick tap on removable top seat -> return to bottom tray */
								if (dist <= 16 && dj3_cs_is_char_removable(cid)) {
									dj3_cs.bottom_slot[cid] = cid;
								} else {
									dj3_cs.top_slot[src_s] = cid;
								}
							} else {
								/* Move or swap top seats */
								int other = dj3_cs.top_slot[dst_s];
								dj3_cs.top_slot[dst_s] = cid;
								dj3_cs.top_slot[src_s] = other;
							}
						} else if ((drop & 0xff00u) == 0x0000u && dj3_cs_is_char_removable(cid)) {
							dj3_cs.bottom_slot[cid] = cid;
						} else {
							dj3_cs.top_slot[src_s] = cid;
						}
						dj3_cs_redraw_all(0, 0xffff, 0, 0);
					}
				}
			}
		}

		prev_lmb = lmb;
		prev_rmb = rmb;
		vm_delay(16);
	}
	mem_set_var16(18, 0);
}

static void dj3_util_charselect(struct param_list *params)
{
	uint32_t sub = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
	if (sub == 0) {
		/* Random greeting char (0..5) for normal parlours 0..5 */
		int cand[6], n = 0;
		for (int i = 0; i < 6; i++) {
			if (i < 3 && mem_get_var4((uint32_t)i) < 2)
				continue;
			cand[n++] = i;
		}
		uint16_t pick = (n > 0) ? (uint16_t)cand[rand() % n] : (uint16_t)(rand() % 3 + 3);
		mem_set_var16(18, pick);
	} else if (sub == 2) {
		/* Random greeting char (0..2) for Special parlour 6 */
		int cand[3], n = 0;
		for (int i = 0; i < 3; i++) {
			if (mem_get_var4((uint32_t)i) >= 2)
				cand[n++] = i;
		}
		uint16_t pick = (n > 0) ? (uint16_t)cand[rand() % n] : (uint16_t)(rand() % 3);
		mem_set_var16(18, pick);
	} else if (sub == 1) {
		uint32_t op = params->nr_params > 2 ? vm_expr_param(params, 2) : 0;
		int parlour = params->nr_params > 3 ? (int)vm_expr_param(params, 3) : 0;
		if (op == 0)
			dj3_cs_init(parlour);
		else if (op == 1)
			dj3_cs_domodal();
	}
}

/* ======================== Module 6: Transitions, Expressions & Town Modals ======================== */

static void dj3_util_parallax_pan(void)
{
	/* UTIL[11]: scroll surf[3] (y=400->0) opaque + surf[4] (y=600->0) alpha onto surf[0] */
	int eff = d2008_ini_get_public("DispEffect", "IsPlay", 1);
	double step = (eff == 0) ? 2.0 : (eff == 2 ? 8.0 : (eff == 3 ? 16.0 : 4.0));
	double y1 = 400.0, y2 = 600.0;
	while ((y1 > 0.0 || y2 > 0.0) && !vm_restart_requested()) {
		y1 -= step * (400.0 / 600.0);
		y2 -= step;
		if (y1 < 0.0) y1 = 0.0;
		if (y2 < 0.0) y2 = 0.0;
		gfx_copy(0, (int)y1, DJ3_VIEW_W, DJ3_VIEW_H, 3, 0, 0, 0);
		gfx_copy_alpha(0, (int)y2, DJ3_VIEW_W, DJ3_VIEW_H, 4, 0, 0, 0);
		gfx_update();
		vm_peek();
		if (input_down(INPUT_SHIFT) || input_down(INPUT_CTRL))
			break;
		vm_delay(15);
	}
	gfx_copy(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 3, 0, 0, 0);
	gfx_copy_alpha(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 4, 0, 0, 0);
	gfx_update();
}

static void dj3_util_rule_wipe(struct param_list *params)
{
	/* UTIL[20](x, y, w, h, pattern_id): rule-based alpha wipe surf[13] -> surf[0] */
	int rx = params->nr_params > 1 ? (int)vm_expr_param(params, 1) : 0;
	int ry = params->nr_params > 2 ? (int)vm_expr_param(params, 2) : 0;
	int rw = params->nr_params > 3 ? (int)vm_expr_param(params, 3) : DJ3_VIEW_W;
	int rh = params->nr_params > 4 ? (int)vm_expr_param(params, 4) : DJ3_VIEW_H;
	unsigned pat = params->nr_params > 5 ? vm_expr_param(params, 5) : 0;

	char fn[32];
	snprintf(fn, sizeof(fn), "%02u.bin", pat);
	struct archive_data *rule = asset_data_load(fn);
	if (!rule || rule->size < (size_t)DJ3_VIEW_W * DJ3_VIEW_H
			|| !gfx.surface[13].s || !gfx.surface[13].alpha) {
		if (rule) archive_data_release(rule);
		if (gfx.surface[13].s) {
			gfx_copy(rx, ry, rw, rh, 13, rx, ry, 0);
			gfx_update();
		}
		return;
	}

	int w13 = gfx.surface[13].s->w;
	int h13 = gfx.surface[13].s->h;
	int64_t x0 = rx > 0 ? rx : 0;
	int64_t y0 = ry > 0 ? ry : 0;
	int64_t max_x = DJ3_VIEW_W < w13 ? DJ3_VIEW_W : w13;
	int64_t max_y = DJ3_VIEW_H < h13 ? DJ3_VIEW_H : h13;
	int64_t x1 = (int64_t)rx + rw;
	int64_t y1 = (int64_t)ry + rh;
	if (x1 > max_x) x1 = max_x;
	if (y1 > max_y) y1 = max_y;
	if (rw <= 0 || rh <= 0 || x0 >= x1 || y0 >= y1) {
		archive_data_release(rule);
		return;
	}

	int cx = (int)x0, cy = (int)y0;
	int cw = (int)(x1 - x0), ch = (int)(y1 - y0);

	gfx_copy(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 0, 0, 0, 14);
	int eff = d2008_ini_get_public("DispEffect", "IsPlay", 1);
	int step = (eff == 0) ? 8 : (eff == 2 ? 32 : (eff == 3 ? 64 : 16));

	for (int prog = step; prog <= 384 && !vm_restart_requested(); prog += step) {
		uint8_t *a13 = gfx.surface[13].alpha;
		if (!a13 || !gfx.surface[13].s || gfx.surface[13].s->w != w13 || gfx.surface[13].s->h != h13)
			break;
		for (int64_t y = y0; y < y1; y++) {
			const uint8_t *rr = rule->data + (size_t)y * DJ3_VIEW_W;
			uint8_t *ar = a13 + (size_t)y * (size_t)w13;
			for (int64_t x = x0; x < x1; x++) {
				int v = prog - (int)rr[x];
				ar[x] = (v <= 0) ? 0 : (v >= 255 ? 255 : (uint8_t)v);
			}
		}
		gfx_copy(cx, cy, cw, ch, 14, cx, cy, 0);
		gfx_copy_alpha(cx, cy, cw, ch, 13, cx, cy, 0);
		gfx_update();
		vm_peek();
		if (input_down(INPUT_SHIFT) || input_down(INPUT_CTRL))
			break;
		vm_delay(15);
	}
	gfx_copy(cx, cy, cw, ch, 13, cx, cy, 0);
	gfx_update();
	archive_data_release(rule);
}

static void dj3_util_crossfade(struct param_list *params)
{
	int frames = params->nr_params > 1 ? (int)vm_expr_param(params, 1) : 16;
	if (frames < 1) frames = 1;
	if (frames > 256) frames = 256;
	int step = 256 / frames;
	int eff = d2008_ini_get_public("DispEffect", "IsPlay", 1);
	if (eff == 0) step = max(1, step / 2);
	else if (eff == 2) step *= 2;
	else if (eff == 3) step *= 4;
	if (step < 1) step = 1;

	gfx_copy(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 0, 0, 0, 14);
	for (int a = step; a < 256 && !vm_restart_requested(); a += step) {
		gfx_direct_crossfade(14, 13, 0, (uint8_t)a);
		vm_peek();
		if (input_down(INPUT_SHIFT) || input_down(INPUT_CTRL))
			break;
		vm_delay(15);
	}
	gfx_copy(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 13, 0, 0, 0);
	gfx_update();
}

static void dj3_util_load_face_cg(struct param_list *params, bool is_big)
{
	/* UTIL[22] (big_<s+1>.gcc) and UTIL[23] (<s>.gcc) -> surf[5] + sv16[17..20] */
	if (params->nr_params < 2 || params->params[1].type != MES_PARAM_STRING)
		return;
	const char *in = vm_string_param(params, 1);
	if (!in || strlen(in) < 4)
		return;

	char s[64];
	snprintf(s, sizeof(s), "%s", in);
	for (size_t i = 0; s[i]; i++)
		s[i] = (char)toupper((unsigned char)s[i]);

	/* Character ID from s[2] ('A'..'G') & s[3] ('A'..'F'): (s[2]-'A')*6 + (s[3]-'A') + 1 */
	int grp = s[2] - 'A';
	int sub = s[3] - 'A';
	if (grp >= 0 && grp <= 6 && sub >= 0 && sub < 3 && strlen(s) >= 9) {
		uint32_t cid = (uint32_t)(grp * 6 + sub + 1);
		if (mem_get_var4(cid * 100u) >= 4) {
			s[8] = 'B';
		}
	}

	char fname[80];
	if (is_big)
		snprintf(fname, sizeof(fname), "BIG%s.GCC", s + 1);
	else
		snprintf(fname, sizeof(fname), "%s.GCC", s);

	struct cg *cg = asset_cg_load(fname);
	if (!cg) {
		char lfname[80];
		snprintf(lfname, sizeof(lfname), "%s", fname);
		for (size_t i = 0; lfname[i]; i++)
			lfname[i] = (char)tolower((unsigned char)lfname[i]);
		cg = asset_cg_load(lfname);
	}
	if (!cg) {
		WARNING("dj3 UTIL[%d]: failed to load face CG \"%s\"", is_big ? 22 : 23, fname);
		/* Reset cg_w/cg_h so LIBLARY defsub 14 does not blit empty surf[5] over surf[4] */
		mem_set_sysvar16(mes_sysvar16_cg_x, 0);
		mem_set_sysvar16(mes_sysvar16_cg_y, 0);
		mem_set_sysvar16(mes_sysvar16_cg_w, 0);
		mem_set_sysvar16(mes_sysvar16_cg_h, 0);
		return;
	}
	gfx_draw_cg_at(5, cg, (int)cg->metrics.x, (int)cg->metrics.y);
	mem_set_sysvar16(mes_sysvar16_cg_x, (uint16_t)cg->metrics.x);
	mem_set_sysvar16(mes_sysvar16_cg_y, (uint16_t)cg->metrics.y);
	mem_set_sysvar16(mes_sysvar16_cg_w, (uint16_t)cg->metrics.w);
	mem_set_sysvar16(mes_sysvar16_cg_h, (uint16_t)cg->metrics.h);
	cg_free(cg);
}

/* UTIL[50](char_idx): load character standing/big CG for current strip stage (AI5WIN.exe 0x40a3e0) */
static void dj3_util_load_char_cg(struct param_list *params)
{
	if (params->nr_params < 2)
		return;
	uint32_t idx = vm_expr_param(params, 1);
	if (idx >= 39)
		return;
	char grp = (char)('a' + (idx / 6));
	char sub = (char)('a' + (idx % 6));
	unsigned stage = (unsigned)mem_get_var4(idx * 100u + 101u);
	bool is_big = (mem_get_var4(45) != 0);

	char fname[64];
	if (is_big)
		snprintf(fname, sizeof(fname), "big_%c%c%02u.gcc", grp, sub, stage);
	else
		snprintf(fname, sizeof(fname), "t_%c%c%02u.gcc", grp, sub, stage);

	struct cg *cg = asset_cg_load(fname);
	if (!cg) {
		WARNING("dj3 UTIL[50]: failed to load \"%s\"", fname);
		return;
	}

	unsigned dst_i = is_big ? 4u : 3u;
	if (cg->metrics.has_alpha && gfx.surface[dst_i].alpha && gfx.surface[dst_i].s) {
		memset(gfx.surface[dst_i].alpha, 0,
				(size_t)gfx.surface[dst_i].s->w * (size_t)gfx.surface[dst_i].s->h);
	}
	gfx_draw_cg_at(dst_i, cg, (int)cg->metrics.x, (int)cg->metrics.y);
	dj3_cg_cache[dst_i].valid = false;
	if (is_big) {
		/* AI5WIN.exe 0x40a8a0..0x40a90c: copy top 800x600 RGB + alpha from surf[4] to surf[3] */
		gfx_copy_with_alpha(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 4, 0, 0, 3);
		dj3_cg_cache[3].valid = false;
	}
	cg_free(cg);
}

static void dj3_util_encounter_pick(struct param_list *params)
{
	/* UTIL[51](mode, excl_parlor) -> v16[21] (AI5WIN.exe 0x40b580) */
	uint32_t mode = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
	int excl = params->nr_params > 2 ? (int)vm_expr_param(params, 2) : -1;
	int cur_parlor = (int)mem_get_sysvar16(105);

	int b0[40], n0 = 0;
	int b1[40], n1 = 0;
	int b2[40], n2 = 0;

	for (int i = 0; i < 39; i++) {
		int cid = i + 1;
		if (mem_get_var4((uint32_t)(cid * 100 + 33)) != 1)
			continue;
		int p = i / 6;
		if (p == cur_parlor)
			continue;
		if (mode == 1 && p == excl)
			continue;
		if (i % 6 < 3) {
			if (mem_get_var4((uint32_t)(cid * 100)) >= 4)
				b0[n0++] = cid;
			else
				b1[n1++] = cid;
		} else {
			b2[n2++] = cid;
		}
	}

	int pick = 0;
	if (n0 > 0) {
		if (rand() % 225 < 100)
			pick = b0[rand() % n0];
		else if (n1 > 0 && rand() % 128 < 100)
			pick = b1[rand() % n1];
		else if (n2 > 0)
			pick = b2[rand() % n2];
		else if (n1 > 0)
			pick = b1[rand() % n1];
		else
			pick = b0[rand() % n0];
	} else if (n1 > 0) {
		if (rand() % 150 < 100 || n2 == 0)
			pick = b1[rand() % n1];
		else
			pick = b2[rand() % n2];
	} else if (n2 > 0) {
		pick = b2[rand() % n2];
	}
	mem_set_var16(21, (uint16_t)pick);
}

static void dj3_util_snap_cursor(struct param_list *params)
{
	/* UTIL[110](hi, lo): warp cursor to center of .A6 hotspot at sv32[3] */
	uint32_t hi = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
	uint32_t lo = params->nr_params > 2 ? vm_expr_param(params, 2) : 0;
	uint16_t target = (uint16_t)(((hi & 0xffu) << 8) | (lo & 0xffu));
	uint32_t a6_off = mem_get_sysvar32(3);
	uint8_t *a6 = dj3_raw_ptr(a6_off, 10);
	int cx = 0, cy = 0;
	if (a6 && dj3_a6_find_center(a6, sizeof(struct memory) - a6_off, target, &cx, &cy)) {
		cursor_set_pos((unsigned)cx, (unsigned)cy);
	}
}

/* UTIL[1300]: CEki Train Station (eki00.gcc + eki.a6 -> v16[18] = 0..4) */
static void dj3_util_eki(void)
{
	struct cg *eki = asset_cg_load("eki00.gcc");
	struct archive_data *a6 = asset_data_load("eki.a6");
	if (!eki || !a6) {
		if (eki) cg_free(eki);
		if (a6) archive_data_release(a6);
		mem_set_var16(18, 4);
		return;
	}

	/* Save screen background on surf[14] */
	gfx_copy(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 0, 0, 0, 14);
	int hover = -1, pressed = -1;
	bool prev_lmb = false, prev_rmb = false;
	bool dirty = true;
	uint16_t result = 4;

	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);

	/* EKI.A6 rects: 0=SAVE (272,144), 1=LOAD (272,224), 2=TITLE (272,304), 3=QUIT (272,384), 4=EXIT (384,464) */
	static const int btn_sx[5] = { 272, 528, 272, 528,   0 };
	static const int btn_sy[5] = {   0,   0, 288, 288, 424 };
	static const int btn_w[5]  = { 256, 256, 256, 256, 144 };
	static const int btn_h[5]  = {  72,  72,  72,  72,  40 };
	static const int btn_dx[5] = { 272, 272, 272, 272, 384 };
	static const int btn_dy[5] = { 144, 224, 304, 384, 464 };

	while (!vm_restart_requested()) {
		vm_peek();
		unsigned ux = 0, uy = 0;
		cursor_get_pos(&ux, &uy);
		uint16_t hit = dj3_a6_hit_buf(a6->data, a6->size, (int)ux, (int)uy);
		int nh = (hit <= 4) ? (int)hit : -1;

		bool lmb = input_down(INPUT_ACTIVATE);
		bool rmb = input_down(INPUT_CANCEL);
		if (rmb && !prev_rmb) {
			_input_wait_until_up(INPUT_CANCEL);
			result = 4;
			break;
		}
		if (lmb && !prev_lmb && nh >= 0) {
			pressed = nh;
			dirty = true;
		} else if (!lmb && prev_lmb) {
			if (pressed >= 0 && pressed == nh) {
				result = (uint16_t)pressed;
				break;
			}
			if (pressed != -1) { pressed = -1; dirty = true; }
		}
		if (nh != hover) { hover = nh; dirty = true; }
		prev_lmb = lmb;
		prev_rmb = rmb;

		if (dirty) {
			gfx_copy(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 14, 0, 0, 0);
			/* Dim panel + header */
			gfx_blend_fill(256, 80, 288, 440, 0, 0x101828, 192);
			dj3_blit_cg_alpha_to_surf(eki, 0, 0, 272, 48, 0, 264, 88);
			for (int i = 0; i < 5; i++) {
				int st = (pressed == i) ? 2 : (hover == i ? 1 : 0);
				dj3_blit_cg_alpha_to_surf(eki, btn_sx[i], btn_sy[i] + st * btn_h[i],
						btn_w[i], btn_h[i], 0, btn_dx[i], btn_dy[i]);
			}
			gfx_update();
			dirty = false;
		}
		vm_delay(16);
	}

	gfx_copy(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 14, 0, 0, 0);
	gfx_update();
	cg_free(eki);
	archive_data_release(a6);
	mem_set_var16(18, result);
}

/* UTIL[1200]: CKoban Police Box guide (kou01..06.gcc + kou_part.gcc + koban.a6) */
static void dj3_util_koban(void)
{
	struct archive_data *a6 = asset_data_load("koban.a6");
	if (!a6)
		return;
	gfx_copy(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 0, 0, 0, 14);
	int page = 1;
	int hover = -1;
	struct cg *pg_cg = asset_cg_load("kou01.gcc");
	struct cg *part = asset_cg_load("kou_part.gcc");
	bool dirty = true;
	bool prev_lmb = false, prev_rmb = false;

	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);

	while (!vm_restart_requested()) {
		vm_peek();
		unsigned ux = 0, uy = 0;
		cursor_get_pos(&ux, &uy);
		uint16_t hit = dj3_a6_hit_buf(a6->data, a6->size, (int)ux, (int)uy);
		int nh = (hit <= 6) ? (int)hit : -1;
		if (nh != hover) {
			hover = nh;
			dirty = true;
		}

		bool lmb = input_down(INPUT_ACTIVATE);
		bool rmb = input_down(INPUT_CANCEL);
		if (rmb && !prev_rmb) {
			_input_wait_until_up(INPUT_CANCEL);
			break;
		}
		if (lmb && !prev_lmb) {
			if (hit == 0) {
				_input_wait_until_up(INPUT_ACTIVATE);
				break;
			} else if (hit >= 1 && hit <= 6) {
				page = (int)hit;
				if (pg_cg) cg_free(pg_cg);
				char fn[32];
				snprintf(fn, sizeof(fn), "kou%02d.gcc", page);
				pg_cg = asset_cg_load(fn);
				dirty = true;
			}
		}
		prev_lmb = lmb;
		prev_rmb = rmb;

		if (dirty) {
			if (pg_cg)
				gfx_draw_cg_at(0, pg_cg, 0, 0);
			if (part) {
				/* KOU_PART.GCC (896x256): 7 cols x 128px (ch1..ch6, EXIT), 4 rows x 64px */
				int exit_st = (hover == 0) ? (lmb ? 2 : 1) : 0;
				dj3_blit_cg_alpha_to_surf(part, 768, exit_st * 64, 128, 64, 0, 656, 23);
				for (int i = 0; i < 6; i++) {
					int ch = i + 1;
					int st = (ch == page) ? 2 : (hover == ch ? 1 : 0);
					dj3_blit_cg_alpha_to_surf(part, i * 128, st * 64, 128, 64,
							0, 16 + i * 128, 520);
				}
			}
			gfx_update();
			dirty = false;
		}
		vm_delay(16);
	}

	gfx_copy(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 14, 0, 0, 0);
	gfx_update();
	if (pg_cg) cg_free(pg_cg);
	if (part) cg_free(part);
	archive_data_release(a6);
}

/* UTIL[12]: CFreeScroll — interactive vertical pan over surf[3] + tall surf[4] (AI5WIN.exe 0x473580) */
static void dj3_util_free_scroll(void)
{
	/* Skip mode (Ctrl toggle) exits free-scroll immediately instead of trapping the player */
	if (input_down(INPUT_CTRL)) {
		mem_set_var16(18, 0);
		return;
	}

	SDL_Surface *s4 = gfx_get_surface(4);
	int max_y = (s4 && s4->h > DJ3_VIEW_H) ? (s4->h - DJ3_VIEW_H) : 0;
	int scroll_y = 0;
	int prev_y = -1;

	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);
	input_wheel_set(0);

	/* Subtle translucent NEXT button on overlay[1] so mobile players never mistake free-scroll for a freeze */
	const SDL_Rect r_next = { 676, 16, 108, 36 };
	bool prev_ov0 = gfx.overlay[0].enabled;
	SDL_Surface *ov = gfx_get_overlay(1);
	uint32_t clear = SDL_MapRGBA(ov->format, 0, 0, 0, 0);
	SDL_FillRect(ov, NULL, clear);
	{
		SDL_Rect bg = r_next;
		SDL_FillRect(ov, &bg, SDL_MapRGBA(ov->format, 18, 28, 48, 210));
		SDL_Rect top_b = { bg.x, bg.y, bg.w, 2 };
		SDL_Rect bot_b = { bg.x, bg.y + bg.h - 2, bg.w, 2 };
		SDL_Rect lft_b = { bg.x, bg.y, 2, bg.h };
		SDL_Rect rgt_b = { bg.x + bg.w - 2, bg.y, 2, bg.h };
		uint32_t border = SDL_MapRGBA(ov->format, 160, 210, 255, 235);
		SDL_FillRect(ov, &top_b, border);
		SDL_FillRect(ov, &bot_b, border);
		SDL_FillRect(ov, &lft_b, border);
		SDL_FillRect(ov, &rgt_b, border);
		ui_draw_text(ov, bg.x + 26, bg.y + 18, "NEXT >", (SDL_Color){ 255, 240, 140, 255 });
		if (max_y > 0) {
			SDL_Rect hint_r = { 556, 560, 228, 28 };
			SDL_FillRect(ov, &hint_r, SDL_MapRGBA(ov->format, 14, 20, 34, 180));
			ui_draw_text(ov, hint_r.x + 12, hint_r.y + 14, "Drag: Scroll  /  Tap: Next",
					(SDL_Color){ 230, 235, 245, 255 });
		}
		gfx_overlay_enable(1);
	}

	bool dragging = false;
	bool started_on_next = false;
	int drag_start_y = 0;
	int drag_start_scroll = 0;
	int drag_max_dist = 0;
	bool prev_lmb = false;
	bool prev_rmb = false;

	while (!vm_restart_requested()) {
		vm_peek();
		if (input_down(INPUT_CTRL) || input_down(INPUT_SPACE)) {
			break;
		}
		unsigned ux = 0, uy = 0;
		cursor_get_pos(&ux, &uy);
		int mx = (int)ux, my = (int)uy;
		bool on_next = (mx >= r_next.x && mx < r_next.x + r_next.w
				&& my >= r_next.y && my < r_next.y + r_next.h);
		bool lmb = input_down(INPUT_ACTIVATE);
		bool rmb = input_down(INPUT_CANCEL);

		if (rmb && !prev_rmb) {
			_input_wait_until_up(INPUT_CANCEL);
			break;
		}
		if (input_down(INPUT_UP) && scroll_y > 0) {
			scroll_y -= 16;
			if (scroll_y < 0) scroll_y = 0;
		}
		if (input_down(INPUT_DOWN) && scroll_y < max_y) {
			scroll_y += 16;
			if (scroll_y > max_y) scroll_y = max_y;
		}
		int wheel = input_wheel_consume();
		if (wheel != 0 && max_y > 0) {
			scroll_y -= (wheel / 120) * 48;
			if (scroll_y < 0) scroll_y = 0;
			if (scroll_y > max_y) scroll_y = max_y;
		}

		if (lmb && !prev_lmb) {
			dragging = true;
			started_on_next = on_next;
			drag_start_y = my;
			drag_start_scroll = scroll_y;
			drag_max_dist = 0;
		} else if (lmb && dragging && !started_on_next) {
			int dy = my - drag_start_y;
			int ady = dy < 0 ? -dy : dy;
			if (ady > drag_max_dist) drag_max_dist = ady;
			if (max_y > 0 && drag_max_dist > 28) {
				int ny = drag_start_scroll - dy;
				if (ny < 0) ny = 0;
				if (ny > max_y) ny = max_y;
				scroll_y = ny;
			}
		} else if (!lmb && prev_lmb && dragging) {
			dragging = false;
			if (started_on_next || drag_max_dist <= 28)
				break;
		}

		if (scroll_y != prev_y) {
			int bg_y = (max_y > 0) ? (scroll_y * 400 / max_y) : 0;
			SDL_Surface *s3 = gfx_get_surface(3);
			if (s3 && s3->h >= DJ3_VIEW_H) {
				if (bg_y > s3->h - DJ3_VIEW_H) bg_y = s3->h - DJ3_VIEW_H;
				if (bg_y < 0) bg_y = 0;
				gfx_copy(0, bg_y, DJ3_VIEW_W, DJ3_VIEW_H, 3, 0, 0, 0);
			}
			if (s4 && s4->h >= DJ3_VIEW_H) {
				gfx_copy_alpha(0, scroll_y, DJ3_VIEW_W, DJ3_VIEW_H, 4, 0, 0, 0);
			}
			gfx_screen_dirty();
			gfx_update();
			prev_y = scroll_y;
		}

		prev_lmb = lmb;
		prev_rmb = rmb;
		vm_delay(16);
	}

	SDL_FillRect(ov, NULL, clear);
	gfx_overlay_disable(1);
	if (prev_ov0)
		gfx_overlay_enable(0);
	gfx_screen_dirty();
	gfx_update();

	/* AI5WIN.exe 0x4735c0: v16[18] = 0 if scroll_y == 0 else 1 */
	mem_set_var16(18, (scroll_y != 0) ? 1u : 0u);
}

/* UTIL[13]: CPrizeSelect — authentic bottom 6-button panel (part05.gcc + prize_select.a6, AI5WIN.exe 0x490e60) */
static void dj3_util_prize_select(void)
{
	uint32_t item_ids[16];
	unsigned count = d2008_get_menu_group_items(100, item_ids, 16);
	if (count == 0) {
		mem_set_var16(18, 6);
		return;
	}

	bool enabled[6] = { false, false, false, false, false, false };
	int enabled_count = 0;
	int single_id = -1;
	for (unsigned i = 0; i < count && i < 16; i++) {
		if (item_ids[i] < 6 && !enabled[item_ids[i]]) {
			enabled[item_ids[i]] = true;
			enabled_count++;
			single_id = (int)item_ids[i];
		}
	}
	if (enabled_count == 0) {
		d2008_run_normal_select_group(100);
		d2008_clear_menu_group(100);
		return;
	}

	struct cg *part5 = asset_cg_load("part05.gcc");
	if (!part5) {
		/* Partial data fallback: use clean modal choice list */
		d2008_run_normal_select_group(100);
		d2008_clear_menu_group(100);
		return;
	}
	struct archive_data *a6 = asset_data_load("prize_select.a6");

	/* Visual 2x3 grid order matches PRIZE_SELECT.A6 & AI5WIN.exe 0x491130..0x4913d6:
	 *   Row 0: id=0 (0,456), id=1 (268,456), id=3 (536,456)
	 *   Row 1: id=2 (0,528), id=4 (268,528), id=5 (572,536) */
	static const int grid_order[6] = { 0, 1, 3, 2, 4, 5 };
	static const int btn_sx[6]   = {   0, 264,   0, 528, 264, 528 };
	static const int btn_sy0[6]  = { 148, 148, 436, 148, 436, 436 };
	static const int btn_step[6] = {  72,  72,  72,  72,  72,  64 };
	static const int btn_w[6]    = { 264, 264, 264, 264, 264, 192 };
	static const int btn_h[6]    = {  72,  72,  72,  72,  72,  64 };
	static const int btn_dx[6]   = {   0, 268,   0, 536, 268, 572 };
	static const int btn_dy[6]   = { 456, 456, 528, 456, 528, 536 };

	int sel = single_id >= 0 ? single_id : 5;
	for (int k = 0; k < 6; k++) {
		if (enabled[grid_order[k]]) {
			sel = grid_order[k];
			break;
		}
	}

	bool prev_ov0 = gfx.overlay[0].enabled;
	SDL_Surface *ov = gfx_get_overlay(1);
	uint32_t clear = SDL_MapRGBA(ov->format, 0, 0, 0, 0);
	SDL_FillRect(ov, NULL, clear);

	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);

	unsigned prev_mx = 0, prev_my = 0;
	cursor_get_pos(&prev_mx, &prev_my);
	uint32_t prev_tap_seq = ai5_touch_get_tap_seq();

	bool pointer_mode = false;
	bool pending_touch_tap = false;
	int hover = -1;
	int prev_hover = -999;
	int prev_sel = -1;
	bool dirty = true;
	bool prev_up = false, prev_down = false, prev_left = false, prev_right = false;
	uint16_t chosen = (uint16_t)(sel + 1);

	while (!vm_restart_requested()) {
		vm_peek();
		bool up = input_down(INPUT_UP);
		bool dn = input_down(INPUT_DOWN);
		bool lt = input_down(INPUT_LEFT);
		bool rt = input_down(INPUT_RIGHT);
		bool activate = input_down(INPUT_ACTIVATE);
		bool cancel = input_down(INPUT_CANCEL);

		unsigned mx = 0, my = 0;
		cursor_get_pos(&mx, &my);
		uint32_t cur_tap_seq = ai5_touch_get_tap_seq();

		int hit = -1;
		if (a6) {
			uint16_t aid = dj3_a6_hit_buf(a6->data, a6->size, (int)mx, (int)my);
			if (aid < 6)
				hit = (int)aid;
		} else {
			for (int id = 0; id < 6; id++) {
				if ((int)mx >= btn_dx[id] && (int)mx < btn_dx[id] + btn_w[id]
						&& (int)my >= btn_dy[id] && (int)my < btn_dy[id] + btn_h[id]) {
					hit = id;
					break;
				}
			}
		}

		bool fresh_touch = (cur_tap_seq != prev_tap_seq);
		if (fresh_touch) {
			prev_tap_seq = cur_tap_seq;
			prev_mx = mx;
			prev_my = my;
			pointer_mode = true;
			pending_touch_tap = true;
			hover = (hit >= 0 && enabled[hit]) ? hit : -1;
			if (hover >= 0) sel = hover;
		} else if (!activate && (mx != prev_mx || my != prev_my)) {
			prev_mx = mx;
			prev_my = my;
			pointer_mode = true;
			pending_touch_tap = false;
			hover = (hit >= 0 && enabled[hit]) ? hit : -1;
			if (hover >= 0) sel = hover;
		} else if (pointer_mode) {
			prev_mx = mx;
			prev_my = my;
			hover = (hit >= 0 && enabled[hit]) ? hit : -1;
		} else {
			prev_mx = mx;
			prev_my = my;
			hover = -1;
		}

		/* D-pad navigation among enabled buttons in 2x3 grid */
		int nav_dir = 0;
		if (lt && !prev_left) nav_dir = -1;
		else if (rt && !prev_right) nav_dir = 1;
		else if ((up && !prev_up) || (dn && !prev_down)) {
			pointer_mode = false;
			pending_touch_tap = false;
			hover = -1;
			/* Toggle row in same column if enabled, else step */
			int gpos = 0;
			for (int k = 0; k < 6; k++) if (grid_order[k] == sel) { gpos = k; break; }
			int alt = grid_order[(gpos + 3) % 6];
			if (enabled[alt]) {
				sel = alt;
			} else {
				nav_dir = (dn && !prev_down) ? 1 : -1;
			}
		}
		if (nav_dir != 0) {
			pointer_mode = false;
			pending_touch_tap = false;
			hover = -1;
			int gpos = 0;
			for (int k = 0; k < 6; k++) if (grid_order[k] == sel) { gpos = k; break; }
			for (int step = 1; step <= 6; step++) {
				int cand = grid_order[(gpos + nav_dir * step + 6) % 6];
				if (enabled[cand]) {
					sel = cand;
					break;
				}
			}
		}
		prev_up = up;
		prev_down = dn;
		prev_left = lt;
		prev_right = rt;

		if (dirty || hover != prev_hover || sel != prev_sel) {
			SDL_Rect panel_r = { 0, 452, DJ3_VIEW_W, 148 };
			SDL_FillRect(ov, &panel_r, clear);
			/* Base bar (0, 0, 800, 148) -> (0, 452) */
			dj3_blit_cg_to_rgba32(part5, 0, 0, DJ3_VIEW_W, 148, ov, 0, 452, true);
			/* Disabled slots 0..4 (AI5WIN.exe 0x491000..0x4910ee) */
			for (int i = 0; i < 5; i++) {
				int row = i / 3, col = i % 3;
				int sx = col * 264;
				int sy = row * 288 + 364;
				if (i == 3 && mem_get_var4(4331) == 1) sy = 724;
				if (i == 4 && mem_get_var4(4332) == 1) sy = 724;
				dj3_blit_cg_to_rgba32(part5, sx, sy, 264, 72,
						ov, col * 268, 452 + row * 72 + 4, false);
			}
			/* Enabled buttons (AI5WIN.exe 0x491114..0x4913d6) */
			int active_hi = (hover >= 0) ? hover : (!pointer_mode ? sel : -1);
			for (int id = 0; id < 6; id++) {
				if (!enabled[id])
					continue;
				int st = (id == active_hi) ? 1 : 0;
				dj3_blit_cg_to_rgba32(part5, btn_sx[id], btn_sy0[id] + st * btn_step[id],
						btn_w[id], btn_h[id], ov, btn_dx[id], btn_dy[id], false);
				if (!pointer_mode && id == sel) {
					/* Crisp gold focus frame for D-pad / virtual gamepad visibility */
					uint32_t gold = SDL_MapRGBA(ov->format, 255, 224, 96, 255);
					SDL_Rect t = { btn_dx[id] + 2, btn_dy[id] + 2, btn_w[id] - 4, 3 };
					SDL_Rect b = { btn_dx[id] + 2, btn_dy[id] + btn_h[id] - 5, btn_w[id] - 4, 3 };
					SDL_Rect l = { btn_dx[id] + 2, btn_dy[id] + 2, 3, btn_h[id] - 4 };
					SDL_Rect r = { btn_dx[id] + btn_w[id] - 5, btn_dy[id] + 2, 3, btn_h[id] - 4 };
					SDL_FillRect(ov, &t, gold);
					SDL_FillRect(ov, &b, gold);
					SDL_FillRect(ov, &l, gold);
					SDL_FillRect(ov, &r, gold);
				}
			}
			gfx_overlay_disable(0);
			gfx_overlay_enable(1);
			gfx_dirty(gfx.screen, 0, 452, DJ3_VIEW_W, 148);
			gfx_update();
			prev_hover = hover;
			prev_sel = sel;
			dirty = false;
		}

		if (activate) {
			bool touch_activate = fresh_touch || pending_touch_tap;
			pending_touch_tap = false;
			_input_wait_until_up(INPUT_ACTIVATE);
			prev_tap_seq = ai5_touch_get_tap_seq();
			if (touch_activate) {
				if (hit >= 0 && enabled[hit]) {
					chosen = (uint16_t)(hit + 1);
					break;
				} else if (enabled_count == 1 && single_id >= 0) {
					/* Single remaining button ("何もしない"): accept tap anywhere */
					chosen = (uint16_t)(single_id + 1);
					break;
				}
			} else {
				int pick = (pointer_mode && hover >= 0) ? hover : sel;
				if (pick >= 0 && enabled[pick]) {
					chosen = (uint16_t)(pick + 1);
					break;
				}
			}
		} else if (cancel && enabled_count == 1 && single_id >= 0) {
			_input_wait_until_up(INPUT_CANCEL);
			chosen = (uint16_t)(single_id + 1);
			break;
		}
		vm_delay(16);
	}

	SDL_Rect panel_r = { 0, 452, DJ3_VIEW_W, 148 };
	SDL_FillRect(ov, &panel_r, clear);
	gfx_overlay_disable(1);
	if (prev_ov0)
		gfx_overlay_enable(0);
	gfx_dirty(gfx.screen, 0, 452, DJ3_VIEW_W, 148);
	gfx_update();

	cg_free(part5);
	if (a6) archive_data_release(a6);
	d2008_clear_menu_group(100);
	mem_set_var16(18, chosen);
}

/* UTIL[70]: CDressSelect (AI5WIN.exe 0x470ce0 / 0x470f30): unlocked var4[4031..4051] picker -> v16[18] */
static void dj3_util_dress_select(void)
{
	int unlocked[21];
	int count = 0;
	for (int i = 0; i < 21; i++) {
		if (mem_get_var4((uint32_t)(4031 + i)) == 1)
			unlocked[count++] = i;
	}
	if (count == 0) {
		mem_set_var16(18, 0);
		return;
	}

	struct archive_data *a6 = asset_data_load("dressselect.a6");
	gfx_copy(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 0, 0, 0, 14);

	int idx = 0;
	uint16_t result = 0;
	bool dirty = true;
	bool prev_lmb = false, prev_rmb = false, prev_left = false, prev_right = false;

	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);

	const SDL_Rect r_prev = { 210, 320, 110, 44 };
	const SDL_Rect r_next = { 480, 320, 110, 44 };
	const SDL_Rect r_ok   = { 240, 386, 140, 46 };
	const SDL_Rect r_back = { 420, 386, 140, 46 };

	while (!vm_restart_requested()) {
		vm_peek();
		unsigned ux = 0, uy = 0;
		cursor_get_pos(&ux, &uy);
		int mx = (int)ux, my = (int)uy;
		uint16_t hit = a6 ? dj3_a6_hit_buf(a6->data, a6->size, mx, my) : 0xffff;
		bool lmb = input_down(INPUT_ACTIVATE);
		bool rmb = input_down(INPUT_CANCEL);
		bool lt = input_down(INPUT_LEFT);
		bool rt = input_down(INPUT_RIGHT);

		if (lt && !prev_left && idx > 0) { idx--; dirty = true; }
		if (rt && !prev_right && idx + 1 < count) { idx++; dirty = true; }
		prev_left = lt;
		prev_right = rt;

		if (rmb && !prev_rmb) {
			_input_wait_until_up(INPUT_CANCEL);
			result = 0;
			break;
		}
		if (lmb && !prev_lmb) {
			bool in_prev = (mx >= r_prev.x && mx < r_prev.x + r_prev.w && my >= r_prev.y && my < r_prev.y + r_prev.h);
			bool in_next = (mx >= r_next.x && mx < r_next.x + r_next.w && my >= r_next.y && my < r_next.y + r_next.h);
			bool in_ok   = (mx >= r_ok.x && mx < r_ok.x + r_ok.w && my >= r_ok.y && my < r_ok.y + r_ok.h);
			bool in_back = (mx >= r_back.x && mx < r_back.x + r_back.w && my >= r_back.y && my < r_back.y + r_back.h);

			if ((in_prev || hit == 0x0100) && idx > 0) {
				idx--;
				dirty = true;
			} else if ((in_next || hit == 0x0101) && idx + 1 < count) {
				idx++;
				dirty = true;
			} else if (in_back || hit == 0x0200) {
				_input_wait_until_up(INPUT_ACTIVATE);
				result = 0;
				break;
			} else if (in_ok || hit == 0x0201 || hit == 0x0000 || (!in_prev && !in_next && !a6)) {
				_input_wait_until_up(INPUT_ACTIVATE);
				result = (uint16_t)(4031 + unlocked[idx]);
				break;
			} else if (hit == 0xffff && !in_prev && !in_next && !in_back) {
				/* Gamepad A / Enter confirm */
				_input_wait_until_up(INPUT_ACTIVATE);
				result = (uint16_t)(4031 + unlocked[idx]);
				break;
			}
		}
		prev_lmb = lmb;
		prev_rmb = rmb;

		if (dirty) {
			gfx_copy(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 14, 0, 0, 0);
			gfx_blend_fill(180, 220, 440, 236, 0, 0x161b2e, 230);
			gfx_blend_fill(r_prev.x, r_prev.y, r_prev.w, r_prev.h, 0, idx > 0 ? 0x2c3c60 : 0x222634, 235);
			gfx_blend_fill(r_next.x, r_next.y, r_next.w, r_next.h, 0, idx + 1 < count ? 0x2c3c60 : 0x222634, 235);
			gfx_blend_fill(r_ok.x, r_ok.y, r_ok.w, r_ok.h, 0, 0x2a5a3a, 240);
			gfx_blend_fill(r_back.x, r_back.y, r_back.w, r_back.h, 0, 0x5c2a2a, 240);
			SDL_Surface *s0 = gfx_get_surface(0);
			SDL_Color white = { 255, 255, 255, 255 };
			SDL_Color gold  = { 255, 235, 130, 255 };
			char buf[96];
			ui_draw_text(s0, 290, 240, "COSTUME SELECT", gold);
			snprintf(buf, sizeof(buf), "Costume #%d  (%d / %d)", unlocked[idx] + 1, idx + 1, count);
			ui_draw_text(s0, 290, 280, buf, white);
			ui_draw_text(s0, r_prev.x + 24, r_prev.y + 14, "< PREV", white);
			ui_draw_text(s0, r_next.x + 24, r_next.y + 14, "NEXT >", white);
			ui_draw_text(s0, r_ok.x + 48,   r_ok.y + 15,   "OK", gold);
			ui_draw_text(s0, r_back.x + 34, r_back.y + 15, "CANCEL", white);
			gfx_update();
			dirty = false;
		}
		vm_delay(16);
	}

	gfx_copy(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 14, 0, 0, 0);
	gfx_update();
	if (a6) archive_data_release(a6);
	mem_set_var16(18, result);
}

/* UTIL[1400]: CElfSou (All-Elf opponent picker -> f4[0..3], v16[18]) */
static void dj3_util_elfsou(void)
{
	struct cg *bg = asset_cg_load("allelf_bg.gcc");
	struct archive_data *a6 = asset_data_load("allelf.a6");
	gfx_copy(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 0, 0, 0, 14);
	if (bg)
		gfx_draw_cg_at(0, bg, 0, 0);

	int picks[3] = { 1, 2, 3 };
	int sel = 0;
	bool dirty = true;
	bool prev_lmb = false, prev_rmb = false;
	uint16_t result = 0;

	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);

	while (!vm_restart_requested()) {
		vm_peek();
		unsigned ux = 0, uy = 0;
		cursor_get_pos(&ux, &uy);
		uint16_t hit = a6 ? dj3_a6_hit_buf(a6->data, a6->size, (int)ux, (int)uy) : 0xffff;
		bool lmb = input_down(INPUT_ACTIVATE);
		bool rmb = input_down(INPUT_CANCEL);

		if (rmb && !prev_rmb) {
			_input_wait_until_up(INPUT_CANCEL);
			result = 0;
			break;
		}
		if (lmb && !prev_lmb) {
			if (hit < 39) {
				int cid = (int)hit + 1;
				bool dup = (picks[0] == cid || picks[1] == cid || picks[2] == cid);
				if (!dup) {
					picks[sel] = cid;
					sel = (sel + 1) % 3;
					dirty = true;
				}
			} else if (ux >= 560 && uy >= 520) {
				/* Bottom-right start button area */
				_input_wait_until_up(INPUT_ACTIVATE);
				result = 1;
				break;
			} else if (ux <= 200 && uy >= 520) {
				_input_wait_until_up(INPUT_ACTIVATE);
				result = 0;
				break;
			}
		}
		prev_lmb = lmb;
		prev_rmb = rmb;

		if (dirty) {
			if (bg) gfx_draw_cg_at(0, bg, 0, 0);
			SDL_Surface *s0 = gfx_get_surface(0);
			gfx_blend_fill(550, 524, 230, 58, 0, 0x204080, 220);
			gfx_blend_fill(20, 524, 170, 58, 0, 0x502020, 220);
			SDL_Color white = { 255, 255, 255, 255 };
			char info[96];
			snprintf(info, sizeof(info), "START (#%d,#%d,#%d)", picks[0], picks[1], picks[2]);
			ui_draw_text(s0, 566, 544, info, white);
			ui_draw_text(s0, 58, 544, "BACK / EXIT", white);
			gfx_update();
			dirty = false;
		}
		vm_delay(16);
	}

	if (result == 1) {
		mem_set_var4(0, 0);
		mem_set_var4(1, (uint8_t)picks[0]);
		mem_set_var4(2, (uint8_t)picks[1]);
		mem_set_var4(3, (uint8_t)picks[2]);
	}
	gfx_copy(0, 0, DJ3_VIEW_W, DJ3_VIEW_H, 14, 0, 0, 0);
	gfx_update();
	if (bg) cg_free(bg);
	if (a6) archive_data_release(a6);
	mem_set_var16(18, result);
}

/* ======================== UTIL Dispatcher & Lifecycle ======================== */

bool dj3_handle_util(uint32_t no, struct param_list *params)
{
	switch (no) {
	case 10:
		dj3_util_charselect(params);
		return true;
	case 11:
		dj3_util_parallax_pan();
		return true;
	case 12:
		dj3_util_free_scroll();
		return true;
	case 13:
		/* CPrizeSelect (AI5WIN.exe 0x490e60 / 0x491617): authentic bottom panel + fallback */
		dj3_util_prize_select();
		return true;
	case 20:
		dj3_util_rule_wipe(params);
		return true;
	case 21:
		dj3_util_crossfade(params);
		return true;
	case 22:
		dj3_util_load_face_cg(params, true);
		return true;
	case 23:
		dj3_util_load_face_cg(params, false);
		return true;
	case 30:
		/* Menu bar enable/disable no-op on SDL/Android */
		return true;
	case 50:
		dj3_util_load_char_cg(params);
		return true;
	case 51:
		dj3_util_encounter_pick(params);
		return true;
	case 60:
		/* CMission (AI5WIN.exe 0x40bbf3): return 0 (no mission accepted) */
		mem_set_var16(18, 0);
		return true;
	case 70:
		dj3_util_dress_select();
		return true;
	case 80:
		/* CMahjonggHistoryRoom: close cleanly on tap/cancel */
		return true;
	case 90:
		mem_set_var16(18, dj3_yesno_dialog("oma_sc_dl.gcc") ? 1u : 0u);
		return true;
	case 100:
		/* CWallInst (Windows desktop wallpaper installer): no-op */
		return true;
	case 110:
		dj3_util_snap_cursor(params);
		return true;
	case 500:
		dj3_meswnd.btn_state = params->nr_params > 1 ? (int)vm_expr_param(params, 1) : 0;
		if (dj3_meswnd.visible)
			dj3_meswnd_render();
		return true;
	case 1000:
		dj3_util_mahjong(params);
		return true;
	case 1200:
		dj3_util_koban();
		return true;
	case 1300:
		dj3_util_eki();
		return true;
	case 1400:
		dj3_util_elfsou();
		return true;
	case 1500:
		/* AI5WIN.exe 0x47cb40: zero 47 Mahjong stats records (0x31f0 B) at memory_raw + 0x2ec8 */
		if (0x2ec8u + 0x31f0u <= sizeof(struct memory))
			memset(memory_raw + 0x2ec8u, 0, 0x31f0u);
		return true;
	case 10000:
		/* CNormalSelect: modal menu selection over group 100 */
		d2008_run_normal_select_group(100);
		return true;
	default:
		return false;
	}
}

void dj3_on_save_load(void)
{
	dj3_tm_free();
	memset(dj3_cg_cache, 0, sizeof(dj3_cg_cache));
	dj3_cs.parlour_id = 0;
	dj3_cs.forced_match = false;
	dj3_cs.a6_sz = 0;
	for (int i = 0; i < 3; i++)
		dj3_cs.top_slot[i] = -1;
	for (int i = 0; i < 6; i++)
		dj3_cs.bottom_slot[i] = -1;
	dj3_meswnd.visible = false;
	dj3_meswnd.btn_state = 0;
	dj3_meswnd_render();
	for (unsigned ch = 0; ch < 3; ch++)
		audio_se_stop(ch);
	audio_voice_stop(0);
	audio_voice_stop(1);
}

void dj3_init(void)
{
	dj3_fini();
	memset(dj3_cg_cache, 0, sizeof(dj3_cg_cache));
	dj3_mj_init();
}

void dj3_fini(void)
{
	dj3_tm_free();
	if (dj3_meswnd.waku) {
		cg_free(dj3_meswnd.waku);
		dj3_meswnd.waku = NULL;
	}
	memset(&dj3_meswnd, 0, sizeof(dj3_meswnd));
	dj3_mj_fini();
}
