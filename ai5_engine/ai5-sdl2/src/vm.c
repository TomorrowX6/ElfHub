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
#include <stdarg.h>
#include <string.h>
#include <ctype.h>

#include "nulib.h"
#include "nulib/little_endian.h"
#include "nulib/port.h"
#include "nulib/string.h"
#include "nulib/utfsjis.h"
#include "ai5/arc.h"
#include "ai5/game.h"
#include "ai5/mes.h"

#include "ai5.h"
#include "ai5_platform.h"
#include "ai5_android.h"
#include "ai5_ai_translate.h"
#include "ai5_encoding.h"
#include "ai5_secdic.h"
#include "anim.h"
#include "asset.h"
#include "audio.h"
#include "backlog.h"
#include "char.h"
#include "debug.h"
#include "game.h"
#include "gfx.h"
#include "input.h"
#include "memory.h"
#include "menu.h"
#include "texthook.h"
#include "vm_private.h"

struct vm vm = {0};
struct memory memory = {0};
struct memory_ptr memory_ptr = {0};
struct game *game = NULL;

static uint32_t vm_mes_size = 0;
static uint32_t vm_mes_header_size = 0;
static bool vm_mes_loaded = false;
static bool vm_restart_pending = false;
static uint16_t nonomura_args[4096];
static struct vm_pointer nonomura_subs[VM_MAX_PROCEDURES];
static char next_mes[128] = {0};
static bool load_next_mes = false;
static uint32_t vm_last_peek_ticks = 0;
static bool vm_peek_initialized = false;
static bool vm_in_game_update = false;

static void vm_check_ip(uint32_t n)
{
	if (unlikely(!vm.ip.code))
		VM_ERROR("VM instruction code pointer is NULL");
	if (vm.ip.code == memory.file_data) {
		uint32_t limit = vm_mes_loaded ? vm_mes_size : MEMORY_FILE_DATA_SIZE;
		if (unlikely(vm.ip.ptr > limit || n > limit - vm.ip.ptr))
			VM_ERROR("VM instruction pointer out of bounds: 0x%x + %u (limit 0x%x)",
					vm.ip.ptr, n, limit);
	} else {
		if (unlikely(vm.ip.code < memory_raw || vm.ip.code > memory_end))
			VM_ERROR("VM code pointer outside VM memory");
		size_t max_len = (size_t)(memory_end - vm.ip.code);
		if (unlikely((size_t)vm.ip.ptr > max_len || n > max_len - (size_t)vm.ip.ptr))
			VM_ERROR("VM instruction pointer out of bounds: 0x%x + %u (limit 0x%zx)",
					vm.ip.ptr, n, max_len);
	}
}

static uint8_t *vm_checked_mem_off(uint64_t base_off, int64_t byte_off, size_t size)
{
	if (unlikely(base_off > sizeof(struct memory)))
		return NULL;
	int64_t target_off = (int64_t)base_off + byte_off;
	if (unlikely(target_off < 0 || (uint64_t)target_off > sizeof(struct memory)))
		return NULL;
	uint8_t *p = memory_raw + (size_t)target_off;
	if (unlikely(!mem_ptr_valid(p, size)))
		return NULL;
	return p;
}

static inline bool aiw_list_end(uint8_t b)
{
	if (ai5_target_game == GAME_KAWARAZAKIKE)
		return b == 0xff || b == 0xfe;
	return b == 0xff;
}

static bool vm_allow_missing_call(void)
{
#ifdef AI5_EMBEDDED
	return true;
#else
	if (!game)
		return false;
	if (game->is_generic || game_is_cai5(game->id))
		return true;
	switch (game->id) {
	case GAME_REFRAIN_BLUE:
	case GAME_BEYOND:
	case GAME_ELLE:
	case GAME_KOIHIME:
	case GAME_DATSUIJAN2:
	case GAME_YUKINOJOU:
	case GAME_YUKINOJOU2:
	case GAME_KISAKU:
	case GAME_HAGESAKU:
	case GAME_KAWARAZAKIKE:
		return true;
	default:
		return false;
	}
#endif
}

void _vm_break(const char *file, const char *func, int line, const char *fmt, ...)
{
	va_list ap;
	char buf[1024];
	va_start(ap, fmt);
	vsnprintf(buf, 1024, fmt, ap);
	va_end(ap);

	sys_warning("BREAK(%s:%s:%d): %s", file, func, line, buf);
	dbg_repl();
}

void _vm_error(const char *file, const char *func, int line, const char *fmt, ...)
{
	va_list ap;
	char buf[1024];
	va_start(ap, fmt);
	vsnprintf(buf, 1024, fmt, ap);
	va_end(ap);

	sys_warning("ERROR(%s:%s:%d): %s", file, func, line, buf);
	gfx_error_message(buf);

	if (debug_on_error)
		dbg_repl();
	sys_exit(1);
}

void vm_init(void)
{
	vm.ip.code = memory.file_data;
}

void vm_request_restart(void)
{
	vm_restart_pending = true;
}

bool vm_restart_requested(void)
{
	return vm_restart_pending;
}

void vm_reset_transient_state_for_load(void)
{
	if (!game_is_cai5(ai5_target_game))
		anim_halt_all();
	vm.stack_ptr = 0;
	for (unsigned i = 0; i < VM_MAX_PROCEDURES; i++) {
		if (vm.procedures[i].code == memory.file_data) {
			vm.procedures[i].code = NULL;
			vm.procedures[i].ptr = 0;
		}
	}
}

void vm_reset_for_restart(void)
{
	memset(vm.procedures, 0, sizeof(vm.procedures));
	memset(vm.mes_call_stack, 0, sizeof(vm.mes_call_stack));
	vm.mes_call_stack_ptr = 0;
	vm.scope_counter = 0;
	memset(memory.mem16, 0, sizeof(memory.mem16));
	memset(aiw_menu_entries, 0, sizeof(aiw_menu_entries));
	memset(aiw_menu_nr_entries, 0, sizeof(aiw_menu_nr_entries));
	memset(nonomura_args, 0, sizeof(nonomura_args));
	memset(nonomura_subs, 0, sizeof(nonomura_subs));
	memset(next_mes, 0, sizeof(next_mes));
	load_next_mes = false;
	vm_mes_size = 0;
	vm_mes_loaded = false;
	vm_restart_pending = false;
	vm_last_peek_ticks = 0;
	vm_peek_initialized = false;
	vm_in_game_update = false;
	vm.stack_ptr = 0;
	vm.ip.code = memory.file_data;
	vm.ip.ptr = 0;
}

void vm_reset(void)
{
	memset(&vm, 0, sizeof(vm));
	memset(&memory, 0, sizeof(memory));
	memset(&memory_ptr, 0, sizeof(memory_ptr));
	memset(aiw_menu_entries, 0, sizeof(aiw_menu_entries));
	memset(aiw_menu_nr_entries, 0, sizeof(aiw_menu_nr_entries));
	memset(nonomura_args, 0, sizeof(nonomura_args));
	memset(nonomura_subs, 0, sizeof(nonomura_subs));
	memset(next_mes, 0, sizeof(next_mes));
	load_next_mes = false;
	vm_mes_size = 0;
	vm_mes_loaded = false;
	vm_restart_pending = false;
	vm_last_peek_ticks = 0;
	vm_peek_initialized = false;
	vm_in_game_update = false;
	han_line_breaks = false;
	vm.ip.code = memory.file_data;
}

#define LOGGING (vm_flag_is_on(FLAG_LOG) && vm_flag_is_on(FLAG_LOG_ENABLE))

uint8_t vm_read_byte(void)
{
	vm_check_ip(1);
	uint8_t c = vm.ip.code[vm.ip.ptr++];
	if (LOGGING)
		backlog_push_byte(c);
	return c;
}

uint8_t vm_peek_byte(void)
{
	vm_check_ip(1);
	return vm.ip.code[vm.ip.ptr];
}

static uint16_t vm_read_word(void)
{
	vm_check_ip(2);
	uint16_t v = le_get16(vm.ip.code, vm.ip.ptr);
	if (LOGGING) {
		backlog_push_byte(vm.ip.code[vm.ip.ptr]);
		backlog_push_byte(vm.ip.code[vm.ip.ptr+1]);
	}
	vm.ip.ptr += 2;
	return v;
}

static uint32_t vm_read_dword(void)
{
	vm_check_ip(4);
	uint32_t v = le_get32(vm.ip.code, vm.ip.ptr);
	if (LOGGING) {
		backlog_push_byte(vm.ip.code[vm.ip.ptr]);
		backlog_push_byte(vm.ip.code[vm.ip.ptr+1]);
		backlog_push_byte(vm.ip.code[vm.ip.ptr+2]);
		backlog_push_byte(vm.ip.code[vm.ip.ptr+3]);
	}
	vm.ip.ptr += 4;
	return v;
}

static void vm_stack_push(uint32_t val)
{
	if (unlikely(vm.stack_ptr >= VM_STACK_SIZE))
		VM_ERROR("Stack overflow");
	vm.stack[vm.stack_ptr++] = val;
}

static uint32_t vm_stack_pop(void)
{
	if (!vm.stack_ptr)
		VM_ERROR("Tried to pop from empty stack");
	return vm.stack[--vm.stack_ptr];
}

void vm_load_file(struct archive_data *file, uint32_t offset)
{
	if (unlikely(offset > MEMORY_FILE_DATA_SIZE || file->size > MEMORY_FILE_DATA_SIZE - offset))
		VM_ERROR("File \"%s\" (%zu bytes) exceeds memory buffer at offset 0x%x",
				file->name ? file->name : "<unknown>", file->size, offset);
	dbg_invalidate(offsetof(struct memory, file_data) + offset, file->size);
	if (file->size > 0)
		memcpy(memory.file_data + offset, file->data, file->size);
	dbg_load_file(file->name, offsetof(struct memory, file_data) + offset, file->size);
}

void vm_load_data_file(const char *name, uint32_t offset)
{
	struct archive_data *data = asset_data_load(name);
	if (!data) {
		WARNING("Failed to read data file \"%s\"", name);
		return;
	}
	if (offset > MEMORY_FILE_DATA_SIZE || data->size > MEMORY_FILE_DATA_SIZE - offset) {
		WARNING("Tried to read file beyond end of buffer");
		goto end;
	}
	vm_load_file(data, offset);
end:
	archive_data_release(data);
}

static bool mes_is_valid_first_op(uint8_t op)
{
	if (!game)
		return true;
	if (game->stmt_op[op] || op == game->vm.end_code)
		return true;
	if (!game_is_aiwin() && (mes_char_is_hankaku(op) || mes_char_is_zenkaku(op) || op >= 0x80))
		return true;
	return false;
}

static bool mes_has_valid_address_table(const uint8_t *data, size_t size, size_t *table_size_out)
{
	if (!data || size < 4)
		return false;
	uint32_t count = le_get32(data, 0);
	uint64_t table_size = 4ULL + (uint64_t)count * 4ULL;
	if (count == 0) {
		/* Valid 0-entry 2003 remake address table: 00 00 00 00 followed by bytecode. */
		if (size == 4 || mes_is_valid_first_op(data[4])) {
			*table_size_out = 4;
			return true;
		}
		return false;
	}
	if (table_size >= size)
		return false;
	if (!mes_is_valid_first_op(data[table_size]))
		return false;
	for (uint32_t i = 0; i < count; i++) {
		uint32_t off = le_get32(data, 4 + (size_t)i * 4);
		if (off >= size)
			return false;
	}
	*table_size_out = (size_t)table_size;
	return true;
}

void vm_load_mes(char *name)
{
	char *mem_name = mem_mes_name();
	if (name != mem_name) {
		size_t max_name = game_is_aiwin() ? 32 : (ai5_target_game == GAME_DATSUIJAN2 ? 64 : 128);
		snprintf(mem_name, max_name, "%s", name);
	}
	for (int i = 0; mem_name[i]; i++) {
		mem_name[i] = toupper((unsigned char)mem_name[i]);
	}
	struct archive_data *file = asset_mes_load(name);
	if (!file)
		VM_ERROR("Failed to load MES file \"%s\"", name);
	struct archive_data slice = *file;
	if (ai5_target_game == GAME_KAWARAZAKIKE || ai5_target_game == GAME_YUKINOJOU2
			|| ai5_target_game == GAME_HYAKKI || game_is_cai5(ai5_target_game)) {
		size_t table_size = 0;
		if (mes_has_valid_address_table(slice.data, slice.size, &table_size)) {
			slice.data += table_size;
			slice.size -= table_size;
		} else {
			NOTICE("MES \"%s\" has no address table header; executing from offset 0", name);
		}
	}
	ai5_encoding_probe_buffer(slice.data, slice.size);
	vm_load_file(&slice, 0);
	vm_mes_size = (uint32_t)slice.size;
	vm_mes_header_size = (uint32_t)(slice.size <= file->size ? file->size - slice.size : 0);
	vm_mes_loaded = true;
	archive_data_release(file);
}

const uint8_t *vm_mes_read_absolute(uint32_t offset, size_t *size)
{
	*size = 0;
	if (!vm_mes_loaded || offset < vm_mes_header_size)
		return NULL;
	offset -= vm_mes_header_size;
	if (offset >= vm_mes_size)
		return NULL;
	*size = vm_mes_size - offset;
	return memory.file_data + offset;
}

void vm_load_resident_mes(const char *name, uint32_t file_data_offset)
{
	if (!name || !name[0])
		return;
	struct archive_data *file = asset_mes_load(name);
	if (!file) {
		WARNING("Failed to load resident MES \"%s\"", name);
		return;
	}
	struct archive_data slice = *file;
	if (ai5_target_game == GAME_KAWARAZAKIKE || ai5_target_game == GAME_YUKINOJOU2
			|| ai5_target_game == GAME_HYAKKI || game_is_cai5(ai5_target_game)) {
		size_t table_size = 0;
		if (mes_has_valid_address_table(slice.data, slice.size, &table_size)) {
			slice.data += table_size;
			slice.size -= table_size;
		}
	}
	ai5_encoding_probe_buffer(slice.data, slice.size);
	if (file_data_offset > MEMORY_FILE_DATA_SIZE || slice.size > MEMORY_FILE_DATA_SIZE - file_data_offset) {
		WARNING("Resident MES \"%s\" (%zuB) out of bounds at offset 0x%x",
				name, slice.size, file_data_offset);
		archive_data_release(file);
		return;
	}
	vm_load_file(&slice, file_data_offset);
	archive_data_release(file);

	struct vm_pointer saved_ip = vm.ip;
	vm.ip.code = memory.file_data + file_data_offset;
	vm.ip.ptr = 0;
	game->vm.exec();
	if (!vm_restart_pending)
		vm.ip = saved_ip;
}

void vm_expr_var16(void)
{
	vm_stack_push(mem_get_var16(vm_read_byte()));
}

void vm_expr_var16_const16(void)
{
	vm_stack_push(mem_get_var16(vm_read_word()));
}

void vm_expr_var16_expr(void)
{
	vm_stack_push(mem_get_var16(vm_stack_pop()));
}

void vm_expr_sysvar16_const16(void)
{
	vm_stack_push(mem_get_sysvar16(vm_read_word()));
}

void vm_expr_sysvar16_expr(void)
{
	vm_stack_push(mem_get_sysvar16(vm_stack_pop()));
}

void vm_expr_ptr16_get16(void)
{
	int32_t i = vm_stack_pop();
	uint8_t var = vm_read_byte();
	uint64_t base_off = var
		? (uint64_t)mem_get_var16(var - 1)
		: (uint64_t)(memory_ptr.system_var16 - memory_raw);
	uint8_t *p = vm_checked_mem_off(base_off, (int64_t)i * 2, 2);
	if (unlikely(!p))
		VM_ERROR("Out of bounds read");
	vm_stack_push(le_get16(p, 0));
}

void vm_expr_ptr16_get8(void)
{
	int32_t i = vm_stack_pop();
	uint8_t var = vm_read_byte();
	uint8_t *p = vm_checked_mem_off((uint64_t)mem_get_var16(var), (int64_t)i, 1);
	if (unlikely(!p)) {
		if (vm_allow_missing_call()) {
			WARNING("Out of bounds ptr16_get8 read: var=%u base=0x%x idx=%d",
					var, mem_get_var16(var), i);
			vm_stack_push(0);
			return;
		}
		VM_ERROR("Out of bounds read");
	}
	vm_stack_push(*p);
}

#define VM_EXPR_OPERATOR(name, op) \
	void name(void) \
	{ \
		uint32_t b = vm_stack_pop(); \
		uint32_t a = vm_stack_pop(); \
		vm_stack_push(a op b); \
	}
VM_EXPR_OPERATOR(vm_expr_plus,   +)
VM_EXPR_OPERATOR(vm_expr_minus,  -)
VM_EXPR_OPERATOR(vm_expr_mul,    *)
VM_EXPR_OPERATOR(vm_expr_and,   &&)
VM_EXPR_OPERATOR(vm_expr_or,    ||)
VM_EXPR_OPERATOR(vm_expr_bitand, &)
VM_EXPR_OPERATOR(vm_expr_bitior, |)
VM_EXPR_OPERATOR(vm_expr_bitxor, ^)
VM_EXPR_OPERATOR(vm_expr_lt,     <)
VM_EXPR_OPERATOR(vm_expr_gt,     >)
VM_EXPR_OPERATOR(vm_expr_lte,   <=)
VM_EXPR_OPERATOR(vm_expr_gte,   >=)
VM_EXPR_OPERATOR(vm_expr_eq,    ==)
VM_EXPR_OPERATOR(vm_expr_neq,   !=)
#undef VM_EXPR_OPERATOR

void vm_expr_div(void)
{
	uint32_t b = vm_stack_pop();
	uint32_t a = vm_stack_pop();
	if (unlikely(b == 0)) {
		WARNING("VM division by zero");
		vm_stack_push(0);
		return;
	}
	vm_stack_push(a / b);
}

void vm_expr_mod(void)
{
	uint32_t b = vm_stack_pop();
	uint32_t a = vm_stack_pop();
	if (unlikely(b == 0)) {
		WARNING("VM modulo by zero");
		vm_stack_push(0);
		return;
	}
	vm_stack_push(a % b);
}

void vm_expr_minus_unsigned(void)
{
	uint32_t b = vm_stack_pop();
	uint32_t a = vm_stack_pop();
	if (b > a)
		vm_stack_push(0);
	else
		vm_stack_push(a - b);
}

void vm_expr_rand(void)
{
	uint32_t range = vm_stack_pop();
	if (unlikely(range == 0)) {
		WARNING("VM rand() with range 0");
		vm_stack_push(0);
		return;
	}
	vm_stack_push((uint32_t)rand() % range);
}

// doukyuusei
void vm_expr_rand_with_imm_range(void)
{
	uint16_t range = vm_read_word();
	if (unlikely(range == 0)) {
		WARNING("VM rand() with immediate range 0");
		vm_stack_push(0);
		return;
	}
	vm_stack_push((uint32_t)rand() % range);
}

void vm_expr_imm16(void)
{
	vm_stack_push(vm_read_word());
}

void vm_expr_imm32(void)
{
	vm_stack_push(vm_read_dword());
}

void vm_expr_cflag(void)
{
	uint32_t i = vm_read_word();
	if (unlikely(i >= game->var4_size || !mem_ptr_valid(memory_ptr.var4 + i, 1))) {
		WARNING("Out of bounds flag read: %u (size %u)", i, game->var4_size);
		vm_stack_push(0);
		return;
	}
	vm_stack_push(mem_get_var4(i));
}

void vm_expr_cflag_packed(void)
{
	uint32_t i = vm_read_word();
	if (unlikely((i / 2) >= game->var4_size || !mem_ptr_valid(memory_ptr.var4 + (i / 2), 1))) {
		WARNING("Out of bounds packed flag read: %u (size %u)", i, game->var4_size);
		vm_stack_push(0);
		return;
	}
	vm_stack_push(mem_get_var4_packed(i));
}

void vm_expr_eflag(void)
{
	uint32_t i = vm_stack_pop();
	if (unlikely(i >= game->var4_size || !mem_ptr_valid(memory_ptr.var4 + i, 1))) {
		WARNING("Out of bounds flag read: %u (size %u)", i, game->var4_size);
		vm_stack_push(0);
		return;
	}
	vm_stack_push(mem_get_var4(i));
}

void vm_expr_eflag_packed(void)
{
	uint32_t i = vm_stack_pop();
	if (unlikely((i / 2) >= game->var4_size || !mem_ptr_valid(memory_ptr.var4 + (i / 2), 1))) {
		WARNING("Out of bounds packed flag read: %u (size %u)", i, game->var4_size);
		vm_stack_push(0);
		return;
	}
	vm_stack_push(mem_get_var4_packed(i));
}

void vm_expr_ptr32_get32(void)
{
	int32_t i = vm_stack_pop();
	uint8_t var = vm_read_byte();
	uint64_t base_off = var
		? (uint64_t)mem_get_var32(var - 1)
		: (uint64_t)(memory_ptr.system_var32 - memory_raw);
	uint8_t *p = vm_checked_mem_off(base_off, (int64_t)i * 4, 4);
	if (unlikely(!p))
		VM_ERROR("Out of bounds read");
	vm_stack_push(le_get32(p, 0));
}

void vm_expr_ptr32_get16(void)
{
	int32_t i = vm_stack_pop();
	uint8_t var = vm_read_byte();
	uint64_t base_off = var
		? (uint64_t)mem_get_var32(var - 1)
		: (uint64_t)(memory_ptr.system_var32 - memory_raw);
	uint8_t *p = vm_checked_mem_off(base_off, (int64_t)i * 2, 2);
	if (unlikely(!p))
		VM_ERROR("Out of bounds read");
	vm_stack_push(le_get16(p, 0));
}

void vm_expr_ptr32_get8(void)
{
	int32_t i = vm_stack_pop();
	uint8_t var = vm_read_byte();
	uint64_t base_off = var
		? (uint64_t)mem_get_var32(var - 1)
		: (uint64_t)(memory_ptr.system_var32 - memory_raw);
	uint8_t *p = vm_checked_mem_off(base_off, (int64_t)i, 1);
	if (unlikely(!p))
		VM_ERROR("Out of bounds read");
	vm_stack_push(*p);
}

void vm_expr_var32(void)
{
	vm_stack_push(mem_get_var32(vm_read_byte()));
}

static uint32_t vm_expr_end(void)
{
	if (unlikely(vm.stack_ptr == 0)) {
		WARNING("Empty expression at 0x%x", vm.ip.ptr);
		return 0;
	}
	uint32_t r = vm_stack_pop();
	if (vm.stack_ptr > 0)
		VM_ERROR("Stack pointer is non-zero at end of expression");
	return r;
}

uint32_t vm_eval(void)
{
	while (true) {
		uint8_t op = vm_read_byte();
		if (op == 0xff)
			return vm_expr_end();
		if (game->expr_op[op])
			game->expr_op[op]();
		else
			vm_stack_push(op);
	}
	return 0;
}

uint32_t vm_eval_aiw(void)
{
	while (true) {
		uint8_t op = vm_read_byte();
		if (op == 0xff)
			return vm_expr_end();
		if (op < 0x80) {
			vm_stack_push(op);
		} else if (op < 0xa0) {
			vm_stack_push(mem_get_var32(op - 0x80));
		} else if (op < 0xc0) {
			uint8_t var_no = op - 0xa0;
			int32_t i = (int32_t)vm_stack_pop();
			uint64_t base_off = (var_no < 26) ? (uint64_t)mem_get_var32(var_no) : 0;
			uint8_t *p = (var_no < 26) ? vm_checked_mem_off(base_off, (int64_t)i, 1) : NULL;
			if (unlikely(!p)) {
				WARNING("AIW PTR_GET8 out of bounds: var=%u base=0x%llx off=%d",
						var_no, (unsigned long long)base_off, i);
				vm_stack_push(0);
			} else {
				vm_stack_push(*p);
			}
		} else if (op < 0xe0) {
			uint8_t var_no = op - 0xc0;
			int32_t i = (int32_t)vm_stack_pop();
			uint64_t base_off = (var_no < 26) ? (uint64_t)mem_get_var32(var_no) : 0;
			uint8_t *p = (var_no < 26) ? vm_checked_mem_off(base_off, (int64_t)i * 2, 2) : NULL;
			if (unlikely(!p)) {
				WARNING("AIW PTR_GET16 out of bounds: var=%u base=0x%llx off=%d",
						var_no, (unsigned long long)base_off, i);
				vm_stack_push(0);
			} else {
				vm_stack_push(le_get16(p, 0));
			}
		} else if (game->expr_op[op]) {
			game->expr_op[op]();
		} else {
			VM_ERROR("Invalid expression opcode: %02x", op);
		}
	}
	return 0;
}

static void read_string_param(char *str, uint8_t term)
{
	size_t str_i = 0;
	uint8_t c;
	for (str_i = 0; (c = vm_read_byte()) != term; str_i++) {
		if (unlikely(str_i >= STRING_PARAM_SIZE - 1))
			VM_ERROR("String parameter overflowed buffer");
		str[str_i] = c;
	}
	str[str_i] = '\0';
}

void vm_read_params(struct param_list *params)
{
	int i;
	uint8_t b;
	for (i = 0; (b = vm_read_byte()); i++) {
		if (unlikely(i >= MAX_PARAMS))
			VM_ERROR("Too many parameters");
		params->params[i].type = b;
		if (b == MES_PARAM_EXPRESSION) {
			params->params[i].val = game->vm.eval();
		} else {
			read_string_param(params->params[i].str, 0);
		}
	}
	params->nr_params = i;
}

void vm_read_params_aiw(struct param_list *params)
{
	int i;
	uint8_t b;
	for (i = 0; !aiw_list_end((b = vm_peek_byte())); i++) {
		if (unlikely(i >= MAX_PARAMS))
			VM_ERROR("Too many parameters");
		if (b == 0xf5) {
			vm_read_byte();
			params->params[i].type = MES_PARAM_STRING;
			read_string_param(params->params[i].str, 0xff);
		} else {
			params->params[i].type = MES_PARAM_EXPRESSION;
			params->params[i].val = game->vm.eval();
		}
	}
	params->nr_params = i;
	vm_read_byte();
}

char *vm_string_param(struct param_list *params, int i)
{
	if (i < 0 || params->nr_params <= (unsigned)i)
		VM_ERROR("Too few parameters");
	if (params->params[i].type != MES_PARAM_STRING)
		VM_ERROR("Expected string parameter");
	return params->params[i].str;
}

static const int unicode_opener[] = {
	0xFF08, // （
	0x3014, // 〔
	0xFF3B, // ［
	0xFF5B, // ｛
	0x3008, // 〈
	0x300A, // 《
	0x300C, // 「
	0x300E, // 『
	0x3010, // 【
	0x2018, // ‘
	0x201C, // “
};

static const int unicode_closer[] = {
	0x3001, // 、
	0x3002, // 。
	0x30FB, // ・
	0xFF0C, // ，
	0xFF1A, // ：
	0xFF1B, // ；
	0xFF1F, // ？
	0xFF01, // ！
	0xFF09, // ）
	0x3015, // 〕
	0xFF3D, // ］
	0xFF5D, // ｝
	0x3009, // 〉
	0x300B, // 》
	0x300D, // 」
	0x300F, // 』
	0x3011, // 】
	0x2019, // ’
	0x201D, // ”
};

bool char_is_opener(const char *_ch)
{
	if (!_ch || !*_ch)
		return false;
	int cp = 0;
	sjis_char2unicode(_ch, &cp);
	for (unsigned i = 0; i < ARRAY_SIZE(unicode_opener); i++) {
		if (unicode_opener[i] == cp)
			return true;
	}
	return false;
}

bool char_is_closer(const char *_ch)
{
	if (!_ch || !*_ch)
		return false;
	int cp = 0;
	sjis_char2unicode(_ch, &cp);
	for (unsigned i = 0; i < ARRAY_SIZE(unicode_closer); i++) {
		if (unicode_closer[i] == cp)
			return true;
	}
	return false;
}

bool han_line_breaks = false;

void vm_draw_text(const char *text, unsigned mult)
{
	if (!mult)
		mult = 1;
	const uint16_t surface = mem_get_sysvar16(mes_sysvar16_dst_surface);
	const uint16_t start_x = mem_get_sysvar16(mes_sysvar16_text_start_x);
	const uint16_t end_x = mem_get_sysvar16(mes_sysvar16_text_end_x);
	const uint16_t char_space = mem_get_sysvar16(mes_sysvar16_char_space);
	const uint16_t line_space = mem_get_sysvar16(mes_sysvar16_line_space);
	uint16_t x = mem_get_sysvar16(mes_sysvar16_text_cursor_x);
	uint16_t y = mem_get_sysvar16(mes_sysvar16_text_cursor_y);
	bool last_char_is_close = false;
	while (*text) {
		if (*text == '\r') {
			text++;
			continue;
		}
		if (*text == '\n') {
			text++;
			x = start_x;
			y += line_space;
			last_char_is_close = false;
			continue;
		}
		int ch;
		bool zenkaku = SJIS_2BYTE(*text);
		uint16_t this_char_space = zenkaku ? (char_space / mult): (char_space / (mult * 2));
		uint16_t this_x = x;
		if (x + (han_line_breaks ? this_char_space : char_space) > end_x) {
			x = start_x;
			y += line_space;
		}

		// opener at end of line: drop to next line
		if (x + this_char_space * 2 > end_x && char_is_opener(text)) {
			x = start_x;
			y += line_space;
		}

		// closer at start of line: go to last column of previous line
		// (game allows some extra space for this)
		if (x == start_x && !last_char_is_close && char_is_closer(text) && y >= line_space) {
			x = this_x;
			y -= line_space;
			last_char_is_close = true;
		} else {
			last_char_is_close = false;
		}

		text = sjis_char2unicode(text, &ch);
		gfx_text_draw_glyph(x * mult, y, surface, ch);
		x += this_char_space;
	}
	mem_set_sysvar16(mes_sysvar16_text_cursor_x, x);
	mem_set_sysvar16(mes_sysvar16_text_cursor_y, y);
}

static void read_zenkaku(char *str)
{
	uint8_t c;
	int str_i = 0;
	bool utf8 = (ai5_encoding_effective() == AI5_ENC_UTF8);
	while ((c = vm_peek_byte())) {
		if (unlikely(!mes_char_is_zenkaku(c)))
			goto unterminated;
		if (utf8) {
			uint8_t b0 = vm_read_byte();
			int extra = 0;
			if ((b0 & 0xE0) == 0xC0) extra = 1;
			else if ((b0 & 0xF0) == 0xE0) extra = 2;
			else if ((b0 & 0xF8) == 0xF0) extra = 3;
			if (unlikely(str_i + 1 + extra >= VM_TXT_BUF_SIZE)) {
				WARNING("Zenkaku text exceeded VM_TXT_BUF_SIZE");
				for (int k = 0; k < extra && vm_peek_byte(); k++)
					vm_read_byte();
			} else {
				str[str_i++] = b0;
				for (int k = 0; k < extra && vm_peek_byte(); k++)
					str[str_i++] = vm_read_byte();
			}
		} else {
			uint8_t b0 = vm_read_byte();
			if (unlikely(!vm_peek_byte())) {
				WARNING("Truncated 2-byte zenkaku character");
				break;
			}
			uint8_t b1 = vm_read_byte();
			if (unlikely(str_i + 2 >= VM_TXT_BUF_SIZE)) {
				WARNING("Zenkaku text exceeded VM_TXT_BUF_SIZE");
			} else {
				str[str_i++] = b0;
				str[str_i++] = b1;
			}
		}
	}
	vm_read_byte();
unterminated:
	str[str_i] = 0;
}

static void read_hankaku(char *str)
{
	uint8_t c;
	int str_i = 0;
	while ((c = vm_peek_byte())) {
		if (unlikely(!mes_char_is_hankaku(c)))
			goto unterminated;
		vm_read_byte();
		if (unlikely(str_i + 1 >= VM_TXT_BUF_SIZE))
			WARNING("Hankaku text exceeded VM_TXT_BUF_SIZE");
		else
			str[str_i++] = c;
	}
	vm_read_byte();
unterminated:
	str[str_i] = 0;
}

void vm_read_text_aiw(char *str, uint8_t term)
{
	if (term == 0xff && (ai5_target_game == GAME_KAWARAZAKIKE || ai5_target_game == GAME_KISAKU
			|| ai5_target_game == GAME_HAGESAKU))
		term = 0;
	uint8_t c;
	int str_i = 0;
	bool utf8 = (ai5_encoding_effective() == AI5_ENC_UTF8);
	while ((c = vm_read_byte()) != term) {
		if (utf8) {
			int extra = 0;
			if ((c & 0xE0) == 0xC0) extra = 1;
			else if ((c & 0xF0) == 0xE0) extra = 2;
			else if ((c & 0xF8) == 0xF0) extra = 3;
			if (unlikely(str_i + 1 + extra >= VM_TXT_BUF_SIZE)) {
				WARNING("AIWIN text exceeded VM_TXT_BUF_SIZE");
				for (int k = 0; k < extra && vm_peek_byte() != term; k++)
					vm_read_byte();
			} else {
				str[str_i++] = c;
				for (int k = 0; k < extra && vm_peek_byte() != term; k++)
					str[str_i++] = vm_read_byte();
			}
		} else {
			if (unlikely(vm_peek_byte() == term)) {
				WARNING("String is not word-aligned");
				if (str_i + 2 < VM_TXT_BUF_SIZE) {
					str[str_i++] = c;
					str[str_i++] = ' ';
				}
				vm_read_byte();
				break;
			}
			uint8_t c2 = vm_read_byte();
			if (unlikely(str_i + 2 >= VM_TXT_BUF_SIZE)) {
				WARNING("AIWIN text exceeded VM_TXT_BUF_SIZE");
			} else {
				str[str_i++] = c;
				str[str_i++] = c2;
			}
		}
	}
	str[str_i] = '\0';
}

static inline bool is_cp932_zen_lead(uint8_t b)
{
	return (b >= 0x81 && b <= 0x9F) || (b >= 0xE0 && b <= 0xEF) || (b >= 0xFA && b <= 0xFC);
}

static size_t vm_ip_code_limit(void)
{
	if (!vm.ip.code)
		return 0;
	if (vm.ip.code == memory.file_data)
		return vm_mes_loaded ? vm_mes_size : MEMORY_FILE_DATA_SIZE;
	if (vm.ip.code >= memory_raw && vm.ip.code <= memory_end)
		return (size_t)(memory_end - vm.ip.code);
	return 0;
}

static void vm_emit_zen_text(const char *str, enum ai5_encoding enc_override)
{
	int prev_enc = (enc_override != AI5_ENC_AUTO)
		? ai5_encoding_push_override(enc_override) : -1;

	texthook_push(str);

	const char *draw_str = str;
	char ai_buf[VM_TXT_BUF_SIZE];
	bool ai_pushed = false;
	int ai_prev_enc = -1;
	if (!vm_flag_is_on(FLAG_STRLEN) && ai5_ai_inject_is_enabled() &&
			ai5_ai_translate_for_inject(str, AI5_ENC_AUTO, ai_buf, sizeof(ai_buf))) {
		draw_str = ai_buf;
		ai_prev_enc = ai5_encoding_push_override(AI5_ENC_UTF8);
		ai_pushed = true;
	}

	if (mes_sysvar16_font_weight != MES_CODE_INVALID)
		gfx_text_set_weight(mem_get_sysvar16(mes_sysvar16_font_weight));
	if (game->draw_text_zen)
		game->draw_text_zen(draw_str);
	else
		vm_draw_text(draw_str, 1);

	if (ai_pushed)
		ai5_encoding_pop_override(ai_prev_enc);
	if (enc_override != AI5_ENC_AUTO)
		ai5_encoding_pop_override(prev_enc);
}

/*
 * Zenkaku text without logging.
 */
void vm_stmt_txt_no_log(void)
{
	char str[VM_TXT_BUF_SIZE];

	if (ai5_secdic_is_active()) {
		const uint8_t *code_base = vm.ip.code;
		size_t code_limit = vm_ip_code_limit();
		size_t str_start = vm.ip.ptr;

		/* Peek ahead for a NUL-terminated CP932 string (including mixed ASCII
		 * inside 0x01 strings such as YU-NO Z54_05.MES's "】(セーレス‥‥。)"). */
		size_t p = str_start;
		bool has_non_zen = false;
		bool found_nul = false;
		while (p < code_limit && (p - str_start) < VM_TXT_BUF_SIZE - 1) {
			uint8_t b0 = code_base[p];
			if (b0 == 0) {
				found_nul = true;
				break;
			}
			if (is_cp932_zen_lead(b0)) {
				if (p + 1 >= code_limit || (p - str_start) + 2 >= VM_TXT_BUF_SIZE
						|| code_base[p + 1] == 0)
					break;
				p += 2;
			} else if ((b0 >= 0x20 && b0 <= 0x7E) || (b0 >= 0xA1 && b0 <= 0xDF)) {
				has_non_zen = true;
				p += 1;
			} else {
				break;
			}
		}

		size_t scan_len = p - str_start;
		if (found_nul && scan_len > 0) {
			if (ai5_secdic_translate_sjis(code_base, code_limit, str_start, scan_len,
					str, sizeof(str))) {
				for (size_t i = 0; i <= scan_len; i++)
					vm_read_byte();
				vm_emit_zen_text(str, AI5_ENC_UTF8);
				return;
			}
			if (!has_non_zen) {
				for (size_t i = 0; i < scan_len; i++)
					str[i] = (char)vm_read_byte();
				str[scan_len] = '\0';
				vm_read_byte(); /* consume NUL */
				vm_emit_zen_text(str, AI5_ENC_CP932);
				return;
			}
		}

		/* Fallback for unterminated or mixed-ASCII miss: read standard CP932 zenkaku. */
		int prev_enc = ai5_encoding_push_override(AI5_ENC_CP932);
		read_zenkaku(str);
		ai5_encoding_pop_override(prev_enc);

		size_t raw_len = strlen(str);
		char trans[VM_TXT_BUF_SIZE];
		if (raw_len > 0 && ai5_secdic_translate_sjis(code_base, code_limit, str_start,
				raw_len, trans, sizeof(trans))) {
			vm_emit_zen_text(trans, AI5_ENC_UTF8);
		} else {
			vm_emit_zen_text(str, AI5_ENC_CP932);
		}
		return;
	}

	read_zenkaku(str);
	vm_emit_zen_text(str, AI5_ENC_AUTO);
}

/*
 * Hankaku text without logging.
 */
void vm_stmt_str_no_log(void)
{
	char str[VM_TXT_BUF_SIZE];
	read_hankaku(str);
	texthook_push(str);

	if (mes_sysvar16_font_weight != MES_CODE_INVALID)
		gfx_text_set_weight(mem_get_sysvar16(mes_sysvar16_font_weight));
	if (game->draw_text_han)
		game->draw_text_han(str);
	else
		vm_draw_text(str, 1);
}

/*
 * Zenkaku text with newer logging logic.
 */
void vm_stmt_txt_new_log(void)
{
	if (vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG_TEXT)) {
		backlog_prepare();
		vm_flag_on(FLAG_LOG);
		backlog_push_byte(mes_code_tables.stmt_op_to_int[MES_STMT_ZENKAKU]);
	}

	vm_stmt_txt_no_log();

	if (vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG_TEXT))
		vm_flag_off(FLAG_LOG);
}

/*
 * Zenkaku text with older logging logic (Kakyuusei).
 */
void vm_stmt_txt_old_log(void)
{
	if (!vm_flag_is_on(FLAG_LOG_TEXT) && !vm_flag_is_on(FLAG_LOG))
		backlog_prepare_old();
	if (vm_flag_is_on(FLAG_LOG_TEXT))
		vm_flag_on(FLAG_LOG);
	if (vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG))
		backlog_push_byte(mes_code_tables.stmt_op_to_int[MES_STMT_ZENKAKU]);

	vm_stmt_txt_no_log();

	if (vm_flag_is_on(FLAG_LOG))
		vm_flag_off(FLAG_LOG);
}

/*
 * Hankaku text with newer logging logic.
 */
void vm_stmt_str_new_log(void)
{
	if (vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG_TEXT)) {
		backlog_prepare();
		vm_flag_on(FLAG_LOG);
		backlog_push_byte(mes_code_tables.stmt_op_to_int[MES_STMT_HANKAKU]);
	}

	vm_stmt_str_no_log();

	if (vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG_TEXT))
		vm_flag_off(FLAG_LOG);
}

/*
 * Hankaku text with older logging logic (Doukyuusei 2)
 */
void vm_stmt_str_old_log(void)
{
	if (vm_flag_is_on(FLAG_LOG_TEXT))
		vm_flag_on(FLAG_LOG);
	if (vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG))
		backlog_push_byte(mes_code_tables.stmt_op_to_int[MES_STMT_HANKAKU]);

	vm_stmt_str_no_log();

	if (vm_flag_is_on(FLAG_LOG))
		vm_flag_off(FLAG_LOG);
}

/*
 * Unprefixed zenkaku text with newer logging logic.
 */
void vm_unprefixed_txt_new_log(void)
{
	if (vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG_TEXT)) {
		backlog_prepare();
		vm_flag_on(FLAG_LOG);
	}

	vm_stmt_txt_no_log();

	if (vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG_TEXT))
		vm_flag_off(FLAG_LOG);
}

/*
 * Unprefixed hankaku text with newer logging logic.
 */
void vm_unprefixed_str_new_log(void)
{
	if (vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG_TEXT)) {
		backlog_prepare();
		vm_flag_on(FLAG_LOG);
	}

	vm_stmt_str_no_log();

	if (vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG_TEXT))
		vm_flag_off(FLAG_LOG);
}

#define CHECK_FLAG(i) \
	do { \
		uint32_t _fi = (uint32_t)(i); \
		if (unlikely(_fi >= game->var4_size || !mem_ptr_valid(memory_ptr.var4 + _fi, 1))) \
			VM_ERROR("Out of bounds flag write: %u (size %u)", _fi, game->var4_size); \
	} while (0)

#define CHECK_FLAG_PACKED(i) \
	do { \
		uint32_t _fi = (uint32_t)(i); \
		if (unlikely((_fi / 2) >= game->var4_size || !mem_ptr_valid(memory_ptr.var4 + (_fi / 2), 1))) \
			VM_ERROR("Out of bounds packed flag write: %u (size %u)", _fi, game->var4_size); \
	} while (0)

void vm_stmt_set_flag_const16(void)
{
	uint16_t i = vm_read_word();
	do {
		CHECK_FLAG(i);
		mem_set_var4(i++, game->vm.eval());
	} while (vm_read_byte());
}

void vm_stmt_set_flag_const16_4bit_wrap(void)
{
	uint16_t i = vm_read_word();
	do {
		CHECK_FLAG(i);
		mem_set_var4(i++, game->vm.eval() & 0xf);
	} while (vm_read_byte());
}

void vm_stmt_set_flag_const16_4bit_saturate(void)
{
	uint16_t i = vm_read_word();
	do {
		CHECK_FLAG(i);
		mem_set_var4(i++, min(game->vm.eval(), 0xf));
	} while (vm_read_byte());
}

void vm_stmt_set_flag_expr(void)
{
	int32_t i = game->vm.eval();
	do {
		CHECK_FLAG(i);
		mem_set_var4(i++, game->vm.eval());
	} while (vm_read_byte());
}

void vm_stmt_set_flag_expr_4bit_wrap(void)
{
	int32_t i = game->vm.eval();
	do {
		CHECK_FLAG(i);
		mem_set_var4(i++, game->vm.eval() & 0xf);
	} while (vm_read_byte());
}

void vm_stmt_set_flag_expr_4bit_saturate(void)
{
	int32_t i = game->vm.eval();
	do {
		CHECK_FLAG(i);
		mem_set_var4(i++, min(game->vm.eval(), 0xf));
	} while (vm_read_byte());
}

void vm_stmt_set_flag_const16_aiw(void)
{
	uint16_t i = vm_read_word();
	do {
		CHECK_FLAG_PACKED(i);
		mem_set_var4_packed(i++, min(game->vm.eval(), 0xf));
	} while (!aiw_list_end(vm_peek_byte()));
	vm_read_byte();
}

void vm_stmt_set_flag_expr_aiw(void)
{
	int32_t i = game->vm.eval();
	do {
		CHECK_FLAG_PACKED(i);
		mem_set_var4_packed(i++, min(game->vm.eval(), 0xf));
	} while (!aiw_list_end(vm_peek_byte()));
	vm_read_byte();
}

#define CHECK_VAR16(i) \
	do { \
		uint64_t _vi = (uint64_t)(uint32_t)(i); \
		if (unlikely(!memory_ptr.var16 || _vi * 2 > (uint64_t)(memory_end - memory_ptr.var16) || \
				!mem_ptr_valid(memory_ptr.var16 + _vi * 2, 2))) \
			VM_ERROR("Out of bounds var16 write: %u", (unsigned)_vi); \
	} while (0)

void vm_stmt_set_var16_const8(void)
{
	uint8_t i = vm_read_byte();
	do {
		CHECK_VAR16(i);
		mem_set_var16(i++, game->vm.eval());
	} while (vm_read_byte());
}

void vm_stmt_set_var16_const16_aiw(void)
{
	uint16_t i = vm_read_word();
	do {
		CHECK_VAR16(i);
		mem_set_var16(i++, min(0xffff, game->vm.eval()));
	} while (!aiw_list_end(vm_peek_byte()));
	vm_read_byte();
}

void vm_stmt_set_var16_expr_aiw(void)
{
	uint32_t i = game->vm.eval();
	do {
		CHECK_VAR16(i);
		mem_set_var16(i++, min(0xffff, game->vm.eval()));
	} while (!aiw_list_end(vm_peek_byte()));
	vm_read_byte();
}

#define CHECK_VAR32(i) \
	do { \
		uint64_t _vi = (uint64_t)(uint32_t)(i); \
		if (unlikely(!memory_ptr.var32 || _vi * 4 > (uint64_t)(memory_end - memory_ptr.var32) || \
				!mem_ptr_valid(memory_ptr.var32 + _vi * 4, 4))) \
			VM_ERROR("Out of bounds var32 write: %u", (unsigned)_vi); \
	} while (0)

void vm_stmt_set_var32_const8(void)
{
	int32_t i = vm_read_byte();
	do {
		CHECK_VAR32(i);
		mem_set_var32(i++, game->vm.eval());
	} while (vm_read_byte());
}

void vm_stmt_set_var32_const8_aiw(void)
{
	uint8_t i = vm_read_byte();
	CHECK_VAR32(i);
	mem_set_var32(i, game->vm.eval());
}

#define CHECK_SYSVAR16(i) \
	do { \
		uint64_t _vi = (uint64_t)(uint32_t)(i); \
		if (unlikely(!memory_ptr.system_var16 || _vi * 2 > (uint64_t)(memory_end - memory_ptr.system_var16) || \
				!mem_ptr_valid(memory_ptr.system_var16 + _vi * 2, 2))) \
			VM_ERROR("Out of bounds sysvar16 write: %u", (unsigned)_vi); \
	} while (0)

void vm_stmt_set_sysvar16_const16_aiw(void)
{
	uint16_t i = vm_read_word();
	do {
		CHECK_SYSVAR16(i);
		mem_set_sysvar16(i++, min(game->vm.eval(), 0xffff));
	} while (!aiw_list_end(vm_peek_byte()));
	vm_read_byte();
}

void vm_stmt_set_sysvar16_expr_aiw(void)
{
	int32_t i = game->vm.eval();
	do {
		CHECK_SYSVAR16(i);
		mem_set_sysvar16(i++, min(game->vm.eval(), 0xffff));
	} while (!aiw_list_end(vm_peek_byte()));
	vm_read_byte();
}

void vm_stmt_ptr16_set8(void)
{
	int32_t i = game->vm.eval();
	uint8_t var = vm_read_byte();
	uint64_t base_off = mem_get_var16(var);

	do {
		uint8_t *p = vm_checked_mem_off(base_off, (int64_t)i, 1);
		if (unlikely(!p))
			VM_ERROR("Out of bounds write");
		*p = game->vm.eval();
		i++;
	} while (vm_read_byte());
}

void vm_stmt_ptr16_set16(void)
{
	int32_t i = game->vm.eval();
	uint8_t var = vm_read_byte();
	uint64_t base_off = var
		? (uint64_t)mem_get_var16(var - 1)
		: (uint64_t)(memory_ptr.system_var16 - memory_raw);

	do {
		uint8_t *p = vm_checked_mem_off(base_off, (int64_t)i * 2, 2);
		if (unlikely(!p))
			VM_ERROR("Out of bounds write");
		le_put16(p, 0, game->vm.eval());
		i++;
	} while (vm_read_byte());
}

void vm_stmt_ptr32_set32(void)
{
	int32_t i = game->vm.eval();
	uint8_t var = vm_read_byte();
	uint64_t base_off = var
		? (uint64_t)mem_get_var32(var - 1)
		: (uint64_t)(memory_ptr.system_var32 - memory_raw);

	do {
		uint8_t *p = vm_checked_mem_off(base_off, (int64_t)i * 4, 4);
		if (unlikely(!p))
			VM_ERROR("Out of bounds write");
		le_put32(p, 0, game->vm.eval());
		i++;
	} while (vm_read_byte());
}

void vm_stmt_ptr32_set16(void)
{
	int32_t i = game->vm.eval();
	uint8_t var = vm_read_byte();
	uint64_t base_off = var
		? (uint64_t)mem_get_var32(var - 1)
		: (uint64_t)(memory_ptr.system_var32 - memory_raw);

	do {
		uint8_t *p = vm_checked_mem_off(base_off, (int64_t)i * 2, 2);
		if (unlikely(!p))
			VM_ERROR("Out of bounds write");
		le_put16(p, 0, game->vm.eval());
		i++;
	} while (vm_read_byte());
}

void vm_stmt_ptr32_set8(void)
{
	int32_t i = game->vm.eval();
	uint8_t var = vm_read_byte();
	uint64_t base_off = var
		? (uint64_t)mem_get_var32(var - 1)
		: (uint64_t)(memory_ptr.system_var32 - memory_raw);

	do {
		uint8_t *p = vm_checked_mem_off(base_off, (int64_t)i, 1);
		if (unlikely(!p))
			VM_ERROR("Out of bounds write");
		*p = game->vm.eval();
		i++;
	} while (vm_read_byte());
}

void vm_stmt_jz(void)
{
	uint32_t val = game->vm.eval();
	uint32_t ptr = vm_read_dword();
	if (val == 1)
		return;
	vm.ip.ptr = ptr;
}

void vm_stmt_jmp(void)
{
	vm_check_ip(4);
	vm.ip.ptr = le_get32(vm.ip.code, vm.ip.ptr);
}

static void _vm_stmt_sys(void)
{
	uint32_t no = game->vm.eval();
	struct param_list params = {0};
	game->vm.read_params(&params);

	if (unlikely(no >= GAME_MAX_SYS)) {
		if (vm_allow_missing_call()) {
			WARNING("Invalid System call number: %u", no);
			mem_set_var16(18, 0);
			mem_set_var32(18, 0);
			return;
		}
		VM_ERROR("Invalid System call number: %u", no);
	}
	if (unlikely(!game->sys[no])) {
		if (vm_allow_missing_call()) {
			WARNING("System.function[%u] not implemented", no);
			if (!game_is_aiwin())
				mem_set_var16(18, 0);
			mem_set_var32(18, 0);
			return;
		}
		VM_ERROR("System.function[%u] not implemented", no);
	}

	game->sys[no](&params);
}

void vm_stmt_sys(void)
{
	if (vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG_SYS)) {
		vm_flag_on(FLAG_LOG);
		backlog_push_byte(mes_code_tables.stmt_op_to_int[MES_STMT_SYS]);
	}
	_vm_stmt_sys();
	if (vm_flag_is_on(FLAG_LOG_ENABLE) && vm_flag_is_on(FLAG_LOG_SYS))
		vm_flag_off(FLAG_LOG);
}

void vm_stmt_sys_old_log(void)
{
	if (vm_flag_is_on(FLAG_LOG_TEXT)) {
		vm_flag_on(FLAG_LOG);
		if (vm_flag_is_on(FLAG_LOG_ENABLE))
			backlog_push_byte(mes_code_tables.stmt_op_to_int[MES_STMT_SYS]);
	}
	_vm_stmt_sys();
	if (vm_flag_is_on(FLAG_LOG))
		vm_flag_off(FLAG_LOG);
}

void vm_stmt_mesjmp(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);

	vm_load_mes(vm_string_param(&params, 0));

	vm_flag_on(FLAG_RETURN);
}

static void _vm_stmt_mescall(bool save_procedures)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	vm_string_param(&params, 0);

	if (unlikely(vm.mes_call_stack_ptr >= ARRAY_SIZE(vm.mes_call_stack)))
		VM_ERROR("MES call stack overflow");

	// save current VM state
	struct vm_mes_call *frame = &vm.mes_call_stack[vm.mes_call_stack_ptr++];
	frame->ip = vm.ip;
	snprintf(frame->mes_name, sizeof(frame->mes_name), "%s", mem_mes_name());
	if (save_procedures)
		memcpy(frame->procedures, vm.procedures, sizeof(vm.procedures));

	// load and execute mes file
	vm.ip.ptr = 0;
	vm.ip.code = memory.file_data;
	vm_load_mes(params.params[0].str);
	game->vm.exec();

	if (vm_restart_pending) {
		if (vm.mes_call_stack_ptr > 0)
			vm.mes_call_stack_ptr--;
		return;
	}

	// restore previous VM state
	if (unlikely(vm.mes_call_stack_ptr == 0))
		VM_ERROR("MES call stack underflow");
	frame = &vm.mes_call_stack[--vm.mes_call_stack_ptr];
	vm.ip.code = frame->ip.code;
	if (!vm_flag_is_on(FLAG_RETURN)) {
		vm.ip.ptr = frame->ip.ptr;
		if (save_procedures)
			memcpy(vm.procedures, frame->procedures, sizeof(vm.procedures));
		vm_load_mes(frame->mes_name);
		frame->ip.ptr = 0;
		frame->ip.code = NULL;
		frame->mes_name[0] = '\0';
	}
}

void vm_stmt_mescall(void)
{
	_vm_stmt_mescall(false);
}

// YU-NO
void vm_stmt_mescall_save_procedures(void)
{
	_vm_stmt_mescall(true);
}

void vm_stmt_defmenu(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	uint32_t addr = vm_read_dword();
	menu_define(vm_expr_param(&params, 0), addr == vm.ip.ptr + 1);
	vm.ip.ptr = addr;
}

struct aiw_menu_entry aiw_menu_entries[AIW_MAX_MENUS][AIW_MAX_MENU_ENTRIES];
unsigned aiw_menu_nr_entries[AIW_MAX_MENUS];

void vm_stmt_defmenu_aiw(void)
{
	uint32_t no = game->vm.eval();
	if (no >= AIW_MAX_MENUS)
		VM_ERROR("Invalid menu index: %u", no);

	vm.ip.ptr = vm_read_dword();
	uint8_t nr_entries = vm_read_byte();
	if (unlikely(nr_entries > AIW_MAX_MENU_ENTRIES))
		VM_ERROR("Too many AIW menu entries: %u (max %d)", nr_entries, AIW_MAX_MENU_ENTRIES);

	for (unsigned i = 0; i < nr_entries; i++) {
		aiw_menu_entries[no][i].cond_addr = vm_read_dword();
		aiw_menu_entries[no][i].body_addr = vm_read_dword();
	}
	aiw_menu_nr_entries[no] = nr_entries;
}

void vm_call_procedure(unsigned no)
{
	if (unlikely(no >= VM_MAX_PROCEDURES))
		VM_ERROR("Invalid procedure number: %u", no);
	if (unlikely(!vm.procedures[no].code)) {
		WARNING("Undefined procedure: %u", no);
		return;
	}

	struct vm_pointer saved_ip = vm.ip;
	vm.ip = vm.procedures[no];
	game->vm.exec();
	if (vm_restart_pending)
		return;
	vm.ip = saved_ip;
}

void vm_stmt_call(void)
{
	bool flag_on = vm_flag_is_on(FLAG_PROC_CLEAR);
	vm_flag_off(FLAG_PROC_CLEAR);

	struct param_list params = {0};
	game->vm.read_params(&params);
	vm_call_procedure(vm_expr_param(&params, 0));

	if (flag_on)
		vm_flag_on(FLAG_PROC_CLEAR);
}

void vm_stmt_call_old_log(void)
{
	if (vm_flag_is_on(FLAG_LOG_TEXT)) {
		vm_flag_on(FLAG_LOG);
		if (vm_flag_is_on(FLAG_LOG_ENABLE))
			backlog_push_byte(mes_code_tables.stmt_op_to_int[MES_STMT_CALL_PROC]);
	}
	struct param_list params = {0};
	game->vm.read_params(&params);
	if (vm_flag_is_on(FLAG_LOG))
		vm_flag_off(FLAG_LOG);
	vm_call_procedure(vm_expr_param(&params, 0));
}

void vm_stmt_util(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	if (unlikely(params.nr_params < 1))
		VM_ERROR("Util without parameters");
	uint32_t no = vm_expr_param(&params, 0);
	if (unlikely(no >= GAME_MAX_UTIL)) {
		if (vm_allow_missing_call()) {
			WARNING("Invalid Util number: %u", no);
			if (!game_is_aiwin())
				mem_set_var16(18, 0);
			mem_set_var32(18, 0);
			return;
		}
		VM_ERROR("Invalid Util number: %u", no);
	}
	if (unlikely(!game->util[no])) {
		if (vm_allow_missing_call()) {
			WARNING("Util.function[%u] not implemented", no);
			if (!game_is_aiwin())
				mem_set_var16(18, 0);
			mem_set_var32(18, 0);
			return;
		}
		VM_ERROR("Util.function[%u] not implemented", no);
	}
	game->util[no](&params);
}

void vm_stmt_line(void)
{
	// FIXME: is this correct?
	if (vm_read_byte())
		return;

	uint16_t start_x = mem_get_sysvar16(mes_sysvar16_text_start_x);
	uint16_t cur_y = mem_get_sysvar16(mes_sysvar16_text_cursor_y);
	uint16_t line_space = mem_get_sysvar16(mes_sysvar16_line_space);
	mem_set_sysvar16(mes_sysvar16_text_cursor_x, start_x);
	mem_set_sysvar16(mes_sysvar16_text_cursor_y, cur_y + line_space);
}

void vm_stmt_line_old_log(void)
{
	if (vm_flag_is_on(FLAG_LOG_TEXT)) {
		vm_flag_on(FLAG_LOG);
		if (vm_flag_is_on(FLAG_LOG_ENABLE))
			backlog_push_byte(mes_code_tables.stmt_op_to_int[MES_STMT_LINE]);
	}
	vm_stmt_line();
	if (vm_flag_is_on(FLAG_LOG))
		vm_flag_off(FLAG_LOG);
}

void vm_stmt_defproc(void)
{
	uint32_t i = game->vm.eval();
	if (unlikely(i >= VM_MAX_PROCEDURES))
		VM_ERROR("Invalid procedure number: %d", i);
	vm.procedures[i] = vm.ip;
	vm.procedures[i].ptr += 4;
	vm.ip.ptr = vm_read_dword();
}

void vm_stmt_menuexec(void)
{
	menu_exec();
}

bool vm_exec_statement(void)
{
#if 0
	if (!game_is_aiwin() || vm.ip.code[vm.ip.ptr] != 0x13) {
		printf("%08x: ", vm.ip.ptr);
		if (vm.ip.code[vm.ip.ptr] < 0x80) {
			struct mes_statement *stmt = mes_parse_statement(vm.ip.code + vm.ip.ptr, 8192);
			if (!stmt) {
				WARNING("Failed to parse statement @ %08x", vm.ip.ptr);
			} else {
				mes_statement_print(stmt, port_stdout());
				mes_statement_free(stmt);
			}
		} else {
			printf("[unprefixed text]\n");
		}
	}
#endif

	if (vm.ip.code == memory.file_data && vm_mes_loaded && vm.ip.ptr >= vm_mes_size)
		return false;

	uint8_t op = vm_peek_byte();
retry:
	if (unlikely(!game->stmt_op[op])) {
		if (op == game->vm.end_code)
			return false;
		if (op == MES_STMT_BREAKPOINT) {
			op = dbg_handle_breakpoint((vm.ip.code + vm.ip.ptr) - memory_raw);
			goto retry;
		}
		uint32_t before_ptr = vm.ip.ptr;
		if (mes_char_is_hankaku(op)) {
			if (game->unprefixed_han)
				game->unprefixed_han();
			else
				vm_unprefixed_str_new_log();
		} else {
			if (game->unprefixed_zen)
				game->unprefixed_zen();
			else
				vm_unprefixed_txt_new_log();
		}
		if (vm.ip.ptr == before_ptr) {
			WARNING("unprefixed text byte 0x%02x made no progress at 0x%06x; skipping", op, before_ptr);
			vm_read_byte();
		}
	} else {
		vm_read_byte();
		game->stmt_op[op]();
	}
	return true;
}

void vm_peek(void)
{
	handle_events();
	anim_execute();
	audio_update();

	// XXX: prevent re-entrant update calls
	if (game->update && !vm_in_game_update) {
		vm_in_game_update = true;
		game->update();
		vm_in_game_update = false;
	}

	gfx_update();
	vm_last_peek_ticks = vm_get_ticks();
	vm_peek_initialized = true;
}

static inline void vm_exec_peek(void)
{
	if (unlikely(atomic_load_explicit(&g_ai5_quit_requested, memory_order_relaxed)))
		sys_exit(0);
	uint32_t now = vm_get_ticks();
	if (unlikely(!vm_peek_initialized) || (uint32_t)(now - vm_last_peek_ticks) >= 8u)
		vm_peek();
}

static void vm_perform_restart(void)
{
	unsigned saved_scope = vm.scope_counter;
	vm_reset_for_restart();
	vm.scope_counter = saved_scope;
	if (game && game->fini)
		game->fini();
	if (game && game->mem_init)
		game->mem_init();
	if (game && game->init)
		game->init();
	if (config.start_def && config.start_def[0])
		vm_load_resident_mes(config.start_def, 0x580000);
	if (config.start_mes)
		vm_load_mes(config.start_mes);
	vm.ip.code = memory.file_data;
	vm.ip.ptr = 0;
	if (!game_is_aiwin())
		vm_flag_off(FLAG_RETURN);
}

void vm_exec(void)
{
	vm.scope_counter++;
	while (true) {
		if (vm_restart_pending) {
			if (vm.scope_counter != 1)
				break;
			vm_perform_restart();
			continue;
		}
		if (vm_flag_is_on(FLAG_RETURN)) {
			if (vm.scope_counter != 1)
				break;
			vm_flag_off(FLAG_RETURN);
			vm.ip.code = memory.file_data;
			vm.ip.ptr = 0;
		}
		if (!vm_exec_statement())
			break;
		vm_exec_peek();
	}
	vm.scope_counter--;
}

void vm_mesjmp_aiw(const char *name)
{
	snprintf(next_mes, sizeof(next_mes), "%s", name);
	load_next_mes = true;
}

void vm_stmt_mesjmp_aiw(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	vm_mesjmp_aiw(vm_string_param(&params, 0));
}

void vm_stmt_mescall_aiw(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	const char *target = vm_string_param(&params, 0);

	/* 2-arg MESCALL(name, offset): load resident script (e.g. define.mes at 0x40000 / 0x30000)
	 * so its DEFPROC pointers remain valid across subsequent MESJMP calls. */
	if (params.nr_params >= 2 && params.params[1].type == MES_PARAM_EXPRESSION
			&& params.params[1].val > 0) {
		vm_load_resident_mes(target, params.params[1].val);
		return;
	}

	if (unlikely(vm.mes_call_stack_ptr >= ARRAY_SIZE(vm.mes_call_stack)))
		VM_ERROR("MES call stack overflow");

	// save current VM state
	struct vm_mes_call *frame = &vm.mes_call_stack[vm.mes_call_stack_ptr++];
	frame->ip = vm.ip;
	snprintf(frame->mes_name, sizeof(frame->mes_name), "%s", mem_mes_name());

	// load and execute mes file
	vm.ip.ptr = 0;
	vm.ip.code = memory.file_data;
	vm_load_mes(params.params[0].str);
	game->vm.exec();

	if (vm_restart_pending) {
		if (vm.mes_call_stack_ptr > 0)
			vm.mes_call_stack_ptr--;
		return;
	}

	// restore previous VM state
	if (unlikely(vm.mes_call_stack_ptr == 0))
		VM_ERROR("MES call stack underflow");
	frame = &vm.mes_call_stack[--vm.mes_call_stack_ptr];
	vm.ip.code = frame->ip.code;
	if (!load_next_mes) {
		vm.ip.ptr = frame->ip.ptr;
		vm_load_mes(frame->mes_name);
		frame->ip.ptr = 0;
		frame->ip.code = NULL;
		frame->mes_name[0] = '\0';
	}
}

void vm_exec_aiw(void)
{
	vm.scope_counter++;
	while (true) {
		if (vm_restart_pending) {
			if (vm.scope_counter != 1)
				break;
			vm_perform_restart();
			continue;
		}
		if (load_next_mes) {
			if (vm.scope_counter != 1)
				break;
			vm_load_mes(next_mes);
			vm.ip.code = memory.file_data;
			vm.ip.ptr = 0;
			load_next_mes = false;
			next_mes[0] = '\0';
		}
		if (!vm_exec_statement())
			break;
		if (vm_restart_pending) {
			if (vm.scope_counter != 1)
				break;
			vm_perform_restart();
			continue;
		}
		if (load_next_mes) {
			if (vm.scope_counter != 1)
				break;
			vm_load_mes(next_mes);
			vm.ip.code = memory.file_data;
			vm.ip.ptr = 0;
			load_next_mes = false;
			next_mes[0] = '\0';
		}
		vm_exec_peek();
	}
	vm.scope_counter--;
}

/*
 * Nonomura Byouin no Hitobito specific expression/statement handlers
 */
void vm_expr_nonomura_arg_const(void)
{
	uint16_t i = vm_read_word();
	vm_stack_push(i < ARRAY_SIZE(nonomura_args) ? nonomura_args[i] : 0);
}

void vm_expr_nonomura_arg_expr(void)
{
	uint32_t i = vm_stack_pop();
	vm_stack_push(i < ARRAY_SIZE(nonomura_args) ? nonomura_args[i] : 0);
}

void vm_stmt_nonomura_set_arg_const(void)
{
	uint16_t i = vm_read_word();
	do {
		uint32_t v = game->vm.eval();
		if (i < ARRAY_SIZE(nonomura_args))
			nonomura_args[i] = (uint16_t)v;
		else
			WARNING("Nonomura arg index out of bounds: %u", i);
		i++;
	} while (vm_read_byte());
}

void vm_stmt_nonomura_set_arg_expr(void)
{
	uint32_t i = game->vm.eval();
	do {
		uint32_t v = game->vm.eval();
		if (i < ARRAY_SIZE(nonomura_args))
			nonomura_args[i] = (uint16_t)v;
		else
			WARNING("Nonomura arg index out of bounds: %u", i);
		i++;
	} while (vm_read_byte());
}

void vm_stmt_nonomura_menuexec(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	menu_exec();
}

void vm_stmt_nonomura_skip_u32(void)
{
	uint32_t v = vm_read_dword();
	WARNING("Nonomura unimplemented u32 statement (0x%x)", v);
}

void vm_stmt_nonomura_skip_expr(void)
{
	uint32_t v = game->vm.eval();
	WARNING("Nonomura unimplemented expr statement (0x%x)", v);
}

void vm_stmt_nonomura_noop(void)
{
}

void vm_stmt_nonomura_skip_params(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	WARNING("Nonomura unimplemented params statement (nr=%u)", params.nr_params);
}

void vm_stmt_nonomura_defsub(void)
{
	uint32_t i = game->vm.eval();
	uint32_t skip_addr = vm_read_dword();
	if (i < VM_MAX_PROCEDURES) {
		nonomura_subs[i] = vm.ip;
	} else {
		WARNING("Invalid Nonomura sub number: %u", i);
	}
	vm.ip.ptr = skip_addr;
}

void vm_stmt_nonomura_callsub(void)
{
	struct param_list params = {0};
	game->vm.read_params(&params);
	if (params.nr_params < 1)
		return;
	uint32_t no = vm_expr_param(&params, 0);
	if (no >= VM_MAX_PROCEDURES || !nonomura_subs[no].code) {
		WARNING("Invalid or undefined Nonomura sub: %u", no);
		return;
	}
	struct vm_pointer saved_ip = vm.ip;
	vm.ip = nonomura_subs[no];
	game->vm.exec();
	if (vm_restart_pending)
		return;
	vm.ip = saved_ip;
}

void vm_install_nonomura_ops(struct game *g)
{
	if (!g)
		return;
	memset(g->expr_op, 0, sizeof(g->expr_op));
	g->expr_op[0x80] = vm_expr_var16;
	g->expr_op[0xa0] = vm_expr_ptr16_get16;
	g->expr_op[0xc0] = vm_expr_ptr16_get8;
	g->expr_op[0xe0] = vm_expr_plus;
	g->expr_op[0xe1] = vm_expr_minus;
	g->expr_op[0xe2] = vm_expr_mul;
	g->expr_op[0xe3] = vm_expr_div;
	g->expr_op[0xe4] = vm_expr_mod;
	g->expr_op[0xe5] = vm_expr_rand;
	g->expr_op[0xe6] = vm_expr_and;
	g->expr_op[0xe7] = vm_expr_or;
	g->expr_op[0xe8] = vm_expr_bitand;
	g->expr_op[0xe9] = vm_expr_bitior;
	g->expr_op[0xea] = vm_expr_bitxor;
	g->expr_op[0xeb] = vm_expr_lt;
	g->expr_op[0xec] = vm_expr_gt;
	g->expr_op[0xed] = vm_expr_lte;
	g->expr_op[0xee] = vm_expr_gte;
	g->expr_op[0xef] = vm_expr_eq;
	g->expr_op[0xf0] = vm_expr_neq;
	g->expr_op[0xf1] = vm_expr_imm16;
	g->expr_op[0xf2] = vm_expr_imm32;
	g->expr_op[0xf3] = vm_expr_cflag;
	g->expr_op[0xf4] = NULL;
	g->expr_op[0xf5] = vm_expr_eflag;
	g->expr_op[0xf6] = vm_expr_nonomura_arg_const;
	g->expr_op[0xf7] = vm_expr_nonomura_arg_expr;
	g->expr_op[0xf8] = vm_expr_var32;
	g->expr_op[0xf9] = vm_expr_ptr32_get32;

	memset(g->stmt_op, 0, sizeof(g->stmt_op));
	g->stmt_op[0x01] = vm_stmt_txt_new_log;
	g->stmt_op[0x02] = vm_stmt_str_new_log;
	g->stmt_op[0x03] = vm_stmt_set_flag_const16;
	g->stmt_op[0x04] = vm_stmt_set_var16_const8;
	g->stmt_op[0x05] = vm_stmt_set_flag_expr;
	g->stmt_op[0x06] = vm_stmt_ptr16_set8;
	g->stmt_op[0x07] = vm_stmt_ptr16_set16;
	g->stmt_op[0x08] = vm_stmt_ptr32_set32;
	g->stmt_op[0x09] = vm_stmt_nonomura_set_arg_const;
	g->stmt_op[0x0a] = vm_stmt_nonomura_set_arg_expr;
	g->stmt_op[0x0b] = vm_stmt_jz;
	g->stmt_op[0x0c] = vm_stmt_jmp;
	g->stmt_op[0x0d] = vm_stmt_sys;
	g->stmt_op[0x0e] = vm_stmt_mesjmp;
	g->stmt_op[0x0f] = vm_stmt_mescall;
	g->stmt_op[0x10] = vm_stmt_defmenu;
	g->stmt_op[0x11] = vm_stmt_call;
	g->stmt_op[0x12] = vm_stmt_util;
	g->stmt_op[0x13] = vm_stmt_line;
	g->stmt_op[0x14] = vm_stmt_defproc;
	g->stmt_op[0x15] = vm_stmt_nonomura_menuexec;
	g->stmt_op[0x16] = vm_stmt_set_var32_const8;
	g->stmt_op[0x17] = vm_stmt_nonomura_skip_u32;
	g->stmt_op[0x18] = vm_stmt_nonomura_skip_expr;
	g->stmt_op[0x19] = vm_stmt_nonomura_noop;
	g->stmt_op[0x1a] = vm_stmt_nonomura_noop;
	g->stmt_op[0x1b] = vm_stmt_nonomura_skip_params;
	g->stmt_op[0x1c] = vm_stmt_nonomura_defsub;
	g->stmt_op[0x1d] = vm_stmt_nonomura_callsub;
	g->stmt_op[0x1f] = vm_stmt_nonomura_skip_u32;
}
