/* Embedded lifecycle state, touch/pointer bridge, non-JNI C commands, and Android JNI hooks. */

#include "ai5_android.h"
#include "ai5_bridge.h"
#include "ai5_encoding.h"
#include "cursor.h"
#include "gfx.h"

#include <SDL.h>
#include <string.h>

#ifdef __ANDROID__
#include <jni.h>
#include <android/log.h>
#include "mixer.h"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, "ElfHub-AI5", __VA_ARGS__)
#else
#define ALOGI(...) ((void)0)
#endif

atomic_bool g_ai5_quit_requested = false;
atomic_bool g_ai5_skip_active = false;
atomic_bool g_app_backgrounded = false;

jmp_buf g_ai5_exit_jmp;
bool g_ai5_exit_jmp_active = false;
int g_ai5_exit_code = 0;

static atomic_bool g_touch_active = false;
static atomic_uint g_touch_x = 0;
static atomic_uint g_touch_y = 0;
static atomic_uint g_touch_tap_seq = 0;

void ai5_android_reset_state(void)
{
	atomic_store(&g_ai5_quit_requested, false);
	atomic_store(&g_ai5_skip_active, false);
	atomic_store(&g_app_backgrounded, false);
	atomic_store(&g_touch_active, false);
	atomic_store(&g_touch_x, 0);
	atomic_store(&g_touch_y, 0);
	atomic_store(&g_touch_tap_seq, 0);
	cursor_record_pos(0, 0);
	g_ai5_exit_code = 0;
}

void ai5_touch_set_pos(unsigned x, unsigned y)
{
	atomic_store(&g_touch_x, x);
	atomic_store(&g_touch_y, y);
	atomic_store(&g_touch_active, true);
	cursor_record_pos(x, y);
}

bool ai5_touch_get_pos(unsigned *x_out, unsigned *y_out)
{
	if (!atomic_load(&g_touch_active))
		return false;
	if (x_out) *x_out = atomic_load(&g_touch_x);
	if (y_out) *y_out = atomic_load(&g_touch_y);
	return true;
}

void ai5_touch_clear_active(void)
{
	atomic_store(&g_touch_active, false);
}

void ai5_touch_mark_tap(void)
{
	atomic_fetch_add(&g_touch_tap_seq, 1u);
}

uint32_t ai5_touch_get_tap_seq(void)
{
	return (uint32_t)atomic_load(&g_touch_tap_seq);
}

static void ai5_clamp_logical_pos(int logical_x, int logical_y, unsigned *out_x, unsigned *out_y)
{
	int max_x = gfx_view.w > 0 ? (int)gfx_view.w - 1 : 0;
	int max_y = gfx_view.h > 0 ? (int)gfx_view.h - 1 : 0;
	if (logical_x < 0) logical_x = 0;
	if (logical_y < 0) logical_y = 0;
	if (logical_x > max_x) logical_x = max_x;
	if (logical_y > max_y) logical_y = max_y;
	*out_x = (unsigned)logical_x;
	*out_y = (unsigned)logical_y;
}

void ai5_cmd_send_key(int sdl_keycode, int pressed)
{
	SDL_Event ev;
	memset(&ev, 0, sizeof(ev));
	ev.type = pressed ? SDL_KEYDOWN : SDL_KEYUP;
	ev.key.type = ev.type;
	ev.key.state = pressed ? SDL_PRESSED : SDL_RELEASED;
	ev.key.windowID = 0;
	ev.key.keysym.sym = (SDL_Keycode)sdl_keycode;
	ev.key.keysym.scancode = SDL_GetScancodeFromKey((SDL_Keycode)sdl_keycode);
	SDL_PushEvent(&ev);
}

void ai5_cmd_toggle_skip(void)
{
	bool prev = atomic_load(&g_ai5_skip_active);
	bool next = !prev;
	atomic_store(&g_ai5_skip_active, next);
	ALOGI("ai5_cmd_toggle_skip -> %s", next ? "ON" : "OFF");
}

void ai5_cmd_set_skip(int on)
{
	atomic_store(&g_ai5_skip_active, on != 0);
	ALOGI("ai5_cmd_set_skip -> %s", on ? "ON" : "OFF");
}

int ai5_cmd_get_skip_state(void)
{
	return atomic_load(&g_ai5_skip_active) ? 1 : 0;
}

void ai5_cmd_quit(void)
{
	ALOGI("ai5_cmd_quit requested");
	atomic_store(&g_ai5_quit_requested, true);
	SDL_Event ev;
	memset(&ev, 0, sizeof(ev));
	ev.type = SDL_QUIT;
	SDL_PushEvent(&ev);
}

void ai5_cmd_set_encoding(const char *enc)
{
	enum ai5_encoding parsed = ai5_encoding_parse(enc);
	ai5_encoding_set(parsed);
	ALOGI("ai5_cmd_set_encoding -> %d (%s)", (int)parsed, ai5_encoding_name(parsed));
}

void ai5_cmd_save_screenshot(const char *path)
{
	gfx_request_screenshot(path);
}

void ai5_inject_pointer_move(int logical_x, int logical_y)
{
	unsigned lx = 0, ly = 0;
	ai5_clamp_logical_pos(logical_x, logical_y, &lx, &ly);
	ai5_touch_set_pos(lx, ly);
	cursor_mark_dirty();

	SDL_Event ev;
	memset(&ev, 0, sizeof(ev));
	ev.type = SDL_MOUSEMOTION;
	ev.motion.type = SDL_MOUSEMOTION;
	ev.motion.windowID = 0;
	ev.motion.which = AI5_INJECTED_MOUSE_ID;
	ev.motion.x = (Sint32)lx;
	ev.motion.y = (Sint32)ly;
	SDL_PushEvent(&ev);
}

void ai5_inject_mouse_button(int button, int pressed, int logical_x, int logical_y)
{
	unsigned lx = 0, ly = 0;
	if (logical_x >= 0 && logical_y >= 0) {
		ai5_clamp_logical_pos(logical_x, logical_y, &lx, &ly);
		ai5_touch_set_pos(lx, ly);
		cursor_mark_dirty();
	} else {
		cursor_get_last_pos(&lx, &ly);
	}
	if (pressed && button == SDL_BUTTON_LEFT)
		ai5_touch_mark_tap();

	SDL_Event ev;
	memset(&ev, 0, sizeof(ev));
	ev.type = pressed ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
	ev.button.type = ev.type;
	ev.button.windowID = 0;
	ev.button.which = AI5_INJECTED_MOUSE_ID;
	ev.button.button = (Uint8)button;
	ev.button.state = pressed ? SDL_PRESSED : SDL_RELEASED;
	ev.button.clicks = 1;
	ev.button.x = (Sint32)lx;
	ev.button.y = (Sint32)ly;
	SDL_PushEvent(&ev);
}

void ai5_inject_mouse_wheel(int delta_y)
{
	SDL_Event ev;
	memset(&ev, 0, sizeof(ev));
	ev.type = SDL_MOUSEWHEEL;
	ev.wheel.type = SDL_MOUSEWHEEL;
	ev.wheel.windowID = 0;
	ev.wheel.which = AI5_INJECTED_MOUSE_ID;
	ev.wheel.y = (Sint32)delta_y;
	ev.wheel.direction = SDL_MOUSEWHEEL_NORMAL;
	SDL_PushEvent(&ev);
}

#ifdef __ANDROID__

JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi5SendKey(
		JNIEnv *env, jclass clazz, jint sdlKeycode, jboolean down)
{
	(void)env;
	(void)clazz;
	ai5_cmd_send_key((int)sdlKeycode, down ? 1 : 0);
}

JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi5ToggleSkip(
		JNIEnv *env, jclass clazz)
{
	(void)env;
	(void)clazz;
	ai5_cmd_toggle_skip();
}

JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi5Quit(
		JNIEnv *env, jclass clazz)
{
	(void)env;
	(void)clazz;
	ai5_cmd_quit();
}

JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi5SetEncoding(
		JNIEnv *env, jclass clazz, jint enc)
{
	(void)env;
	(void)clazz;
	ai5_cmd_set_encoding(ai5_encoding_name((enum ai5_encoding)enc));
}

JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi5SetUserAudioBus(
		JNIEnv *env, jclass clazz, jint bus, jfloat gain, jboolean muted)
{
	(void)env;
	(void)clazz;
	mixer_set_user_bus((int)bus, (float)gain, muted ? 1 : 0);
}

#endif /* __ANDROID__ */
