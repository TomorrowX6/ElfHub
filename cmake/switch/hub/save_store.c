#include "save_store.h"
#include "fs_util.h"

#include <archive.h>
#include <archive_entry.h>
#include <ctype.h>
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

/* =========================================================================
 * Cross-platform Save ZIP Export & Import (Android / iOS Save Manager compatible)
 * ========================================================================= */

static bool zip_add_dir_rec(struct archive *a, const char *base_dir, const char *rel_prefix,
                            unsigned depth, size_t *out_added)
{
    if (depth > 16)
        return true;
    char cur_dir[HUB_PATH_SIZE];
    if (rel_prefix && *rel_prefix) {
        int n = snprintf(cur_dir, sizeof(cur_dir), "%s/%s", base_dir, rel_prefix);
        if (n <= 0 || (size_t)n >= sizeof(cur_dir))
            return false;
    } else {
        snprintf(cur_dir, sizeof(cur_dir), "%s", base_dir);
    }

    DIR *d = opendir(cur_dir);
    if (!d)
        return false;

    bool ok = true;
    struct dirent *ent;
    while (ok && (ent = readdir(d)) != NULL) {
        /* Skip hidden dotfiles/dirs (e.g. .elfhub_save_backups, .webdav_sync_state.json). */
        if (ent->d_name[0] == '.')
            continue;
        char full[HUB_PATH_SIZE], rel[HUB_PATH_SIZE];
        int fn = snprintf(full, sizeof(full), "%s/%s", cur_dir, ent->d_name);
        int rn = (rel_prefix && *rel_prefix)
            ? snprintf(rel, sizeof(rel), "%s/%s", rel_prefix, ent->d_name)
            : snprintf(rel, sizeof(rel), "%s", ent->d_name);
        if (fn <= 0 || (size_t)fn >= sizeof(full) || rn <= 0 || (size_t)rn >= sizeof(rel)) {
            ok = false;
            break;
        }
        struct stat st;
        if (lstat(full, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            ok = zip_add_dir_rec(a, base_dir, rel, depth + 1, out_added);
            continue;
        }
        if (!S_ISREG(st.st_mode))
            continue;

        FILE *fp = fopen(full, "rb");
        if (!fp) {
            ok = false;
            break;
        }
        struct archive_entry *ae = archive_entry_new();
        if (!ae) {
            fclose(fp);
            ok = false;
            break;
        }
        archive_entry_set_pathname(ae, rel);
        archive_entry_set_size(ae, (la_int64_t)st.st_size);
        archive_entry_set_filetype(ae, AE_IFREG);
        archive_entry_set_perm(ae, 0644);
        archive_entry_set_mtime(ae, st.st_mtime, 0);

        if (archive_write_header(a, ae) != ARCHIVE_OK) {
            ok = false;
        } else {
            unsigned char buf[16384];
            for (;;) {
                size_t rd = fread(buf, 1, sizeof(buf), fp);
                if (rd > 0) {
                    la_ssize_t wr = archive_write_data(a, buf, rd);
                    if (wr < 0 || (size_t)wr != rd) {
                        ok = false;
                        break;
                    }
                }
                if (rd < sizeof(buf)) {
                    if (ferror(fp))
                        ok = false;
                    break;
                }
            }
            if (ok && archive_write_finish_entry(a) != ARCHIVE_OK)
                ok = false;
        }
        archive_entry_free(ae);
        fclose(fp);
        if (ok && out_added)
            (*out_added)++;
    }
    closedir(d);
    return ok;
}

bool save_store_export_zip(const char *root, const HubGame *game, const char *export_root,
                           char out_path[HUB_PATH_SIZE])
{
    char save_dir[HUB_PATH_SIZE], dst[HUB_PATH_SIZE], tmp[HUB_PATH_SIZE];
    if (!hub_game_save_path(root, game, save_dir) || !export_root || !hub_mkdir_p(export_root))
        return false;
    struct stat st;
    if (stat(save_dir, &st) != 0 || !S_ISDIR(st.st_mode))
        return false;

    int dn = snprintf(dst, sizeof(dst), "%s/%s_%s.zip", export_root, hub_engines[game->engine].id, game->name);
    int tn = snprintf(tmp, sizeof(tmp), "%s/.%s_%s.zip.tmp", export_root, hub_engines[game->engine].id, game->name);
    if (dn <= 0 || (size_t)dn >= sizeof(dst) || tn <= 0 || (size_t)tn >= sizeof(tmp))
        return false;

    struct archive *a = archive_write_new();
    if (!a)
        return false;
    bool ok = archive_write_set_format_zip(a) == ARCHIVE_OK;
    if (ok)
        (void)archive_write_set_options(a, "zip:compression=deflate");
    if (ok)
        ok = archive_write_open_filename(a, tmp) == ARCHIVE_OK;

    size_t added = 0;
    if (ok)
        ok = zip_add_dir_rec(a, save_dir, "", 0, &added);

    if (archive_write_close(a) != ARCHIVE_OK)
        ok = false;
    archive_write_free(a);

    if (!ok || added == 0) {
        (void)unlink(tmp);
        return false;
    }
    (void)unlink(dst);
    if (rename(tmp, dst) != 0) {
        (void)unlink(tmp);
        return false;
    }
    if (out_path)
        snprintf(out_path, HUB_PATH_SIZE, "%s", dst);
    return true;
}

static bool sanitize_save_zip_path(const char *raw, char out[HUB_PATH_SIZE])
{
    if (!raw || !*raw || !out)
        return false;
    size_t rlen = strlen(raw);
    if (rlen >= HUB_PATH_SIZE)
        return false;

    char norm[HUB_PATH_SIZE];
    size_t w = 0;
    for (size_t i = 0; i < rlen; ++i) {
        unsigned char c = (unsigned char)raw[i];
        if (c < 0x20 || c == 0x7F)
            return false;
        norm[w++] = (c == '\\') ? '/' : (char)c;
    }
    norm[w] = '\0';

    const char *p = norm;
    while (*p == '/')
        ++p;
    if (isalpha((unsigned char)p[0]) && p[1] == ':')
        return false;

    size_t out_pos = 0;
    while (*p) {
        while (*p == '/')
            ++p;
        if (!*p)
            break;
        const char *seg = p;
        while (*p && *p != '/')
            ++p;
        size_t slen = (size_t)(p - seg);
        if (slen == 1 && seg[0] == '.')
            continue;
        if (slen == 2 && seg[0] == '.' && seg[1] == '.')
            return false;
        /* Skip hidden dotfiles/dirs and macOS resource forks */
        if (seg[0] == '.' || (slen == 8 && strncasecmp(seg, "__MACOSX", 8) == 0))
            return false;
        if (out_pos > 0) {
            if (out_pos + 1 >= HUB_PATH_SIZE)
                return false;
            out[out_pos++] = '/';
        }
        if (out_pos + slen >= HUB_PATH_SIZE)
            return false;
        memcpy(out + out_pos, seg, slen);
        out_pos += slen;
    }
    out[out_pos] = '\0';
    return out_pos > 0;
}

bool save_store_import_zip(const char *root, const HubGame *game, const char *zip_path)
{
    struct stat zst;
    if (!root || !game || !zip_path || stat(zip_path, &zst) != 0 || !S_ISREG(zst.st_mode))
        return false;

    char saves_parent[HUB_PATH_SIZE], stage[HUB_PATH_SIZE];
    int pn = snprintf(saves_parent, sizeof(saves_parent), "%s/%s/saves",
                      root, hub_engines[game->engine].id);
    if (pn <= 0 || (size_t)pn >= sizeof(saves_parent) || !hub_mkdir_p(saves_parent))
        return false;

    bool created_stage = false;
    for (unsigned i = 0; i < 1000; ++i) {
        int sn = snprintf(stage, sizeof(stage), "%s/.save-zip-%04u", saves_parent, i);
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

    struct archive *a = archive_read_new();
    if (!a) {
        hub_remove_tree(stage);
        return false;
    }
    archive_read_support_format_zip(a);
    archive_read_support_filter_all(a);

    bool ok = archive_read_open_filename(a, zip_path, 16384) == ARCHIVE_OK;
    size_t extracted = 0;
    uint64_t total_bytes = 0;
    const uint64_t max_entry_bytes = 64u * 1024u * 1024u;
    const uint64_t max_total_bytes = 256u * 1024u * 1024u;

    struct archive_entry *ae = NULL;
    while (ok) {
        int r = archive_read_next_header(a, &ae);
        if (r == ARCHIVE_EOF)
            break;
        if (r != ARCHIVE_OK && r != ARCHIVE_WARN) {
            ok = false;
            break;
        }
        const char *raw = archive_entry_pathname(ae);
        mode_t ftype = archive_entry_filetype(ae);
        if (ftype == AE_IFLNK || archive_entry_hardlink(ae) != NULL)
            continue;
        size_t rlen = raw ? strlen(raw) : 0;
        if (ftype == AE_IFDIR || (rlen > 0 && (raw[rlen - 1] == '/' || raw[rlen - 1] == '\\')))
            continue;
        if (ftype != 0 && ftype != AE_IFREG)
            continue;

        char rel[HUB_PATH_SIZE];
        if (!sanitize_save_zip_path(raw, rel))
            continue;

        char dst[HUB_PATH_SIZE];
        if (!hub_join(dst, sizeof(dst), stage, rel)) {
            ok = false;
            break;
        }
        char *slash = strrchr(dst, '/');
        if (slash && slash > dst) {
            *slash = '\0';
            bool mk = hub_mkdir_p(dst);
            *slash = '/';
            if (!mk) {
                ok = false;
                break;
            }
        }

        FILE *out = fopen(dst, "wb");
        if (!out) {
            ok = false;
            break;
        }
        uint64_t entry_bytes = 0;
        const void *chunk = NULL;
        size_t chunk_sz = 0;
        la_int64_t offset = 0;
        for (;;) {
            int dr = archive_read_data_block(a, &chunk, &chunk_sz, &offset);
            if (dr == ARCHIVE_EOF)
                break;
            if (dr != ARCHIVE_OK && dr != ARCHIVE_WARN) {
                ok = false;
                break;
            }
            if (chunk_sz > 0) {
                if (entry_bytes + chunk_sz > max_entry_bytes || total_bytes + chunk_sz > max_total_bytes) {
                    ok = false;
                    break;
                }
                if (fwrite(chunk, 1, chunk_sz, out) != chunk_sz) {
                    ok = false;
                    break;
                }
                entry_bytes += chunk_sz;
                total_bytes += chunk_sz;
            }
        }
        if (fclose(out) != 0)
            ok = false;
        if (ok)
            extracted++;
    }

    archive_read_close(a);
    archive_read_free(a);

    if (!ok || extracted == 0) {
        hub_remove_tree(stage);
        return false;
    }

    /* Safety backup of existing saves (best-effort; skipped if save dir does not exist yet). */
    (void)save_store_backup_create(root, game, NULL);
    bool published = transactional_replace_saves(root, game, stage);
    hub_remove_tree(stage);
    return published;
}

static bool has_zip_ext_ci(const char *name)
{
    if (!name)
        return false;
    size_t len = strlen(name);
    return len > 4 && strcasecmp(name + len - 4, ".zip") == 0;
}

bool save_store_find_import_zip(const char *export_root, const HubGame *game, char out_path[HUB_PATH_SIZE])
{
    if (!export_root || !game || !out_path || (unsigned)game->engine >= HUB_ENGINE_COUNT)
        return false;
    out_path[0] = '\0';

    char cand[HUB_PATH_SIZE];
    struct stat st;
    /* 1. Exact Switch export filename: <engine>_<name>.zip */
    int n = snprintf(cand, sizeof(cand), "%s/%s_%s.zip", export_root, hub_engines[game->engine].id, game->name);
    if (n > 0 && (size_t)n < sizeof(cand) && stat(cand, &st) == 0 && S_ISREG(st.st_mode)) {
        snprintf(out_path, HUB_PATH_SIZE, "%s", cand);
        return true;
    }
    /* 2. Plain <name>.zip */
    n = snprintf(cand, sizeof(cand), "%s/%s.zip", export_root, game->name);
    if (n > 0 && (size_t)n < sizeof(cand) && stat(cand, &st) == 0 && S_ISREG(st.st_mode)) {
        snprintf(out_path, HUB_PATH_SIZE, "%s", cand);
        return true;
    }
    /* 3. Cross-platform Android/iOS Save Manager ZIP: ElfHub_<name>_saves*.zip (pick newest) */
    DIR *d = opendir(export_root);
    if (!d)
        return false;
    char prefix[HUB_NAME_SIZE + 32];
    snprintf(prefix, sizeof(prefix), "ElfHub_%s_saves", game->name);
    size_t plen = strlen(prefix);
    time_t best_mtime = 0;
    char best_path[HUB_PATH_SIZE] = {0};
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.' || !has_zip_ext_ci(ent->d_name))
            continue;
        if (strncasecmp(ent->d_name, prefix, plen) != 0)
            continue;
        if (!hub_join(cand, sizeof(cand), export_root, ent->d_name))
            continue;
        if (stat(cand, &st) == 0 && S_ISREG(st.st_mode)) {
            if (!best_path[0] || st.st_mtime >= best_mtime) {
                best_mtime = st.st_mtime;
                snprintf(best_path, sizeof(best_path), "%s", cand);
            }
        }
    }
    closedir(d);
    if (best_path[0]) {
        snprintf(out_path, HUB_PATH_SIZE, "%s", best_path);
        return true;
    }
    return false;
}
