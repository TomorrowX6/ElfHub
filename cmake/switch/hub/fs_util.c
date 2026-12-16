#include "fs_util.h"
#include "model.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __SWITCH__
#include <switch.h>
#endif

enum { TREE_PATH_SIZE = 1024, TREE_MAX_DEPTH = 64, REMOVE_BATCH_SIZE = 64 };

static bool is_dir_stat(const char *path)
{
    struct stat st;
    return path && *path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

bool hub_join(char *out, size_t cap, const char *base, const char *rel)
{
    if (!out || cap == 0 || !base || !*base || !rel || !*rel)
        return false;
    size_t blen = strlen(base);
    while (blen > 1 && base[blen - 1] == '/')
        --blen;
    while (*rel == '/')
        ++rel;
    int n = snprintf(out, cap, "%.*s/%s", (int)blen, base, rel);
    return n > 0 && (size_t)n < cap;
}

bool hub_mkdir_p(const char *path)
{
    if (!path || !*path)
        return false;
    char buf[TREE_PATH_SIZE];
    int n = snprintf(buf, sizeof(buf), "%s", path);
    if (n < 0 || (size_t)n >= sizeof(buf))
        return false;
    char *p = buf;
    if (strncmp(buf, "sdmc:/", 6) == 0)
        p = buf + 6;
    else if (buf[0] == '/')
        p = buf + 1;
    for (; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(buf, 0777) != 0 && errno != EEXIST && !is_dir_stat(buf))
                return false;
            *p = '/';
        }
    }
    if (mkdir(buf, 0777) != 0 && errno != EEXIST && !is_dir_stat(buf))
        return false;
    return is_dir_stat(buf);
}

bool hub_atomic_replace_file(const char *tmp_path, const char *dst_path)
{
    if (!tmp_path || !dst_path)
        return false;
    if (rename(tmp_path, dst_path) == 0)
        return true;
    char old_path[TREE_PATH_SIZE];
    int n = snprintf(old_path, sizeof(old_path), "%s.old", dst_path);
    if (n < 0 || (size_t)n >= sizeof(old_path)) {
        unlink(tmp_path);
        return false;
    }
    unlink(old_path);
    bool backed_up = rename(dst_path, old_path) == 0;
    if (rename(tmp_path, dst_path) == 0) {
        if (backed_up)
            unlink(old_path);
        return true;
    }
    if (backed_up)
        (void)rename(old_path, dst_path);
    unlink(tmp_path);
    return false;
}

bool hub_atomic_write_file(const char *dst_path, const void *data, size_t len)
{
    if (!dst_path || (!data && len > 0))
        return false;
    char tmp_path[TREE_PATH_SIZE];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", dst_path);
    if (n < 0 || (size_t)n >= sizeof(tmp_path))
        return false;
    FILE *fp = fopen(tmp_path, "wb");
    if (!fp)
        return false;
    bool ok = len == 0 || fwrite(data, 1, len, fp) == len;
    if (fclose(fp) != 0)
        ok = false;
    if (!ok) {
        unlink(tmp_path);
        return false;
    }
    return hub_atomic_replace_file(tmp_path, dst_path);
}

static bool child_path(char path[TREE_PATH_SIZE], const char *base, const char *name)
{
    int n = snprintf(path, TREE_PATH_SIZE, "%s/%s", base, name);
    if (n >= 0 && (size_t)n < TREE_PATH_SIZE)
        return true;
    errno = ENAMETOOLONG;
    return false;
}

static bool append_child(char *path, size_t base_len, const char *name)
{
    int n = snprintf(path + base_len, TREE_PATH_SIZE - base_len, "/%s", name);
    if (n >= 0 && (size_t)n < TREE_PATH_SIZE - base_len)
        return true;
    path[base_len] = '\0';
    errno = ENAMETOOLONG;
    return false;
}

static bool copy_file_buf(const char *src, const char *dst, unsigned char *buffer, size_t capacity)
{
    FILE *in = fopen(src, "rb");
    if (!in)
        return false;
    FILE *out = fopen(dst, "wbx");
    bool ok = out != NULL;
    while (ok) {
        size_t n = fread(buffer, 1, capacity, in);
        ok = fwrite(buffer, 1, n, out) == n && !ferror(in);
        if (n < capacity)
            break;
    }
    if (out && fclose(out) != 0)
        ok = false;
    fclose(in);
    return ok;
}

static bool unlink_entry(const char *path, mode_t mode)
{
    if (!unlink(path) || errno == ENOENT)
        return true;
    if ((errno == EACCES || errno == EPERM) && !S_ISLNK(mode)) {
        int saved = errno;
        if (!chmod(path, 0777)) {
            if (!unlink(path) || errno == ENOENT)
                return true;
            saved = errno;
        }
        errno = saved;
    }
    return false;
}

static char *dup_entry_name(const char *name)
{
    size_t len = strlen(name) + 1;
    char *copy = malloc(len);
    if (copy)
        memcpy(copy, name, len);
    return copy;
}

static bool remove_tree_rec(char *path, size_t len, unsigned depth)
{
    struct stat st;
    if (lstat(path, &st))
        return errno == ENOENT;
    if (!S_ISDIR(st.st_mode))
        return unlink_entry(path, st.st_mode);
    if (depth > TREE_MAX_DEPTH) {
        errno = ELOOP;
        return false;
    }
#ifdef __SWITCH__
    if (strncmp(path, "sdmc:/", 6) == 0 && path[6] != '\0') {
        if (!R_FAILED(fsdevDeleteDirectoryRecursively(path))) {
            struct stat after;
            if (lstat(path, &after) != 0 && errno == ENOENT)
                return true;
        }
    }
#endif
    if ((st.st_mode & 0700) != 0700)
        (void)chmod(path, 0777);
    for (;;) {
        DIR *dir = opendir(path);
        if (!dir) {
            if (errno == ENOENT)
                return true;
            if (errno == EACCES || errno == EPERM) {
                int saved = errno;
                if (!chmod(path, 0777))
                    dir = opendir(path);
                if (!dir) {
                    if (errno == ENOENT)
                        return true;
                    errno = saved;
                    return false;
                }
            } else {
                return false;
            }
        }
        char **batch = calloc(REMOVE_BATCH_SIZE, sizeof(*batch));
        if (!batch) {
            closedir(dir);
            errno = ENOMEM;
            return false;
        }
        size_t count = 0;
        bool read_ok = true;
        while (count < REMOVE_BATCH_SIZE) {
            errno = 0;
            struct dirent *entry = readdir(dir);
            if (!entry) {
                if (errno)
                    read_ok = false;
                break;
            }
            if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
                continue;
            batch[count] = dup_entry_name(entry->d_name);
            if (!batch[count]) {
                errno = ENOMEM;
                read_ok = false;
                break;
            }
            ++count;
        }
        int read_err = errno;
        if (closedir(dir) && read_ok) {
            read_err = errno;
            read_ok = false;
        }
        if (!read_ok) {
            for (size_t i = 0; i < count; ++i)
                free(batch[i]);
            free(batch);
            errno = read_err ? read_err : EIO;
            return false;
        }
        if (count == 0) {
            free(batch);
            break;
        }
        bool batch_ok = true;
        int child_err = 0;
        for (size_t i = 0; i < count; ++i) {
            if (batch_ok) {
                if (!append_child(path, len, batch[i])) {
                    child_err = errno;
                    batch_ok = false;
                } else {
                    size_t child_len = len + 1 + strlen(batch[i]);
                    if (!remove_tree_rec(path, child_len, depth + 1)) {
                        child_err = errno;
                        batch_ok = false;
                    }
                    path[len] = '\0';
                }
            }
            free(batch[i]);
        }
        free(batch);
        if (!batch_ok) {
            errno = child_err ? child_err : EIO;
            return false;
        }
    }
    if (!rmdir(path) || errno == ENOENT)
        return true;
    if (errno == EACCES || errno == EPERM) {
        int saved = errno;
        if (!chmod(path, 0777)) {
            if (!rmdir(path) || errno == ENOENT)
                return true;
            saved = errno;
        }
        errno = saved;
    }
    return false;
}

bool hub_remove_tree(const char *path)
{
    if (!path || !*path) {
        errno = EINVAL;
        return false;
    }
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/' && !(len == 6 && strncmp(path, "sdmc:/", 6) == 0))
        --len;
    if ((len == 1 && path[0] == '/') || (len == 6 && strncmp(path, "sdmc:/", 6) == 0)) {
        errno = EINVAL;
        return false;
    }
    if (len >= TREE_PATH_SIZE) {
        errno = ENAMETOOLONG;
        return false;
    }
    char *buf = malloc(TREE_PATH_SIZE);
    if (!buf) {
        errno = ENOMEM;
        return false;
    }
    memcpy(buf, path, len);
    buf[len] = '\0';
    bool ok = remove_tree_rec(buf, len, 0);
    int saved = errno;
    free(buf);
    errno = saved;
    return ok;
}

static bool walk_rec(char *src, char *dst, unsigned char *buffer, size_t capacity, unsigned depth)
{
    if (depth > TREE_MAX_DEPTH) {
        errno = ELOOP;
        return false;
    }
    DIR *dir = opendir(src);
    if (!dir)
        return false;
    size_t src_len = strlen(src);
    size_t dst_len = strlen(dst);
    bool ok = true;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            ok = !errno && ok;
            break;
        }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            continue;
        struct stat st;
        bool done = append_child(src, src_len, entry->d_name) && !lstat(src, &st);
        if (done && append_child(dst, dst_len, entry->d_name)) {
            if (S_ISDIR(st.st_mode)) {
                if (depth >= TREE_MAX_DEPTH) {
                    errno = ELOOP;
                    done = false;
                } else {
                    done = !mkdir(dst, 0777) && walk_rec(src, dst, buffer, capacity, depth + 1);
                }
            } else if (S_ISREG(st.st_mode)) {
                done = copy_file_buf(src, dst, buffer, capacity);
            } else {
                errno = EINVAL;
                done = false;
            }
        } else {
            done = false;
        }
        int saved_err = errno;
        src[src_len] = '\0';
        dst[dst_len] = '\0';
        errno = saved_err;
        if (!done) {
            ok = false;
            break;
        }
    }
    int saved = errno;
    closedir(dir);
    errno = saved;
    return ok;
}

static bool walk(const char *src, const char *dst, unsigned char *buffer, size_t capacity)
{
    size_t src_len = strlen(src);
    size_t dst_len = strlen(dst);
    if (src_len >= TREE_PATH_SIZE || dst_len >= TREE_PATH_SIZE) {
        errno = ENAMETOOLONG;
        return false;
    }
    char *src_buf = malloc(TREE_PATH_SIZE);
    char *dst_buf = malloc(TREE_PATH_SIZE);
    if (!src_buf || !dst_buf) {
        free(src_buf);
        free(dst_buf);
        errno = ENOMEM;
        return false;
    }
    memcpy(src_buf, src, src_len + 1);
    memcpy(dst_buf, dst, dst_len + 1);
    bool ok = walk_rec(src_buf, dst_buf, buffer, capacity, 0);
    int saved = errno;
    free(src_buf);
    free(dst_buf);
    errno = saved;
    return ok;
}

static int check_directory_destination(const char *source, const char *destination)
{
    struct stat st;
    if (lstat(source, &st))
        return -1;
    if (!S_ISDIR(st.st_mode)) {
        errno = ENOTDIR;
        return -1;
    }
    size_t prefix = strlen(source);
    while (prefix > 1 && source[prefix - 1] == '/')
        --prefix;
    if (prefix > 0 && !strncmp(source, destination, prefix) &&
        (destination[prefix] == '/' || (prefix == 1 && source[0] == '/' && destination[1] != '\0'))) {
        errno = EINVAL;
        return -1;
    }
    if (!lstat(destination, &st)) {
        errno = EEXIST;
        return -1;
    }
    return errno == ENOENT ? 0 : -1;
}

static int copy_directory(const char *source, const char *destination)
{
    size_t capacity = 64 * 1024;
    unsigned char *buffer = malloc(capacity);
    if (!buffer)
        return -1;
    if (mkdir(destination, 0777)) {
        free(buffer);
        return -1;
    }
    bool ok = walk(source, destination, buffer, capacity);
    int saved = errno;
    free(buffer);
    if (!ok) {
        hub_remove_tree(destination);
        errno = saved ? saved : EIO;
        return -1;
    }
    return 0;
}

int hub_copy_dir(const char *source, const char *destination)
{
    return check_directory_destination(source, destination) ? -1 : copy_directory(source, destination);
}

int hub_rename_dir(const char *source, const char *destination)
{
    if (check_directory_destination(source, destination))
        return -1;
    if (!rename(source, destination))
        return 0;
    if (copy_directory(source, destination))
        return -1;
    hub_remove_tree(source);
    return 0;
}

static bool save_flush(void)
{
#ifdef __SWITCH__
    if (R_FAILED(fsdevCommitDevice("sdmc"))) {
        errno = EIO;
        return false;
    }
#endif
    return true;
}

static bool remove_save_tree(const char *path)
{
    struct stat st;
    if (lstat(path, &st))
        return errno == ENOENT;
    if (!S_ISDIR(st.st_mode)) {
        errno = ENOTDIR;
        return false;
    }
    return hub_remove_tree(path);
}

static bool finish_save_publish(const char *journal)
{
    return save_flush() && !unlink(journal) && save_flush();
}

static bool rollback_save_publish(const char *destination, const char *previous,
                                  const char *journal, bool existed)
{
    struct stat st;
    if (existed && (lstat(previous, &st) || !S_ISDIR(st.st_mode)))
        return false;
    return remove_save_tree(destination) &&
           (!existed || !hub_copy_dir(previous, destination)) &&
           finish_save_publish(journal);
}

bool hub_save_publish(const char *stage, const char *destination, bool existed, bool *pending)
{
    char next[TREE_PATH_SIZE], previous[TREE_PATH_SIZE], journal[TREE_PATH_SIZE], temp[TREE_PATH_SIZE];
    *pending = false;
    if (!child_path(next, stage, "next") || !child_path(previous, stage, "previous") ||
        !child_path(journal, stage, "publishing") || !child_path(temp, stage, "intent"))
        return false;
    const char *leaf = strrchr(destination, '/');
    leaf = leaf ? leaf + 1 : destination;
    if (existed && hub_copy_dir(destination, previous))
        return false;
    FILE *file = fopen(temp, "wbx");
    if (!file)
        return false;
    bool written = fputc(existed ? '1' : '0', file) != EOF && fputs(leaf, file) != EOF;
    if (fclose(file) || !written || !save_flush() || rename(temp, journal))
        return false;
    *pending = true;
    if (!save_flush())
        return false;
    if ((!existed || remove_save_tree(destination)) &&
        (!rename(next, destination) || !hub_copy_dir(next, destination))) {
        if (!finish_save_publish(journal))
            return false;
        *pending = false;
        return true;
    }
    int failure = errno;
    if (rollback_save_publish(destination, previous, journal, existed))
        *pending = false;
    errno = failure;
    return false;
}

bool hub_save_recover(const char *destination)
{
    char parent[TREE_PATH_SIZE], stage[TREE_PATH_SIZE], journal[TREE_PATH_SIZE], previous[TREE_PATH_SIZE];
    const char *slash = strrchr(destination, '/');
    const char *leaf = slash ? slash + 1 : destination;
    int n = slash ? snprintf(parent, sizeof(parent), "%.*s", (int)(slash - destination), destination)
                  : snprintf(parent, sizeof(parent), ".");
    if (n < 0 || (size_t)n >= sizeof(parent)) {
        errno = ENAMETOOLONG;
        return false;
    }
    DIR *dir = opendir(*parent ? parent : "/");
    if (!dir)
        return errno == ENOENT;
    char **stage_names = NULL;
    size_t stage_count = 0, stage_cap = 0;
    bool ok = true;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            ok = !errno;
            break;
        }
        const char *name = entry->d_name;
        if (strlen(name) != 16 || strncmp(name, ".save-stage-", 12) ||
            strspn(name + 12, "0123456789") != 4)
            continue;
        if (stage_count == stage_cap) {
            size_t next = stage_cap ? stage_cap * 2 : 8;
            char **grown = realloc(stage_names, next * sizeof(*stage_names));
            if (!grown) {
                errno = ENOMEM;
                ok = false;
                break;
            }
            stage_names = grown;
            stage_cap = next;
        }
        char *copy = strdup(name);
        if (!copy) {
            errno = ENOMEM;
            ok = false;
            break;
        }
        stage_names[stage_count++] = copy;
    }
    int saved = errno;
    closedir(dir);
    if (ok) {
        for (size_t i = 0; i < stage_count; ++i) {
            if (!child_path(stage, parent, stage_names[i]) || !child_path(journal, stage, "publishing") ||
                !child_path(previous, stage, "previous")) {
                saved = errno;
                ok = false;
                break;
            }
            FILE *file = fopen(journal, "rb");
            if (!file) {
                if (errno == ENOENT)
                    continue;
                saved = errno;
                ok = false;
                break;
            }
            int flag = fgetc(file);
            char target[HUB_NAME_SIZE];
            size_t length = fread(target, 1, sizeof(target), file);
            bool valid = (flag == '0' || flag == '1') && length && length < sizeof(target) && !ferror(file);
            fclose(file);
            if (!valid) {
                saved = EINVAL;
                ok = false;
                break;
            }
            if (strlen(leaf) != length || memcmp(leaf, target, length))
                continue;
            if (!rollback_save_publish(destination, previous, journal, flag == '1')) {
                saved = errno;
                ok = false;
                break;
            }
            remove_save_tree(stage);
        }
    }
    for (size_t i = 0; i < stage_count; ++i)
        free(stage_names[i]);
    free(stage_names);
    errno = saved;
    return ok;
}
