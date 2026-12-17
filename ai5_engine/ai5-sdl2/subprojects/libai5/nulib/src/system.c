/* Copyright (C) 2019 Nunuhara Cabbage <nunuhara@haniwa.technology>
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
#include <stdio.h>
#include <string.h>

#ifdef __ANDROID__
#include <android/log.h>
#endif

#include "nulib.h"
#include "ai5_platform.h"
#include "ai5_android.h"
#ifdef ELFHUB_SWITCH
#include "elfhub_platform.h"
#endif

bool sys_silent;

void (*sys_error_handler)(const char *msg) = NULL;

void *_xmalloc(size_t size, const char *func)
{
	void *ptr = malloc(size);
	if (!ptr) {
		sys_error("*ERROR*(%s): Out of memory\n", func);
	}
	return ptr;
}

void *_xcalloc(size_t nmemb, size_t size, const char *func)
{
	void *ptr = calloc(nmemb, size);
	if (!ptr) {
		sys_error("*ERROR*(%s): Out of memory\n", func);
	}
	return ptr;
}

void *_xrealloc(void *ptr, size_t size, const char *func)
{
	ptr = realloc(ptr, size);
	if (!ptr) {
		sys_error("*ERROR*(%s): Out of memory\n", func);
	}
	return ptr;
}

char *_xstrdup(const char *in, const char *func)
{
	char *out = strdup(in);
	if (!out) {
		sys_error("*ERROR*(%s): Out of memory\n", func);
	}
	return out;
}

#ifdef AI5_EMBEDDED
static void ai5_write_crash_log(const char *msg)
{
	const char *log_path = getenv("ELFHUB_CRASH_LOG_PATH");
	if (!log_path || !log_path[0] || !msg || !msg[0])
		return;
	FILE *fp = fopen(log_path, "a");
	if (!fp)
		return;
	fprintf(fp, "[AI5WIN Fatal] %s\n", msg);
	fflush(fp);
	fclose(fp);
}
#endif

_Noreturn void sys_verror(const char *fmt, va_list ap)
{
	char msg[4096];
	{
		va_list cp;
		va_copy(cp, ap);
		(void)vsnprintf(msg, sizeof(msg), fmt, cp);
		va_end(cp);
	}
	if (sys_error_handler) {
		sys_error_handler(msg);
	}
#ifdef __ANDROID__
	__android_log_print(ANDROID_LOG_ERROR, "ElfHub-AI5", "%s", msg);
#endif
#ifdef AI5_EMBEDDED
	ai5_write_crash_log(msg);
#endif
#ifdef ELFHUB_SWITCH
	elfhub_switch_set_launch_error(msg);
#endif
	vfprintf(stderr, fmt, ap);
	sys_exit(1);
}

_Noreturn void sys_error(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	sys_verror(fmt, ap);
	va_end(ap);
}

void sys_vwarning(const char *fmt, va_list ap)
{
#ifdef __ANDROID__
	{
		va_list cp;
		va_copy(cp, ap);
		__android_log_vprint(ANDROID_LOG_WARN, "ElfHub-AI5", fmt, cp);
		va_end(cp);
	}
#endif
	vfprintf(stderr, fmt, ap);
}

void sys_warning(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	sys_vwarning(fmt, ap);
	va_end(ap);
}

void sys_vmessage(const char *fmt, va_list ap)
{
	if (sys_silent)
		return;
#ifdef __ANDROID__
	{
		va_list cp;
		va_copy(cp, ap);
		__android_log_vprint(ANDROID_LOG_INFO, "ElfHub-AI5", fmt, cp);
		va_end(cp);
	}
#endif
	vprintf(fmt, ap);
	fflush(stdout);
}

void sys_message(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	sys_vmessage(fmt, ap);
	va_end(ap);
}

_Noreturn void sys_exit(int code)
{
	if (g_ai5_exit_jmp_active) {
		g_ai5_exit_code = code;
		g_ai5_exit_jmp_active = false;
		longjmp(g_ai5_exit_jmp, 1);
	}
	exit(code);
}
