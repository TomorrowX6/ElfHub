#include "support_ui.h"
#include "support_files.h"
#include "platform.h"

#include <stdio.h>

enum {
    ST_GAMES = 0,
    ST_SAVES,
    ST_BACKUPS,
    ST_CACHE,
    ST_CLEAR_CACHE,
    ST_CLEAR_LOGS,
    ST_ROW_COUNT
};

static HubStorageSummary g_sum;
static bool g_scanned;
static char g_bufs[4][32];

static void refresh_storage(void)
{
    hub_support_storage_scan(hub_root(), &g_sum);
    hub_support_format_bytes(g_sum.games_bytes, g_bufs[0]);
    hub_support_format_bytes(g_sum.saves_bytes, g_bufs[1]);
    hub_support_format_bytes(g_sum.backups_bytes, g_bufs[2]);
    hub_support_format_bytes(g_sum.cache_bytes, g_bufs[3]);
    g_scanned = true;
}

static HubItem storage_item(const void *unused, size_t index)
{
    (void)unused;
    switch (index) {
    case ST_GAMES:       return (HubItem){hub_tr("游戏数据占用", "ゲームデータ", "Installed Games"), g_bufs[0]};
    case ST_SAVES:       return (HubItem){hub_tr("游戏存档占用", "セーブデータ", "Save Data"), g_bufs[1]};
    case ST_BACKUPS:     return (HubItem){hub_tr("存档备份占用", "バックアップ", "Save Backups"), g_bufs[2]};
    case ST_CACHE:       return (HubItem){hub_tr("在线下载缓存", "ダウンロードキャッシュ", "Download Cache"), g_bufs[3]};
    case ST_CLEAR_CACHE: return (HubItem){hub_tr("清理在线下载缓存", "キャッシュをクリア", "Clear Download Cache"), NULL};
    default:             return (HubItem){hub_tr("清理崩溃与错误日志", "ログを削除", "Clear Crash & Error Logs"), NULL};
    }
}

static void draw(HubApp *app, size_t *focus, const HubGame *unused)
{
    (void)unused;
    if (*focus == (size_t)-1 || !g_scanned)
        refresh_storage();
    if (*focus >= ST_ROW_COUNT)
        *focus = 0;
    char total[32];
    hub_support_format_bytes(g_sum.total_bytes, total);
    hub_heading(app, hub_tr("存储与缓存管理", "ストレージとキャッシュ", "Storage & Cache"), total);
    hub_list(app, ST_ROW_COUNT, *focus, storage_item, NULL);
    hub_hints_extra(app,
                    (*focus >= ST_CLEAR_CACHE) ? hub_tr("清理", "削除", "Clear") : hub_tr("刷新", "更新", "Refresh"),
                    hub_tr("返回", "戻る", "Back"), NULL, NULL, true);
}

static bool input(HubApp *app, size_t *focus, const HubGame *unused, HubInput event)
{
    (void)unused;
    if (event == HUB_BACK) {
        g_scanned = false;
        return false;
    }
    if (event != HUB_CONFIRM)
        return hub_move_focus(focus, ST_ROW_COUNT, 1, 5, event);
    if (*focus == ST_CLEAR_CACHE) {
        hub_support_clear_cache(hub_root());
        refresh_storage();
        hub_toast(app, hub_tr("已清理下载缓存", "キャッシュを削除しました", "Download cache cleared"));
    } else if (*focus == ST_CLEAR_LOGS) {
        hub_support_clear_logs(hub_root());
        hub_toast(app, hub_tr("已清理日志文件", "ログを削除しました", "Log files cleared"));
    } else {
        refresh_storage();
        hub_toast(app, hub_tr("已刷新占用统计", "集計を更新しました", "Storage stats refreshed"));
    }
    return true;
}

static const char *storage_label(void)
{
    return hub_tr("存储空间与缓存清理", "ストレージとキャッシュ", "Storage & Cache");
}

void hub_register_support_storage(HubApp *app)
{
    static const HubScreen screen = {"support.storage", draw, input};
    static const HubActionEntry entry = {.screen_id = "support.storage", .label_fn = storage_label};
    hub_register_screen(app, &screen);
    hub_register_action(app, HUB_SETTING_ENTRY, &entry);
}
