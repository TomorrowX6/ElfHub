#include "ai6_runtime.h"
#include "ai6_ai_translate.h"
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

/* Thread-safe command queue from Android Java UI thread -> SDL engine loop */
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
    CMD_QUIT
} EngineCmdType;

typedef struct {
    EngineCmdType type;
    int arg0;
    int arg1;
    char path[512];
} EngineCmd;

#ifndef _WIN32
static pthread_mutex_t g_cmd_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_render_mtx = PTHREAD_MUTEX_INITIALIZER;
static int  cmd_lock(void)      { pthread_mutex_lock(&g_cmd_mtx); return 1; }
static void cmd_unlock(void)    { pthread_mutex_unlock(&g_cmd_mtx); }
static void render_lock(void)   { pthread_mutex_lock(&g_render_mtx); }
static void render_unlock(void) { pthread_mutex_unlock(&g_render_mtx); }
#else
static SDL_mutex *g_cmd_mtx = NULL;
static int  cmd_lock(void)      { if (!g_cmd_mtx) return 0; SDL_LockMutex(g_cmd_mtx); return 1; }
static void cmd_unlock(void)    { if (g_cmd_mtx) SDL_UnlockMutex(g_cmd_mtx); }
static void render_lock(void)   {}
static void render_unlock(void) {}
#endif

static EngineCmd   g_cmds[64];
static int         g_cmd_head = 0;
static int         g_cmd_tail = 0;
static _Atomic int g_quit_requested = 0;
static _Atomic int g_app_paused = 0;
static _Atomic int g_skip_auto_state = 0;

static void sync_skip_auto_mirror(const Ai6Runtime *rt) {
    int st = ((rt && rt->skip_mode) ? 1 : 0) | ((rt && rt->auto_mode) ? 2 : 0);
    atomic_store(&g_skip_auto_state, st);
}

#ifdef __ANDROID__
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
#endif

static void push_cmd(const EngineCmd *c) {
    if (!cmd_lock()) return;
    int next = (g_cmd_head + 1) % 64;
    if (next != g_cmd_tail) {
        g_cmds[g_cmd_head] = *c;
        g_cmd_head = next;
    }
    cmd_unlock();
}

static void drain_cmds(Ai6Runtime *rt, int paused) {
    if (!cmd_lock()) return;
    if (paused) {
        /* While paused, only honor CMD_QUIT; defer all other JNI commands until resumed */
        int cur = g_cmd_tail;
        while (cur != g_cmd_head) {
            if (g_cmds[cur].type == CMD_QUIT) {
                rt->mode = AI6_MODE_QUIT;
                atomic_store(&g_quit_requested, 1);
                ai6_ai_set_quit_requested(1);
                break;
            }
            cur = (cur + 1) % 64;
        }
        cmd_unlock();
        return;
    }
    while (g_cmd_tail != g_cmd_head) {
        EngineCmd c = g_cmds[g_cmd_tail];
        g_cmd_tail = (g_cmd_tail + 1) % 64;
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
        case CMD_QUIT:         rt->mode = AI6_MODE_QUIT; atomic_store(&g_quit_requested, 1); ai6_ai_set_quit_requested(1); break;
        default: break;
        }
        if (!cmd_lock()) return;
    }
    cmd_unlock();
}

static int SDLCALL app_event_watch(void *userdata, SDL_Event *ev) {
    (void)userdata;
    switch (ev->type) {
    case SDL_APP_WILLENTERBACKGROUND:
    case SDL_APP_DIDENTERBACKGROUND:
        atomic_store(&g_app_paused, 1);
        ai6_ai_set_app_paused(1);
        /* Wait for any in-flight SDL_Renderer/SDL_Texture operation before Android tears down EGL */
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
    (void)e; (void)c; EngineCmd cmd = { CMD_TOGGLE_SKIP, 0, 0, "" }; push_cmd(&cmd);
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6ToggleAuto(JNIEnv *e, jclass c) {
    (void)e; (void)c; EngineCmd cmd = { CMD_TOGGLE_AUTO, 0, 0, "" }; push_cmd(&cmd);
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6SetSkip(JNIEnv *e, jclass c, jboolean enable) {
    (void)e; (void)c;
    int en = enable ? 1 : 0;
    mirror_apply_set_skip(en);
    EngineCmd cmd = { CMD_SET_SKIP, en, 0, "" };
    push_cmd(&cmd);
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6SetAuto(JNIEnv *e, jclass c, jboolean enable) {
    (void)e; (void)c;
    int en = enable ? 1 : 0;
    mirror_apply_set_auto(en);
    EngineCmd cmd = { CMD_SET_AUTO, en, 0, "" };
    push_cmd(&cmd);
}
JNIEXPORT jint JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6GetSkipAutoState(JNIEnv *e, jclass c) {
    (void)e; (void)c;
    return (jint)atomic_load(&g_skip_auto_state);
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6OpenBacklog(JNIEnv *e, jclass c) {
    (void)e; (void)c; EngineCmd cmd = { CMD_OPEN_BACKLOG, 0, 0, "" }; push_cmd(&cmd);
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6OpenSave(JNIEnv *e, jclass c, jboolean isSave) {
    (void)e; (void)c; EngineCmd cmd = { isSave ? CMD_OPEN_SAVE : CMD_OPEN_LOAD, 0, 0, "" }; push_cmd(&cmd);
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6OpenConfig(JNIEnv *e, jclass c) {
    (void)e; (void)c; EngineCmd cmd = { CMD_OPEN_CONFIG, 0, 0, "" }; push_cmd(&cmd);
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6QuickSave(JNIEnv *e, jclass c) {
    (void)e; (void)c; EngineCmd cmd = { CMD_QUICK_SAVE, 0, 0, "" }; push_cmd(&cmd);
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6QuickLoad(JNIEnv *e, jclass c) {
    (void)e; (void)c; EngineCmd cmd = { CMD_QUICK_LOAD, 0, 0, "" }; push_cmd(&cmd);
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6SetSpeed(JNIEnv *e, jclass c, jint mult) {
    (void)e; (void)c; EngineCmd cmd = { CMD_SET_SPEED, (int)mult, 0, "" }; push_cmd(&cmd);
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6ReturnTitle(JNIEnv *e, jclass c) {
    (void)e; (void)c; EngineCmd cmd = { CMD_RETURN_TITLE, 0, 0, "" }; push_cmd(&cmd);
}
JNIEXPORT jint JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6SaveScreenshot(JNIEnv *env, jclass c, jstring jpath) {
    (void)c;
    if (!jpath) return -1;
    const char *s = (*env)->GetStringUTFChars(env, jpath, NULL);
    EngineCmd cmd = { CMD_SCREENSHOT, 0, 0, "" };
    if (s) { snprintf(cmd.path, sizeof(cmd.path), "%s", s); (*env)->ReleaseStringUTFChars(env, jpath, s); }
    push_cmd(&cmd);
    return 0;
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6SendKey(JNIEnv *e, jclass c, jint key, jboolean down) {
    (void)e; (void)c; EngineCmd cmd = { CMD_SEND_KEY, (int)key, down ? 1 : 0, "" }; push_cmd(&cmd);
}
JNIEXPORT void JNICALL Java_io_github_elfhub_ElfEngineBridge_nativeAi6Quit(JNIEnv *e, jclass c) {
    (void)e; (void)c; atomic_store(&g_quit_requested, 1); ai6_ai_set_quit_requested(1); EngineCmd cmd = { CMD_QUIT, 0, 0, "" }; push_cmd(&cmd);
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

static int clamp_coord(int v, int limit) {
    if (v < 0) return 0;
    if (limit > 0 && v >= limit) return limit - 1;
    return v;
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

int main(int argc, char **argv) {
    const char *game_dir = ".";
    const char *save_dir = "";
    const char *font_path = "";
    const char *enc_str = "auto";
    const char *game_id = "";
    int init_w = 0;
    int init_h = 0;
    int init_speed = 1;
    int has_explicit_game_dir = 0;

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
        } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            init_w = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            init_h = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--speed") == 0 && i + 1 < argc) {
            init_speed = atoi(argv[++i]);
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

    ALOGI("Starting AI6WIN engine: game_dir=%s save_dir=%s enc=%s game_id=%s req=%dx%d speed=%d",
          game_dir, save_dir, enc_str, game_id, init_w, init_h, init_speed);

    atomic_store(&g_quit_requested, 0);
    atomic_store(&g_app_paused, 0);
    ai6_ai_set_quit_requested(0);
    ai6_ai_set_app_paused(0);
    atomic_store(&g_skip_auto_state, 0);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        log_crash_diag("SDL_Init(VIDEO|EVENTS) failed: %s", SDL_GetError());
        return 1;
    }
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        ALOGW("SDL_InitSubSystem(AUDIO) failed (continuing muted): %s", SDL_GetError());
    }

#ifdef _WIN32
    g_cmd_mtx = SDL_CreateMutex();
#endif
    if (cmd_lock()) {
        g_cmd_head = g_cmd_tail = 0;
        cmd_unlock();
    }

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
#ifdef SDL_HINT_TOUCH_MOUSE_EVENTS
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
#endif
#ifdef __ANDROID__
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#endif

    int win_init_w = (init_w >= 320 && init_w <= 1920) ? init_w : AI6_SCREEN_W;
    int win_init_h = (init_h >= 240 && init_h <= 1200) ? init_h : AI6_SCREEN_H;

    Uint32 win_flags = SDL_WINDOW_SHOWN;
#ifdef __ANDROID__
    win_flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
#else
    win_flags |= SDL_WINDOW_RESIZABLE;
#endif
    SDL_Window *win = SDL_CreateWindow("ElfHub AI6WIN", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       win_init_w, win_init_h, win_flags);
    if (!win) {
        log_crash_diag("SDL_CreateWindow failed: %s", SDL_GetError());
#ifdef _WIN32
        SDL_DestroyMutex(g_cmd_mtx); g_cmd_mtx = NULL;
#endif
        SDL_Quit();
        return 1;
    }

    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!ren) {
        log_crash_diag("SDL_CreateRenderer failed: %s", SDL_GetError());
        SDL_DestroyWindow(win);
#ifdef _WIN32
        SDL_DestroyMutex(g_cmd_mtx); g_cmd_mtx = NULL;
#endif
        SDL_Quit();
        return 1;
    }

    Ai6Runtime *rt = ai6_runtime_create_ex(game_dir, save_dir, font_path, parse_enc(enc_str), 0,
                                           game_id, init_w, init_h);
    if (!rt) {
        log_crash_diag("Failed to initialize AI6WIN runtime for game_dir=%s", game_dir);
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
#ifdef _WIN32
        SDL_DestroyMutex(g_cmd_mtx); g_cmd_mtx = NULL;
#endif
        SDL_Quit();
        return 2;
    }
    if (init_speed > 1) {
        ai6_runtime_set_speed(rt, init_speed);
    }

#ifndef __ANDROID__
    if (rt->screen_w != win_init_w || rt->screen_h != win_init_h) {
        SDL_SetWindowSize(win, rt->screen_w, rt->screen_h);
    }
#endif

    int tex_w = rt->screen_w;
    int tex_h = rt->screen_h;
    SDL_Texture *tex = NULL;

    render_lock();
    SDL_RenderSetLogicalSize(ren, tex_w, tex_h);
    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, tex_w, tex_h);
    render_unlock();
    if (!tex) {
        log_crash_diag("SDL_CreateTexture(%dx%d) failed: %s", tex_w, tex_h, SDL_GetError());
        ai6_runtime_destroy(rt);
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
#ifdef _WIN32
        SDL_DestroyMutex(g_cmd_mtx); g_cmd_mtx = NULL;
#endif
        SDL_Quit();
        return 1;
    }

    SDL_AddEventWatch(app_event_watch, NULL);

    SDL_RendererInfo rinfo;
    memset(&rinfo, 0, sizeof(rinfo));
    int has_vsync = (SDL_GetRendererInfo(ren, &rinfo) == 0 &&
                     (rinfo.flags & SDL_RENDERER_PRESENTVSYNC) != 0);
    double perf_freq = (double)SDL_GetPerformanceFrequency();
    Uint64 last_perf = SDL_GetPerformanceCounter();
    double dt_frac_ms = 0.0;
    int fast_present_streak = 0;
    int need_tex_recreate = 0;
    int need_tex_upload = 1;
    int two_finger_down = 0;
    int finger1_active = 0;
    SDL_FingerID finger1_id = 0;
    int finger1_down_x = 0, finger1_down_y = 0;
    int finger1_last_y = 0;
    int finger1_scroll_accum = 0;
    int finger1_dragged = 0;

    while (!atomic_load(&g_quit_requested)) {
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

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
            case SDL_QUIT:
            case SDL_APP_TERMINATING:
                atomic_store(&g_quit_requested, 1);
                ai6_ai_set_quit_requested(1);
                break;
            case SDL_APP_WILLENTERBACKGROUND:
                /* g_app_paused is written exclusively by app_event_watch */
                if (rt->audio) ai6_audio_pause_all(rt->audio, 1);
                ai6_save_merge_global(rt->save_dir, rt->vm);
                ai6_onemes_save(rt->save_dir, rt->onemes, sizeof(rt->onemes));
                break;
            case SDL_APP_DIDENTERBACKGROUND:
                if (rt->audio) ai6_audio_pause_all(rt->audio, 1);
                break;
            case SDL_APP_DIDENTERFOREGROUND:
                if (!atomic_load(&g_app_paused)) {
                    if (rt->audio) ai6_audio_pause_all(rt->audio, 0);
                    render_lock();
                    if (!atomic_load(&g_app_paused)) {
                        SDL_RenderSetViewport(ren, NULL);
                        SDL_RenderSetClipRect(ren, NULL);
                        SDL_RenderSetLogicalSize(ren, rt->screen_w, rt->screen_h);
                    }
                    render_unlock();
                    need_tex_upload = 1;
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
                } else {
                    need_tex_recreate = 1;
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
            case SDL_FINGERDOWN: {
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
                    ai6_runtime_mouse_button(rt, 3, 0, lx, ly);
                    rt->mouse_down = 0;
                    if (SDL_GetNumTouchFingers(ev.tfinger.touchId) == 0) {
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

        int is_paused = atomic_load(&g_app_paused);
        drain_cmds(rt, is_paused);
        if (!is_paused) sync_skip_auto_mirror(rt);

        if (atomic_load(&g_quit_requested)) break;

        if (is_paused) {
            SDL_Delay(50);
            continue;
        }

        Uint64 perf_now = SDL_GetPerformanceCounter();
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

        double present_ms = 0.0;
        render_lock();
        if (!atomic_load(&g_app_paused) && rt->screen.bgra) {
            if (need_tex_recreate || !tex || rt->screen_w != tex_w || rt->screen_h != tex_h) {
                if (tex) { SDL_DestroyTexture(tex); tex = NULL; }
                tex_w = rt->screen_w;
                tex_h = rt->screen_h;
                SDL_RenderSetLogicalSize(ren, tex_w, tex_h);
                tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                        tex_w, tex_h);
                need_tex_recreate = 0;
                need_tex_upload = 1;
            }
            if (tex && rt->screen.w == tex_w && rt->screen.h == tex_h) {
                if (rt->screen_dirty || need_tex_upload) {
                    if (SDL_UpdateTexture(tex, NULL, rt->screen.bgra, rt->screen.w * 4) != 0) {
                        SDL_DestroyTexture(tex);
                        tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                                tex_w, tex_h);
                        if (tex) SDL_UpdateTexture(tex, NULL, rt->screen.bgra, rt->screen.w * 4);
                    }
                    rt->screen_dirty = 0;
                    need_tex_upload = 0;
                }
                if (tex) {
                    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
                    SDL_RenderClear(ren);
                    SDL_RenderCopy(ren, tex, NULL, NULL);
                    Uint64 p0 = SDL_GetPerformanceCounter();
                    SDL_RenderPresent(ren);
                    Uint64 p1 = SDL_GetPerformanceCounter();
                    if (perf_freq > 0.0) {
                        present_ms = (double)(p1 - p0) * 1000.0 / perf_freq;
                    }
                }
            }
        }
        render_unlock();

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

    int fatal_exit = rt->fatal_error;
    if (fatal_exit) {
        log_crash_diag("AI6WIN exited due to fatal VM error: %s", rt->status_msg);
    }

    SDL_DelEventWatch(app_event_watch, NULL);
    atomic_store(&g_skip_auto_state, 0);
    ai6_runtime_destroy(rt);
    render_lock();
    if (tex) SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    render_unlock();
    SDL_DestroyWindow(win);
#ifdef _WIN32
    SDL_DestroyMutex(g_cmd_mtx);
    g_cmd_mtx = NULL;
#endif
    SDL_Quit();
    return fatal_exit ? 3 : 0;
}
