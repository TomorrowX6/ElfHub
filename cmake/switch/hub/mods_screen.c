#include "hub.h"
#include "online_download.h"
#include "online_manifest.h"
#include "platform.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

extern bool hub_mod_apply_archive(const char *game_dir, const char *patch_zip, char error[160]);
extern bool hub_mod_restore_backup(const char *game_dir, char error[160]);

enum {
    MOD_ONLINE_CN = 0,
    MOD_LOCAL_ZIP,
    MOD_RESTORE_BACKUP,
    MOD_ROW_COUNT
};

static char g_patch_zips[32][256];
static size_t g_patch_zip_count;

static void scan_local_patches(void)
{
    g_patch_zip_count = 0;
    char dir_path[HUB_PATH_SIZE];
    snprintf(dir_path, sizeof(dir_path), "%s/patches", hub_root());
    DIR *d = opendir(dir_path);
    if (!d)
        return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && g_patch_zip_count < 32) {
        const char *dot = strrchr(ent->d_name, '.');
        if (dot && (!strcasecmp(dot, ".zip") || !strcasecmp(dot, ".7z") || !strcasecmp(dot, ".rar"))) {
            snprintf(g_patch_zips[g_patch_zip_count++], sizeof(g_patch_zips[0]), "%s", ent->d_name);
        }
    }
    closedir(d);
}

static HubItem mod_item(const void *data, size_t index)
{
    const HubGame *game = data;
    char dir[HUB_PATH_SIZE];
    bool has_bak = hub_game_path(hub_root(), game, dir) && hub_dir_has_cn_backup(dir);
    if (index == MOD_ONLINE_CN) {
        const ElfCatalogItem *cat = hub_catalog_match_name(game->name);
        return (HubItem){
            hub_tr("下载并应用在线汉化补丁", "オンライン中国語パッチを適用", "Download & Apply Online CN Patch"),
            cat ? cat->id : hub_tr("需匹配目录名", "ID 要確認", "Matches catalog ID")
        };
    }
    if (index == MOD_LOCAL_ZIP) {
        return (HubItem){
            hub_tr("从 /switch/elfhub/patches 应用本地补丁", "ローカルパッチを適用", "Apply Local Patch (.zip/.7z)"),
            hub_storage_label()
        };
    }
    if (index == MOD_RESTORE_BACKUP) {
        return (HubItem){
            hub_tr("恢复原版文件（移除汉化补丁）", "バックアップから元に戻す", "Restore Original Files (.elfhub_backup)"),
            has_bak ? hub_tr("已备份", "バックアップあり", "Backup ready")
                    : hub_tr("无备份", "バックアップなし", "No backup")
        };
    }
    return (HubItem){g_patch_zips[index - MOD_ROW_COUNT], hub_tr("本地补丁包", "ローカルパッチ", "Local patch")};
}

static void draw(HubApp *app, size_t *focus, const HubGame *game)
{
    if (!game)
        return;
    if (*focus == (size_t)-1)
        scan_local_patches();
    size_t count = MOD_ROW_COUNT + g_patch_zip_count;
    if (*focus >= count)
        *focus = 0;
    hub_heading(app, hub_tr("汉化补丁与 Mod 管理", "パッチ / Mod 管理", "CN Patches & Mods"), game->name);
    hub_list(app, count, *focus, mod_item, game);
    hub_hints_extra(app, hub_tr("执行", "適用", "Apply"), hub_tr("返回", "戻る", "Back"), NULL, NULL, count > 5);
}

static bool apply_online_cn_patch(HubApp *app, const HubGame *game)
{
    const ElfCatalogItem *cat = hub_catalog_match_name(game->name);
    if (!cat) {
        hub_dialog(app, hub_tr("未识别游戏", "ゲームを特定できません", "Unrecognized Game"),
                   hub_tr("无法匹配在线目录 ID，请放入 /switch/elfhub/patches 手动应用。",
                          "カタログ ID と一致しません。ローカルパッチをご利用ください。",
                          "No catalog ID match. Place patch ZIP in /switch/elfhub/patches instead."));
        return false;
    }
    OnlineManifest manifest = {0};
    OnlineTransfer tx = {0};
    if (!online_fetch_manifest(cat->id, &manifest, &tx)) {
        hub_dialog(app, hub_tr("获取清单失败", "マニフェスト取得失敗", "Manifest Fetch Failed"),
                   tx.error[0] ? tx.error : "Network error");
        return false;
    }
    const OnlineEntry *patch = NULL;
    for (size_t i = 0; i < manifest.count; ++i) {
        if (online_is_cn_patch_entry(&manifest.files[i])) {
            patch = &manifest.files[i];
            break;
        }
    }
    if (!patch) {
        online_manifest_free(&manifest);
        hub_dialog(app, hub_tr("暂无在线汉化补丁", "オンラインパッチなし", "No Online CN Patch"),
                   hub_tr("该作品在线仓库目前未提供独立汉化补丁包。",
                          "この作品のオンライン中国語パッチは登録されていません。",
                          "No separate online CN patch is listed for this game."));
        return false;
    }

    char game_dir[HUB_PATH_SIZE], tmp_zip[HUB_PATH_SIZE], err[160] = {0};
    if (!hub_game_path(hub_root(), game, game_dir) ||
        (size_t)snprintf(tmp_zip, sizeof(tmp_zip), "%s/.online-cn-patch.zip", game_dir) >= sizeof(tmp_zip)) {
        online_manifest_free(&manifest);
        return false;
    }

    hub_exit_lock();
    bool ok = online_fetch_verified_to(cat->id, patch, tmp_zip, &tx);
    if (ok) {
        ok = hub_mod_apply_archive(game_dir, tmp_zip, err);
        if (ok)
            hub_game_encoding_set(game_dir, HUB_ENCODING_CP936);
    }
    unlink(tmp_zip);
    hub_exit_unlock();
    online_manifest_free(&manifest);

    if (ok) {
        hub_toast(app, hub_tr("已应用在线汉化补丁（原文件已备份）", "パッチを適用しました", "Online CN patch applied"));
    } else {
        hub_dialog(app, hub_tr("应用补丁失败", "パッチ適用失敗", "Patch Failed"),
                   err[0] ? err : (tx.error[0] ? tx.error : "Unknown error"));
    }
    return ok;
}

static bool input(HubApp *app, size_t *focus, const HubGame *game, HubInput event)
{
    if (!game)
        return false;
    size_t count = MOD_ROW_COUNT + g_patch_zip_count;
    if (event != HUB_CONFIRM)
        return hub_move_focus(focus, count, 1, 5, event);

    char game_dir[HUB_PATH_SIZE], err[160] = {0};
    if (!hub_game_path(hub_root(), game, game_dir))
        return true;

    if (*focus == MOD_ONLINE_CN) {
        apply_online_cn_patch(app, game);
    } else if (*focus == MOD_LOCAL_ZIP) {
        scan_local_patches();
        if (g_patch_zip_count == 0) {
            hub_dialog(app, hub_tr("未找到本地补丁包", "ローカルパッチがありません", "No Local Patches Found"),
                       hub_tr("请将 .zip/.7z 补丁放到 sdmc:/switch/elfhub/patches/ 目录。",
                              "sdmc:/switch/elfhub/patches/ にパッチを配置してください。",
                              "Place .zip/.7z patch files in sdmc:/switch/elfhub/patches/."));
        } else {
            hub_toast(app, hub_tr("请在下方列表中选择补丁包", "下のリストから選択してください", "Select a patch below"));
        }
    } else if (*focus == MOD_RESTORE_BACKUP) {
        hub_exit_lock();
        bool ok = hub_mod_restore_backup(game_dir, err);
        hub_exit_unlock();
        if (ok)
            hub_toast(app, hub_tr("已恢复原版文件", "元のファイルを復元しました", "Original files restored"));
        else
            hub_dialog(app, hub_tr("无法恢复", "復元できません", "Restore Failed"), err);
    } else if (*focus < count) {
        char zip_path[HUB_PATH_SIZE];
        snprintf(zip_path, sizeof(zip_path), "%s/patches/%s", hub_root(), g_patch_zips[*focus - MOD_ROW_COUNT]);
        hub_exit_lock();
        bool ok = hub_mod_apply_archive(game_dir, zip_path, err);
        hub_exit_unlock();
        if (ok)
            hub_toast(app, hub_tr("补丁已应用（原文件已备份至 .elfhub_backup）", "パッチを適用しました", "Patch applied (.elfhub_backup saved)"));
        else
            hub_dialog(app, hub_tr("补丁应用失败", "パッチ適用失敗", "Patch Failed"), err);
    }
    return true;
}

static const char *mods_label(void)
{
    return hub_tr("汉化补丁 / Mod 管理", "パッチ / Mod 管理", "CN Patches & Mods");
}

void hub_register_mods(HubApp *app)
{
    static const HubScreen screen = {"mods.manage", draw, input};
    static const HubActionEntry entry = {.screen_id = "mods.manage", .label_fn = mods_label};
    hub_register_screen(app, &screen);
    hub_register_action(app, HUB_DETAIL_ACTION, &entry);
}
