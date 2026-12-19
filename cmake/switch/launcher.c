#ifndef SDL_MAIN_HANDLED
#define SDL_MAIN_HANDLED
#endif

#include <SDL.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "hub/controller_runtime.h"
#include "hub/fs_util.h"
#include "hub/model.h"
#include "launcher.h"
#include "picker_art.h"
#include "picker_renderer.h"
#include "switch_crash.h"
#include "../../engine/elfhub_platform.h"

#if defined(ELFHUB_SWITCH_AI6)
#include "../../engine/ai6_bridge.h"
#ifndef ELFHUB_ENGINE
#define ELFHUB_ENGINE "ai6win"
#endif
#define ELFHUB_ENGINE_ENUM HUB_AI6WIN
#elif defined(ELFHUB_SWITCH_AI5)
#include "../../ai5_engine/compat/ai5_bridge.h"
#ifndef ELFHUB_ENGINE
#define ELFHUB_ENGINE "ai5win"
#endif
#define ELFHUB_ENGINE_ENUM HUB_AI5WIN
#else
#error "Define ELFHUB_SWITCH_AI5 or ELFHUB_SWITCH_AI6 when compiling launcher.c"
#endif

#define ENGINE_ROOT HUB_ROOT "/" ELFHUB_ENGINE
#define GAMES_DIR   ENGINE_ROOT "/games"
#define SAVES_DIR   ENGINE_ROOT "/saves"

static char g_launch_error[512];
static bool g_romfs_mounted;
static HubHandoff g_request;

static void exit_romfs(void)
{
#ifdef __SWITCH__
    if (g_romfs_mounted) {
        g_romfs_mounted = false;
        romfsExit();
    }
#endif
}

void elfhub_switch_set_launch_error(const char *message)
{
    if (!message || !*message) {
        snprintf(g_launch_error, sizeof(g_launch_error), "Engine startup failed");
        return;
    }
    size_t length = strcspn(message, "\r\n");
    if (length)
        snprintf(g_launch_error, sizeof(g_launch_error), "%.*s", (int)length, message);
    else
        snprintf(g_launch_error, sizeof(g_launch_error), "Engine startup failed");
}

static bool file_exists_nonempty(const char *path)
{
    struct stat st;
    return path && *path && stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

static const char *resolve_best_font(HubTextEncoding enc)
{
    if (enc == HUB_ENCODING_CP936 || enc == HUB_ENCODING_UTF8 || enc == HUB_ENCODING_AUTO) {
        static const char *const cn_pref[] = {
            HUB_ROOT "/assets/fonts/NotoSansCJK-Regular.ttc",
            HUB_ROOT "/assets/fonts/HanaMinA.ttf",
            HUB_ROOT "/assets/fonts/SwitchCJK.ttf",
            HUB_ROOT "/assets/fonts/SwitchStandard.ttf",
            HUB_ROOT "/assets/fonts/Kosugi-Regular.ttf",
            HUB_ROOT "/assets/fonts/DotGothic16-Regular.ttf",
        };
        for (size_t i = 0; i < sizeof(cn_pref) / sizeof(*cn_pref); ++i)
            if (file_exists_nonempty(cn_pref[i]))
                return cn_pref[i];
    } else {
        static const char *const jp_pref[] = {
            HUB_ROOT "/assets/fonts/NotoSansCJK-Regular.ttc",
            HUB_ROOT "/assets/fonts/SwitchStandard.ttf",
            HUB_ROOT "/assets/fonts/Kosugi-Regular.ttf",
            HUB_ROOT "/assets/fonts/DotGothic16-Regular.ttf",
            HUB_ROOT "/assets/fonts/HanaMinA.ttf",
            HUB_ROOT "/assets/fonts/SwitchCJK.ttf",
        };
        for (size_t i = 0; i < sizeof(jp_pref) / sizeof(*jp_pref); ++i)
            if (file_exists_nonempty(jp_pref[i]))
                return jp_pref[i];
    }
    return NULL;
}

static bool prepare_save(const char *game_dir, char *save_dir, size_t size)
{
    const char *slash = strrchr(game_dir, '/');
    const char *name = slash ? slash + 1 : game_dir;
    if (!name || !*name)
        return false;
    int n = snprintf(save_dir, size, SAVES_DIR "/%s", name);
    if (n <= 0 || (size_t)n >= size)
        return false;
    return hub_mkdir_p(save_dir) && hub_save_recover(save_dir) && hub_mkdir_p(save_dir);
}

#if defined(ELFHUB_SWITCH_AI6)
static const ElfCatalogItem *resolve_ai6_catalog(const char *game_dir, const char *game_name)
{
    static const char *const markers[] = {HUB_ONLINE_SLUG_MARKER, HUB_ONLINE_MARKER};
    for (size_t i = 0; i < sizeof(markers) / sizeof(*markers); ++i) {
        char path[HUB_PATH_SIZE];
        if ((size_t)snprintf(path, sizeof(path), "%s/%s", game_dir, markers[i]) < sizeof(path)) {
            FILE *fp = fopen(path, "rb");
            if (fp) {
                char slug[64] = {0};
                size_t n = fread(slug, 1, sizeof(slug) - 1, fp);
                fclose(fp);
                slug[n] = '\0';
                slug[strcspn(slug, "\r\n \t")] = '\0';
                const ElfCatalogItem *item = slug[0] ? hub_catalog_find(slug) : NULL;
                if (item)
                    return item;
            }
        }
    }
    return hub_catalog_match_name(game_name);
}
#endif

static int launch_game(const char *game_dir, char *save_dir)
{
    SDL_SetMainReady();
    setenv("ELFHUB_GAME_DIR", game_dir, 1);
    setenv("ELFHUB_CRASH_LOG_PATH", HUB_ROOT "/crash.log", 1);

    HubSettings settings;
    hub_settings_defaults(&settings);
    (void)hub_settings_load(HUB_ROOT, &settings);

    if (settings.vsync_mode == HUB_VSYNC_ON) {
        SDL_SetHint(SDL_HINT_RENDER_VSYNC, "1");
        setenv("ELFHUB_FORCE_VSYNC", "on", 1);
    } else if (settings.vsync_mode == HUB_VSYNC_OFF) {
        SDL_SetHint(SDL_HINT_RENDER_VSYNC, "0");
        setenv("ELFHUB_FORCE_VSYNC", "off", 1);
    } else {
        unsetenv("ELFHUB_FORCE_VSYNC");
    }
    if (settings.target_fps == 30 || settings.target_fps == 60) {
        char fps_env[16];
        snprintf(fps_env, sizeof(fps_env), "%d", settings.target_fps);
        setenv("ELFHUB_TARGET_FPS", fps_env, 1);
    } else {
        unsetenv("ELFHUB_TARGET_FPS");
    }

    HubTextEncoding enc = hub_game_encoding_get(game_dir);
    if (enc == HUB_ENCODING_AUTO)
        enc = settings.default_encoding;
    const char *enc_cli = hub_text_encoding_cli(enc);
    const char *font_path = resolve_best_font(enc);
    const char *slash = strrchr(game_dir, '/');
    const char *game_name = slash ? slash + 1 : game_dir;

    switch_controls_load(ELFHUB_ENGINE, game_dir);

#if defined(ELFHUB_SWITCH_AI6)
    int speed = hub_game_speed_get(game_dir);
    switch_controls_set_initial_speed(speed);
    char speed_arg[16], width_arg[16], height_arg[16];
    snprintf(speed_arg, sizeof(speed_arg), "%d", speed);
    const ElfCatalogItem *cat = resolve_ai6_catalog(game_dir, game_name);

    char *args[28];
    int argc = 0;
    args[argc++] = ELFHUB_ENGINE;
    args[argc++] = "--game-dir";
    args[argc++] = (char *)game_dir;
    args[argc++] = "--save-dir";
    args[argc++] = save_dir;
    args[argc++] = "--encoding";
    args[argc++] = (char *)enc_cli;
    args[argc++] = "--game-name";
    args[argc++] = (char *)game_name;
    args[argc++] = "--speed";
    args[argc++] = speed_arg;
    if (cat) {
        if (cat->id && cat->id[0]) {
            args[argc++] = "--game-id";
            args[argc++] = (char *)cat->id;
        }
        if (cat->width > 0 && cat->height > 0) {
            snprintf(width_arg, sizeof(width_arg), "%d", cat->width);
            snprintf(height_arg, sizeof(height_arg), "%d", cat->height);
            args[argc++] = "--width";
            args[argc++] = width_arg;
            args[argc++] = "--height";
            args[argc++] = height_arg;
        }
    }
    if (font_path) {
        args[argc++] = "--font";
        args[argc++] = (char *)font_path;
    }
    args[argc] = NULL;
    return ai6_engine_main(argc, args);
#elif defined(ELFHUB_SWITCH_AI5)
    char ai5_id[64] = {0};
    bool has_ai5_id = hub_detect_ai5_game_id(game_dir, game_name, ai5_id);

    char *args[28];
    int argc = 0;
    args[argc++] = ELFHUB_ENGINE;
    args[argc++] = "--controller-disable"; /* controller_runtime.c handles Switch Joy-Con/Pro */
    args[argc++] = "--game-dir";
    args[argc++] = (char *)game_dir;
    args[argc++] = "--save-dir";
    args[argc++] = save_dir;
    args[argc++] = "--encoding";
    args[argc++] = (char *)enc_cli;
    if (has_ai5_id && ai5_id[0]) {
        args[argc++] = "--game-id";
        args[argc++] = ai5_id;
    }
    if (font_path) {
        args[argc++] = "--font";
        args[argc++] = (char *)font_path;
    }
    args[argc] = NULL;
    return ai5_engine_main(argc, args);
#endif
}

/* =========================================================================
 * Standalone Fallback Picker (when launched directly from hbmenu)
 * ========================================================================= */

static void picker_draw(Picker *picker, char **names, size_t count, size_t selected,
                        const u16 *logo, u16 *const covers[CARD_COUNT],
                        const char *error_game, const char *error)
{
    for (int y = 107; y < 628; ++y) {
        picker_panel(picker, 0, y, PICKER_WIDTH, 1, 0,
                     picker_mix(picker->theme.bg_top, picker->theme.bg_bottom,
                                (unsigned)(y * 255 / PICKER_HEIGHT)));
    }
    picker_panel(picker, 0, 0, PICKER_WIDTH, 106, 0, PICKER_COL_SURFACE(picker));
    picker_panel(picker, 0, 106, PICKER_WIDTH, 1, 0, PICKER_COL_OUTLINE(picker));
    if (logo)
        picker_image(picker, 64, 23, 58, 58, 15, logo);
    picker_label(picker, 141, 65, 470, 36, PICKER_COL_INK(picker), "ElfHub");
    picker_panel(picker, 944, 32, 272, 42, 21, PICKER_COL_CHIP(picker));
    picker_label(picker, 969, 60, 1202, 21, PICKER_COL_PRIMARY(picker), ELFHUB_ENGINE "  /  SWITCH");

    picker_label(picker, 64, 151, 450, 17, PICKER_COL_PRIMARY(picker), "LOCAL LIBRARY");
    picker_label(picker, 64, 203, 825, 44, PICKER_COL_INK(picker), "Your games");
    if (count) {
        char position[64];
        snprintf(position, sizeof(position), "%zu of %zu", selected + 1, count);
        picker_label(picker, 1070, 200, 1216, 21, PICKER_COL_MUTED(picker), position);
        size_t first = selected / CARD_COUNT * CARD_COUNT;
        for (size_t i = first; i < count && i < first + CARD_COUNT; ++i) {
            int x = 64 + (int)(i - first) * (CARD_WIDTH + 18);
            bool focus = i == selected;
            picker_panel(picker, x, 242, CARD_WIDTH, 334, 22,
                         focus ? PICKER_COL_PRIMARY(picker) : PICKER_COL_OUTLINE(picker));
            picker_panel(picker, x + 3, 245, CARD_WIDTH - 6, 328, 19,
                         focus ? PICKER_COL_CHIP(picker) : PICKER_COL_SURFACE(picker));
            if (covers[i - first])
                picker_image(picker, x + 12, 254, ART_WIDTH, ART_HEIGHT, 16, covers[i - first]);
            else
                picker_placeholder(picker, x + 12, 254, names[i]);
            picker_label(picker, x + 18, 492, x + CARD_WIDTH - 15, 25, PICKER_COL_INK(picker), names[i]);
            if (focus) {
                picker_panel(picker, x + 17, 518, 117, 34, 17, PICKER_COL_CHIP(picker));
                picker_label(picker, x + 31, 542, x + 129, 17, PICKER_COL_PRIMARY(picker), "SELECTED");
            } else {
                picker_label(picker, x + 18, 542, x + CARD_WIDTH - 15, 17, PICKER_COL_MUTED(picker), "LOCAL GAME");
            }
        }
    } else {
        picker_panel(picker, 64, 242, 1152, 334, 22, PICKER_COL_OUTLINE(picker));
        picker_panel(picker, 65, 243, 1150, 332, 21, PICKER_COL_SURFACE(picker));
        picker_label(picker, 420, 396, 1020, 32, PICKER_COL_INK(picker), "No games found in folder:");
        picker_panel(picker, 288, 442, 704, 54, 15, PICKER_COL_VARIANT(picker));
        picker_label(picker, 316, 476, 960, 21, PICKER_COL_PRIMARY(picker), GAMES_DIR);
    }
    picker_panel(picker, 0, 628, PICKER_WIDTH, 1, 0, PICKER_COL_OUTLINE(picker));
    picker_panel(picker, 0, 629, PICKER_WIDTH, 91, 0, PICKER_COL_SURFACE(picker));
    if (count) {
        picker_panel(picker, 64, 652, 92, 34, 17, PICKER_COL_VARIANT(picker));
        picker_label(picker, 78, 676, 150, 18, PICKER_COL_INK(picker), "D-pad");
        picker_label(picker, 170, 676, 450, 21, PICKER_COL_MUTED(picker), "Browse games");
        picker_hint(picker, 930, "A", error ? "Dismiss" : "Start", true);
    }
    picker_hint(picker, 1110, "B", "Exit", false);

    if (error) {
        for (int y = 107; y < 628; ++y) {
            u16 *row = picker->pixels + y * picker->stride;
            for (int x = 0; x < PICKER_WIDTH; ++x)
                row[x] = (u16)((row[x] & 0xf7deu) >> 1);
        }
        picker_panel(picker, 222, 242, 836, 286, 23, PICKER_COL_OUTLINE(picker));
        picker_panel(picker, 224, 244, 832, 282, 21, PICKER_COL_VARIANT(picker));
        picker_label(picker, 260, 305, 1022, 28, PICKER_COL_WARN(picker), "Unable to start game");
        picker_label(picker, 260, 365, 1020, 30, PICKER_COL_INK(picker), error_game);
        picker_label(picker, 260, 410, 1020, 21, PICKER_COL_MUTED(picker), error);
        picker_panel(picker, 258, 450, 177, 46, 16, PICKER_COL_PRIMARY(picker));
        picker_label(picker, 279, 479, 415, 20, PICKER_COL_ON_PRIMARY(picker), "A   Dismiss");
    }
}

static int compare_names(const void *a, const void *b)
{
    return strcasecmp(*(const char *const *)a, *(const char *const *)b);
}

#ifdef __SWITCH__
static int choose_game(Picker *picker, char game[HUB_PATH_SIZE], const char *initial_error)
{
    char error_game[256] = {0};
    char local_err[256] = {0};
    const char *error = initial_error;
    if (error) {
        const char *slash = strrchr(game, '/');
        snprintf(error_game, sizeof(error_game), "%s", slash ? slash + 1 : game);
    }
    DIR *dir = opendir(GAMES_DIR);
    char **names = NULL;
    size_t count = 0;
    if (dir) {
        for (struct dirent *ent; (ent = readdir(dir));) {
            struct stat st;
            if (ent->d_name[0] == '.' ||
                (size_t)snprintf(game, HUB_PATH_SIZE, GAMES_DIR "/%s", ent->d_name) >= HUB_PATH_SIZE ||
                stat(game, &st) || !S_ISDIR(st.st_mode))
                continue;
            char *name = strdup(ent->d_name);
            char **next = name ? realloc(names, (count + 1) * sizeof(*names)) : NULL;
            if (!next) { free(name); break; }
            names = next;
            names[count++] = name;
        }
        closedir(dir);
    }
    if (count > 1)
        qsort(names, count, sizeof(*names), compare_names);

    const u64 directions = HidNpadButton_Up | HidNpadButton_Down | HidNpadButton_Left | HidNpadButton_Right |
                           HidNpadButton_StickLUp | HidNpadButton_StickLDown |
                           HidNpadButton_StickLLeft | HidNpadButton_StickLRight;
    PadState pad;
    PadRepeater repeater;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    padRepeaterInitialize(&repeater, 18, 6);
    size_t selected = 0;
    u16 *logo = picker_art_load("romfs:/elfhub.png", 58, 58);
    u16 *covers[CARD_COUNT] = {0};
    size_t page = 0, loaded = 0;
    int accepted = 0;
    bool redraw = true;
    bool wait_release = initial_error != NULL;

    while (appletMainLoop()) {
        padUpdate(&pad);
        u64 keys = padGetButtonsDown(&pad);
        u64 held = padGetButtons(&pad);
        if (keys & (HidNpadButton_B | HidNpadButton_Plus))
            break;
        if (wait_release) {
            keys &= ~HidNpadButton_A;
            wait_release = (held & HidNpadButton_A) != 0;
        }
        padRepeaterUpdate(&repeater, held & directions);
        keys |= padRepeaterGetButtons(&repeater);
        if (count && (keys & HidNpadButton_A)) {
            if (error) {
                error = NULL;
            } else {
                snprintf(game, HUB_PATH_SIZE, GAMES_DIR "/%s", names[selected]);
                if (hub_validate_engine_dir(game, ELFHUB_ENGINE_ENUM, local_err, sizeof(local_err))) {
                    accepted = 1;
                    break;
                }
                error = local_err;
                snprintf(error_game, sizeof(error_game), "%s", names[selected]);
            }
            redraw = true;
        }
        if (count && (keys & directions)) {
            size_t next = (keys & (HidNpadButton_Up | HidNpadButton_Left |
                                   HidNpadButton_StickLUp | HidNpadButton_StickLLeft))
                ? (selected + count - 1) % count : (selected + 1) % count;
            redraw |= selected != next || error != NULL;
            selected = next;
            error = NULL;
        }
        size_t first = selected / CARD_COUNT * CARD_COUNT;
        if (first != page) {
            for (size_t i = 0; i < loaded; ++i) { free(covers[i]); covers[i] = NULL; }
            page = first;
            loaded = 0;
        }
        if (!redraw && loaded < CARD_COUNT && first + loaded < count) {
            char path[HUB_PATH_SIZE];
            if ((size_t)snprintf(path, sizeof(path), GAMES_DIR "/%s", names[first + loaded]) < sizeof(path)) {
                covers[loaded] = picker_art_cover(path, ART_WIDTH, ART_HEIGHT);
                redraw = covers[loaded] != NULL;
            }
            ++loaded;
        }
        if (redraw) {
            picker_begin(picker, false);
            picker_draw(picker, names, count, selected, logo, covers, error_game, error);
            redraw = false;
            framebufferEnd(&picker->fb);
        } else {
            svcSleepThread(16000000);
        }
    }
    free(logo);
    for (size_t i = 0; i < loaded; ++i) free(covers[i]);
    for (size_t i = 0; i < count; ++i) free(names[i]);
    free(names);
    return accepted;
}

static int standalone_main(void)
{
    char game[HUB_PATH_SIZE] = {0}, save[HUB_PATH_SIZE] = {0};
    if (!g_romfs_mounted && R_SUCCEEDED(romfsInit()))
        g_romfs_mounted = true;
    static bool romfs_atexit;
    if (!romfs_atexit) {
        atexit(exit_romfs);
        romfs_atexit = true;
    }
    bool retained_nv = false;
    int result = 1;
    for (;;) {
        Picker picker = {0};
        if (!picker_open(&picker)) {
            picker_close(&picker);
            elfhub_switch_show_fatal_error("ElfHub (" ELFHUB_ENGINE ")",
                                           "Failed to initialize standalone picker display or fonts.");
            break;
        }
        HubSettings cfg;
        hub_settings_defaults(&cfg);
        (void)hub_settings_load(HUB_ROOT, &cfg);
        picker_set_theme(&picker, hub_theme_colors(cfg.theme, cfg.palette));

        bool selected = false;
        while ((selected = (choose_game(&picker, game, g_launch_error[0] ? g_launch_error : NULL) != 0)) &&
               !prepare_save(game, save, sizeof(save))) {
            elfhub_switch_set_launch_error("Cannot create a writable save folder under " SAVES_DIR);
        }
        if (!selected) {
            picker_close(&picker);
            result = 0;
            break;
        }
        if (!retained_nv && R_SUCCEEDED(nvInitialize())) {
            atexit(nvExit);
            retained_nv = true;
        }
        picker_close(&picker);
        g_launch_error[0] = '\0';
        result = launch_game(game, save);
        elfhub_switch_runtime_fini();
        if (SDL_WasInit(0) != 0)
            SDL_Quit();
        if (!g_launch_error[0])
            break;
    }
    exit_romfs();
    return result;
}
#else
static int standalone_main(void) { return 0; }
#endif

static void return_to_hub(void)
{
    /* Mandatory Switch handoff teardown order:
     * 1. Tear down runtime hooks/textures/controllers cleanly (idempotent)
     * 2. Stop any lingering SDL audio/timer threads before hbloader unmaps this NRO
     * 3. Unmount ROMFS
     * 4. Persist hub.return & hand off to ElfHub.nro via envSetNextLoad */
    elfhub_switch_runtime_fini();
    if (SDL_WasInit(0) != 0)
        SDL_Quit();
    exit_romfs();
#ifdef __SWITCH__
    if (!envHasNextLoad())
        return;
    char hub_nro[HUB_PATH_SIZE];
    if (!hub_nro_path(hub_nro, "ElfHub.nro") || access(hub_nro, R_OK) != 0)
        snprintf(hub_nro, sizeof(hub_nro), "%s", HUB_NRO);
    if (access(hub_nro, R_OK) != 0)
        return;
    snprintf(g_request.error, sizeof(g_request.error), "%s", g_launch_error);
    if (!hub_handoff_write(HUB_ROOT, true, &g_request))
        hub_handoff_clear(HUB_ROOT, true);
    char next_args[HUB_PATH_SIZE + 32];
    snprintf(next_args, sizeof(next_args), "%s %s", hub_nro, HUB_RETURN_ARG);
    if (R_FAILED(envSetNextLoad(hub_nro, next_args)))
        hub_handoff_clear(HUB_ROOT, true);
#endif
}

int main(int argc, char **argv)
{
    hub_set_nro_dir_from_argv0(argc > 0 ? argv[0] : NULL);
    elfhub_switch_crash_set_tag(ELFHUB_ENGINE);
    setenv("ELFHUB_CRASH_LOG_PATH", HUB_ROOT "/crash.log", 1);

    if (argc != 2 || strcmp(argv[1], HUB_REQUEST_ARG) != 0)
        return standalone_main();
    if (!hub_handoff_take(HUB_ROOT, false, &g_request) ||
        strcmp(hub_engines[g_request.game.engine].id, ELFHUB_ENGINE) != 0)
        return standalone_main();

    if (atexit(return_to_hub) != 0)
        return 1;

    char game[HUB_PATH_SIZE], save[HUB_PATH_SIZE], reason[256];
    if (!hub_game_path(HUB_ROOT, &g_request.game, game)) {
        elfhub_switch_set_launch_error("Game path is too long");
        return 1;
    }
    if (!hub_validate_engine_dir(game, ELFHUB_ENGINE_ENUM, reason, sizeof(reason))) {
        elfhub_switch_set_launch_error(reason);
        return 1;
    }
    if (!prepare_save(game, save, sizeof(save))) {
        elfhub_switch_set_launch_error("Cannot create a writable save folder under " SAVES_DIR);
        return 1;
    }
    int rc = launch_game(game, save);
    if (rc != 0 && !g_launch_error[0])
        elfhub_switch_set_launch_error("Engine exited unexpectedly");
    return rc;
}
