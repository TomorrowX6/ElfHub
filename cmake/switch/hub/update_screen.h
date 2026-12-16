#ifndef ELFHUB_UPDATE_SCREEN_H
#define ELFHUB_UPDATE_SCREEN_H

#include "hub.h"

#ifdef __cplusplus
extern "C" {
#endif

void hub_start_update_check(void);
void hub_poll_update_check(HubApp *app);
void hub_stop_update_check(void);
bool hub_update_worker_busy(void);
bool hub_update_install_busy(void);
void hub_update_cancel_and_join(void);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_UPDATE_SCREEN_H */
