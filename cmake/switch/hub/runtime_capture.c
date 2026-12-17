#include "runtime_capture.h"
#include "fs_util.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static time_t g_last_capture_sec;
static unsigned g_last_capture_seq;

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

    unsigned start = 0;
    if (now == g_last_capture_sec && g_last_capture_seq < 1000u)
        start = g_last_capture_seq;

    for (unsigned i = start; i < 1000u; ++i) {
        char leaf[64], path[1024];
        int leaf_n = snprintf(leaf, sizeof(leaf), "%s-%03u.%s", stamp, i, extension);
        if (leaf_n < 0 || (size_t)leaf_n >= sizeof(leaf))
            return false;
        int n = snprintf(path, sizeof(path), "%s/%s", directory, leaf);
        if (n < 0 || (size_t)n >= sizeof(path) || (size_t)leaf_n + 1 > size)
            return false;

        /* Atomically reserve the path so concurrent/async captures within the same second never collide. */
        int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0644);
        if (fd < 0) {
            if (errno == EEXIST)
                continue;
            return false;
        }
        close(fd);

        if (!capture(context, path)) {
            (void)unlink(path);
            return false;
        }
        g_last_capture_sec = now;
        g_last_capture_seq = i + 1u;
        if ((size_t)n + 1 <= size)
            memcpy(filename, path, (size_t)n + 1);
        else
            memcpy(filename, leaf, (size_t)leaf_n + 1);
        return true;
    }
    return false;
}
