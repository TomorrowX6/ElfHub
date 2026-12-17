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

#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <Windows.h>
#include <direct.h>
#endif

#include "nulib.h"
#include "nulib/file.h"
#include "nulib/string.h"

#ifdef _WIN32
static wchar_t *utf8_to_wchar(const char *str)
{
	int nr_wchars = MultiByteToWideChar(CP_UTF8, 0, str, -1, NULL, 0);
	wchar_t *wstr = xmalloc(nr_wchars * sizeof(wchar_t));
	MultiByteToWideChar(CP_UTF8, 0, str, -1, wstr, nr_wchars);
	return wstr;
}

static char *wchar_to_utf8(const wchar_t *wstr)
{
	int nr_chars = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, NULL, 0, NULL, NULL);
	char *str = xmalloc(nr_chars);
	WideCharToMultiByte(CP_UTF8, 0, wstr, -1, str, nr_chars, NULL, NULL);
	return str;
}

static int make_dir(const char *path, int mode)
{
	wchar_t *wpath = utf8_to_wchar(path);
	int r = _wmkdir(wpath);
	free(wpath);
	return r;
}

UDIR *opendir_utf8(const char *path)
{
	wchar_t *wpath = utf8_to_wchar(path);
	UDIR *r = _wopendir(wpath);
	free(wpath);
	return r;
}

int closedir_utf8(UDIR *dir)
{
	return _wclosedir(dir);
}

char *readdir_utf8(UDIR *dir)
{
	struct _wdirent *e = _wreaddir(dir);
	if (!e)
		return NULL;
	return wchar_to_utf8(e->d_name);
}

int stat_utf8(const char *path, ustat *st)
{
	wchar_t *wpath = utf8_to_wchar(path);
	int r = _wstat64(wpath, st);
	free(wpath);
	return r;
}

char *realpath_utf8(const char *upath)
{
	wchar_t realpath[PATH_MAX];
	wchar_t *relpath = utf8_to_wchar(upath);
	if (!_wfullpath(realpath, relpath, PATH_MAX)) {
		return NULL;
	}
	return wchar_to_utf8(realpath);
}

FILE *file_open_utf8(const char *path, const char *mode)
{
	wchar_t *wpath = utf8_to_wchar(path);
	wchar_t wmode[64];
	mbstowcs(wmode, mode, 64);

	FILE *f = _wfopen(wpath, wmode);
	free(wpath);
	return f;
}

static inline bool is_path_separator(char c)
{
	return c == '/' || c == '\\';
}

char *path_dirname(const char *path)
{
	static char buf[PATH_MAX];
	strncpy(buf, path, PATH_MAX-1);

	char *s = (isalpha(buf[0]) && buf[1] == ':') ? buf + 2 : buf;
	if (!*s)
		return ".";

	int i = strlen(s) - 1;
	if (is_path_separator(s[i])) {
		if (!i)
			return buf;
		i--;
	}
	while (!is_path_separator(s[i])) {
		if (!i) {
			strcpy(s, ".");
			return buf;
		}
		i--;
	}
	if (i && is_path_separator(s[i]))
		i--;
	s[i+1] = '\0';
	return buf;
}

char *path_basename(const char *path)
{
	if (isalpha(path[0]) && path[1] == ':')
		path += 2;
	if (!*path)
		return ".";

	static char buf[PATH_MAX];
	strncpy(buf, path, PATH_MAX-1);
	int i = strlen(buf) - 1;
	if (i && is_path_separator(buf[i]))
		buf[i--] = '\0';
	while (i && !is_path_separator(buf[i-1]))
		i--;
	return buf + i;
}

#else

#define make_dir(path, mode) mkdir(path, mode)

UDIR *opendir_utf8(const char *path)
{
	return opendir(path);
}

int closedir_utf8(UDIR *dir)
{
	return closedir(dir);
}

char *readdir_utf8(UDIR *dir)
{
	struct dirent *e = readdir(dir);
	if (!e)
		return NULL;
	return strdup(e->d_name);
}

int stat_utf8(const char *path, ustat *st)
{
	return stat(path, st);
}

char *realpath_utf8(const char *upath)
{
	return realpath(upath, NULL);
}

FILE *file_open_utf8(const char *path, const char *mode)
{
	return fopen(path, mode);
}

/* Returns length of "<dev>:" prefix (e.g. 5 for "sdmc:/foo" or "sdmc:") if path
 * starts with a Switch/libnx device specifier followed by '/' or NUL; else 0. */
static size_t switch_dev_prefix_len(const char *path)
{
	if (!path)
		return 0;
	const char *p = path;
	while (*p && *p != '/' && *p != ':') {
		if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')
				|| (*p >= '0' && *p <= '9') || *p == '_' || *p == '-'))
			return 0;
		p++;
	}
	if (p > path && *p == ':' && (p[1] == '/' || p[1] == '\0'))
		return (size_t)(p - path + 1);
	return 0;
}

static bool is_root_path(const char *path)
{
	if (!path || !*path)
		return false;
	size_t dev_len = switch_dev_prefix_len(path);
	const char *rest = path + dev_len;
	if (dev_len > 0 && (*rest == '\0' || (rest[0] == '/' && rest[1] == '\0')))
		return true;
	return rest[0] == '/' && rest[1] == '\0';
}

char *path_dirname(const char *path)
{
	static char bufs[4][PATH_MAX];
	static _Atomic unsigned buf_idx = 0;
	char *buf = bufs[atomic_fetch_add_explicit(&buf_idx, 1u, memory_order_relaxed) & 3u];
	if (!*path) {
		strcpy(buf, ".");
		return buf;
	}
	strncpy(buf, path, PATH_MAX-1);
	buf[PATH_MAX-1] = '\0';

	size_t dev_len = switch_dev_prefix_len(buf);
	char *rest = buf + dev_len;
	if (dev_len > 0) {
		if (rest[0] == '\0') {
			if (dev_len + 1 < PATH_MAX) {
				rest[0] = '/';
				rest[1] = '\0';
			}
			return buf;
		}
		size_t rlen = strlen(rest);
		while (rlen > 1 && rest[rlen - 1] == '/')
			rest[--rlen] = '\0';
		char *slash = strrchr(rest, '/');
		if (!slash || slash == rest) {
			rest[0] = '/';
			rest[1] = '\0';
			return buf;
		}
		while (slash > rest && *slash == '/')
			*slash-- = '\0';
		return buf;
	}

	size_t len = strlen(buf);
	while (len > 1 && buf[len - 1] == '/')
		buf[--len] = '\0';
	char *slash = strrchr(buf, '/');
	if (!slash) {
		strcpy(buf, ".");
		return buf;
	}
	if (slash == buf) {
		buf[1] = '\0';
		return buf;
	}
	while (slash > buf && *slash == '/')
		*slash-- = '\0';
	return buf;
}

char *path_basename(const char *path)
{
	static char bufs[4][PATH_MAX];
	static _Atomic unsigned buf_idx = 0;
	char *buf = bufs[atomic_fetch_add_explicit(&buf_idx, 1u, memory_order_relaxed) & 3u];
	if (!*path) {
		strcpy(buf, ".");
		return buf;
	}
	strncpy(buf, path, PATH_MAX-1);
	buf[PATH_MAX-1] = '\0';

	size_t dev_len = switch_dev_prefix_len(buf);
	char *rest = buf + dev_len;
	if (dev_len > 0 && rest[0] == '\0') {
		strcpy(buf, "/");
		return buf;
	}
	size_t rlen = strlen(rest);
	while (rlen > 1 && rest[rlen - 1] == '/')
		rest[--rlen] = '\0';
	if (rlen == 1 && rest[0] == '/')
		return rest;
	char *slash = strrchr(rest, '/');
	return slash ? slash + 1 : rest;
}
#endif

void *file_read(const char *path, size_t *len_out)
{
	long len;
	FILE *fp = NULL;
	uint8_t *buf = NULL;

	ustat s;
	if (stat_utf8(path, &s) < 0) {
		WARNING("stat_utf8: %s", strerror(errno));
		goto error;
	}
	if (!S_ISREG(s.st_mode)) {
		WARNING("'%s' is not a regular file", path);
		goto error;
	}
	if (!(fp = file_open_utf8(path, "rb"))) {
		WARNING("file_open_utf8: %s", strerror(errno));
		goto error;
	}

	if (fseek(fp, 0, SEEK_END) < 0) {
		WARNING("fseek: %s", strerror(errno));
		goto error;
	}
	if ((len = ftell(fp)) < 0) {
		WARNING("ftell: %s", strerror(errno));
		goto error;
	}
	if (fseek(fp, 0, SEEK_SET) < 0) {
		WARNING("fseek: %s", strerror(errno));
		goto error;
	}

	buf = xmalloc(len + 1);
	// codechecker_suppress [alpha.unix.Stream]
	if (len > 0 && fread(buf, len, 1, fp) != 1) {
		WARNING("fread: %s", strerror(errno));
		goto error;
	}
	if (fclose(fp))
		WARNING("fclose: %s", strerror(errno));

	if (len_out)
		*len_out = len;

	buf[len] = 0;
	return buf;
error:
	if (fp && fclose(fp))
		WARNING("fclose: %s", strerror(errno));
	free(buf);
	return NULL;
}

/* Move src over dst, replacing dst if it exists. */
static bool replace_file(const char *src, const char *dst)
{
#ifdef _WIN32
	wchar_t *wsrc = utf8_to_wchar(src);
	wchar_t *wdst = utf8_to_wchar(dst);
	bool ok = MoveFileExW(wsrc, wdst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
	free(wsrc);
	free(wdst);
	if (!ok)
		errno = EACCES;
	return ok;
#elif defined(__SWITCH__) || defined(ELFHUB_SWITCH)
	if (rename(src, dst) == 0)
		return true;
	int first_err = errno;
	/* libnx fsdev rename() fails with EEXIST when dst already exists. */
	if (!file_exists(dst)) {
		errno = first_err;
		return false;
	}
	size_t dst_len = strlen(dst);
	char *bak = malloc(dst_len + sizeof(".bak"));
	if (!bak) {
		errno = ENOMEM;
		return false;
	}
	memcpy(bak, dst, dst_len);
	memcpy(bak + dst_len, ".bak", sizeof(".bak"));
	remove(bak);
	if (rename(dst, bak) != 0) {
		int err = errno;
		free(bak);
		errno = err;
		return false;
	}
	if (rename(src, dst) == 0) {
		remove(bak);
		free(bak);
		return true;
	}
	int err = errno;
	(void)rename(bak, dst);
	free(bak);
	errno = err;
	return false;
#else
	return rename(src, dst) == 0;
#endif
}

bool file_replace(const char *src, const char *dst)
{
	return replace_file(src, dst);
}

static void remove_file(const char *path)
{
#ifdef _WIN32
	wchar_t *wpath = utf8_to_wchar(path);
	_wremove(wpath);
	free(wpath);
#else
	remove(path);
#endif
}

/*
 * Write to a file next to `path` and move it over `path` only once the whole
 * write has succeeded, so a failed write leaves the old file as it was.
 */
bool file_write(const char *path, const uint8_t *data, size_t data_size)
{
	size_t len = strlen(path);
	char *tmp_path = xmalloc(len + sizeof(".tmp"));
	memcpy(tmp_path, path, len);
	memcpy(tmp_path + len, ".tmp", sizeof(".tmp"));

	FILE *fp = file_open_utf8(tmp_path, "wb");
	if (!fp) {
		free(tmp_path);
		return false;
	}
	bool ok = data_size == 0 || fwrite(data, data_size, 1, fp) == 1;
	int err = ok ? 0 : errno;
	if (fclose(fp) != 0) {
		if (ok)
			err = errno;
		ok = false;
	}
	if (ok && !replace_file(tmp_path, path)) {
		err = errno;
		ok = false;
	}
	if (!ok) {
		remove_file(tmp_path);
		errno = err;
	}
	free(tmp_path);
	return ok;
}

bool file_copy(const char *src, const char *dst)
{
	size_t data_size;
	uint8_t *data = file_read(src, &data_size);
	if (!data)
		return false;
	bool r = file_write(dst, data, data_size);
	free(data);
	return r;
}

bool file_exists(const char *path)
{
#ifdef _WIN32
	wchar_t *wpath = utf8_to_wchar(path);
	bool r = _waccess(wpath, F_OK) != -1;
	free(wpath);
	return r;
#else
	return access(path, F_OK) != -1;
#endif
}

char *path_join(const char *dir, const char *base)
{
	size_t dir_len = strlen(dir);
	size_t base_len = strlen(base);
	if (!dir_len)
		return xstrdup(base);

	int need_sep = dir[dir_len-1] != '/' ? 1 : 0;
	char *path = xmalloc(dir_len + need_sep + base_len + 1);
	memcpy(path, dir, dir_len);
	if (need_sep)
		path[dir_len] = '/';
	memcpy(path + dir_len + need_sep, base, base_len+1);
	return path;
}

char *path_get_icase(const char *path)
{
	if (!*path)
		return NULL;
	if (file_exists(path))
		return xstrdup(path);

	char *dir_copy = xstrdup(path_dirname(path));
	char *base_copy = xstrdup(path_basename(path));
	if (strcmp(dir_copy, path) == 0 || strcmp(base_copy, "/") == 0) {
		free(dir_copy);
		free(base_copy);
		return NULL;
	}
	char *actual_dir = dir_copy;
	char *resolved_dir = NULL;

	DIR *d = opendir(actual_dir);
	if (!d && strcmp(dir_copy, ".") != 0 && strcmp(dir_copy, "/") != 0
#ifndef _WIN32
			&& !is_root_path(dir_copy)
#endif
			&& strcmp(dir_copy, path) != 0) {
		resolved_dir = path_get_icase(dir_copy);
		if (resolved_dir) {
			actual_dir = resolved_dir;
			d = opendir(actual_dir);
		}
	}
	if (!d) {
		free(resolved_dir);
		free(dir_copy);
		free(base_copy);
		return NULL;
	}

	struct dirent *dir;
	while ((dir = readdir(d)) != NULL) {
		if (!strcmp(dir->d_name, ".") || !strcmp(dir->d_name, "..")) {
			continue;
		}

		if (!strcasecmp(dir->d_name, base_copy)) {
			char *r = path_join(actual_dir, dir->d_name);
			closedir(d);
			free(resolved_dir);
			free(dir_copy);
			free(base_copy);
			return r;
		}
	}

	closedir(d);
	free(resolved_dir);
	free(dir_copy);
	free(base_copy);
	return NULL;
}

const char *file_extension(const char *path)
{
	const char *ext = strrchr(path, '.');
	return ext ? ext+1 : NULL;
}

/*
 * file_replace_extension("filename", "ext") -> "filename.ext"
 * file_replace_extension("filename.oth", "ext") -> "filename.ext"
 * file_replace_extension("filename.ext.oth", "ext") -> "filename.ext"
 */
string file_replace_extension(const char *file, const char *ext)
{
	size_t ext_len = strlen(ext);
	size_t file_len = strlen(file);
	const char *src_ext = strrchr(file, '.');

	if (!src_ext) {
		string dst = string_new_len(NULL, file_len + ext_len + 1);
		memcpy(dst, file, file_len);
		dst[file_len] = '.';
		memcpy(dst + file_len + 1, ext, ext_len);
		dst[file_len + ext_len + 1] = '\0';
		return dst;
	}

	size_t base_len = src_ext - file;
	string dst = string_new_len(NULL, base_len + ext_len + 2);
	memcpy(dst, file, base_len);
	dst[base_len] = '\0';

	// handle the case where stripping the extension produces a file name
	// with the correct extension
	src_ext = strrchr(dst, '.');
	if (src_ext && !strcasecmp(src_ext+1, ext)) {
		string_update_len(dst);
		return dst;
	}

	dst[base_len] = '.';
	memcpy(dst + base_len + 1, ext, ext_len);
	dst[base_len + ext_len + 1] = '\0';
	string_update_len(dst);
	return dst;
}

bool is_directory(const char *path)
{
	ustat s;
	if (stat_utf8(path, &s) < 0)
		return false;
	return S_ISDIR(s.st_mode);
}

off_t file_size(const char *path)
{
	ustat s;
	if (stat_utf8(path, &s) < 0)
		return -1;
	if (!S_ISREG(s.st_mode))
		return -1;
	return s.st_size;
}

// Adapted from http://stackoverflow.com/a/2336245/119527
int mkdir_p(const char *path)
{
	const size_t len = strlen(path);
	char _path[PATH_MAX];
	char *p;

	errno = 0;

	if (len == 0)
		return 0;

	// Copy string so its mutable
	if (len > sizeof(_path)-1) {
		errno = ENAMETOOLONG;
		return -1;
	}
	strcpy(_path, path);

	size_t start = 1;
#ifndef _WIN32
	size_t dev_len = switch_dev_prefix_len(_path);
	if (dev_len > 0) {
		if (_path[dev_len] == '\0')
			return 0;
		start = dev_len;
		while (_path[start] == '/')
			start++;
		if (_path[start] == '\0')
			return 0;
	} else
#endif
	{
		while (_path[start - 1] == '/' && _path[start] == '/')
			start++;
		if (_path[0] == '/' && _path[start] == '\0')
			return 0;
	}

	size_t cur_len = len;
	while (cur_len > start && _path[cur_len - 1] == '/')
		_path[--cur_len] = '\0';

	// Iterate the string
	for (p = _path + start; *p; p++) {
		if (*p == '/') {
			// Temporarily truncate
			*p = '\0';

			if (make_dir(_path, S_IRWXU) != 0) {
				if (errno != EEXIST) {
					ustat st;
					if (errno != EACCES && errno != EROFS && errno != EPERM
							&& !(stat_utf8(_path, &st) == 0 && S_ISDIR(st.st_mode)))
						return -1;
				}
			}

			*p = '/';
		}
	}

	if (make_dir(_path, S_IRWXU) != 0) {
		if (errno != EEXIST) {
			ustat st;
			if (!(stat_utf8(_path, &st) == 0 && S_ISDIR(st.st_mode)))
				return -1;
		}
	}

	return 0;
}
