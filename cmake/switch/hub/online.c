#include "hub.h"
#include "online_download.h"
#include "online_install.h"
#include "online_manifest.h"
#include "platform.h"

#include <ctype.h>
#include <stdio.h>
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

static char g_filter[65];
static size_t g_filtered[64];
static size_t g_filtered_count;
static char g_sub_bufs[8][96];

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
    g_filtered_count = 0;
    for (size_t i = 0; i < ONLINE_GAME_COUNT && g_filtered_count < 64; ++i) {
        const OnlineGame *g = &online_games[i];
        if (!g_filter[0] ||
            str_contains_ci(g->id, g_filter) ||
            str_contains_ci(g->title_zh, g_filter) ||
            str_contains_ci(g->title_ja, g_filter) ||
            str_contains_ci(g->title_en, g_filter)) {
            g_filtered[g_filtered_count++] = i;
        }
    }
}

static const char *game_title(const OnlineGame *g)
{
    return hub_tr(g->title_zh, g->title_ja, g->title_en);
}

static HubItem catalog_item(const void *unused, size_t index)
{
    (void)unused;
    const OnlineGame *g = &online_games[g_filtered[index]];
    char *sub = g_sub_bufs[index % 8];
    double gb = (double)g->size_bytes / (1024.0 * 1024.0 * 1024.0);
    if (gb >= 1.0)
        snprintf(sub, 96, "%s · %d · %.2f GB", hub_engines[g->engine].label, g->year, gb);
    else
        snprintf(sub, 96, "%s · %d · %.0f MB", hub_engines[g->engine].label, g->year,
                 (double)g->size_bytes / (1024.0 * 1024.0));
    return (HubItem){game_title(g), sub};
}

static bool catalog_art(const void *unused, size_t index, char key[HUB_PATH_SIZE])
{
    (void)unused;
    snprintf(key, HUB_PATH_SIZE, "%s", online_games[g_filtered[index]].id);
    return true;
}

static void draw(HubApp *app, size_t *focus, const HubGame *unused)
{
    (void)unused;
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

    char sub[128];
    if (g_filter[0])
        snprintf(sub, sizeof(sub), "%s: %s  (%zu)", hub_tr("筛选", "検索", "Filter"), g_filter, g_filtered_count);
    else
        snprintf(sub, sizeof(sub), "%s  ·  %zu %s", ONLINE_CDN_ROOT, g_filtered_count,
                 hub_tr("款可下载", "タイトル", "titles"));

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
                    NULL, g_filtered_count > 5);
}

static bool input(HubApp *app, size_t *focus, const HubGame *unused, HubInput event)
{
    (void)unused;
    if (!hub_online_access_enabled()) {
        if (event == HUB_CONFIRM) {
            if (hub_online_set_access_enabled(true))
                hub_toast(app, hub_tr("已启用在线目录", "オンラインカタログを有効化しました", "Online catalog enabled"));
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
        const OnlineGame *g = &online_games[g_filtered[*focus]];
        if (!online_install_start(g->id, game_title(g), g->engine)) {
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
