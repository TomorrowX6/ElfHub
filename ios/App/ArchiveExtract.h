#ifndef ELFHUB_ARCHIVE_EXTRACT_H
#define ELFHUB_ARCHIVE_EXTRACT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    ELFHUB_ARCHIVE_ERR_GENERIC = -1,
    ELFHUB_ARCHIVE_ERR_PASSWORD_REQUIRED = -2,
    ELFHUB_ARCHIVE_ERR_NO_SPACE = -3,
    ELFHUB_ARCHIVE_ERR_CANCELLED = -4
};

/*
 * Entry callback receives raw entry name bytes (UTF-8 if the archive supplies UTF-8,
 * otherwise raw legacy bytes such as Shift-JIS or GBK) for Swift CJK decoding and
 * destination path validation.
 *
 * Return values:
 *   1  -> extract entry to *out_path (malloc-owned UTF-8 path; freed by extractor)
 *   0  -> skip entry
 *  -1  -> cancel extraction
 */
typedef int (*ElfArchiveEntryCallback)(
    void *context,
    const unsigned char *raw_name,
    size_t raw_name_len,
    int is_dir,
    int64_t declared_size,
    char **out_path);

/* Progress callback returns nonzero to continue, 0 to cancel. */
typedef int (*ElfArchiveProgressCallback)(void *context, int64_t extracted_bytes);

/*
 * Optional dynamic passphrase callback invoked by libarchive if an archive requires
 * a password. Return a pointer valid for the duration of extraction (or NULL).
 */
typedef const char *(*ElfArchivePasswordCallback)(void *context);

/*
 * Streaming extraction via libarchive (ZIP, 7z, RAR, RAR5, TAR + filters).
 * Returns extracted file count (>= 0) on success, or negative ELFHUB_ARCHIVE_ERR_*.
 */
int elfhub_extract_archive_fd(
    int fd,
    const char *destination_root,
    const char *password,
    void *context,
    ElfArchiveEntryCallback on_entry,
    ElfArchiveProgressCallback on_progress,
    ElfArchivePasswordCallback on_password,
    char *error,
    size_t error_size);

/* Decode legacy bytes (e.g. SHIFT_JIS / GBK) into malloc-owned UTF-8, replacing invalid bytes with U+FFFD. */
char *elfhub_decode_legacy_text(const unsigned char *bytes, size_t size, const char *encoding);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_ARCHIVE_EXTRACT_H */
