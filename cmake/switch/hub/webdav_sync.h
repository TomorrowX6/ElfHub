#ifndef ELFHUB_WEBDAV_SYNC_H
#define ELFHUB_WEBDAV_SYNC_H

#include "model.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool enabled;
    bool auto_sync;
    char url[512];
    char username[128];
    char password[128];
    char remote_dir[128];
} HubWebDavConfig;

void hub_webdav_defaults(HubWebDavConfig *cfg);
bool hub_webdav_config_load(const char *root, HubWebDavConfig *cfg);
bool hub_webdav_config_save(const char *root, const HubWebDavConfig *cfg);

bool hub_webdav_worker_busy(void);
bool hub_webdav_test_connection(const HubWebDavConfig *cfg, char error[160]);
bool hub_webdav_sync_game(const char *root, const HubGame *game, bool upload_only, char status[160]);
void hub_webdav_sync_before_launch(const char *root, const HubGame *game);
void hub_webdav_start_exit_upload(const char *root, const HubGame *game);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_WEBDAV_SYNC_H */
