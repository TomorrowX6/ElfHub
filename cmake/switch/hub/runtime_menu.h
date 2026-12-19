#ifndef ELFHUB_SWITCH_RUNTIME_MENU_H
#define ELFHUB_SWITCH_RUNTIME_MENU_H

#include "model.h"
#include <SDL.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    RT_INPUT_UP     = 1u << 0,
    RT_INPUT_DOWN   = 1u << 1,
    RT_INPUT_LEFT   = 1u << 2,
    RT_INPUT_RIGHT  = 1u << 3,
    RT_INPUT_ACCEPT = 1u << 4,
    RT_INPUT_BACK   = 1u << 5,
};

typedef enum {
    RT_ACT_RESUME = 0,
    RT_ACT_SCREENSHOT,
    RT_ACT_SKIP,
    RT_ACT_AUTO,
    RT_ACT_SPEED,
    RT_ACT_AUDIO_MIXER,
    RT_ACT_AUDIO_MASTER,
    RT_ACT_AUDIO_BGM,
    RT_ACT_AUDIO_SE,
    RT_ACT_AUDIO_VOICE,
    RT_ACT_AUDIO_RESET,
    RT_ACT_AUDIO_BACK,
    RT_ACT_QUICKSAVE,
    RT_ACT_QUICKLOAD,
    RT_ACT_BACKLOG,
    RT_ACT_SAVE,
    RT_ACT_LOAD,
    RT_ACT_CONFIG,
    RT_ACT_RETURN_TITLE,
    RT_ACT_EXIT_HUB,
} RuntimeMenuAction;

typedef struct {
    bool is_ai6;
    bool skip_active;
    bool auto_active;
    int speed; /* 1..4 */
    HubAudioMixerConfig audio;
    bool (*on_action)(void *ctx, RuntimeMenuAction action, int delta, char status[96], bool *request_exit);
    void *ctx;
} RuntimeMenuHost;

void runtime_menu_init(const char *engine_id, const char *game_name, const RuntimeMenuHost *host);
void runtime_menu_fini(void);
void runtime_menu_open(void);
void runtime_menu_close(void);
bool runtime_menu_is_open(void);
bool runtime_menu_overlay_dirty(void);
void runtime_menu_show_toast(const char *message);

/* Step menu navigation/actions using edge+repeat input bitmask. Returns true if exit-to-Hub requested. */
bool runtime_menu_step(unsigned held_mask, unsigned edge_mask, const RuntimeMenuHost *host);

/* Render active menu panel and/or toast onto SDL_Renderer. */
void runtime_menu_present(SDL_Renderer *renderer, const RuntimeMenuHost *host);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_SWITCH_RUNTIME_MENU_H */
