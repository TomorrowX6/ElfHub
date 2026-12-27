#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#ifdef __APPLE__
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#endif

#include "ArchiveExtract.h"

#include <archive.h>
#include <archive_entry.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <iconv.h>
#include <limits.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#define ELFHUB_WBUF_SIZE (256 * 1024)
#define ELFHUB_PROGRESS_BYTES (512 * 1024)
#define ELFHUB_PROGRESS_MS 150
#define ELFHUB_MIN_FREE_RESERVE (64ULL * 1024ULL * 1024ULL)

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static int contains_ci(const char *haystack, const char *needle)
{
    if (!haystack || !needle || !*needle) {
        return 0;
    }
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == nlen) {
            return 1;
        }
    }
    return 0;
}

static int is_passphrase_error(const char *msg)
{
    return contains_ci(msg, "passphrase") || contains_ci(msg, "password") ||
           contains_ci(msg, "encrypted") || contains_ci(msg, "incorrect");
}

static int write_all_fd(int fd, const void *buf, size_t len)
{
    const char *p = (const char *)buf;
    size_t remaining = len;
    while (remaining > 0) {
        ssize_t n = write(fd, p, remaining);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            return -1;
        }
        if (n == 0) {
            errno = EIO;
            return -1;
        }
        p += n;
        remaining -= (size_t)n;
    }
    return 0;
}

static int is_zip_format(struct archive *a)
{
#if defined(ARCHIVE_FORMAT_ZIP) && defined(ARCHIVE_FORMAT_BASE_MASK)
    return (archive_format(a) & ARCHIVE_FORMAT_BASE_MASK) == ARCHIVE_FORMAT_ZIP;
#else
    (void)a;
    return 0;
#endif
}

static int resolve_path_within_root(const char *root_real, const char *candidate_path,
                                    char *resolved_out, size_t out_cap)
{
    if (!root_real || !root_real[0] || !candidate_path || candidate_path[0] != '/' ||
        !resolved_out || out_cap == 0) {
        return 0;
    }

    /* Split candidate_path into parent directory and leaf filename */
    const char *slash = strrchr(candidate_path, '/');
    if (!slash) {
        return 0;
    }
    const char *leaf = slash + 1;
    if (!leaf[0] || strcmp(leaf, ".") == 0 || strcmp(leaf, "..") == 0) {
        return 0;
    }

    char parent_buf[PATH_MAX];
    size_t parent_len = (size_t)(slash - candidate_path);
    if (parent_len == 0) {
        parent_buf[0] = '/';
        parent_buf[1] = '\0';
    } else {
        if (parent_len >= sizeof(parent_buf)) {
            return 0;
        }
        memcpy(parent_buf, candidate_path, parent_len);
        parent_buf[parent_len] = '\0';
    }

    /* Canonicalize the existing parent directory so /var vs /private/var symlink
     * aliases match root_real while any symlink inside root_real that escapes
     * outside root_real is cleanly caught and rejected. */
    char parent_real[PATH_MAX];
    if (!realpath(parent_buf, parent_real)) {
        return 0;
    }

    size_t rlen = strlen(root_real);
    if (strncmp(parent_real, root_real, rlen) != 0) {
        return 0;
    }
    if (parent_real[rlen] != '/' && parent_real[rlen] != '\0') {
        return 0;
    }

    int written;
    if (strcmp(parent_real, "/") == 0) {
        written = snprintf(resolved_out, out_cap, "/%s", leaf);
    } else {
        written = snprintf(resolved_out, out_cap, "%s/%s", parent_real, leaf);
    }
    if (written < 0 || (size_t)written >= out_cap) {
        return 0;
    }
    return 1;
}

static int skip_entry_data(
    struct archive *a,
    ElfArchiveProgressCallback on_progress,
    void *context,
    int64_t total,
    uint64_t *last_progress_ms,
    int *cancelled)
{
    if (is_zip_format(a)) {
        int r = archive_read_data_skip(a);
        return r < ARCHIVE_WARN ? -1 : 0;
    }
    int64_t skipped = 0;
    for (;;) {
        const void *block = NULL;
        size_t length = 0;
        la_int64_t offset = 0;
        int r = archive_read_data_block(a, &block, &length, &offset);
        if (r == ARCHIVE_EOF) {
            return 0;
        }
        if (r < ARCHIVE_WARN) {
            return -1;
        }
        skipped += (int64_t)length;
        uint64_t now_ms = monotonic_ms();
        if (on_progress && (skipped >= ELFHUB_PROGRESS_BYTES ||
                            (now_ms >= *last_progress_ms && now_ms - *last_progress_ms >= ELFHUB_PROGRESS_MS))) {
            *last_progress_ms = now_ms;
            skipped = 0;
            if (!on_progress(context, total)) {
                *cancelled = 1;
                return -1;
            }
        }
    }
}

struct password_bridge {
    ElfArchivePasswordCallback callback;
    void *context;
};

static const char *libarchive_passphrase_cb(struct archive *a, void *client_data)
{
    (void)a;
    struct password_bridge *bridge = (struct password_bridge *)client_data;
    if (!bridge || !bridge->callback) {
        return NULL;
    }
    return bridge->callback(bridge->context);
}

char *elfhub_decode_legacy_text(const unsigned char *bytes, size_t size, const char *encoding)
{
    if (!bytes || !encoding || size > (SIZE_MAX - 1) / 4) {
        return NULL;
    }
    iconv_t converter = iconv_open("UTF-8", encoding);
    if (converter == (iconv_t)-1) {
        return NULL;
    }
    size_t capacity = size * 4;
    size_t remaining = size;
    size_t room = capacity;
    char *result = (char *)malloc(capacity + 1);
    if (!result) {
        iconv_close(converter);
        return NULL;
    }
    char *input = (char *)bytes;
    char *output = result;
    while (remaining > 0) {
        if (iconv(converter, &input, &remaining, &output, &room) != (size_t)-1) {
            break;
        }
        if (errno != EILSEQ && errno != EINVAL) {
            free(result);
            iconv_close(converter);
            return NULL;
        }
        if (room < 3) {
            break;
        }
        memcpy(output, "\xEF\xBF\xBD", 3);
        output += 3;
        room -= 3;
        input++;
        remaining--;
        iconv(converter, NULL, NULL, NULL, NULL);
    }
    *output = '\0';
    iconv_close(converter);
    return result;
}

int elfhub_extract_archive_fd(
    int fd,
    const char *destination_root,
    const char *password,
    void *context,
    ElfArchiveEntryCallback on_entry,
    ElfArchiveProgressCallback on_progress,
    ElfArchivePasswordCallback on_password,
    char *error,
    size_t error_size)
{
    if (fd < 0 || !destination_root || !on_entry) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "Invalid extraction arguments");
        }
        return ELFHUB_ARCHIVE_ERR_GENERIC;
    }

    char root_real[PATH_MAX];
    if (!realpath(destination_root, root_real)) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "Cannot resolve extraction root: %s", strerror(errno));
        }
        return ELFHUB_ARCHIVE_ERR_GENERIC;
    }

    struct statvfs fs;
    uint64_t budget_bytes = UINT64_MAX;
    if (statvfs(root_real, &fs) == 0) {
        uint64_t blocks = (uint64_t)fs.f_bavail;
        uint64_t bsize = (uint64_t)(fs.f_frsize ? fs.f_frsize : fs.f_bsize);
        uint64_t avail = (bsize > 0 && blocks > UINT64_MAX / bsize) ? UINT64_MAX : blocks * bsize;
        budget_bytes = avail > ELFHUB_MIN_FREE_RESERVE ? avail - ELFHUB_MIN_FREE_RESERVE : 0;
    }

    locale_t utf8_locale = newlocale(LC_CTYPE_MASK, "UTF-8", (locale_t)0);
    if (!utf8_locale) utf8_locale = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
    if (!utf8_locale) utf8_locale = newlocale(LC_CTYPE_MASK, "en_US.UTF-8", (locale_t)0);
    locale_t prev_locale = utf8_locale ? uselocale(utf8_locale) : (locale_t)0;

    struct archive *a = archive_read_new();
    char *wbuf = (char *)malloc(ELFHUB_WBUF_SIZE);
    char *path = NULL;
    int out_fd = -1;
    int result = ELFHUB_ARCHIVE_ERR_GENERIC;
    int extracted_files = 0;
    int cancelled = 0;
    int64_t total_written = 0;
    int64_t last_progress_bytes = 0;
    uint64_t last_progress_ms = monotonic_ms();
    const char *failure = NULL;
    char err_buf[512];
    err_buf[0] = '\0';
    struct password_bridge pw_bridge = { on_password, context };

    if (!a || !wbuf) {
        failure = "Out of memory";
        goto done;
    }

    archive_read_support_filter_all(a);
    archive_read_support_format_zip(a);
    archive_read_support_format_7zip(a);
    archive_read_support_format_rar(a);
    archive_read_support_format_rar5(a);
    archive_read_support_format_tar(a);

    if (password && password[0]) {
        archive_read_add_passphrase(a, password);
    }
    if (on_password) {
        archive_read_set_passphrase_callback(a, &pw_bridge, libarchive_passphrase_cb);
    }

    if (lseek(fd, 0, SEEK_SET) < 0) {
        failure = strerror(errno);
        goto done;
    }
    if (archive_read_open_fd(a, fd, ELFHUB_WBUF_SIZE) != ARCHIVE_OK) {
        goto archive_error;
    }

    for (;;) {
        struct archive_entry *entry = NULL;
        int r = archive_read_next_header(a, &entry);
        if (r == ARCHIVE_EOF) {
            break;
        }
        if (r < ARCHIVE_WARN) {
            goto archive_error;
        }

        mode_t ftype = archive_entry_filetype(entry);
        if ((ftype != AE_IFREG && ftype != AE_IFDIR && ftype != 0) ||
            archive_entry_symlink(entry) != NULL ||
            archive_entry_hardlink(entry) != NULL) {
            if (skip_entry_data(a, on_progress, context, total_written, &last_progress_ms, &cancelled) < 0) {
                if (cancelled) {
                    result = ELFHUB_ARCHIVE_ERR_CANCELLED;
                    failure = "Extraction cancelled";
                    goto done;
                }
                goto archive_error;
            }
            continue;
        }

        const char *raw = archive_entry_pathname_utf8(entry);
        if (!raw || !raw[0]) {
            raw = archive_entry_pathname(entry);
        }
        if (!raw || !raw[0]) {
            if (skip_entry_data(a, on_progress, context, total_written, &last_progress_ms, &cancelled) < 0) {
                if (cancelled) {
                    result = ELFHUB_ARCHIVE_ERR_CANCELLED;
                    failure = "Extraction cancelled";
                    goto done;
                }
                goto archive_error;
            }
            continue;
        }

        size_t raw_len = strlen(raw);
        int is_dir = (ftype == AE_IFDIR ||
                      (ftype == 0 && raw_len > 0 && (raw[raw_len - 1] == '/' || raw[raw_len - 1] == '\\'))) ? 1 : 0;
        int64_t declared = archive_entry_size_is_set(entry) ? (int64_t)archive_entry_size(entry) : -1;
        if (!is_dir && declared > 0 && (uint64_t)declared > budget_bytes) {
            result = ELFHUB_ARCHIVE_ERR_NO_SPACE;
            failure = "Not enough free storage space";
            goto done;
        }

        path = NULL;
        int accepted = on_entry(context, (const unsigned char *)raw, raw_len, is_dir, declared, &path);
        if (accepted < 0) {
            free(path);
            path = NULL;
            result = ELFHUB_ARCHIVE_ERR_CANCELLED;
            failure = "Extraction cancelled";
            goto done;
        }
        if (accepted == 0 || !path || is_dir) {
            free(path);
            path = NULL;
            if (!is_dir) {
                if (skip_entry_data(a, on_progress, context, total_written, &last_progress_ms, &cancelled) < 0) {
                    if (cancelled) {
                        result = ELFHUB_ARCHIVE_ERR_CANCELLED;
                        failure = "Extraction cancelled";
                        goto done;
                    }
                    goto archive_error;
                }
            }
            continue;
        }

        char safe_path[PATH_MAX];
        if (!resolve_path_within_root(root_real, path, safe_path, sizeof(safe_path))) {
            free(path);
            path = NULL;
            failure = "Archive entry escaped destination directory";
            goto done;
        }
        char *resolved_copy = strdup(safe_path);
        if (!resolved_copy) {
            free(path);
            path = NULL;
            failure = "Out of memory";
            goto done;
        }
        free(path);
        path = resolved_copy;

        if (unlink(path) < 0 && errno != ENOENT) {
            goto system_error;
        }
        out_fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644);
        if (out_fd < 0) {
            goto system_error;
        }

        la_int64_t cur_off = 0;
        size_t buffered = 0;
        uint64_t file_written = 0;
        for (;;) {
            const void *block = NULL;
            size_t length = 0;
            la_int64_t offset = 0;
            r = archive_read_data_block(a, &block, &length, &offset);
            if (r == ARCHIVE_EOF) {
                break;
            }
            if (r < ARCHIVE_WARN) {
                if (archive_entry_is_encrypted(entry)) {
                    result = ELFHUB_ARCHIVE_ERR_PASSWORD_REQUIRED;
                    failure = "Archive requires a password";
                    goto done;
                }
                goto archive_error;
            }
            if (offset < 0 || (uint64_t)offset > budget_bytes || length > budget_bytes - (uint64_t)offset) {
                result = ELFHUB_ARCHIVE_ERR_NO_SPACE;
                failure = "Not enough free storage space";
                goto done;
            }
            if (offset != cur_off) {
                if (buffered > 0) {
                    if (write_all_fd(out_fd, wbuf, buffered) < 0) {
                        goto system_error;
                    }
                    buffered = 0;
                }
                if (lseek(out_fd, (off_t)offset, SEEK_SET) < 0) {
                    goto system_error;
                }
                cur_off = offset;
            }
            if (length > 0) {
                const char *src = (const char *)block;
                size_t rem = length;
                while (rem > 0) {
                    if (buffered == 0 && rem >= ELFHUB_WBUF_SIZE) {
                        if (write_all_fd(out_fd, src, rem) < 0) {
                            goto system_error;
                        }
                        cur_off += (la_int64_t)rem;
                        total_written += (int64_t)rem;
                        src += rem;
                        rem = 0;
                    } else {
                        size_t chunk = ELFHUB_WBUF_SIZE - buffered;
                        if (chunk > rem) chunk = rem;
                        memcpy(wbuf + buffered, src, chunk);
                        buffered += chunk;
                        cur_off += (la_int64_t)chunk;
                        total_written += (int64_t)chunk;
                        src += chunk;
                        rem -= chunk;
                        if (buffered == ELFHUB_WBUF_SIZE) {
                            if (write_all_fd(out_fd, wbuf, buffered) < 0) {
                                goto system_error;
                            }
                            buffered = 0;
                        }
                    }
                }
                if ((uint64_t)cur_off > file_written) {
                    file_written = (uint64_t)cur_off;
                }
            }

            uint64_t now_ms = monotonic_ms();
            if (on_progress && (total_written - last_progress_bytes >= ELFHUB_PROGRESS_BYTES ||
                                (now_ms >= last_progress_ms && now_ms - last_progress_ms >= ELFHUB_PROGRESS_MS))) {
                last_progress_bytes = total_written;
                last_progress_ms = now_ms;
                if (!on_progress(context, total_written)) {
                    result = ELFHUB_ARCHIVE_ERR_CANCELLED;
                    failure = "Extraction cancelled";
                    goto done;
                }
            }
        }

        if (buffered > 0 && write_all_fd(out_fd, wbuf, buffered) < 0) {
            goto system_error;
        }
        if (close(out_fd) != 0) {
            out_fd = -1;
            goto system_error;
        }
        out_fd = -1;
        if (file_written <= budget_bytes) {
            budget_bytes -= file_written;
        } else {
            budget_bytes = 0;
        }
        free(path);
        path = NULL;
        extracted_files++;
    }

    if (on_progress && !on_progress(context, total_written)) {
        result = ELFHUB_ARCHIVE_ERR_CANCELLED;
        failure = "Extraction cancelled";
        goto done;
    }

    result = extracted_files;
    goto done;

archive_error: {
    const char *archive_msg = archive_error_string(a);
    if (archive_msg && archive_msg[0]) {
        snprintf(err_buf, sizeof(err_buf), "%s", archive_msg);
        failure = err_buf;
    } else {
        failure = "Corrupt or unsupported archive";
    }
    if ((archive_format(a) != 0 && archive_read_has_encrypted_entries(a) > 0) ||
        is_passphrase_error(failure)) {
        result = ELFHUB_ARCHIVE_ERR_PASSWORD_REQUIRED;
    } else {
        result = ELFHUB_ARCHIVE_ERR_GENERIC;
    }
    goto done;
}

system_error:
    if (errno == ENOSPC) {
        result = ELFHUB_ARCHIVE_ERR_NO_SPACE;
        failure = "Not enough free storage space";
    } else {
        result = ELFHUB_ARCHIVE_ERR_GENERIC;
        snprintf(err_buf, sizeof(err_buf), "%s", strerror(errno));
        failure = err_buf;
    }

done:
    if (out_fd >= 0) {
        close(out_fd);
        if (path) {
            unlink(path);
        }
    }
    free(path);
    free(wbuf);
    if (a) {
        archive_read_free(a);
    }
    if (utf8_locale) {
        uselocale(prev_locale);
        freelocale(utf8_locale);
    }
    if (result < 0 && error && error_size > 0) {
        snprintf(error, error_size, "%s", failure ? failure : "Archive extraction failed");
    }
    return result;
}
