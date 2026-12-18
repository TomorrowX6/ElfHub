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

#include <time.h>

#include "nulib.h"
#include "nulib/file.h"
#include "nulib/string.h"
#include "nulib/utfsjis.h"
#include "ai5.h"
#include "ai5/anim.h"
#include "ai5/arc.h"
#include "ai5/cg.h"
#include "ai5/mes.h"

#include "ai5_platform.h"
#include "ai5_encoding.h"
#include "anim.h"
#include "asset.h"
#include "audio.h"
#include "backlog.h"
#include "char.h"
#include "cursor.h"
#include "game.h"
#include "gfx_private.h"
#include "input.h"
#include "savedata.h"
#include "sys.h"
#include "vm_private.h"

#define MES_NAME_SIZE 128
#define VAR4_SIZE 2048
#define MEM16_SIZE 4096

#define VAR4_OFF     MES_NAME_SIZE
#define SV16_PTR_OFF (VAR4_OFF + VAR4_SIZE)
#define VAR16_OFF    (SV16_PTR_OFF + 4)
#define SYSVAR16_OFF (VAR16_OFF + 26 * 2)
#define VAR32_OFF    (SYSVAR16_OFF + 24 * 2)
#define SYSVAR32_OFF (VAR32_OFF + 26 * 4)
#define HEAP_OFF     (SYSVAR32_OFF + 62 * 4)
#define HEAP_SIZE    (MEM16_SIZE - HEAP_OFF)
_Static_assert(HEAP_OFF == 0xa48);
_Static_assert(HEAP_SIZE == 1464);

/*
 * Generic 24-bit games (e.g. Yukinojou) use default_tables where sysvar16 has
 * 28 slots (including NR_MENU_ENTRIES=24 and MENU_NO=25). Give them 28 * 2
 * bytes so sysvar16[24..25] never overwrite var32[0].
 */
#define GEN24_SYSVAR16_OFF SYSVAR16_OFF
#define GEN24_VAR32_OFF    (GEN24_SYSVAR16_OFF + 28 * 2)
#define GEN24_SYSVAR32_OFF (GEN24_VAR32_OFF + 26 * 4)
#define GEN24_HEAP_OFF     (GEN24_SYSVAR32_OFF + 62 * 4)
#define GEN24_HEAP_SIZE    (MEM16_SIZE - GEN24_HEAP_OFF)
_Static_assert(GEN24_HEAP_OFF == 0xa50);
_Static_assert(GEN24_HEAP_SIZE == 1456);

static void ai_shimai_mem_restore(void)
{
	mem_set_sysvar16_ptr(SYSVAR16_OFF);
	mem_set_sysvar32(mes_sysvar32_memory, offsetof(struct memory, mem16));
	mem_set_sysvar32(mes_sysvar32_file_data, offsetof(struct memory, file_data));
	mem_set_sysvar32(mes_sysvar32_menu_entry_addresses,
			offsetof(struct memory, menu_entry_addresses));
	mem_set_sysvar32(mes_sysvar32_menu_entry_numbers,
			offsetof(struct memory, menu_entry_numbers));
	mem_set_sysvar32(mes_sysvar32_map_data, 0);

	uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
	mem_set_sysvar16(mes_sysvar16_flags, (flags & 0xffbf) | 0x21);
	mem_set_sysvar16(0, HEAP_OFF);
}

static void ai_shimai_mem_init(void)
{
	// set up pointer table for memory access
	memory_ptr.mes_name = memory_raw;
	memory_ptr.var4 = memory_raw + VAR4_OFF;
	memory_ptr.system_var16_ptr = memory_raw + SV16_PTR_OFF;
	memory_ptr.var16 = memory_raw + VAR16_OFF;
	memory_ptr.system_var16 = memory_raw + SYSVAR16_OFF;
	memory_ptr.var32 = memory_raw + VAR32_OFF;
	memory_ptr.system_var32 = memory_raw + SYSVAR32_OFF;

	mem_set_sysvar16(mes_sysvar16_flags, 0x60f);
	mem_set_sysvar16(mes_sysvar16_text_start_x, 0);
	mem_set_sysvar16(mes_sysvar16_text_start_y, 0);
	mem_set_sysvar16(mes_sysvar16_text_end_x, 640);
	mem_set_sysvar16(mes_sysvar16_text_end_y, 480);
	mem_set_sysvar16(mes_sysvar16_font_width, 16);
	mem_set_sysvar16(mes_sysvar16_font_height, 16);
	mem_set_sysvar16(mes_sysvar16_char_space, 16);
	mem_set_sysvar16(mes_sysvar16_line_space, 16);
	if (mes_sysvar16_mask_color != MES_CODE_INVALID)
		mem_set_sysvar16(mes_sysvar16_mask_color, 0);

	mem_set_sysvar32(mes_sysvar32_cg_offset, 0x20000);
	mem_set_sysvar32(11, 0);
	ai_shimai_mem_restore();
}

// Text Variables:
// ---------------
//
// var4[2001] controls whether "separate"-rendered text is merged in
// System.function[22].function[1]
//   * 1 -> text is merged
//   * !1 -> text is not merged
//
// var4[2002] selects the font.
//   * 0 -> FONT.FNT
//   * 1 -> SELECT1.FNT
//   * 2 -> SELECT2.FNT
//   * 3 -> SELECT3.FNT
//
// (Note that SELECT fonts always use the "merged" rendering mode.)
//
// var4[2017] controls whether the "merged" or "separate" rendering mode is used.
//   * 0 -> use "separate" rendering mode to surface 7
//   * !0 -> use "merged" rendering mode to System.dst_surface
//
// var4[2018] controls whether text is greyscale or redscale
//   * 0 -> greyscale
//   * !0 -> redscale

// XXX: many functions below assume pixel format
_Static_assert(GFX_DIRECT_FORMAT == SDL_PIXELFORMAT_RGB24);

/*
 * Get character index from table.
 */
static int get_char_index(uint16_t ch, uint8_t *table, size_t table_max_bytes)
{
	if (!table || table_max_bytes < 2)
		return -1;
	uint16_t size = le_get16(table, 0);
	size_t max_entries = (table_max_bytes - 2) / 2;
	if (size > max_entries)
		size = (uint16_t)max_entries;
	for (unsigned i = 0; i < size; i++) {
		if (le_get16(table, (i + 1) * 2) == ch)
			return i;
	}
	return -1;
}

/*
 * Blend monochrome color data with an RGB24 pixel at a given alpha level.
 */
static void alpha_blend_rgb_mono(uint8_t *bg, uint8_t fg, uint8_t alpha)
{
	uint32_t a = (uint32_t)alpha + 1;
	uint32_t inv_a = 256 - (uint32_t)alpha;
	bg[0] = (uint8_t)((a * fg + inv_a * bg[0]) >> 8);
	bg[1] = (uint8_t)((a * fg + inv_a * bg[1]) >> 8);
	bg[2] = (uint8_t)((a * fg + inv_a * bg[2]) >> 8);
}

/*
 * Blend a BGR24 pixel with an RGB24 pixel at a given alpha level.
 */
static void alpha_blend_rgb_bgr(uint8_t *bg, uint8_t *fg, uint8_t alpha)
{
	uint32_t a = (uint32_t)alpha + 1;
	uint32_t inv_a = 256 - (uint32_t)alpha;
	bg[0] = (uint8_t)((a * fg[2] + inv_a * bg[0]) >> 8);
	bg[1] = (uint8_t)((a * fg[1] + inv_a * bg[1]) >> 8);
	bg[2] = (uint8_t)((a * fg[0] + inv_a * bg[2]) >> 8);
}

/*
 * This is the simple rendering mode, in which the mask and greyscale color data are
 * merged and written directly to a surface.
 */
static void render_char_merged(uint8_t *dst_in, uint8_t *fnt_in, uint8_t *msk_in,
		uint8_t *pal, int char_w, int char_h, int stride)
{
	for (int row = 0; row < char_h; row++) {
		uint8_t *fnt = fnt_in + char_w * row;
		uint8_t *msk = msk_in + char_w * row;
		uint8_t *dst = dst_in + row * stride;
		for (int col = 0; col < char_w; col++, fnt++, msk++, dst += 3) {
			if (*msk == 0)
				continue;
			if (pal) {
				uint8_t alpha = (min(*msk, 15) * 16) - 8;
				uint8_t *c = pal + *fnt * 3;
				alpha_blend_rgb_bgr(dst, c, alpha);
			} else if (*msk > 15) {
				dst[0] = *fnt;
				dst[1] = *fnt;
				dst[2] = *fnt;
			} else {
				uint8_t alpha = (min(*msk, 15) * 16) - 8;
				alpha_blend_rgb_mono(dst, *fnt, alpha);
			}
		}
	}
}

/*
 * "Redscale" rendering mode. This mode is like the "merged" mode, except that only the
 * red channel is blended. The green and blue channels are set to zero whenever the
 * mask is non-zero.
 */
static void render_char_redscale(uint8_t *dst_in, uint8_t *fnt_in, uint8_t *msk_in,
		uint8_t *pal, int char_w, int char_h, int stride)
{
	for (int row = 0; row < char_h; row++) {
		uint8_t *fnt = fnt_in + char_w * row;
		uint8_t *msk = msk_in + char_w * row;
		uint8_t *dst = dst_in + row * stride;
		for (int col = 0; col < char_w; col++, fnt++, msk++, dst += 3) {
			if (*msk == 0)
				continue;
			if (*msk > 15) {
				dst[0] = *fnt;
			} else {
				uint8_t alpha = (min(*msk, 15) * 16) - 8;
				alpha_blend_rgb_mono(dst, *fnt, alpha);
			}
			dst[1] = 0;
			dst[2] = 0;
		}
	}
}

/*
 * In this rendering mode, the greyscale color data is written at the text cursor, and
 * the mask data is written 256 lines below the cursor. Merging the two is a separate
 * operation.
 */
static void render_char_separate(uint8_t *dst_in, uint8_t *fnt_in, uint8_t *msk_in,
		uint8_t *pal, int char_w, int char_h, int stride)
{
	for (int row = 0; row < char_h; row++) {
		uint8_t *fnt = fnt_in + char_w * row;
		uint8_t *msk = msk_in + char_w * row;
		uint8_t *fnt_dst = dst_in + row * stride;
		uint8_t *msk_dst = dst_in + (row + 256) * stride;
		for (int col = 0; col < char_w; col++, fnt++, msk++, fnt_dst += 3, msk_dst += 3) {
			if (*fnt) {
				fnt_dst[0] = *fnt;
				fnt_dst[1] = *fnt;
				fnt_dst[2] = *fnt;
			}
			if (*msk) {
				msk_dst[0] = *msk;
				msk_dst[1] = *msk;
				msk_dst[2] = *msk;
			}
		}
	}
}

struct render_text_params {
	int char_w, char_h;
	unsigned surface;
	bool separate;
	void (*render_char)(uint8_t*,uint8_t*,uint8_t*,uint8_t*,int,int,int);
	uint8_t *font_tbl;
	size_t font_tbl_max;
	uint8_t *font_msk;
	size_t font_msk_max;
	uint8_t *font_fnt;
	size_t font_fnt_max;
	uint8_t *font_pal;
};

/*
 * Render a string according to the given parameters.
 */
static void render_text(const char *txt, struct render_text_params *p)
{
	const uint16_t start_x = mem_get_sysvar16(mes_sysvar16_text_start_x);
	const uint16_t end_x = mem_get_sysvar16(mes_sysvar16_text_end_x);
	const uint16_t char_space = mem_get_sysvar16(mes_sysvar16_char_space);
	const uint16_t line_space = mem_get_sysvar16(mes_sysvar16_line_space);
	uint16_t x = mem_get_sysvar16(mes_sysvar16_text_cursor_x);
	uint16_t y = mem_get_sysvar16(mes_sysvar16_text_cursor_y);

	SDL_Surface *surf = gfx_get_surface(p->surface);
	if (!surf || !surf->pixels || !p->font_tbl || !p->font_msk || !p->font_fnt)
		return;
	if (SDL_MUSTLOCK(surf)) {
		if (SDL_LockSurface(surf) < 0) {
			WARNING("SDL_LockSurface: %s", SDL_GetError());
			return;
		}
	}

	size_t char_bytes = (size_t)p->char_w * (size_t)p->char_h;
	bool last_char_is_close = false;
	for (; txt[0] && txt[1]; txt += 2) {
		// get index of char in font data
		uint16_t char_code = le_get16((uint8_t*)txt, 0);
		int char_i = get_char_index(char_code, p->font_tbl, p->font_tbl_max);
		if (char_i < 0) {
			WARNING("Invalid character: %04x", char_code);
			continue;
		}
		if (char_bytes == 0
				|| (size_t)char_i >= p->font_msk_max / char_bytes
				|| (size_t)char_i >= p->font_fnt_max / char_bytes) {
			WARNING("Font glyph index %d out of bounds", char_i);
			continue;
		}
		size_t glyph_off = (size_t)char_i * char_bytes;

		// opener at end of line: drop to next line
		if (x + char_space > end_x && char_is_opener(txt)) {
			y += line_space;
			x = start_x;
		}

		// closer at start of line: go to last column of previous line
		// (game allows some extra space for this)
		if (x == start_x && !last_char_is_close && char_is_closer(txt)) {
			if (y >= line_space)
				y -= line_space;
			else
				y = 0;
			x = end_x;
			last_char_is_close = true;
		} else {
			last_char_is_close = false;
		}

		int max_y = p->separate ? (int)y + 256 + p->char_h : (int)y + p->char_h;
		if ((int)x + p->char_w <= surf->w && max_y <= surf->h) {
			uint8_t *char_msk = p->font_msk + glyph_off;
			uint8_t *char_fnt = p->font_fnt + glyph_off;
			uint8_t *dst = (uint8_t*)surf->pixels + (size_t)y * surf->pitch + (size_t)x * 3;
			p->render_char(dst, char_fnt, char_msk, p->font_pal, p->char_w, p->char_h, surf->pitch);
		}

		x += char_space;
		if (x + char_space > end_x) {
			y += line_space;
			x = start_x;
		}
	}

	mem_set_sysvar16(mes_sysvar16_text_cursor_x, x);
	mem_set_sysvar16(mes_sysvar16_text_cursor_y, y);

	if (SDL_MUSTLOCK(surf))
		SDL_UnlockSurface(surf);

	gfx_whole_surface_dirty(p->surface);
}

/*
 * Render a string using one of the SELECT fonts.
 */
static void render_text_select(const char *txt)
{
	int sel = mem_get_var4(2002);
	if (sel < 1 || sel > 3) {
		WARNING("Invalid SELECT font index: %d", sel);
		return;
	}
	uint32_t tbl_off = mem_get_var32(3);
	uint32_t pal_off = mem_get_var32(4 + (sel - 1) * 3);
	uint32_t msk_off = mem_get_var32(5 + (sel - 1) * 3);
	uint32_t fnt_off = mem_get_var32(6 + (sel - 1) * 3);
	if (!tbl_off || !msk_off || !fnt_off || !pal_off
			|| tbl_off >= MEMORY_FILE_DATA_SIZE
			|| msk_off >= MEMORY_FILE_DATA_SIZE
			|| fnt_off >= MEMORY_FILE_DATA_SIZE
			|| pal_off > MEMORY_FILE_DATA_SIZE - 256 * 3) {
		vm_draw_text(txt, 1);
		return;
	}
	struct render_text_params p = {
		.char_w = sel == 2 ? 49 : 47,
		.char_h = sel == 2 ? 49 : 47,
		.surface = mem_get_sysvar16(mes_sysvar16_dst_surface),
		.separate = false,
		.render_char = render_char_merged,
		.font_tbl = memory.file_data + tbl_off,
		.font_tbl_max = MEMORY_FILE_DATA_SIZE - tbl_off,
		.font_msk = memory.file_data + msk_off,
		.font_msk_max = MEMORY_FILE_DATA_SIZE - msk_off,
		.font_fnt = memory.file_data + fnt_off,
		.font_fnt_max = MEMORY_FILE_DATA_SIZE - fnt_off,
		.font_pal = memory.file_data + pal_off,
	};
	render_text(txt, &p);
}

/*
 * Render TTF text into surface 7 using Ai Shimai's separate color/mask layout:
 * color at (x, y) and mask at (x, y + 256), so System.function[22].function[1]
 * (update_text) composites non-CP932 (Chinese GBK/UTF-8) text cleanly onto
 * overlay 0.
 */
static void render_text_ttf_separate(const char *txt, bool redscale)
{
	const uint16_t start_x = mem_get_sysvar16(mes_sysvar16_text_start_x);
	const uint16_t end_x = mem_get_sysvar16(mes_sysvar16_text_end_x);
	const uint16_t char_space = mem_get_sysvar16(mes_sysvar16_char_space);
	const uint16_t line_space = mem_get_sysvar16(mes_sysvar16_line_space);
	uint16_t x = mem_get_sysvar16(mes_sysvar16_text_cursor_x);
	uint16_t y = mem_get_sysvar16(mes_sysvar16_text_cursor_y);

	SDL_Surface *surf = gfx_get_surface(7);
	if (!surf)
		return;

	uint32_t saved_bg, saved_fg;
	gfx_text_get_colors(&saved_bg, &saved_fg);
	unsigned saved_size = gfx.text.size;
	int saved_weight = (mes_sysvar16_font_weight != MES_CODE_INVALID)
			? mem_get_sysvar16(mes_sysvar16_font_weight) : 0;
	int target_size = (int)saved_size;
	if (char_space >= 20 && char_space <= 36 && target_size < 20)
		target_size = min((int)char_space - 2, 26);
	if (target_size != (int)saved_size)
		gfx_text_set_size(target_size, saved_weight);

	uint32_t color_fg = redscale ? 0x0000ff : 0xffffff;
	bool last_char_is_close = false;
	while (*txt) {
		int ch = 0;
		bool zenkaku = SJIS_2BYTE(*txt);
		uint16_t this_char_space = zenkaku ? char_space : (char_space / 2);
		uint16_t this_x = x;

		if (x + (zenkaku ? char_space : this_char_space) > end_x) {
			x = start_x;
			y += line_space;
		}
		if (x + this_char_space * 2 > end_x && char_is_opener(txt)) {
			x = start_x;
			y += line_space;
		}
		if (x == start_x && !last_char_is_close && char_is_closer(txt) && y >= line_space) {
			x = this_x;
			y -= line_space;
			last_char_is_close = true;
		} else {
			last_char_is_close = false;
		}

		const char *next = sjis_char2unicode(txt, &ch);
		if (next == txt)
			break;
		txt = next;

		if (ch > 0 && ch != ' ' && ch != 0x3000) {
			gfx_text_set_colors(0x000000, color_fg);
			gfx_text_draw_glyph(x, y, 7, (uint32_t)ch);
			if ((int)y + 256 < surf->h) {
				// Mask value 16 maps 0..255 alpha to 0..16, matching FONT.MSK
				gfx_text_set_colors(0x101010, 0x101010);
				gfx_text_draw_glyph(x, y + 256, 7, (uint32_t)ch);
			}
		}

		x += this_char_space;
	}

	gfx_text_set_colors(saved_bg, saved_fg);
	if (target_size != (int)saved_size)
		gfx_text_set_size(saved_size, saved_weight);

	mem_set_sysvar16(mes_sysvar16_text_cursor_x, x);
	mem_set_sysvar16(mes_sysvar16_text_cursor_y, y);
	gfx_whole_surface_dirty(7);
}

/*
 * Custom TXT function.
 */
static void ai_shimai_TXT(const char *txt)
{
	if (ai5_target_game != GAME_AI_SHIMAI) {
		vm_draw_text(txt, 1);
		return;
	}
	if (ai5_encoding_effective() != AI5_ENC_CP932) {
		int font_sel = mem_get_var4(2002);
		bool render_merged = mem_get_var4(2017) != 0;
		bool render_redscale = mem_get_var4(2018) != 0;
		if (font_sel == 0 && !render_merged) {
			render_text_ttf_separate(txt, render_redscale);
			return;
		}
		uint32_t saved_bg, saved_fg;
		gfx_text_get_colors(&saved_bg, &saved_fg);
		unsigned saved_size = gfx.text.size;
		int saved_weight = (mes_sysvar16_font_weight != MES_CODE_INVALID)
				? mem_get_sysvar16(mes_sysvar16_font_weight) : 0;
		int target_size = (int)saved_size;
		uint16_t char_space = mem_get_sysvar16(mes_sysvar16_char_space);
		if (font_sel >= 1 && font_sel <= 3 && char_space >= 24 && target_size < (int)char_space - 4)
			target_size = min((int)char_space - 4, 40);
		else if (font_sel == 0 && char_space >= 20 && char_space <= 36 && target_size < 20)
			target_size = min((int)char_space - 2, 26);
		if (target_size != (int)saved_size)
			gfx_text_set_size(target_size, saved_weight);
		if (font_sel == 0 && render_redscale)
			gfx_text_set_colors(saved_bg, 0x0000ff);
		vm_draw_text(txt, 1);
		if (font_sel == 0 && render_redscale)
			gfx_text_set_colors(saved_bg, saved_fg);
		if (target_size != (int)saved_size)
			gfx_text_set_size(saved_size, saved_weight);
		return;
	}
	if (mem_get_var4(2002) != 0) {
		if (mem_get_var4(2002) < 4)
			render_text_select(txt);
		else {
			vm_draw_text(txt, 1);
		}
		return;
	}

	uint32_t tbl_off = mem_get_var32(0);
	uint32_t msk_off = mem_get_var32(1);
	uint32_t fnt_off = mem_get_var32(2);
	if (!tbl_off || !msk_off || !fnt_off
			|| tbl_off >= MEMORY_FILE_DATA_SIZE
			|| msk_off >= MEMORY_FILE_DATA_SIZE
			|| fnt_off >= MEMORY_FILE_DATA_SIZE) {
		vm_draw_text(txt, 1);
		return;
	}

	bool render_merged = mem_get_var4(2017) != 0;
	bool render_redscale = mem_get_var4(2018) != 0;
	struct render_text_params p = {
		.char_w = 28,
		.char_h = 28,
		.surface = render_merged ? mem_get_sysvar16(mes_sysvar16_dst_surface) : 7,
		.separate = !render_redscale && !render_merged,
		.render_char = render_redscale ? render_char_redscale :
				render_merged ? render_char_merged :
				render_char_separate,
		.font_tbl = memory.file_data + tbl_off,
		.font_tbl_max = MEMORY_FILE_DATA_SIZE - tbl_off,
		.font_msk = memory.file_data + msk_off,
		.font_msk_max = MEMORY_FILE_DATA_SIZE - msk_off,
		.font_fnt = memory.file_data + fnt_off,
		.font_fnt_max = MEMORY_FILE_DATA_SIZE - fnt_off,
		.font_pal = NULL,
	};
	render_text(txt, &p);
}

static void ai_shimai_cursor(struct param_list *params)
{
	static unsigned cursor1_frame_time[4] = { 200, 200, 200, 500 };
	switch (vm_expr_param(params, 0)) {
	case 0: cursor_show(); break;
	case 1: cursor_hide(); break;
	case 2: sys_cursor_save_pos(params); break;
	case 3: cursor_set_pos(vm_expr_param(params, 1), vm_expr_param(params, 2)); break;
	case 4:
		switch (vm_expr_param(params, 1)) {
		case 0: cursor_unload(); break;
		case 1: cursor_load(0, 4, cursor1_frame_time); break;
		case 2: cursor_load(4, 2, NULL); break;
		default: WARNING("Invalid cursor number: %u", vm_expr_param(params, 1));
		}
		break;
	case 5: cursor_set_direction(CURSOR_DIR_NONE); break;
	case 6:
		mem_set_var32(18, cursor_get_direction());
		cursor_set_direction(CURSOR_DIR_NONE);
		break;
	default: WARNING("System.Cursor.function[%u] not implemented",
				 params->params[0].val);
	}
}

static unsigned vm_anim_param(struct param_list *params, unsigned i)
{
	unsigned a = vm_expr_param(params, i);
	unsigned b = vm_expr_param(params, i+1);
	if (a >= ANIM_MAX_STREAMS / 10 || b >= 10) {
		WARNING("Invalid animation stream index: %u:%u", a, b);
		return ANIM_MAX_STREAMS;
	}
	unsigned stream = a * 10 + b;
	if (stream >= ANIM_MAX_STREAMS) {
		WARNING("Invalid animation stream index: %u:%u", a, b);
		return ANIM_MAX_STREAMS;
	}
	return stream;
}

static void ai_shimai_anim(struct param_list *params)
{
	unsigned s;
	switch (vm_expr_param(params, 0)) {
	case 0:
		s = vm_anim_param(params, 1);
		if (s < ANIM_MAX_STREAMS)
			anim_init_stream(s, s);
		break;
	case 1:
		s = vm_anim_param(params, 1);
		if (s < ANIM_MAX_STREAMS)
			anim_start(s);
		break;
	case 2:
		s = vm_anim_param(params, 1);
		if (s < ANIM_MAX_STREAMS)
			anim_stop(s);
		break;
	case 3:
		s = vm_anim_param(params, 1);
		if (s < ANIM_MAX_STREAMS)
			anim_halt(s);
		break;
	case 4:
		s = vm_anim_param(params, 1);
		if (s < ANIM_MAX_STREAMS)
			anim_wait(s);
		break;
	case 5: anim_stop_all(); break;
	case 6: anim_halt_all(); break;
	case 7: anim_reset_all(); break;
	case 8: anim_unpause_all(); break;
	case 9:
		s = vm_anim_param(params, 1);
		if (s < ANIM_MAX_STREAMS)
			anim_init_stream_from(s, s, mem_get_var32(2));
		break;
	case 10:
		s = vm_anim_param(params, 1);
		if (s < ANIM_MAX_STREAMS)
			anim_init_stream_from(s, s, vm_expr_param(params, 3));
		break;
	case 12:
		s = vm_anim_param(params, 1);
		mem_set_var16(18, s < ANIM_MAX_STREAMS ? !anim_stream_running(s) : 1);
		break;
	case 13:
		mem_set_var16(18, anim_running());
		break;
	default: WARNING("System.Anim.function[%u] not implemented",
				 params->params[0].val);
	}
}

static void ai_shimai_resume_load(const char *save_name)
{
	if (!savedata_exists(save_name)) {
		WARNING("Resume load failed: save file \"%s\" does not exist",
				save_name ? save_name : "");
		return;
	}
	uint8_t slot_buf[MEM16_SIZE] = {0};
	if (!savedata_read(save_name, slot_buf, 0, MEM16_SIZE)) {
		WARNING("Resume load failed to read \"%s\"", save_name);
		return;
	}
	slot_buf[MES_NAME_SIZE - 1] = '\0';
	if (slot_buf[0] == '\0' || !asset_mes_exists((const char *)slot_buf)) {
		WARNING("Save file \"%s\" has invalid MES name \"%s\"; ignoring resume load",
				save_name, (const char *)slot_buf);
		return;
	}

	memcpy(memory_raw, slot_buf, MEM16_SIZE);

	uint8_t flag_buf[VAR4_OFF + VAR4_SIZE] = {0};
	if (savedata_exists("FLAG00") && savedata_read("FLAG00", flag_buf, VAR4_OFF, VAR4_SIZE)) {
		uint8_t *var4 = flag_buf + VAR4_OFF;
		uint8_t *mem_var4 = memory_raw + VAR4_OFF;
		memcpy(mem_var4 + 700, var4 + 700, 181);
		memcpy(mem_var4 + 1065, var4 + 1065, 735);
		mem_var4[2005] = var4[2005];
		mem_var4[2009] = var4[2009];
	}

	vm_reset_transient_state_for_load();
	ai_shimai_mem_restore();
	vm_load_mes(mem_mes_name());
	vm_flag_on(FLAG_RETURN);
}

static void ai_shimai_load_extra_var32(const char *save_name)
{
	// sysvar32[12] -> sysvar32[61]
	savedata_read(save_name, memory_raw, SYSVAR32_OFF + (12 * 4), 50 * 4);
}

static void ai_shimai_save_extra_var32(const char *save_name)
{
	// sysvar32[12] -> sysvar32[61]
	savedata_write(save_name, memory_raw, SYSVAR32_OFF + (12 * 4), 50 * 4);
}

static void ai_shimai_load_heap(const char *save_name, int start, int count)
{
	if (count <= 0 || start < 0 || start > HEAP_SIZE || count > HEAP_SIZE - start) {
		WARNING("Invalid heap load: %d+%d", start, count);
		return;
	}
	savedata_read(save_name, memory_raw, HEAP_OFF + start, count);
}

static void ai_shimai_save_heap(const char *save_name, int start, int count)
{
	if (count <= 0 || start < 0 || start > HEAP_SIZE || count > HEAP_SIZE - start) {
		WARNING("Invalid heap save: %d+%d", start, count);
		return;
	}
	savedata_write(save_name, memory_raw, HEAP_OFF + start, count);
}

static void ai_shimai_savedata(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: ai_shimai_resume_load(sys_save_name(params)); break;
	case 1: savedata_resume_save(sys_save_name(params)); break;
	case 2: savedata_load_var4_restore(sys_save_name(params)); break;
	case 3: savedata_save_union_var4(sys_save_name(params)); break;
	case 4: ai_shimai_load_extra_var32(sys_save_name(params)); break;
	case 5: ai_shimai_save_extra_var32(sys_save_name(params)); break;
	case 6: memset(memory_raw + VAR4_OFF, 0, VAR4_SIZE); break;
	case 7: ai_shimai_load_heap(sys_save_name(params), vm_expr_param(params, 2),
				vm_expr_param(params, 3)); break;
	case 8: ai_shimai_save_heap(sys_save_name(params), vm_expr_param(params, 2),
				vm_expr_param(params, 3)); break;
	default: WARNING("System.SaveData.function[%u] not implemented",
				 params->params[0].val);
	}
}

static bool audio_have_next = false;
static char audio_next_bgm[128] = {0};

static void ai_shimai_audio(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: audio_bgm_play(vm_string_param(params, 1), true); break;
	case 1: audio_stop(AUDIO_CH_BGM); break;
	case 2: audio_fade(AUDIO_CH_BGM, AUDIO_VOLUME_MIN, 3000, true, false); break;
	case 3: audio_fade(AUDIO_CH_BGM, AUDIO_VOLUME_MIN, 3000, true, true); break;
	case 4:
		snprintf(audio_next_bgm, sizeof(audio_next_bgm), "%s", vm_string_param(params, 1));
		audio_have_next = true;
		break;
	case 5:
		if (audio_have_next) {
			audio_bgm_play(audio_next_bgm, true);
			audio_have_next = false;
		}
		break;
	case 6: audio_se_play(vm_string_param(params, 1), vm_expr_param(params, 2)); break;
	case 7: audio_se_stop(vm_expr_param(params, 1)); break;
	case 8: audio_se_fade(AUDIO_VOLUME_MIN, 3000, true, false, vm_expr_param(params, 1)); break;
	case 9: audio_se_fade(AUDIO_VOLUME_MIN, 3000, true, true, vm_expr_param(params, 1)); break;
	default: WARNING("System.Audio.function[%u] not implemented",
				 params->params[0].val);
	}
}

static char prepared_voice[STRING_PARAM_SIZE] = {0};
static bool have_prepared_voice = false;

static void ai_shimai_voice(struct param_list *params)
{
	if (params->nr_params > 2 && vm_expr_param(params, 2) != 0) {
		switch (vm_expr_param(params, 0)) {
		case 0:
			if (vm_flag_is_on(FLAG_VOICE_ENABLE))
				audio_voicesub_play(vm_string_param(params, 1));
			break;
		case 1: audio_voicesub_stop(); break;
		case 5: mem_set_var32(18, audio_voicesub_is_playing()); break;
		default: WARNING("System.Voice(sub).function[%u] not implemented",
					 params->params[0].val);
		}
		return;
	}
	switch (vm_expr_param(params, 0)) {
	case 0:
		if (vm_flag_is_on(FLAG_VOICE_ENABLE))
			audio_voice_play(vm_string_param(params, 1), 0);
		break;
	case 1: audio_stop(AUDIO_CH_VOICE0); break;
	//case 2: audio_voice_play_sync(vm_string_param(params, 1)); break;
	case 3:
		if (vm_flag_is_on(FLAG_LOG))
			backlog_set_has_voice();
		snprintf(prepared_voice, sizeof(prepared_voice), "%s", vm_string_param(params, 1));
		have_prepared_voice = true;
		break;
	case 4:
		if (vm_flag_is_on(FLAG_LOG))
			backlog_set_has_voice();
		if (have_prepared_voice) {
			if (vm_flag_is_on(FLAG_VOICE_ENABLE))
				audio_voice_play(prepared_voice, 0);
			have_prepared_voice = false;
			mem_set_var32(18, 1);
		} else {
			mem_set_var32(18, 0);
		}
		break;
	case 5:
		mem_set_var32(18, audio_is_playing(AUDIO_CH_VOICE0));
		break;
	default: WARNING("System.Voice.function[%u] not implemented",
				 params->params[0].val);
	}
}

static void ai_shimai_display(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0:
		if (params->nr_params > 1) {
			gfx_display_hide(vm_expr_param(params, 1));
		} else {
			gfx_display_unhide();
		}
		break;
	case 1:
		if (params->nr_params > 1) {
			gfx_display_fade_out(vm_expr_param(params, 1), 250);
		} else {
			gfx_display_fade_in(250);
		}
		break;
	default: WARNING("System.Display.function[%u] not implemented",
				 params->params[0].val);
	}
}

static void ai_shimai_graphics(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: sys_graphics_copy(params); break;
	case 1: sys_graphics_copy_masked24(params); break;
	case 2: sys_graphics_fill_bg(params); break;
	case 4: sys_graphics_swap_bg_fg(params); break;
	case 6: {
		vm_timer_t timer = vm_timer_create();
		sys_graphics_blend(params);
		// XXX: The game calls this function in a loop to implement a
		//      crossfade effect. We throttle it here so that the
		//      effect is visible on modern systems.
		if (!input_down(INPUT_CTRL))
			vm_timer_tick(&timer, config.transition_speed * 16);
		break;
	}
	case 7: sys_graphics_blend_masked(params); break;
	default: WARNING("System.Graphics.function[%u] not implemented",
				 params->params[0].val);
	}
}

static void ai_shimai_get_time(struct param_list *params)
{
	time_t t = time(NULL);
	struct tm *tm = localtime(&t);
	if (!tm)
		return;
	mem_set_var16(0, tm->tm_year + 1900);
	mem_set_var16(1, tm->tm_mon + 1);
	mem_set_var16(2, tm->tm_wday);
	mem_set_var16(3, tm->tm_mday);
	mem_set_var16(4, tm->tm_hour);
	mem_set_var16(5, tm->tm_min);
	mem_set_var16(6, min(tm->tm_sec, 59));
}

static void ai_shimai_backlog(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: backlog_clear(); break;
	case 1: backlog_prepare(); break;
	case 2: backlog_commit(); break;
	case 3: mem_set_var32(18, backlog_count()); break;
	case 4: mem_set_var32(18, backlog_get_pointer(vm_expr_param(params, 1))); break;
	case 5: mem_set_var16(18, backlog_has_voice(vm_expr_param(params, 1))); break;
	default: WARNING("System.Backlog.function[%u] not implemented",
				 params->params[0].val);
	}
}

static void update_text(struct param_list *params)
{
	if (mem_get_var4(2001) != 1)
		return;

	SDL_Surface *src = gfx_get_surface(7);
	SDL_Surface *dst = gfx_get_overlay(0);
	if (!src || !dst || src->w < 640 || src->h < 384 || dst->w < 640 || dst->h < 464)
		return;

	// clear overlay (must be done before locking dst)
	SDL_Rect r = { 0, 336, 640, 128 };
	if (SDL_FillRect(dst, &r, SDL_MapRGBA(dst->format, 0, 0, 0, 0)) < 0) {
		WARNING("SDL_FillRect: %s", SDL_GetError());
		return;
	}

	if (SDL_MUSTLOCK(src)) {
		if (SDL_LockSurface(src) < 0) {
			WARNING("SDL_LockSurface: %s", SDL_GetError());
			return;
		}
	}
	if (SDL_MUSTLOCK(dst)) {
		if (SDL_LockSurface(dst) < 0) {
			WARNING("SDL_LockSurface: %s", SDL_GetError());
			if (SDL_MUSTLOCK(src))
				SDL_UnlockSurface(src);
			return;
		}
	}

	// merge color/mask from surface 7 and write to overlay surface
	// color data is at (0,   0) -> (640, 128) on surface 7
	// mask data is at  (0, 256) -> (640, 384) on surface 7
	// destination is   (0, 336) -> (640, 464) on overlay
	for (int row = 0; row < 128; row++) {
		uint8_t *fnt = (uint8_t*)src->pixels + row * src->pitch;
		uint8_t *msk = (uint8_t*)src->pixels + (row + 256) * src->pitch;
		uint8_t *p = (uint8_t*)dst->pixels + (row + 336) * dst->pitch;
		for (int col = 0; col < 640; col++, fnt += 3, msk += 3, p += 4) {
			// XXX: only blue channel matters for mask
			if (msk[2] == 0)
				continue;
			// ???: do all channels get copied here?
			p[0] = fnt[0];
			p[1] = fnt[1];
			p[2] = fnt[2];
			if (msk[2] > 15) {
				p[3] = 255;
			} else {
				p[3] = msk[2] * 16 - 8;
			}
		}
	}

	if (SDL_MUSTLOCK(src))
		SDL_UnlockSurface(src);
	if (SDL_MUSTLOCK(dst))
		SDL_UnlockSurface(dst);

	// TODO: mark (x,y,w,h) as dirty
	//int x = vm_expr_param(params, 2);
	//int y = vm_expr_param(params, 3);
	//int w = vm_expr_param(params, 4);
	//int h = vm_expr_param(params, 5);
	gfx_screen_dirty();
}

static void clear_text(struct param_list *params)
{
	SDL_Surface *dst = gfx_get_overlay(0);
	if (!dst)
		return;
	SDL_Rect r = { 0, 336, 640, 128 };
	if (SDL_FillRect(dst, &r, SDL_MapRGBA(dst->format, 0, 0, 0, 0)) < 0) {
		WARNING("SDL_FillRect: %s", SDL_GetError());
		return;
	}

	// TODO: mark (x,y,w,h) as dirty
	//int x = vm_expr_param(params, 2);
	//int y = vm_expr_param(params, 3);
	//int w = vm_expr_param(params, 4);
	//int h = vm_expr_param(params, 5);
	gfx_screen_dirty();
}

static void sys_22(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 1:  update_text(params); break;
	case 2:  clear_text(params); break;
	default: WARNING("System.function[22].function[%u] not implemented",
				 params->params[0].val);
	}
}

#define IME_BUF_LEN 1024
static uint8_t ime_buf[IME_BUF_LEN] = {0};
static unsigned ime_cursor_pos = 0;
static bool ime_cursor_inside = false;
static bool ime_enabled = false;
static bool ime_composition_started = false;
static bool ime_composition_finished = false;
// text committed without a composition (hardware keyboard, no IME)
static bool ime_commit_pending = false;
// directly committed text the script has not read yet; the scripts close and
// reopen the IME after every read, so text typed in between is carried over
static char ime_unread[256] = {0};
static uint32_t ime_disable_ticks = 0;
#define IME_CARRY_MS 1000

/* Yukinojou UTIL[80]/UTIL[81]: 3-surface per-scanline gradient blend (Ai5win.exe 0x4179f0 / 0x417b50) */
static struct {
	int src_x, src_y;
	unsigned src_i;
	int bg_x, bg_y;
	unsigned bg_i;
	int dst_x, dst_y;
	unsigned dst_i;
	int w, h;
	bool active;
} yukino_grad;

#if 0
#define IME_LOG(...) NOTICE(__VA_ARGS__)
#else
#define IME_LOG(...)
#endif

static void ime_reset(void)
{
	ime_composition_started = false;
	ime_composition_finished = false;
	ime_commit_pending = false;
	ime_cursor_pos = 0;
	ime_cursor_inside = false;
}

static void ime_direct_commit(const char *utf8);

static void ime_enable(void)
{
	IME_LOG("ime_enable()");
	ime_reset();
	ime_enabled = true;
	memset(ime_buf, 0, sizeof(ime_buf));
	if (ime_unread[0] && SDL_GetTicks() - ime_disable_ticks < IME_CARRY_MS)
		ime_direct_commit(ime_unread);
	else
		ime_unread[0] = '\0';
#ifdef AI5_EMBEDDED
	// keep text events for hardware keyboards, but no soft keyboard over the kana grid
	SDL_SetHint(SDL_HINT_ENABLE_SCREEN_KEYBOARD, "0");
	SDL_StartTextInput();
	SDL_ResetHint(SDL_HINT_ENABLE_SCREEN_KEYBOARD);
#else
	SDL_StartTextInput();
#endif
}

static void ime_disable(void)
{
	IME_LOG("ime_disable()");
#ifndef AI5_EMBEDDED
	// Embedded platforms deliver text asynchronously; stopping here
	// would drop keys typed while the scripts briefly reopen the IME
	SDL_StopTextInput();
#endif
	ime_reset();
	ime_enabled = false;
	ime_disable_ticks = SDL_GetTicks();
}

static inline bool ime_is_sjis_lead(uint8_t b)
{
	return (b >= 0x81 && b <= 0x9F) || (b >= 0xE0 && b <= 0xFC);
}

static inline bool ime_is_gbk_lead(uint8_t b)
{
	return b >= 0x81 && b <= 0xFE;
}

/*
 * Calculate the byte-offset for a (character-indexed) cursor position
 * in a string encoded in the active encoding.
 */
static unsigned calc_cursor_pos(const char *str, unsigned cursor, enum ai5_encoding enc)
{
	unsigned len = 0;
	const uint8_t *p = (const uint8_t *)str;
	for (unsigned i = 0; i < cursor && *p; i++) {
		if (enc == AI5_ENC_UTF8) {
			unsigned clen = 1;
			if ((*p & 0xE0) == 0xC0 && p[1])
				clen = 2;
			else if ((*p & 0xF0) == 0xE0 && p[1] && p[2])
				clen = 3;
			else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3])
				clen = 4;
			len += clen;
			p += clen;
		} else {
			bool is_2byte = (enc == AI5_ENC_CP936)
					? ime_is_gbk_lead(*p)
					: ime_is_sjis_lead(*p);
			if (is_2byte) {
				if (!p[1]) {
					len++;
					break;
				}
				len += 2;
				p += 2;
			} else {
				len++;
				p++;
			}
		}
	}
	return len;
}

static uint16_t hanzen_table[256] = {
	[' '] = 0x8140,
	['!'] = 0x8149, ['"'] = 0x8168, ['#'] = 0x8194, ['$'] = 0x8190,
	['%'] = 0x8193, ['&'] = 0x8195, ['\''] = 0x8166, ['('] = 0x8169,
	[')'] = 0x816a, ['*'] = 0x8196, ['+'] = 0x817b, [','] = 0x8143,
	['-'] = 0x817c, ['.'] = 0x8144, ['/'] = 0x815e,
	['0'] = 0x824f, ['1'] = 0x8250, ['2'] = 0x8251, ['3'] = 0x8252,
	['4'] = 0x8253, ['5'] = 0x8254, ['6'] = 0x8255, ['7'] = 0x8256,
	['8'] = 0x8257, ['9'] = 0x8258,
	[':'] = 0x8146, [';'] = 0x8147, ['='] = 0x8181, ['?'] = 0x8148,
	['@'] = 0x8197, ['_'] = 0x8151,
	['a'] = 0x8281, ['A'] = 0x8260,
	['b'] = 0x8282, ['B'] = 0x8261,
	['c'] = 0x8283, ['C'] = 0x8262,
	['d'] = 0x8284, ['D'] = 0x8263,
	['e'] = 0x8285, ['E'] = 0x8264,
	['f'] = 0x8286, ['F'] = 0x8265,
	['g'] = 0x8287, ['G'] = 0x8266,
	['h'] = 0x8288, ['H'] = 0x8267,
	['i'] = 0x8289, ['I'] = 0x8268,
	['j'] = 0x828a, ['J'] = 0x8269,
	['k'] = 0x828b, ['K'] = 0x826a,
	['l'] = 0x828c, ['L'] = 0x826b,
	['m'] = 0x828d, ['M'] = 0x826c,
	['n'] = 0x828e, ['N'] = 0x826d,
	['o'] = 0x828f, ['O'] = 0x826e,
	['p'] = 0x8290, ['P'] = 0x826f,
	['q'] = 0x8291, ['Q'] = 0x8270,
	['r'] = 0x8292, ['R'] = 0x8271,
	['s'] = 0x8293, ['S'] = 0x8272,
	['t'] = 0x8294, ['T'] = 0x8273,
	['u'] = 0x8295, ['U'] = 0x8274,
	['v'] = 0x8296, ['V'] = 0x8275,
	['w'] = 0x8297, ['W'] = 0x8276,
	['x'] = 0x8298, ['X'] = 0x8277,
	['y'] = 0x8299, ['Y'] = 0x8278,
	['z'] = 0x829a, ['Z'] = 0x8279,
	[0xa1] = 0x8142,
	[0xa2] = 0x8175,
	[0xa3] = 0x8176,
	[0xa4] = 0x8141,
	[0xa5] = 0x8145,
	[0xa6] = 0x8392,
	[0xa7] = 0x8340,
	[0xa8] = 0x8342,
	[0xa9] = 0x8344,
	[0xaa] = 0x8346,
	[0xab] = 0x8348,
	[0xac] = 0x8383,
	[0xad] = 0x8385,
	[0xae] = 0x8387,
	[0xaf] = 0x8362,
	[0xb0] = 0x815b,
	[0xb1] = 0x8341,
	[0xb2] = 0x8343,
	[0xb3] = 0x8345,
	[0xb4] = 0x8347,
	[0xb5] = 0x8349,
	[0xb6] = 0x834a,
	[0xb7] = 0x834c,
	[0xb8] = 0x834e,
	[0xb9] = 0x8350,
	[0xba] = 0x8352,
	[0xbb] = 0x8354,
	[0xbc] = 0x8356,
	[0xbd] = 0x8358,
	[0xbe] = 0x835a,
	[0xbf] = 0x835c,
	[0xc0] = 0x835e,
	[0xc1] = 0x8360,
	[0xc2] = 0x8363,
	[0xc3] = 0x8365,
	[0xc4] = 0x8367,
	[0xc5] = 0x8369,
	[0xc6] = 0x836a,
	[0xc7] = 0x836b,
	[0xc8] = 0x836c,
	[0xc9] = 0x836d,
	[0xca] = 0x836e,
	[0xcb] = 0x8371,
	[0xcc] = 0x8374,
	[0xcd] = 0x8377,
	[0xce] = 0x837a,
	[0xcf] = 0x837d,
	[0xd0] = 0x837e,
	[0xd1] = 0x8380,
	[0xd2] = 0x8381,
	[0xd3] = 0x8382,
	[0xd4] = 0x8384,
	[0xd5] = 0x8386,
	[0xd6] = 0x8388,
	[0xd7] = 0x8389,
	[0xd8] = 0x838a,
	[0xd9] = 0x838b,
	[0xda] = 0x838c,
	[0xdb] = 0x838d,
	[0xdc] = 0x838f,
	[0xdd] = 0x8393,
	[0xde] = 0x814a,
	[0xdf] = 0x814b,
};

/*
 * Convert hankaku characters to zenkaku in the active encoding.
 */
static string ime_convert_zenkaku_enc(string in, enum ai5_encoding enc)
{
	if (enc == AI5_ENC_UTF8) {
		string out = string_empty();
		const uint8_t *p = (const uint8_t *)in;
		while (*p) {
			uint8_t b = *p;
			if (b == ' ') {
				const uint8_t sp[3] = { 0xE3, 0x80, 0x80 };
				out = string_concat_len(out, sp, 3);
				p++;
			} else if (b >= 0x21 && b <= 0x7E) {
				uint32_t cp = 0xFF00u + (uint32_t)(b - 0x20u);
				uint8_t u[3] = {
					(uint8_t)(0xE0 | (cp >> 12)),
					(uint8_t)(0x80 | ((cp >> 6) & 0x3F)),
					(uint8_t)(0x80 | (cp & 0x3F)),
				};
				out = string_concat_len(out, u, 3);
				p++;
			} else if (b < 0x80) {
				out = string_concat_len(out, p, 1);
				p++;
			} else {
				unsigned clen = 1;
				if ((b & 0xE0) == 0xC0 && p[1])
					clen = 2;
				else if ((b & 0xF0) == 0xE0 && p[1] && p[2])
					clen = 3;
				else if ((b & 0xF8) == 0xF0 && p[1] && p[2] && p[3])
					clen = 4;
				out = string_concat_len(out, p, clen);
				p += clen;
			}
		}
		string_free(in);
		return out;
	}

	if (enc == AI5_ENC_CP936) {
		string out = string_empty();
		const uint8_t *p = (const uint8_t *)in;
		while (*p) {
			uint8_t b = *p;
			if (ime_is_gbk_lead(b)) {
				if (!p[1])
					break;
				out = string_concat_len(out, p, 2);
				p += 2;
			} else {
				uint8_t z[2];
				if (b == ' ') {
					z[0] = 0xA1;
					z[1] = 0xA1;
				} else if (b >= 0x21 && b <= 0x7E) {
					z[0] = 0xA3;
					z[1] = (uint8_t)(b + 0x80);
				} else {
					z[0] = 0xA3;
					z[1] = 0xBF;
				}
				out = string_concat_len(out, z, 2);
				p++;
			}
		}
		string_free(in);
		return out;
	}

	/* Shift-JIS (CP932) */
	string out = string_empty();
	const uint8_t *p = (const uint8_t *)in;
	while (*p) {
		uint8_t b = *p;
		if (ime_is_sjis_lead(b)) {
			if (!p[1])
				break;
			out = string_concat_len(out, p, 2);
			p += 2;
		} else {
			uint8_t z[2];
			uint16_t mapped = hanzen_table[b];
			if (mapped) {
				z[0] = (uint8_t)(mapped >> 8);
				z[1] = (uint8_t)(mapped & 0xff);
			} else {
				z[0] = 0x81;
				z[1] = 0x48;
			}
			out = string_concat_len(out, z, 2);
			p++;
		}
	}
	string_free(in);
	return out;
}

static unsigned mb_char_len(const uint8_t *s, size_t max_bytes,
		enum ai5_encoding enc, bool *incomplete)
{
	if (incomplete)
		*incomplete = false;
	if (!s || max_bytes == 0 || !s[0])
		return 0;
	uint8_t b0 = s[0];
	if (b0 < 0x80)
		return 1;
	if (enc == AI5_ENC_UTF8) {
		unsigned expected = 0;
		if ((b0 & 0xE0) == 0xC0)
			expected = 2;
		else if ((b0 & 0xF0) == 0xE0)
			expected = 3;
		else if ((b0 & 0xF8) == 0xF0)
			expected = 4;
		if (expected > 0) {
			if (max_bytes < expected) {
				if (incomplete)
					*incomplete = true;
				return 1;
			}
			for (unsigned k = 1; k < expected; k++) {
				if (!s[k]) {
					if (incomplete)
						*incomplete = true;
					return 1;
				}
				if ((s[k] & 0xC0) != 0x80)
					return 1;
			}
			return expected;
		}
		return 1;
	}
	bool is_lead = (enc == AI5_ENC_CP936)
			? ime_is_gbk_lead(b0)
			: ime_is_sjis_lead(b0);
	if (is_lead) {
		if (max_bytes < 2 || !s[1]) {
			if (incomplete)
				*incomplete = true;
			return 1;
		}
		return 2;
	}
	return 1;
}

static size_t mb_truncate_len(const uint8_t *s, size_t s_len, size_t max_len,
		enum ai5_encoding enc)
{
	size_t pos = 0;
	while (pos < s_len && pos < max_len && s[pos]) {
		bool incomplete = false;
		unsigned clen = mb_char_len(s + pos, s_len - pos, enc, &incomplete);
		if (incomplete || clen == 0 || pos + clen > max_len)
			break;
		pos += clen;
	}
	return pos;
}

static void _ime_set_text(string text)
{
	size_t slen = string_length(text);
	size_t len = mb_truncate_len((const uint8_t *)text, slen,
			(size_t)(IME_BUF_LEN - 2), ai5_encoding_effective());
	memcpy((char*)ime_buf, text, len);
	ime_buf[len] = '\0';
	ime_buf[len + 1] = '\0';
}

/*
 * Set the intermediate composition text.
 */
static void ime_set_text(const char *utf8, int cursor)
{
	enum ai5_encoding enc = ai5_encoding_effective();
	string text = (enc == AI5_ENC_UTF8) ? string_new(utf8) : utf8_cstring_to_sjis(utf8, 0);
	unsigned cpos = cursor > 0 ? (unsigned)cursor : 0;
	ime_cursor_pos = calc_cursor_pos(text, cpos, enc);
	ime_cursor_inside = text[ime_cursor_pos] != '\0';
	IME_LOG("ime_set_text(\"%s\", %u, %s)", text, ime_cursor_pos, ime_cursor_inside ? "true" : "false");
	_ime_set_text(text);
	string_free(text);
}

/*
 * Finalize the composition text.
 */
static void ime_commit_text(const char *utf8)
{
	enum ai5_encoding enc = ai5_encoding_effective();
	string raw = (enc == AI5_ENC_UTF8) ? string_new(utf8) : utf8_cstring_to_sjis(utf8, 0);
	string text = ime_convert_zenkaku_enc(raw, enc);
	ime_composition_started = false;
	ime_composition_finished = true;
	ime_cursor_pos = 0;
	ime_cursor_inside = false;
	IME_LOG("ime_commit_text(\"%s\")", text);
	_ime_set_text(text);
	string_free(text);
}

static void sys_ime_get_text(struct param_list *params)
{
	uint32_t out_off = vm_expr_param(params, 1);
	uint32_t out_len = vm_expr_param(params, 2);
	if ((size_t)out_off >= sizeof(struct memory)
			|| (size_t)out_len > sizeof(struct memory) - out_off
			|| 2 > sizeof(struct memory) - out_off - out_len) {
		WARNING("Invalid output buffer for System.IME.get_string");
		mem_set_var16(18, 0);
		mem_set_var32(18, 0);
		return;
	}
	uint8_t *out = memory_raw + out_off;
	if (!memchr(out, 0, (size_t)out_len + 2)) {
		WARNING("Output buffer is not null-terminated");
		out[out_len] = 0;
		out[out_len + 1] = 0;
	}

	int32_t ord = strcmp((char*)out, (char*)ime_buf);
	size_t ime_len = strlen((char*)ime_buf);
	size_t copy_len = mb_truncate_len(ime_buf, ime_len, (size_t)out_len,
			ai5_encoding_effective());
	memcpy(out, ime_buf, copy_len);
	out[copy_len] = 0;
	out[copy_len + 1] = 0;
	if (copy_len < IME_BUF_LEN)
		ime_buf[copy_len] = 0;
	if (copy_len + 1 < IME_BUF_LEN)
		ime_buf[copy_len + 1] = 0;
	if (ime_cursor_pos > copy_len)
		ime_cursor_pos = (unsigned)copy_len;

	mem_set_var16(18, copy_len);
	mem_set_var32(18, ord);

	if (ord)
		IME_LOG("ime_get_text(...) -> %s, %u, %d", (char*)out, (unsigned)copy_len, ord);
}

static void sys_ime_strcmp(struct param_list *params)
{
	char *str = mem_get_cstring(vm_expr_param(params, 1));
	if (!str) {
		WARNING("Invalid cstring parameter for System.IME.strcmp");
		mem_set_var16(18, 1);
		return;
	}
	mem_set_var16(18, strcmp(str, (char*)ime_buf));
	//IME_LOG("ime_strcmp(...) -> %u", mem_get_var16(18));
}

static void ai_shimai_ime(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: ime_enable(); break;
	case 1: ime_disable(); break;
	case 2: mem_set_var16(18, ime_composition_started); break;
	case 3: sys_ime_get_text(params); break;
	case 4: mem_set_var16(18, ime_cursor_inside); break; // ???
	case 5: mem_set_var16(18, ime_cursor_pos); break;
	case 6: sys_ime_strcmp(params); break;
	case 7:
		mem_set_var16(18, ime_composition_finished ? 2 : 0);
		// the text-reading loop checks this right after the start flag;
		// other callers poll only the start flag and must not consume it
		if (ime_commit_pending) {
			ime_commit_pending = false;
			ime_composition_started = false;
			ime_unread[0] = '\0';
		}
		break;
	default: WARNING("System.IME.function[%u] not implemented",
				 vm_expr_param(params, 0));
	}
}

static void util_shift_screen(struct param_list *params)
{
	int32_t x = vm_expr_param(params, 1);
	int32_t y = vm_expr_param(params, 2);

	vm_timer_t timer = vm_timer_create();
	if (gfx_render_begin()) {
		if (gfx.texture) {
			SDL_Rect src_r = { 0, 0, 640, 480 };
			SDL_Rect dst_r = { x, y, 640, 480 };
			if (SDL_RenderClear(gfx.renderer) < 0)
				WARNING("SDL_RenderClear: %s", SDL_GetError());
			else if (SDL_RenderCopy(gfx.renderer, gfx.texture, &src_r, &dst_r) < 0)
				WARNING("SDL_RenderCopy: %s", SDL_GetError());
			else
				SDL_RenderPresent(gfx.renderer);
		}
		gfx_render_end();
	}
	vm_timer_tick(&timer, 16);
}

static void util_copy_to_surface_7(struct param_list *params)
{
	// XXX: this is dead code...? Only used in MES.ARC:DEFMAIN.MES,
	//      NOT in DATA.ARC:DEFMAIN.MES (which is the real DEFMAIN).
	int x = vm_expr_param(params, 1);
	int y = vm_expr_param(params, 2);
	int w = vm_expr_param(params, 3);
	int h = vm_expr_param(params, 4);
	gfx_copy(x, y, w, h, 0, 0, 0, 7);
}

static void util_strcpy(struct param_list *params)
{
	uint32_t dst_off = vm_expr_param(params, 1);
	char *src = mem_get_cstring(vm_expr_param(params, 2));
	if (!src) {
		WARNING("Invalid source for strcpy");
		return;
	}
	size_t len = strlen(src) + 1;
	if ((size_t)dst_off >= sizeof(struct memory) || len + 1 > sizeof(struct memory) - dst_off) {
		WARNING("Invalid destination for strcpy");
		return;
	}
	memmove(memory_raw + dst_off, src, len);
	// text strings are farcalled as MES code: the first NUL ends the text
	// statement and the second ends the procedure, so stale bytes after a
	// shorter string are never executed
	memory_raw[dst_off + len] = 0;
}

static void util_strcpy2(struct param_list *params)
{
	uint32_t src_off = vm_expr_param(params, 1);
	uint32_t dst_off = vm_expr_param(params, 2);
	uint32_t count = vm_expr_param(params, 3);
	uint32_t off = vm_expr_param(params, 4);

	if ((size_t)src_off >= sizeof(struct memory)
			|| (size_t)off >= sizeof(struct memory) - src_off) {
		WARNING("Invalid source for strcpy2");
		mem_set_var16(18, 0);
		mem_set_var32(18, off);
		return;
	}
	enum ai5_encoding enc = ai5_encoding_effective();
	uint8_t *src_base = memory_raw + src_off;
	size_t src_cap = sizeof(struct memory) - src_off;
	// Walk from string start to avoid landing inside a multibyte character.
	size_t pos = 0;
	while (pos < (size_t)off && pos < src_cap) {
		if (!src_base[pos]) {
			pos++;
			continue;
		}
		unsigned clen = mb_char_len(src_base + pos, src_cap - pos, enc, NULL);
		pos += clen ? clen : 1;
	}
	if (pos > (size_t)off)
		off = (uint32_t)pos;
	if (enc == AI5_ENC_UTF8) {
		while ((size_t)off < src_cap && src_base[off]
				&& (src_base[off] & 0xC0) == 0x80)
			off++;
	}
	if ((size_t)off > src_cap) {
		WARNING("Invalid source for strcpy2");
		mem_set_var16(18, 0);
		mem_set_var32(18, off);
		return;
	}
	if ((size_t)dst_off >= sizeof(struct memory)
			|| (size_t)count > sizeof(struct memory) - dst_off
			|| 2 > sizeof(struct memory) - dst_off - count) {
		WARNING("Invalid destination for strcpy2");
		mem_set_var16(18, 0);
		mem_set_var32(18, off);
		return;
	}

	uint8_t *src = src_base + off;
	size_t src_rem = src_cap - (size_t)off;
	uint8_t *dst = memory_raw + dst_off;

	unsigned i = 0;
	while (i < count && i < src_rem && src[i]) {
		bool incomplete = false;
		unsigned clen = mb_char_len(src + i, src_rem - i, enc, &incomplete);
		if (incomplete || clen == 0 || i + clen > count)
			break;
		for (unsigned k = 0; k < clen; k++)
			dst[i + k] = src[i + k];
		i += clen;
	}
	dst[i] = 0;
	dst[i + 1] = 0;

	mem_set_var16(18, i);
	mem_set_var32(18, off);
}

static void util_location_index(struct param_list *params)
{
	static const char *out_loc_sjis[5] = {
		"\x8a\x77\x8d\x5a",         // 学校
		"\x96\x6b\x91\xf2\x89\xc6", // 北沢家
		"\x8e\x96\x96\xb1\x8f\x8a", // 事務所
		"\x96\xec\x90\xec\x89\xc6", // 野川家
		NULL
	};
	static const char *school_loc_sjis[6] = {
		"\x8a\x77\x8d\x5a\x82\xcc\x8a\x4f",         // 学校の外
		"\x91\xcc\x88\xe7\x8f\x80\x94\xf5\x8e\xba", // 体育準備室
		"\x94\xfc\x8f\x70\x8f\x80\x94\xf5\x8e\xba", // 美術準備室
		"\x8d\x5a\x8e\xc9\x82\xcc\x89\xae\x8f\xe3", // 校舎の屋上
		"\x8b\xb3\x8e\xba",                         // 教室
		NULL
	};
	static const char *out_loc_utf8[4][4] = {
		{ "学校", "學校", NULL },
		{ "北沢家", "北泽家", "北澤家", NULL },
		{ "事務所", "事务所", NULL },
		{ "野川家", NULL },
	};
	static const char *school_loc_utf8[5][10] = {
		{ "学校の外", "学校外面", "学校外", "学校的外面", "学校外边", "學校外", "學校外面", NULL },
		{ "体育準備室", "体育准备室", "體育準備室", NULL },
		{ "美術準備室", "美术准备室", NULL },
		{ "校舎の屋上", "校舍的屋顶", "校舍屋顶", "校舍顶楼", "教学楼屋顶", "屋顶", "天台", "校舍的樓頂", "校舍屋頂", NULL },
		{ "教室", NULL },
	};

	bool is_school = vm_expr_param(params, 1) != 0;
	const char **options = is_school ? school_loc_sjis : out_loc_sjis;
	uint32_t loc_off = vm_expr_param(params, 2);
	const char *loc = (loc_off < sizeof(struct memory) - 1) ? mem_get_cstring(loc_off + 1) : NULL;
	if (!loc) {
		WARNING("Invalid cstring parameter in Util.location_index");
		mem_set_var16(18, 255);
		return;
	}

	// Fast path: raw Shift-JIS match
	for (int i = 0; options[i]; i++) {
		if (!strcmp(options[i], loc)) {
			mem_set_var16(18, i);
			return;
		}
	}

	// Normalized UTF-8 match (supports GBK/UTF-8 Chinese patches & re-encoded kanji)
	string loc_utf8 = ai5_cstring_to_utf8_enc(loc, 0, ai5_encoding_effective());
	if (loc_utf8) {
		if (is_school) {
			for (int i = 0; i < 5; i++) {
				for (int j = 0; school_loc_utf8[i][j]; j++) {
					if (!strcmp(school_loc_utf8[i][j], loc_utf8)) {
						string_free(loc_utf8);
						mem_set_var16(18, i);
						return;
					}
				}
			}
		} else {
			for (int i = 0; i < 4; i++) {
				for (int j = 0; out_loc_utf8[i][j]; j++) {
					if (!strcmp(out_loc_utf8[i][j], loc_utf8)) {
						string_free(loc_utf8);
						mem_set_var16(18, i);
						return;
					}
				}
			}
		}
		string_free(loc_utf8);
	}
	mem_set_var16(18, 255);
}

static void util_location_zoom(struct param_list *params)
{
	static const unsigned out_coords[5][2] = {
		{  60, 8   },
		{ 129, 320 },
		{ 416, 312 },
		{ 368, 40  },
		{   0, 0   },
	};
	static const unsigned school_coords[5][2] = {
		{ 452, 336 },
		{  20, 304 },
		{ 436, 32  },
		{   8, 8   },
		{ 216, 204 },
	};

	// get coordinates of zoom area
	unsigned x, y;
	unsigned school = vm_expr_param(params, 1);
	unsigned loc = vm_expr_param(params, 2);
	if ((!school && loc > 3) || loc > 4) {
		WARNING("Invalid location index: %u:%u", school, loc);
		return;
	}
	if (school) {
		x = school_coords[loc][0];
		y = school_coords[loc][1];
	} else {
		x = out_coords[loc][0];
		y = out_coords[loc][1];
	}

	gfx_zoom(x, y, 180, 136, 2, 0, 350);
}

static void util_get_mess(struct param_list *params)
{
	// TODO: return "CONFIG.MESS" value from ini
	mem_set_var32(18, 0);
}

static void util_write_backlog_header(struct param_list *params)
{
	backlog_push_byte(16);
	backlog_push_byte(2);
	backlog_push_byte(8);
	backlog_push_byte(255);
	backlog_push_byte(0);
}

static void util_line(struct param_list *params)
{
	uint16_t cursor_y = mem_get_sysvar16(mes_sysvar16_text_cursor_y);
	uint16_t line_space = mem_get_sysvar16(mes_sysvar16_line_space);
	uint16_t start_x = mem_get_sysvar16(mes_sysvar16_text_start_x);
	mem_set_sysvar16(mes_sysvar16_text_cursor_y, cursor_y + line_space);
	mem_set_sysvar16(mes_sysvar16_text_cursor_x, start_x);
}

static void util_save_voice(struct param_list *params)
{
	WARNING("Util.save_voice not implemented");
}

static void util_quit(struct param_list *params)
{
	if (gfx_confirm_quit())
		sys_exit(0);
}

static void util_get_imode(struct param_list *params)
{
	// TODO: return "CONFIG.IMODE" value from ini
	mem_set_var32(18, 0);
}

static void util_set_prepared_voice(struct param_list *params)
{
	have_prepared_voice = !!vm_expr_param(params, 1);
}

static void util_cgmode_zoom(struct param_list *params)
{
	unsigned x = vm_expr_param(params, 1);
	unsigned y = vm_expr_param(params, 2);
	gfx_zoom(x, y, 160, 120, 5, 0, 350);
}

static void util_scroll(struct param_list *params)
{
	int end = vm_expr_param(params, 1);
	if (end < 0 || end > 1280) {
		WARNING("Invalid end argument to Util.scroll: %d", end);
		return;
	}
	end = -end;

	vm_timer_t timer = vm_timer_create();
	SDL_Surface *src = gfx_get_surface(1);
	SDL_Surface *dst = gfx_get_surface(0);
	if (!src || !dst)
		return;
	SDL_Rect src_r = { 0, 0, 400, 1280 };
	for (int y = 479; y >= end; y--) {
		SDL_Rect dst_r = { 120, y, 400, 1280 - y };
		if (SDL_BlitSurface(src, &src_r, dst, &dst_r) < 0) {
			WARNING("SDL_BlitSurface: %s", SDL_GetError());
			break;
		}

		gfx_whole_surface_dirty(0);
		vm_peek();
		if (input_down(INPUT_CANCEL)) {
			mem_set_var32(18, 1);
			return;
		}
		vm_timer_tick(&timer, 16);
	}
	mem_set_var32(18, 0);
}

static void util_15(struct param_list *params)
{
	WARNING("Util.function[15] not implemented");
}

static void util_get_cut(struct param_list *params)
{
	// TODO: return "CONFIG.CUT" value from ini
	mem_set_var32(18, 1);
}

static void ai_shimai_init(void)
{
	audio_have_next = false;
	have_prepared_voice = false;
	memset(audio_next_bgm, 0, sizeof(audio_next_bgm));
	memset(prepared_voice, 0, sizeof(prepared_voice));
	if (ime_enabled)
		SDL_StopTextInput();
	ime_reset();
	ime_enabled = false;
	memset(ime_buf, 0, sizeof(ime_buf));
	memset(ime_unread, 0, sizeof(ime_unread));
	ime_disable_ticks = 0;
	memset(&yukino_grad, 0, sizeof(yukino_grad));
	gfx_text_set_colors(0, 0xffffff);
	gfx_overlay_enable(0);
}

static void ai_shimai_fini(void)
{
	if (ime_enabled)
		ime_disable();
	else
		ime_reset();
	memset(ime_buf, 0, sizeof(ime_buf));
	memset(ime_unread, 0, sizeof(ime_unread));
	ime_disable_ticks = 0;
	memset(&yukino_grad, 0, sizeof(yukino_grad));
	audio_have_next = false;
	have_prepared_voice = false;
	memset(audio_next_bgm, 0, sizeof(audio_next_bgm));
	memset(prepared_voice, 0, sizeof(prepared_voice));
}

// text committed without a composition (hardware keyboard, no IME)
static void ime_direct_commit(const char *utf8)
{
	uint8_t prev[IME_BUF_LEN];
	bool append = ime_commit_pending;
	if (append)
		memcpy(prev, ime_buf, sizeof(prev));
	ime_commit_text(utf8);
	if (append) {
		size_t plen = strlen((char*)prev);
		size_t nlen = strlen((char*)ime_buf);
		if (plen + nlen > IME_BUF_LEN - 2) {
			memcpy(ime_buf, prev, sizeof(prev));
		} else {
			memmove(ime_buf + plen, ime_buf, nlen + 1);
			memcpy(ime_buf, prev, plen);
			ime_buf[plen + nlen + 1] = '\0';
		}
	}
	// the scripts only read text after seeing a composition start
	ime_composition_started = true;
	ime_commit_pending = true;
}

static void ime_unread_append(const char *utf8)
{
	size_t len = strlen(ime_unread);
	if (len + strlen(utf8) < sizeof(ime_unread))
		strcpy(ime_unread + len, utf8);
}

static bool ai_shimai_handle_event(SDL_Event *e)
{
	if (!ime_enabled) {
		if (e->type == SDL_TEXTINPUT
				&& SDL_GetTicks() - ime_disable_ticks < IME_CARRY_MS)
			ime_unread_append(e->text.text);
		return false;
	}
	switch (e->type) {
	case SDL_TEXTINPUT:
		IME_LOG("ime_text_input_event(...)");
		if (ime_composition_started && !ime_commit_pending) {
			ime_commit_text(e->text.text);
			break;
		}
		ime_unread_append(e->text.text);
		ime_direct_commit(e->text.text);
		break;
	case SDL_TEXTEDITING:
		// XXX: ignore spurious editing events
		if ((!ime_composition_started || ime_commit_pending) && !e->edit.text[0])
			break;
		IME_LOG("ime_text_editing_event(...)");
		if (!e->edit.text[0]) {
			// XXX: end composition when compstr is empty
			ime_commit_text(e->edit.text);
		} else {
			ime_composition_started = true;
			ime_set_text(e->edit.text, e->edit.start);
		}
		break;
	}
	return false;
}

struct game game_ai_shimai = {
	.id = GAME_AI_SHIMAI,
	.surface_sizes = {
		{ 640, 480 },
		{ 640, 1280 },
		{ 640, 480 },
		{ 640, 480 },
		{ 640, 480 },
		{ 640, 480 },
		{ 640, 480 },
		{ 640, 512 },
		{ 864, 468 },
		{ 720, 680 },
		{ 640, 480 },
		{ 0, 0 }
	},
	.bpp = 24,
	.var4_size = VAR4_SIZE,
	.mem16_size = MEM16_SIZE,
	.handle_event = ai_shimai_handle_event,
	.mem_init = ai_shimai_mem_init,
	.mem_restore = ai_shimai_mem_restore,
	.init = ai_shimai_init,
	.fini = ai_shimai_fini,
	.draw_text_zen = ai_shimai_TXT,
	.vm = VM_AI5,
	.expr_op = { DEFAULT_EXPR_OP },
	.stmt_op = { DEFAULT_STMT_OP },
	.sys = {
		[0]  = sys_set_font_size,
		[1]  = sys_display_number,
		[2]  = ai_shimai_cursor,
		[3]  = ai_shimai_anim,
		[4]  = ai_shimai_savedata,
		[5]  = ai_shimai_audio,
		[6]  = ai_shimai_voice,
		[7]  = sys_file,
		[8]  = sys_load_image,
		[9]  = ai_shimai_display,
		[10] = ai_shimai_graphics,
		[11] = sys_wait,
		[12] = sys_set_text_colors_direct,
		[13] = sys_farcall,
		[14] = sys_get_cursor_segment,
		[15] = sys_menu_get_no,
		[16] = ai_shimai_get_time,
		[17] = NULL,
		[18] = sys_check_input,
		[19] = ai_shimai_backlog,
		[20] = NULL,
		[21] = sys_strlen,
		[22] = sys_22,
		[23] = ai_shimai_ime,
	},
	.util = {
		[0] = util_shift_screen,
		[1] = util_copy_to_surface_7,
		[2] = util_strcpy,
		[3] = util_strcpy2,
		[4] = util_location_index,
		[5] = util_location_zoom,
		[6] = util_get_mess,
		[7] = util_write_backlog_header,
		[8] = util_line,
		[9] = util_save_voice,
		[10] = util_quit,
		[11] = util_get_imode,
		[12] = util_set_prepared_voice,
		[13] = util_cgmode_zoom,
		[14] = util_scroll,
		[15] = util_15,
		[16] = util_get_cut,
	},
	.flags = {
		[FLAG_ANIM_ENABLE]  = 0x0004,
		[FLAG_MENU_RETURN]  = 0x0008,
		[FLAG_RETURN]       = 0x0010,
		[FLAG_LOG_ENABLE]   = 0x0020,
		[FLAG_LOG_TEXT]     = 0x0040,
		[FLAG_LOG]          = 0x0080,
		[FLAG_VOICE_ENABLE] = 0x0100,
		[FLAG_LOG_SYS]      = 0x1000,
		[FLAG_WAIT_KEYUP]   = FLAG_ALWAYS_ON,
	}
};

static void generic_24bit_mem_restore(void)
{
	mem_set_sysvar16_ptr(GEN24_SYSVAR16_OFF);
	mem_set_sysvar32(mes_sysvar32_memory, offsetof(struct memory, mem16));
	mem_set_sysvar32(mes_sysvar32_file_data, offsetof(struct memory, file_data));
	mem_set_sysvar32(mes_sysvar32_menu_entry_addresses,
			offsetof(struct memory, menu_entry_addresses));
	mem_set_sysvar32(mes_sysvar32_menu_entry_numbers,
			offsetof(struct memory, menu_entry_numbers));
	mem_set_sysvar32(mes_sysvar32_map_data, 0);

	uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
	mem_set_sysvar16(mes_sysvar16_flags, flags | 4);
	mem_set_sysvar16(0, GEN24_HEAP_OFF);
}

static void generic_24bit_mem_init(void)
{
	// set up pointer table for memory access (28 sysvar16 slots for default_tables)
	memory_ptr.mes_name = memory_raw;
	memory_ptr.var4 = memory_raw + VAR4_OFF;
	memory_ptr.system_var16_ptr = memory_raw + SV16_PTR_OFF;
	memory_ptr.var16 = memory_raw + VAR16_OFF;
	memory_ptr.system_var16 = memory_raw + GEN24_SYSVAR16_OFF;
	memory_ptr.var32 = memory_raw + GEN24_VAR32_OFF;
	memory_ptr.system_var32 = memory_raw + GEN24_SYSVAR32_OFF;

	mem_set_sysvar16(mes_sysvar16_flags, 0x60f);
	mem_set_sysvar16(mes_sysvar16_text_start_x, 0);
	mem_set_sysvar16(mes_sysvar16_text_start_y, 0);
	mem_set_sysvar16(mes_sysvar16_text_end_x, 640);
	mem_set_sysvar16(mes_sysvar16_text_end_y, 480);
	mem_set_sysvar16(mes_sysvar16_font_width, 16);
	mem_set_sysvar16(mes_sysvar16_font_height, 16);
	mem_set_sysvar16(mes_sysvar16_char_space, 16);
	mem_set_sysvar16(mes_sysvar16_line_space, 16);
	if (mes_sysvar16_mask_color != MES_CODE_INVALID)
		mem_set_sysvar16(mes_sysvar16_mask_color, 0);

	mem_set_sysvar32(mes_sysvar32_cg_offset, 0x20000);
	mem_set_sysvar32(11, 0);
	generic_24bit_mem_restore();
}

static void generic_24bit_load_extra_var32(const char *save_name)
{
	savedata_read(save_name, memory_raw, GEN24_SYSVAR32_OFF + (12 * 4), 50 * 4);
}

static void generic_24bit_save_extra_var32(const char *save_name)
{
	savedata_write(save_name, memory_raw, GEN24_SYSVAR32_OFF + (12 * 4), 50 * 4);
}

static void generic_24bit_load_heap(const char *save_name, int start, int count)
{
	if (count <= 0 || start < 0 || start > GEN24_HEAP_SIZE || count > GEN24_HEAP_SIZE - start) {
		WARNING("Invalid heap load: %d+%d", start, count);
		return;
	}
	savedata_read(save_name, memory_raw, GEN24_HEAP_OFF + start, count);
}

static void generic_24bit_save_heap(const char *save_name, int start, int count)
{
	if (count <= 0 || start < 0 || start > GEN24_HEAP_SIZE || count > GEN24_HEAP_SIZE - start) {
		WARNING("Invalid heap save: %d+%d", start, count);
		return;
	}
	savedata_write(save_name, memory_raw, GEN24_HEAP_OFF + start, count);
}

static void generic_24bit_init(void)
{
	audio_have_next = false;
	have_prepared_voice = false;
	memset(audio_next_bgm, 0, sizeof(audio_next_bgm));
	memset(prepared_voice, 0, sizeof(prepared_voice));
	if (ime_enabled)
		SDL_StopTextInput();
	ime_reset();
	ime_enabled = false;
	memset(ime_buf, 0, sizeof(ime_buf));
	memset(ime_unread, 0, sizeof(ime_unread));
	ime_disable_ticks = 0;
	memset(&yukino_grad, 0, sizeof(yukino_grad));
	gfx_text_set_colors(0, 0xffffff);
}

static void generic_24bit_cursor(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: cursor_show(); break;
	case 1: cursor_hide(); break;
	case 2: sys_cursor_save_pos(params); break;
	case 3: cursor_set_pos(vm_expr_param(params, 1), vm_expr_param(params, 2)); break;
	case 4:
		if (params->nr_params > 1) {
			unsigned no = vm_expr_param(params, 1);
			if (no == 0)
				cursor_unload();
			else if (no < 256)
				cursor_load(no - 1, 1, NULL);
			else
				WARNING("Invalid cursor number: %u", no);
		}
		break;
	case 5: cursor_set_direction(CURSOR_DIR_NONE); break;
	case 6:
		mem_set_var32(18, cursor_get_direction());
		cursor_set_direction(CURSOR_DIR_NONE);
		break;
	default: WARNING("System.Cursor.function[%u] not implemented",
				 vm_expr_param(params, 0));
	}
}

static void generic_24bit_file(struct param_list *params)
{
	if (params->nr_params >= 2 && params->params[0].type == MES_PARAM_STRING) {
		sys_load_file(params);
	} else {
		sys_file(params);
	}
}

static void generic_24bit_savedata(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: savedata_resume_load(sys_save_name(params)); break;
	case 1: savedata_resume_save(sys_save_name(params)); break;
	case 2: savedata_load_var4_restore(sys_save_name(params)); break;
	case 3: savedata_save_union_var4(sys_save_name(params)); break;
	case 4: generic_24bit_load_extra_var32(sys_save_name(params)); break;
	case 5: generic_24bit_save_extra_var32(sys_save_name(params)); break;
	case 6: memset(memory_raw + VAR4_OFF, 0, VAR4_SIZE); break;
	case 7: generic_24bit_load_heap(sys_save_name(params), vm_expr_param(params, 2),
				vm_expr_param(params, 3)); break;
	case 8: generic_24bit_save_heap(sys_save_name(params), vm_expr_param(params, 2),
				vm_expr_param(params, 3)); break;
	default: WARNING("System.SaveData.function[%u] not implemented",
				 vm_expr_param(params, 0));
	}
}

static void generic_24bit_audio(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: case 1: case 2: case 3: case 4:
	case 5: case 6: case 7: case 8: case 9:
		ai_shimai_audio(params);
		break;
	default:
		WARNING("System.Audio.function[%u] not implemented",
				vm_expr_param(params, 0));
	}
}

static void generic_24bit_display(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0:
		if (params->nr_params > 1)
			gfx_display_hide(vm_expr_param(params, 1));
		else
			gfx_display_unhide();
		break;
	case 1:
		if (params->nr_params > 1)
			gfx_display_fade_out(vm_expr_param(params, 1), 250);
		else
			gfx_display_fade_in(250);
		break;
	default:
		WARNING("System.Display.function[%u] not implemented",
				vm_expr_param(params, 0));
	}
}

static void generic_24bit_compose24(struct param_list *params)
{
	int fg_x = vm_expr_param(params, 1);
	int fg_y = vm_expr_param(params, 2);
	int w = (vm_expr_param(params, 3) - fg_x) + 1;
	int h = (vm_expr_param(params, 4) - fg_y) + 1;
	unsigned fg_i = vm_expr_param(params, 5);
	int bg_x = vm_expr_param(params, 6);
	int bg_y = vm_expr_param(params, 7);
	unsigned bg_i = vm_expr_param(params, 8);
	int dst_x = vm_expr_param(params, 9);
	int dst_y = vm_expr_param(params, 10);
	unsigned dst_i = vm_expr_param(params, 11);
	uint32_t mask_color = mem_get_sysvar32(mes_sysvar32_mask_color);
	gfx_copy(bg_x, bg_y, w, h, bg_i, dst_x, dst_y, dst_i);
	gfx_copy_masked(fg_x, fg_y, w, h, fg_i, dst_x, dst_y, dst_i, mask_color);
}

static void generic_24bit_graphics(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: sys_graphics_copy(params); break;
	case 1: sys_graphics_copy_masked24(params); break;
	case 2: sys_graphics_fill_bg(params); break;
	case 3: sys_graphics_copy_swap(params); break;
	case 4: sys_graphics_swap_bg_fg(params); break;
	case 5: sys_graphics_copy_progressive(params); break;
	case 6:
		if (params->nr_params >= 12) {
			generic_24bit_compose24(params);
		} else {
			vm_timer_t timer = vm_timer_create();
			sys_graphics_blend(params);
			if (!input_down(INPUT_CTRL))
				vm_timer_tick(&timer, config.transition_speed * 16);
		}
		break;
	case 7: sys_graphics_blend_masked(params); break;
	default:
		WARNING("System.Graphics.function[%u] not implemented",
				vm_expr_param(params, 0));
	}
}

struct game game_generic_24bit = {
	.id = GAME_YUKINOJOU,
	.surface_sizes = {
		{ 640, 480 },
		{ 640, 1280 },
		{ 640, 480 },
		{ 640, 480 },
		{ 640, 480 },
		{ 640, 480 },
		{ 640, 480 },
		{ 640, 512 },
		{ 864, 468 },
		{ 720, 680 },
		{ 640, 480 },
		{ 0, 0 }
	},
	.bpp = 24,
	.var4_size = VAR4_SIZE,
	.mem16_size = MEM16_SIZE,
	.handle_event = ai_shimai_handle_event,
	.mem_init = generic_24bit_mem_init,
	.mem_restore = generic_24bit_mem_restore,
	.init = generic_24bit_init,
	.fini = ai_shimai_fini,
	.draw_text_zen = NULL,
	.draw_text_han = NULL,
	.vm = VM_AI5,
	.expr_op = { DEFAULT_EXPR_OP },
	.stmt_op = { DEFAULT_STMT_OP },
	.sys = {
		[0]  = sys_set_font_size,
		[1]  = sys_display_number,
		[2]  = generic_24bit_cursor,
		[3]  = ai_shimai_anim,
		[4]  = generic_24bit_savedata,
		[5]  = generic_24bit_audio,
		[6]  = ai_shimai_voice,
		[7]  = generic_24bit_file,
		[8]  = sys_load_image,
		[9]  = generic_24bit_display,
		[10] = generic_24bit_graphics,
		[11] = sys_wait,
		[12] = sys_set_text_colors_direct,
		[13] = sys_farcall,
		[14] = sys_get_cursor_segment,
		[15] = sys_menu_get_no,
		[16] = ai_shimai_get_time,
		[17] = util_noop,
		[18] = sys_check_input,
		[19] = ai_shimai_backlog,
		[20] = util_noop,
		[21] = sys_strlen,
		[22] = util_noop,
		[23] = ai_shimai_ime,
	},
	.util = { 0 },
	.flags = {
		[FLAG_ANIM_ENABLE]  = 0x0004,
		[FLAG_MENU_RETURN]  = 0x0008,
		[FLAG_RETURN]       = 0x0010,
		[FLAG_LOG_ENABLE]   = 0x0020,
		[FLAG_LOG_TEXT]     = 0x0040,
		[FLAG_LOG]          = 0x0080,
		[FLAG_VOICE_ENABLE] = 0x0100,
		[FLAG_LOG_SYS]      = 0x1000,
		[FLAG_WAIT_KEYUP]   = FLAG_ALWAYS_ON,
	}
};

/* ======================== Elle & Koihime (16bpp aishimai-syscall family) ======================== */

static unsigned ek_overlay_surf[16] = {0};

static void ek_mem_restore(void)
{
	mem_set_sysvar16_ptr(SYSVAR16_OFF);
	mem_set_sysvar32(mes_sysvar32_memory, offsetof(struct memory, mem16));
	mem_set_sysvar32(mes_sysvar32_file_data, offsetof(struct memory, file_data));
	mem_set_sysvar32(mes_sysvar32_menu_entry_addresses,
			offsetof(struct memory, menu_entry_addresses));
	mem_set_sysvar32(mes_sysvar32_menu_entry_numbers,
			offsetof(struct memory, menu_entry_numbers));
	mem_set_sysvar32(mes_sysvar32_map_data, 0);

	uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
	mem_set_sysvar16(mes_sysvar16_flags, flags | 4);
	mem_set_sysvar16(0, HEAP_OFF);
}

static void ek_mem_init(void)
{
	memory_ptr.mes_name = memory_raw;
	memory_ptr.var4 = memory_raw + VAR4_OFF;
	memory_ptr.system_var16_ptr = memory_raw + SV16_PTR_OFF;
	memory_ptr.var16 = memory_raw + VAR16_OFF;
	memory_ptr.system_var16 = memory_raw + SYSVAR16_OFF;
	memory_ptr.var32 = memory_raw + VAR32_OFF;
	memory_ptr.system_var32 = memory_raw + SYSVAR32_OFF;

	mem_set_sysvar16(mes_sysvar16_flags, 0x60f);
	mem_set_sysvar16(mes_sysvar16_text_start_x, 0);
	mem_set_sysvar16(mes_sysvar16_text_start_y, 0);
	mem_set_sysvar16(mes_sysvar16_text_end_x, 640);
	mem_set_sysvar16(mes_sysvar16_text_end_y, 480);
	mem_set_sysvar16(mes_sysvar16_font_width, 16);
	mem_set_sysvar16(mes_sysvar16_font_height, 16);
	mem_set_sysvar16(mes_sysvar16_char_space, 16);
	mem_set_sysvar16(mes_sysvar16_line_space, 16);
	mem_set_sysvar16(mes_sysvar16_mask_color, 0x03e0);

	mem_set_sysvar32(mes_sysvar32_cg_offset, 0x20000);
	ek_mem_restore();
}

static void ek_init(void)
{
	generic_24bit_init();
	memset(ek_overlay_surf, 0, sizeof(ek_overlay_surf));
	gfx_text_set_colors(0, 0x7fff);
}

static void ek_savedata(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: savedata_resume_load(sys_save_name(params)); break;
	case 1: savedata_resume_save(sys_save_name(params)); break;
	case 2: savedata_load_var4_restore(sys_save_name(params)); break;
	case 3: savedata_save_union_var4(sys_save_name(params)); break;
	case 4: savedata_read(sys_save_name(params), memory_raw, SYSVAR32_OFF + 12 * 4, 50 * 4); break;
	case 5: savedata_write(sys_save_name(params), memory_raw, SYSVAR32_OFF + 12 * 4, 50 * 4); break;
	case 6: memset(memory_raw + VAR4_OFF, 0, VAR4_SIZE); break;
	case 7:
	case 9:
		if (params->nr_params >= 4) {
			savedata_load_var4_slice(sys_save_name(params),
					vm_expr_param(params, 2), vm_expr_param(params, 3));
		}
		break;
	case 8:
	case 10:
		if (params->nr_params >= 4) {
			savedata_save_var4_slice(sys_save_name(params),
					vm_expr_param(params, 2), vm_expr_param(params, 3));
		}
		break;
	default:
		WARNING("ek System.SaveData.function[%u] not implemented", vm_expr_param(params, 0));
		break;
	}
}

static void ek_load_image(struct param_list *params)
{
	anim_halt_all();
	const char *name = vm_string_param(params, 0);
	unsigned dst_i = mem_get_sysvar16(mes_sysvar16_dst_surface);

	// Koihime 4-arg ruby load: SYS[8]('rubi.g16', w, h, raw_dst_ptr)
	if (params->nr_params >= 4) {
		struct archive_data *data = _asset_cg_load(name);
		if (data) {
			uint32_t raw_dst = vm_expr_param(params, 3);
			uint32_t fd_off = offsetof(struct memory, file_data);
			if (raw_dst >= fd_off && raw_dst - fd_off < MEMORY_FILE_DATA_SIZE
					&& data->size <= MEMORY_FILE_DATA_SIZE - (raw_dst - fd_off)) {
				vm_load_file(data, raw_dst - fd_off);
			}
			archive_data_release(data);
		}
		return;
	}

	// Elle 3-arg load_image(name, x, y)
	if (params->nr_params >= 3) {
		struct cg *cg = asset_cg_load(name);
		if (!cg) {
			WARNING("Failed to load CG \"%s\"", name);
			return;
		}
		int dx = (int)vm_expr_param(params, 1);
		int dy = (int)vm_expr_param(params, 2);
		gfx_draw_cg_at(dst_i, cg, dx, dy);
		mem_set_sysvar16(mes_sysvar16_cg_x, (uint16_t)dx);
		mem_set_sysvar16(mes_sysvar16_cg_y, (uint16_t)dy);
		mem_set_sysvar16(mes_sysvar16_cg_w, (uint16_t)cg->metrics.w);
		mem_set_sysvar16(mes_sysvar16_cg_h, (uint16_t)cg->metrics.h);
		cg_free(cg);
		return;
	}

	_sys_load_image(name, dst_i, 1);
}

static void ek_graphics_blend_masked(struct param_list *params)
{
	if (params->nr_params >= 13) {
		// 3-surface masked blend (koihime sub 10 / beyond sub 10)
		int a_x = vm_expr_param(params, 1);
		int a_y = vm_expr_param(params, 2);
		int w = (vm_expr_param(params, 3) - a_x) + 1;
		int h = (vm_expr_param(params, 4) - a_y) + 1;
		unsigned a_i = vm_expr_param(params, 5);
		int b_x = vm_expr_param(params, 6);
		int b_y = vm_expr_param(params, 7);
		unsigned b_i = vm_expr_param(params, 8);
		int dst_x = vm_expr_param(params, 9);
		int dst_y = vm_expr_param(params, 10);
		unsigned dst_i = vm_expr_param(params, 11);
		uint32_t mask_off = vm_expr_param(params, 12);
		if (mask_off > MEMORY_FILE_DATA_SIZE - 4)
			return;
		uint8_t *mask = memory.file_data + mask_off;
		uint16_t mw = le_get16(mask, 0);
		uint16_t mh = le_get16(mask, 2);
		if (mw == 0 || mh == 0 || (size_t)mw * mh > MEMORY_FILE_DATA_SIZE - mask_off - 4)
			return;
		gfx_blend_with_mask_color_to(a_x, a_y, w, h, a_i, b_x, b_y, b_i, dst_x, dst_y, dst_i,
				mw, mh, mask + 4);
		return;
	}
	if (params->nr_params >= 10) {
		// 2-surface masked blend (elle sub 7)
		int src_x = vm_expr_param(params, 1);
		int src_y = vm_expr_param(params, 2);
		int w = (vm_expr_param(params, 3) - src_x) + 1;
		int h = (vm_expr_param(params, 4) - src_y) + 1;
		unsigned src_i = vm_expr_param(params, 5);
		int dst_x = vm_expr_param(params, 6);
		int dst_y = vm_expr_param(params, 7);
		unsigned dst_i = vm_expr_param(params, 8);
		uint32_t mask_off = vm_expr_param(params, 9);
		if (w <= 0 || h <= 0 || mask_off > MEMORY_FILE_DATA_SIZE - 4)
			return;
		uint8_t *mask = memory.file_data + mask_off;
		uint16_t mw = le_get16(mask, 0);
		uint16_t mh = le_get16(mask, 2);
		if (mw == 0 || mh == 0) {
			if ((size_t)w * h <= MEMORY_FILE_DATA_SIZE - mask_off - 4)
				gfx_blend_masked(src_x, src_y, w, h, src_i, dst_x, dst_y, dst_i, mask + 4);
			return;
		}
		if ((size_t)mw * mh > MEMORY_FILE_DATA_SIZE - mask_off - 4)
			return;
		gfx_blend_with_mask_color_to(src_x, src_y, w, h, src_i, dst_x, dst_y, dst_i,
				dst_x, dst_y, dst_i, mw, mh, mask + 4);
	}
}

static void ek_graphics(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: sys_graphics_copy(params); break;
	case 1: sys_graphics_copy_masked(params); break;
	case 2: sys_graphics_fill_bg(params); break;
	case 3: sys_graphics_copy_swap(params); break;
	case 4: sys_graphics_swap_bg_fg(params); break;
	case 5:
		if (params->nr_params >= 10)
			sys_graphics_blend(params);
		else
			sys_graphics_copy_progressive(params);
		break;
	case 6:
		if (params->nr_params >= 12) {
			sys_graphics_compose(params);
		} else if (params->nr_params >= 10) {
			sys_graphics_blend(params);
		} else if (params->nr_params >= 7) {
			int x = vm_expr_param(params, 1);
			int y = vm_expr_param(params, 2);
			int w = (vm_expr_param(params, 3) - x) + 1;
			int h = (vm_expr_param(params, 4) - y) + 1;
			unsigned dst = mem_get_sysvar16(mes_sysvar16_dst_surface);
			uint32_t col = vm_expr_param(params, 5);
			unsigned rate = vm_expr_param(params, 6);
			gfx_blend_fill(x, y, w, h, dst, col, rate > 15 ? 255 : (uint8_t)(rate * 16));
		}
		break;
	case 7:
	case 10:
		ek_graphics_blend_masked(params);
		break;
	case 8:
		sys_graphics_copy_masked(params);
		break;
	case 9:
		if (params->nr_params >= 12)
			sys_graphics_compose(params);
		else
			sys_graphics_copy_masked(params);
		break;
	default:
		WARNING("ek System.Graphics.function[%u] not implemented", vm_expr_param(params, 0));
		break;
	}
}

static void ek_get_cursor_segment(struct param_list *params)
{
	unsigned x = vm_expr_param(params, 0);
	unsigned y = vm_expr_param(params, 1);
	uint32_t off = mem_get_sysvar32(mes_sysvar32_a6_offset);
	// the scripts pass System.a6_offset / System.cg_offset: already file_data-relative
	if (params->nr_params >= 3)
		off = vm_expr_param(params, 2);
	_sys_get_cursor_segment(x, y, off);
}

static void yukino2_get_cursor_segment(struct param_list *params)
{
	if (params->nr_params >= 3) {
		ek_get_cursor_segment(params);
		return;
	}
	uint32_t off = mem_get_sysvar32(mes_sysvar32_a6_offset);
	if (off >= offsetof(struct memory, file_data))
		off -= offsetof(struct memory, file_data);
	_sys_get_cursor_segment(vm_expr_param(params, 0), vm_expr_param(params, 1), off);
}

static void ek_overlay(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0:
		if (params->nr_params >= 3) {
			unsigned slot = vm_expr_param(params, 1);
			unsigned surf = vm_expr_param(params, 2);
			if (slot < ARRAY_SIZE(ek_overlay_surf))
				ek_overlay_surf[slot] = surf;
		}
		break;
	case 1:
	case 3:
		if (params->nr_params >= 6) {
			unsigned slot = vm_expr_param(params, 1);
			int x = (int)vm_expr_param(params, 2);
			int y = (int)vm_expr_param(params, 3);
			int w = (int)vm_expr_param(params, 4);
			int h = (int)vm_expr_param(params, 5);
			if (slot < GFX_NR_OVERLAYS && ek_overlay_surf[slot] != 0
					&& ek_overlay_surf[slot] < GFX_NR_SURFACES) {
				SDL_Surface *ov = gfx_get_overlay((int)slot);
				if (ov) {
					gfx_masked_blit_to_rgba32(x, y, w, h, ek_overlay_surf[slot],
							x, y, ov, mem_get_sysvar16(mes_sysvar16_mask_color));
					gfx_overlay_enable((int)slot);
				}
			}
			gfx_screen_dirty();
		}
		break;
	case 2:
		if (params->nr_params >= 2) {
			unsigned slot = vm_expr_param(params, 1);
			if (slot < GFX_NR_OVERLAYS && ek_overlay_surf[slot] != 0) {
				SDL_Surface *ov = gfx_get_overlay((int)slot);
				if (ov)
					SDL_FillRect(ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
				gfx_overlay_disable((int)slot);
			}
			gfx_screen_dirty();
		}
		break;
	default:
		break;
	}
}

static void ek_sys24(struct param_list *params)
{
	// Elle: movie stub (return 1 = disabled/done); Koihime: ruby draw noop
	if (ai5_target_game == GAME_ELLE) {
		mem_set_var16(18, 1);
		mem_set_var32(18, 1);
	}
	(void)params;
}

static const char ek_name_kana[] =
	/* あいうえお　かきくけこ　さしすせそ */
	"\x82\xa0\x82\xa2\x82\xa4\x82\xa6\x82\xa8\x81\x40\x82\xa9\x82\xab\x82\xad\x82\xaf\x82\xb1\x81\x40\x82\xb3\x82\xb5\x82\xb7\x82\xb9\x82\xbb\x81\x40"
	/* たちつてと　なにぬねの　はひふへほ */
	"\x82\xbd\x82\xbf\x82\xc2\x82\xc4\x82\xc6\x81\x40\x82\xc8\x82\xc9\x82\xca\x82\xcb\x82\xcc\x81\x40\x82\xcd\x82\xd0\x82\xd3\x82\xd6\x82\xd9\x81\x40"
	/* まみむめも　や　ゆ　よ　らりるれろ */
	"\x82\xdc\x82\xdd\x82\xde\x82\xdf\x82\xe0\x81\x40\x82\xe2\x81\x40\x82\xe4\x81\x40\x82\xe6\x81\x40\x82\xe7\x82\xe8\x82\xe9\x82\xea\x82\xeb\x81\x40"
	/* わゐゑをん　がぎぐげご　ざじずぜぞ */
	"\x82\xed\x82\xee\x82\xef\x82\xf0\x82\xf1\x81\x40\x82\xaa\x82\xac\x82\xae\x82\xb0\x82\xb2\x81\x40\x82\xb4\x82\xb6\x82\xb8\x82\xba\x82\xbc\x81\x40"
	/* だぢづでど　ばびぶべぼ　ぱぴぷぺぽ */
	"\x82\xbe\x82\xc0\x82\xc3\x82\xc5\x82\xc7\x81\x40\x82\xce\x82\xd1\x82\xd4\x82\xd7\x82\xda\x81\x40\x82\xcf\x82\xd2\x82\xd5\x82\xd8\x82\xdb\x81\x40"
	/* ぁぃぅぇぉ　っゃゅょゎ　・ー～ */
	"\x82\x9f\x82\xa1\x82\xa3\x82\xa5\x82\xa7\x81\x40\x82\xc1\x82\xe1\x82\xe3\x82\xe5\x82\xec\x81\x40\x81\x45\x81\x5b\x81\x60\x81\x40\x81\x40\x81\x40"
	/* アイウエオ　カキクケコ　サシスセソ */
	"\x83\x41\x83\x43\x83\x45\x83\x47\x83\x49\x81\x40\x83\x4a\x83\x4c\x83\x4e\x83\x50\x83\x52\x81\x40\x83\x54\x83\x56\x83\x58\x83\x5a\x83\x5c\x81\x40"
	/* タチツテト　ナニヌネノ　ハヒフヘホ */
	"\x83\x5e\x83\x60\x83\x63\x83\x65\x83\x67\x81\x40\x83\x69\x83\x6a\x83\x6b\x83\x6c\x83\x6d\x81\x40\x83\x6e\x83\x71\x83\x74\x83\x77\x83\x7a\x81\x40"
	/* マミムメモ　ヤ　ユ　ヨ　ラリルレロ */
	"\x83\x7d\x83\x7e\x83\x80\x83\x81\x83\x82\x81\x40\x83\x84\x81\x40\x83\x86\x81\x40\x83\x88\x81\x40\x83\x89\x83\x8a\x83\x8b\x83\x8c\x83\x8d\x81\x40"
	/* ワヰヱヲン　ガギグゲゴ　ザジズゼゾ */
	"\x83\x8f\x83\x90\x83\x91\x83\x92\x83\x93\x81\x40\x83\x4b\x83\x4d\x83\x4f\x83\x51\x83\x53\x81\x40\x83\x55\x83\x57\x83\x59\x83\x5b\x83\x5d\x81\x40"
	/* ダヂヅデド　バビブベボ　パピプペポ */
	"\x83\x5f\x83\x61\x83\x64\x83\x66\x83\x68\x81\x40\x83\x6f\x83\x72\x83\x75\x83\x78\x83\x7b\x81\x40\x83\x70\x83\x73\x83\x76\x83\x79\x83\x7c\x81\x40"
	/* ァィゥェォ　ッャュョヮ　ヴヵヶ */
	"\x83\x40\x83\x42\x83\x44\x83\x46\x83\x48\x81\x40\x83\x62\x83\x83\x83\x85\x83\x87\x83\x8e\x81\x40\x83\x94\x83\x95\x83\x96\x81\x40\x81\x40\x81\x40";
static const char ek_name_alnum[] =
	/* ＡＢＣＤＥＦＧＨＩＪＫＬＭＮＯＰＱＲ */
	"\x82\x60\x82\x61\x82\x62\x82\x63\x82\x64\x82\x65\x82\x66\x82\x67\x82\x68\x82\x69\x82\x6a\x82\x6b\x82\x6c\x82\x6d\x82\x6e\x82\x6f\x82\x70\x82\x71"
	/* ＳＴＵＶＷＸＹＺ */
	"\x82\x72\x82\x73\x82\x74\x82\x75\x82\x76\x82\x77\x82\x78\x82\x79\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40"
	/* ａｂｃｄｅｆｇｈｉｊｋｌｍｎｏｐｑｒ */
	"\x82\x81\x82\x82\x82\x83\x82\x84\x82\x85\x82\x86\x82\x87\x82\x88\x82\x89\x82\x8a\x82\x8b\x82\x8c\x82\x8d\x82\x8e\x82\x8f\x82\x90\x82\x91\x82\x92"
	/* ｓｔｕｖｗｘｙｚ */
	"\x82\x93\x82\x94\x82\x95\x82\x96\x82\x97\x82\x98\x82\x99\x82\x9a\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40"
	/* ０１２３４５６７８９ */
	"\x82\x4f\x82\x50\x82\x51\x82\x52\x82\x53\x82\x54\x82\x55\x82\x56\x82\x57\x82\x58\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40"
	/* ￥－：；（）！＃＄％＆♪ */
	"\x81\x8f\x81\x7c\x81\x46\x81\x47\x81\x69\x81\x6a\x81\x49\x81\x94\x81\x90\x81\x93\x81\x95\x81\xf4\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40"
	/* ☆★○●◎◇◆□■△▲▽▼ */
	"\x81\x99\x81\x9a\x81\x9b\x81\x9c\x81\x9d\x81\x9e\x81\x9f\x81\xa0\x81\xa1\x81\xa2\x81\xa3\x81\xa4\x81\xa5\x81\x40\x81\x40\x81\x40\x81\x40\x81\x40";
static const struct { uint8_t kana; uint16_t first; } ek_kanji_sections[] = {
	{ 0x00, 0x889f }, /* あ 亜 */ { 0x02, 0x88c8 }, /* い 以 */ { 0x04, 0x8945 }, /* う 右 */
	{ 0x06, 0x8960 }, /* え 荏 */ { 0x08, 0x8997 }, /* お 於 */ { 0x09, 0x89ba }, /* か 下 */
	{ 0x0b, 0x8ae9 }, /* き 企 */ { 0x0d, 0x8be3 }, /* く 九 */ { 0x0f, 0x8c54 }, /* け 卦 */
	{ 0x11, 0x8cc1 }, /* こ 乎 */ { 0x13, 0x8db1 }, /* さ 些 */ { 0x15, 0x8e64 }, /* し 仕 */
	{ 0x17, 0x9079 }, /* す 笥 */ { 0x19, 0x90a2 }, /* せ 世 */ { 0x1b, 0x9158 }, /* そ 噌 */
	{ 0x1d, 0x91bc }, /* た 他 */ { 0x1f, 0x926c }, /* ち 値 */ { 0x22, 0x92c3 }, /* つ 津 */
	{ 0x24, 0x92e0 }, /* て 亭 */ { 0x26, 0x9365 }, /* と 兎 */ { 0x28, 0x93de }, /* な 奈 */
	{ 0x29, 0x93f1 }, /* に 二 */ { 0x2a, 0x9447 }, /* ぬ 濡 */ { 0x2b, 0x9448 }, /* ね 禰 */
	{ 0x2c, 0x9454 }, /* の 乃 */ { 0x2d, 0x9462 }, /* は 巴 */ { 0x30, 0x94d9 }, /* ひ 匪 */
	{ 0x33, 0x9573 }, /* ふ 不 */ { 0x36, 0x95b8 }, /* へ 丙 */ { 0x39, 0x95db }, /* ほ 保 */
	{ 0x3c, 0x9680 }, /* ま 摩 */ { 0x3d, 0x96a1 }, /* み 味 */ { 0x3e, 0x96b1 }, /* む 務 */
	{ 0x3f, 0x96bb }, /* め 冥 */ { 0x40, 0x96cc }, /* も 摸 */ { 0x42, 0x96e7 }, /* や 也 */
	{ 0x44, 0x96f9 }, /* ゆ 愉 */ { 0x46, 0x975c }, /* よ 予 */ { 0x47, 0x9785 }, /* ら 羅 */
	{ 0x48, 0x9798 }, /* り 利 */ { 0x49, 0x97da }, /* る 瑠 */ { 0x4a, 0x97df }, /* れ 令 */
	{ 0x4b, 0x9843 }, /* ろ 呂 */ { 0x4d, 0x9860 }, /* わ 倭 */
};
/* Names Elle refuses for the player (existing characters) */
static const char * const ek_elle_reserved_names[] = {
	"\x91\xbe\x82\xc1\x82\xbd\x92\x6a", /* 太った男 */
	"\x95\x73\x8b\x43\x96\xa1\x82\xc8\x92\x6a", /* 不気味な男 */
	"\x8e\xf3\x95\x74\x82\xcc\x8f\x97", /* 受付の女 */
	"\x8a\xc5\x8c\xec\x95\x77", /* 看護婦 */
	"\x8c\x78\x94\xf5\x88\xf5", /* 警備員 */
	"\x83\x7a\x83\x5a", /* ホセ */
	"\x83\x4d\x83\x7e\x83\x62\x83\x4e", /* ギミック */
	"\x83\x84\x83\x93", /* ヤン */
	"\x8b\xc7\x92\xb7", /* 局長 */
	"\x83\x8d\x83\x8a\x83\x58", /* ロリス */
	"\x83\x74\x83\x42\x83\x8a\x83\x58", /* フィリス */
	"\x83\x72\x83\x62\x83\x4e\x83\x58", /* ビックス */
	"\x83\x4a\x83\x8b\x83\x8d\x83\x58", /* カルロス */
	"\x83\x8b\x83\x62\x83\x4a", /* ルッカ */
	"\x83\x8d\x83\x75", /* ロブ */
	"\x97\xed\x8e\x71", /* 麗子 */
	"\x83\x8a\x83\x93\x83\x5f", /* リンダ */
	"\x82\xc8\x82\xc2\x82\xab", /* なつき */
	"\x83\x4a\x83\x69", /* カナ */
	"\x83\x70\x83\x5a\x83\x8a", /* パセリ */
	"\x83\x4e\x83\x8a\x83\x58", /* クリス */
	"\x83\x47\x83\x8b", /* エル */
};

/*
 * Name entry character tables (Elle UTIL[10], Koihime UTIL[1]).
 * Table words are SJIS byte pairs read little-endian. Kanji sections start
 * with a 0xFFxx marker (xx = SJIS offset of the reading's hiragana from あ)
 * and every section is padded to whole 18-character rows.
 */
#define EK_NAME_ROW 18
#define EK_NAME_SPACE 0x4081
#define EK_NAME_KANJI_MAX 3400

static uint16_t ek_kanji_table[EK_NAME_KANJI_MAX];
static unsigned ek_kanji_len;

static uint16_t sjis_next(uint16_t c)
{
	unsigned hi = c >> 8, lo = (c & 0xff) + 1;
	if (lo == 0x7f)
		lo = 0x80;
	if (lo > 0xfc) {
		lo = 0x40;
		if (++hi == 0xa0)
			hi = 0xe0;
	}
	return (hi << 8) | lo;
}

static void ek_kanji_table_init(void)
{
	if (ek_kanji_len)
		return;
	unsigned n = 0;
	for (unsigned s = 0; s < ARRAY_SIZE(ek_kanji_sections); s++) {
		uint16_t end = s + 1 < ARRAY_SIZE(ek_kanji_sections)
			? ek_kanji_sections[s + 1].first : 0x9873; // after 腕 (end of JIS level 1)
		ek_kanji_table[n++] = 0xff00 | ek_kanji_sections[s].kana;
		unsigned count = 0;
		for (uint16_t c = ek_kanji_sections[s].first; c != end; c = sjis_next(c), count++)
			ek_kanji_table[n++] = (c >> 8) | ((c & 0xff) << 8);
		for (; count % EK_NAME_ROW; count++)
			ek_kanji_table[n++] = EK_NAME_SPACE;
	}
	ek_kanji_len = n;
}

static uint16_t ek_name_char(unsigned table, uint32_t i)
{
	const char *s;
	size_t len;
	switch (table) {
	case 0: s = ek_name_kana; len = sizeof(ek_name_kana) - 1; break;
	case 1:
		ek_kanji_table_init();
		return i < ek_kanji_len ? ek_kanji_table[i] : 0;
	case 2: s = ek_name_alnum; len = sizeof(ek_name_alnum) - 1; break;
	default: return 0;
	}
	if (i >= len / 2)
		return 0;
	return (uint8_t)s[i * 2] | ((uint8_t)s[i * 2 + 1] << 8);
}

static uint8_t *ek_mem_words(uint32_t off, uint32_t nr_words)
{
	if ((size_t)off >= sizeof(struct memory)
			|| (size_t)nr_words * 2 > sizeof(struct memory) - off)
		return NULL;
	return memory_raw + off;
}

// Number of markers skipped before reaching `n` characters from `start`.
static void ek_name_skip(unsigned t, uint32_t start, uint32_t n,
		uint16_t *chars, uint16_t *markers)
{
	uint16_t c = 0, m = 0;
	while (c < n) {
		if (ek_name_char(t, start + c + m) >= 0xff00)
			m++;
		else
			c++;
	}
	*chars = c;
	*markers = m;
}

static void ek_name_append(struct param_list *params)
{
	uint32_t src = vm_expr_param(params, 2);
	uint32_t dst = vm_expr_param(params, 3);
	uint32_t i = vm_expr_param(params, 4);
	uint32_t max = vm_expr_param(params, 5);
	for (; i < max; i++, src += 2) {
		uint8_t *d = ek_mem_words(dst + i * 2, 2);
		uint8_t *s = ek_mem_words(src, 1);
		if (!d || !s)
			return;
		if (!le_get16(d, 0))
			le_put16(d, 2, 0);
		uint16_t c = le_get16(s, 0);
		if (!c)
			return;
		le_put16(d, 0, c);
	}
}

static void ek_name_is_reserved(struct param_list *params)
{
	const char *name = mem_get_cstring(vm_expr_param(params, 2));
	bool reserved = false;
	for (unsigned i = 0; name && i < ARRAY_SIZE(ek_elle_reserved_names); i++) {
		if (!strcmp(name, ek_elle_reserved_names[i]))
			reserved = true;
	}
	mem_set_var16(18, reserved);
}

static void ek_util_name_table(struct param_list *params)
{
	unsigned op = vm_expr_param(params, 1);
	if (op == 5) {
		ek_name_append(params);
		return;
	}
	if (op == 6) {
		ek_name_is_reserved(params);
		return;
	}
	unsigned t = vm_expr_param(params, 2);
	uint32_t idx = vm_expr_param(params, 3);
	uint16_t chars, markers;
	switch (op) {
	case 0: {
		// copy one row of characters into a string buffer
		uint32_t count = vm_expr_param(params, 4);
		uint8_t *dst = ek_mem_words(vm_expr_param(params, 5), count + 1);
		if (!ek_name_char(t, idx) || !dst) {
			mem_set_var16(18, 0);
			break;
		}
		for (uint32_t i = 0; i < count; i++)
			le_put16(dst, i * 2, ek_name_char(t, idx + i));
		le_put16(dst, count * 2, 0);
		mem_set_var16(18, 1);
		break;
	}
	case 1:
		mem_set_var16(18, ek_name_char(t, idx));
		break;
	case 2:
		ek_name_skip(t, idx, vm_expr_param(params, 4), &chars, &markers);
		mem_set_var16(18, markers);
		mem_set_var32(18, chars);
		break;
	case 3: {
		// row number of the n-th section
		uint32_t pos = 0, cells = 0, len = t == 1 ? (ek_kanji_table_init(), ek_kanji_len) : 0;
		for (uint32_t m = 0; m <= idx && pos < len; ) {
			if (ek_name_char(t, pos) >= 0xff00) {
				m++;
				pos++;
			} else {
				pos += EK_NAME_ROW;
				cells += EK_NAME_ROW;
			}
		}
		mem_set_var16(18, cells / EK_NAME_ROW);
		break;
	}
	case 4:
		ek_name_skip(t, 0, idx + 1, &chars, &markers);
		mem_set_var16(18, markers);
		break;
	default:
		WARNING("Util.name_table[%u] not implemented", op);
		mem_set_var16(18, 0);
		break;
	}
}

static void ek_util_1(struct param_list *params)
{
	if (ai5_target_game == GAME_KOIHIME)
		ek_util_name_table(params);
}

static void ek_util_5(struct param_list *params)
{
	// Koihime: reserved-name check on the entered name; accept every name
	if (ai5_target_game == GAME_KOIHIME) {
		mem_set_var16(18, 0);
		return;
	}
	(void)params;
	WARNING("Util.function[5] not implemented");
}

static void ek_util_10(struct param_list *params)
{
	if (ai5_target_game == GAME_ELLE)
		ek_util_name_table(params);
	else
		WARNING("Util.function[10] not implemented");
}

static void ek_util_zero_v16_0(struct param_list *params)
{
	(void)params;
	mem_set_var16(0, 0);
}

static void ek_util_wait_ms(struct param_list *params)
{
	uint32_t ms = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
	if (ms == 0 || ms > 10000)
		return;
	uint32_t start = vm_get_ticks();
	while (vm_get_ticks() - start < ms) {
		if (vm_restart_requested() || input_down(INPUT_ACTIVATE) || input_down(INPUT_CTRL))
			break;
		vm_peek();
		vm_delay(16);
	}
}

static void ek_util_get_ticks(struct param_list *params)
{
	(void)params;
	mem_set_var32(18, vm_get_ticks());
}

struct game game_elle_koihime = {
	.id = GAME_ELLE,
	.surface_sizes = {
		{  640,  480 },
		{ 1280, 1280 },
		{  640,  480 },
		{  640,  960 },
		{  640,  480 },
		{  640,  480 },
		{  640,  480 },
		{  640,  960 },
		{  640,  960 },
		{  640,  480 },
		{    0,    0 }
	},
	.bpp = 16,
	.var4_size = VAR4_SIZE,
	.mem16_size = MEM16_SIZE,
	.handle_event = ai_shimai_handle_event,
	.mem_init = ek_mem_init,
	.mem_restore = ek_mem_restore,
	.init = ek_init,
	.fini = ai_shimai_fini,
	.vm = VM_AI5,
	.expr_op = { DEFAULT_EXPR_OP },
	.stmt_op = { DEFAULT_STMT_OP },
	.sys = {
		[0]  = sys_set_font_size,
		[1]  = sys_display_number,
		[2]  = generic_24bit_cursor,
		[3]  = ai_shimai_anim,
		[4]  = ek_savedata,
		[5]  = generic_24bit_audio,
		[6]  = ai_shimai_voice,
		[7]  = generic_24bit_file,
		[8]  = ek_load_image,
		[9]  = generic_24bit_display,
		[10] = ek_graphics,
		[11] = sys_wait,
		[12] = sys_set_text_colors_direct,
		[13] = sys_farcall,
		[14] = ek_get_cursor_segment,
		[15] = sys_menu_get_no,
		[16] = ai_shimai_get_time,
		[17] = util_noop,
		[18] = sys_check_input,
		[19] = ai_shimai_backlog,
		[20] = util_noop,
		[21] = sys_strlen,
		[22] = ek_overlay,
		[23] = ai_shimai_ime,
		[24] = ek_sys24,
	},
	.util = {
		[0]  = util_shift_screen,
		[1]  = ek_util_1,
		[2]  = util_strcpy,
		[5]  = ek_util_5,
		[6]  = util_noop,
		[10] = ek_util_10,
		[14] = ek_util_zero_v16_0,
		[15] = ek_util_zero_v16_0,
		[18] = ek_util_wait_ms,
		[22] = ek_util_get_ticks,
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
	}
};

/* ======================== Yukinojou (2001 CN) & Yukinojou 2 (2002) ======================== */

#define YUKINO_VAR4_SIZE     4096
#define YUKINO_MEM16_SIZE    8192
#define YUKINO_VAR4_OFF      128
#define YUKINO_SV16_PTR_OFF  (YUKINO_VAR4_OFF + YUKINO_VAR4_SIZE)   /* 0x1080 */
#define YUKINO_VAR16_OFF     (YUKINO_SV16_PTR_OFF + 4)              /* 0x1084 */
#define YUKINO_SYSVAR16_OFF  (YUKINO_VAR16_OFF + 26 * 2)            /* 0x10b8 */
#define YUKINO_VAR32_OFF     (YUKINO_SYSVAR16_OFF + 24 * 2)         /* 0x10e8 */
#define YUKINO_SYSVAR32_OFF  (YUKINO_VAR32_OFF + 26 * 4)            /* 0x1150 */
#define YUKINO_HEAP_OFF      (YUKINO_SYSVAR32_OFF + 62 * 4)         /* 0x1248 */
_Static_assert(YUKINO_SYSVAR16_OFF == 0x10b8);
_Static_assert(YUKINO_SYSVAR32_OFF == 0x1150);
_Static_assert(YUKINO_HEAP_OFF == 0x1248);

static void yukino_mem_restore(void)
{
	mem_set_sysvar16_ptr(YUKINO_SYSVAR16_OFF);
	mem_set_sysvar32(mes_sysvar32_memory, offsetof(struct memory, mem16));
	mem_set_sysvar32(mes_sysvar32_file_data, offsetof(struct memory, file_data));
	mem_set_sysvar32(mes_sysvar32_menu_entry_addresses,
			offsetof(struct memory, menu_entry_addresses));
	mem_set_sysvar32(mes_sysvar32_menu_entry_numbers,
			offsetof(struct memory, menu_entry_numbers));
	mem_set_sysvar32(mes_sysvar32_map_data, 0);

	uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
	mem_set_sysvar16(mes_sysvar16_flags, flags | 4);
	mem_set_sysvar16(0, YUKINO_HEAP_OFF);
}

static void yukino_mem_init_common(uint32_t cg_offset)
{
	memory_ptr.mes_name = memory_raw;
	memory_ptr.var4 = memory_raw + YUKINO_VAR4_OFF;
	memory_ptr.system_var16_ptr = memory_raw + YUKINO_SV16_PTR_OFF;
	memory_ptr.var16 = memory_raw + YUKINO_VAR16_OFF;
	memory_ptr.system_var16 = memory_raw + YUKINO_SYSVAR16_OFF;
	memory_ptr.var32 = memory_raw + YUKINO_VAR32_OFF;
	memory_ptr.system_var32 = memory_raw + YUKINO_SYSVAR32_OFF;

	mem_set_sysvar16(mes_sysvar16_flags, 0x60f);
	mem_set_sysvar16(mes_sysvar16_text_start_x, 0);
	mem_set_sysvar16(mes_sysvar16_text_start_y, 0);
	mem_set_sysvar16(mes_sysvar16_text_end_x, 640);
	mem_set_sysvar16(mes_sysvar16_text_end_y, 480);
	mem_set_sysvar16(mes_sysvar16_font_width, 16);
	mem_set_sysvar16(mes_sysvar16_font_height, 16);
	mem_set_sysvar16(mes_sysvar16_char_space, 16);
	mem_set_sysvar16(mes_sysvar16_line_space, 16);

	mem_set_sysvar32(mes_sysvar32_a6_offset, 0x100000u);
	mem_set_sysvar32(5, 0x500000u);
	mem_set_sysvar32(mes_sysvar32_cg_offset, cg_offset);
	mem_set_sysvar32(11, 0);
	yukino_mem_restore();
}

static void yukinojou_mem_init(void)
{
	yukino_mem_init_common(0x697298u);
}

static void yukinojou2_mem_init(void)
{
	yukino_mem_init_common(0x190000u);
}

static void yukinojou_init(void)
{
	generic_24bit_init();
	memset(&yukino_grad, 0, sizeof(yukino_grad));
	memset(ime_unread, 0, sizeof(ime_unread));
	ime_disable_ticks = 0;
	/* Load Ai5win_CHS.cpk SJIS->CN glyph remap table if CN patch is present */
	if (ai5_encoding_get() != AI5_ENC_CP932) {
		char *cpk = path_get_icase("Ai5win_CHS.cpk");
		if (cpk) {
			ai5_encoding_load_cpk_remap(cpk);
			free(cpk);
		}
	}
}

static void yukino_savedata(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: savedata_resume_load(sys_save_name(params)); break;
	case 1: savedata_resume_save(sys_save_name(params)); break;
	case 2: savedata_load_var4_restore(sys_save_name(params)); break;
	case 3: savedata_save_union_var4(sys_save_name(params)); break;
	case 4: savedata_read(sys_save_name(params), memory_raw, YUKINO_SYSVAR32_OFF + 12 * 4, 50 * 4); break;
	case 5: savedata_write(sys_save_name(params), memory_raw, YUKINO_SYSVAR32_OFF + 12 * 4, 50 * 4); break;
	case 6: memset(memory_raw + YUKINO_VAR4_OFF, 0, YUKINO_VAR4_SIZE); break;
	case 7:
		if (params->nr_params >= 4) {
			unsigned start = vm_expr_param(params, 2);
			unsigned count = vm_expr_param(params, 3);
			unsigned max_h = YUKINO_MEM16_SIZE - YUKINO_HEAP_OFF;
			if (start < max_h && count <= max_h - start)
				savedata_read(sys_save_name(params), memory_raw, YUKINO_HEAP_OFF + start, count);
		}
		break;
	case 8:
		if (params->nr_params >= 4) {
			unsigned start = vm_expr_param(params, 2);
			unsigned count = vm_expr_param(params, 3);
			unsigned max_h = YUKINO_MEM16_SIZE - YUKINO_HEAP_OFF;
			if (start < max_h && count <= max_h - start)
				savedata_write(sys_save_name(params), memory_raw, YUKINO_HEAP_OFF + start, count);
		}
		break;
	default:
		WARNING("yukino System.SaveData.function[%u] not implemented", vm_expr_param(params, 0));
		break;
	}
}

static void yukino_sys21(struct param_list *params)
{
	if (params->nr_params >= 1) {
		uint32_t addr = vm_expr_param(params, 0);
		if (addr >= offsetof(struct memory, file_data) && addr < sizeof(struct memory)) {
			uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
			mem_set_sysvar16(mes_sysvar16_flags, flags | 2);
			sys_farcall(params);
			return;
		}
	}
	sys_strlen(params);
}

static void yukino_file(struct param_list *params)
{
	if (params->nr_params >= 2 && params->params[0].type == MES_PARAM_STRING) {
		sys_load_file(params);
		return;
	}
	if (params->nr_params >= 2 && params->params[0].type == MES_PARAM_EXPRESSION
			&& vm_expr_param(params, 0) == 2) {
		/* yukinojou2 SYS[7](2, "name.a6"): load .A6 hotspot file into a6_offset */
		const char *name = vm_string_param(params, 1);
		uint32_t off = mem_get_sysvar32(mes_sysvar32_a6_offset);
		if (off == 0) {
			off = 0x100000u;
			mem_set_sysvar32(mes_sysvar32_a6_offset, off);
		}
		if (off >= offsetof(struct memory, file_data))
			off -= (uint32_t)offsetof(struct memory, file_data);
		struct archive_data *data = asset_data_load(name);
		if (data) {
			if (off < MEMORY_FILE_DATA_SIZE && data->size <= MEMORY_FILE_DATA_SIZE - off)
				vm_load_file(data, off);
			archive_data_release(data);
		}
		return;
	}
	sys_file(params);
}

static void yukino_anim(struct param_list *params)
{
	if (params->nr_params == 0)
		return;
	uint32_t sub = vm_expr_param(params, 0);
	/* yukinojou2 SYS[3](10, "filename.a", bank): load animation file into bank.
	 * Do NOT overwrite memory.file_data[0] (active MES bytecode) when sv32[data_offset] == 0. */
	if (sub == 10)
		return;
	/* Yukinojou / Yukinojou 2 use a 32-bit-offset .A header (not classic 16-bit ANIM_A);
	 * keep stream control safe without spamming invalid draw call errors. */
	if (sub == 4) {
		/* wait-for-anim-end: return immediately so opening/scenes don't hang */
		return;
	}
}

static void yukino_graphics_blend_masked(struct param_list *params)
{
	if (params->nr_params < 10)
		return;
	int src_x = (int)vm_expr_param(params, 1);
	int src_y = (int)vm_expr_param(params, 2);
	int w = ((int)vm_expr_param(params, 3) - src_x) + 1;
	int h = ((int)vm_expr_param(params, 4) - src_y) + 1;
	unsigned src_i = vm_expr_param(params, 5);
	int dst_x = (int)vm_expr_param(params, 6);
	int dst_y = (int)vm_expr_param(params, 7);
	unsigned dst_i = vm_expr_param(params, 8);
	if (w <= 0 || h <= 0)
		return;
	uint64_t mask_off = (uint64_t)vm_expr_param(params, 9) + 4ULL;
	uint64_t mask_x_off = (params->nr_params >= 11) ? (uint64_t)vm_expr_param(params, 10) : 0;
	uint64_t mask_stride_extra = (params->nr_params >= 12) ? (uint64_t)vm_expr_param(params, 11) : 0;
	uint64_t base = mask_off + mask_x_off;
	uint64_t row_stride = (uint64_t)w + mask_stride_extra;
	if (base > sizeof(struct memory) || (uint64_t)h * row_stride > sizeof(struct memory) - base) {
		/* Fallback: relative to memory.file_data if caller omitted file_data offset */
		uint64_t fd_base = (uint64_t)offsetof(struct memory, file_data) + base;
		if (fd_base > sizeof(struct memory) || (uint64_t)h * row_stride > sizeof(struct memory) - fd_base)
			return;
		base = fd_base;
	}
	if (mask_stride_extra == 0) {
		gfx_blend_masked(src_x, src_y, w, h, src_i, dst_x, dst_y, dst_i, memory_raw + (size_t)base);
		return;
	}
	/* Strided masked blend (Ai5win.exe 0x41ec10) */
	SDL_Surface *src = gfx_get_surface(src_i);
	SDL_Surface *dst = gfx_get_surface(dst_i);
	if (!src || !dst || src->format->BytesPerPixel != 3 || dst->format->BytesPerPixel != 3)
		return;
	uint8_t *m = memory_raw + (size_t)base;
	if (SDL_MUSTLOCK(src)) SDL_LockSurface(src);
	if (SDL_MUSTLOCK(dst)) SDL_LockSurface(dst);
	for (int y = 0; y < h; y++) {
		int sy = src_y + y, dy = dst_y + y;
		if (sy < 0 || sy >= src->h || dy < 0 || dy >= dst->h)
			continue;
		uint8_t *sp = (uint8_t *)src->pixels + sy * src->pitch + src_x * 3;
		uint8_t *dp = (uint8_t *)dst->pixels + dy * dst->pitch + dst_x * 3;
		uint8_t *mp = m + (size_t)y * (size_t)row_stride;
		for (int x = 0; x < w; x++) {
			int sx = src_x + x, dx = dst_x + x;
			if (sx < 0 || sx >= src->w || dx < 0 || dx >= dst->w)
				continue;
			uint8_t a = mp[x];
			if (a == 0)
				continue;
			if (a == 255) {
				dp[x * 3 + 0] = sp[x * 3 + 0];
				dp[x * 3 + 1] = sp[x * 3 + 1];
				dp[x * 3 + 2] = sp[x * 3 + 2];
			} else {
				uint32_t ia = 255 - a;
				dp[x * 3 + 0] = (uint8_t)((sp[x * 3 + 0] * a + dp[x * 3 + 0] * ia) / 255);
				dp[x * 3 + 1] = (uint8_t)((sp[x * 3 + 1] * a + dp[x * 3 + 1] * ia) / 255);
				dp[x * 3 + 2] = (uint8_t)((sp[x * 3 + 2] * a + dp[x * 3 + 2] * ia) / 255);
			}
		}
	}
	if (SDL_MUSTLOCK(dst)) SDL_UnlockSurface(dst);
	if (SDL_MUSTLOCK(src)) SDL_UnlockSurface(src);
	if (dst_i == 0)
		gfx_screen_dirty();
}

static void yukino_graphics(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: sys_graphics_copy(params); break;
	case 1: sys_graphics_copy_masked24(params); break;
	case 2: sys_graphics_fill_bg(params); break;
	case 3: sys_graphics_copy_swap(params); break;
	case 4: sys_graphics_swap_bg_fg(params); break;
	case 5:
		/* Yukinojou Ai5win.exe 0x41e300: 12-param 3-surface masked compose */
		if (params->nr_params >= 12)
			generic_24bit_compose24(params);
		else
			sys_graphics_copy(params);
		break;
	case 6: {
		/* Yukinojou Ai5win.exe 0x41e8d0: 10-param alpha blend (0..16) */
		vm_timer_t timer = vm_timer_create();
		sys_graphics_blend(params);
		if (!input_down(INPUT_CTRL))
			vm_timer_tick(&timer, config.transition_speed * 16);
		break;
	}
	case 7:
		yukino_graphics_blend_masked(params);
		break;
	case 8:
		if (params->nr_params >= 12)
			generic_24bit_compose24(params);
		break;
	case 9:
		if (params->nr_params >= 10)
			sys_graphics_blend(params);
		break;
	default:
		WARNING("yukino System.Graphics.function[%u] not implemented",
				vm_expr_param(params, 0));
		break;
	}
}

static void yukino_util_80(struct param_list *params)
{
	if (params->nr_params < 12)
		return;
	yukino_grad.src_x = (int)vm_expr_param(params, 1);
	yukino_grad.src_y = (int)vm_expr_param(params, 2);
	yukino_grad.w     = ((int)vm_expr_param(params, 3) - yukino_grad.src_x) + 1;
	yukino_grad.h     = ((int)vm_expr_param(params, 4) - yukino_grad.src_y) + 1;
	yukino_grad.src_i = vm_expr_param(params, 5);
	yukino_grad.bg_x  = (int)vm_expr_param(params, 6);
	yukino_grad.bg_y  = (int)vm_expr_param(params, 7);
	yukino_grad.bg_i  = vm_expr_param(params, 8);
	yukino_grad.dst_x = (int)vm_expr_param(params, 9);
	yukino_grad.dst_y = (int)vm_expr_param(params, 10);
	yukino_grad.dst_i = vm_expr_param(params, 11);
	yukino_grad.active = (yukino_grad.w > 0 && yukino_grad.h > 0);
}

static void yukino_util_81(struct param_list *params)
{
	if (!yukino_grad.active || params->nr_params < 4)
		return;
	int w = (int)vm_expr_param(params, 1);
	int h = (int)vm_expr_param(params, 2);
	uint32_t tbl_off = vm_expr_param(params, 3);
	if (w <= 0 || h <= 0)
		return;
	uint32_t col = mem_get_sysvar32(19) & 0xffu;
	uint64_t need = (uint64_t)(h - 1) * 256ULL + (uint64_t)col + 1ULL;
	uint64_t base = (uint64_t)tbl_off;
	if (base > sizeof(struct memory) || need > sizeof(struct memory) - base) {
		base = (uint64_t)offsetof(struct memory, file_data) + (uint64_t)tbl_off;
		if (base > sizeof(struct memory) || need > sizeof(struct memory) - base)
			return;
	}
	SDL_Surface *src = gfx_get_surface(yukino_grad.src_i);
	SDL_Surface *bg  = gfx_get_surface(yukino_grad.bg_i);
	SDL_Surface *dst = gfx_get_surface(yukino_grad.dst_i);
	if (!src || !bg || !dst || src->format->BytesPerPixel != 3
			|| bg->format->BytesPerPixel != 3 || dst->format->BytesPerPixel != 3)
		return;

	const uint8_t *tbl = memory_raw + (size_t)base + col;
	if (SDL_MUSTLOCK(src)) SDL_LockSurface(src);
	if (SDL_MUSTLOCK(bg))  SDL_LockSurface(bg);
	if (SDL_MUSTLOCK(dst)) SDL_LockSurface(dst);
	for (int y = 0; y < h; y++) {
		int sy = yukino_grad.src_y + y;
		int by = yukino_grad.bg_y + y;
		int dy = yukino_grad.dst_y + y;
		if (sy < 0 || sy >= src->h || by < 0 || by >= bg->h || dy < 0 || dy >= dst->h)
			continue;
		uint8_t a = tbl[(size_t)y * 256];
		uint8_t *sp = (uint8_t *)src->pixels + sy * src->pitch;
		uint8_t *bp = (uint8_t *)bg->pixels  + by * bg->pitch;
		uint8_t *dp = (uint8_t *)dst->pixels + dy * dst->pitch;
		for (int x = 0; x < w; x++) {
			int sx = yukino_grad.src_x + x;
			int bx = yukino_grad.bg_x + x;
			int dx = yukino_grad.dst_x + x;
			if (sx < 0 || sx >= src->w || bx < 0 || bx >= bg->w || dx < 0 || dx >= dst->w)
				continue;
			uint8_t *spx = sp + sx * 3;
			uint8_t *bpx = bp + bx * 3;
			uint8_t *dpx = dp + dx * 3;
			if (a == 0) {
				dpx[0] = spx[0]; dpx[1] = spx[1]; dpx[2] = spx[2];
			} else if (a == 255) {
				dpx[0] = bpx[0]; dpx[1] = bpx[1]; dpx[2] = bpx[2];
			} else {
				uint32_t ia = 255 - a;
				dpx[0] = (uint8_t)((bpx[0] * a + spx[0] * ia) / 255);
				dpx[1] = (uint8_t)((bpx[1] * a + spx[1] * ia) / 255);
				dpx[2] = (uint8_t)((bpx[2] * a + spx[2] * ia) / 255);
			}
		}
	}
	if (SDL_MUSTLOCK(dst)) SDL_UnlockSurface(dst);
	if (SDL_MUSTLOCK(bg))  SDL_UnlockSurface(bg);
	if (SDL_MUSTLOCK(src)) SDL_UnlockSurface(src);
	if (yukino_grad.dst_i == 0) {
		gfx_screen_dirty();
		gfx_update();
	}
}

static void yukino_util_84(struct param_list *params)
{
	/* yukinojou2 UTIL[84](name, dst_off): load mask/data file from BG or DATA archive */
	if (params->nr_params < 3 || params->params[1].type != MES_PARAM_STRING)
		return;
	const char *name = vm_string_param(params, 1);
	uint32_t dst_off = vm_expr_param(params, 2);
	struct archive_data *data = asset_data_load(name);
	if (!data)
		data = _asset_cg_load(name);
	if (!data)
		return;
	uint64_t off = dst_off;
	if (off == 0) {
		off = 0x500000u;
		mem_set_sysvar32(5, (uint32_t)off);
	}
	if (off < offsetof(struct memory, file_data))
		off += offsetof(struct memory, file_data);
	if (off >= offsetof(struct memory, file_data) + 0x40000u
			&& off <= sizeof(struct memory) && data->size <= sizeof(struct memory) - off)
		memcpy(memory_raw + (size_t)off, data->data, data->size);
	archive_data_release(data);
}

static void yukino_util_3(struct param_list *params)
{
	/* yukinojou2 UTIL[3](x1, y1, x2, y2, src, dx, dy, dst): screen copy/transition */
	if (params->nr_params >= 9) {
		sys_graphics_copy(params);
		gfx_update();
	}
}

static void yukino_util_27(struct param_list *params)
{
	/* yukinojou2 UTIL[27](fg_x, fg_y, fg_x2, fg_y2, fg, bg_x, bg_y, bg, dx, dy, dst): masked compose */
	if (params->nr_params >= 12)
		generic_24bit_compose24(params);
}

static void yukino2_util_50(struct param_list *params)
{
	if (params->nr_params < 4 || mem_get_var4(0x0fc1) != 0)
		return;
	unsigned layer = vm_expr_param(params, 1);
	if (vm_expr_param(params, 3) == 255)
		return;

	// The script uses flag 0x0fc2 to choose a background copy instead of an overlay.
	if (layer == 0 || (layer == 255
			&& mem_get_sysvar16(mes_sysvar16_cg_x) == 0
			&& mem_get_sysvar16(mes_sysvar16_cg_y) == 0
			&& mem_get_sysvar16(mes_sysvar16_cg_w) == gfx_view.w
			&& mem_get_sysvar16(mes_sysvar16_cg_h) == gfx_view.h))
		mem_set_var4(0x0fc2, 2);
}

static void yukino2_stmt_line_mark(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
}

static void yukino2_stmt_mes_point(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
}

struct game game_yukinojou = {
	.id = GAME_YUKINOJOU,
	.surface_sizes = {
		[0] = {  640,  480 },
		[1] = {  640, 1440 },
		[2] = {  640,  480 },
		[3] = {  640,  960 },
		[4] = {  272,  184 },
		[5] = {  640,  700 },
		[6] = {  640,  480 },
		[7] = {  640,  480 },
		[8] = { 1264, 2068 },
		[9] = {  640,  480 },
	},
	.bpp = 24,
	.var4_size = YUKINO_VAR4_SIZE,
	.mem16_size = YUKINO_MEM16_SIZE,
	.handle_event = ai_shimai_handle_event,
	.mem_init = yukinojou_mem_init,
	.mem_restore = yukino_mem_restore,
	.init = yukinojou_init,
	.fini = ai_shimai_fini,
	.vm = VM_AI5,
	.expr_op = { DEFAULT_EXPR_OP },
	.stmt_op = { DEFAULT_STMT_OP },
	.sys = {
		[0]  = sys_set_font_size,
		[1]  = sys_display_number,
		[2]  = generic_24bit_cursor,
		[3]  = yukino_anim,
		[4]  = yukino_savedata,
		[5]  = generic_24bit_audio,
		[6]  = ai_shimai_voice,
		[7]  = yukino_file,
		[8]  = ek_load_image,
		[9]  = generic_24bit_display,
		[10] = yukino_graphics,
		[11] = sys_wait,
		[12] = sys_set_text_colors_direct,
		[13] = sys_farcall,
		[14] = ek_get_cursor_segment,
		[15] = sys_menu_get_no,
		[16] = ai_shimai_get_time,
		[17] = util_noop,
		[18] = sys_check_input,
		[19] = ai_shimai_backlog,
		[20] = util_noop,
		[21] = yukino_sys21,
		[22] = util_noop,
		[23] = ai_shimai_ime,
		[24] = util_noop,
	},
	.util = {
		[0]   = util_shift_screen,
		[2]   = util_strcpy,
		[3]   = yukino_util_3,
		[4]   = util_noop,
		[5]   = util_noop,
		[27]  = yukino_util_27,
		[28]  = util_noop,
		[33]  = util_noop,
		[34]  = util_noop,
		[35]  = util_noop,
		[39]  = util_noop,
		[43]  = util_noop,
		[50]  = util_noop,
		[53]  = util_noop,
		[80]  = yukino_util_80,
		[81]  = yukino_util_81,
		[84]  = yukino_util_84,
		[85]  = util_noop,
		[205] = util_noop,
		[206] = util_noop,
		[207] = util_noop,
		[208] = util_noop,
		[267] = util_noop,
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
	}
};

struct game game_yukinojou2 = {
	.id = GAME_YUKINOJOU2,
	.surface_sizes = {
		[0]  = {  640,  480 },
		[1]  = {  640, 1440 },
		[2]  = {  640,  480 },
		[3]  = {  640,  960 },
		[4]  = {  272,  208 },
		[5]  = {  640,  700 },
		[6]  = {  640,  480 },
		[7]  = {  640,  480 },
		[8]  = { 1144, 2380 },
		[9]  = {  640,  480 },
		[10] = {  436,  368 },
		[11] = {  128,  384 },
		[12] = {  128,  384 },
		[13] = {  128,  384 },
		[14] = {  640,  984 },
	},
	.bpp = 24,
	.var4_size = YUKINO_VAR4_SIZE,
	.mem16_size = YUKINO_MEM16_SIZE,
	.handle_event = ai_shimai_handle_event,
	.mem_init = yukinojou2_mem_init,
	.mem_restore = yukino_mem_restore,
	.init = generic_24bit_init,
	.fini = ai_shimai_fini,
	.vm = VM_AI5,
	.expr_op = { DEFAULT_EXPR_OP },
	.stmt_op = {
		DEFAULT_STMT_OP,
		[0x15] = yukino2_stmt_line_mark,
		[0x16] = yukino2_stmt_mes_point,
	},
	.sys = {
		[0]  = sys_set_font_size,
		[1]  = sys_display_number,
		[2]  = generic_24bit_cursor,
		[3]  = yukino_anim,
		[4]  = yukino_savedata,
		[5]  = generic_24bit_audio,
		[6]  = ai_shimai_voice,
		[7]  = yukino_file,
		[8]  = ek_load_image,
		[9]  = generic_24bit_display,
		[10] = yukino_graphics,
		[11] = sys_wait,
		[12] = sys_set_text_colors_direct,
		[13] = sys_farcall,
		[14] = yukino2_get_cursor_segment,
		[15] = sys_menu_get_no,
		[16] = ai_shimai_get_time,
		[17] = util_noop,
		[18] = sys_check_input,
		[19] = ai_shimai_backlog,
		[20] = util_noop,
		[21] = yukino_sys21,
		[22] = util_noop,
		[23] = ai_shimai_ime,
		[24] = util_noop,
	},
	.util = {
		[0]   = util_shift_screen,
		[2]   = util_strcpy,
		[3]   = yukino_util_3,
		[4]   = util_noop,
		[5]   = util_noop,
		[27]  = yukino_util_27,
		[28]  = util_noop,
		[33]  = util_noop,
		[34]  = util_noop,
		[35]  = util_noop,
		[39]  = util_noop,
		[43]  = util_noop,
		[50]  = yukino2_util_50,
		[53]  = util_noop,
		[80]  = yukino_util_80,
		[81]  = yukino_util_81,
		[84]  = yukino_util_84,
		[85]  = util_noop,
		[205] = util_noop,
		[206] = util_noop,
		[207] = util_noop,
		[208] = util_noop,
		[267] = util_noop,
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
	}
};
