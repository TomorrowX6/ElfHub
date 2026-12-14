/* Copyright (C) 2026 ElfHub Contributors
 *
 * ELF ALLSTAR'S 脱衣雀２ (datsuijan2) 2001 Cai5* 16-bit engine support.
 * Binary-verified against datsuijan2/ai5win.exe:
 *   - 0x12000-byte mem16 layout (mes_name[64], var4[4096], sv16[24]@0x1078, sv32[112]@0x1110, heap@0x12d0)
 *   - 16 RGB555 surfaces (0..15) with .GPR colorkey 0x03e0
 *   - 320-stream (10x32) 17-byte-draw-call .A animation player (surf[11] -> surf[0])
 *   - Rewritten Cai5* SYS[0..32] table (src-first SYS[11], 6-arg RGB555 SYS[13], AVI skip SYS[32])
 *   - Custom UTIL dispatcher supporting IDs up to 9999 (including UTIL[128/129/130])
 */

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL.h>

#include "nulib.h"
#include "nulib/file.h"
#include "nulib/little_endian.h"
#include "nulib/utfsjis.h"
#include "ai5/anim.h"
#include "ai5/arc.h"
#include "ai5/cg.h"
#include "ai5/mes.h"

#include "ai5.h"
#include "asset.h"
#include "audio.h"
#include "backlog.h"
#include "cursor.h"
#include "datsuijan3.h"
#include "game.h"
#include "gfx.h"
#include "gfx_private.h"
#include "input.h"
#include "memory.h"
#include "menu.h"
#include "savedata.h"
#include "sys.h"
#include "texthook.h"
#include "vm.h"
#include "vm_private.h"

#define D2_MES_NAME_SIZE    0x40
#define D2_VAR4_SIZE        4096
#define D2_MEM16_SIZE       0x12000

#define D2_VAR4_OFF         D2_MES_NAME_SIZE          /* 0x0040 */
#define D2_SV16_PTR_OFF     (D2_VAR4_OFF + D2_VAR4_SIZE) /* 0x1040 */
#define D2_VAR16_OFF        (D2_SV16_PTR_OFF + 4)     /* 0x1044 */
#define D2_SYSVAR16_OFF     (D2_VAR16_OFF + 26 * 2)   /* 0x1078 */
#define D2_VAR32_OFF        (D2_SYSVAR16_OFF + 24 * 2)/* 0x10a8 */
#define D2_SYSVAR32_OFF     (D2_VAR32_OFF + 26 * 4)   /* 0x1110 */
#define D2_HEAP_OFF         0x12d0                    /* after sv32[112] */

_Static_assert(D2_SYSVAR16_OFF == 0x1078);
_Static_assert(D2_VAR32_OFF == 0x10a8);
_Static_assert(D2_SYSVAR32_OFF == 0x1110);
_Static_assert(D2_SYSVAR32_OFF + 112 * 4 == D2_HEAP_OFF);

/* High offsets inside memory_raw (past 0x12000 mem16 + mes code) */
#define D2_ANIM_RAW_OFF     0x100000u
#define D2_A6_RAW_OFF       0x180000u
#define D2_FILE_RAW_OFF     0x200000u
#define D2_SCRATCH_RAW_OFF  0x400000u

#define D2_MASK_COLOR       0x03e0u
#define D2_DISPLAY_SURFACE  15

/* ======================== 320-Stream .A Animation Engine ======================== */

#define D2_ANIM_GROUPS      10
#define D2_ANIM_SUBS        32
#define D2_ANIM_SLOTS       (D2_ANIM_GROUPS * D2_ANIM_SUBS)
#define D2_ANIM_HDR_SIZE    (2 + D2_ANIM_SLOTS * 4) /* 1282 */

enum d2_anim_state {
	D2_ANIM_HALTED = 0,
	D2_ANIM_RUNNING = 1,
	D2_ANIM_STOPPING = 2,
	D2_ANIM_PAUSED = 3,
};

struct d2_anim_stream {
	enum d2_anim_state state;
	uint32_t stream_off;
	uint32_t ip;
	uint32_t stall;
	uint32_t loop1_start, loop1_count;
	uint32_t loop2_start, loop2_count;
};

static uint8_t *d2_anim_buf = NULL;
static size_t d2_anim_size = 0;
static uint16_t d2_anim_nr_draw_calls = 0;
static struct d2_anim_stream d2_anims[D2_ANIM_SLOTS];
static uint32_t d2_anim_last_tick = 0;

/* Audio / timer state */
static uint32_t d2_timer_start = 0;
static int d2_bgm_vol = 0;
static int d2_voc_vol = 0;
static bool d2_bgm_muted = false;
static bool d2_voc_muted = false;
static int d2_haitype = 0;
static char d2_sys_se_files[16][64];

/* ======================== Helpers ======================== */

static uint8_t *d2_raw_ptr(uint32_t raw_off, size_t min_size)
{
	if ((uint64_t)raw_off + min_size > sizeof(struct memory))
		return NULL;
	return memory_raw + raw_off;
}

static uint16_t d2_rgb555(uint32_t r5, uint32_t g5, uint32_t b5)
{
	return (uint16_t)(((r5 & 0x1f) << 10) | ((g5 & 0x1f) << 5) | (b5 & 0x1f));
}

static void d2_anim_halt_all(void)
{
	for (unsigned i = 0; i < D2_ANIM_SLOTS; i++)
		d2_anims[i].state = D2_ANIM_HALTED;
}

static bool d2_anim_any_running(void)
{
	for (unsigned i = 0; i < D2_ANIM_SLOTS; i++) {
		if (d2_anims[i].state == D2_ANIM_RUNNING || d2_anims[i].state == D2_ANIM_STOPPING)
			return true;
	}
	return false;
}

static void d2_anim_draw_call(uint16_t idx)
{
	if (!d2_anim_buf || idx >= d2_anim_nr_draw_calls)
		return;
	size_t off = D2_ANIM_HDR_SIZE + (size_t)idx * 17u;
	if (off + 17 > d2_anim_size)
		return;
	uint8_t op = d2_anim_buf[off];
	int sx = (int)le_get16(d2_anim_buf, off + 1);
	int sy = (int)le_get16(d2_anim_buf, off + 3);
	int w  = (int)le_get16(d2_anim_buf, off + 5);
	int h  = (int)le_get16(d2_anim_buf, off + 7);
	int dx = (int)le_get16(d2_anim_buf, off + 9);
	int dy = (int)le_get16(d2_anim_buf, off + 11);
	unsigned src = ((op >> 1) & 1) ? 11 : 0;
	unsigned dst = (op & 1) ? 11 : 0;
	switch (op & 0xf0) {
	case 0x10:
		gfx_copy(sx, sy, w, h, src, dx, dy, dst);
		break;
	case 0x20:
		gfx_copy_masked(sx, sy, w, h, src, dx, dy, dst, D2_MASK_COLOR);
		break;
	case 0x30:
		gfx_copy_swap(sx, sy, w, h, src, dx, dy, dst);
		break;
	case 0x40:
		gfx_compose(sx, sy, w, h, 11, dx, dy, 12, dx, dy, 0, (uint16_t)D2_MASK_COLOR);
		break;
	default:
		break;
	}
}

static void d2_anim_step(struct d2_anim_stream *st)
{
	if (st->state != D2_ANIM_RUNNING && st->state != D2_ANIM_STOPPING)
		return;
	if (!d2_anim_buf) {
		st->state = D2_ANIM_HALTED;
		return;
	}
	if (st->stall > 0) {
		st->stall--;
		if (st->state == D2_ANIM_STOPPING)
			st->state = D2_ANIM_HALTED;
		return;
	}
	int budget = 64;
	while (budget-- > 0) {
		if (st->ip + 2 > d2_anim_size) {
			st->state = D2_ANIM_HALTED;
			return;
		}
		uint16_t op = le_get16(d2_anim_buf, st->ip);
		st->ip += 2;
		switch (op) {
		case 0: /* NOOP */
			return;
		case 1: /* CHECK_STOP */
			if (st->state == D2_ANIM_STOPPING) {
				st->state = D2_ANIM_HALTED;
				return;
			}
			break;
		case 2: /* STALL(u16) */
			if (st->ip + 2 > d2_anim_size) {
				st->state = D2_ANIM_HALTED;
				return;
			}
			st->stall = le_get16(d2_anim_buf, st->ip);
			st->ip += 2;
			return;
		case 3: /* RESET */
			if (st->state == D2_ANIM_STOPPING) {
				st->state = D2_ANIM_HALTED;
				return;
			}
			st->ip = st->stream_off;
			break;
		case 4: /* HALT */
		case 0xffff:
			st->state = D2_ANIM_HALTED;
			return;
		case 5: /* LOOP_START */
			if (st->ip + 2 > d2_anim_size) {
				st->state = D2_ANIM_HALTED;
				return;
			}
			st->loop1_count = le_get16(d2_anim_buf, st->ip);
			st->ip += 2;
			st->loop1_start = st->ip;
			break;
		case 6: /* LOOP_END */
			if (st->loop1_count > 1) {
				st->loop1_count--;
				st->ip = st->loop1_start;
			}
			break;
		case 7: /* LOOP2_START */
			if (st->ip + 2 > d2_anim_size) {
				st->state = D2_ANIM_HALTED;
				return;
			}
			st->loop2_count = le_get16(d2_anim_buf, st->ip);
			st->ip += 2;
			st->loop2_start = st->ip;
			break;
		case 8: /* LOOP2_END */
			if (st->loop2_count > 1) {
				st->loop2_count--;
				st->ip = st->loop2_start;
			}
			break;
		default:
			if (op >= 20) {
				d2_anim_draw_call((uint16_t)(op - 20));
				return;
			}
			break;
		}
	}
}

static void d2_anim_tick(void)
{
	if (!vm_flag_is_on(FLAG_ANIM_ENABLE))
		return;
	uint32_t now = SDL_GetTicks();
	if (now - d2_anim_last_tick < 16)
		return;
	d2_anim_last_tick = now;
	for (unsigned i = 0; i < D2_ANIM_SLOTS; i++) {
		if (d2_anims[i].state == D2_ANIM_RUNNING || d2_anims[i].state == D2_ANIM_STOPPING)
			d2_anim_step(&d2_anims[i]);
	}
}

/* ======================== Memory & Lifecycle ======================== */

static void d2_mem_restore(void)
{
	mem_set_sysvar16_ptr(D2_SYSVAR16_OFF);
	mem_set_sysvar16(0, D2_HEAP_OFF);
	mem_set_sysvar16(mes_sysvar16_mask_color, D2_MASK_COLOR);

	mem_set_sysvar32(0, 0);
	mem_set_sysvar32(1, D2_FILE_RAW_OFF);
	mem_set_sysvar32(2, D2_ANIM_RAW_OFF);
	mem_set_sysvar32(3, D2_FILE_RAW_OFF);
	mem_set_sysvar32(4, D2_A6_RAW_OFF);
	mem_set_sysvar32(5, offsetof(struct memory, menu_entry_numbers));
	mem_set_sysvar32(6, offsetof(struct memory, menu_entry_addresses));
	mem_set_sysvar32(11, D2_SCRATCH_RAW_OFF);

	uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
	mem_set_sysvar16(mes_sysvar16_flags, flags | 4);
}

static void d2_mem_init(void)
{
	memory_ptr.mes_name = memory_raw;
	memory_ptr.var4 = memory_raw + D2_VAR4_OFF;
	memory_ptr.system_var16_ptr = memory_raw + D2_SV16_PTR_OFF;
	memory_ptr.var16 = memory_raw + D2_VAR16_OFF;
	memory_ptr.system_var16 = memory_raw + D2_SYSVAR16_OFF;
	memory_ptr.var32 = memory_raw + D2_VAR32_OFF;
	memory_ptr.system_var32 = memory_raw + D2_SYSVAR32_OFF;

	mem_set_sysvar16(mes_sysvar16_flags, 0x000f);
	mem_set_sysvar16(mes_sysvar16_dst_surface, 0);
	mem_set_sysvar16(mes_sysvar16_text_start_x, 0);
	mem_set_sysvar16(mes_sysvar16_text_start_y, 0);
	mem_set_sysvar16(mes_sysvar16_text_end_x, 639);
	mem_set_sysvar16(mes_sysvar16_text_end_y, 479);
	mem_set_sysvar16(mes_sysvar16_font_width, 16);
	mem_set_sysvar16(mes_sysvar16_font_height, 16);
	mem_set_sysvar16(mes_sysvar16_char_space, 16);
	mem_set_sysvar16(mes_sysvar16_line_space, 16);
	mem_set_sysvar16(mes_sysvar16_mask_color, D2_MASK_COLOR);

	d2_mem_restore();
}

static void d2_init(void)
{
	free(d2_anim_buf);
	d2_anim_buf = NULL;
	d2_anim_size = 0;
	d2_anim_nr_draw_calls = 0;
	memset(d2_anims, 0, sizeof(d2_anims));
	memset(d2_sys_se_files, 0, sizeof(d2_sys_se_files));
	d2_anim_last_tick = SDL_GetTicks();
	d2_timer_start = SDL_GetTicks();
	d2_bgm_vol = 0;
	d2_voc_vol = 0;
	d2_bgm_muted = false;
	d2_voc_muted = false;
	d2_haitype = 0;

	asset_effect_is_bgm = true;
	text_antialias = true;
	gfx_text_set_colors(0x0000, 0x7fff);
	gfx_text_set_size(16, 0);
}

static void d2_fini(void)
{
	d2_anim_halt_all();
	free(d2_anim_buf);
	d2_anim_buf = NULL;
	d2_anim_size = 0;
}

static void d2_update(void)
{
	d2_anim_tick();
}

/* ======================== SYS[0..32] Handlers ======================== */

static void d2_sys_cursor(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: cursor_show(); break;
	case 1: cursor_hide(); break;
	case 2: {
		unsigned x = 0, y = 0;
		cursor_get_pos(&x, &y);
		if (game == &game_datsuijan2) {
			mem_set_sysvar16(mes_sysvar16_cursor_x, x);
			mem_set_sysvar16(mes_sysvar16_cursor_y, y);
		}
		mem_set_var16(17, (uint16_t)x);
		mem_set_var16(18, (uint16_t)y);
		break;
	}
	case 3:
		if (params->nr_params >= 3)
			cursor_set_pos(vm_expr_param(params, 1), vm_expr_param(params, 2));
		break;
	default:
		break;
	}
}

static void d2_sys_anim(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	switch (sub) {
	case 0: {
		/* SYS[3](0, slot, "file.a") */
		const char *name = NULL;
		if (params->nr_params > 2 && params->params[2].type == MES_PARAM_STRING)
			name = vm_string_param(params, 2);
		else if (params->nr_params > 1 && params->params[1].type == MES_PARAM_STRING)
			name = vm_string_param(params, 1);
		if (!name || !name[0])
			break;
		d2_anim_halt_all();
		free(d2_anim_buf);
		d2_anim_buf = NULL;
		d2_anim_size = 0;
		struct archive_data *data = asset_data_load(name);
		if (!data) {
			WARNING("datsuijan2 SYS[3](0): failed to load \"%s\"", name);
			break;
		}
		if (data->size >= D2_ANIM_HDR_SIZE) {
			d2_anim_buf = xmalloc(data->size);
			memcpy(d2_anim_buf, data->data, data->size);
			d2_anim_size = data->size;
			d2_anim_nr_draw_calls = le_get16(d2_anim_buf, 0);
		}
		archive_data_release(data);
		break;
	}
	case 1: {
		/* init(slot, grp, stream) */
		unsigned g = (params->nr_params > 2) ? vm_expr_param(params, 2) : 0;
		unsigned s = (params->nr_params > 3) ? vm_expr_param(params, 3) : 0;
		if (d2_anim_buf && g < D2_ANIM_GROUPS && s < D2_ANIM_SUBS) {
			unsigned idx = g * D2_ANIM_SUBS + s;
			uint32_t off = le_get32(d2_anim_buf, 2 + idx * 4);
			memset(&d2_anims[idx], 0, sizeof(d2_anims[idx]));
			if (off >= D2_ANIM_HDR_SIZE && off < d2_anim_size) {
				d2_anims[idx].stream_off = off;
				d2_anims[idx].ip = off;
			}
		}
		break;
	}
	case 2: {
		/* start(slot, grp, stream) */
		unsigned g = (params->nr_params > 2) ? vm_expr_param(params, 2) : 0;
		unsigned s = (params->nr_params > 3) ? vm_expr_param(params, 3) : 0;
		if (d2_anim_buf && g < D2_ANIM_GROUPS && s < D2_ANIM_SUBS) {
			unsigned idx = g * D2_ANIM_SUBS + s;
			if (d2_anims[idx].stream_off == 0) {
				uint32_t off = le_get32(d2_anim_buf, 2 + idx * 4);
				if (off >= D2_ANIM_HDR_SIZE && off < d2_anim_size)
					d2_anims[idx].stream_off = off;
			}
			if (d2_anims[idx].stream_off) {
				d2_anims[idx].ip = d2_anims[idx].stream_off;
				d2_anims[idx].stall = 0;
				d2_anims[idx].loop1_count = 0;
				d2_anims[idx].loop2_count = 0;
				d2_anims[idx].state = D2_ANIM_RUNNING;
			}
		}
		break;
	}
	case 3: {
		unsigned g = (params->nr_params > 2) ? vm_expr_param(params, 2) : 0;
		unsigned s = (params->nr_params > 3) ? vm_expr_param(params, 3) : 0;
		if (g < D2_ANIM_GROUPS && s < D2_ANIM_SUBS) {
			unsigned idx = g * D2_ANIM_SUBS + s;
			if (d2_anims[idx].state == D2_ANIM_RUNNING)
				d2_anims[idx].state = D2_ANIM_STOPPING;
		}
		break;
	}
	case 5: {
		unsigned g = (params->nr_params > 2) ? vm_expr_param(params, 2) : 0;
		unsigned s = (params->nr_params > 3) ? vm_expr_param(params, 3) : 0;
		if (g < D2_ANIM_GROUPS && s < D2_ANIM_SUBS)
			d2_anims[g * D2_ANIM_SUBS + s].state = D2_ANIM_HALTED;
		break;
	}
	case 6:
		d2_anim_halt_all();
		break;
	case 7: {
		uint32_t limit = SDL_GetTicks() + 5000;
		while (d2_anim_any_running() && SDL_GetTicks() < limit && !vm_restart_requested()) {
			if (input_down(INPUT_CTRL) || input_down(INPUT_ACTIVATE)) {
				d2_anim_halt_all();
				break;
			}
			vm_peek();
			vm_delay(16);
		}
		break;
	}
	case 8:
		for (unsigned i = 0; i < D2_ANIM_SLOTS; i++) {
			if (d2_anims[i].state == D2_ANIM_RUNNING)
				d2_anims[i].state = D2_ANIM_PAUSED;
		}
		break;
	case 10:
		for (unsigned i = 0; i < D2_ANIM_SLOTS; i++) {
			if (d2_anims[i].state == D2_ANIM_PAUSED)
				d2_anims[i].state = D2_ANIM_RUNNING;
		}
		break;
	default:
		break;
	}
}

static void d2_sys_savedata(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	unsigned slot = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
	const char *save_name = _sys_save_name_fmt("FLAG%02u", slot);

	switch (sub) {
	case 0:
		if (savedata_resume_load(save_name))
			d2_anim_halt_all();
		break;
	case 1:
		savedata_save_union_var4(save_name);
		break;
	case 2: {
		/* Non-resume load: var4[4096] + sv32[12..111] */
		uint8_t *buf = xcalloc(1, D2_MEM16_SIZE);
		if (savedata_read(save_name, buf, 0, D2_MEM16_SIZE)) {
			memcpy(memory_raw + D2_VAR4_OFF, buf + D2_VAR4_OFF, D2_VAR4_SIZE);
			memcpy(memory_raw + D2_SYSVAR32_OFF + 12 * 4,
					buf + D2_SYSVAR32_OFF + 12 * 4, 100 * 4);
		}
		free(buf);
		break;
	}
	case 6:
		memset(memory_raw + D2_VAR4_OFF, 0, D2_VAR4_SIZE);
		break;
	case 9:
	case 10:
		mem_set_var16(18, savedata_exists(save_name) ? 1 : 0);
		mem_set_var32(18, savedata_exists(save_name) ? 1 : 0);
		break;
	default:
		break;
	}
}

static void d2_sys_audio(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	switch (sub) {
	case 0: {
		const char *nm = (params->nr_params > 2 && params->params[2].type == MES_PARAM_STRING)
				? vm_string_param(params, 2)
				: ((params->nr_params > 1 && params->params[1].type == MES_PARAM_STRING)
					? vm_string_param(params, 1) : NULL);
		if (nm && nm[0])
			audio_bgm_play(nm, true);
		break;
	}
	case 1:
		audio_stop(AUDIO_CH_BGM);
		break;
	case 3:
		audio_fade(AUDIO_CH_BGM, AUDIO_VOLUME_MIN, 500, true, false);
		break;
	case 4:
		audio_fade(AUDIO_CH_BGM, d2_bgm_vol, 500, false, false);
		break;
	case 5:
		mem_set_var16(18, audio_is_playing(AUDIO_CH_BGM) ? 1 : 0);
		mem_set_var32(18, audio_is_playing(AUDIO_CH_BGM) ? 1 : 0);
		break;
	case 6:
		mem_set_var16(18, (uint16_t)d2_bgm_vol);
		mem_set_var32(18, (uint32_t)d2_bgm_vol);
		break;
	case 8: {
		uint32_t fading = audio_is_fading(AUDIO_CH_BGM) ? 1 : 0;
		mem_set_var16(18, (uint16_t)fading);
		mem_set_var32(18, fading);
		break;
	}
	case 7:
		if (params->nr_params > 2) {
			d2_bgm_vol = ((int)vm_expr_param(params, 2) - 100) * 50;
			if (!d2_bgm_muted)
				audio_set_volume(AUDIO_CH_BGM, d2_bgm_vol);
		}
		break;
	case 9: {
		const char *nm = (params->nr_params > 2 && params->params[2].type == MES_PARAM_STRING)
				? vm_string_param(params, 2)
				: ((params->nr_params > 1 && params->params[1].type == MES_PARAM_STRING)
					? vm_string_param(params, 1) : NULL);
		unsigned ch = (params->nr_params > 1 && params->params[1].type == MES_PARAM_EXPRESSION)
				? (vm_expr_param(params, 1) % 3) : 0;
		if (nm && nm[0])
			audio_se_play(nm, ch);
		break;
	}
	case 10: {
		unsigned ch = (params->nr_params > 1) ? (vm_expr_param(params, 1) % 3) : 0;
		audio_se_stop(ch);
		break;
	}
	case 14: {
		unsigned ch = (params->nr_params > 1) ? (vm_expr_param(params, 1) % 3) : 0;
		uint32_t p = audio_is_playing(AUDIO_CH_SE(ch)) ? 1 : 0;
		mem_set_var16(18, (uint16_t)p);
		mem_set_var32(18, p);
		break;
	}
	case 18:
		d2_bgm_muted = true;
		audio_set_volume(AUDIO_CH_BGM, AUDIO_VOLUME_MIN);
		mem_set_var32(18, (uint32_t)d2_bgm_vol);
		break;
	case 19:
		d2_bgm_muted = false;
		audio_set_volume(AUDIO_CH_BGM, d2_bgm_vol);
		break;
	default:
		break;
	}
}

static void d2_sys_voice(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	switch (sub) {
	case 0: {
		const char *nm = NULL;
		for (unsigned i = 1; i < params->nr_params; i++) {
			if (params->params[i].type == MES_PARAM_STRING) {
				nm = vm_string_param(params, i);
				break;
			}
		}
		unsigned ch = (params->nr_params > 1 && params->params[1].type == MES_PARAM_EXPRESSION)
				? (vm_expr_param(params, 1) & 1) : 0;
		if (nm && nm[0] && !d2_voc_muted)
			audio_voice_play(nm, ch);
		break;
	}
	case 1: {
		unsigned ch = (params->nr_params > 1) ? (vm_expr_param(params, 1) & 1) : 0;
		audio_voice_stop(ch);
		break;
	}
	case 3: {
		unsigned ch = (params->nr_params > 1) ? (vm_expr_param(params, 1) & 1) : 0;
		uint32_t p = audio_is_playing(AUDIO_CH_VOICE(ch)) ? 1 : 0;
		mem_set_var16(18, (uint16_t)p);
		mem_set_var32(18, p);
		break;
	}
	case 5:
		if (params->nr_params > 2) {
			d2_voc_vol = ((int)vm_expr_param(params, 2) - 100) * 50;
			if (!d2_voc_muted)
				audio_set_volume(AUDIO_CH_VOICE0, d2_voc_vol);
		}
		break;
	case 9:
		d2_voc_muted = true;
		audio_voice_stop(0);
		mem_set_var32(18, (uint32_t)d2_voc_vol);
		break;
	case 10:
		d2_voc_muted = false;
		audio_set_volume(AUDIO_CH_VOICE0, d2_voc_vol);
		break;
	default:
		break;
	}
}

static void d2_sys_file(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	if (sub == 0 && params->nr_params >= 3) {
		const char *name = vm_string_param(params, 1);
		uint32_t dst_addr = vm_expr_param(params, 2);
		struct archive_data *data = asset_data_load(name);
		if (!data) {
			WARNING("datsuijan2 SYS[7](0): failed to load \"%s\"", name);
			return;
		}
		uint8_t *dst = d2_raw_ptr(dst_addr, data->size);
		if (dst)
			memcpy(dst, data->data, data->size);
		else
			WARNING("datsuijan2 SYS[7](0): \"%s\" (%zuB) OOB at 0x%x",
					name, data->size, dst_addr);
		archive_data_release(data);
	}
}

static void d2_sys_load_image(struct param_list *params)
{
	if (params->nr_params < 1)
		return;
	const char *name = vm_string_param(params, 0);
	unsigned dst = mem_get_sysvar16(mes_sysvar16_dst_surface);
	struct cg *cg = asset_cg_load(name);
	if (!cg) {
		WARNING("datsuijan2 SYS[8]: failed to load CG \"%s\"", name);
		return;
	}
	int dx = (params->nr_params >= 3) ? (int)vm_expr_param(params, 1) : (int)cg->metrics.x;
	int dy = (params->nr_params >= 3) ? (int)vm_expr_param(params, 2) : (int)cg->metrics.y;
	gfx_draw_cg_at(dst, cg, dx, dy);
	mem_set_sysvar16(mes_sysvar16_cg_x, (uint16_t)dx);
	mem_set_sysvar16(mes_sysvar16_cg_y, (uint16_t)dy);
	mem_set_sysvar16(mes_sysvar16_cg_w, (uint16_t)cg->metrics.w);
	mem_set_sysvar16(mes_sysvar16_cg_h, (uint16_t)cg->metrics.h);
	if (dst == 0)
		gfx_update();
	cg_free(cg);
}

static void d2_sys_display(struct param_list *params)
{
	uint32_t sub = params->nr_params > 0 ? vm_expr_param(params, 0) : 1;
	if (sub > 1)
		return;

	int w = game->view.w;
	int h = game->view.h;
	uint16_t saved_flags = mem_get_sysvar16(mes_sysvar16_flags);
	mem_set_sysvar16(mes_sysvar16_flags, saved_flags & ~game->flags[FLAG_ANIM_ENABLE]);

	/* Surface 15 stages the next frame above a backup of the visible frame. */
	gfx_copy(0, 0, w, h, 0, 0, h, D2_DISPLAY_SURFACE);
	if (params->nr_params >= 4) {
		uint16_t color = d2_rgb555(vm_expr_param(params, 1), vm_expr_param(params, 2),
				vm_expr_param(params, 3));
		gfx_fill(0, 0, w, h, 0, color);
	} else {
		gfx_copy(0, 0, w, h, D2_DISPLAY_SURFACE, 0, 0, 0);
	}
	if (sub == 1)
		gfx_display_fade_in(250);
	else
		gfx_update();
	gfx_copy(0, h, w, h, D2_DISPLAY_SURFACE, 0, 0, D2_DISPLAY_SURFACE);
	mem_set_sysvar16(mes_sysvar16_flags, saved_flags);
}

static void d2_sys_graphics(struct param_list *params)
{
	/*
	 * Binary-verified argument order (ai5win.exe 0x408f70):
	 *   src_surf is FIRST (param[1]), inclusive rect x1,y1,x2,y2, then dst_surf, dx, dy!
	 */
	uint32_t sub = vm_expr_param(params, 0);
	switch (sub) {
	case 1: { /* copy(src, x1, y1, x2, y2, dst, dx, dy) */
		if (params->nr_params < 9) break;
		unsigned src = vm_expr_param(params, 1);
		int x1 = (int)vm_expr_param(params, 2);
		int y1 = (int)vm_expr_param(params, 3);
		int x2 = (int)vm_expr_param(params, 4);
		int y2 = (int)vm_expr_param(params, 5);
		unsigned dst = vm_expr_param(params, 6);
		int dx = (int)vm_expr_param(params, 7);
		int dy = (int)vm_expr_param(params, 8);
		gfx_copy(x1, y1, x2 - x1 + 1, y2 - y1 + 1, src, dx, dy, dst);
		break;
	}
	case 3: { /* copy_masked(src, x1, y1, x2, y2, dst, dx, dy, mask) */
		if (params->nr_params < 9) break;
		unsigned src = vm_expr_param(params, 1);
		int x1 = (int)vm_expr_param(params, 2);
		int y1 = (int)vm_expr_param(params, 3);
		int x2 = (int)vm_expr_param(params, 4);
		int y2 = (int)vm_expr_param(params, 5);
		unsigned dst = vm_expr_param(params, 6);
		int dx = (int)vm_expr_param(params, 7);
		int dy = (int)vm_expr_param(params, 8);
		uint32_t mask = (params->nr_params > 9) ? vm_expr_param(params, 9) : D2_MASK_COLOR;
		gfx_copy_masked(x1, y1, x2 - x1 + 1, y2 - y1 + 1, src, dx, dy, dst, mask);
		break;
	}
	case 18: { /* fill(dst, x1, y1, x2, y2, color555) */
		if (params->nr_params < 7) break;
		unsigned dst = vm_expr_param(params, 1);
		int x1 = (int)vm_expr_param(params, 2);
		int y1 = (int)vm_expr_param(params, 3);
		int x2 = (int)vm_expr_param(params, 4);
		int y2 = (int)vm_expr_param(params, 5);
		uint32_t col = vm_expr_param(params, 6);
		gfx_fill(x1, y1, x2 - x1 + 1, y2 - y1 + 1, dst, col);
		break;
	}
	case 29: { /* color-fade copy(src, x1, y1, x2, y2, dst, dx, dy, a1, a2, color555) */
		if (params->nr_params < 12) break;
		unsigned src = vm_expr_param(params, 1);
		int x1 = (int)vm_expr_param(params, 2);
		int y1 = (int)vm_expr_param(params, 3);
		int x2 = (int)vm_expr_param(params, 4);
		int y2 = (int)vm_expr_param(params, 5);
		unsigned dst = vm_expr_param(params, 6);
		int dx = (int)vm_expr_param(params, 7);
		int dy = (int)vm_expr_param(params, 8);
		unsigned a1 = vm_expr_param(params, 9);
		unsigned a2 = vm_expr_param(params, 10);
		uint32_t col = vm_expr_param(params, 11);
		int w = x2 - x1 + 1, h = y2 - y1 + 1;
		gfx_copy(x1, y1, w, h, src, dx, dy, dst);
		if (a2 > 0) {
			uint8_t rate = (uint8_t)min((a2 * 255u) / max(a1 + a2, 1u), 255u);
			gfx_blend_fill(dx, dy, w, h, dst, col, rate);
		}
		break;
	}
	case 31: { /* 2-surface crossfade(src1, x1,y1,x2,y2, src2, x2s,y2s, dst, dx,dy, a1, a2) */
		if (params->nr_params < 14) break;
		unsigned src1 = vm_expr_param(params, 1);
		int x1 = (int)vm_expr_param(params, 2);
		int y1 = (int)vm_expr_param(params, 3);
		int x2 = (int)vm_expr_param(params, 4);
		int y2 = (int)vm_expr_param(params, 5);
		unsigned src2 = vm_expr_param(params, 6);
		int x2s = (int)vm_expr_param(params, 7);
		int y2s = (int)vm_expr_param(params, 8);
		unsigned dst = vm_expr_param(params, 9);
		int dx = (int)vm_expr_param(params, 10);
		int dy = (int)vm_expr_param(params, 11);
		unsigned a1 = vm_expr_param(params, 12);
		unsigned a2 = vm_expr_param(params, 13);
		int w = x2 - x1 + 1, h = y2 - y1 + 1;
		gfx_copy(x2s, y2s, w, h, src2, dx, dy, dst);
		uint8_t alpha = (uint8_t)min((a1 * 255u) / max(a1 + a2, 1u), 255u);
		gfx_blend(x1, y1, w, h, src1, dx, dy, dst, alpha);
		break;
	}
	case 35: { /* masked 2-surface crossfade */
		if (params->nr_params < 14) break;
		unsigned src1 = vm_expr_param(params, 1);
		int x1 = (int)vm_expr_param(params, 2);
		int y1 = (int)vm_expr_param(params, 3);
		int x2 = (int)vm_expr_param(params, 4);
		int y2 = (int)vm_expr_param(params, 5);
		unsigned src2 = vm_expr_param(params, 6);
		int x2s = (int)vm_expr_param(params, 7);
		int y2s = (int)vm_expr_param(params, 8);
		unsigned dst = vm_expr_param(params, 9);
		int dx = (int)vm_expr_param(params, 10);
		int dy = (int)vm_expr_param(params, 11);
		uint32_t mask = (params->nr_params > 14) ? vm_expr_param(params, 14) : D2_MASK_COLOR;
		int w = x2 - x1 + 1, h = y2 - y1 + 1;
		gfx_copy(x2s, y2s, w, h, src2, dx, dy, dst);
		gfx_copy_masked(x1, y1, w, h, src1, dx, dy, dst, mask);
		break;
	}
	default:
		WARNING("datsuijan2 SYS[11](%u) not implemented", sub);
		break;
	}
}

static void d2_sys_set_text_colors(struct param_list *params)
{
	/* 6 separate 5-bit components: fg_r5, fg_g5, fg_b5, bg_r5, bg_g5, bg_b5 */
	if (params->nr_params >= 6) {
		uint16_t fg = d2_rgb555(vm_expr_param(params, 0), vm_expr_param(params, 1),
				vm_expr_param(params, 2));
		uint16_t bg = d2_rgb555(vm_expr_param(params, 3), vm_expr_param(params, 4),
				vm_expr_param(params, 5));
		gfx_text_set_colors(bg, fg);
	} else if (params->nr_params >= 2) {
		gfx_text_set_colors(vm_expr_param(params, 1), vm_expr_param(params, 0));
	}
}

static void d2_sys_a6(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	uint8_t *a6 = d2_raw_ptr(mem_get_sysvar32(4), 10);
	if (sub == 1 && params->nr_params >= 3) {
		uint32_t x = vm_expr_param(params, 1);
		uint32_t y = vm_expr_param(params, 2);
		uint16_t hit = 0xffff;
		if (a6) {
			for (unsigned off = 0; mem_ptr_valid(a6 + off, 10); off += 10) {
				uint16_t id = le_get16(a6, off);
				if (id == 0xffff) break;
				uint16_t x1 = le_get16(a6, off + 2);
				uint16_t y1 = le_get16(a6, off + 4);
				uint16_t x2 = le_get16(a6, off + 6);
				uint16_t y2 = le_get16(a6, off + 8);
				if (x >= x1 && x <= x2 && y >= y1 && y <= y2) {
					hit = id;
					break;
				}
			}
		}
		mem_set_var16(18, hit);
	} else if (sub == 2 && params->nr_params >= 2 && a6) {
		uint16_t target = (uint16_t)vm_expr_param(params, 1);
		for (unsigned off = 0; mem_ptr_valid(a6 + off, 10); off += 10) {
			uint16_t id = le_get16(a6, off);
			if (id == 0xffff) break;
			if (id == target) {
				uint16_t x1 = le_get16(a6, off + 2);
				uint16_t y1 = le_get16(a6, off + 4);
				uint16_t x2 = le_get16(a6, off + 6);
				uint16_t y2 = le_get16(a6, off + 8);
				cursor_set_pos((x1 + x2) / 2, (y1 + y2) / 2);
				break;
			}
		}
	}
}

static void d2_sys_check_input(struct param_list *params)
{
	uint32_t mask = 0;
	if (input_down(INPUT_ACTIVATE)) mask |= 0x01;
	if (input_down(INPUT_CANCEL))   mask |= 0x02;
	if (input_down(INPUT_UP))       mask |= 0x04;
	if (input_down(INPUT_DOWN))     mask |= 0x08;
	if (input_down(INPUT_LEFT))     mask |= 0x10;
	if (input_down(INPUT_RIGHT))    mask |= 0x20;
	if (input_down(INPUT_CTRL))     mask |= 0x40;
	if (input_down(INPUT_SHIFT))    mask |= 0x80;
	if (params->nr_params >= 2) {
		uint32_t idx = vm_expr_param(params, 0);
		uint32_t exp = vm_expr_param(params, 1);
		uint32_t bit = (idx < 8) ? ((mask >> idx) & 1u) : 0u;
		mem_set_var16(18, (bit == exp) ? 1 : 0);
		mem_set_var32(18, (bit == exp) ? 1 : 0);
	} else {
		mem_set_var16(18, (uint16_t)mask);
		mem_set_var32(18, mask);
	}
}

static void d2_sys_timer(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	switch (sub) {
	case 0:
		d2_timer_start = SDL_GetTicks();
		break;
	case 1: {
		uint32_t ms = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
		uint32_t target = d2_timer_start + ms;
		while ((int32_t)(target - SDL_GetTicks()) > 0 && !vm_restart_requested()) {
			vm_peek();
			vm_delay(min(16u, target - SDL_GetTicks()));
		}
		break;
	}
	case 4: {
		uint32_t frames = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
		uint32_t cancel = params->nr_params > 2 ? vm_expr_param(params, 2) : 0;
		uint32_t end = SDL_GetTicks() + frames * 16;
		while ((int32_t)(end - SDL_GetTicks()) > 0 && !vm_restart_requested()) {
			vm_peek();
			if (cancel && (input_down(INPUT_ACTIVATE) || input_down(INPUT_CANCEL) || input_down(INPUT_CTRL)))
				break;
			vm_delay(min(16u, end - SDL_GetTicks()));
		}
		break;
	}
	default:
		break;
	}
}

static void d2_sys_se_static(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	unsigned slot = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
	if (slot >= 16)
		slot = 0;
	if (sub == 0 && params->nr_params > 2 && params->params[2].type == MES_PARAM_STRING) {
		snprintf(d2_sys_se_files[slot], sizeof(d2_sys_se_files[slot]), "%s",
				vm_string_param(params, 2));
	} else if (sub == 1 && d2_sys_se_files[slot][0]) {
		audio_se_play(d2_sys_se_files[slot], 0);
	} else if (sub == 2) {
		audio_se_stop(0);
	}
}

static void d2_sys_movie(struct param_list *params)
{
	/* DirectShow .AVI playback in strip scenes — skip cleanly */
	(void)params;
	mem_set_var16(18, 0);
	mem_set_var32(18, 0);
}

static void d2_sys_backlog(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: backlog_clear(); break;
	case 1: backlog_prepare(); break;
	case 2: backlog_commit(); break;
	case 3: mem_set_var32(18, backlog_count()); break;
	case 4: mem_set_var32(18, backlog_get_pointer(vm_expr_param(params, 1))); break;
	case 5: mem_set_var16(18, backlog_has_voice(vm_expr_param(params, 1))); break;
	default: break;
	}
}

static void d2_sys_noop(struct param_list *params)
{
	(void)params;
}

/* ======================== Custom UTIL Dispatcher (0..9999) ======================== */

enum {
	D2_MAP_W = 640, D2_MAP_H = 480,
	D2_MAP_BASE = 1, D2_MAP_OBJECTS = 10, D2_MAP_PLAYER = 11,
	D2_EA6_HEADER = 16 + 256 * 2,
	D2_FSP_HEADER = 256, D2_FSP_RECORD = 48,
};

static const uint8_t *d2_map_pixels(const struct archive_data *data)
{
	if (!data || data->size < D2_EA6_HEADER + D2_MAP_W * D2_MAP_H
			|| le_get32(data->data, 8) != D2_MAP_W
			|| le_get32(data->data, 12) != D2_MAP_H)
		return NULL;
	return data->data + D2_EA6_HEADER;
}

static int d2_map_fsp_field(const uint8_t *record, unsigned field)
{
	return (int32_t)(le_get32(record, 4 * field) ^ 0x14211421u);
}

static void d2_map_sprite(const struct archive_data *data, unsigned frame,
		unsigned src, unsigned dst, int x, int y, bool positioned)
{
	size_t off = D2_FSP_HEADER + frame * D2_FSP_RECORD;
	if (!data || off + D2_FSP_RECORD > data->size)
		return;
	const uint8_t *record = data->data + off;
	gfx_copy_masked_with_alpha(d2_map_fsp_field(record, 2), d2_map_fsp_field(record, 3),
			d2_map_fsp_field(record, 10), d2_map_fsp_field(record, 11), src,
			positioned ? x : d2_map_fsp_field(record, 8),
			positioned ? y : d2_map_fsp_field(record, 9), dst, D2_MASK_COLOR);
}

static unsigned d2_map_destination(unsigned area)
{
	if (area == 27)
		return 3;
	if (area >= 10 && area <= 26 && area != 12 && area != 14)
		return area - 9;
	return 0;
}

static bool d2_map_active;
static bool d2_map_pointer_activate;

static bool d2_handle_event(SDL_Event *event)
{
	if (!d2_map_active)
		return false;
	if ((event->type == SDL_MOUSEBUTTONDOWN && event->button.button == SDL_BUTTON_LEFT
				&& (event->button.windowID == 0 || event->button.windowID == gfx.window_id))
			|| event->type == SDL_FINGERDOWN)
		d2_map_pointer_activate = true;
	else if ((event->type == SDL_KEYDOWN
				&& (event->key.windowID == 0 || event->key.windowID == gfx.window_id)
				&& (event->key.keysym.sym == SDLK_RETURN || event->key.keysym.sym == SDLK_KP_ENTER))
			|| (event->type == SDL_CONTROLLERBUTTONDOWN
				&& event->cbutton.button == SDL_CONTROLLER_BUTTON_A))
		d2_map_pointer_activate = false;
	return false;
}

static void d2_map_find_walkable(const uint8_t *walk, int *x, int *y)
{
	int best = D2_MAP_W * D2_MAP_W + D2_MAP_H * D2_MAP_H;
	int nearest_x = *x, nearest_y = *y;
	for (int py = 0; py < D2_MAP_H; py += 4) {
		for (int px = 0; px < D2_MAP_W; px += 4) {
			if (walk[py * D2_MAP_W + px] != 0)
				continue;
			int dx = px - *x, dy = py - *y;
			int distance = dx * dx + dy * dy;
			if (distance < best) {
				best = distance;
				nearest_x = px;
				nearest_y = py;
			}
		}
	}
	*x = nearest_x;
	*y = nearest_y;
}

static void d2_util_town_map(struct param_list *params)
{
	unsigned sub = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
	if (sub != 0 || params->nr_params < 6) {
		WARNING("datsuijan2 UTIL[129](%u): unsupported parameters", sub);
		return;
	}

	bool alternate = mem_get_var4(35) != 0;
	struct archive_data *areas = asset_data_load(alternate ? "MAPAREA_B.EA6" : "MAPAREA_A.EA6");
	struct archive_data *help = asset_data_load(alternate ? "CHIPHELP_B.EA6" : "CHIPHELP_A.EA6");
	struct archive_data *objects = asset_data_load("MINIMAPOBJ.FSP");
	struct archive_data *player = asset_data_load("MINIMAPPLAYER.FSP");
	struct cg *base = asset_cg_load(alternate ? "MINIMAPBASE_B.GPR" : "MINIMAPBASE_A.GPR");
	struct cg *sheet = asset_cg_load("MINIMAPSPRITE.GPR");
	struct cg *sprites = asset_cg_load("MINIMAPANIME.GPR");
	const uint8_t *walk = d2_map_pixels(areas);
	const uint8_t *hotspots = d2_map_pixels(help);
	if (!walk || !hotspots || !base || !sheet || !sprites || !objects || !player)
		VM_ERROR("datsuijan2 UTIL[129]: missing or invalid town map assets");

	gfx_draw_cg_at(D2_MAP_BASE, base, 0, -D2_MAP_H);
	gfx_draw_cg_at(D2_MAP_OBJECTS, sheet, 0, 0);
	gfx_draw_cg_at(D2_MAP_PLAYER, sprites, 0, 0);
	for (unsigned i = 0; i < 30; i++)
		d2_map_sprite(objects, i, D2_MAP_OBJECTS, D2_MAP_BASE, 0, 0, false);

	unsigned facing = vm_expr_param(params, 3);
	unsigned tile_x = vm_expr_param(params, 4);
	unsigned tile_y = vm_expr_param(params, 5);
	int x = SDL_min(tile_x, (D2_MAP_W - 1) / 8) * 8;
	int y = SDL_min(tile_y, (D2_MAP_H - 1) / 4) * 4;
	d2_map_find_walkable(walk, &x, &y);
	unsigned destination = 0;
	uint32_t move_at = SDL_GetTicks();
	unsigned step = 0;
	uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
	vm_flag_off(FLAG_ANIM_ENABLE);
	cursor_show();
	_input_wait_until_up(INPUT_ACTIVATE);
	d2_map_pointer_activate = false;
	d2_map_active = true;
	while (!vm_restart_requested()) {
		unsigned frame = (facing == 1 ? 6 : facing == 2 ? 12 : facing == 8 ? 18 : 0);
		gfx_copy(0, 0, D2_MAP_W, D2_MAP_H, D2_MAP_BASE, 0, 0, 0);
		d2_map_sprite(player, frame + step % 3, D2_MAP_PLAYER, 0, x - 12, y - 43, true);
		vm_peek();
		if (input_down(INPUT_ACTIVATE)) {
			if (d2_map_pointer_activate) {
				unsigned mx, my;
				cursor_get_pos(&mx, &my);
				if (mx < D2_MAP_W && my < D2_MAP_H)
					destination = d2_map_destination(hotspots[my * D2_MAP_W + mx]);
			} else {
				unsigned area = walk[y * D2_MAP_W + x];
				destination = d2_map_destination(area == 12 ? 27 : area);
			}
			_input_wait_until_up(INPUT_ACTIVATE);
			d2_map_pointer_activate = false;
			if (destination)
				break;
		}
		uint32_t now = SDL_GetTicks();
		if (SDL_TICKS_PASSED(now, move_at)) {
			int dx = input_down(INPUT_RIGHT) ? 4 : input_down(INPUT_LEFT) ? -4 : 0;
			int dy = input_down(INPUT_DOWN) ? 4 : input_down(INPUT_UP) ? -4 : 0;
			if (dx || dy) {
				facing = dx > 0 ? 4 : dx < 0 ? 1 : dy > 0 ? 2 : 8;
				int nx = x + dx, ny = y + dy;
				if (nx >= 0 && nx < D2_MAP_W && ny >= 0 && ny < D2_MAP_H
						&& walk[ny * D2_MAP_W + nx] != 255) {
					x = nx;
					y = ny;
					step++;
				}
				move_at = now + 45;
			} else {
				step = 0;
			}
		}
		vm_delay(16);
	}
	d2_map_active = false;
	mem_set_var16(25, destination);
	mem_set_sysvar16(mes_sysvar16_flags, flags);
	cg_free(base);
	cg_free(sheet);
	cg_free(sprites);
	archive_data_release(areas);
	archive_data_release(help);
	archive_data_release(objects);
	archive_data_release(player);
}

enum {
	D2_MJ_FIRST_OPPONENT = 60,
	D2_MJ_NO_OPPONENT = 255,
	D2_MJ_START = 1,
	D2_MJ_LEAVE = 2,
};

static int d2_mj_candidate_count(unsigned venue)
{
	return venue == 7 ? 3 : 6;
}

static void d2_mj_default_opponents(unsigned venue, int opponents[3])
{
	for (int i = 0; i < 3; i++) {
		opponents[i] = mem_get_var4(D2_MJ_FIRST_OPPONENT + i);
		if (opponents[i] == D2_MJ_NO_OPPONENT)
			opponents[i] = (venue - 1) * 6 + i + 1;
	}
}

static void d2_mj_draw_choice_cg(struct cg *cg, int x, int y)
{
	if (!cg)
		return;
	gfx_draw_cg_at(12, cg, 0, 960);
	gfx_copy_masked(0, 960, cg->metrics.w, cg->metrics.h, 12, x, y, 0, D2_MASK_COLOR);
}

static void d2_mj_select(unsigned venue, unsigned result_var)
{
	struct archive_data *frames = asset_data_load("MJN__CHOICE.FSP");
	if (!frames)
		VM_ERROR("datsuijan2 UTIL[130](1): missing selection frames");
	int opponents[3];
	d2_mj_default_opponents(venue, opponents);
	struct cg *faces[6] = {0}, *names[6] = {0};
	int count = d2_mj_candidate_count(venue);
	for (int i = 0; i < count; i++) {
		int id = (venue - 1) * 6 + i + 1;
		char path[24];
		snprintf(path, sizeof(path), "FACE%02d.GPR", id);
		faces[i] = asset_cg_load(path);
		snprintf(path, sizeof(path), "NAME%02d.GPR", id);
		names[i] = asset_cg_load(path);
	}

	uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
	vm_flag_off(FLAG_ANIM_ENABLE);
	cursor_show();
	_input_wait_until_up(INPUT_ACTIVATE);
	unsigned result = D2_MJ_LEAVE;
	int next_seat = 0;
	while (!vm_restart_requested()) {
		gfx_copy(0, 0, 640, 480, 4, 0, 0, 0);
		d2_map_sprite(frames, 19, 12, 0, 0, 0, false);
		d2_map_sprite(frames, 19 + venue, 12, 0, 0, 0, false);
		d2_map_sprite(frames, 27, 12, 0, 0, 0, false);
		d2_map_sprite(frames, 30, 12, 0, 0, 0, false);
		d2_map_sprite(frames, 41, 12, 0, 0, 0, false);
		for (int seat = 0; seat < 3; seat++) {
			int i = opponents[seat] - ((int)venue - 1) * 6 - 1;
			if (i >= 0 && i < count) {
				d2_mj_draw_choice_cg(faces[i], 88 + seat * 216, 120);
				d2_mj_draw_choice_cg(names[i], 64 + seat * 216, 166);
			}
			d2_map_sprite(frames, 10 + 3 * seat, 12, 0, 0, 0, false);
		}
		for (int i = 0; i < count; i++) {
			d2_mj_draw_choice_cg(faces[i], 36 + i * 104, 386);
			d2_mj_draw_choice_cg(names[i], 16 + i * 104, 448);
		}
		vm_peek();
		if (input_down(INPUT_CANCEL)) {
			_input_wait_until_up(INPUT_CANCEL);
			break;
		}
		if (input_down(INPUT_ACTIVATE)) {
			unsigned x, y;
			cursor_get_pos(&x, &y);
			_input_wait_until_up(INPUT_ACTIVATE);
			if (y >= 12 && y < 40) {
				if (x >= 200 && x < 312) {
					result = D2_MJ_START;
					break;
				}
				if (x >= 328 && x < 440)
					break;
			}
			if (y >= 348 && y < 472 && x >= 8 && (x - 8) / 104 < (unsigned)count) {
				int id = (venue - 1) * 6 + (x - 8) / 104 + 1;
				int seat;
				for (seat = 0; seat < 3 && opponents[seat] != id; seat++);
				if (seat == 3) {
					opponents[next_seat] = id;
					next_seat = (next_seat + 1) % 3;
				}
			}
		}
		vm_delay(16);
	}
	if (result == D2_MJ_START) {
		for (int i = 0; i < 3; i++)
			mem_set_var4(D2_MJ_FIRST_OPPONENT + i, opponents[i]);
	}
	if (result_var < D2_VAR4_SIZE)
		mem_set_var4(result_var, result);
	mem_set_sysvar16(mes_sysvar16_flags, flags);
	for (int i = 0; i < count; i++) {
		cg_free(faces[i]);
		cg_free(names[i]);
	}
	archive_data_release(frames);
}

static void d2_util_mahjong(struct param_list *params)
{
	unsigned sub = params->nr_params > 1 ? vm_expr_param(params, 1) : UINT32_MAX;
	unsigned venue = params->nr_params > 2 ? vm_expr_param(params, 2) : 0;
	if ((sub == 0 || sub == 1 || sub == 2 || sub == 50 || sub == 100 || sub == 101)
			&& (venue < 1 || venue > (sub == 1 || sub == 100 ? 7 : 8))) {
		WARNING("datsuijan2 UTIL[130](%u): invalid venue %u", sub, venue);
		return;
	}
	switch (sub) {
	case 50:
		for (int i = 0; i < 3; i++)
			mem_set_var4(D2_MJ_FIRST_OPPONENT + i, D2_MJ_NO_OPPONENT);
		break;
	case 0: {
		int opponents[3];
		d2_mj_default_opponents(venue, opponents);
		for (int i = 0; i < 3; i++)
			mem_set_var4(D2_MJ_FIRST_OPPONENT + i, opponents[i]);
		break;
	}
	case 100:
		gfx_copy(0, 0, 640, 480, 4, 0, 0, 0);
		break;
	case 1:
		if (params->nr_params >= 5)
			d2_mj_select(venue, vm_expr_param(params, 4));
		break;
	case 101:
		gfx_copy(0, 0, 640, 480, 10, 0, 0, 0);
		break;
	case 2: {
		if (params->nr_params < 6)
			break;
		int opponents[3], order[4];
		for (int i = 0; i < 3; i++)
			opponents[i] = vm_expr_param(params, 3 + i);
		uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
		vm_flag_off(FLAG_ANIM_ENABLE);
		cursor_show();
		d2_mj_run(opponents, order);
		mem_set_sysvar16(mes_sysvar16_flags, flags);
		if (vm_restart_requested())
			break;
		for (int i = 0; i < 4; i++)
			mem_set_var4(63 + i, order[i] ? opponents[order[i] - 1] : 0);
		mem_set_var4(11, 1);
		break;
	}
	default:
		WARNING("datsuijan2 UTIL[130](%u) not implemented", sub);
		break;
	}
}

static void d2_stmt_util(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	if (params.nr_params == 0)
		return;
	uint32_t no = vm_expr_param(&params, 0);
	switch (no) {
	case 0:
	case 5:
	case 6:
	case 7:
	case 8:
	case 12:
	case 13:
	case 9999:
		/* Window/menu bar/audio config/explicit noop */
		break;
	case 11:
		/* Wait/flush input */
		_input_wait_until_up(INPUT_ACTIVATE);
		_input_wait_until_up(INPUT_CANCEL);
		break;
	case 126:
		/* Accessories check */
		mem_set_var16(18, 0);
		mem_set_var32(18, 0);
		break;
	case 129:
		d2_util_town_map(&params);
		break;
	case 130:
		d2_util_mahjong(&params);
		break;
	case 128: { /* Cai5Accessories */
		static bool warned;
		if (!warned) {
			WARNING("datsuijan2 native subsystem UTIL[%u](sub=%u) stubbed",
					no, params.nr_params > 1 ? vm_expr_param(&params, 1) : 0);
			warned = true;
		}
		// scripts poll these in tight loops; yield so the window stays responsive
		vm_peek();
		mem_set_var16(18, 0);
		mem_set_var32(18, 0);
		break;
	}
	case 997:
		if (params.nr_params > 1)
			d2_haitype = (int)vm_expr_param(&params, 1);
		break;
	case 998:
		mem_set_var16(18, (uint16_t)d2_haitype);
		mem_set_var32(18, (uint32_t)d2_haitype);
		break;
	case 999:
		/* Work/point clear */
		break;
	default:
		WARNING("datsuijan2 UTIL[%u] not implemented", no);
		mem_set_var16(18, 0);
		mem_set_var32(18, 0);
		break;
	}
}

/* ======================== Custom MENUEXEC (datsuijan2/ai5win.exe @ 0x406920) ======================== */

static unsigned d2_count_menu_entries(void)
{
	unsigned count = 0;
	for (unsigned i = 0; i < MEMORY_MENU_ENTRY_MAX; i++) {
		if (memory.menu_entry_addresses[i])
			count++;
	}
	return count;
}

static void d2_call_proc_if_defined(unsigned no)
{
	if (no < VM_MAX_PROCEDURES && vm.procedures[no].code)
		vm_call_procedure(no);
}

static void d2_stmt_menuexec(void)
{
	mem_set_sysvar16(mes_sysvar16_nr_menu_entries, (uint16_t)d2_count_menu_entries());
	mem_set_sysvar16(mes_sysvar16_flags,
			mem_get_sysvar16(mes_sysvar16_flags) & ~0x0008);

	texthook_commit();
	texthook_set_buffered(false);
	d2_call_proc_if_defined(8);
	texthook_set_buffered(true);

	bool prev_up = input_down(INPUT_UP);
	bool prev_down = input_down(INPUT_DOWN);
	bool prev_left = input_down(INPUT_LEFT);
	bool prev_right = input_down(INPUT_RIGHT);
	uint32_t dir_repeat_t = 0;

	while (!vm_restart_requested()) {
		uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
		if (flags & (0x0008 | 0x0010))
			break;

		vm_peek();
		d2_call_proc_if_defined(9);
		if (vm_restart_requested())
			break;
		flags = mem_get_sysvar16(mes_sysvar16_flags);
		if (flags & (0x0008 | 0x0010))
			break;

		if (input_down(INPUT_ACTIVATE)) {
			d2_call_proc_if_defined(2);
			input_wait_until_up(INPUT_ACTIVATE);
		} else if (input_down(INPUT_CANCEL)) {
			d2_call_proc_if_defined(3);
			input_wait_until_up(INPUT_CANCEL);
		} else {
			uint32_t now = SDL_GetTicks();
			bool up = input_down(INPUT_UP);
			bool down = input_down(INPUT_DOWN);
			bool left = input_down(INPUT_LEFT);
			bool right = input_down(INPUT_RIGHT);
			bool allow_repeat = (now >= dir_repeat_t);
			if (up && (!prev_up || allow_repeat)) {
				d2_call_proc_if_defined(4);
				dir_repeat_t = now + (prev_up ? 120 : 250);
			} else if (down && (!prev_down || allow_repeat)) {
				d2_call_proc_if_defined(5);
				dir_repeat_t = now + (prev_down ? 120 : 250);
			} else if (left && (!prev_left || allow_repeat)) {
				d2_call_proc_if_defined(6);
				dir_repeat_t = now + (prev_left ? 120 : 250);
			} else if (right && (!prev_right || allow_repeat)) {
				d2_call_proc_if_defined(7);
				dir_repeat_t = now + (prev_right ? 120 : 250);
			}
			prev_up = up;
			prev_down = down;
			prev_left = left;
			prev_right = right;
		}

		flags = mem_get_sysvar16(mes_sysvar16_flags);
		if (flags & (0x0008 | 0x0010))
			break;

		vm_delay(16);
	}

	mem_set_sysvar16(mes_sysvar16_flags,
			mem_get_sysvar16(mes_sysvar16_flags) & ~0x0008);
	menu_reset();
}

/* ======================== Game Descriptor ======================== */

struct game game_datsuijan2 = {
	.id = GAME_DATSUIJAN2,
	.view = { 640, 480 },
	.surface_sizes = {
		[0]  = {  640,  480 },
		[1]  = {  640,  480 },
		[2]  = {  640,  480 },
		[3]  = {  640,  480 },
		[4]  = {  640,  480 },
		[5]  = { 1280,  960 },
		[6]  = { 1280,  960 },
		[7]  = {  640,  960 },
		[8]  = {  640,  960 },
		[9]  = {  640,  960 },
		[10] = {  640,  960 },
		[11] = { 1280, 1440 },
		[12] = {  640, 1920 },
		[13] = {  640, 1520 },
		[14] = {  640,  960 },
		[D2_DISPLAY_SURFACE] = {  640,  960 },
	},
	.bpp = 16,
	.var4_size = D2_VAR4_SIZE,
	.mem16_size = D2_MEM16_SIZE,
	.mem_init = d2_mem_init,
	.mem_restore = d2_mem_restore,
	.init = d2_init,
	.fini = d2_fini,
	.update = d2_update,
	.handle_event = d2_handle_event,
	.vm = VM_AI5,
	.expr_op = { DEFAULT_EXPR_OP },
	.stmt_op = {
		DEFAULT_STMT_OP,
		[0x10] = d2_stmt_util,
		[0x13] = d2_stmt_menuexec,
	},
	.sys = {
		[0]  = sys_set_font_size,
		[1]  = sys_display_number,
		[2]  = d2_sys_cursor,
		[3]  = d2_sys_anim,
		[4]  = d2_sys_savedata,
		[5]  = d2_sys_audio,
		[6]  = d2_sys_voice,
		[7]  = d2_sys_file,
		[8]  = d2_sys_load_image,
		[9]  = d2_sys_noop,
		[10] = d2_sys_display,
		[11] = d2_sys_graphics,
		[12] = sys_wait,
		[13] = d2_sys_set_text_colors,
		[14] = sys_farcall,
		[15] = d2_sys_a6,
		[16] = sys_menu_get_no,
		[17] = sys_get_time,
		[18] = d2_sys_noop,
		[19] = d2_sys_check_input,
		[20] = d2_sys_backlog,
		[21] = d2_sys_noop,
		[22] = sys_strlen,
		[23] = d2_sys_noop,
		[24] = d2_sys_timer,
		[25] = d2_sys_noop,
		[26] = d2_sys_noop,
		[27] = d2_sys_se_static,
		[28] = d2_sys_noop,
		[29] = d2_sys_noop,
		[30] = d2_sys_noop,
		[31] = d2_sys_noop,
		[32] = d2_sys_movie,
	},
	.flags = {
		[FLAG_ANIM_ENABLE]  = 0x0004,
		[FLAG_MENU_RETURN]  = 0x0008,
		[FLAG_RETURN]       = 0x0010,
		[FLAG_LOG_ENABLE]   = 0x0020,
		[FLAG_LOG_TEXT]     = 0x0040,
		[FLAG_LOG]          = 0x0080,
		[FLAG_VOICE_ENABLE] = 0x0100,
		[FLAG_AUDIO_ENABLE] = FLAG_ALWAYS_ON,
		[FLAG_LOG_SYS]      = 0x1000,
		[FLAG_WAIT_KEYUP]   = FLAG_ALWAYS_ON,
	},
};

/* ======================== Hyakki (百鬼, 2001 16bpp .GPR) ======================== */

#define HYAKKI_MES_NAME_SIZE 128
#define HYAKKI_VAR4_SIZE     4096
#define HYAKKI_MEM16_SIZE    0x2000
#define HYAKKI_VAR4_OFF      HYAKKI_MES_NAME_SIZE
#define HYAKKI_SV16_PTR_OFF  (HYAKKI_VAR4_OFF + HYAKKI_VAR4_SIZE)   /* 0x1080 */
#define HYAKKI_VAR16_OFF     (HYAKKI_SV16_PTR_OFF + 4)              /* 0x1084 */
#define HYAKKI_SYSVAR16_OFF  (HYAKKI_VAR16_OFF + 26 * 2)            /* 0x10b8 */
#define HYAKKI_VAR32_OFF     (HYAKKI_SYSVAR16_OFF + 26 * 2)         /* 0x10ec */
#define HYAKKI_SYSVAR32_OFF  (HYAKKI_VAR32_OFF + 26 * 4)            /* 0x1154 */
#define HYAKKI_HEAP_OFF      0x1248

static struct vm_pointer hyakki_proc_backup[VM_MAX_PROCEDURES];

static void hyakki_mem_restore(void)
{
	mem_set_sysvar16_ptr(HYAKKI_SYSVAR16_OFF);
	mem_set_sysvar32(0, offsetof(struct memory, mem16));
	mem_set_sysvar32(1, offsetof(struct memory, file_data) + 0x600000);
	mem_set_sysvar32(2, offsetof(struct memory, file_data) + 0x200000);
	mem_set_sysvar32(3, offsetof(struct memory, file_data) + 0x280000);
	/* Keep file_data[0..0x3ffff] for currently executing .MES script! */
	mem_set_sysvar32(4, offsetof(struct memory, file_data) + 0x040000);
	mem_set_sysvar32(5, offsetof(struct memory, file_data));
	mem_set_sysvar32(6, offsetof(struct memory, file_data) + 0x300000);
	mem_set_sysvar32(7, offsetof(struct memory, menu_entry_addresses));
	mem_set_sysvar32(mes_sysvar32_menu_entry_addresses,
			offsetof(struct memory, menu_entry_addresses));
	mem_set_sysvar32(mes_sysvar32_menu_entry_numbers,
			offsetof(struct memory, menu_entry_numbers));
	mem_set_sysvar32(mes_sysvar32_map_data, 0);
	mem_set_sysvar16(0, HYAKKI_HEAP_OFF);
}

static void hyakki_mem_init(void)
{
	memory_ptr.mes_name = memory_raw;
	memory_ptr.var4 = memory_raw + HYAKKI_VAR4_OFF;
	memory_ptr.system_var16_ptr = memory_raw + HYAKKI_SV16_PTR_OFF;
	memory_ptr.var16 = memory_raw + HYAKKI_VAR16_OFF;
	memory_ptr.system_var16 = memory_raw + HYAKKI_SYSVAR16_OFF;
	memory_ptr.var32 = memory_raw + HYAKKI_VAR32_OFF;
	memory_ptr.system_var32 = memory_raw + HYAKKI_SYSVAR32_OFF;

	mem_set_sysvar16(mes_sysvar16_flags, 0x060f);
	mem_set_sysvar16(mes_sysvar16_text_start_x, 0);
	mem_set_sysvar16(mes_sysvar16_text_start_y, 0);
	mem_set_sysvar16(mes_sysvar16_text_end_x, 640);
	mem_set_sysvar16(mes_sysvar16_text_end_y, 480);
	mem_set_sysvar16(mes_sysvar16_font_width, 16);
	mem_set_sysvar16(mes_sysvar16_font_height, 16);
	mem_set_sysvar16(mes_sysvar16_char_space, 16);
	mem_set_sysvar16(mes_sysvar16_line_space, 16);
	mem_set_sysvar16(mes_sysvar16_mask_color, D2_MASK_COLOR);
	mem_set_sysvar16(24, 15);

	hyakki_mem_restore();
}

static void hyakki_init(void)
{
	free(d2_anim_buf);
	d2_anim_buf = NULL;
	d2_anim_size = 0;
	d2_anim_nr_draw_calls = 0;
	memset(d2_anims, 0, sizeof(d2_anims));
	d2_anim_last_tick = SDL_GetTicks();
	memset(hyakki_proc_backup, 0, sizeof(hyakki_proc_backup));
	gfx_text_set_colors(0, 0x7fff);
	gfx_text_set_size(16, 1);
}

static void hyakki_sys_savedata(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	if (sub == 6) {
		memset(memory_raw + HYAKKI_VAR4_OFF, 0, HYAKKI_VAR4_SIZE);
		return;
	}
	if (sub > 8 || sub == 4 || sub == 5
			|| ((sub == 7 || sub == 8) && params->nr_params < 4))
		return;

	unsigned slot = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
	const char *save_name = _sys_save_name_fmt("FLAG%02u", slot);
	switch (sub) {
	case 0: savedata_resume_load(save_name); break;
	case 1: savedata_resume_save(save_name); break;
	case 2: savedata_load_var4_restore(save_name); break;
	case 3: savedata_save_union_var4(save_name); break;
	case 7:
		savedata_load_var4_slice(save_name, vm_expr_param(params, 2),
				vm_expr_param(params, 3));
		break;
	case 8:
		savedata_save_var4_slice(save_name, vm_expr_param(params, 2),
				vm_expr_param(params, 3));
		break;
	default:
		break;
	}
}

static void hyakki_sys_bgm(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	switch (sub) {
	case 0:
		if (params->nr_params > 1 && params->params[1].type == MES_PARAM_STRING)
			audio_bgm_play(vm_string_param(params, 1), true);
		break;
	case 1:
	case 2:
		audio_stop(AUDIO_CH_BGM);
		break;
	default:
		break;
	}
}

static void hyakki_sys_se(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	switch (sub) {
	case 0:
		if (params->nr_params > 1 && params->params[1].type == MES_PARAM_STRING)
			audio_se_play(vm_string_param(params, 1), 0);
		break;
	case 1:
	case 2:
		audio_se_stop(0);
		break;
	default:
		break;
	}
}

static void hyakki_sys_voice(struct param_list *params)
{
	uint32_t sub = vm_expr_param(params, 0);
	switch (sub) {
	case 0:
		if (params->nr_params > 1 && params->params[1].type == MES_PARAM_STRING)
			audio_voice_play(vm_string_param(params, 1), 0);
		break;
	case 1:
	case 2:
		audio_voice_stop(0);
		break;
	default:
		break;
	}
}

static void hyakki_load_into_mem(struct archive_data *data, uint32_t off)
{
	if (!data)
		return;
	if (off >= offsetof(struct memory, file_data)) {
		uint32_t foff = off - (uint32_t)offsetof(struct memory, file_data);
		if (foff < MEMORY_FILE_DATA_SIZE && data->size <= MEMORY_FILE_DATA_SIZE - foff)
			memcpy(memory.file_data + foff, data->data, data->size);
	} else if (off < MEMORY_FILE_DATA_SIZE && data->size <= MEMORY_FILE_DATA_SIZE - off) {
		memcpy(memory.file_data + off, data->data, data->size);
	}
	archive_data_release(data);
}

static void hyakki_sys_file(struct param_list *params)
{
	if (params->nr_params >= 2 && params->params[0].type == MES_PARAM_STRING) {
		sys_load_file(params);
		return;
	}
	uint32_t sub = vm_expr_param(params, 0);
	if (params->nr_params >= 3 && params->params[1].type == MES_PARAM_STRING) {
		const char *nm = vm_string_param(params, 1);
		uint32_t off = vm_expr_param(params, 2);
		if (sub == 0) {
			hyakki_load_into_mem(asset_data_load(nm), off);
		} else if (sub == 1) {
			hyakki_load_into_mem(asset_mes_load(nm), off);
		} else if (sub == 2) {
			struct archive_data *d = asset_data_load(nm);
			if (!d)
				d = asset_mes_load(nm);
			hyakki_load_into_mem(d, off);
		}
	}
}

static void hyakki_sys_display(struct param_list *params)
{
	uint32_t sub = params->nr_params > 0 ? vm_expr_param(params, 0) : 0;
	switch (sub) {
	case 0:
		if (params->nr_params > 1)
			gfx_display_hide(vm_expr_param(params, 1));
		else
			gfx_display_unhide();
		break;
	case 1:
		if (params->nr_params > 1)
			gfx_display_fade_out(vm_expr_param(params, 1), 500);
		else
			gfx_display_fade_in(500);
		break;
	case 2:
		gfx_display_unhide();
		break;
	default:
		break;
	}
}

static void hyakki_sys_graphics(struct param_list *params)
{
	uint32_t op = vm_expr_param(params, 0);
	switch (op) {
	case 0: sys_graphics_copy(params); break;
	case 1: sys_graphics_copy_masked(params); break;
	case 2: sys_graphics_fill_bg(params); break;
	case 3: sys_graphics_copy_swap(params); break;
	case 4: sys_graphics_swap_bg_fg(params); break;
	case 5:
		if (params->nr_params >= 12)
			sys_graphics_compose(params);
		else if (params->nr_params >= 10)
			sys_graphics_blend(params);
		else
			sys_graphics_copy(params);
		break;
	case 6:
		if (params->nr_params >= 13) {
			/* 13-param 3-surface alpha blend:
			 * (6, fg_x1, fg_y1, fg_x2, fg_y2, fg_i, bg_x, bg_y, bg_i, dst_x, dst_y, dst_i, alpha) */
			int fg_x = (int)vm_expr_param(params, 1);
			int fg_y = (int)vm_expr_param(params, 2);
			int w = ((int)vm_expr_param(params, 3) - fg_x) + 1;
			int h = ((int)vm_expr_param(params, 4) - fg_y) + 1;
			unsigned fg_i = vm_expr_param(params, 5);
			int bg_x = (int)vm_expr_param(params, 6);
			int bg_y = (int)vm_expr_param(params, 7);
			unsigned bg_i = vm_expr_param(params, 8);
			int dst_x = (int)vm_expr_param(params, 9);
			int dst_y = (int)vm_expr_param(params, 10);
			unsigned dst_i = vm_expr_param(params, 11);
			uint32_t alpha = vm_expr_param(params, 12);
			if (alpha > 255)
				alpha = 255;
			if (w > 0 && h > 0) {
				if (bg_i != dst_i || bg_x != dst_x || bg_y != dst_y)
					gfx_copy(bg_x, bg_y, w, h, bg_i, dst_x, dst_y, dst_i);
				gfx_blend(fg_x, fg_y, w, h, fg_i, dst_x, dst_y, dst_i, (uint8_t)alpha);
			}
		} else if (params->nr_params >= 10) {
			sys_graphics_blend(params);
		} else if (params->nr_params >= 7) {
			int x1 = (int)vm_expr_param(params, 1);
			int y1 = (int)vm_expr_param(params, 2);
			int x2 = (int)vm_expr_param(params, 3);
			int y2 = (int)vm_expr_param(params, 4);
			uint32_t col = vm_expr_param(params, 5);
			uint32_t a = vm_expr_param(params, 6);
			gfx_blend_fill(x1, y1, x2 - x1 + 1, y2 - y1 + 1,
					mem_get_sysvar16(mes_sysvar16_dst_surface), col,
					(uint8_t)(a <= 16 ? a * 16 : min(a, 255u)));
		}
		break;
	case 7:
		if (params->nr_params >= 10) {
			int sx = (int)vm_expr_param(params, 1);
			int sy = (int)vm_expr_param(params, 2);
			int w = ((int)vm_expr_param(params, 3) - sx) + 1;
			int h = ((int)vm_expr_param(params, 4) - sy) + 1;
			unsigned src = vm_expr_param(params, 5);
			int dx = (int)vm_expr_param(params, 6);
			int dy = (int)vm_expr_param(params, 7);
			unsigned dst = vm_expr_param(params, 8);
			uint64_t moff = (uint64_t)vm_expr_param(params, 9) + 4ULL;
			if (w > 0 && h > 0) {
				if (moff < offsetof(struct memory, file_data))
					moff += offsetof(struct memory, file_data);
				if (moff <= sizeof(struct memory)
						&& (uint64_t)w * h <= sizeof(struct memory) - moff)
					gfx_blend_masked(sx, sy, w, h, src, dx, dy, dst,
							memory_raw + (size_t)moff);
			}
		}
		break;
	default:
		WARNING("hyakki SYS[11](%u) not implemented", op);
		break;
	}
}

static void hyakki_stmt_push_procs(void)
{
	memcpy(hyakki_proc_backup, vm.procedures, sizeof(vm.procedures));
}

static void hyakki_stmt_pop_procs(void)
{
	memcpy(vm.procedures, hyakki_proc_backup, sizeof(vm.procedures));
}

static void hyakki_stmt_jmptbl(void)
{
	uint32_t idx = game->vm.eval();
	(void)idx;
}

static void hyakki_stmt_set_resume(void)
{
	uint32_t b0 = vm_read_byte();
	uint32_t b1 = vm_read_byte();
	uint32_t b2 = vm_read_byte();
	uint32_t b3 = vm_read_byte();
	mem_set_sysvar32(8, b0 | (b1 << 8) | (b2 << 16) | (b3 << 24));
}

static void hyakki_stmt_menuexec(void)
{
	mem_set_sysvar16(mes_sysvar16_nr_menu_entries, (uint16_t)d2_count_menu_entries());
	mem_set_sysvar16(mes_sysvar16_flags,
			mem_get_sysvar16(mes_sysvar16_flags) & ~0x0004);

	texthook_commit();
	texthook_set_buffered(false);
	d2_call_proc_if_defined(0x26);
	texthook_set_buffered(true);

	bool prev_up = input_down(INPUT_UP);
	bool prev_down = input_down(INPUT_DOWN);
	bool prev_left = input_down(INPUT_LEFT);
	bool prev_right = input_down(INPUT_RIGHT);
	uint32_t dir_repeat_t = 0;

	while (!vm_restart_requested()) {
		uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
		if (flags & (0x0004 | 0x0008))
			break;

		vm_peek();
		d2_call_proc_if_defined(0x27);
		if (vm_restart_requested())
			break;
		flags = mem_get_sysvar16(mes_sysvar16_flags);
		if (flags & (0x0004 | 0x0008))
			break;

		if (input_down(INPUT_ACTIVATE)) {
			d2_call_proc_if_defined(0x20);
			input_wait_until_up(INPUT_ACTIVATE);
		} else if (input_down(INPUT_CANCEL)) {
			d2_call_proc_if_defined(0x21);
			input_wait_until_up(INPUT_CANCEL);
		} else {
			uint32_t now = SDL_GetTicks();
			bool up = input_down(INPUT_UP);
			bool down = input_down(INPUT_DOWN);
			bool left = input_down(INPUT_LEFT);
			bool right = input_down(INPUT_RIGHT);
			bool allow_repeat = (now >= dir_repeat_t);
			if (up && (!prev_up || allow_repeat)) {
				d2_call_proc_if_defined(0x22);
				dir_repeat_t = now + (prev_up ? 120 : 250);
			} else if (down && (!prev_down || allow_repeat)) {
				d2_call_proc_if_defined(0x23);
				dir_repeat_t = now + (prev_down ? 120 : 250);
			} else if (left && (!prev_left || allow_repeat)) {
				d2_call_proc_if_defined(0x24);
				dir_repeat_t = now + (prev_left ? 120 : 250);
			} else if (right && (!prev_right || allow_repeat)) {
				d2_call_proc_if_defined(0x25);
				dir_repeat_t = now + (prev_right ? 120 : 250);
			}
			prev_up = up;
			prev_down = down;
			prev_left = left;
			prev_right = right;
		}

		flags = mem_get_sysvar16(mes_sysvar16_flags);
		if (flags & (0x0004 | 0x0008))
			break;

		vm_delay(16);
	}

	mem_set_sysvar16(mes_sysvar16_flags,
			mem_get_sysvar16(mes_sysvar16_flags) & ~0x0004);
	menu_reset();
}

static void hyakki_stmt_util(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	if (params.nr_params == 0)
		return;
	uint32_t no = vm_expr_param(&params, 0);
	switch (no) {
	case 6:
		/* UTIL(6, filename, dst_offset) -> load data file (e.g. data.mr) */
		if (params.nr_params >= 3 && params.params[1].type == MES_PARAM_STRING) {
			hyakki_load_into_mem(asset_data_load(vm_string_param(&params, 1)),
					vm_expr_param(&params, 2));
		}
		break;
	case 100:
		mem_set_var32(23, SDL_GetTicks());
		break;
	case 101:
		vm_peek();
		vm_delay(1);
		mem_set_var32(24, SDL_GetTicks());
		break;
	default:
		mem_set_var16(18, 0);
		mem_set_var32(18, 0);
		break;
	}
}

struct game game_hyakki = {
	.id = GAME_HYAKKI,
	.view = { 640, 480 },
	.surface_sizes = {
		[0]  = {  640,  480 },
		[1]  = { 1152, 1368 },
		[2]  = {  960,  480 },
		[3]  = { 1760,  480 },
		[4]  = {  640,  480 },
		[5]  = {  640,  480 },
		[6]  = {  640,  480 },
		[7]  = {  640,  480 },
		[8]  = {  640,  480 },
		[9]  = {  640,  480 },
		[10] = { 1216, 2732 },
		[11] = {  640,  480 },
		[12] = {  640,  480 },
		[13] = { 1280, 1920 },
		[14] = {  640,  480 },
		[15] = {  640,  480 },
	},
	.bpp = 16,
	.var4_size = HYAKKI_VAR4_SIZE,
	.mem16_size = HYAKKI_MEM16_SIZE,
	.mem_init = hyakki_mem_init,
	.mem_restore = hyakki_mem_restore,
	.init = hyakki_init,
	.fini = d2_fini,
	.update = d2_update,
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
		[0xf4] = vm_expr_eflag,
		[0xf5] = vm_expr_ptr32_get32,
		[0xf6] = vm_expr_var32,
	},
	.stmt_op = {
		DEFAULT_STMT_OP,
		[0x10] = hyakki_stmt_util,
		[0x13] = hyakki_stmt_menuexec,
		[0x14] = vm_stmt_set_var32_const8,
		[0x15] = hyakki_stmt_set_resume,
		[0x16] = hyakki_stmt_jmptbl,
		[0x17] = hyakki_stmt_push_procs,
		[0x18] = hyakki_stmt_pop_procs,
	},
	.sys = {
		[0]  = sys_set_font_size,
		[1]  = sys_display_number,
		[2]  = d2_sys_cursor,
		[3]  = d2_sys_anim,
		[4]  = hyakki_sys_savedata,
		[5]  = hyakki_sys_bgm,
		[6]  = hyakki_sys_se,
		[7]  = hyakki_sys_voice,
		[8]  = hyakki_sys_file,
		[9]  = d2_sys_load_image,
		[10] = hyakki_sys_display,
		[11] = hyakki_sys_graphics,
		[12] = sys_wait,
		[13] = sys_set_text_colors_direct,
		[14] = sys_farcall,
		[15] = d2_sys_a6,
		[16] = sys_menu_get_no,
		[17] = sys_get_time,
		[18] = d2_sys_noop,
		[19] = d2_sys_check_input,
		[20] = d2_sys_backlog,
		[21] = d2_sys_noop,
		[22] = sys_strlen,
		[23] = d2_sys_noop,
		[24] = d2_sys_noop,
		[25] = d2_sys_noop,
	},
	.flags = {
		[FLAG_ANIM_ENABLE]  = 0x0002,
		[FLAG_MENU_RETURN]  = 0x0004,
		[FLAG_RETURN]       = 0x0008,
		[FLAG_LOG_ENABLE]   = 0x0010,
		[FLAG_LOG_TEXT]     = 0x0020,
		[FLAG_LOG]          = 0x0040,
		[FLAG_LOG_SYS]      = 0x0080,
		[FLAG_AUDIO_ENABLE] = FLAG_ALWAYS_ON,
		[FLAG_VOICE_ENABLE] = FLAG_ALWAYS_ON,
		[FLAG_WAIT_KEYUP]   = FLAG_ALWAYS_ON,
	},
	.is_generic = true,
};
