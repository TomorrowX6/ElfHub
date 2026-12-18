#include "hub.h"
#include "hub_json.h"
#include "online_download.h"
#include "online_install.h"
#include "online_manifest.h"
#include "platform.h"

#include <ctype.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct {
    const char *id;
    HubEngine engine;
    int year;
    const char *title_zh;
    const char *title_ja;
    const char *title_en;
    uint64_t size_bytes;
} OnlineGame;

#ifdef ELFHUB_HAS_CATALOG
#include "online_catalog.inc"
#else
static const OnlineGame online_games[] = {
    {"biniku", HUB_AI6WIN, 2008, "媚肉之香", "媚肉の香り", "Biniku", UINT64_C(2155179159)},
};
#endif

#define ONLINE_GAME_COUNT (sizeof(online_games) / sizeof(*online_games))

enum { LIVE_CATALOG_CAP = 128 };

typedef struct {
    char id[64];
    HubEngine engine;
    int year;
    char title_zh[192];
    char title_ja[192];
    char title_en[192];
    uint64_t size_bytes;
} LiveOnlineGame;

static pthread_mutex_t g_cat_mtx = PTHREAD_MUTEX_INITIALIZER;
static LiveOnlineGame g_live_games[LIVE_CATALOG_CAP];
static size_t g_live_count;
static bool g_live_inited;
static bool g_live_refreshed_once;
static bool g_live_from_cdn;
static pthread_t g_cat_thread;
static bool g_cat_joinable;
static atomic_bool g_cat_busy;
static atomic_bool g_cat_cancel;
static HubLifecycleNode g_cat_life;

static char g_filter[65];
static size_t g_filtered[LIVE_CATALOG_CAP];
static size_t g_filtered_count;
static char g_sub_bufs[8][96];

static void ensure_live_catalog_locked(void)
{
    if (g_live_inited)
        return;
    g_live_inited = true;
    g_live_count = 0;
    for (size_t i = 0; i < ONLINE_GAME_COUNT && g_live_count < LIVE_CATALOG_CAP; ++i) {
        LiveOnlineGame *dst = &g_live_games[g_live_count++];
        memset(dst, 0, sizeof(*dst));
        snprintf(dst->id, sizeof(dst->id), "%s", online_games[i].id);
        dst->engine = online_games[i].engine;
        dst->year = online_games[i].year;
        snprintf(dst->title_zh, sizeof(dst->title_zh), "%s", online_games[i].title_zh);
        snprintf(dst->title_ja, sizeof(dst->title_ja), "%s", online_games[i].title_ja);
        snprintf(dst->title_en, sizeof(dst->title_en), "%s", online_games[i].title_en);
        dst->size_bytes = online_games[i].size_bytes;
    }
}

size_t hub_online_catalog_count(void)
{
    pthread_mutex_lock(&g_cat_mtx);
    ensure_live_catalog_locked();
    size_t c = g_live_count;
    pthread_mutex_unlock(&g_cat_mtx);
    return c;
}

static void on_cat_lifecycle(bool exiting, void *unused)
{
    (void)unused;
    if (exiting)
        atomic_store(&g_cat_cancel, true);
}

static bool cat_stopping(void *unused)
{
    (void)unused;
    return atomic_load(&g_cat_cancel);
}

static void reap_cat_thread(void)
{
    pthread_t th;
    bool need_join = false;
    pthread_mutex_lock(&g_cat_mtx);
    if (!atomic_load(&g_cat_busy) && g_cat_joinable) {
        th = g_cat_thread;
        g_cat_joinable = false;
        need_join = true;
    }
    pthread_mutex_unlock(&g_cat_mtx);
    if (need_join)
        (void)pthread_join(th, NULL);
}

static bool valid_slug(const char *s)
{
    return s && *s && strlen(s) < 64 &&
           strspn(s, "abcdefghijklmnopqrstuvwxyz0123456789_-") == strlen(s);
}

static void upsert_live_entry(LiveOnlineGame *arr, size_t *count, const char *slug_hint, const HubJson *obj)
{
    if (!hub_json_is_object(obj))
        return;
    const char *raw_id = hub_json_get_string(obj, "gameId");
    if (!raw_id || !*raw_id)
        raw_id = hub_json_get_string(obj, "id");
    if (!raw_id || !*raw_id)
        raw_id = slug_hint;
    if (!raw_id || !*raw_id)
        return;
    char slug[64];
    size_t sl = strlen(raw_id);
    if (sl >= sizeof(slug))
        return;
    for (size_t i = 0; i < sl; ++i)
        slug[i] = (char)tolower((unsigned char)raw_id[i]);
    slug[sl] = '\0';
    if (!valid_slug(slug))
        return;

    uint64_t total_b = 0, base_b = 0;
    (void)hub_json_uint64(hub_json_get(obj, "totalBytes"), &total_b);
    (void)hub_json_uint64(hub_json_get(obj, "baseBytes"), &base_b);
    uint64_t sz = base_b > 0 ? base_b : total_b;
    const char *gname = hub_json_get_string(obj, "gameName");
    if (!gname || !*gname)
        gname = hub_json_get_string(obj, "title");

    for (size_t i = 0; i < *count; ++i) {
        if (!strcmp(arr[i].id, slug)) {
            if (sz > 0)
                arr[i].size_bytes = sz;
            return;
        }
    }
    if (*count >= LIVE_CATALOG_CAP)
        return;

    LiveOnlineGame *dst = &arr[(*count)++];
    memset(dst, 0, sizeof(*dst));
    snprintf(dst->id, sizeof(dst->id), "%s", slug);
    const ElfCatalogItem *cat = hub_catalog_find(slug);
    if (cat) {
        dst->engine = cat->engine;
        dst->year = cat->year;
        snprintf(dst->title_zh, sizeof(dst->title_zh), "%s", cat->title_zh);
        snprintf(dst->title_ja, sizeof(dst->title_ja), "%s", cat->title_ja);
        snprintf(dst->title_en, sizeof(dst->title_en), "%s", cat->title_en);
    } else {
        const char *eng_s = hub_json_get_string(obj, "engine");
        dst->engine = (eng_s && !strcasecmp(eng_s, "ai6win")) ? HUB_AI6WIN : HUB_AI5WIN;
        const char *fallback = (gname && *gname) ? gname : slug;
        snprintf(dst->title_zh, sizeof(dst->title_zh), "%s", fallback);
        snprintf(dst->title_ja, sizeof(dst->title_ja), "%s", fallback);
        snprintf(dst->title_en, sizeof(dst->title_en), "%s", fallback);
    }
    dst->size_bytes = sz;
}

static void *catalog_refresh_worker(void *unused)
{
    (void)unused;
    hub_lifecycle_register(&g_cat_life, on_cat_lifecycle, NULL);

    OnlineTransfer tx = {.stopping = cat_stopping};
    char *json = NULL;
    if (online_fetch_url_text(ONLINE_CDN_ROOT "/catalog.json", 512 * 1024, &json, &tx) && json) {
        HubJson *doc = hub_json_parse(json, 512 * 1024);
        free(json);
        if (doc && hub_json_is_object(doc)) {
            const HubJson *games = hub_json_get(doc, "games");
            if (hub_json_is_object(games) || hub_json_is_array(games)) {
                LiveOnlineGame *updated = calloc(LIVE_CATALOG_CAP, sizeof(*updated));
                if (updated) {
                    size_t ucount = 0;
                    pthread_mutex_lock(&g_cat_mtx);
                    ensure_live_catalog_locked();
                    memcpy(updated, g_live_games, g_live_count * sizeof(*updated));
                    ucount = g_live_count;
                    pthread_mutex_unlock(&g_cat_mtx);

                    size_t glen = hub_json_len(games);
                    if (hub_json_is_object(games)) {
                        for (size_t i = 0; i < glen; ++i)
                            upsert_live_entry(updated, &ucount, hub_json_key_at(games, i), hub_json_at(games, i));
                    } else {
                        for (size_t i = 0; i < glen; ++i)
                            upsert_live_entry(updated, &ucount, NULL, hub_json_at(games, i));
                    }

                    pthread_mutex_lock(&g_cat_mtx);
                    memcpy(g_live_games, updated, ucount * sizeof(*updated));
                    g_live_count = ucount;
                    g_live_from_cdn = true;
                    pthread_mutex_unlock(&g_cat_mtx);
                    free(updated);
                }
            }
        }
        hub_json_free(doc);
    } else {
        free(json);
    }

    hub_lifecycle_unregister(&g_cat_life);
    atomic_store(&g_cat_busy, false);
    hub_notify_redraw();
    return NULL;
}

static void start_catalog_refresh(void)
{
    if (!hub_https_ready() || !hub_online_access_enabled())
        return;
    reap_cat_thread();
    if (atomic_exchange(&g_cat_busy, true))
        return;
    atomic_store(&g_cat_cancel, false);
    pthread_mutex_lock(&g_cat_mtx);
    if (g_cat_joinable) {
        pthread_t old_th = g_cat_thread;
        g_cat_joinable = false;
        pthread_mutex_unlock(&g_cat_mtx);
        (void)pthread_join(old_th, NULL);
        pthread_mutex_lock(&g_cat_mtx);
    }
    ensure_live_catalog_locked();
    if (!hub_thread_create(&g_cat_thread, catalog_refresh_worker, NULL)) {
        pthread_mutex_unlock(&g_cat_mtx);
        atomic_store(&g_cat_busy, false);
        return;
    }
    g_cat_joinable = true;
    pthread_mutex_unlock(&g_cat_mtx);
}

void hub_online_catalog_cancel_and_join(void)
{
    atomic_store(&g_cat_cancel, true);
    pthread_t th;
    bool need_join = false;
    pthread_mutex_lock(&g_cat_mtx);
    if (g_cat_joinable) {
        th = g_cat_thread;
        g_cat_joinable = false;
        need_join = true;
    }
    pthread_mutex_unlock(&g_cat_mtx);
    if (need_join)
        (void)pthread_join(th, NULL);
}

static bool str_contains_ci(const char *hay, const char *needle)
{
    if (!needle || !*needle) return true;
    if (!hay) return false;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nl && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            ++i;
        if (i == nl) return true;
    }
    return false;
}

static void rebuild_filter(void)
{
    pthread_mutex_lock(&g_cat_mtx);
    ensure_live_catalog_locked();
    g_filtered_count = 0;
    for (size_t i = 0; i < g_live_count && g_filtered_count < LIVE_CATALOG_CAP; ++i) {
        const LiveOnlineGame *g = &g_live_games[i];
        if (!g_filter[0] ||
            str_contains_ci(g->id, g_filter) ||
            str_contains_ci(g->title_zh, g_filter) ||
            str_contains_ci(g->title_ja, g_filter) ||
            str_contains_ci(g->title_en, g_filter)) {
            g_filtered[g_filtered_count++] = i;
        }
    }
    pthread_mutex_unlock(&g_cat_mtx);
}

static const char *game_title(const LiveOnlineGame *g)
{
    return hub_tr(g->title_zh, g->title_ja, g->title_en);
}

static HubItem catalog_item(const void *unused, size_t index)
{
    (void)unused;
    static char title_bufs[8][192];
    LiveOnlineGame copy;
    pthread_mutex_lock(&g_cat_mtx);
    copy = g_live_games[g_filtered[index]];
    pthread_mutex_unlock(&g_cat_mtx);

    char *tbuf = title_bufs[index % 8];
    snprintf(tbuf, 192, "%s", game_title(&copy));
    char *sub = g_sub_bufs[index % 8];
    double gb = (double)copy.size_bytes / (1024.0 * 1024.0 * 1024.0);
    if (gb >= 1.0)
        snprintf(sub, 96, "%s · %d · %.2f GB", hub_engines[copy.engine].label, copy.year, gb);
    else if (copy.size_bytes > 0)
        snprintf(sub, 96, "%s · %d · %.0f MB", hub_engines[copy.engine].label, copy.year,
                 (double)copy.size_bytes / (1024.0 * 1024.0));
    else
        snprintf(sub, 96, "%s · %d", hub_engines[copy.engine].label, copy.year);
    return (HubItem){tbuf, sub};
}

static bool catalog_art(const void *unused, size_t index, char key[HUB_PATH_SIZE])
{
    (void)unused;
    pthread_mutex_lock(&g_cat_mtx);
    snprintf(key, HUB_PATH_SIZE, "%s", g_live_games[g_filtered[index]].id);
    pthread_mutex_unlock(&g_cat_mtx);
    return true;
}

static void draw(HubApp *app, size_t *focus, const HubGame *unused)
{
    (void)unused;
    reap_cat_thread();
    OnlineJobStatus finished;
    if (online_install_consume_finished(&finished)) {
        if (finished.state == ONLINE_JOB_DONE) {
            hub_refresh_library(app);
            hub_toast(app, hub_tr("在线安装完成！", "オンラインインストール完了！", "Online install complete!"));
        } else {
            hub_dialog(app, finished.state == ONLINE_JOB_PAUSED
                                ? hub_tr("下载已暂停", "ダウンロード一時停止", "Download Paused")
                                : hub_tr("下载未完成", "ダウンロード失敗", "Download Failed"),
                       finished.error);
        }
    }

    if (!hub_online_access_enabled()) {
        hub_heading(app, hub_tr("在线游戏目录 (elf.000.moe)", "オンラインカタログ (elf.000.moe)", "Online Catalog (elf.000.moe)"),
                    hub_tr("需手动开启网络访问", "オンライン機能を有効化してください", "Opt-in network access"));
        hub_link_card(app,
                      hub_tr("按 A 启用在线目录访问，支持断点续传、SHA-256 校验与一键安装全部 41+ 部 Elf 作品。",
                             "A を押してオンラインカタログを有効化します（レジューム・SHA-256 検証対応）。",
                             "Press A to enable online catalog downloads (HTTP Range resume & SHA-256 verified)."),
                      ONLINE_CDN_ROOT);
        hub_hints_extra(app, hub_tr("启用在线目录", "有効化", "Enable"),
                        hub_tr("返回", "戻る", "Back"), NULL, NULL, false);
        return;
    }

    if (!g_live_refreshed_once) {
        g_live_refreshed_once = true;
        start_catalog_refresh();
    }

    if (hub_online_worker_busy()) {
        OnlineJobStatus st;
        online_install_status(&st);
        hub_heading(app, hub_tr("正在下载并安装...", "ダウンロード中...", "Downloading & Installing..."), st.title);
        char detail[200];
        snprintf(detail, sizeof(detail), "%.1f / %.1f MB  ·  %s",
                 (double)st.done_bytes / (1024.0 * 1024.0),
                 (double)st.total_bytes / (1024.0 * 1024.0),
                 st.detail);
        hub_progress_bar(app, 280, st.permille, st.title, detail);
        hub_hints_extra(app, NULL, hub_tr("取消并清理", "キャンセル", "Cancel"),
                        hub_tr("暂停（保留进度）", "一時停止", "Pause"), NULL, false);
        return;
    }

    rebuild_filter();
    if (*focus >= g_filtered_count)
        *focus = 0;

    bool refreshing = atomic_load(&g_cat_busy);
    pthread_mutex_lock(&g_cat_mtx);
    bool live = g_live_from_cdn;
    pthread_mutex_unlock(&g_cat_mtx);

    char sub[160];
    if (g_filter[0]) {
        snprintf(sub, sizeof(sub), "%s: %s  (%zu)", hub_tr("筛选", "検索", "Filter"), g_filter, g_filtered_count);
    } else if (refreshing) {
        snprintf(sub, sizeof(sub), "%s  ·  %zu %s  ·  %s", ONLINE_CDN_ROOT, g_filtered_count,
                 hub_tr("款可下载", "タイトル", "titles"),
                 hub_tr("正在刷新目录...", "更新中...", "Refreshing..."));
    } else {
        snprintf(sub, sizeof(sub), "%s  ·  %zu %s%s", ONLINE_CDN_ROOT, g_filtered_count,
                 hub_tr("款可下载", "タイトル", "titles"),
                 live ? hub_tr(" · 已同步", " · 最新", " · Live") : "");
    }

    hub_heading(app, hub_tr("在线下载目录", "オンラインダウンロード", "Online Catalog"), sub);
    if (g_filtered_count == 0) {
        hub_empty(app, hub_tr("没有匹配的作品", "該当なし", "No matching titles"),
                  hub_tr("按 B 清空搜索关键词。", "B で検索をクリアします。", "Press B to clear filter."));
    } else {
        hub_list_art(app, g_filtered_count, *focus, catalog_item, catalog_art, NULL);
    }
    hub_hints_extra(app,
                    hub_tr("下载 / 续传", "ダウンロード", "Download"),
                    g_filter[0] ? hub_tr("清空筛选", "クリア", "Clear") : hub_tr("返回", "戻る", "Back"),
                    hub_tr("搜索", "検索", "Search"),
                    hub_tr("刷新目录", "更新", "Refresh"),
                    g_filtered_count > 5);
}

static bool input(HubApp *app, size_t *focus, const HubGame *unused, HubInput event)
{
    (void)unused;
    if (!hub_online_access_enabled()) {
        if (event == HUB_CONFIRM) {
            if (hub_online_set_access_enabled(true)) {
                g_live_refreshed_once = false;
                hub_toast(app, hub_tr("已启用在线目录", "オンラインカタログを有効化しました", "Online catalog enabled"));
            }
            return true;
        }
        return false;
    }
    if (hub_online_worker_busy()) {
        if (event == HUB_ACTION) {
            online_install_pause();
            hub_toast(app, hub_tr("正在暂停...", "一時停止中...", "Pausing..."));
        } else if (event == HUB_BACK) {
            online_install_cancel();
            hub_toast(app, hub_tr("正在取消...", "キャンセル中...", "Cancelling..."));
        }
        return true;
    }
    if (event == HUB_SECONDARY) {
        start_catalog_refresh();
        hub_toast(app, hub_tr("正在从服务器刷新在线目录...", "カタログを更新中...", "Refreshing live catalog..."));
        return true;
    }
    if (event == HUB_ACTION) {
        char buf[65] = {0};
        if (hub_text_prompt(app, hub_tr("搜索在线作品", "オンライン検索", "Search Online Catalog"),
                            "", g_filter, false, buf, sizeof(buf))) {
            snprintf(g_filter, sizeof(g_filter), "%s", buf);
            *focus = 0;
        }
        return true;
    }
    if (event == HUB_BACK && g_filter[0]) {
        g_filter[0] = '\0';
        *focus = 0;
        return true;
    }
    rebuild_filter();
    if (event != HUB_CONFIRM)
        return hub_move_focus(focus, g_filtered_count, 1, 5, event);
    if (*focus < g_filtered_count) {
        LiveOnlineGame copy;
        pthread_mutex_lock(&g_cat_mtx);
        copy = g_live_games[g_filtered[*focus]];
        pthread_mutex_unlock(&g_cat_mtx);
        if (!online_install_start(copy.id, game_title(&copy), copy.engine)) {
            hub_dialog(app, hub_tr("无法开始下载", "ダウンロード開始失敗", "Download Failed"),
                       hub_tr("已有下载任务正在运行。", "別のダウンロードが進行中です。", "Another download is already active."));
        }
    }
    return true;
}

void hub_register_online(HubApp *app)
{
    static const HubScreen screen = {"online.catalog", draw, input};
    hub_register_screen(app, &screen);
}
