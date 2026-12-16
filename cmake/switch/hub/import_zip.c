#include "local_import.h"
#include "fs_util.h"
#include "install_transaction.h"

#include <archive.h>
#include <archive_entry.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static bool is_valid_utf8(const unsigned char *s)
{
    while (*s) {
        if (*s < 0x80) {
            ++s;
        } else if ((*s & 0xE0) == 0xC0) {
            if ((s[1] & 0xC0) != 0x80) return false;
            unsigned cp = ((unsigned)(s[0] & 0x1F) << 6) | (unsigned)(s[1] & 0x3F);
            if (cp < 0x80) return false;
            s += 2;
        } else if ((*s & 0xF0) == 0xE0) {
            if ((s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80) return false;
            unsigned cp = ((unsigned)(s[0] & 0x0F) << 12) | ((unsigned)(s[1] & 0x3F) << 6) | (unsigned)(s[2] & 0x3F);
            if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
            s += 3;
        } else if ((*s & 0xF8) == 0xF0) {
            if ((s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80 || (s[3] & 0xC0) != 0x80) return false;
            unsigned cp = ((unsigned)(s[0] & 0x07) << 18) | ((unsigned)(s[1] & 0x3F) << 12) |
                          ((unsigned)(s[2] & 0x3F) << 6) | (unsigned)(s[3] & 0x3F);
            if (cp < 0x10000 || cp > 0x10FFFF) return false;
            s += 4;
        } else {
            return false;
        }
    }
    return true;
}

/* Normalize archive entry path to safe UTF-8 relative path (strips leading ./ and / and converts \). */
static bool sanitize_archive_path(const char *raw, char out[HUB_PATH_SIZE])
{
    if (!raw || !*raw)
        return false;
    char tmp[HUB_PATH_SIZE];
    size_t len = strlen(raw);
    if (len >= sizeof(tmp))
        return false;
    if (is_valid_utf8((const unsigned char *)raw)) {
        memcpy(tmp, raw, len + 1);
    } else {
        /* Fallback for legacy non-UTF-8 Shift-JIS/GBK ZIP headers: hex-escape high bytes safely
         * so filesystem writes on FAT32/Switch never fail with EILSEQ. */
        static const char hex[] = "0123456789ABCDEF";
        size_t o = 0;
        for (size_t i = 0; i < len && o + 4 < sizeof(tmp); ++i) {
            unsigned char b = (unsigned char)raw[i];
            if (b < 0x80) {
                tmp[o++] = (char)b;
            } else {
                tmp[o++] = '_';
                tmp[o++] = hex[b >> 4];
                tmp[o++] = hex[b & 0xF];
            }
        }
        tmp[o] = '\0';
    }

    for (char *p = tmp; *p; ++p)
        if (*p == '\\')
            *p = '/';

    const char *start = tmp;
    while (*start == '/' || (start[0] == '.' && start[1] == '/'))
        start += (*start == '/') ? 1 : 2;

    size_t slen = strlen(start);
    while (slen > 0 && start[slen - 1] == '/')
        --slen;
    if (slen == 0 || slen >= HUB_PATH_SIZE)
        return false;
    memcpy(out, start, slen);
    out[slen] = '\0';

    /* Reject macOS resource forks / hidden junk and path traversal */
    const char *slash = strchr(out, '/');
    char first_seg[128];
    size_t flen = slash ? (size_t)(slash - out) : slen;
    if (flen < sizeof(first_seg)) {
        memcpy(first_seg, out, flen);
        first_seg[flen] = '\0';
        if (import_skip(first_seg, slash != NULL))
            return false;
    }
    return hub_install_relative_path(out);
}

static bool ensure_parent_dirs(const char *file_path)
{
    char dir[HUB_PATH_SIZE];
    snprintf(dir, sizeof(dir), "%s", file_path);
    char *slash = strrchr(dir, '/');
    if (!slash)
        return true;
    *slash = '\0';
    return hub_mkdir_p(dir);
}

bool import_archive_extract(const char *archive_path, const char *dest_dir, const ImportCallbacks *cb)
{
    if (!archive_path || !dest_dir || !hub_mkdir_p(dest_dir))
        return false;

    struct stat st;
    uint64_t archive_bytes = (stat(archive_path, &st) == 0 && st.st_size > 0) ? (uint64_t)st.st_size : 0;

    struct archive *a = archive_read_new();
    if (!a)
        return false;
    archive_read_support_filter_all(a);
    archive_read_support_format_all(a);

    if (archive_read_open_filename(a, archive_path, 65536) != ARCHIVE_OK) {
        archive_read_free(a);
        return false;
    }

    bool ok = true;
    struct archive_entry *entry = NULL;
    unsigned char *buf = malloc(65536);
    if (!buf) {
        archive_read_free(a);
        return false;
    }

    for (;;) {
        int r = archive_read_next_header(a, &entry);
        if (r == ARCHIVE_EOF)
            break;
        if (r != ARCHIVE_OK && r != ARCHIVE_WARN) {
            ok = false;
            break;
        }
        const char *raw_name = archive_entry_pathname_utf8(entry);
        if (!raw_name || !*raw_name)
            raw_name = archive_entry_pathname(entry);

        char rel[HUB_PATH_SIZE];
        if (!sanitize_archive_path(raw_name, rel))
            continue;

        char full[HUB_PATH_SIZE];
        if (!import_path(full, dest_dir, rel)) {
            ok = false;
            break;
        }

        mode_t ftype = archive_entry_filetype(entry);
        if (ftype == AE_IFDIR) {
            if (!hub_mkdir_p(full)) {
                ok = false;
                break;
            }
            continue;
        }
        if (ftype != AE_IFREG)
            continue;

        if (!ensure_parent_dirs(full)) {
            ok = false;
            break;
        }
        FILE *out = fopen(full, "wb");
        if (!out) {
            ok = false;
            break;
        }
        for (;;) {
            la_ssize_t n = archive_read_data(a, buf, 65536);
            if (n < 0) {
                ok = false;
                break;
            }
            if (n == 0)
                break;
            if (fwrite(buf, 1, (size_t)n, out) != (size_t)n) {
                ok = false;
                break;
            }
            if (!import_update(cb, rel, (uint64_t)archive_filter_bytes(a, -1), archive_bytes)) {
                ok = false;
                break;
            }
        }
        if (fclose(out) != 0)
            ok = false;
        if (!ok)
            break;
    }

    free(buf);
    archive_read_close(a);
    archive_read_free(a);
    return ok;
}
