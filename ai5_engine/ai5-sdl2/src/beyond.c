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

#include <stdio.h>

#include "nulib.h"
#include "ai5/anim.h"

#include "ai5.h"
#include "anim.h"
#include "asset.h"
#include "audio.h"
#include "backlog.h"
#include "cursor.h"
#include "game.h"
#include "gfx.h"
#include "gfx_private.h"
#include "input.h"
#include "map.h"
#include "memory.h"
#include "savedata.h"
#include "sys.h"
#include "vm_private.h"

#define MES_NAME_SIZE 128
#define VAR4_SIZE 4096
#define MEM16_SIZE 8192

#define VAR4_OFF     MES_NAME_SIZE
#define SV16_PTR_OFF (VAR4_OFF + VAR4_SIZE)
#define VAR16_OFF    (SV16_PTR_OFF + 4)
#define SYSVAR16_OFF (VAR16_OFF + 26 * 2)
#define VAR32_OFF    (SYSVAR16_OFF + 24 * 2)
#define SYSVAR32_OFF (VAR32_OFF + 26 * 4)
#define HEAP_OFF     (SYSVAR32_OFF + 61 * 4)
#define HEAP_SIZE    (MEM16_SIZE - HEAP_OFF)
_Static_assert(HEAP_OFF == 0x1244);
_Static_assert(HEAP_SIZE == 3516);

#define SCREEN_W 640
#define SCREEN_H 480
#define MESSAGE_OVERLAY 0
#define MESSAGE_SURFACE 4

static char beyond_prepared_voice[STRING_PARAM_SIZE] = {0};
static bool beyond_have_prepared_voice = false;
static unsigned beyond_overlay_surf[16] = {0};
static SDL_Rect beyond_message_overlay;

static void beyond_mem_restore(void)
{
	// XXX: In AI5WIN.EXE, these are 32-bit pointers into the VM's own
	//      address space. Since we support 64-bit systems, we treat
	//      32-bit pointers as offsets into the `memory` struct (similar
	//      to how AI5WIN.EXE treats 16-bit pointers).
	mem_set_sysvar16_ptr(SYSVAR16_OFF);
	mem_set_sysvar32(mes_sysvar32_memory, offsetof(struct memory, mem16));
	mem_set_sysvar32(mes_sysvar32_file_data, offsetof(struct memory, file_data));
	mem_set_sysvar32(mes_sysvar32_menu_entry_addresses,
			offsetof(struct memory, menu_entry_addresses));
	mem_set_sysvar32(mes_sysvar32_menu_entry_numbers,
			offsetof(struct memory, menu_entry_numbers));

	uint16_t flags = mem_get_sysvar16(mes_sysvar16_flags);
	mem_set_sysvar16(mes_sysvar16_flags, flags | 4);
	mem_set_sysvar16(0, HEAP_OFF);
	mem_set_sysvar32(10, 0);
	if (game->sys[17] == allstars_sys_map)
		mem_set_sysvar32(mes_sysvar32_map_data, offsetof(struct memory, map_data));
	beyond_have_prepared_voice = false;
}

static void beyond_mem_init(void)
{
	// set up pointer table for memory access
	memory_ptr.mes_name = memory_raw;
	memory_ptr.var4 = memory_raw + VAR4_OFF;
	memory_ptr.system_var16_ptr = memory_raw + SV16_PTR_OFF;
	memory_ptr.var16 = memory_raw + VAR16_OFF;
	memory_ptr.system_var16 = memory_raw + SYSVAR16_OFF;
	memory_ptr.var32 = memory_raw + VAR32_OFF;
	memory_ptr.system_var32 = memory_raw + SYSVAR32_OFF;

	mem_set_sysvar16(mes_sysvar16_flags, 0xf);
	mem_set_sysvar16(mes_sysvar16_text_start_x, 0);
	mem_set_sysvar16(mes_sysvar16_text_start_y, 0);
	mem_set_sysvar16(mes_sysvar16_text_end_x, SCREEN_W);
	mem_set_sysvar16(mes_sysvar16_text_end_y, SCREEN_H);
	mem_set_sysvar16(mes_sysvar16_font_width, 16);
	mem_set_sysvar16(mes_sysvar16_font_height, 16);
	mem_set_sysvar16(mes_sysvar16_char_space, 16);
	mem_set_sysvar16(mes_sysvar16_line_space, 16);
	mem_set_sysvar16(mes_sysvar16_mask_color, 0x3e0);

	mem_set_sysvar32(mes_sysvar32_cg_offset, 0x20000);
	beyond_mem_restore();
}

static void beyond_cursor(struct param_list *params)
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
	case 7:
	case 8:
		WARNING("System.Cursor.function[%u] not implemented",
				vm_expr_param(params, 0));
		break;
	case 9: mem_set_var32(18, 0); break; // TODO: ???
	default: WARNING("System.Cursor.function[%u] not implemented",
				 vm_expr_param(params, 0));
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

static void beyond_anim(struct param_list *params)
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
	//case 11:
	case 12:
		s = vm_anim_param(params, 1);
		mem_set_var16(18, s < ANIM_MAX_STREAMS ? !anim_stream_running(s) : 1);
		break;
	case 13: mem_set_var16(18, anim_running()); break;
	default: WARNING("System.Anim.function[%u] not implemented",
				 vm_expr_param(params, 0));
	}
}

static void beyond_resume_load(const char *save_name)
{
	if (game && game->is_generic) {
		savedata_resume_load(save_name);
		return;
	}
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

	uint8_t *mem_var4 = memory_raw + VAR4_OFF;
	uint8_t flag_buf[VAR4_OFF + VAR4_SIZE] = {0};
	if (savedata_exists("FLAG00") && savedata_read("FLAG00", flag_buf, VAR4_OFF, VAR4_SIZE)) {
		uint8_t *var4 = flag_buf + VAR4_OFF;
		memcpy(mem_var4 +  200, var4 +  200, 800);
		memcpy(mem_var4 + 1200, var4 + 1200, 800);
		memcpy(mem_var4 + 2030, var4 + 2030, 12);
		memcpy(mem_var4 + 2100, var4 + 2100, 1900);
	}
	mem_var4[2015] = 1;

	vm_reset_transient_state_for_load();
	beyond_mem_restore();
	vm_load_mes(mem_mes_name());
	vm_flag_on(FLAG_RETURN);
}

static void beyond_load_extra_var32(const char *save_name)
{
	savedata_read(save_name, memory_raw, SYSVAR32_OFF + (11 * 4), 50 * 4);
}

static void beyond_save_extra_var32(const char *save_name)
{
	savedata_write(save_name, memory_raw, SYSVAR32_OFF + (11 * 4), 50 * 4);
}

static void beyond_load_heap(const char *save_name, int start, int count)
{
	if (count <= 0 || start < 0 || start > HEAP_SIZE || count > HEAP_SIZE - start) {
		WARNING("Invalid heap load: %d+%d", start, count);
		return;
	}
	savedata_read(save_name, memory_raw, HEAP_OFF + start, count);
}

static void beyond_save_heap(const char *save_name, int start, int count)
{
	if (count <= 0 || start < 0 || start > HEAP_SIZE || count > HEAP_SIZE - start) {
		WARNING("Invalid heap save: %d+%d", start, count);
		return;
	}
	savedata_write(save_name, memory_raw, HEAP_OFF + start, count);
}

static void beyond_savedata(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: beyond_resume_load(sys_save_name(params)); break;
	case 1: savedata_resume_save(sys_save_name(params)); break;
	case 2: savedata_load_var4_restore(sys_save_name(params)); break;
	case 3: savedata_save_union_var4(sys_save_name(params)); break;
	case 4: beyond_load_extra_var32(sys_save_name(params)); break;
	case 5: beyond_save_extra_var32(sys_save_name(params)); break;
	case 6: memset(memory_raw + VAR4_OFF, 0, VAR4_SIZE); break;
	case 7: beyond_load_heap(sys_save_name(params), vm_expr_param(params, 2),
				vm_expr_param(params, 3)); break;
	case 8: beyond_save_heap(sys_save_name(params), vm_expr_param(params, 2),
				vm_expr_param(params, 3)); break;
	default: WARNING("System.SaveData.function[%u] not implemented",
				 vm_expr_param(params, 0));
	}
}

#define VAR4_BGM_FADING 4020
#define VAR4_SE_FADING  4021

static int beyond_volume_level(int *cfg_vol)
{
	if (*cfg_vol < 0 || *cfg_vol > 4)
		*cfg_vol = 4;
	return *cfg_vol;
}

static void beyond_audio(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0:
		mem_set_var4(VAR4_BGM_FADING, 0);
		audio_bgm_play(vm_string_param(params, 1), true);
		break;
	case 1:
		mem_set_var4(VAR4_BGM_FADING, 0);
		audio_stop(AUDIO_CH_BGM);
		break;
	case 2:
		mem_set_var4(VAR4_BGM_FADING, 1);
		audio_fade(AUDIO_CH_BGM, AUDIO_VOLUME_MIN, 3000, true, false);
		break;
	case 3:
		audio_fade(AUDIO_CH_BGM, AUDIO_VOLUME_MIN, 3000, true, false);
		while (audio_is_playing(AUDIO_CH_BGM)) {
			if (mem_get_var4(2019) == 1 || mem_get_var4(2020) == 1)
				break;
			if (input_down(INPUT_ACTIVATE) || input_down(INPUT_CTRL))
				break;
			vm_peek();
			vm_delay(16);
		}
		audio_stop(AUDIO_CH_BGM);
		break;
	case 4:
		mem_set_var4(VAR4_SE_FADING, 0);
		audio_se_play(vm_string_param(params, 1), vm_expr_param(params, 2));
		break;
	case 5:
		mem_set_var4(VAR4_SE_FADING, 0);
		audio_se_stop(vm_expr_param(params, 1));
		break;
	case 6:
		mem_set_var4(VAR4_SE_FADING, 1);
		audio_se_fade(AUDIO_VOLUME_MIN, 3000, true, false, vm_expr_param(params, 1));
		break;
	case 7: {
		int ch = vm_expr_param(params, 1);
		if (!audio_se_channel_valid(ch)) {
			WARNING("Invalid SE channel: %u", ch);
			break;
		}
		while (audio_is_playing(AUDIO_CH_SE(ch))) {
			if (input_down(INPUT_ACTIVATE) || input_down(INPUT_CTRL))
				break;
			vm_peek();
			vm_delay(16);
		}
		break;
	}
	case 8: {
		int vol = clamp(AUDIO_VOLUME_MIN, AUDIO_VOLUME_MAX,
				(int32_t)vm_expr_param(params, 1));
		audio_set_volume(AUDIO_CH_BGM, vol);
		break;
	}
	case 9: {
		int vol = beyond_volume_level(&config.volume.music);
		audio_set_volume(AUDIO_CH_BGM, (vol - 4) * 1000);
		break;
	}
	case 10:
		mem_set_var16(18, audio_is_playing(AUDIO_CH_BGM));
		break;
	default: WARNING("System.Audio.function[%u] not implemented",
				 vm_expr_param(params, 0));
	}
}

static void beyond_voice_wait(void)
{
	while (audio_is_playing(AUDIO_CH_VOICE0)) {
		if (input_down(INPUT_ACTIVATE) || input_down(INPUT_CTRL))
			break;
		vm_peek();
		vm_delay(16);
	}
}

static void beyond_voice(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0:
		if (vm_flag_is_on(FLAG_VOICE_ENABLE))
			audio_voice_play(vm_string_param(params, 1), 0);
		break;
	case 1:
		audio_stop(AUDIO_CH_VOICE0);
		break;
	case 2:
		if (vm_flag_is_on(FLAG_VOICE_ENABLE)) {
			audio_voice_play(vm_string_param(params, 1), 0);
			beyond_voice_wait();
		}
		break;
	case 3: {
		bool playing = audio_is_playing(AUDIO_CH_VOICE0);
		mem_set_var16(18, playing);
		mem_set_var32(18, playing);
		break;
	}
	case 4: {
		int vol = clamp(AUDIO_VOLUME_MIN, AUDIO_VOLUME_MAX,
				(int32_t)vm_expr_param(params, 1));
		audio_set_volume(AUDIO_CH_VOICE0, vol);
		break;
	}
	case 5: {
		int vol = beyond_volume_level(&config.volume.voice);
		audio_set_volume(AUDIO_CH_VOICE0, (vol - 4) * 1000);
		break;
	}
	case 6:
		if (vm_flag_is_on(FLAG_LOG))
			backlog_set_has_voice();
		snprintf(beyond_prepared_voice, sizeof(beyond_prepared_voice), "%s",
				vm_string_param(params, 1));
		beyond_have_prepared_voice = true;
		break;
	case 7:
		if (vm_flag_is_on(FLAG_LOG))
			backlog_set_has_voice();
		if (beyond_have_prepared_voice) {
			if (vm_flag_is_on(FLAG_VOICE_ENABLE))
				audio_voice_play(beyond_prepared_voice, 0);
			beyond_have_prepared_voice = false;
			mem_set_var16(18, 1);
			mem_set_var32(18, 1);
		} else {
			mem_set_var16(18, 0);
			mem_set_var32(18, 0);
		}
		break;
	case 8:
		if (vm_flag_is_on(FLAG_LOG))
			backlog_set_has_voice();
		if (beyond_have_prepared_voice) {
			if (vm_flag_is_on(FLAG_VOICE_ENABLE)) {
				audio_voice_play(beyond_prepared_voice, 0);
				beyond_voice_wait();
			}
			beyond_have_prepared_voice = false;
			mem_set_var16(18, 1);
			mem_set_var32(18, 1);
		} else {
			mem_set_var16(18, 0);
			mem_set_var32(18, 0);
		}
		break;
	default: WARNING("System.Voice.function[%u] not implemented",
				 vm_expr_param(params, 0));
	}
}

static void beyond_display(struct param_list *params)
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
	default: WARNING("System.Display.function[%u] not implemented",
				 vm_expr_param(params, 0));
	}
}

static void beyond_graphics_blend_masked(struct param_list *params)
{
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
	if (mask_off > MEMORY_FILE_DATA_SIZE - 4) {
		WARNING("Invalid mask offset in System.Graphics.blend_masked: 0x%x", mask_off);
		return;
	}
	uint8_t *mask = memory.file_data + mask_off;
	uint16_t mw = le_get16(mask, 0);
	uint16_t mh = le_get16(mask, 2);
	size_t mask_bytes = (size_t)mw * (size_t)mh;
	if (mw == 0 || mh == 0 || mask_bytes > MEMORY_FILE_DATA_SIZE - mask_off - 4) {
		WARNING("Mask out of bounds in System.Graphics.blend_masked: off=0x%x (%ux%u)",
				mask_off, mw, mh);
		return;
	}
	gfx_blend_with_mask_color_to(a_x, a_y, w, h, a_i, b_x, b_y, b_i, dst_x, dst_y, dst_i,
			mw, mh, mask + 4);
}

static void beyond_graphics_crossfade(struct param_list *params)
{
	int src_x = vm_expr_param(params, 1);
	int src_y = vm_expr_param(params, 2);
	int w = (vm_expr_param(params, 3) - src_x) + 1;
	int h = (vm_expr_param(params, 4) - src_y) + 1;
	unsigned src_i = vm_expr_param(params, 5);
	int new_x = vm_expr_param(params, 6);
	int new_y = vm_expr_param(params, 7);
	unsigned new_i = vm_expr_param(params, 8);
	int dst_x = vm_expr_param(params, 9);
	int dst_y = vm_expr_param(params, 10);
	unsigned dst_i = vm_expr_param(params, 11);

	vm_timer_t timer = vm_timer_create();
	for (unsigned a = 0; a < 255; a += 8) {
		gfx_copy(src_x, src_y, w, h, src_i, dst_x, dst_y, dst_i);
		gfx_blend(new_x, new_y, w, h, new_i, dst_x, dst_y, dst_i, a);
		vm_peek();
		vm_timer_tick(&timer, 33);
	}
	gfx_copy(new_x, new_y, w, h, new_i, dst_x, dst_y, dst_i);
}

static void beyond_graphics(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: sys_graphics_copy(params); break;
	case 1: sys_graphics_copy_masked(params); break;
	case 2: sys_graphics_fill_bg(params); break;
	case 3: sys_graphics_copy_swap(params); break;
	case 4: sys_graphics_swap_bg_fg(params); break;
	case 5: sys_graphics_copy_progressive(params); break;
	case 6: sys_graphics_compose(params); break;
	case 10: beyond_graphics_blend_masked(params); break;
	case 11: beyond_graphics_crossfade(params); break;
	default: WARNING("System.Graphics.function[%u] not implemented",
				 vm_expr_param(params, 0));
	}
}

static void beyond_util_refresh(struct param_list *params);

void allstars_init(void)
{
	map_version = MAP_VERSION_NEW;
	game->util[1] = beyond_util_refresh;
	game->util[2] = beyond_util_refresh;
}

void allstars_sys_map(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: map_load_tilemap(); break;
	case 1: map_spawn_sprite(vm_expr_param(params, 1), vm_expr_param(params, 2),
				vm_expr_param(params, 3)); break;
	case 2: map_load_tiles(); break;
	case 4: map_load_sprite_scripts(); break;
	case 5: map_set_sprite_script(vm_expr_param(params, 1), vm_expr_param(params, 2)); break;
	case 6: map_place_sprites(); break;
	case 7: map_set_sprite_state(vm_expr_param(params, 1), vm_expr_param(params, 2)); break;
	case 8: map_exec_sprites_and_redraw(); break;
	case 9: map_exec_sprites(); break;
	case 10:
	case 11: map_draw_tiles(); break;
	case 12: map_set_location_mode(vm_expr_param(params, 1)); break;
	case 13: map_get_location(); break;
	case 14: map_move_sprite(vm_expr_param(params, 1), vm_expr_param(params, 2)); break;
	case 15: map_path_sprite(vm_expr_param(params, 1), vm_expr_param(params, 2),
				 vm_expr_param(params, 3)); break;
	case 16: map_stop_pathing(); break;
	case 20: map_rewind_sprite_pos(vm_expr_param(params, 1), vm_expr_param(params, 2)); break;
	case 24: map_load_palette(vm_string_param(params, 1), vm_expr_param(params, 2)); break;
	case 25: map_load_bitmap(vm_string_param(params, 1), vm_expr_param(params, 2),
				 vm_expr_param(params, 3), vm_expr_param(params, 4)); break;
	default: WARNING("System.Map.function[%u] not implemented",
				 vm_expr_param(params, 0)); break;
	}
}

static void beyond_backlog(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0: backlog_clear(); break;
	case 1: backlog_prepare(); break;
	case 2: backlog_commit(); break;
	case 3: mem_set_var32(18, backlog_count()); break;
	case 4: mem_set_var32(18, backlog_get_pointer(vm_expr_param(params, 1))); break;
	case 5: mem_set_var16(18, backlog_has_voice(vm_expr_param(params, 1))); break;
	default: WARNING("System.Backlog.function[%u] not implemented",
				 vm_expr_param(params, 0));
	}
}

static void beyond_blit_message(SDL_Rect region)
{
	SDL_Surface *overlay = gfx_get_overlay(MESSAGE_OVERLAY);
	SDL_Rect dst = region;
	SDL_BlitSurface(gfx_get_surface(MESSAGE_SURFACE), &region, overlay, &dst);
}

static void beyond_overlay(struct param_list *params)
{
	switch (vm_expr_param(params, 0)) {
	case 0:
		if (params->nr_params >= 3) {
			unsigned slot = vm_expr_param(params, 1);
			unsigned surf = vm_expr_param(params, 2);
			if (slot < ARRAY_SIZE(beyond_overlay_surf))
				beyond_overlay_surf[slot] = surf;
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
			if (slot == MESSAGE_OVERLAY) {
				beyond_message_overlay = (SDL_Rect){ x, y, w, h };
				SDL_FillRect(gfx_get_overlay(MESSAGE_OVERLAY), NULL, 0);
				beyond_blit_message(beyond_message_overlay);
				gfx_overlay_enable(MESSAGE_OVERLAY);
				break;
			}
			if (slot < GFX_NR_OVERLAYS && beyond_overlay_surf[slot] != 0
					&& beyond_overlay_surf[slot] < GFX_NR_SURFACES) {
				SDL_Surface *ov = gfx_get_overlay((int)slot);
				if (ov) {
					gfx_masked_blit_to_rgba32(x, y, w, h, beyond_overlay_surf[slot],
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
			if (slot == MESSAGE_OVERLAY) {
				beyond_message_overlay = (SDL_Rect){0};
				gfx_overlay_disable(MESSAGE_OVERLAY);
				break;
			}
			if (slot < GFX_NR_OVERLAYS && beyond_overlay_surf[slot] != 0) {
				SDL_Surface *ov = gfx_get_overlay((int)slot);
				if (ov) {
					if (params->nr_params >= 6) {
						SDL_Rect r = {
							(int)vm_expr_param(params, 2),
							(int)vm_expr_param(params, 3),
							(int)vm_expr_param(params, 4),
							(int)vm_expr_param(params, 5),
						};
						SDL_FillRect(ov, &r, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
					} else {
						SDL_FillRect(ov, NULL, SDL_MapRGBA(ov->format, 0, 0, 0, 0));
					}
				}
				gfx_overlay_disable((int)slot);
			}
			gfx_screen_dirty();
		}
		break;
	default:
		WARNING("System.Overlay.function[%u] not implemented",
				vm_expr_param(params, 0));
		break;
	}
}

static void beyond_util_scroll(struct param_list *params)
{
	int dx = params->nr_params > 1 ? (int32_t)vm_expr_param(params, 1) : 0;
	int dy = params->nr_params > 2 ? (int32_t)vm_expr_param(params, 2) : 0;
	if (gfx_render_begin()) {
		if (gfx.texture) {
			SDL_Rect src_r = { 0, 0, SCREEN_W, SCREEN_H };
			SDL_Rect dst_r = { dx, dy, SCREEN_W, SCREEN_H };
			SDL_RenderClear(gfx.renderer);
			SDL_RenderCopy(gfx.renderer, gfx.texture, &src_r, &dst_r);
			SDL_RenderPresent(gfx.renderer);
		}
		gfx_render_end();
	}
	vm_delay(16);
}

static void beyond_util_refresh(struct param_list *params)
{
	if (params->nr_params >= 5 && !SDL_RectEmpty(&beyond_message_overlay)) {
		SDL_Rect dirty = {
			vm_expr_param(params, 1), vm_expr_param(params, 2),
			vm_expr_param(params, 3), vm_expr_param(params, 4),
		};
		SDL_Rect region;
		if (SDL_IntersectRect(&dirty, &beyond_message_overlay, &region))
			beyond_blit_message(region);
	}
	gfx_screen_dirty();
	gfx_update();
}

static void beyond_util_wait_ms_skippable(struct param_list *params)
{
	uint32_t ms = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
	if (ms == 0) {
		vm_peek();
		return;
	}
	if (config.transition_speed <= 0.0)
		ms = 16;
	uint32_t start = vm_get_ticks();
	while (vm_get_ticks() - start < ms) {
		if (vm_restart_requested())
			return;
		if (input_down(INPUT_ACTIVATE) || input_down(INPUT_CANCEL) || input_down(INPUT_CTRL))
			break;
		vm_peek();
		vm_delay(16);
	}
}

static void beyond_util_get_ticks(struct param_list *params)
{
	(void)params;
	mem_set_var32(18, vm_get_ticks());
}

static void beyond_util_movie_play(struct param_list *params)
{
	if (params->nr_params > 1 && params->params[1].type == MES_PARAM_STRING)
		NOTICE("Be-Yond UTIL[30] movie skipped: \"%s\"", params->params[1].str);
	mem_set_var16(18, 0);
	mem_set_var32(18, 0);
}

static void beyond_util_movie_stop(struct param_list *params)
{
	(void)params;
	mem_set_var16(18, 0);
	mem_set_var32(18, 0);
}

static void beyond_util_check_input(struct param_list *params)
{
	(void)params;
	uint32_t down = (input_down(INPUT_ACTIVATE) || input_down(INPUT_CTRL)) ? 1u : 0u;
	mem_set_var16(18, (uint16_t)down);
	mem_set_var32(18, down);
}

static void util_6(struct param_list *params)
{
	char *heap = (char*)memory_raw + HEAP_OFF;
	switch (vm_expr_param(params, 1)) {
	case 1:
		mem_set_var4(4000, 1);
		snprintf(heap + 100, 16, "%s", vm_string_param(params, 2));
		break;
	case 2:
		mem_set_var4(4005, 1);
		snprintf(heap + 116, 16, "%s", vm_string_param(params, 2));
		snprintf(heap + 132, 16, "%s", vm_string_param(params, 3));
		break;
	case 4:
		mem_set_var4(4003, 1);
		snprintf(heap + 180, 16, "%s", vm_string_param(params, 2));
		break;
	case 5:
		mem_set_var4(4004, 1);
		snprintf(heap + 196, 16, "%s", vm_string_param(params, 2));
		break;
	default:
		WARNING("Util.function[6].sub[%u] not implemented", vm_expr_param(params, 1));
		break;
	}
}

static void beyond_set_volume(struct param_list *params)
{
	int which = vm_expr_param(params, 1);
	int vol = vm_expr_param(params, 2);
	if (vol < 0 || vol > 4) {
		WARNING("Invalid volume: %d", vol);
		vol = clamp(0, 4, vol);
	}
	int db = (vol - 4) * 1000;
	switch (which) {
	case 0:
		config.volume.music = vol;
		audio_set_volume(AUDIO_CH_BGM, db);
		break;
	case 1:
		config.volume.voice = vol;
		audio_set_volume(AUDIO_CH_VOICE(0), db);
		break;
	default:
		config.volume.effect = vol;
		for (unsigned ch = 0; audio_se_channel_valid(ch); ch++)
			audio_set_volume(AUDIO_CH_SE(ch), db);
		break;
	}
	// TODO: save to .ini
}

static void beyond_init(void)
{
	int bgm = beyond_volume_level(&config.volume.music);
	int voice = beyond_volume_level(&config.volume.voice);
	int effect = beyond_volume_level(&config.volume.effect);
	audio_set_volume(AUDIO_CH_BGM, (bgm - 4) * 1000);
	audio_set_volume(AUDIO_CH_VOICE(0), (voice - 4) * 1000);
	for (unsigned ch = 0; audio_se_channel_valid(ch); ch++)
		audio_set_volume(AUDIO_CH_SE(ch), (effect - 4) * 1000);
}

static void beyond_fini(void)
{
	beyond_have_prepared_voice = false;
	memset(beyond_prepared_voice, 0, sizeof(beyond_prepared_voice));
	memset(beyond_overlay_surf, 0, sizeof(beyond_overlay_surf));
	beyond_message_overlay = (SDL_Rect){0};
}

static void beyond_get_ini_values(struct param_list *params)
{
	mem_set_var16(0, beyond_volume_level(&config.volume.music));
	mem_set_var16(1, beyond_volume_level(&config.volume.effect));
	mem_set_var16(2, beyond_volume_level(&config.volume.voice));
	mem_set_var16(3, 4); // SPEED
	mem_set_var16(4, 1); // SKIP
}

struct game game_beyond = {
	.id = GAME_BEYOND,
	.surface_sizes = {
		{ 640, 480 },
		{ 1280, 1280 },
		{ 640, 480 },
		{ 640, 960 },
		{ 640, 480 },
		{ 640, 480 },
		{ 640, 480 },
		{ 640, 480 },
		{ 640, 480 },
		{ 640, 480 },
		{ 768, 440 },
		{ 472, 104 },
		{ 32,  480 },
		{ 640, 240 },
		{ 320, 240 },
		{ 0, 0 }
	},
	.bpp = 16,
	.var4_size = VAR4_SIZE,
	.mem16_size = MEM16_SIZE,
	.mem_init = beyond_mem_init,
	.mem_restore = beyond_mem_restore,
	.init = beyond_init,
	.fini = beyond_fini,
	.vm = VM_AI5,
	.expr_op = { DEFAULT_EXPR_OP },
	.stmt_op = { DEFAULT_STMT_OP },
	.sys = {
		[0]  = sys_set_font_size,
		[1]  = sys_display_number,
		[2]  = beyond_cursor,
		[3]  = beyond_anim,
		[4]  = beyond_savedata,
		[5]  = beyond_audio,
		[6]  = beyond_voice,
		[7]  = sys_load_file,
		[8]  = sys_load_image,
		[9]  = beyond_display,
		[10] = beyond_graphics,
		[11] = sys_wait,
		[12] = sys_set_text_colors_direct,
		[13] = sys_farcall,
		[14] = sys_get_cursor_segment,
		[15] = sys_menu_get_no,
		[16] = sys_get_time,
		[17] = util_noop,
		[18] = sys_check_input,
		[19] = beyond_backlog,
		[20] = util_noop,
		[21] = sys_strlen,
		[22] = beyond_overlay,
		[23] = util_warn_unimplemented, // IME
	},
	.util = {
		[0]  = beyond_util_scroll,
		[1]  = beyond_util_refresh,
		[6]  = util_6,
		[11] = beyond_set_volume,
		[12] = beyond_get_ini_values,
		[13] = util_noop,
		[20] = beyond_util_wait_ms_skippable,
		[22] = beyond_util_get_ticks,
		[25] = util_noop,
		[30] = beyond_util_movie_play,
		[31] = beyond_util_movie_stop,
		[34] = beyond_util_get_ticks,
		[35] = beyond_util_wait_ms_skippable,
		[36] = beyond_util_check_input,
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
		[FLAG_STRLEN]       = 0x0400,
		[FLAG_WAIT_KEYUP]   = FLAG_ALWAYS_ON,
		[FLAG_SKIP_KEYUP]   = 0x0800,
		[FLAG_LOG_SYS]      = 0x1000,
	}
};
