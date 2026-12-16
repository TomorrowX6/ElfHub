#ifndef ELFHUB_SWITCH_CONTROLLER_RUNTIME_H
#define ELFHUB_SWITCH_CONTROLLER_RUNTIME_H

#include <SDL.h>
#include "controller_profile.h"

#ifdef __cplusplus
extern "C" {
#endif

void switch_controls_load(const char *engine, const char *game_folder);
void switch_controls_set_initial_speed(int speed);
void switch_controls_release_touch(void);
bool switch_controls_touch_enabled(void);
float switch_controls_deadzone(void);
float switch_controls_sensitivity(void);
uint32_t switch_controls_buttons(uint32_t physical);
uint32_t switch_controls_gamecontroller(SDL_GameController *controller);
bool switch_controls_touch(const SDL_Event *event);
void switch_controls_draw_sdl(SDL_Renderer *renderer);
bool elfhub_switch_runtime_overlay_dirty(void);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_SWITCH_CONTROLLER_RUNTIME_H */
