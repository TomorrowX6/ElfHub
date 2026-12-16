#ifndef ELFHUB_ONLINE_INSTALL_H
#define ELFHUB_ONLINE_INSTALL_H

#include "model.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ONLINE_JOB_IDLE = 0,
    ONLINE_JOB_RUNNING,
    ONLINE_JOB_PAUSED,
    ONLINE_JOB_DONE,
    ONLINE_JOB_FAILED,
} OnlineJobState;

typedef struct {
    OnlineJobState state;
    char slug[64];
    char title[128];
    char detail[160];
    char error[160];
    uint64_t done_bytes;
    uint64_t total_bytes;
    unsigned permille;
    HubGame installed_game;
} OnlineJobStatus;

bool online_install_start(const char *slug, const char *display_title, HubEngine expected_engine);
void online_install_pause(void);
void online_install_cancel(void);
void online_install_cancel_and_join(void);
void online_install_status(OnlineJobStatus *out);
bool online_install_consume_finished(OnlineJobStatus *out);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_ONLINE_INSTALL_H */
