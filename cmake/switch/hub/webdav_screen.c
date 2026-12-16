#include "hub.h"
#include "platform.h"
#include "webdav_sync.h"

#include <stdio.h>
#include <string.h>

enum {
    WD_ENABLED = 0,
    WD_AUTO,
    WD_URL,
    WD_USER,
    WD_PASS,
    WD_DIR,
    WD_TEST,
    WD_SYNC_NOW,
    WD_ROW_COUNT
};

static HubWebDavConfig g_cfg;
static bool g_loaded;

static void ensure_loaded(void)
{
    if (!g_loaded) {
        hub_webdav_config_load(hub_root(), &g_cfg);
        g_loaded = true;
    }
}

static HubItem wd_item(const void *data, size_t index)
{
    const HubGame *game = data;
    switch (index) {
    case WD_ENABLED:
        return (HubItem){hub_tr("启用 WebDAV 存档同步", "WebDAV 同期を有効化", "Enable WebDAV Sync"),
                         g_cfg.enabled ? hub_tr("开启", "オン", "On") : hub_tr("关闭", "オフ", "Off")};
    case WD_AUTO:
        return (HubItem){hub_tr("启动/退出自动同步", "起動・終了時に自動同期", "Auto Sync on Launch/Exit"),
                         g_cfg.auto_sync ? hub_tr("开启", "オン", "On") : hub_tr("关闭", "オフ", "Off")};
    case WD_URL:
        return (HubItem){hub_tr("服务器地址 (URL)", "サーバー URL", "Server URL"),
                         g_cfg.url[0] ? g_cfg.url : hub_tr("未设置", "未設定", "Not set")};
    case WD_USER:
        return (HubItem){hub_tr("用户名", "ユーザー名", "Username"),
                         g_cfg.username[0] ? g_cfg.username : hub_tr("未设置", "未設定", "Not set")};
    case WD_PASS:
        return (HubItem){hub_tr("密码 / 应用专用密码", "パスワード", "Password / App Token"),
                         g_cfg.password[0] ? "********" : hub_tr("未设置", "未設定", "Not set")};
    case WD_DIR:
        return (HubItem){hub_tr("远程目录名", "リモートディレクトリ", "Remote Folder"), g_cfg.remote_dir};
    case WD_TEST:
        return (HubItem){hub_tr("测试连接", "接続テスト", "Test Connection"), NULL};
    case WD_SYNC_NOW:
    default:
        return (HubItem){game ? hub_tr("立即同步当前游戏存档", "このゲームのセーブを同期", "Sync Current Game Saves Now")
                              : hub_tr("保存配置", "設定を保存", "Save Configuration"),
                         NULL};
    }
}

static void draw(HubApp *app, size_t *focus, const HubGame *game)
{
    ensure_loaded();
    HubWebDavResult res;
    if (hub_webdav_consume_result(&res)) {
        if (res.op == WEBDAV_OP_TEST) {
            hub_dialog(app, res.ok ? hub_tr("连接成功", "接続成功", "Connection OK")
                                   : hub_tr("连接失败", "接続失敗", "Connection Failed"),
                       res.message);
        } else if (res.op == WEBDAV_OP_SYNC) {
            hub_dialog(app, res.ok ? hub_tr("同步完成", "同期完了", "Sync Complete")
                                   : hub_tr("同步失败", "同期失敗", "Sync Failed"),
                       res.message);
        }
    }

    size_t count = game ? WD_ROW_COUNT : WD_SYNC_NOW;
    if (*focus >= count)
        *focus = 0;
    hub_heading(app, hub_tr("WebDAV 云存档同步", "WebDAV セーブ同期", "WebDAV Save Sync"),
                game ? game->name : hub_tr("全局配置", "全体設定", "Global Settings"));
    if (hub_webdav_worker_busy()) {
        hub_progress_bar(app, 280, 500,
                         hub_tr("正在与 WebDAV 服务器通信...", "WebDAV サーバーと通信中...", "Communicating with WebDAV server..."),
                         g_cfg.url[0] ? g_cfg.url : "");
        hub_hints_extra(app, NULL, hub_tr("取消", "キャンセル", "Cancel"), NULL, NULL, false);
        return;
    }
    hub_list(app, count, *focus, wd_item, game);
    hub_hints_extra(app, hub_tr("编辑 / 执行", "編集 / 実行", "Edit / Run"),
                    hub_tr("返回", "戻る", "Back"), NULL, NULL, count > 5);
}

static bool input(HubApp *app, size_t *focus, const HubGame *game, HubInput event)
{
    ensure_loaded();
    if (hub_webdav_worker_busy()) {
        if (event == HUB_BACK) {
            hub_webdav_cancel();
            hub_toast(app, hub_tr("正在取消 WebDAV 操作...", "キャンセル中...", "Cancelling WebDAV task..."));
        }
        return true;
    }
    size_t count = game ? WD_ROW_COUNT : WD_SYNC_NOW;
    if (event != HUB_CONFIRM)
        return hub_move_focus(focus, count, 1, 5, event);

    char buf[512] = {0};
    switch (*focus) {
    case WD_ENABLED:
        g_cfg.enabled = !g_cfg.enabled;
        hub_webdav_config_save(hub_root(), &g_cfg);
        break;
    case WD_AUTO:
        g_cfg.auto_sync = !g_cfg.auto_sync;
        hub_webdav_config_save(hub_root(), &g_cfg);
        break;
    case WD_URL:
        if (hub_text_prompt(app, "WebDAV URL", "https://dav.example.com/dav", g_cfg.url, false, buf, sizeof(g_cfg.url))) {
            snprintf(g_cfg.url, sizeof(g_cfg.url), "%s", buf);
            hub_webdav_config_save(hub_root(), &g_cfg);
        }
        break;
    case WD_USER:
        if (hub_text_prompt(app, hub_tr("用户名", "ユーザー名", "Username"), "", g_cfg.username, false, buf, sizeof(g_cfg.username))) {
            snprintf(g_cfg.username, sizeof(g_cfg.username), "%s", buf);
            hub_webdav_config_save(hub_root(), &g_cfg);
        }
        break;
    case WD_PASS:
        if (hub_text_prompt(app, hub_tr("密码", "パスワード", "Password"), "", g_cfg.password, false, buf, sizeof(g_cfg.password))) {
            snprintf(g_cfg.password, sizeof(g_cfg.password), "%s", buf);
            hub_webdav_config_save(hub_root(), &g_cfg);
        }
        break;
    case WD_DIR:
        if (hub_text_prompt(app, hub_tr("远程目录", "リモートディレクトリ", "Remote Folder"), "ElfHub-Saves", g_cfg.remote_dir, false, buf, sizeof(g_cfg.remote_dir)) && buf[0]) {
            snprintf(g_cfg.remote_dir, sizeof(g_cfg.remote_dir), "%s", buf);
            hub_webdav_config_save(hub_root(), &g_cfg);
        }
        break;
    case WD_TEST:
        if (!hub_webdav_start_test(&g_cfg)) {
            hub_toast(app, hub_tr("WebDAV 任务已在运行", "WebDAV 処理が実行中です", "WebDAV task already running"));
        }
        break;
    case WD_SYNC_NOW:
        if (game) {
            if (!hub_webdav_start_sync(hub_root(), game, false)) {
                hub_toast(app, hub_tr("WebDAV 任务已在运行", "WebDAV 処理が実行中です", "WebDAV task already running"));
            }
        }
        break;
    default:
        break;
    }
    return true;
}

static const char *wd_label(void)
{
    return hub_tr("WebDAV 云存档同步", "WebDAV セーブ同期", "WebDAV Save Sync");
}

void hub_register_webdav(HubApp *app)
{
    static const HubScreen screen = {"webdav.sync", draw, input};
    static const HubActionEntry setting_entry = {.screen_id = "webdav.sync", .label_fn = wd_label};
    static const HubActionEntry detail_entry = {.screen_id = "webdav.sync", .label_fn = wd_label};
    hub_register_screen(app, &screen);
    hub_register_action(app, HUB_SETTING_ENTRY, &setting_entry);
    hub_register_action(app, HUB_DETAIL_ACTION, &detail_entry);
}
