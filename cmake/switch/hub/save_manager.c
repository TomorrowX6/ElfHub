#include "hub.h"
#include "platform.h"
#include "save_store.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum {
    SM_BACKUP_NOW = 0,
    SM_EXPORT_ZIP,
    SM_IMPORT_ZIP,
    SM_EXPORT_SD,
    SM_IMPORT_SD,
    SM_STATIC_COUNT
};

static SaveBackupList g_list;
static bool g_loaded;
static size_t g_file_count;
static uint64_t g_save_bytes;
static size_t g_delete_armed_idx = SIZE_MAX;
static char g_meta_bufs[32][64];

static void reload_backups(const HubGame *game)
{
    save_store_backup_list_free(&g_list);
    g_loaded = true;
    g_delete_armed_idx = SIZE_MAX;
    char save_dir[HUB_PATH_SIZE];
    g_file_count = 0;
    g_save_bytes = 0;
    if (hub_game_save_path(hub_root(), game, save_dir))
        save_store_stats(save_dir, &g_file_count, &g_save_bytes);
    (void)save_store_backup_list(hub_root(), game, &g_list);
}

static void fmt_bytes(uint64_t b, char *out, size_t cap)
{
    if (b >= 1024u * 1024u)
        snprintf(out, cap, "%.1f MB", (double)b / (1024.0 * 1024.0));
    else if (b >= 1024u)
        snprintf(out, cap, "%.1f KB", (double)b / 1024.0);
    else
        snprintf(out, cap, "%llu B", (unsigned long long)b);
}

static HubItem sm_item(const void *unused, size_t index)
{
    (void)unused;
    if (index == SM_BACKUP_NOW) {
        char sz[32];
        fmt_bytes(g_save_bytes, sz, sizeof(sz));
        snprintf(g_meta_bufs[0], sizeof(g_meta_bufs[0]), "%zu %s · %s",
                 g_file_count, hub_tr("个文件", "ファイル", "files"), sz);
        return (HubItem){hub_tr("立即备份存档", "今すぐバックアップ", "Backup Saves Now"), g_meta_bufs[0]};
    }
    if (index == SM_EXPORT_ZIP) {
        return (HubItem){
            hub_tr("导出跨平台存档 ZIP (兼容 Android/iOS)", "クロスプラットフォーム ZIP 書出", "Export Saves as ZIP (Android/iOS)"),
            "exports/*.zip"
        };
    }
    if (index == SM_IMPORT_ZIP) {
        return (HubItem){
            hub_tr("导入跨平台存档 ZIP (从 exports/)", "クロスプラットフォーム ZIP 読込", "Import Saves from ZIP (exports/)"),
            "exports/*.zip"
        };
    }
    if (index == SM_EXPORT_SD)
        return (HubItem){hub_tr("导出存档目录到 /switch/elfhub/exports", "SD フォルダへエクスポート", "Export Save Folder to SD"), NULL};
    if (index == SM_IMPORT_SD)
        return (HubItem){hub_tr("从 /switch/elfhub/exports 导入目录", "SD フォルダからインポート", "Import Save Folder from SD"), NULL};

    size_t bidx = index - SM_STATIC_COUNT;
    const SaveBackupEntry *e = &g_list.items[bidx];
    if (g_delete_armed_idx == bidx) {
        return (HubItem){
            e->name,
            hub_tr("再按 X 确认删除 / B 取消", "もう一度 X で削除 / B 取消", "Press X again to delete / B cancel")
        };
    }
    size_t slot = (bidx + 1) % 32;
    char sz[32];
    fmt_bytes(e->bytes, sz, sizeof(sz));
    snprintf(g_meta_bufs[slot], sizeof(g_meta_bufs[slot]), "%zu %s · %s",
             e->file_count, hub_tr("文件", "件", "files"), sz);
    return (HubItem){e->name, g_meta_bufs[slot]};
}

static void draw(HubApp *app, size_t *focus, const HubGame *game)
{
    if (!game)
        return;
    if (*focus == (size_t)-1 || !g_loaded)
        reload_backups(game);
    size_t count = SM_STATIC_COUNT + g_list.count;
    if (*focus >= count)
        *focus = 0;

    hub_heading(app, hub_tr("存档管理", "セーブ管理", "Save Manager"), game->name);
    hub_list(app, count, *focus, sm_item, NULL);
    bool on_backup = (*focus >= SM_STATIC_COUNT);
    bool delete_armed = on_backup && g_delete_armed_idx == (*focus - SM_STATIC_COUNT);
    hub_hints_extra(app,
                    on_backup ? hub_tr("恢复此备份", "復元", "Restore") : hub_tr("执行", "実行", "Run"),
                    delete_armed ? hub_tr("取消删除", "削除取消", "Cancel") : hub_tr("返回", "戻る", "Back"),
                    on_backup ? (delete_armed ? hub_tr("确认删除", "削除確定", "Confirm Del") : hub_tr("删除备份", "削除", "Delete")) : NULL,
                    NULL, count > 5);
}

static bool input(HubApp *app, size_t *focus, const HubGame *game, HubInput event)
{
    if (!game)
        return false;
    if (event == HUB_BACK) {
        if (g_delete_armed_idx != SIZE_MAX) {
            g_delete_armed_idx = SIZE_MAX;
            hub_toast(app, hub_tr("已取消删除", "削除をキャンセルしました", "Delete cancelled"));
            return true;
        }
        g_loaded = false;
        save_store_backup_list_free(&g_list);
        return false;
    }
    size_t count = SM_STATIC_COUNT + g_list.count;
    if (event == HUB_ACTION && *focus >= SM_STATIC_COUNT && *focus < count) {
        size_t bidx = *focus - SM_STATIC_COUNT;
        if (g_delete_armed_idx != bidx) {
            g_delete_armed_idx = bidx;
            hub_toast(app, hub_tr("再次按 X 确认删除此备份，按 B 取消",
                                  "もう一度 X でこのバックアップを削除、B でキャンセル",
                                  "Press X again to confirm delete, B to cancel"));
            return true;
        }
        g_delete_armed_idx = SIZE_MAX;
        hub_exit_lock();
        bool ok = save_store_backup_delete(hub_root(), game, g_list.items[bidx].name);
        hub_exit_unlock();
        reload_backups(game);
        hub_toast(app, ok ? hub_tr("已删除备份", "バックアップを削除しました", "Backup deleted")
                          : hub_tr("删除备份失败", "削除に失敗しました", "Could not delete backup"));
        return true;
    }
    g_delete_armed_idx = SIZE_MAX;
    if (event != HUB_CONFIRM)
        return hub_move_focus(focus, count, 1, 5, event);

    if (*focus == SM_BACKUP_NOW) {
        char name[128] = {0};
        hub_exit_lock();
        bool ok = save_store_backup_create(hub_root(), game, name);
        hub_exit_unlock();
        reload_backups(game);
        hub_toast(app, ok ? hub_tr("存档备份完成", "バックアップ完了", "Backup created")
                          : hub_tr("暂无可备份存档或写入失败", "バックアップ失敗", "No saves found or backup failed"));
    } else if (*focus == SM_EXPORT_ZIP) {
        char export_root[HUB_PATH_SIZE], out_path[HUB_PATH_SIZE] = {0};
        snprintf(export_root, sizeof(export_root), "%s/exports", hub_root());
        hub_exit_lock();
        bool ok = save_store_export_zip(hub_root(), game, export_root, out_path);
        hub_exit_unlock();
        if (ok)
            hub_dialog(app, hub_tr("存档 ZIP 已导出", "ZIP エクスポート完了", "Save ZIP Exported"), out_path);
        else
            hub_toast(app, hub_tr("导出 ZIP 失败（可能尚无存档）", "ZIP エクスポート失敗", "ZIP export failed (no saves yet)"));
    } else if (*focus == SM_IMPORT_ZIP) {
        char export_root[HUB_PATH_SIZE], zip_path[HUB_PATH_SIZE] = {0};
        snprintf(export_root, sizeof(export_root), "%s/exports", hub_root());
        if (!save_store_find_import_zip(export_root, game, zip_path)) {
            hub_toast(app, hub_tr("未在 exports/ 找到匹配的存档 ZIP",
                                  "exports/ に一致するセーブ ZIP が見つかりません",
                                  "No matching save ZIP found in exports/"));
            return true;
        }
        hub_exit_lock();
        bool ok = save_store_import_zip(hub_root(), game, zip_path);
        hub_exit_unlock();
        reload_backups(game);
        hub_toast(app, ok ? hub_tr("已导入存档 ZIP（已自动备份旧存档）", "セーブ ZIP をインポートしました", "Save ZIP imported (backup created)")
                          : hub_tr("导入存档 ZIP 失败（文件损坏或为空）", "セーブ ZIP のインポートに失敗しました", "Save ZIP import failed"));
    } else if (*focus == SM_EXPORT_SD) {
        char export_root[HUB_PATH_SIZE], out_path[HUB_PATH_SIZE] = {0};
        snprintf(export_root, sizeof(export_root), "%s/exports", hub_root());
        hub_exit_lock();
        bool ok = save_store_export_dir(hub_root(), game, export_root, out_path);
        hub_exit_unlock();
        if (ok)
            hub_dialog(app, hub_tr("存档已导出", "エクスポート完了", "Saves Exported"), out_path);
        else
            hub_toast(app, hub_tr("导出失败（可能尚无存档）", "エクスポート失敗", "Export failed (no saves yet)"));
    } else if (*focus == SM_IMPORT_SD) {
        char src[HUB_PATH_SIZE];
        int sn = snprintf(src, sizeof(src), "%s/exports/%s_%.320s", hub_root(),
                          hub_engines[game->engine].id, game->name);
        if (sn <= 0 || (size_t)sn >= sizeof(src)) {
            hub_toast(app, hub_tr("路径过长", "パスが長すぎます", "Path too long"));
            return true;
        }
        hub_exit_lock();
        bool ok = save_store_import_dir(hub_root(), game, src);
        hub_exit_unlock();
        reload_backups(game);
        hub_toast(app, ok ? hub_tr("已导入存档", "インポート完了", "Saves imported")
                          : hub_tr("未找到导出存档目录", "インポート元が見つかりません", "Exported save folder not found"));
    } else if (*focus < count) {
        size_t bidx = *focus - SM_STATIC_COUNT;
        hub_exit_lock();
        bool ok = save_store_backup_restore(hub_root(), game, g_list.items[bidx].name);
        hub_exit_unlock();
        reload_backups(game);
        hub_toast(app, ok ? hub_tr("存档已恢复", "セーブを復元しました", "Backup restored")
                          : hub_tr("恢复失败", "復元に失敗しました", "Restore failed"));
    }
    return true;
}

static const char *save_manager_label(void)
{
    return hub_tr("存档管理（备份 / ZIP 导入导出 / 恢复）", "セーブ管理（バックアップ・ZIP入出力）", "Save Manager (Backup / ZIP / Restore)");
}

void hub_register_save_manager(HubApp *app)
{
    static const HubScreen screen = {"save.manager", draw, input};
    static const HubActionEntry action = {.screen_id = "save.manager", .label_fn = save_manager_label};
    hub_register_screen(app, &screen);
    hub_register_action(app, HUB_DETAIL_ACTION, &action);
}
