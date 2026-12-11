/* Android lifecycle state, touch cursor bridge, and JNI hooks for ElfHub AI5WIN. */

#include "ai5_android.h"
#include "ai5_encoding.h"

#include <SDL.h>
#include <string.h>

#ifdef __ANDROID__
#include <jni.h>
#include <android/log.h>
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
	g_ai5_exit_code = 0;
}

void ai5_touch_set_pos(unsigned x, unsigned y)
{
	atomic_store(&g_touch_x, x);
	atomic_store(&g_touch_y, y);
	atomic_store(&g_touch_active, true);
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

#ifdef __ANDROID__

JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi5SendKey(
		JNIEnv *env, jclass clazz, jint sdlKeycode, jboolean down)
{
	(void)env;
	(void)clazz;
	SDL_Event ev;
	memset(&ev, 0, sizeof(ev));
	ev.type = down ? SDL_KEYDOWN : SDL_KEYUP;
	ev.key.type = ev.type;
	ev.key.state = down ? SDL_PRESSED : SDL_RELEASED;
	ev.key.windowID = 0;
	ev.key.keysym.sym = (SDL_Keycode)sdlKeycode;
	ev.key.keysym.scancode = SDL_GetScancodeFromKey((SDL_Keycode)sdlKeycode);
	SDL_PushEvent(&ev);
}

JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi5ToggleSkip(
		JNIEnv *env, jclass clazz)
{
	(void)env;
	(void)clazz;
	bool prev = atomic_load(&g_ai5_skip_active);
	bool next = !prev;
	atomic_store(&g_ai5_skip_active, next);
	ALOGI("nativeAi5ToggleSkip -> %s", next ? "ON" : "OFF");
}

JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi5Quit(
		JNIEnv *env, jclass clazz)
{
	(void)env;
	(void)clazz;
	ALOGI("nativeAi5Quit requested");
	atomic_store(&g_ai5_quit_requested, true);
	SDL_Event ev;
	memset(&ev, 0, sizeof(ev));
	ev.type = SDL_QUIT;
	SDL_PushEvent(&ev);
}

JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi5SetEncoding(
		JNIEnv *env, jclass clazz, jint enc)
{
	(void)env;
	(void)clazz;
	ai5_encoding_set((enum ai5_encoding)enc);
	ALOGI("nativeAi5SetEncoding -> %d (%s)", (int)enc, ai5_encoding_name((enum ai5_encoding)enc));
}

#endif /* __ANDROID__ */
