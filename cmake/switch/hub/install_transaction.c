#include "install_transaction.h"
#include "fs_util.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

bool hub_install_relative_path(const char *rel)
{
    if (!rel || !*rel || rel[0] == '/' || rel[0] == '\\')
        return false;
    size_t len = strlen(rel);
    if (len >= HUB_PATH_SIZE || rel[len - 1] == '/')
        return false;
    const char *p = rel;
    while (*p) {
        const char *seg = p;
        while (*p && *p != '/') {
            unsigned char c = (unsigned char)*p;
            if (c == '\\' || c < 0x20 || c == 0x7f ||
                c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
                return false;
            ++p;
        }
        size_t slen = (size_t)(p - seg);
        if (slen == 0 || (slen == 1 && seg[0] == '.') || (slen == 2 && seg[0] == '.' && seg[1] == '.'))
            return false;
        if (seg[slen - 1] == '.' || seg[slen - 1] == ' ')
            return false;
        if (*p == '/')
            ++p;
    }
    return true;
}

bool hub_install_begin(HubInstallTx *tx, const char *root, HubEngine engine, const char *name)
{
    if (!tx || !root || (unsigned)engine >= HUB_ENGINE_COUNT)
        return false;
    memset(tx, 0, sizeof(*tx));
    if (!hub_game_init(&tx->game, engine, name))
        return false;

    char games_dir[HUB_PATH_SIZE];
    int n = snprintf(games_dir, sizeof(games_dir), "%s/%s/games", root, hub_engines[engine].id);
    if (n <= 0 || (size_t)n >= sizeof(games_dir) || !hub_mkdir_p(games_dir))
        return false;

    snprintf(tx->root, sizeof(tx->root), "%s", root);
    if (!hub_game_path(root, &tx->game, tx->dest))
        return false;

    unsigned long stamp = (unsigned long)time(NULL);
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        int sn = snprintf(tx->stage, sizeof(tx->stage), "%s/.staging-%lu-%u", games_dir, stamp, attempt);
        if (sn <= 0 || (size_t)sn >= sizeof(tx->stage))
            return false;
        if (mkdir(tx->stage, 0777) == 0) {
            int bn = snprintf(tx->backup, sizeof(tx->backup), "%s/.backup-%lu-%u", games_dir, stamp, attempt);
            int jn = snprintf(tx->journal, sizeof(tx->journal), "%s/.tx-%lu-%u.journal", games_dir, stamp, attempt);
            if (bn <= 0 || (size_t)bn >= sizeof(tx->backup) || jn <= 0 || (size_t)jn >= sizeof(tx->journal)) {
                rmdir(tx->stage);
                return false;
            }
            tx->active = true;
            return true;
        }
        if (errno != EEXIST)
            return false;
    }
    return false;
}

bool hub_install_commit(HubInstallTx *tx)
{
    if (!tx || !tx->active)
        return false;
    char jdata[HUB_PATH_SIZE * 2 + 64];
    int jn = snprintf(jdata, sizeof(jdata), "dest=%s\nbackup=%s\n", tx->dest, tx->backup);
    if (jn <= 0 || (size_t)jn >= sizeof(jdata) || !hub_atomic_write_file(tx->journal, jdata, (size_t)jn))
        return false;

    struct stat st;
    bool had_existing = (lstat(tx->dest, &st) == 0);
    if (had_existing && hub_rename_dir(tx->dest, tx->backup) != 0) {
        unlink(tx->journal);
        return false;
    }

    if (hub_rename_dir(tx->stage, tx->dest) != 0) {
        if (had_existing)
            (void)hub_rename_dir(tx->backup, tx->dest);
        unlink(tx->journal);
        return false;
    }

    unlink(tx->journal);
    if (had_existing)
        hub_remove_tree(tx->backup);
    tx->active = false;
    return true;
}

void hub_install_abort(HubInstallTx *tx)
{
    if (!tx || !tx->active)
        return;
    if (tx->stage[0])
        hub_remove_tree(tx->stage);
    if (tx->journal[0])
        unlink(tx->journal);
    tx->active = false;
}

static bool collect_matching_paths(const char *games_dir, bool journals, char ***out_paths, size_t *out_count)
{
    *out_paths = NULL;
    *out_count = 0;
    DIR *dir = opendir(games_dir);
    if (!dir)
        return errno == ENOENT;
    char **list = NULL;
    size_t count = 0, cap = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        bool match = journals
            ? (!strncmp(ent->d_name, ".tx-", 4))
            : (!strncmp(ent->d_name, ".staging-", 9) || !strncmp(ent->d_name, ".backup-", 8));
        if (!match)
            continue;
        char full[HUB_PATH_SIZE];
        int n = snprintf(full, sizeof(full), "%s/%s", games_dir, ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(full))
            continue;
        if (count == cap) {
            size_t next = cap ? cap * 2 : 16;
            char **grown = realloc(list, next * sizeof(*grown));
            if (!grown)
                break;
            list = grown;
            cap = next;
        }
        char *dup = strdup(full);
        if (!dup)
            break;
        list[count++] = dup;
    }
    closedir(dir);
    *out_paths = list;
    *out_count = count;
    return true;
}

static bool recover_engine_dir(const char *games_dir)
{
    char **paths = NULL;
    size_t count = 0;
    if (!collect_matching_paths(games_dir, true, &paths, &count))
        return false;
    bool ok = true;

    /* Step 1: Roll back any incomplete journaled swap */
    for (size_t i = 0; i < count; ++i) {
        FILE *fp = fopen(paths[i], "rb");
        if (fp) {
            char line[HUB_PATH_SIZE + 16];
            char dest[HUB_PATH_SIZE] = {0}, backup[HUB_PATH_SIZE] = {0};
            while (fgets(line, sizeof(line), fp)) {
                line[strcspn(line, "\r\n")] = '\0';
                if (!strncmp(line, "dest=", 5))
                    snprintf(dest, sizeof(dest), "%.*s", (int)(sizeof(dest) - 1), line + 5);
                else if (!strncmp(line, "backup=", 7))
                    snprintf(backup, sizeof(backup), "%.*s", (int)(sizeof(backup) - 1), line + 7);
            }
            fclose(fp);
            struct stat st;
            if (backup[0] && stat(backup, &st) == 0 && dest[0] && stat(dest, &st) != 0)
                (void)hub_rename_dir(backup, dest);
            else if (backup[0])
                hub_remove_tree(backup);
        }
        unlink(paths[i]);
        free(paths[i]);
    }
    free(paths);
    paths = NULL;
    count = 0;

    /* Step 2: Sweep orphaned .staging-* and .backup-* directories */
    if (collect_matching_paths(games_dir, false, &paths, &count)) {
        for (size_t i = 0; i < count; ++i) {
            if (!hub_remove_tree(paths[i]))
                ok = false;
            free(paths[i]);
        }
        free(paths);
    }
    return ok;
}

bool hub_install_recover(const char *root)
{
    if (!root)
        return false;
    bool ok = true;
    /* Sweep orphaned local import staging workspace if present */
    char import_work[HUB_PATH_SIZE];
    if ((size_t)snprintf(import_work, sizeof(import_work), "%s/.import-work", root) < sizeof(import_work)) {
        struct stat st;
        if (lstat(import_work, &st) == 0) {
            if (!hub_remove_tree(import_work))
                ok = false;
        }
    }
    for (unsigned e = 0; e < HUB_ENGINE_COUNT; ++e) {
        char games_dir[HUB_PATH_SIZE];
        int n = snprintf(games_dir, sizeof(games_dir), "%s/%s/games", root, hub_engines[e].id);
        if (n > 0 && (size_t)n < sizeof(games_dir))
            ok = recover_engine_dir(games_dir) && ok;
    }
    return ok;
}

bool hub_install_pending(const char *root, const HubGame *game)
{
    (void)root;
    if (!game)
        return false;
    return game->name[0] == '.';
}
