#ifndef ELFHUB_SWITCH_CONTROLLER_PROFILE_H
#define ELFHUB_SWITCH_CONTROLLER_PROFILE_H

#include "model.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CP_UP = 0,
    CP_DOWN,
    CP_LEFT,
    CP_RIGHT,
    CP_A,
    CP_B,
    CP_X,
    CP_Y,
    CP_L,
    CP_R,
    CP_ZL,
    CP_ZR,
    CP_MINUS,
    CP_PLUS,
    CP_LSTICK,
    CP_RSTICK,
    CP_BUTTONS
} ControllerButton;

enum {
    CP_COLUMNS = 16,
    CP_ROWS = 9,
    CP_TOUCH_BUTTONS = 8,
    CP_DEADZONE_DEFAULT = 20,
    CP_DEADZONE_MAX = 90,
    CP_SENSITIVITY_DEFAULT = 100,
    CP_SENSITIVITY_MIN = 25,
    CP_SENSITIVITY_MAX = 300,
};

typedef struct {
    uint8_t button;
    uint8_t column;
    uint8_t row;
} ControllerTouchButton;

typedef struct {
    bool touch_enabled;
    uint8_t deadzone_pct;
    uint16_t sensitivity_pct;
    uint8_t binding[CP_BUTTONS];
    ControllerTouchButton touch[CP_TOUCH_BUTTONS];
} ControllerProfile;

typedef enum {
    CP_DEFAULTS = 0,
    CP_GLOBAL,
    CP_GAME,
    CP_UNREADABLE
} ControllerProfileScope;

extern const char *const controller_button_names[CP_BUTTONS + 1];

void controller_profile_defaults(ControllerProfile *profile);
ControllerProfileScope controller_profile_load(const char *root, const HubGame *game, ControllerProfile *profile);
bool controller_profile_save(const char *root, const HubGame *game, const ControllerProfile *profile);
bool controller_profile_reset(const char *root, const HubGame *game);
uint32_t controller_profile_map(const ControllerProfile *profile, uint32_t physical);
int controller_profile_hit(const ControllerProfile *profile, float x, float y);
bool controller_profile_move(ControllerProfile *profile, size_t slot, unsigned column, unsigned row);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_SWITCH_CONTROLLER_PROFILE_H */
