#include "online_install.h"
#include "fs_util.h"
#include "hub.h"
#include "install_transaction.h"
#include "local_import.h"
#include "online_download.h"
#include "online_manifest.h"
#include "platform.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static pthread_mutex_t g_job_mtx = PTHREAD_MUTEX_INITIALIZER;
static OnlineJobStatus g_job;
static HubEngine g_expected_engine;
static atomic_bool g_busy;
static atomic_bool g_pause_req;
static atomic_bool g_cancel_req;
static bool g_finished_unread;

bool hub_online_worker_busy(void)
{
    return atomic_load(&g_busy);
}

typedef struct {
    uint64_t base_done;
    uint64_t total_bytes;
    const char *cur_file;
} DlProgressCtx;

static bool dl_stopping(void *ctx)
{
    (void)ctx;
    return atomic_load(&g_pause_req) || atomic_load(&g_cancel_req);
}

static void dl_report(void *ctx, uint64_t present, uint64_t received)
{
    (void)received;
    DlProgressCtx *p = ctx;
    uint64_t done = p->base_done + present;
    if (p->total_bytes > 0 && done > p->total_bytes)
        done = p->total_bytes;
    pthread_mutex_lock(&g_job_mtx);
    g_job.done_bytes = done;
    g_job.total_bytes = p->total_bytes;
    g_job.permille = p->total_bytes > 0 ? (unsigned)((done * 1000u) / p->total_bytes) : 0u;
    snprintf(g_job.detail, sizeof(g_job.detail), "%s", p->cur_file ? p->cur_file : "");
    pthread_mutex_unlock(&g_job_mtx);
    hub_notify_redraw();
}

static void set_job_phase(const char *detail)
{
    pthread_mutex_lock(&g_job_mtx);
    snprintf(g_job.detail, sizeof(g_job.detail), "%s", detail ? detail : "");
    pthread_mutex_unlock(&g_job_mtx);
    hub_notify_redraw();
}

static void *install_worker(void *arg)
{
    (void)arg;
    char slug[64];
    HubEngine expected = g_expected_engine;
    pthread_mutex_lock(&g_job_mtx);
    snprintf(slug, sizeof(slug), "%s", g_job.slug);
    pthread_mutex_unlock(&g_job_mtx);

    hub_exit_lock();
    OnlineManifest manifest = {0};
    OnlineTransfer tx = {.stopping = dl_stopping, .report = dl_report};

    set_job_phase(hub_tr("正在获取在线清单...", "マニフェスト取得中...", "Fetching manifest..."));
    if (!online_fetch_manifest(slug, &manifest, &tx)) {
        pthread_mutex_lock(&g_job_mtx);
        g_job.state = ONLINE_JOB_FAILED;
        snprintf(g_job.error, sizeof(g_job.error), "%s", tx.error[0] ? tx.error : "Manifest fetch failed");
        g_finished_unread = true;
        pthread_mutex_unlock(&g_job_mtx);
        hub_exit_unlock();
        atomic_store(&g_busy, false);
        hub_notify_redraw();
        return NULL;
    }

    char cache_dir[HUB_PATH_SIZE], stage_dir[HUB_PATH_SIZE];
    if ((size_t)snprintf(cache_dir, sizeof(cache_dir), "%s/cache/online/%s", hub_root(), slug) >= sizeof(cache_dir) ||
        !hub_join(stage_dir, sizeof(stage_dir), cache_dir, "stage")) {
        online_manifest_free(&manifest);
        pthread_mutex_lock(&g_job_mtx);
        g_job.state = ONLINE_JOB_FAILED;
        snprintf(g_job.error, sizeof(g_job.error), "Cache path too long");
        g_finished_unread = true;
        pthread_mutex_unlock(&g_job_mtx);
        hub_exit_unlock();
        atomic_store(&g_busy, false);
        hub_notify_redraw();
        return NULL;
    }
    hub_mkdir_p(stage_dir);

    uint64_t total_base = 0;
    for (size_t i = 0; i < manifest.count; ++i)
        if (!online_is_cn_patch_entry(&manifest.files[i]))
            total_base += manifest.files[i].size;

    uint64_t completed = 0;
    bool ok = true;
    for (size_t i = 0; i < manifest.count; ++i) {
        const OnlineEntry *e = &manifest.files[i];
        if (online_is_cn_patch_entry(e))
            continue;
        if (dl_stopping(NULL)) {
            ok = false;
            break;
        }
        char dst[HUB_PATH_SIZE];
        bool dst_ok;
        if (e->extract) {
            char bname[64];
            snprintf(bname, sizeof(bname), ".bundle-%zu.zip", i);
            dst_ok = hub_join(dst, sizeof(dst), cache_dir, bname);
        } else {
            dst_ok = hub_join(dst, sizeof(dst), stage_dir, e->path);
        }
        if (!dst_ok) {
            snprintf(tx.error, sizeof(tx.error), "Target path too long");
            ok = false;
            break;
        }

        DlProgressCtx pctx = {.base_done = completed, .total_bytes = total_base, .cur_file = e->path};
        tx.context = &pctx;
        if (!online_fetch_verified_to(slug, e, dst, &tx)) {
            ok = false;
            break;
        }
        if (e->extract) {
            set_job_phase(hub_tr("正在解压资源包...", "アーカイブを展開中...", "Extracting bundle..."));
            if (!import_archive_extract(dst, stage_dir, NULL)) {
                snprintf(tx.error, sizeof(tx.error), "Failed to extract %s", e->path);
                ok = false;
                break;
            }
            unlink(dst);
        }
        completed += e->size;
    }

    if (ok) {
        set_job_phase(hub_tr("正在写入游戏目录...", "インストールを完了中...", "Finalizing installation..."));
        HubEngine detected = expected;
        (void)hub_detect_elf_engine(stage_dir, &detected);

        char marker[HUB_PATH_SIZE];
        if ((size_t)snprintf(marker, sizeof(marker), "%s/%s", stage_dir, ONLINE_MARKER) < sizeof(marker))
            (void)hub_atomic_write_file(marker, slug, strlen(slug));

        HubInstallTx itx;
        if (hub_install_begin(&itx, hub_root(), detected, slug)) {
            hub_remove_tree(itx.stage);
            if (hub_rename_dir(stage_dir, itx.stage) == 0 && hub_install_commit(&itx)) {
                hub_remove_tree(cache_dir);
                pthread_mutex_lock(&g_job_mtx);
                g_job.state = ONLINE_JOB_DONE;
                g_job.permille = 1000;
                g_job.installed_game = itx.game;
                g_finished_unread = true;
                pthread_mutex_unlock(&g_job_mtx);
            } else {
                hub_install_abort(&itx);
                ok = false;
                snprintf(tx.error, sizeof(tx.error), "Failed to commit game directory");
            }
        } else {
            ok = false;
            snprintf(tx.error, sizeof(tx.error), "Could not start install transaction");
        }
    }

    if (!ok) {
        bool paused = atomic_load(&g_pause_req) && !atomic_load(&g_cancel_req);
        if (atomic_load(&g_cancel_req))
            hub_remove_tree(cache_dir);
        pthread_mutex_lock(&g_job_mtx);
        g_job.state = paused ? ONLINE_JOB_PAUSED : ONLINE_JOB_FAILED;
        snprintf(g_job.error, sizeof(g_job.error), "%s",
                 paused ? hub_tr("已暂停，可随时继续下载", "一時停止しました", "Paused; select again to resume")
                        : (tx.error[0] ? tx.error : "Download cancelled or failed"));
        g_finished_unread = true;
        pthread_mutex_unlock(&g_job_mtx);
    }

    online_manifest_free(&manifest);
    hub_exit_unlock();
    atomic_store(&g_busy, false);
    hub_notify_redraw();
    return NULL;
}

bool online_install_start(const char *slug, const char *display_title, HubEngine expected_engine)
{
    if (!slug || !*slug || atomic_exchange(&g_busy, true))
        return false;
    atomic_store(&g_pause_req, false);
    atomic_store(&g_cancel_req, false);
    g_expected_engine = expected_engine;

    pthread_mutex_lock(&g_job_mtx);
    memset(&g_job, 0, sizeof(g_job));
    g_job.state = ONLINE_JOB_RUNNING;
    snprintf(g_job.slug, sizeof(g_job.slug), "%s", slug);
    snprintf(g_job.title, sizeof(g_job.title), "%s", display_title ? display_title : slug);
    g_finished_unread = false;
    pthread_mutex_unlock(&g_job_mtx);

    pthread_t th;
    if (pthread_create(&th, NULL, install_worker, NULL) != 0) {
        atomic_store(&g_busy, false);
        return false;
    }
    pthread_detach(th);
    return true;
}

void online_install_pause(void)  { atomic_store(&g_pause_req, true); }
void online_install_cancel(void) { atomic_store(&g_cancel_req, true); }

void online_install_status(OnlineJobStatus *out)
{
    if (!out) return;
    pthread_mutex_lock(&g_job_mtx);
    *out = g_job;
    pthread_mutex_unlock(&g_job_mtx);
}

bool online_install_consume_finished(OnlineJobStatus *out)
{
    bool got = false;
    pthread_mutex_lock(&g_job_mtx);
    if (g_finished_unread && g_job.state != ONLINE_JOB_RUNNING) {
        if (out) *out = g_job;
        g_finished_unread = false;
        got = true;
    }
    pthread_mutex_unlock(&g_job_mtx);
    return got;
}
