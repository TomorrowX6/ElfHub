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

static bool copy_single_file(const char *src, const char *dst)
{
    char dir[HUB_PATH_SIZE];
    snprintf(dir, sizeof(dir), "%s", dst);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        if (!hub_mkdir_p(dir))
            return false;
    }
    FILE *in = fopen(src, "rb");
    if (!in)
        return false;
    FILE *out = fopen(dst, "wb");
    unsigned char *buf = out ? malloc(65536) : NULL;
    bool ok = out && buf;
    while (ok) {
        size_t n = fread(buf, 1, 65536, in);
        if (n > 0 && fwrite(buf, 1, n, out) != n)
            ok = false;
        if (n < 65536) {
            if (ferror(in)) ok = false;
            break;
        }
    }
    free(buf);
    fclose(in);
    if (out && fclose(out) != 0)
        ok = false;
    return ok;
}

static bool apply_tree_rec(const char *patch_root, const char *rel_prefix,
                           const char *game_dir, const char *backup_dir, FILE *added_list)
{
    char cur[HUB_PATH_SIZE];
    if (rel_prefix[0])
        snprintf(cur, sizeof(cur), "%s/%s", patch_root, rel_prefix);
    else
        snprintf(cur, sizeof(cur), "%s", patch_root);

    DIR *d = opendir(cur);
    if (!d)
        return false;
    bool ok = true;
    struct dirent *ent;
    while (ok && (ent = readdir(d)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..") || !strcmp(ent->d_name, HUB_BACKUP_DIR))
            continue;
        char rel[HUB_PATH_SIZE], src[HUB_PATH_SIZE], dst[HUB_PATH_SIZE], bak[HUB_PATH_SIZE];
        if (rel_prefix[0])
            snprintf(rel, sizeof(rel), "%s/%s", rel_prefix, ent->d_name);
        else
            snprintf(rel, sizeof(rel), "%s", ent->d_name);
        if ((size_t)snprintf(src, sizeof(src), "%s/%s", patch_root, rel) >= sizeof(src) ||
            (size_t)snprintf(dst, sizeof(dst), "%s/%s", game_dir, rel) >= sizeof(dst) ||
            (size_t)snprintf(bak, sizeof(bak), "%s/%s", backup_dir, rel) >= sizeof(bak)) {
            ok = false;
            break;
        }
        struct stat st;
        if (lstat(src, &st) != 0) {
            ok = false;
            break;
        }
        if (S_ISDIR(st.st_mode)) {
            ok = apply_tree_rec(patch_root, rel, game_dir, backup_dir, added_list);
        } else if (S_ISREG(st.st_mode)) {
            struct stat dst_st, bak_st;
            if (lstat(dst, &dst_st) == 0 && S_ISREG(dst_st.st_mode)) {
                /* Back up original file once (preserve first clean copy across multiple patches) */
                if (lstat(bak, &bak_st) != 0) {
                    if (!copy_single_file(dst, bak)) {
                        ok = false;
                        break;
                    }
                }
            } else if (added_list) {
                fprintf(added_list, "%s\n", rel);
            }
            if (!copy_single_file(src, dst))
                ok = false;
        }
    }
    closedir(d);
    return ok;
}

bool hub_mod_apply_archive(const char *game_dir, const char *patch_zip, char error[160])
{
    if (!game_dir || !patch_zip) {
        if (error) snprintf(error, 160, "Invalid patch arguments");
        return false;
    }
    char stage[HUB_PATH_SIZE], backup_dir[HUB_PATH_SIZE], added_path[HUB_PATH_SIZE];
    if ((size_t)snprintf(stage, sizeof(stage), "%s/.patch-stage", game_dir) >= sizeof(stage) ||
        (size_t)snprintf(backup_dir, sizeof(backup_dir), "%s/%s", game_dir, HUB_BACKUP_DIR) >= sizeof(backup_dir) ||
        (size_t)snprintf(added_path, sizeof(added_path), "%s/.added-files.txt", backup_dir) >= sizeof(added_path)) {
        if (error) snprintf(error, 160, "Path too long");
        return false;
    }

    hub_remove_tree(stage);
    if (!hub_mkdir_p(stage) || !import_archive_extract(patch_zip, stage, NULL)) {
        hub_remove_tree(stage);
        if (error) snprintf(error, 160, "Failed to extract patch archive");
        return false;
    }
    if (!hub_mkdir_p(backup_dir)) {
        hub_remove_tree(stage);
        if (error) snprintf(error, 160, "Failed to create " HUB_BACKUP_DIR);
        return false;
    }

    FILE *added = fopen(added_path, "ab");
    bool ok = apply_tree_rec(stage, "", game_dir, backup_dir, added);
    if (added) fclose(added);
    hub_remove_tree(stage);
    if (!ok && error)
        snprintf(error, 160, "Failed to apply patch files");
    return ok;
}

static bool restore_tree_rec(const char *backup_root, const char *rel_prefix, const char *game_dir)
{
    char cur[HUB_PATH_SIZE];
    if (rel_prefix[0])
        snprintf(cur, sizeof(cur), "%s/%s", backup_root, rel_prefix);
    else
        snprintf(cur, sizeof(cur), "%s", backup_root);

    DIR *d = opendir(cur);
    if (!d)
        return false;
    bool ok = true;
    struct dirent *ent;
    while (ok && (ent = readdir(d)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..") || !strcmp(ent->d_name, ".added-files.txt"))
            continue;
        char rel[HUB_PATH_SIZE], src[HUB_PATH_SIZE], dst[HUB_PATH_SIZE];
        if (rel_prefix[0])
            snprintf(rel, sizeof(rel), "%s/%s", rel_prefix, ent->d_name);
        else
            snprintf(rel, sizeof(rel), "%s", ent->d_name);
        if ((size_t)snprintf(src, sizeof(src), "%s/%s", backup_root, rel) >= sizeof(src) ||
            (size_t)snprintf(dst, sizeof(dst), "%s/%s", game_dir, rel) >= sizeof(dst)) {
            ok = false;
            break;
        }
        struct stat st;
        if (lstat(src, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode))
            ok = restore_tree_rec(backup_root, rel, game_dir);
        else if (S_ISREG(st.st_mode))
            ok = copy_single_file(src, dst);
    }
    closedir(d);
    return ok;
}

bool hub_mod_restore_backup(const char *game_dir, char error[160])
{
    char backup_dir[HUB_PATH_SIZE], added_path[HUB_PATH_SIZE];
    if (!game_dir ||
        (size_t)snprintf(backup_dir, sizeof(backup_dir), "%s/%s", game_dir, HUB_BACKUP_DIR) >= sizeof(backup_dir) ||
        (size_t)snprintf(added_path, sizeof(added_path), "%s/.added-files.txt", backup_dir) >= sizeof(added_path))
        return false;
    struct stat st;
    if (stat(backup_dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
        if (error) snprintf(error, 160, "No backup found in " HUB_BACKUP_DIR);
        return false;
    }

    if (!restore_tree_rec(backup_dir, "", game_dir)) {
        if (error) snprintf(error, 160, "Failed to restore backed-up files");
        return false;
    }

    FILE *added = fopen(added_path, "rb");
    if (added) {
        char line[HUB_PATH_SIZE];
        while (fgets(line, sizeof(line), added)) {
            line[strcspn(line, "\r\n")] = '\0';
            if (line[0] && line[0] != '/' && !strstr(line, "..")) {
                char target[HUB_PATH_SIZE];
                if ((size_t)snprintf(target, sizeof(target), "%s/%s", game_dir, line) < sizeof(target))
                    unlink(target);
            }
        }
        fclose(added);
    }

    hub_remove_tree(backup_dir);
    return true;
}
