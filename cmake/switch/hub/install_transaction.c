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
            if (c == '\\' || c < 0x20 || c == 0x7f)
                return false;
            ++p;
        }
        size_t slen = (size_t)(p - seg);
        if (slen == 0 || (slen == 1 && seg[0] == '.') || (slen == 2 && seg[0] == '.' && seg[1] == '.'))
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

static bool recover_engine_dir(const char *games_dir)
{
    DIR *dir = opendir(games_dir);
    if (!dir)
        return errno == ENOENT;
    bool ok = true;
    struct dirent *ent;
    char paths[32][HUB_PATH_SIZE];
    size_t count = 0;

    /* Step 1: Roll back any incomplete journaled swap */
    while ((ent = readdir(dir)) != NULL && count < 32) {
        if (!strncmp(ent->d_name, ".tx-", 4)) {
            int n = snprintf(paths[count], HUB_PATH_SIZE, "%s/%s", games_dir, ent->d_name);
            if (n > 0 && (size_t)n < HUB_PATH_SIZE)
                ++count;
        }
    }
    closedir(dir);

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
    }

    /* Step 2: Sweep orphaned .staging-* and .backup-* directories */
    dir = opendir(games_dir);
    if (!dir)
        return ok;
    count = 0;
    while ((ent = readdir(dir)) != NULL && count < 32) {
        if (!strncmp(ent->d_name, ".staging-", 9) || !strncmp(ent->d_name, ".backup-", 8)) {
            int n = snprintf(paths[count], HUB_PATH_SIZE, "%s/%s", games_dir, ent->d_name);
            if (n > 0 && (size_t)n < HUB_PATH_SIZE)
                ++count;
        }
    }
    closedir(dir);

    for (size_t i = 0; i < count; ++i) {
        if (!hub_remove_tree(paths[i]))
            ok = false;
    }
    return ok;
}

bool hub_install_recover(const char *root)
{
    if (!root)
        return false;
    bool ok = true;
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
