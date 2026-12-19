#include "controller_runtime.h"
#include "runtime_capture.h"
#include "runtime_menu.h"
#include "model.h"
#include "../controller.h"
#include "../../../engine/elfhub_platform.h"

#if defined(ELFHUB_SWITCH_AI6)
#include "../../../engine/ai6_bridge.h"
#include "../../../engine/ai6_audio.h"
#elif defined(ELFHUB_SWITCH_AI5)
#include "../../../ai5_engine/compat/ai5_bridge.h"
#include "../../../ai5_engine/ai5-sdl2/include/mixer.h"
#endif

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#ifdef __SWITCH__
#include <switch.h>
#endif

static ControllerProfile g_profile;
static bool g_profile_loaded;
static int g_ai6_speed = 1;
static HubAudioMixerConfig g_audio_mixer = {{100, 100, 100, 100}, 0};

static void apply_audio_mixer(const HubAudioMixerConfig *cfg)
{
    if (!cfg)
        return;
    for (int bus = 0; bus < HUB_AUDIO_BUS_COUNT; ++bus) {
        int pct = cfg->volume_pct[bus];
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        float gain = (float)pct / 100.0f;
        int muted = (cfg->mute_mask & (1u << bus)) ? 1 : 0;
#if defined(ELFHUB_SWITCH_AI6)
        ai6_audio_set_user_bus(bus, gain, muted);
#elif defined(ELFHUB_SWITCH_AI5)
        mixer_set_user_bus(bus, gain, muted);
#else
        (void)gain;
        (void)muted;
#endif
    }
}

static void persist_audio_mixer(void)
{
    HubSettings s;
    hub_settings_defaults(&s);
    (void)hub_settings_load(HUB_ROOT, &s);
    s.audio = g_audio_mixer;
    hub_audio_mixer_normalize(&s.audio);
    (void)hub_settings_save(HUB_ROOT, &s);
}

static uint32_t g_new_touch_buttons;
static struct {
    bool active;
    SDL_TouchID device;
    SDL_FingerID finger;
    int slot;
} g_touch_fingers[16];

static struct {
    bool active;
    bool is_ai6;
    char engine_id[32];
    char game_name[128];
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_GameController *controllers[4];
    int logical_w;
    int logical_h;
    float cursor_x;
    float cursor_y;
    bool cursor_visible;
    uint32_t last_tick_ms;
    uint32_t prev_mapped;
    uint32_t injected_keys;
    unsigned prev_menu_stick;
    bool prev_chord;
    bool a_down;
    bool b_down;
    bool zl_ctrl_down;
    int wheel_accum;
    bool two_finger_active;
    bool two_finger_rmb_down;
    bool one_finger_active;
    SDL_FingerID one_finger_id;
    SDL_Renderer *cursor_ren;
    SDL_Texture *cursor_tex;
    int last_cursor_x;
    int last_cursor_y;
    bool last_cursor_visible;
    bool last_touch_enabled;
    uint32_t last_touch_held;
    bool overlay_dirty;
#ifdef __SWITCH__
    AppletHookCookie hook_cookie;
    bool hook_registered;
    PadState pad;
    bool pad_inited;
#endif
} g_rt;

static atomic_int g_exit_requested;
static atomic_int g_bg_paused;

#ifdef __SWITCH__
static void on_runtime_applet_hook(AppletHookType type, void *userdata)
{
    (void)userdata;
    if (type == AppletHookType_OnExitRequest) {
        atomic_store_explicit(&g_exit_requested, 1, memory_order_release);
    } else if (type == AppletHookType_OnFocusState || type == AppletHookType_OnResume) {
        /* Pause ONLY when truly backgrounded; never on Tesla/Ultrahand/Quick Menu/swkbd. */
        int bg = (appletGetFocusState() == AppletFocusState_Background) ? 1 : 0;
        atomic_store_explicit(&g_bg_paused, bg, memory_order_release);
    }
}
#endif

void switch_controls_set_initial_speed(int speed)
{
    if (speed >= 1 && speed <= 4)
        g_ai6_speed = speed;
    else
        g_ai6_speed = 1;
}

void switch_controls_load(const char *engine, const char *game_folder)
{
    controller_profile_defaults(&g_profile);
    HubGame game;
    const char *name = game_folder ? strrchr(game_folder, '/') : NULL;
    const HubGame *selected = NULL;
    if (engine && game_folder) {
        for (int i = 0; i < HUB_ENGINE_COUNT; ++i) {
            if (!strcmp(hub_engines[i].id, engine) &&
                hub_game_init(&game, (HubEngine)i, name ? name + 1 : game_folder)) {
                selected = &game;
                break;
            }
        }
    }
    controller_profile_load(HUB_ROOT, selected, &g_profile);
    g_profile_loaded = true;
    switch_controls_release_touch();

    HubSettings settings;
    hub_settings_defaults(&settings);
    (void)hub_settings_load(HUB_ROOT, &settings);
    g_audio_mixer = settings.audio;
    hub_audio_mixer_normalize(&g_audio_mixer);
    apply_audio_mixer(&g_audio_mixer);
    int sys_lang = 0;
#ifdef __SWITCH__
    if (R_SUCCEEDED(setInitialize())) {
        u64 code;
        SetLanguage sl;
        if (R_SUCCEEDED(setGetSystemLanguage(&code)) && R_SUCCEEDED(setMakeLanguage(code, &sl))) {
            if (sl == SetLanguage_JA) sys_lang = 1;
            else if (sl == SetLanguage_ZHCN || sl == SetLanguage_ZHTW ||
                     sl == SetLanguage_ZHHANS || sl == SetLanguage_ZHHANT) sys_lang = 2;
        }
        setExit();
    }
#endif
    hub_language_apply(settings.language, sys_lang);
}

void switch_controls_release_touch(void)
{
    memset(g_touch_fingers, 0, sizeof(g_touch_fingers));
    g_new_touch_buttons = 0;
}

bool switch_controls_touch_enabled(void) { return g_profile.touch_enabled; }
float switch_controls_deadzone(void) { return (float)g_profile.deadzone_pct / 100.0f; }

float switch_controls_sensitivity(void)
{
    unsigned s = g_profile.sensitivity_pct >= CP_SENSITIVITY_MIN
        ? g_profile.sensitivity_pct : CP_SENSITIVITY_DEFAULT;
    return (float)s / 100.0f;
}

static uint32_t held_touch_buttons(void)
{
    uint32_t held = 0;
    for (size_t i = 0; i < SDL_arraysize(g_touch_fingers); ++i) {
        if (!g_touch_fingers[i].active || g_touch_fingers[i].slot < 0)
            continue;
        unsigned btn = g_profile.touch[g_touch_fingers[i].slot].button;
        if (btn < CP_BUTTONS)
            held |= 1u << btn;
    }
    return held;
}

uint32_t switch_controls_buttons(uint32_t physical)
{
    uint32_t out = controller_profile_map(&g_profile, physical) | held_touch_buttons() | g_new_touch_buttons;
    g_new_touch_buttons = 0;
    return out;
}

uint32_t switch_controls_gamecontroller(SDL_GameController *controller)
{
    if (!controller)
        return 0;
    static const struct {
        SDL_GameControllerButton sdl;
        ControllerButton btn;
    } map[] = {
        {SDL_CONTROLLER_BUTTON_DPAD_UP, CP_UP},
        {SDL_CONTROLLER_BUTTON_DPAD_DOWN, CP_DOWN},
        {SDL_CONTROLLER_BUTTON_DPAD_LEFT, CP_LEFT},
        {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, CP_RIGHT},
        {SDL_CONTROLLER_BUTTON_A, CP_A},
        {SDL_CONTROLLER_BUTTON_B, CP_B},
        {SDL_CONTROLLER_BUTTON_X, CP_X},
        {SDL_CONTROLLER_BUTTON_Y, CP_Y},
        {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, CP_L},
        {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, CP_R},
        {SDL_CONTROLLER_BUTTON_BACK, CP_MINUS},
        {SDL_CONTROLLER_BUTTON_START, CP_PLUS},
        {SDL_CONTROLLER_BUTTON_LEFTSTICK, CP_LSTICK},
        {SDL_CONTROLLER_BUTTON_RIGHTSTICK, CP_RSTICK},
    };
    SDL_Joystick *joy = SDL_GameControllerGetJoystick(controller);
    SDL_JoystickID id = joy ? SDL_JoystickInstanceID(joy) : -1;
    uint32_t mask = 0;
    for (size_t i = 0; i < SDL_arraysize(map); ++i) {
        SDL_GameControllerButton phys = elfhub_switch_face_button(controller, id, map[i].sdl);
        if (SDL_GameControllerGetButton(controller, phys))
            mask |= 1u << map[i].btn;
    }
    if (SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 11468)
        mask |= 1u << CP_ZL;
    if (SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 11468)
        mask |= 1u << CP_ZR;
    return mask;
}

bool switch_controls_touch(const SDL_Event *event)
{
    if (!g_profile.touch_enabled || !event)
        return false;
    if (event->type == SDL_APP_WILLENTERBACKGROUND || event->type == SDL_APP_DIDENTERBACKGROUND) {
        switch_controls_release_touch();
        return false;
    }
    if (event->type != SDL_FINGERDOWN && event->type != SDL_FINGERMOTION && event->type != SDL_FINGERUP)
        return false;
    const SDL_TouchFingerEvent *t = &event->tfinger;
    if (t->touchId == SDL_MOUSE_TOUCHID)
        return false;
    size_t free_slot = SDL_arraysize(g_touch_fingers);
    for (size_t i = 0; i < SDL_arraysize(g_touch_fingers); ++i) {
        if (!g_touch_fingers[i].active) {
            if (free_slot == SDL_arraysize(g_touch_fingers))
                free_slot = i;
        } else if (g_touch_fingers[i].device == t->touchId && g_touch_fingers[i].finger == t->fingerId) {
            if (event->type == SDL_FINGERUP)
                g_touch_fingers[i].active = false;
            return g_touch_fingers[i].slot >= 0;
        }
    }
    if (event->type != SDL_FINGERDOWN || free_slot == SDL_arraysize(g_touch_fingers))
        return false;
    int slot = (t->x >= 0.0f && t->y >= 0.0f && t->x <= 1.0f && t->y <= 1.0f)
        ? controller_profile_hit(&g_profile, t->x, t->y) : -1;
    g_touch_fingers[free_slot].active = true;
    g_touch_fingers[free_slot].device = t->touchId;
    g_touch_fingers[free_slot].finger = t->fingerId;
    g_touch_fingers[free_slot].slot = slot;
    if (slot >= 0 && g_profile.touch[slot].button < CP_BUTTONS)
        g_new_touch_buttons |= 1u << g_profile.touch[slot].button;
    return slot >= 0;
}

void switch_controls_draw_sdl(SDL_Renderer *renderer)
{
    static const uint8_t glyph[CP_BUTTONS][5] = {
        {4, 14, 21, 4, 4}, {4, 4, 21, 14, 4}, {4, 8, 31, 8, 4}, {4, 2, 31, 2, 4},
        {14, 17, 31, 17, 17}, {30, 17, 30, 17, 30}, {17, 10, 4, 10, 17}, {17, 10, 4, 4, 4},
        {16, 16, 16, 16, 31}, {30, 17, 30, 18, 17}, {31, 2, 4, 8, 31}, {31, 2, 4, 8, 31},
        {0, 0, 31, 0, 0}, {0, 4, 31, 4, 0}, {16, 16, 16, 16, 31}, {30, 17, 30, 18, 17}
    };
    if (!g_profile.touch_enabled || !renderer)
        return;
    int w = 0, h = 0;
    SDL_RenderGetLogicalSize(renderer, &w, &h);
    if (w <= 0 || h <= 0)
        SDL_GetRendererOutputSize(renderer, &w, &h);
    if (w < CP_COLUMNS * 8 || h < CP_ROWS * 8)
        return;
    uint32_t held = held_touch_buttons();
    int cw = w / CP_COLUMNS, ch = h / CP_ROWS;
    int cell = cw < ch ? cw : ch;
    int inset = cell / 12;

    SDL_Rect outer_act[CP_TOUCH_BUTTONS], outer_idle[CP_TOUCH_BUTTONS];
    SDL_Rect inner_act[CP_TOUCH_BUTTONS], inner_idle[CP_TOUCH_BUTTONS];
    SDL_Rect glyph_rects[CP_TOUCH_BUTTONS * 25];
    int n_outer_act = 0, n_outer_idle = 0;
    int n_inner_act = 0, n_inner_idle = 0;
    int n_glyph = 0;

    int scale = cell / 10;
    if (scale < 1) scale = 1;

    for (size_t i = 0; i < CP_TOUCH_BUTTONS; ++i) {
        ControllerTouchButton b = g_profile.touch[i];
        if (b.button >= CP_BUTTONS)
            continue;
        bool active = (held & (1u << b.button)) != 0;
        SDL_Rect rect = {w * b.column / CP_COLUMNS + inset, h * b.row / CP_ROWS + inset,
                         cw - 2 * inset, ch - 2 * inset};
        if (active) outer_act[n_outer_act++] = rect;
        else        outer_idle[n_outer_idle++] = rect;
        rect.x += 2; rect.y += 2; rect.w -= 4; rect.h -= 4;
        if (active) inner_act[n_inner_act++] = rect;
        else        inner_idle[n_inner_idle++] = rect;

        int gx = rect.x + (rect.w - 5 * scale) / 2;
        int gy = rect.y + (rect.h - 5 * scale) / 2;
        for (int row = 0; row < 5; ++row) {
            for (int col = 0; col < 5; ++col) {
                if (glyph[b.button][row] & (16 >> col)) {
                    glyph_rects[n_glyph++] = (SDL_Rect){gx + col * scale, gy + row * scale, scale, scale};
                }
            }
        }
    }
    if (n_outer_idle > 0) {
        SDL_SetRenderDrawColor(renderer, 164, 185, 228, 200);
        SDL_RenderFillRects(renderer, outer_idle, n_outer_idle);
    }
    if (n_outer_act > 0) {
        SDL_SetRenderDrawColor(renderer, 127, 206, 255, 240);
        SDL_RenderFillRects(renderer, outer_act, n_outer_act);
    }
    if (n_inner_idle > 0) {
        SDL_SetRenderDrawColor(renderer, 21, 28, 49, 172);
        SDL_RenderFillRects(renderer, inner_idle, n_inner_idle);
    }
    if (n_inner_act > 0) {
        SDL_SetRenderDrawColor(renderer, 32, 80, 120, 230);
        SDL_RenderFillRects(renderer, inner_act, n_inner_act);
    }
    if (n_glyph > 0) {
        SDL_SetRenderDrawColor(renderer, 244, 248, 255, 255);
        SDL_RenderFillRects(renderer, glyph_rects, n_glyph);
    }
}

/* =========================================================================
 * Engine Bridge Dispatch Helpers
 * ========================================================================= */

static void bridge_pointer_move(int x, int y)
{
#if defined(ELFHUB_SWITCH_AI6)
    ai6_inject_pointer_move(x, y);
#elif defined(ELFHUB_SWITCH_AI5)
    ai5_inject_pointer_move(x, y);
#else
    (void)x; (void)y;
#endif
}

static void bridge_mouse_button(int button, int pressed, int x, int y)
{
#if defined(ELFHUB_SWITCH_AI6)
    ai6_inject_mouse_button(button, pressed, x, y);
#elif defined(ELFHUB_SWITCH_AI5)
    ai5_inject_mouse_button(button, pressed, x, y);
#else
    (void)button; (void)pressed; (void)x; (void)y;
#endif
}

static void bridge_mouse_wheel(int delta_y)
{
#if defined(ELFHUB_SWITCH_AI6)
    ai6_inject_mouse_wheel(delta_y);
#elif defined(ELFHUB_SWITCH_AI5)
    ai5_inject_mouse_wheel(delta_y);
#else
    (void)delta_y;
#endif
}

static void bridge_send_key(int sdl_key, int pressed)
{
#if defined(ELFHUB_SWITCH_AI6)
    ai6_inject_key(sdl_key, pressed);
#elif defined(ELFHUB_SWITCH_AI5)
    ai5_cmd_send_key(sdl_key, pressed);
#else
    (void)sdl_key; (void)pressed;
#endif
}

static void release_all_injected_inputs(void)
{
    int cx = (int)g_rt.cursor_x, cy = (int)g_rt.cursor_y;
    if (g_rt.a_down) {
        g_rt.a_down = false;
        bridge_mouse_button(SDL_BUTTON_LEFT, 0, cx, cy);
    }
    if (g_rt.b_down) {
        g_rt.b_down = false;
        bridge_mouse_button(SDL_BUTTON_RIGHT, 0, cx, cy);
    }
    if (g_rt.zl_ctrl_down) {
        g_rt.zl_ctrl_down = false;
        bridge_send_key(SDLK_LCTRL, 0);
    }
    if (g_rt.two_finger_active || g_rt.two_finger_rmb_down) {
        if (g_rt.two_finger_rmb_down) {
            g_rt.two_finger_rmb_down = false;
            bridge_mouse_button(SDL_BUTTON_RIGHT, 0, cx, cy);
        }
        g_rt.two_finger_active = false;
    }
    if (g_rt.one_finger_active) {
        g_rt.one_finger_active = false;
        bridge_mouse_button(SDL_BUTTON_LEFT, 0, cx, cy);
    }
    uint32_t held_keys = g_rt.injected_keys;
    if (held_keys) {
        if (held_keys & (1u << CP_UP))    bridge_send_key(SDLK_UP, 0);
        if (held_keys & (1u << CP_DOWN))  bridge_send_key(SDLK_DOWN, 0);
        if (held_keys & (1u << CP_LEFT))  bridge_send_key(SDLK_LEFT, 0);
        if (held_keys & (1u << CP_RIGHT)) bridge_send_key(SDLK_RIGHT, 0);
        if (!g_rt.is_ai6) {
            if (held_keys & (1u << CP_X)) bridge_send_key(SDLK_SPACE, 0);
            if (held_keys & (1u << CP_Y)) bridge_send_key(SDLK_ESCAPE, 0);
        }
        g_rt.injected_keys = 0;
    }
    switch_controls_release_touch();
    g_rt.wheel_accum = 0;
}

static bool bridge_capture_cb(void *ctx, const char *path)
{
    (void)ctx;
    if (!path || !*path)
        return false;
#if defined(ELFHUB_SWITCH_AI6)
    ai6_cmd_save_screenshot(path);
    return true;
#elif defined(ELFHUB_SWITCH_AI5)
    ai5_cmd_save_screenshot(path);
    return true;
#else
    return false;
#endif
}

static bool take_screenshot(char status[96])
{
    char dir[HUB_PATH_SIZE];
    int n = snprintf(dir, sizeof(dir), "%s/%s/screenshots", HUB_ROOT, g_rt.engine_id);
    if (n <= 0 || (size_t)n >= sizeof(dir))
        return false;
    char saved[512] = {0};
    bool ok = switch_capture_write(dir, "bmp", time(NULL), bridge_capture_cb, NULL, saved, sizeof(saved));
    if (status) {
        snprintf(status, 96, "%s",
                 ok ? hub_tr("截图已保存", "スクリーンショットを保存しました", "Screenshot saved")
                    : hub_tr("截图失败", "スクリーンショットの保存に失敗しました", "Screenshot failed"));
    }
    return ok;
}

static RuntimeMenuHost build_menu_host(void);

static bool on_menu_action(void *ctx, RuntimeMenuAction action, int delta,
                           char status[96], bool *request_exit)
{
    (void)ctx;
    switch (action) {
    case RT_ACT_SCREENSHOT:
        return take_screenshot(status);
    case RT_ACT_SKIP:
#if defined(ELFHUB_SWITCH_AI6)
    {
        int next = !(ai6_cmd_get_skip_auto_state() & 1);
        ai6_cmd_set_skip(next);
        if (status) {
            snprintf(status, 96, "%s",
                     next
                         ? hub_tr("快进：已开启", "スキップ：オン", "Skip: ON")
                         : hub_tr("快进：已关闭", "スキップ：オフ", "Skip: OFF"));
        }
    }
#elif defined(ELFHUB_SWITCH_AI5)
        ai5_cmd_toggle_skip();
        if (status) {
            snprintf(status, 96, "%s",
                     ai5_cmd_get_skip_state()
                         ? hub_tr("快进：已开启", "スキップ：オン", "Skip: ON")
                         : hub_tr("快进：已关闭", "スキップ：オフ", "Skip: OFF"));
        }
#endif
        return true;
    case RT_ACT_AUTO:
#if defined(ELFHUB_SWITCH_AI6)
    {
        int next = !(ai6_cmd_get_skip_auto_state() & 2);
        ai6_cmd_set_auto(next);
        if (status) {
            snprintf(status, 96, "%s",
                     next
                         ? hub_tr("自动阅读：已开启", "オート：オン", "Auto: ON")
                         : hub_tr("自动阅读：已关闭", "オート：オフ", "Auto: OFF"));
        }
    }
#endif
        return true;
    case RT_ACT_SPEED:
#if defined(ELFHUB_SWITCH_AI6)
        g_ai6_speed += delta;
        if (g_ai6_speed < 1) g_ai6_speed = 4;
        if (g_ai6_speed > 4) g_ai6_speed = 1;
        ai6_cmd_set_speed(g_ai6_speed);
        snprintf(status, 96, "%s %dx", hub_tr("倍速：", "速度：", "Speed:"), g_ai6_speed);
#else
        (void)delta;
#endif
        return true;
    case RT_ACT_AUDIO_MASTER:
    case RT_ACT_AUDIO_BGM:
    case RT_ACT_AUDIO_SE:
    case RT_ACT_AUDIO_VOICE: {
        int bus = (action == RT_ACT_AUDIO_MASTER) ? HUB_AUDIO_BUS_MASTER
                : (action == RT_ACT_AUDIO_BGM)    ? HUB_AUDIO_BUS_BGM
                : (action == RT_ACT_AUDIO_SE)     ? HUB_AUDIO_BUS_SE
                : HUB_AUDIO_BUS_VOICE;
        if (delta == 0) {
            g_audio_mixer.mute_mask ^= (1u << bus);
        } else {
            int next = g_audio_mixer.volume_pct[bus] + delta;
            if (next < 0) next = 0;
            if (next > 100) next = 100;
            g_audio_mixer.volume_pct[bus] = next;
            if (delta > 0)
                g_audio_mixer.mute_mask &= ~(1u << bus);
        }
        hub_audio_mixer_normalize(&g_audio_mixer);
        apply_audio_mixer(&g_audio_mixer);
        persist_audio_mixer();
        const char *bus_name = (bus == HUB_AUDIO_BUS_MASTER) ? hub_tr("主音量", "マスター", "Master")
                             : (bus == HUB_AUDIO_BUS_BGM)    ? "BGM"
                             : (bus == HUB_AUDIO_BUS_SE)     ? "SE"
                             : hub_tr("语音", "ボイス", "Voice");
        bool muted = (g_audio_mixer.mute_mask & (1u << bus)) != 0;
        if (status) {
            if (muted)
                snprintf(status, 96, "%s: %s", bus_name, hub_tr("已静音", "ミュート", "Muted"));
            else
                snprintf(status, 96, "%s: %d%%", bus_name, g_audio_mixer.volume_pct[bus]);
        }
        return true;
    }
    case RT_ACT_AUDIO_RESET:
        hub_audio_mixer_defaults(&g_audio_mixer);
        apply_audio_mixer(&g_audio_mixer);
        persist_audio_mixer();
        if (status) {
            snprintf(status, 96, "%s",
                     hub_tr("音频混音器已重置为 100%", "ミキサーを 100% にリセットしました", "Audio mixer reset to 100%"));
        }
        return true;
    case RT_ACT_QUICKSAVE:
#if defined(ELFHUB_SWITCH_AI6)
        ai6_cmd_quick_save();
        snprintf(status, 96, "%s", hub_tr("已快速存档", "クイックセーブ完了", "Quick saved"));
#endif
        return true;
    case RT_ACT_QUICKLOAD:
#if defined(ELFHUB_SWITCH_AI6)
        ai6_cmd_quick_load();
        snprintf(status, 96, "%s", hub_tr("已快速读档", "クイックロード完了", "Quick loaded"));
#endif
        return true;
    case RT_ACT_BACKLOG:
#if defined(ELFHUB_SWITCH_AI6)
        ai6_cmd_open_backlog();
#endif
        return true;
    case RT_ACT_SAVE:
#if defined(ELFHUB_SWITCH_AI6)
        ai6_cmd_open_save();
#endif
        return true;
    case RT_ACT_LOAD:
#if defined(ELFHUB_SWITCH_AI6)
        ai6_cmd_open_load();
#endif
        return true;
    case RT_ACT_CONFIG:
#if defined(ELFHUB_SWITCH_AI6)
        ai6_cmd_open_config();
#endif
        return true;
    case RT_ACT_RETURN_TITLE:
#if defined(ELFHUB_SWITCH_AI6)
        ai6_cmd_return_title();
#endif
        return true;
    case RT_ACT_EXIT_HUB:
        if (request_exit)
            *request_exit = true;
        atomic_store_explicit(&g_exit_requested, 1, memory_order_release);
#if defined(ELFHUB_SWITCH_AI6)
        ai6_cmd_quit();
#elif defined(ELFHUB_SWITCH_AI5)
        ai5_cmd_quit();
#endif
        return true;
    case RT_ACT_RESUME:
    default:
        return true;
    }
}

static RuntimeMenuHost build_menu_host(void)
{
    RuntimeMenuHost h = {
        .is_ai6 = g_rt.is_ai6,
        .skip_active = false,
        .auto_active = false,
        .speed = g_ai6_speed,
        .audio = g_audio_mixer,
        .on_action = on_menu_action,
        .ctx = NULL,
    };
#if defined(ELFHUB_SWITCH_AI6)
    int st = ai6_cmd_get_skip_auto_state();
    h.skip_active = (st & 1) != 0;
    h.auto_active = (st & 2) != 0;
#elif defined(ELFHUB_SWITCH_AI5)
    h.skip_active = ai5_cmd_get_skip_state() != 0;
#endif
    return h;
}

static void refresh_canvas_size(void)
{
    int cw = 0, ch = 0;
#if defined(ELFHUB_SWITCH_AI6)
    if (ai6_get_canvas_size(&cw, &ch) && cw > 0 && ch > 0) {
        g_rt.logical_w = cw;
        g_rt.logical_h = ch;
    }
#elif defined(ELFHUB_SWITCH_AI5)
    if (ai5_get_canvas_size(&cw, &ch) && cw > 0 && ch > 0) {
        g_rt.logical_w = cw;
        g_rt.logical_h = ch;
    }
#endif
    if (g_rt.logical_w <= 0) g_rt.logical_w = 800;
    if (g_rt.logical_h <= 0) g_rt.logical_h = 600;
}

static void open_controller(int index)
{
    if (!SDL_IsGameController(index))
        return;
    SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(index);
    for (size_t i = 0; i < SDL_arraysize(g_rt.controllers); ++i) {
        if (g_rt.controllers[i]) {
            SDL_Joystick *j = SDL_GameControllerGetJoystick(g_rt.controllers[i]);
            if (j && SDL_JoystickInstanceID(j) == id)
                return;
        }
    }
    for (size_t i = 0; i < SDL_arraysize(g_rt.controllers); ++i) {
        if (!g_rt.controllers[i]) {
            g_rt.controllers[i] = SDL_GameControllerOpen(index);
            return;
        }
    }
}

static void close_controller(SDL_JoystickID id)
{
    for (size_t i = 0; i < SDL_arraysize(g_rt.controllers); ++i) {
        if (!g_rt.controllers[i])
            continue;
        SDL_Joystick *j = SDL_GameControllerGetJoystick(g_rt.controllers[i]);
        if (j && SDL_JoystickInstanceID(j) == id) {
            SDL_GameControllerClose(g_rt.controllers[i]);
            g_rt.controllers[i] = NULL;
        }
    }
}

/* =========================================================================
 * Locked C Engine Contract (engine/elfhub_platform.h)
 * ========================================================================= */

void elfhub_switch_runtime_init(const char *engine_id, const char *game_name,
                                struct SDL_Window *window, struct SDL_Renderer *renderer,
                                int logical_w, int logical_h)
{
    if (g_rt.active)
        elfhub_switch_runtime_fini();

    memset(&g_rt, 0, sizeof(g_rt));
    atomic_store_explicit(&g_exit_requested, 0, memory_order_release);
    atomic_store_explicit(&g_bg_paused, 0, memory_order_release);

    if (!g_profile_loaded)
        controller_profile_defaults(&g_profile);

    g_rt.active = true;
    g_rt.is_ai6 = engine_id && !strcmp(engine_id, "ai6win");
    snprintf(g_rt.engine_id, sizeof(g_rt.engine_id), "%s", engine_id ? engine_id : "elfhub");
    snprintf(g_rt.game_name, sizeof(g_rt.game_name), "%s", game_name ? game_name : "ElfHub");
    g_rt.window = window;
    g_rt.renderer = renderer;
    g_rt.logical_w = logical_w > 0 ? logical_w : 800;
    g_rt.logical_h = logical_h > 0 ? logical_h : 600;
    g_rt.cursor_x = (float)g_rt.logical_w * 0.5f;
    g_rt.cursor_y = (float)g_rt.logical_h * 0.5f;
    g_rt.last_tick_ms = SDL_GetTicks();
    g_rt.overlay_dirty = true;

    if (SDL_WasInit(SDL_INIT_GAMECONTROLLER) == 0)
        SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER);
    int njoy = SDL_NumJoysticks();
    for (int i = 0; i < njoy; ++i)
        open_controller(i);

#ifdef __SWITCH__
    /* Do NOT call padConfigureInput(1, ...) after SDL2 initializes 8-player input. */
    padInitializeAny(&g_rt.pad);
    g_rt.pad_inited = true;
    appletHook(&g_rt.hook_cookie, on_runtime_applet_hook, NULL);
    g_rt.hook_registered = true;
#endif

    RuntimeMenuHost host = build_menu_host();
    runtime_menu_init(g_rt.engine_id, g_rt.game_name, &host);
}

void elfhub_switch_runtime_fini(void)
{
    if (!g_rt.active)
        return;
    release_all_injected_inputs();
    if (g_rt.cursor_tex) {
        SDL_DestroyTexture(g_rt.cursor_tex);
        g_rt.cursor_tex = NULL;
    }
    g_rt.cursor_ren = NULL;
    runtime_menu_fini();
#ifdef __SWITCH__
    if (g_rt.hook_registered) {
        appletUnhook(&g_rt.hook_cookie);
        g_rt.hook_registered = false;
    }
#endif
    for (size_t i = 0; i < SDL_arraysize(g_rt.controllers); ++i) {
        if (g_rt.controllers[i]) {
            SDL_GameControllerClose(g_rt.controllers[i]);
            g_rt.controllers[i] = NULL;
        }
    }
    switch_controls_release_touch();
    g_rt.active = false;
}

static bool map_touch_logical(float nx, float ny, int *lx, int *ly)
{
    refresh_canvas_size();
    int rlw = 0, rlh = 0;
    if (g_rt.renderer)
        SDL_RenderGetLogicalSize(g_rt.renderer, &rlw, &rlh);
    if (rlw > 0 && rlh > 0) {
        /* SDL2 already transforms touch coordinates into the logical viewport. */
        *lx = (int)(nx * (float)g_rt.logical_w);
        *ly = (int)(ny * (float)g_rt.logical_h);
    } else {
        int rw = 0, rh = 0;
        if (g_rt.renderer)
            SDL_GetRendererOutputSize(g_rt.renderer, &rw, &rh);
        if ((rw <= 0 || rh <= 0) && g_rt.window)
            SDL_GetWindowSize(g_rt.window, &rw, &rh);
        if (rw <= 0 || rh <= 0) {
            *lx = (int)(nx * (float)g_rt.logical_w);
            *ly = (int)(ny * (float)g_rt.logical_h);
        } else {
            float scale_x = (float)rw / (float)g_rt.logical_w;
            float scale_y = (float)rh / (float)g_rt.logical_h;
            float scale = scale_x < scale_y ? scale_x : scale_y;
            float vp_w = (float)g_rt.logical_w * scale;
            float vp_h = (float)g_rt.logical_h * scale;
            float vp_x = ((float)rw - vp_w) * 0.5f;
            float vp_y = ((float)rh - vp_h) * 0.5f;
            float px = nx * (float)rw;
            float py = ny * (float)rh;
            *lx = (int)((px - vp_x) / scale);
            *ly = (int)((py - vp_y) / scale);
        }
    }
    if (*lx < 0) *lx = 0;
    if (*ly < 0) *ly = 0;
    if (*lx >= g_rt.logical_w) *lx = g_rt.logical_w - 1;
    if (*ly >= g_rt.logical_h) *ly = g_rt.logical_h - 1;
    return true;
}

int elfhub_switch_runtime_handle_event(const union SDL_Event *ev)
{
    if (!g_rt.active || !ev)
        return 0;

    if (ev->type == SDL_APP_WILLENTERBACKGROUND || ev->type == SDL_APP_DIDENTERBACKGROUND) {
        release_all_injected_inputs();
        return 0;
    }

    if (ev->type == SDL_CONTROLLERDEVICEADDED) {
        open_controller(ev->cdevice.which);
        return 1;
    }
    if (ev->type == SDL_CONTROLLERDEVICEREMOVED) {
        close_controller(ev->cdevice.which);
        return 1;
    }

    if (runtime_menu_is_open()) {
        if (ev->type == SDL_QUIT || ev->type == SDL_APP_TERMINATING ||
            ev->type == SDL_WINDOWEVENT || ev->type == SDL_RENDER_DEVICE_RESET ||
            ev->type == SDL_RENDER_TARGETS_RESET)
            return 0;
        return 1;
    }

    /* Consume virtual touch overlay buttons before passing touch to game. */
    if (switch_controls_touch(ev)) {
        g_rt.overlay_dirty = true;
        return 1;
    }

    /* Consume raw controller events because elfhub_switch_runtime_tick drives mapped controls. */
    if ((ev->type >= SDL_JOYAXISMOTION && ev->type <= SDL_JOYBUTTONUP) ||
        (ev->type >= SDL_CONTROLLERAXISMOTION && ev->type <= SDL_CONTROLLERBUTTONUP))
        return 1;

    /* Handle Switch touchscreen direct taps & drags (1-finger LMB down/drag/up, 2-finger RMB). */
    if (ev->type == SDL_FINGERDOWN || ev->type == SDL_FINGERMOTION || ev->type == SDL_FINGERUP) {
        if (ev->tfinger.touchId == SDL_MOUSE_TOUCHID)
            return 0;
        int lx = 0, ly = 0;
        map_touch_logical(ev->tfinger.x, ev->tfinger.y, &lx, &ly);
        g_rt.cursor_x = (float)lx;
        g_rt.cursor_y = (float)ly;
        if (g_rt.cursor_visible) {
            g_rt.cursor_visible = false;
            g_rt.overlay_dirty = true;
        }
        if (ev->type == SDL_FINGERDOWN) {
            bridge_pointer_move(lx, ly);
            if (SDL_GetNumTouchFingers(ev->tfinger.touchId) >= 2) {
                if (g_rt.one_finger_active) {
                    g_rt.one_finger_active = false;
                    bridge_mouse_button(SDL_BUTTON_LEFT, 0, lx, ly);
                }
                if (!g_rt.two_finger_active) {
                    g_rt.two_finger_active = true;
                    g_rt.two_finger_rmb_down = true;
                    bridge_mouse_button(SDL_BUTTON_RIGHT, 1, lx, ly);
                }
            } else if (!g_rt.two_finger_active) {
                g_rt.one_finger_active = true;
                g_rt.one_finger_id = ev->tfinger.fingerId;
                bridge_mouse_button(SDL_BUTTON_LEFT, 1, lx, ly);
            }
        } else if (ev->type == SDL_FINGERMOTION) {
            bridge_pointer_move(lx, ly);
        } else if (ev->type == SDL_FINGERUP) {
            if (g_rt.two_finger_active) {
                if (g_rt.two_finger_rmb_down) {
                    g_rt.two_finger_rmb_down = false;
                    bridge_mouse_button(SDL_BUTTON_RIGHT, 0, lx, ly);
                }
                if (SDL_GetNumTouchFingers(ev->tfinger.touchId) == 0)
                    g_rt.two_finger_active = false;
            } else if (g_rt.one_finger_active && ev->tfinger.fingerId == g_rt.one_finger_id) {
                g_rt.one_finger_active = false;
                bridge_mouse_button(SDL_BUTTON_LEFT, 0, lx, ly);
            }
        }
        return 1;
    }

    /* Drop synthetic mouse events generated from touch so taps don't double-click. */
    if ((ev->type == SDL_MOUSEMOTION && ev->motion.which == SDL_TOUCH_MOUSEID) ||
        ((ev->type == SDL_MOUSEBUTTONDOWN || ev->type == SDL_MOUSEBUTTONUP) &&
         ev->button.which == SDL_TOUCH_MOUSEID))
        return 1;

    return 0;
}

static bool poll_physical_input(uint32_t *physical_out, float *lx_out, float *ly_out,
                                float *ry_out, bool *menu_chord_out)
{
    uint32_t phys = 0;
    float lx = 0.0f, ly = 0.0f, ry = 0.0f;
    bool chord = false;

    for (size_t i = 0; i < SDL_arraysize(g_rt.controllers); ++i) {
        SDL_GameController *c = g_rt.controllers[i];
        if (!c || !SDL_GameControllerGetAttached(c))
            continue;
        phys |= switch_controls_gamecontroller(c);
        float ax = (float)SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTX) / 32767.0f;
        float ay = (float)SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTY) / 32767.0f;
        float r_y = (float)SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_RIGHTY) / 32767.0f;
        if (fabsf(ax) > fabsf(lx)) lx = ax;
        if (fabsf(ay) > fabsf(ly)) ly = ay;
        if (fabsf(r_y) > fabsf(ry)) ry = r_y;
    }
    if ((phys & ((1u << CP_L) | (1u << CP_R))) == ((1u << CP_L) | (1u << CP_R)))
        chord = true;

#ifdef __SWITCH__
    if (g_rt.pad_inited) {
        padUpdate(&g_rt.pad);
        u64 btns = padGetButtons(&g_rt.pad);
        u32 style = padGetStyleSet(&g_rt.pad);
        if (style == HidNpadStyleTag_NpadJoyLeft) {
            if ((btns & (HidNpadButton_LeftSL | HidNpadButton_LeftSR)) ==
                (HidNpadButton_LeftSL | HidNpadButton_LeftSR))
                chord = true;
        } else if (style == HidNpadStyleTag_NpadJoyRight) {
            if ((btns & (HidNpadButton_RightSL | HidNpadButton_RightSR)) ==
                (HidNpadButton_RightSL | HidNpadButton_RightSR))
                chord = true;
        } else {
            if ((btns & (HidNpadButton_L | HidNpadButton_R)) == (HidNpadButton_L | HidNpadButton_R))
                chord = true;
        }
        /* Fallback when SDL hasn't enumerated Joy-Cons yet */
        if (phys == 0 && btns != 0) {
            if (btns & HidNpadButton_Up)     phys |= 1u << CP_UP;
            if (btns & HidNpadButton_Down)   phys |= 1u << CP_DOWN;
            if (btns & HidNpadButton_Left)   phys |= 1u << CP_LEFT;
            if (btns & HidNpadButton_Right)  phys |= 1u << CP_RIGHT;
            if (btns & HidNpadButton_A)      phys |= 1u << CP_A;
            if (btns & HidNpadButton_B)      phys |= 1u << CP_B;
            if (btns & HidNpadButton_X)      phys |= 1u << CP_X;
            if (btns & HidNpadButton_Y)      phys |= 1u << CP_Y;
            if (btns & HidNpadButton_L)      phys |= 1u << CP_L;
            if (btns & HidNpadButton_R)      phys |= 1u << CP_R;
            if (btns & HidNpadButton_ZL)     phys |= 1u << CP_ZL;
            if (btns & HidNpadButton_ZR)     phys |= 1u << CP_ZR;
            if (btns & HidNpadButton_Minus)  phys |= 1u << CP_MINUS;
            if (btns & HidNpadButton_Plus)   phys |= 1u << CP_PLUS;
        }
    }
#endif

    int num_keys = 0;
    const Uint8 *ks = SDL_GetKeyboardState(&num_keys);
    if (ks && SDL_SCANCODE_F1 < num_keys && ks[SDL_SCANCODE_F1])
        chord = true;

    *physical_out = phys;
    *lx_out = lx;
    *ly_out = ly;
    *ry_out = ry;
    *menu_chord_out = chord;
    return true;
}

int elfhub_switch_runtime_tick(int *out_paused)
{
    if (!g_rt.active) {
        if (out_paused) *out_paused = 0;
        return 0;
    }

#ifdef __SWITCH__
    if (!appletMainLoop())
        atomic_store_explicit(&g_exit_requested, 1, memory_order_release);
    /* Self-heal pause state on every tick so resuming from Home/sleep/Tesla never sticks paused. */
    int bg_now = (appletGetFocusState() == AppletFocusState_Background) ? 1 : 0;
    atomic_store_explicit(&g_bg_paused, bg_now, memory_order_release);
#endif

    if (atomic_load_explicit(&g_exit_requested, memory_order_acquire)) {
        if (out_paused) *out_paused = 0;
        return 1;
    }

    int bg = atomic_load_explicit(&g_bg_paused, memory_order_acquire);
    if (bg) {
        release_all_injected_inputs();
        if (out_paused) *out_paused = 1;
        return 0;
    }

    uint32_t phys = 0;
    float lx = 0.0f, ly = 0.0f, ry = 0.0f;
    bool chord = false;
    poll_physical_input(&phys, &lx, &ly, &ry, &chord);

    uint32_t mapped = switch_controls_buttons(phys);
    uint32_t edge = mapped & ~g_rt.prev_mapped;
    uint32_t released = g_rt.prev_mapped & ~mapped;
    bool chord_edge = chord && !g_rt.prev_chord;
    g_rt.prev_mapped = mapped;
    g_rt.prev_chord = chord;

    if (chord_edge || (edge & (1u << CP_PLUS))) {
        g_rt.prev_menu_stick = 0;
        g_rt.overlay_dirty = true;
        if (runtime_menu_is_open()) {
            runtime_menu_close();
        } else {
            release_all_injected_inputs();
            runtime_menu_open();
        }
    }

    if (runtime_menu_is_open()) {
        unsigned stick_m = 0;
        if (ly < -0.5f) stick_m |= RT_INPUT_UP;
        if (ly > 0.5f)  stick_m |= RT_INPUT_DOWN;
        if (lx < -0.5f) stick_m |= RT_INPUT_LEFT;
        if (lx > 0.5f)  stick_m |= RT_INPUT_RIGHT;
        unsigned stick_edge = stick_m & ~g_rt.prev_menu_stick;
        g_rt.prev_menu_stick = stick_m;

        unsigned held_m = stick_m, edge_m = stick_edge;
        if (mapped & (1u << CP_UP))     held_m |= RT_INPUT_UP;
        if (mapped & (1u << CP_DOWN))   held_m |= RT_INPUT_DOWN;
        if (mapped & (1u << CP_LEFT))   held_m |= RT_INPUT_LEFT;
        if (mapped & (1u << CP_RIGHT))  held_m |= RT_INPUT_RIGHT;
        if (mapped & (1u << CP_A))      held_m |= RT_INPUT_ACCEPT;
        if (mapped & (1u << CP_B))      held_m |= RT_INPUT_BACK;

        if (edge & (1u << CP_UP))       edge_m |= RT_INPUT_UP;
        if (edge & (1u << CP_DOWN))     edge_m |= RT_INPUT_DOWN;
        if (edge & (1u << CP_LEFT))     edge_m |= RT_INPUT_LEFT;
        if (edge & (1u << CP_RIGHT))    edge_m |= RT_INPUT_RIGHT;
        if (edge & (1u << CP_A))        edge_m |= RT_INPUT_ACCEPT;
        if (edge & (1u << CP_B))        edge_m |= RT_INPUT_BACK;

        RuntimeMenuHost host = build_menu_host();
        bool want_exit = runtime_menu_step(held_m, edge_m, &host);
        if (want_exit || atomic_load_explicit(&g_exit_requested, memory_order_acquire)) {
            if (out_paused) *out_paused = 0;
            return 1;
        }
        if (out_paused) *out_paused = runtime_menu_is_open() ? 1 : 0;
        return 0;
    }

    refresh_canvas_size();
    uint32_t now = SDL_GetTicks();
    uint32_t dt_ms = now - g_rt.last_tick_ms;
    g_rt.last_tick_ms = now;
    if (dt_ms > 50u) dt_ms = 50u;
    float dt = (float)dt_ms / 1000.0f;

    /* Analog stick -> smooth virtual pointer cursor */
    float dz = switch_controls_deadzone();
    if (dz < 0.05f) dz = 0.05f;
    if (dz > 0.90f) dz = 0.90f;
    float mag = sqrtf(lx * lx + ly * ly);
    if (mag > dz) {
        float norm = (mag - dz) / (1.0f - dz);
        if (norm > 1.0f) norm = 1.0f;
        float speed_px = (float)g_rt.logical_w * 0.65f * switch_controls_sensitivity();
        g_rt.cursor_x += (lx / mag) * norm * norm * speed_px * dt;
        g_rt.cursor_y += (ly / mag) * norm * norm * speed_px * dt;
        if (g_rt.cursor_x < 0.0f) g_rt.cursor_x = 0.0f;
        if (g_rt.cursor_y < 0.0f) g_rt.cursor_y = 0.0f;
        if (g_rt.cursor_x >= (float)g_rt.logical_w) g_rt.cursor_x = (float)(g_rt.logical_w - 1);
        if (g_rt.cursor_y >= (float)g_rt.logical_h) g_rt.cursor_y = (float)(g_rt.logical_h - 1);
        g_rt.cursor_visible = true;
        bridge_pointer_move((int)g_rt.cursor_x, (int)g_rt.cursor_y);
    }

    /* Right stick Y -> mouse wheel for backlog scrolling */
    if (fabsf(ry) > 0.45f) {
        g_rt.wheel_accum += (int)(-ry * (float)dt_ms);
        if (g_rt.wheel_accum >= 120) {
            bridge_mouse_wheel(1);
            g_rt.wheel_accum = 0;
        } else if (g_rt.wheel_accum <= -120) {
            bridge_mouse_wheel(-1);
            g_rt.wheel_accum = 0;
        }
    } else {
        g_rt.wheel_accum = 0;
    }

    /* D-pad -> arrow keys (map/menu/choice navigation) */
    if (edge & (1u << CP_UP))        { g_rt.injected_keys |= 1u << CP_UP;    bridge_send_key(SDLK_UP, 1); }
    if ((released & (1u << CP_UP)) && (g_rt.injected_keys & (1u << CP_UP)))
                                     { g_rt.injected_keys &= ~(1u << CP_UP); bridge_send_key(SDLK_UP, 0); }
    if (edge & (1u << CP_DOWN))      { g_rt.injected_keys |= 1u << CP_DOWN;  bridge_send_key(SDLK_DOWN, 1); }
    if ((released & (1u << CP_DOWN)) && (g_rt.injected_keys & (1u << CP_DOWN)))
                                     { g_rt.injected_keys &= ~(1u << CP_DOWN); bridge_send_key(SDLK_DOWN, 0); }
    if (edge & (1u << CP_LEFT))      { g_rt.injected_keys |= 1u << CP_LEFT;  bridge_send_key(SDLK_LEFT, 1); }
    if ((released & (1u << CP_LEFT)) && (g_rt.injected_keys & (1u << CP_LEFT)))
                                     { g_rt.injected_keys &= ~(1u << CP_LEFT); bridge_send_key(SDLK_LEFT, 0); }
    if (edge & (1u << CP_RIGHT))     { g_rt.injected_keys |= 1u << CP_RIGHT; bridge_send_key(SDLK_RIGHT, 1); }
    if ((released & (1u << CP_RIGHT)) && (g_rt.injected_keys & (1u << CP_RIGHT)))
                                     { g_rt.injected_keys &= ~(1u << CP_RIGHT); bridge_send_key(SDLK_RIGHT, 0); }

    /* A = Left Click / Confirm, B = Right Click / Cancel */
    int cx = (int)g_rt.cursor_x, cy = (int)g_rt.cursor_y;
    if (edge & (1u << CP_A)) {
        g_rt.a_down = true;
        bridge_mouse_button(SDL_BUTTON_LEFT, 1, cx, cy);
    }
    if ((released & (1u << CP_A)) && g_rt.a_down) {
        g_rt.a_down = false;
        bridge_mouse_button(SDL_BUTTON_LEFT, 0, cx, cy);
    }
    if (edge & (1u << CP_B)) {
        g_rt.b_down = true;
        bridge_mouse_button(SDL_BUTTON_RIGHT, 1, cx, cy);
    }
    if ((released & (1u << CP_B)) && g_rt.b_down) {
        g_rt.b_down = false;
        bridge_mouse_button(SDL_BUTTON_RIGHT, 0, cx, cy);
    }

    /* ZR = Toggle Skip */
    if (edge & (1u << CP_ZR)) {
        char st[96] = {0};
        on_menu_action(NULL, RT_ACT_SKIP, 1, st, NULL);
        if (st[0]) runtime_menu_show_toast(st);
    }

    /* ZL = Toggle Auto (AI6) or Hold Ctrl-Skip (AI5) */
    if (g_rt.is_ai6) {
        if (edge & (1u << CP_ZL)) {
            char st[96] = {0};
            on_menu_action(NULL, RT_ACT_AUTO, 1, st, NULL);
            if (st[0]) runtime_menu_show_toast(st);
        }
    } else {
        if (edge & (1u << CP_ZL)) {
            g_rt.zl_ctrl_down = true;
            bridge_send_key(SDLK_LCTRL, 1);
        }
        if ((released & (1u << CP_ZL)) && g_rt.zl_ctrl_down) {
            g_rt.zl_ctrl_down = false;
            bridge_send_key(SDLK_LCTRL, 0);
        }
    }

    /* X = Backlog (AI6) / Hide Message Space (AI5) */
    if (edge & (1u << CP_X)) {
        if (g_rt.is_ai6)
            on_menu_action(NULL, RT_ACT_BACKLOG, 1, NULL, NULL);
        else {
            g_rt.injected_keys |= 1u << CP_X;
            bridge_send_key(SDLK_SPACE, 1);
        }
    }
    if (!g_rt.is_ai6 && (released & (1u << CP_X)) && (g_rt.injected_keys & (1u << CP_X))) {
        g_rt.injected_keys &= ~(1u << CP_X);
        bridge_send_key(SDLK_SPACE, 0);
    }

    /* Y = Quick Save (AI6) / Escape Menu (AI5) */
    if (edge & (1u << CP_Y)) {
        if (g_rt.is_ai6) {
            char st[96] = {0};
            on_menu_action(NULL, RT_ACT_QUICKSAVE, 1, st, NULL);
            if (st[0]) runtime_menu_show_toast(st);
        } else {
            g_rt.injected_keys |= 1u << CP_Y;
            bridge_send_key(SDLK_ESCAPE, 1);
        }
    }
    if (!g_rt.is_ai6 && (released & (1u << CP_Y)) && (g_rt.injected_keys & (1u << CP_Y))) {
        g_rt.injected_keys &= ~(1u << CP_Y);
        bridge_send_key(SDLK_ESCAPE, 0);
    }

    /* Minus = Quick Screenshot */
    if (edge & (1u << CP_MINUS)) {
        char st[96] = {0};
        take_screenshot(st);
        if (st[0]) runtime_menu_show_toast(st);
    }

    if (out_paused) *out_paused = 0;
    return atomic_load_explicit(&g_exit_requested, memory_order_acquire) ? 1 : 0;
}

static void draw_software_cursor(SDL_Renderer *renderer, int x, int y)
{
    if (g_rt.cursor_ren != renderer) {
        if (g_rt.cursor_tex) {
            SDL_DestroyTexture(g_rt.cursor_tex);
            g_rt.cursor_tex = NULL;
        }
        g_rt.cursor_ren = renderer;
    }
    if (!g_rt.cursor_tex) {
        /* Bake crisp 16x24 high-contrast arrow cursor once into a static RGBA32 texture. */
        static const uint8_t outline[12] = {
            0x80, 0xC0, 0xE0, 0xF0, 0xF8, 0xFC, 0xFE, 0xFC, 0xD8, 0x9C, 0x0C, 0x06
        };
        static const uint8_t fill[12] = {
            0x00, 0x40, 0x60, 0x70, 0x78, 0x7C, 0x78, 0x60, 0x48, 0x0C, 0x04, 0x00
        };
        uint8_t px[24][16][4];
        memset(px, 0, sizeof(px));
        for (int row = 0; row < 12; ++row) {
            for (int col = 0; col < 8; ++col) {
                uint8_t r = 0, g = 0, b = 0, a = 0;
                if (fill[row] & (0x80u >> col)) {
                    r = 250; g = 252; b = 255; a = 255;
                } else if (outline[row] & (0x80u >> col)) {
                    r = 16; g = 20; b = 32; a = 235;
                }
                if (a) {
                    for (int dy = 0; dy < 2; ++dy) {
                        for (int dx = 0; dx < 2; ++dx) {
                            px[row * 2 + dy][col * 2 + dx][0] = r;
                            px[row * 2 + dy][col * 2 + dx][1] = g;
                            px[row * 2 + dy][col * 2 + dx][2] = b;
                            px[row * 2 + dy][col * 2 + dx][3] = a;
                        }
                    }
                }
            }
        }
        g_rt.cursor_tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                            SDL_TEXTUREACCESS_STATIC, 16, 24);
        if (g_rt.cursor_tex) {
            SDL_SetTextureBlendMode(g_rt.cursor_tex, SDL_BLENDMODE_BLEND);
            SDL_UpdateTexture(g_rt.cursor_tex, NULL, px, 16 * 4);
        }
    }
    if (g_rt.cursor_tex) {
        SDL_Rect dst = {x, y, 16, 24};
        SDL_RenderCopy(renderer, g_rt.cursor_tex, NULL, &dst);
    }
}

bool elfhub_switch_runtime_overlay_dirty(void)
{
    if (!g_rt.active)
        return false;
    if (g_rt.overlay_dirty)
        return true;
    if (runtime_menu_overlay_dirty())
        return true;
    bool menu_open = runtime_menu_is_open();
    bool cur_vis = !menu_open && g_rt.cursor_visible;
    if (cur_vis != g_rt.last_cursor_visible)
        return true;
    if (cur_vis && ((int)g_rt.cursor_x != g_rt.last_cursor_x || (int)g_rt.cursor_y != g_rt.last_cursor_y))
        return true;
    bool touch_en = !menu_open && g_profile.touch_enabled;
    uint32_t touch_held = touch_en ? held_touch_buttons() : 0;
    if (touch_en != g_rt.last_touch_enabled || (touch_en && touch_held != g_rt.last_touch_held))
        return true;
    return false;
}

void elfhub_switch_runtime_present_overlay(struct SDL_Renderer *renderer)
{
    if (!g_rt.active || !renderer)
        return;

    SDL_Color prev_col = {0, 0, 0, 255};
    SDL_BlendMode prev_blend = SDL_BLENDMODE_NONE;
    SDL_GetRenderDrawColor(renderer, &prev_col.r, &prev_col.g, &prev_col.b, &prev_col.a);
    SDL_GetRenderDrawBlendMode(renderer, &prev_blend);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);

    bool menu_open = runtime_menu_is_open();
    if (!menu_open) {
        if (g_profile.touch_enabled)
            switch_controls_draw_sdl(renderer);
        if (g_rt.cursor_visible)
            draw_software_cursor(renderer, (int)g_rt.cursor_x, (int)g_rt.cursor_y);
    }

    RuntimeMenuHost host = build_menu_host();
    runtime_menu_present(renderer, &host);

    SDL_SetRenderDrawBlendMode(renderer, prev_blend);
    SDL_SetRenderDrawColor(renderer, prev_col.r, prev_col.g, prev_col.b, prev_col.a);

    g_rt.last_cursor_visible = !menu_open && g_rt.cursor_visible;
    g_rt.last_cursor_x = (int)g_rt.cursor_x;
    g_rt.last_cursor_y = (int)g_rt.cursor_y;
    g_rt.last_touch_enabled = !menu_open && g_profile.touch_enabled;
    g_rt.last_touch_held = g_rt.last_touch_enabled ? held_touch_buttons() : 0;
    g_rt.overlay_dirty = false;
}
