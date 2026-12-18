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
static pthread_t g_job_thread;
static bool g_job_joinable;
static OnlineJobStatus g_job;
static HubEngine g_expected_engine;
static atomic_bool g_busy;
static atomic_bool g_pause_req;
static atomic_bool g_cancel_req;
static bool g_finished_unread;
static HubLifecycleNode g_online_life;

bool hub_online_worker_busy(void)
{
    return atomic_load(&g_busy);
}

static void on_online_lifecycle(bool exiting, void *unused)
{
    (void)unused;
    if (exiting)
        atomic_store(&g_cancel_req, true);
    else
        atomic_store(&g_pause_req, true);
}

static void reap_finished_thread(void)
{
    pthread_t th;
    bool need_join = false;
    pthread_mutex_lock(&g_job_mtx);
    if (!atomic_load(&g_busy) && g_job_joinable) {
        th = g_job_thread;
        g_job_joinable = false;
        need_join = true;
    }
    pthread_mutex_unlock(&g_job_mtx);
    if (need_join)
        (void)pthread_join(th, NULL);
}

typedef struct {
    uint64_t base_done;
    uint64_t total_bytes;
    const char *cur_file;
    uint64_t last_redraw_ns;
    unsigned last_permille;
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
    unsigned pm = p->total_bytes > 0 ? (unsigned)((done * 1000u) / p->total_bytes) : 0u;
    uint64_t now = hub_monotonic_ns();
    bool should_notify = (pm != p->last_permille) || (now - p->last_redraw_ns >= UINT64_C(66000000));
    if (!should_notify)
        return;
    p->last_permille = pm;
    p->last_redraw_ns = now;
    pthread_mutex_lock(&g_job_mtx);
    g_job.done_bytes = done;
    g_job.total_bytes = p->total_bytes;
    g_job.permille = pm;
    snprintf(g_job.detail, sizeof(g_job.detail), "%s", p->cur_file ? p->cur_file : "");
    pthread_mutex_unlock(&g_job_mtx);
    hub_notify_redraw();
}

static bool extract_progress_cb(void *ctx, const char *detail, uint64_t done, uint64_t total)
{
    (void)done;
    (void)total;
    DlProgressCtx *p = ctx;
    if (dl_stopping(NULL))
        return false;
    uint64_t now = hub_monotonic_ns();
    if (now - p->last_redraw_ns >= UINT64_C(66000000)) {
        p->last_redraw_ns = now;
        pthread_mutex_lock(&g_job_mtx);
        if (detail && *detail)
            snprintf(g_job.detail, sizeof(g_job.detail), "%s", detail);
        pthread_mutex_unlock(&g_job_mtx);
        hub_notify_redraw();
    }
    return !dl_stopping(NULL);
}

static void set_job_phase(const char *detail)
{
    pthread_mutex_lock(&g_job_mtx);
    snprintf(g_job.detail, sizeof(g_job.detail), "%s", detail ? detail : "");
    pthread_mutex_unlock(&g_job_mtx);
    hub_notify_redraw();
}

static bool bundle_done_matches(const char *done_path, const char expected_sha[ONLINE_SHA_SIZE])
{
    FILE *fp = fopen(done_path, "rb");
    if (!fp)
        return false;
    char buf[ONLINE_SHA_SIZE] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[n] = '\0';
    buf[strcspn(buf, "\r\n")] = '\0';
    return strcmp(buf, expected_sha) == 0;
}

static void *install_worker(void *arg)
{
    (void)arg;
    char slug[64];
    HubEngine expected = g_expected_engine;
    pthread_mutex_lock(&g_job_mtx);
    snprintf(slug, sizeof(slug), "%s", g_job.slug);
    pthread_mutex_unlock(&g_job_mtx);

    hub_lifecycle_register(&g_online_life, on_online_lifecycle, NULL);
    hub_exit_lock();
    OnlineManifest manifest = {0};
    OnlineTransfer tx = {.stopping = dl_stopping, .report = dl_report};

    set_job_phase(hub_tr("正在获取在线清单...", "マニフェスト取得中...", "Fetching manifest..."));
    if (!online_fetch_manifest(slug, &manifest, &tx)) {
        bool paused = atomic_load(&g_pause_req) && !atomic_load(&g_cancel_req);
        pthread_mutex_lock(&g_job_mtx);
        g_job.state = paused ? ONLINE_JOB_PAUSED : ONLINE_JOB_FAILED;
        snprintf(g_job.error, sizeof(g_job.error), "%s", tx.error[0] ? tx.error : "Manifest fetch failed");
        g_finished_unread = true;
        pthread_mutex_unlock(&g_job_mtx);
        hub_exit_unlock();
        hub_lifecycle_unregister(&g_online_life);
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
        hub_lifecycle_unregister(&g_online_life);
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
        char done_marker[HUB_PATH_SIZE] = {0};
        bool dst_ok;
        if (e->extract) {
            char bname[64], dname[64];
            snprintf(bname, sizeof(bname), ".bundle-%zu.zip", i);
            snprintf(dname, sizeof(dname), ".bundle-%zu.done", i);
            dst_ok = hub_join(dst, sizeof(dst), cache_dir, bname) &&
                     hub_join(done_marker, sizeof(done_marker), cache_dir, dname);
            if (dst_ok && bundle_done_matches(done_marker, e->sha256)) {
                completed += e->size;
                continue;
            }
        } else {
            dst_ok = hub_join(dst, sizeof(dst), stage_dir, e->path);
        }
        if (!dst_ok) {
            snprintf(tx.error, sizeof(tx.error), "Target path too long");
            ok = false;
            break;
        }

        DlProgressCtx pctx = {
            .base_done = completed,
            .total_bytes = total_base,
            .cur_file = e->path,
            .last_redraw_ns = 0,
            .last_permille = (unsigned)-1,
        };
        tx.context = &pctx;
        if (!online_fetch_verified_to(slug, e, dst, &tx)) {
            ok = false;
            break;
        }
        if (e->extract) {
            set_job_phase(hub_tr("正在解压资源包...", "アーカイブを展開中...", "Extracting bundle..."));
            ImportCallbacks ecb = {
                .progress = extract_progress_cb,
                .cancelled = dl_stopping,
                .ctx = &pctx,
            };
            if (!import_archive_extract(dst, stage_dir, &ecb)) {
                snprintf(tx.error, sizeof(tx.error),
                         dl_stopping(NULL) ? "Paused or cancelled" : "Failed to extract %s", e->path);
                ok = false;
                break;
            }
            /* Mark bundle extracted instead of prematurely unlinking before commit. */
            (void)hub_atomic_write_file(done_marker, e->sha256, strlen(e->sha256));
        }
        completed += e->size;
    }

    if (ok) {
        set_job_phase(hub_tr("正在写入游戏目录...", "インストールを完了中...", "Finalizing installation..."));
        /* Prefer the catalog's known engine unless explicit engine markers contradict it. */
        HubEngine target_engine = expected;
        HubEngine other = (expected == HUB_AI6WIN) ? HUB_AI5WIN : HUB_AI6WIN;
        if (!hub_has_explicit_engine_files(stage_dir, expected) &&
            hub_has_explicit_engine_files(stage_dir, other)) {
            target_engine = other;
        }

        char marker[HUB_PATH_SIZE];
        if ((size_t)snprintf(marker, sizeof(marker), "%s/%s", stage_dir, ONLINE_MARKER) < sizeof(marker))
            (void)hub_atomic_write_file(marker, slug, strlen(slug));

        HubInstallTx itx;
        if (hub_install_begin(&itx, hub_root(), target_engine, slug)) {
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
    hub_lifecycle_unregister(&g_online_life);
    atomic_store(&g_busy, false);
    hub_notify_redraw();
    return NULL;
}

bool online_install_start(const char *slug, const char *display_title, HubEngine expected_engine)
{
    if (!slug || !*slug)
        return false;
    reap_finished_thread();
    if (atomic_exchange(&g_busy, true))
        return false;
    atomic_store(&g_pause_req, false);
    atomic_store(&g_cancel_req, false);

    pthread_mutex_lock(&g_job_mtx);
    if (g_job_joinable) {
        pthread_t old_th = g_job_thread;
        g_job_joinable = false;
        pthread_mutex_unlock(&g_job_mtx);
        (void)pthread_join(old_th, NULL);
        pthread_mutex_lock(&g_job_mtx);
    }
    g_expected_engine = expected_engine;
    memset(&g_job, 0, sizeof(g_job));
    g_job.state = ONLINE_JOB_RUNNING;
    snprintf(g_job.slug, sizeof(g_job.slug), "%s", slug);
    snprintf(g_job.title, sizeof(g_job.title), "%s", display_title ? display_title : slug);
    g_finished_unread = false;
    if (!hub_thread_create(&g_job_thread, install_worker, NULL)) {
        g_job.state = ONLINE_JOB_IDLE;
        pthread_mutex_unlock(&g_job_mtx);
        atomic_store(&g_busy, false);
        return false;
    }
    g_job_joinable = true;
    pthread_mutex_unlock(&g_job_mtx);
    return true;
}

void online_install_pause(void)  { atomic_store(&g_pause_req, true); }
void online_install_cancel(void) { atomic_store(&g_cancel_req, true); }

void online_install_cancel_and_join(void)
{
    atomic_store(&g_cancel_req, true);
    pthread_t th;
    bool need_join = false;
    pthread_mutex_lock(&g_job_mtx);
    if (g_job_joinable) {
        th = g_job_thread;
        g_job_joinable = false;
        need_join = true;
    }
    pthread_mutex_unlock(&g_job_mtx);
    if (need_join)
        (void)pthread_join(th, NULL);
}

void online_install_status(OnlineJobStatus *out)
{
    if (!out) return;
    pthread_mutex_lock(&g_job_mtx);
    *out = g_job;
    pthread_mutex_unlock(&g_job_mtx);
}

bool online_install_consume_finished(OnlineJobStatus *out)
{
    reap_finished_thread();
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
