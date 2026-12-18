#include "hub.h"
#include "local_import.h"
#include "platform.h"

#include <dirent.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

typedef struct {
    char name[256];
    ImportSourceKind kind;
    bool is_dir;
} BrowseEntry;

static char g_cur_dir[HUB_PATH_SIZE];
static BrowseEntry *g_entries;
static size_t g_entry_count;
static bool g_dir_loaded;

static pthread_mutex_t g_worker_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_worker;
static bool g_worker_joinable;
static atomic_bool g_worker_busy;
static atomic_bool g_worker_cancel;
static atomic_bool g_worker_done;
static bool g_worker_ok;
static ImportResult g_worker_result;
static char g_worker_src[HUB_PATH_SIZE];
static HubLifecycleNode g_import_life;
static uint64_t g_last_pub_ns;
static unsigned g_last_pub_pm;

static void on_import_lifecycle(bool exiting, void *unused)
{
    (void)unused;
    if (exiting)
        atomic_store(&g_worker_cancel, true);
}

static void reap_finished_worker(void)
{
    pthread_t th;
    bool need_join = false;
    pthread_mutex_lock(&g_worker_mtx);
    if (!atomic_load(&g_worker_busy) && g_worker_joinable) {
        th = g_worker;
        g_worker_joinable = false;
        need_join = true;
    }
    pthread_mutex_unlock(&g_worker_mtx);
    if (need_join)
        (void)pthread_join(th, NULL);
}

bool hub_import_worker_busy(void)
{
    return atomic_load(&g_worker_busy);
}

void hub_import_cancel_and_join(void)
{
    atomic_store(&g_worker_cancel, true);
    pthread_t th;
    bool need_join = false;
    pthread_mutex_lock(&g_worker_mtx);
    if (g_worker_joinable) {
        th = g_worker;
        g_worker_joinable = false;
        need_join = true;
    }
    pthread_mutex_unlock(&g_worker_mtx);
    if (need_join)
        (void)pthread_join(th, NULL);
}

static int cmp_entries(const void *a, const void *b)
{
    const BrowseEntry *ea = a, *eb = b;
    if (ea->is_dir != eb->is_dir)
        return ea->is_dir ? -1 : 1;
    return strcasecmp(ea->name, eb->name);
}

static void load_dir(const char *path)
{
    free(g_entries);
    g_entries = NULL;
    g_entry_count = 0;
    g_dir_loaded = true;
    snprintf(g_cur_dir, sizeof(g_cur_dir), "%s", path);

    DIR *dir = opendir(g_cur_dir);
    if (!dir)
        return;
    size_t cap = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.')
            continue;
        char full[HUB_PATH_SIZE];
        int n = snprintf(full, sizeof(full), "%s%s%s",
                         g_cur_dir,
                         (g_cur_dir[strlen(g_cur_dir) - 1] == '/') ? "" : "/",
                         ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(full))
            continue;
        ImportSourceKind kind = local_import_classify(full);
        if (kind == IMPORT_KIND_NONE)
            continue;
        if (g_entry_count == cap) {
            size_t next = cap ? cap * 2 : 32;
            BrowseEntry *grown = realloc(g_entries, next * sizeof(*grown));
            if (!grown)
                break;
            g_entries = grown;
            cap = next;
        }
        BrowseEntry *be = &g_entries[g_entry_count++];
        snprintf(be->name, sizeof(be->name), "%s", ent->d_name);
        be->kind = kind;
        be->is_dir = (kind == IMPORT_KIND_FOLDER);
    }
    closedir(dir);
    if (g_entry_count > 1)
        qsort(g_entries, g_entry_count, sizeof(*g_entries), cmp_entries);
}

static bool import_progress_cb(void *ctx, const char *detail, uint64_t done, uint64_t total)
{
    (void)ctx;
    if (atomic_load(&g_worker_cancel))
        return false;
    unsigned pm = total > 0 ? (unsigned)((done * 1000u) / total) : 0u;
    uint64_t now = hub_monotonic_ns();
    if (pm != g_last_pub_pm || now - g_last_pub_ns >= UINT64_C(66000000)) {
        g_last_pub_pm = pm;
        g_last_pub_ns = now;
        HubProgress p = {.state = HUB_PROGRESS_ACTIVE};
        snprintf(p.id, sizeof(p.id), "local_import");
        snprintf(p.title, sizeof(p.title), "%s", hub_tr("正在导入本地游戏...", "ローカルゲームをインポート中...", "Importing local game..."));
        snprintf(p.detail, sizeof(p.detail), "%s", detail ? detail : "");
        p.permille = pm;
        hub_progress_publish(&p);
    }
    return !atomic_load(&g_worker_cancel);
}

static bool import_cancel_cb(void *ctx)
{
    (void)ctx;
    return atomic_load(&g_worker_cancel);
}

static void *import_worker_fn(void *arg)
{
    (void)arg;
    hub_lifecycle_register(&g_import_life, on_import_lifecycle, NULL);
    hub_exit_lock();
    ImportCallbacks cb = {import_progress_cb, import_cancel_cb, NULL};
    g_worker_ok = local_import_install(hub_root(), g_worker_src, &cb, &g_worker_result);
    hub_exit_unlock();
    hub_lifecycle_unregister(&g_import_life);
    hub_progress_remove("local_import");
    atomic_store(&g_worker_done, true);
    atomic_store(&g_worker_busy, false);
    hub_notify_redraw();
    return NULL;
}

static void consume_finished_import(HubApp *app)
{
    reap_finished_worker();
    if (atomic_exchange(&g_worker_done, false)) {
        if (g_worker_ok) {
            hub_refresh_library(app);
            char msg[192];
            snprintf(msg, sizeof(msg), hub_tr("已导入：%s (%s)", "インポート完了: %s (%s)", "Imported: %s (%s)"),
                     g_worker_result.game.name, hub_engines[g_worker_result.game.engine].label);
            hub_toast(app, msg);
        } else if (app) {
            hub_dialog(app, hub_tr("导入失败", "インポート失敗", "Import Failed"),
                       g_worker_result.error[0] ? g_worker_result.error : "Unknown error");
        }
    }
}

static void start_import(HubApp *app, const char *full_path)
{
    consume_finished_import(app);
    if (atomic_exchange(&g_worker_busy, true))
        return;

    pthread_mutex_lock(&g_worker_mtx);
    if (g_worker_joinable) {
        pthread_t old_th = g_worker;
        g_worker_joinable = false;
        pthread_mutex_unlock(&g_worker_mtx);
        (void)pthread_join(old_th, NULL);
        pthread_mutex_lock(&g_worker_mtx);
    }
    snprintf(g_worker_src, sizeof(g_worker_src), "%s", full_path);
    g_last_pub_ns = 0;
    g_last_pub_pm = (unsigned)-1;
    atomic_store(&g_worker_cancel, false);
    atomic_store(&g_worker_done, false);
    if (!hub_thread_create(&g_worker, import_worker_fn, NULL)) {
        pthread_mutex_unlock(&g_worker_mtx);
        atomic_store(&g_worker_busy, false);
        hub_dialog(app, hub_tr("导入失败", "インポート失敗", "Import failed"),
                   hub_tr("无法启动后台线程。", "ワーカースレッドを開始できません。", "Could not start worker thread."));
        return;
    }
    g_worker_joinable = true;
    pthread_mutex_unlock(&g_worker_mtx);
}

static HubItem browse_item(const void *unused, size_t index)
{
    (void)unused;
    const BrowseEntry *e = &g_entries[index];
    const char *sub = e->kind == IMPORT_KIND_FOLDER ? hub_tr("目录", "フォルダー", "Folder")
                    : e->kind == IMPORT_KIND_ISO ? hub_tr("光盘镜像 (ISO/MDF)", "ディスクイメージ", "Disc Image")
                    : hub_tr("压缩包 (ZIP/7Z/RAR)", "アーカイブ", "Archive");
    return (HubItem){e->name, sub};
}

static void draw(HubApp *app, size_t *focus, const HubGame *unused)
{
    (void)unused;
    consume_finished_import(app);

    if (!g_dir_loaded)
        load_dir(hub_browse_root());

    hub_heading(app, hub_tr("导入本地游戏", "ローカルゲームをインポート", "Import Local Game"), g_cur_dir);

    if (atomic_load(&g_worker_busy)) {
        HubProgress snap[4];
        size_t n = hub_progress_snapshot(snap, 4);
        const char *title = hub_tr("正在导入...", "インポート中...", "Importing...");
        const char *detail = g_worker_src;
        unsigned permille = 0;
        for (size_t i = 0; i < n; ++i) {
            if (!strcmp(snap[i].id, "local_import")) {
                title = snap[i].title;
                detail = snap[i].detail;
                permille = snap[i].permille;
                break;
            }
        }
        hub_progress_bar(app, 280, permille, title, detail);
        hub_hints_extra(app, NULL, hub_tr("取消", "キャンセル", "Cancel"), NULL, NULL, false);
        return;
    }

    if (g_entry_count == 0) {
        hub_empty(app, hub_tr("此目录没有可导入的游戏或压缩包", "対象ファイルがありません", "No folders or archives here"),
                  hub_tr("支持目录、.zip / .7z / .rar / .tar 以及 .iso / .mdf 光盘镜像。",
                         "フォルダー、.zip/.7z/.rar/.tar、.iso/.mdf に対応しています。",
                         "Supports folders, .zip/.7z/.rar/.tar archives, and .iso/.mdf images."));
    } else {
        if (*focus >= g_entry_count)
            *focus = 0;
        hub_list(app, g_entry_count, *focus, browse_item, NULL);
    }
    hub_hints_extra(app,
                    g_entry_count && g_entries[*focus].is_dir ? hub_tr("进入目录", "開く", "Open")
                                                              : hub_tr("导入", "インポート", "Import"),
                    hub_tr("上级 / 返回", "上へ / 戻る", "Up / Back"),
                    g_entry_count && g_entries[*focus].is_dir ? hub_tr("导入此目录", "ここをインポート", "Import Folder") : NULL,
                    NULL, g_entry_count > 5);
}

static bool go_parent_dir(void)
{
    const char *root = hub_browse_root();
    if (!strcmp(g_cur_dir, root))
        return false;
    size_t len = strlen(g_cur_dir);
    while (len > 1 && g_cur_dir[len - 1] == '/')
        g_cur_dir[--len] = '\0';
    char *slash = strrchr(g_cur_dir, '/');
    if (!slash || (size_t)(slash - g_cur_dir) < strlen(root)) {
        load_dir(root);
    } else {
        *slash = '\0';
        if (strlen(g_cur_dir) < strlen(root))
            load_dir(root);
        else {
            char next[HUB_PATH_SIZE];
            snprintf(next, sizeof(next), "%s", g_cur_dir);
            load_dir(next);
        }
    }
    return true;
}

static bool input(HubApp *app, size_t *focus, const HubGame *unused, HubInput event)
{
    (void)unused;
    if (atomic_load(&g_worker_busy)) {
        if (event == HUB_BACK)
            atomic_store(&g_worker_cancel, true);
        return true;
    }
    if (event == HUB_BACK) {
        if (go_parent_dir()) {
            *focus = 0;
            return true;
        }
        g_dir_loaded = false;
        return false;
    }
    if (g_entry_count == 0)
        return false;
    if (*focus >= g_entry_count)
        *focus = 0;

    char full[HUB_PATH_SIZE];
    int n = snprintf(full, sizeof(full), "%s%s%s",
                     g_cur_dir,
                     (g_cur_dir[strlen(g_cur_dir) - 1] == '/') ? "" : "/",
                     g_entries[*focus].name);
    if (n <= 0 || (size_t)n >= sizeof(full))
        return true;

    if (event == HUB_CONFIRM) {
        if (g_entries[*focus].is_dir) {
            load_dir(full);
            *focus = 0;
        } else {
            start_import(app, full);
        }
        return true;
    }
    if (event == HUB_ACTION && g_entries[*focus].is_dir) {
        start_import(app, full);
        return true;
    }
    return hub_move_focus(focus, g_entry_count, 1, 5, event);
}

static const char *import_label(void)
{
    return hub_tr("导入本地游戏 (SD 卡目录 / ZIP / 7Z / ISO)", "ローカルゲームのインポート", "Import Local Game (Folder / Archive / ISO)");
}

void hub_register_local_import(HubApp *app)
{
    static const HubScreen screen = {"import.local", draw, input};
    static const HubActionEntry action = {.screen_id = "import.local", .label_fn = import_label};
    hub_register_screen(app, &screen);
    hub_register_action(app, HUB_SETTING_ENTRY, &action);
}
