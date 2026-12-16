#ifndef ELFHUB_ONLINE_MANIFEST_H
#define ELFHUB_ONLINE_MANIFEST_H

#include "model.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ONLINE_CDN_ROOT "https://elf.000.moe"
#define ONLINE_SHA_SIZE 65
#define ONLINE_FILE_LIMIT UINT64_C(4294967295)
#define ONLINE_MANIFEST_LIMIT (4 * 1024 * 1024)
#define ONLINE_URL_SIZE 2048
#define ONLINE_ETAG_SIZE 192
#define ONLINE_MARKER HUB_ONLINE_MARKER

typedef struct {
    char *path;
    char *key;
    char sha256[ONLINE_SHA_SIZE];
    uint64_t size;
    size_t order;
    bool extract;
} OnlineEntry;

typedef struct {
    char folder[HUB_NAME_SIZE];
    char game_name[HUB_NAME_SIZE];
    OnlineEntry *files;
    size_t count;
    uint64_t total;
    uint64_t direct_bytes;
} OnlineManifest;

bool online_manifest_parse(const char *json, OnlineManifest *manifest);
void online_manifest_free(OnlineManifest *manifest);
bool online_payload_url(const char *id, const char *key, char url[ONLINE_URL_SIZE]);
bool online_is_cn_patch_entry(const OnlineEntry *entry);
bool online_strong_etag(const char *value);
bool online_content_range(const char *value, uint64_t start, uint64_t size);
bool online_resume_matches(const char *range, const char *tag, const char *previous_tag,
                           uint64_t start, uint64_t size);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_ONLINE_MANIFEST_H */
