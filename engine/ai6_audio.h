#ifndef AI6_AUDIO_H
#define AI6_AUDIO_H

#include "ai6_arc.h"
#include <stdint.h>

#define AI6_SE_CHANNELS 16

typedef struct Ai6Audio Ai6Audio;

Ai6Audio *ai6_audio_create(int headless);
void      ai6_audio_destroy(Ai6Audio *a);

void ai6_audio_set_archives(Ai6Audio *a, Ai6Archive *music, Ai6Archive *effect, Ai6Archive *voice);
void ai6_audio_set_extra_archives(Ai6Audio *a, Ai6Archive *patch_arcs, int patch_count,
                                  Ai6Archive *extra_arcs, int extra_count);
void ai6_audio_set_zip_overlay(Ai6Audio *a, Ai6ZipOverlay *zip);
void ai6_audio_set_volumes(Ai6Audio *a, int bgm_vol, int se_vol, int voice_vol);
void ai6_audio_set_enables(Ai6Audio *a, int bgm_on, int se_on, int voice_on);
void ai6_audio_set_user_bus(int bus, float linear_gain, int muted);
void ai6_audio_get_user_bus(int bus, float *gain_out, int *muted_out);

int  ai6_audio_decode_wav(const uint8_t *data, size_t size, int16_t **out_pcm, size_t *out_frames);

int  ai6_audio_bgm_play(Ai6Audio *a, const char *name, int loop);
void ai6_audio_bgm_stop(Ai6Audio *a);
void ai6_audio_bgm_fade(Ai6Audio *a, int frames);
void ai6_audio_bgm_fade_in(Ai6Audio *a, int frames);
int  ai6_audio_bgm_playing(Ai6Audio *a);

int  ai6_audio_se_play(Ai6Audio *a, int ch, const char *name, int loop);
void ai6_audio_se_stop(Ai6Audio *a, int ch);
void ai6_audio_se_fade(Ai6Audio *a, int ch, int frames);
void ai6_audio_se_fade_in(Ai6Audio *a, int ch, int frames);
int  ai6_audio_se_playing(Ai6Audio *a, int ch);

int  ai6_audio_voice_play(Ai6Audio *a, const char *name);
void ai6_audio_voice_stop(Ai6Audio *a);
void ai6_audio_voice_fade(Ai6Audio *a, int frames);
void ai6_audio_voice_fade_in(Ai6Audio *a, int frames);
int  ai6_audio_voice_playing(Ai6Audio *a);

void ai6_audio_pause_all(Ai6Audio *a, int paused);
void ai6_audio_set_paused(Ai6Audio *a, int paused);
void ai6_audio_retry_device(Ai6Audio *a);
void ai6_audio_reap_stopped(Ai6Audio *a);

#endif /* AI6_AUDIO_H */
