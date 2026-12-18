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

typedef enum {
    WEBDAV_OP_NONE = 0,
    WEBDAV_OP_TEST,
    WEBDAV_OP_SYNC,
    WEBDAV_OP_EXIT_UPLOAD,
} HubWebDavOp;

typedef struct {
    HubWebDavOp op;
    bool ok;
    char message[160];
} HubWebDavResult;

void hub_webdav_defaults(HubWebDavConfig *cfg);
bool hub_webdav_config_load(const char *root, HubWebDavConfig *cfg);
bool hub_webdav_config_save(const char *root, const HubWebDavConfig *cfg);

bool hub_webdav_worker_busy(void);
bool hub_webdav_test_connection(const HubWebDavConfig *cfg, char error[160]);
bool hub_webdav_sync_game(const char *root, const HubGame *game, bool upload_only, char status[160]);
void hub_webdav_sync_before_launch(const char *root, const HubGame *game);
void hub_webdav_start_exit_upload(const char *root, const HubGame *game);

bool hub_webdav_start_test(const HubWebDavConfig *cfg);
bool hub_webdav_start_sync(const char *root, const HubGame *game, bool upload_only);
bool hub_webdav_consume_result(HubWebDavResult *out);
void hub_webdav_cancel(void);
void hub_webdav_cancel_and_join(void);

/* Parsing helpers exposed for host unit tests */
bool hub_webdav_extract_xml_text(const char *start, const char *end,
                                 const char *local_name, char *out, size_t cap);
bool hub_webdav_href_is_self(const char *remote_url, const char *href);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_WEBDAV_SYNC_H */
