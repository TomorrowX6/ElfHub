#ifndef AI5_COMPAT_ANDROID_H
#define AI5_COMPAT_ANDROID_H

#include "ai5_platform.h"

#include <setjmp.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#define AI5_INJECTED_MOUSE_ID 0xE1F00001u

#ifdef __cplusplus
extern "C" {
#endif

extern atomic_bool g_ai5_quit_requested;
extern atomic_bool g_ai5_skip_active;
extern atomic_bool g_app_backgrounded;

extern jmp_buf g_ai5_exit_jmp;
extern bool g_ai5_exit_jmp_active;
extern int g_ai5_exit_code;

void ai5_android_reset_state(void);

void ai5_touch_set_pos(unsigned x, unsigned y);
bool ai5_touch_get_pos(unsigned *x_out, unsigned *y_out);
void ai5_touch_clear_active(void);
void ai5_touch_mark_tap(void);
uint32_t ai5_touch_get_tap_seq(void);

void mixer_pause(bool pause);
void mixer_process_pending_retry(void);
void mixer_fini(void);

#ifdef __cplusplus
}
#endif

#endif /* AI5_COMPAT_ANDROID_H */
