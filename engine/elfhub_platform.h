#ifndef ELFHUB_PLATFORM_H
#define ELFHUB_PLATFORM_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

struct SDL_Window;
struct SDL_Renderer;
union SDL_Event;

#ifdef ELFHUB_IOS
void elfhub_ios_begin_window(struct SDL_Window *window);
void elfhub_ios_end_window(struct SDL_Window *window);
void elfhub_ios_set_background_hook(void (*hook)(int background));
void elfhub_ios_set_audio_retry_hook(void (*hook)(void));
void elfhub_ios_tick(void);
void elfhub_ios_set_runtime_state(int skip_active, int auto_active, int speed, int movie_playing);
#endif

#ifdef ELFHUB_SWITCH
void elfhub_switch_runtime_init(const char *engine_id, const char *game_name,
                                struct SDL_Window *window, struct SDL_Renderer *renderer,
                                int logical_w, int logical_h);
void elfhub_switch_runtime_fini(void);
int  elfhub_switch_runtime_handle_event(const union SDL_Event *ev);
int  elfhub_switch_runtime_tick(int *out_paused);
void elfhub_switch_runtime_present_overlay(struct SDL_Renderer *renderer);
bool elfhub_switch_runtime_overlay_dirty(void);
void elfhub_switch_set_launch_error(const char *message);
#endif

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_PLATFORM_H */
