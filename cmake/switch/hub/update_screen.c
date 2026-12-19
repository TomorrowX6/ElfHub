#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include "update_screen.h"
#include "update_check.h"
#include "fs_util.h"
#include "local_import.h"
#include "online_download.h"
#include "platform.h"

#include <curl/curl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef enum {
    UPD_IDLE = 0,
    UPD_CHECKING,
    UPD_UP_TO_DATE,
    UPD_AVAILABLE,
    UPD_DOWNLOADING,
    UPD_READY_TO_SWAP,
    UPD_INSTALLED,
    UPD_ERROR
} UpdateState;

static const char *const k_update_nros[3] = {"ai5win.nro", "ai6win.nro", "ElfHub.nro"};

static pthread_mutex_t g_upd_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_upd_thread;
static bool g_upd_thread_active;
static bool g_upd_thread_joinable;
static bool g_upd_stop;
static bool g_upd_toast_pending;
static bool g_upd_install_mode;
static UpdateState g_upd_state;
static HubUpdateRelease g_upd_release;
static char g_upd_error[160];
static unsigned g_upd_permille;
static char g_upd_detail[160];
static char g_upd_staged_nros[3][HUB_PATH_SIZE];
static char g_upd_stage_dir[HUB_PATH_SIZE];
static char g_upd_zip_path[HUB_PATH_SIZE];
static HubLifecycleNode g_upd_life;

static bool upd_is_stopping(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&g_upd_mu);
    bool s = g_upd_stop;
    pthread_mutex_unlock(&g_upd_mu);
    return s;
}

static void on_upd_lifecycle(bool exiting, void *unused)
{
    (void)unused;
    if (exiting) {
        pthread_mutex_lock(&g_upd_mu);
        g_upd_stop = true;
        pthread_mutex_unlock(&g_upd_mu);
    }
}

static void reap_finished_thread(void)
{
    pthread_t th;
    bool need_join = false;
    pthread_mutex_lock(&g_upd_mu);
    if (!g_upd_thread_active && g_upd_thread_joinable) {
        th = g_upd_thread;
        g_upd_thread_joinable = false;
        need_join = true;
    }
    pthread_mutex_unlock(&g_upd_mu);
    if (need_join)
        (void)pthread_join(th, NULL);
}

static size_t upd_write_cb(const char *ptr, size_t size, size_t nmemb, void *userdata)
{
    if (upd_is_stopping(NULL))
        return 0;
    FILE *f = (FILE *)userdata;
    return fwrite(ptr, size, nmemb, f);
}

static int upd_xfer_cb(void *userdata, curl_off_t dltotal, curl_off_t dlnow,
                       curl_off_t ultotal, curl_off_t ulnow)
{
    (void)userdata;
    (void)ultotal;
    (void)ulnow;
    if (upd_is_stopping(NULL))
        return 1;
    unsigned pm = 0;
    if (dltotal > 0) {
        pm = (unsigned)((dlnow * 600) / dltotal);
        if (pm > 600) pm = 600;
    }
    bool changed = false;
    pthread_mutex_lock(&g_upd_mu);
    if (g_upd_permille != pm) {
        g_upd_permille = pm;
        changed = true;
    }
    pthread_mutex_unlock(&g_upd_mu);
    if (changed)
        hub_notify_redraw();
    return 0;
}

static bool upd_download_zip(const char *url, const char *dest, char err[160])
{
    if (!hub_https_ready() || !hub_socket_acquire()) {
        snprintf(err, 160, "Network unavailable");
        return false;
    }
    FILE *f = fopen(dest, "wb");
    if (!f) {
        hub_socket_release();
        snprintf(err, 160, "Cannot create update download file");
        return false;
    }
    CURL *curl = curl_easy_init();
    if (!curl) {
        fclose(f);
        hub_socket_release();
        snprintf(err, 160, "Failed to initialize HTTP client");
        return false;
    }
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "ElfHub-Switch/" ELFHUB_APP_VERSION);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 25L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, upd_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, f);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, upd_xfer_cb);
    hub_curl_apply_ca(curl);

    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);
    bool close_ok = (fclose(f) == 0);
    hub_socket_release();

    if (upd_is_stopping(NULL)) {
        (void)unlink(dest);
        snprintf(err, 160, "Update cancelled");
        return false;
    }
    if (res != CURLE_OK || !close_ok || code < 200 || code >= 300) {
        (void)unlink(dest);
        snprintf(err, 160, "Download failed (HTTP %ld, curl %d)", code, (int)res);
        return false;
    }
    return true;
}

static bool find_staged_nro(const char *stage, const char *name, char out[HUB_PATH_SIZE])
{
    char candidate[HUB_PATH_SIZE];
    if (hub_join(candidate, sizeof(candidate), stage, name)) {
        struct stat st;
        if (stat(candidate, &st) == 0 && S_ISREG(st.st_mode)) {
            snprintf(out, HUB_PATH_SIZE, "%s", candidate);
            return true;
        }
    }
    char sw_dir[HUB_PATH_SIZE];
    if (hub_join(sw_dir, sizeof(sw_dir), stage, "switch") &&
        hub_join(candidate, sizeof(candidate), sw_dir, name)) {
        struct stat st;
        if (stat(candidate, &st) == 0 && S_ISREG(st.st_mode)) {
            snprintf(out, HUB_PATH_SIZE, "%s", candidate);
            return true;
        }
    }
    return false;
}

static bool upd_extract_progress(void *unused, const char *detail, uint64_t done, uint64_t total)
{
    (void)unused;
    unsigned pm = 650;
    if (total > 0)
        pm = 650 + (unsigned)((done * 250) / total);
    if (pm > 900) pm = 900;
    bool notify = false;
    pthread_mutex_lock(&g_upd_mu);
    if (g_upd_permille != pm) {
        g_upd_permille = pm;
        notify = true;
    }
    if (detail)
        snprintf(g_upd_detail, sizeof(g_upd_detail), "%s", detail);
    pthread_mutex_unlock(&g_upd_mu);
    if (notify)
        hub_notify_redraw();
    return !upd_is_stopping(NULL);
}

static bool copy_nro_file(const char *src, const char *dst)
{
    FILE *in = fopen(src, "rb");
    if (!in)
        return false;
    FILE *out = fopen(dst, "wb");
    unsigned char *buf = out ? malloc(65536) : NULL;
    bool ok = out && buf;
    while (ok) {
        size_t n = fread(buf, 1, 65536, in);
        if (n > 0 && fwrite(buf, 1, n, out) != n)
            ok = false;
        if (n < 65536) {
            if (ferror(in))
                ok = false;
            break;
        }
    }
    free(buf);
    fclose(in);
    if (out && fclose(out) != 0)
        ok = false;
    if (!ok)
        (void)unlink(dst);
    return ok;
}

static bool install_one_nro(const char *src, const char *dst)
{
    if (rename(src, dst) == 0)
        return true;
    if (copy_nro_file(src, dst)) {
        (void)unlink(src);
        return true;
    }
    return false;
}

/* Executed on the main thread so ROMFS can be safely unmounted before replacing ElfHub.nro. */
static void perform_main_thread_nro_swap(void)
{
    char src_nros[3][HUB_PATH_SIZE];
    char stage_dir[HUB_PATH_SIZE];
    char zip_path[HUB_PATH_SIZE];
    pthread_mutex_lock(&g_upd_mu);
    if (g_upd_state != UPD_READY_TO_SWAP) {
        pthread_mutex_unlock(&g_upd_mu);
        return;
    }
    for (int i = 0; i < 3; ++i) {
        memcpy(src_nros[i], g_upd_staged_nros[i], sizeof(src_nros[i]));
        src_nros[i][sizeof(src_nros[i]) - 1] = '\0';
    }
    snprintf(stage_dir, sizeof(stage_dir), "%s", g_upd_stage_dir);
    snprintf(zip_path, sizeof(zip_path), "%s", g_upd_zip_path);
    pthread_mutex_unlock(&g_upd_mu);

    char dst[3][HUB_PATH_SIZE];
    char bak[3][HUB_PATH_SIZE];
    bool backed_up[3] = {false, false, false};
    bool installed[3] = {false, false, false};
    char err[160] = {0};

    for (int i = 0; i < 3; ++i) {
#ifdef __SWITCH__
        bool ok_dst = hub_nro_path(dst[i], k_update_nros[i]);
#else
        bool ok_dst = hub_join(dst[i], sizeof(dst[i]), hub_root(), k_update_nros[i]);
#endif
        int bn = ok_dst ? snprintf(bak[i], sizeof(bak[i]), "%s.bak", dst[i]) : -1;
        if (!ok_dst || bn <= 0 || (size_t)bn >= sizeof(bak[i])) {
            snprintf(err, sizeof(err), "Update destination path too long");
            goto fail_cleanup;
        }
    }

    hub_exit_lock();
    /* Unmount ROMFS cleanly on the main thread so Horizon releases ElfHub.nro before rename(). */
    bool was_mounted = hub_romfs_is_mounted();
    hub_romfs_unmount();

    /* Phase 1: Back up all 3 existing NROs to .nro.bak */
    bool ok = true;
    for (int i = 0; i < 3; ++i) {
        (void)unlink(bak[i]);
        struct stat st;
        if (stat(dst[i], &st) == 0 && S_ISREG(st.st_mode)) {
            if (rename(dst[i], bak[i]) != 0) {
                snprintf(err, sizeof(err), "Failed to back up %s", k_update_nros[i]);
                ok = false;
                break;
            }
            backed_up[i] = true;
        }
    }

    /* Phase 2: Move all 3 verified staged NROs into place */
    if (ok) {
        for (int i = 0; i < 3; ++i) {
            if (!install_one_nro(src_nros[i], dst[i])) {
                snprintf(err, sizeof(err), "Failed to install %s", k_update_nros[i]);
                ok = false;
                break;
            }
            installed[i] = true;
        }
    }

    if (!ok) {
        /* Roll ALL 3 NROs back so we never leave mixed-version binaries on the SD card. */
        for (int i = 0; i < 3; ++i) {
            if (installed[i])
                (void)unlink(dst[i]);
            if (backed_up[i])
                (void)rename(bak[i], dst[i]);
        }
        if (was_mounted)
            (void)hub_romfs_mount();
        hub_exit_unlock();
        goto fail_cleanup;
    }

    /* Success: delete backups and staging artifacts. Keep ROMFS unmounted until restart. */
    for (int i = 0; i < 3; ++i) {
        if (backed_up[i])
            (void)unlink(bak[i]);
    }
    hub_exit_unlock();

    (void)unlink(zip_path);
    (void)hub_remove_tree(stage_dir);

    pthread_mutex_lock(&g_upd_mu);
    g_upd_permille = 1000;
    g_upd_state = UPD_INSTALLED;
    g_upd_error[0] = '\0';
    pthread_mutex_unlock(&g_upd_mu);
    hub_notify_redraw();
    return;

fail_cleanup:
    (void)unlink(zip_path);
    (void)hub_remove_tree(stage_dir);
    pthread_mutex_lock(&g_upd_mu);
    g_upd_state = UPD_ERROR;
    snprintf(g_upd_error, sizeof(g_upd_error), "%s", err[0] ? err : "Failed to install update");
    pthread_mutex_unlock(&g_upd_mu);
    hub_notify_redraw();
}

static void run_install_worker(void)
{
    HubUpdateRelease rel;
    pthread_mutex_lock(&g_upd_mu);
    rel = g_upd_release;
    g_upd_state = UPD_DOWNLOADING;
    g_upd_permille = 0;
    snprintf(g_upd_detail, sizeof(g_upd_detail), "%s",
             hub_tr("正在下载更新包...", "更新パッケージをダウンロード中...", "Downloading update package..."));
    pthread_mutex_unlock(&g_upd_mu);
    hub_notify_redraw();

    char cache_dir[HUB_PATH_SIZE], zip_path[HUB_PATH_SIZE], stage_dir[HUB_PATH_SIZE];
    char err[160] = {0};
    if (!hub_join(cache_dir, sizeof(cache_dir), hub_root(), "cache/update") ||
        !hub_mkdir_p(cache_dir) ||
        !hub_join(zip_path, sizeof(zip_path), cache_dir, "ElfHub-Switch.zip.part") ||
        !hub_join(stage_dir, sizeof(stage_dir), cache_dir, "stage")) {
        snprintf(err, sizeof(err), "Failed to prepare update staging directory");
        goto fail;
    }

    if (!upd_download_zip(rel.download_url, zip_path, err))
        goto fail;

    if (rel.sha256[0]) {
        OnlineTransfer tx = {.stopping = upd_is_stopping};
        if (!online_verify_sha256(zip_path, rel.sha256, &tx)) {
            snprintf(err, sizeof(err), "%s", tx.error[0] ? tx.error : "SHA-256 mismatch");
            goto fail;
        }
    }

    (void)hub_remove_tree(stage_dir);
    if (!hub_mkdir_p(stage_dir)) {
        snprintf(err, sizeof(err), "Cannot create extraction directory");
        goto fail;
    }

    ImportCallbacks cb = {
        .progress = upd_extract_progress,
        .cancelled = upd_is_stopping,
    };
    if (!import_archive_extract(zip_path, stage_dir, &cb)) {
        snprintf(err, sizeof(err), upd_is_stopping(NULL) ? "Update cancelled" : "Failed to extract update ZIP");
        goto fail;
    }

    /* Validate all 3 NROs have valid NRO0 headers BEFORE handing off to main thread swap */
    char src_nros[3][HUB_PATH_SIZE];
    for (int i = 0; i < 3; ++i) {
        if (!find_staged_nro(stage_dir, k_update_nros[i], src_nros[i]) ||
            !hub_update_verify_nro_file(src_nros[i])) {
            snprintf(err, sizeof(err), "Invalid or missing %s (bad NRO0 header)", k_update_nros[i]);
            goto fail;
        }
    }

    if (upd_is_stopping(NULL)) {
        snprintf(err, sizeof(err), "Update cancelled");
        goto fail;
    }

    pthread_mutex_lock(&g_upd_mu);
    for (int i = 0; i < 3; ++i) {
        memcpy(g_upd_staged_nros[i], src_nros[i], sizeof(g_upd_staged_nros[i]));
        g_upd_staged_nros[i][sizeof(g_upd_staged_nros[i]) - 1] = '\0';
    }
    snprintf(g_upd_stage_dir, sizeof(g_upd_stage_dir), "%s", stage_dir);
    snprintf(g_upd_zip_path, sizeof(g_upd_zip_path), "%s", zip_path);
    g_upd_permille = 950;
    snprintf(g_upd_detail, sizeof(g_upd_detail), "%s",
             hub_tr("正在原子替换 NRO 文件...", "NRO を置換中...", "Atomically installing NROs..."));
    g_upd_state = UPD_READY_TO_SWAP;
    pthread_mutex_unlock(&g_upd_mu);
    hub_notify_redraw();
    return;

fail:
    (void)unlink(zip_path);
    (void)hub_remove_tree(stage_dir);
    pthread_mutex_lock(&g_upd_mu);
    g_upd_state = g_upd_stop ? UPD_IDLE : UPD_ERROR;
    snprintf(g_upd_error, sizeof(g_upd_error), "%s", err[0] ? err : "Update failed");
    pthread_mutex_unlock(&g_upd_mu);
    hub_notify_redraw();
}

static void run_check_worker(void)
{
    OnlineTransfer tx = {.stopping = upd_is_stopping};
    char *body = NULL;
    HubUpdateRelease rel;
    bool parsed = false;

    if (online_fetch_url_text(ELFHUB_UPDATE_GITHUB_API, 256 * 1024, &body, &tx)) {
        parsed = hub_update_parse_github_release(body, &rel);
        free(body);
        body = NULL;
    }
    if (!parsed && !upd_is_stopping(NULL)) {
        tx.error[0] = '\0';
        if (online_fetch_url_text(ELFHUB_UPDATE_MIRROR_URL, 64 * 1024, &body, &tx)) {
            parsed = hub_update_parse_switch_mirror(body, &rel);
            free(body);
            body = NULL;
        }
    }

    /* Resolve SHA-256 digest via SHA256SUMS.txt or mirror metadata if not already embedded. */
    if (parsed && rel.has_asset && !rel.sha256[0] && !upd_is_stopping(NULL)) {
        char sums_url[512] = {0};
        if (rel.checksums_url[0]) {
            snprintf(sums_url, sizeof(sums_url), "%s", rel.checksums_url);
        } else if (rel.tag[0]) {
            snprintf(sums_url, sizeof(sums_url),
                     "%s/download/%s/SHA256SUMS.txt", ELFHUB_UPDATE_RELEASES_URL, rel.tag);
        }
        if (sums_url[0]) {
            OnlineTransfer sum_tx = {.stopping = upd_is_stopping};
            char *sums_body = NULL;
            if (online_fetch_url_text(sums_url, 64 * 1024, &sums_body, &sum_tx)) {
                (void)hub_update_parse_sha256sums(sums_body, rel.asset_name, rel.sha256);
                free(sums_body);
            }
        }
        if (!rel.sha256[0] && !upd_is_stopping(NULL)) {
            OnlineTransfer mir_tx = {.stopping = upd_is_stopping};
            char *mir_body = NULL;
            if (online_fetch_url_text(ELFHUB_UPDATE_MIRROR_URL, 64 * 1024, &mir_body, &mir_tx)) {
                HubUpdateRelease mir;
                if (hub_update_parse_switch_mirror(mir_body, &mir) &&
                    hub_update_compare_semver(rel.version, mir.version) == 0 &&
                    mir.sha256[0]) {
                    snprintf(rel.sha256, sizeof(rel.sha256), "%s", mir.sha256);
                }
                free(mir_body);
            }
        }
    }

    pthread_mutex_lock(&g_upd_mu);
    if (g_upd_stop) {
        g_upd_state = UPD_IDLE;
    } else if (!parsed) {
        g_upd_state = UPD_ERROR;
        snprintf(g_upd_error, sizeof(g_upd_error), "%s",
                 tx.error[0] ? tx.error : "Could not check for updates");
    } else {
        g_upd_release = rel;
        if (hub_update_version_is_newer(ELFHUB_APP_VERSION, rel.version)) {
            g_upd_state = UPD_AVAILABLE;
            g_upd_toast_pending = true;
        } else {
            g_upd_state = UPD_UP_TO_DATE;
        }
    }
    pthread_mutex_unlock(&g_upd_mu);
    hub_notify_redraw();
}

static void *upd_thread_main(void *unused)
{
    (void)unused;
    hub_lifecycle_register(&g_upd_life, on_upd_lifecycle, NULL);
    if (g_upd_install_mode)
        run_install_worker();
    else
        run_check_worker();
    hub_lifecycle_unregister(&g_upd_life);
    pthread_mutex_lock(&g_upd_mu);
    g_upd_thread_active = false;
    pthread_mutex_unlock(&g_upd_mu);
    return NULL;
}

static bool launch_worker(bool install_mode)
{
    reap_finished_thread();
    pthread_mutex_lock(&g_upd_mu);
    if (g_upd_thread_active) {
        pthread_mutex_unlock(&g_upd_mu);
        return false;
    }
    g_upd_thread_active = true;
    if (g_upd_thread_joinable) {
        pthread_t old_th = g_upd_thread;
        g_upd_thread_joinable = false;
        pthread_mutex_unlock(&g_upd_mu);
        (void)pthread_join(old_th, NULL);
        pthread_mutex_lock(&g_upd_mu);
    }
    g_upd_stop = false;
    g_upd_install_mode = install_mode;
    g_upd_error[0] = '\0';
    if (!install_mode)
        g_upd_state = UPD_CHECKING;
    if (!hub_thread_create(&g_upd_thread, upd_thread_main, NULL)) {
        g_upd_thread_active = false;
        g_upd_state = UPD_ERROR;
        snprintf(g_upd_error, sizeof(g_upd_error), "Failed to start update worker");
        pthread_mutex_unlock(&g_upd_mu);
        return false;
    }
    g_upd_thread_joinable = true;
    pthread_mutex_unlock(&g_upd_mu);
    hub_notify_redraw();
    return true;
}

void hub_start_update_check(void)
{
    if (!hub_https_ready() || !hub_update_enabled(hub_root()))
        return;
    (void)launch_worker(false);
}

bool hub_update_worker_busy(void)
{
    pthread_mutex_lock(&g_upd_mu);
    bool busy = g_upd_thread_active || g_upd_state == UPD_READY_TO_SWAP;
    pthread_mutex_unlock(&g_upd_mu);
    return busy;
}

bool hub_update_install_busy(void)
{
    pthread_mutex_lock(&g_upd_mu);
    bool busy = (g_upd_thread_active && g_upd_install_mode) || g_upd_state == UPD_READY_TO_SWAP;
    pthread_mutex_unlock(&g_upd_mu);
    return busy;
}

void hub_poll_update_check(HubApp *app)
{
    reap_finished_thread();

    bool need_swap = false;
    bool notify = false;
    char ver[32] = {0};
    pthread_mutex_lock(&g_upd_mu);
    if (g_upd_state == UPD_READY_TO_SWAP && !g_upd_thread_active) {
        need_swap = true;
    } else if (g_upd_toast_pending && g_upd_state == UPD_AVAILABLE) {
        g_upd_toast_pending = false;
        notify = true;
        snprintf(ver, sizeof(ver), "%s", g_upd_release.version);
    }
    pthread_mutex_unlock(&g_upd_mu);

    if (need_swap) {
        perform_main_thread_nro_swap();
        return;
    }
    if (notify && app) {
        char msg[128];
        snprintf(msg, sizeof(msg), "%s v%s",
                 hub_tr("发现 ElfHub 新版本", "ElfHub の新バージョンがあります", "Update available: ElfHub"),
                 ver);
        hub_toast(app, msg);
    }
}

void hub_stop_update_check(void)
{
    pthread_mutex_lock(&g_upd_mu);
    g_upd_stop = true;
    pthread_mutex_unlock(&g_upd_mu);
}

void hub_update_cancel_and_join(void)
{
    pthread_t th;
    bool need_join = false;
    pthread_mutex_lock(&g_upd_mu);
    g_upd_stop = true;
    if (g_upd_thread_joinable) {
        th = g_upd_thread;
        g_upd_thread_joinable = false;
        need_join = true;
    }
    pthread_mutex_unlock(&g_upd_mu);
    if (need_join)
        (void)pthread_join(th, NULL);
}

/* ---------- UI Screen ---------- */

enum {
    UPD_ROW_CHECK = 0,
    UPD_ROW_INSTALL,
    UPD_ROW_AUTO,
    UPD_ROW_COUNT
};

static HubItem upd_item(const void *unused, size_t index)
{
    (void)unused;
    static char sub[160];
    static char asset_sub[128];
    pthread_mutex_lock(&g_upd_mu);
    UpdateState st = g_upd_state;
    HubUpdateRelease rel = g_upd_release;
    char err[160];
    snprintf(err, sizeof(err), "%s", g_upd_error);
    pthread_mutex_unlock(&g_upd_mu);

    if (index == UPD_ROW_CHECK) {
        if (st == UPD_CHECKING)
            snprintf(sub, sizeof(sub), "%s", hub_tr("正在检查...", "確認中...", "Checking..."));
        else if (st == UPD_AVAILABLE)
            snprintf(sub, sizeof(sub), "v%s -> v%s", ELFHUB_APP_VERSION, rel.version);
        else if (st == UPD_UP_TO_DATE)
            snprintf(sub, sizeof(sub), "%s (v%s)", hub_tr("已是最新版本", "最新です", "Up to date"), ELFHUB_APP_VERSION);
        else if (st == UPD_INSTALLED)
            snprintf(sub, sizeof(sub), "%s", hub_tr("已安装，请重启 ElfHub", "更新済み・再起動してください", "Installed — restart ElfHub"));
        else if (st == UPD_ERROR)
            snprintf(sub, sizeof(sub), "%s", err);
        else
            snprintf(sub, sizeof(sub), "v%s", ELFHUB_APP_VERSION);
        return (HubItem){hub_tr("立即检查更新", "今すぐ更新を確認", "Check for Updates Now"), sub};
    }
    if (index == UPD_ROW_INSTALL) {
        if (st == UPD_INSTALLED) {
            return (HubItem){hub_tr("立即重启 ElfHub", "ElfHub を再起動", "Restart ElfHub Now"),
                             hub_tr("加载新版本 ElfHub.nro", "新しい ElfHub.nro を起動", "Reload updated ElfHub.nro")};
        }
        if (st == UPD_AVAILABLE && rel.has_asset) {
            snprintf(asset_sub, sizeof(asset_sub), "%s", rel.asset_name);
            return (HubItem){
                hub_tr("下载并自动更新 (3 个 NRO)", "ダウンロードして更新 (3 NRO)", "Download & Install Update (3 NROs)"),
                asset_sub
            };
        }
        return (HubItem){
            hub_tr("下载并自动更新 (3 个 NRO)", "ダウンロードして更新 (3 NRO)", "Download & Install Update (3 NROs)"),
            hub_tr("检测到新版本后可用", "新バージョン検出後に利用可能", "Available when a newer release is found")
        };
    }
    bool auto_en = hub_update_enabled(hub_root());
    return (HubItem){
        hub_tr("启动时自动检查更新", "起動時に自動確認", "Auto-Check Updates on Startup"),
        auto_en ? hub_tr("已开启", "オン", "On") : hub_tr("已关闭", "オフ", "Off")
    };
}

static void draw_update(HubApp *app, size_t *focus, const HubGame *unused)
{
    (void)unused;
    if (*focus == (size_t)-1 || *focus >= UPD_ROW_COUNT)
        *focus = 0;

    pthread_mutex_lock(&g_upd_mu);
    UpdateState st = g_upd_state;
    unsigned pm = g_upd_permille;
    char detail[160];
    snprintf(detail, sizeof(detail), "%s", g_upd_detail);
    pthread_mutex_unlock(&g_upd_mu);

    hub_heading(app, hub_tr("检查更新", "アップデート確認", "Software Update"), "v" ELFHUB_APP_VERSION);
    if (st == UPD_DOWNLOADING || st == UPD_READY_TO_SWAP) {
        hub_progress_bar(app, 250, pm,
                         hub_tr("正在更新 ElfHub...", "ElfHub を更新中...", "Updating ElfHub..."),
                         detail);
        hub_hints(app, NULL, hub_tr("取消", "キャンセル", "Cancel"), NULL);
        return;
    }

    hub_list(app, UPD_ROW_COUNT, *focus, upd_item, NULL);
    hub_hints_extra(app, hub_tr("确定", "決定", "Select"), hub_tr("返回", "戻る", "Back"),
                    NULL, NULL, false);
}

static bool input_update(HubApp *app, size_t *focus, const HubGame *unused, HubInput event)
{
    (void)unused;
    pthread_mutex_lock(&g_upd_mu);
    UpdateState st = g_upd_state;
    bool has_asset = g_upd_release.has_asset;
    pthread_mutex_unlock(&g_upd_mu);

    if (st == UPD_DOWNLOADING || st == UPD_READY_TO_SWAP) {
        if (event == HUB_BACK) {
            hub_stop_update_check();
            hub_toast(app, hub_tr("正在取消更新...", "キャンセル中...", "Cancelling update..."));
        }
        return true;
    }
    if (event == HUB_BACK)
        return false;
    if (event != HUB_CONFIRM)
        return hub_move_focus(focus, UPD_ROW_COUNT, 1, 3, event);

    if (*focus == UPD_ROW_CHECK) {
        if (!hub_https_ready()) {
            hub_dialog(app, hub_tr("网络未就绪", "ネットワーク未準備", "Network Not Ready"),
                       hub_tr("libcurl 初始化失败，请检查网络连接。", "ネットワーク接続を確認してください。",
                              "HTTP client is not ready."));
            return true;
        }
        launch_worker(false);
        return true;
    }
    if (*focus == UPD_ROW_INSTALL) {
        if (st == UPD_INSTALLED) {
#ifdef __SWITCH__
            char elfhub_nro[HUB_PATH_SIZE];
            if (!hub_nro_path(elfhub_nro, "ElfHub.nro"))
                snprintf(elfhub_nro, sizeof(elfhub_nro), "%s", HUB_NRO);
            if (!envHasNextLoad()) {
                hub_dialog(app, hub_tr("无法自动重启", "自動再起動できません", "Cannot Restart Automatically"),
                           hub_tr("当前加载器不支持 envSetNextLoad，请手动退出并重新打开 ElfHub。",
                                  "このローダーは自動再起動に非対応です。手動で再起動してください。",
                                  "This loader does not support next-load. Please restart ElfHub manually."));
                return true;
            }
            if (R_FAILED(envSetNextLoad(elfhub_nro, elfhub_nro))) {
                hub_dialog(app, hub_tr("无法自动重启", "自動再起動できません", "Cannot Restart Automatically"),
                           hub_tr("加载器拒绝加载新 NRO，请手动重启 ElfHub。",
                                  "新しい NRO の起動に失敗しました。手動で再起動してください。",
                                  "Loader rejected next-load request. Please restart ElfHub manually."));
                return true;
            }
            hub_request_quit(app);
#else
            hub_toast(app, "Restart ElfHub to load the updated build.");
#endif
            return true;
        }
        if (st == UPD_AVAILABLE && has_asset) {
            launch_worker(true);
        } else {
            hub_toast(app, hub_tr("请先检查是否有新版本", "先に更新を確認してください", "Check for updates first"));
        }
        return true;
    }
    if (*focus == UPD_ROW_AUTO) {
        bool next = !hub_update_enabled(hub_root());
        hub_update_set_enabled(hub_root(), next);
        hub_toast(app, next
                  ? hub_tr("已开启启动自动检查更新", "自動更新確認をオンにしました", "Startup update check enabled")
                  : hub_tr("已关闭启动自动检查更新", "自動更新確認をオフにしました", "Startup update check disabled"));
        return true;
    }
    return true;
}

static const char *update_label(void)
{
    return hub_tr("检查更新与自更新", "アップデート確認", "Check for Updates");
}

void hub_register_update_check(HubApp *app)
{
    static const HubScreen screen = {"update.check", draw_update, input_update};
    static const HubActionEntry entry = {.screen_id = "update.check", .label_fn = update_label};
    hub_register_screen(app, &screen);
    hub_register_action(app, HUB_SETTING_ENTRY, &entry);
}
