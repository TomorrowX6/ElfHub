#ifndef ELFHUB_INSTALL_TRANSACTION_H
#define ELFHUB_INSTALL_TRANSACTION_H

#include "model.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char root[HUB_PATH_SIZE];
    char stage[HUB_PATH_SIZE];
    char dest[HUB_PATH_SIZE];
    char backup[HUB_PATH_SIZE];
    char journal[HUB_PATH_SIZE];
    HubGame game;
    bool active;
} HubInstallTx;

/* Validate a relative path from an archive or manifest (blocks /, .., \, control chars). */
bool hub_install_relative_path(const char *rel);

/* Begin an atomic install transaction for (engine, folder_name) under root. */
bool hub_install_begin(HubInstallTx *tx, const char *root, HubEngine engine, const char *name);

/* Atomically commit staged files into games/<name> (with rollback backup if replacing). */
bool hub_install_commit(HubInstallTx *tx);

/* Abort transaction and clean up private staging directory. */
void hub_install_abort(HubInstallTx *tx);

/* Recover/cleanup any interrupted install transactions on startup. */
bool hub_install_recover(const char *root);

/* Returns true if this game directory has an incomplete/uncommitted staging journal. */
bool hub_install_pending(const char *root, const HubGame *game);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_INSTALL_TRANSACTION_H */
