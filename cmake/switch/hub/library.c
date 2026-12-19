#include "hub.h"
#include "platform.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static char g_query[257];
static char g_selected_id[HUB_ID_SIZE];
static char g_card_sub_bufs[8][64];

enum { ONLINE_DOWNLOAD = 0, FIRST_GAME = 1, GAME_COLUMNS = 4 };

typedef struct {
    const HubApp *app;
    const HubLibrary *library;
    HubLibraryFilter filter;
    size_t count;
} LibraryView;

static bool game_passes_filter(const HubApp *app, HubLibraryFilter filter, const HubGame *g)
{
    if (!g)
        return false;
    if (filter == HUB_FILTER_FAVORITES)
        return hub_is_favorite(app, g);
    if (filter == HUB_FILTER_INSTALLED) {
        char path[HUB_PATH_SIZE];
        struct stat st;
        return hub_game_path(hub_root(), g, path) && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
    }
    return true;
}

static bool game_visible(const HubApp *app, HubLibraryFilter filter, const HubGame *g)
{
    return game_passes_filter(app, filter, g) && (!g_query[0] || hub_game_matches(g, g_query));
}

static LibraryView build_view(HubApp *app)
{
    HubLibraryFilter filter = hub_settings(app)->filter;
    if ((unsigned)filter >= HUB_FILTER_COUNT)
        filter = HUB_FILTER_ALL;
    LibraryView view = {.app = app, .library = hub_library(app), .filter = filter, .count = 0};
    for (size_t i = 0; i < view.library->count; ++i)
        if (game_visible(app, filter, &view.library->games[i]))
            view.count++;
    return view;
}

static const HubGame *game_at(const LibraryView *view, size_t index)
{
    if (index >= view->count)
        return NULL;
    for (size_t i = 0; i < view->library->count; ++i) {
        const HubGame *g = &view->library->games[i];
        if (game_visible(view->app, view->filter, g) && !index--)
            return g;
    }
    return NULL;
}

static HubItem game_item(const void *data, size_t index)
{
    const LibraryView *view = data;
    const HubGame *game = game_at(view, index);
    const ElfCatalogItem *cat = hub_catalog_match_name(game->name);
    const char *title = cat ? hub_catalog_localized_title(cat) : game->name;
    bool fav = hub_is_favorite(view->app, game);
    char *sub = g_card_sub_bufs[index % 8];
    if (fav) {
        snprintf(sub, sizeof(g_card_sub_bufs[0]), "★ %s", hub_engines[game->engine].label);
        return (HubItem){title && *title ? title : game->name, sub};
    }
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
            if (game_visible(view->app, view->filter, g)) {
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

static void cycle_filter(HubApp *app, size_t *focus)
{
    HubSettings next = *hub_settings(app);
    next.filter = (HubLibraryFilter)(((int)next.filter + 1) % HUB_FILTER_COUNT);
    (void)hub_apply_settings(app, &next);
    *focus = build_view(app).count ? FIRST_GAME : ONLINE_DOWNLOAD;
    char msg[96];
    snprintf(msg, sizeof(msg), "%s: %s",
             hub_tr("筛选", "フィルタ", "Filter"),
             hub_filter_name(next.filter));
    hub_toast(app, msg);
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
    const char *filter_lbl = hub_filter_name(view.filter);

    char subtitle[sizeof(g_query) + 128];
    if (g_query[0]) {
        snprintf(subtitle, sizeof(subtitle),
                 hub_tr("筛选：%s  /  搜索：%s  /  排序：%s",
                        "表示: %s  /  検索: %s  /  並び順: %s",
                        "FILTER: %s  /  SEARCH: %s  /  SORT: %s"),
                 filter_lbl, g_query, sort_lbl);
    } else {
        snprintf(subtitle, sizeof(subtitle),
                 hub_tr("筛选：%s (-/ZR)  /  排序：%s",
                        "表示: %s (-/ZR)  /  並び順: %s",
                        "FILTER: %s (-/ZR)  /  SORT: %s"),
                 filter_lbl, sort_lbl);
    }

    hub_library_heading(app, subtitle, *focus == ONLINE_DOWNLOAD);
    if (g_query[0] && !view.count) {
        hub_empty(app,
                  hub_tr("没有匹配的游戏", "一致するゲームがありません", "No matching games"),
                  hub_tr("按 X 修改搜索关键词，或按 B 清空搜索。",
                         "X で検索語を変更、または B でクリアします。",
                         "Press X to edit search or B to clear."));
    } else if (view.filter == HUB_FILTER_FAVORITES && !view.count) {
        hub_empty(app,
                  hub_tr("暂无收藏的游戏", "お気に入りのゲームがありません", "No favorite games yet"),
                  hub_tr("按 - / ZR 切换筛选，或在游戏卡片上按 ZL / 详情页添加收藏。",
                         "- / ZR でフィルタ切替、またはゲーム詳細・ZL でお気に入りに追加。",
                         "Press - / ZR to switch filter, or press ZL / Details to favorite a game."));
    } else {
        hub_grid_art(app, view.count, *focus == ONLINE_DOWNLOAD ? SIZE_MAX : *focus - FIRST_GAME,
                     game_item, game_artwork, &view);
    }
    hub_hints_extra(app,
                    *focus == ONLINE_DOWNLOAD ? hub_tr("打开", "開く", "Open") : hub_tr("详情", "詳細", "Details"),
                    g_query[0] ? hub_tr("清空", "クリア", "Clear")
                               : (view.filter != HUB_FILTER_ALL ? hub_tr("全部", "すべて", "All") : hub_tr("退出", "終了", "Exit")),
                    hub_tr("搜索", "検索", "Search"),
                    hub_tr("设置", "設定", "Settings"),
                    view.count > GAME_COLUMNS);
}

static bool input(HubApp *app, size_t *focus, const HubGame *unused, HubInput event)
{
    (void)unused;
    if (event == HUB_FILTER) {
        cycle_filter(app, focus);
        return true;
    }
    if (event == HUB_ACTION) {
        run_search(app, focus);
        return true;
    }
    if (event == HUB_BACK && g_query[0]) {
        g_query[0] = '\0';
        *focus = ONLINE_DOWNLOAD;
        return true;
    }
    if (event == HUB_BACK && hub_settings(app)->filter != HUB_FILTER_ALL) {
        HubSettings next = *hub_settings(app);
        next.filter = HUB_FILTER_ALL;
        (void)hub_apply_settings(app, &next);
        *focus = build_view(app).count ? FIRST_GAME : ONLINE_DOWNLOAD;
        return true;
    }
    const LibraryView view = build_view(app);
    if (event == HUB_FAVORITE) {
        const HubGame *game = (*focus == ONLINE_DOWNLOAD) ? NULL : game_at(&view, *focus - FIRST_GAME);
        if (game) {
            if (hub_toggle_favorite(app, game)) {
                bool now_fav = hub_is_favorite(app, game);
                hub_toast(app, now_fav
                          ? hub_tr("已添加到收藏 ★", "お気に入りに追加しました ★", "Added to Favorites ★")
                          : hub_tr("已取消收藏", "お気に入りから削除しました", "Removed from Favorites"));
                if (view.filter == HUB_FILTER_FAVORITES && !now_fav) {
                    const LibraryView updated = build_view(app);
                    if (!updated.count)
                        *focus = ONLINE_DOWNLOAD;
                    else if (*focus > updated.count)
                        *focus = updated.count;
                }
            }
        }
        return true;
    }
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
