#include "hub.h"
#include "platform.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static char g_query[257];
static char g_selected_id[HUB_ID_SIZE];

enum { ONLINE_DOWNLOAD = 0, FIRST_GAME = 1, GAME_COLUMNS = 4 };

typedef struct {
    const HubLibrary *library;
    size_t count;
} LibraryView;

static LibraryView build_view(HubApp *app)
{
    LibraryView view = {.library = hub_library(app), .count = 0};
    if (!g_query[0])
        view.count = view.library->count;
    else
        for (size_t i = 0; i < view.library->count; ++i)
            if (hub_game_matches(&view.library->games[i], g_query))
                view.count++;
    return view;
}

static const HubGame *game_at(const LibraryView *view, size_t index)
{
    if (index >= view->count)
        return NULL;
    if (!g_query[0])
        return &view->library->games[index];
    for (size_t i = 0; i < view->library->count; ++i) {
        const HubGame *g = &view->library->games[i];
        if (hub_game_matches(g, g_query) && !index--)
            return g;
    }
    return NULL;
}

static HubItem game_item(const void *data, size_t index)
{
    const HubGame *game = game_at(data, index);
    const ElfCatalogItem *cat = hub_catalog_match_name(game->name);
    const char *title = cat ? hub_catalog_localized_title(cat) : game->name;
    return (HubItem){title && *title ? title : game->name, hub_engines[game->engine].label};
}

static bool game_artwork(const void *data, size_t index, char key[HUB_PATH_SIZE])
{
    return hub_game_path(hub_root(), game_at(data, index), key);
}

static size_t find_focus(const LibraryView *view, const char *id)
{
    if (id && *id) {
        size_t idx = 0;
        for (size_t i = 0; i < view->library->count; ++i) {
            const HubGame *g = &view->library->games[i];
            if (hub_game_matches(g, g_query)) {
                if (!strcmp(g->instance_id, id))
                    return FIRST_GAME + idx;
                ++idx;
            }
        }
    }
    return view->count ? FIRST_GAME : ONLINE_DOWNLOAD;
}

static void run_search(HubApp *app, size_t *focus)
{
    char text[65] = {0};
    if (hub_text_prompt(app,
                        hub_tr("搜索游戏库", "ゲームを検索", "Search Library"),
                        hub_tr("输入中文/日文/英文游戏名或 ID", "タイトルまたは ID を入力", "Enter part of a game title or ID"),
                        g_query, false, text, sizeof(text))) {
        snprintf(g_query, sizeof(g_query), "%s", text);
        *focus = build_view(app).count ? FIRST_GAME : ONLINE_DOWNLOAD;
    }
}

static void draw(HubApp *app, size_t *focus, const HubGame *unused)
{
    (void)unused;
    const LibraryView view = build_view(app);
    if (*focus == (size_t)-1) {
        *focus = find_focus(&view, g_selected_id[0] ? g_selected_id : hub_returned_instance(app));
        g_selected_id[0] = '\0';
    }
    if (*focus > view.count)
        *focus = view.count;

    const char *sort_lbl = hub_settings(app)->sort == HUB_SORT_ENGINE
        ? hub_tr("按引擎", "エンジン順", "ENGINE")
        : hub_settings(app)->sort == HUB_SORT_CATALOG
        ? hub_tr("按目录", "カタログ順", "CATALOG")
        : hub_tr("按名称", "名前順", "NAME");

    char subtitle[sizeof(g_query) + 80];
    if (g_query[0]) {
        snprintf(subtitle, sizeof(subtitle),
                 hub_tr("搜索：%s  /  排序：%s", "検索: %s  /  並び順: %s", "SEARCH: %s  /  SORT: %s"),
                 g_query, sort_lbl);
    } else {
        snprintf(subtitle, sizeof(subtitle),
                 hub_tr("AI5WIN + AI6WIN  /  排序：%s", "AI5WIN + AI6WIN  /  並び順: %s", "AI5WIN + AI6WIN  /  SORT: %s"),
                 sort_lbl);
    }

    hub_library_heading(app, subtitle, *focus == ONLINE_DOWNLOAD);
    if (g_query[0] && !view.count) {
        hub_empty(app,
                  hub_tr("没有匹配的游戏", "一致するゲームがありません", "No matching games"),
                  hub_tr("按 X 修改搜索关键词，或按 B 清空搜索。",
                         "X で検索語を変更、または B でクリアします。",
                         "Press X to edit search or B to clear."));
    } else {
        hub_grid_art(app, view.count, *focus == ONLINE_DOWNLOAD ? SIZE_MAX : *focus - FIRST_GAME,
                     game_item, game_artwork, &view);
    }
    hub_hints_extra(app,
                    *focus == ONLINE_DOWNLOAD ? hub_tr("打开", "開く", "Open") : hub_tr("详情", "詳細", "Details"),
                    g_query[0] ? hub_tr("清空", "クリア", "Clear") : hub_tr("退出", "終了", "Exit"),
                    hub_tr("搜索", "検索", "Search"),
                    hub_tr("设置", "設定", "Settings"),
                    view.count > GAME_COLUMNS);
}

static bool input(HubApp *app, size_t *focus, const HubGame *unused, HubInput event)
{
    (void)unused;
    if (event == HUB_ACTION) {
        run_search(app, focus);
        return true;
    }
    if (event == HUB_BACK && g_query[0]) {
        g_query[0] = '\0';
        *focus = ONLINE_DOWNLOAD;
        return true;
    }
    const LibraryView view = build_view(app);
    if (event == HUB_CONFIRM && *focus == ONLINE_DOWNLOAD)
        return hub_push(app, "online.catalog", NULL);
    if (event == HUB_CONFIRM || event == HUB_SECONDARY) {
        const HubGame *game = (*focus == ONLINE_DOWNLOAD) ? NULL : game_at(&view, *focus - FIRST_GAME);
        if (event == HUB_CONFIRM && !game)
            return false;
        if (event == HUB_CONFIRM ? hub_push(app, "details", game) : hub_push(app, "settings", NULL)) {
            snprintf(g_selected_id, sizeof(g_selected_id), "%s", game ? game->instance_id : "");
            *focus = (size_t)-1;
        }
        return true;
    }
    if (*focus == ONLINE_DOWNLOAD) {
        if (view.count && (event == HUB_DOWN || event == HUB_NEXT_PAGE)) {
            *focus = FIRST_GAME;
            return true;
        }
        return false;
    }
    size_t game = *focus - FIRST_GAME;
    if (event == HUB_UP && game < GAME_COLUMNS) {
        *focus = ONLINE_DOWNLOAD;
        return true;
    }
    if (!hub_move_focus(&game, view.count, GAME_COLUMNS, GAME_COLUMNS, event))
        return false;
    *focus = FIRST_GAME + game;
    return true;
}

bool hub_register_library_screen(HubApp *app)
{
    static const HubScreen screen = {"library", draw, input};
    return hub_register_screen(app, &screen);
}
