#ifndef ELFHUB_LOCAL_IMPORT_H
#define ELFHUB_LOCAL_IMPORT_H

#include "model.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { IMPORT_DEPTH = 16 };

typedef enum {
    IMPORT_KIND_NONE = 0,
    IMPORT_KIND_FOLDER,
    IMPORT_KIND_ARCHIVE,
    IMPORT_KIND_ISO,
} ImportSourceKind;

typedef struct {
    bool (*progress)(void *ctx, const char *detail, uint64_t done, uint64_t total);
    bool (*cancelled)(void *ctx);
    void *ctx;
} ImportCallbacks;

typedef struct {
    HubGame game;
    char error[256];
} ImportResult;

/* Shared low-level helpers used by import_zip.c, import_iso.c, and local_import.c */
uint16_t import_le16(const unsigned char *p);
uint32_t import_le32(const unsigned char *p);
bool import_seek(FILE *file, uint64_t offset);
bool import_leaf(const char *name);
bool import_skip(const char *name, bool is_dir);
bool import_path(char out[HUB_PATH_SIZE], const char *base, const char *rel);
bool import_mkdir(const char *path);
bool import_update(const ImportCallbacks *cb, const char *detail, uint64_t done, uint64_t total);

/* Format classifiers & extractors */
ImportSourceKind local_import_classify(const char *path);
bool import_sanitize_archive_path(const char *raw, char out[HUB_PATH_SIZE]);
bool import_archive_extract(const char *archive_path, const char *dest_dir, const ImportCallbacks *cb);
bool import_iso(const char *iso_path, const char *dest_dir, const ImportCallbacks *cb);

/* High-level local import (folder, .zip/.7z/.rar/.tar, or .iso/.mdf) -> auto AI5/AI6 detect + atomic install */
bool local_import_install(const char *root, const char *source_path,
                          const ImportCallbacks *cb, ImportResult *out);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_LOCAL_IMPORT_H */
