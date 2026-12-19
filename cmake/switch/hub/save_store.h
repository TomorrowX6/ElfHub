#ifndef ELFHUB_SAVE_STORE_H
#define ELFHUB_SAVE_STORE_H

#include "model.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char name[128];
    char path[HUB_PATH_SIZE];
    uint64_t bytes;
    size_t file_count;
} SaveBackupEntry;

typedef struct {
    SaveBackupEntry *items;
    size_t count;
} SaveBackupList;

bool save_store_stats(const char *save_dir, size_t *out_files, uint64_t *out_bytes);
bool save_store_backup_create(const char *root, const HubGame *game, char out_name[128]);
bool save_store_backup_list(const char *root, const HubGame *game, SaveBackupList *out);
void save_store_backup_list_free(SaveBackupList *list);
bool save_store_backup_restore(const char *root, const HubGame *game, const char *backup_name);
bool save_store_backup_delete(const char *root, const HubGame *game, const char *backup_name);
bool save_store_export_dir(const char *root, const HubGame *game, const char *export_root, char out_path[HUB_PATH_SIZE]);
bool save_store_import_dir(const char *root, const HubGame *game, const char *source_dir);
bool save_store_export_zip(const char *root, const HubGame *game, const char *export_root, char out_path[HUB_PATH_SIZE]);
bool save_store_import_zip(const char *root, const HubGame *game, const char *zip_path);
bool save_store_find_import_zip(const char *export_root, const HubGame *game, char out_path[HUB_PATH_SIZE]);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_SAVE_STORE_H */
