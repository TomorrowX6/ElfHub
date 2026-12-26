/* Copyright (C) 2024 Nunuhara Cabbage <nunuhara@haniwa.technology>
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

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <SDL.h>

#include "nulib.h"
#include "nulib/file.h"
#include "nulib/little_endian.h"
#include "nulib/string.h"
#include "nulib/utfsjis.h"
#include "ai5/anim.h"
#include "ai5/arc.h"
#include "ai5/cg.h"
#include "ai5/lzss.h"
#include "ai5/mes.h"

#include "ai5.h"
#include "ai5_android.h"
#include "ai5_ai_translate.h"
#include "ai5_encoding.h"
#if defined(ELFHUB_IOS) || defined(ELFHUB_SWITCH)
#include "elfhub_platform.h"
#endif
#include "asset.h"
#include "audio.h"
#include "cursor.h"
#include "datsuijan3.h"
#include "dk4_scene.h"
#include "game.h"
#include "gfx_private.h"
#include "input.h"
#include "map.h"
#include "memory.h"
#include "savedata.h"
#include "sys.h"
#include "texthook.h"
#include "vm_private.h"

/*
 * Doukyuusei Original (2008 AI5WIN rewrite) memory layout:
 *   0x0000..0x007F : mes_name[128]
 *   0x0080..0x107F : var4[4096]
 *   0x1080..0x1083 : sysvar16_ptr (= 0x10b8)
 *   0x1084..0x10B7 : var16[26]
 *   0x10B8..0x10EB : sysvar16[26] ([0]=HEAP=0x1248, [1]=DST_SURFACE, [2]=FLAGS, ..., [23]=10)
 *   0x10EC..0x1153 : var32[26]
 *   0x1154..0x117F : sysvar32[11]
 *   0x1180..0x1247 : extra_vars (accessed via sv16[100..199])
 *   0x1248..0x1FFF : HEAP (player name at +0x1248, save slot notes at +0x12ac..+0x14a0)
 */
#define D2008_MES_NAME_SIZE 128
#define D2008_VAR4_SIZE     4096
#define D2008_MEM16_SIZE    0x2000

#define D2008_VAR4_OFF      D2008_MES_NAME_SIZE
#define D2008_SV16_PTR_OFF  (D2008_VAR4_OFF + D2008_VAR4_SIZE)
#define D2008_VAR16_OFF     (D2008_SV16_PTR_OFF + 4)
#define D2008_SYSVAR16_OFF  (D2008_VAR16_OFF + 26 * 2)
#define D2008_VAR32_OFF     (D2008_SYSVAR16_OFF + 26 * 2)
#define D2008_SYSVAR32_OFF  (D2008_VAR32_OFF + 26 * 4)
#define D2008_EXTRA_OFF     0x1180
#define D2008_HEAP_OFF      0x1248
#define D2008_NAME_OFF      0x1248
#define D2008_SAVENOTE_OFF  0x12ac
#define D2008_SAVELATEST_OFF 0x14a0

_Static_assert(D2008_SYSVAR16_OFF == 0x10b8);
_Static_assert(D2008_VAR32_OFF == 0x10ec);
_Static_assert(D2008_SYSVAR32_OFF == 0x1154);

/* Dynamic layout helpers shared across all 8 Cai5* games (var4 = 0x1000 / 0x2000 / 0x6000) */
static inline uint32_t cai5_var4_size(void)    { return (game && game->var4_size) ? game->var4_size : D2008_VAR4_SIZE; }
static inline uint32_t cai5_mem16_size(void)   { return (game && game->mem16_size) ? game->mem16_size : D2008_MEM16_SIZE; }
static inline uint32_t cai5_sv16_ptr_off(void) { return D2008_VAR4_OFF + cai5_var4_size(); }
static inline uint32_t cai5_var16_off(void)    { return cai5_sv16_ptr_off() + 4u; }
static inline uint32_t cai5_sv16_off(void)     { return cai5_var16_off() + 26u * 2u; }
static inline uint32_t cai5_var32_off(void)    { return cai5_sv16_off() + 26u * 2u; }
static inline uint32_t cai5_sv32_off(void)     { return cai5_var32_off() + 26u * 4u; }
static inline uint32_t cai5_extra_off(void)    { return cai5_sv32_off() + 11u * 4u; }
static inline uint32_t cai5_extra_size(void)   { return (game && game->id == GAME_DATSUIJAN3) ? 0x190u : 0xc8u; }
static inline uint32_t cai5_heap_off(void)     { return cai5_extra_off() + cai5_extra_size(); }
static inline unsigned cai5_staging_surf(void) { return (game && game->id == GAME_DATSUIJAN3) ? 13u : 10u; }
static inline unsigned cai5_backup_surf(void)  { return (game && game->id == GAME_DATSUIJAN3) ? 14u : 11u; }
static inline unsigned cai5_view_w(void)       { return (gfx_view.w > 0) ? gfx_view.w : ((game && game->view.w) ? game->view.w : 640u); }
static inline unsigned cai5_view_h(void)       { return (gfx_view.h > 0) ? gfx_view.h : ((game && game->view.h) ? game->view.h : 480u); }

/* Full memory_raw buffer layout (inside memory.file_data >= 0x12000) */
#define D2008_LIB_RAW_OFF       0x100000u  /* 512 KB: LIBLARY.LIB */
#define D2008_LIB2_RAW_OFF      0x180000u  /* 512 KB: secondary .LIB */
#define D2008_ANIM_RAW_OFF      0x200000u  /* 512 KB: .A / .AX animation data */
#define D2008_A6_RAW_OFF        0x280000u  /* 512 KB: .A6 hotspot data */
#define D2008_FILEDATA_RAW_OFF  0x300000u  /* 1 MB: .mpx/.ccd/.eve/.bin */
#define D2008_CG_RAW_OFF        0x400000u  /* 2 MB: cg buffer (sv32[4] + 0x100000) */
#define D2008_SCRATCH_RAW_OFF   0x600000u  /* 512 KB: scratch */
#define D2008_MAPDATA_RAW_OFF   0x680000u  /* 512 KB: map_data */

/* Flags bits in sysvar16[2] */
#define D2008_FLAG_ANIM_ENABLE    0x0002u
#define D2008_FLAG_MENU_RETURN    0x0004u
#define D2008_FLAG_RETURN         0x0008u
#define D2008_FLAG_LOG_ENABLE     0x0010u
#define D2008_FLAG_LOG_TEXT       0x0020u
#define D2008_FLAG_LOG            0x0040u
#define D2008_FLAG_LOG_SYS        0x0080u
#define D2008_FLAG_ANIM_AUTO_HALT 0x0400u
#define D2008_FLAG_STRLEN         0x0800u
#define D2008_FLAG_DISP_EFFECT    0x2000u

/* ======================== VM State ======================== */

#define D2008_MAX_ARGS        4096
#define D2008_MAX_SUBS        512
#define D2008_MAX_MENUGROUPS  128
#define D2008_MAX_MENU_ITEMS  64
#define D2008_MAX_PROC_STACK  16

struct d2008_sub {
	uint8_t *code;
	uint32_t ptr;
};

struct d2008_menu_item {
	uint8_t *code;
	uint32_t ptr;
	uint32_t param0;
};

struct d2008_menu_group {
	struct d2008_menu_item items[D2008_MAX_MENU_ITEMS];
	unsigned count;
};

static uint32_t d2008_args[D2008_MAX_ARGS];
static struct d2008_sub d2008_subs[D2008_MAX_SUBS];
static struct d2008_menu_group d2008_menu_groups[D2008_MAX_MENUGROUPS];
static struct d2008_menu_group d2008_active_menu;
static unsigned d2008_cur_menu_group = 0;

static struct vm_pointer d2008_proc_stack[D2008_MAX_PROC_STACK][VM_MAX_PROCEDURES];
static unsigned d2008_proc_stack_ptr = 0;

/* Label capture mode for CNormalSelect */
static bool d2008_capture_text = false;
static char d2008_captured_text[512];
static size_t d2008_captured_len = 0;

/* ======================== 2008 Backlog ======================== */

#define D2008_BACKLOG_MAX     66
#define D2008_BACKLOG_BUFSZ   2048
#define D2008_BACKLOG_TAG     0x70000000u
#define D2008_BACKLOG_TAGMASK 0x70000000u

struct d2008_backlog_entry {
	uint8_t code[D2008_BACKLOG_BUFSZ];
	size_t code_len;
	char text[D2008_BACKLOG_BUFSZ];
	size_t text_len;
	uint32_t voice_id;
	bool committed;
};

static struct d2008_backlog_entry d2008_backlog[D2008_BACKLOG_MAX];
static unsigned d2008_backlog_count = 0;

/* ======================== MesSkip Bitset ======================== */

#define D2008_MESSKIP_SIZE 5000
static uint8_t d2008_messkip[D2008_MESSKIP_SIZE];

/* ======================== INI Runtime Store ======================== */

#define D2008_MAX_INI_KV 64
struct d2008_ini_kv {
	char section[64];
	char key[64];
	int value;
};
static struct d2008_ini_kv d2008_ini_kv[D2008_MAX_INI_KV];
static unsigned d2008_ini_kv_count = 0;

/* ======================== 2008 .A Animation Engine ======================== */

#define D2008_ANIM_GROUPS  10
#define D2008_ANIM_SUBS    32
#define D2008_ANIM_SLOTS   (D2008_ANIM_GROUPS * D2008_ANIM_SUBS)
#define D2008_ANIM_FRAME_MS 16

enum d2008_anim_state {
	D2008_ANIM_HALTED = 0,
	D2008_ANIM_RUNNING = 1,
	D2008_ANIM_STOPPING = 2,
	D2008_ANIM_PAUSED = 3,
};

struct d2008_anim_stream {
	enum d2008_anim_state state;
	uint8_t *base;
	uint32_t stream_off;
	uint32_t ip;
	uint32_t stall;
	bool uninterruptible;
	uint32_t loop1_start, loop1_count;
	uint32_t loop2_start, loop2_count;
};

static struct d2008_anim_stream d2008_anims[D2008_ANIM_SLOTS];
static uint32_t d2008_anim_last_tick = 0;

/* ======================== CMesWnd Overlay State ======================== */

static struct {
	bool mes_visible;
	bool status_visible;
	int status_y;          /* 360 (above mes box) or 448 (bottom bar) */
	bool status_rendered;
	SDL_Surface *status_surf; /* 640x32 RGB24 pre-rendered statusbar */
	bool overlay_dirty;
	bool mes_dirty;
	bool status_dirty;
	bool prev_mes_visible;
	bool prev_status_visible;
	int prev_status_y;
} d2008_meswnd = {0};

/* Nonomura SYS[21] message windows: 0 = text (surface 6 band 0), 1 = choices (surface 6 at screen
 * coords), 2 = dialogs (surface 3 at screen coords) */
static struct {
	bool visible;
	int x, y, w, h;
} nn_win[3];
static bool nn_win_dirty;

/* Datsuijan 3 staged voice slots (SYS[7] sub=2 stages, sub=3 plays, sub=4 checks playing) */
static char dj3_staged_voice[2][64];
static bool dj3_voice_pending[2];
static uint32_t cai5_name_buf_off = 0;
static SDL_Rect senkitan_message_rect;
static const SDL_Rect senkitan_choice_rect = { 0, 312, 640, 164 };
enum { SENKITAN_CHOICE_OVERLAY = 2 };
static SDL_Rect kakyuusei2_message_rect;
static void kakyuusei2_map_fini(void);

/* Forward declarations */
static void d2008_meswnd_refresh_overlay(void);
static void nn_win_render(void);
static void nn_win_mark_dirty(unsigned surface);
static void d2008_meswnd_update_statusbar(void);
static void d2008_anim_halt_all(void);
static void d2008_anim_tick(void);
static uint16_t d2008_saveload_dialog_run(bool is_load);

/* ======================== Helpers ======================== */

static uint8_t *d2008_raw_ptr(uint32_t raw_off, size_t min_size)
{
	if ((uint64_t)raw_off + min_size > sizeof(struct memory))
		return NULL;
	return memory_raw + raw_off;
}

static char *d2008_save_file_path(const char *filename, bool for_write)
{
	if (config.save_dir && config.save_dir[0]) {
		if (for_write) {
			if (mkdir_p(config.save_dir) < 0)
				WARNING("mkdir_p(%s) failed", config.save_dir);
		}
		char *p = path_join(config.save_dir, filename);
		if (for_write)
			return p;
		if (file_exists(p))
			return p;
		free(p);
	}
	if (!for_write) {
		char *p = path_get_icase(filename);
		if (p)
			return p;
		if (game && game->id == GAME_DATSUIJAN3 && !strchr(filename, '/') && !strchr(filename, '\\')) {
			char sub[128];
			snprintf(sub, sizeof(sub), "savedatsui3/%s", filename);
			p = path_get_icase(sub);
			if (p)
				return p;
		}
	}
	return xstrdup(filename);
}

static int d2008_ini_get(const char *section, const char *key, int defval)
{
	for (unsigned i = 0; i < d2008_ini_kv_count; i++) {
		if (!strcasecmp(d2008_ini_kv[i].section, section)
				&& !strcasecmp(d2008_ini_kv[i].key, key))
			return d2008_ini_kv[i].value;
	}
	if (!strcasecmp(section, "DispEffect") && !strcasecmp(key, "IsPlay"))
		return config.d2008.disp_effect;
	if (!strcasecmp(section, "Msg")) {
		if (!strcasecmp(key, "IsOneMes")) return config.d2008.is_one_mes;
		if (!strcasecmp(key, "IsAutoMes")) return config.d2008.is_auto_mes;
		if (!strcasecmp(key, "AutoMesSpeed")) return config.d2008.auto_mes_speed;
	}
	return defval;
}

static void d2008_ini_set(const char *section, const char *key, int val)
{
	if (!strcasecmp(section, "DispEffect") && !strcasecmp(key, "IsPlay"))
		config.d2008.disp_effect = val;
	else if (!strcasecmp(section, "Msg")) {
		if (!strcasecmp(key, "IsOneMes")) config.d2008.is_one_mes = val;
		else if (!strcasecmp(key, "IsAutoMes")) config.d2008.is_auto_mes = val;
		else if (!strcasecmp(key, "AutoMesSpeed")) config.d2008.auto_mes_speed = val;
	}
	for (unsigned i = 0; i < d2008_ini_kv_count; i++) {
		if (!strcasecmp(d2008_ini_kv[i].section, section)
				&& !strcasecmp(d2008_ini_kv[i].key, key)) {
			d2008_ini_kv[i].value = val;
			return;
		}
	}
	if (d2008_ini_kv_count < D2008_MAX_INI_KV) {
		struct d2008_ini_kv *kv = &d2008_ini_kv[d2008_ini_kv_count++];
		snprintf(kv->section, sizeof(kv->section), "%s", section);
		snprintf(kv->key, sizeof(kv->key), "%s", key);
		kv->value = val;
	}
}

int d2008_ini_get_public(const char *section, const char *key, int defval)
{
	return d2008_ini_get(section, key, defval);
}

void d2008_ini_set_public(const char *section, const char *key, int val)
{
	d2008_ini_set(section, key, val);
}

static bool d2008_disp_effect_enabled(void)
{
	if (config.transition_speed <= 0.0)
		return false;
	if (d2008_ini_get("DispEffect", "IsPlay", config.d2008.disp_effect) == 2)
		return false;
	return (mem_get_sysvar16(mes_sysvar16_flags) & D2008_FLAG_DISP_EFFECT) != 0;
}

/* ======================== Memory Init & Restore ======================== */

static void d2008_mem_restore(void)
{
	mem_set_sysvar16_ptr(cai5_sv16_off());
	mem_set_sysvar16(0, (uint16_t)cai5_heap_off());
	mem_set_sysvar16(23, (uint16_t)cai5_staging_surf()); /* staging surface index */

	mem_set_sysvar32(0, 0);
	mem_set_sysvar32(1, D2008_CG_RAW_OFF);
	mem_set_sysvar32(2, D2008_ANIM_RAW_OFF);
	mem_set_sysvar32(3, D2008_A6_RAW_OFF);
	mem_set_sysvar32(4, D2008_FILEDATA_RAW_OFF);
	mem_set_sysvar32(5, D2008_LIB_RAW_OFF);
	mem_set_sysvar32(6, D2008_SCRATCH_RAW_OFF);
	mem_set_sysvar32(7, D2008_MAPDATA_RAW_OFF);
	if (mem_get_sysvar32(9) == 0)
		mem_set_sysvar32(9, 0x00ff00);
}

static void d2008_mem_init(void)
{
	memory_ptr.mes_name = memory_raw;
	memory_ptr.var4 = memory_raw + D2008_VAR4_OFF;
	memory_ptr.system_var16_ptr = memory_raw + cai5_sv16_ptr_off();
	memory_ptr.var16 = memory_raw + cai5_var16_off();
	memory_ptr.system_var16 = memory_raw + cai5_sv16_off();
	memory_ptr.var32 = memory_raw + cai5_var32_off();
	memory_ptr.system_var32 = memory_raw + cai5_sv32_off();

	uint16_t flags = D2008_FLAG_ANIM_ENABLE | D2008_FLAG_ANIM_AUTO_HALT
			| D2008_FLAG_DISP_EFFECT | 0x8000u;
	if (config.d2008.disp_effect == 2)
		flags &= ~D2008_FLAG_DISP_EFFECT;
	mem_set_sysvar16(mes_sysvar16_flags, flags);
	mem_set_sysvar16(mes_sysvar16_dst_surface, 0);
	mem_set_sysvar16(mes_sysvar16_text_start_x, 0);
	mem_set_sysvar16(mes_sysvar16_text_start_y, 0);
	mem_set_sysvar16(mes_sysvar16_text_end_x, (uint16_t)cai5_view_w());
	mem_set_sysvar16(mes_sysvar16_text_end_y, (uint16_t)cai5_view_h());
	mem_set_sysvar16(mes_sysvar16_font_width, 16);
	mem_set_sysvar16(mes_sysvar16_font_height, 16);
	mem_set_sysvar16(mes_sysvar16_font_weight, 0);
	mem_set_sysvar16(mes_sysvar16_char_space, 16);
	mem_set_sysvar16(mes_sysvar16_line_space, 16);
	mem_set_sysvar32(9, 0x00ff00);

	d2008_mem_restore();
}

static unsigned dk4_background_surface;
static struct dk4_scene dk4_scene;
static SDL_Rect dk4_viewport;
static bool dk4_scene_visible;
static float dk4_scene_alpha_cut;
enum { DK4_LOADING_OVERLAY = 1, DK4_SCENE_OVERLAY = 2, DK4_MESSAGE_OVERLAY = 3 };
static char dk4_speaker[VM_TXT_BUF_SIZE];

static void dk4_present_scene(void);

static void dk4_hide_scene(void)
{
	dk4_viewport = (SDL_Rect){0};
	dk4_scene_visible = false;
	dk4_scene_alpha_cut = 0.0f;
	gfx_overlay_disable(DK4_SCENE_OVERLAY);
}

static void dk4_unload_scene(void)
{
	dk4_scene_free(&dk4_scene);
	dk4_hide_scene();
}

static void dk4_close_message(void)
{
	dk4_speaker[0] = '\0';
	gfx_overlay_disable(DK4_MESSAGE_OVERLAY);
}

static void d2008_init(void)
{
	senkitan_message_rect = (SDL_Rect){0};
	kakyuusei2_message_rect = (SDL_Rect){0};
	dk4_background_surface = 0;
	memset(d2008_args, 0, sizeof(d2008_args));
	memset(d2008_subs, 0, sizeof(d2008_subs));
	memset(d2008_menu_groups, 0, sizeof(d2008_menu_groups));
	memset(&d2008_active_menu, 0, sizeof(d2008_active_menu));
	d2008_cur_menu_group = 0;
	d2008_proc_stack_ptr = 0;
	d2008_capture_text = false;
	d2008_captured_len = 0;
	memset(d2008_backlog, 0, sizeof(d2008_backlog));
	d2008_backlog_count = 0;
	memset(d2008_messkip, 0, sizeof(d2008_messkip));
	memset(d2008_anims, 0, sizeof(d2008_anims));
	d2008_anim_last_tick = SDL_GetTicks();
	memset(d2008_ini_kv, 0, sizeof(d2008_ini_kv));
	d2008_ini_kv_count = 0;
	memset(dj3_staged_voice, 0, sizeof(dj3_staged_voice));
	memset(dj3_voice_pending, 0, sizeof(dj3_voice_pending));
	cai5_name_buf_off = 0;
	if (game && game->id == GAME_DATSUIJAN3 && cai5_var4_size() > 4500) {
		/* AI5WIN.exe 0x402825..0x4028dc: CONFIG.Sex -> var4[4000], MAHJONGG.CpuPower -> var4[4500] */
		mem_set_var4(4000, 1);
		mem_set_var4(4500, 1);
	}

	if (d2008_meswnd.status_surf) {
		SDL_FreeSurface(d2008_meswnd.status_surf);
	}
	memset(&d2008_meswnd, 0, sizeof(d2008_meswnd));
	d2008_meswnd.status_y = 360;
	d2008_meswnd.status_surf = SDL_CreateRGBSurfaceWithFormat(0, 640, 32,
			GFX_DIRECT_BPP, GFX_DIRECT_FORMAT);

	asset_effect_is_bgm = false;
	map_version = MAP_VERSION_NEW;
	text_antialias = true;
	gfx_text_set_colors(0x000000, 0xffffff);
	gfx_text_set_size(16, 0);
	gfx_alpha_fill(0, 0, (int)cai5_view_w(), (int)cai5_view_h(), 1, 0x00);
	gfx_overlay_disable(0);
	memset(nn_win, 0, sizeof(nn_win));
	nn_win_dirty = false;
	if (game && game->id == GAME_NONOMURA) {
		/* AI5WIN.exe 0x4070ec: system UI atlas (message frame, menu buttons) preloaded into surface 7 */
		struct cg *cg = asset_cg_load("MWAKU.GCC");
		if (cg) {
			gfx_draw_cg_at(7, cg, 0, 0);
			cg_free(cg);
		} else {
			WARNING("nonomura: failed to load MWAKU.GCC");
		}
	}
	if (game && game->id == GAME_DATSUIJAN3) {
		gfx_alpha_fill(0, 0, (int)cai5_view_w(), (int)cai5_view_h(), 2, 0x00);
		dj3_init();
	}
}

static void d2008_fini(void)
{
	if (game->id == GAME_KAKYUUSEI2)
		kakyuusei2_map_fini();
	if (game && game->id == GAME_DRAGON_KNIGHT4) {
		dk4_unload_scene();
		dk4_close_message();
		gfx_overlay_disable(DK4_LOADING_OVERLAY);
	}
	if (game && game->id == GAME_DATSUIJAN3) {
		dj3_fini();
	}
	d2008_anim_halt_all();
	if (d2008_meswnd.status_surf) {
		SDL_FreeSurface(d2008_meswnd.status_surf);
		d2008_meswnd.status_surf = NULL;
	}
	d2008_meswnd.mes_visible = false;
	d2008_meswnd.status_visible = false;
}

static void d2008_update(void)
{
	d2008_anim_tick();
	if (dk4_scene_alpha_cut > 0.0f)
		dk4_present_scene();
	if (d2008_meswnd.overlay_dirty) {
		d2008_meswnd_refresh_overlay();
	}
	if (nn_win_dirty)
		nn_win_render();
}

/* ======================== 2008 Backlog Helpers ======================== */

static void d2008_backlog_append_text(const char *str)
{
	uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
	if (!(flags & D2008_FLAG_LOG_ENABLE) || !(flags & D2008_FLAG_LOG_TEXT))
		return;
	if (d2008_backlog_count >= D2008_BACKLOG_MAX)
		return;
	struct d2008_backlog_entry *e = &d2008_backlog[d2008_backlog_count];
	size_t slen = strlen(str);
	if (e->text_len + slen + 1 < D2008_BACKLOG_BUFSZ) {
		memcpy(e->text + e->text_len, str, slen);
		e->text_len += slen;
		e->text[e->text_len] = '\0';
	}
	// Also append raw text opcode bytes for SYS[20] strlen farcall
	if (e->code_len + slen + 2 < D2008_BACKLOG_BUFSZ) {
		memcpy(e->code + e->code_len, str, slen);
		e->code_len += slen;
		e->code[e->code_len++] = 0x00;
		e->code[e->code_len] = 0x00;
	}
}

/* ======================== Text Drawing & Capturing ======================== */

static void d2008_draw_text_common(const char *text)
{
	if (!text || !text[0])
		return;

	if (d2008_capture_text) {
		size_t slen = strlen(text);
		size_t avail = sizeof(d2008_captured_text) - 1 - d2008_captured_len;
		if (slen > avail) slen = avail;
		memcpy(d2008_captured_text + d2008_captured_len, text, slen);
		d2008_captured_len += slen;
		d2008_captured_text[d2008_captured_len] = '\0';
		return;
	}

	if (mem_get_sysvar16(mes_sysvar16_flags) & D2008_FLAG_STRLEN) {
		uint32_t cur = mem_get_var32(18);
		mem_set_var32(18, cur + (uint32_t)strlen(text));
		return;
	}

	d2008_backlog_append_text(text);

	const uint16_t surface = mem_get_sysvar16(mes_sysvar16_dst_surface);
	const uint16_t start_x = mem_get_sysvar16(mes_sysvar16_text_start_x);
	const uint16_t end_x = mem_get_sysvar16(mes_sysvar16_text_end_x);
	uint16_t char_space = mem_get_sysvar16(mes_sysvar16_char_space);
	uint16_t line_space = mem_get_sysvar16(mes_sysvar16_line_space);
	if (char_space == 0) char_space = 16;
	if (line_space == 0) line_space = 16;

	uint16_t x = mem_get_sysvar16(mes_sysvar16_text_cursor_x);
	uint16_t y = mem_get_sysvar16(mes_sysvar16_text_cursor_y);

	const char *p = text;
	while (*p) {
		if (*p == '\r') {
			p++;
			continue;
		}
		if (*p == '\n') {
			p++;
			x = start_x;
			y += line_space;
			continue;
		}
		int ch = 0;
		bool zenkaku = SJIS_2BYTE(*p);
		uint16_t step = zenkaku ? char_space : (uint16_t)max(1, char_space / 2);
		if (end_x > start_x && x + step > end_x) {
			x = start_x;
			y += line_space;
		}
		p = sjis_char2unicode(p, &ch);
		if (ch > 0 && ch != ' ' && ch != 0x3000) {
			gfx_text_draw_glyph(x, y, surface, (uint32_t)ch);
		}
		x += step;
	}

	mem_set_sysvar16(mes_sysvar16_text_cursor_x, x);
	mem_set_sysvar16(mes_sysvar16_text_cursor_y, y);

	if (surface == 1 && d2008_meswnd.mes_visible) {
		d2008_meswnd.mes_dirty = true;
		d2008_meswnd.overlay_dirty = true;
		d2008_meswnd_refresh_overlay();
	} else if (surface == 2 && game && game->id == GAME_DATSUIJAN3) {
		dj3_on_surface2_text_dirty();
	} else if (game && game->id == GAME_NONOMURA) {
		nn_win_mark_dirty(surface);
	}
}

static void d2008_read_unprefixed_text(char *out, size_t max_len)
{
	size_t i = 0;
	bool utf8 = (ai5_encoding_effective() == AI5_ENC_UTF8);
	while (true) {
		uint8_t c = vm_peek_byte();
		if (c == 0) {
			vm_read_byte();
			break;
		}
		if (c < 0x20) {
			break;
		}
		if (utf8 && c >= 0x80) {
			uint8_t b0 = vm_read_byte();
			int extra = 0;
			if ((b0 & 0xE0) == 0xC0) extra = 1;
			else if ((b0 & 0xF0) == 0xE0) extra = 2;
			else if ((b0 & 0xF8) == 0xF0) extra = 3;
			if (i + 1 + extra < max_len) {
				out[i++] = (char)b0;
				for (int k = 0; k < extra && vm_peek_byte(); k++)
					out[i++] = (char)vm_read_byte();
			} else {
				for (int k = 0; k < extra && vm_peek_byte(); k++)
					vm_read_byte();
			}
		} else if (SJIS_2BYTE(c)) {
			uint8_t b0 = vm_read_byte();
			if (!vm_peek_byte())
				break;
			uint8_t b1 = vm_read_byte();
			if (i + 2 < max_len) {
				out[i++] = (char)b0;
				out[i++] = (char)b1;
			}
		} else {
			vm_read_byte();
			if (i + 1 < max_len)
				out[i++] = (char)c;
		}
	}
	out[i] = '\0';
}

static void d2008_unprefixed_text(void)
{
	char buf[VM_TXT_BUF_SIZE];
	d2008_read_unprefixed_text(buf, sizeof(buf));
	bool can_hook = !d2008_capture_text && !(mem_get_sysvar16(mes_sysvar16_flags) & D2008_FLAG_STRLEN);
	if (can_hook)
		texthook_push(buf);
	const char *draw_str = buf;
	char ai_buf[VM_TXT_BUF_SIZE];
	bool ai_pushed = false;
	int ai_prev_enc = -1;
	if (can_hook && ai5_ai_inject_is_enabled() &&
			ai5_ai_translate_for_inject(buf, AI5_ENC_AUTO, ai_buf, sizeof(ai_buf))) {
		draw_str = ai_buf;
		ai_prev_enc = ai5_encoding_push_override(AI5_ENC_UTF8);
		ai_pushed = true;
	}
	gfx_text_set_weight(mem_get_sysvar16(mes_sysvar16_font_weight));
	d2008_draw_text_common(draw_str);
	if (ai_pushed)
		ai5_encoding_pop_override(ai_prev_enc);
}

static void d2008_stmt_txt(void)
{
	d2008_unprefixed_text();
}

/* ======================== 2008 VM Opcodes ======================== */

static uint32_t d2008_read_dword(void)
{
	uint32_t b0 = vm_read_byte();
	uint32_t b1 = vm_read_byte();
	uint32_t b2 = vm_read_byte();
	uint32_t b3 = vm_read_byte();
	return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
}

static uint16_t d2008_read_word(void)
{
	uint16_t b0 = vm_read_byte();
	uint16_t b1 = vm_read_byte();
	return (uint16_t)(b0 | (b1 << 8));
}

static void d2008_expr_get_arg_const(void)
{
	uint16_t i = d2008_read_word();
	uint32_t val = (i < D2008_MAX_ARGS) ? d2008_args[i] : 0;
	if (unlikely(vm.stack_ptr >= VM_STACK_SIZE))
		VM_ERROR("Stack overflow");
	vm.stack[vm.stack_ptr++] = val;
}

static void d2008_expr_get_arg_expr(void)
{
	if (!vm.stack_ptr)
		VM_ERROR("Tried to pop from empty stack");
	uint32_t i = vm.stack[--vm.stack_ptr];
	uint32_t val = (i < D2008_MAX_ARGS) ? d2008_args[i] : 0;
	vm.stack[vm.stack_ptr++] = val;
}

static void d2008_stmt_set_arg_const(void)
{
	uint16_t i = d2008_read_word();
	do {
		uint32_t v = game->vm.eval();
		if (i < D2008_MAX_ARGS)
			d2008_args[i] = v;
		else
			WARNING("d2008 arg index out of bounds: %u", i);
		i++;
	} while (vm_read_byte());
}

static void d2008_stmt_set_arg_expr(void)
{
	uint32_t i = game->vm.eval();
	do {
		uint32_t v = game->vm.eval();
		if (i < D2008_MAX_ARGS)
			d2008_args[i] = v;
		else
			WARNING("d2008 arg index out of bounds: %u", i);
		i++;
	} while (vm_read_byte());
}

static void d2008_stmt_defmenu(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	uint32_t end_addr = d2008_read_dword();
	uint32_t p0 = params.nr_params > 0 ? vm_expr_param(&params, 0) : 0;
	if (d2008_cur_menu_group < D2008_MAX_MENUGROUPS) {
		struct d2008_menu_group *g = &d2008_menu_groups[d2008_cur_menu_group];
		if (g->count < D2008_MAX_MENU_ITEMS) {
			g->items[g->count].code = vm.ip.code;
			g->items[g->count].ptr = vm.ip.ptr;
			g->items[g->count].param0 = p0;
			g->count++;
		} else {
			WARNING("d2008 menu group %u full", d2008_cur_menu_group);
		}
	}
	vm.ip.ptr = end_addr;
}

static void d2008_stmt_set_menugroup(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	uint32_t group = params.nr_params > 0 ? vm_expr_param(&params, 0) : 0;
	if (group < D2008_MAX_MENUGROUPS) {
		d2008_cur_menu_group = group;
		d2008_menu_groups[group].count = 0;
	} else {
		WARNING("Invalid menu group: %u", group);
	}
}

static void d2008_call_proc_if_defined(unsigned no)
{
	if (no < VM_MAX_PROCEDURES && vm.procedures[no].code) {
		vm_call_procedure(no);
	}
}

static void d2008_stmt_menuexec(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	uint32_t group = params.nr_params > 0 ? vm_expr_param(&params, 0) : d2008_cur_menu_group;
	if (group < D2008_MAX_MENUGROUPS) {
		d2008_active_menu = d2008_menu_groups[group];
	} else {
		d2008_active_menu.count = 0;
	}
	mem_set_sysvar16(mes_sysvar16_nr_menu_entries, (uint16_t)d2008_active_menu.count);
	if (game->id == GAME_RAIMUIRO_SENKITAN || game->id == GAME_RAIMUIRO_RYUUKITAN_X) {
		uint8_t *table = memory_raw + D2008_MAPDATA_RAW_OFF;
		for (unsigned i = 0; i < d2008_active_menu.count; i++) {
			const struct d2008_menu_item *item = &d2008_active_menu.items[i];
			le_put32(table, i * 4, (uint32_t)(item->code - memory_raw) + item->ptr);
		}
	}

	// Clear MENU_RETURN before calling init proc 8
	mem_set_sysvar16(mes_sysvar16_flags,
			mem_get_sysvar16(mes_sysvar16_flags) & ~D2008_FLAG_MENU_RETURN);

	d2008_call_proc_if_defined(8);
	texthook_commit();

	bool prev_up = input_down(INPUT_UP);
	bool prev_down = input_down(INPUT_DOWN);
	bool prev_left = input_down(INPUT_LEFT);
	bool prev_right = input_down(INPUT_RIGHT);
	uint32_t dir_repeat_t = 0;

	while (!vm_restart_requested()) {
		uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
		if (flags & (D2008_FLAG_MENU_RETURN | D2008_FLAG_RETURN))
			break;

		vm_peek();

		d2008_call_proc_if_defined(9);
		if (vm_restart_requested())
			break;
		flags = mem_get_sysvar16(mes_sysvar16_flags);
		if (flags & (D2008_FLAG_MENU_RETURN | D2008_FLAG_RETURN))
			break;

		if (input_down(INPUT_ACTIVATE)) {
			d2008_call_proc_if_defined(2);
		} else if (input_down(INPUT_CANCEL)) {
			d2008_call_proc_if_defined(3);
		} else {
			uint32_t now = SDL_GetTicks();
			bool up = input_down(INPUT_UP);
			bool down = input_down(INPUT_DOWN);
			bool left = input_down(INPUT_LEFT);
			bool right = input_down(INPUT_RIGHT);
			bool allow_repeat = (now >= dir_repeat_t);
			if (up && (!prev_up || allow_repeat)) {
				d2008_call_proc_if_defined(4);
				dir_repeat_t = now + (prev_up ? 120 : 250);
			} else if (down && (!prev_down || allow_repeat)) {
				d2008_call_proc_if_defined(5);
				dir_repeat_t = now + (prev_down ? 120 : 250);
			} else if (left && (!prev_left || allow_repeat)) {
				d2008_call_proc_if_defined(6);
				dir_repeat_t = now + (prev_left ? 120 : 250);
			} else if (right && (!prev_right || allow_repeat)) {
				d2008_call_proc_if_defined(7);
				dir_repeat_t = now + (prev_right ? 120 : 250);
			}
			prev_up = up;
			prev_down = down;
			prev_left = left;
			prev_right = right;
		}

		flags = mem_get_sysvar16(mes_sysvar16_flags);
		if (flags & (D2008_FLAG_MENU_RETURN | D2008_FLAG_RETURN))
			break;

		vm_delay(16);
	}

	// Clear MENU_RETURN upon leaving MENUEXEC (keep FLAG_RETURN if set)
	mem_set_sysvar16(mes_sysvar16_flags,
			mem_get_sysvar16(mes_sysvar16_flags) & ~D2008_FLAG_MENU_RETURN);
}

static void d2008_stmt_messkip(void)
{
	uint32_t id = d2008_read_dword();
	mem_set_sysvar32(8, id);
}

static void d2008_stmt_push_procs(void)
{
	if (d2008_proc_stack_ptr < D2008_MAX_PROC_STACK) {
		memcpy(d2008_proc_stack[d2008_proc_stack_ptr++], vm.procedures, sizeof(vm.procedures));
	}
}

static void d2008_stmt_pop_procs(void)
{
	if (d2008_proc_stack_ptr > 0) {
		memcpy(vm.procedures, d2008_proc_stack[--d2008_proc_stack_ptr], sizeof(vm.procedures));
	}
}

static void d2008_stmt_defsub(void)
{
	uint32_t id = game->vm.eval();
	uint32_t end_addr = d2008_read_dword();
	if (id < D2008_MAX_SUBS) {
		d2008_subs[id].code = vm.ip.code;
		d2008_subs[id].ptr = vm.ip.ptr;
	} else {
		WARNING("Invalid d2008 sub ID: %u", id);
	}
	vm.ip.ptr = end_addr;
}

static void d2008_stmt_callsub(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	if (params.nr_params < 1)
		return;
	uint32_t id = vm_expr_param(&params, 0);
	if (id >= D2008_MAX_SUBS || !d2008_subs[id].code) {
		WARNING("Undefined d2008 sub: %u", id);
		return;
	}
	struct vm_pointer saved_ip = vm.ip;
	vm.ip.code = d2008_subs[id].code;
	vm.ip.ptr = d2008_subs[id].ptr;
	game->vm.exec();
	if (vm_restart_requested())
		return;
	vm.ip = saved_ip;
}

static void d2008_stmt_line_u32(void)
{
	(void)d2008_read_dword();
}

static void d2008_stmt_skip_expr(void)
{
	(void)game->vm.eval();
}

/* ======================== 2008 .A Animation Engine ======================== */

static void d2008_anim_draw_call(uint8_t *base, uint32_t draw_idx)
{
	uint32_t off = 0x500u + draw_idx * 28u;
	if (!mem_ptr_valid(base + off, 28))
		return;
	uint32_t op = le_get32(base, off + 0);
	uint32_t sx = le_get32(base, off + 4);
	uint32_t sy = le_get32(base, off + 8);
	uint32_t w  = le_get32(base, off + 12);
	uint32_t h  = le_get32(base, off + 16);
	uint32_t dx = le_get32(base, off + 20);
	uint32_t dy = le_get32(base, off + 24);
	if (op == 0 || op == 1) {
		uint32_t mask = mem_get_sysvar32(9);
		/* nonomura loads anim frames ("*an.gcc") into surface 1; surface 7 holds MWAKU.GCC */
		unsigned src = game->id == GAME_NONOMURA ? 1 : 7;
		gfx_copy_masked((int)sx, (int)sy, (int)w, (int)h, src, (int)dx, (int)dy, 0, mask);
	}
}

static void d2008_anim_init_slot(unsigned group, unsigned sub, uint32_t raw_off)
{
	if (group >= D2008_ANIM_GROUPS || sub >= D2008_ANIM_SUBS)
		return;
	unsigned slot = (group << 5) | sub;
	struct d2008_anim_stream *st = &d2008_anims[slot];
	memset(st, 0, sizeof(*st));

	uint8_t *base = d2008_raw_ptr(raw_off, 0x500);
	if (!base)
		return;
	uint32_t soff = le_get32(base, slot * 4);
	if (soff == 0 || !mem_ptr_valid(base + soff, 1))
		return;
	st->base = base;
	st->stream_off = soff;
	st->ip = soff;
	st->state = D2008_ANIM_HALTED;
}

static void d2008_anim_start_slot(unsigned group, unsigned sub)
{
	if (group >= D2008_ANIM_GROUPS || sub >= D2008_ANIM_SUBS)
		return;
	struct d2008_anim_stream *st = &d2008_anims[(group << 5) | sub];
	if (!st->base || !st->stream_off)
		return;
	st->ip = st->stream_off;
	st->stall = 0;
	st->uninterruptible = false;
	st->loop1_count = 0;
	st->loop2_count = 0;
	st->state = D2008_ANIM_RUNNING;
}

static void d2008_anim_halt_all(void)
{
	for (unsigned i = 0; i < D2008_ANIM_SLOTS; i++) {
		d2008_anims[i].state = D2008_ANIM_HALTED;
	}
}

static void d2008_anim_step_stream(struct d2008_anim_stream *st)
{
	if (st->state != D2008_ANIM_RUNNING && st->state != D2008_ANIM_STOPPING)
		return;
	if (!st->base) {
		st->state = D2008_ANIM_HALTED;
		return;
	}
	if (st->stall > 0) {
		st->stall--;
		if (st->state == D2008_ANIM_STOPPING && !st->uninterruptible) {
			st->state = D2008_ANIM_HALTED;
		}
		return;
	}

	int budget = 64;
	while (budget-- > 0) {
		if (!mem_ptr_valid(st->base + st->ip, 1)) {
			st->state = D2008_ANIM_HALTED;
			return;
		}
		uint8_t op = st->base[st->ip++];
		if (op == 0x00) {
			return;
		} else if (op == 0x01 || op == 0x02) {
			if (!mem_ptr_valid(st->base + st->ip, 4)) {
				st->state = D2008_ANIM_HALTED;
				return;
			}
			uint32_t ticks = le_get32(st->base, st->ip);
			st->ip += 4;
			st->uninterruptible = (op == 0x02);
			if (st->state == D2008_ANIM_STOPPING && !st->uninterruptible) {
				st->state = D2008_ANIM_HALTED;
				return;
			}
			st->stall = ticks;
			return;
		} else if (op == 0x03) {
			if (st->state == D2008_ANIM_STOPPING) {
				st->state = D2008_ANIM_HALTED;
				return;
			}
			st->ip = st->stream_off;
		} else if (op == 0x04 || op == 0xff) {
			st->state = D2008_ANIM_HALTED;
			return;
		} else if (op == 0x05) {
			if (!mem_ptr_valid(st->base + st->ip, 4)) {
				st->state = D2008_ANIM_HALTED;
				return;
			}
			st->loop1_count = le_get32(st->base, st->ip);
			st->ip += 4;
			st->loop1_start = st->ip;
		} else if (op == 0x06) {
			if (st->loop1_count > 1) {
				st->loop1_count--;
				st->ip = st->loop1_start;
			}
		} else if (op == 0x07) {
			if (!mem_ptr_valid(st->base + st->ip, 4)) {
				st->state = D2008_ANIM_HALTED;
				return;
			}
			st->loop2_count = le_get32(st->base, st->ip);
			st->ip += 4;
			st->loop2_start = st->ip;
		} else if (op == 0x08) {
			if (st->loop2_count > 1) {
				st->loop2_count--;
				st->ip = st->loop2_start;
			}
		} else {
			// op >= 0x09: DRAW(u32 draw_idx)
			if (!mem_ptr_valid(st->base + st->ip, 4)) {
				st->state = D2008_ANIM_HALTED;
				return;
			}
			uint32_t draw_idx = le_get32(st->base, st->ip);
			st->ip += 4;
			d2008_anim_draw_call(st->base, draw_idx);
			return;
		}
	}
}

static void d2008_anim_tick(void)
{
	if (!(mem_get_sysvar16(mes_sysvar16_flags) & D2008_FLAG_ANIM_ENABLE))
		return;
	uint32_t now = SDL_GetTicks();
	if (now - d2008_anim_last_tick < D2008_ANIM_FRAME_MS)
		return;
	d2008_anim_last_tick = now;
	for (unsigned i = 0; i < D2008_ANIM_SLOTS; i++) {
		if (d2008_anims[i].state == D2008_ANIM_RUNNING
				|| d2008_anims[i].state == D2008_ANIM_STOPPING) {
			d2008_anim_step_stream(&d2008_anims[i]);
		}
	}
}

/* ======================== CMesWnd Overlay ======================== */

static void blit_surf4_rect_to_status(int sx, int sy, int w, int h, int dx, int dy)
{
	SDL_Surface *s4 = gfx_get_surface(4);
	SDL_Surface *st = d2008_meswnd.status_surf;
	if (!s4 || !st)
		return;
	SDL_Rect sr = { sx, sy, w, h };
	SDL_Rect dr = { dx, dy, w, h };
	SDL_BlitSurface(s4, &sr, st, &dr);
}

static void draw_status_digits_24(const char *str, int dx)
{
	for (const char *p = str; *p; p++, dx += 24) {
		if (*p >= '0' && *p <= '9') {
			blit_surf4_rect_to_status((*p - '0') * 24, 120, 24, 32, dx, 0);
		}
	}
}

static void draw_status_money(uint32_t val)
{
	char buf[32];
	if (val == 0)
		snprintf(buf, sizeof(buf), "0");
	else
		snprintf(buf, sizeof(buf), "%u00", val);

	int len = (int)strlen(buf);
	int dx = 0x240; // 576, rightmost digit
	int digits_drawn = 0;
	for (int i = len - 1; i >= 0; i--) {
		if (digits_drawn == 3) {
			// Comma sprite at (0x1a0=416, 172), size 8x12 -> drawn at (0x218=536, 20)
			blit_surf4_rect_to_status(0x1a0, 172, 8, 12, 0x218, 20);
			dx -= 8;
		}
		if (buf[i] >= '0' && buf[i] <= '9') {
			blit_surf4_rect_to_status((buf[i] - '0') * 16, 152, 16, 32, dx, 0);
		}
		dx -= 16;
		digits_drawn++;
	}
}

static void d2008_meswnd_update_statusbar(void)
{
	if (!d2008_meswnd.status_surf)
		return;
	// Base statusbar background from Surface 4 (MESFRAME.MMO) at (0, 80), 640x32
	blit_surf4_rect_to_status(0, 80, 640, 32, 0, 0);

	uint16_t date = mem_get_var16(7);    // MMDD
	uint16_t hhmm = mem_get_var16(19);   // HHMM
	uint16_t wd   = mem_get_var16(4);    // 0..6 (Sun..Sat)
	uint16_t money = mem_get_var16(12);  // in 100-yen units

	int day = date % 100;
	int hour24 = hhmm / 100;
	int minute = hhmm % 100;

	char buf[16];
	snprintf(buf, sizeof(buf), "%2d", day);
	draw_status_digits_24(buf, 0x68);

	if (wd < 7) {
		blit_surf4_rect_to_status(0xf8 + wd * 24, 120, 24, 32, 0xb0, 0);
	}

	if (hour24 < 12) {
		blit_surf4_rect_to_status(0xa0, 152, 40, 32, 0xf8, 0); // AM
	} else {
		blit_surf4_rect_to_status(0xc8, 152, 40, 32, 0xf8, 0); // PM
	}

	int hour12 = hour24 % 12;
	if (hour12 == 0) hour12 = 12;
	snprintf(buf, sizeof(buf), "%2d", hour12);
	draw_status_digits_24(buf, 0x120);

	snprintf(buf, sizeof(buf), "%02d", minute);
	draw_status_digits_24(buf, 0x160);

	draw_status_money(money);
	d2008_meswnd.status_rendered = true;
	d2008_meswnd.status_dirty = true;
	d2008_meswnd.overlay_dirty = true;
}

static void d2008_meswnd_refresh_overlay(void)
{
	d2008_meswnd.overlay_dirty = false;
	if (!d2008_meswnd.mes_visible && !d2008_meswnd.status_visible) {
		if (gfx.overlay[0].s) {
			uint32_t clear = SDL_MapRGBA(gfx.overlay[0].s->format, 0, 0, 0, 0);
			if (d2008_meswnd.prev_mes_visible) {
				SDL_Rect r = { 0, 392, 640, 74 };
				SDL_FillRect(gfx.overlay[0].s, &r, clear);
				gfx_dirty(gfx.screen, 0, 392, 640, 74);
			}
			if (d2008_meswnd.prev_status_visible) {
				SDL_Rect r = { 0, d2008_meswnd.prev_status_y, 640, 32 };
				SDL_FillRect(gfx.overlay[0].s, &r, clear);
				gfx_dirty(gfx.screen, 0, d2008_meswnd.prev_status_y, 640, 32);
			}
		}
		d2008_meswnd.prev_mes_visible = false;
		d2008_meswnd.prev_status_visible = false;
		d2008_meswnd.mes_dirty = false;
		d2008_meswnd.status_dirty = false;
		gfx.overlay[0].enabled = false;
		return;
	}

	SDL_Surface *ov = gfx_get_overlay(0);
	uint32_t clear = SDL_MapRGBA(ov->format, 0, 0, 0, 0);

	if (d2008_meswnd.prev_mes_visible && !d2008_meswnd.mes_visible) {
		SDL_Rect r = { 0, 392, 640, 74 };
		SDL_FillRect(ov, &r, clear);
		gfx_dirty(gfx.screen, 0, 392, 640, 74);
	}
	if (d2008_meswnd.prev_status_visible
			&& (!d2008_meswnd.status_visible
				|| d2008_meswnd.prev_status_y != d2008_meswnd.status_y)) {
		SDL_Rect r = { 0, d2008_meswnd.prev_status_y, 640, 32 };
		SDL_FillRect(ov, &r, clear);
		gfx_dirty(gfx.screen, 0, d2008_meswnd.prev_status_y, 640, 32);
	}

	if (d2008_meswnd.mes_visible
			&& (!d2008_meswnd.prev_mes_visible || d2008_meswnd.mes_dirty)) {
		SDL_Rect mes_r = { 0, 392, 640, 74 };
		SDL_FillRect(ov, &mes_r, clear);
		// Frame from Surface 4 (0, 0, 640, 74) -> (0, 392)
		gfx_alpha_blit_to_rgba32(0, 0, 640, 74, 4, 0, 392, ov, true);
		// Dialogue text from Surface 1 (0, 0, 640, 74) -> (0, 392)
		gfx_alpha_blit_to_rgba32(0, 0, 640, 74, 1, 0, 392, ov, false);
		// Optional portrait on Surface 8 (72x74) when var4[4013] == 1
		if (mem_get_var4(4013) == 1) {
			gfx_masked_blit_to_rgba32(0, 0, 72, 74, 8, 0, 392, ov, 0x00ff00);
		}
		gfx_dirty(gfx.screen, 0, 392, 640, 74);
	}

	if (d2008_meswnd.status_visible) {
		if (!d2008_meswnd.status_rendered)
			d2008_meswnd_update_statusbar();
		if (!d2008_meswnd.prev_status_visible
				|| d2008_meswnd.prev_status_y != d2008_meswnd.status_y
				|| d2008_meswnd.status_dirty) {
			if (d2008_meswnd.status_surf) {
				SDL_Surface *st = d2008_meswnd.status_surf;
				int sy = d2008_meswnd.status_y;
				if (SDL_MUSTLOCK(st)) SDL_LockSurface(st);
				if (SDL_MUSTLOCK(ov)) SDL_LockSurface(ov);
				for (int row = 0; row < 32 && sy + row < ov->h; row++) {
					const uint8_t *sp = (const uint8_t*)st->pixels + (size_t)row * st->pitch;
					uint8_t *dp = (uint8_t*)ov->pixels + (size_t)(sy + row) * ov->pitch;
					for (int col = 0; col < 640 && col < ov->w; col++, sp += 3, dp += 4) {
						dp[0] = sp[0];
						dp[1] = sp[1];
						dp[2] = sp[2];
						dp[3] = 0xff;
					}
				}
				if (SDL_MUSTLOCK(ov)) SDL_UnlockSurface(ov);
				if (SDL_MUSTLOCK(st)) SDL_UnlockSurface(st);
				gfx_dirty(gfx.screen, 0, sy, 640, 32);
			}
		}
	}

	d2008_meswnd.prev_mes_visible = d2008_meswnd.mes_visible;
	d2008_meswnd.prev_status_visible = d2008_meswnd.status_visible;
	d2008_meswnd.prev_status_y = d2008_meswnd.status_y;
	d2008_meswnd.mes_dirty = false;
	d2008_meswnd.status_dirty = false;
	d2008_meswnd.overlay_dirty = false;
	gfx.overlay[0].enabled = true;
}

/* ======================== Modal Helper Drawing ======================== */

static void draw_utf8_on_rgba32(SDL_Surface *ov, int x, int y, const char *utf8,
		SDL_Color fg, SDL_Color outline)
{
	if (!ov || !utf8 || !utf8[0])
		return;
	uint32_t old_bg, old_fg;
	gfx_text_get_colors(&old_bg, &old_fg);
	uint32_t bg24 = ((uint32_t)outline.r << 16) | ((uint32_t)outline.g << 8) | outline.b;
	uint32_t fg24 = ((uint32_t)fg.r << 16) | ((uint32_t)fg.g << 8) | fg.b;
	gfx_text_set_colors(bg24, fg24);

	// Render into temporary strip on surface 6? Better: draw onto scratch RGBA32 via Surface 5
	// Actually, we can render straight to an RGBA32 surface using a small RGB24+alpha helper,
	// or use _gfx_text_draw_glyph on a temporary RGB24 surface? No, ov is RGBA32!
	// Even cleaner: render each UTF-8 codepoint via gfx_text_draw_glyph on Surface 10? NO, don't clobber Surface 10!
	// Surface 6 (640x480) is unused during modal dialogs — wait: let's save/restore nothing by rendering directly onto a tiny temp surface!
	int fs = gfx.text.size > 0 ? gfx.text.size : 16;
	int full_w = fs;
	int half_w = (fs + 1) / 2;
	int cx = x;
	const char *p = utf8;
	while (*p) {
		uint32_t cp = 0;
		unsigned char c = (unsigned char)*p;
		if (c < 0x80) {
			cp = c;
			p += 1;
		} else if ((c & 0xE0) == 0xC0 && p[1]) {
			cp = ((c & 0x1F) << 6) | (p[1] & 0x3F);
			p += 2;
		} else if ((c & 0xF0) == 0xE0 && p[1] && p[2]) {
			cp = ((c & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
			p += 3;
		} else if ((c & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
			cp = ((c & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
			p += 4;
		} else {
			p++;
			continue;
		}
		if (cp == ' ' || cp == 0x3000) {
			cx += (cp == 0x3000) ? full_w : half_w;
			continue;
		}
		// _gfx_text_draw_glyph works on ANY 32-bit RGBA surface too via SDL_BlitSurface!
		_gfx_text_draw_glyph(ov, cx, y, cp);
		cx += (cp >= 0x80) ? full_w : half_w;
	}
	gfx_text_set_colors(old_bg, old_fg);
}

static void draw_encoded_on_rgba32(SDL_Surface *ov, int x, int y, const char *raw,
		SDL_Color fg, SDL_Color outline)
{
	if (!raw || !raw[0])
		return;
	string utf8 = sjis_cstring_to_utf8(raw, strlen(raw));
	if (utf8) {
		draw_utf8_on_rgba32(ov, x, y, utf8, fg, outline);
		string_free(utf8);
	}
}

static void fill_rgba32_rect(SDL_Surface *ov, int x, int y, int w, int h,
		uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
	SDL_Rect rc = { x, y, w, h };
	SDL_FillRect(ov, &rc, SDL_MapRGBA(ov->format, r, g, b, a));
}

static void stroke_rgba32_rect(SDL_Surface *ov, int x, int y, int w, int h,
		uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
	fill_rgba32_rect(ov, x, y, w, 2, r, g, b, a);
	fill_rgba32_rect(ov, x, y + h - 2, w, 2, r, g, b, a);
	fill_rgba32_rect(ov, x, y, 2, h, r, g, b, a);
	fill_rgba32_rect(ov, x + w - 2, y, 2, h, r, g, b, a);
}

/* ======================== SYS[0..29] Handlers ======================== */

static void d2008_sys_set_font_size(struct param_list *params)
{
	int h = mem_get_sysvar16(mes_sysvar16_font_height);
	int w = mem_get_sysvar16(mes_sysvar16_font_weight);
	if (h <= 0) h = 16;
	gfx_text_set_size(h, w);
}

static void d2008_sys_cursor(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0:
		cursor_show();
		break;
	case 1:
		cursor_hide();
		break;
	case 2: {
		unsigned x = 0, y = 0;
		cursor_get_pos(&x, &y);
		mem_set_sysvar16(mes_sysvar16_cursor_x, (uint16_t)x);
		mem_set_sysvar16(mes_sysvar16_cursor_y, (uint16_t)y);
		break;
	}
	case 3:
		cursor_set_pos(vm_expr_param(params, 1), vm_expr_param(params, 2));
		break;
	case 4: {
		unsigned no = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
		cursor_load(no * 2, 2, NULL);
		break;
	}
	case 5: {
		int delta = input_wheel_consume();
		mem_set_var16(18, delta < 0 ? 1 : 0);
		mem_set_var16(25, delta != 0 ? 1 : 0);
		break;
	}
	case 6: {
		int v = params->nr_params > 1 ? (int)vm_expr_param(params, 1) : 0;
		input_wheel_set(v);
		break;
	}
	default:
		WARNING("d2008 SYS[2](%u) not implemented", vm_expr_param(params, 0));
		break;
	}
}

static void d2008_sys_anim(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	switch (sub) {
	case 0: {
		// SYS[3](0, group, stream, data_addr, [extra])
		unsigned g = vm_expr_param(params, 1);
		unsigned s = vm_expr_param(params, 2);
		uint32_t addr = params->nr_params > 3 ? vm_expr_param(params, 3) : mem_get_sysvar32(2);
		d2008_anim_init_slot(g, s, addr);
		break;
	}
	case 1:
		d2008_anim_start_slot(vm_expr_param(params, 1), vm_expr_param(params, 2));
		break;
	case 2: {
		unsigned g = vm_expr_param(params, 1);
		unsigned s = vm_expr_param(params, 2);
		if (g < D2008_ANIM_GROUPS && s < D2008_ANIM_SUBS) {
			struct d2008_anim_stream *st = &d2008_anims[(g << 5) | s];
			if (st->state == D2008_ANIM_RUNNING)
				st->state = D2008_ANIM_STOPPING;
		}
		break;
	}
	case 3: {
		unsigned g = vm_expr_param(params, 1);
		unsigned s = vm_expr_param(params, 2);
		if (g < D2008_ANIM_GROUPS && s < D2008_ANIM_SUBS)
			d2008_anims[(g << 5) | s].state = D2008_ANIM_HALTED;
		break;
	}
	case 4:
		for (unsigned i = 0; i < D2008_ANIM_SLOTS; i++) {
			if (d2008_anims[i].base && d2008_anims[i].stream_off) {
				d2008_anims[i].ip = d2008_anims[i].stream_off;
				d2008_anims[i].stall = 0;
				d2008_anims[i].state = D2008_ANIM_RUNNING;
			}
		}
		break;
	case 5:
		for (unsigned i = 0; i < D2008_ANIM_SLOTS; i++) {
			if (d2008_anims[i].state == D2008_ANIM_RUNNING)
				d2008_anims[i].state = D2008_ANIM_STOPPING;
		}
		break;
	case 6:
	case 8:
		d2008_anim_halt_all();
		break;
	case 7:
		memset(d2008_anims, 0, sizeof(d2008_anims));
		break;
	case 9:
		for (unsigned i = 0; i < D2008_ANIM_SLOTS; i++) {
			if (d2008_anims[i].state == D2008_ANIM_RUNNING)
				d2008_anims[i].state = D2008_ANIM_PAUSED;
		}
		break;
	case 10:
		for (unsigned i = 0; i < D2008_ANIM_SLOTS; i++) {
			if (d2008_anims[i].state == D2008_ANIM_PAUSED)
				d2008_anims[i].state = D2008_ANIM_RUNNING;
		}
		break;
	case 11: {
		unsigned g = vm_expr_param(params, 1);
		if (g < D2008_ANIM_GROUPS) {
			for (unsigned s = 0; s < D2008_ANIM_SUBS; s++)
				d2008_anims[(g << 5) | s].state = D2008_ANIM_HALTED;
		}
		break;
	}
	default:
		WARNING("d2008 SYS[3](%u) not implemented", sub);
		break;
	}
}

static bool d2008_read_flag_file(unsigned slot, uint8_t *buf)
{
	uint32_t msz = cai5_mem16_size();
	char fname[32];
	snprintf(fname, sizeof(fname), "FLAG%02u", slot);
	char *path = d2008_save_file_path(fname, false);
	memset(buf, 0, msz);
	FILE *f = file_open_utf8(path, "rb");
	free(path);
	if (!f)
		return false;
	size_t n = fread(buf, 1, msz, f);
	fclose(f);
	return n > 0;
}

static bool d2008_write_flag_file(unsigned slot, const uint8_t *buf)
{
	uint32_t msz = cai5_mem16_size();
	char fname[32];
	snprintf(fname, sizeof(fname), "FLAG%02u", slot);
	char *path = d2008_save_file_path(fname, true);
	bool ok = file_write(path, buf, msz);
	if (!ok)
		WARNING("Failed to write %s: %s", fname, strerror(errno));
	free(path);
	return ok;
}

static bool d2008_save_slot_valid(const uint8_t *buf, uint32_t msz, uint32_t v4sz,
		char mes_out[129])
{
	if (!buf || msz < D2008_MES_NAME_SIZE || buf[0] == '\0')
		return false;
	char mes[129];
	memcpy(mes, buf, D2008_MES_NAME_SIZE);
	mes[128] = '\0';
	/* Reject control bytes or boot/library placeholder scripts (FLAGINI.MES wipes all saves & exits!) */
	size_t len = strlen(mes);
	if (len == 0)
		return false;
	for (size_t i = 0; i < len; i++) {
		unsigned char c = (unsigned char)mes[i];
		if (c < 0x20 || c == 0x7f)
			return false;
	}
	if (!strcasecmp(mes, "FLAGINI.MES") || !strcasecmp(mes, "LIBLARY.LIB") ||
	    !strcasecmp(mes, "LIBRARY.LIB") ||
	    (len >= 4 && !strcasecmp(mes + len - 4, ".LIB")))
		return false;
	/* In datsuijan3, real saves (LIBLARY.LIB DEFSUB(9)) always set var4[5000] = 1,
	 * whereas FLAGINI.MES pre-initialized empty slots have var4[5000] == 0. */
	if (game && game->id == GAME_DATSUIJAN3 && v4sz > 5000 &&
	    D2008_VAR4_OFF + 5000u < msz && buf[D2008_VAR4_OFF + 5000u] == 0)
		return false;

	if (!asset_mes_exists(mes)) {
		/* Recover legacy v1.1.22 saves whose >31-char datsuijan3 MES name lost ".MES" */
		if (len <= 124 && (len < 4 || strcasecmp(mes + len - 4, ".MES") != 0)) {
			char with_ext[129];
			snprintf(with_ext, sizeof(with_ext), "%s.MES", mes);
			if (asset_mes_exists(with_ext)) {
				snprintf(mes, sizeof(mes), "%s", with_ext);
			} else {
				return false;
			}
		} else {
			return false;
		}
	}
	if (mes_out)
		snprintf(mes_out, 129, "%s", mes);
	return true;
}

static time_t d2008_flag_file_mtime(unsigned slot)
{
	char fname[32];
	snprintf(fname, sizeof(fname), "FLAG%02u", slot);
	char *path = d2008_save_file_path(fname, false);
	ustat st;
	time_t mt = 0;
	if (stat_utf8(path, &st) == 0 && S_ISREG(st.st_mode))
		mt = st.st_mtime;
	free(path);
	return mt;
}

void d2008_reset_scene_state_for_jump(void)
{
	d2008_anim_halt_all();
	vm_reset_transient_state_for_load();
	if (game && game->id == GAME_DRAGON_KNIGHT4) {
		dk4_unload_scene();
		dk4_close_message();
		gfx_overlay_disable(DK4_LOADING_OVERLAY);
	}
	/* Clear script-local subs/menus pointing into memory.file_data while preserving resident LIBLARY.LIB */
	for (unsigned i = 0; i < D2008_MAX_SUBS; i++) {
		if (d2008_subs[i].code == memory.file_data) {
			d2008_subs[i].code = NULL;
			d2008_subs[i].ptr = 0;
		}
	}
	for (unsigned g = 0; g < D2008_MAX_MENUGROUPS; g++) {
		if (d2008_menu_groups[g].count > 0 &&
		    d2008_menu_groups[g].items[0].code == memory.file_data) {
			d2008_menu_groups[g].count = 0;
		}
	}
	memset(&d2008_active_menu, 0, sizeof(d2008_active_menu));
	d2008_proc_stack_ptr = 0;
	d2008_capture_text = false;
	d2008_captured_len = 0;
	memset(dj3_voice_pending, 0, sizeof(dj3_voice_pending));
	memset(dj3_staged_voice, 0, sizeof(dj3_staged_voice));
	if (game && game->id == GAME_DATSUIJAN3) {
		dj3_on_save_load();
	} else {
		d2008_meswnd.mes_visible = false;
		d2008_meswnd.status_visible = false;
		d2008_meswnd.overlay_dirty = false;
		gfx_overlay_disable(0);
		for (unsigned ch = 0; ch < 3; ch++)
			audio_se_stop(ch);
		audio_voice_stop(0);
		audio_voice_stop(1);
	}
}

static void d2008_sys_savedata(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	uint32_t msz = cai5_mem16_size();
	uint32_t v4sz = cai5_var4_size();
	uint32_t xoff = cai5_extra_off();
	uint32_t hoff = cai5_heap_off();
	uint8_t *buf = xcalloc(1, msz);

	switch (sub) {
	case 0: { // Load full save & resume mes
		unsigned slot = vm_expr_param(params, 1);
		char mes[129] = {0};
		if (!d2008_read_flag_file(slot, buf) ||
		    !d2008_save_slot_valid(buf, msz, v4sz, mes)) {
			WARNING("d2008 SYS[4](0): save slot %u is empty or invalid (\"%.32s\"); ignoring",
					slot, (const char *)buf);
			/* Clear v16[18] so LIBLARY.LIB DEFSUB(6) exits its load loop instead of spinning */
			mem_set_var16(18, 0);
			break;
		}
		memcpy(memory_raw, buf, msz);
		if (game && game->id == GAME_DATSUIJAN3 && slot != 0 && v4sz >= 0x2000) {
			/* AI5WIN.exe 0x402f1c..0x40302b: preserve var4[44..46] & var4[5000..8191] from FLAG00,
			 * and clear transient Title-Load flag var4[5001]. */
			uint8_t *f0 = xcalloc(1, msz);
			if (d2008_read_flag_file(0, f0)) {
				memcpy(memory_raw + D2008_VAR4_OFF + 44,
						f0 + D2008_VAR4_OFF + 44, 3);
				memcpy(memory_raw + D2008_VAR4_OFF + 5000,
						f0 + D2008_VAR4_OFF + 5000, v4sz - 5000);
			}
			free(f0);
			memory_raw[D2008_VAR4_OFF + 5001] = 0;
		}
		free(buf);
		buf = NULL;
		d2008_reset_scene_state_for_jump();
		d2008_mem_restore();
		vm_load_mes(mes);
		vm_flag_on(FLAG_RETURN);
		return;
	}
	case 1: { // Save full memory_raw[0..msz]
		unsigned slot = vm_expr_param(params, 1);
		d2008_write_flag_file(slot, memory_raw);
		break;
	}
	case 2: { // Load var4
		unsigned slot = vm_expr_param(params, 1);
		if (d2008_read_flag_file(slot, buf)) {
			memcpy(memory_raw + D2008_VAR4_OFF, buf + D2008_VAR4_OFF, v4sz);
		}
		break;
	}
	case 3: { // Merge-max var4 and save
		unsigned slot = vm_expr_param(params, 1);
		d2008_read_flag_file(slot, buf);
		for (unsigned i = 0; i < v4sz; i++) {
			if (game && game->id == GAME_DATSUIJAN3 && slot == 0 && i == 5001) {
				buf[D2008_VAR4_OFF + i] = 0;
				continue;
			}
			uint8_t cur = memory_raw[D2008_VAR4_OFF + i];
			if (cur > buf[D2008_VAR4_OFF + i])
				buf[D2008_VAR4_OFF + i] = cur;
		}
		d2008_write_flag_file(slot, buf);
		break;
	}
	case 4: { // Clear var4, extra_vars, and HEAP
		memset(memory_raw + D2008_VAR4_OFF, 0, v4sz);
		memset(memory_raw + xoff, 0, cai5_extra_size());
		if (msz > hoff)
			memset(memory_raw + hoff, 0, msz - hoff);
		break;
	}
	case 5: { // Load extra_vars (u16 at xoff)
		unsigned slot = vm_expr_param(params, 1);
		uint32_t start = vm_expr_param(params, 2);
		uint32_t count = vm_expr_param(params, 3);
		if (d2008_read_flag_file(slot, buf)) {
			uint32_t limit = (hoff <= msz) ? hoff : msz;
			uint32_t max_entries = (limit > xoff) ? (limit - xoff) / 2u : 0u;
			if (start < max_entries && count > 0) {
				if (count > max_entries - start)
					count = max_entries - start;
				size_t off = (size_t)xoff + (size_t)start * 2;
				memcpy(memory_raw + off, buf + off, (size_t)count * 2);
			}
		}
		break;
	}
	case 6: { // Save extra_vars (u16 at xoff)
		unsigned slot = vm_expr_param(params, 1);
		uint32_t start = vm_expr_param(params, 2);
		uint32_t count = vm_expr_param(params, 3);
		d2008_read_flag_file(slot, buf);
		uint32_t limit = (hoff <= msz) ? hoff : msz;
		uint32_t max_entries = (limit > xoff) ? (limit - xoff) / 2u : 0u;
		if (start < max_entries && count > 0) {
			if (count > max_entries - start)
				count = max_entries - start;
			size_t off = (size_t)xoff + (size_t)start * 2;
			memcpy(buf + off, memory_raw + off, (size_t)count * 2);
		}
		d2008_write_flag_file(slot, buf);
		break;
	}
	case 7: { // Load HEAP bytes (hoff + start, count)
		unsigned slot = vm_expr_param(params, 1);
		unsigned start = vm_expr_param(params, 2);
		unsigned count = vm_expr_param(params, 3);
		if (d2008_read_flag_file(slot, buf) && msz > hoff) {
			unsigned max_n = msz - hoff;
			if (start < max_n) {
				if (count > max_n - start) count = max_n - start;
				memcpy(memory_raw + hoff + start, buf + hoff + start, count);
			}
		}
		break;
	}
	case 8: { // Save HEAP bytes (hoff + start, count)
		unsigned slot = vm_expr_param(params, 1);
		unsigned start = vm_expr_param(params, 2);
		unsigned count = vm_expr_param(params, 3);
		d2008_read_flag_file(slot, buf);
		if (msz > hoff) {
			unsigned max_n = msz - hoff;
			if (start < max_n) {
				if (count > max_n - start) count = max_n - start;
				memcpy(buf + hoff + start, memory_raw + hoff + start, count);
			}
		}
		d2008_write_flag_file(slot, buf);
		break;
	}
	case 10: // Save dialog (datsuijan3 SYS[4](10) -> var16[18]=3, var32[18]=slot-1)
	case 11: { // Load dialog (datsuijan3 SYS[4](11) -> var16[18]=3, var32[18]=slot-1)
		uint16_t chosen = d2008_saveload_dialog_run(sub == 11);
		if (chosen > 0) {
			mem_set_var16(18, 3);
			mem_set_var32(18, (uint32_t)(chosen - 1));
		} else {
			mem_set_var16(18, 0);
			mem_set_var32(18, 0);
		}
		break;
	}
	case 12:
		/* datsuijan3 SYS[4](12) (AI5WIN.exe 0x495460): reset save thumbnail / overlay rect */
		break;
	default:
		WARNING("d2008 SYS[4](%u) not implemented", sub);
		break;
	}
	free(buf);
}

static void d2008_sys_bgm(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0:
		if (params->nr_params > 1 && params->params[1].type == MES_PARAM_STRING)
			audio_bgm_play(vm_string_param(params, 1), true);
		break;
	case 1:
		audio_stop(AUDIO_CH_BGM);
		break;
	case 2: {
		int ms = params->nr_params > 1 ? (int)vm_expr_param(params, 1) * 50 : 500;
		audio_fade(AUDIO_CH_BGM, AUDIO_VOLUME_MIN, ms, true, false);
		break;
	}
	default:
		WARNING("d2008 SYS[5](%u) not implemented", vm_expr_param(params, 0));
		break;
	}
}

static void d2008_sys_se(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: {
		const char *name = vm_string_param(params, 1);
		unsigned ch = params->nr_params > 2 ? vm_expr_param(params, 2) : 0;
		if (ch >= 3) ch = 0;
		audio_se_play(name, ch);
		break;
	}
	case 1: {
		unsigned ch = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
		if (ch >= 3) ch = 0;
		audio_se_stop(ch);
		break;
	}
	case 2: {
		unsigned ch = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
		if (ch >= 3) ch = 0;
		audio_se_fade(AUDIO_VOLUME_MIN, 300, true, false, ch);
		break;
	}
	case 3: {
		unsigned ch = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
		if (ch >= 3) ch = 0;
		mem_set_var32(18, audio_is_playing(AUDIO_CH_SE(ch)) ? 1 : 0);
		break;
	}
	default:
		WARNING("d2008 SYS[6](%u) not implemented", vm_expr_param(params, 0));
		break;
	}
}

static void d2008_sys_voice(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	if (game && game->id == GAME_DATSUIJAN3) {
		switch (sub) {
		case 0: {
			const char *name = vm_string_param(params, 1);
			unsigned ch = params->nr_params > 2 ? vm_expr_param(params, 2) : 0;
			if (ch >= 2) ch = 0;
			dj3_voice_pending[ch] = false;
			audio_voice_play(name, ch);
			break;
		}
		case 1: {
			unsigned ch = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
			if (ch >= 2) ch = 0;
			dj3_voice_pending[ch] = false;
			audio_voice_stop(ch);
			break;
		}
		case 2: {
			const char *name = vm_string_param(params, 1);
			unsigned ch = params->nr_params > 2 ? vm_expr_param(params, 2) : 0;
			if (ch >= 2) ch = 0;
			if (name && name[0]) {
				snprintf(dj3_staged_voice[ch], sizeof(dj3_staged_voice[ch]), "%s", name);
				dj3_voice_pending[ch] = true;
			}
			break;
		}
		case 3: {
			unsigned ch = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
			if (ch >= 2) ch = 0;
			if (dj3_voice_pending[ch] && dj3_staged_voice[ch][0]) {
				dj3_voice_pending[ch] = false;
				audio_voice_play(dj3_staged_voice[ch], ch);
			}
			break;
		}
		case 4: {
			unsigned ch = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
			if (ch >= 2) ch = 0;
			mem_set_var32(18, audio_is_playing(AUDIO_CH_VOICE(ch)) ? 1 : 0);
			break;
		}
		case 5: {
			unsigned ch = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
			if (ch >= 2) ch = 0;
			mem_set_var32(18, dj3_voice_pending[ch] ? 1 : 0);
			break;
		}
		case 10:
			/* BUILDSEMINAR.MES defproc 2 typo for SYS[7](1, 0): stop voice ch 0 */
			dj3_voice_pending[0] = false;
			audio_voice_stop(0);
			mem_set_var32(18, 0);
			break;
		default:
			/* AI5WIN.exe 0x422d6a: out-of-range sub (e.g. MAJ_ACT00/BUILDSEMINAR SYS[7](40)) returns 0 */
			mem_set_var32(18, 0);
			break;
		}
		return;
	}
	switch (sub) {
	case 0: {
		const char *name = vm_string_param(params, 1);
		unsigned ch = params->nr_params > 2 ? vm_expr_param(params, 2) : 0;
		if (ch >= 2) ch = 0;
		audio_voice_play(name, ch);
		break;
	}
	case 1: {
		unsigned ch = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
		if (ch >= 2) ch = 0;
		audio_voice_stop(ch);
		break;
	}
	case 3: {
		unsigned ch = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
		if (ch >= 2) ch = 0;
		mem_set_var32(18, audio_is_playing(AUDIO_CH_VOICE(ch)) ? 1 : 0);
		break;
	}
	default:
		break;
	}
}

static void d2008_load_and_exec_lib(const char *name, uint32_t raw_off, size_t max_sz)
{
	struct archive_data *file = asset_mes_load(name);
	if (!file) {
		WARNING("Failed to load library \"%s\"", name);
		return;
	}
	const uint8_t *src = file->data;
	size_t sz = file->size;
	if (sz >= 4) {
		uint32_t ac = le_get32(src, 0);
		uint64_t tbl = 4ULL + (uint64_t)ac * 4ULL;
		if (tbl < sz) {
			src += tbl;
			sz -= (size_t)tbl;
		}
	}
	if (sz > max_sz) {
		WARNING("Library \"%s\" (%zuB) exceeds buffer (%zuB)", name, sz, max_sz);
		archive_data_release(file);
		return;
	}
	uint8_t *dst = d2008_raw_ptr(raw_off, sz);
	if (!dst) {
		archive_data_release(file);
		return;
	}
	memcpy(dst, src, sz);
	ai5_encoding_probe_buffer(dst, sz);
	archive_data_release(file);

	struct vm_pointer saved_ip = vm.ip;
	vm.ip.code = dst;
	vm.ip.ptr = 0;
	game->vm.exec();
	vm.ip = saved_ip;
}

static void d2008_sys_file(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	switch (sub) {
	case 0: { // Load data file into memory_raw + addr
		const char *name = vm_string_param(params, 1);
		uint32_t raw_addr = vm_expr_param(params, 2);
		struct archive_data *data = asset_data_load(name);
		if (!data) {
			WARNING("d2008 SYS[8](0): failed to load \"%s\"", name);
			return;
		}
		uint8_t *dst = d2008_raw_ptr(raw_addr, data->size);
		if (!dst) {
			WARNING("d2008 SYS[8](0): \"%s\" (%zuB) out of bounds at 0x%x",
					name, data->size, raw_addr);
			archive_data_release(data);
			return;
		}
		memcpy(dst, data->data, data->size);
		archive_data_release(data);
		break;
	}
	case 1: { // Write file from memory_raw + addr
		const char *name = vm_string_param(params, 1);
		uint32_t raw_addr = vm_expr_param(params, 2);
		uint32_t sz = vm_expr_param(params, 3);
		uint8_t *src = d2008_raw_ptr(raw_addr, sz);
		if (!src)
			return;
		char *path = d2008_save_file_path(name, true);
		if (!file_write(path, src, sz))
			WARNING("d2008 SYS[8](1): failed to write \"%s\": %s", name, strerror(errno));
		free(path);
		break;
	}
	case 2: // Persistent library (LIBLARY.LIB) at sv32[5]
		d2008_load_and_exec_lib(vm_string_param(params, 1), mem_get_sysvar32(5), 0x80000);
		break;
	case 3: // Secondary library
		d2008_load_and_exec_lib(vm_string_param(params, 1), D2008_LIB2_RAW_OFF, 0x80000);
		break;
	default:
		WARNING("d2008 SYS[8](%u) not implemented", sub);
		break;
	}
}

static void d2008_sys_load_image(struct param_list *params)
{
	if (mem_get_sysvar16(mes_sysvar16_flags) & D2008_FLAG_ANIM_AUTO_HALT) {
		memset(d2008_anims, 0, sizeof(d2008_anims));
	}
	const char *name = vm_string_param(params, 0);
	unsigned dst_i = mem_get_sysvar16(mes_sysvar16_dst_surface);

	struct cg *cg = asset_cg_load(name);
	if (!cg) {
		WARNING("d2008 SYS[9]: failed to load CG \"%s\"", name);
		return;
	}
	int dx = (params->nr_params >= 3) ? (int)vm_expr_param(params, 1) : (int)cg->metrics.x;
	int dy = (params->nr_params >= 3) ? (int)vm_expr_param(params, 2) : (int)cg->metrics.y;

	if (game && game->id == GAME_DATSUIJAN3 && params->nr_params == 1
			&& cg->metrics.has_alpha && dst_i != 0 && dst_i < GFX_NR_SURFACES
			&& gfx.surface[dst_i].alpha && gfx.surface[dst_i].s) {
		memset(gfx.surface[dst_i].alpha, 0,
				(size_t)gfx.surface[dst_i].s->w * (size_t)gfx.surface[dst_i].s->h);
	}

	gfx_draw_cg_at(dst_i, cg, dx, dy);
	if (game->id == GAME_DRAGON_KNIGHT4 && dst_i < GFX_NR_SURFACES)
		dk4_background_surface = dst_i;
	mem_set_sysvar16(mes_sysvar16_cg_x, (uint16_t)dx);
	mem_set_sysvar16(mes_sysvar16_cg_y, (uint16_t)dy);
	mem_set_sysvar16(mes_sysvar16_cg_w, (uint16_t)cg->metrics.w);
	mem_set_sysvar16(mes_sysvar16_cg_h, (uint16_t)cg->metrics.h);
	cg_free(cg);
}

static void d2008_crossfade_from(unsigned staging, unsigned step_val)
{
	int vw = (int)cai5_view_w();
	int vh = (int)cai5_view_h();
	unsigned backup = cai5_backup_surf();
	// Snapshot surface 0 -> backup, then blend backup -> staging onto surface 0
	gfx_copy(0, 0, vw, vh, 0, 0, 0, backup);
	if (!d2008_disp_effect_enabled() || step_val == 0 || step_val >= 256) {
		gfx_copy(0, 0, vw, vh, staging, 0, 0, 0);
		gfx_update();
		return;
	}
	vm_timer_t timer = vm_timer_create();
	for (unsigned a = step_val; a < 256; a += step_val) {
		gfx_direct_crossfade(backup, staging, 0, (uint8_t)a);
		vm_peek();
		if (input_down(INPUT_CTRL) || vm_restart_requested())
			break;
		vm_timer_tick(&timer, (unsigned)(16.0 * config.transition_speed));
	}
	gfx_copy(0, 0, vw, vh, staging, 0, 0, 0);
	gfx_update();
}

static void d2008_run_crossfade(unsigned step_val)
{
	unsigned staging = mem_get_sysvar16(23);
	if (staging == 0 || staging >= GFX_NR_SURFACES)
		staging = cai5_staging_surf();
	d2008_crossfade_from(staging, step_val);
}

static void d2008_sys_display(struct param_list *params)
{
	int vw = (int)cai5_view_w();
	int vh = (int)cai5_view_h();
	unsigned staging = mem_get_sysvar16(23);
	if (staging == 0 || staging >= GFX_NR_SURFACES)
		staging = cai5_staging_surf();
	unsigned backup = cai5_backup_surf();

	uint16_t saved_flags = mem_get_sysvar16(mes_sysvar16_flags);
	mem_set_sysvar16(mes_sysvar16_flags, saved_flags & ~D2008_FLAG_ANIM_ENABLE);
	d2008_anim_halt_all();

	uint32_t sub = vm_expr_param(params, 0);
	bool has_color = (params->nr_params > 1);
	uint32_t color = has_color ? vm_expr_param(params, 1) : 0;

	switch (sub) {
	case 0:
		gfx_copy(0, 0, vw, vh, 0, 0, 0, backup);
		if (has_color) {
			gfx_fill(0, 0, vw, vh, 0, color);
		} else {
			gfx_copy(0, 0, vw, vh, staging, 0, 0, 0);
		}
		gfx_update();
		break;
	case 1:
		if (has_color) {
			gfx_fill(0, 0, vw, vh, staging, color);
		}
		d2008_run_crossfade(32);
		break;
	case 2:
		d2008_run_crossfade(32);
		break;
	default:
		WARNING("d2008 SYS[10](%u) not implemented", sub);
		break;
	}

	mem_set_sysvar16(mes_sysvar16_flags, saved_flags);
}

static void d2008_sys_graphics(struct param_list *params)
{
	uint32_t op = vm_expr_param(params, 0);
	if (game->id == GAME_NONOMURA)
		nn_win_mark_dirty(6);
	switch (op) {
	case 0: { // copy(x1, y1, x2, y2, src, dx, dy, dst)
		int x1 = (int)vm_expr_param(params, 1);
		int y1 = (int)vm_expr_param(params, 2);
		int x2 = (int)vm_expr_param(params, 3);
		int y2 = (int)vm_expr_param(params, 4);
		unsigned src = vm_expr_param(params, 5);
		int dx = (int)vm_expr_param(params, 6);
		int dy = (int)vm_expr_param(params, 7);
		unsigned dst = vm_expr_param(params, 8);
		gfx_copy(x1, y1, x2 - x1 + 1, y2 - y1 + 1, src, dx, dy, dst);
		if (dst == 1 && d2008_meswnd.mes_visible) {
			d2008_meswnd.mes_dirty = true;
			d2008_meswnd.overlay_dirty = true;
		}
		break;
	}
	case 1: { // copy_masked
		int x1 = (int)vm_expr_param(params, 1);
		int y1 = (int)vm_expr_param(params, 2);
		int x2 = (int)vm_expr_param(params, 3);
		int y2 = (int)vm_expr_param(params, 4);
		unsigned src = vm_expr_param(params, 5);
		int dx = (int)vm_expr_param(params, 6);
		int dy = (int)vm_expr_param(params, 7);
		unsigned dst = vm_expr_param(params, 8);
		gfx_copy_masked(x1, y1, x2 - x1 + 1, y2 - y1 + 1, src, dx, dy, dst,
				mem_get_sysvar32(9));
		if (dst == 1 && d2008_meswnd.mes_visible) {
			d2008_meswnd.mes_dirty = true;
			d2008_meswnd.overlay_dirty = true;
		}
		break;
	}
	case 2: { // fill dst_surface with bg_color
		int x1 = (int)vm_expr_param(params, 1);
		int y1 = (int)vm_expr_param(params, 2);
		int x2 = (int)vm_expr_param(params, 3);
		int y2 = (int)vm_expr_param(params, 4);
		unsigned dst = mem_get_sysvar16(mes_sysvar16_dst_surface);
		uint32_t bg, fg;
		gfx_text_get_colors(&bg, &fg);
		gfx_fill(x1, y1, x2 - x1 + 1, y2 - y1 + 1, dst, bg);
		if (dst == 1 && d2008_meswnd.mes_visible) {
			d2008_meswnd.mes_dirty = true;
			d2008_meswnd.overlay_dirty = true;
		}
		break;
	}
	case 3: { // copy_swap
		int x1 = (int)vm_expr_param(params, 1);
		int y1 = (int)vm_expr_param(params, 2);
		int x2 = (int)vm_expr_param(params, 3);
		int y2 = (int)vm_expr_param(params, 4);
		unsigned src = vm_expr_param(params, 5);
		int dx = (int)vm_expr_param(params, 6);
		int dy = (int)vm_expr_param(params, 7);
		unsigned dst = vm_expr_param(params, 8);
		gfx_copy_swap(x1, y1, x2 - x1 + 1, y2 - y1 + 1, src, dx, dy, dst);
		break;
	}
	case 4: { // swap_colors
		int x1 = (int)vm_expr_param(params, 1);
		int y1 = (int)vm_expr_param(params, 2);
		int x2 = (int)vm_expr_param(params, 3);
		int y2 = (int)vm_expr_param(params, 4);
		uint32_t c1 = vm_expr_param(params, 5);
		uint32_t c2 = vm_expr_param(params, 6);
		gfx_swap_colors(x1, y1, x2 - x1 + 1, y2 - y1 + 1,
				mem_get_sysvar16(mes_sysvar16_dst_surface), c1, c2);
		break;
	}
	case 5: { // blend
		int x1 = (int)vm_expr_param(params, 1);
		int y1 = (int)vm_expr_param(params, 2);
		int x2 = (int)vm_expr_param(params, 3);
		int y2 = (int)vm_expr_param(params, 4);
		unsigned src = vm_expr_param(params, 5);
		int dx = (int)vm_expr_param(params, 6);
		int dy = (int)vm_expr_param(params, 7);
		unsigned dst = vm_expr_param(params, 8);
		uint32_t a = (params->nr_params > 9) ? vm_expr_param(params, 9) : 128;
		gfx_blend(x1, y1, x2 - x1 + 1, y2 - y1 + 1, src, dx, dy, dst,
				(uint8_t)min(a, 255u));
		break;
	}
	case 6: { // blend_fill (7 params) OR 3-surface alpha crossfade (13 params: kakyuusei2 / raimuiro_ryuukitan_x)
		int x1 = (int)vm_expr_param(params, 1);
		int y1 = (int)vm_expr_param(params, 2);
		int x2 = (int)vm_expr_param(params, 3);
		int y2 = (int)vm_expr_param(params, 4);
		int w = x2 - x1 + 1;
		int h = y2 - y1 + 1;
		if (params->nr_params >= 13) {
			unsigned fg_i = vm_expr_param(params, 5);
			int bg_x = (int)vm_expr_param(params, 6);
			int bg_y = (int)vm_expr_param(params, 7);
			unsigned bg_i = vm_expr_param(params, 8);
			int dst_x = (int)vm_expr_param(params, 9);
			int dst_y = (int)vm_expr_param(params, 10);
			unsigned dst_i = vm_expr_param(params, 11);
			uint32_t a = vm_expr_param(params, 12);
			if (w > 0 && h > 0) {
				if (a >= 255) {
					gfx_copy(x1, y1, w, h, fg_i, dst_x, dst_y, dst_i);
				} else if (a == 0) {
					if (dst_i != bg_i || dst_x != bg_x || dst_y != bg_y)
						gfx_copy(bg_x, bg_y, w, h, bg_i, dst_x, dst_y, dst_i);
				} else {
					if (dst_i != bg_i || dst_x != bg_x || dst_y != bg_y)
						gfx_copy(bg_x, bg_y, w, h, bg_i, dst_x, dst_y, dst_i);
					gfx_blend(x1, y1, w, h, fg_i, dst_x, dst_y, dst_i, (uint8_t)a);
				}
				if (dst_i == 0)
					gfx_update();
			}
		} else {
			uint32_t col = (params->nr_params > 5) ? vm_expr_param(params, 5) : 0;
			uint32_t a = (params->nr_params > 6) ? vm_expr_param(params, 6) : 128;
			gfx_blend_fill(x1, y1, w, h,
					mem_get_sysvar16(mes_sysvar16_dst_surface), col,
					(uint8_t)min(a, 255u));
		}
		break;
	}
	case 7: { // alpha-blended blit
		int x1 = (int)vm_expr_param(params, 1);
		int y1 = (int)vm_expr_param(params, 2);
		int x2 = (int)vm_expr_param(params, 3);
		int y2 = (int)vm_expr_param(params, 4);
		unsigned src = vm_expr_param(params, 5);
		int dx = (int)vm_expr_param(params, 6);
		int dy = (int)vm_expr_param(params, 7);
		unsigned dst = vm_expr_param(params, 8);
		gfx_copy_alpha(x1, y1, x2 - x1 + 1, y2 - y1 + 1, src, dx, dy, dst);
		if (dst == 1 && d2008_meswnd.mes_visible) {
			d2008_meswnd.mes_dirty = true;
			d2008_meswnd.overlay_dirty = true;
		}
		break;
	}
	case 8: { // copy RGB + alpha
		int x1 = (int)vm_expr_param(params, 1);
		int y1 = (int)vm_expr_param(params, 2);
		int x2 = (int)vm_expr_param(params, 3);
		int y2 = (int)vm_expr_param(params, 4);
		unsigned src = vm_expr_param(params, 5);
		int dx = (int)vm_expr_param(params, 6);
		int dy = (int)vm_expr_param(params, 7);
		unsigned dst = vm_expr_param(params, 8);
		gfx_copy_with_alpha(x1, y1, x2 - x1 + 1, y2 - y1 + 1, src, dx, dy, dst);
		if (dst == 1 && d2008_meswnd.mes_visible) {
			d2008_meswnd.mes_dirty = true;
			d2008_meswnd.overlay_dirty = true;
		}
		break;
	}
	case 9: { // copy masked RGB + alpha
		int x1 = (int)vm_expr_param(params, 1);
		int y1 = (int)vm_expr_param(params, 2);
		int x2 = (int)vm_expr_param(params, 3);
		int y2 = (int)vm_expr_param(params, 4);
		unsigned src = vm_expr_param(params, 5);
		int dx = (int)vm_expr_param(params, 6);
		int dy = (int)vm_expr_param(params, 7);
		unsigned dst = vm_expr_param(params, 8);
		gfx_copy_masked_with_alpha(x1, y1, x2 - x1 + 1, y2 - y1 + 1, src, dx, dy, dst,
				mem_get_sysvar32(9));
		if (dst == 1 && d2008_meswnd.mes_visible) {
			d2008_meswnd.mes_dirty = true;
			d2008_meswnd.overlay_dirty = true;
		}
		break;
	}
	case 10: { // fill bg_color AND clear alpha to 0x00
		int x1 = (int)vm_expr_param(params, 1);
		int y1 = (int)vm_expr_param(params, 2);
		int x2 = (int)vm_expr_param(params, 3);
		int y2 = (int)vm_expr_param(params, 4);
		unsigned dst = mem_get_sysvar16(mes_sysvar16_dst_surface);
		uint32_t bg, fg;
		gfx_text_get_colors(&bg, &fg);
		gfx_fill_clear_alpha(x1, y1, x2 - x1 + 1, y2 - y1 + 1, dst, bg);
		if (dst == 1 && d2008_meswnd.mes_visible) {
			d2008_meswnd.mes_dirty = true;
			d2008_meswnd.overlay_dirty = true;
			d2008_meswnd_refresh_overlay();
		}
		break;
	}
	case 13: { // clear alpha without changing RGB
		if (game->id != GAME_KAKYUUSEI2 && game->id != GAME_RAIMUIRO_RYUUKITAN_X) {
			WARNING("d2008 SYS[11](%u) not implemented", op);
			break;
		}
		int x1 = (int)vm_expr_param(params, 1);
		int y1 = (int)vm_expr_param(params, 2);
		int x2 = (int)vm_expr_param(params, 3);
		int y2 = (int)vm_expr_param(params, 4);
		unsigned dst = mem_get_sysvar16(mes_sysvar16_dst_surface);
		gfx_alpha_fill(x1, y1, x2 - x1 + 1, y2 - y1 + 1, dst, 0);
		if (dst == 1 && d2008_meswnd.mes_visible) {
			d2008_meswnd.mes_dirty = true;
			d2008_meswnd.overlay_dirty = true;
		}
		break;
	}
	default:
		WARNING("d2008 SYS[11](%u) not implemented", op);
		break;
	}
}

static void d2008_sys_wait(struct param_list *params)
{
	uint32_t ms = params->nr_params > 0 ? vm_expr_param(params, 0) : 0;
	if (ms == 0) {
		vm_peek();
		return;
	}
	uint32_t end = SDL_GetTicks() + ms;
	while ((int32_t)(end - SDL_GetTicks()) > 0) {
		vm_peek();
		if (vm_restart_requested())
			return;
		vm_delay(min(16u, end - SDL_GetTicks()));
	}
}

static void d2008_sys_set_text_colors(struct param_list *params)
{
	uint32_t bg = vm_expr_param(params, 0);
	uint32_t fg = vm_expr_param(params, 1);
	gfx_text_set_colors(bg, fg);
}

static void d2008_sys_farcall(struct param_list *params)
{
	uint32_t addr = vm_expr_param(params, 0);
	if ((addr & D2008_BACKLOG_TAGMASK) == D2008_BACKLOG_TAG) {
		unsigned idx = addr & ~D2008_BACKLOG_TAGMASK;
		if (idx < d2008_backlog_count) {
			struct d2008_backlog_entry *e = &d2008_backlog[idx];
			if (mem_get_sysvar16(mes_sysvar16_flags) & D2008_FLAG_STRLEN) {
				mem_set_var32(18, mem_get_var32(18) + (uint32_t)e->text_len);
			} else {
				d2008_draw_text_common(e->text);
			}
		}
		return;
	}
	if (addr >= sizeof(struct memory)) {
		WARNING("d2008 farcall out of bounds: 0x%x", addr);
		return;
	}
	struct vm_pointer saved_ip = vm.ip;
	vm.ip.code = memory_raw + addr;
	vm.ip.ptr = 0;
	if (game->id == GAME_RAIMUIRO_SENKITAN || game->id == GAME_RAIMUIRO_RYUUKITAN_X) {
		for (unsigned i = 0; i < d2008_active_menu.count; i++) {
			const struct d2008_menu_item *item = &d2008_active_menu.items[i];
			if (addr == (uint32_t)(item->code - memory_raw) + item->ptr) {
				vm.ip.code = item->code;
				vm.ip.ptr = item->ptr;
				break;
			}
		}
	}
	game->vm.exec();
	vm.ip = saved_ip;
}

static uint16_t d2008_a6_lookup(uint32_t x, uint32_t y, uint32_t a6_raw_off)
{
	uint8_t *p = d2008_raw_ptr(a6_raw_off, 10);
	if (!p)
		return 0xffff;
	for (unsigned off = 0; mem_ptr_valid(p + off, 10); off += 10) {
		uint16_t id = le_get16(p, off + 0);
		if (id == 0xffff)
			break;
		uint16_t x1 = le_get16(p, off + 2);
		uint16_t y1 = le_get16(p, off + 4);
		uint16_t x2 = le_get16(p, off + 6);
		uint16_t y2 = le_get16(p, off + 8);
		if (x >= x1 && x <= x2 && y >= y1 && y <= y2)
			return id;
	}
	return 0xffff;
}

static void d2008_sys_get_cursor_seg(struct param_list *params)
{
	uint32_t x = vm_expr_param(params, 0);
	uint32_t y = vm_expr_param(params, 1);
	uint32_t addr = vm_expr_param(params, 2);
	mem_set_var16(18, d2008_a6_lookup(x, y, addr));
}

static void d2008_sys_menu_get_no(struct param_list *params)
{
	uint32_t idx = vm_expr_param(params, 0);
	uint16_t no = idx < d2008_active_menu.count ?
		(uint16_t)d2008_active_menu.items[idx].param0 : 0xffff;
	mem_set_sysvar16(mes_sysvar16_menu_no, no);
	mem_set_var16(18, no);
}

static bool d2008_input_state(uint32_t idx)
{
	switch (idx) {
	case 0: return input_down(INPUT_ACTIVATE);
	case 1: return input_down(INPUT_CANCEL);
	case 2: return input_down(INPUT_UP);
	case 3: return input_down(INPUT_DOWN);
	case 4: return input_down(INPUT_LEFT);
	case 5: return input_down(INPUT_RIGHT);
	case 6: return input_down(INPUT_SHIFT);
	case 7: return input_down(INPUT_CTRL);
	case 8: return input_down(INPUT_BACKSPACE);
	case 9: return input_down(INPUT_PAGE_UP);
	case 10: return input_down(INPUT_PAGE_DOWN);
	case 11: return input_down(INPUT_SPACE);
	default: return false;
	}
}

static void d2008_sys_check_input(struct param_list *params)
{
	uint32_t idx = vm_expr_param(params, 0);
	uint32_t expected = vm_expr_param(params, 1);
	if (idx == 0)
		texthook_commit();
	/* When waiting for activate release (expected == 0, e.g. LIBLARY call_sub(26)),
	 * check physical key state so touch_press_deferred doesn't falsely report UP. */
	bool pressed = (idx == 0 && expected == 0)
			? input_is_physically_down(INPUT_ACTIVATE)
			: d2008_input_state(idx);
	uint32_t actual = pressed ? 1u : 0u;
	mem_set_var32(18, actual == expected ? 1u : 0u);
}

/* Modal Backlog Viewer UI (SYS[19](6)) */
static void d2008_show_backlog_ui(void)
{
	if (d2008_backlog_count == 0)
		return;
	bool prev_ov = gfx.overlay[0].enabled;
	SDL_Surface *ov = gfx_get_overlay(1);
	int vw = (int)cai5_view_w();
	int vh = (int)cai5_view_h();
	int saved_font_h = gfx.text.size > 0 ? gfx.text.size : 16;
	int saved_font_w = mem_get_sysvar16(mes_sysvar16_font_weight);
	gfx_text_set_size(16, 0);
	int per_page = (vh >= 560) ? 6 : 5;
	int max_cols = max(24, (vw - 80) / 16);
	int top = (int)d2008_backlog_count - per_page;
	if (top < 0) top = 0;

	_input_wait_until_up(INPUT_PAGE_UP);
	input_wheel_set(0);

	int prev_top = -1;
	bool needs_redraw = true;

	while (!vm_restart_requested()) {
		if (needs_redraw || top != prev_top) {
			SDL_FillRect(ov, NULL, SDL_MapRGBA(ov->format, 10, 14, 24, 224));
			stroke_rgba32_rect(ov, 16, 16, vw - 32, vh - 32, 80, 180, 240, 255);
			SDL_Color title_c = { 160, 225, 255, 255 };
			SDL_Color black_c = { 0, 0, 0, 255 };
			SDL_Color white_c = { 245, 245, 245, 255 };
			draw_utf8_on_rgba32(ov, 28, 24, "BACKLOG  (Up/Down/Wheel: Scroll, Click/Esc: Close)", title_c, black_c);

			int y = 56;
			int max_y = vh - 44;
			for (int i = top; i < (int)d2008_backlog_count && y + 72 <= max_y; i++) {
				fill_rgba32_rect(ov, 26, y, vw - 52, 72, 24, 34, 52, 200);
				stroke_rgba32_rect(ov, 26, y, vw - 52, 72, 60, 120, 180, 220);
				const char *p = d2008_backlog[i].text;
				const char *end = p + strlen(p);
				int ly = y + 8;
				for (int line = 0; line < 3 && p < end && *p; line++, ly += 20) {
					char lbuf[160];
					size_t li = 0;
					int cols = 0;
					while (p < end && *p && cols < max_cols) {
						unsigned clen = ai5_encoding_char_len(p);
						if (clen == 0)
							clen = 1;
						size_t rem = (size_t)(end - p);
						if (clen > rem)
							clen = (unsigned)rem;
						if (li + clen >= sizeof(lbuf))
							break;
						memcpy(lbuf + li, p, clen);
						li += clen;
						p += clen;
						cols += 1;
					}
					lbuf[li] = '\0';
					draw_encoded_on_rgba32(ov, 36, ly, lbuf, white_c, black_c);
				}
				y += 78;
			}
			gfx_overlay_disable(0);
			gfx_overlay_enable(1);
			gfx_screen_dirty();
			prev_top = top;
			needs_redraw = false;
		}
		vm_peek();

		int wh = input_wheel_consume();
		if (wh > 0 || input_down(INPUT_UP) || input_down(INPUT_PAGE_UP)) {
			if (top > 0) top--;
			vm_delay(100);
		} else if (wh < 0 || input_down(INPUT_DOWN) || input_down(INPUT_PAGE_DOWN)) {
			if (top + per_page < (int)d2008_backlog_count) top++;
			vm_delay(100);
		} else if (input_down(INPUT_CANCEL) || input_down(INPUT_ACTIVATE)) {
			_input_wait_until_up(INPUT_CANCEL);
			_input_wait_until_up(INPUT_ACTIVATE);
			break;
		}
		vm_delay(16);
	}
	gfx_text_set_size(saved_font_h, saved_font_w);
	gfx_overlay_disable(1);
	if (prev_ov)
		gfx_overlay_enable(0);
	gfx_screen_dirty();
	gfx_text_set_colors(0x000000, 0xffffff);
}

static void d2008_sys_backlog(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
	switch (sub) {
	case 0: // clear
		if (flags & D2008_FLAG_LOG_ENABLE) {
			memset(d2008_backlog, 0, sizeof(d2008_backlog));
			d2008_backlog_count = 0;
		}
		break;
	case 1: // begin entry
		if ((flags & D2008_FLAG_LOG_ENABLE) && !(flags & D2008_FLAG_LOG_TEXT)) {
			mem_set_sysvar16(mes_sysvar16_flags, flags | D2008_FLAG_LOG_TEXT);
			if (d2008_backlog_count >= D2008_BACKLOG_MAX) {
				memmove(&d2008_backlog[0], &d2008_backlog[1],
						sizeof(d2008_backlog[0]) * (D2008_BACKLOG_MAX - 1));
				d2008_backlog_count = D2008_BACKLOG_MAX - 1;
			}
			memset(&d2008_backlog[d2008_backlog_count], 0, sizeof(d2008_backlog[0]));
		}
		break;
	case 2: // commit entry
		texthook_commit();
		if ((flags & D2008_FLAG_LOG_ENABLE) && (flags & D2008_FLAG_LOG_TEXT)) {
			mem_set_sysvar16(mes_sysvar16_flags, flags & ~D2008_FLAG_LOG_TEXT);
			if (d2008_backlog_count < D2008_BACKLOG_MAX) {
				d2008_backlog[d2008_backlog_count].committed = true;
				d2008_backlog_count++;
			}
		}
		break;
	case 3: // count -> var32[18]
		mem_set_var32(18, d2008_backlog_count);
		break;
	case 4: { // entry handle -> var32[18]
		uint32_t idx = vm_expr_param(params, 1);
		if (idx < d2008_backlog_count && d2008_backlog[idx].committed)
			mem_set_var32(18, D2008_BACKLOG_TAG | idx);
		else
			mem_set_var32(18, 0);
		break;
	}
	case 5: { // voice id -> var16[18]
		uint32_t idx = vm_expr_param(params, 1);
		if (idx < d2008_backlog_count && d2008_backlog[idx].committed)
			mem_set_var16(18, (uint16_t)d2008_backlog[idx].voice_id);
		else
			mem_set_var16(18, 0);
		break;
	}
	case 6: // modal backlog viewer
		d2008_show_backlog_ui();
		break;
	default:
		WARNING("d2008 SYS[19](%u) not implemented", sub);
		break;
	}
}

static void d2008_sys_strlen(struct param_list *params)
{
	uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
	mem_set_sysvar16(mes_sysvar16_flags, flags | D2008_FLAG_STRLEN);
	mem_set_var32(18, 0);
	d2008_sys_farcall(params);
	mem_set_sysvar16(mes_sysvar16_flags, mem_get_sysvar16(mes_sysvar16_flags) & ~D2008_FLAG_STRLEN);
}

static void d2008_sys_messkip(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	uint16_t ret = 0;
	switch (sub) {
	case 0: { // load MesSkip.dat
		char *p = d2008_save_file_path("MesSkip.dat", false);
		FILE *f = file_open_utf8(p, "rb");
		free(p);
		if (f) {
			size_t n = fread(d2008_messkip, 1, D2008_MESSKIP_SIZE, f);
			(void)n;
			fclose(f);
		}
		break;
	}
	case 1: { // save MesSkip.dat
		char *p = d2008_save_file_path("MesSkip.dat", true);
		if (!file_write(p, d2008_messkip, D2008_MESSKIP_SIZE))
			WARNING("Failed to write MesSkip.dat: %s", strerror(errno));
		free(p);
		break;
	}
	case 2: // clear
		memset(d2008_messkip, 0, sizeof(d2008_messkip));
		break;
	case 3: { // set bit
		uint32_t id = vm_expr_param(params, 1);
		if ((id >> 3) < D2008_MESSKIP_SIZE)
			d2008_messkip[id >> 3] |= (uint8_t)(0x80u >> (id & 7));
		break;
	}
	case 4: { // test bit
		uint32_t id = vm_expr_param(params, 1);
		if ((id >> 3) < D2008_MESSKIP_SIZE)
			ret = (d2008_messkip[id >> 3] & (0x80u >> (id & 7))) ? 1 : 0;
		break;
	}
	default:
		break;
	}
	mem_set_var16(18, ret);
}

static void d2008_sys_ini(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	const char *sec = vm_string_param(params, 1);
	const char *key = vm_string_param(params, 2);
	int val = (params->nr_params > 3) ? (int)vm_expr_param(params, 3) : 0;
	if (sub == 0) {
		mem_set_var16(18, (uint16_t)d2008_ini_get(sec, key, val));
	} else if (sub == 1) {
		d2008_ini_set(sec, key, val);
	}
}

static void d2008_sys_time(struct param_list *params)
{
	mem_set_var32(18, SDL_GetTicks());
}

static void cai5_sys_display_number(struct param_list *params)
{
	uint32_t val = params->nr_params > 0 ? vm_expr_param(params, 0) : 0;
	unsigned digits = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
	d2008_draw_text_common(_sys_number_to_string(val, digits, false));
}

static void senkitan_refresh_choice(SDL_Rect rect)
{
	if (!SDL_IntersectRect(&senkitan_choice_rect, &rect, &rect))
		return;
	SDL_Surface *overlay = gfx_get_overlay(SENKITAN_CHOICE_OVERLAY);
	gfx_alpha_blit_to_rgba32(rect.x, rect.y, rect.w, rect.h, 7, rect.x, rect.y,
			overlay, true);
	SDL_Rect rows = { 68, 362, 504, 3 * 28 };
	if (SDL_IntersectRect(&rows, &rect, &rows)) {
		gfx_alpha_blit_to_rgba32(rows.x, rows.y - 362 + 84, rows.w, rows.h,
				7, rows.x, rows.y, overlay, false);
		gfx_alpha_blit_to_rgba32(rows.x, rows.y - 362, rows.w, rows.h,
				7, rows.x, rows.y, overlay, false);
	}
	gfx_screen_dirty();
}

static void nn_win_render(void)
{
	nn_win_dirty = false;
	bool any = false;
	for (int i = 0; i < 3; i++)
		any |= nn_win[i].visible;
	SDL_Surface *ov = gfx_get_overlay(0);
	SDL_FillRect(ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
	if (!any) {
		gfx.overlay[0].enabled = false;
		gfx_screen_dirty();
		return;
	}
	for (int i = 0; i < 3; i++) {
		if (!nn_win[i].visible || nn_win[i].w <= 0 || nn_win[i].h <= 0)
			continue;
		unsigned src = i == 2 ? 3 : 6;
		int sx = i == 0 ? 0 : nn_win[i].x;
		int sy = i == 0 ? 0 : nn_win[i].y;
		gfx_alpha_blit_to_rgba32(sx, sy, nn_win[i].w, nn_win[i].h, src,
				nn_win[i].x, nn_win[i].y, ov, true);
		// background (black) pixels are drawn translucent, everything else opaque
		SDL_Rect r = { nn_win[i].x, nn_win[i].y, nn_win[i].w, nn_win[i].h };
		SDL_Rect clip = { 0, 0, ov->w, ov->h };
		if (!SDL_IntersectRect(&r, &clip, &r))
			continue;
		if (SDL_MUSTLOCK(ov)) SDL_LockSurface(ov);
		for (int row = 0; row < r.h; row++) {
			uint8_t *dp = (uint8_t*)ov->pixels + (size_t)(r.y + row) * ov->pitch + r.x * 4;
			for (int col = 0; col < r.w; col++, dp += 4)
				dp[3] = (dp[0] | dp[1] | dp[2]) ? 0xff : 0xa0;
		}
		if (SDL_MUSTLOCK(ov)) SDL_UnlockSurface(ov);
	}
	gfx_overlay_enable(0);
	gfx_screen_dirty();
}

static void nn_win_mark_dirty(unsigned surface)
{
	if (surface != 3 && surface != 6)
		return;
	for (int i = 0; i < 3; i++) {
		if (nn_win[i].visible)
			nn_win_dirty = true;
	}
}

static void nn_sys_msgbox(struct param_list *params)
{
	if (params->nr_params < 2)
		return;
	uint32_t op = vm_expr_param(params, 0);
	uint32_t win = vm_expr_param(params, 1);
	if (win >= 3)
		return;
	switch (op) {
	case 0: // define (x1, y1, x2, y2)
	case 4:
		if (params->nr_params >= 6) {
			int x1 = (int)vm_expr_param(params, 2);
			int y1 = (int)vm_expr_param(params, 3);
			nn_win[win].x = x1;
			nn_win[win].y = y1;
			nn_win[win].w = (int)vm_expr_param(params, 4) - x1;
			nn_win[win].h = (int)vm_expr_param(params, 5) - y1;
		}
		break;
	case 1:
		nn_win[win].visible = true;
		break;
	case 2:
		nn_win[win].visible = false;
		break;
	case 3: // refresh a sub-rect
		break;
	default:
		WARNING("nonomura SYS[21](%u) not implemented", op);
		return;
	}
	nn_win_render();
}

static void cai5_sys_msgbox(struct param_list *params)
{
	/* Shared Cai5* SYS[21]: overlay / message-window rect setup & show/hide */
	if (game && game->id == GAME_DATSUIJAN3) {
		dj3_sys_msgbox(params);
		return;
	}
	if (game->id == GAME_RAIMUIRO_SENKITAN && params->nr_params >= 2
			&& vm_expr_param(params, 1) == 1) {
		switch (vm_expr_param(params, 0)) {
		case 1:
			gfx_overlay_enable(SENKITAN_CHOICE_OVERLAY);
			break;
		case 2:
			gfx_overlay_disable(SENKITAN_CHOICE_OVERLAY);
			break;
		case 3:
			if (params->nr_params >= 6)
				senkitan_refresh_choice((SDL_Rect){
					vm_expr_param(params, 2), vm_expr_param(params, 3),
					vm_expr_param(params, 4), vm_expr_param(params, 5)
				});
			break;
		}
		return;
	}
	if (game->id == GAME_KAKYUUSEI2 && params->nr_params >= 2
			&& vm_expr_param(params, 1) == 0) {
		switch (vm_expr_param(params, 0)) {
		case 0:
			if (params->nr_params >= 6) {
				int x = vm_expr_param(params, 2);
				int y = vm_expr_param(params, 3);
				kakyuusei2_message_rect = (SDL_Rect){ x, y,
					(int)vm_expr_param(params, 4) - x,
					(int)vm_expr_param(params, 5) - y };
			}
			break;
		case 1:
			gfx_overlay_enable(0);
			break;
		case 2:
			gfx_overlay_disable(0);
			break;
		}
		return;
	}
	if (game->id == GAME_RAIMUIRO_SENKITAN && params->nr_params >= 2
			&& vm_expr_param(params, 1) == 0) {
		switch (vm_expr_param(params, 0)) {
		case 0:
			if (params->nr_params >= 6)
				senkitan_message_rect = (SDL_Rect){
					vm_expr_param(params, 2), vm_expr_param(params, 3),
					vm_expr_param(params, 4), vm_expr_param(params, 5)
				};
			break;
		case 1:
			gfx_overlay_enable(0);
			break;
		case 2:
			gfx_overlay_disable(0);
			break;
		case 3: {
			if (params->nr_params < 6)
				break;
			SDL_Rect r = {
				vm_expr_param(params, 2), vm_expr_param(params, 3),
				vm_expr_param(params, 4), vm_expr_param(params, 5)
			};
			if (!SDL_IntersectRect(&senkitan_message_rect, &r, &r))
				break;
			SDL_Surface *overlay = gfx_get_overlay(0);
			SDL_FillRect(overlay, &r, 0);
			gfx_alpha_blit_to_rgba32(r.x, r.y - senkitan_message_rect.y,
				r.w, r.h, 9, r.x, r.y, overlay, true);
			gfx_screen_dirty();
			break;
		}
		}
	}
	if (game && game->id == GAME_NONOMURA)
		nn_sys_msgbox(params);
}

static void cai5_sys_ime_cursor(struct param_list *params)
{
	if (params->nr_params == 0)
		return;
	uint32_t sub = vm_expr_param(params, 0);
	if (sub == 0 || sub == 1) {
		unsigned x = 0, y = 0;
		cursor_get_pos(&x, &y);
		mem_set_sysvar16(mes_sysvar16_cursor_x, (uint16_t)x);
		mem_set_sysvar16(mes_sysvar16_cursor_y, (uint16_t)y);
	}
}

static void cai5_sys_load_cg_ext(struct param_list *params)
{
	/* SYS[25]: nonomura / Cai5* CG loader wrapper: (mode, "name.gcc" [, x, y, ...]) or ("name.gcc" [, x, y]) */
	if (game && game->id == GAME_DATSUIJAN3) {
		dj3_sys_load_cg_cached(params);
		return;
	}
	if (params->nr_params == 0)
		return;
	const char *name = NULL;
	unsigned name_idx = 0;
	if (params->params[0].type == MES_PARAM_STRING) {
		name = vm_string_param(params, 0);
		name_idx = 0;
	} else if (params->nr_params > 1 && params->params[1].type == MES_PARAM_STRING) {
		name = vm_string_param(params, 1);
		name_idx = 1;
	} else {
		return;
	}
	if (!name || !name[0])
		return;
	unsigned dst_i = mem_get_sysvar16(mes_sysvar16_dst_surface);
	struct cg *cg = asset_cg_load(name);
	if (!cg) {
		WARNING("Cai5 SYS[25]: failed to load CG \"%s\"", name);
		return;
	}
	int dx = (params->nr_params >= name_idx + 3) ? (int)vm_expr_param(params, name_idx + 1) : (int)cg->metrics.x;
	int dy = (params->nr_params >= name_idx + 3) ? (int)vm_expr_param(params, name_idx + 2) : (int)cg->metrics.y;
	gfx_draw_cg_at(dst_i, cg, dx, dy);
	mem_set_sysvar16(mes_sysvar16_cg_x, (uint16_t)dx);
	mem_set_sysvar16(mes_sysvar16_cg_y, (uint16_t)dy);
	mem_set_sysvar16(mes_sysvar16_cg_w, (uint16_t)cg->metrics.w);
	mem_set_sysvar16(mes_sysvar16_cg_h, (uint16_t)cg->metrics.h);
	cg_free(cg);
}

static void cai5_sys_speaker(struct param_list *params)
{
	/* dragon_knight4 SYS[33]("［エト］"): speaker name plate */
	if (params->nr_params > 0 && params->params[0].type == MES_PARAM_STRING) {
		const char *s = vm_string_param(params, 0);
		if (game->id == GAME_DRAGON_KNIGHT4)
			snprintf(dk4_speaker, sizeof(dk4_speaker), "%s", s ? s : "");
		if (s && s[0])
			texthook_push(s);
	}
}

static void cai5_sys_noop(struct param_list *params)
{
	(void)params;
	mem_set_var16(18, 0);
	mem_set_var32(18, 0);
}

enum { K2_TILE = 16, K2_NO_LOCATION = 0xffff };

struct k2_sprite {
	int x, y, w, h;
	unsigned state, direction, frame, bank;
};

static struct {
	int cols, rows, view_cols, view_rows, x, y;
	uint8_t *collision, *pixels, *foreground, *pal;
	struct archive_data *ccd, *eve;
	struct {
		int w, h, frames;
		uint8_t *pal, *pixels, *alpha;
		unsigned palettes[3];
	} chips[4];
	struct k2_sprite sprites[256];
	unsigned nr_sprites, location_mode;
	unsigned palette;
	uint16_t previous_location;
	bool path_active, laid_out, location_enabled;
	int path_x, path_y;
	unsigned path_sprite;
	struct cg *viewport;
} k2_map;

static void k2_map_clear(void)
{
	free(k2_map.collision);
	free(k2_map.pixels);
	free(k2_map.foreground);
	free(k2_map.pal);
	k2_map.collision = k2_map.pixels = k2_map.foreground = k2_map.pal = NULL;
	k2_map.nr_sprites = 0;
	k2_map.laid_out = k2_map.path_active = false;
	k2_map.location_enabled = false;
	if (k2_map.ccd)
		archive_data_release(k2_map.ccd);
	if (k2_map.eve)
		archive_data_release(k2_map.eve);
	k2_map.ccd = k2_map.eve = NULL;
}

static void k2_free_chip(unsigned slot)
{
	free(k2_map.chips[slot].pal);
	free(k2_map.chips[slot].pixels);
	free(k2_map.chips[slot].alpha);
	memset(&k2_map.chips[slot], 0, sizeof(k2_map.chips[slot]));
}

static void kakyuusei2_map_fini(void)
{
	k2_map_clear();
	for (unsigned i = 0; i < ARRAY_SIZE(k2_map.chips); i++)
		k2_free_chip(i);
	if (k2_map.viewport)
		cg_free(k2_map.viewport);
	memset(&k2_map, 0, sizeof(k2_map));
}

static uint8_t *k2_unpack(struct archive_data *file, size_t *pos, unsigned packed,
		size_t expected)
{
	if (!packed || packed > file->size - *pos)
		return NULL;
	size_t size = expected;
	uint8_t *data = lzss_decompress_with_limit(file->data + *pos, packed, &size);
	*pos += packed;
	if (size != expected) {
		free(data);
		return NULL;
	}
	return data;
}

static void k2_load_mpx(const char *name)
{
	k2_map_clear();
	struct archive_data *file = asset_data_load(name);
	if (!file)
		goto invalid;
	if (file->size < 24)
		goto invalid;
	const uint8_t *data = file->data;
	int w = le_get16(data, 0), h = le_get16(data, 2);
	int vw = le_get16(data, 4), vh = le_get16(data, 6);
	if (!vw || !vh || vw > w || vh > h || w > 255 || h > 255)
		goto invalid;
	size_t pos = 24;
	size_t cells = (size_t)w * h;
	k2_map.pal = k2_unpack(file, &pos, le_get32(data, 8), 3 * 1024);
	k2_map.collision = k2_unpack(file, &pos, le_get32(data, 12), cells);
	k2_map.pixels = k2_unpack(file, &pos, le_get32(data, 16), cells * K2_TILE * K2_TILE);
	k2_map.foreground = k2_unpack(file, &pos, le_get32(data, 20), cells * K2_TILE * K2_TILE);
	if (!k2_map.pal || !k2_map.collision || !k2_map.pixels || !k2_map.foreground)
		goto invalid;
	k2_map.cols = w;
	k2_map.rows = h;
	k2_map.view_cols = vw;
	k2_map.view_rows = vh;
	k2_map.x = k2_map.y = 0;
	archive_data_release(file);
	return;
invalid:
	if (file)
		archive_data_release(file);
	k2_map_clear();
	WARNING("Invalid Kakyuusei 2 MPX: %s", name);
}

static void k2_load_chr(const char *name, unsigned slot)
{
	if (slot >= ARRAY_SIZE(k2_map.chips))
		return;
	struct archive_data *file = asset_data_load(name);
	if (!file)
		goto invalid;
	if (file->size < 18)
		goto invalid;
	const uint8_t *data = file->data;
	int w = le_get16(data, 0), h = le_get16(data, 2), frames = le_get16(data, 4);
	if (!w || !h || !frames || w > 256 || h > 256 || frames > 16)
		goto invalid;
	size_t pos = 18, pixels = (size_t)w * h * frames * 4;
	k2_free_chip(slot);
	for (unsigned i = 0; i < 3; i++)
		k2_map.chips[slot].palettes[i] = i;
	k2_map.chips[slot].pal = k2_unpack(file, &pos, le_get32(data, 6), 3 * 1024);
	k2_map.chips[slot].pixels = k2_unpack(file, &pos, le_get32(data, 10), pixels);
	k2_map.chips[slot].alpha = k2_unpack(file, &pos, le_get32(data, 14), pixels);
	if (!k2_map.chips[slot].pal || !k2_map.chips[slot].pixels || !k2_map.chips[slot].alpha)
		goto invalid;
	k2_map.chips[slot].w = w;
	k2_map.chips[slot].h = h;
	k2_map.chips[slot].frames = frames;
	archive_data_release(file);
	return;
invalid:
	if (file)
		archive_data_release(file);
	k2_free_chip(slot);
	WARNING("Invalid Kakyuusei 2 CHR: %s", name);
}

static void k2_load_records(struct archive_data **slot, const char *name)
{
	if (*slot)
		archive_data_release(*slot);
	*slot = asset_data_load(name);
	if (!*slot)
		WARNING("Missing Kakyuusei 2 map data: %s", name);
}

static void k2_place_sprites(void)
{
	const struct archive_data *ccd = k2_map.ccd;
	if (!ccd || ccd->size < 8)
		return;
	unsigned pos = le_get16(ccd->data, 0);
	k2_map.nr_sprites = 0;
	for (; pos + 14 <= ccd->size && ccd->data[pos] != 0xff &&
			k2_map.nr_sprites < ARRAY_SIZE(k2_map.sprites); pos += 14) {
		const uint8_t *p = ccd->data + pos;
		k2_map.sprites[k2_map.nr_sprites++] = (struct k2_sprite){
			.x = le_get16(p, 4), .y = le_get16(p, 6), .w = p[2], .h = p[3],
			.state = p[0], .direction = (p[8] >> 4) & 3, .frame = p[8] & 15, .bank = p[1],
		};
	}
}

static void k2_place_sprite(unsigned entrance, unsigned index, unsigned direction)
{
	const struct archive_data *ccd = k2_map.ccd;
	if (!ccd || ccd->size < 8 || index >= k2_map.nr_sprites)
		return;
	unsigned pos = le_get16(ccd->data, 4);
	if (pos <= ccd->size && entrance < (ccd->size - pos) / 4) {
		const uint8_t *p = ccd->data + pos + entrance * 4;
		k2_map.x = p[0];
		k2_map.y = p[1];
		k2_map.sprites[index].x = p[2];
		k2_map.sprites[index].y = p[3];
		k2_map.sprites[index].direction = direction & 3;
	}
}

static void k2_camera_follow(struct k2_sprite *sp)
{
	if (!(sp->state & MAP_SP_CAMERA))
		return;
	k2_map.x = max(0, min(sp->x - k2_map.view_cols / 2, k2_map.cols - k2_map.view_cols));
	k2_map.y = max(0, min(sp->y - k2_map.view_rows / 2, k2_map.rows - k2_map.view_rows));
}

static void k2_draw(unsigned surface)
{
	if (!k2_map.pixels || !k2_map.laid_out)
		return;
	int w = k2_map.view_cols * K2_TILE, h = k2_map.view_rows * K2_TILE;
	int stride = k2_map.cols * K2_TILE;
	if (!k2_map.viewport || k2_map.viewport->metrics.w != (unsigned)w ||
			k2_map.viewport->metrics.h != (unsigned)h) {
		if (k2_map.viewport)
			cg_free(k2_map.viewport);
		k2_map.viewport = cg_alloc_direct(w, h);
	}
	unsigned left = k2_map.x * K2_TILE, top = k2_map.y * K2_TILE;
	uint8_t *dst = k2_map.viewport->pixels;
	for (int y = 0; y < h; y++) {
		const uint8_t *src = k2_map.pixels +
			(size_t)(k2_map.rows * K2_TILE - top - 1 - y) * stride + left;
		for (int x = 0; x < w; x++, dst += 4) {
			const uint8_t *color = k2_map.pal + k2_map.palette * 1024 + 4 * src[x];
			dst[0] = color[2];
			dst[1] = color[1];
			dst[2] = color[0];
			dst[3] = 255;
		}
	}
	for (unsigned i = 0; i < k2_map.nr_sprites; i++) {
		const struct k2_sprite *sp = &k2_map.sprites[i];
		if (!(sp->state & 1) || sp->bank >= ARRAY_SIZE(k2_map.chips))
			continue;
		const typeof(k2_map.chips[0]) *chip = &k2_map.chips[sp->bank];
		if (!chip->pixels)
			continue;
		int bx = (sp->x - k2_map.x) * K2_TILE;
		int by = (sp->y - k2_map.y) * K2_TILE;
		unsigned sx = (sp->frame % chip->frames) * chip->w;
		unsigned sy = (sp->direction % 4) * chip->h;
		unsigned pitch = chip->w * chip->frames;
		for (int y = max(0, -by); y < min(chip->h, h - by); y++) {
			for (int x = max(0, -bx); x < min(chip->w, w - bx); x++) {
				size_t src = (size_t)(chip->h * 4 - 1 - sy - y) * pitch + sx + x;
				size_t bg = (size_t)(k2_map.rows * K2_TILE - 1 - top - by - y)
					* stride + left + bx + x;
				unsigned alpha = chip->alpha[src];
				if (!alpha || k2_map.foreground[bg] == 255)
					continue;
				const uint8_t *color = chip->pal + chip->palettes[k2_map.palette] * 1024
					+ 4 * chip->pixels[src];
				dst = k2_map.viewport->pixels + ((size_t)(by + y) * w + bx + x) * 4;
				for (unsigned c = 0; c < 3; c++)
					dst[c] = (color[2 - c] * alpha + dst[c] * (255 - alpha)) / 255;
			}
		}
	}
	gfx_draw_cg_at(surface, k2_map.viewport, 0, 0);
}

static const uint8_t *k2_find_location(unsigned id, const struct k2_sprite *sp)
{
	const struct archive_data *eve = k2_map.eve;
	if (!eve)
		return NULL;
	for (unsigned p = 0; p + 12 <= eve->size; p += 12) {
		const uint8_t *e = eve->data + p;
		if (le_get16(e, 0) == K2_NO_LOCATION)
			break;
		if (sp) {
			if (sp->w && sp->h
					&& sp->x <= le_get16(e, 6) && sp->x + sp->w > le_get16(e, 2)
					&& sp->y + sp->h - 2 <= le_get16(e, 8)
					&& sp->y + sp->h - 1 >= le_get16(e, 4)
					&& (e[10] & (1u << sp->direction)))
				return e;
		} else if (le_get16(e, 0) == id) {
			return e;
		}
	}
	return NULL;
}

static bool k2_walkable(const struct k2_sprite *sp, int x, int y)
{
	int feet = y + sp->h - 1;
	if (!k2_map.collision || !sp->w || !sp->h || x < 0 || y < 0 ||
			x > k2_map.cols - sp->w || feet >= k2_map.rows)
		return false;
	if (sp->state & MAP_SP_COLLIDES) {
		for (int col = x; col < x + sp->w; col++) {
			if (k2_map.collision[feet * k2_map.cols + col] & 15)
				return false;
		}
	}
	return true;
}

static bool k2_move(struct k2_sprite *sp, int dx, int dy)
{
	if (!dx && !dy)
		return false;
	sp->direction = dx < 0 ? MAP_LEFT : dx > 0 ? MAP_RIGHT : dy < 0 ? MAP_UP : MAP_DOWN;
	if (!k2_walkable(sp, sp->x + dx, sp->y + dy))
		return false;
	sp->x += dx;
	sp->y += dy;
	sp->frame = (sp->frame + 1) % 4;
	k2_camera_follow(sp);
	return true;
}

static void k2_path_step(void)
{
	if (!k2_map.path_active)
		return;
	struct k2_sprite *sp = &k2_map.sprites[k2_map.path_sprite];
	int dx = (k2_map.path_x > sp->x) - (k2_map.path_x < sp->x);
	int dy = (k2_map.path_y > sp->y) - (k2_map.path_y < sp->y);
	int x = sp->x, y = sp->y;
	k2_move(sp, dx, 0);
	if (sp->x == x)
		k2_move(sp, 0, dy);
	k2_map.path_active = sp->x != x || sp->y != y;
}

static struct k2_sprite *k2_player(void)
{
	for (unsigned i = 0; i < k2_map.nr_sprites; i++) {
		if (k2_map.sprites[i].state & MAP_SP_PLAYER)
			return &k2_map.sprites[i];
	}
	return NULL;
}

static uint16_t k2_location_result(void)
{
	const struct k2_sprite *sp = k2_player();
	if (!k2_map.location_enabled || !sp)
		return K2_NO_LOCATION;
	const uint8_t *e = k2_find_location(0, sp);
	uint16_t loc = e ? le_get16(e, 0) : K2_NO_LOCATION;
	if (k2_map.location_mode == MAP_LOCATION_MODE_ONESHOT)
		k2_map.location_enabled = false;
	if (k2_map.location_mode == MAP_LOCATION_MODE_NO_REPEAT && loc == k2_map.previous_location)
		return K2_NO_LOCATION;
	k2_map.previous_location = loc;
	return loc;
}

static uint16_t k2_step_player(void)
{
	if (!k2_map.laid_out)
		return K2_NO_LOCATION;
	bool path_active = k2_map.path_active;
	k2_path_step();
	struct k2_sprite *sp = k2_player();
	if (path_active || !sp)
		return K2_NO_LOCATION;
	vm_peek();
	int dx = input_down(INPUT_RIGHT) - input_down(INPUT_LEFT);
	int dy = input_down(INPUT_DOWN) - input_down(INPUT_UP);
	if (!dx && !dy && input_down(INPUT_ACTIVATE)) {
		unsigned x, y;
		cursor_get_pos(&x, &y);
		int tx = (int)(x / K2_TILE) + k2_map.x;
		int ty = (int)(y / K2_TILE) + k2_map.y;
		dx = (tx >= sp->x + sp->w) - (tx < sp->x);
		dy = (ty >= sp->y + sp->h) - (ty < sp->y + 1);
	}
	if (dx || dy) {
		bool moved_x = k2_move(sp, dx, 0);
		bool moved_y = k2_move(sp, 0, dy);
		if (moved_x || moved_y) {
			if (k2_map.location_mode == MAP_LOCATION_MODE_ONESHOT)
				k2_map.location_enabled = true;
			return K2_NO_LOCATION;
		}
		return 0;
	}
	return input_down(INPUT_CANCEL) ? 0xfffe : K2_NO_LOCATION;
}

static uint16_t k2_interact(void)
{
	uint16_t result = k2_step_player();
	k2_draw(0);
	gfx_update();
	vm_delay(25);
	return result;
}

static void cai5_sys_map(struct param_list *params)
{
	if (game->id != GAME_KAKYUUSEI2) {
		cai5_sys_noop(params);
		return;
	}
	unsigned op = vm_expr_param(params, 0);
	unsigned a = params->nr_params > 1 && params->params[1].type == MES_PARAM_EXPRESSION ?
		vm_expr_param(params, 1) : 0;
	struct k2_sprite *sp = a < k2_map.nr_sprites ? &k2_map.sprites[a] : NULL;
	switch (op) {
	case 0:
		k2_load_mpx(vm_string_param(params, 1));
		break;
	case 1:
		k2_load_records(&k2_map.ccd, vm_string_param(params, 1));
		k2_place_sprites();
		break;
	case 2:
		k2_load_records(&k2_map.eve, vm_string_param(params, 1));
		break;
	case 3:
		k2_place_sprite(a, vm_expr_param(params, 2), vm_expr_param(params, 3));
		k2_map.laid_out = k2_map.pixels != NULL;
		k2_map.x = max(0, min(k2_map.x, k2_map.cols - k2_map.view_cols));
		k2_map.y = max(0, min(k2_map.y, k2_map.rows - k2_map.view_rows));
		break;
	case 4:
		if (a < 3)
			k2_map.palette = a;
		break;
	case 5:
		k2_load_chr(vm_string_param(params, 1), vm_expr_param(params, 2));
		break;
	case 6: {
		unsigned slot = vm_expr_param(params, 2);
		if (slot < ARRAY_SIZE(k2_map.chips) && a < 3)
			k2_map.chips[slot].palettes[a] = a;
		break;
	}
	case 7:
		if (sp)
			sp->state = vm_expr_param(params, 2);
		break;
	case 8:
		if (sp)
			sp->frame = 0;
		break;
	case 9:
		if (sp)
			sp->direction = vm_expr_param(params, 2) & 3;
		break;
	case 10:
		if (sp)
			sp->frame = vm_expr_param(params, 2) & 15;
		break;
	case 11:
		k2_map.location_mode = a;
		k2_map.location_enabled = a != MAP_LOCATION_DISABLED;
		k2_map.previous_location = K2_NO_LOCATION;
		break;
	case 12:
		mem_set_var16(18, k2_location_result());
		break;
	case 13: {
		const uint8_t *e = k2_find_location(a, NULL);
		mem_set_var16(23, e ? le_get16(e, 2) : K2_NO_LOCATION);
		mem_set_var16(24, e ? le_get16(e, 4) : K2_NO_LOCATION);
		break;
	}
	case 14:
		k2_draw(mem_get_sysvar16(mes_sysvar16_flags) & 0x8000 ? cai5_staging_surf() : 0);
		break;
	case 15:
		mem_set_var16(18, k2_interact());
		break;
	case 16:
		mem_set_var16(18, k2_step_player());
		break;
	case 23:
		if (sp)
			sp->direction = vm_expr_param(params, 2) & 3;
		break;
	case 24:
		if (sp && k2_map.laid_out) {
			k2_map.path_sprite = a;
			k2_map.path_x = vm_expr_param(params, 2);
			k2_map.path_y = vm_expr_param(params, 3);
			k2_map.path_active = true;
		}
		break;
	case 25:
		mem_set_var16(18, k2_map.path_active ? 0xff00 : 0);
		if (k2_map.path_active) {
			vm_peek();
			vm_delay(25);
		}
		break;
	case 26:
		k2_map.path_active = false;
		break;
	case 27:
		if (k2_map.nr_sprites) {
			mem_set_var16(23, k2_map.sprites[0].x);
			mem_set_var16(24, k2_map.sprites[0].y);
		}
		break;
	case 28:
		break;
	case 29:
		k2_map.path_active = false;
		break;
	case 30:
		mem_set_var16(18, k2_interact());
		break;
	case 31:
		break;
	default:
		WARNING("Kakyuusei 2 SYS[30](%u) not implemented", op);
		break;
	}
}

static void cai5_sys_28(struct param_list *params)
{
	if (game && game->id == GAME_DATSUIJAN3) {
		dj3_sys_exit_state(params);
		return;
	}
	cai5_sys_noop(params);
}

static void cai5_sys_40(struct param_list *params)
{
	if (game && game->id == GAME_DATSUIJAN3) {
		dj3_sys_mj_char(params);
		return;
	}
	cai5_sys_noop(params);
}

static void cai5_sys_41(struct param_list *params)
{
	if (game && game->id == GAME_DATSUIJAN3) {
		dj3_sys_ranking(params);
		return;
	}
	cai5_sys_noop(params);
}

static void cai5_sys_42(struct param_list *params)
{
	if (game && game->id == GAME_DATSUIJAN3) {
		dj3_sys_town_map(params);
		return;
	}
	cai5_sys_noop(params);
}

unsigned d2008_get_menu_group_items(unsigned group, uint32_t *out_param0, unsigned max_items)
{
	if (group >= D2008_MAX_MENUGROUPS)
		return 0;
	struct d2008_menu_group *g = &d2008_menu_groups[group];
	unsigned n = g->count;
	if (out_param0 && max_items > 0) {
		unsigned copy_n = min(n, max_items);
		for (unsigned i = 0; i < copy_n; i++)
			out_param0[i] = g->items[i].param0;
	}
	return n;
}

void d2008_clear_menu_group(unsigned group)
{
	if (group < D2008_MAX_MENUGROUPS)
		d2008_menu_groups[group].count = 0;
}

void d2008_run_normal_select_group(unsigned group)
{
	if (group >= D2008_MAX_MENUGROUPS) {
		mem_set_var16(18, 1);
		return;
	}
	struct d2008_menu_group *g = &d2008_menu_groups[group];
	if (g->count == 0) {
		mem_set_var16(18, 1);
		return;
	}

	char labels[D2008_MAX_MENU_ITEMS][256];
	uint32_t msz = cai5_mem16_size();
	uint8_t *saved_mem = xmalloc(msz);
	memcpy(saved_mem, memory_raw, msz);
	uint16_t saved_flags = mem_get_sysvar16(mes_sysvar16_flags);

	for (unsigned i = 0; i < g->count; i++) {
		d2008_capture_text = true;
		d2008_captured_len = 0;
		d2008_captured_text[0] = '\0';
		struct vm_pointer saved_ip = vm.ip;
		vm.ip.code = g->items[i].code;
		vm.ip.ptr = g->items[i].ptr;
		game->vm.exec();
		vm.ip = saved_ip;
		d2008_capture_text = false;
		snprintf(labels[i], sizeof(labels[i]), "%s", d2008_captured_text);
	}
	memcpy(memory_raw, saved_mem, msz);
	free(saved_mem);
	mem_set_sysvar16(mes_sysvar16_flags, saved_flags);

	bool prev_ov0 = gfx.overlay[0].enabled;
	SDL_Surface *ov = gfx_get_overlay(1);
	int vw = (int)cai5_view_w();
	int vh = (int)cai5_view_h();
	int fs = gfx.text.size > 0 ? gfx.text.size : 16;
	int box_w = vw - 40;
	if (box_w > 640) box_w = 640;
	int box_h = max(48, fs + 24);
	int gap = 8;
	int box_x = (vw - box_w) / 2;
	unsigned total = g->count;
	const unsigned page_size = 8;
	unsigned max_page = (total - 1) / page_size;
	unsigned page = 0;

	int hovered = -1, sel = 0, prev_h = -999, prev_s = -1;
	unsigned prev_page = ~0u;
	bool dirty = true;
	bool pointer_mode = false;
	bool pending_touch_tap = false;
	bool prev_up = false, prev_down = false, prev_left = false, prev_right = false;
	uint16_t chosen = (uint16_t)(g->items[0].param0 + 1);

	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);

	unsigned prev_mx = 0, prev_my = 0;
	cursor_get_pos(&prev_mx, &prev_my);
	uint32_t prev_tap_seq = ai5_touch_get_tap_seq();

	while (!vm_restart_requested()) {
		vm_peek();
		bool up = input_down(INPUT_UP);
		bool dn = input_down(INPUT_DOWN);
		bool lt = input_down(INPUT_LEFT) || input_down(INPUT_PAGE_UP);
		bool rt = input_down(INPUT_RIGHT) || input_down(INPUT_PAGE_DOWN);
		bool activate = input_down(INPUT_ACTIVATE);

		unsigned start_idx = page * page_size;
		unsigned on_page = min(page_size, total - start_idx);
		bool has_prev = (page > 0);
		bool has_next = (page < max_page);
		int nav_h = (has_prev ? 36 : 0) + (has_next ? 36 : 0);
		int content_h = (int)on_page * (box_h + gap) - gap + nav_h;
		int area_h = (!has_prev && !has_next && on_page <= 6) ? 430 : (vh - 24);
		int y0 = (area_h - content_h) / 2;
		if (y0 < 16) y0 = 16;

		SDL_Rect prev_r = { 0 }, next_r = { 0 };
		SDL_Rect item_r[8];
		int cur_y = y0;
		if (has_prev) {
			prev_r = (SDL_Rect){ box_x, cur_y, box_w, 30 };
			cur_y += 36;
		}
		for (unsigned i = 0; i < on_page; i++) {
			item_r[i] = (SDL_Rect){ box_x, cur_y, box_w, box_h };
			cur_y += box_h + gap;
		}
		if (has_next)
			next_r = (SDL_Rect){ box_x, cur_y, box_w, 30 };

		unsigned mx = 0, my = 0;
		cursor_get_pos(&mx, &my);
		uint32_t cur_tap_seq = ai5_touch_get_tap_seq();
		int hit = -1;
		if (has_prev && (int)mx >= prev_r.x && (int)mx < prev_r.x + prev_r.w
				&& (int)my >= prev_r.y && (int)my < prev_r.y + prev_r.h) {
			hit = -2;
		} else if (has_next && (int)mx >= next_r.x && (int)mx < next_r.x + next_r.w
				&& (int)my >= next_r.y && (int)my < next_r.y + next_r.h) {
			hit = -3;
		} else {
			for (unsigned i = 0; i < on_page; i++) {
				if ((int)mx >= item_r[i].x && (int)mx < item_r[i].x + item_r[i].w
						&& (int)my >= item_r[i].y && (int)my < item_r[i].y + item_r[i].h) {
					hit = (int)i;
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
			hovered = hit;
			if (hit >= 0) sel = hit;
		} else if (!activate && (mx != prev_mx || my != prev_my)) {
			prev_mx = mx;
			prev_my = my;
			pointer_mode = true;
			pending_touch_tap = false;
			hovered = hit;
			if (hit >= 0) sel = hit;
		} else if (pointer_mode) {
			prev_mx = mx;
			prev_my = my;
			hovered = hit;
		} else {
			prev_mx = mx;
			prev_my = my;
			hovered = -1;
		}

		bool page_changed = false;
		if (up && !prev_up) {
			pointer_mode = false;
			pending_touch_tap = false;
			hovered = -1;
			if (sel > 0) sel--;
			else if (has_prev) { page--; sel = (int)page_size - 1; page_changed = true; }
			else sel = (int)on_page - 1;
		} else if (dn && !prev_down) {
			pointer_mode = false;
			pending_touch_tap = false;
			hovered = -1;
			if (sel + 1 < (int)on_page) sel++;
			else if (has_next) { page++; sel = 0; page_changed = true; }
			else sel = 0;
		} else if (lt && !prev_left && has_prev) {
			pointer_mode = false;
			pending_touch_tap = false;
			hovered = -1;
			page--;
			sel = 0;
			page_changed = true;
		} else if (rt && !prev_right && has_next) {
			pointer_mode = false;
			pending_touch_tap = false;
			hovered = -1;
			page++;
			sel = 0;
			page_changed = true;
		}
		prev_up = up;
		prev_down = dn;
		prev_left = lt;
		prev_right = rt;
		if (page_changed) {
			dirty = true;
			continue;
		}

		if (dirty || hovered != prev_h || sel != prev_s || page != prev_page) {
			SDL_FillRect(ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
			SDL_Color white = { 245, 245, 245, 255 };
			SDL_Color yellow = { 255, 240, 120, 255 };
			SDL_Color black = { 0, 0, 0, 255 };
			if (has_prev) {
				bool hi = (hovered == -2);
				fill_rgba32_rect(ov, prev_r.x, prev_r.y, prev_r.w, prev_r.h,
						hi ? 64 : 18, hi ? 44 : 26, hi ? 84 : 44, 230);
				stroke_rgba32_rect(ov, prev_r.x, prev_r.y, prev_r.w, prev_r.h,
						hi ? 255 : 100, hi ? 210 : 150, hi ? 120 : 210, 255);
				draw_utf8_on_rgba32(ov, prev_r.x + (prev_r.w - 72) / 2, prev_r.y + 7,
						"▲ Prev", hi ? yellow : white, black);
			}
			for (unsigned i = 0; i < on_page; i++) {
				bool hi = (hovered == (int)i) || (hovered == -1 && sel == (int)i);
				fill_rgba32_rect(ov, item_r[i].x, item_r[i].y, item_r[i].w, item_r[i].h,
						hi ? 64 : 18, hi ? 44 : 26, hi ? 84 : 44, 230);
				stroke_rgba32_rect(ov, item_r[i].x, item_r[i].y, item_r[i].w, item_r[i].h,
						hi ? 255 : 100, hi ? 210 : 150, hi ? 120 : 210, 255);
				draw_encoded_on_rgba32(ov, item_r[i].x + 24, item_r[i].y + (box_h - fs) / 2,
						labels[start_idx + i], hi ? yellow : white, black);
			}
			if (has_next) {
				bool hi = (hovered == -3);
				fill_rgba32_rect(ov, next_r.x, next_r.y, next_r.w, next_r.h,
						hi ? 64 : 18, hi ? 44 : 26, hi ? 84 : 44, 230);
				stroke_rgba32_rect(ov, next_r.x, next_r.y, next_r.w, next_r.h,
						hi ? 255 : 100, hi ? 210 : 150, hi ? 120 : 210, 255);
				draw_utf8_on_rgba32(ov, next_r.x + (next_r.w - 72) / 2, next_r.y + 7,
						"▼ Next", hi ? yellow : white, black);
			}
			gfx_overlay_enable(1);
			gfx_screen_dirty();
			gfx_update();
			prev_h = hovered;
			prev_s = sel;
			prev_page = page;
			dirty = false;
		}

		if (activate) {
			bool touch_activate = fresh_touch || pending_touch_tap;
			pending_touch_tap = false;
			_input_wait_until_up(INPUT_ACTIVATE);
			prev_tap_seq = ai5_touch_get_tap_seq();
			if (touch_activate) {
				if (hit == -2 && has_prev) {
					page--;
					sel = 0;
					pointer_mode = false;
					hovered = -1;
				} else if (hit == -3 && has_next) {
					page++;
					sel = 0;
					pointer_mode = false;
					hovered = -1;
				} else if (hit >= 0 && hit < (int)on_page) {
					/* AI5WIN CNormalSelect (0x4905c4) & CPrizeSelect (0x491617): always param0 + 1 */
					chosen = (uint16_t)(g->items[start_idx + (unsigned)hit].param0 + 1);
					break;
				} else if (total == 1) {
					/* Single-option prompt (e.g. "何もしない"): accept tap anywhere so user is never trapped */
					chosen = (uint16_t)(g->items[0].param0 + 1);
					break;
				}
			} else if (pointer_mode && hovered == -2 && has_prev) {
				page--;
				sel = 0;
				pointer_mode = false;
				hovered = -1;
			} else if (pointer_mode && hovered == -3 && has_next) {
				page++;
				sel = 0;
				pointer_mode = false;
				hovered = -1;
			} else {
				int pick = (pointer_mode && hovered >= 0) ? hovered : sel;
				if (pick >= 0 && pick < (int)on_page) {
					/* AI5WIN CNormalSelect (0x4905c4) & CPrizeSelect (0x491617): always param0 + 1 */
					chosen = (uint16_t)(g->items[start_idx + (unsigned)pick].param0 + 1);
					break;
				}
			}
		} else if (total == 1 && input_down(INPUT_CANCEL)) {
			_input_wait_until_up(INPUT_CANCEL);
			chosen = (uint16_t)(g->items[0].param0 + 1);
			break;
		}
		vm_delay(16);
	}

	SDL_FillRect(ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
	gfx_overlay_disable(1);
	if (prev_ov0)
		gfx_overlay_enable(0);
	gfx_screen_dirty();
	gfx_update();
	mem_set_var16(18, chosen);
}

/* ======================== UTIL[0..15] Handlers ======================== */

static void d2008_util_shake(struct param_list *params)
{
	int vw = (int)cai5_view_w();
	int vh = (int)cai5_view_h();
	int count = params->nr_params > 1 ? (int)vm_expr_param(params, 1) : 4;
	int amp = params->nr_params > 2 ? (int)vm_expr_param(params, 2) : 6;
	if (count <= 0) count = 4;
	if (count > 30) count = 30;
	if (amp <= 0) amp = 6;
	if (amp >= vh) amp = 8;
	unsigned backup = cai5_backup_surf();
	gfx_copy(0, 0, vw, vh, 0, 0, 0, backup);
	for (int i = 0; i < count && !vm_restart_requested(); i++) {
		int dy = (i & 1) ? amp : -amp;
		gfx_fill(0, 0, vw, vh, 0, 0);
		if (dy > 0)
			gfx_copy(0, 0, vw, vh - dy, backup, 0, dy, 0);
		else
			gfx_copy(0, -dy, vw, vh + dy, backup, 0, 0, 0);
		vm_peek();
		vm_delay(30);
	}
	gfx_copy(0, 0, vw, vh, backup, 0, 0, 0);
	gfx_update();
}

static void d2008_util_meswnd(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 1);
	switch (sub) {
	case 0:
		d2008_meswnd_update_statusbar();
		if (d2008_meswnd.status_visible || d2008_meswnd.mes_visible)
			d2008_meswnd_refresh_overlay();
		break;
	case 1: {
		bool show = (vm_expr_param(params, 2) == 1);
		d2008_meswnd.mes_visible = show;
		if (show)
			d2008_meswnd.mes_dirty = true;
		d2008_meswnd.status_y = 360;
		d2008_meswnd.status_visible = show && (mem_get_var4(4006) == 1);
		d2008_meswnd_refresh_overlay();
		break;
	}
	case 2: {
		bool show = (vm_expr_param(params, 2) == 1);
		d2008_meswnd.mes_visible = false;
		d2008_meswnd.status_y = 448;
		d2008_meswnd.status_visible = show;
		if (show)
			d2008_meswnd_update_statusbar();
		d2008_meswnd_refresh_overlay();
		break;
	}
	case 3: {
		bool show = (vm_expr_param(params, 2) == 1);
		d2008_meswnd.mes_visible = show;
		if (show)
			d2008_meswnd.mes_dirty = true;
		d2008_meswnd_refresh_overlay();
		break;
	}
	default:
		WARNING("d2008 UTIL[1](%u) not implemented", sub);
		break;
	}
}

static void d2008_util_crossfade(struct param_list *params)
{
	uint32_t speed = params->nr_params > 1 ? vm_expr_param(params, 1) : 32;
	d2008_run_crossfade(speed);
}

static void d2008_util_pattern_wipe(struct param_list *params)
{
	(void)params;
	int vw = (int)cai5_view_w();
	int vh = (int)cai5_view_h();
	unsigned staging = mem_get_sysvar16(23);
	if (staging == 0 || staging >= GFX_NR_SURFACES)
		staging = cai5_staging_surf();
	if (!d2008_disp_effect_enabled()) {
		gfx_copy(0, 0, vw, vh, staging, 0, 0, 0);
		gfx_update();
		return;
	}
	d2008_run_crossfade(32);
}

/* UTIL[4]: CNormalSelect — modal 4/page choice box from menu_groups[100] */
static void d2008_util_normal_select(struct param_list *params)
{
	(void)params;
	texthook_commit();
	struct d2008_menu_group *g = &d2008_menu_groups[100];
	if (g->count == 0) {
		mem_set_var16(13, 0);
		return;
	}

	// Capture text labels for each menu entry by running its DEFMENU body in capture mode
	char labels[D2008_MAX_MENU_ITEMS][256];
	uint32_t msz = cai5_mem16_size();
	uint8_t *saved_mem = xmalloc(msz);
	memcpy(saved_mem, memory_raw, msz);
	uint16_t saved_flags = mem_get_sysvar16(mes_sysvar16_flags);

	for (unsigned i = 0; i < g->count; i++) {
		d2008_capture_text = true;
		d2008_captured_len = 0;
		d2008_captured_text[0] = '\0';

		struct vm_pointer saved_ip = vm.ip;
		vm.ip.code = g->items[i].code;
		vm.ip.ptr = g->items[i].ptr;
		game->vm.exec();
		vm.ip = saved_ip;

		d2008_capture_text = false;
		snprintf(labels[i], sizeof(labels[i]), "%s", d2008_captured_text);
	}

	memcpy(memory_raw, saved_mem, msz);
	free(saved_mem);
	mem_set_sysvar16(mes_sysvar16_flags, saved_flags);

	bool prev_ov0 = gfx.overlay[0].enabled;
	SDL_Surface *ov = gfx_get_overlay(1);

	const int box_w = 496;
	const int box_h = 52;
	const int box_x = (640 - box_w) / 2; // 72
	unsigned total = g->count;
	unsigned max_page = (total + 3) / 4 - 1;
	unsigned page = 0;
	int hovered = -1;
	int sel_kb = 0;
	bool allow_cancel = (mem_get_var4(101) == 1);
	uint16_t result = 0;

	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);

	unsigned prev_mx = 0, prev_my = 0;
	cursor_get_pos(&prev_mx, &prev_my);
	uint32_t prev_tap_seq = ai5_touch_get_tap_seq();
	bool pointer_mode = false;
	bool pending_touch_tap = false;
	bool prev_up = false, prev_down = false, prev_left = false, prev_right = false;
	int prev_hovered = -999, prev_sel = -1;
	unsigned prev_page = ~0u;
	bool needs_redraw = true;

	while (!vm_restart_requested()) {
		vm_peek();
		bool up = input_down(INPUT_UP);
		bool down = input_down(INPUT_DOWN);
		bool left = input_down(INPUT_LEFT);
		bool right = input_down(INPUT_RIGHT);
		bool activate = input_down(INPUT_ACTIVATE);
		bool cancel = allow_cancel && input_down(INPUT_CANCEL);

		unsigned start_idx = page * 4;
		unsigned on_page = min(4u, total - start_idx);
		bool has_prev = (page > 0);
		bool has_next = (page < max_page);
		int nav_h = (has_prev ? 36 : 0) + (has_next ? 36 : 0);
		int content_h = (int)on_page * box_h + nav_h;
		int y0 = (380 - content_h) / 2;
		if (y0 < 16) y0 = 16;

		// Build clickable rects: [0..on_page-1] items, plus optional prev(-2) / next(-3)
		SDL_Rect item_r[4];
		SDL_Rect prev_r = {0}, next_r = {0};
		int cur_y = y0;
		if (has_prev) {
			prev_r = (SDL_Rect){ box_x, cur_y, box_w, 32 };
			cur_y += 36;
		}
		for (unsigned i = 0; i < on_page; i++) {
			item_r[i] = (SDL_Rect){ box_x, cur_y, box_w, box_h };
			cur_y += box_h;
		}
		if (has_next) {
			next_r = (SDL_Rect){ box_x, cur_y, box_w, 32 };
		}

		// Mouse / touch hit test without letting a stale touch cursor clobber D-pad focus
		unsigned mx = 0, my = 0;
		cursor_get_pos(&mx, &my);
		uint32_t cur_tap_seq = ai5_touch_get_tap_seq();
		int hit = -1;
		if (has_prev && (int)mx >= prev_r.x && (int)mx < prev_r.x + prev_r.w
				&& (int)my >= prev_r.y && (int)my < prev_r.y + prev_r.h) {
			hit = -2;
		} else if (has_next && (int)mx >= next_r.x && (int)mx < next_r.x + next_r.w
				&& (int)my >= next_r.y && (int)my < next_r.y + next_r.h) {
			hit = -3;
		} else {
			for (unsigned i = 0; i < on_page; i++) {
				if ((int)mx >= item_r[i].x && (int)mx < item_r[i].x + item_r[i].w
						&& (int)my >= item_r[i].y && (int)my < item_r[i].y + item_r[i].h) {
					hit = (int)i;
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
			hovered = hit;
			if (hit >= 0) sel_kb = hit;
		} else if (!activate && (mx != prev_mx || my != prev_my)) {
			prev_mx = mx;
			prev_my = my;
			pointer_mode = true;
			pending_touch_tap = false;
			hovered = hit;
			if (hit >= 0) sel_kb = hit;
		} else if (pointer_mode) {
			prev_mx = mx;
			prev_my = my;
			hovered = hit;
		} else {
			prev_mx = mx;
			prev_my = my;
			hovered = -1;
		}

		bool page_changed = false;
		if (up && !prev_up) {
			pointer_mode = false;
			pending_touch_tap = false;
			hovered = -1;
			if (sel_kb > 0) sel_kb--;
			else if (has_prev) { page--; sel_kb = 3; page_changed = true; }
		} else if (down && !prev_down) {
			pointer_mode = false;
			pending_touch_tap = false;
			hovered = -1;
			if (sel_kb + 1 < (int)on_page) sel_kb++;
			else if (has_next) { page++; sel_kb = 0; page_changed = true; }
		} else if (left && !prev_left && has_prev) {
			pointer_mode = false;
			pending_touch_tap = false;
			hovered = -1;
			page--;
			sel_kb = 0;
			page_changed = true;
		} else if (right && !prev_right && has_next) {
			pointer_mode = false;
			pending_touch_tap = false;
			hovered = -1;
			page++;
			sel_kb = 0;
			page_changed = true;
		}
		prev_up = up; prev_down = down; prev_left = left; prev_right = right;
		if (page_changed) {
			needs_redraw = true;
			continue;
		}

		// Re-render choice boxes only when visual state changes
		if (needs_redraw || hovered != prev_hovered || sel_kb != prev_sel || page != prev_page) {
			SDL_FillRect(ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
			SDL_Color white = { 255, 255, 255, 255 };
			SDL_Color yellow = { 255, 240, 120, 255 };
			SDL_Color black = { 0, 0, 0, 255 };

			if (has_prev) {
				gfx_alpha_blit_to_rgba32(0, 704, box_w, 32, 4, prev_r.x, prev_r.y, ov, true);
				draw_utf8_on_rgba32(ov, prev_r.x + 210, prev_r.y + 8, "▲ Prev",
						hovered == -2 ? yellow : white, black);
			}
			for (unsigned i = 0; i < on_page; i++) {
				bool hi = (hovered == (int)i) || (hovered == -1 && sel_kb == (int)i);
				int src_y = hi ? 444 : 392; // pink highlight vs gray normal in MESFRAME.MMO
				gfx_alpha_blit_to_rgba32(0, src_y, box_w, box_h, 4, item_r[i].x, item_r[i].y, ov, true);
				draw_encoded_on_rgba32(ov, item_r[i].x + 24, item_r[i].y + 18,
						labels[start_idx + i], hi ? yellow : white, black);
			}
			if (has_next) {
				gfx_alpha_blit_to_rgba32(0, 704, box_w, 32, 4, next_r.x, next_r.y, ov, true);
				draw_utf8_on_rgba32(ov, next_r.x + 210, next_r.y + 8, "▼ Next",
						hovered == -3 ? yellow : white, black);
			}

			gfx_overlay_enable(1);
			gfx_screen_dirty();
			vm_peek();
			prev_hovered = hovered;
			prev_sel = sel_kb;
			prev_page = page;
			needs_redraw = false;
		}

		if (activate) {
			bool touch_activate = fresh_touch || pending_touch_tap;
			pending_touch_tap = false;
			_input_wait_until_up(INPUT_ACTIVATE);
			prev_tap_seq = ai5_touch_get_tap_seq();
			if (touch_activate) {
				if (hit == -2 && has_prev) {
					page--;
					sel_kb = 0;
					pointer_mode = false;
					hovered = -1;
				} else if (hit == -3 && has_next) {
					page++;
					sel_kb = 0;
					pointer_mode = false;
					hovered = -1;
				} else if (hit >= 0 && hit < (int)on_page) {
					result = (uint16_t)(g->items[start_idx + (unsigned)hit].param0 + 1);
					break;
				}
			} else if (pointer_mode && hovered == -2 && has_prev) {
				page--;
				sel_kb = 0;
				pointer_mode = false;
				hovered = -1;
			} else if (pointer_mode && hovered == -3 && has_next) {
				page++;
				sel_kb = 0;
				pointer_mode = false;
				hovered = -1;
			} else {
				int pick = (pointer_mode && hovered >= 0) ? hovered : sel_kb;
				if (pick >= 0 && pick < (int)on_page) {
					result = (uint16_t)(g->items[start_idx + (unsigned)pick].param0 + 1);
					break;
				}
			}
		} else if (cancel) {
			_input_wait_until_up(INPUT_CANCEL);
			result = 0;
			break;
		}
		vm_delay(16);
	}

	gfx_overlay_disable(1);
	if (prev_ov0)
		gfx_overlay_enable(0);
	gfx_screen_dirty();
	mem_set_var16(13, result);
}

/* UTIL[5]: CBGSelect — modal A6 hotspot point-and-click selector */
static void d2008_util_bg_select(struct param_list *params)
{
	(void)params;
	uint32_t a6_off = mem_get_sysvar32(3);
	uint8_t *a6 = d2008_raw_ptr(a6_off, 10);
	if (!a6) {
		mem_set_var16(21, 0);
		mem_set_var16(13, 0);
		return;
	}

	static const char *const verb_labels[14] = {
		"观察·调查",
		"对话",
		"敲打",
		"抽插",
		"弄开",
		"抓住",
		"亲吻",
		"摸",
		"揉",
		"舔",
		"咬",
		"×××",
		"？？？",
		"请根据图标提示点击屏幕",
	};

	// Collect unique hotspot IDs and their union bounding boxes (for keyboard/gamepad cycling)
	struct { uint16_t id, x1, y1, x2, y2, cx, cy; } spots[128];
	unsigned nspots = 0;
	for (unsigned off = 0; mem_ptr_valid(a6 + off, 10); off += 10) {
		uint16_t id = le_get16(a6, off + 0);
		if (id == 0xffff)
			break;
		uint16_t x1 = le_get16(a6, off + 2);
		uint16_t y1 = le_get16(a6, off + 4);
		uint16_t x2 = le_get16(a6, off + 6);
		uint16_t y2 = le_get16(a6, off + 8);
		unsigned found = nspots;
		for (unsigned i = 0; i < nspots; i++) {
			if (spots[i].id == id) {
				found = i;
				break;
			}
		}
		if (found < nspots) {
			if (x1 < spots[found].x1) spots[found].x1 = x1;
			if (y1 < spots[found].y1) spots[found].y1 = y1;
			if (x2 > spots[found].x2) spots[found].x2 = x2;
			if (y2 > spots[found].y2) spots[found].y2 = y2;
		} else if (nspots < 128) {
			spots[nspots].id = id;
			spots[nspots].x1 = x1;
			spots[nspots].y1 = y1;
			spots[nspots].x2 = x2;
			spots[nspots].y2 = y2;
			spots[nspots].cx = (uint16_t)((x1 + x2) / 2);
			spots[nspots].cy = (uint16_t)((y1 + y2) / 2);
			nspots++;
		}
	}

	SDL_Surface *ov = gfx_get_overlay(1);
	cursor_show();
	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);

	uint32_t chosen = 0;
	int cur_idx = -1;
	bool kb_nav = false;
	bool prev_left = false, prev_right = false, prev_up = false, prev_down = false;
	uint16_t prev_hit_id = 0xfffe;
	int prev_pill_y = -1;
	int prev_cur_idx = -2;
	bool prev_kb_nav = false;
	bool needs_redraw = true;

	while (!vm_restart_requested()) {
		vm_peek();
		unsigned mx = 0, my = 0;
		cursor_get_pos(&mx, &my);
		uint16_t hit_id = d2008_a6_lookup(mx, my, a6_off);

		// Keyboard / gamepad cycle through unique hotspots
		bool left = input_down(INPUT_LEFT);
		bool right = input_down(INPUT_RIGHT);
		bool up = input_down(INPUT_UP);
		bool down = input_down(INPUT_DOWN);
		if (nspots > 0) {
			if ((right && !prev_right) || (down && !prev_down)) {
				cur_idx = (cur_idx + 1) % (int)nspots;
				cursor_set_pos(spots[cur_idx].cx, spots[cur_idx].cy);
				mx = spots[cur_idx].cx;
				my = spots[cur_idx].cy;
				hit_id = spots[cur_idx].id;
				kb_nav = true;
			} else if ((left && !prev_left) || (up && !prev_up)) {
				cur_idx = (cur_idx <= 0) ? (int)nspots - 1 : cur_idx - 1;
				cursor_set_pos(spots[cur_idx].cx, spots[cur_idx].cy);
				mx = spots[cur_idx].cx;
				my = spots[cur_idx].cy;
				hit_id = spots[cur_idx].id;
				kb_nav = true;
			}
		}
		prev_left = left; prev_right = right; prev_up = up; prev_down = down;

		// Compute bottom verb pill placement (dodging up when mouse overlaps it)
		const char *label = verb_labels[13];
		int pill_w = 240;
		if (hit_id != 0xffff) {
			unsigned verb = (hit_id >> 8);
			label = (verb < 13) ? verb_labels[verb] : verb_labels[12];
			pill_w = 144;
		}
		int pill_x = (640 - pill_w) / 2;
		int pill_y = 438;
		int pill_h = 34;
		if ((int)mx >= pill_x && (int)mx < pill_x + pill_w &&
		    (int)my >= pill_y && (int)my < pill_y + pill_h) {
			pill_y = 404;
		}

		if (needs_redraw || hit_id != prev_hit_id || pill_y != prev_pill_y ||
		    kb_nav != prev_kb_nav || (kb_nav && cur_idx != prev_cur_idx)) {
			SDL_FillRect(ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
			if (kb_nav && hit_id != 0xffff && cur_idx >= 0 && cur_idx < (int)nspots) {
				stroke_rgba32_rect(ov, spots[cur_idx].x1, spots[cur_idx].y1,
						spots[cur_idx].x2 - spots[cur_idx].x1 + 1,
						spots[cur_idx].y2 - spots[cur_idx].y1 + 1,
						120, 220, 255, 180);
			}
			fill_rgba32_rect(ov, pill_x, pill_y, pill_w, pill_h, 24, 34, 60, 215);
			stroke_rgba32_rect(ov, pill_x, pill_y, pill_w, pill_h, 110, 195, 255, 240);
			// Center label horizontally
			int char_cols = 0;
			for (const unsigned char *p = (const unsigned char *)label; *p; ) {
				if (*p < 0x80) { char_cols += 1; p += 1; }
				else if ((*p & 0xE0) == 0xC0 && p[1]) { char_cols += 2; p += 2; }
				else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) { char_cols += 2; p += 3; }
				else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) { char_cols += 2; p += 4; }
				else { p += 1; }
			}
			int tx = pill_x + (pill_w - char_cols * 8) / 2;
			if (tx < pill_x + 6) tx = pill_x + 6;
			draw_utf8_on_rgba32(ov, tx, pill_y + 9, label,
					(SDL_Color){255, 255, 255, 255}, (SDL_Color){0, 0, 0, 255});
			gfx_overlay_enable(1);
			gfx_screen_dirty();
			vm_peek();
			prev_hit_id = hit_id;
			prev_pill_y = pill_y;
			prev_cur_idx = cur_idx;
			prev_kb_nav = kb_nav;
			needs_redraw = false;
		}

		if (input_down(INPUT_ACTIVATE)) {
			_input_wait_until_up(INPUT_ACTIVATE);
			if (hit_id != 0xffff) {
				// AI5WIN.exe 0x412f4d: chosen = hit_id + 0x100
				chosen = (uint32_t)hit_id + 0x100u;
				break;
			}
		} else if (input_down(INPUT_CANCEL)) {
			_input_wait_until_up(INPUT_CANCEL);
			chosen = 0;
			break;
		}
		vm_delay(16);
	}

	gfx_overlay_disable(1);
	gfx_screen_dirty();
	cursor_load(0, 2, NULL);
	mem_set_var16(21, (uint16_t)(chosen >> 8));
	mem_set_var16(13, (uint16_t)(chosen & 0xff));
}

/* UTIL[6]: 24-bit 40x30 Map (reuses map.c with 2008 buffer offsets) */
static void d2008_util_map(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 1);
	switch (sub) {
	case 0:  map_load_tilemap(); break;
	case 1:  map_spawn_sprite(vm_expr_param(params, 2), vm_expr_param(params, 3),
					 vm_expr_param(params, 4)); break;
	case 2:  map_load_tiles(); break;
	case 3:  map_load_tiles(); break;
	case 4:  map_load_sprite_scripts(); break;
	case 5:  map_set_sprite_script(vm_expr_param(params, 2), vm_expr_param(params, 3)); break;
	case 6:  map_place_sprites(); break;
	case 7:  map_set_sprite_state(vm_expr_param(params, 2), vm_expr_param(params, 3)); break;
	case 8:  map_exec_sprites_and_redraw(); break;
	case 9:  map_exec_sprites(); break;
	case 10:
	case 11: map_draw_tiles(); break;
	case 12: map_set_location_mode(vm_expr_param(params, 2)); break;
	case 13: map_get_location(); break;
	case 14: map_move_sprite(vm_expr_param(params, 2), vm_expr_param(params, 3)); break;
	case 15: map_path_sprite(vm_expr_param(params, 2), vm_expr_param(params, 3),
					 vm_expr_param(params, 4)); break;
	case 16: map_stop_pathing(); break;
	case 17: map_get_pathing(); break;
	case 20: map_rewind_sprite_pos(vm_expr_param(params, 2), vm_expr_param(params, 3)); break;
	case 21: map_skip_pathing(vm_expr_param(params, 2)); break;
	case 22: map_set_sprite_anim(vm_expr_param(params, 2), vm_expr_param(params, 3)); break;
	case 24: map_load_palette(vm_string_param(params, 2), vm_expr_param(params, 3)); break;
	case 25: map_load_bitmap(vm_string_param(params, 2), vm_expr_param(params, 3),
					 vm_expr_param(params, 4), vm_expr_param(params, 5)); break;
	default:
		WARNING("d2008 UTIL[6](%u) not implemented", sub);
		break;
	}
}

static void d2008_util_clear_params(struct param_list *params)
{
	(void)params;
}

static void d2008_util_scroll_wipe(struct param_list *params)
{
	(void)params;
	int vw = (int)cai5_view_w();
	int vh = (int)cai5_view_h();
	int step = (d2008_ini_get("DispEffect", "IsPlay", config.d2008.disp_effect) == 1) ? 4 : 2;
	if (!d2008_disp_effect_enabled()) {
		gfx_copy(0, 0, vw, vh, 7, 0, 0, 0);
		gfx_update();
		return;
	}
	vm_timer_t timer = vm_timer_create();
	for (int sy = vh - step; sy >= 0; sy -= step) {
		gfx_copy(0, sy, vw, vh, 7, 0, 0, 0);
		vm_peek();
		if (input_down(INPUT_CTRL) || input_down(INPUT_ACTIVATE) || vm_restart_requested())
			break;
		vm_timer_tick(&timer, (unsigned)(16.0 * config.transition_speed));
	}
	gfx_copy(0, 0, vw, vh, 7, 0, 0, 0);
	gfx_update();
}

static size_t d2008_backspace_encoded(uint8_t *buf, size_t len)
{
	if (len == 0)
		return 0;
	size_t pos = 0, last_pos = 0;
	while (pos < len) {
		last_pos = pos;
		unsigned clen = ai5_encoding_char_len((const char *)buf + pos);
		if (clen == 0 || pos + clen > len)
			clen = 1;
		pos += clen;
	}
	buf[last_pos] = '\0';
	return last_pos;
}

static bool d2008_append_text_input(uint8_t *buf, size_t *len_p, size_t max_len, const char *utf8_text)
{
	if (!utf8_text || !utf8_text[0])
		return false;
	bool changed = false;
	enum ai5_encoding enc = ai5_encoding_effective();
	if (enc == AI5_ENC_UTF8) {
		const uint8_t *p = (const uint8_t *)utf8_text;
		while (*p) {
			unsigned clen = 1;
			uint8_t b0 = *p;
			if (b0 < 0x80) {
				if (b0 < 0x20 || b0 == 0x7f) {
					p++;
					continue;
				}
				clen = 1;
			} else if ((b0 & 0xE0) == 0xC0 && p[1] && (p[1] & 0xC0) == 0x80) {
				clen = 2;
			} else if ((b0 & 0xF0) == 0xE0 && p[1] && p[2]
					&& (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
				clen = 3;
			} else if ((b0 & 0xF8) == 0xF0 && p[1] && p[2] && p[3]
					&& (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80
					&& (p[3] & 0xC0) == 0x80) {
				clen = 4;
			} else {
				p++;
				continue;
			}
			if (*len_p + clen > max_len)
				break;
			memcpy(buf + *len_p, p, clen);
			*len_p += clen;
			buf[*len_p] = '\0';
			changed = true;
			p += clen;
		}
	} else {
		string conv = utf8_cstring_to_sjis(utf8_text, strlen(utf8_text));
		if (conv) {
			size_t conv_len = string_length(conv);
			size_t pos = 0;
			while (pos < conv_len) {
				uint8_t b0 = (uint8_t)conv[pos];
				if (b0 < 0x20 || b0 == 0x7f) {
					pos++;
					continue;
				}
				unsigned clen = ai5_encoding_char_len(conv + pos);
				if (clen == 0 || pos + clen > conv_len)
					clen = 1;
				if (*len_p + clen > max_len)
					break;
				memcpy(buf + *len_p, conv + pos, clen);
				*len_p += clen;
				buf[*len_p] = '\0';
				changed = true;
				pos += clen;
			}
			string_free(conv);
		}
	}
	return changed;
}

static void d2008_mouse_event_to_logical(int bx, int by, int *mx, int *my)
{
	int rlw = 0, rlh = 0;
	if (gfx.renderer)
		SDL_RenderGetLogicalSize(gfx.renderer, &rlw, &rlh);
	if (rlw > 0 && rlh > 0) {
		/* SDL_RendererEventWatch already converted button.x/y into logical coordinates. */
		*mx = bx;
		*my = by;
	} else if (gfx.renderer) {
		float fx = (float)bx, fy = (float)by;
		SDL_RenderWindowToLogical(gfx.renderer, bx, by, &fx, &fy);
		*mx = (int)fx;
		*my = (int)fy;
	} else {
		*mx = bx;
		*my = by;
	}
}

static bool d2008_touch_event_to_logical(float nx, float ny, int *mx, int *my)
{
	int rlw = 0, rlh = 0;
	if (gfx.renderer)
		SDL_RenderGetLogicalSize(gfx.renderer, &rlw, &rlh);
	if (rlw > 0 && rlh > 0) {
		float fx = nx * (float)gfx_view.w;
		float fy = ny * (float)gfx_view.h;
		if (fx < 0.0f) fx = 0.0f;
		if (fy < 0.0f) fy = 0.0f;
		if (fx >= (float)gfx_view.w) fx = (float)(gfx_view.w - 1);
		if (fy >= (float)gfx_view.h) fy = (float)(gfx_view.h - 1);
		*mx = (int)fx;
		*my = (int)fy;
		return true;
	}
	int win_w = (int)gfx_view.w, win_h = (int)gfx_view.h;
	if (gfx.window)
		SDL_GetWindowSize(gfx.window, &win_w, &win_h);
	int px = (int)(nx * (float)win_w);
	int py = (int)(ny * (float)win_h);
	float fx = (float)px, fy = (float)py;
	if (gfx.renderer)
		SDL_RenderWindowToLogical(gfx.renderer, px, py, &fx, &fy);
	if (fx < 0.0f || fx >= (float)gfx_view.w || fy < 0.0f || fy >= (float)gfx_view.h)
		return false;
	*mx = (int)fx;
	*my = (int)fy;
	return true;
}

/* UTIL[9]: CInputName — interactive name input dialog (mouse/touch/keyboard/gamepad) */
static void d2008_util_input_name(struct param_list *params)
{
	(void)params;
	// Read default 20-byte name from memory_raw + 0x1248
	uint8_t def_raw[20];
	memcpy(def_raw, memory_raw + D2008_NAME_OFF, 20);
	uint8_t cur_raw[20];
	memcpy(cur_raw, def_raw, 20);
	cur_raw[19] = '\0';

	// Trim trailing full-width spaces (0xA1 0xA1 in GBK or 0x81 0x40 in SJIS) for display
	size_t raw_len = strnlen((const char*)cur_raw, 19);
	while (raw_len >= 2) {
		uint8_t a = cur_raw[raw_len - 2], b = cur_raw[raw_len - 1];
		if ((a == 0xa1 && b == 0xa1) || (a == 0x81 && b == 0x40)) {
			raw_len -= 2;
			cur_raw[raw_len] = '\0';
		} else {
			break;
		}
	}
	if (raw_len == 0) {
		memcpy(cur_raw, def_raw, 20);
		cur_raw[19] = '\0';
		raw_len = strnlen((const char*)cur_raw, 19);
	}

	bool prev_ov0 = gfx.overlay[0].enabled;
	SDL_Surface *ov = gfx_get_overlay(1);

	const SDL_Rect name_box = { 150, 188, 340, 44 };
	const SDL_Rect ok_btn  = { 150, 260, 100, 40 };
	const SDL_Rect def_btn = { 270, 260, 100, 40 };
	const SDL_Rect bs_btn  = { 390, 260, 100, 40 };

	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);
#ifndef ELFHUB_IOS
	SDL_StartTextInput();
#endif

	int sel_btn = 0; // 0=OK, 1=Default, 2=Backspace
	bool done = false;
	bool dirty = true;

	while (!done && !vm_restart_requested()) {
#ifdef ELFHUB_IOS
		elfhub_ios_tick();
#endif
		if (atomic_load(&g_ai5_quit_requested)) {
			SDL_StopTextInput();
			sys_exit(0);
		}

		bool bg_needs_resize = false;
		bool bg_needs_recreate = false;
		while (gfx_is_backgrounded()) {
			if (atomic_load(&g_ai5_quit_requested)) {
				SDL_StopTextInput();
				sys_exit(0);
			}
			SDL_Event bg_ev;
			if (SDL_WaitEventTimeout(&bg_ev, 100)) {
				if (bg_ev.type == SDL_QUIT || bg_ev.type == SDL_APP_TERMINATING) {
					atomic_store(&g_ai5_quit_requested, true);
					SDL_StopTextInput();
					sys_exit(0);
				}
				if (bg_ev.type == SDL_APP_DIDENTERFOREGROUND) {
					mixer_pause(false);
					gfx_reset_logical_size();
					gfx_recreate_texture();
					dirty = true;
					bg_needs_resize = false;
					bg_needs_recreate = false;
					break;
				}
				if (bg_ev.type == SDL_APP_WILLENTERBACKGROUND
						|| bg_ev.type == SDL_APP_DIDENTERBACKGROUND) {
					mixer_pause(true);
				} else if (bg_ev.type == SDL_WINDOWEVENT
						&& bg_ev.window.windowID == gfx.window_id) {
					if (bg_ev.window.event == SDL_WINDOWEVENT_RESIZED
							|| bg_ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
						bg_needs_resize = true;
					} else if (bg_ev.window.event == SDL_WINDOWEVENT_CLOSE) {
						if (gfx_confirm_quit()) {
							SDL_StopTextInput();
							sys_exit(0);
						}
					}
				} else if (bg_ev.type == SDL_RENDER_DEVICE_RESET
						|| bg_ev.type == SDL_RENDER_TARGETS_RESET) {
					bg_needs_recreate = true;
				}
			}
		}
		if (bg_needs_resize || bg_needs_recreate) {
			gfx_reset_logical_size();
			if (bg_needs_recreate)
				gfx_recreate_texture();
			dirty = true;
		}

		// Handle direct SDL text/key/lifecycle events
		SDL_Event e;
		while (SDL_PollEvent(&e)) {
			if (e.type == SDL_QUIT || e.type == SDL_APP_TERMINATING) {
				atomic_store(&g_ai5_quit_requested, true);
				SDL_StopTextInput();
				sys_exit(0);
			} else if (e.type == SDL_APP_WILLENTERBACKGROUND
					|| e.type == SDL_APP_DIDENTERBACKGROUND) {
				mixer_pause(true);
			} else if (e.type == SDL_APP_DIDENTERFOREGROUND) {
				mixer_pause(false);
				gfx_reset_logical_size();
				gfx_recreate_texture();
				dirty = true;
			} else if (e.type == SDL_RENDER_DEVICE_RESET
					|| e.type == SDL_RENDER_TARGETS_RESET) {
				gfx_recreate_texture();
				dirty = true;
			} else if (e.type == SDL_WINDOWEVENT) {
				handle_window_event(&e.window);
				if (e.window.windowID == gfx.window_id
						&& (e.window.event == SDL_WINDOWEVENT_EXPOSED
							|| e.window.event == SDL_WINDOWEVENT_RESIZED
							|| e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED
							|| e.window.event == SDL_WINDOWEVENT_SHOWN
							|| e.window.event == SDL_WINDOWEVENT_RESTORED)) {
					dirty = true;
				}
			} else if (e.type == SDL_KEYDOWN) {
				SDL_Keycode k = e.key.keysym.sym;
				if (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE) {
					if (sel_btn == 0 || k == SDLK_RETURN || k == SDLK_KP_ENTER) {
						done = true;
					} else if (sel_btn == 1) {
						memcpy(cur_raw, def_raw, 20);
						cur_raw[19] = '\0';
						raw_len = strnlen((const char*)cur_raw, 19);
						dirty = true;
					} else if (sel_btn == 2 && raw_len > 0) {
						raw_len = d2008_backspace_encoded(cur_raw, raw_len);
						dirty = true;
					}
				} else if (k == SDLK_BACKSPACE && raw_len > 0) {
					raw_len = d2008_backspace_encoded(cur_raw, raw_len);
					dirty = true;
				} else if (k == SDLK_LEFT) {
					sel_btn = (sel_btn + 2) % 3;
					dirty = true;
				} else if (k == SDLK_RIGHT) {
					sel_btn = (sel_btn + 1) % 3;
					dirty = true;
				} else if (k == SDLK_ESCAPE) {
					done = true;
				}
			} else if (e.type == SDL_TEXTINPUT) {
				if (d2008_append_text_input(cur_raw, &raw_len, sizeof(cur_raw) - 1, e.text.text))
					dirty = true;
			} else if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT) {
				if (e.button.windowID != 0 && e.button.windowID != gfx.window_id)
					continue;
				int mx = 0, my = 0;
				d2008_mouse_event_to_logical(e.button.x, e.button.y, &mx, &my);
				if (mx >= name_box.x && mx < name_box.x + name_box.w
						&& my >= name_box.y && my < name_box.y + name_box.h) {
					SDL_StartTextInput();
				} else if (mx >= ok_btn.x && mx < ok_btn.x + ok_btn.w
						&& my >= ok_btn.y && my < ok_btn.y + ok_btn.h) {
					done = true;
				} else if (mx >= def_btn.x && mx < def_btn.x + def_btn.w
						&& my >= def_btn.y && my < def_btn.y + def_btn.h) {
					memcpy(cur_raw, def_raw, 20);
					cur_raw[19] = '\0';
					raw_len = strnlen((const char*)cur_raw, 19);
					dirty = true;
				} else if (mx >= bs_btn.x && mx < bs_btn.x + bs_btn.w
						&& my >= bs_btn.y && my < bs_btn.y + bs_btn.h) {
					if (raw_len > 0) {
						raw_len = d2008_backspace_encoded(cur_raw, raw_len);
						dirty = true;
					}
				} else {
					// Clicking anywhere on the name confirm dialog also confirms if empty/default
					done = true;
				}
			} else if (e.type == SDL_FINGERDOWN && e.tfinger.pressure >= 0.0f) {
				int mx = 0, my = 0;
				if (!d2008_touch_event_to_logical(e.tfinger.x, e.tfinger.y, &mx, &my))
					continue;
				if (mx >= name_box.x && mx < name_box.x + name_box.w
						&& my >= name_box.y && my < name_box.y + name_box.h) {
					SDL_StartTextInput();
				} else if (mx >= def_btn.x && mx < def_btn.x + def_btn.w
						&& my >= def_btn.y && my < def_btn.y + def_btn.h) {
					memcpy(cur_raw, def_raw, 20);
					cur_raw[19] = '\0';
					raw_len = strnlen((const char*)cur_raw, 19);
					dirty = true;
				} else if (mx >= bs_btn.x && mx < bs_btn.x + bs_btn.w
						&& my >= bs_btn.y && my < bs_btn.y + bs_btn.h) {
					if (raw_len > 0) {
						raw_len = d2008_backspace_encoded(cur_raw, raw_len);
						dirty = true;
					}
				} else {
					done = true;
				}
			} else if (e.type == SDL_CONTROLLERBUTTONDOWN) {
				if (e.cbutton.button == SDL_CONTROLLER_BUTTON_A) {
					if (sel_btn == 0) {
						done = true;
					} else if (sel_btn == 1) {
						memcpy(cur_raw, def_raw, 20);
						cur_raw[19] = '\0';
						raw_len = strnlen((const char*)cur_raw, 19);
						dirty = true;
					} else if (sel_btn == 2 && raw_len > 0) {
						raw_len = d2008_backspace_encoded(cur_raw, raw_len);
						dirty = true;
					}
				} else if (e.cbutton.button == SDL_CONTROLLER_BUTTON_B) {
					done = true;
				} else if (e.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_LEFT) {
					sel_btn = (sel_btn + 2) % 3;
					dirty = true;
				} else if (e.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT) {
					sel_btn = (sel_btn + 1) % 3;
					dirty = true;
				}
			}
		}

		if (dirty && !gfx_is_backgrounded()) {
			// Draw modal name input panel
			SDL_FillRect(ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 128));
			fill_rgba32_rect(ov, 110, 130, 420, 200, 28, 36, 54, 236);
			stroke_rgba32_rect(ov, 110, 130, 420, 200, 90, 195, 250, 255);

			SDL_Color white = { 255, 255, 255, 255 };
			SDL_Color cyan  = { 150, 225, 255, 255 };
			SDL_Color yellow = { 255, 240, 120, 255 };
			SDL_Color black = { 0, 0, 0, 255 };

			draw_utf8_on_rgba32(ov, 140, 150, "主人公の名前 / 主角姓名", cyan, black);

			// Name display field
			fill_rgba32_rect(ov, 150, 188, 340, 44, 16, 20, 32, 255);
			stroke_rgba32_rect(ov, 150, 188, 340, 44, 160, 210, 255, 255);
			draw_encoded_on_rgba32(ov, 170, 202, (const char*)cur_raw, white, black);

			// Buttons
			const SDL_Rect *btns[3] = { &ok_btn, &def_btn, &bs_btn };
			const char *bnames[3] = { "决定 OK", "默认", "删除" };
			for (int i = 0; i < 3; i++) {
				bool hi = (sel_btn == i);
				fill_rgba32_rect(ov, btns[i]->x, btns[i]->y, btns[i]->w, btns[i]->h,
						hi ? 180 : 56, hi ? 95 : 70, hi ? 120 : 96, 240);
				stroke_rgba32_rect(ov, btns[i]->x, btns[i]->y, btns[i]->w, btns[i]->h,
						hi ? 255 : 100, hi ? 220 : 185, hi ? 140 : 240, 255);
				draw_utf8_on_rgba32(ov, btns[i]->x + 18, btns[i]->y + 12,
						bnames[i], hi ? yellow : white, black);
			}

			gfx_overlay_enable(1);
			gfx_screen_dirty();
			gfx_update();
			dirty = false;
		}
		vm_delay(16);
	}

	SDL_StopTextInput();
	gfx_overlay_disable(1);
	if (prev_ov0)
		gfx_overlay_enable(0);
	gfx_screen_dirty();

	// If empty, fall back to default name
	if (raw_len == 0) {
		memcpy(cur_raw, def_raw, 20);
	}
	// Write 20 bytes to memory_raw + 0x1248
	memset(memory_raw + D2008_NAME_OFF, 0, 20);
	memcpy(memory_raw + D2008_NAME_OFF, cur_raw, 19);

	// Persist name into FLAG00 at offset 0x1248
	uint8_t *flag00 = xcalloc(1, cai5_mem16_size());
	d2008_read_flag_file(0, flag00);
	memcpy(flag00 + D2008_NAME_OFF, memory_raw + D2008_NAME_OFF, 20);
	d2008_write_flag_file(0, flag00);
	free(flag00);
}

/* UTIL[10] (Save) & UTIL[11] (Load) modal diary dialog (8 slots for d2008, 24 slots / 3 pages for datsuijan3) */
static uint16_t d2008_saveload_dialog_run(bool is_load)
{
	bool is_d2008 = (!game || game->id == GAME_DOUKYUUSEI_2008);
	bool is_dj3 = (game && game->id == GAME_DATSUIJAN3);
	unsigned total_slots = is_dj3 ? 24u : 8u;
	unsigned nr_pages = (total_slots + 7u) / 8u;

	struct cg *bg_cg = is_d2008 ? asset_cg_load(is_load ? "saveload02_b.mmo" : "saveload01_b.mmo") : NULL;
	struct cg *parts_cg = is_d2008 ? asset_cg_load("saveload_p.mmo") : NULL;

	struct {
		bool exists;
		uint16_t date;
		uint16_t hhmm;
		uint16_t wd;
		uint16_t money;
		char scene[36];
		char mtime_str[24];
	} slots[24];
	memset(slots, 0, sizeof(slots));
	uint32_t msz = cai5_mem16_size();
	uint32_t v4sz = cai5_var4_size();
	uint32_t v16off = cai5_var16_off();
	uint8_t *buf = xcalloc(1, msz);
	for (unsigned i = 0; i < total_slots; i++) {
		char mes[129] = {0};
		if (d2008_read_flag_file(i + 1, buf) &&
		    d2008_save_slot_valid(buf, msz, v4sz, mes)) {
			slots[i].exists = true;
			slots[i].date  = le_get16(buf, v16off + 7 * 2);
			slots[i].hhmm  = le_get16(buf, v16off + 19 * 2);
			slots[i].wd    = le_get16(buf, v16off + 4 * 2);
			slots[i].money = le_get16(buf, v16off + 12 * 2);
			char *dot = strrchr(mes, '.');
			if (dot && !strcasecmp(dot, ".mes"))
				*dot = '\0';
			snprintf(slots[i].scene, sizeof(slots[i].scene), "%.20s", mes);
			time_t mt = d2008_flag_file_mtime(i + 1);
			if (mt > 0) {
				struct tm tmv;
				if (localtime_r(&mt, &tmv) != NULL) {
					snprintf(slots[i].mtime_str, sizeof(slots[i].mtime_str),
							"%02d/%02d %02d:%02d",
							tmv.tm_mon + 1, tmv.tm_mday,
							tmv.tm_hour, tmv.tm_min);
				}
			}
		}
	}
	free(buf);

	bool prev_ov0 = gfx.overlay[0].enabled;
	gfx_overlay_disable(0);
	SDL_Surface *ov = gfx_get_overlay(1);

	int ox = ((int)cai5_view_w() - 640) / 2;
	int oy = ((int)cai5_view_h() - 480) / 2;
	if (ox < 0) ox = 0;
	if (oy < 0) oy = 0;
	SDL_Rect slot_r[8];
	for (int i = 0; i < 8; i++) {
		slot_r[i] = (SDL_Rect){ ox + 92, oy + 22 + i * 52, 456, 48 };
	}
	SDL_Rect prev_r = { ox + 92,  oy + 448, 120, 28 };
	SDL_Rect exit_r = { ox + 264, oy + 448, 112, 28 };
	SDL_Rect next_r = { ox + 428, oy + 448, 120, 28 };

	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);

	unsigned page = 0;
	unsigned prev_page = ~0u;
	int sel = 0; // 0..7 = slot on page, 8 = EXIT, 9 = PREV, 10 = NEXT
	int prev_sel = -1;
	bool needs_redraw = true;
	uint16_t chosen = 0;
	bool prev_up = false, prev_down = false, prev_left = false, prev_right = false;
	bool prev_lmb = false, prev_rmb = false;
	bool kb_active = false;
	unsigned prev_mx = ~0u, prev_my = ~0u;

	while (!vm_restart_requested()) {
		vm_peek();
		unsigned mx = 0, my = 0;
		cursor_get_pos(&mx, &my);
		int ptr_hit = -1;
		for (int i = 0; i < 8; i++) {
			if ((int)mx >= slot_r[i].x && (int)mx < slot_r[i].x + slot_r[i].w
					&& (int)my >= slot_r[i].y && (int)my < slot_r[i].y + slot_r[i].h) {
				ptr_hit = i;
				break;
			}
		}
		if (ptr_hit < 0 && (int)mx >= exit_r.x && (int)mx < exit_r.x + exit_r.w
				&& (int)my >= exit_r.y && (int)my < exit_r.y + exit_r.h) {
			ptr_hit = 8;
		} else if (ptr_hit < 0 && nr_pages > 1 && page > 0 &&
				(int)mx >= prev_r.x && (int)mx < prev_r.x + prev_r.w &&
				(int)my >= prev_r.y && (int)my < prev_r.y + prev_r.h) {
			ptr_hit = 9;
		} else if (ptr_hit < 0 && nr_pages > 1 && page + 1 < nr_pages &&
				(int)mx >= next_r.x && (int)mx < next_r.x + next_r.w &&
				(int)my >= next_r.y && (int)my < next_r.y + next_r.h) {
			ptr_hit = 10;
		}
		if (mx != prev_mx || my != prev_my) {
			kb_active = false;
			if (ptr_hit >= 0)
				sel = ptr_hit;
		}
		prev_mx = mx;
		prev_my = my;

		if (needs_redraw || sel != prev_sel || page != prev_page) {
			if (bg_cg && bg_cg->pixels) {
				SDL_Surface *bgs = SDL_CreateRGBSurfaceWithFormatFrom(bg_cg->pixels,
						bg_cg->metrics.w, bg_cg->metrics.h, 32, bg_cg->metrics.w * 4,
						SDL_PIXELFORMAT_RGBA32);
				if (bgs) {
					SDL_SetSurfaceBlendMode(bgs, SDL_BLENDMODE_NONE);
					SDL_BlitSurface(bgs, NULL, ov, NULL);
					SDL_FreeSurface(bgs);
				}
			} else {
				SDL_FillRect(ov, NULL, SDL_MapRGBA(ov->format, 24, 28, 44, 245));
			}

			SDL_Color white = { 255, 255, 255, 255 };
			SDL_Color yellow = { 255, 240, 120, 255 };
			SDL_Color gray = { 180, 190, 205, 255 };
			SDL_Color black = { 0, 0, 0, 255 };

			if (!is_d2008) {
				char hdr[64];
				if (nr_pages > 1) {
					snprintf(hdr, sizeof(hdr), "%s  (Page %u / %u)",
							is_load ? "LOAD DATA" : "SAVE DATA", page + 1, nr_pages);
				} else {
					snprintf(hdr, sizeof(hdr), "%s", is_load ? "LOAD DATA" : "SAVE DATA");
				}
				draw_utf8_on_rgba32(ov, ox + 92, oy + 2, hdr, yellow, black);
			}

			for (int i = 0; i < 8; i++) {
				unsigned sidx = page * 8u + (unsigned)i;
				bool hi = (sel == i);
				fill_rgba32_rect(ov, slot_r[i].x, slot_r[i].y, slot_r[i].w, slot_r[i].h,
						hi ? 190 : (slots[sidx].exists ? 55 : 42),
						hi ? 110 : (slots[sidx].exists ? 90 : 48),
						hi ? 140 : (slots[sidx].exists ? 135 : 62), 220);
				stroke_rgba32_rect(ov, slot_r[i].x, slot_r[i].y, slot_r[i].w, slot_r[i].h,
						hi ? 255 : 100, hi ? 225 : 185, hi ? 130 : 235, 255);
				char line[128];
				if (slots[sidx].exists) {
					if (is_d2008) {
						int m = slots[sidx].date / 100;
						int d = slots[sidx].date % 100;
						int hh = slots[sidx].hhmm / 100;
						int mm = slots[sidx].hhmm % 100;
						snprintf(line, sizeof(line), "Diary %u :  %d/%02d  %02d:%02d   ¥%u00",
								sidx + 1, m ? m : 8, d, hh, mm, (unsigned)slots[sidx].money);
					} else if (slots[sidx].mtime_str[0]) {
						snprintf(line, sizeof(line), "Save %02u :  %s  %s",
								sidx + 1, slots[sidx].mtime_str, slots[sidx].scene);
					} else {
						snprintf(line, sizeof(line), "Save %02u :  %s",
								sidx + 1, slots[sidx].scene[0] ? slots[sidx].scene : "Saved Data");
					}
					draw_utf8_on_rgba32(ov, slot_r[i].x + 20, slot_r[i].y + 15, line,
							hi ? yellow : white, black);
				} else {
					snprintf(line, sizeof(line), "%s %02u :  ---- Empty ----",
							is_d2008 ? "Diary" : "Save", sidx + 1);
					draw_utf8_on_rgba32(ov, slot_r[i].x + 20, slot_r[i].y + 15, line,
							hi ? yellow : gray, black);
				}
			}

			if (nr_pages > 1 && page > 0) {
				bool hi = (sel == 9);
				fill_rgba32_rect(ov, prev_r.x, prev_r.y, prev_r.w, prev_r.h,
						hi ? 185 : 50, hi ? 110 : 72, hi ? 140 : 108, 240);
				stroke_rgba32_rect(ov, prev_r.x, prev_r.y, prev_r.w, prev_r.h,
						hi ? 255 : 120, hi ? 220 : 190, hi ? 130 : 240, 255);
				draw_utf8_on_rgba32(ov, prev_r.x + 24, prev_r.y + 6, "< PREV",
						hi ? yellow : white, black);
			}
			if (nr_pages > 1 && page + 1 < nr_pages) {
				bool hi = (sel == 10);
				fill_rgba32_rect(ov, next_r.x, next_r.y, next_r.w, next_r.h,
						hi ? 185 : 50, hi ? 110 : 72, hi ? 140 : 108, 240);
				stroke_rgba32_rect(ov, next_r.x, next_r.y, next_r.w, next_r.h,
						hi ? 255 : 120, hi ? 220 : 190, hi ? 130 : 240, 255);
				draw_utf8_on_rgba32(ov, next_r.x + 24, next_r.y + 6, "NEXT >",
						hi ? yellow : white, black);
			}

			// EXIT button
			bool exit_hi = (sel == 8);
			fill_rgba32_rect(ov, exit_r.x, exit_r.y, exit_r.w, exit_r.h,
					exit_hi ? 185 : 50, exit_hi ? 75 : 62, exit_hi ? 95 : 88, 240);
			stroke_rgba32_rect(ov, exit_r.x, exit_r.y, exit_r.w, exit_r.h,
					exit_hi ? 255 : 120, exit_hi ? 220 : 190, exit_hi ? 130 : 240, 255);
			draw_utf8_on_rgba32(ov, exit_r.x + 36, exit_r.y + 6, "EXIT",
					exit_hi ? yellow : white, black);

			gfx_overlay_enable(1);
			gfx_screen_dirty();
			vm_peek();
			prev_sel = sel;
			prev_page = page;
			needs_redraw = false;
		}

		bool up = input_down(INPUT_UP);
		bool down = input_down(INPUT_DOWN);
		bool left = input_down(INPUT_LEFT);
		bool right = input_down(INPUT_RIGHT);
		if (up && !prev_up) {
			kb_active = true;
			sel = (sel > 0 && sel <= 8) ? (sel - 1) : 8;
		} else if (down && !prev_down) {
			kb_active = true;
			sel = (sel < 8) ? (sel + 1) : 0;
		} else if (left && !prev_left && nr_pages > 1 && page > 0) {
			kb_active = true;
			page--;
			sel = 0;
		} else if (right && !prev_right && nr_pages > 1 && page + 1 < nr_pages) {
			kb_active = true;
			page++;
			sel = 0;
		}
		prev_up = up;
		prev_down = down;
		prev_left = left;
		prev_right = right;

		bool lmb = input_down(INPUT_ACTIVATE);
		bool rmb = input_down(INPUT_CANCEL);
		if (lmb && !prev_lmb) {
			_input_wait_until_up(INPUT_ACTIVATE);
			lmb = false;
			if (ptr_hit >= 0)
				sel = ptr_hit;
			int act = (ptr_hit >= 0) ? ptr_hit : (kb_active ? sel : -1);
			if (act == 8) {
				chosen = 0;
				break;
			} else if (act == 9 && page > 0) {
				page--;
				sel = 0;
			} else if (act == 10 && page + 1 < nr_pages) {
				page++;
				sel = 0;
			} else if (act >= 0 && act < 8) {
				unsigned sidx = page * 8u + (unsigned)act;
				if (!is_load || slots[sidx].exists) {
					chosen = (uint16_t)(sidx + 1);
					break;
				}
			}
		} else if (rmb && !prev_rmb) {
			_input_wait_until_up(INPUT_CANCEL);
			chosen = 0;
			break;
		}
		prev_lmb = lmb;
		prev_rmb = rmb;
		vm_delay(16);
	}

	if (bg_cg) cg_free(bg_cg);
	if (parts_cg) cg_free(parts_cg);
	gfx_overlay_disable(1);
	if (prev_ov0)
		gfx_overlay_enable(0);
	gfx_screen_dirty();
	return chosen;
}

static void d2008_saveload_dialog(bool is_load)
{
	uint16_t chosen = d2008_saveload_dialog_run(is_load);
	mem_set_var16(13, chosen);
}

static void d2008_util_save_dialog(struct param_list *params)
{
	(void)params;
	d2008_saveload_dialog(false);
}

static void d2008_util_load_dialog(struct param_list *params)
{
	(void)params;
	d2008_saveload_dialog(true);
}

static void d2008_util_confirm_quit(struct param_list *params)
{
	(void)params;
	if (gfx_confirm_quit())
		sys_exit(0);
}

static void d2008_util_load_name(struct param_list *params)
{
	(void)params;
	uint8_t *buf = xcalloc(1, cai5_mem16_size());
	if (d2008_read_flag_file(0, buf)) {
		if (buf[D2008_NAME_OFF] != 0)
			memcpy(memory_raw + D2008_NAME_OFF, buf + D2008_NAME_OFF, 20);
	}
	free(buf);
}

static void d2008_util_warp_cursor(struct param_list *params)
{
	uint16_t hi = (uint16_t)vm_expr_param(params, 1);
	uint16_t lo = (uint16_t)vm_expr_param(params, 2);
	uint16_t target = (uint16_t)((hi << 8) | (lo & 0xff));
	uint8_t *p = d2008_raw_ptr(mem_get_sysvar32(3), 10);
	if (!p)
		return;
	for (unsigned off = 0; mem_ptr_valid(p + off, 10); off += 10) {
		uint16_t id = le_get16(p, off + 0);
		if (id == 0xffff)
			break;
		if (id == target) {
			uint16_t x1 = le_get16(p, off + 2);
			uint16_t y1 = le_get16(p, off + 4);
			uint16_t x2 = le_get16(p, off + 6);
			uint16_t y2 = le_get16(p, off + 8);
			cursor_set_pos((x1 + x2) / 2, (y1 + y2) / 2);
			return;
		}
	}
}

static void d2008_util_move_cursor(struct param_list *params)
{
	// UTIL(15, table_idx, dir, cur_x, cur_y): jump to nearest A6 hotspot in direction
	int dir = (int)vm_expr_param(params, 2); // 0=up, 1=down, 2=left, 3=right
	int cx  = (int)vm_expr_param(params, 3);
	int cy  = (int)vm_expr_param(params, 4);
	uint8_t *p = d2008_raw_ptr(mem_get_sysvar32(3), 10);
	if (!p)
		return;

	int best_x = -1, best_y = -1;
	int best_dist = 0x7fffffff;
	for (unsigned off = 0; mem_ptr_valid(p + off, 10); off += 10) {
		uint16_t id = le_get16(p, off + 0);
		if (id == 0xffff)
			break;
		int mx = (le_get16(p, off + 2) + le_get16(p, off + 6)) / 2;
		int my = (le_get16(p, off + 4) + le_get16(p, off + 8)) / 2;
		int dx = mx - cx;
		int dy = my - cy;
		bool match = false;
		switch (dir) {
		case 0: match = (dy < -4); break;
		case 1: match = (dy > 4); break;
		case 2: match = (dx < -4); break;
		case 3: match = (dx > 4); break;
		default: break;
		}
		if (!match)
			continue;
		int dist = dx * dx + dy * dy;
		if (dist < best_dist) {
			best_dist = dist;
			best_x = mx;
			best_y = my;
		}
	}
	if (best_x >= 0)
		cursor_set_pos((unsigned)best_x, (unsigned)best_y);
}

static void d2008_util_noop(struct param_list *params)
{
	(void)params;
}

enum {
	RYUUKITAN_MENU_OVERLAY = 2,
	RYUUKITAN_CAPTION_OVERLAY = 3,
	RYUUKITAN_MESSAGE_SURFACE = 9,
	RYUUKITAN_MESSAGE_Y = 368,
	RYUUKITAN_MESSAGE_W = 640,
	RYUUKITAN_MESSAGE_H = 108,
	RYUUKITAN_MENU_X = 224,
	RYUUKITAN_MENU_Y = 272,
	RYUUKITAN_MENU_W = 192,
	RYUUKITAN_MENU_H = 40,
};

static bool ryuukitan_extra_menu;

static unsigned ryuukitan_menu_rows(unsigned rows[5])
{
	unsigned count = 0;
	if (!ryuukitan_extra_menu) {
		rows[count++] = 0;
		if (mem_get_var4(4119) != 1)
			rows[count++] = 1;
		rows[count++] = 2;
		if (mem_get_var4(4120) != 1)
			rows[count++] = 3;
		rows[count++] = 4;
	} else {
		static const unsigned unlock_flags[] = { 5000, 19026, 6069, 3101 };
		for (unsigned i = 0; i < ARRAY_SIZE(unlock_flags); i++) {
			if (mem_get_var4(unlock_flags[i]) == 1)
				rows[count++] = i + 5;
		}
		rows[count++] = 9;
	}
	return count;
}

static void ryuukitan_menu_draw(const unsigned *rows, unsigned count, unsigned selected)
{
	SDL_Surface *surface = gfx_get_overlay(RYUUKITAN_MENU_OVERLAY);
	if (!surface)
		return;
	SDL_FillRect(surface, NULL, 0);
	for (unsigned i = 0; i < count; i++)
		gfx_alpha_blit_to_rgba32(i == selected ? RYUUKITAN_MENU_W : 0,
				rows[i] * RYUUKITAN_MENU_H, RYUUKITAN_MENU_W, RYUUKITAN_MENU_H,
				1, RYUUKITAN_MENU_X, RYUUKITAN_MENU_Y + i * RYUUKITAN_MENU_H,
				surface, true);
	gfx_overlay_enable(RYUUKITAN_MENU_OVERLAY);
}

static void ryuukitan_util_title_menu(struct param_list *params)
{
	unsigned mode = vm_expr_param(params, 1);
	switch (mode) {
	case 0:
		ryuukitan_extra_menu = false;
		break;
	case 1: {
		unsigned rows[5];
		unsigned count = ryuukitan_menu_rows(rows);
		unsigned pointer_x, pointer_y;
		cursor_get_pos(&pointer_x, &pointer_y);
		unsigned selected = d2008_a6_lookup(pointer_x, pointer_y, mem_get_sysvar32(3));
		bool activate = input_down(INPUT_ACTIVATE);
		bool cancel = input_down(INPUT_CANCEL);
		bool up = input_down(INPUT_UP);
		bool down = input_down(INPUT_DOWN);
		uint16_t result = 10;
		cursor_show();
		ryuukitan_menu_draw(rows, count, selected);
		while (!vm_restart_requested()) {
			vm_peek();
			unsigned x, y;
			cursor_get_pos(&x, &y);
			unsigned hit = selected;
			if (x != pointer_x || y != pointer_y) {
				hit = d2008_a6_lookup(x, y, mem_get_sysvar32(3));
				pointer_x = x;
				pointer_y = y;
			}
			bool next_up = input_down(INPUT_UP);
			bool next_down = input_down(INPUT_DOWN);
			if ((next_up && !up) || (next_down && !down)) {
				if (next_up)
					hit = hit >= count ? 0 : (hit + count - 1) % count;
				else
					hit = hit >= count ? 0 : (hit + 1) % count;
				cursor_set_pos(RYUUKITAN_MENU_X + RYUUKITAN_MENU_W / 2,
						RYUUKITAN_MENU_Y + hit * RYUUKITAN_MENU_H + RYUUKITAN_MENU_H / 2);
			}
			up = next_up;
			down = next_down;
			if (hit >= count)
				hit = UINT16_MAX;
			if (hit != selected) {
				selected = hit;
				ryuukitan_menu_draw(rows, count, selected);
			}
			bool pressed = input_down(INPUT_ACTIVATE);
			bool cancelled = input_down(INPUT_CANCEL);
			if (pressed && !activate && selected < count) {
				result = rows[selected] + 1;
				break;
			}
			if (cancelled && !cancel)
				break;
			activate = pressed;
			cancel = cancelled;
			vm_delay(16);
		}
		mem_set_var16(18, result);
		break;
	}
	case 2:
		ryuukitan_extra_menu = vm_expr_param(params, 2) != 0;
		// fall through
	case 3: {
		unsigned rows[5];
		unsigned count = ryuukitan_menu_rows(rows);
		ryuukitan_menu_draw(rows, count, UINT16_MAX);
		break;
	}
	case 4:
		gfx_overlay_disable(RYUUKITAN_MENU_OVERLAY);
		break;
	}
}

static void ryuukitan_util_caption(struct param_list *params)
{
	unsigned mode = vm_expr_param(params, 1);
	if (mode == 1 || mode == 2) {
		SDL_Surface *overlay = gfx_get_overlay(RYUUKITAN_CAPTION_OVERLAY);
		if (overlay)
			SDL_FillRect(overlay, NULL, 0);
		gfx_overlay_disable(RYUUKITAN_CAPTION_OVERLAY);
	} else if (mode == 0 && params->nr_params >= 9) {
		int x = vm_expr_param(params, 2);
		int y = vm_expr_param(params, 3);
		int w = vm_expr_param(params, 4);
		int h = vm_expr_param(params, 5);
		SDL_Surface *overlay = gfx_get_overlay(RYUUKITAN_CAPTION_OVERLAY);
		if (!overlay)
			return;
		gfx_alpha_blit_to_rgba32(x, y, w, h, 2, x, y, overlay, true);
		gfx_overlay_enable(RYUUKITAN_CAPTION_OVERLAY);
	}
}

static void ryuukitan_show_message(void)
{
	SDL_Surface *overlay = gfx_get_overlay(0);
	SDL_Rect rect = { 0, RYUUKITAN_MESSAGE_Y, RYUUKITAN_MESSAGE_W, RYUUKITAN_MESSAGE_H };
	SDL_FillRect(overlay, &rect, 0);
	gfx_alpha_blit_to_rgba32(0, 0, rect.w, rect.h, RYUUKITAN_MESSAGE_SURFACE,
			rect.x, rect.y, overlay, true);
	gfx_overlay_enable(0);
}

static void kakyuusei2_present_message(void)
{
	SDL_Rect r = kakyuusei2_message_rect;
	SDL_Surface *overlay = gfx_get_overlay(0);
	int page_y = mem_get_var4(4104) == 1 ? r.h : 0;
	gfx_alpha_blit_to_rgba32(0, page_y, r.w, r.h, 9, r.x, r.y, overlay, true);
	gfx_overlay_enable(0);
}

/* Custom Cai5* UTIL dispatcher supporting IDs up to 65535 across all 8 Cai5* games */
enum {
	HANATOHEBI_MESSAGE_SURFACE = 9,
	HANATOHEBI_MESSAGE_OVERLAY = 2,
	HANATOHEBI_MESSAGE_WIDTH = 640,
	HANATOHEBI_MESSAGE_HEIGHT = 128,
	HANATOHEBI_MESSAGE_Y = 344,
};

static void hanatohebi_show_message_window(void)
{
	gfx_copy_with_alpha(0, 0, HANATOHEBI_MESSAGE_WIDTH, HANATOHEBI_MESSAGE_HEIGHT,
			HANATOHEBI_MESSAGE_SURFACE, 0, HANATOHEBI_MESSAGE_HEIGHT, HANATOHEBI_MESSAGE_SURFACE);
	gfx_alpha_blit_to_rgba32(0, HANATOHEBI_MESSAGE_HEIGHT,
			HANATOHEBI_MESSAGE_WIDTH, HANATOHEBI_MESSAGE_HEIGHT, HANATOHEBI_MESSAGE_SURFACE,
			0, HANATOHEBI_MESSAGE_Y, gfx_get_overlay(HANATOHEBI_MESSAGE_OVERLAY), true);
	gfx_overlay_enable(HANATOHEBI_MESSAGE_OVERLAY);
}

/*
 * Dragon Knight 4 UTIL[31]: native title menu (AI5WIN.exe 0x42cda0 / 0x4cacd0 / 0x4cb8d0).
 * Buttons are 320x36 cells in TITLE_p.mmo, four states stacked vertically
 * (normal, hover, selected, disabled). Items gated by a var4 clear flag are disabled
 * until it is set. Returns the 1-based item in var16[18]; cancel returns 0 in submenus.
 */
struct dk4_title_item { int16_t sx, sy, flag; };
static const struct { unsigned n; struct dk4_title_item item[5]; } dk4_title_menus[3] = {
	{ 5, { { 0, 928, -1 }, { 320, 928, 2100 }, { 640, 928, 4005 }, { 0, 1072, 1463 }, { 320, 1072, -1 } } },
	{ 5, { { 640, 1072, 1463 }, { 0, 1216, 1100 }, { 320, 1216, 2101 }, { 640, 1216, 1514 }, { 0, 1360, -1 } } },
	{ 4, { { 320, 1360, -1 }, { 640, 1360, -1 }, { 0, 1504, -1 }, { 320, 1504, -1 } } },
};
#define DK4_TITLE_X 240
#define DK4_TITLE_Y 360
#define DK4_TITLE_W 320
#define DK4_TITLE_H 36
#define DK4_TITLE_STEP 44

static bool dk4_title_item_enabled(const struct dk4_title_item *it)
{
	return it->flag < 0 || mem_get_var4(it->flag) == 1;
}

static unsigned dk4_title_menu(unsigned mode)
{
	if (mode >= ARRAY_SIZE(dk4_title_menus))
		return 0;
	unsigned n = dk4_title_menus[mode].n;
	const struct dk4_title_item *items = dk4_title_menus[mode].item;
	struct cg *cg = asset_cg_load("TITLE_p.mmo");
	if (!cg || !cg->pixels || cg->palette) {
		WARNING("dragon_knight4: TITLE_p.mmo unavailable for title menu");
		if (cg)
			cg_free(cg);
		return 1;
	}
	SDL_Surface *parts = SDL_CreateRGBSurfaceWithFormatFrom(cg->pixels, cg->metrics.w,
			cg->metrics.h, 32, cg->metrics.w * 4, SDL_PIXELFORMAT_RGBA32);
	SDL_Surface *dst = gfx_get_surface(0);
	SDL_Rect area = { DK4_TITLE_X, DK4_TITLE_Y, DK4_TITLE_W,
		(int)(n - 1) * DK4_TITLE_STEP + DK4_TITLE_H };
	SDL_Surface *bg = SDL_CreateRGBSurfaceWithFormat(0, area.w, area.h, 32,
			dst->format->format);
	SDL_SetSurfaceBlendMode(dst, SDL_BLENDMODE_NONE);
	SDL_BlitSurface(dst, &area, bg, NULL);
	SDL_SetSurfaceBlendMode(bg, SDL_BLENDMODE_NONE);
	SDL_SetSurfaceBlendMode(parts, SDL_BLENDMODE_BLEND);

	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);

	int sel = -1, drawn = -2;
	unsigned prev_mx = ~0u, prev_my = ~0u;
	bool prev_up = false, prev_down = false, key_nav = false;
	unsigned result = 0;
	while (!vm_restart_requested()) {
		vm_peek();
		unsigned mx, my;
		cursor_get_pos(&mx, &my);
		int hit = -1;
		if ((int)mx >= area.x && (int)mx < area.x + area.w && (int)my >= area.y) {
			unsigned i = ((int)my - area.y) / DK4_TITLE_STEP;
			if (i < n && ((int)my - area.y) % DK4_TITLE_STEP < DK4_TITLE_H
					&& dk4_title_item_enabled(&items[i]))
				hit = i;
		}
		if (mx != prev_mx || my != prev_my) {
			if (hit >= 0)
				sel = hit;
			prev_mx = mx;
			prev_my = my;
			key_nav = false;
		}
		bool up = input_down(INPUT_UP), down = input_down(INPUT_DOWN);
		if ((up && !prev_up) || (down && !prev_down)) {
			int step = up ? -1 : 1;
			int i = sel < 0 ? (up ? (int)n : -1) : sel;
			for (unsigned k = 0; k < n; k++) {
				i = (i + step + (int)n) % (int)n;
				if (dk4_title_item_enabled(&items[i]))
					break;
			}
			sel = i;
			key_nav = true;
		}
		prev_up = up;
		prev_down = down;

		if (sel != drawn) {
			SDL_BlitSurface(bg, NULL, dst, &area);
			for (unsigned i = 0; i < n; i++) {
				unsigned state = !dk4_title_item_enabled(&items[i]) ? 3 : ((int)i == sel ? 2 : 0);
				SDL_Rect src = { items[i].sx, items[i].sy + state * DK4_TITLE_H,
					DK4_TITLE_W, DK4_TITLE_H };
				SDL_Rect d = { area.x, area.y + i * DK4_TITLE_STEP, DK4_TITLE_W, DK4_TITLE_H };
				SDL_BlitSurface(parts, &src, dst, &d);
			}
			gfx_dirty(0, area.x, area.y, area.w, area.h);
			drawn = sel;
		}

		if (input_down(INPUT_ACTIVATE)) {
			int pick = key_nav ? sel : hit;
			_input_wait_until_up(INPUT_ACTIVATE);
			if (pick >= 0 && dk4_title_item_enabled(&items[pick])) {
				result = pick + 1;
				break;
			}
		}
		if (input_down(INPUT_CANCEL)) {
			_input_wait_until_up(INPUT_CANCEL);
			if (mode != 0)
				break;
		}
	}
	SDL_BlitSurface(bg, NULL, dst, &area);
	gfx_dirty(0, area.x, area.y, area.w, area.h);
	SDL_FreeSurface(bg);
	SDL_FreeSurface(parts);
	cg_free(cg);
	return result;
}

static void dk4_draw_message(SDL_Surface *overlay, const uint8_t *text, size_t size)
{
	const SDL_Rect body = {56, 360, 700, 144};
	const SDL_Rect name = {0, 218, 295, 123};
	struct cg *cg = asset_cg_load("mes_p01.mmo");
	if (!cg)
		return;
	SDL_Surface *art = cg->palette ? NULL : SDL_CreateRGBSurfaceWithFormatFrom(
			cg->pixels, cg->metrics.w, cg->metrics.h, 32, cg->metrics.w * 4,
			SDL_PIXELFORMAT_RGBA32);
	if (!art) {
		cg_free(cg);
		return;
	}
	SDL_SetSurfaceBlendMode(art, SDL_BLENDMODE_NONE);
	SDL_FillRect(overlay, NULL, 0);
	SDL_Rect box = {50, 436, body.w, body.h};
	SDL_BlitSurface(art, &body, overlay, &box);
	if (dk4_speaker[0]) {
		SDL_Rect plate = {45, 345, name.w, name.h};
		SDL_BlitSurface(art, &name, overlay, &plate);
	}
	SDL_FreeSurface(art);
	cg_free(cg);

	uint32_t bg, fg;
	gfx_text_get_colors(&bg, &fg);
	unsigned font_size = gfx.text.size;
	unsigned weight = mem_get_sysvar16(mes_sysvar16_font_weight);
	gfx_text_set_size(20, weight);
	gfx_text_set_colors(0, 0xffffff);
	int x = 76, y = 457;
	for (size_t i = 0; i < size;) {
		switch (text[i++]) {
		case 0x01:
		case 0x02: {
			const uint8_t *end = memchr(text + i, 0, size - i);
			if (!end)
				goto done;
			while (text + i < end) {
				const char *p = (const char *)text + i;
				int ch = 0;
				int step = SJIS_2BYTE(*p) ? 20 : 10;
				if (step == 20 && end - (text + i) < 2)
					break;
				if (x + step > 724) {
					x = 76;
					y += 25;
				}
				i = sjis_char2unicode(p, &ch) - (const char *)text;
				if (ch > 0 && ch != ' ' && ch != 0x3000)
					_gfx_text_draw_glyph(overlay, x, y, ch);
				x += step;
			}
			i = end - text + 1;
			break;
		}
		case 0x13:
			if (i >= size)
				goto done;
			i++;
			x = 76;
			y += 25;
			break;
		default:
			goto done;
		}
	}
done:
	gfx_text_set_size(16, weight);
	SDL_Color white = {255, 255, 255, 255}, black = {0, 0, 0, 255};
	draw_encoded_on_rgba32(overlay, 105, 415, dk4_speaker, white, black);
	gfx_text_set_size(font_size, weight);
	gfx_text_set_colors(bg, fg);
	gfx_overlay_enable(DK4_MESSAGE_OVERLAY);
}

static void dk4_util_message(struct param_list *params)
{
	unsigned op = vm_expr_param(params, 1);
	switch (op) {
	case 0:
		dk4_close_message();
		break;
	case 2:
		gfx_overlay_disable(DK4_MESSAGE_OVERLAY);
		break;
	case 3: {
		if (params->nr_params < 5 || !dk4_scene_visible)
			return;
		size_t size;
		const uint8_t *message = vm_mes_read_absolute(vm_expr_param(params, 4), &size);
		if (!message || size < 5)
			return;
		uint32_t length = le_get32(message, 0);
		if (length < 5 || length >= size || (message[4] != 1 && message[4] != 2))
			return;
		dk4_draw_message(gfx_get_overlay(DK4_MESSAGE_OVERLAY), message + 4, length - 4);
		gfx_update();
		while (input_down(INPUT_ACTIVATE) && !vm_restart_requested()) {
			vm_peek();
			vm_delay(16);
		}
		while (!input_down(INPUT_ACTIVATE) && !input_down(INPUT_CTRL)
				&& !vm_restart_requested()) {
			vm_peek();
			vm_delay(16);
		}
		break;
	}
	}
}

static void dk4_util_loading(struct param_list *params)
{
	switch (vm_expr_param(params, 1)) {
	case 0: {
		struct cg *cg = asset_cg_load("nowloading02.mmo");
		if (!cg)
			return;
		SDL_Surface *art = cg->palette ? NULL : SDL_CreateRGBSurfaceWithFormatFrom(
				cg->pixels, cg->metrics.w, cg->metrics.h, 32, cg->metrics.w * 4,
				SDL_PIXELFORMAT_RGBA32);
		if (art) {
			SDL_Surface *overlay = gfx_get_overlay(DK4_LOADING_OVERLAY);
			SDL_FillRect(overlay, NULL, 0);
			SDL_Rect dst = {cg->metrics.x, cg->metrics.y, 0, 0};
			SDL_SetSurfaceBlendMode(art, SDL_BLENDMODE_NONE);
			SDL_BlitSurface(art, NULL, overlay, &dst);
			SDL_FreeSurface(art);
			gfx_overlay_enable(DK4_LOADING_OVERLAY);
		}
		cg_free(cg);
		break;
	}
	case 1:
		gfx_overlay_disable(DK4_LOADING_OVERLAY);
		break;
	default:
		return;
	}
	gfx_update();
}

static bool dk4_render_scene(float *depth, uint16_t *selection)
{
	if (!dk4_scene_visible || !dk4_scene.mesh_count ||
			dk4_viewport.w <= 0 || dk4_viewport.h <= 0)
		return false;
	SDL_Surface *overlay = gfx_get_overlay(DK4_SCENE_OVERLAY);
	SDL_Surface *frame = SDL_CreateRGBSurfaceWithFormat(0, dk4_viewport.w,
			dk4_viewport.h, 32, SDL_PIXELFORMAT_RGBA32);
	if (!frame)
		return false;
	size_t count = (size_t)frame->w * frame->h;
	float *scratch = depth ? NULL : xmalloc(count * sizeof(*scratch));
	struct cg target = {.metrics = {.w = frame->w, .h = frame->h}, .pixels = frame->pixels};
	dk4_scene_alpha_cut = fmaxf(0.0f, dk4_scene_alpha_cut - 0.04f);
	unsigned alpha_cut = (unsigned)(dk4_scene_alpha_cut * 255.0f);
	dk4_scene_render(&dk4_scene, &target, depth ? depth : scratch, selection, alpha_cut);
	free(scratch);
	SDL_SetSurfaceBlendMode(frame, SDL_BLENDMODE_NONE);
	SDL_FillRect(overlay, NULL, 0);
	SDL_Rect dst = dk4_viewport;
	SDL_BlitSurface(frame, NULL, overlay, &dst);
	SDL_FreeSurface(frame);
	gfx_overlay_enable(DK4_SCENE_OVERLAY);
	gfx_update();
	return true;
}

static void dk4_present_scene(void)
{
	dk4_render_scene(NULL, NULL);
}

static uint16_t dk4_scene_selection(const float *depth, const uint16_t *selection)
{
	unsigned sx, sy;
	cursor_get_pos(&sx, &sy);
	int px = (int)sx - dk4_viewport.x, py = (int)sy - dk4_viewport.y;
	if (px < 0 || py < 0 || px >= dk4_viewport.w || py >= dk4_viewport.h)
		return UINT16_MAX;
	size_t i = (size_t)py * dk4_viewport.w + px;
	if (selection[i] != UINT16_MAX)
		return selection[i];

	float x, z;
	if (!dk4_scene_unproject(&dk4_scene, dk4_viewport.w, dk4_viewport.h, px, py, depth[i], &x, &z))
		return UINT16_MAX;
	return dk4_map_pick(&dk4_scene.map, x, z);
}

static uint16_t dk4_run_scene(void)
{
	if (!dk4_scene.mesh_count || dk4_viewport.w <= 0 || dk4_viewport.h <= 0)
		return UINT16_MAX;

	dk4_scene_visible = true;
	size_t count = (size_t)dk4_viewport.w * dk4_viewport.h;
	float *depth = xmalloc(count * sizeof(*depth));
	uint16_t *selection = xmalloc(count * sizeof(*selection));
	bool redraw = true, activate_was_down = true;
	uint16_t result = UINT16_MAX;
	while (!vm_restart_requested()) {
		if (redraw || dk4_scene_alpha_cut > 0.0f) {
			if (!dk4_render_scene(depth, selection))
				break;
			redraw = false;
		}
		vm_peek();
		if (vm_restart_requested())
			break;
		bool activate = input_down(INPUT_ACTIVATE);
		if (activate && !activate_was_down) {
			result = dk4_scene_selection(depth, selection);
			if (result != UINT16_MAX)
				break;
		}
		activate_was_down = activate;

		int turn = (int)input_down(INPUT_RIGHT) - (int)input_down(INPUT_LEFT);
		int move = (int)input_down(INPUT_UP) - (int)input_down(INPUT_DOWN);
		if (turn) {
			dk4_scene.yaw = fmodf(dk4_scene.yaw + 2.0f * turn, 360.0f);
			redraw = true;
		}
		if (move) {
			float yaw = dk4_scene.yaw * (float)(M_PI / 180.0);
			float x = dk4_scene.x + sinf(yaw) * (0.12f * move);
			float z = dk4_scene.z + cosf(yaw) * (0.12f * move);
			if (dk4_map_can_walk(&dk4_scene.map, dk4_scene.x, dk4_scene.z, x, z)) {
				dk4_scene.x = x;
				dk4_scene.z = z;
				redraw = true;
			}
		}
		vm_delay(16);
	}
	free(selection);
	free(depth);
	return result;
}

static float dk4_world_coord(struct param_list *params, unsigned index)
{
	return (int32_t)vm_expr_param(params, index) * 0.1f + 0.05f;
}

static void dk4_util_scene(struct param_list *params)
{
	unsigned op = vm_expr_param(params, 1);
	if (op == 0) {
		/* The original scene loader's return value is not a VM result. */
		const char *map = vm_string_param(params, 2);
		const char *model = vm_string_param(params, 3);
		if (!dk4_scene_load(&dk4_scene, map, model))
			WARNING("DK4: could not load scene \"%s\" with model \"%s\"", map, model);
		else {
			dk4_hide_scene();
			dk4_scene_visible = true;
		}
		return;
	}
	if (op == 1) {
		uint16_t result = dk4_run_scene();
		if (!vm_restart_requested())
			mem_set_var16(21, result);
		return;
	}
	if (op == 2) {
		dk4_unload_scene();
		return;
	}
	if (!dk4_scene.mesh_count)
		return;
	switch (op) {
	case 3:
		dk4_scene.x = dk4_world_coord(params, 2);
		dk4_scene.z = dk4_world_coord(params, 3);
		dk4_present_scene();
		break;
	case 5: {
		struct dk4_map_object *actor = dk4_scene_actor(&dk4_scene, vm_expr_param(params, 2));
		if (actor) {
			actor->hidden = vm_expr_param(params, 3) != 1;
			dk4_present_scene();
		}
		break;
	}
	case 7: {
		struct dk4_map_object *actor = dk4_scene_actor(&dk4_scene, vm_expr_param(params, 2));
		if (actor) {
			actor->x = dk4_world_coord(params, 3);
			actor->y = (int32_t)vm_expr_param(params, 4) * 0.1f;
			actor->z = dk4_world_coord(params, 5);
			dk4_present_scene();
		}
		break;
	}
	case 18:
		switch (vm_expr_param(params, 2)) {
		case 0:
			dk4_scene_visible = false;
			dk4_scene_alpha_cut = 0.0f;
			gfx_overlay_disable(DK4_SCENE_OVERLAY);
			break;
		case 1:
			dk4_scene_visible = true;
			dk4_scene_alpha_cut = 0.0f;
			dk4_present_scene();
			break;
		}
		break;
	case 23:
		dk4_scene_visible = true;
		dk4_scene_alpha_cut = 1.0f;
		dk4_present_scene();
		break;
	case 34: {
		const char *model = vm_string_param(params, 2);
		if (!dk4_scene_register_object_model(&dk4_scene, model))
			WARNING("DK4: could not register object model \"%s\"", model);
		break;
	}
	case 100:
	case 104:
		dk4_scene.x = dk4_world_coord(params, 2);
		dk4_scene.z = dk4_world_coord(params, 3);
		if (op != 100) {
			dk4_scene.pitch = (int32_t)vm_expr_param(params, 4);
			dk4_scene.yaw = -(float)(int32_t)vm_expr_param(params, 5);
		}
		dk4_present_scene();
		break;
	case 105:
		dk4_scene.x = dk4_world_coord(params, 2);
		dk4_scene.z = dk4_world_coord(params, 3);
		dk4_scene.pitch = (int32_t)vm_expr_param(params, 4);
		dk4_scene.yaw = -(float)(int32_t)vm_expr_param(params, 6);
		dk4_present_scene();
		break;
	case 102:
		dk4_scene.pitch = (float)(int32_t)vm_expr_param(params, 2)
				* (vm_expr_param(params, 3) == 1 ? 1.0f : -1.0f);
		dk4_scene.yaw = (float)(int32_t)vm_expr_param(params, 4)
				* (vm_expr_param(params, 5) == 1 ? -1.0f : 1.0f);
		dk4_present_scene();
		break;
	case 109: {
		SDL_Rect rect = { (int)vm_expr_param(params, 2), (int)vm_expr_param(params, 3),
			(int)vm_expr_param(params, 4), (int)vm_expr_param(params, 5) };
		if (rect.x >= 0 && rect.y >= 0 && rect.w > 0 && rect.h > 0
				&& rect.x <= gfx_view.w && rect.y <= gfx_view.h
				&& rect.w <= gfx_view.w - rect.x && rect.h <= gfx_view.h - rect.y) {
			dk4_viewport = rect;
			dk4_present_scene();
		}
		break;
	}
	case 115:
		dk4_present_scene();
		break;
	default:
		break;
	}
}

static void cai5_stmt_util(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	if (params.nr_params == 0)
		return;
	uint32_t no = vm_expr_param(&params, 0);
	if (game->id == GAME_RAIMUIRO_SENKITAN && no == 14 && params.nr_params >= 2) {
		if (vm_expr_param(&params, 1) == 0) {
			senkitan_refresh_choice(senkitan_choice_rect);
			gfx_overlay_enable(SENKITAN_CHOICE_OVERLAY);
		} else {
			gfx_overlay_disable(SENKITAN_CHOICE_OVERLAY);
		}
		return;
	}
	if (game->id == GAME_KAKYUUSEI2) {
		switch (no) {
		case 502:
			kakyuusei2_present_message();
			return;
		case 503:
			gfx_overlay_disable(0);
			return;
		}
	}
	if (game->id == GAME_RAIMUIRO_RYUUKITAN_X && no == 502) {
		ryuukitan_show_message();
		return;
	}
	if (game->id == GAME_RAIMUIRO_RYUUKITAN_X && no == 503) {
		gfx_overlay_disable(0);
		return;
	}
	if (game->id == GAME_RAIMUIRO_RYUUKITAN_X) {
		switch (no) {
		case 506:
			gfx_overlay_disable(0);
			return;
		case 504:
		case 505:
		case 507:
		case 508:
		case 509:
		case 510:
			return;
		}
	}
	if (game->id == GAME_RAIMUIRO_RYUUKITAN_X && no == 1102) {
		ryuukitan_util_caption(&params);
		return;
	}
	if (game->id == GAME_RAIMUIRO_RYUUKITAN_X && no == 1108) {
		ryuukitan_util_title_menu(&params);
		return;
	}

	/* Doukyuusei 2008 uses its exact game->util[] table */
	if (game->id == GAME_DOUKYUUSEI_2008) {
		if (no < GAME_MAX_UTIL && game->util[no]) {
			game->util[no](&params);
		} else {
			WARNING("d2008 UTIL[%u] not implemented", no);
		}
		return;
	}

	/* Nonomura 2008: UTIL[0..10] */
	if (game->id == GAME_NONOMURA) {
		switch (no) {
		case 0:
			d2008_util_shake(&params);
			return;
		case 1: {
			if (params.nr_params >= 6) {
				unsigned src = vm_expr_param(&params, 1);
				int x1 = (int)vm_expr_param(&params, 2);
				int y1 = (int)vm_expr_param(&params, 3);
				int x2 = (int)vm_expr_param(&params, 4);
				int y2 = (int)vm_expr_param(&params, 5);
				if (src < GFX_NR_SURFACES)
					gfx_copy(x1, y1, x2 - x1 + 1, y2 - y1 + 1, src, x1, y1, 0);
				gfx_update();
			} else {
				d2008_run_crossfade(32);
			}
			return;
		}
		case 2:
			d2008_util_crossfade(&params);
			return;
		case 3:
		case 4:
		case 6:
		case 7:
		case 8:
			d2008_util_pattern_wipe(&params);
			return;
		case 5:
		case 9:
		case 10:
			return;
		default:
			WARNING("nonomura UTIL[%u] not implemented", no);
			mem_set_var16(18, 0);
			mem_set_var32(18, 0);
			return;
		}
	}

	/* Dragon Knight 4 (2008): ADV/Title UTILs + graceful SRPG battle stubs */
	if (game->id == GAME_DRAGON_KNIGHT4) {
		switch (no) {
		case 0:
			d2008_util_shake(&params);
			return;
		case 2: {
			if (params.nr_params >= 4) {
				unsigned start = vm_expr_param(&params, 1);
				unsigned end = vm_expr_param(&params, 2);
				uint8_t val = (uint8_t)vm_expr_param(&params, 3);
				uint32_t v4sz = cai5_var4_size();
				for (unsigned i = start; i <= end && i < v4sz; i++)
					mem_set_var4(i, val);
			}
			return;
		}
		case 20: {
			/* Load sprite .mmo if string arg present */
			if (params.nr_params >= 3 && params.params[2].type == MES_PARAM_STRING) {
				const char *nm = vm_string_param(&params, 2);
				if (nm && nm[0]) {
					struct cg *cg = asset_cg_load(nm);
					if (cg) {
						gfx_draw_cg_at(mem_get_sysvar16(mes_sysvar16_dst_surface), cg,
								(int)cg->metrics.x, (int)cg->metrics.y);
						cg_free(cg);
					}
				}
			}
			return;
		}
		case 26:
			dk4_util_loading(&params);
			return;
		case 200:
		case 201:
		case 202:
		case 203:
		case 204:
		case 205:
			if (dk4_background_surface != 0)
				d2008_crossfade_from(dk4_background_surface, 32);
			return;
		case 31:
			if (params.nr_params >= 3 && vm_expr_param(&params, 1) == 1) {
				unsigned r = dk4_title_menu(vm_expr_param(&params, 2));
				mem_set_var16(18, r);
				mem_set_var32(18, r);
			}
			return;
		case 400:
			return;
		case 11000:
			dk4_util_scene(&params);
			return;
		case 10:
			dk4_util_message(&params);
			return;
		case 11:
			if (params.nr_params > 1 && params.params[1].type == MES_PARAM_STRING
					&& !strcmp(vm_string_param(&params, 1), "$ff"))
				dk4_close_message();
			return;
		case 13:
		case 32:
		case 41:
		case 10000:
			mem_set_var16(18, 0);
			mem_set_var32(18, 0);
			return;
		default:
			WARNING("dragon_knight4 UTIL[%u] not implemented", no);
			mem_set_var16(18, 0);
			mem_set_var32(18, 0);
			return;
		}
	}

	/* Dedicated datsuijan3 UTIL dispatcher */
	if (game && game->id == GAME_DATSUIJAN3 && dj3_handle_util(no, &params))
		return;

	if (game->id == GAME_HANATOHEBI) {
		switch (no) {
		case 502:
			hanatohebi_show_message_window();
			return;
		case 503:
			gfx_overlay_disable(HANATOHEBI_MESSAGE_OVERLAY);
			return;
		}
	}
	/* Shared Cai5* (kakyuusei2, hanatohebi, datsuijan3, raimuiro_senkitan, raimuiro_ryuukitan_x) */
	switch (no) {
	case 0:
		d2008_util_shake(&params);
		break;
	case 2:
		if (params.nr_params > 1 && params.params[1].type == MES_PARAM_EXPRESSION) {
			d2008_util_crossfade(&params);
		} else {
			/* raimuiro_senkitan passes a string parameter to UTIL[2] */
			d2008_run_crossfade(32);
		}
		break;
	case 3:
		if (game->id == GAME_KAKYUUSEI2 || game->id == GAME_RAIMUIRO_RYUUKITAN_X)
			mem_set_var32(25, SDL_GetTicks());
		else
			d2008_util_pattern_wipe(&params);
		break;
	case 23:
		/* kakyuusei2 & raimuiro_ryuukitan_x crossfade step init (var16[5]) */
		if (mem_get_var16(5) == 0)
			mem_set_var16(5, 16);
		break;
	case 50:
		/* kakyuusei2 & raimuiro_ryuukitan_x transition prep (actual fade runs via 13-param SYS[11](6)) */
		break;
	case 501:
		/* kakyuusei2 UTIL[501](x, y, w, h, surf, alpha): message window composite onto screen */
		if (params.nr_params >= 6) {
			int x = (int)vm_expr_param(&params, 1);
			int y = (int)vm_expr_param(&params, 2);
			int w = (int)vm_expr_param(&params, 3);
			int h = (int)vm_expr_param(&params, 4);
			unsigned src = vm_expr_param(&params, 5);
			if (w > 0 && h > 0 && src > 0 && src < GFX_NR_SURFACES) {
				gfx_copy_alpha(0, 0, w, h, src, x, y, 0);
				gfx_update();
			}
		}
		break;
	case 1000:
	case 1500:
		if (game && game->id == GAME_DATSUIJAN3) {
			/* datsuijan3 CMahjonggCore / network / stats hooks */
			mem_set_var16(18, 0);
			mem_set_var32(18, 0);
			break;
		}
		WARNING("Cai5(%d) UTIL[%u] not implemented (nr_params=%u)",
				game->id, no, params.nr_params);
		mem_set_var16(18, 0);
		mem_set_var32(18, 0);
		break;
	case 1100: {
		/* kakyuusei2 & datsuijan3 UTIL[1100]: protagonist name input (0=init, 1=modal wait, 2=close, 3=copy out) */
		uint32_t sub = params.nr_params > 1 ? vm_expr_param(&params, 1) : 0;
		if (sub == 0) {
			unsigned src = params.nr_params > 2 ? vm_expr_param(&params, 2) : cai5_staging_surf();
			if (params.nr_params > 3)
				cai5_name_buf_off = vm_expr_param(&params, 3);
			if (src > 0 && src < GFX_NR_SURFACES) {
				gfx_copy(0, 0, (int)cai5_view_w(), (int)cai5_view_h(), src, 0, 0, 0);
				gfx_update();
			}
		} else if (sub == 1) {
			/* Wait for confirm (INPUT_ACTIVATE -> v32[18]=1) or cancel (INPUT_CANCEL -> v32[18]=0).
			 * Confirmed in datsuijan3 AI5WIN.exe 0x40beaa: DoModal() return value -> var32[18]. */
			bool confirmed = true;
			gfx_update();
			_input_wait_until_up(INPUT_ACTIVATE);
			_input_wait_until_up(INPUT_CANCEL);
			while (!vm_restart_requested()) {
				vm_peek();
				if (input_down(INPUT_ACTIVATE) || input_down(INPUT_CTRL)) {
					_input_wait_until_up(INPUT_ACTIVATE);
					confirmed = true;
					break;
				}
				if (input_down(INPUT_CANCEL)) {
					_input_wait_until_up(INPUT_CANCEL);
					confirmed = false;
					break;
				}
				vm_delay(16);
			}
			mem_set_var32(18, confirmed ? 1u : 0u);
		} else if (sub == 3) {
			if (game && game->id == GAME_DATSUIJAN3) {
				/* Shift-JIS default "主人公" if caller didn't pre-fill */
				static const uint8_t def_dj3[] = { 0x8e, 0xe5, 0x90, 0x6c, 0x8c, 0xf6, 0x00 };
				if (params.nr_params >= 3) {
					uint32_t off1 = vm_expr_param(&params, 2);
					uint8_t *p1 = d2008_raw_ptr(off1, 20);
					if (p1 && p1[0] == 0)
						memcpy(p1, def_dj3, sizeof(def_dj3));
				}
			} else {
				/* Write default protagonist surname & given name (GBK: 织屋 / 隆行) into heap targets */
				static const uint8_t def_sei[] = { 0xd6, 0xaf, 0xce, 0xdd, 0x00 }; /* 织屋 */
				static const uint8_t def_mei[] = { 0xc2, 0xa1, 0xd0, 0xd0, 0x00 }; /* 隆行 */
				if (params.nr_params >= 3) {
					uint32_t off1 = vm_expr_param(&params, 2);
					uint8_t *p1 = d2008_raw_ptr(off1, 14);
					if (p1 && p1[0] == 0)
						memcpy(p1, def_sei, sizeof(def_sei));
				}
				if (params.nr_params >= 4) {
					uint32_t off2 = vm_expr_param(&params, 3);
					uint8_t *p2 = d2008_raw_ptr(off2, 14);
					if (p2 && p2[0] == 0)
						memcpy(p2, def_mei, sizeof(def_mei));
				}
			}
		}
		break;
	}
	case 65535:
		break;
	default:
		WARNING("Cai5(%d) UTIL[%u] not implemented (nr_params=%u)",
				game->id, no, params.nr_params);
		mem_set_var16(18, 0);
		mem_set_var32(18, 0);
		break;
	}
}

/* ======================== Game Descriptors ======================== */

struct game game_doukyuusei_2008 = {
	.id = GAME_DOUKYUUSEI_2008,
	.view = { 640, 480 },
	.surface_sizes = {
		{  640,  480 }, // 0: main display
		{  640,  480 }, // 1: message text (with alpha)
		{  800,  600 }, // 2: scene staging
		{  640,  480 }, // 3: sprite/overlay staging
		{  992,  816 }, // 4: MESFRAME.MMO UI atlas (with alpha)
		{  640,  480 }, // 5: choice box staging
		{  640,  480 }, // 6: aux
		{ 1280, 1280 }, // 7: animation sprites / scroll panorama
		{   72,   74 }, // 8: dialogue portrait
		{  800,  600 }, // 9: aux
		{  640,  480 }, // 10: display staging (sv16[23])
		{  640,  480 }, // 11: crossfade backup
	},
	.bpp = 24,
	.var4_size = D2008_VAR4_SIZE,
	.mem16_size = D2008_MEM16_SIZE,
	.mem_init = d2008_mem_init,
	.mem_restore = d2008_mem_restore,
	.init = d2008_init,
	.fini = d2008_fini,
	.update = d2008_update,
	.unprefixed_zen = d2008_unprefixed_text,
	.unprefixed_han = d2008_unprefixed_text,
	.draw_text_zen = d2008_draw_text_common,
	.draw_text_han = d2008_draw_text_common,
	.vm = VM_AI5,
	.expr_op = {
		[0x80] = vm_expr_var16,
		[0xa0] = vm_expr_ptr16_get16,
		[0xc0] = vm_expr_ptr16_get8,
		[0xe0] = vm_expr_plus,
		[0xe1] = vm_expr_minus,
		[0xe2] = vm_expr_mul,
		[0xe3] = vm_expr_div,
		[0xe4] = vm_expr_mod,
		[0xe5] = vm_expr_rand,
		[0xe6] = vm_expr_and,
		[0xe7] = vm_expr_or,
		[0xe8] = vm_expr_bitand,
		[0xe9] = vm_expr_bitior,
		[0xea] = vm_expr_bitxor,
		[0xeb] = vm_expr_lt,
		[0xec] = vm_expr_gt,
		[0xed] = vm_expr_lte,
		[0xee] = vm_expr_gte,
		[0xef] = vm_expr_eq,
		[0xf0] = vm_expr_neq,
		[0xf1] = vm_expr_imm16,
		[0xf2] = vm_expr_imm32,
		[0xf3] = vm_expr_cflag,
		[0xf5] = vm_expr_eflag,
		[0xf6] = d2008_expr_get_arg_const,
		[0xf7] = d2008_expr_get_arg_expr,
		[0xf8] = vm_expr_var32,
		[0xf9] = vm_expr_ptr32_get32,
	},
	.stmt_op = {
		[0x01] = d2008_stmt_txt,
		[0x02] = d2008_stmt_txt,
		[0x03] = vm_stmt_set_flag_const16_4bit_saturate,
		[0x04] = vm_stmt_set_var16_const8,
		[0x05] = vm_stmt_set_flag_expr,
		[0x06] = vm_stmt_ptr16_set8,
		[0x07] = vm_stmt_ptr16_set16,
		[0x08] = vm_stmt_ptr32_set32,
		[0x09] = d2008_stmt_set_arg_const,
		[0x0a] = d2008_stmt_set_arg_expr,
		[0x0b] = vm_stmt_jz,
		[0x0c] = vm_stmt_jmp,
		[0x0d] = vm_stmt_sys,
		[0x0e] = vm_stmt_mesjmp,
		[0x0f] = vm_stmt_mescall,
		[0x10] = d2008_stmt_defmenu,
		[0x11] = vm_stmt_call,
		[0x12] = cai5_stmt_util,
		[0x13] = vm_stmt_line,
		[0x14] = vm_stmt_defproc,
		[0x15] = d2008_stmt_menuexec,
		[0x16] = vm_stmt_set_var32_const8,
		[0x17] = d2008_stmt_messkip,
		[0x18] = d2008_stmt_skip_expr,
		[0x19] = d2008_stmt_push_procs,
		[0x1a] = d2008_stmt_pop_procs,
		[0x1b] = d2008_stmt_set_menugroup,
		[0x1c] = d2008_stmt_defsub,
		[0x1d] = d2008_stmt_callsub,
		[0x1e] = d2008_stmt_line_u32,
		[0x1f] = d2008_stmt_line_u32,
	},
	.sys = {
		[0]  = d2008_sys_set_font_size,
		[1]  = cai5_sys_display_number,
		[2]  = d2008_sys_cursor,
		[3]  = d2008_sys_anim,
		[4]  = d2008_sys_savedata,
		[5]  = d2008_sys_bgm,
		[6]  = d2008_sys_se,
		[7]  = d2008_sys_voice,
		[8]  = d2008_sys_file,
		[9]  = d2008_sys_load_image,
		[10] = d2008_sys_display,
		[11] = d2008_sys_graphics,
		[12] = d2008_sys_wait,
		[13] = d2008_sys_set_text_colors,
		[14] = d2008_sys_farcall,
		[15] = d2008_sys_get_cursor_seg,
		[16] = d2008_sys_menu_get_no,
		[18] = d2008_sys_check_input,
		[19] = d2008_sys_backlog,
		[20] = d2008_sys_strlen,
		[21] = cai5_sys_msgbox,
		[22] = cai5_sys_ime_cursor,
		[23] = cai5_sys_noop,
		[24] = cai5_sys_noop,
		[25] = cai5_sys_load_cg_ext,
		[26] = d2008_sys_messkip,
		[27] = d2008_sys_ini,
		[28] = cai5_sys_28,
		[29] = d2008_sys_time,
		[30] = cai5_sys_map,
		[31] = cai5_sys_noop,
		[32] = cai5_sys_noop,
		[33] = cai5_sys_speaker,
		[40] = cai5_sys_40,
		[41] = cai5_sys_41,
		[42] = cai5_sys_42,
	},
	.util = {
		[0]   = d2008_util_shake,
		[1]   = d2008_util_meswnd,
		[2]   = d2008_util_crossfade,
		[3]   = d2008_util_pattern_wipe,
		[4]   = d2008_util_normal_select,
		[5]   = d2008_util_bg_select,
		[6]   = d2008_util_map,
		[7]   = d2008_util_clear_params,
		[8]   = d2008_util_scroll_wipe,
		[9]   = d2008_util_input_name,
		[10]  = d2008_util_save_dialog,
		[11]  = d2008_util_load_dialog,
		[12]  = d2008_util_confirm_quit,
		[13]  = d2008_util_load_name,
		[14]  = d2008_util_warp_cursor,
		[15]  = d2008_util_move_cursor,
		[350] = d2008_util_noop,
		[351] = d2008_util_noop,
	},
	.flags = {
		[FLAG_ANIM_ENABLE] = D2008_FLAG_ANIM_ENABLE,
		[FLAG_MENU_RETURN] = D2008_FLAG_MENU_RETURN,
		[FLAG_RETURN]      = D2008_FLAG_RETURN,
		[FLAG_LOG_ENABLE]  = D2008_FLAG_LOG_ENABLE,
		[FLAG_LOG_TEXT]    = D2008_FLAG_LOG_TEXT,
		[FLAG_LOG]         = D2008_FLAG_LOG,
		[FLAG_LOG_SYS]     = D2008_FLAG_LOG_SYS,
		[FLAG_STRLEN]      = D2008_FLAG_STRLEN,
		[FLAG_WAIT_KEYUP]  = FLAG_ALWAYS_ON,
	},
};

static struct game cai5_variant_game;

static void hanatohebi_sys_graphics(struct param_list *params)
{
	if (vm_expr_param(params, 0) != 13) {
		d2008_sys_graphics(params);
		return;
	}

	int x1 = (int)vm_expr_param(params, 1);
	int y1 = (int)vm_expr_param(params, 2);
	int x2 = (int)vm_expr_param(params, 3);
	int y2 = (int)vm_expr_param(params, 4);
	unsigned dst = mem_get_sysvar16(mes_sysvar16_dst_surface);
	gfx_alpha_fill(x1, y1, x2 - x1 + 1, y2 - y1 + 1, dst, 0);
	if (dst == 1 && d2008_meswnd.mes_visible) {
		d2008_meswnd.mes_dirty = true;
		d2008_meswnd.overlay_dirty = true;
	}
}

struct game *cai5_get_game(enum ai5_game_id id)
{
	if (id == GAME_DOUKYUUSEI_2008)
		return &game_doukyuusei_2008;

	cai5_variant_game = game_doukyuusei_2008;
	cai5_variant_game.id = id;

	/* Generous default surfaces for Cai5* 640x480 / panoramic CGs */
	const struct { uint16_t w, h; } default_surfs[16] = {
		[0]  = {  640,  480 },
		[1]  = {  640,  480 },
		[2]  = { 1920,  600 },
		[3]  = {  800,  600 },
		[4]  = {  992,  816 },
		[5]  = {  800,  600 },
		[6]  = {  800,  600 },
		[7]  = { 1920, 1280 },
		[8]  = {  640,  480 },
		[9]  = {  800,  600 },
		[10] = {  800,  600 },
		[11] = {  800,  600 },
		[12] = {  640,  480 },
		[13] = {  640,  480 },
		[14] = {  640,  480 },
		[15] = {  640,  480 },
	};
	for (int i = 0; i < 16; i++) {
		cai5_variant_game.surface_sizes[i].w = default_surfs[i].w;
		cai5_variant_game.surface_sizes[i].h = default_surfs[i].h;
	}

	switch (id) {
	case GAME_NONOMURA:
		cai5_variant_game.var4_size = 0x1000;
		cai5_variant_game.mem16_size = 0x2000;
		break;
	case GAME_DRAGON_KNIGHT4:
		cai5_variant_game.view.w = 800;
		cai5_variant_game.view.h = 600;
		cai5_variant_game.var4_size = 0x2000;
		cai5_variant_game.mem16_size = 0x3000;
		for (int i = 0; i < 16; i++) {
			if (cai5_variant_game.surface_sizes[i].w < 800)
				cai5_variant_game.surface_sizes[i].w = 800;
			if (cai5_variant_game.surface_sizes[i].h < 600)
				cai5_variant_game.surface_sizes[i].h = 600;
		}
		break;
	case GAME_HANATOHEBI:
		cai5_variant_game.sys[11] = hanatohebi_sys_graphics;
		cai5_variant_game.var4_size = 0x2000;
		cai5_variant_game.mem16_size = 0x4000;
		break;
	case GAME_DATSUIJAN3: {
		/* Exact AI5WIN.exe (0x527090..0x5270c4 & 0x402274..0x4023bb) surface table + 0x6400 mem16 */
		static const struct { uint16_t w, h; } dj3_surfs[16] = {
			[0]  = {  800,  600 },
			[1]  = { 1600, 1440 },
			[2]  = {  800,  600 },
			[3]  = {  800, 1200 },
			[4]  = {  800, 1200 },
			[5]  = { 1600, 1200 },
			[6]  = { 1600, 1200 },
			[7]  = {  800, 1200 },
			[8]  = {  800,  600 },
			[9]  = {  800, 1200 },
			[10] = {  800, 1200 },
			[11] = { 1600, 1960 },
			[12] = {  800,  600 },
			[13] = {  800,  600 }, /* staging (sv16[23]) */
			[14] = {  800,  600 }, /* crossfade backup */
			[15] = {  800,  600 },
		};
		cai5_variant_game.view.w = 800;
		cai5_variant_game.view.h = 600;
		cai5_variant_game.var4_size = 0x2000;
		cai5_variant_game.mem16_size = 0x6400;
		/* AI5WIN.exe 0x418fb6: OP 0x03 stores full 8-bit uint8_t (no 4-bit saturation clamp) */
		cai5_variant_game.stmt_op[0x03] = vm_stmt_set_flag_const16;
		for (int i = 0; i < 16; i++) {
			cai5_variant_game.surface_sizes[i].w = dj3_surfs[i].w;
			cai5_variant_game.surface_sizes[i].h = dj3_surfs[i].h;
		}
		break;
	}
	case GAME_RAIMUIRO_SENKITAN:
		cai5_variant_game.var4_size = 0x1000;
		cai5_variant_game.mem16_size = 0x2000;
		break;
	case GAME_KAKYUUSEI2:
	case GAME_RAIMUIRO_RYUUKITAN_X:
		cai5_variant_game.var4_size = 0x6000;
		cai5_variant_game.mem16_size = 0x8000;
		break;
	default:
		cai5_variant_game.var4_size = 0x2000;
		cai5_variant_game.mem16_size = 0x4000;
		break;
	}
	return &cai5_variant_game;
}
