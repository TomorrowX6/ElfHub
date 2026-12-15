/* Copyright (C) 2026 ElfHub Contributors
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
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "nulib.h"
#include "nulib/file.h"
#include "nulib/little_endian.h"
#include "nulib/string.h"
#include "nulib/utfsjis.h"
#include "ai5/anim.h"
#include "ai5/arc.h"
#include "ai5/mes.h"

#include "ai5.h"
#include "ai5_ai_translate.h"
#include "ai5_encoding.h"
#include "anim.h"
#include "asset.h"
#include "audio.h"
#include "backlog.h"
#include "cursor.h"
#include "game.h"
#include "gfx_private.h"
#include "input.h"
#include "memory.h"
#include "menu.h"
#include "savedata.h"
#include "sys.h"
#include "texthook.h"
#include "vm_private.h"

/*
 * Refrain Blue (リフレインブルー / 蓝色乐章) — AI5WIN 24-bit Engine Profile
 *
 * Verified against AI5WIN.exe disassembly (1999 CD, 2019 Win10 DMM reissue,
 * refrain-blue-tool .chs patch, and AI5WIN_chs.exe inline PE font patch).
 */

#define MES_NAME_SIZE 128
#define VAR4_SIZE     4096
#define MEM16_SIZE    8192

#define VAR4_OFF      MES_NAME_SIZE
#define SV16_PTR_OFF  (VAR4_OFF + VAR4_SIZE)       /* 0x1080 */
#define VAR16_OFF     (SV16_PTR_OFF + 4)           /* 0x1084 */
#define SYSVAR16_OFF  (VAR16_OFF + 26 * 2)         /* 0x10b8 */
#define VAR32_OFF     (SYSVAR16_OFF + 24 * 2)      /* 0x10e8 */
#define SYSVAR32_OFF  (VAR32_OFF + 26 * 4)         /* 0x1150 */
#define HEAP_OFF      (SYSVAR32_OFF + 62 * 4)      /* 0x1248 */

_Static_assert(HEAP_OFF == 0x1248, "Refrain Blue HEAP_OFF must be 0x1248");
_Static_assert(MEM16_SIZE <= MEMORY_MEM16_MAX_SIZE, "MEM16_SIZE overflow");
_Static_assert(VAR4_SIZE <= MEMORY_VAR4_MAX_SIZE, "VAR4_SIZE overflow");
_Static_assert(GFX_DIRECT_FORMAT == SDL_PIXELFORMAT_RGB24, "Expected RGB24 direct surfaces");

/* Extended sysvar16 slots inside sysvar32[12..61] */
#define RB_SV16_FONT_W          100 /* +0x1180 */
#define RB_SV16_FONT_H          101 /* +0x1182 */
#define RB_SV16_CHAR_ADV        102 /* +0x1184 */
#define RB_SV16_LINE_ADV        103 /* +0x1186 */
#define RB_SV16_RUBY_W          104 /* +0x1188 */
#define RB_SV16_RUBY_H          105 /* +0x118a */
#define RB_SV16_PAL_INDEX       108 /* +0x1190 */
#define RB_SV16_TEXT_DELAY      109 /* +0x1192 */
#define RB_SV16_TEXT_SPEED      119 /* +0x11a6 */
#define RB_SV16_CFG_TEXT_DELAY  145 /* +0x11da */
#define RB_SV16_CFG_TEXT_SPEED  146 /* +0x11dc */
#define RB_SV16_READ_FLAG_IDX   187 /* +0x122e */

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ------------------------------------------------------------------------- */
/* Static Runtime State (reset on every rb_mem_init for Android multi-run)   */
/* ------------------------------------------------------------------------- */

struct rb_font_slot {
	/* DATA.ARC file_data offsets recorded from sys[7] */
	uint32_t data_tbl_off;
	uint32_t data_fnt_off;
	uint16_t *data_lookup; /* 65536 entries: glyph index or 0xFFFF */
	bool data_tbl_valid;
	bool data_fnt_valid;

	/* PE patched font buffers (AI5WIN_chs.exe / font_inject.py) */
	uint16_t *pe_lookup;  /* 65536 entries: glyph index or 0xFFFF */
	uint8_t *pe_fnt;
	size_t pe_fnt_size;
	bool pe_valid;

	/* Lazy fallback buffers directly from DATA.ARC */
	uint16_t *fb_lookup;
	uint8_t *fb_fnt;
	size_t fb_fnt_size;
	bool fb_tried;
	bool fb_valid;
};

static struct rb_font_slot rb_fonts[3];
static uint32_t rb_ruby_tbl_off = 0;
static uint16_t *rb_ruby_lookup = NULL;
static bool rb_ruby_tbl_valid = false;

/* refrain-blue-tool v0.2.2 PE .chs section */
static uint16_t *rb_chs_lookup = NULL; /* 65536 entries, 0xFFFF = unmapped */
static uint8_t *rb_chs_fnt = NULL;
static size_t rb_chs_fnt_size = 0;
static bool rb_chs_valid = false;

/* Backlog runtime state */
#define RB_BACKLOG_MAX_SUBVOICES 6
#define RB_BACKLOG_MAX_ENTRIES   16
#define RB_BACKLOG_VOICE_LEN     255
#define RB_HITBOX_MAX            16

static uint8_t rb_backlog_line_count = 0;
static unsigned rb_backlog_subvoice_idx = 0;
static uint32_t rb_backlog_has_voice[RB_BACKLOG_MAX_ENTRIES];
static uint32_t rb_backlog_has_subvoice[RB_BACKLOG_MAX_ENTRIES];
static char rb_backlog_voices[RB_BACKLOG_MAX_SUBVOICES][RB_BACKLOG_MAX_ENTRIES][RB_BACKLOG_VOICE_LEN];
static bool rb_backlog_replaying = false;
static bool rb_replaying_backlog = false;

struct rb_hitbox {
	uint16_t id;
	uint16_t x1, y1, x2, y2;
};
static struct rb_hitbox rb_hitboxes[RB_HITBOX_MAX];

/* Wave ripple state (sys[10] cases 10 & 11) */
#define RB_WAVE_TABLES 16
#define RB_WAVE_ROWS   480
static int16_t rb_wave_table[RB_WAVE_TABLES * RB_WAVE_ROWS];
static int rb_wave_period = 0;
static int rb_wave_amp = 1;

/* Anim / Voice / Config state */
static bool rb_last_stopped_stream_was_0 = false;
static bool rb_men_voice_on = true;
static bool rb_girls_voice_on = true;
static bool rb_other_voice_on = true;
static char rb_movie_name[STRING_PARAM_SIZE];
static char rb_movie_audio[STRING_PARAM_SIZE];
static bool rb_movie_opened = false;

static void rb_free_font_buffers(void)
{
	free(rb_chs_lookup);
	rb_chs_lookup = NULL;
	free(rb_chs_fnt);
	rb_chs_fnt = NULL;
	rb_chs_fnt_size = 0;
	rb_chs_valid = false;

	for (int i = 0; i < 3; i++) {
		free(rb_fonts[i].data_lookup);
		free(rb_fonts[i].pe_lookup);
		free(rb_fonts[i].pe_fnt);
		free(rb_fonts[i].fb_lookup);
		free(rb_fonts[i].fb_fnt);
	}
	memset(rb_fonts, 0, sizeof(rb_fonts));

	free(rb_ruby_lookup);
	rb_ruby_lookup = NULL;
	rb_ruby_tbl_off = 0;
	rb_ruby_tbl_valid = false;
}

static void rb_reset_state(void)
{
	rb_free_font_buffers();
	rb_backlog_line_count = 0;
	rb_backlog_subvoice_idx = 0;
	memset(rb_backlog_has_voice, 0, sizeof(rb_backlog_has_voice));
	memset(rb_backlog_has_subvoice, 0, sizeof(rb_backlog_has_subvoice));
	memset(rb_backlog_voices, 0, sizeof(rb_backlog_voices));
	rb_backlog_replaying = false;
	rb_replaying_backlog = false;

	for (int i = 0; i < RB_HITBOX_MAX; i++) {
		rb_hitboxes[i] = (struct rb_hitbox) { 0xffff, 641, 481, 640, 480 };
	}

	memset(rb_wave_table, 0, sizeof(rb_wave_table));
	rb_wave_period = 0;
	rb_wave_amp = 1;

	rb_last_stopped_stream_was_0 = false;
	rb_men_voice_on = true;
	rb_girls_voice_on = true;
	rb_other_voice_on = true;
	rb_movie_name[0] = '\0';
	rb_movie_audio[0] = '\0';
	rb_movie_opened = false;
}

/* ------------------------------------------------------------------------- */
/* Memory Init / Restore / Config Defaults                                   */
/* ------------------------------------------------------------------------- */

static void rb_apply_config_defaults(void)
{
	/* Speed table 0..4: {(24,6), (16,12), (8,16), (2,32), (0,48)}, default = 3 */
	mem_set_sysvar16(RB_SV16_TEXT_DELAY, 2);
	mem_set_sysvar16(RB_SV16_TEXT_SPEED, 32);
	mem_set_sysvar16(RB_SV16_CFG_TEXT_DELAY, 2);
	mem_set_sysvar16(RB_SV16_CFG_TEXT_SPEED, 32);
	mem_set_var4(2013, 0);
	rb_men_voice_on = true;
	rb_girls_voice_on = true;
	rb_other_voice_on = true;
}

static void rb_mem_restore(void)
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
	mem_set_sysvar16(mes_sysvar16_flags, flags | 0x0004);
	mem_set_sysvar16(0, HEAP_OFF);
}

static void rb_mem_init(void)
{
	rb_reset_state();

	memory_ptr.mes_name = memory_raw;
	memory_ptr.var4 = memory_raw + VAR4_OFF;
	memory_ptr.system_var16_ptr = memory_raw + SV16_PTR_OFF;
	memory_ptr.var16 = memory_raw + VAR16_OFF;
	memory_ptr.system_var16 = memory_raw + SYSVAR16_OFF;
	memory_ptr.var32 = memory_raw + VAR32_OFF;
	memory_ptr.system_var32 = memory_raw + SYSVAR32_OFF;

	mem_set_sysvar16(mes_sysvar16_flags, 0x000f);
	mem_set_sysvar16(mes_sysvar16_text_start_x, 0);
	mem_set_sysvar16(mes_sysvar16_text_start_y, 0);
	mem_set_sysvar16(mes_sysvar16_text_end_x, 640);
	mem_set_sysvar16(mes_sysvar16_text_end_y, 480);
	mem_set_sysvar16(mes_sysvar16_font_width, 16);
	mem_set_sysvar16(mes_sysvar16_font_height, 16);
	mem_set_sysvar16(mes_sysvar16_char_space, 16);
	mem_set_sysvar16(mes_sysvar16_line_space, 16);

	mem_set_sysvar32(mes_sysvar32_cg_offset, 0x20000);
	mem_set_sysvar32(11, 0);

	mem_set_sysvar16(RB_SV16_FONT_W, 24);
	mem_set_sysvar16(RB_SV16_FONT_H, 34);
	mem_set_sysvar16(RB_SV16_CHAR_ADV, 24);
	mem_set_sysvar16(RB_SV16_LINE_ADV, 34);
	mem_set_sysvar16(RB_SV16_RUBY_W, 12);
	mem_set_sysvar16(RB_SV16_RUBY_H, 16);
	rb_apply_config_defaults();

	rb_mem_restore();
}

/* ------------------------------------------------------------------------- */
/* PE Font Patch Loader (.chs section & inline 0x44958d / 0x449ef8 patches)  */
/* ------------------------------------------------------------------------- */

struct pe_sect {
	char name[9];
	uint32_t vsize;
	uint32_t va;
	uint32_t rsize;
	uint32_t raw;
};

static bool pe_va_to_raw(uint32_t img_base, const struct pe_sect *sects, unsigned nsect,
		uint32_t va, size_t file_size, size_t *out_raw, size_t *out_avail)
{
	if (va < img_base)
		return false;
	uint32_t rva = va - img_base;
	for (unsigned i = 0; i < nsect; i++) {
		uint32_t span = sects[i].rsize > sects[i].vsize ? sects[i].rsize : sects[i].vsize;
		if (rva >= sects[i].va && (rva - sects[i].va) < span) {
			uint32_t off = rva - sects[i].va;
			if (off >= sects[i].rsize)
				return false;
			uint64_t raw = (uint64_t)sects[i].raw + off;
			if (raw >= (uint64_t)file_size)
				return false;
			uint64_t sect_end = (uint64_t)sects[i].raw + sects[i].rsize;
			if (sect_end > (uint64_t)file_size)
				sect_end = (uint64_t)file_size;
			*out_raw = (size_t)raw;
			*out_avail = (size_t)(sect_end - raw);
			return true;
		}
	}
	return false;
}

static uint16_t *build_tbl_lookup(const uint8_t *tbl, size_t tbl_bytes, unsigned *out_count)
{
	uint16_t *lut = xmalloc(65536 * sizeof(uint16_t));
	memset(lut, 0xff, 65536 * sizeof(uint16_t));
	unsigned count = 0;
	for (size_t off = 0; off + 2 <= tbl_bytes; off += 2, count++) {
		uint16_t code = le_get16(tbl, off);
		if (code == 0)
			break;
		if (lut[code] == 0xffff && count < 0xffff)
			lut[code] = (uint16_t)count;
	}
	if (out_count)
		*out_count = count;
	return lut;
}

static bool rb_try_load_pe_fonts(const char *exe_path)
{
	if (!exe_path || !exe_path[0])
		return false;
	size_t pe_size = 0;
	uint8_t *pe = file_read(exe_path, &pe_size);
	if (!pe)
		return false;

	bool loaded = false;
	if (pe_size < 0x100 || pe[0] != 'M' || pe[1] != 'Z')
		goto out;
	uint32_t pe_off = le_get32(pe, 0x3c);
	if ((size_t)pe_off + 24 > pe_size || memcmp(pe + pe_off, "PE\0\0", 4) != 0)
		goto out;
	uint16_t nsect = le_get16(pe, pe_off + 6);
	uint16_t opt_sz = le_get16(pe, pe_off + 20);
	if (nsect == 0 || nsect > 64 || opt_sz < 32)
		goto out;
	size_t opt_off = (size_t)pe_off + 24;
	size_t sect_off = opt_off + opt_sz;
	if (sect_off + (size_t)nsect * 40 > pe_size)
		goto out;
	if (le_get16(pe, opt_off) != 0x10b) /* PE32 */
		goto out;
	uint32_t img_base = le_get32(pe, opt_off + 28);

	struct pe_sect sects[64];
	for (unsigned i = 0; i < nsect; i++) {
		size_t p = sect_off + i * 40;
		memcpy(sects[i].name, pe + p, 8);
		sects[i].name[8] = '\0';
		sects[i].vsize = le_get32(pe, p + 8);
		sects[i].va    = le_get32(pe, p + 12);
		sects[i].rsize = le_get32(pe, p + 16);
		sects[i].raw   = le_get32(pe, p + 20);
	}

	/* 1. Check refrain-blue-tool v0.2.2 ".chs" section */
	for (unsigned i = 0; i < nsect; i++) {
		if (!strcmp(sects[i].name, ".chs")) {
			uint64_t lut_raw = (uint64_t)sects[i].raw + 0x3000;
			uint64_t fnt_raw = (uint64_t)sects[i].raw + 0x23000;
			uint64_t sect_end = (uint64_t)sects[i].raw + sects[i].rsize;
			if (sect_end > (uint64_t)pe_size)
				sect_end = (uint64_t)pe_size;
			if (lut_raw + 0x20000 <= sect_end && fnt_raw < sect_end) {
				rb_chs_lookup = xmalloc(65536 * sizeof(uint16_t));
				for (unsigned c = 0; c < 65536; c++)
					rb_chs_lookup[c] = le_get16(pe, (size_t)(lut_raw + c * 2));
				rb_chs_fnt_size = (size_t)(sect_end - fnt_raw);
				rb_chs_fnt = xmalloc(rb_chs_fnt_size);
				memcpy(rb_chs_fnt, pe + (size_t)fnt_raw, rb_chs_fnt_size);
				rb_chs_valid = true;
				loaded = true;
				NOTICE("Refrain Blue: loaded PE .chs font from \"%s\" (%zu glyph bytes)",
						exe_path, rb_chs_fnt_size);
				goto out;
			}
		}
	}

	/* 2. Check inline mov eax/esi font patch (AI5WIN_chs.exe / font_inject.py) */
	static const uint32_t tbl_patch_vas[3] = { 0x44958d, 0x44959f, 0x4495b1 };
	static const uint32_t fnt_patch_vas[3] = { 0x449ef8, 0x449f0a, 0x449f1c };

	for (int s = 0; s < 3; s++) {
		size_t tbl_insn_raw = 0, tbl_insn_avail = 0;
		size_t fnt_insn_raw = 0, fnt_insn_avail = 0;
		if (!pe_va_to_raw(img_base, sects, nsect, tbl_patch_vas[s], pe_size,
				&tbl_insn_raw, &tbl_insn_avail) || tbl_insn_avail < 5)
			continue;
		if (!pe_va_to_raw(img_base, sects, nsect, fnt_patch_vas[s], pe_size,
				&fnt_insn_raw, &fnt_insn_avail) || fnt_insn_avail < 5)
			continue;
		if (pe[tbl_insn_raw] != 0xb8 || pe[fnt_insn_raw] != 0xbe)
			continue;

		uint32_t tbl_va = le_get32(pe, tbl_insn_raw + 1);
		uint32_t fnt_va = le_get32(pe, fnt_insn_raw + 1);
		size_t tbl_raw = 0, tbl_avail = 0;
		size_t fnt_raw = 0, fnt_avail = 0;
		if (!pe_va_to_raw(img_base, sects, nsect, tbl_va, pe_size, &tbl_raw, &tbl_avail))
			continue;
		if (!pe_va_to_raw(img_base, sects, nsect, fnt_va, pe_size, &fnt_raw, &fnt_avail))
			continue;

		unsigned count = 0;
		uint16_t *lut = build_tbl_lookup(pe + tbl_raw, tbl_avail, &count);
		if (count == 0) {
			free(lut);
			continue;
		}
		rb_fonts[s].pe_lookup = lut;
		rb_fonts[s].pe_fnt_size = fnt_avail;
		rb_fonts[s].pe_fnt = xmalloc(fnt_avail);
		memcpy(rb_fonts[s].pe_fnt, pe + fnt_raw, fnt_avail);
		rb_fonts[s].pe_valid = true;
		loaded = true;
		NOTICE("Refrain Blue: loaded PE inline font[%d] from \"%s\" (%u glyphs)",
				s, exe_path, count);
	}

out:
	free(pe);
	return loaded;
}

static void rb_init(void)
{
	/* Prefer patched Chinese EXE if present, then config.exe_path / AI5WIN.EXE */
	const char *candidates[] = {
		"AI5WIN_CHS.EXE",
		"AI5WIN_CN.EXE",
		NULL,
		"AI5WIN.EXE",
	};
	for (unsigned i = 0; i < ARRAY_SIZE(candidates); i++) {
		char *resolved = NULL;
		const char *path = NULL;
		if (candidates[i]) {
			resolved = path_get_icase(candidates[i]);
			path = resolved;
		} else {
			path = config.exe_path;
		}
		if (path && rb_try_load_pe_fonts(path)) {
			free(resolved);
			return;
		}
		free(resolved);
	}
}

/* ------------------------------------------------------------------------- */
/* 4bpp Bitmap Font & Ruby Rendering                                         */
/* ------------------------------------------------------------------------- */

static void rb_ensure_fallback_font(int slot)
{
	if (slot < 0 || slot >= 3)
		return;
	struct rb_font_slot *f = &rb_fonts[slot];
	if (f->fb_tried)
		return;
	f->fb_tried = true;

	static const char *tbl_names[3] = { "FONT.TBL", "KYOU.TBL", "MARU.TBL" };
	static const char *fnt_names[3] = { "FONT.FNT", "KYOU.FNT", "MARU.FNT" };

	struct archive_data *tbl = asset_data_load(tbl_names[slot]);
	struct archive_data *fnt = asset_data_load(fnt_names[slot]);
	if (tbl && fnt && tbl->size >= 2 && fnt->size > 0) {
		unsigned count = 0;
		f->fb_lookup = build_tbl_lookup(tbl->data, tbl->size, &count);
		if (count > 0) {
			f->fb_fnt = xmalloc(fnt->size);
			memcpy(f->fb_fnt, fnt->data, fnt->size);
			f->fb_fnt_size = fnt->size;
			f->fb_valid = true;
		} else {
			free(f->fb_lookup);
			f->fb_lookup = NULL;
		}
	}
	if (tbl)
		archive_data_release(tbl);
	if (fnt)
		archive_data_release(fnt);
}

static int rb_linear_tbl_lookup(const uint8_t *tbl, size_t max_bytes, uint16_t code)
{
	if (!tbl || max_bytes < 2)
		return -1;
	for (size_t off = 0, idx = 0; off + 2 <= max_bytes; off += 2, idx++) {
		uint16_t v = le_get16(tbl, off);
		if (v == 0)
			return -1;
		if (v == code)
			return (int)idx;
	}
	return -1;
}

static void rb_default_font_pal(uint8_t out_bgr[48])
{
	/* Fallback 16-entry BGR grayscale ramp if FONT.PAL is not loaded yet */
	for (int i = 0; i < 16; i++) {
		uint8_t v = (uint8_t)(i * 17);
		out_bgr[i * 3 + 0] = v;
		out_bgr[i * 3 + 1] = v;
		out_bgr[i * 3 + 2] = v;
	}
}

static void rb_blit_4bpp_glyph(SDL_Surface *surf, int x, int y, int gw, int gh,
		const uint8_t *glyph, size_t glyph_avail, const uint8_t *pal_bgr)
{
	if (!surf || !surf->pixels || !glyph || gw <= 0 || gh <= 0)
		return;
	size_t row_bytes = ((size_t)gw + 1) / 2;
	size_t need_bytes = row_bytes * (size_t)gh;
	if (need_bytes > glyph_avail)
		return;

	if (SDL_MUSTLOCK(surf))
		SDL_CALL(SDL_LockSurface, surf);

	size_t bi = 0;
	for (int row = 0; row < gh; row++) {
		int dy = y + row;
		bool row_ok = (dy >= 0 && dy < surf->h);
		uint8_t *dst_row = row_ok ? ((uint8_t*)surf->pixels + (size_t)dy * surf->pitch) : NULL;
		for (int col = 0; col < gw; col += 2, bi++) {
			uint8_t byte = glyph[bi];
			uint8_t hi = byte >> 4;
			uint8_t lo = byte & 0x0f;
			if (row_ok) {
				if (hi != 0) {
					int dx = x + col;
					if (dx >= 0 && dx < surf->w) {
						const uint8_t *c = pal_bgr + hi * 3;
						uint8_t *p = dst_row + (size_t)dx * 3;
						p[0] = c[2]; /* R */
						p[1] = c[1]; /* G */
						p[2] = c[0]; /* B */
					}
				}
				if (lo != 0 && col + 1 < gw) {
					int dx = x + col + 1;
					if (dx >= 0 && dx < surf->w) {
						const uint8_t *c = pal_bgr + lo * 3;
						uint8_t *p = dst_row + (size_t)dx * 3;
						p[0] = c[2];
						p[1] = c[1];
						p[2] = c[0];
					}
				}
			}
		}
	}

	if (SDL_MUSTLOCK(surf))
		SDL_UnlockSurface(surf);
}

static bool rb_draw_main_glyph(unsigned surface, int x, int y, uint16_t code)
{
	int gw = mem_get_sysvar16(RB_SV16_FONT_W);
	int gh = mem_get_sysvar16(RB_SV16_FONT_H);
	if (gw <= 0) gw = 24;
	if (gh <= 0) gh = 34;

	uint8_t fallback_pal[48];
	const uint8_t *pal = fallback_pal;
	uint32_t pal_off = mem_get_sysvar32(6);
	uint32_t pal_idx = mem_get_sysvar16(RB_SV16_PAL_INDEX);
	uint64_t pal_addr = (uint64_t)pal_off + 0x100 + (uint64_t)pal_idx * 48;
	if (pal_off != 0 && pal_addr + 48 <= MEMORY_FILE_DATA_SIZE) {
		pal = memory.file_data + pal_addr;
	} else {
		rb_default_font_pal(fallback_pal);
	}

	int slot = mem_get_var4(2011);
	if (slot < 0 || slot > 2)
		slot = 0;

	const uint8_t *fnt_base = NULL;
	size_t fnt_avail = 0;
	int glyph_idx = -1;

	/* 1. PE .chs section (refrain-blue-tool v0.2.2) */
	if (rb_chs_valid) {
		uint16_t idx = rb_chs_lookup[code];
		if (idx != 0xffff) {
			glyph_idx = idx;
			fnt_base = rb_chs_fnt;
			fnt_avail = rb_chs_fnt_size;
		}
	}

	/* 2. PE inline font patch (AI5WIN_chs.exe / font_inject.py) */
	if (glyph_idx < 0 && rb_fonts[slot].pe_valid) {
		uint16_t idx = rb_fonts[slot].pe_lookup[code];
		if (idx != 0xffff) {
			glyph_idx = idx;
			fnt_base = rb_fonts[slot].pe_fnt;
			fnt_avail = rb_fonts[slot].pe_fnt_size;
		}
	}

	/* 3. DATA.ARC loaded into file_data via sys[7] */
	if (glyph_idx < 0 && rb_fonts[slot].data_tbl_valid && rb_fonts[slot].data_fnt_valid) {
		uint32_t foff = rb_fonts[slot].data_fnt_off;
		if (foff < MEMORY_FILE_DATA_SIZE) {
			if (rb_fonts[slot].data_lookup) {
				uint16_t idx = rb_fonts[slot].data_lookup[code];
				if (idx != 0xffff)
					glyph_idx = idx;
			} else if (rb_fonts[slot].data_tbl_off < MEMORY_FILE_DATA_SIZE) {
				glyph_idx = rb_linear_tbl_lookup(memory.file_data + rb_fonts[slot].data_tbl_off,
						MEMORY_FILE_DATA_SIZE - rb_fonts[slot].data_tbl_off, code);
			}
			if (glyph_idx >= 0) {
				fnt_base = memory.file_data + foff;
				fnt_avail = MEMORY_FILE_DATA_SIZE - foff;
			}
		}
	}

	/* 4. Direct DATA.ARC fallback (e.g. save loaded before sys[7] ran) */
	if (glyph_idx < 0 && !rb_chs_valid && !rb_fonts[slot].pe_valid) {
		rb_ensure_fallback_font(slot);
		if (rb_fonts[slot].fb_valid) {
			uint16_t idx = rb_fonts[slot].fb_lookup[code];
			if (idx != 0xffff) {
				glyph_idx = idx;
				fnt_base = rb_fonts[slot].fb_fnt;
				fnt_avail = rb_fonts[slot].fb_fnt_size;
			}
		}
	}

	if (glyph_idx < 0 || !fnt_base)
		return false;

	size_t row_bytes = ((size_t)gw + 1) / 2;
	size_t stride = row_bytes * (size_t)gh;
	if (stride == 0 || (size_t)glyph_idx > fnt_avail / stride)
		return false;
	size_t glyph_off = (size_t)glyph_idx * stride;
	if (glyph_off + stride > fnt_avail)
		return false;

	SDL_Surface *surf = gfx_get_surface(surface);
	rb_blit_4bpp_glyph(surf, x, y, gw, gh, fnt_base + glyph_off, fnt_avail - glyph_off, pal);
	return true;
}

static void rb_draw_ruby_str(const char *str, int x, int y)
{
	if (!str || !str[0])
		return;

	int rw = mem_get_sysvar16(RB_SV16_RUBY_W);
	int rh = mem_get_sysvar16(RB_SV16_RUBY_H);
	if (rw <= 0) rw = 12;
	if (rh <= 0) rh = 16;

	uint32_t tbl_off = mem_get_var32(1);
	uint32_t pal_off = mem_get_var32(2);
	uint32_t fnt_off = mem_get_var32(3);
	uint32_t pal_idx = mem_get_sysvar16(RB_SV16_PAL_INDEX);

	unsigned dst_surf = mem_get_sysvar16(mes_sysvar16_dst_surface);
	SDL_Surface *surf = gfx_get_surface(dst_surf);
	if (!surf || tbl_off >= MEMORY_FILE_DATA_SIZE || fnt_off >= MEMORY_FILE_DATA_SIZE)
		return;

	uint8_t fallback_pal[48];
	const uint8_t *pal = fallback_pal;
	uint64_t pal_addr = (uint64_t)pal_off + (uint64_t)pal_idx * 48;
	if (pal_off != 0 && pal_addr + 48 <= MEMORY_FILE_DATA_SIZE) {
		pal = memory.file_data + pal_addr;
	} else {
		rb_default_font_pal(fallback_pal);
	}

	size_t row_bytes = ((size_t)rw + 1) / 2;
	size_t stride = row_bytes * (size_t)rh;
	if (stride == 0)
		return;
	const uint8_t *p = (const uint8_t*)str;
	while (p[0] && p[1]) {
		uint16_t code = ((uint16_t)p[0] << 8) | p[1];
		int idx = -1;
		if (rb_ruby_tbl_valid && rb_ruby_lookup && tbl_off == rb_ruby_tbl_off) {
			uint16_t v = rb_ruby_lookup[code];
			if (v != 0xffff)
				idx = v;
		} else {
			idx = rb_linear_tbl_lookup(memory.file_data + tbl_off,
					MEMORY_FILE_DATA_SIZE - tbl_off, code);
		}
		if (idx >= 0) {
			size_t avail = MEMORY_FILE_DATA_SIZE - fnt_off;
			if ((size_t)idx <= avail / stride) {
				size_t goff = (size_t)idx * stride;
				if (goff + stride <= avail) {
					rb_blit_4bpp_glyph(surf, x, y, rw, rh,
							memory.file_data + fnt_off + goff, avail - goff, pal);
				}
			}
		}
		x += rw;
		p += 2;
	}

	if (dst_surf == 0) {
		int sx = mem_get_sysvar16(mes_sysvar16_text_start_x);
		int sy = mem_get_sysvar16(mes_sysvar16_text_start_y);
		int ex = mem_get_sysvar16(mes_sysvar16_text_end_x);
		int ey = mem_get_sysvar16(mes_sysvar16_text_end_y);
		int ca = mem_get_sysvar16(RB_SV16_CHAR_ADV);
		int la = mem_get_sysvar16(RB_SV16_LINE_ADV);
		gfx_dirty(0, sx, sy, (ex - sx) + ca, (ey - sy) + la);
	} else {
		gfx_whole_surface_dirty(dst_surf);
	}
}

/* ------------------------------------------------------------------------- */
/* Custom Statement Opcodes: 0x01, 0x02, 0x11, 0xCD, 0xCE, 0xCF, 0xDD..0xEF  */
/* ------------------------------------------------------------------------- */

static void rb_exec_zenkaku(bool prefixed)
{
	bool strlen_mode = vm_flag_is_on(FLAG_STRLEN);
	bool do_log = !strlen_mode && vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG_TEXT);
	if (do_log) {
		backlog_prepare();
		vm_flag_on(FLAG_LOG);
		backlog_push_byte(0x01);
	}

	unsigned dst_surf = mem_get_sysvar16(mes_sysvar16_dst_surface);
	uint16_t start_x = mem_get_sysvar16(mes_sysvar16_text_start_x);
	uint16_t start_y = mem_get_sysvar16(mes_sysvar16_text_start_y);
	uint16_t end_x   = mem_get_sysvar16(mes_sysvar16_text_end_x);
	uint16_t end_y   = mem_get_sysvar16(mes_sysvar16_text_end_y);
	uint16_t cur_x   = mem_get_sysvar16(mes_sysvar16_text_cursor_x);
	uint16_t cur_y   = mem_get_sysvar16(mes_sysvar16_text_cursor_y);
	uint16_t char_adv = mem_get_sysvar16(RB_SV16_CHAR_ADV);
	uint16_t line_adv = mem_get_sysvar16(RB_SV16_LINE_ADV);
	if (!char_adv) char_adv = mem_get_sysvar16(RB_SV16_FONT_W);
	if (!char_adv) char_adv = 24;
	if (!line_adv) line_adv = mem_get_sysvar16(RB_SV16_FONT_H);
	if (!line_adv) line_adv = 34;

	enum ai5_encoding enc = ai5_encoding_effective();
	char hook_buf[VM_TXT_BUF_SIZE];
	int hook_len = 0;
	int wrapped = 0;

	if (!strlen_mode && ai5_ai_inject_is_enabled()) {
		/* Buffer complete NUL-terminated string first so we can translate before drawing. */
		while (vm_peek_byte() != 0) {
			uint8_t b0 = vm_read_byte();
			if (enc == AI5_ENC_UTF8) {
				char mb[5] = { (char)b0, 0, 0, 0, 0 };
				int mlen = 1;
				int extra = 0;
				if ((b0 & 0xE0) == 0xC0) extra = 1;
				else if ((b0 & 0xF0) == 0xE0) extra = 2;
				else if ((b0 & 0xF8) == 0xF0) extra = 3;
				for (int k = 0; k < extra && vm_peek_byte() != 0; k++)
					mb[mlen++] = (char)vm_read_byte();
				if (hook_len + mlen < VM_TXT_BUF_SIZE) {
					memcpy(hook_buf + hook_len, mb, (size_t)mlen);
					hook_len += mlen;
				}
			} else if (b0 < 0x80) {
				if (hook_len + 1 < VM_TXT_BUF_SIZE)
					hook_buf[hook_len++] = (char)b0;
			} else {
				if (vm_peek_byte() == 0)
					break;
				uint8_t b1 = vm_read_byte();
				if (hook_len + 2 < VM_TXT_BUF_SIZE) {
					hook_buf[hook_len++] = (char)b0;
					hook_buf[hook_len++] = (char)b1;
				}
			}
		}
		(void)vm_read_byte(); /* Consume terminating 0x00 */

		if (do_log)
			vm_flag_off(FLAG_LOG);

		hook_buf[hook_len] = '\0';
		if (hook_len > 0)
			texthook_push(hook_buf);

		char ai_buf[VM_TXT_BUF_SIZE];
		if (hook_len > 0 && ai5_ai_translate_for_inject(hook_buf, enc, ai_buf, sizeof(ai_buf))) {
			int prev_enc = ai5_encoding_push_override(AI5_ENC_UTF8);
			const char *p = ai_buf;
			while (*p) {
				if (*p == '\r') {
					p++;
					continue;
				}
				if (*p == '\n') {
					p++;
					cur_y += line_adv;
					cur_x = start_x;
					if (cur_y + line_adv > end_y) {
						cur_y = start_y;
						cur_x = start_x;
					}
					wrapped = 1;
					continue;
				}
				if (wrapped == 1) {
					if (!vm_flag_is_on(FLAG_LOG_ENABLE))
						rb_backlog_line_count++;
					wrapped = 0;
				}
				int uc = 0;
				const char *next = ai5_char2unicode_enc(p, &uc, AI5_ENC_UTF8);
				if (next <= p)
					break;
				p = next;
				bool is_half = (uc >= 0 && uc < 0x80) || (uc >= 0xFF61 && uc <= 0xFF9F);
				if (uc)
					gfx_text_draw_glyph(cur_x, cur_y, dst_surf, (uint32_t)uc);
				uint16_t step_x = is_half ? (uint16_t)max(char_adv / 2, 1) : char_adv;
				cur_x += step_x;
				if (cur_x + char_adv > end_x) {
					cur_y += line_adv;
					cur_x = start_x;
					wrapped = 1;
				}
				if (cur_y + line_adv > end_y) {
					cur_y = start_y;
					cur_x = start_x;
				}
			}
			ai5_encoding_pop_override(prev_enc);
		} else {
			/* Fallback: render original buffered bytes unchanged */
			const uint8_t *p = (const uint8_t *)hook_buf;
			const uint8_t *endp = p + hook_len;
			while (p < endp && *p) {
				if (wrapped == 1) {
					if (!vm_flag_is_on(FLAG_LOG_ENABLE))
						rb_backlog_line_count++;
					wrapped = 0;
				}
				uint8_t b0 = *p++;
				uint16_t step_x = char_adv;
				if (enc == AI5_ENC_UTF8) {
					const char *start = (const char *)(p - 1);
					int uc = 0;
					const char *next = ai5_char2unicode_enc(start, &uc, AI5_ENC_UTF8);
					if (next > start)
						p = (const uint8_t *)next;
					bool is_half = (uc >= 0 && uc < 0x80) || (uc >= 0xFF61 && uc <= 0xFF9F);
					if (uc)
						gfx_text_draw_glyph(cur_x, cur_y, dst_surf, (uint32_t)uc);
					step_x = is_half ? (uint16_t)max(char_adv / 2, 1) : char_adv;
				} else if (b0 < 0x80) {
					gfx_text_draw_glyph(cur_x, cur_y, dst_surf, (uint32_t)b0);
					step_x = (uint16_t)max(char_adv / 2, 1);
				} else {
					if (p >= endp || *p == 0)
						break;
					uint8_t b1 = *p++;
					uint16_t code = ((uint16_t)b0 << 8) | b1;
					if (!rb_draw_main_glyph(dst_surf, cur_x, cur_y, code)) {
						char pair[3] = { (char)b0, (char)b1, '\0' };
						int uc = 0;
						sjis_char2unicode(pair, &uc);
						if (uc)
							gfx_text_draw_glyph(cur_x, cur_y, dst_surf, (uint32_t)uc);
					}
				}
				cur_x += step_x;
				if (cur_x + char_adv > end_x) {
					cur_y += line_adv;
					cur_x = start_x;
					wrapped = 1;
				}
				if (cur_y + line_adv > end_y) {
					cur_y = start_y;
					cur_x = start_x;
				}
			}
		}
		goto rb_zen_finish;
	}

	while (vm_peek_byte() != 0) {
		if (!strlen_mode && wrapped == 1) {
			if (!vm_flag_is_on(FLAG_LOG_ENABLE))
				rb_backlog_line_count++;
			wrapped = 0;
		}
		uint8_t b0 = vm_read_byte();
		uint16_t step_x = char_adv;

		if (enc == AI5_ENC_UTF8) {
			char mb[5] = { (char)b0, 0, 0, 0, 0 };
			int mlen = 1;
			int extra = 0;
			if ((b0 & 0xE0) == 0xC0) extra = 1;
			else if ((b0 & 0xF0) == 0xE0) extra = 2;
			else if ((b0 & 0xF8) == 0xF0) extra = 3;
			for (int k = 0; k < extra && vm_peek_byte() != 0; k++)
				mb[mlen++] = (char)vm_read_byte();
			mb[mlen] = '\0';
			if (!strlen_mode && hook_len + mlen < VM_TXT_BUF_SIZE) {
				memcpy(hook_buf + hook_len, mb, (size_t)mlen);
				hook_len += mlen;
			}
			int uc = 0;
			ai5_char2unicode_enc(mb, &uc, AI5_ENC_UTF8);
			bool is_half = (uc >= 0 && uc < 0x80) || (uc >= 0xFF61 && uc <= 0xFF9F);
			if (strlen_mode) {
				mem_set_var32(18, mem_get_var32(18) + (is_half ? 1u : 2u));
				continue;
			}
			if (uc)
				gfx_text_draw_glyph(cur_x, cur_y, dst_surf, (uint32_t)uc);
			step_x = is_half ? (uint16_t)max(char_adv / 2, 1) : char_adv;
		} else if (b0 < 0x80) {
			/* Single-byte ASCII inside CN patches */
			if (!strlen_mode && hook_len + 1 < VM_TXT_BUF_SIZE)
				hook_buf[hook_len++] = (char)b0;
			if (strlen_mode) {
				mem_set_var32(18, mem_get_var32(18) + 1u);
				continue;
			}
			gfx_text_draw_glyph(cur_x, cur_y, dst_surf, (uint32_t)b0);
			step_x = (uint16_t)max(char_adv / 2, 1);
		} else {
			if (vm_peek_byte() == 0)
				break;
			uint8_t b1 = vm_read_byte();
			if (!strlen_mode && hook_len + 2 < VM_TXT_BUF_SIZE) {
				hook_buf[hook_len++] = (char)b0;
				hook_buf[hook_len++] = (char)b1;
			}
			if (strlen_mode) {
				mem_set_var32(18, mem_get_var32(18) + 2u);
				continue;
			}
			uint16_t code = ((uint16_t)b0 << 8) | b1;
			if (!rb_draw_main_glyph(dst_surf, cur_x, cur_y, code)) {
				char pair[3] = { (char)b0, (char)b1, '\0' };
				int uc = 0;
				sjis_char2unicode(pair, &uc);
				if (uc)
					gfx_text_draw_glyph(cur_x, cur_y, dst_surf, (uint32_t)uc);
			}
		}

		cur_x += step_x;
		if (cur_x + char_adv > end_x) {
			cur_y += line_adv;
			cur_x = start_x;
			wrapped = 1;
		}
		if (cur_y + line_adv > end_y) {
			cur_y = start_y;
			cur_x = start_x;
		}
	}
	/* Consume terminating 0x00 */
	(void)vm_read_byte();

	if (strlen_mode)
		return;

	if (do_log)
		vm_flag_off(FLAG_LOG);

	hook_buf[hook_len] = '\0';
	if (hook_len > 0)
		texthook_push(hook_buf);

rb_zen_finish:
	mem_set_sysvar16(mes_sysvar16_text_cursor_x, cur_x);
	mem_set_sysvar16(mes_sysvar16_text_cursor_y, cur_y);

	if (wrapped == 1) {
		mem_set_var4(2032, 1);
		mem_set_var4(1802, 1);
	}
	mem_set_var4(2004, 0);

	/* Populate var4[2020 + var16[20]] for Util[16] backlog hitboxes (0x446f67) */
	if (prefixed && !vm_flag_is_on(FLAG_LOG_ENABLE)) {
		unsigned idx = 2020u + mem_get_var16(20);
		if (idx + 1 < VAR4_SIZE) {
			mem_set_var4(idx, (uint8_t)(rb_backlog_line_count + 1));
			mem_set_var4(idx + 1, 0xff);
		}
	}

	if (dst_surf == 0) {
		gfx_dirty(0, start_x, start_y, (end_x - start_x) + char_adv, (end_y - start_y) + line_adv);
	} else {
		gfx_whole_surface_dirty(dst_surf);
	}
}

static void rb_stmt_zenkaku(void)
{
	rb_exec_zenkaku(true);
}

static void rb_stmt_zenkaku_unprefixed(void)
{
	rb_exec_zenkaku(false);
}

static void rb_exec_hankaku(bool prefixed)
{
	bool strlen_mode = vm_flag_is_on(FLAG_STRLEN);
	bool do_log = !strlen_mode && vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG_TEXT);
	if (do_log) {
		backlog_prepare();
		vm_flag_on(FLAG_LOG);
		if (prefixed)
			backlog_push_byte(0x02);
	}

	unsigned dst_surf = mem_get_sysvar16(mes_sysvar16_dst_surface);
	uint16_t start_x = mem_get_sysvar16(mes_sysvar16_text_start_x);
	uint16_t start_y = mem_get_sysvar16(mes_sysvar16_text_start_y);
	uint16_t end_x   = mem_get_sysvar16(mes_sysvar16_text_end_x);
	uint16_t end_y   = mem_get_sysvar16(mes_sysvar16_text_end_y);
	uint16_t cur_x   = mem_get_sysvar16(mes_sysvar16_text_cursor_x);
	uint16_t cur_y   = mem_get_sysvar16(mes_sysvar16_text_cursor_y);
	uint16_t char_sp = mem_get_sysvar16(mes_sysvar16_char_space);
	uint16_t line_sp = mem_get_sysvar16(mes_sysvar16_line_space);
	if (!char_sp) char_sp = 16;
	if (!line_sp) line_sp = 16;

	char hook_buf[VM_TXT_BUF_SIZE];
	int hook_len = 0;

	while (vm_peek_byte() != 0) {
		uint8_t c = vm_read_byte();
		if (strlen_mode) {
			mem_set_var32(18, mem_get_var32(18) + 1u);
			continue;
		}
		if (hook_len + 1 < VM_TXT_BUF_SIZE)
			hook_buf[hook_len++] = (char)c;
		gfx_text_draw_glyph(cur_x, cur_y, dst_surf, c);
		cur_x += char_sp / 2;
		if (cur_x + char_sp > end_x) {
			cur_y += line_sp;
			cur_x = start_x;
		}
		if (cur_y + line_sp > end_y) {
			cur_y = start_y;
			cur_x = start_x;
		}
	}
	(void)vm_read_byte();

	if (strlen_mode)
		return;

	if (do_log)
		vm_flag_off(FLAG_LOG);

	hook_buf[hook_len] = '\0';
	if (hook_len > 0)
		texthook_push(hook_buf);

	mem_set_sysvar16(mes_sysvar16_text_cursor_x, cur_x);
	mem_set_sysvar16(mes_sysvar16_text_cursor_y, cur_y);

	if (dst_surf == 0)
		gfx_dirty(0, start_x, start_y, (end_x - start_x) + 1, (end_y - start_y) + 1);
	else
		gfx_whole_surface_dirty(dst_surf);
}

static void rb_stmt_hankaku(void)
{
	rb_exec_hankaku(true);
}

static void rb_stmt_hankaku_unprefixed(void)
{
	rb_exec_hankaku(false);
}

static void rb_stmt_line(void)
{
	bool do_log = vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG_TEXT);
	if (do_log) {
		vm_flag_on(FLAG_LOG);
		backlog_push_byte(0x11);
	}
	uint8_t b = vm_read_byte();
	if (do_log)
		vm_flag_off(FLAG_LOG);

	if (b == 0) {
		uint16_t start_x = mem_get_sysvar16(mes_sysvar16_text_start_x);
		uint16_t cur_y   = mem_get_sysvar16(mes_sysvar16_text_cursor_y);
		uint16_t line_adv = mem_get_sysvar16(RB_SV16_LINE_ADV);
		if (!line_adv)
			line_adv = mem_get_sysvar16(mes_sysvar16_line_space);
		mem_set_sysvar16(mes_sysvar16_text_cursor_x, start_x);
		mem_set_sysvar16(mes_sysvar16_text_cursor_y, cur_y + line_adv);
	}

	mem_set_var16(20, mem_get_var16(20) + 1);
	rb_backlog_subvoice_idx = 0;
	rb_backlog_line_count = 0;
	mem_set_var4(1802, 0);
}

static inline bool rb_in_backlog_replay(void)
{
	return rb_replaying_backlog
		|| (vm.ip.code >= memory.backlog
			&& vm.ip.code < memory.backlog + sizeof(memory.backlog));
}

static inline bool rb_guard_backlog_op(void)
{
	if (rb_in_backlog_replay())
		return true;
	if (vm.ip.ptr > 0)
		vm.ip.ptr--;
	rb_stmt_zenkaku_unprefixed();
	return false;
}

static void rb_stmt_backlog_cd(void)
{
	if (!rb_guard_backlog_op())
		return;
	bool do_log = vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG_TEXT);
	if (do_log) {
		vm_flag_on(FLAG_LOG);
		backlog_push_byte(0xcd);
	}
	(void)vm_read_byte();
	if (do_log)
		vm_flag_off(FLAG_LOG);

	mem_set_var16(20, mem_get_var16(20) + 1);
	rb_backlog_subvoice_idx = 0;
	rb_backlog_line_count = 0;
	mem_set_var4(1802, 0);
}

static void rb_stmt_backlog_ce(void)
{
	if (!rb_guard_backlog_op())
		return;
	rb_backlog_line_count++;
	rb_backlog_subvoice_idx++;
	mem_set_var4(1802, 0);
}

static void rb_stmt_backlog_cf(void)
{
	if (!rb_guard_backlog_op())
		return;
	rb_backlog_subvoice_idx++;
	mem_set_var4(1802, 0);
}

static void rb_stmt_backlog_dd(void)
{
	if (!rb_guard_backlog_op())
		return;
	uint8_t font_slot = vm_read_byte();
	uint8_t pal_idx = vm_read_byte();
	mem_set_var4(2011, font_slot);
	mem_set_sysvar16(RB_SV16_PAL_INDEX, pal_idx);
}

static void rb_stmt_backlog_df(void)
{
	if (!rb_guard_backlog_op())
		return;
	unsigned entry = mem_get_var16(20);
	unsigned sub = rb_backlog_subvoice_idx;
	char buf[RB_BACKLOG_VOICE_LEN];
	size_t i = 0;
	uint8_t c;
	do {
		c = vm_read_byte();
		if (i < sizeof(buf) - 1)
			buf[i++] = (char)c;
	} while (c != 0);
	buf[sizeof(buf) - 1] = '\0';

	if (entry < RB_BACKLOG_MAX_ENTRIES) {
		if (sub < RB_BACKLOG_MAX_SUBVOICES)
			snprintf(rb_backlog_voices[sub][entry], RB_BACKLOG_VOICE_LEN, "%s", buf);
		rb_backlog_has_voice[entry] = 1;
		if (sub != 0)
			rb_backlog_has_subvoice[entry] = 1;
	}
}

static void rb_stmt_backlog_ee(void)
{
	if (!rb_guard_backlog_op())
		return;
	uint8_t pal_idx = vm_read_byte();
	mem_set_sysvar16(RB_SV16_PAL_INDEX, pal_idx);
}

static void rb_stmt_backlog_ef(void)
{
	if (!rb_guard_backlog_op())
		return;
	if (mem_get_var4(1802) == 1) {
		rb_backlog_line_count++;
		mem_set_var4(1802, 0);
	}
	uint8_t xhi = vm_read_byte();
	uint8_t xlo = vm_read_byte();
	uint8_t yhi = vm_read_byte();
	uint8_t ylo = vm_read_byte();
	int x = ((int)xhi << 8) | xlo;
	int y = ((int)yhi << 8) | ylo;

	char str[STRING_PARAM_SIZE];
	size_t i = 0;
	uint8_t c;
	do {
		c = vm_read_byte();
		if (i < sizeof(str) - 1)
			str[i++] = (char)c;
	} while (c != 0);
	str[sizeof(str) - 1] = '\0';

	rb_draw_ruby_str(str, x, y);
}

/* ------------------------------------------------------------------------- */
/* System Calls: sys[0..21]                                                  */
/* ------------------------------------------------------------------------- */

static void rb_sys_display_number(struct param_list *params)
{
	uint32_t val = vm_expr_param(params, 0);
	uint8_t digits[6] = {0};
	digits[5] = (uint8_t)(val / 10000); val %= 10000;
	digits[4] = (uint8_t)(val / 1000);  val %= 1000;
	digits[3] = (uint8_t)(val / 100);   val %= 100;
	digits[2] = (uint8_t)(val / 10);    val %= 10;
	digits[1] = (uint8_t)val;

	uint16_t num_flags = mem_get_sysvar16(mes_sysvar16_display_number_flags);
	unsigned ndigits = num_flags & 0xff;
	if (ndigits == 0) {
		int top = 5;
		while (top > 1 && digits[top] == 0)
			top--;
		ndigits = (unsigned)top;
	}
	if (ndigits > 5)
		ndigits = 5;

	bool halfwidth = (num_flags & 0x100) != 0;
	bool strlen_mode = vm_flag_is_on(FLAG_STRLEN);

	unsigned dst_surf = mem_get_sysvar16(mes_sysvar16_dst_surface);
	uint16_t start_x = mem_get_sysvar16(mes_sysvar16_text_start_x);
	uint16_t start_y = mem_get_sysvar16(mes_sysvar16_text_start_y);
	uint16_t end_x   = mem_get_sysvar16(mes_sysvar16_text_end_x);
	uint16_t end_y   = mem_get_sysvar16(mes_sysvar16_text_end_y);
	uint16_t cur_x   = mem_get_sysvar16(mes_sysvar16_text_cursor_x);
	uint16_t cur_y   = mem_get_sysvar16(mes_sysvar16_text_cursor_y);
	uint16_t char_sp = mem_get_sysvar16(mes_sysvar16_char_space);
	uint16_t line_sp = mem_get_sysvar16(mes_sysvar16_line_space);
	if (!char_sp) char_sp = 16;
	if (!line_sp) line_sp = 16;

	for (int idx = (int)ndigits; idx >= 1; idx--) {
		uint8_t d = digits[idx];
		if (strlen_mode) {
			mem_set_var32(18, mem_get_var32(18) + (halfwidth ? 1 : 2));
		} else {
			uint32_t uc = halfwidth ? (uint32_t)('0' + d) : (uint32_t)(0xff10 + d);
			gfx_text_draw_glyph(cur_x, cur_y, dst_surf, uc);
		}
		cur_x += halfwidth ? (char_sp / 2) : char_sp;
		if (cur_x + char_sp > end_x) {
			cur_y += line_sp;
			cur_x = start_x;
		}
		if (cur_y + line_sp > end_y) {
			cur_y = start_y;
			cur_x = start_x;
		}
	}

	mem_set_sysvar16(mes_sysvar16_text_cursor_x, cur_x);
	mem_set_sysvar16(mes_sysvar16_text_cursor_y, cur_y);

	if (dst_surf == 0 && !strlen_mode)
		gfx_dirty(0, start_x, start_y, (end_x - start_x) + 1, (end_y - start_y) + 1);
	else if (!strlen_mode)
		gfx_whole_surface_dirty(dst_surf);
}

static void rb_sys_cursor(struct param_list *params)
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
		default: WARNING("Refrain Blue: invalid cursor number %u", vm_expr_param(params, 1)); break;
		}
		break;
	default:
		WARNING("Refrain Blue: System.Cursor[%u] not implemented", params->params[0].val);
		break;
	}
}

static unsigned rb_anim_param(struct param_list *params, unsigned i)
{
	unsigned a = vm_expr_param(params, i);
	unsigned b = vm_expr_param(params, i + 1);
	if (a >= ANIM_MAX_STREAMS / 10 || b >= 10) {
		WARNING("Invalid animation stream index: %u:%u", a, b);
		return ANIM_MAX_STREAMS;
	}
	return a * 10 + b;
}

static void rb_sys_anim(struct param_list *params)
{
	unsigned s;
	switch (vm_expr_param(params, 0)) {
	case 0:
		s = rb_anim_param(params, 1);
		if (s < ANIM_MAX_STREAMS)
			anim_init_stream(s, s);
		break;
	case 1:
		s = rb_anim_param(params, 1);
		if (s < ANIM_MAX_STREAMS)
			anim_start(s);
		break;
	case 2: {
		unsigned a = vm_expr_param(params, 1);
		rb_last_stopped_stream_was_0 = (a == 0);
		s = rb_anim_param(params, 1);
		if (s < ANIM_MAX_STREAMS)
			anim_stop(s);
		break;
	}
	case 3:
		s = rb_anim_param(params, 1);
		if (s < ANIM_MAX_STREAMS)
			anim_halt(s);
		break;
	case 4:
		s = rb_anim_param(params, 1);
		if (s < ANIM_MAX_STREAMS)
			anim_wait(s);
		break;
	case 5: anim_stop_all(); break;
	case 6: anim_halt_all(); break;
	case 7: anim_reset_all(); break;
	default:
		WARNING("Refrain Blue: System.Anim[%u] not implemented", params->params[0].val);
		break;
	}
}

static void rb_resume_load(struct param_list *params)
{
	char save_name[16], sys_name[16];
	snprintf(save_name, sizeof(save_name), "%s", _sys_save_name(vm_expr_param(params, 1)));
	unsigned sys_no = (params->nr_params > 2) ? vm_expr_param(params, 2) : 0;
	snprintf(sys_name, sizeof(sys_name), "%s", _sys_save_name(sys_no));

	if (!savedata_exists(save_name)) {
		WARNING("Resume load failed: save file \"%s\" does not exist", save_name);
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

	uint8_t sys_buf[VAR4_OFF + VAR4_SIZE];
	memcpy(sys_buf, memory_raw, sizeof(sys_buf));
	if (savedata_exists(sys_name)) {
		uint8_t disk_sys[VAR4_OFF + VAR4_SIZE] = {0};
		if (savedata_read(sys_name, disk_sys, VAR4_OFF, VAR4_SIZE)) {
			memcpy(sys_buf + VAR4_OFF, disk_sys + VAR4_OFF, VAR4_SIZE);
		} else {
			WARNING("Failed to read system save \"%s\"; keeping live global flags", sys_name);
		}
	}

	memcpy(memory_raw, slot_buf, MEM16_SIZE);

	uint8_t *dst_v4 = memory_raw + VAR4_OFF;
	const uint8_t *src_v4 = sys_buf + VAR4_OFF;

	/* Exact bitwise-OR merge ranges from AI5WIN.exe 0x444e42 */
	for (unsigned i = 2050; i <= 4089; i++)
		dst_v4[i] |= src_v4[i];
	for (unsigned i = 1500; i <= 1621; i++)
		dst_v4[i] |= src_v4[i];
	static const unsigned single_flags[] = { 1050, 1056, 1060, 1063, 1066, 1068 };
	for (unsigned k = 0; k < ARRAY_SIZE(single_flags); k++)
		dst_v4[single_flags[k]] |= src_v4[single_flags[k]];
	for (unsigned i = 1100; i <= 1180; i++)
		dst_v4[i] |= src_v4[i];

	vm_reset_transient_state_for_load();
	mem_set_var4(1798, 1);
	vm_load_mes(mem_mes_name());
	rb_mem_restore();
	rb_apply_config_defaults();
	vm_flag_on(FLAG_RETURN);
	mem_set_var4(1850, 1);
}

static void rb_save_union_var4_2050(const char *save_name)
{
	uint8_t buf[MEM16_SIZE];
	memset(buf, 0, sizeof(buf));
	bool existed = savedata_exists(save_name);
	if (!savedata_read(save_name, buf, VAR4_OFF + 2050, 2040)) {
		if (existed) {
			WARNING("Failed to read existing save \"%s\"; aborting union write", save_name);
			return;
		}
	}
	uint8_t *dst = buf + VAR4_OFF + 2050;
	const uint8_t *src = memory_ptr.var4 + 2050;
	for (unsigned i = 0; i < 2040; i++)
		dst[i] |= src[i];
	savedata_write(save_name, buf, VAR4_OFF + 2050, 2040);
}

static void rb_sys_savedata(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: rb_resume_load(params); break;
	case 1: savedata_resume_save(sys_save_name(params)); break;
	case 2: savedata_load(sys_save_name(params), VAR4_OFF); break;
	case 3: rb_save_union_var4_2050(sys_save_name(params)); break;
	case 4: savedata_read(sys_save_name(params), memory_raw, SYSVAR32_OFF + 12 * 4, 50 * 4); break;
	case 5: savedata_write(sys_save_name(params), memory_raw, SYSVAR32_OFF + 12 * 4, 50 * 4); break;
	case 6: savedata_write(sys_save_name(params), memory_raw, VAR32_OFF + 7 * 4, 4); break;
	case 7: savedata_read(sys_save_name(params), memory_raw, VAR32_OFF + 7 * 4, 4); break;
	case 8: memset(memory_raw + VAR4_OFF, 0, VAR4_SIZE); break;
	default:
		WARNING("Refrain Blue: System.SaveData[%u] not implemented", params->params[0].val);
		break;
	}
}

static void rb_play_bgm_track(unsigned track_no)
{
	char path[64];
	snprintf(path, sizeof(path), "music/%02u.wav", track_no);
	audio_stop(AUDIO_CH_BGM);
	audio_bgm_play(path, false);
}

static void rb_sys_audio(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0:
		audio_stop(AUDIO_CH_BGM);
		audio_bgm_play(vm_string_param(params, 1), false);
		break;
	case 1:
	case 10:
		audio_stop(AUDIO_CH_BGM);
		break;
	case 2:
	case 11:
		audio_fade(AUDIO_CH_BGM, AUDIO_VOLUME_MIN, 1700, true, false);
		break;
	case 3:
	case 12:
		audio_fade(AUDIO_CH_BGM, AUDIO_VOLUME_MIN, 1700, true, true);
		break;
	case 4:
		audio_se_play(vm_string_param(params, 1), vm_expr_param(params, 2));
		break;
	case 5:
		audio_se_stop(vm_expr_param(params, 1));
		break;
	case 6:
		audio_se_fade(AUDIO_VOLUME_MIN, 1700, true, false, vm_expr_param(params, 1));
		break;
	case 7:
		audio_se_fade(AUDIO_VOLUME_MIN, 1700, true, true, vm_expr_param(params, 1));
		break;
	case 8: {
		int vol = (int)(int32_t)vm_expr_param(params, 1);
		audio_set_volume(AUDIO_CH_BGM, clamp(AUDIO_VOLUME_MIN, AUDIO_VOLUME_MAX, vol));
		break;
	}
	case 9:
		rb_play_bgm_track(vm_expr_param(params, 1));
		break;
	case 13: {
		const char *name = vm_string_param(params, 1);
		unsigned ch = vm_expr_param(params, 2);
		audio_se_stop(ch);
		audio_se_play(name, ch);
		if (audio_se_channel_valid(ch)) {
			while (audio_is_playing(AUDIO_CH_SE(ch))) {
				vm_peek();
				vm_delay(16);
			}
		}
		break;
	}
	default:
		WARNING("Refrain Blue: System.Audio[%u] not implemented", params->params[0].val);
		break;
	}
}

static bool rb_is_skipping_text(void)
{
	if (input_down(INPUT_CTRL))
		return true;
	uint8_t mode = mem_get_var4(2009);
	if (mode == 2)
		return true;
	if (mode == 3) {
		unsigned idx = 100u + mem_get_sysvar16(RB_SV16_READ_FLAG_IDX);
		if (idx < VAR4_SIZE && mem_get_var4(idx) == 1)
			return true;
	}
	return false;
}

static bool rb_voice_category_enabled(const char *name)
{
	if (!name || !name[0])
		return false;
	int c = tolower((unsigned char)name[0]);
	if (c == 'i')
		return rb_men_voice_on;
	if (c == 'z')
		return rb_other_voice_on;
	return rb_girls_voice_on;
}

static void rb_voice_play_internal(const char *name, bool sync)
{
	if (!vm_flag_is_on(FLAG_VOICE_ENABLE) || !name || !name[0])
		return;

	if (vm_flag_is_on(FLAG_LOG_ENABLE) && !rb_backlog_replaying) {
		backlog_push_byte(0xdf);
		for (const char *p = name; *p; p++)
			backlog_push_byte((uint8_t)*p);
		backlog_push_byte(0x00);
	}

	if (!rb_voice_category_enabled(name))
		return;

	if (!sync) {
		if (!rb_backlog_replaying && rb_is_skipping_text()) {
			audio_stop(AUDIO_CH_VOICE0);
			return;
		}
		if (!rb_backlog_replaying) {
			while (input_down(INPUT_ACTIVATE)) {
				vm_peek();
				vm_delay(8);
			}
		}
		audio_stop(AUDIO_CH_VOICE0);
		audio_voice_play(name, 0);
	} else {
		audio_stop(AUDIO_CH_VOICE0);
		audio_voice_play(name, 0);
		while (audio_is_playing(AUDIO_CH_VOICE0)) {
			vm_peek();
			vm_delay(16);
		}
	}
}

static void rb_voice_wait(void)
{
	mem_set_var4(1746, 0);
	while (audio_is_playing(AUDIO_CH_VOICE0)) {
		if (mem_get_var4(2036) == 0 && (input_down(INPUT_ACTIVATE) || input_down(INPUT_CTRL))) {
			mem_set_var4(1746, 1);
			audio_stop(AUDIO_CH_VOICE0);
			return;
		}
		mem_set_var4(1746, 1);
		vm_peek();
		vm_delay(16);
	}
}

static void rb_sys_voice(struct param_list *params)
{
	if (!vm_flag_is_on(FLAG_VOICE_ENABLE))
		return;
	switch (vm_expr_param(params, 0)) {
	case 0: rb_voice_play_internal(vm_string_param(params, 1), false); break;
	case 1: audio_stop(AUDIO_CH_VOICE0); break;
	case 2: rb_voice_play_internal(vm_string_param(params, 1), true); break;
	case 3: rb_voice_wait(); break;
	default:
		WARNING("Refrain Blue: System.Voice[%u] not implemented", params->params[0].val);
		break;
	}
}

static void rb_sys_file(struct param_list *params)
{
	const char *name = vm_string_param(params, 0);
	uint32_t offset = vm_expr_param(params, 1);

	int tbl_slot = -1;
	bool is_ruby_tbl = false;
	if (!strcasecmp(name, "FONT.TBL")) {
		tbl_slot = 0;
	} else if (!strcasecmp(name, "KYOU.TBL")) {
		tbl_slot = 1;
	} else if (!strcasecmp(name, "MARU.TBL")) {
		tbl_slot = 2;
	} else {
		const char *ext = file_extension(name);
		if (ext && !strcasecmp(ext, "tbl"))
			is_ruby_tbl = true;
	}

	if (tbl_slot >= 0 || is_ruby_tbl) {
		struct archive_data *data = asset_data_load(name);
		if (!data) {
			WARNING("Failed to read data file \"%s\"", name);
			return;
		}
		if (offset > MEMORY_FILE_DATA_SIZE || data->size > MEMORY_FILE_DATA_SIZE - offset) {
			WARNING("Tried to read file beyond end of buffer");
			archive_data_release(data);
			return;
		}
		vm_load_file(data, offset);
		if (tbl_slot >= 0) {
			rb_fonts[tbl_slot].data_tbl_off = offset;
			rb_fonts[tbl_slot].data_tbl_valid = true;
			free(rb_fonts[tbl_slot].data_lookup);
			rb_fonts[tbl_slot].data_lookup = build_tbl_lookup(data->data, data->size, NULL);
		} else {
			rb_ruby_tbl_off = offset;
			rb_ruby_tbl_valid = true;
			free(rb_ruby_lookup);
			rb_ruby_lookup = build_tbl_lookup(data->data, data->size, NULL);
		}
		archive_data_release(data);
		return;
	}

	vm_load_data_file(name, offset);

	if (!strcasecmp(name, "FONT.FNT")) {
		rb_fonts[0].data_fnt_off = offset;
		rb_fonts[0].data_fnt_valid = true;
	} else if (!strcasecmp(name, "KYOU.FNT")) {
		rb_fonts[1].data_fnt_off = offset;
		rb_fonts[1].data_fnt_valid = true;
	} else if (!strcasecmp(name, "MARU.FNT")) {
		rb_fonts[2].data_fnt_off = offset;
		rb_fonts[2].data_fnt_valid = true;
	}
}

static void rb_sys_display(struct param_list *params)
{
	anim_halt_all();
	switch (vm_expr_param(params, 0)) {
	case 0:
		if (params->nr_params > 1)
			gfx_display_hide(vm_expr_param(params, 1));
		else
			gfx_display_unhide();
		break;
	case 1:
		if (params->nr_params > 1)
			gfx_display_fade_out(vm_expr_param(params, 1), 135);
		else
			gfx_display_fade_in(135);
		break;
	default:
		WARNING("Refrain Blue: System.Display[%u] not implemented", params->params[0].val);
		break;
	}
}

/* ------------------------------------------------------------------------- */
/* 24-bit Graphics Operations: sys[10] cases 0..17                           */
/* ------------------------------------------------------------------------- */

static bool rb_clip_3surf(SDL_Surface *s1, int *s1x, int *s1y,
		SDL_Surface *s2, int *s2x, int *s2y,
		SDL_Surface *dst, int *dx, int *dy, int *w, int *h)
{
	if (!s1 || !s2 || !dst || *w <= 0 || *h <= 0)
		return false;
	if (*s1x < 0) { int d = -*s1x; *s1x = 0; *s2x += d; *dx += d; *w -= d; }
	if (*s1y < 0) { int d = -*s1y; *s1y = 0; *s2y += d; *dy += d; *h -= d; }
	if (*s2x < 0) { int d = -*s2x; *s2x = 0; *s1x += d; *dx += d; *w -= d; }
	if (*s2y < 0) { int d = -*s2y; *s2y = 0; *s1y += d; *dy += d; *h -= d; }
	if (*dx  < 0) { int d = -*dx;  *dx  = 0; *s1x += d; *s2x += d; *w -= d; }
	if (*dy  < 0) { int d = -*dy;  *dy  = 0; *s1y += d; *s2y += d; *h -= d; }
	if (*s1x + *w > s1->w) *w = s1->w - *s1x;
	if (*s1y + *h > s1->h) *h = s1->h - *s1y;
	if (*s2x + *w > s2->w) *w = s2->w - *s2x;
	if (*s2y + *h > s2->h) *h = s2->h - *s2y;
	if (*dx  + *w > dst->w) *w = dst->w - *dx;
	if (*dy  + *h > dst->h) *h = dst->h - *dy;
	return (*w > 0 && *h > 0);
}

static void rb_compose24(int fg_x, int fg_y, int w, int h, unsigned fg_i,
		int bg_x, int bg_y, unsigned bg_i,
		int dst_x, int dst_y, unsigned dst_i, uint32_t mask_bgr)
{
	SDL_Surface *fg = gfx_get_surface(fg_i);
	SDL_Surface *bg = gfx_get_surface(bg_i);
	SDL_Surface *dst = gfx_get_surface(dst_i);
	if (!rb_clip_3surf(fg, &fg_x, &fg_y, bg, &bg_x, &bg_y, dst, &dst_x, &dst_y, &w, &h))
		return;

	SDL_Color key = gfx_decode_bgr(mask_bgr);

	if (SDL_MUSTLOCK(fg)) SDL_CALL(SDL_LockSurface, fg);
	if (bg != fg && SDL_MUSTLOCK(bg)) SDL_CALL(SDL_LockSurface, bg);
	if (dst != fg && dst != bg && SDL_MUSTLOCK(dst)) SDL_CALL(SDL_LockSurface, dst);

	for (int row = 0; row < h; row++) {
		const uint8_t *fp = (const uint8_t*)fg->pixels + (size_t)(fg_y + row) * fg->pitch + (size_t)fg_x * 3;
		const uint8_t *bp = (const uint8_t*)bg->pixels + (size_t)(bg_y + row) * bg->pitch + (size_t)bg_x * 3;
		uint8_t *dp = (uint8_t*)dst->pixels + (size_t)(dst_y + row) * dst->pitch + (size_t)dst_x * 3;
		for (int col = 0; col < w; col++, fp += 3, bp += 3, dp += 3) {
			if (fp[0] == key.r && fp[1] == key.g && fp[2] == key.b) {
				dp[0] = bp[0]; dp[1] = bp[1]; dp[2] = bp[2];
			} else {
				dp[0] = fp[0]; dp[1] = fp[1]; dp[2] = fp[2];
			}
		}
	}

	if (dst != fg && dst != bg && SDL_MUSTLOCK(dst)) SDL_UnlockSurface(dst);
	if (bg != fg && SDL_MUSTLOCK(bg)) SDL_UnlockSurface(bg);
	if (SDL_MUSTLOCK(fg)) SDL_UnlockSurface(fg);
	gfx_dirty(dst_i, dst_x, dst_y, w, h);
}

static void rb_blend3(int s1_x, int s1_y, int w, int h, unsigned s1_i,
		int s2_x, int s2_y, unsigned s2_i,
		int dst_x, int dst_y, unsigned dst_i, unsigned alpha)
{
	SDL_Surface *s1 = gfx_get_surface(s1_i);
	SDL_Surface *s2 = gfx_get_surface(s2_i);
	SDL_Surface *dst = gfx_get_surface(dst_i);
	if (!rb_clip_3surf(s1, &s1_x, &s1_y, s2, &s2_x, &s2_y, dst, &dst_x, &dst_y, &w, &h))
		return;

	if (alpha > 255) alpha = 255;
	unsigned inv = 255 - alpha;

	if (SDL_MUSTLOCK(s1)) SDL_CALL(SDL_LockSurface, s1);
	if (s2 != s1 && SDL_MUSTLOCK(s2)) SDL_CALL(SDL_LockSurface, s2);
	if (dst != s1 && dst != s2 && SDL_MUSTLOCK(dst)) SDL_CALL(SDL_LockSurface, dst);

	for (int row = 0; row < h; row++) {
		const uint8_t *p1 = (const uint8_t*)s1->pixels + (size_t)(s1_y + row) * s1->pitch + (size_t)s1_x * 3;
		const uint8_t *p2 = (const uint8_t*)s2->pixels + (size_t)(s2_y + row) * s2->pitch + (size_t)s2_x * 3;
		uint8_t *dp = (uint8_t*)dst->pixels + (size_t)(dst_y + row) * dst->pitch + (size_t)dst_x * 3;
		for (int col = 0; col < w; col++, p1 += 3, p2 += 3, dp += 3) {
			dp[0] = (uint8_t)((p1[0] * alpha + p2[0] * inv) / 255);
			dp[1] = (uint8_t)((p1[1] * alpha + p2[1] * inv) / 255);
			dp[2] = (uint8_t)((p1[2] * alpha + p2[2] * inv) / 255);
		}
	}

	if (dst != s1 && dst != s2 && SDL_MUSTLOCK(dst)) SDL_UnlockSurface(dst);
	if (s2 != s1 && SDL_MUSTLOCK(s2)) SDL_UnlockSurface(s2);
	if (SDL_MUSTLOCK(s1)) SDL_UnlockSurface(s1);
	gfx_dirty(dst_i, dst_x, dst_y, w, h);
}

static void rb_mask_blend(int sx, int sy, int w, int h, unsigned si,
		int dx, int dy, unsigned di)
{
	uint32_t mask_off = mem_get_var32(4);
	if (mask_off > MEMORY_FILE_DATA_SIZE - 4)
		return;
	const uint8_t *hdr = memory.file_data + mask_off;
	int mw = le_get16(hdr, 0);
	int mh = le_get16(hdr, 2);
	if (mw <= 0 || mh <= 0 || (uint64_t)mask_off + 4 + (uint64_t)mw * mh > MEMORY_FILE_DATA_SIZE)
		return;
	const uint8_t *mask = hdr + 4;

	SDL_Surface *src = gfx_get_surface(si);
	SDL_Surface *dst = gfx_get_surface(di);
	SDL_Rect sr = { sx, sy, w, h };
	SDL_Point dp = { dx, dy };
	if (!gfx_copy_clip(src, &sr, dst, &dp))
		return;

	int mx0 = sr.x - sx;
	int my0 = sr.y - sy;
	if (sr.w > mw - mx0) sr.w = mw - mx0;
	if (sr.h > mh - my0) sr.h = mh - my0;
	if (sr.w <= 0 || sr.h <= 0)
		return;

	if (SDL_MUSTLOCK(src)) SDL_CALL(SDL_LockSurface, src);
	if (dst != src && SDL_MUSTLOCK(dst)) SDL_CALL(SDL_LockSurface, dst);

	for (int row = 0; row < sr.h; row++) {
		const uint8_t *sp = (const uint8_t*)src->pixels + (size_t)(sr.y + row) * src->pitch + (size_t)sr.x * 3;
		uint8_t *tp = (uint8_t*)dst->pixels + (size_t)(dp.y + row) * dst->pitch + (size_t)dp.x * 3;
		const uint8_t *mp = mask + (size_t)(my0 + row) * mw + mx0;
		for (int col = 0; col < sr.w; col++, sp += 3, tp += 3, mp++) {
			unsigned m = *mp;
			if (m == 255)
				continue;
			if (m == 0) {
				tp[0] = sp[0]; tp[1] = sp[1]; tp[2] = sp[2];
			} else {
				unsigned inv = 255 - m;
				unsigned r = (inv * sp[0] + m * tp[0]) / 255;
				unsigned g = (inv * sp[1] + m * tp[1]) / 255;
				unsigned b = (inv * sp[2] + m * tp[2]) / 255;
				tp[0] = (uint8_t)(r > 255 ? 255 : r);
				tp[1] = (uint8_t)(g > 255 ? 255 : g);
				tp[2] = (uint8_t)(b > 255 ? 255 : b);
			}
		}
	}

	if (dst != src && SDL_MUSTLOCK(dst)) SDL_UnlockSurface(dst);
	if (SDL_MUSTLOCK(src)) SDL_UnlockSurface(src);
	gfx_dirty(di, dp.x, dp.y, sr.w, sr.h);
}

static void rb_pan_scroll(int dir, int x0, int y0, int x1, int y1, unsigned si, int speed)
{
	if (speed <= 0)
		speed = 4;
	int cur_x = x0, cur_y = y0;
	vm_timer_t timer = vm_timer_create();

	while (true) {
		int step = (input_down(INPUT_SHIFT) || rb_is_skipping_text()) ? 64 : speed;
		if (dir == 0) {
			if (cur_y < y1) {
				cur_y += step;
				if (cur_y > y1) cur_y = y1;
			} else if (cur_y > y1) {
				cur_y -= step;
				if (cur_y < y1) cur_y = y1;
			}
		} else {
			if (cur_x < x1) {
				cur_x += step;
				if (cur_x > x1) cur_x = x1;
			} else if (cur_x > x1) {
				cur_x -= step;
				if (cur_x < x1) cur_x = x1;
			}
		}
		gfx_copy(cur_x, cur_y, 640, 480, si, 0, 0, 0);
		gfx_update();
		vm_peek();
		if ((dir == 0 && cur_y == y1) || (dir != 0 && cur_x == x1))
			break;
		vm_timer_tick(&timer, 15);
	}
}

static void rb_wave_init(int period, int table_idx, int amp, int start_angle, int end_angle, int dst_off)
{
	rb_wave_period = period;
	rb_wave_amp = amp > 0 ? amp : 1;
	if (period <= 0 || start_angle >= end_angle)
		return;
	double half_p = (double)(period / 2);
	if (half_p == 0.0)
		half_p = 1.0;

	int base = table_idx * RB_WAVE_ROWS + dst_off;
	int k = 0;
	for (double a = (double)start_angle; a < (double)end_angle; a += 1.0, k++) {
		int idx = base + k;
		if (idx >= 0 && idx < RB_WAVE_TABLES * RB_WAVE_ROWS) {
			int px = (int)(sin(a * M_PI / half_p) * (double)amp);
			rb_wave_table[idx] = (int16_t)(px * 3);
		}
	}
}

static void rb_wave_blit(unsigned src_i, unsigned dst_i, unsigned phase)
{
	SDL_Surface *src = gfx_get_surface(src_i);
	SDL_Surface *dst = gfx_get_surface(dst_i);
	if (!src || !dst)
		return;

	unsigned max_phase = (rb_wave_amp > 1) ? (unsigned)(rb_wave_amp - 1) * RB_WAVE_ROWS : 0;
	if (phase > max_phase)
		phase = max_phase;
	if (phase >= RB_WAVE_TABLES * RB_WAVE_ROWS)
		phase = 0;

	int w = min(640, min(src->w, dst->w));
	int h = min(480, min(src->h, dst->h));

	if (SDL_MUSTLOCK(src)) SDL_CALL(SDL_LockSurface, src);
	if (dst != src && SDL_MUSTLOCK(dst)) SDL_CALL(SDL_LockSurface, dst);

	for (int y = 0; y < h; y++) {
		const uint8_t *sp = (const uint8_t*)src->pixels + (size_t)y * src->pitch;
		uint8_t *dp = (uint8_t*)dst->pixels + (size_t)y * dst->pitch;
		int idx = (int)phase + y;
		int shift_px = (idx >= 0 && idx < RB_WAVE_TABLES * RB_WAVE_ROWS)
				? (rb_wave_table[idx] / 3) : 0;

		if (shift_px == 0) {
			if (dp != sp)
				memcpy(dp, sp, (size_t)w * 3);
		} else if (shift_px > 0) {
			if (shift_px >= w) {
				memset(dp, 0, (size_t)w * 3);
			} else {
				memmove(dp + (size_t)shift_px * 3, sp, (size_t)(w - shift_px) * 3);
				memset(dp, 0, (size_t)shift_px * 3);
			}
		} else {
			int abs_s = -shift_px;
			if (abs_s >= w) {
				memset(dp, 0, (size_t)w * 3);
			} else {
				memmove(dp, sp + (size_t)abs_s * 3, (size_t)(w - abs_s) * 3);
				memset(dp + (size_t)(w - abs_s) * 3, 0, (size_t)abs_s * 3);
			}
		}
	}

	if (dst != src && SDL_MUSTLOCK(dst)) SDL_UnlockSurface(dst);
	if (SDL_MUSTLOCK(src)) SDL_UnlockSurface(src);
	gfx_dirty(dst_i, 0, 0, w, h);
}

static void rb_whiteout_dither(int sx, int sy, int w, int h, unsigned si)
{
	SDL_Surface *surf = gfx_get_surface(si);
	SDL_Rect r = { sx, sy, w, h };
	if (!gfx_fill_clip(surf, &r))
		return;

	static const uint8_t bayer4[16] = {
		0, 8, 2, 10,
		12, 4, 14, 6,
		3, 11, 1, 9,
		15, 7, 13, 5
	};

	vm_timer_t timer = vm_timer_create();
	for (int frame = 0; frame < 72; frame++) {
		if (input_down(INPUT_SHIFT) || rb_is_skipping_text()) {
			gfx_fill(r.x, r.y, r.w, r.h, si, 0x00ffffff);
			gfx_update();
			return;
		}
		int phase = frame % 16;
		int add_val = (frame < 56) ? 32 : 64;
		if (SDL_MUSTLOCK(surf)) SDL_CALL(SDL_LockSurface, surf);
		for (int row = 0; row < r.h; row++) {
			uint8_t *p = (uint8_t*)surf->pixels + (size_t)(r.y + row) * surf->pitch + (size_t)r.x * 3;
			int brow = (row & 3) * 4;
			for (int col = 0; col < r.w; col++, p += 3) {
				if (bayer4[brow + (col & 3)] <= phase) {
					int c0 = p[0] + add_val;
					int c1 = p[1] + add_val;
					int c2 = p[2] + add_val;
					p[0] = (uint8_t)(c0 > 255 ? 255 : c0);
					p[1] = (uint8_t)(c1 > 255 ? 255 : c1);
					p[2] = (uint8_t)(c2 > 255 ? 255 : c2);
				}
			}
		}
		if (SDL_MUSTLOCK(surf)) SDL_UnlockSurface(surf);
		gfx_dirty(si, r.x, r.y, r.w, r.h);
		gfx_update();
		vm_peek();
		vm_timer_tick(&timer, 15);
	}
	gfx_fill(r.x, r.y, r.w, r.h, si, 0x00ffffff);
	gfx_update();
}

static void rb_dither_dissolve(int sx, int sy, int w, int h, unsigned si,
		int dx, int dy, unsigned di)
{
	SDL_Surface *src = gfx_get_surface(si);
	SDL_Surface *dst = gfx_get_surface(di);
	SDL_Rect sr = { sx, sy, w, h };
	SDL_Point dp = { dx, dy };
	if (!gfx_copy_clip(src, &sr, dst, &dp))
		return;

	static const uint8_t order[16][2] = {
		{0,0}, {2,2}, {0,2}, {2,0},
		{1,1}, {3,3}, {1,3}, {3,1},
		{0,1}, {2,3}, {0,3}, {2,1},
		{1,0}, {3,2}, {1,2}, {3,0},
	};

	vm_timer_t timer = vm_timer_create();
	for (int step = 0; step < 16; step++) {
		if (input_down(INPUT_SHIFT) || rb_is_skipping_text())
			break;
		int ox = order[step][0];
		int oy = order[step][1];
		if (SDL_MUSTLOCK(src)) SDL_CALL(SDL_LockSurface, src);
		if (dst != src && SDL_MUSTLOCK(dst)) SDL_CALL(SDL_LockSurface, dst);
		for (int row = oy; row < sr.h; row += 4) {
			const uint8_t *sp = (const uint8_t*)src->pixels + (size_t)(sr.y + row) * src->pitch + (size_t)(sr.x + ox) * 3;
			uint8_t *tp = (uint8_t*)dst->pixels + (size_t)(dp.y + row) * dst->pitch + (size_t)(dp.x + ox) * 3;
			for (int col = ox; col < sr.w; col += 4, sp += 12, tp += 12) {
				tp[0] = sp[0]; tp[1] = sp[1]; tp[2] = sp[2];
			}
		}
		if (dst != src && SDL_MUSTLOCK(dst)) SDL_UnlockSurface(dst);
		if (SDL_MUSTLOCK(src)) SDL_UnlockSurface(src);
		gfx_dirty(di, dp.x, dp.y, sr.w, sr.h);
		gfx_update();
		vm_peek();
		vm_timer_tick(&timer, 15);
	}
	gfx_copy(sr.x, sr.y, sr.w, sr.h, si, dp.x, dp.y, di);
	gfx_update();
}

static void rb_scale_brightness(int sx, int sy, int w, int h, unsigned si,
		int dx, int dy, unsigned di, int level)
{
	SDL_Surface *src = gfx_get_surface(si);
	SDL_Surface *dst = gfx_get_surface(di);
	SDL_Rect sr = { sx, sy, w, h };
	SDL_Point dp = { dx, dy };
	if (!gfx_copy_clip(src, &sr, dst, &dp))
		return;

	unsigned lv = (level < 0) ? 0u : (level > 255 ? 255u : (unsigned)level);

	if (SDL_MUSTLOCK(src)) SDL_CALL(SDL_LockSurface, src);
	if (dst != src && SDL_MUSTLOCK(dst)) SDL_CALL(SDL_LockSurface, dst);

	for (int row = 0; row < sr.h; row++) {
		const uint8_t *sp = (const uint8_t*)src->pixels + (size_t)(sr.y + row) * src->pitch + (size_t)sr.x * 3;
		uint8_t *tp = (uint8_t*)dst->pixels + (size_t)(dp.y + row) * dst->pitch + (size_t)dp.x * 3;
		for (int col = 0; col < sr.w; col++, sp += 3, tp += 3) {
			tp[0] = (uint8_t)((sp[0] * lv) / 255);
			tp[1] = (uint8_t)((sp[1] * lv) / 255);
			tp[2] = (uint8_t)((sp[2] * lv) / 255);
		}
	}

	if (dst != src && SDL_MUSTLOCK(dst)) SDL_UnlockSurface(dst);
	if (SDL_MUSTLOCK(src)) SDL_UnlockSurface(src);
	gfx_dirty(di, dp.x, dp.y, sr.w, sr.h);
}

static void rb_animated_darken(int sx, int sy, int w, int h, unsigned si, unsigned limit_ms)
{
	uint32_t start = vm_get_ticks();
	vm_timer_t timer = vm_timer_create();
	int alpha = 255;
	while (alpha > 0 && (uint32_t)(vm_get_ticks() - start) < limit_ms) {
		if (input_down(INPUT_SHIFT) || rb_is_skipping_text())
			break;
		rb_scale_brightness(sx, sy, w, h, si, 0, 0, 0, alpha);
		gfx_update();
		vm_peek();
		alpha -= 24;
		vm_timer_tick(&timer, 15);
	}
	rb_scale_brightness(sx, sy, w, h, si, 0, 0, 0, 0);
	gfx_update();
}

static void rb_four_phase_crossfade(void)
{
	struct { unsigned a_surf; int a_y; unsigned b_surf; int b_y; } phases[4] = {
		{ 1, 0,   3, 0   },
		{ 1, 480, 1, 0   },
		{ 1, 960, 1, 480 },
		{ 2, 0,   1, 960 },
	};
	vm_timer_t timer = vm_timer_create();
	for (int p = 0; p < 4; p++) {
		for (int step = 0; step < 16; step++) {
			if (input_down(INPUT_SHIFT) || rb_is_skipping_text()) {
				gfx_copy(0, 0, 640, 480, 2, 0, 0, 0);
				gfx_update();
				return;
			}
			unsigned alpha = (unsigned)(step * 17);
			rb_blend3(0, phases[p].a_y, 640, 480, phases[p].a_surf,
					0, phases[p].b_y, phases[p].b_surf,
					0, 0, 0, alpha);
			gfx_update();
			vm_peek();
			vm_timer_tick(&timer, 30);
		}
	}
	gfx_copy(0, 0, 640, 480, 2, 0, 0, 0);
	gfx_update();
}

static void rb_sys_graphics(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: sys_graphics_copy(params); break;
	case 1: sys_graphics_copy_masked24(params); break;
	case 2: sys_graphics_fill_bg(params); break;
	case 3: sys_graphics_copy_swap(params); break;
	case 4: sys_graphics_swap_bg_fg(params); break;
	case 5: sys_graphics_copy_progressive(params); break;
	case 6: {
		int fg_x = vm_expr_param(params, 1);
		int fg_y = vm_expr_param(params, 2);
		int w = (int)vm_expr_param(params, 3) - fg_x + 1;
		int h = (int)vm_expr_param(params, 4) - fg_y + 1;
		unsigned fg_i = vm_expr_param(params, 5);
		int bg_x = vm_expr_param(params, 6);
		int bg_y = vm_expr_param(params, 7);
		unsigned bg_i = vm_expr_param(params, 8);
		int dst_x = vm_expr_param(params, 9);
		int dst_y = vm_expr_param(params, 10);
		unsigned dst_i = vm_expr_param(params, 11);
		rb_compose24(fg_x, fg_y, w, h, fg_i, bg_x, bg_y, bg_i, dst_x, dst_y, dst_i,
				mem_get_sysvar32(11));
		break;
	}
	case 7: {
		int s1_x = vm_expr_param(params, 1);
		int s1_y = vm_expr_param(params, 2);
		int w = (int)vm_expr_param(params, 3) - s1_x + 1;
		int h = (int)vm_expr_param(params, 4) - s1_y + 1;
		unsigned s1_i = vm_expr_param(params, 5);
		int s2_x = vm_expr_param(params, 6);
		int s2_y = vm_expr_param(params, 7);
		unsigned s2_i = vm_expr_param(params, 8);
		int dst_x = vm_expr_param(params, 9);
		int dst_y = vm_expr_param(params, 10);
		unsigned dst_i = vm_expr_param(params, 11);
		unsigned alpha = vm_expr_param(params, 12);
		rb_blend3(s1_x, s1_y, w, h, s1_i, s2_x, s2_y, s2_i, dst_x, dst_y, dst_i, alpha);
		break;
	}
	case 8: {
		int sx = vm_expr_param(params, 1);
		int sy = vm_expr_param(params, 2);
		int w = (int)vm_expr_param(params, 3) - sx + 1;
		int h = (int)vm_expr_param(params, 4) - sy + 1;
		unsigned si = vm_expr_param(params, 5);
		int dx = vm_expr_param(params, 6);
		int dy = vm_expr_param(params, 7);
		unsigned di = vm_expr_param(params, 8);
		rb_mask_blend(sx, sy, w, h, si, dx, dy, di);
		break;
	}
	case 9:
		rb_pan_scroll((int)vm_expr_param(params, 1), (int)vm_expr_param(params, 2),
				(int)vm_expr_param(params, 3), (int)vm_expr_param(params, 4),
				(int)vm_expr_param(params, 5), vm_expr_param(params, 6),
				(int)vm_expr_param(params, 7));
		break;
	case 10:
		rb_wave_blit(vm_expr_param(params, 1), vm_expr_param(params, 2),
				vm_expr_param(params, 3));
		break;
	case 11:
		rb_wave_init((int)vm_expr_param(params, 1), (int)vm_expr_param(params, 2),
				(int)vm_expr_param(params, 3), (int)vm_expr_param(params, 4),
				(int)vm_expr_param(params, 5), (int)vm_expr_param(params, 6));
		break;
	case 12: {
		int sx = vm_expr_param(params, 1);
		int sy = vm_expr_param(params, 2);
		int w = (int)vm_expr_param(params, 3) - sx + 1;
		int h = (int)vm_expr_param(params, 4) - sy + 1;
		unsigned si = vm_expr_param(params, 5);
		rb_whiteout_dither(sx, sy, w, h, si);
		break;
	}
	case 13:
		/* Note: param[3], param[4] are w, h directly (not x2, y2) */
		rb_dither_dissolve((int)vm_expr_param(params, 1), (int)vm_expr_param(params, 2),
				(int)vm_expr_param(params, 3), (int)vm_expr_param(params, 4),
				vm_expr_param(params, 5), (int)vm_expr_param(params, 6),
				(int)vm_expr_param(params, 7), vm_expr_param(params, 8));
		break;
	case 14: {
		int s1_x = vm_expr_param(params, 1);
		int s1_y = vm_expr_param(params, 2);
		int w = (int)vm_expr_param(params, 3) - s1_x + 1;
		int h = (int)vm_expr_param(params, 4) - s1_y + 1;
		unsigned s1_i = vm_expr_param(params, 5);
		int s2_x = vm_expr_param(params, 6);
		int s2_y = vm_expr_param(params, 7);
		unsigned s2_i = vm_expr_param(params, 8);
		int dst_x = vm_expr_param(params, 9);
		int dst_y = vm_expr_param(params, 10);
		unsigned dst_i = vm_expr_param(params, 11);
		int step = (int)vm_expr_param(params, 12);
		if (step <= 0) step = 16;
		vm_timer_t timer = vm_timer_create();
		for (int a = 0; a < 255; a += step) {
			if (input_down(INPUT_SHIFT) || rb_is_skipping_text())
				break;
			rb_blend3(s1_x, s1_y, w, h, s1_i, s2_x, s2_y, s2_i, dst_x, dst_y, dst_i, (unsigned)a);
			gfx_update();
			vm_peek();
			vm_timer_tick(&timer, 15);
		}
		gfx_copy(s1_x, s1_y, w, h, s1_i, dst_x, dst_y, dst_i);
		gfx_update();
		break;
	}
	case 15: {
		int sx = vm_expr_param(params, 1);
		int sy = vm_expr_param(params, 2);
		int w = (int)vm_expr_param(params, 3) - sx + 1;
		int h = (int)vm_expr_param(params, 4) - sy + 1;
		unsigned si = vm_expr_param(params, 5);
		int dx = vm_expr_param(params, 6);
		int dy = vm_expr_param(params, 7);
		unsigned di = vm_expr_param(params, 8);
		int level = (int)vm_expr_param(params, 9);
		rb_scale_brightness(sx, sy, w, h, si, dx, dy, di, level);
		break;
	}
	case 16: {
		int sx = vm_expr_param(params, 1);
		int sy = vm_expr_param(params, 2);
		int w = (int)vm_expr_param(params, 3) - sx + 1;
		int h = (int)vm_expr_param(params, 4) - sy + 1;
		unsigned si = vm_expr_param(params, 5);
		unsigned limit = vm_expr_param(params, 6);
		rb_animated_darken(sx, sy, w, h, si, limit);
		break;
	}
	case 17:
		rb_four_phase_crossfade();
		break;
	default:
		WARNING("Refrain Blue: System.Graphics[%u] not implemented", params->params[0].val);
		break;
	}
}

static void rb_sys_wait(struct param_list *params)
{
	texthook_commit();
	if (params->nr_params != 0) {
		unsigned ticks = vm_expr_param(params, 0) / 4;
		if (ticks == 0) {
			vm_peek();
			return;
		}
		uint32_t dur_ms = ticks * 15u;
		uint32_t start = vm_get_ticks();
		while ((uint32_t)(vm_get_ticks() - start) < dur_ms) {
			vm_peek();
			uint32_t elapsed = vm_get_ticks() - start;
			if (elapsed < dur_ms)
				vm_delay((int)min(dur_ms - elapsed, 8u));
		}
		return;
	}

	if (input_down(INPUT_CTRL)) {
		audio_stop(AUDIO_CH_VOICE0);
		vm_peek();
		vm_delay(config.msg_skip_delay);
		return;
	}
	while (true) {
		if (input_down(INPUT_CTRL)) {
			audio_stop(AUDIO_CH_VOICE0);
			vm_peek();
			vm_delay(config.msg_skip_delay);
			return;
		}
		if (input_down(INPUT_ACTIVATE)) {
			audio_stop(AUDIO_CH_VOICE0);
			while (input_down(INPUT_ACTIVATE) && !input_down(INPUT_CTRL)) {
				vm_peek();
				vm_delay(8);
			}
			return;
		}
		vm_peek();
		vm_delay(16);
	}
}

static void rb_sys_farcall(struct param_list *params)
{
	uint32_t addr = vm_expr_param(params, 0);
	bool is_backlog = (addr >= offsetof(struct memory, backlog)
			&& addr < offsetof(struct memory, backlog) + sizeof(memory.backlog));
	bool prev = rb_replaying_backlog;
	if (is_backlog)
		rb_replaying_backlog = true;
	sys_farcall(params);
	rb_replaying_backlog = prev;
}

static void rb_sys_get_time(struct param_list *params)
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

static void rb_sys_backlog(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: backlog_clear(); break;
	case 1: backlog_prepare(); break;
	case 2: backlog_commit(); break;
	case 3: mem_set_var32(18, backlog_count()); break;
	case 4: mem_set_var32(18, backlog_get_pointer(vm_expr_param(params, 1))); break;
	case 5:
		if (vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG_TEXT)) {
			backlog_push_byte(0xee);
			backlog_push_byte((uint8_t)vm_expr_param(params, 1));
		}
		break;
	default:
		WARNING("Refrain Blue: System.Backlog[%u] not implemented", params->params[0].val);
		break;
	}
}

static void rb_sys_ruby(struct param_list *params)
{
	const char *str = vm_string_param(params, 0);
	int x = (int)vm_expr_param(params, 1);
	int y = (int)vm_expr_param(params, 2);

	if (vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG_TEXT) && mem_get_var4(2034) == 0) {
		backlog_push_byte(0xef);
		backlog_push_byte((uint8_t)((x >> 8) & 0xff));
		backlog_push_byte((uint8_t)(x & 0xff));
		backlog_push_byte((uint8_t)((y >> 8) & 0xff));
		backlog_push_byte((uint8_t)(y & 0xff));
		for (const char *p = str; *p; p++)
			backlog_push_byte((uint8_t)*p);
		backlog_push_byte(0x00);
	}

	rb_draw_ruby_str(str, x, y);
}

/* ------------------------------------------------------------------------- */
/* Util Functions (0x10): All 31 Verified Refrain Blue Util Cases            */
/* ------------------------------------------------------------------------- */

/* Util[0]: direct scroll blit of surface[1](0, y + 480, 640, 480) to screen */
static void rb_util_0(struct param_list *params)
{
	int y = (int)vm_expr_param(params, 2);
	SDL_Surface *s1 = gfx_get_surface(1);
	if (!s1 || !gfx.display || gfx.hidden)
		return;
	int sy = y + 480;
	if (sy < 0) sy = 0;
	if (sy + 480 > s1->h) sy = s1->h - 480;
	if (sy < 0) sy = 0;
	SDL_Rect sr = { 0, sy, min(640, s1->w), min(480, s1->h - sy) };
	SDL_Rect dr = { 0, 0, sr.w, sr.h };
	if (SDL_BlitSurface(s1, &sr, gfx.display, &dr) < 0) {
		WARNING("SDL_BlitSurface: %s", SDL_GetError());
		return;
	}
	if (gfx_render_begin()) {
		if (gfx.texture) {
			if (SDL_UpdateTexture(gfx.texture, NULL, gfx.display->pixels, gfx.display->pitch) < 0) {
				WARNING("SDL_UpdateTexture: %s", SDL_GetError());
			} else if (SDL_RenderClear(gfx.renderer) < 0
					|| SDL_RenderCopy(gfx.renderer, gfx.texture, NULL, NULL) < 0) {
				WARNING("SDL_RenderCopy: %s", SDL_GetError());
			} else {
				SDL_RenderPresent(gfx.renderer);
			}
		}
		gfx_render_end();
	}
}

/* Util[1]: rect alpha cross-fade onto surface[0] (p3, p4 are w, h) */
static void rb_util_1(struct param_list *params)
{
	int sx = (int)vm_expr_param(params, 1);
	int sy = (int)vm_expr_param(params, 2);
	int w  = (int)vm_expr_param(params, 3);
	int h  = (int)vm_expr_param(params, 4);
	unsigned si = vm_expr_param(params, 5);
	int dx = (int)vm_expr_param(params, 6);
	int dy = (int)vm_expr_param(params, 7);

	vm_timer_t timer = vm_timer_create();
	for (int a = 0; a < 255; a += 24) {
		if (input_down(INPUT_SHIFT) || rb_is_skipping_text())
			break;
		rb_blend3(sx, sy, w, h, si, dx, dy, 0, dx, dy, 0, (unsigned)a);
		gfx_update();
		vm_peek();
		vm_timer_tick(&timer, 8);
	}
	gfx_copy(sx, sy, w, h, si, dx, dy, 0);
	gfx_update();
}

/* Util[2]: get tick count -> var32[18] */
static void rb_util_2(struct param_list *params)
{
	mem_set_var32(18, vm_get_ticks());
}

/* Util[3]: unskippable timer wait (start_ms, dur_ms) */
static void rb_util_3(struct param_list *params)
{
	uint32_t start = vm_expr_param(params, 1);
	uint32_t dur   = vm_expr_param(params, 2);
	while ((uint32_t)(vm_get_ticks() - start) < dur) {
		vm_peek();
		uint32_t rem = dur - (uint32_t)(vm_get_ticks() - start);
		vm_delay((int)min(rem, 8u));
	}
}

/* Util[5]: force repaint */
static void rb_util_5(struct param_list *params)
{
	gfx_screen_dirty();
	gfx_update();
}

/* Util[6]: set text advance/skip mode */
static void rb_util_6(struct param_list *params)
{
	if (mem_get_var4(2018) == 1)
		return;
	uint8_t mode = (uint8_t)vm_expr_param(params, 1);
	if (mode == 4) {
		/* Auto-voice mode requires all 3 voice packs */
		if (!config.file.voice.arc || !config.file.voice2.arc || !config.file.voice3.arc)
			return;
	} else {
		mem_set_sysvar16(RB_SV16_TEXT_DELAY, mem_get_sysvar16(RB_SV16_CFG_TEXT_DELAY));
		mem_set_sysvar16(RB_SV16_TEXT_SPEED, mem_get_sysvar16(RB_SV16_CFG_TEXT_SPEED));
	}
	mem_set_var4(2009, mode);
}

/* Util[8]: load & apply config defaults */
static void rb_util_8(struct param_list *params)
{
	rb_apply_config_defaults();
}

/* Util[9]: save current MES IP -> var32[7] */
static void rb_util_9(struct param_list *params)
{
	mem_set_var32(7, vm.ip.ptr);
}

/* Util[10]: restore MES IP = var32[7] + 1 */
static void rb_util_10(struct param_list *params)
{
	uint32_t saved = mem_get_var32(7);
	if (saved >= MEMORY_FILE_DATA_SIZE - 1) {
		WARNING("Refrain Blue: Util[10] invalid saved IP %u", saved);
		return;
	}
	vm.ip.ptr = saved + 1;
}

/* Util[11]: 16-step zoom-in of surface[1] to screen, then copy surface[3] -> surface[0] */
static void rb_util_11(struct param_list *params)
{
	SDL_Surface *s1 = gfx_get_surface(1);
	SDL_Surface *s0 = gfx_get_surface(0);
	if (s1 && s0) {
		vm_timer_t timer = vm_timer_create();
		for (int i = 0; i < 15; i++) {
			if (input_down(INPUT_SHIFT) || rb_is_skipping_text())
				break;
			SDL_Rect sr = { 26 * (i + 1), 9 * (i + 1), 640 - 40 * (i + 1), 480 - 30 * (i + 1) };
			SDL_Rect dr = { 0, 0, 640, 480 };
			SDL_CALL(SDL_BlitScaled, s1, &sr, s0, &dr);
			gfx_screen_dirty();
			gfx_update();
			vm_peek();
			vm_timer_tick(&timer, 15);
		}
	}
	gfx_copy(0, 0, 640, 480, 3, 0, 0, 0);
	gfx_update();
}

/* Util[12]: horizontal split slide-in + fade onto surface[0] */
static void rb_util_12(struct param_list *params)
{
	int sx = 0, sy = 0, dx2 = 640, dy2 = 480, dx = 0, dy = 0;
	unsigned si = 2;
	if (params->nr_params > 1) {
		sx  = (int)vm_expr_param(params, 1);
		sy  = (int)vm_expr_param(params, 2);
		dx2 = (int)vm_expr_param(params, 3);
		dy2 = (int)vm_expr_param(params, 4);
		dx  = (int)vm_expr_param(params, 5);
		dy  = (int)vm_expr_param(params, 6);
		si  = vm_expr_param(params, 7);
	}
	int w = dx2 - dx;
	int h = dy2 - dy;
	if (w <= 0 || h <= 0)
		return;

	int step_w = w / 10;
	if (step_w < 1) step_w = 1;
	int alpha = 12;
	vm_timer_t timer = vm_timer_create();

	for (int cur_w = step_w; cur_w <= w; cur_w += step_w, alpha += 12) {
		if (input_down(INPUT_SHIFT) || rb_is_skipping_text())
			break;
		unsigned a = (unsigned)(alpha > 255 ? 255 : alpha);
		rb_blend3(sx + w - cur_w, sy, cur_w, h, si, dx, dy, 0, dx, dy, 0, a);
		rb_blend3(sx, sy, cur_w, h, si, dx + w - cur_w, dy, 0, dx + w - cur_w, dy, 0, a);
		gfx_update();
		vm_peek();
		vm_timer_tick(&timer, 15);
	}
	gfx_copy(sx, sy, w, h, si, dx, dy, 0);
	gfx_update();
}

/* Util[13]: 4-corner diagonal slide-in + fade onto surface[0], THEN wait ACTIVATE click+release */
static void rb_util_13(struct param_list *params)
{
	int sx = 0, sy = 0, dx2 = 640, dy2 = 480, dx = 0, dy = 0;
	unsigned si = 2, mask = 0xffff;
	int steps = 8;
	if (params->nr_params > 1) {
		sx    = (int)vm_expr_param(params, 1);
		sy    = (int)vm_expr_param(params, 2);
		dx2   = (int)vm_expr_param(params, 3);
		dy2   = (int)vm_expr_param(params, 4);
		dx    = (int)vm_expr_param(params, 5);
		dy    = (int)vm_expr_param(params, 6);
		si    = vm_expr_param(params, 7);
		mask  = vm_expr_param(params, 8);
		steps = (int)vm_expr_param(params, 9);
	}
	int w = dx2 - dx;
	int h = dy2 - dy;
	if (w <= 0 || h <= 0)
		return;
	if (steps <= 0) steps = 8;

	int step_w = w / steps;
	if (step_w < 1) step_w = 1;
	int step_a = 128 / steps;
	if (step_a < 1) step_a = 1;

	bool skipped = false;
	int alpha = step_a;
	vm_timer_t timer = vm_timer_create();

	for (int cur_w = step_w; cur_w <= w; cur_w += step_w, alpha += step_a) {
		if (input_down(INPUT_SHIFT) || rb_is_skipping_text()) {
			skipped = true;
			break;
		}
		int rem_h = ((w - cur_w) * h) / w;
		int cur_h = h - rem_h;
		unsigned a = (unsigned)(alpha > 255 ? 255 : alpha);
		if (mask & 0xf000)
			rb_blend3(sx + w - cur_w, sy + rem_h, cur_w, cur_h, si, dx, dy, 0, dx, dy, 0, a);
		if (mask & 0x0f00)
			rb_blend3(sx, sy + rem_h, cur_w, cur_h, si, dx + w - cur_w, dy, 0, dx + w - cur_w, dy, 0, a);
		if (mask & 0x00f0)
			rb_blend3(sx + w - cur_w, sy, cur_w, cur_h, si, dx, dy + h - cur_h, 0, dx, dy + h - cur_h, 0, a);
		if (mask & 0x000f)
			rb_blend3(sx, sy, cur_w, cur_h, si, dx + w - cur_w, dy + rem_h, 0, dx + w - cur_w, dy + rem_h, 0, a);
		gfx_update();
		vm_peek();
		vm_timer_tick(&timer, 15);
	}

	if (!skipped) {
		while ((alpha += step_a) <= 255) {
			if (input_down(INPUT_SHIFT) || rb_is_skipping_text())
				break;
			rb_blend3(sx, sy, w, h, si, dx, dy, 0, dx, dy, 0, (unsigned)alpha);
			gfx_update();
			vm_peek();
			vm_timer_tick(&timer, 15);
		}
	}

	gfx_copy(sx, sy, w, h, si, dx, dy, 0);
	gfx_update();

	/* Phase 4: wait until ACTIVATE is pressed and released */
	while (!input_down(INPUT_ACTIVATE) && !input_down(INPUT_CTRL)) {
		vm_peek();
		vm_delay(16);
	}
	while (input_down(INPUT_ACTIVATE) && !input_down(INPUT_CTRL)) {
		vm_peek();
		vm_delay(8);
	}
}

/* Util[14]: poll function keys / click -> var4[2016] */
static void rb_util_14(struct param_list *params)
{
	const uint8_t *keys = SDL_GetKeyboardState(NULL);
	if (keys) {
		int fk = -1;
		if (keys[SDL_SCANCODE_F6]) fk = 0;
		else if (keys[SDL_SCANCODE_F7]) fk = 2;
		else if (keys[SDL_SCANCODE_F8]) fk = 3;
		else if (keys[SDL_SCANCODE_F9]) fk = 4;
		if (fk >= 0) {
			mem_set_sysvar16(RB_SV16_TEXT_DELAY, mem_get_sysvar16(RB_SV16_CFG_TEXT_DELAY));
			mem_set_sysvar16(RB_SV16_TEXT_SPEED, mem_get_sysvar16(RB_SV16_CFG_TEXT_SPEED));
			mem_set_var4(2016, (uint8_t)fk);
			return;
		}
	}
	if (input_down(INPUT_ACTIVATE)) {
		mem_set_var4(2016, 5);
	} else if (input_down(INPUT_CANCEL)) {
		mem_set_var4(2016, 6);
	} else {
		mem_set_var4(2016, 0xff);
	}
}

/* Util[16]: build backlog mouse hitbox table */
static void rb_util_16(struct param_list *params)
{
	for (int i = 0; i < RB_HITBOX_MAX; i++)
		rb_hitboxes[i] = (struct rb_hitbox) { 0xffff, 641, 481, 640, 480 };

	rb_hitboxes[0] = (struct rb_hitbox) { 100, 304, 2,   336, 34  };
	rb_hitboxes[1] = (struct rb_hitbox) { 101, 304, 448, 336, 480 };

	unsigned acc_y = 0;
	unsigned i = 0;
	for (; i < 12 && (2 + i) < RB_HITBOX_MAX - 1; i++) {
		uint8_t lines = mem_get_var4(2020 + i);
		if (lines == 0xff)
			break;
		unsigned h = (unsigned)lines * 34u;
		if (rb_backlog_has_voice[i] == 1) {
			uint16_t y1 = (uint16_t)(acc_y + 27);
			uint16_t y2 = (uint16_t)(acc_y + h + 26);
			rb_hitboxes[2 + i] = (struct rb_hitbox) { (uint16_t)(i + 1), 0, y1, 640, y2 };
			mem_set_sysvar16(120 + 2 * i, y1);
			mem_set_sysvar16(121 + 2 * i, y2);
		} else {
			rb_hitboxes[2 + i] = (struct rb_hitbox) { 0, 0, 0, 0, 0 };
			mem_set_sysvar32(22 + i, 0);
		}
		acc_y += h;
	}
	rb_hitboxes[2 + i] = (struct rb_hitbox) { 0xffff, 641, 481, 640, 480 };
}

/* Util[17]: hit-test cursor against Util[16] hitbox table -> var16[18] */
static void rb_util_17(struct param_list *params)
{
	unsigned cx = 0, cy = 0;
	cursor_get_pos(&cx, &cy);
	for (int i = 0; i < RB_HITBOX_MAX; i++) {
		if (rb_hitboxes[i].id == 0xffff)
			break;
		if (rb_hitboxes[i].id != 0
				&& cx >= rb_hitboxes[i].x1 && cx <= rb_hitboxes[i].x2
				&& cy >= rb_hitboxes[i].y1 && cy <= rb_hitboxes[i].y2) {
			mem_set_var16(18, rb_hitboxes[i].id);
			return;
		}
	}
	mem_set_var16(18, 0xffff);
}

/* Util[21]: BGM name -> track ID lookup -> var16[14] */
static void rb_util_21(struct param_list *params)
{
	static const char *const bgm_names[28] = {
		"tinatu", "nao", "yuori", "tugumi", "shizuku", "still", "orihime",
		"morning", "room", "comical", "everyday", "everynight", "refresh",
		"outside", "stillnight", "mikage", "past", "serious", "sad", "coll",
		"soft", "lovelove", "kame", "end1", "end2", "last", "rb_master", "rb_ok"
	};
	const char *name = vm_string_param(params, 1);
	for (unsigned i = 0; i < ARRAY_SIZE(bgm_names); i++) {
		if (!strcasecmp(name, bgm_names[i])) {
			mem_set_var16(14, (uint16_t)(i + 2));
			return;
		}
	}
}

/* Util[23]: replay voice(s) for 1-based backlog entry_idx */
static void rb_util_23(struct param_list *params)
{
	unsigned idx1 = vm_expr_param(params, 1);
	if (idx1 < 1 || idx1 > RB_BACKLOG_MAX_ENTRIES)
		return;
	unsigned entry = idx1 - 1;

	rb_backlog_replaying = true;
	for (unsigned slot = 0; slot < RB_BACKLOG_MAX_SUBVOICES; slot++) {
		const char *vname = rb_backlog_voices[slot][entry];
		if (!vname[0])
			continue;
		if (slot > 0) {
			rb_voice_wait();
			uint32_t t0 = vm_get_ticks();
			while ((uint32_t)(vm_get_ticks() - t0) < 1000u) {
				if (input_down(INPUT_ACTIVATE) || input_down(INPUT_CANCEL))
					goto done;
				vm_peek();
				vm_delay(16);
			}
		}
		rb_voice_play_internal(vname, false);
		if (slot == 0) {
			uint32_t t0 = vm_get_ticks();
			while ((uint32_t)(vm_get_ticks() - t0) < 1000u) {
				if (input_down(INPUT_ACTIVATE) || input_down(INPUT_CANCEL))
					goto done;
				vm_peek();
				vm_delay(16);
			}
		}
	}
done:
	rb_backlog_replaying = false;
	rb_replaying_backlog = false;
}

/* Util[24]: clear backlog page voice state & wait ACTIVATE keyup */
static void rb_util_24(struct param_list *params)
{
	rb_backlog_line_count = 0;
	memset(rb_backlog_has_voice, 0, sizeof(rb_backlog_has_voice));
	memset(rb_backlog_has_subvoice, 0, sizeof(rb_backlog_has_subvoice));
	for (unsigned s = 0; s < RB_BACKLOG_MAX_SUBVOICES; s++) {
		for (unsigned e = 0; e < RB_BACKLOG_MAX_ENTRIES; e++)
			rb_backlog_voices[s][e][0] = '\0';
	}
	while (input_down(INPUT_ACTIVATE)) {
		vm_peek();
		vm_delay(8);
	}
}

/* Util[25]: conditional anim stop */
static void rb_util_25(struct param_list *params)
{
	if (mem_get_var4(2006) == 1) {
		unsigned slot = rb_last_stopped_stream_was_0 ? 0 : 10;
		anim_stop(slot);
	}
}

/* Util[26]: get save slot timestamp (MM, DD, hh, mm or 99,99,99,99) -> var16[0..3] */
static void rb_util_26(struct param_list *params)
{
	unsigned slot = vm_expr_param(params, 1);
	struct tm tm_val;
	if (slot >= 1 && slot <= 99 && savedata_get_mtime(_sys_save_name(slot), &tm_val)) {
		mem_set_var16(0, (uint16_t)(tm_val.tm_mon + 1));
		mem_set_var16(1, (uint16_t)tm_val.tm_mday);
		mem_set_var16(2, (uint16_t)tm_val.tm_hour);
		mem_set_var16(3, (uint16_t)tm_val.tm_min);
	} else {
		mem_set_var16(0, 99);
		mem_set_var16(1, 99);
		mem_set_var16(2, 99);
		mem_set_var16(3, 99);
	}
}

/* Util[27]: invoke system/menu procedure 70 */
static void rb_util_27(struct param_list *params)
{
	uint32_t arg = vm_expr_param(params, 1);
	mem_set_var32(18, 9);
	mem_set_var32(19, arg);
	bool log_text_was_on = vm_flag_is_on(FLAG_LOG_TEXT);
	vm_flag_off(FLAG_LOG_TEXT);
	if (vm.procedures[70].code)
		vm_call_procedure(70);
	if (log_text_was_on)
		vm_flag_on(FLAG_LOG_TEXT);
	mem_set_var4(2000, 1);
	vm_flag_on(FLAG_MENU_RETURN);
}

/* Util[28]: play voice-config-dependent simultaneous voice line */
static void rb_util_28(struct param_list *params)
{
	static const char *const voice_tbl[7][8] = {
		{ "", "i0544.wav", "c0058.wav", "c0058m.wav", "",          "i0544.wav",  "c0058.wav",  "c0058m.wav"  },
		{ "", "i4862.wav", "a0375.wav", "a0375m.wav", "",          "i4862.wav",  "a0375.wav",  "a0375m.wav"  },
		{ "", "",          "a0626.wav", "a0626.wav",  "zo0194.wav","zo0194.wav", "a0626m.wav", "a0626m.wav"  },
		{ "", "i2648.wav", "c0440.wav", "c0440m.wav", "",          "i2648.wav",  "c0440.wav",  "c0440m.wav"  },
		{ "", "i2944.wav", "c0778.wav", "c0778m.wav", "zp0117.wav","i2944m.wav", "zp0117m.wav","c0778m2.wav" },
		{ "", "i3775.wav", "e0575.wav", "e0575m.wav", "",          "i3775.wav",  "e0575.wav",  "e0575m.wav"  },
		{ "", "i4157.wav", "g0485.wav", "g0485m.wav", "",          "i4157.wav",  "g0485.wav",  "g0485m.wav"  },
	};
	unsigned slot = vm_expr_param(params, 1);
	if (slot >= 7)
		return;
	unsigned mask = 0;
	if (config.file.voice.arc  && rb_men_voice_on)   mask |= 1u;
	if (config.file.voice2.arc && rb_girls_voice_on) mask |= 2u;
	if (config.file.voice3.arc && rb_other_voice_on) mask |= 4u;
	const char *name = voice_tbl[slot][mask];
	if (name[0])
		rb_voice_play_internal(name, false);
}

/* Util[29]: play numbered BGM track */
static void rb_util_29(struct param_list *params)
{
	rb_play_bgm_track(vm_expr_param(params, 1));
}

/* Util[42]: push 0xDD font/palette metadata tag to backlog */
static void rb_util_42(struct param_list *params)
{
	if (vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG_TEXT)) {
		backlog_push_byte(0xdd);
		backlog_push_byte(mem_get_var4(2011));
		backlog_push_byte((uint8_t)(mem_get_sysvar16(RB_SV16_PAL_INDEX) & 0xff));
	}
}

/* Util[51] / Util[52]: 1-level menu table save/restore */
static void rb_util_51(struct param_list *params)
{
	menu_save_state();
}

static void rb_util_52(struct param_list *params)
{
	menu_restore_state();
}

/* Util[100]: ending staff roll (skippable via Cancel/RMB) */
static void rb_util_100(struct param_list *params)
{
	gfx_copy(0, 0, 640, 480, 3, 0, 0, 0);
	gfx_update();
	/* Run graceful skippable credit hold (full ending BGM plays until cancelled or finishes) */
	uint32_t start = vm_get_ticks();
	while ((uint32_t)(vm_get_ticks() - start) < 165000u) {
		if (input_down(INPUT_CANCEL) || input_down(INPUT_CTRL)) {
			while (input_down(INPUT_CANCEL)) {
				vm_peek();
				vm_delay(8);
			}
			break;
		}
		if (!audio_is_playing(AUDIO_CH_BGM) && (uint32_t)(vm_get_ticks() - start) > 3000u)
			break;
		vm_peek();
		vm_delay(16);
	}
}

/* Util[300] / Util[301]: AVI movie open & play (graceful no-op skip) */
static void rb_util_300(struct param_list *params)
{
	if (params->nr_params > 4 && params->params[4].type == MES_PARAM_STRING) {
		snprintf(rb_movie_name, sizeof(rb_movie_name), "%s", params->params[4].str);
	} else {
		rb_movie_name[0] = '\0';
	}
	if (params->nr_params > 8 && vm_expr_param(params, 7) != 0
			&& params->params[8].type == MES_PARAM_STRING) {
		snprintf(rb_movie_audio, sizeof(rb_movie_audio), "%s", params->params[8].str);
	} else {
		rb_movie_audio[0] = '\0';
	}
	rb_movie_opened = true;
}

static void rb_util_301(struct param_list *params)
{
	if (rb_movie_opened) {
		NOTICE("Refrain Blue: skipping AVI movie \"%s\"", rb_movie_name);
		rb_movie_opened = false;
	}
}

static void rb_fini(void)
{
	rb_reset_state();
}

/* ------------------------------------------------------------------------- */
/* Game Descriptor                                                           */
/* ------------------------------------------------------------------------- */

struct game game_refrain_blue = {
	.id = GAME_REFRAIN_BLUE,
	.surface_sizes = {
		{ 640, 480 },   /* 0: primary display */
		{ 640, 1440 },  /* 1: tall scroll / CG bank */
		{ 2000, 2000 }, /* 2: large panoramic / credits CG */
		{ 640, 480 },   /* 3: background / transition bank */
		{ 320, 240 },   /* 4 */
		{ 320, 468 },   /* 5 */
		{ 640, 480 },   /* 6 */
		{ 640, 480 },   /* 7 */
		{ 640, 480 },   /* 8 */
		{ 640, 480 },   /* 9 */
		{ 640, 480 },   /* 10 */
	},
	.bpp = 24,
	.var4_size = VAR4_SIZE,
	.mem16_size = MEM16_SIZE,
	.init = rb_init,
	.fini = rb_fini,
	.mem_init = rb_mem_init,
	.mem_restore = rb_mem_restore,
	.unprefixed_zen = rb_stmt_zenkaku_unprefixed,
	.unprefixed_han = rb_stmt_hankaku_unprefixed,
	.vm = VM_AI5,
	.expr_op = {
		DEFAULT_EXPR_OP,
	},
	.stmt_op = {
		DEFAULT_STMT_OP,
		[0x01] = rb_stmt_zenkaku,
		[0x02] = rb_stmt_hankaku,
		[0x11] = rb_stmt_line,
		[0xcd] = rb_stmt_backlog_cd,
		[0xce] = rb_stmt_backlog_ce,
		[0xcf] = rb_stmt_backlog_cf,
		[0xdd] = rb_stmt_backlog_dd,
		[0xdf] = rb_stmt_backlog_df,
		[0xee] = rb_stmt_backlog_ee,
		[0xef] = rb_stmt_backlog_ef,
	},
	.sys = {
		[0]  = sys_set_font_size,
		[1]  = rb_sys_display_number,
		[2]  = rb_sys_cursor,
		[3]  = rb_sys_anim,
		[4]  = rb_sys_savedata,
		[5]  = rb_sys_audio,
		[6]  = rb_sys_voice,
		[7]  = rb_sys_file,
		[8]  = sys_load_image,
		[9]  = rb_sys_display,
		[10] = rb_sys_graphics,
		[11] = rb_sys_wait,
		[12] = sys_set_text_colors_direct,
		[13] = rb_sys_farcall,
		[14] = sys_get_cursor_segment,
		[15] = sys_menu_get_no,
		[16] = rb_sys_get_time,
		[17] = util_noop,
		[18] = sys_check_input,
		[19] = rb_sys_backlog,
		[20] = util_noop,
		[21] = rb_sys_ruby,
	},
	.util = {
		[0]   = rb_util_0,
		[1]   = rb_util_1,
		[2]   = rb_util_2,
		[3]   = rb_util_3,
		[5]   = rb_util_5,
		[6]   = rb_util_6,
		[7]   = util_noop,
		[8]   = rb_util_8,
		[9]   = rb_util_9,
		[10]  = rb_util_10,
		[11]  = rb_util_11,
		[12]  = rb_util_12,
		[13]  = rb_util_13,
		[14]  = rb_util_14,
		[16]  = rb_util_16,
		[17]  = rb_util_17,
		[21]  = rb_util_21,
		[23]  = rb_util_23,
		[24]  = rb_util_24,
		[25]  = rb_util_25,
		[26]  = rb_util_26,
		[27]  = rb_util_27,
		[28]  = rb_util_28,
		[29]  = rb_util_29,
		[42]  = rb_util_42,
		[51]  = rb_util_51,
		[52]  = rb_util_52,
		[53]  = util_noop,
		[100] = rb_util_100,
		[300] = rb_util_300,
		[301] = rb_util_301,
	},
	.flags = {
		[FLAG_ANIM_ENABLE]  = 0x0004,
		[FLAG_MENU_RETURN]  = 0x0008,
		[FLAG_RETURN]       = 0x0010,
		[FLAG_LOG_ENABLE]   = 0x0020,
		[FLAG_LOG_TEXT]     = 0x0040,
		[FLAG_LOG]          = 0x0080,
		[FLAG_VOICE_ENABLE] = 0x0100,
		// no FLAG_STRLEN: scripts set 0x0400 after every message and never clear it
		[FLAG_WAIT_KEYUP]   = 0x0800,
		[FLAG_LOG_SYS]      = 0x1000,
	},
};
