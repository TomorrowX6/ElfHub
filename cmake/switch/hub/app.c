#include "hub.h"
#include "fs_util.h"
#include "install_transaction.h"
#include "online_download.h"
#include "online_install.h"
#include "platform.h"
#include "support_files.h"
#include "update_screen.h"
#include "webdav_sync.h"
#include "../picker_art.h"
#include "../picker_renderer.h"
#include "../switch_crash.h"

#include <curl/curl.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    const HubScreen *screen;
    size_t focus;
    HubGame game;
    bool has_game;
} Frame;

enum { ARTWORK_CACHE_SLOTS = 24 };

typedef struct {
    char key[HUB_PATH_SIZE];
    u16 *image;
    uint64_t last_used;
    bool cover;
    bool used;
} ArtworkSlot;

struct HubApp {
    Picker picker;
    u16 *logo;
    ArtworkSlot artwork[ARTWORK_CACHE_SLOTS];
    uint64_t artwork_clock;
    bool loaded_artwork;
    bool artwork_pending;
    bool dirty;
    HubLibrary library;
    HubFavorites favorites;
    HubSettings settings;
    HubHandoff returned;
    const HubScreen *screens[64];
    const HubActionEntry *actions[HUB_ACTION_GROUPS][32];
    Frame stack[12];
    size_t screen_count, action_count[HUB_ACTION_GROUPS], depth;
    u64 blocked;
    bool latch_release, running;
    char dialog_title[128], dialog_detail[512], toast[256];
    uint64_t toast_until_ms;
    uint64_t last_redraw_gen;
};

static bool g_https_ready;

bool hub_https_ready(void) { return g_https_ready; }

static uint64_t hub_monotonic_ms(void)
{
    return hub_monotonic_ns() / UINT64_C(1000000);
}

static void clear_artwork(HubApp *app)
{
    for (size_t i = 0; i < ARTWORK_CACHE_SLOTS; ++i) {
        free(app->artwork[i].image);
        app->artwork[i] = (ArtworkSlot){0};
    }
    app->artwork_clock = 0;
    app->artwork_pending = false;
}

static const u16 *visible_artwork(HubApp *app, size_t index, HubArtworkKey lookup,
                                  const void *data, bool cover)
{
    char key[HUB_PATH_SIZE];
    if (!lookup || !lookup(data, index, key))
        return NULL;
    size_t victim = 0;
    uint64_t oldest = UINT64_MAX;
    for (size_t i = 0; i < ARTWORK_CACHE_SLOTS; ++i) {
        ArtworkSlot *s = &app->artwork[i];
        if (s->used && s->cover == cover && !strcmp(s->key, key)) {
            s->last_used = ++app->artwork_clock;
            return s->image;
        }
        if (!s->used) {
            victim = i;
            oldest = 0;
        } else if (oldest != 0 && s->last_used < oldest) {
            oldest = s->last_used;
            victim = i;
        }
    }
    if (app->loaded_artwork) {
        app->artwork_pending = true;
        return NULL;
    }
    app->loaded_artwork = true;
    ArtworkSlot *cached = &app->artwork[victim];
    free(cached->image);
    snprintf(cached->key, sizeof(cached->key), "%s", key);
    cached->cover = cover;
    cached->used = true;
    cached->last_used = ++app->artwork_clock;
    cached->image = cover ? picker_art_cover(key, ART_WIDTH, ART_HEIGHT)
                          : picker_art_catalog(key, 48, 48);
    return cached->image;
}

bool hub_register_screen(HubApp *app, const HubScreen *screen)
{
    if (!app || !screen || !screen->id || !*screen->id || !screen->draw)
        return false;
    if (app->screen_count == sizeof(app->screens) / sizeof(*app->screens))
        return false;
    for (size_t i = 0; i < app->screen_count; ++i)
        if (!strcmp(app->screens[i]->id, screen->id))
            return false;
    app->screens[app->screen_count++] = screen;
    return true;
}

bool hub_register_action(HubApp *app, HubActionGroup group, const HubActionEntry *entry)
{
    if (!app || (unsigned)group >= HUB_ACTION_GROUPS || !entry ||
        (!entry->label && !entry->label_fn) || !entry->screen_id ||
        app->action_count[group] == sizeof(app->actions[group]) / sizeof(*app->actions[group]))
        return false;
    for (size_t i = 0; i < app->action_count[group]; ++i)
        if (!strcmp(app->actions[group][i]->screen_id, entry->screen_id))
            return false;
    app->actions[group][app->action_count[group]++] = entry;
    return true;
}

const HubActionEntry *hub_action_entry(const HubApp *app, HubActionGroup group,
                                       const HubGame *game, size_t index)
{
    if (!app || (unsigned)group >= HUB_ACTION_GROUPS)
        return NULL;
    for (size_t i = 0; i < app->action_count[group]; ++i) {
        const HubActionEntry *entry = app->actions[group][i];
        if ((!entry->available || entry->available(game)) && !index--)
            return entry;
    }
    return NULL;
}

bool hub_push(HubApp *app, const char *id, const HubGame *game)
{
    if (!app || !id || app->depth == sizeof(app->stack) / sizeof(*app->stack))
        return false;
    for (size_t i = 0; i < app->screen_count; ++i) {
        if (!strcmp(app->screens[i]->id, id)) {
            Frame *frame = &app->stack[app->depth++];
            *frame = (Frame){.screen = app->screens[i], .focus = (size_t)-1};
            if (game) {
                frame->game = *game;
                frame->has_game = true;
            }
            hub_wait_for_release(app);
            app->dirty = true;
            return true;
        }
    }
    return false;
}

bool hub_pop(HubApp *app)
{
    if (!app || app->depth <= 1)
        return false;
    --app->depth;
    hub_wait_for_release(app);
    app->dirty = true;
    return true;
}

void hub_wait_for_release(HubApp *app) { if (app) app->latch_release = true; }
void hub_request_quit(HubApp *app)     { if (app) app->running = false; }
const HubLibrary *hub_library(const HubApp *app) { return &app->library; }

bool hub_refresh_library(HubApp *app)
{
    if (!hub_library_scan(&app->library, hub_root()))
        return false;
    size_t count = 0;
    for (size_t i = 0; i < app->library.count; ++i)
        if (!hub_install_pending(hub_root(), &app->library.games[i]))
            app->library.games[count++] = app->library.games[i];
    app->library.count = count;
    hub_library_sort(&app->library, app->settings.sort);
    clear_artwork(app);
    hub_details_invalidate();
    app->dirty = true;
    return true;
}

HubSettings *hub_settings(HubApp *app) { return &app->settings; }

bool hub_is_favorite(const HubApp *app, const HubGame *game)
{
    if (!app || !game)
        return false;
    return hub_favorites_contains(&app->favorites, game->instance_id);
}

bool hub_toggle_favorite(HubApp *app, const HubGame *game)
{
    if (!app || !game)
        return false;
    bool ok = hub_favorites_toggle(hub_root(), &app->favorites, game->instance_id);
    if (ok)
        app->dirty = true;
    return ok;
}

bool hub_apply_settings(HubApp *app, const HubSettings *settings)
{
    if (!hub_settings_save(hub_root(), settings))
        return false;
    app->settings = *settings;
    hub_language_apply(settings->language, hub_system_language());
    picker_set_theme(&app->picker, hub_theme_colors(settings->theme, settings->palette));
    hub_library_sort(&app->library, settings->sort);
    app->dirty = true;
    return true;
}

const char *hub_returned_instance(const HubApp *app) { return app->returned.game.instance_id; }

void hub_dialog(HubApp *app, const char *title, const char *detail)
{
    snprintf(app->dialog_title, sizeof(app->dialog_title), "%s", title ? title : "");
    snprintf(app->dialog_detail, sizeof(app->dialog_detail), "%s", detail ? detail : "");
    app->dirty = true;
    hub_wait_for_release(app);
}

void hub_toast(HubApp *app, const char *message)
{
    snprintf(app->toast, sizeof(app->toast), "%s", message ? message : "");
    app->toast_until_ms = hub_monotonic_ms() + 2600u;
    app->dirty = true;
}

static void record_launch_error(HubApp *app, const HubGame *game, const char *title, const char *detail)
{
    hub_support_record_error(hub_root(), game, detail);
    hub_dialog(app, title, detail);
}

void hub_launch(HubApp *app, const HubGame *game)
{
    if (hub_online_worker_busy() || hub_webdav_worker_busy() ||
        hub_import_worker_busy() || hub_mods_worker_busy() || hub_update_install_busy()) {
        hub_dialog(app, hub_tr("无法启动游戏", "ゲームを起動できません", "Cannot start game"),
                   hub_tr("后台任务正在运行，请等待完成或取消后再启动游戏。",
                          "バックグラウンド処理が進行中です。完了またはキャンセルしてから起動してください。",
                          "A background task is still running. Wait or cancel before launching."));
        return;
    }
    /* Cancel & join lightweight background checks cleanly before handing off to engine NRO. */
    hub_update_cancel_and_join();
    hub_online_catalog_cancel_and_join();
    hub_webdav_sync_before_launch(hub_root(), game);
    char error[160] = {0};
    if (!hub_launch_game(app, game, error)) {
        record_launch_error(app, game,
                            hub_tr("无法启动游戏", "ゲームを起動できません", "Cannot start game"),
                            error[0] ? error : hub_tr("引擎启动失败。", "エンジンの起動に失敗しました。", "Engine launch failed."));
    }
}

bool hub_move_focus(size_t *focus, size_t count, size_t columns, size_t page, HubInput event)
{
    if (!count || !columns || !page)
        return false;
    if (*focus >= count)
        *focus = 0;
    size_t step = 0;
    switch (event) {
    case HUB_LEFT: case HUB_RIGHT: step = 1; break;
    case HUB_UP: case HUB_DOWN: step = columns; break;
    case HUB_PREV_PAGE: case HUB_NEXT_PAGE: step = page; break;
    default: return false;
    }
    if (event == HUB_LEFT || event == HUB_UP || event == HUB_PREV_PAGE)
        *focus = step > *focus ? 0 : *focus - step;
    else
        *focus += step < count - *focus ? step : count - *focus - 1;
    return true;
}

void hub_heading(HubApp *app, const char *title, const char *subtitle)
{
    Picker *p = &app->picker;
    picker_label(p, 64, 149, 1216, 18, PICKER_COL_PRIMARY(p), subtitle);
    picker_label(p, 64, 205, 1216, 44, PICKER_COL_INK(p), title);
}

void hub_library_heading(HubApp *app, const char *subtitle, bool online_focused)
{
    Picker *p = &app->picker;
    picker_panel(p, 64, 122, 1152, 58, 14, online_focused ? PICKER_COL_PRIMARY(p) : PICKER_COL_OUTLINE(p));
    picker_panel(p, 66, 124, 1148, 54, 12, online_focused ? PICKER_COL_CHIP(p) : PICKER_COL_SURFACE(p));
    char catalog_banner[128];
    snprintf(catalog_banner, sizeof(catalog_banner),
             hub_tr("在线下载  (%zu 款 Elf 作品目录)",
                    "オンラインダウンロード (全%zu作品)",
                    "Online Catalog (%zu Elf Titles)"),
             hub_online_catalog_count());
    picker_label(p, 88, 160, 850, 27, PICKER_COL_INK(p), catalog_banner);
    picker_label(p, 938, 159, 1192, 20, PICKER_COL_PRIMARY(p),
                 hub_tr("浏览目录  >", "カタログを見る  >", "Browse catalog  >"));
    picker_label(p, 64, 226, 370, 36, PICKER_COL_INK(p), hub_tr("我的游戏", "ゲーム一覧", "Your games"));
    picker_label(p, 375, 223, 1030, 18, PICKER_COL_PRIMARY(p), subtitle);
}

void hub_link_card(HubApp *app, const char *detail, const char *url)
{
    Picker *p = &app->picker;
    picker_panel(p, 64, 242, 1152, 148, 18, PICKER_COL_SURFACE(p));
    picker_label(p, 96, 298, 1184, 25, PICKER_COL_INK(p), detail);
    picker_label(p, 96, 353, 1184, 22, PICKER_COL_PRIMARY(p), url);
}

void hub_hints(HubApp *app, const char *confirm, const char *back, const char *action)
{
    hub_hints_extra(app, confirm, back, action, NULL, true);
}

void hub_hints_extra(HubApp *app, const char *confirm, const char *back, const char *action,
                     const char *secondary, bool paging)
{
    Picker *p = &app->picker;
    picker_panel(p, 0, 628, PICKER_WIDTH, 1, 0, PICKER_COL_OUTLINE(p));
    picker_panel(p, 0, 629, PICKER_WIDTH, 91, 0, PICKER_COL_SURFACE(p));
    if (paging) {
        picker_hint(p, 64, "L", hub_tr("上一页", "前のページ", "Prev page"), false);
        picker_hint(p, 296, "R", hub_tr("下一页", "次のページ", "Next page"), false);
    }
    if (secondary)
        picker_hint(p, 506, "Y", secondary, false);
    if (action)
        picker_hint(p, 692, "X", action, false);
    if (confirm)
        picker_hint(p, 900, "A", confirm, true);
    if (back)
        picker_hint(p, 1094, "B", back, false);
}

void hub_empty(HubApp *app, const char *title, const char *detail)
{
    Picker *p = &app->picker;
    picker_panel(p, 64, 242, 1152, 334, 22, PICKER_COL_SURFACE(p));
    picker_label(p, 160, 377, 1140, 34, PICKER_COL_INK(p), title);
    picker_label(p, 160, 426, 1140, 22, PICKER_COL_MUTED(p), detail);
}

void hub_progress_bar(HubApp *app, int y, unsigned permille, const char *title, const char *detail)
{
    Picker *p = &app->picker;
    if (permille > 1000) permille = 1000;
    picker_panel(p, 64, y, 1152, 112, 18, PICKER_COL_OUTLINE(p));
    picker_panel(p, 66, y + 2, 1148, 108, 16, PICKER_COL_SURFACE(p));
    picker_label(p, 92, y + 40, 1050, 24, PICKER_COL_INK(p), title ? title : "");
    char pct[16];
    snprintf(pct, sizeof(pct), "%u.%u%%", permille / 10u, permille % 10u);
    picker_label(p, 1090, y + 40, 1196, 22, PICKER_COL_PRIMARY(p), pct);
    picker_panel(p, 92, y + 54, 1096, 16, 8, PICKER_COL_VARIANT(p));
    int fill_w = (int)((1096u * permille) / 1000u);
    if (fill_w > 12)
        picker_panel(p, 92, y + 54, fill_w, 16, 8, PICKER_COL_PRIMARY(p));
    picker_label(p, 92, y + 96, 1188, 18, PICKER_COL_MUTED(p), detail ? detail : "");
}

void hub_text_lines(HubApp *app, const char *const *lines, size_t count, size_t scroll)
{
    Picker *p = &app->picker;
    picker_panel(p, 64, 232, 1152, 376, 16, PICKER_COL_OUTLINE(p));
    picker_panel(p, 66, 234, 1148, 372, 14, PICKER_COL_SURFACE(p));
    const size_t per_page = 12;
    for (size_t i = 0; i < per_page && scroll + i < count; ++i) {
        picker_label(p, 88, 268 + (int)i * 29, 1192, 19, PICKER_COL_INK(p), lines[scroll + i]);
    }
}

void hub_grid_art(HubApp *app, size_t count, size_t focus, HubItems items, HubArtworkKey artwork, const void *data)
{
    Picker *p = &app->picker;
    if (!count) {
        char empty_detail[192];
        snprintf(empty_detail, sizeof(empty_detail),
                 hub_tr("请通过上方在线下载，或在设置中导入 %s 内的游戏目录/压缩包/ISO。",
                        "上のオンラインダウンロード、または設定から %s のゲームをインポートしてください。",
                        "Use Online Catalog above or import folders/archives/ISOs from %s in Settings."),
                 hub_storage_label());
        hub_empty(app, hub_tr("暂无可显示的游戏", "表示できるゲームがありません", "No games installed"), empty_detail);
        return;
    }
    size_t first = focus < count ? focus / CARD_COUNT * CARD_COUNT : 0;
    for (size_t i = first; i < count && i < first + CARD_COUNT; ++i) {
        int x = 64 + (int)(i - first) * 292;
        bool active = (i == focus);
        HubItem item = items(data, i);
        picker_panel(p, x, 242, CARD_WIDTH, 334, 22, active ? PICKER_COL_PRIMARY(p) : PICKER_COL_OUTLINE(p));
        picker_panel(p, x + 3, 245, CARD_WIDTH - 6, 328, 19, active ? PICKER_COL_CHIP(p) : PICKER_COL_SURFACE(p));
        const u16 *image = visible_artwork(app, i, artwork, data, true);
        if (image)
            picker_image(p, x + 12, 254, ART_WIDTH, ART_HEIGHT, 16, image);
        else
            picker_placeholder(p, x + 12, 254, item.title);
        picker_label(p, x + 17, 494, x + CARD_WIDTH - 17, 23, PICKER_COL_INK(p), item.title);
        if (item.subtitle)
            picker_label(p, x + 17, 548, x + CARD_WIDTH - 17, 18, PICKER_COL_MUTED(p), item.subtitle);
    }
    char position[52];
    if (focus < count)
        snprintf(position, sizeof(position), "%zu / %zu", focus + 1, count);
    else
        snprintf(position, sizeof(position), hub_tr("共 %zu 款游戏", "%zu 本のゲーム", "%zu games"), count);
    picker_label(p, 1070, 223, 1216, 21, PICKER_COL_MUTED(p), position);
}

void hub_grid(HubApp *app, size_t count, size_t focus, HubItems items, const void *data)
{
    hub_grid_art(app, count, focus, items, NULL, data);
}

void hub_list_art(HubApp *app, size_t count, size_t focus, HubItems items, HubArtworkKey artwork, const void *data)
{
    Picker *p = &app->picker;
    const size_t page = 5;
    size_t first = focus < count ? focus / page * page : 0;
    for (size_t i = first; i < count && i < first + page; ++i) {
        int y = 239 + (int)(i - first) * 70;
        bool active = (i == focus);
        HubItem item = items(data, i);
        if (active)
            picker_panel(p, 62, y - 2, 1156, 64, 16, PICKER_COL_PRIMARY(p));
        picker_panel(p, 64, y, 1152, 60, 14, active ? PICKER_COL_CHIP(p) : PICKER_COL_SURFACE(p));
        const u16 *image = visible_artwork(app, i, artwork, data, false);
        if (image)
            picker_image(p, 74, y + 6, 48, 48, 7, image);
        picker_label(p, artwork ? 138 : 88, y + 38, 840, 25, PICKER_COL_INK(p), item.title);
        if (item.subtitle)
            picker_label(p, 860, y + 38, 1196, 20, active ? PICKER_COL_PRIMARY(p) : PICKER_COL_MUTED(p), item.subtitle);
    }
}

void hub_list(HubApp *app, size_t count, size_t focus, HubItems items, const void *data)
{
    hub_list_art(app, count, focus, items, NULL, data);
}

static void draw_frame(HubApp *app)
{
    app->loaded_artwork = false;
    Picker *p = &app->picker;
    picker_begin(p, false);
    for (int y = 107; y < 628; ++y) {
        picker_panel(p, 0, y, PICKER_WIDTH, 1, 0,
                     picker_mix(p->theme.bg_top, p->theme.bg_bottom, (unsigned)(y * 255 / PICKER_HEIGHT)));
    }
    picker_panel(p, 0, 0, PICKER_WIDTH, 106, 0, PICKER_COL_SURFACE(p));
    picker_panel(p, 0, 106, PICKER_WIDTH, 1, 0, PICKER_COL_OUTLINE(p));
    if (app->logo)
        picker_image(p, 64, 24, 58, 58, 16, app->logo);
    picker_label(p, 141, 69, 640, 38, PICKER_COL_INK(p), "ElfHub");
    picker_label(p, 300, 68, 600, 19, PICKER_COL_MUTED(p), "v" ELFHUB_APP_VERSION);

    picker_panel(p, 1018, 32, 198, 42, 21, PICKER_COL_CHIP(p));
    picker_label(p, 1042, 60, 1200, 20, PICKER_COL_PRIMARY(p), hub_platform_badge());

    Frame *top = &app->stack[app->depth - 1];
    top->screen->draw(app, &top->focus, top->has_game ? &top->game : NULL);

    if (app->toast_until_ms && app->toast[0]) {
        picker_panel(p, 312, 558, 656, 56, 16, PICKER_COL_OUTLINE(p));
        picker_panel(p, 314, 560, 652, 52, 14, PICKER_COL_CHIP(p));
        picker_label(p, 338, 595, 944, 21, PICKER_COL_INK(p), app->toast);
    }

    if (app->dialog_title[0]) {
        for (int y = 107; y < 628; ++y) {
            u16 *row = p->pixels + y * p->stride;
            for (int x = 0; x < PICKER_WIDTH; ++x)
                row[x] = (u16)((row[x] & 0xf7deu) >> 1);
        }
        picker_panel(p, 192, 228, 896, 260, 22, PICKER_COL_OUTLINE(p));
        picker_panel(p, 194, 230, 892, 256, 20, PICKER_COL_VARIANT(p));
        picker_label(p, 232, 294, 1052, 30, PICKER_COL_WARN(p), app->dialog_title);
        picker_label(p, 232, 352, 1052, 21, PICKER_COL_INK(p), app->dialog_detail);
        picker_panel(p, 232, 408, 172, 46, 16, PICKER_COL_PRIMARY(p));
        picker_label(p, 252, 438, 396, 20, PICKER_COL_ON_PRIMARY(p),
                     hub_tr("A   关闭", "A   閉じる", "A   Dismiss"));
    }
    picker_present(p);
}

static void dispatch(HubApp *app, HubInput input)
{
    app->dirty = true;
    if (app->dialog_title[0]) {
        if (input == HUB_CONFIRM || input == HUB_BACK) {
            app->dialog_title[0] = '\0';
            hub_wait_for_release(app);
        }
        return;
    }
    Frame *top = &app->stack[app->depth - 1];
    if (top->screen->input &&
        top->screen->input(app, &top->focus, top->has_game ? &top->game : NULL, input))
        return;
    if (input == HUB_BACK && !hub_pop(app))
        app->running = false;
}

static void sync_async_dirty(HubApp *app)
{
    hub_poll_update_check(app);
    uint64_t now_ms = hub_monotonic_ms();
    if (app->toast_until_ms && now_ms >= app->toast_until_ms) {
        app->toast_until_ms = 0;
        app->toast[0] = '\0';
        app->dirty = true;
    }
    uint64_t gen = hub_redraw_generation();
    if (gen != app->last_redraw_gen) {
        app->last_redraw_gen = gen;
        app->dirty = true;
    }
}

int main(int argc, char **argv)
{
    hub_set_nro_dir_from_argv0(argc > 0 ? argv[0] : NULL);
    elfhub_switch_crash_set_tag("ElfHub");
#ifndef ELFHUB_LINUX
    if (!hub_romfs_mount()) {
        elfhub_switch_show_fatal_error("ElfHub", "Failed to mount ROMFS.");
        return 1;
    }
#else
    hub_platform_install_signals();
#endif
    hub_lifecycle_init();
    static HubApp app;
    int status = 1;
    if (!picker_open(&app.picker)) {
        picker_close(&app.picker);
        elfhub_switch_show_fatal_error("ElfHub", "Failed to initialize display or system fonts.");
        goto finish;
    }

    g_https_ready = (curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK);

    char logo_path[HUB_PATH_SIZE];
    app.logo = hub_asset_path(logo_path, "elfhub.png") ? picker_art_load(logo_path, 58, 58) : NULL;

    bool settings_ok = hub_settings_load(hub_root(), &app.settings);
    (void)hub_favorites_load(hub_root(), &app.favorites);
    hub_language_apply(app.settings.language, hub_system_language());
    picker_set_theme(&app.picker, hub_theme_colors(app.settings.theme, app.settings.palette));

    hub_register_features(&app);
    if (!hub_push(&app, "library", NULL))
        goto finish;
    if (!settings_ok) {
        hub_toast(&app, hub_tr("设置文件已重置为默认值",
                               "設定ファイルを既定値にリセットしました",
                               "Settings reset to defaults"));
    }

    bool root_ok = hub_mkdir_p(hub_root());
#ifndef ELFHUB_LINUX
    if (root_ok)
        (void)hub_sync_shared_switch_assets();
#endif
    bool recovered = root_ok ? hub_install_recover(hub_root()) : false;
    if (!root_ok || !hub_refresh_library(&app)) {
        hub_toast(&app, hub_tr("无法扫描游戏库目录", "ゲームライブラリをスキャンできません", "Could not scan game library"));
    } else if (!recovered) {
        hub_toast(&app, hub_tr("已清理部分未完成的安装", "中断されたインストールの一部を整理しました", "Cleaned up interrupted installs"));
    }

    if (argc == 2 && !strcmp(argv[1], HUB_RETURN_ARG)) {
        if (!hub_handoff_take(hub_root(), true, &app.returned)) {
            hub_toast(&app, hub_tr("无法读取引擎返回状态", "エンジンの終了結果を読めません", "Could not read engine return status"));
        } else if (app.returned.error[0]) {
            record_launch_error(&app, &app.returned.game, app.returned.game.name, app.returned.error);
        } else {
            hub_webdav_start_exit_upload(hub_root(), &app.returned.game);
        }
    } else {
        hub_start_update_check();
#ifndef ELFHUB_LINUX
        if (!elfhub_switch_is_full_application()) {
            hub_dialog(&app,
                       hub_tr("Applet 模式（低内存）", "アプレットモード（低メモリ）", "Applet Mode (Low RAM)"),
                       hub_tr("建议在主界面按住 R 键启动任意正版游戏进入 Title Takeover 完整内存模式。",
                              "いずれかのゲーム起動時に R を押し続けてフルメモリモードで起動してください。",
                              "Hold R while launching any Switch title to enter Full RAM (Title Takeover) mode."));
        }
#endif
    }

    app.running = true;
    app.dirty = true;
    app.last_redraw_gen = hub_redraw_generation();

#ifndef ELFHUB_LINUX
    const u64 directions = HidNpadButton_Up | HidNpadButton_Down | HidNpadButton_Left | HidNpadButton_Right |
                           HidNpadButton_StickLUp | HidNpadButton_StickLDown |
                           HidNpadButton_StickLLeft | HidNpadButton_StickLRight;
    const struct { u64 button; HubInput event; } inputs[] = {
        {HidNpadButton_B | HidNpadButton_Plus, HUB_BACK},
        {HidNpadButton_A, HUB_CONFIRM},
        {HidNpadButton_X, HUB_ACTION},
        {HidNpadButton_Y, HUB_SECONDARY},
        {HidNpadButton_Minus | HidNpadButton_ZR, HUB_FILTER},
        {HidNpadButton_ZL, HUB_FAVORITE},
        {HidNpadButton_L, HUB_PREV_PAGE},
        {HidNpadButton_R, HUB_NEXT_PAGE},
        {HidNpadButton_Up | HidNpadButton_StickLUp, HUB_UP},
        {HidNpadButton_Down | HidNpadButton_StickLDown, HUB_DOWN},
        {HidNpadButton_Left | HidNpadButton_StickLLeft, HUB_LEFT},
        {HidNpadButton_Right | HidNpadButton_StickLRight, HUB_RIGHT},
    };
    PadState pad;
    PadRepeater repeat;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    padRepeaterInitialize(&repeat, 18, 6);
    while (app.running && appletMainLoop()) {
        padUpdate(&pad);
        u64 held = padGetButtons(&pad);
        if (app.latch_release) {
            app.blocked = held;
            app.latch_release = false;
        }
        app.blocked &= held;
        padRepeaterUpdate(&repeat, held & directions & ~app.blocked);
        u64 keys = (padGetButtonsDown(&pad) | padRepeaterGetButtons(&repeat)) & ~app.blocked;
        for (size_t i = 0; i < sizeof(inputs) / sizeof(*inputs); ++i) {
            if (keys & inputs[i].button) {
                dispatch(&app, inputs[i].event);
                break;
            }
        }
        bool drew = false;
        if (app.running) {
            sync_async_dirty(&app);
            if (app.dirty || app.artwork_pending) {
                app.dirty = false;
                app.artwork_pending = false;
                draw_frame(&app);
                drew = true;
            }
        }
        if (!drew)
            svcSleepThread(16000000);
    }
#else
    while (app.running && !hub_platform_quit_requested()) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                app.running = false;
            } else if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
                switch (ev.key.keysym.sym) {
                case SDLK_UP: case SDLK_w:     dispatch(&app, HUB_UP); break;
                case SDLK_DOWN: case SDLK_s:   dispatch(&app, HUB_DOWN); break;
                case SDLK_LEFT: case SDLK_a:   dispatch(&app, HUB_LEFT); break;
                case SDLK_RIGHT: case SDLK_d:  dispatch(&app, HUB_RIGHT); break;
                case SDLK_RETURN: case SDLK_z: dispatch(&app, HUB_CONFIRM); break;
                case SDLK_ESCAPE: case SDLK_BACKSPACE: dispatch(&app, HUB_BACK); break;
                case SDLK_x:                   dispatch(&app, HUB_ACTION); break;
                case SDLK_y:                   dispatch(&app, HUB_SECONDARY); break;
                case SDLK_f: case SDLK_TAB:    dispatch(&app, HUB_FILTER); break;
                case SDLK_v:                   dispatch(&app, HUB_FAVORITE); break;
                case SDLK_PAGEUP: case SDLK_q: dispatch(&app, HUB_PREV_PAGE); break;
                case SDLK_PAGEDOWN: case SDLK_e: dispatch(&app, HUB_NEXT_PAGE); break;
                default: break;
                }
            }
        }
        bool drew = false;
        if (app.running) {
            sync_async_dirty(&app);
            if (app.dirty || app.artwork_pending) {
                app.dirty = false;
                app.artwork_pending = false;
                draw_frame(&app);
                drew = true;
            }
        }
        if (!drew)
            SDL_Delay(16);
    }
#endif
    status = 0;

finish:
    hub_lifecycle_notify_exit();
    hub_update_cancel_and_join();
    online_install_cancel_and_join();
    hub_online_catalog_cancel_and_join();
    hub_import_cancel_and_join();
    hub_webdav_cancel_and_join();
    hub_mods_cancel_and_join();
    hub_details_invalidate();
    clear_artwork(&app);
    free(app.logo);
    hub_favorites_free(&app.favorites);
    hub_library_free(&app.library);
    picker_close(&app.picker);
    hub_romfs_unmount();
    hub_lifecycle_fini();
    if (g_https_ready) {
        curl_global_cleanup();
        g_https_ready = false;
    }
    return status;
}
