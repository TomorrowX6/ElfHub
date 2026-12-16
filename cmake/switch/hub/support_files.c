#include "support_files.h"
#include "fs_util.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void hub_support_record_error(const char *root, const HubGame *game, const char *detail)
{
    if (!root || !detail || !*detail)
        return;
    hub_mkdir_p(root);
    char path[HUB_PATH_SIZE];
    int n = snprintf(path, sizeof(path), "%s/errors.log", root);
    if (n <= 0 || (size_t)n >= sizeof(path))
        return;
    FILE *fp = fopen(path, "ab");
    if (!fp)
        return;
    time_t now = time(NULL);
    struct tm utc;
    char stamp[32] = "0000-00-00T00:00:00Z";
    if (gmtime_r(&now, &utc))
        strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &utc);
    fprintf(fp, "[%s] %s: %s\n", stamp,
            game ? game->instance_id : "hub", detail);
    fclose(fp);
}

static uint64_t dir_bytes_rec(const char *path, unsigned depth)
{
    if (!path || depth > 16)
        return 0;
    struct stat st;
    if (lstat(path, &st) != 0)
        return 0;
    if (S_ISREG(st.st_mode))
        return st.st_size > 0 ? (uint64_t)st.st_size : 0;
    if (!S_ISDIR(st.st_mode))
        return 0;
    DIR *d = opendir(path);
    if (!d)
        return 0;
    uint64_t sum = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, ".."))
            continue;
        char sub[HUB_PATH_SIZE];
        int n = snprintf(sub, sizeof(sub), "%s/%s", path, ent->d_name);
        if (n > 0 && (size_t)n < sizeof(sub))
            sum += dir_bytes_rec(sub, depth + 1);
    }
    closedir(d);
    return sum;
}

bool hub_support_storage_scan(const char *root, HubStorageSummary *out)
{
    if (!root || !out)
        return false;
    memset(out, 0, sizeof(*out));
    char path[HUB_PATH_SIZE];
    for (unsigned e = 0; e < HUB_ENGINE_COUNT; ++e) {
        snprintf(path, sizeof(path), "%s/%s/games", root, hub_engines[e].id);
        out->games_bytes += dir_bytes_rec(path, 0);
        snprintf(path, sizeof(path), "%s/%s/saves", root, hub_engines[e].id);
        out->saves_bytes += dir_bytes_rec(path, 0);
    }
    snprintf(path, sizeof(path), "%s/backups", root);
    out->backups_bytes = dir_bytes_rec(path, 0);
    snprintf(path, sizeof(path), "%s/cache", root);
    out->cache_bytes = dir_bytes_rec(path, 0);
    out->total_bytes = out->games_bytes + out->saves_bytes + out->backups_bytes + out->cache_bytes;
    return true;
}

bool hub_support_clear_cache(const char *root)
{
    if (!root)
        return false;
    char path[HUB_PATH_SIZE];
    int n = snprintf(path, sizeof(path), "%s/cache", root);
    return n > 0 && (size_t)n < sizeof(path) && hub_remove_tree(path);
}

bool hub_support_clear_logs(const char *root)
{
    if (!root)
        return false;
    char p1[HUB_PATH_SIZE], p2[HUB_PATH_SIZE];
    snprintf(p1, sizeof(p1), "%s/crash.log", root);
    snprintf(p2, sizeof(p2), "%s/errors.log", root);
    (void)unlink(p1);
    (void)unlink(p2);
    return true;
}

void hub_support_format_bytes(uint64_t bytes, char out[32])
{
    if (bytes >= UINT64_C(1024) * 1024 * 1024)
        snprintf(out, 32, "%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    else if (bytes >= UINT64_C(1024) * 1024)
        snprintf(out, 32, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    else if (bytes >= UINT64_C(1024))
        snprintf(out, 32, "%.1f KB", (double)bytes / 1024.0);
    else
        snprintf(out, 32, "%llu B", (unsigned long long)bytes);
}
