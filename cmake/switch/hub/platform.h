#ifndef ELFHUB_HUB_PLATFORM_H
#define ELFHUB_HUB_PLATFORM_H

#include "model.h"

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __SWITCH__
#include <switch.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct HubApp HubApp;

const char *hub_root(void);
bool hub_asset_path(char out[HUB_PATH_SIZE], const char *rel);
uint64_t hub_monotonic_ns(void);

const char *hub_browse_root(void);
bool hub_is_absolute_browse_path(const char *path);
bool hub_engine_path(char out[HUB_PATH_SIZE], HubEngine engine);
const char *hub_platform_badge(void);
const char *hub_platform_name(void);
const char *hub_storage_label(void);

bool hub_socket_acquire(void);
void hub_socket_release(void);

#ifdef __SWITCH__
typedef Sha256Context HubSha256;
#else
typedef struct {
    uint32_t state[8];
    uint64_t count;
    uint8_t buf[64];
} HubSha256;
#endif

void hub_sha256_init(HubSha256 *ctx);
void hub_sha256_update(HubSha256 *ctx, const void *data, size_t len);
void hub_sha256_final(HubSha256 *ctx, uint8_t hash[32]);

bool hub_open_url(const char *url);
/* Returns 0 = EN, 1 = JA, 2 = ZH */
int hub_system_language(void);

void hub_exit_lock(void);
void hub_exit_unlock(void);

/* Create a joinable worker thread with a 512 KiB stack (avoids 128 KiB Switch stack overflow). */
bool hub_thread_create(pthread_t *tid, void *(*fn)(void *), void *arg);

/* Safe tracked ROMFS lifecycle (main thread only on Switch; no-op on Linux host). */
bool hub_romfs_mount(void);
void hub_romfs_unmount(void);
bool hub_romfs_is_mounted(void);

typedef void (*HubLifecycleCallback)(bool exiting, void *userdata);

typedef struct HubLifecycleNode {
    HubLifecycleCallback callback;
    void *userdata;
    struct HubLifecycleNode *next;
    bool registered;
} HubLifecycleNode;

void hub_lifecycle_init(void);
void hub_lifecycle_fini(void);
void hub_lifecycle_register(HubLifecycleNode *node, HubLifecycleCallback cb, void *userdata);
void hub_lifecycle_unregister(HubLifecycleNode *node);
void hub_lifecycle_notify_exit(void);

void hub_curl_apply_ca(void *curl_handle);

bool hub_text_prompt(HubApp *app, const char *header, const char *guide,
                     const char *initial, bool numeric, char *out, size_t cap);

bool hub_launch_game(HubApp *app, const HubGame *game, char error[160]);

#ifdef ELFHUB_LINUX
void hub_platform_set_root_for_test(const char *root, const char *assets_dir);
void hub_platform_install_signals(void);
bool hub_platform_quit_requested(void);
#else
bool hub_sync_shared_switch_assets(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_HUB_PLATFORM_H */
