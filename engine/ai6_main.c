#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#if defined(ELFHUB_IOS) || defined(ELFHUB_SWITCH)
#ifndef SDL_MAIN_HANDLED
#define SDL_MAIN_HANDLED
#endif
#endif

#include "ai6_bridge.h"
#include "ai6_runtime.h"
#include "ai6_ai_translate.h"
#include "elfhub_platform.h"
#include <SDL.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifndef _WIN32
#include <pthread.h>
#endif

#ifdef __ANDROID__
#include <jni.h>
#include <android/log.h>
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO,  "ElfHub-AI6", __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN,  "ElfHub-AI6", __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, "ElfHub-AI6", __VA_ARGS__)
#else
#define ALOGI(...) do { fprintf(stderr, "[AI6] " __VA_ARGS__); fprintf(stderr, "\n"); } while (0)
#define ALOGW(...) do { fprintf(stderr, "[AI6 WARN] " __VA_ARGS__); fprintf(stderr, "\n"); } while (0)
#define ALOGE(...) do { fprintf(stderr, "[AI6 ERR] " __VA_ARGS__); fprintf(stderr, "\n"); } while (0)
#endif

static void log_crash_diag(const char *fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    ALOGE("%s", msg);
    ai6_write_crash_log(msg);
}

/* Thread-safe command queue from UI/bridge thread -> SDL engine loop */
typedef enum {
    CMD_NONE = 0,
    CMD_TOGGLE_SKIP,
    CMD_TOGGLE_AUTO,
    CMD_SET_SKIP,
    CMD_SET_AUTO,
    CMD_OPEN_BACKLOG,
    CMD_OPEN_SAVE,
    CMD_OPEN_LOAD,
    CMD_OPEN_CONFIG,
    CMD_QUICK_SAVE,
    CMD_QUICK_LOAD,
    CMD_SET_SPEED,
    CMD_RETURN_TITLE,
    CMD_SCREENSHOT,
    CMD_SEND_KEY,
    CMD_INJECT_POINTER_MOVE,
    CMD_INJECT_MOUSE_BUTTON,
    CMD_INJECT_MOUSE_WHEEL,
    CMD_QUIT
} EngineCmdType;

typedef struct {
    EngineCmdType type;
    int arg0;
    int arg1;
    int arg2;
    int arg3;
    char path[512];
} EngineCmd;

#define AI6_CMD_QUEUE_CAP 128

#ifndef _WIN32
static pthread_mutex_t g_cmd_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_render_mtx;
static pthread_once_t  g_render_mtx_once = PTHREAD_ONCE_INIT;

static void init_render_mtx(void) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_render_mtx, &attr);
    pthread_mutexattr_destroy(&attr);
}

static int  cmd_lock(void)      { pthread_mutex_lock(&g_cmd_mtx); return 1; }
static void cmd_unlock(void)    { pthread_mutex_unlock(&g_cmd_mtx); }
static void render_lock(void)   {
    pthread_once(&g_render_mtx_once, init_render_mtx);
    pthread_mutex_lock(&g_render_mtx);
}
static void render_unlock(void) {
    pthread_once(&g_render_mtx_once, init_render_mtx);
    pthread_mutex_unlock(&g_render_mtx);
}
#else
static SDL_mutex *g_cmd_mtx = NULL;
static int  cmd_lock(void)      { if (!g_cmd_mtx) return 0; SDL_LockMutex(g_cmd_mtx); return 1; }
static void cmd_unlock(void)    { if (g_cmd_mtx) SDL_UnlockMutex(g_cmd_mtx); }
static void render_lock(void)   {}
static void render_unlock(void) {}
#endif

static EngineCmd   g_cmds[AI6_CMD_QUEUE_CAP];
static int         g_cmd_head = 0;
static int         g_cmd_tail = 0;
static _Atomic int g_quit_requested = 0;
static _Atomic int g_app_paused = 0;
static _Atomic int g_skip_auto_state = 0;
static _Atomic int g_canvas_w = 0;
static _Atomic int g_canvas_h = 0;

#ifdef ELFHUB_IOS
static pthread_mutex_t g_ios_audio_mtx = PTHREAD_MUTEX_INITIALIZER;
static Ai6Audio       *g_ios_active_audio = NULL;
static Ai6Runtime     *g_ios_active_rt = NULL;
static int             g_ios_bg_flushed = 0;
static _Atomic int     g_ios_audio_retry_pending = 0;

static void ios_set_active_audio(Ai6Audio *audio) {
    pthread_mutex_lock(&g_ios_audio_mtx);
    g_ios_active_audio = audio;
    if (audio && atomic_load(&g_app_paused)) {
        ai6_audio_set_paused(audio, 1);
    }
    pthread_mutex_unlock(&g_ios_audio_mtx);
}

static void ios_set_active_rt(Ai6Runtime *rt) {
    pthread_mutex_lock(&g_ios_audio_mtx);
    g_ios_active_rt = rt;
    if (!rt) {
        g_ios_bg_flushed = 0;
    }
    pthread_mutex_unlock(&g_ios_audio_mtx);
}

static void ios_background_hook(int background) {
    int paused = background ? 1 : 0;
    atomic_store(&g_app_paused, paused);
    ai6_ai_set_app_paused(paused);
    if (paused) {
        /* Wait for any in-flight SDL_Renderer/Metal operation before entering background */
        render_lock();
        render_unlock();
    }
    pthread_mutex_lock(&g_ios_audio_mtx);
    if (g_ios_active_audio) {
        ai6_audio_set_paused(g_ios_active_audio, paused);
    }
    if (paused) {
        if (g_ios_active_rt && !g_ios_bg_flushed) {
            g_ios_bg_flushed = 1;
            if (g_ios_active_rt->save_dir[0] && g_ios_active_rt->vm) {
                ai6_save_merge_global(g_ios_active_rt->save_dir, g_ios_active_rt->vm);
                ai6_onemes_save(g_ios_active_rt->save_dir,
                                g_ios_active_rt->onemes, sizeof(g_ios_active_rt->onemes));
            }
        }
    } else {
        g_ios_bg_flushed = 0;
    }
    pthread_mutex_unlock(&g_ios_audio_mtx);
}

static void ios_audio_retry_hook(void) {
    atomic_store(&g_ios_audio_retry_pending, 1);
}
#endif

static void reset_main_session_state(void) {
    if (cmd_lock()) {
        memset(g_cmds, 0, sizeof(g_cmds));
        g_cmd_head = 0;
        g_cmd_tail = 0;
        cmd_unlock();
    } else {
        memset(g_cmds, 0, sizeof(g_cmds));
        g_cmd_head = 0;
        g_cmd_tail = 0;
    }
    atomic_store(&g_quit_requested, 0);
    atomic_store(&g_app_paused, 0);
    atomic_store(&g_skip_auto_state, 0);
    atomic_store(&g_canvas_w, 0);
    atomic_store(&g_canvas_h, 0);
#ifdef ELFHUB_IOS
    ios_set_active_rt(NULL);
    ios_set_active_audio(NULL);
    atomic_store(&g_ios_audio_retry_pending, 0);
#endif
    ai6_ai_set_quit_requested(0);
    ai6_ai_set_app_paused(0);
    ai6_runtime_reset_session_globals();
}

static void sync_skip_auto_mirror(const Ai6Runtime *rt) {
    int st = ((rt && rt->skip_mode) ? 1 : 0) | ((rt && rt->auto_mode) ? 2 : 0);
    atomic_store(&g_skip_auto_state, st);
}

static void mirror_apply_set_skip(int enable) {
    int cur = atomic_load(&g_skip_auto_state);
    for (;;) {
        int next = enable ? 1 : (cur & ~1);
        if (atomic_compare_exchange_weak(&g_skip_auto_state, &cur, next)) break;
    }
}

static void mirror_apply_set_auto(int enable) {
    int cur = atomic_load(&g_skip_auto_state);
    for (;;) {
        int next = enable ? 2 : (cur & ~2);
        if (atomic_compare_exchange_weak(&g_skip_auto_state, &cur, next)) break;
    }
}

static void push_cmd(const EngineCmd *c) {
    if (!c || !cmd_lock()) return;
    if (c->type == CMD_INJECT_POINTER_MOVE && g_cmd_head != g_cmd_tail) {
        int prev = (g_cmd_head + AI6_CMD_QUEUE_CAP - 1) % AI6_CMD_QUEUE_CAP;
        if (g_cmds[prev].type == CMD_INJECT_POINTER_MOVE) {
            g_cmds[prev].arg0 = c->arg0;
            g_cmds[prev].arg1 = c->arg1;
            cmd_unlock();
            return;
        }
    }
    int next = (g_cmd_head + 1) % AI6_CMD_QUEUE_CAP;
    if (next != g_cmd_tail) {
        g_cmds[g_cmd_head] = *c;
        g_cmd_head = next;
    }
    cmd_unlock();
}

static int clamp_coord(int v, int limit) {
    if (v < 0) return 0;
    if (limit > 0 && v >= limit) return limit - 1;
    return v;
}

static void drain_cmds(Ai6Runtime *rt, int paused) {
    if (!cmd_lock()) return;
    if (paused) {
        /* While paused, only honor CMD_QUIT; defer all other commands until resumed */
        int cur = g_cmd_tail;
        while (cur != g_cmd_head) {
            if (g_cmds[cur].type == CMD_QUIT) {
                rt->mode = AI6_MODE_QUIT;
                atomic_store(&g_quit_requested, 1);
                ai6_ai_set_quit_requested(1);
                break;
            }
            cur = (cur + 1) % AI6_CMD_QUEUE_CAP;
        }
        cmd_unlock();
        return;
    }
    while (g_cmd_tail != g_cmd_head) {
        EngineCmd c = g_cmds[g_cmd_tail];
        g_cmd_tail = (g_cmd_tail + 1) % AI6_CMD_QUEUE_CAP;
        cmd_unlock();
        switch (c.type) {
        case CMD_TOGGLE_SKIP:  ai6_runtime_toggle_skip(rt); break;
        case CMD_TOGGLE_AUTO:  ai6_runtime_toggle_auto(rt); break;
        case CMD_SET_SKIP:     ai6_runtime_set_skip(rt, c.arg0); break;
        case CMD_SET_AUTO:     ai6_runtime_set_auto(rt, c.arg0); break;
        case CMD_OPEN_BACKLOG: ai6_runtime_open_backlog(rt); break;
        case CMD_OPEN_SAVE:    ai6_runtime_open_save(rt, 1); break;
        case CMD_OPEN_LOAD:    ai6_runtime_open_save(rt, 0); break;
        case CMD_OPEN_CONFIG:  ai6_runtime_open_config(rt); break;
        case CMD_QUICK_SAVE:   ai6_runtime_quick_save(rt); break;
        case CMD_QUICK_LOAD:   ai6_runtime_quick_load(rt); break;
        case CMD_SET_SPEED:    ai6_runtime_set_speed(rt, c.arg0); break;
        case CMD_RETURN_TITLE: ai6_runtime_return_title(rt); break;
        case CMD_SCREENSHOT:   ai6_runtime_save_bmp(rt, c.path); break;
        case CMD_SEND_KEY:     ai6_runtime_key(rt, c.arg0, c.arg1); break;
        case CMD_INJECT_POINTER_MOVE:
            ai6_runtime_mouse_move(rt, clamp_coord(c.arg0, rt->screen_w),
                                   clamp_coord(c.arg1, rt->screen_h));
            break;
        case CMD_INJECT_MOUSE_BUTTON:
            ai6_runtime_mouse_button(rt, c.arg0, c.arg1,
                                     clamp_coord(c.arg2, rt->screen_w),
                                     clamp_coord(c.arg3, rt->screen_h));
            break;
        case CMD_INJECT_MOUSE_WHEEL:
            ai6_runtime_mouse_wheel(rt, c.arg0);
            break;
        case CMD_QUIT:
            rt->mode = AI6_MODE_QUIT;
            atomic_store(&g_quit_requested, 1);
            ai6_ai_set_quit_requested(1);
            break;
        default:
            break;
        }
        if (!cmd_lock()) return;
    }
    cmd_unlock();
}

/* ==================== Cross-platform non-JNI Bridge API (ai6_bridge.h) ==================== */

void ai6_cmd_toggle_skip(void) {
    EngineCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = CMD_TOGGLE_SKIP;
    push_cmd(&cmd);
}

void ai6_cmd_toggle_auto(void) {
    EngineCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = CMD_TOGGLE_AUTO;
    push_cmd(&cmd);
}

void ai6_cmd_set_skip(int on) {
    int en = on ? 1 : 0;
    mirror_apply_set_skip(en);
    EngineCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = CMD_SET_SKIP;
    cmd.arg0 = en;
    push_cmd(&cmd);
}

void ai6_cmd_set_auto(int on) {
    int en = on ? 1 : 0;
    mirror_apply_set_auto(en);
    EngineCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = CMD_SET_AUTO;
    cmd.arg0 = en;
    push_cmd(&cmd);
}

int ai6_cmd_get_skip_auto_state(void) {
    return atomic_load(&g_skip_auto_state);
}

void ai6_cmd_open_backlog(void) {
    EngineCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = CMD_OPEN_BACKLOG;
    push_cmd(&cmd);
}

void ai6_cmd_open_save(void) {
    EngineCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = CMD_OPEN_SAVE;
    push_cmd(&cmd);
}

void ai6_cmd_open_load(void) {
    EngineCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = CMD_OPEN_LOAD;
    push_cmd(&cmd);
}

void ai6_cmd_open_config(void) {
    EngineCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = CMD_OPEN_CONFIG;
    push_cmd(&cmd);
}

void ai6_cmd_quick_save(void) {
    EngineCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = CMD_QUICK_SAVE;
    push_cmd(&cmd);
}

void ai6_cmd_quick_load(void) {
    EngineCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = CMD_QUICK_LOAD;
    push_cmd(&cmd);
}

void ai6_cmd_set_speed(int mult) {
    EngineCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = CMD_SET_SPEED;
    cmd.arg0 = mult;
    push_cmd(&cmd);
}

void ai6_cmd_return_title(void) {
    EngineCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = CMD_RETURN_TITLE;
    push_cmd(&cmd);
}

void ai6_cmd_save_screenshot(const char *path) {
    if (!path || !path[0]) return;
    EngineCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = CMD_SCREENSHOT;
    snprintf(cmd.path, sizeof(cmd.path), "%s", path);
    push_cmd(&cmd);
}

void ai6_cmd_send_key(int sdl_keycode) {
    ai6_inject_key(sdl_keycode, 1);
    if (sdl_keycode != SDLK_LCTRL && sdl_keycode != SDLK_RCTRL) {
        ai6_inject_key(sdl_keycode, 0);
    }
}

void ai6_cmd_quit(void) {
    atomic_store(&g_quit_requested, 1);
    ai6_ai_set_quit_requested(1);
    EngineCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = CMD_QUIT;
    push_cmd(&cmd);
}

void ai6_inject_pointer_move(int logical_x, int logical_y) {
    EngineCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = CMD_INJECT_POINTER_MOVE;
    cmd.arg0 = logical_x;
    cmd.arg1 = logical_y;
    push_cmd(&cmd);
}

void ai6_inject_mouse_button(int button, int pressed, int logical_x, int logical_y) {
    EngineCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = CMD_INJECT_MOUSE_BUTTON;
    cmd.arg0 = button;
    cmd.arg1 = pressed ? 1 : 0;
    cmd.arg2 = logical_x;
    cmd.arg3 = logical_y;
    push_cmd(&cmd);
}

void ai6_inject_mouse_wheel(int delta_y) {
    EngineCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = CMD_INJECT_MOUSE_WHEEL;
    cmd.arg0 = delta_y;
    push_cmd(&cmd);
}

void ai6_inject_key(int sdl_keycode, int pressed) {
    EngineCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = CMD_SEND_KEY;
    cmd.arg0 = sdl_keycode;
    cmd.arg1 = pressed ? 1 : 0;
    push_cmd(&cmd);
}

int ai6_get_canvas_size(int *out_w, int *out_h) {
    int w = atomic_load(&g_canvas_w);
    int h = atomic_load(&g_canvas_h);
    if (w <= 0 || h <= 0) {
        if (out_w) *out_w = 0;
        if (out_h) *out_h = 0;
        return 0;
    }
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    return 1;
}

static int SDLCALL app_event_watch(void *userdata, SDL_Event *ev) {
    (void)userdata;
    switch (ev->type) {
    case SDL_APP_WILLENTERBACKGROUND:
    case SDL_APP_DIDENTERBACKGROUND:
        atomic_store(&g_app_paused, 1);
        ai6_ai_set_app_paused(1);
        /* Wait for any in-flight SDL_Renderer/SDL_Texture operation before EGL/Metal teardown */
        render_lock();
        render_unlock();
        break;
    case SDL_APP_DIDENTERFOREGROUND:
        atomic_store(&g_app_paused, 0);
        ai6_ai_set_app_paused(0);
        break;
    case SDL_APP_TERMINATING:
        atomic_store(&g_quit_requested, 1);
        ai6_ai_set_quit_requested(1);
        break;
    default:
        break;
    }
    return 1;
}

#ifdef __ANDROID__
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6ToggleSkip(JNIEnv *e, jclass c) {
    (void)e; (void)c; ai6_cmd_toggle_skip();
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6ToggleAuto(JNIEnv *e, jclass c) {
    (void)e; (void)c; ai6_cmd_toggle_auto();
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6SetSkip(JNIEnv *e, jclass c, jboolean enable) {
    (void)e; (void)c; ai6_cmd_set_skip(enable ? 1 : 0);
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6SetAuto(JNIEnv *e, jclass c, jboolean enable) {
    (void)e; (void)c; ai6_cmd_set_auto(enable ? 1 : 0);
}
JNIEXPORT jint JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6GetSkipAutoState(JNIEnv *e, jclass c) {
    (void)e; (void)c; return (jint)ai6_cmd_get_skip_auto_state();
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6OpenBacklog(JNIEnv *e, jclass c) {
    (void)e; (void)c; ai6_cmd_open_backlog();
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6OpenSave(JNIEnv *e, jclass c, jboolean isSave) {
    (void)e; (void)c;
    if (isSave) ai6_cmd_open_save();
    else ai6_cmd_open_load();
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6OpenConfig(JNIEnv *e, jclass c) {
    (void)e; (void)c; ai6_cmd_open_config();
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6QuickSave(JNIEnv *e, jclass c) {
    (void)e; (void)c; ai6_cmd_quick_save();
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6QuickLoad(JNIEnv *e, jclass c) {
    (void)e; (void)c; ai6_cmd_quick_load();
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6SetSpeed(JNIEnv *e, jclass c, jint mult) {
    (void)e; (void)c; ai6_cmd_set_speed((int)mult);
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6ReturnTitle(JNIEnv *e, jclass c) {
    (void)e; (void)c; ai6_cmd_return_title();
}
JNIEXPORT jint JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6SaveScreenshot(JNIEnv *env, jclass c, jstring jpath) {
    (void)c;
    if (!jpath) return -1;
    const char *s = (*env)->GetStringUTFChars(env, jpath, NULL);
    if (s) {
        ai6_cmd_save_screenshot(s);
        (*env)->ReleaseStringUTFChars(env, jpath, s);
    }
    return 0;
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6SendKey(JNIEnv *e, jclass c, jint key, jboolean down) {
    (void)e; (void)c; ai6_inject_key((int)key, down ? 1 : 0);
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6Quit(JNIEnv *e, jclass c) {
    (void)e; (void)c; ai6_cmd_quit();
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6SetUserAudioBus(
        JNIEnv *e, jclass c, jint bus, jfloat gain, jboolean muted) {
    (void)e; (void)c;
    ai6_audio_set_user_bus((int)bus, (float)gain, muted ? 1 : 0);
}
#endif

static void compute_viewport(int out_w, int out_h, int log_w, int log_h, SDL_Rect *dst) {
    if (log_w <= 0) log_w = AI6_SCREEN_W;
    if (log_h <= 0) log_h = AI6_SCREEN_H;
    if (out_w <= 0 || out_h <= 0) {
        dst->x = 0; dst->y = 0; dst->w = log_w; dst->h = log_h;
        return;
    }
    float sx = (float)out_w / (float)log_w;
    float sy = (float)out_h / (float)log_h;
    float sc = sx < sy ? sx : sy;
    dst->w = (int)((float)log_w * sc + 0.5f);
    dst->h = (int)((float)log_h * sc + 0.5f);
    dst->x = (out_w - dst->w) / 2;
    dst->y = (out_h - dst->h) / 2;
}

static void map_to_logical(int px, int py, const SDL_Rect *vp, int log_w, int log_h, int *lx, int *ly) {
    if (log_w <= 0) log_w = AI6_SCREEN_W;
    if (log_h <= 0) log_h = AI6_SCREEN_H;
    if (vp->w <= 0 || vp->h <= 0) { *lx = px; *ly = py; return; }
    *lx = ((px - vp->x) * log_w) / vp->w;
    *ly = ((py - vp->y) * log_h) / vp->h;
    if (*lx < 0) *lx = 0; else if (*lx >= log_w) *lx = log_w - 1;
    if (*ly < 0) *ly = 0; else if (*ly >= log_h) *ly = log_h - 1;
}

static void map_touch_to_logical(float nx, float ny, int has_logical_size,
                                 int out_w, int out_h, const SDL_Rect *vp,
                                 int log_w, int log_h, int *lx, int *ly) {
    if (log_w <= 0) log_w = AI6_SCREEN_W;
    if (log_h <= 0) log_h = AI6_SCREEN_H;
    if (has_logical_size) {
        /* SDL_RendererEventWatch already remaps SDL_FINGER* coordinates into [0..1]
         * of the letterboxed logical viewport when SDL_RenderSetLogicalSize is active. */
        *lx = clamp_coord((int)(nx * (float)log_w), log_w);
        *ly = clamp_coord((int)(ny * (float)log_h), log_h);
        return;
    }
    int px = (int)(nx * (float)out_w);
    int py = (int)(ny * (float)out_h);
    map_to_logical(px, py, vp, log_w, log_h, lx, ly);
}

static Ai6Encoding parse_enc(const char *s) {
    if (!s) return AI6_ENC_AUTO;
    if (strcasecmp(s, "cp936") == 0 || strcasecmp(s, "gbk") == 0) return AI6_ENC_CP936;
    if (strcasecmp(s, "cp932") == 0 || strcasecmp(s, "sjis") == 0) return AI6_ENC_CP932;
    if (strcasecmp(s, "utf8") == 0 || strcasecmp(s, "utf-8") == 0) return AI6_ENC_UTF8;
    return AI6_ENC_AUTO;
}

#ifdef ELFHUB_SWITCH
static void resolve_game_name(const char *explicit_name, const char *game_id,
                              const char *game_dir, char *out, size_t cap) {
    if (explicit_name && explicit_name[0]) {
        snprintf(out, cap, "%s", explicit_name);
        return;
    }
    if (game_id && game_id[0]) {
        snprintf(out, cap, "%s", game_id);
        return;
    }
    if (game_dir && game_dir[0] && strcmp(game_dir, ".") != 0) {
        size_t len = strlen(game_dir);
        while (len > 1 && (game_dir[len - 1] == '/' || game_dir[len - 1] == '\\')) {
            len--;
        }
        const char *base = game_dir;
        for (size_t i = len; i > 0; i--) {
            if (game_dir[i - 1] == '/' || game_dir[i - 1] == '\\') {
                base = game_dir + i;
                break;
            }
        }
        size_t blen = (size_t)((game_dir + len) - base);
        if (blen > 0) {
            if (blen >= cap) blen = cap - 1;
            memcpy(out, base, blen);
            out[blen] = '\0';
            return;
        }
    }
    snprintf(out, cap, "%s", "AI6WIN");
}
#endif

static void render_selftest_frame(Ai6Image *canvas, Ai6Font *font, int frame,
                                  int max_frames, int headless) {
    static const uint32_t k_bars[8] = {
        0xFFE53935u, /* Red */
        0xFF43A047u, /* Green */
        0xFF1E88E5u, /* Blue */
        0xFF00ACC1u, /* Cyan */
        0xFFD81B60u, /* Magenta */
        0xFFFDD835u, /* Yellow */
        0xFFF5F7FAu, /* White */
        0xFF607D8Bu  /* Slate */
    };
    const int w = canvas->w;
    const int h = canvas->h;

    ai6_image_fill(canvas, 18, 24, 38, 255);

    /* Top title banner + accent stripe */
    ai6_ui_draw_rect(canvas, 0, 0, w, 92, 28, 39, 64, 255);
    ai6_ui_draw_rect(canvas, 0, 92, w, 4, 56, 189, 248, 255);

    /* Color calibration bars */
    int bar_x0 = 40;
    int bar_y0 = 124;
    int bar_w_total = w - 80;
    int bar_h = h / 3;
    if (bar_h < 80) bar_h = 80;
    for (int i = 0; i < 8; i++) {
        int bx0 = bar_x0 + (bar_w_total * i) / 8;
        int bx1 = bar_x0 + (bar_w_total * (i + 1)) / 8;
        ai6_image_fill_rect_argb(canvas, bx0, bar_y0, bx1 - bx0, bar_h, k_bars[i], 1);
    }
    ai6_ui_draw_border(canvas, bar_x0, bar_y0, bar_w_total, bar_h, 220, 232, 248, 255);

    /* Lower diagnostic panel */
    int pan_x = 40;
    int pan_y = bar_y0 + bar_h + 24;
    int pan_w = w - 80;
    int pan_h = h - pan_y - 32;
    if (pan_h < 96) pan_h = 96;
    ai6_ui_draw_rect(canvas, pan_x, pan_y, pan_w, pan_h, 24, 33, 52, 240);
    ai6_ui_draw_border(canvas, pan_x, pan_y, pan_w, pan_h, 96, 165, 250, 255);

    /* Progress bar */
    int prog_x = pan_x + 24;
    int prog_y = pan_y + pan_h - 36;
    int prog_w = pan_w - 48;
    int prog_h = 16;
    ai6_ui_draw_rect(canvas, prog_x, prog_y, prog_w, prog_h, 15, 23, 42, 255);
    int denom = max_frames > 0 ? max_frames : 1;
    int fill_w = (prog_w * (frame + 1)) / denom;
    if (fill_w > prog_w) fill_w = prog_w;
    ai6_ui_draw_rect(canvas, prog_x, prog_y, fill_w, prog_h, 56, 189, 248, 255);
    ai6_ui_draw_border(canvas, prog_x, prog_y, prog_w, prog_h, 148, 163, 184, 255);

    /* Outer canvas border */
    ai6_ui_draw_border(canvas, 0, 0, w, h, 56, 189, 248, 255);

    if (font) {
#if defined(ELFHUB_IOS)
        const char *plat = "iOS";
#elif defined(ELFHUB_SWITCH)
        const char *plat = "Switch";
#elif defined(__ANDROID__)
        const char *plat = "Android";
#else
        const char *plat = "Host";
#endif
        ai6_font_set_size(font, 32);
        ai6_font_draw_text(font, canvas, 40, 26, w - 80, 40,
                           "ElfHub AI6WIN Self-Test", AI6_ENC_UTF8, 248, 250, 252, 1);

        char line1[256];
        snprintf(line1, sizeof(line1),
                 "Platform: %s (%s)  Canvas: %dx%d  Frame: %d/%d",
                 plat, headless ? "headless" : "windowed", w, h, frame + 1, denom);
        ai6_font_set_size(font, 20);
        ai6_font_draw_text(font, canvas, pan_x + 24, pan_y + 20, pan_w - 48, 28,
                           line1, AI6_ENC_UTF8, 226, 232, 240, 1);

        ai6_font_draw_text(font, canvas, pan_x + 24, pan_y + 56, pan_w - 48, 28,
                           "FreeType Renderer OK  |  SDL2 Software/GPU Pipeline OK",
                           AI6_ENC_UTF8, 125, 211, 252, 1);

        if (ai6_font_renders_cjk(font)) {
            ai6_font_draw_text(font, canvas, pan_x + 24, pan_y + 92, pan_w - 48, 28,
                               "CJK: 日本語 / 简体中文 OK",
                               AI6_ENC_UTF8, 134, 239, 172, 1);
        }
    }
}

static int save_surface_bmp_atomic(SDL_Surface *src_surf, const char *shot_path) {
    if (!src_surf || !shot_path || !shot_path[0]) return -1;

    char tmp_path[1024];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", shot_path);
    if (n <= 0 || (size_t)n >= sizeof(tmp_path)) {
        ALOGE("Self-test screenshot path too long: %s", shot_path);
        return -1;
    }

    SDL_Surface *conv = SDL_ConvertSurfaceFormat(src_surf, SDL_PIXELFORMAT_RGB24, 0);
    SDL_Surface *to_save = conv ? conv : src_surf;
    int rc = SDL_SaveBMP(to_save, tmp_path);
    if (conv) SDL_FreeSurface(conv);
    if (rc != 0) {
        ALOGE("SDL_SaveBMP(%s) failed: %s", tmp_path, SDL_GetError());
        remove(tmp_path);
        return -1;
    }
    if (ai6_replace_file(tmp_path, shot_path) != 0) {
        ALOGE("ai6_replace_file(%s -> %s) failed", tmp_path, shot_path);
        remove(tmp_path);
        return -1;
    }
    return 0;
}

static int run_selftest(int headless, const char *font_path, const char *shot_path,
                        int init_w, int init_h, int max_frames) {
    int sw = (init_w >= 320 && init_w <= 1920) ? init_w : AI6_SCREEN_W;
    int sh = (init_h >= 240 && init_h <= 1200) ? init_h : AI6_SCREEN_H;
    if (max_frames <= 0) max_frames = 10;

    ALOGI("Starting AI6WIN self-test: headless=%d canvas=%dx%d max_frames=%d shot=%s",
          headless, sw, sh, max_frames, (shot_path && shot_path[0]) ? shot_path : "(none)");

    atomic_store(&g_canvas_w, sw);
    atomic_store(&g_canvas_h, sh);

    if (headless) {
        if (!getenv("SDL_VIDEODRIVER")) {
            SDL_SetHint(SDL_HINT_VIDEODRIVER, "dummy");
        }
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
            ALOGW("SDL_Init(VIDEO|EVENTS) failed in headless selftest (%s); retrying EVENTS only",
                  SDL_GetError());
            if (SDL_Init(SDL_INIT_EVENTS) != 0) {
                log_crash_diag("SDL_Init(EVENTS) failed in selftest: %s", SDL_GetError());
                reset_main_session_state();
                return 1;
            }
        }
    } else {
#ifdef ELFHUB_SWITCH
#ifdef SDL_HINT_TOUCH_MOUSE_EVENTS
        SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "1");
#else
        SDL_SetHint("SDL_TOUCH_MOUSE_EVENTS", "1");
#endif
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
            log_crash_diag("SDL_Init failed in Switch selftest: %s", SDL_GetError());
            elfhub_switch_set_launch_error("SDL_Init failed");
            reset_main_session_state();
            return 1;
        }
#else
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
            log_crash_diag("SDL_Init(VIDEO|EVENTS) failed in selftest: %s", SDL_GetError());
            reset_main_session_state();
            return 1;
        }
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
            ALOGW("SDL_InitSubSystem(AUDIO) failed in selftest (non-fatal): %s", SDL_GetError());
        }
#endif
    }

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
#ifdef ELFHUB_IOS
    if (!headless) {
        SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#ifdef SDL_HINT_IOS_HIDE_HOME_INDICATOR
        SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");
#else
        SDL_SetHint("SDL_IOS_HIDE_HOME_INDICATOR", "2");
#endif
    }
#endif

    SDL_Surface  *surf = NULL;
    SDL_Window   *win = NULL;
    SDL_Renderer *ren = NULL;
    SDL_Texture  *tex = NULL;
    Ai6Font      *font = NULL;
    Ai6Image      canvas;
    memset(&canvas, 0, sizeof(canvas));
    int ret = 0;
#ifdef ELFHUB_IOS
    int ios_win_begun = 0;
#endif
#ifdef ELFHUB_SWITCH
    int sw_inited = 0;
#endif

    if (headless) {
        surf = SDL_CreateRGBSurfaceWithFormat(0, sw, sh, 32, SDL_PIXELFORMAT_ARGB8888);
        if (!surf) {
            log_crash_diag("SDL_CreateRGBSurfaceWithFormat failed in selftest: %s", SDL_GetError());
            ret = 1;
            goto cleanup;
        }
        ren = SDL_CreateSoftwareRenderer(surf);
        if (!ren) {
            log_crash_diag("SDL_CreateSoftwareRenderer failed in selftest: %s", SDL_GetError());
            ret = 1;
            goto cleanup;
        }
    } else {
        Uint32 win_flags = SDL_WINDOW_SHOWN;
#if defined(ELFHUB_IOS)
        win_flags |= SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_ALLOW_HIGHDPI;
#elif defined(ELFHUB_SWITCH) || defined(__ANDROID__)
        win_flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
#else
        win_flags |= SDL_WINDOW_RESIZABLE;
#endif
        win = SDL_CreateWindow("ElfHub AI6WIN Self-Test", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                               sw, sh, win_flags);
        if (!win) {
            log_crash_diag("SDL_CreateWindow failed in selftest: %s", SDL_GetError());
#ifdef ELFHUB_SWITCH
            elfhub_switch_set_launch_error("SDL_CreateWindow failed");
#endif
            ret = 1;
            goto cleanup;
        }
        ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
        if (!ren) {
            log_crash_diag("SDL_CreateRenderer failed in selftest: %s", SDL_GetError());
#ifdef ELFHUB_SWITCH
            elfhub_switch_set_launch_error("SDL_CreateRenderer failed");
#endif
            ret = 1;
            goto cleanup;
        }
        SDL_RenderSetLogicalSize(ren, sw, sh);
#ifdef ELFHUB_IOS
        elfhub_ios_set_background_hook(ios_background_hook);
        elfhub_ios_set_audio_retry_hook(ios_audio_retry_hook);
        elfhub_ios_begin_window(win);
        ios_win_begun = 1;
#endif
#ifdef ELFHUB_SWITCH
        elfhub_switch_runtime_init("ai6win", "Self-Test", win, ren, sw, sh);
        sw_inited = 1;
#endif
    }

    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, sw, sh);
    if (!tex) {
        log_crash_diag("SDL_CreateTexture failed in selftest: %s", SDL_GetError());
        ret = 1;
        goto cleanup;
    }

    if (ai6_image_alloc(&canvas, sw, sh) != 0) {
        log_crash_diag("ai6_image_alloc(%dx%d) failed in selftest", sw, sh);
        ret = 1;
        goto cleanup;
    }

    font = ai6_font_create_for_encoding(font_path, AI6_ENC_UTF8);
    if (font_path && font_path[0]) {
        if (!font || !ai6_font_renders_cjk(font)) {
            log_crash_diag("Explicit --font '%s' failed to render CJK glyphs in selftest", font_path);
            ret = 1;
            goto cleanup;
        }
        ALOGI("Self-test CJK font verified: %s", font_path);
    } else if (!font) {
        ALOGW("ai6_font_create(%s) failed in selftest; continuing with geometric pattern only",
              "(fallback)");
    }

    for (int f = 0; f < max_frames && !atomic_load(&g_quit_requested); f++) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
#ifdef ELFHUB_SWITCH
            if (sw_inited && elfhub_switch_runtime_handle_event(&ev)) {
                if (ev.type == SDL_QUIT || ev.type == SDL_APP_TERMINATING) {
                    atomic_store(&g_quit_requested, 1);
                }
                continue;
            }
#endif
            if (ev.type == SDL_QUIT || ev.type == SDL_APP_TERMINATING) {
                atomic_store(&g_quit_requested, 1);
            }
        }

#ifdef ELFHUB_IOS
        if (!headless) {
            elfhub_ios_tick();
            elfhub_ios_set_runtime_state(0, 0, 1, 0);
        }
#endif
#ifdef ELFHUB_SWITCH
        if (sw_inited) {
            int sw_paused = 0;
            if (elfhub_switch_runtime_tick(&sw_paused) != 0) {
                atomic_store(&g_quit_requested, 1);
                break;
            }
        }
#endif
        if (atomic_load(&g_quit_requested)) break;

        render_selftest_frame(&canvas, font, f, max_frames, headless);

        render_lock();
        if (!atomic_load(&g_app_paused)) {
            SDL_UpdateTexture(tex, NULL, canvas.bgra, canvas.w * 4);
            SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
            SDL_RenderClear(ren);
            SDL_RenderCopy(ren, tex, NULL, NULL);
#ifdef ELFHUB_SWITCH
            if (sw_inited) elfhub_switch_runtime_present_overlay(ren);
#endif
            SDL_RenderPresent(ren);
        }
        render_unlock();

        SDL_Delay(headless ? 1 : 16);
    }

    if (shot_path && shot_path[0]) {
        SDL_Surface *shot_surf = surf;
        SDL_Surface *owned_surf = NULL;
        if (!shot_surf) {
            owned_surf = SDL_CreateRGBSurfaceWithFormatFrom(
                canvas.bgra, canvas.w, canvas.h, 32, canvas.w * 4, SDL_PIXELFORMAT_ARGB8888);
            shot_surf = owned_surf;
        }
        if (!shot_surf || save_surface_bmp_atomic(shot_surf, shot_path) != 0) {
            ret = 1;
        } else {
            ALOGI("Self-test screenshot written: %s (%dx%d)", shot_path, sw, sh);
        }
        if (owned_surf) SDL_FreeSurface(owned_surf);
    }

cleanup:
    ai6_font_destroy(font);
    ai6_image_free(&canvas);
#ifdef ELFHUB_SWITCH
    if (sw_inited) elfhub_switch_runtime_fini();
#endif
    render_lock();
    if (tex) SDL_DestroyTexture(tex);
    if (ren) SDL_DestroyRenderer(ren);
    render_unlock();
    if (surf) SDL_FreeSurface(surf);
#ifdef ELFHUB_IOS
    if (ios_win_begun) {
        elfhub_ios_set_background_hook(NULL);
        elfhub_ios_set_audio_retry_hook(NULL);
        elfhub_ios_end_window(win);
    }
#endif
    if (win) SDL_DestroyWindow(win);
    SDL_Quit();
    reset_main_session_state();
    return ret;
}

int ai6_engine_main(int argc, char **argv) {
    const char *game_dir = ".";
    const char *save_dir = "";
    const char *font_path = "";
    const char *enc_str = "auto";
    const char *game_id = "";
    const char *game_name_arg = "";
    const char *shot_path = "";
    int init_w = 0;
    int init_h = 0;
    int init_speed = 1;
    int selftest = 0;
    int headless = 0;
    int max_frames = 10;
    int has_explicit_game_dir = 0;

    reset_main_session_state();

    for (int i = 1; i < argc; i++) {
        if (!argv[i]) continue;
        if (strcmp(argv[i], "--game-dir") == 0 && i + 1 < argc) {
            game_dir = argv[++i];
            has_explicit_game_dir = 1;
        } else if (strcmp(argv[i], "--save-dir") == 0 && i + 1 < argc) {
            save_dir = argv[++i];
        } else if (strcmp(argv[i], "--font") == 0 && i + 1 < argc) {
            font_path = argv[++i];
        } else if (strcmp(argv[i], "--encoding") == 0 && i + 1 < argc) {
            enc_str = argv[++i];
        } else if (strcmp(argv[i], "--game-id") == 0 && i + 1 < argc) {
            game_id = argv[++i];
        } else if (strcmp(argv[i], "--game-name") == 0 && i + 1 < argc) {
            game_name_arg = argv[++i];
        } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            init_w = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            init_h = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--speed") == 0 && i + 1 < argc) {
            init_speed = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--selftest") == 0) {
            selftest = 1;
        } else if (strcmp(argv[i], "--headless") == 0) {
            headless = 1;
        } else if (strcmp(argv[i], "--shot") == 0 && i + 1 < argc) {
            shot_path = argv[++i];
        } else if (strcmp(argv[i], "--max-frames") == 0 && i + 1 < argc) {
            max_frames = atoi(argv[++i]);
        } else if (strncmp(argv[i], "--", 2) == 0) {
            /* Unknown long option: skip following non-flag argument so it cannot clobber game_dir */
            if (!strchr(argv[i], '=') && i + 1 < argc && argv[i + 1] && argv[i + 1][0] != '-') {
                i++;
            }
        } else if (argv[i][0] == '-') {
            /* Ignore unknown short flags */
        } else if (!has_explicit_game_dir && argv[i][0] != '\0') {
            game_dir = argv[i];
            has_explicit_game_dir = 1;
        }
    }

    (void)game_name_arg;

    if (selftest) {
        return run_selftest(headless, font_path, shot_path, init_w, init_h, max_frames);
    }

    ALOGI("Starting AI6WIN engine: game_dir=%s save_dir=%s enc=%s game_id=%s req=%dx%d speed=%d",
          game_dir, save_dir, enc_str, game_id, init_w, init_h, init_speed);

#ifdef ELFHUB_SWITCH
#ifdef SDL_HINT_TOUCH_MOUSE_EVENTS
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "1");
#else
    SDL_SetHint("SDL_TOUCH_MOUSE_EVENTS", "1");
#endif
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
        log_crash_diag("SDL_Init(VIDEO|EVENTS|AUDIO|GAMECONTROLLER) failed: %s", SDL_GetError());
        elfhub_switch_set_launch_error("SDL_Init failed");
        reset_main_session_state();
        return 1;
    }
#else
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        log_crash_diag("SDL_Init(VIDEO|EVENTS) failed: %s", SDL_GetError());
        reset_main_session_state();
        return 1;
    }
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        ALOGW("SDL_InitSubSystem(AUDIO) failed (continuing muted): %s", SDL_GetError());
    }
#endif

#ifdef _WIN32
    g_cmd_mtx = SDL_CreateMutex();
#endif
    if (cmd_lock()) {
        memset(g_cmds, 0, sizeof(g_cmds));
        g_cmd_head = g_cmd_tail = 0;
        cmd_unlock();
    }

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
#if defined(SDL_HINT_TOUCH_MOUSE_EVENTS) && !defined(ELFHUB_SWITCH)
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
#endif
#ifdef __ANDROID__
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#endif
#ifdef ELFHUB_IOS
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#ifdef SDL_HINT_IOS_HIDE_HOME_INDICATOR
    SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");
#else
    SDL_SetHint("SDL_IOS_HIDE_HOME_INDICATOR", "2");
#endif
#endif

    int win_init_w = (init_w >= 320 && init_w <= 1920) ? init_w : AI6_SCREEN_W;
    int win_init_h = (init_h >= 240 && init_h <= 1200) ? init_h : AI6_SCREEN_H;

    Uint32 win_flags = SDL_WINDOW_SHOWN;
#if defined(__ANDROID__)
    win_flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
#elif defined(ELFHUB_IOS)
    win_flags |= SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_ALLOW_HIGHDPI;
#elif defined(ELFHUB_SWITCH)
    win_flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
#else
    win_flags |= SDL_WINDOW_RESIZABLE;
#endif
    SDL_Window *win = SDL_CreateWindow("ElfHub AI6WIN", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       win_init_w, win_init_h, win_flags);
    if (!win) {
        log_crash_diag("SDL_CreateWindow failed: %s", SDL_GetError());
#ifdef ELFHUB_SWITCH
        elfhub_switch_set_launch_error("SDL_CreateWindow failed");
#endif
#ifdef _WIN32
        SDL_DestroyMutex(g_cmd_mtx); g_cmd_mtx = NULL;
#endif
        SDL_Quit();
        reset_main_session_state();
        return 1;
    }

    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!ren) {
        log_crash_diag("SDL_CreateRenderer failed: %s", SDL_GetError());
#ifdef ELFHUB_SWITCH
        elfhub_switch_set_launch_error("SDL_CreateRenderer failed");
#endif
        SDL_DestroyWindow(win);
#ifdef _WIN32
        SDL_DestroyMutex(g_cmd_mtx); g_cmd_mtx = NULL;
#endif
        SDL_Quit();
        reset_main_session_state();
        return 1;
    }

#ifdef ELFHUB_IOS
    /* Attach UIWindow and runtime overlay AFTER SDL_CreateRenderer so the overlay
     * sits on top of SDL's Metal/GL render view instead of being buried beneath it. */
    elfhub_ios_set_background_hook(ios_background_hook);
    elfhub_ios_set_audio_retry_hook(ios_audio_retry_hook);
    elfhub_ios_begin_window(win);
#endif

    Ai6Runtime *rt = ai6_runtime_create_ex(game_dir, save_dir, font_path, parse_enc(enc_str), 0,
                                           game_id, init_w, init_h);
    if (!rt) {
        log_crash_diag("Failed to initialize AI6WIN runtime for game_dir=%s", game_dir);
#ifdef ELFHUB_SWITCH
        elfhub_switch_set_launch_error("Failed to initialize AI6WIN game data");
#endif
        SDL_DestroyRenderer(ren);
#ifdef ELFHUB_IOS
        elfhub_ios_set_background_hook(NULL);
        elfhub_ios_set_audio_retry_hook(NULL);
        elfhub_ios_end_window(win);
#endif
        SDL_DestroyWindow(win);
#ifdef _WIN32
        SDL_DestroyMutex(g_cmd_mtx); g_cmd_mtx = NULL;
#endif
        SDL_Quit();
        reset_main_session_state();
        return 2;
    }
    if (init_speed > 1) {
        ai6_runtime_set_speed(rt, init_speed);
    }

    atomic_store(&g_canvas_w, rt->screen_w);
    atomic_store(&g_canvas_h, rt->screen_h);
#ifdef ELFHUB_IOS
    ios_set_active_rt(rt);
    ios_set_active_audio(rt->audio);
#endif

#if !defined(__ANDROID__) && !defined(ELFHUB_IOS) && !defined(ELFHUB_SWITCH)
    if (rt->screen_w != win_init_w || rt->screen_h != win_init_h) {
        SDL_SetWindowSize(win, rt->screen_w, rt->screen_h);
    }
#endif

    int tex_w = rt->screen_w;
    int tex_h = rt->screen_h;
    SDL_Texture *tex = NULL;
    int need_tex_recreate = 0;

    render_lock();
    if (!atomic_load(&g_app_paused)) {
        SDL_RenderSetLogicalSize(ren, tex_w, tex_h);
        tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, tex_w, tex_h);
    } else {
        need_tex_recreate = 1;
    }
    render_unlock();
    if (!tex && !need_tex_recreate) {
        log_crash_diag("SDL_CreateTexture(%dx%d) failed: %s", tex_w, tex_h, SDL_GetError());
#ifdef ELFHUB_SWITCH
        elfhub_switch_set_launch_error("SDL_CreateTexture failed");
#endif
#ifdef ELFHUB_IOS
        ios_set_active_rt(NULL);
        ios_set_active_audio(NULL);
        elfhub_ios_set_background_hook(NULL);
        elfhub_ios_set_audio_retry_hook(NULL);
#endif
        ai6_runtime_destroy(rt);
        SDL_DestroyRenderer(ren);
#ifdef ELFHUB_IOS
        elfhub_ios_end_window(win);
#endif
        SDL_DestroyWindow(win);
#ifdef _WIN32
        SDL_DestroyMutex(g_cmd_mtx); g_cmd_mtx = NULL;
#endif
        SDL_Quit();
        reset_main_session_state();
        return 1;
    }

#ifdef ELFHUB_SWITCH
    char sw_game_name[128];
    resolve_game_name(game_name_arg, game_id, game_dir, sw_game_name, sizeof(sw_game_name));
    elfhub_switch_runtime_init("ai6win", sw_game_name, win, ren, rt->screen_w, rt->screen_h);
    int sw_prev_paused = 0;
#endif

    SDL_AddEventWatch(app_event_watch, NULL);

    SDL_RendererInfo rinfo;
    memset(&rinfo, 0, sizeof(rinfo));
    int has_vsync = (SDL_GetRendererInfo(ren, &rinfo) == 0 &&
                     (rinfo.flags & SDL_RENDERER_PRESENTVSYNC) != 0);
    double perf_freq = (double)SDL_GetPerformanceFrequency();
    Uint64 last_perf = SDL_GetPerformanceCounter();
    double dt_frac_ms = 0.0;
    int fast_present_streak = 0;
    int need_tex_upload = 1;
    int need_present = 1;
    int was_app_paused = 0;
#ifndef ELFHUB_SWITCH
    int two_finger_down = 0;
    int finger1_active = 0;
    SDL_FingerID finger1_id = 0;
    int finger1_down_x = 0, finger1_down_y = 0;
    int finger1_last_y = 0;
    int finger1_scroll_accum = 0;
    int finger1_dragged = 0;
#endif

    while (!atomic_load(&g_quit_requested)) {
#ifndef ELFHUB_SWITCH
        int out_w = rt->screen_w, out_h = rt->screen_h;
        int got_out = 0;
        int ren_log_w = 0, ren_log_h = 0;
        render_lock();
        if (!atomic_load(&g_app_paused)) {
            got_out = (SDL_GetRendererOutputSize(ren, &out_w, &out_h) == 0 && out_w > 0 && out_h > 0);
            SDL_RenderGetLogicalSize(ren, &ren_log_w, &ren_log_h);
        }
        render_unlock();
        if (!got_out) {
            SDL_GetWindowSize(win, &out_w, &out_h);
        }
        int has_logical_size = (ren_log_w > 0 && ren_log_h > 0);
        SDL_Rect vp;
        compute_viewport(out_w, out_h, rt->screen_w, rt->screen_h, &vp);
#endif

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
#ifdef ELFHUB_SWITCH
            if (elfhub_switch_runtime_handle_event(&ev)) {
                if (ev.type == SDL_QUIT || ev.type == SDL_APP_TERMINATING) {
                    atomic_store(&g_quit_requested, 1);
                    ai6_ai_set_quit_requested(1);
                }
                continue;
            }
#endif
            switch (ev.type) {
            case SDL_QUIT:
            case SDL_APP_TERMINATING:
                atomic_store(&g_quit_requested, 1);
                ai6_ai_set_quit_requested(1);
                break;
            case SDL_APP_WILLENTERBACKGROUND:
                /* g_app_paused is written exclusively by app_event_watch / ios_background_hook */
                if (rt->audio) ai6_audio_set_paused(rt->audio, 1);
#ifndef ELFHUB_SWITCH
                finger1_active = 0;
                two_finger_down = 0;
                finger1_dragged = 0;
                rt->mouse_down = 0;
#endif
#ifndef ELFHUB_IOS
                ai6_save_merge_global(rt->save_dir, rt->vm);
                ai6_onemes_save(rt->save_dir, rt->onemes, sizeof(rt->onemes));
#endif
                break;
            case SDL_APP_DIDENTERBACKGROUND:
                if (rt->audio) ai6_audio_set_paused(rt->audio, 1);
#ifndef ELFHUB_SWITCH
                finger1_active = 0;
                two_finger_down = 0;
                finger1_dragged = 0;
                rt->mouse_down = 0;
#endif
                break;
            case SDL_APP_DIDENTERFOREGROUND:
                if (!atomic_load(&g_app_paused)) {
                    if (rt->audio) ai6_audio_set_paused(rt->audio, 0);
                    render_lock();
                    if (!atomic_load(&g_app_paused)) {
                        SDL_RenderSetViewport(ren, NULL);
                        SDL_RenderSetClipRect(ren, NULL);
                        SDL_RenderSetLogicalSize(ren, rt->screen_w, rt->screen_h);
                    }
                    render_unlock();
                    need_tex_upload = 1;
                    need_present = 1;
                    rt->frame_dirty = 1;
                    rt->screen_dirty = 1;
                    last_perf = SDL_GetPerformanceCounter();
                    dt_frac_ms = 0.0;
                }
                break;
            case SDL_WINDOWEVENT:
                if (ev.window.event == SDL_WINDOWEVENT_RESIZED ||
                    ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
                    ev.window.event == SDL_WINDOWEVENT_RESTORED ||
                    ev.window.event == SDL_WINDOWEVENT_EXPOSED) {
                    render_lock();
                    if (!atomic_load(&g_app_paused)) {
                        SDL_RenderSetViewport(ren, NULL);
                        SDL_RenderSetClipRect(ren, NULL);
                        SDL_RenderSetLogicalSize(ren, rt->screen_w, rt->screen_h);
                    }
                    render_unlock();
                    need_present = 1;
                }
                break;
            case SDL_RENDER_DEVICE_RESET:
            case SDL_RENDER_TARGETS_RESET:
                render_lock();
                if (!atomic_load(&g_app_paused)) {
                    if (tex) { SDL_DestroyTexture(tex); tex = NULL; }
                    tex_w = rt->screen_w;
                    tex_h = rt->screen_h;
                    SDL_RenderSetLogicalSize(ren, tex_w, tex_h);
                    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                            tex_w, tex_h);
                    if (!tex) {
                        ALOGE("Failed to recreate texture after render reset: %s", SDL_GetError());
                    }
                    need_tex_recreate = 0;
                    need_tex_upload = 1;
                    need_present = 1;
                } else {
                    need_tex_recreate = 1;
                    need_present = 1;
                }
                render_unlock();
                break;
            case SDL_MOUSEMOTION: {
                int lx = clamp_coord(ev.motion.x, rt->screen_w);
                int ly = clamp_coord(ev.motion.y, rt->screen_h);
                ai6_runtime_mouse_move(rt, lx, ly);
                break;
            }
            case SDL_MOUSEBUTTONDOWN:
            case SDL_MOUSEBUTTONUP: {
                int lx = clamp_coord(ev.button.x, rt->screen_w);
                int ly = clamp_coord(ev.button.y, rt->screen_h);
                ai6_runtime_mouse_button(rt, ev.button.button, ev.type == SDL_MOUSEBUTTONDOWN, lx, ly);
                break;
            }
#ifndef ELFHUB_SWITCH
            case SDL_FINGERDOWN: {
                if (atomic_load(&g_app_paused)) break;
                int lx, ly;
                map_touch_to_logical(ev.tfinger.x, ev.tfinger.y, has_logical_size,
                                     out_w, out_h, &vp, rt->screen_w, rt->screen_h, &lx, &ly);
                ai6_runtime_mouse_move(rt, lx, ly);
                if (SDL_GetNumTouchFingers(ev.tfinger.touchId) >= 2) {
                    two_finger_down = 1;
                    finger1_active = 0;
                    rt->mouse_down = 0;
                    ai6_runtime_mouse_button(rt, 3, 1, lx, ly);
                } else {
                    /* Defer left-click until SDL_FINGERUP so two-finger right-click never triggers a left-click */
                    two_finger_down = 0;
                    finger1_active = 1;
                    finger1_id = ev.tfinger.fingerId;
                    finger1_down_x = lx;
                    finger1_down_y = ly;
                    finger1_last_y = ly;
                    finger1_scroll_accum = 0;
                    finger1_dragged = 0;
                    rt->mouse_down = 1;
                }
                break;
            }
            case SDL_FINGERMOTION: {
                if (atomic_load(&g_app_paused)) break;
                int lx, ly;
                map_touch_to_logical(ev.tfinger.x, ev.tfinger.y, has_logical_size,
                                     out_w, out_h, &vp, rt->screen_w, rt->screen_h, &lx, &ly);
                ai6_runtime_mouse_move(rt, lx, ly);
                if (finger1_active && ev.tfinger.fingerId == finger1_id) {
                    int dx = lx - finger1_down_x;
                    int dy = ly - finger1_down_y;
                    if (dx * dx + dy * dy > 32 * 32) {
                        finger1_dragged = 1;
                    }
                    if (rt->mode == AI6_MODE_BACKLOG) {
                        finger1_scroll_accum += (ly - finger1_last_y);
                        finger1_last_y = ly;
                        while (finger1_scroll_accum >= 40) {
                            ai6_runtime_mouse_wheel(rt, 1);
                            finger1_scroll_accum -= 40;
                            finger1_dragged = 1;
                        }
                        while (finger1_scroll_accum <= -40) {
                            ai6_runtime_mouse_wheel(rt, -1);
                            finger1_scroll_accum += 40;
                            finger1_dragged = 1;
                        }
                    } else {
                        finger1_last_y = ly;
                    }
                }
                break;
            }
            case SDL_FINGERUP: {
                if (atomic_load(&g_app_paused)) {
                    finger1_active = 0;
                    two_finger_down = 0;
                    finger1_dragged = 0;
                    rt->mouse_down = 0;
                    break;
                }
                int lx, ly;
                map_touch_to_logical(ev.tfinger.x, ev.tfinger.y, has_logical_size,
                                     out_w, out_h, &vp, rt->screen_w, rt->screen_h, &lx, &ly);
                if (ev.tfinger.pressure < 0.0f) {
                    /* Cancelled touch (e.g. Android ACTION_CANCEL): drop gesture without emitting click */
                    if (two_finger_down) ai6_runtime_mouse_button(rt, 3, 0, lx, ly);
                    finger1_active = 0;
                    two_finger_down = 0;
                    finger1_dragged = 0;
                    rt->mouse_down = 0;
                    break;
                }
                if (two_finger_down) {
                    rt->mouse_down = 0;
                    if (SDL_GetNumTouchFingers(ev.tfinger.touchId) == 0) {
                        ai6_runtime_mouse_button(rt, 3, 0, lx, ly);
                        two_finger_down = 0;
                    }
                } else if (finger1_active && ev.tfinger.fingerId == finger1_id) {
                    finger1_active = 0;
                    rt->mouse_down = 0;
                    if (!finger1_dragged) {
                        ai6_runtime_mouse_button(rt, 1, 1, lx, ly);
                        ai6_runtime_mouse_button(rt, 1, 0, lx, ly);
                    }
                }
                break;
            }
#endif
            case SDL_MOUSEWHEEL:
                ai6_runtime_mouse_wheel(rt, ev.wheel.y);
                break;
            case SDL_KEYDOWN:
            case SDL_KEYUP:
                ai6_runtime_key(rt, ev.key.keysym.sym, ev.type == SDL_KEYDOWN);
                break;
            default:
                break;
            }
        }

#ifdef ELFHUB_IOS
        elfhub_ios_tick();
        if (!atomic_load(&g_app_paused) && atomic_exchange(&g_ios_audio_retry_pending, 0)) {
            if (rt->audio) ai6_audio_retry_device(rt->audio);
        }
#endif

        int sw_paused = 0;
#ifdef ELFHUB_SWITCH
        if (elfhub_switch_runtime_tick(&sw_paused) != 0) {
            atomic_store(&g_quit_requested, 1);
            ai6_ai_set_quit_requested(1);
            break;
        }
        if (sw_paused != sw_prev_paused) {
            sw_prev_paused = sw_paused;
            need_present = 1;
            if (rt->audio) {
                ai6_audio_set_paused(rt->audio, (sw_paused || atomic_load(&g_app_paused)) ? 1 : 0);
            }
            if (!sw_paused) {
                last_perf = SDL_GetPerformanceCounter();
                dt_frac_ms = 0.0;
            }
        }
#endif

        int is_paused = atomic_load(&g_app_paused);
        if (was_app_paused && !is_paused) {
            need_tex_upload = 1;
            need_present = 1;
            rt->frame_dirty = 1;
            rt->screen_dirty = 1;
            last_perf = SDL_GetPerformanceCounter();
            dt_frac_ms = 0.0;
        }
        was_app_paused = is_paused;

        drain_cmds(rt, is_paused || sw_paused);
        if (!is_paused && !sw_paused) sync_skip_auto_mirror(rt);

        if (atomic_load(&g_quit_requested)) break;

        if (is_paused) {
            SDL_Delay(50);
            continue;
        }

        Uint64 perf_now = SDL_GetPerformanceCounter();
#ifdef ELFHUB_SWITCH
        if (sw_paused) {
            last_perf = perf_now;
            dt_frac_ms = 0.0;
        } else
#endif
        {
            double elapsed_ms = (perf_freq > 0.0)
                ? ((double)(perf_now - last_perf) * 1000.0 / perf_freq)
                : 16.0;
            last_perf = perf_now;
            if (elapsed_ms < 0.0) elapsed_ms = 0.0;
            if (elapsed_ms > 100.0) elapsed_ms = 100.0;
            dt_frac_ms += elapsed_ms;
            Uint32 dt = (Uint32)dt_frac_ms;
            if (dt > 0u) dt_frac_ms -= (double)dt;

            if (ai6_runtime_tick(rt, dt) != 0) break;
            sync_skip_auto_mirror(rt);
        }

#ifdef ELFHUB_IOS
        elfhub_ios_set_runtime_state(
            rt->skip_mode ? 1 : 0,
            rt->auto_mode ? 1 : 0,
            rt->speed_mult,
            (rt->movie.active || rt->mode == AI6_MODE_MOVIE_WAIT) ? 1 : 0);
#endif

        int sw_overlay_dirty = 0;
#ifdef ELFHUB_SWITCH
        sw_overlay_dirty = elfhub_switch_runtime_overlay_dirty() ? 1 : 0;
#endif
        int did_present = 0;
        double present_ms = 0.0;
        if (rt->screen_dirty || need_tex_upload || need_present || need_tex_recreate ||
            !tex || rt->screen_w != tex_w || rt->screen_h != tex_h || sw_overlay_dirty) {
            render_lock();
            if (!atomic_load(&g_app_paused) && rt->screen.bgra) {
                if (need_tex_recreate || !tex || rt->screen_w != tex_w || rt->screen_h != tex_h) {
                    if (tex) { SDL_DestroyTexture(tex); tex = NULL; }
                    tex_w = rt->screen_w;
                    tex_h = rt->screen_h;
                    atomic_store(&g_canvas_w, tex_w);
                    atomic_store(&g_canvas_h, tex_h);
                    SDL_RenderSetLogicalSize(ren, tex_w, tex_h);
                    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                            tex_w, tex_h);
                    need_tex_recreate = 0;
                    need_tex_upload = 1;
                    need_present = 1;
                }
                if (tex && rt->screen.w == tex_w && rt->screen.h == tex_h) {
                    int want_present = need_present || sw_overlay_dirty;
                    if (rt->screen_dirty || need_tex_upload) {
                        if (SDL_UpdateTexture(tex, NULL, rt->screen.bgra, rt->screen.w * 4) != 0) {
                            SDL_DestroyTexture(tex);
                            tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                                    tex_w, tex_h);
                            if (tex) SDL_UpdateTexture(tex, NULL, rt->screen.bgra, rt->screen.w * 4);
                        }
                        rt->screen_dirty = 0;
                        need_tex_upload = 0;
                        want_present = 1;
                    }
                    if (tex && want_present) {
                        SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
                        SDL_RenderClear(ren);
                        SDL_RenderCopy(ren, tex, NULL, NULL);
#ifdef ELFHUB_SWITCH
                        elfhub_switch_runtime_present_overlay(ren);
#endif
                        Uint64 p0 = SDL_GetPerformanceCounter();
                        SDL_RenderPresent(ren);
                        Uint64 p1 = SDL_GetPerformanceCounter();
                        if (perf_freq > 0.0) {
                            present_ms = (double)(p1 - p0) * 1000.0 / perf_freq;
                        }
                        need_present = 0;
                        did_present = 1;
                    }
                }
            }
            render_unlock();
        }

        if (!did_present) {
            fast_present_streak = 0;
            SDL_Delay(16);
        } else {
            double frame_ms = (perf_freq > 0.0)
                ? ((double)(SDL_GetPerformanceCounter() - perf_now) * 1000.0 / perf_freq)
                : 16.0;
            /* Only sleep when VSync is absent or non-blocking (never double-sleep after VSync,
             * which causes 30fps drops on 60Hz and 40fps judder on 90/120Hz Android screens). */
            if (has_vsync) {
                if (present_ms < 2.0 && frame_ms < 6.0) {
                    fast_present_streak++;
                } else {
                    fast_present_streak = 0;
                }
                if (fast_present_streak >= 3 && frame_ms < 15.0) {
                    SDL_Delay((Uint32)(15.0 - frame_ms));
                }
            } else if (frame_ms < 16.0) {
                SDL_Delay((Uint32)(16.0 - frame_ms));
            }
        }
    }

    int fatal_exit = rt->fatal_error;
    if (fatal_exit) {
        log_crash_diag("AI6WIN exited due to fatal VM error: %s", rt->status_msg);
#ifdef ELFHUB_SWITCH
        elfhub_switch_set_launch_error(rt->status_msg[0] ? rt->status_msg : "AI6WIN fatal VM error");
#endif
    }

    SDL_DelEventWatch(app_event_watch, NULL);
#ifdef ELFHUB_IOS
    ios_set_active_rt(NULL);
    ios_set_active_audio(NULL);
    elfhub_ios_set_background_hook(NULL);
    elfhub_ios_set_audio_retry_hook(NULL);
#endif
#ifdef ELFHUB_SWITCH
    elfhub_switch_runtime_fini();
#endif
    ai6_runtime_destroy(rt);
    render_lock();
    if (tex) SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    render_unlock();
#ifdef ELFHUB_IOS
    elfhub_ios_end_window(win);
#endif
    SDL_DestroyWindow(win);
#ifdef _WIN32
    SDL_DestroyMutex(g_cmd_mtx);
    g_cmd_mtx = NULL;
#endif
    SDL_Quit();
    reset_main_session_state();
    return fatal_exit ? 3 : 0;
}

#if !defined(ELFHUB_IOS) && !defined(ELFHUB_SWITCH)
int main(int argc, char **argv) {
    return ai6_engine_main(argc, argv);
}
#endif
