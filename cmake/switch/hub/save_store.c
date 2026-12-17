#include "save_store.h"
#include "fs_util.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static void stats_rec(const char *dir, unsigned depth, size_t *files, uint64_t *bytes)
{
    if (depth > 16)
        return;
    DIR *d = opendir(dir);
    if (!d)
        return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, ".."))
            continue;
        char full[HUB_PATH_SIZE];
        int n = snprintf(full, sizeof(full), "%s/%s", dir, ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(full))
            continue;
        struct stat st;
        if (lstat(full, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            stats_rec(full, depth + 1, files, bytes);
        } else if (S_ISREG(st.st_mode)) {
            (*files)++;
            if (st.st_size > 0)
                *bytes += (uint64_t)st.st_size;
        }
    }
    closedir(d);
}

bool save_store_stats(const char *save_dir, size_t *out_files, uint64_t *out_bytes)
{
    size_t files = 0;
    uint64_t bytes = 0;
    if (save_dir && *save_dir)
        stats_rec(save_dir, 0, &files, &bytes);
    if (out_files) *out_files = files;
    if (out_bytes) *out_bytes = bytes;
    return true;
}

static bool backup_root_dir(const char *root, const HubGame *game, char out[HUB_PATH_SIZE])
{
    if (!root || !game || (unsigned)game->engine >= HUB_ENGINE_COUNT)
        return false;
    int n = snprintf(out, HUB_PATH_SIZE, "%s/backups/%s/%s",
                     root, hub_engines[game->engine].id, game->name);
    return n > 0 && (size_t)n < HUB_PATH_SIZE;
}

bool save_store_backup_create(const char *root, const HubGame *game, char out_name[128])
{
    char save_dir[HUB_PATH_SIZE], broot[HUB_PATH_SIZE], dst[HUB_PATH_SIZE];
    if (!hub_game_save_path(root, game, save_dir) || !backup_root_dir(root, game, broot))
        return false;
    struct stat st;
    if (stat(save_dir, &st) != 0 || !S_ISDIR(st.st_mode))
        return false;
    if (!hub_mkdir_p(broot))
        return false;

    time_t now = time(NULL);
    struct tm utc;
    char stamp[32];
    if (!gmtime_r(&now, &utc) || !strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &utc))
        snprintf(stamp, sizeof(stamp), "backup");

    for (unsigned seq = 0; seq < 100; ++seq) {
        char name[128];
        if (seq == 0)
            snprintf(name, sizeof(name), "%s", stamp);
        else
            snprintf(name, sizeof(name), "%s-%02u", stamp, seq);
        int n = snprintf(dst, sizeof(dst), "%s/%s", broot, name);
        if (n <= 0 || (size_t)n >= sizeof(dst))
            return false;
        if (stat(dst, &st) == 0)
            continue;
        if (hub_copy_dir(save_dir, dst) != 0)
            return false;
        if (out_name)
            snprintf(out_name, 128, "%s", name);
        return true;
    }
    return false;
}

static int cmp_backup_desc(const void *a, const void *b)
{
    const SaveBackupEntry *ea = a, *eb = b;
    return strcmp(eb->name, ea->name);
}

bool save_store_backup_list(const char *root, const HubGame *game, SaveBackupList *out)
{
    if (!out)
        return false;
    memset(out, 0, sizeof(*out));
    char broot[HUB_PATH_SIZE];
    if (!backup_root_dir(root, game, broot))
        return false;
    DIR *dir = opendir(broot);
    if (!dir)
        return errno == ENOENT;
    size_t cap = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.')
            continue;
        char full[HUB_PATH_SIZE];
        int n = snprintf(full, sizeof(full), "%s/%s", broot, ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(full))
            continue;
        struct stat st;
        if (stat(full, &st) != 0 || !S_ISDIR(st.st_mode))
            continue;
        if (out->count == cap) {
            size_t next = cap ? cap * 2 : 8;
            SaveBackupEntry *grown = realloc(out->items, next * sizeof(*grown));
            if (!grown)
                break;
            out->items = grown;
            cap = next;
        }
        SaveBackupEntry *e = &out->items[out->count++];
        memset(e, 0, sizeof(*e));
        snprintf(e->name, sizeof(e->name), "%.*s", (int)(sizeof(e->name) - 1), ent->d_name);
        snprintf(e->path, sizeof(e->path), "%s", full);
        save_store_stats(full, &e->file_count, &e->bytes);
    }
    closedir(dir);
    if (out->count > 1)
        qsort(out->items, out->count, sizeof(*out->items), cmp_backup_desc);
    return true;
}

void save_store_backup_list_free(SaveBackupList *list)
{
    if (!list)
        return;
    free(list->items);
    list->items = NULL;
    list->count = 0;
}

static bool transactional_replace_saves(const char *root, const HubGame *game, const char *src_dir)
{
    char save_dir[HUB_PATH_SIZE], saves_parent[HUB_PATH_SIZE];
    if (!hub_game_save_path(root, game, save_dir))
        return false;
    int pn = snprintf(saves_parent, sizeof(saves_parent), "%s/%s/saves",
                      root, hub_engines[game->engine].id);
    if (pn <= 0 || (size_t)pn >= sizeof(saves_parent) || !hub_mkdir_p(saves_parent))
        return false;
    if (!hub_save_recover(save_dir))
        return false;

    char stage[HUB_PATH_SIZE], next_dir[HUB_PATH_SIZE];
    bool created_stage = false;
    for (unsigned i = 0; i < 1000; ++i) {
        int sn = snprintf(stage, sizeof(stage), "%s/.save-stage-%04u", saves_parent, i);
        if (sn <= 0 || (size_t)sn >= sizeof(stage))
            return false;
        if (mkdir(stage, 0777) == 0) {
            created_stage = true;
            break;
        }
        if (errno != EEXIST)
            return false;
    }
    if (!created_stage)
        return false;

    int nn = snprintf(next_dir, sizeof(next_dir), "%s/next", stage);
    if (nn <= 0 || (size_t)nn >= sizeof(next_dir) || hub_copy_dir(src_dir, next_dir) != 0) {
        hub_remove_tree(stage);
        return false;
    }

    struct stat st;
    bool existed = (lstat(save_dir, &st) == 0 && S_ISDIR(st.st_mode));
    bool pending = false;
    bool ok = hub_save_publish(stage, save_dir, existed, &pending);
    if (!pending)
        hub_remove_tree(stage);
    return ok;
}

bool save_store_backup_restore(const char *root, const HubGame *game, const char *backup_name)
{
    if (!backup_name || !*backup_name || strchr(backup_name, '/') || backup_name[0] == '.')
        return false;
    char broot[HUB_PATH_SIZE], src[HUB_PATH_SIZE];
    if (!backup_root_dir(root, game, broot))
        return false;
    int n = snprintf(src, sizeof(src), "%s/%s", broot, backup_name);
    if (n <= 0 || (size_t)n >= sizeof(src))
        return false;
    struct stat st;
    if (stat(src, &st) != 0 || !S_ISDIR(st.st_mode))
        return false;
    return transactional_replace_saves(root, game, src);
}

bool save_store_backup_delete(const char *root, const HubGame *game, const char *backup_name)
{
    if (!backup_name || !*backup_name || strchr(backup_name, '/') || backup_name[0] == '.')
        return false;
    char broot[HUB_PATH_SIZE], target[HUB_PATH_SIZE];
    if (!backup_root_dir(root, game, broot))
        return false;
    int n = snprintf(target, sizeof(target), "%s/%s", broot, backup_name);
    if (n <= 0 || (size_t)n >= sizeof(target))
        return false;
    return hub_remove_tree(target);
}

bool save_store_export_dir(const char *root, const HubGame *game, const char *export_root,
                           char out_path[HUB_PATH_SIZE])
{
    char save_dir[HUB_PATH_SIZE], dst[HUB_PATH_SIZE];
    if (!hub_game_save_path(root, game, save_dir) || !export_root || !hub_mkdir_p(export_root))
        return false;
    struct stat st;
    if (stat(save_dir, &st) != 0 || !S_ISDIR(st.st_mode))
        return false;
    int n = snprintf(dst, sizeof(dst), "%s/%s_%s", export_root, hub_engines[game->engine].id, game->name);
    if (n <= 0 || (size_t)n >= sizeof(dst))
        return false;
    hub_remove_tree(dst);
    if (hub_copy_dir(save_dir, dst) != 0)
        return false;
    if (out_path)
        snprintf(out_path, HUB_PATH_SIZE, "%s", dst);
    return true;
}

bool save_store_import_dir(const char *root, const HubGame *game, const char *source_dir)
{
    struct stat st;
    if (!source_dir || stat(source_dir, &st) != 0 || !S_ISDIR(st.st_mode))
        return false;
    return transactional_replace_saves(root, game, source_dir);
}
