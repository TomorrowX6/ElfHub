#include "fs_util.h"
#include "local_import.h"
#include "model.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { MOD_MAX_DEPTH = 32 };

#define MOD_ADDED_FILE        ".added_files.txt"
#define MOD_ADDED_FILE_LEGACY ".added-files.txt"

typedef struct {
    char cur[HUB_PATH_SIZE];
    char rel[HUB_PATH_SIZE];
    char src[HUB_PATH_SIZE];
    char dst[HUB_PATH_SIZE];
    char bak[HUB_PATH_SIZE];
} ModPathFrame;

typedef struct {
    ModPathFrame *frames;
    unsigned char *copy_buf;
    const ImportCallbacks *cb;
    uint64_t files_done;
} ModWork;

static bool is_added_manifest_name(const char *name)
{
    return !strcmp(name, MOD_ADDED_FILE) || !strcmp(name, MOD_ADDED_FILE_LEGACY);
}

static bool copy_single_file(const char *src, const char *dst, unsigned char *buf, size_t buf_cap)
{
    char dir[HUB_PATH_SIZE];
    snprintf(dir, sizeof(dir), "%s", dst);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        if (!hub_mkdir_p(dir))
            return false;
    }

    char tmp[HUB_PATH_SIZE];
    int tn = snprintf(tmp, sizeof(tmp), "%s.modtmp", dst);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp))
        return false;

    FILE *in = fopen(src, "rb");
    if (!in)
        return false;
    FILE *out = fopen(tmp, "wb");
    bool ok = out != NULL;
    while (ok) {
        size_t n = fread(buf, 1, buf_cap, in);
        if (n > 0 && fwrite(buf, 1, n, out) != n)
            ok = false;
        if (n < buf_cap) {
            if (ferror(in)) ok = false;
            break;
        }
    }
    fclose(in);
    if (out && fclose(out) != 0)
        ok = false;
    if (!ok) {
        (void)unlink(tmp);
        return false;
    }
    return hub_atomic_replace_file(tmp, dst);
}

static bool apply_tree_rec(ModWork *work, const char *patch_root, const char *rel_prefix,
                           const char *game_dir, const char *backup_dir, FILE *added_list, unsigned depth)
{
    if (depth > MOD_MAX_DEPTH)
        return false;
    ModPathFrame *f = &work->frames[depth];
    if (rel_prefix[0]) {
        if ((size_t)snprintf(f->cur, sizeof(f->cur), "%s/%s", patch_root, rel_prefix) >= sizeof(f->cur))
            return false;
    } else {
        snprintf(f->cur, sizeof(f->cur), "%s", patch_root);
    }

    DIR *d = opendir(f->cur);
    if (!d)
        return false;
    bool ok = true;
    struct dirent *ent;
    while (ok && (ent = readdir(d)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..") || !strcmp(ent->d_name, HUB_BACKUP_DIR))
            continue;
        if (work->cb && work->cb->cancelled && work->cb->cancelled(work->cb->ctx)) {
            ok = false;
            break;
        }
        int rn = rel_prefix[0]
            ? snprintf(f->rel, sizeof(f->rel), "%s/%s", rel_prefix, ent->d_name)
            : snprintf(f->rel, sizeof(f->rel), "%s", ent->d_name);
        if (rn <= 0 || (size_t)rn >= sizeof(f->rel) ||
            (size_t)snprintf(f->src, sizeof(f->src), "%s/%s", patch_root, f->rel) >= sizeof(f->src) ||
            (size_t)snprintf(f->dst, sizeof(f->dst), "%s/%s", game_dir, f->rel) >= sizeof(f->dst) ||
            (size_t)snprintf(f->bak, sizeof(f->bak), "%s/%s", backup_dir, f->rel) >= sizeof(f->bak)) {
            ok = false;
            break;
        }
        struct stat st;
        if (lstat(f->src, &st) != 0) {
            ok = false;
            break;
        }
        if (S_ISDIR(st.st_mode)) {
            ok = apply_tree_rec(work, patch_root, f->rel, game_dir, backup_dir, added_list, depth + 1);
        } else if (S_ISREG(st.st_mode)) {
            struct stat dst_st, bak_st;
            if (lstat(f->dst, &dst_st) == 0 && S_ISREG(dst_st.st_mode)) {
                /* Back up original file once (preserve first clean copy across multiple patches) */
                if (lstat(f->bak, &bak_st) != 0) {
                    if (!copy_single_file(f->dst, f->bak, work->copy_buf, 65536)) {
                        ok = false;
                        break;
                    }
                }
            } else if (added_list) {
                fprintf(added_list, "%s\n", f->rel);
            }
            if (!copy_single_file(f->src, f->dst, work->copy_buf, 65536)) {
                ok = false;
                break;
            }
            ++work->files_done;
            if (!import_update(work->cb, f->rel, work->files_done, 0))
                ok = false;
        }
    }
    closedir(d);
    return ok;
}

bool hub_mod_apply_archive_ex(const char *game_dir, const char *patch_zip,
                              const ImportCallbacks *cb, char error[160])
{
    if (!game_dir || !patch_zip) {
        if (error) snprintf(error, 160, "Invalid patch arguments");
        return false;
    }
    char stage[HUB_PATH_SIZE], backup_dir[HUB_PATH_SIZE], added_path[HUB_PATH_SIZE];
    if ((size_t)snprintf(stage, sizeof(stage), "%s/.patch-stage", game_dir) >= sizeof(stage) ||
        (size_t)snprintf(backup_dir, sizeof(backup_dir), "%s/%s", game_dir, HUB_BACKUP_DIR) >= sizeof(backup_dir) ||
        (size_t)snprintf(added_path, sizeof(added_path), "%s/%s", backup_dir, MOD_ADDED_FILE) >= sizeof(added_path)) {
        if (error) snprintf(error, 160, "Path too long");
        return false;
    }

    hub_remove_tree(stage);
    if (!hub_mkdir_p(stage) || !import_archive_extract(patch_zip, stage, cb)) {
        hub_remove_tree(stage);
        if (error) {
            snprintf(error, 160, (cb && cb->cancelled && cb->cancelled(cb->ctx))
                         ? "Cancelled" : "Failed to extract patch archive");
        }
        return false;
    }
    if (!hub_mkdir_p(backup_dir)) {
        hub_remove_tree(stage);
        if (error) snprintf(error, 160, "Failed to create " HUB_BACKUP_DIR);
        return false;
    }

    ModWork work = {
        .frames = calloc(MOD_MAX_DEPTH + 1, sizeof(*work.frames)),
        .copy_buf = malloc(65536),
        .cb = cb,
        .files_done = 0,
    };
    if (!work.frames || !work.copy_buf) {
        free(work.frames);
        free(work.copy_buf);
        hub_remove_tree(stage);
        if (error) snprintf(error, 160, "Out of memory");
        return false;
    }

    FILE *added = fopen(added_path, "ab");
    bool ok = apply_tree_rec(&work, stage, "", game_dir, backup_dir, added, 0);
    if (added && fclose(added) != 0)
        ok = false;
    free(work.frames);
    free(work.copy_buf);
    hub_remove_tree(stage);
    if (!ok && error) {
        snprintf(error, 160, (cb && cb->cancelled && cb->cancelled(cb->ctx))
                     ? "Cancelled" : "Failed to apply patch files");
    }
    return ok;
}

bool hub_mod_apply_archive(const char *game_dir, const char *patch_zip, char error[160])
{
    return hub_mod_apply_archive_ex(game_dir, patch_zip, NULL, error);
}

static bool restore_tree_rec(ModWork *work, const char *backup_root, const char *rel_prefix,
                             const char *game_dir, unsigned depth)
{
    if (depth > MOD_MAX_DEPTH)
        return false;
    ModPathFrame *f = &work->frames[depth];
    if (rel_prefix[0]) {
        if ((size_t)snprintf(f->cur, sizeof(f->cur), "%s/%s", backup_root, rel_prefix) >= sizeof(f->cur))
            return false;
    } else {
        snprintf(f->cur, sizeof(f->cur), "%s", backup_root);
    }

    DIR *d = opendir(f->cur);
    if (!d)
        return false;
    bool ok = true;
    struct dirent *ent;
    while (ok && (ent = readdir(d)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..") || is_added_manifest_name(ent->d_name))
            continue;
        if (work->cb && work->cb->cancelled && work->cb->cancelled(work->cb->ctx)) {
            ok = false;
            break;
        }
        int rn = rel_prefix[0]
            ? snprintf(f->rel, sizeof(f->rel), "%s/%s", rel_prefix, ent->d_name)
            : snprintf(f->rel, sizeof(f->rel), "%s", ent->d_name);
        if (rn <= 0 || (size_t)rn >= sizeof(f->rel) ||
            (size_t)snprintf(f->src, sizeof(f->src), "%s/%s", backup_root, f->rel) >= sizeof(f->src) ||
            (size_t)snprintf(f->dst, sizeof(f->dst), "%s/%s", game_dir, f->rel) >= sizeof(f->dst)) {
            ok = false;
            break;
        }
        struct stat st;
        if (lstat(f->src, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            ok = restore_tree_rec(work, backup_root, f->rel, game_dir, depth + 1);
        } else if (S_ISREG(st.st_mode)) {
            ok = copy_single_file(f->src, f->dst, work->copy_buf, 65536);
            if (ok) {
                ++work->files_done;
                ok = import_update(work->cb, f->rel, work->files_done, 0);
            }
        }
    }
    closedir(d);
    return ok;
}

static void remove_added_list(const char *game_dir, const char *list_path)
{
    FILE *added = fopen(list_path, "rb");
    if (!added)
        return;
    char line[HUB_PATH_SIZE];
    while (fgets(line, sizeof(line), added)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] && line[0] != '/' && !strstr(line, "..")) {
            char target[HUB_PATH_SIZE];
            if ((size_t)snprintf(target, sizeof(target), "%s/%s", game_dir, line) < sizeof(target))
                (void)unlink(target);
        }
    }
    fclose(added);
}

bool hub_mod_restore_backup_ex(const char *game_dir, const ImportCallbacks *cb, char error[160])
{
    char backup_dir[HUB_PATH_SIZE], added_path[HUB_PATH_SIZE], legacy_path[HUB_PATH_SIZE];
    if (!game_dir ||
        (size_t)snprintf(backup_dir, sizeof(backup_dir), "%s/%s", game_dir, HUB_BACKUP_DIR) >= sizeof(backup_dir) ||
        (size_t)snprintf(added_path, sizeof(added_path), "%s/%s", backup_dir, MOD_ADDED_FILE) >= sizeof(added_path) ||
        (size_t)snprintf(legacy_path, sizeof(legacy_path), "%s/%s", backup_dir, MOD_ADDED_FILE_LEGACY) >= sizeof(legacy_path))
        return false;
    struct stat st;
    if (stat(backup_dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
        if (error) snprintf(error, 160, "No backup found in " HUB_BACKUP_DIR);
        return false;
    }

    ModWork work = {
        .frames = calloc(MOD_MAX_DEPTH + 1, sizeof(*work.frames)),
        .copy_buf = malloc(65536),
        .cb = cb,
        .files_done = 0,
    };
    if (!work.frames || !work.copy_buf) {
        free(work.frames);
        free(work.copy_buf);
        if (error) snprintf(error, 160, "Out of memory");
        return false;
    }

    bool ok = restore_tree_rec(&work, backup_dir, "", game_dir, 0);
    free(work.frames);
    free(work.copy_buf);
    if (!ok) {
        if (error) {
            snprintf(error, 160, (cb && cb->cancelled && cb->cancelled(cb->ctx))
                         ? "Cancelled" : "Failed to restore backed-up files");
        }
        return false;
    }

    remove_added_list(game_dir, added_path);
    remove_added_list(game_dir, legacy_path);
    hub_remove_tree(backup_dir);
    return true;
}

bool hub_mod_restore_backup(const char *game_dir, char error[160])
{
    return hub_mod_restore_backup_ex(game_dir, NULL, error);
}
