/* Copyright (C) 2026 ElfHub Contributors
 *
 * Modern 16-bit & 24-bit AIWIN (VM_AIW) engine support for:
 *   - kisaku       (16bpp RGB555 .GPR, pixel coords, optional 0x55 XOR)
 *   - hagesaku     (16bpp RGB555 .GPR, pixel coords)
 *   - kawarazakike (24bpp RGB888 .GCC, pixel coords, 4-byte addr_table)
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <SDL.h>

#include "nulib.h"
#include "nulib/little_endian.h"
#include "nulib/utfsjis.h"
#include "ai5/anim.h"
#include "ai5/arc.h"
#include "ai5/cg.h"
#include "ai5/mes.h"

#include "ai5.h"
#include "ai5_ai_translate.h"
#include "ai5_encoding.h"
#include "anim.h"
#include "asset.h"
#include "audio.h"
#include "cursor.h"
#include "game.h"
#include "gfx.h"
#include "gfx_private.h"
#include "input.h"
#include "memory.h"
#include "savedata.h"
#include "sys.h"
#include "texthook.h"
#include "vm.h"
#include "vm_private.h"

/*
 * Memory layout inside memory_raw (all within 0x4000 bytes):
 *   0x0000..0x001F : mes_name[32]
 *   0x0020..0x0087 : var32[26]   (104 B)
 *   0x0088..0x0887 : var16[1024] (2048 B — scripts access up to var16[557+])
 *   0x0888..0x124B : var4[2500]  (5000 4-bit packed flags)
 *   0x124C..0x13FF : sysvar16[218] (436 B)
 *   0x1400..0x3FFF : HEAP (11 KB — indexed by 0x08/0x09/0xa0..0xdf via var32[v])
 */
#define AIWM_MES_NAME_SIZE  32
#define AIWM_VAR32_OFF      AIWM_MES_NAME_SIZE
#define AIWM_VAR16_COUNT    1024
#define AIWM_VAR16_OFF      (AIWM_VAR32_OFF + 26 * 4)
#define AIWM_VAR4_SIZE      2500
#define AIWM_VAR4_OFF       (AIWM_VAR16_OFF + AIWM_VAR16_COUNT * 2)
#define AIWM_SYSVAR16_OFF   (AIWM_VAR4_OFF + AIWM_VAR4_SIZE)
#define AIWM_HEAP_OFF       0x1400
#define AIWM_MEM16_SIZE     0x4000

/* Save slots of kisaku and hagesaku are FLAG0000..FLAG0023. A slot counts as
 * used when var16[0x222] is set (kisakudvd.exe 0x457142, HAGESAKU.EXE
 * 0x4545c6). Save 0 stamps the local time into var16[547..551]. */
#define AIWM_NR_SAVE_SLOTS  24
#define AIWM_SLOT_USED_VAR  0x222
#define AIWM_SLOT_TIME_VAR  547

#define AIWM_ANIM_OFFSET    0xa0000
#define AIWM_ANIM_SIZE      0x20000

static char aiwm_bgm_file[64] = {0};
static char aiwm_se_file[64] = {0};
static uint32_t aiwm_text_fg = 0x7fff;
static uint32_t aiwm_text_bg = 0x0000;
static bool aiwm_capture_text = false;
static char aiwm_captured_text[256];
static size_t aiwm_captured_len = 0;
static bool aiwm_message_visible;

static void aiwm_clear_message_overlay(void)
{
	if (!aiwm_message_visible)
		return;
	SDL_Surface *overlay = gfx_get_overlay(0);
	SDL_FillRect(overlay, NULL, 0);
	gfx_overlay_disable(0);
	aiwm_message_visible = false;
}

static uint32_t aiwm_mask_color(void)
{
	return (game && game->bpp == 24) ? 0x0000ff00u : 0x03e0u;
}

/*
 * HAGESAKU.EXE gives each surface a mask buffer of its own size, zeroed
 * (opaque) when the surface is created. Loading a masked (R15m) GPR writes all
 * of its pixels into the surface, writes its mask into the same rectangle of
 * the buffer and marks the surface as masked. The masked copy blends through
 * the buffer while that mark is set and otherwise skips the 0x03e0 key colour.
 * Copies, fills and blends into a surface clear its mark but leave the buffer.
 * Here the buffer holds alpha (255 = opaque) and is kept until the game ends.
 */
static uint8_t *aiwm_mask_plane[GFX_NR_SURFACES];
static bool aiwm_mask_active[GFX_NR_SURFACES];

// gfx draws into surface 0 when given an index it has no surface for.
static unsigned aiwm_surface(unsigned i)
{
	if (i >= GFX_NR_SURFACES || !game->surface_sizes[i].w || !game->surface_sizes[i].h)
		return 0;
	return i;
}

static void aiwm_drop_mask(unsigned i)
{
	aiwm_mask_active[aiwm_surface(i)] = false;
}

static const uint8_t *aiwm_active_mask(unsigned i)
{
	i = aiwm_surface(i);
	return aiwm_mask_active[i] ? aiwm_mask_plane[i] : NULL;
}

static void aiwm_free_masks(void)
{
	for (unsigned i = 0; i < GFX_NR_SURFACES; i++) {
		free(aiwm_mask_plane[i]);
		aiwm_mask_plane[i] = NULL;
		aiwm_mask_active[i] = false;
	}
}

static bool aiwm_keeps_mask(struct cg *cg)
{
	return game && game->bpp == 16 && cg->metrics.has_alpha && !cg->palette;
}

static void aiwm_draw_masked_cg(unsigned i, struct cg *cg, int dx, int dy)
{
	if (!cg->metrics.w || !cg->metrics.h)
		return;
	int sw = (int)game->surface_sizes[i].w;
	int sh = (int)game->surface_sizes[i].h;
	uint8_t *mask = aiwm_mask_plane[i];
	if (!mask) {
		mask = aiwm_mask_plane[i] = xmalloc((size_t)sw * sh);
		memset(mask, 0xff, (size_t)sw * sh);
	}
	aiwm_mask_active[i] = true;

	// The decoded CG is shared through the CG cache, so draw an opaque copy.
	struct cg opaque = *cg;
	size_t n = (size_t)cg->metrics.w * cg->metrics.h;
	opaque.pixels = xmalloc(n * 4);
	opaque.metrics.has_alpha = false;
	for (int y = 0; y < (int)cg->metrics.h; y++) {
		for (int x = 0; x < (int)cg->metrics.w; x++) {
			size_t k = ((size_t)y * cg->metrics.w + x) * 4;
			memcpy(opaque.pixels + k, cg->pixels + k, 3);
			opaque.pixels[k + 3] = 0xff;
			int sx = dx + x, sy = dy + y;
			if (sx >= 0 && sy >= 0 && sx < sw && sy < sh)
				mask[(size_t)sy * sw + sx] = cg->pixels[k + 3];
		}
	}
	gfx_draw_cg_at(i, &opaque, dx, dy);
	free(opaque.pixels);
}

/* ======================== Memory & Lifecycle ======================== */

static void aiwm_mem_restore(void)
{
	/* Nothing extra required beyond standard memory_ptr setup */
}

static void aiwm_mem_init(void)
{
	memory_ptr.mes_name = memory_raw;
	memory_ptr.var32 = memory_raw + AIWM_VAR32_OFF;
	memory_ptr.var16 = memory_raw + AIWM_VAR16_OFF;
	memory_ptr.var4 = memory_raw + AIWM_VAR4_OFF;
	memory_ptr.system_var16 = memory_raw + AIWM_SYSVAR16_OFF;
	memory_ptr.system_var16_ptr = memory_raw;
	memory_ptr.system_var32 = memory_raw;

	mem_set_sysvar16(mes_sysvar16_text_start_x, 0);
	mem_set_sysvar16(mes_sysvar16_text_start_y, 0);
	mem_set_sysvar16(mes_sysvar16_text_end_x, 639);
	mem_set_sysvar16(mes_sysvar16_text_end_y, 479);
	mem_set_sysvar16(mes_sysvar16_text_cursor_x, 0);
	mem_set_sysvar16(mes_sysvar16_text_cursor_y, 0);
	mem_set_sysvar16(mes_sysvar16_line_space, 20);
	mem_set_sysvar16(mes_sysvar16_dst_surface, 0);
	mem_set_sysvar16(13, 16);
}

static void aiwm_init(void)
{
	aiwm_bgm_file[0] = '\0';
	aiwm_se_file[0] = '\0';
	aiwm_capture_text = false;
	aiwm_captured_len = 0;
	asset_effect_is_bgm = false;

	if (game && game->bpp == 24) {
		aiwm_text_fg = 0x00ffffff;
		aiwm_text_bg = 0x00000000;
	} else {
		aiwm_text_fg = 0x7fff;
		aiwm_text_bg = 0x0000;
	}
	gfx_text_set_colors(aiwm_text_bg, aiwm_text_fg);
	gfx_text_set_size(16, 1);
	text_shadow = TEXT_SHADOW_B;
	text_antialias = true;
	anim_frame_t = 20;
	anim_load_palette = NULL;
}

static void aiwm_fini(void)
{
	aiwm_clear_message_overlay();
	memset(aiw_menu_nr_entries, 0, sizeof(aiw_menu_nr_entries));
	aiwm_bgm_file[0] = '\0';
	aiwm_se_file[0] = '\0';
	aiwm_capture_text = false;
	aiwm_captured_len = 0;
	aiwm_free_masks();
}

/* ======================== Expression Evaluator ======================== */

/*
 * Verified against kisakudvd.exe (0x43a0ae) and kawarazakike AI.exe (0x40e310/0x40e3c0):
 *   0x00..0x7f : immediate u8
 *   0x80..0x9f : var32[op - 0x80]
 *   0xa0..0xbf : u16 at HEAP + var32[op - 0xa0] + idx * 2
 *   0xc0..0xdf : u8  at HEAP + var32[op - 0xc0] + idx
 *   0xe0..0xfe : game->expr_op[op]
 *   0xff       : end of expression
 */
static uint32_t aiwm_eval(void)
{
	while (true) {
		uint8_t op = vm_read_byte();
		if (op == 0xff) {
			if (unlikely(vm.stack_ptr == 0))
				return 0;
			uint32_t r = vm.stack[--vm.stack_ptr];
			if (vm.stack_ptr > 0) {
				WARNING("AIWM expression stack non-zero (%u) at 0x%x",
						vm.stack_ptr, vm.ip.ptr);
				vm.stack_ptr = 0;
			}
			return r;
		}
		if (op < 0x80) {
			if (vm.stack_ptr < VM_STACK_SIZE)
				vm.stack[vm.stack_ptr++] = op;
		} else if (op < 0xa0) {
			uint8_t v = op - 0x80;
			uint32_t val = (v < 26) ? mem_get_var32(v) : 0;
			if (vm.stack_ptr < VM_STACK_SIZE)
				vm.stack[vm.stack_ptr++] = val;
		} else if (op < 0xc0) {
			uint8_t v = op - 0xa0;
			int32_t idx = vm.stack_ptr ? (int32_t)vm.stack[--vm.stack_ptr] : 0;
			int64_t off = (int64_t)AIWM_HEAP_OFF
					+ ((v < 26) ? (int64_t)mem_get_var32(v) : 0)
					+ (int64_t)idx * 2;
			uint32_t val = 0;
			if (off >= 0 && (uint64_t)off <= sizeof(struct memory) - 2)
				val = le_get16(memory_raw, (size_t)off);
			if (vm.stack_ptr < VM_STACK_SIZE)
				vm.stack[vm.stack_ptr++] = val;
		} else if (op < 0xe0) {
			uint8_t v = op - 0xc0;
			int32_t idx = vm.stack_ptr ? (int32_t)vm.stack[--vm.stack_ptr] : 0;
			int64_t off = (int64_t)AIWM_HEAP_OFF
					+ ((v < 26) ? (int64_t)mem_get_var32(v) : 0)
					+ (int64_t)idx;
			uint32_t val = 0;
			if (off >= 0 && (uint64_t)off <= sizeof(struct memory) - 1)
				val = memory_raw[(size_t)off];
			if (vm.stack_ptr < VM_STACK_SIZE)
				vm.stack[vm.stack_ptr++] = val;
		} else if (game->expr_op[op]) {
			game->expr_op[op]();
		} else {
			WARNING("AIWM invalid expr opcode 0x%02x at 0x%x", op, vm.ip.ptr - 1);
		}
	}
}

/* ======================== Text Drawing ======================== */

static void aiwm_draw_text(const char *_text)
{
	if (!_text || !_text[0])
		return;

	if (aiwm_capture_text) {
		size_t slen = strlen(_text);
		size_t avail = sizeof(aiwm_captured_text) - 1 - aiwm_captured_len;
		if (slen > avail)
			slen = avail;
		memcpy(aiwm_captured_text + aiwm_captured_len, _text, slen);
		aiwm_captured_len += slen;
		aiwm_captured_text[aiwm_captured_len] = '\0';
		return;
	}

	texthook_push(_text);

	char ai_buf[VM_TXT_BUF_SIZE];
	bool ai_pushed = false;
	int ai_prev_enc = -1;
	if (ai5_ai_inject_is_enabled() &&
			ai5_ai_translate_for_inject(_text, AI5_ENC_AUTO, ai_buf, sizeof(ai_buf))) {
		_text = ai_buf;
		ai_prev_enc = ai5_encoding_push_override(AI5_ENC_UTF8);
		ai_pushed = true;
	}

	const uint8_t *text = (const uint8_t *)_text;
	const uint16_t surface = mem_get_sysvar16(mes_sysvar16_dst_surface);
	SDL_Surface *overlay = game->id == GAME_KAWARAZAKIKE && surface == 0
		? gfx_get_overlay(0) : NULL;
	const uint16_t start_x = mem_get_sysvar16(mes_sysvar16_text_start_x);
	const uint16_t end_x = mem_get_sysvar16(mes_sysvar16_text_end_x);
	uint16_t line_space = mem_get_sysvar16(mes_sysvar16_line_space);
	if (line_space < 8)
		line_space = 20;
	uint16_t x = mem_get_sysvar16(mes_sysvar16_text_cursor_x);
	uint16_t y = mem_get_sysvar16(mes_sysvar16_text_cursor_y);

	while (*text) {
		int ch = 0;
		bool zenkaku = SJIS_2BYTE(*text);
		const uint8_t *next = (const uint8_t *)sjis_char2unicode((const char *)text, &ch);
		/* '％' (U+FF05) = newline */
		if (ch == '\r') {
			text = next;
			continue;
		}
		if (ch == 0xFF05 || ch == '\n') {
			text = next;
			x = start_x;
			y += line_space;
			continue;
		}
		uint16_t step = zenkaku ? 16 : 8;
		if (end_x > start_x && x + step > end_x + 1) {
			x = start_x;
			y += line_space;
		}
		text = next;
		if (ch > 0 && ch != ' ' && ch != 0x3000) {
			if (overlay)
				_gfx_text_draw_glyph(overlay, x, y, (uint32_t)ch);
			else
				gfx_text_draw_glyph(x, y, surface, (uint32_t)ch);
		}
		x += step;
	}
	if (overlay) {
		gfx_overlay_enable(0);
		aiwm_message_visible = true;
	}

	mem_set_sysvar16(mes_sysvar16_text_cursor_x, x);
	mem_set_sysvar16(mes_sysvar16_text_cursor_y, y);
	if (ai_pushed)
		ai5_encoding_pop_override(ai_prev_enc);
}

static void aiwm_unprefixed_error(void)
{
	uint8_t b = vm_read_byte();
	WARNING("AIWM unprefixed/unknown byte 0x%02x at 0x%x", b, vm.ip.ptr - 1);
}

/* ======================== Statement Handlers ======================== */

#define PARAMS(name) \
	struct param_list name = {0}; \
	game->vm.read_params(&name);

static void aiwm_stmt_txt(void)
{
	char str[VM_TXT_BUF_SIZE];
	vm_read_text_aiw(str, 0x00);
	aiwm_draw_text(str);
}

static void aiwm_stmt_ptr_set8(void)
{
	uint8_t var_no = vm_read_byte();
	uint32_t off = game->vm.eval();
	uint8_t mask = (game && game->id == GAME_KAWARAZAKIKE) ? 0xfe : 0xff;
	uint64_t base = (uint64_t)AIWM_HEAP_OFF
			+ ((var_no < 26) ? (uint64_t)mem_get_var32(var_no) : 0);
	do {
		uint32_t val = game->vm.eval();
		if (val > 0xff)
			val = 0xff;
		if (base + off < sizeof(struct memory))
			memory_raw[(size_t)(base + off)] = (uint8_t)val;
		off++;
	} while ((vm_peek_byte() & mask) != mask);
	vm_read_byte();
}

static void aiwm_stmt_ptr_set16(void)
{
	uint8_t var_no = vm_read_byte();
	uint32_t off = game->vm.eval();
	uint8_t mask = (game && game->id == GAME_KAWARAZAKIKE) ? 0xfe : 0xff;
	uint64_t base = (uint64_t)AIWM_HEAP_OFF
			+ ((var_no < 26) ? (uint64_t)mem_get_var32(var_no) : 0);
	do {
		uint32_t val = game->vm.eval();
		if (val > 0xffff)
			val = 0xffff;
		uint64_t dst = base + (uint64_t)off * 2;
		if (dst + 2 <= sizeof(struct memory))
			le_put16(memory_raw, (size_t)dst, (uint16_t)val);
		off++;
	} while ((vm_peek_byte() & mask) != mask);
	vm_read_byte();
}

/* Save time for the slot picker, stamped by save 0 (kisakudvd.exe 0x4415c7,
 * HAGESAKU.EXE 0x440943) */
static void aiwm_stamp_save_time(void)
{
	if (game->bpp != 16)
		return;
	time_t now = time(NULL);
	struct tm *t = localtime(&now);
	if (!t)
		return;
	mem_set_var16(AIWM_SLOT_TIME_VAR + 0, t->tm_mon + 1);
	mem_set_var16(AIWM_SLOT_TIME_VAR + 1, t->tm_mday);
	mem_set_var16(AIWM_SLOT_TIME_VAR + 2, t->tm_hour);
	mem_set_var16(AIWM_SLOT_TIME_VAR + 3, t->tm_min);
	mem_set_var16(AIWM_SLOT_TIME_VAR + 4, t->tm_sec);
}

static const char *aiwm_save_name(struct param_list *params)
{
	static char buf[32];
	unsigned no = vm_expr_param(params, 1);
	snprintf(buf, sizeof(buf), "FLAG%04u", no);
	return buf;
}

/*
 * Save files (FLAG0000 etc.) use the executables' layout: kisakudvd.exe,
 * HAGESAKU.EXE and kawarazakike's AI.exe all read and write 0x10f0 bytes.
 *   0x000..0x537 : mes_name, var32[26], var16[600] (same offsets as memory)
 *   0x538..0xefb : var4[2500]
 *   0xefc..0x10ef: first 500 bytes of the heap
 * The games ship blank saves in this layout. Older ElfHub builds wrote the
 * memory image instead, so a longer file is read with the memory offsets.
 */
#define AIWM_SAVE_SIZE        0x10f0
#define AIWM_SAVE_VAR16_COUNT 600
#define AIWM_SAVE_VAR4_OFF    (AIWM_VAR16_OFF + AIWM_SAVE_VAR16_COUNT * 2)
#define AIWM_SAVE_HEAP_OFF    (AIWM_SAVE_VAR4_OFF + AIWM_VAR4_SIZE)
#define AIWM_SAVE_HEAP_SIZE   (AIWM_SAVE_SIZE - AIWM_SAVE_HEAP_OFF)

/* Where each part of a save file lives in memory */
static const struct {
	uint32_t save_off;
	uint32_t mem_off;
	uint32_t size;
} aiwm_save_regions[] = {
	{ 0, 0, AIWM_SAVE_VAR4_OFF },
	{ AIWM_SAVE_VAR4_OFF, AIWM_VAR4_OFF, AIWM_VAR4_SIZE },
	{ AIWM_SAVE_HEAP_OFF, AIWM_HEAP_OFF, AIWM_SAVE_HEAP_SIZE },
};

static void aiwm_save_from_mem(uint8_t *save, const uint8_t *mem)
{
	for (unsigned i = 0; i < ARRAY_SIZE(aiwm_save_regions); i++)
		memcpy(save + aiwm_save_regions[i].save_off,
				mem + aiwm_save_regions[i].mem_off,
				aiwm_save_regions[i].size);
}

static void aiwm_save_to_mem(uint8_t *mem, const uint8_t *save)
{
	for (unsigned i = 0; i < ARRAY_SIZE(aiwm_save_regions); i++)
		memcpy(mem + aiwm_save_regions[i].mem_off,
				save + aiwm_save_regions[i].save_off,
				aiwm_save_regions[i].size);
}

enum aiwm_save_read {
	AIWM_SAVE_READ_OK,
	/* Missing or short file: zeros where it has no data */
	AIWM_SAVE_READ_PARTIAL,
	/* The file is there but could not be read; don't write over it */
	AIWM_SAVE_READ_FAILED,
};

/* Reads a save into the executables' layout. */
static enum aiwm_save_read aiwm_read_save(const char *save_name, uint8_t save[AIWM_SAVE_SIZE])
{
	memset(save, 0, AIWM_SAVE_SIZE);
	long size = savedata_size(save_name);
	if (size < 0)
		return AIWM_SAVE_READ_PARTIAL;
	if (size >= AIWM_MEM16_SIZE) {
		/* Memory image written by an older ElfHub */
		uint8_t *mem = xcalloc(1, AIWM_MEM16_SIZE);
		bool ok = savedata_read(save_name, mem, 0, AIWM_MEM16_SIZE);
		if (ok)
			aiwm_save_from_mem(save, mem);
		free(mem);
		return ok ? AIWM_SAVE_READ_OK : AIWM_SAVE_READ_FAILED;
	}
	if (!savedata_read(save_name, save, 0, AIWM_SAVE_SIZE))
		return size < AIWM_SAVE_SIZE ? AIWM_SAVE_READ_PARTIAL : AIWM_SAVE_READ_FAILED;
	if (size > AIWM_SAVE_SIZE) {
		/* A shipped save that an older ElfHub wrote var4 into at the
		 * memory offset. That copy is the one it played with. */
		uint8_t *mem = xcalloc(1, AIWM_MEM16_SIZE);
		size_t n = (size_t)size - AIWM_VAR4_OFF;
		if (n > AIWM_VAR4_SIZE)
			n = AIWM_VAR4_SIZE;
		bool ok = savedata_read(save_name, mem, AIWM_VAR4_OFF, n);
		if (ok)
			memcpy(save + AIWM_SAVE_VAR4_OFF, mem + AIWM_VAR4_OFF, n);
		free(mem);
		if (!ok)
			return AIWM_SAVE_READ_FAILED;
	}
	return AIWM_SAVE_READ_OK;
}

/* For a partial save: read, patch, write back (as the executables do). */
static bool aiwm_read_save_for_update(const char *save_name, uint8_t save[AIWM_SAVE_SIZE])
{
	if (aiwm_read_save(save_name, save) != AIWM_SAVE_READ_FAILED)
		return true;
	WARNING("AIWM Save: could not read \"%s\", leaving it as it is", save_name);
	return false;
}

static void aiwm_write_save(const char *save_name, const uint8_t save[AIWM_SAVE_SIZE])
{
	savedata_replace(save_name, save, AIWM_SAVE_SIZE);
}

static void aiwm_stmt_load(void)
{
	PARAMS(params);
	if (params.nr_params < 2)
		return;
	uint32_t sub = vm_expr_param(&params, 0);
	const char *save_name = aiwm_save_name(&params);
	uint8_t save[AIWM_SAVE_SIZE];
	switch (sub) {
	case 0:
		if (aiwm_read_save(save_name, save) != AIWM_SAVE_READ_OK)
			return;
		save[AIWM_MES_NAME_SIZE - 1] = '\0';
		if (save[0] && asset_mes_exists((const char *)save)) {
			aiwm_save_to_mem(memory_raw, save);
			vm_reset_transient_state_for_load();
			vm_mesjmp_aiw(mem_mes_name());
		}
		break;
	case 2:
		aiwm_read_save(save_name, save);
		memcpy(memory_raw + AIWM_VAR4_OFF, save + AIWM_SAVE_VAR4_OFF, AIWM_VAR4_SIZE);
		break;
	case 3:
		aiwm_read_save(save_name, save);
		memcpy(memory_raw + AIWM_VAR32_OFF, save + AIWM_VAR32_OFF, 26 * 4);
		break;
	case 4: {
		unsigned idx = vm_expr_param(&params, 2);
		if (idx >= AIWM_SAVE_VAR16_COUNT) {
			WARNING("AIWM Load: var16[%u] is not in save files", idx);
			break;
		}
		aiwm_read_save(save_name, save);
		memcpy(memory_raw + AIWM_VAR16_OFF + idx * 2, save + AIWM_VAR16_OFF + idx * 2, 2);
		break;
	}
	default:
		WARNING("AIWM Load.function[%u] not implemented", sub);
		break;
	}
}

static void aiwm_stmt_save(void)
{
	PARAMS(params);
	if (params.nr_params < 2)
		return;
	uint8_t save[AIWM_SAVE_SIZE];
	uint32_t sub = vm_expr_param(&params, 0);
	const char *save_name = aiwm_save_name(&params);
	if (sub == 0)
		aiwm_stamp_save_time();
	switch (sub) {
	case 0:
		memset(save, 0, sizeof(save));
		aiwm_save_from_mem(save, memory_raw);
		aiwm_write_save(save_name, save);
		break;
	case 3: {
		if (!aiwm_read_save_for_update(save_name, save))
			break;
		uint8_t *v4 = save + AIWM_SAVE_VAR4_OFF;
		for (unsigned i = 0; i < AIWM_VAR4_SIZE; i++) {
			uint8_t cur = mem_get_var4(i);
			if ((v4[i] & 0xf0) < (cur & 0xf0))
				v4[i] = (v4[i] & 0x0f) | (cur & 0xf0);
			if ((v4[i] & 0x0f) < (cur & 0x0f))
				v4[i] = (v4[i] & 0xf0) | (cur & 0x0f);
		}
		aiwm_write_save(save_name, save);
		break;
	}
	case 4: {
		unsigned idx = vm_expr_param(&params, 2);
		if (idx >= AIWM_SAVE_VAR16_COUNT) {
			WARNING("AIWM Save: var16[%u] is not in save files", idx);
			break;
		}
		if (!aiwm_read_save_for_update(save_name, save))
			break;
		memcpy(save + AIWM_VAR16_OFF + idx * 2, memory_raw + AIWM_VAR16_OFF + idx * 2, 2);
		aiwm_write_save(save_name, save);
		break;
	}
	default:
		WARNING("AIWM Save.function[%u] not implemented", sub);
		break;
	}
}

/* Overlay helpers for clean modal choice menus */
static void aiwm_fill_rgba(SDL_Surface *ov, int x, int y, int w, int h,
		uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
	SDL_Rect rc = { x, y, w, h };
	SDL_FillRect(ov, &rc, SDL_MapRGBA(ov->format, r, g, b, a));
}

static void aiwm_stroke_rgba(SDL_Surface *ov, int x, int y, int w, int h,
		uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
	aiwm_fill_rgba(ov, x, y, w, 2, r, g, b, a);
	aiwm_fill_rgba(ov, x, y + h - 2, w, 2, r, g, b, a);
	aiwm_fill_rgba(ov, x, y, 2, h, r, g, b, a);
	aiwm_fill_rgba(ov, x + w - 2, y, 2, h, r, g, b, a);
}

static void aiwm_draw_encoded_rgba(SDL_Surface *ov, int x, int y, const char *raw,
		uint32_t fg_color, uint32_t bg_color)
{
	if (!ov || !raw || !raw[0])
		return;
	uint32_t old_bg, old_fg;
	gfx_text_get_colors(&old_bg, &old_fg);
	gfx_text_set_colors(bg_color, fg_color);
	int cx = x;
	const char *p = raw;
	while (*p) {
		int ch = 0;
		bool zenkaku = SJIS_2BYTE(*p);
		p = sjis_char2unicode(p, &ch);
		if (ch > 0 && ch != ' ' && ch != 0x3000)
			_gfx_text_draw_glyph(ov, cx, y, (uint32_t)ch);
		cx += zenkaku ? 16 : 8;
	}
	gfx_text_set_colors(old_bg, old_fg);
}

/* Items fill the columns top to bottom, so with 2 columns of 12 the left one
 * holds items 1-12. Left/Right jump between columns. */
static unsigned aiwm_run_choice_overlay(const char *const *labels, unsigned count,
		unsigned cols, bool allow_cancel)
{
	if (count == 0)
		return 0;
	if (cols == 0)
		cols = 1;

	SDL_Surface *ov = gfx_get_overlay(1);
	if (!ov)
		return 0;
	int rows = (int)((count + cols - 1) / cols);
	int col_w = cols == 1 ? 480 : 300;
	int box_w = col_w * (int)cols;
	int item_h = 38;
	if (rows * item_h + 48 > (int)gfx_view.h)
		item_h = ((int)gfx_view.h - 48) / rows;
	if (item_h < 20)
		item_h = 20;
	int total_h = rows * item_h + 16;
	int box_x = ((int)gfx_view.w - box_w) / 2;
	int box_y = ((int)gfx_view.h - total_h) / 2;
	if (box_y < 16)
		box_y = 16;
	if (box_x < 0)
		box_x = 0;

	uint32_t fg_norm = (game && game->bpp == 24) ? 0x00ffffffu : 0x7fffu;
	uint32_t fg_hi   = (game && game->bpp == 24) ? 0x00ffe060u : 0x7fe0u;
	uint32_t bg_col  = 0;

	int sel = 0;
	int prev_sel = -1;
	bool needs_redraw = true;
	bool prev_up = input_down(INPUT_UP);
	bool prev_down = input_down(INPUT_DOWN);
	bool prev_left = input_down(INPUT_LEFT);
	bool prev_right = input_down(INPUT_RIGHT);
	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);

	/* Once the keys move the selection, a pointer resting on an item must
	 * not pull it back; hovering counts again after the pointer moves. */
	unsigned last_mx = 0, last_my = 0;
	cursor_get_pos(&last_mx, &last_my);
	bool keys_moved = false;

	unsigned result = 0;
	while (!vm_restart_requested()) {
		vm_peek();
		unsigned mx = 0, my = 0;
		cursor_get_pos(&mx, &my);
		if (mx != last_mx || my != last_my) {
			last_mx = mx;
			last_my = my;
			keys_moved = false;
		}
		for (unsigned i = 0; i < count && !keys_moved; i++) {
			int ix = box_x + (int)(i / rows) * col_w;
			int iy = box_y + 8 + (int)(i % rows) * item_h;
			if ((int)mx >= ix + 8 && (int)mx < ix + col_w - 8
					&& (int)my >= iy && (int)my < iy + item_h - 4) {
				sel = (int)i;
				break;
			}
		}

		if (needs_redraw || sel != prev_sel) {
			SDL_FillRect(ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
			aiwm_fill_rgba(ov, box_x, box_y, box_w, total_h, 16, 22, 38, 224);
			aiwm_stroke_rgba(ov, box_x, box_y, box_w, total_h, 110, 185, 240, 255);
			for (unsigned i = 0; i < count; i++) {
				int ix = box_x + (int)(i / rows) * col_w;
				int iy = box_y + 8 + (int)(i % rows) * item_h;
				bool hi = (sel == (int)i);
				aiwm_fill_rgba(ov, ix + 10, iy, col_w - 20, item_h - 4,
						hi ? 75 : 32, hi ? 115 : 42, hi ? 175 : 64, 225);
				aiwm_stroke_rgba(ov, ix + 10, iy, col_w - 20, item_h - 4,
						hi ? 255 : 80, hi ? 225 : 130, hi ? 120 : 185, 255);
				aiwm_draw_encoded_rgba(ov, ix + 24, iy + (item_h - 4 - 16) / 2,
						labels[i] && labels[i][0] ? labels[i] : "---",
						hi ? fg_hi : fg_norm, bg_col);
			}
			gfx_overlay_enable(1);
			gfx_screen_dirty();
			vm_peek();
			prev_sel = sel;
			needs_redraw = false;
		}

		bool up = input_down(INPUT_UP);
		bool down = input_down(INPUT_DOWN);
		bool left = input_down(INPUT_LEFT);
		bool right = input_down(INPUT_RIGHT);
		int old_sel = sel;
		if (up && !prev_up)
			sel = (sel + (int)count - 1) % (int)count;
		else if (down && !prev_down)
			sel = (sel + 1) % (int)count;
		else if (cols > 1 && left && !prev_left)
			sel = (sel - rows + (int)count) % (int)count;
		else if (cols > 1 && right && !prev_right)
			sel = (sel + rows) % (int)count;
		if (sel != old_sel)
			keys_moved = true;
		prev_up = up;
		prev_down = down;
		prev_left = left;
		prev_right = right;

		if (input_down(INPUT_ACTIVATE)) {
			_input_wait_until_up(INPUT_ACTIVATE);
			result = (unsigned)sel + 1;
			break;
		}
		if (allow_cancel && input_down(INPUT_CANCEL)) {
			_input_wait_until_up(INPUT_CANCEL);
			result = 0;
			break;
		}
		vm_delay(16);
	}

	gfx_overlay_disable(1);
	gfx_screen_dirty();
	return result;
}

static void aiwm_stmt_menuexec(void)
{
	PARAMS(params);
	unsigned no = vm_expr_param(&params, 0);
	if (no >= AIW_MAX_MENUS) {
		WARNING("AIWM invalid menu index: %u", no);
		mem_set_var32(18, 0);
		return;
	}
	uint32_t saved_ip = vm.ip.ptr;

	char label_bufs[32][256];
	const char *label_ptrs[32];
	unsigned entry_indices[32];
	unsigned nr_entries = 0;

	for (unsigned i = 0; i < aiw_menu_nr_entries[no] && nr_entries < 32; i++) {
		if (aiw_menu_entries[no][i].cond_addr) {
			vm.ip.ptr = aiw_menu_entries[no][i].cond_addr;
			if (!game->vm.eval())
				continue;
		}
		aiwm_capture_text = true;
		aiwm_captured_len = 0;
		aiwm_captured_text[0] = '\0';
		vm.ip.ptr = aiw_menu_entries[no][i].body_addr;
		/* Execute statements of the menu label body until 0xff. A body
		 * usually starts with 0x00, the text statement that holds the label. */
		while (vm_peek_byte() != game->vm.end_code) {
			if (!vm_exec_statement())
				break;
		}
		aiwm_capture_text = false;

		snprintf(label_bufs[nr_entries], sizeof(label_bufs[nr_entries]), "%s",
				aiwm_captured_text[0] ? aiwm_captured_text : "Choice");
		label_ptrs[nr_entries] = label_bufs[nr_entries];
		entry_indices[nr_entries] = i + 1;
		nr_entries++;
	}

	unsigned pick = aiwm_run_choice_overlay(label_ptrs, nr_entries, 1, true);
	unsigned selected = (pick > 0 && pick <= nr_entries) ? entry_indices[pick - 1] : 0;
	/* kisakudvd.exe 0x408ebc, HAGESAKU.EXE 0x40898f and kawarazakike AI.exe
	 * 0x4115c0 all return the picked entry in var32[18]. */
	mem_set_var32(18, selected);
	vm.ip.ptr = saved_ip;
}

static void aiwm_stmt_display_number(void)
{
	PARAMS(params);
	aiwm_draw_text(_sys_number_to_string(vm_expr_param(&params, 0), 0, false));
}

static void aiwm_stmt_set_text_color(void)
{
	PARAMS(params);
	if (params.nr_params == 0)
		return;
	aiwm_text_fg = vm_expr_param(&params, 0);
	if (params.nr_params >= 2)
		aiwm_text_bg = vm_expr_param(&params, 1);
	else
		aiwm_text_bg = 0;
	mem_set_sysvar16(mes_sysvar16_bg_color, (uint16_t)aiwm_text_bg);
	gfx_text_set_colors(aiwm_text_bg, aiwm_text_fg);
}

static void aiwm_stmt_wait(void)
{
	PARAMS(params);
	texthook_commit();
	if (params.nr_params == 0 || vm_expr_param(&params, 0) == 0) {
		while (!vm_restart_requested()) {
			if (input_down(INPUT_CTRL)) {
				vm_peek();
				vm_delay(config.msg_skip_delay);
				return;
			}
			if (input_down(INPUT_ACTIVATE)) {
				input_wait_until_up(INPUT_ACTIVATE);
				return;
			}
			vm_peek();
			vm_delay(16);
		}
	} else {
		vm_timer_t timer = vm_timer_create();
		vm_timer_t target_t = timer + vm_expr_param(&params, 0) * 10;
		while (timer < target_t && !input_down(INPUT_SHIFT) && !input_down(INPUT_CTRL)
				&& !vm_restart_requested()) {
			vm_peek();
			vm_timer_tick(&timer, min(target_t - timer, 16u));
		}
	}
}

static void aiwm_stmt_text_clear(void)
{
	unsigned x = mem_get_sysvar16(mes_sysvar16_text_start_x);
	unsigned y = mem_get_sysvar16(mes_sysvar16_text_start_y);
	unsigned ex = mem_get_sysvar16(mes_sysvar16_text_end_x);
	unsigned ey = mem_get_sysvar16(mes_sysvar16_text_end_y);
	unsigned w = (ex >= x) ? (ex - x + 1) : 0;
	unsigned h = (ey >= y) ? (ey - y + 1) : 0;
	unsigned dst = mem_get_sysvar16(mes_sysvar16_dst_surface);
	if (game->id == GAME_KAWARAZAKIKE && dst == 0) {
		aiwm_clear_message_overlay();
	} else if (w > 0 && h > 0) {
		gfx_fill((int)x, (int)y, (int)w, (int)h, dst, aiwm_text_bg);
		aiwm_drop_mask(dst);
	}
	mem_set_sysvar16(mes_sysvar16_text_cursor_x, (uint16_t)x);
	mem_set_sysvar16(mes_sysvar16_text_cursor_y, (uint16_t)y);
}

static void aiwm_stmt_commit_message(void)
{
	bool kawarazakike = game && game->id == GAME_KAWARAZAKIKE;
	if (kawarazakike) {
		struct param_list params = {0};
		vm_read_params_aiw(&params);
	}
	texthook_commit();
	while (!vm_restart_requested()) {
		if (input_down(INPUT_ACTIVATE)) {
			input_wait_until_up(INPUT_ACTIVATE);
			break;
		}
		if (input_down(INPUT_CTRL)) {
			vm_delay(config.msg_skip_delay);
			break;
		}
		vm_peek();
		vm_delay(16);
	}
	if (game && game->bpp == 16) {
		/* kisaku / hagesaku clear the message box on commit_message (0x22) */
		aiwm_stmt_text_clear();
	} else {
		if (kawarazakike)
			aiwm_clear_message_overlay();
		mem_set_sysvar16(mes_sysvar16_text_cursor_x,
				mem_get_sysvar16(mes_sysvar16_text_start_x));
		mem_set_sysvar16(mes_sysvar16_text_cursor_y,
				mem_get_sysvar16(mes_sysvar16_text_start_y));
	}
	audio_voice_stop(0);
}

static void aiwm_stmt_load_image(void)
{
	PARAMS(params);
	if (params.nr_params < 1)
		return;
	const char *name = vm_string_param(&params, 0);
	unsigned dst = mem_get_sysvar16(mes_sysvar16_dst_surface);
	struct cg *cg = asset_cg_load(name);
	if (!cg) {
		WARNING("AIWM failed to load CG \"%s\"", name);
		return;
	}
	int dx = (params.nr_params >= 3) ? (int)vm_expr_param(&params, 1) : (int)cg->metrics.x;
	int dy = (params.nr_params >= 3) ? (int)vm_expr_param(&params, 2) : (int)cg->metrics.y;
	if (aiwm_keeps_mask(cg)) {
		aiwm_draw_masked_cg(aiwm_surface(dst), cg, dx, dy);
	} else {
		aiwm_drop_mask(dst);
		gfx_draw_cg_at(dst, cg, dx, dy);
	}
	mem_set_sysvar16(mes_sysvar16_cg_x, (uint16_t)dx);
	mem_set_sysvar16(mes_sysvar16_cg_y, (uint16_t)dy);
	mem_set_sysvar16(mes_sysvar16_cg_w, (uint16_t)cg->metrics.w);
	mem_set_sysvar16(mes_sysvar16_cg_h, (uint16_t)cg->metrics.h);
	cg_free(cg);
}

static void aiwm_stmt_surface_copy(void)
{
	PARAMS(params);
	if (params.nr_params < 8)
		return;
	int x1 = (int)vm_expr_param(&params, 0);
	int y1 = (int)vm_expr_param(&params, 1);
	int x2 = (int)vm_expr_param(&params, 2);
	int y2 = (int)vm_expr_param(&params, 3);
	unsigned src_i = vm_expr_param(&params, 4);
	int dx = (int)vm_expr_param(&params, 5);
	int dy = (int)vm_expr_param(&params, 6);
	unsigned dst_i = vm_expr_param(&params, 7);
	gfx_copy(x1, y1, x2 - x1 + 1, y2 - y1 + 1, src_i, dx, dy, dst_i);
	aiwm_drop_mask(dst_i);
}

static void aiwm_stmt_surface_copy_masked(void)
{
	PARAMS(params);
	if (params.nr_params < 8)
		return;
	int x1 = (int)vm_expr_param(&params, 0);
	int y1 = (int)vm_expr_param(&params, 1);
	int x2 = (int)vm_expr_param(&params, 2);
	int y2 = (int)vm_expr_param(&params, 3);
	unsigned src_i = vm_expr_param(&params, 4);
	int dx = (int)vm_expr_param(&params, 5);
	int dy = (int)vm_expr_param(&params, 6);
	unsigned dst_i = vm_expr_param(&params, 7);
	const uint8_t *mask = aiwm_active_mask(src_i);
	if (mask)
		gfx_copy_alpha_plane(x1, y1, x2 - x1 + 1, y2 - y1 + 1, aiwm_surface(src_i),
				mask, dx, dy, aiwm_surface(dst_i));
	else
		gfx_copy_masked(x1, y1, x2 - x1 + 1, y2 - y1 + 1, src_i, dx, dy, dst_i,
				aiwm_mask_color());
	aiwm_drop_mask(dst_i);
}

static void aiwm_stmt_surface_swap(void)
{
	PARAMS(params);
	if (params.nr_params < 8)
		return;
	int x1 = (int)vm_expr_param(&params, 0);
	int y1 = (int)vm_expr_param(&params, 1);
	int x2 = (int)vm_expr_param(&params, 2);
	int y2 = (int)vm_expr_param(&params, 3);
	unsigned src_i = vm_expr_param(&params, 4);
	int dx = (int)vm_expr_param(&params, 5);
	int dy = (int)vm_expr_param(&params, 6);
	unsigned dst_i = vm_expr_param(&params, 7);
	gfx_copy_swap(x1, y1, x2 - x1 + 1, y2 - y1 + 1, src_i, dx, dy, dst_i);
	aiwm_drop_mask(src_i);
	aiwm_drop_mask(dst_i);
}

static void aiwm_stmt_surface_fill(void)
{
	PARAMS(params);
	if (params.nr_params < 4)
		return;
	int x1 = (int)vm_expr_param(&params, 0);
	int y1 = (int)vm_expr_param(&params, 1);
	int x2 = (int)vm_expr_param(&params, 2);
	int y2 = (int)vm_expr_param(&params, 3);
	unsigned dst = mem_get_sysvar16(mes_sysvar16_dst_surface);
	gfx_fill(x1, y1, x2 - x1 + 1, y2 - y1 + 1, dst, aiwm_text_bg);
	aiwm_drop_mask(dst);
}

static void aiwm_stmt_surface_invert(void)
{
	PARAMS(params);
	if (params.nr_params < 4)
		return;
	int x1 = (int)vm_expr_param(&params, 0);
	int y1 = (int)vm_expr_param(&params, 1);
	int x2 = (int)vm_expr_param(&params, 2);
	int y2 = (int)vm_expr_param(&params, 3);
	gfx_invert_colors(x1, y1, x2 - x1 + 1, y2 - y1 + 1,
			mem_get_sysvar16(mes_sysvar16_dst_surface));
}

static void aiwm_stmt_surface_blend(void)
{
	PARAMS(params);
	/* kisakudvd.exe 0x408572: 12 params (x1,y1,x2,y2, src1, dx,dy,dst, sx2,sy2,src2, alpha) */
	if (params.nr_params < 8)
		return;
	int x1 = (int)vm_expr_param(&params, 0);
	int y1 = (int)vm_expr_param(&params, 1);
	int x2 = (int)vm_expr_param(&params, 2);
	int y2 = (int)vm_expr_param(&params, 3);
	unsigned src1 = vm_expr_param(&params, 4);
	int dx = (int)vm_expr_param(&params, 5);
	int dy = (int)vm_expr_param(&params, 6);
	unsigned dst = vm_expr_param(&params, 7);
	int w = x2 - x1 + 1;
	int h = y2 - y1 + 1;
	if (params.nr_params >= 12) {
		int sx2 = (int)vm_expr_param(&params, 8);
		int sy2 = (int)vm_expr_param(&params, 9);
		unsigned src2 = vm_expr_param(&params, 10);
		unsigned alpha = vm_expr_param(&params, 11);
		uint8_t a8 = (alpha <= 31) ? (uint8_t)(alpha * 8) : (uint8_t)min(alpha, 255u);
		gfx_copy(sx2, sy2, w, h, src2, dx, dy, dst);
		gfx_blend(x1, y1, w, h, src1, dx, dy, dst, a8);
	} else {
		gfx_copy(x1, y1, w, h, src1, dx, dy, dst);
	}
	aiwm_drop_mask(dst);
}

static void aiwm_stmt_fade(void)
{
	PARAMS(params);
	/* kisakudvd.exe 0x408c16: 3 params (r5,g5,b5) -> fade to color, 0 params -> fade in */
	if (params.nr_params >= 3) {
		uint32_t r = vm_expr_param(&params, 0);
		uint32_t g = vm_expr_param(&params, 1);
		uint32_t b = vm_expr_param(&params, 2);
		uint32_t color;
		if (game && game->bpp == 24) {
			if (r <= 31 && g <= 31 && b <= 31) {
				r <<= 3; g <<= 3; b <<= 3;
			}
			color = ((r & 0xff) << 16) | ((g & 0xff) << 8) | (b & 0xff);
		} else {
			color = ((r & 0x1f) << 10) | ((g & 0x1f) << 5) | (b & 0x1f);
		}
		gfx_display_fade_out(color, 250);
	} else {
		gfx_display_fade_in(250);
	}
}

static void aiwm_stmt_noop_params(void)
{
	PARAMS(params);
	(void)params;
}

static void aiwm_stmt_skip4(void)
{
	for (int i = 0; i < 4; i++)
		(void)vm_read_byte();
}

static void aiwm_stmt_fe(void)
{
}

static void aiwm_stmt_cursor(void)
{
	PARAMS(params);
	if (params.nr_params == 0)
		return;
	switch (vm_expr_param(&params, 0)) {
	case 0: cursor_show(); break;
	case 1: cursor_hide(); break;
	case 2: {
		unsigned x = 0, y = 0;
		cursor_get_pos(&x, &y);
		mem_set_var32(23, x);
		mem_set_var32(24, y);
		break;
	}
	case 3:
		if (params.nr_params >= 3)
			cursor_set_pos(vm_expr_param(&params, 1), vm_expr_param(&params, 2));
		break;
	case 4:
		if (params.nr_params >= 2) {
			unsigned no = vm_expr_param(&params, 1);
			if (no == 0)
				cursor_unload();
			else if (no < 256)
				cursor_load(no - 1, 1, NULL);
		}
		break;
	default:
		break;
	}
}

static void aiwm_load_anim(const char *str, int no)
{
	struct archive_data *data = asset_data_load(str);
	if (!data) {
		WARNING("AIWM failed to load anim \"%s\"", str);
		return;
	}
	if (data->size > AIWM_ANIM_SIZE) {
		WARNING("AIWM anim \"%s\" too large (%zu)", str, data->size);
		archive_data_release(data);
		return;
	}
	vm_load_file(data, AIWM_ANIM_OFFSET + (no ? AIWM_ANIM_SIZE : 0));
	archive_data_release(data);
	for (int i = 0; i < 10; i++)
		anim_halt(no ? i + 10 : i);
}

static void aiwm_stmt_anim(void)
{
	PARAMS(params);
	if (params.nr_params == 0)
		return;
	if (params.params[0].type == MES_PARAM_STRING) {
		int no = params.nr_params > 1 ? (int)vm_expr_param(&params, 1) : 0;
		aiwm_load_anim(vm_string_param(&params, 0), no);
		return;
	}
	uint32_t sub = vm_expr_param(&params, 0);
	switch (sub) {
	case 0: {
		unsigned s = vm_expr_param(&params, 1);
		if (s < ANIM_MAX_STREAMS)
			anim_init_stream_from(s, vm_expr_param(&params, 2), AIWM_ANIM_OFFSET);
		break;
	}
	case 1: {
		unsigned s = vm_expr_param(&params, 1);
		if (s < ANIM_MAX_STREAMS)
			anim_start(s);
		break;
	}
	case 2: {
		unsigned s = vm_expr_param(&params, 1);
		if (s < ANIM_MAX_STREAMS)
			anim_pause_sync(s);
		break;
	}
	case 3: {
		unsigned s = vm_expr_param(&params, 1);
		if (s < ANIM_MAX_STREAMS) {
			anim_start(s);
			while (anim_stream_running(s) && !vm_restart_requested()) {
				vm_peek();
				vm_delay(16);
			}
		}
		break;
	}
	case 4: {
		unsigned s = vm_expr_param(&params, 1);
		if (s < ANIM_MAX_STREAMS)
			anim_halt(s);
		break;
	}
	case 6: anim_unpause_range(0, 10); break;
	case 7: anim_pause_range_sync(0, 10); break;
	case 8: {
		unsigned s = vm_expr_param(&params, 1);
		if (s < ANIM_MAX_STREAMS)
			anim_unpause(s);
		break;
	}
	case 16: {
		unsigned s = vm_expr_param(&params, 1) + 10;
		if (s < ANIM_MAX_STREAMS)
			anim_init_stream_from(s, vm_expr_param(&params, 2),
					AIWM_ANIM_OFFSET + AIWM_ANIM_SIZE);
		break;
	}
	case 17: {
		unsigned s = vm_expr_param(&params, 1) + 10;
		if (s < ANIM_MAX_STREAMS)
			anim_start(s);
		break;
	}
	case 18: {
		unsigned s = vm_expr_param(&params, 1) + 10;
		if (s < ANIM_MAX_STREAMS)
			anim_pause_sync(s);
		break;
	}
	case 19: {
		unsigned s = vm_expr_param(&params, 1) + 10;
		if (s < ANIM_MAX_STREAMS) {
			anim_start(s);
			while (anim_stream_running(s) && !vm_restart_requested()) {
				vm_peek();
				vm_delay(16);
			}
		}
		break;
	}
	case 20: {
		unsigned s = vm_expr_param(&params, 1) + 10;
		if (s < ANIM_MAX_STREAMS)
			anim_halt(s);
		break;
	}
	default:
		break;
	}
}

static void aiwm_stmt_load_audio(void)
{
	PARAMS(params);
	if (params.nr_params > 0 && params.params[0].type == MES_PARAM_STRING) {
		snprintf(aiwm_bgm_file, sizeof(aiwm_bgm_file), "%s", vm_string_param(&params, 0));
	}
}

static void aiwm_stmt_load_effect(void)
{
	PARAMS(params);
	if (params.nr_params > 0 && params.params[0].type == MES_PARAM_STRING) {
		snprintf(aiwm_se_file, sizeof(aiwm_se_file), "%s", vm_string_param(&params, 0));
	}
}

static void aiwm_stmt_load_voice(void)
{
	PARAMS(params);
	if (params.nr_params > 0 && params.params[0].type == MES_PARAM_STRING)
		audio_voice_play(vm_string_param(&params, 0), 0);
}

static void aiwm_stmt_audio(void)
{
	PARAMS(params);
	if (params.nr_params == 0)
		return;
	switch (vm_expr_param(&params, 0)) {
	case 0: audio_bgm_play(aiwm_bgm_file, true); break;
	case 1: audio_stop(AUDIO_CH_BGM); break;
	case 3:
		audio_fade(AUDIO_CH_BGM, AUDIO_VOLUME_MIN,
				(int)(1500 * (vm_expr_param(&params, 1) + 1)), true, false);
		break;
	case 16: audio_se_play(aiwm_se_file, 0); break;
	case 17: audio_se_stop(0); break;
	case 22:
		while (audio_is_playing(AUDIO_CH_SE0) && !vm_restart_requested()) {
			vm_peek();
			vm_delay(16);
		}
		break;
	default:
		break;
	}
}

/* ======================== UTIL Dispatchers ======================== */

struct aiwm_slot_info {
	bool used;
	uint16_t time[5];
};

static void aiwm_read_slot(unsigned slot, struct aiwm_slot_info *info)
{
	memset(info, 0, sizeof(*info));
	char name[16];
	snprintf(name, sizeof(name), "FLAG%04u", slot);
	/* savedata_read creates missing files and warns on short files, so check size first */
	enum { SIZE = (AIWM_SLOT_TIME_VAR + 5) * 2 };
	if (savedata_size(name) < (long)(AIWM_VAR16_OFF + SIZE))
		return;
	uint8_t buf[AIWM_VAR16_OFF + SIZE];
	if (!savedata_read(name, buf, AIWM_VAR16_OFF, SIZE))
		return;
	info->used = le_get16(buf, AIWM_VAR16_OFF + AIWM_SLOT_USED_VAR * 2) != 0;
	for (unsigned i = 0; i < 5; i++)
		info->time[i] = le_get16(buf, AIWM_VAR16_OFF + (AIWM_SLOT_TIME_VAR + i) * 2);
}

static bool aiwm_any_slot_used(void)
{
	struct aiwm_slot_info info;
	for (unsigned i = 0; i < AIWM_NR_SAVE_SLOTS; i++) {
		aiwm_read_slot(i, &info);
		if (info.used)
			return true;
	}
	return false;
}

/* Stands in for the save and load screens the executables draw themselves.
 * Returns the slot number 1..24, or 0 when the player backs out. */
static unsigned aiwm_pick_save_slot(bool saving)
{
	struct aiwm_slot_info info[AIWM_NR_SAVE_SLOTS];
	char bufs[AIWM_NR_SAVE_SLOTS][32];
	const char *labels[AIWM_NR_SAVE_SLOTS];
	for (unsigned i = 0; i < AIWM_NR_SAVE_SLOTS; i++) {
		aiwm_read_slot(i, &info[i]);
		if (info[i].used)
			snprintf(bufs[i], sizeof(bufs[i]), "%02u  %02u/%02u %02u:%02u", i + 1,
					(unsigned)info[i].time[0], (unsigned)info[i].time[1],
					(unsigned)info[i].time[2], (unsigned)info[i].time[3]);
		else
			snprintf(bufs[i], sizeof(bufs[i]), "%02u  --/-- --:--", i + 1);
		labels[i] = bufs[i];
	}
	static const char *const overwrite[2] = { "Overwrite this save", "Cancel" };
	for (;;) {
		unsigned pick = aiwm_run_choice_overlay(labels, AIWM_NR_SAVE_SLOTS, 2, true);
		if (pick == 0)
			return 0;
		if (!info[pick - 1].used) {
			if (saving)
				return pick;
			continue;
		}
		if (!saving || aiwm_run_choice_overlay(overwrite, 2, 1, true) == 1)
			return pick;
	}
}

/* Title screen of kisaku and hagesaku (kisakudvd.exe 0x4571fd, HAGESAKU.EXE
 * 0x454681). Returns a slot 1..24 to load, or a button: 100 new game, 101
 * delete all saves, 102 gallery, 103 new game with maximum stats. In mode 1
 * it is skipped when there is no save, which also means a new game. */
static unsigned aiwm_title_screen(unsigned mode)
{
	bool has_save = aiwm_any_slot_used();
	if (mode == 1 && !has_save)
		return 0;

	const char *labels[5];
	unsigned codes[5];
	unsigned n = 0;
	if (has_save) {
		labels[n] = "Continue from a save";
		codes[n++] = 0;
	}
	labels[n] = "Start from the beginning";
	codes[n++] = 100;
	labels[n] = "Delete all save data";
	codes[n++] = 101;
	if (mem_get_var4_packed(3251)) {
		labels[n] = "Gallery";
		codes[n++] = 102;
	}
	if (mem_get_var4_packed(1058)) {
		labels[n] = "Start with maximum stats";
		codes[n++] = 103;
	}

	static const char *const confirm_delete[2] = { "Delete all save data", "Cancel" };
	for (;;) {
		unsigned pick = aiwm_run_choice_overlay(labels, n, 1, false);
		if (pick == 0)
			return 0;
		unsigned code = codes[pick - 1];
		if (code == 0) {
			unsigned slot = aiwm_pick_save_slot(false);
			if (slot)
				return slot;
			continue;
		}
		if (code == 101 && aiwm_run_choice_overlay(confirm_delete, 2, 1, true) != 1)
			continue;
		return code;
	}
}

static void aiwm_stmt_util_16(void)
{
	PARAMS(params);
	if (params.nr_params == 0)
		return;
	uint32_t no = vm_expr_param(&params, 0);
	switch (no) {
	case 0:
		/* kisaku/hagesaku UTIL(0, x1, y1, x2, y2) or crossfade */
		gfx_update();
		break;
	case 1:
	case 2:
		/* Open/close the message window (kisakudvd.exe 0x4474d3/0x44768a,
		 * HAGESAKU.EXE 0x446700/0x4468b7). No window is drawn here. They don't
		 * set var32[18], so a menu pick tested after them stays intact. */
		break;
	case 10:
		/* Screen/window update or config helper */
		gfx_update();
		break;
	case 32:
		/* Title screen; for a slot the script then loads FLAG(slot - 1). */
		mem_set_var32(18, aiwm_title_screen(params.nr_params > 1
					? vm_expr_param(&params, 1) : 0));
		break;
	case 35: {
		/* Delete all saves: blank data with var16[541] = 1 goes to every slot
		 * and FLAG0100 (kisakudvd.exe 0x442c95, HAGESAKU.EXE 0x441e61). */
		uint8_t blank[AIWM_SAVE_SIZE];
		memset(blank, 0, sizeof(blank));
		le_put16(blank, AIWM_VAR16_OFF + 541 * 2, 1);
		char name[16];
		for (unsigned i = 0; i <= AIWM_NR_SAVE_SLOTS; i++) {
			snprintf(name, sizeof(name), "FLAG%04u", i < AIWM_NR_SAVE_SLOTS ? i : 100);
			aiwm_write_save(name, blank);
		}
		break;
	}
	case 40:
		/* Save screen (kisakudvd.exe 0x442e9f, HAGESAKU.EXE 0x44206b): the
		 * picked slot goes to var32[18], 0 when cancelled. save.mes then
		 * saves to FLAG(slot - 1). */
		mem_set_var32(18, aiwm_pick_save_slot(true));
		break;
	case 44:
		/* Whether any slot holds a save, so the title offers loading
		 * (kisakudvd.exe 0x457142, HAGESAKU.EXE 0x4545c6). */
		mem_set_var32(18, aiwm_any_slot_used());
		break;
	case 24: {
		/* Wait for animation slot to finish or click */
		int which = params.nr_params > 1 ? (int)vm_expr_param(&params, 1) : 0;
		int slot = (params.nr_params > 2 ? (int)vm_expr_param(&params, 2) : 0) + (which ? 10 : 0);
		while (!vm_restart_requested()) {
			if (input_down(INPUT_ACTIVATE) || input_down(INPUT_CANCEL) || input_down(INPUT_CTRL)) {
				mem_set_var32(18, 1);
				return;
			}
			if (anim_get_state(slot) == ANIM_STATE_HALTED) {
				mem_set_var32(18, 0);
				return;
			}
			vm_peek();
			vm_delay(16);
		}
		break;
	}
	case 26: {
		/* Quake */
		int n = params.nr_params > 1 ? (int)vm_expr_param(&params, 1) : 4;
		if (n > 20) n = 20;
		for (int i = 0; i < n && !vm_restart_requested(); i++) {
			vm_peek();
			vm_delay(20);
		}
		break;
	}
	default:
		/* Graceful no-op for remaining Win32 UI / bonus UTILs so scripts keep running */
		mem_set_var32(18, 0);
		break;
	}
}

static void aiwm_stmt_util_24(void)
{
	PARAMS(params);
	if (params.nr_params == 0)
		return;
	uint32_t no = vm_expr_param(&params, 0);
	switch (no) {
	case 3: {
		/* kawarazakike UTIL[3]: crossfade / copy surface 1 -> surface 0 */
		unsigned src = (params.nr_params > 1) ? vm_expr_param(&params, 1) : 1;
		if (src < GFX_NR_SURFACES && src != 0) {
			gfx_copy(0, 0, (int)gfx_view.w, (int)gfx_view.h, src, 0, 0, 0);
			gfx_update();
		} else {
			gfx_display_unhide();
			gfx_update();
		}
		break;
	}
	case 24:
		/* kawarazakike UTIL[24]: init/anim/CG helper */
		mem_set_var32(18, 0);
		break;
	case 34:
		/* kawarazakike UTIL[34]: startup init */
		mem_set_var32(18, 0);
		break;
	case 37: {
		/* kawarazakike UTIL[37]: title screen interactive menu -> var32[18] = 1(New), 2(Load), 6(Quit) */
		static const char *const title_choices[3] = {
			"Start Game",
			"Load Game",
			"Exit",
		};
		gfx_update();
		unsigned pick = aiwm_run_choice_overlay(title_choices, 3, 1, false);
		if (pick == 1)
			mem_set_var32(18, 1);
		else if (pick == 2)
			mem_set_var32(18, 2);
		else
			mem_set_var32(18, 6);
		break;
	}
	case 47:
		/* kawarazakike UTIL[47]: read INI bSkip */
		mem_set_var32(18, 0);
		break;
	default:
		mem_set_var32(18, 0);
		break;
	}
}

/* ======================== Shared VM Tables ======================== */

#define AIWM_VM_COMMON \
	.exec = vm_exec_aiw, \
	.eval = aiwm_eval, \
	.read_params = vm_read_params_aiw, \
	.end_code = 0xff

#define AIWM_EXPR_OPS \
	[0xe0] = vm_expr_plus, \
	[0xe1] = vm_expr_minus_unsigned, \
	[0xe2] = vm_expr_mul, \
	[0xe3] = vm_expr_div, \
	[0xe4] = vm_expr_mod, \
	[0xe5] = vm_expr_rand_with_imm_range, \
	[0xe6] = vm_expr_and, \
	[0xe7] = vm_expr_or, \
	[0xe8] = vm_expr_bitand, \
	[0xe9] = vm_expr_bitior, \
	[0xea] = vm_expr_bitxor, \
	[0xeb] = vm_expr_lt, \
	[0xec] = vm_expr_gt, \
	[0xed] = vm_expr_lte, \
	[0xee] = vm_expr_gte, \
	[0xef] = vm_expr_eq, \
	[0xf0] = vm_expr_neq, \
	[0xf1] = vm_expr_imm16, \
	[0xf2] = vm_expr_imm32, \
	[0xf3] = vm_expr_cflag_packed, \
	[0xf4] = vm_expr_eflag_packed, \
	[0xf6] = vm_expr_var16_const16, \
	[0xf7] = vm_expr_var16_expr, \
	[0xf8] = vm_expr_sysvar16_const16, \
	[0xf9] = vm_expr_sysvar16_expr

#define AIWM_STMT_OPS(util_fn) \
	[0x00] = aiwm_stmt_txt, \
	[0x01] = vm_stmt_jmp, \
	[0x02] = util_fn, \
	[0x03] = vm_stmt_mesjmp_aiw, \
	[0x04] = vm_stmt_mescall_aiw, \
	[0x05] = vm_stmt_set_flag_const16_aiw, \
	[0x06] = vm_stmt_set_flag_expr_aiw, \
	[0x07] = vm_stmt_set_var32_const8_aiw, \
	[0x08] = aiwm_stmt_ptr_set8, \
	[0x09] = aiwm_stmt_ptr_set16, \
	[0x0a] = vm_stmt_set_var16_const16_aiw, \
	[0x0b] = vm_stmt_set_var16_expr_aiw, \
	[0x0c] = vm_stmt_set_sysvar16_const16_aiw, \
	[0x0d] = vm_stmt_set_sysvar16_expr_aiw, \
	[0x0e] = aiwm_stmt_load, \
	[0x0f] = aiwm_stmt_save, \
	[0x10] = vm_stmt_jz, \
	[0x11] = vm_stmt_defproc, \
	[0x12] = vm_stmt_call, \
	[0x13] = vm_stmt_defmenu_aiw, \
	[0x14] = aiwm_stmt_menuexec, \
	[0x15] = aiwm_stmt_display_number, \
	[0x16] = aiwm_stmt_set_text_color, \
	[0x20] = aiwm_stmt_wait, \
	[0x21] = aiwm_stmt_text_clear, \
	[0x22] = aiwm_stmt_commit_message, \
	[0x23] = aiwm_stmt_load_image, \
	[0x24] = aiwm_stmt_surface_copy, \
	[0x25] = aiwm_stmt_surface_copy_masked, \
	[0x26] = aiwm_stmt_surface_swap, \
	[0x27] = aiwm_stmt_surface_fill, \
	[0x28] = aiwm_stmt_surface_invert, \
	[0x29] = aiwm_stmt_noop_params, \
	[0x2a] = aiwm_stmt_fade, \
	[0x2b] = aiwm_stmt_fade, \
	[0x2c] = aiwm_stmt_fade, \
	[0x2d] = aiwm_stmt_cursor, \
	[0x2e] = aiwm_stmt_anim, \
	[0x2f] = aiwm_stmt_load_audio, \
	[0x30] = aiwm_stmt_load_effect, \
	[0x31] = aiwm_stmt_load_voice, \
	[0x32] = aiwm_stmt_audio, \
	[0x33] = aiwm_stmt_noop_params, \
	[0x34] = aiwm_stmt_surface_blend, \
	[0x35] = aiwm_stmt_skip4, \
	[0x37] = aiwm_stmt_skip4, \
	[0xfe] = aiwm_stmt_fe

/* ======================== Game Descriptors ======================== */

struct game game_aiwin_16 = {
	.id = GAME_KISAKU,
	.view = { 640, 480 },
	.surface_sizes = {
		[0]  = {  640,  480 },
		[1]  = { 1280, 1280 },
		[2]  = {  640,  960 },
		[3]  = {  640,  960 },
		[4]  = {  640,  960 },
		[5]  = {  640,  960 },
		[6]  = {  640,  960 },
		[7]  = { 1280, 1280 },
		[8]  = {  640,  960 },
		[9]  = {  640,  960 },
		[10] = {  640,  960 },
		[11] = {  640,  960 },
		[12] = {  640,  960 },
		[13] = {  640,  960 },
	},
	.bpp = 16,
	.var4_size = AIWM_VAR4_SIZE,
	.mem16_size = AIWM_MEM16_SIZE,
	.mem_init = aiwm_mem_init,
	.mem_restore = aiwm_mem_restore,
	.init = aiwm_init,
	.fini = aiwm_fini,
	.unprefixed_zen = aiwm_unprefixed_error,
	.unprefixed_han = aiwm_unprefixed_error,
	.vm = { AIWM_VM_COMMON },
	.expr_op = { AIWM_EXPR_OPS },
	.stmt_op = { AIWM_STMT_OPS(aiwm_stmt_util_16) },
	.flags = {
		[FLAG_ANIM_ENABLE] = FLAG_ALWAYS_ON,
		[FLAG_VOICE_ENABLE] = FLAG_ALWAYS_ON,
		[FLAG_AUDIO_ENABLE] = FLAG_ALWAYS_ON,
		[FLAG_WAIT_KEYUP] = FLAG_ALWAYS_ON,
	},
};

struct game game_aiwin_24 = {
	.id = GAME_KAWARAZAKIKE,
	.view = { 640, 480 },
	.surface_sizes = {
		[0]  = {  640,  480 },
		[1]  = { 1280, 1280 },
		[2]  = {  640,  960 },
		[3]  = {  640,  960 },
		[4]  = {  640,  960 },
		[5]  = {  640,  960 },
		[6]  = {  640,  960 },
		[7]  = { 1280, 1280 },
		[8]  = {  640,  960 },
		[9]  = {  640,  960 },
		[10] = {  640,  960 },
		[11] = {  640,  960 },
	},
	.bpp = 24,
	.var4_size = AIWM_VAR4_SIZE,
	.mem16_size = AIWM_MEM16_SIZE,
	.mem_init = aiwm_mem_init,
	.mem_restore = aiwm_mem_restore,
	.init = aiwm_init,
	.fini = aiwm_fini,
	.unprefixed_zen = aiwm_unprefixed_error,
	.unprefixed_han = aiwm_unprefixed_error,
	.vm = { AIWM_VM_COMMON },
	.expr_op = { AIWM_EXPR_OPS },
	.stmt_op = { AIWM_STMT_OPS(aiwm_stmt_util_24) },
	.flags = {
		[FLAG_ANIM_ENABLE] = FLAG_ALWAYS_ON,
		[FLAG_VOICE_ENABLE] = FLAG_ALWAYS_ON,
		[FLAG_AUDIO_ENABLE] = FLAG_ALWAYS_ON,
		[FLAG_WAIT_KEYUP] = FLAG_ALWAYS_ON,
	},
};
