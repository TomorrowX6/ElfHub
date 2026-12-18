#include "hub.h"
#include "local_import.h"
#include "online_download.h"
#include "online_manifest.h"
#include "platform.h"

#include <dirent.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

extern bool hub_mod_apply_archive_ex(const char *game_dir, const char *patch_zip,
                                     const ImportCallbacks *cb, char error[160]);
extern bool hub_mod_restore_backup_ex(const char *game_dir, const ImportCallbacks *cb, char error[160]);

enum {
    MOD_ONLINE_CN = 0,
    MOD_LOCAL_ZIP,
    MOD_RESTORE_BACKUP,
    MOD_ROW_COUNT
};

typedef enum {
    MOD_JOB_NONE = 0,
    MOD_JOB_ONLINE_CN,
    MOD_JOB_LOCAL_ZIP,
    MOD_JOB_RESTORE,
} ModJobKind;

static char g_patch_zips[32][256];
static size_t g_patch_zip_count;

static pthread_mutex_t g_mod_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_mod_thread;
static bool g_mod_joinable;
static atomic_bool g_mod_busy;
static atomic_bool g_mod_cancel;
static HubLifecycleNode g_mod_life;
static bool g_mod_done_unread;
static bool g_mod_ok;
static ModJobKind g_mod_kind;
static unsigned g_mod_permille;
static char g_mod_title[128];
static char g_mod_detail[160];
static char g_mod_error[160];
static uint64_t g_mod_last_redraw_ns;

typedef struct {
    ModJobKind kind;
    char game_dir[HUB_PATH_SIZE];
    char zip_path[HUB_PATH_SIZE];
    char catalog_id[64];
} ModJobArgs;

static void on_mod_lifecycle(bool exiting, void *unused)
{
    (void)unused;
    if (exiting)
        atomic_store(&g_mod_cancel, true);
}

static bool mod_is_cancelled(void *unused)
{
    (void)unused;
    return atomic_load(&g_mod_cancel);
}

static void mod_update_progress(const char *detail, unsigned permille, bool force)
{
    uint64_t now = hub_monotonic_ns();
    bool notify = force || (now - g_mod_last_redraw_ns >= UINT64_C(66000000));
    pthread_mutex_lock(&g_mod_mtx);
    if (permille > 1000) permille = 1000;
    if (g_mod_permille != permille)
        notify = true;
    g_mod_permille = permille;
    if (detail)
        snprintf(g_mod_detail, sizeof(g_mod_detail), "%s", detail);
    pthread_mutex_unlock(&g_mod_mtx);
    if (notify) {
        g_mod_last_redraw_ns = now;
        hub_notify_redraw();
    }
}

static void mod_dl_report(void *ctx, uint64_t present, uint64_t received)
{
    (void)received;
    uint64_t *total = ctx;
    unsigned pm = (*total > 0) ? (unsigned)((present * 600u) / *total) : 200u;
    if (pm > 600u) pm = 600u;
    mod_update_progress(hub_tr("正在下载汉化补丁...", "パッチをダウンロード中...", "Downloading CN patch..."), pm, false);
}

static bool mod_extract_progress(void *ctx, const char *detail, uint64_t done, uint64_t total)
{
    unsigned base = ctx ? *(unsigned *)ctx : 0u;
    unsigned span = 1000u - base;
    unsigned pm = base + (total > 0 ? (unsigned)((done * span) / total) : (span / 2u));
    if (pm > 990u) pm = 990u;
    mod_update_progress(detail, pm, false);
    return !mod_is_cancelled(NULL);
}

static void reap_finished_mod_thread(void)
{
    pthread_t th;
    bool need_join = false;
    pthread_mutex_lock(&g_mod_mtx);
    if (!atomic_load(&g_mod_busy) && g_mod_joinable) {
        th = g_mod_thread;
        g_mod_joinable = false;
        need_join = true;
    }
    pthread_mutex_unlock(&g_mod_mtx);
    if (need_join)
        (void)pthread_join(th, NULL);
}

bool hub_mods_worker_busy(void)
{
    return atomic_load(&g_mod_busy);
}

void hub_mods_cancel_and_join(void)
{
    atomic_store(&g_mod_cancel, true);
    pthread_t th;
    bool need_join = false;
    pthread_mutex_lock(&g_mod_mtx);
    if (g_mod_joinable) {
        th = g_mod_thread;
        g_mod_joinable = false;
        need_join = true;
    }
    pthread_mutex_unlock(&g_mod_mtx);
    if (need_join)
        (void)pthread_join(th, NULL);
}

static void *mod_worker_main(void *arg)
{
    ModJobArgs *job = arg;
    hub_lifecycle_register(&g_mod_life, on_mod_lifecycle, NULL);
    hub_exit_lock();

    char err[160] = {0};
    bool ok = false;

    if (job->kind == MOD_JOB_ONLINE_CN) {
        OnlineManifest manifest = {0};
        OnlineTransfer tx = {.stopping = mod_is_cancelled};
        mod_update_progress(hub_tr("正在获取在线清单...", "マニフェスト取得中...", "Fetching manifest..."), 50, true);
        if (!online_fetch_manifest(job->catalog_id, &manifest, &tx)) {
            snprintf(err, sizeof(err), "%s", tx.error[0] ? tx.error : "Manifest fetch failed");
        } else {
            const OnlineEntry *patch = NULL;
            for (size_t i = 0; i < manifest.count; ++i) {
                if (online_is_cn_patch_entry(&manifest.files[i])) {
                    patch = &manifest.files[i];
                    break;
                }
            }
            if (!patch) {
                snprintf(err, sizeof(err), "%s",
                         hub_tr("该作品在线仓库目前未提供独立汉化补丁包。",
                                "この作品のオンライン中国語パッチは登録されていません。",
                                "No separate online CN patch is listed for this game."));
            } else {
                char tmp_zip[HUB_PATH_SIZE];
                if ((size_t)snprintf(tmp_zip, sizeof(tmp_zip), "%s/.online-cn-patch.zip", job->game_dir) >= sizeof(tmp_zip)) {
                    snprintf(err, sizeof(err), "Path too long");
                } else {
                    uint64_t total_sz = patch->size;
                    tx.report = mod_dl_report;
                    tx.context = &total_sz;
                    ok = online_fetch_verified_to(job->catalog_id, patch, tmp_zip, &tx);
                    if (!ok) {
                        snprintf(err, sizeof(err), "%s", tx.error[0] ? tx.error : "Download failed");
                    } else {
                        unsigned base = 600u;
                        ImportCallbacks cb = {mod_extract_progress, mod_is_cancelled, &base};
                        mod_update_progress(hub_tr("正在应用汉化补丁...", "パッチを適用中...", "Applying CN patch..."), 650, true);
                        ok = hub_mod_apply_archive_ex(job->game_dir, tmp_zip, &cb, err);
                        if (ok)
                            (void)hub_game_encoding_set(job->game_dir, HUB_ENCODING_CP936);
                    }
                    (void)unlink(tmp_zip);
                }
            }
            online_manifest_free(&manifest);
        }
    } else if (job->kind == MOD_JOB_LOCAL_ZIP) {
        unsigned base = 0u;
        ImportCallbacks cb = {mod_extract_progress, mod_is_cancelled, &base};
        mod_update_progress(hub_tr("正在应用本地补丁...", "ローカルパッチを適用中...", "Applying local patch..."), 100, true);
        ok = hub_mod_apply_archive_ex(job->game_dir, job->zip_path, &cb, err);
    } else if (job->kind == MOD_JOB_RESTORE) {
        unsigned base = 0u;
        ImportCallbacks cb = {mod_extract_progress, mod_is_cancelled, &base};
        mod_update_progress(hub_tr("正在恢复原版文件...", "元のファイルを復元中...", "Restoring original files..."), 100, true);
        ok = hub_mod_restore_backup_ex(job->game_dir, &cb, err);
    }

    hub_exit_unlock();
    hub_lifecycle_unregister(&g_mod_life);

    pthread_mutex_lock(&g_mod_mtx);
    g_mod_ok = ok;
    g_mod_kind = job->kind;
    g_mod_permille = ok ? 1000u : g_mod_permille;
    snprintf(g_mod_error, sizeof(g_mod_error), "%s", err);
    g_mod_done_unread = true;
    pthread_mutex_unlock(&g_mod_mtx);

    free(job);
    atomic_store(&g_mod_busy, false);
    hub_notify_redraw();
    return NULL;
}

static bool start_mod_job(HubApp *app, ModJobArgs *job, const char *title)
{
    reap_finished_mod_thread();
    if (atomic_exchange(&g_mod_busy, true)) {
        free(job);
        hub_toast(app, hub_tr("补丁任务正在运行", "パッチ処理が実行中です", "Mod task already running"));
        return false;
    }

    pthread_mutex_lock(&g_mod_mtx);
    if (g_mod_joinable) {
        pthread_t old_th = g_mod_thread;
        g_mod_joinable = false;
        pthread_mutex_unlock(&g_mod_mtx);
        (void)pthread_join(old_th, NULL);
        pthread_mutex_lock(&g_mod_mtx);
    }
    atomic_store(&g_mod_cancel, false);
    g_mod_last_redraw_ns = 0;
    g_mod_done_unread = false;
    g_mod_ok = false;
    g_mod_kind = job->kind;
    g_mod_permille = 0;
    snprintf(g_mod_title, sizeof(g_mod_title), "%s", title ? title : "");
    g_mod_detail[0] = '\0';
    g_mod_error[0] = '\0';
    if (!hub_thread_create(&g_mod_thread, mod_worker_main, job)) {
        pthread_mutex_unlock(&g_mod_mtx);
        free(job);
        atomic_store(&g_mod_busy, false);
        hub_dialog(app, hub_tr("启动失败", "開始失敗", "Failed to Start"),
                   hub_tr("无法创建后台工作线程。", "ワーカースレッドを開始できません。", "Could not start worker thread."));
        return false;
    }
    g_mod_joinable = true;
    pthread_mutex_unlock(&g_mod_mtx);
    hub_notify_redraw();
    return true;
}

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
    reap_finished_mod_thread();

    bool consumed = false, ok = false;
    ModJobKind kind = MOD_JOB_NONE;
    char err[160] = {0};
    pthread_mutex_lock(&g_mod_mtx);
    if (g_mod_done_unread && !atomic_load(&g_mod_busy)) {
        g_mod_done_unread = false;
        consumed = true;
        ok = g_mod_ok;
        kind = g_mod_kind;
        snprintf(err, sizeof(err), "%s", g_mod_error);
    }
    pthread_mutex_unlock(&g_mod_mtx);

    if (consumed) {
        if (ok) {
            if (kind == MOD_JOB_ONLINE_CN)
                hub_toast(app, hub_tr("已应用在线汉化补丁（原文件已备份）", "パッチを適用しました", "Online CN patch applied"));
            else if (kind == MOD_JOB_LOCAL_ZIP)
                hub_toast(app, hub_tr("补丁已应用（原文件已备份至 .elfhub_backup）", "パッチを適用しました", "Patch applied (.elfhub_backup saved)"));
            else if (kind == MOD_JOB_RESTORE)
                hub_toast(app, hub_tr("已恢复原版文件", "元のファイルを復元しました", "Original files restored"));
        } else {
            hub_dialog(app, kind == MOD_JOB_RESTORE
                                ? hub_tr("无法恢复", "復元できません", "Restore Failed")
                                : hub_tr("补丁应用失败", "パッチ適用失敗", "Patch Failed"),
                       err[0] ? err : "Operation failed");
        }
    }

    if (*focus == (size_t)-1)
        scan_local_patches();

    hub_heading(app, hub_tr("汉化补丁与 Mod 管理", "パッチ / Mod 管理", "CN Patches & Mods"), game->name);

    if (atomic_load(&g_mod_busy)) {
        char title[128], detail[160];
        unsigned pm = 0;
        pthread_mutex_lock(&g_mod_mtx);
        snprintf(title, sizeof(title), "%s", g_mod_title);
        snprintf(detail, sizeof(detail), "%s", g_mod_detail);
        pm = g_mod_permille;
        pthread_mutex_unlock(&g_mod_mtx);
        hub_progress_bar(app, 280, pm, title, detail);
        hub_hints_extra(app, NULL, hub_tr("取消", "キャンセル", "Cancel"), NULL, NULL, false);
        return;
    }

    size_t count = MOD_ROW_COUNT + g_patch_zip_count;
    if (*focus >= count)
        *focus = 0;
    hub_list(app, count, *focus, mod_item, game);
    hub_hints_extra(app, hub_tr("执行", "適用", "Apply"), hub_tr("返回", "戻る", "Back"), NULL, NULL, count > 5);
}

static bool input(HubApp *app, size_t *focus, const HubGame *game, HubInput event)
{
    if (!game)
        return false;
    if (atomic_load(&g_mod_busy)) {
        if (event == HUB_BACK) {
            atomic_store(&g_mod_cancel, true);
            hub_toast(app, hub_tr("正在取消...", "キャンセル中...", "Cancelling..."));
        }
        return true;
    }
    size_t count = MOD_ROW_COUNT + g_patch_zip_count;
    if (event != HUB_CONFIRM)
        return hub_move_focus(focus, count, 1, 5, event);

    char game_dir[HUB_PATH_SIZE];
    if (!hub_game_path(hub_root(), game, game_dir))
        return true;

    if (*focus == MOD_ONLINE_CN) {
        const ElfCatalogItem *cat = hub_catalog_match_name(game->name);
        if (!cat) {
            hub_dialog(app, hub_tr("未识别游戏", "ゲームを特定できません", "Unrecognized Game"),
                       hub_tr("无法匹配在线目录 ID，请放入 /switch/elfhub/patches 手动应用。",
                              "カタログ ID と一致しません。ローカルパッチをご利用ください。",
                              "No catalog ID match. Place patch ZIP in /switch/elfhub/patches instead."));
            return true;
        }
        ModJobArgs *job = calloc(1, sizeof(*job));
        if (!job) return true;
        job->kind = MOD_JOB_ONLINE_CN;
        snprintf(job->game_dir, sizeof(job->game_dir), "%s", game_dir);
        snprintf(job->catalog_id, sizeof(job->catalog_id), "%s", cat->id);
        (void)start_mod_job(app, job, hub_tr("正在安装在线汉化补丁...", "オンラインパッチを適用中...", "Installing Online CN Patch..."));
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
        ModJobArgs *job = calloc(1, sizeof(*job));
        if (!job) return true;
        job->kind = MOD_JOB_RESTORE;
        snprintf(job->game_dir, sizeof(job->game_dir), "%s", game_dir);
        (void)start_mod_job(app, job, hub_tr("正在恢复原版文件...", "元のファイルを復元中...", "Restoring Original Files..."));
    } else if (*focus < count) {
        ModJobArgs *job = calloc(1, sizeof(*job));
        if (!job) return true;
        job->kind = MOD_JOB_LOCAL_ZIP;
        snprintf(job->game_dir, sizeof(job->game_dir), "%s", game_dir);
        snprintf(job->zip_path, sizeof(job->zip_path), "%s/patches/%s", hub_root(), g_patch_zips[*focus - MOD_ROW_COUNT]);
        (void)start_mod_job(app, job, hub_tr("正在应用本地补丁...", "ローカルパッチを適用中...", "Applying Local Patch..."));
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
