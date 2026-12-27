#ifndef AI6_ARC_H
#define AI6_ARC_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef struct {
    char name[261];
    uint32_t packed;
    uint32_t size;
    uint64_t offset;
} Ai6ArcEntry;

typedef struct {
    FILE *fp;
    char dir[512];
    char stem[128];
    uint32_t count;
    Ai6ArcEntry *entries;
    int encode_mode; /* -1 = auto (packed != size), 0 = raw (Encode=0), 1 = LZSS (Encode=1) */
    /* Open-addressed case-insensitive lookup hash tables (UINT32_MAX = empty) */
    uint32_t *rel_ht;
    uint32_t *base_ht;
    uint32_t  ht_mask;
    char     *norm_buf;
    uint32_t *norm_off;
} Ai6Archive;

/* Optional ZIP overlay (e.g. xermaoarchive.bin for Chinese translation RMTs). */
typedef struct {
    char name[261];
    uint16_t method;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint64_t local_header_off;
} Ai6ZipEntry;

typedef struct {
    FILE *fp;
    uint64_t file_len;
    uint32_t count;
    Ai6ZipEntry *entries;
    /* Open-addressed case-insensitive lookup hash tables (UINT32_MAX = empty) */
    uint32_t *rel_ht;
    uint32_t *base_ht;
    uint32_t  ht_mask;
    char     *norm_buf;
    uint32_t *norm_off;
} Ai6ZipOverlay;

int  ai6_arc_open(Ai6Archive *arc, const char *path);
void ai6_arc_close(Ai6Archive *arc);
void ai6_arc_set_encode_mode(Ai6Archive *arc, int encode_mode);
int  ai6_arc_find(const Ai6Archive *arc, const char *name);
int  ai6_arc_read_index(Ai6Archive *arc, uint32_t index, uint8_t **out_data, size_t *out_size);
int  ai6_arc_read_index_raw(Ai6Archive *arc, uint32_t index, uint8_t **out_data, size_t *out_size);
/* Reads by name with loose-file override + optional ZIP overlay + archive fallback. */
int  ai6_arc_read_name(Ai6Archive *arc, Ai6ZipOverlay *zip_overlay, const char *name,
                       uint8_t **out_data, size_t *out_size);
int  ai6_arc_read_loose(const char *dir, const char *stem, const char *name,
                        uint8_t **out_data, size_t *out_size);

int  ai6_zip_open(Ai6ZipOverlay *zip, const char *path);
void ai6_zip_close(Ai6ZipOverlay *zip);
int  ai6_zip_has_name(const Ai6ZipOverlay *zip, const char *name);
int  ai6_zip_read_name(Ai6ZipOverlay *zip, const char *name, uint8_t **out_data, size_t *out_size);
int  ai6_zip_has_game_assets(const Ai6ZipOverlay *zip);

/* Case-insensitive path lookup inside a directory. Returns 0 and writes full_path on match. */
int  ai6_find_file_ci(const char *dir, const char *name, char *out_path, size_t out_cap);

/* Directory snapshot cache control (exclude writable save dirs; clear between game sessions). */
void ai6_arc_set_nocache_dir(const char *dir);
void ai6_arc_clear_dir_cache(void);

#endif /* AI6_ARC_H */
