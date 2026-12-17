#ifndef ELFHUB_FS_UTIL_H
#define ELFHUB_FS_UTIL_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Join base + "/" + rel safely into out (returns false if truncated or invalid). */
bool hub_join(char *out, size_t cap, const char *base, const char *rel);

/* Create directory and all missing parent components (supports sdmc:/ and /). */
bool hub_mkdir_p(const char *path);

/* Copy directory tree to a new destination without modifying source. */
int hub_copy_dir(const char *source, const char *destination);

/* Move/publish a private staging directory to a new path, falling back to copy+delete. */
int hub_rename_dir(const char *source, const char *destination);

/* Recursively remove a file, symlink, or directory tree safely. */
bool hub_remove_tree(const char *path);

/* Atomically replace file destination with tmp_path (supports FAT32/sdmc rename rules). */
bool hub_atomic_replace_file(const char *tmp_path, const char *dst_path);

/* Atomically write a small byte buffer to dst_path via .tmp + replace. */
bool hub_atomic_write_file(const char *dst_path, const void *data, size_t len);

/* Transactional save directory publish and interrupted-publish recovery. */
bool hub_save_recover(const char *destination);
bool hub_save_publish(const char *stage, const char *destination, bool existed, bool *pending);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_FS_UTIL_H */
