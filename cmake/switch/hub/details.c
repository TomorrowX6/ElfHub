#include "hub.h"
#include "fs_util.h"
#include "platform.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

enum {
    ROW_PLAY = 0,
    ROW_FAVORITE,
    ROW_GAME_FOLDER,
    ROW_SAVE_FOLDER,
    ROW_ENCODING,
    ROW_ENGINE_OPT, /* Speed (AI6) or Edition (AI5) */
    ROW_STATIC_END
};

static const char *const ai5_editions[] = {
    "",
    "aishimai", "allstars", "beyond",
    "datsuijan2", "datsuijan3",
    "doukyuusei", "doukyuusei-2008", "doukyuusei2", "doukyuusei2-dl", "doushuusei",
    "dragon_knight4", "elle", "hagesaku", "hanatohebi", "hyakki",
    "isaku", "kakyuusei", "kakyuusei2", "kawarazakike",
    "kisaku", "kisaku-anim", "koihime", "nonomura",
    "raimuiro_ryuukitan_x", "raimuiro_senkitan", "refrain_blue",
    "shangrlia", "shangrlia2", "shuusaku", "tousaku",
    "words_worth", "yukinojou", "yukinojou2", "yuno", "yuno-eng"
};
#define AI5_EDITION_COUNT (sizeof(ai5_editions) / sizeof(*ai5_editions))

static bool g_loaded;
static HubTextEncoding g_encoding;
static int g_speed = 1;
static char g_edition[64];
static char g_detected_edition[64];
static char g_speed_buf[16];
static char g_edition_buf[96];
static const HubActionEntry *g_actions[32];
static size_t g_action_count;
static bool g_delete_armed;

void hub_details_invalidate(void)
{
    g_loaded = false;
    g_encoding = HUB_ENCODING_AUTO;
    g_speed = 1;
    g_edition[0] = '\0';
    g_detected_edition[0] = '\0';
    g_action_count = 0;
    g_delete_armed = false;
}

static void load_game_meta(const HubApp *app, const HubGame *game)
{
    g_loaded = true;
    g_delete_armed = false;
    g_action_count = 0;
    const HubActionEntry *entry;
    while (g_action_count < sizeof(g_actions) / sizeof(*g_actions) &&
           (entry = hub_action_entry(app, HUB_DETAIL_ACTION, game, g_action_count)) != NULL) {
        g_actions[g_action_count++] = entry;
    }
    char dir[HUB_PATH_SIZE];
    if (!hub_game_path(hub_root(), game, dir))
        return;
    g_encoding = hub_game_encoding_get(dir);
    g_speed = hub_game_speed_get(dir);
    (void)hub_game_ai5_edition_get(dir, g_edition);
    (void)hub_detect_ai5_game_id(dir, game->name, g_detected_edition);
}

static size_t total_rows(void)
{
    /* Static rows + registered actions + Copy Instance + Delete Instance */
    return ROW_STATIC_END + g_action_count + 2;
}

typedef struct {
    HubApp *app;
    const HubGame *game;
} DetailsCtx;

static HubItem detail_item(const void *data, size_t index)
{
    const DetailsCtx *ctx = data;
    const HubGame *game = ctx->game;
    switch (index) {
    case ROW_PLAY:
        return (HubItem){hub_tr("启动游戏", "ゲームを起動", "Launch Game"), hub_engines[game->engine].label};
    case ROW_FAVORITE: {
        bool fav = hub_is_favorite(ctx->app, game);
        return (HubItem){
            fav ? hub_tr("取消收藏", "お気に入り解除", "Unfavorite")
                : hub_tr("加入收藏", "お気に入りに追加", "Add to Favorites"),
            fav ? hub_tr("★ 已收藏", "★ お気に入り", "★ Favorited")
                : hub_tr("未收藏", "未登録", "Not favorited")
        };
    }
    case ROW_GAME_FOLDER:
        return (HubItem){hub_tr("游戏目录", "ゲームフォルダー", "Game Folder"), hub_storage_label()};
    case ROW_SAVE_FOLDER:
        return (HubItem){hub_tr("存档目录", "セーブフォルダー", "Save Folder"), hub_storage_label()};
    case ROW_ENCODING:
        return (HubItem){hub_tr("文字编码", "文字コード", "Text Encoding"), hub_text_encoding_label(g_encoding)};
    case ROW_ENGINE_OPT:
        if (game->engine == HUB_AI6WIN) {
            snprintf(g_speed_buf, sizeof(g_speed_buf), "%dx", g_speed);
            return (HubItem){hub_tr("运行倍速 (AI6WIN)", "ゲーム速度 (AI6WIN)", "Game Speed (AI6WIN)"), g_speed_buf};
        }
        if (g_edition[0]) {
            snprintf(g_edition_buf, sizeof(g_edition_buf), "%s", g_edition);
        } else if (g_detected_edition[0]) {
            snprintf(g_edition_buf, sizeof(g_edition_buf), "%s (%s)",
                     hub_tr("自动", "自動", "Auto"), g_detected_edition);
        } else {
            snprintf(g_edition_buf, sizeof(g_edition_buf), "%s", hub_tr("自动检测", "自動検出", "Auto-detect"));
        }
        return (HubItem){hub_tr("AI5WIN 作品识别 / 版本", "AI5WIN タイトル識別", "AI5WIN Edition"), g_edition_buf};
    default:
        break;
    }
    size_t act_idx = index - ROW_STATIC_END;
    if (act_idx < g_action_count)
        return (HubItem){hub_action_label(g_actions[act_idx]), NULL};
    if (act_idx == g_action_count)
        return (HubItem){hub_tr("复制游戏副本", "インスタンスを複製", "Copy Game Instance"), NULL};
    return (HubItem){
        g_delete_armed
            ? hub_tr("再次按 A 确认删除（保留存档）", "もう一度 A で削除（セーブ保持）", "Press A again to delete (keeps saves)")
            : hub_tr("删除游戏目录（保留存档）", "ゲームを削除（セーブは保持）", "Delete Game (Keep Saves)"),
        hub_tr("安全操作", "セーブ維持", "Saves kept")
    };
}

static void draw(HubApp *app, size_t *focus, const HubGame *game)
{
    if (!game)
        return;
    if (*focus == (size_t)-1)
        hub_details_invalidate();
    if (!g_loaded)
        load_game_meta(app, game);
    size_t count = total_rows();
    if (*focus >= count)
        *focus = 0;

    const ElfCatalogItem *cat = hub_catalog_match_name(game->name);
    const char *title = cat ? hub_catalog_localized_title(cat) : game->name;
    char subtitle[128];
    if (cat && cat->year > 0) {
        snprintf(subtitle, sizeof(subtitle), "%s  /  %d  /  %.80s",
                 hub_engines[game->engine].label, cat->year, game->name);
    } else {
        snprintf(subtitle, sizeof(subtitle), "%s  /  %s",
                 hub_engines[game->engine].label, hub_tr("本地游戏", "ローカルゲーム", "LOCAL GAME"));
    }
    hub_heading(app, title && *title ? title : game->name, subtitle);
    DetailsCtx ctx = {app, game};
    hub_list(app, count, *focus, detail_item, &ctx);
    hub_hints_extra(app,
                    *focus == ROW_PLAY ? hub_tr("启动", "起動", "Launch") : hub_tr("打开", "開く", "Select"),
                    hub_tr("返回", "戻る", "Back"), NULL, NULL, count > 5);
}

static bool copy_instance(HubApp *app, const HubGame *game)
{
    char src[HUB_PATH_SIZE] = {0}, dst[HUB_PATH_SIZE] = {0}, copy_name[HUB_NAME_SIZE] = {0};
    if (!hub_game_path(hub_root(), game, src))
        return false;
    bool found = false;
    hub_exit_lock();
    for (int i = 2; i < 100; ++i) {
        int cn = snprintf(copy_name, sizeof(copy_name), "%.480s (%d)", game->name, i);
        if (cn <= 0 || (size_t)cn >= sizeof(copy_name))
            break;
        HubGame cand;
        if (!hub_game_init(&cand, game->engine, copy_name) ||
            !hub_game_path(hub_root(), &cand, dst))
            break;
        struct stat st;
        if (lstat(dst, &st) == 0)
            continue;
        if (errno != ENOENT)
            break;
        if (hub_copy_dir(src, dst) == 0) {
            found = true;
            break;
        }
        if (errno != EEXIST)
            break;
    }
    hub_exit_unlock();
    if (!found) {
        hub_dialog(app, hub_tr("复制失败", "複製に失敗しました", "Copy failed"),
                   hub_tr("请检查剩余空间与 SD 卡权限。", "空き容量と書き込み権限を確認してください。", "Check free space and storage permissions."));
        return false;
    }
    hub_refresh_library(app);
    hub_toast(app, hub_tr("已创建游戏副本", "コピーを作成しました", "Game copy created"));
    return true;
}

static bool input(HubApp *app, size_t *focus, const HubGame *game, HubInput event)
{
    if (!game)
        return false;
    if (event == HUB_BACK) {
        hub_details_invalidate();
        return false;
    }
    size_t count = total_rows();
    if (event != HUB_CONFIRM) {
        g_delete_armed = false;
        if (*focus == ROW_ENCODING && (event == HUB_LEFT || event == HUB_RIGHT)) {
            char dir[HUB_PATH_SIZE];
            int next = ((int)g_encoding + HUB_ENCODING_COUNT + (event == HUB_LEFT ? -1 : 1)) % HUB_ENCODING_COUNT;
            if (hub_game_path(hub_root(), game, dir) && hub_game_encoding_set(dir, (HubTextEncoding)next))
                g_encoding = (HubTextEncoding)next;
            return true;
        }
        if (*focus == ROW_ENGINE_OPT && game->engine == HUB_AI6WIN &&
            (event == HUB_LEFT || event == HUB_RIGHT)) {
            char dir[HUB_PATH_SIZE];
            int next = g_speed + (event == HUB_LEFT ? -1 : 1);
            if (next < 1) next = 4;
            if (next > 4) next = 1;
            if (hub_game_path(hub_root(), game, dir) && hub_game_speed_set(dir, next))
                g_speed = next;
            return true;
        }
        return hub_move_focus(focus, count, 1, 5, event);
    }

    if (*focus == ROW_PLAY) {
        hub_launch(app, game);
    } else if (*focus == ROW_FAVORITE) {
        if (hub_toggle_favorite(app, game)) {
            bool fav = hub_is_favorite(app, game);
            hub_toast(app, fav
                      ? hub_tr("已添加到收藏 ★", "お気に入りに追加しました ★", "Added to Favorites ★")
                      : hub_tr("已取消收藏", "お気に入りから削除しました", "Removed from Favorites"));
        }
    } else if (*focus == ROW_GAME_FOLDER || *focus == ROW_SAVE_FOLDER) {
        char path[HUB_PATH_SIZE];
        bool is_game = (*focus == ROW_GAME_FOLDER);
        bool ok = is_game ? hub_game_path(hub_root(), game, path) : hub_game_save_path(hub_root(), game, path);
        hub_dialog(app,
                   is_game ? hub_tr("游戏目录", "ゲームフォルダー", "Game Folder")
                           : hub_tr("存档目录", "セーブフォルダー", "Save Folder"),
                   ok ? path : hub_tr("路径过长", "パスが長すぎます", "Path too long"));
    } else if (*focus == ROW_ENCODING) {
        hub_push(app, "details.encoding", game);
    } else if (*focus == ROW_ENGINE_OPT) {
        if (game->engine == HUB_AI6WIN) {
            char dir[HUB_PATH_SIZE];
            int next = (g_speed % 4) + 1;
            if (hub_game_path(hub_root(), game, dir) && hub_game_speed_set(dir, next))
                g_speed = next;
        } else {
            hub_push(app, "details.edition", game);
        }
    } else {
        size_t act_idx = *focus - ROW_STATIC_END;
        if (act_idx < g_action_count) {
            hub_push(app, g_actions[act_idx]->screen_id, game);
        } else if (act_idx == g_action_count) {
            copy_instance(app, game);
        } else {
            if (!g_delete_armed) {
                g_delete_armed = true;
            } else {
                char dir[HUB_PATH_SIZE] = {0};
                hub_exit_lock();
                bool ok = hub_game_path(hub_root(), game, dir) && hub_remove_tree(dir);
                hub_exit_unlock();
                if (ok) {
                    hub_refresh_library(app);
                    hub_toast(app, hub_tr("已删除游戏（存档已保留）", "削除しました（セーブは保持）", "Deleted game (saves kept)"));
                    hub_pop(app);
                } else {
                    hub_dialog(app, hub_tr("删除失败", "削除に失敗しました", "Delete failed"),
                               dir[0] ? dir : game->name);
                }
                g_delete_armed = false;
            }
        }
    }
    return true;
}

static HubItem encoding_item(const void *unused, size_t index)
{
    (void)unused;
    return (HubItem){
        hub_text_encoding_label((HubTextEncoding)index),
        index == (size_t)g_encoding ? hub_tr("当前已选", "選択中", "Selected") : NULL
    };
}

static void encoding_draw(HubApp *app, size_t *focus, const HubGame *game)
{
    if (*focus >= HUB_ENCODING_COUNT)
        *focus = (size_t)g_encoding;
    hub_heading(app, hub_tr("文字编码", "文字コード", "Text Encoding"), game->name);
    hub_list(app, HUB_ENCODING_COUNT, *focus, encoding_item, NULL);
    hub_hints_extra(app, hub_tr("选择", "決定", "Select"), hub_tr("返回", "戻る", "Back"), NULL, NULL, false);
}

static bool encoding_input(HubApp *app, size_t *focus, const HubGame *game, HubInput event)
{
    if (*focus >= HUB_ENCODING_COUNT)
        *focus = (size_t)g_encoding < HUB_ENCODING_COUNT ? (size_t)g_encoding : 0;
    if (event != HUB_CONFIRM)
        return hub_move_focus(focus, HUB_ENCODING_COUNT, 1, 5, event);
    char dir[HUB_PATH_SIZE] = {0};
    HubTextEncoding next = (HubTextEncoding)*focus;
    if (hub_game_path(hub_root(), game, dir) && hub_game_encoding_set(dir, next)) {
        g_encoding = next;
        hub_pop(app);
    } else {
        hub_dialog(app, hub_tr("保存失败", "保存できませんでした", "Save failed"),
                   hub_tr("请检查 SD 卡写入权限。", "SD カードの書き込み権限を確認してください。", "Check SD card write permissions."));
    }
    return true;
}

static HubItem edition_item(const void *unused, size_t index)
{
    (void)unused;
    const char *ed = ai5_editions[index];
    bool sel = (!ed[0] && !g_edition[0]) || (ed[0] && !strcmp(ed, g_edition));
    return (HubItem){
        ed[0] ? ed : hub_tr("自动检测（默认）", "自動検出（既定）", "Auto-detect (Default)"),
        sel ? hub_tr("当前已选", "選択中", "Selected") : NULL
    };
}

static void edition_draw(HubApp *app, size_t *focus, const HubGame *game)
{
    if (*focus >= AI5_EDITION_COUNT)
        *focus = 0;
    hub_heading(app, hub_tr("AI5WIN 作品识别 / 版本", "AI5WIN タイトル識別", "AI5WIN Edition"), game->name);
    hub_list(app, AI5_EDITION_COUNT, *focus, edition_item, NULL);
    hub_hints_extra(app, hub_tr("选择", "決定", "Select"), hub_tr("返回", "戻る", "Back"), NULL, NULL, true);
}

static bool edition_input(HubApp *app, size_t *focus, const HubGame *game, HubInput event)
{
    if (*focus >= AI5_EDITION_COUNT)
        *focus = 0;
    if (event != HUB_CONFIRM)
        return hub_move_focus(focus, AI5_EDITION_COUNT, 1, 5, event);
    char dir[HUB_PATH_SIZE] = {0};
    const char *ed = ai5_editions[*focus];
    if (hub_game_path(hub_root(), game, dir) && hub_game_ai5_edition_set(dir, ed)) {
        snprintf(g_edition, sizeof(g_edition), "%s", ed);
        hub_pop(app);
    } else {
        hub_dialog(app, hub_tr("保存失败", "保存できませんでした", "Save failed"),
                   hub_tr("无法写入 .elfhub-ai5-edition。", ".elfhub-ai5-edition に書き込めませんでした。", "Could not write .elfhub-ai5-edition."));
    }
    return true;
}

bool hub_register_details_screen(HubApp *app)
{
    static const HubScreen details = {"details", draw, input};
    static const HubScreen enc = {"details.encoding", encoding_draw, encoding_input};
    static const HubScreen ed = {"details.edition", edition_draw, edition_input};
    return hub_register_screen(app, &details) &&
           hub_register_screen(app, &enc) &&
           hub_register_screen(app, &ed);
}
