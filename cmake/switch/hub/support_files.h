#ifndef ELFHUB_SUPPORT_FILES_H
#define ELFHUB_SUPPORT_FILES_H

#include "model.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t games_bytes;
    uint64_t saves_bytes;
    uint64_t backups_bytes;
    uint64_t cache_bytes;
    uint64_t total_bytes;
} HubStorageSummary;

void hub_support_record_error(const char *root, const HubGame *game, const char *detail);
bool hub_support_storage_scan(const char *root, HubStorageSummary *out);
bool hub_support_clear_cache(const char *root);
bool hub_support_clear_logs(const char *root);
void hub_support_format_bytes(uint64_t bytes, char out[32]);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_SUPPORT_FILES_H */
