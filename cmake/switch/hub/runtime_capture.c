#include "runtime_capture.h"
#include "fs_util.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

bool switch_capture_write(const char *directory, const char *extension, time_t now,
                          bool (*capture)(void *, const char *), void *context,
                          char *filename, size_t size)
{
    if (!directory || !extension || !capture || !filename || !hub_mkdir_p(directory))
        return false;
    struct tm utc;
    char stamp[24];
    if (!gmtime_r(&now, &utc) || !strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &utc))
        snprintf(stamp, sizeof(stamp), "capture");
    for (unsigned i = 0; i < 1000; ++i) {
        char leaf[64], path[1024];
        int leaf_n = snprintf(leaf, sizeof(leaf), "%s-%03u.%s", stamp, i, extension);
        if (leaf_n < 0 || (size_t)leaf_n >= sizeof(leaf))
            return false;
        int n = snprintf(path, sizeof(path), "%s/%s", directory, leaf);
        if (n < 0 || (size_t)n >= sizeof(path) || (size_t)leaf_n + 1 > size)
            return false;
        struct stat info;
        if (stat(path, &info) == 0)
            continue;
        if (errno != ENOENT)
            return false;
        if (!capture(context, path)) {
            unlink(path);
            return false;
        }
        if ((size_t)n + 1 <= size)
            memcpy(filename, path, (size_t)n + 1);
        else
            memcpy(filename, leaf, (size_t)leaf_n + 1);
        return true;
    }
    return false;
}
