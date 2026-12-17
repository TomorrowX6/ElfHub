#ifndef ELFHUB_ONLINE_DOWNLOAD_H
#define ELFHUB_ONLINE_DOWNLOAD_H

#include "online_manifest.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool (*stopping)(void *);
    void (*report)(void *, uint64_t present, uint64_t received);
    void *context;
    char error[160];
} OnlineTransfer;

bool hub_online_access_enabled(void);
bool hub_online_set_access_enabled(bool enabled);
bool hub_online_worker_busy(void);

bool online_fetch_url_text(const char *url, size_t max_bytes, char **out_text, OnlineTransfer *tx);
bool online_fetch_manifest(const char *id, OnlineManifest *manifest, OnlineTransfer *tx);
bool online_fetch_verified_to(const char *id, const OnlineEntry *entry, const char *dest_path, OnlineTransfer *tx);
bool online_verify_sha256(const char *path, const char expected_hex[ONLINE_SHA_SIZE], OnlineTransfer *tx);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_ONLINE_DOWNLOAD_H */
