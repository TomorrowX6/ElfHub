#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include "support_ui.h"
#include "fs_util.h"
#include "support_files.h"
#include "support_text.h"
#include "platform.h"
#include "../switch_crash.h"

#include <stdio.h>
#include <string.h>

#ifndef ELFHUB_APP_VERSION
#define ELFHUB_APP_VERSION "1.1.27"
#endif
#ifndef ELFHUB_GIT_COMMIT
#define ELFHUB_GIT_COMMIT "dev"
#endif
#ifndef ELFHUB_GIT_TIMESTAMP
#define ELFHUB_GIT_TIMESTAMP "unknown"
#endif

#define ELFHUB_GITHUB_URL "https://github.com/TomorrowX6/ElfHub"

/* ---------- Logs & Diagnostics Screen ---------- */

static HubTextDoc g_log_doc;
static bool g_log_loaded;
static int g_log_tab; /* 0 = errors.log, 1 = crash.log */

static void reload_log_doc(void)
{
    hub_text_doc_free(&g_log_doc);
    char path[HUB_PATH_SIZE];
    const char *file = (g_log_tab == 0) ? "errors.log" : "crash.log";
    if (hub_join(path, sizeof(path), hub_root(), file))
        hub_text_doc_load_file(path, 128 * 1024, &g_log_doc);
    g_log_loaded = true;
}

static void draw_logs(HubApp *app, size_t *focus, const HubGame *unused)
{
    (void)unused;
    if (*focus == (size_t)-1 || !g_log_loaded) {
        *focus = 0;
        reload_log_doc();
    }
    char sub[128];
    const char *fname = (g_log_tab == 0) ? "errors.log" : "crash.log";
#ifndef ELFHUB_LINUX
    const char *ram_mode = elfhub_switch_is_full_application()
        ? hub_tr("完整内存模式", "フルメモリ", "Full RAM")
        : hub_tr("Applet 低内存模式", "Applet モード", "Applet Mode");
#else
    const char *ram_mode = "Linux Host";
#endif
    snprintf(sub, sizeof(sub), "%s  |  %s", fname, ram_mode);
    hub_heading(app, hub_tr("日志与诊断", "ログと診断", "Logs & Diagnostics"), sub);

    if (g_log_doc.count == 0) {
        hub_empty(app,
                  (g_log_tab == 0)
                      ? hub_tr("暂无错误日志", "エラーログはありません", "No error logs recorded")
                      : hub_tr("暂无崩溃转储", "クラッシュログはありません", "No crash dumps recorded"),
                  hub_tr("按 Y 切换 errors.log / crash.log",
                         "Y で errors.log / crash.log を切替",
                         "Press Y to switch between errors.log and crash.log"));
    } else {
        if (*focus >= g_log_doc.count)
            *focus = g_log_doc.count - 1;
        hub_text_lines(app, (const char *const *)g_log_doc.lines, g_log_doc.count, *focus);
    }

    hub_hints_extra(app,
                    hub_tr("刷新", "更新", "Refresh"),
                    hub_tr("返回", "戻る", "Back"),
                    hub_tr("清空日志", "ログ削除", "Clear Logs"),
                    hub_tr("切换日志", "ログ切替", "Switch Log"),
                    true);
}

static bool input_logs(HubApp *app, size_t *focus, const HubGame *unused, HubInput event)
{
    (void)unused;
    if (event == HUB_BACK) {
        hub_text_doc_free(&g_log_doc);
        g_log_loaded = false;
        return false;
    }
    if (event == HUB_CONFIRM) {
        reload_log_doc();
        *focus = 0;
        hub_toast(app, hub_tr("已刷新日志", "ログを再読込しました", "Log reloaded"));
        return true;
    }
    if (event == HUB_SECONDARY) {
        g_log_tab = 1 - g_log_tab;
        *focus = 0;
        reload_log_doc();
        return true;
    }
    if (event == HUB_ACTION) {
        hub_support_clear_logs(hub_root());
        reload_log_doc();
        *focus = 0;
        hub_toast(app, hub_tr("已清空错误与崩溃日志", "ログを削除しました", "Cleared error and crash logs"));
        return true;
    }
    if (g_log_doc.count == 0)
        return true;
    return hub_move_focus(focus, g_log_doc.count, 1, 14, event);
}

/* ---------- About & OSS Licenses Screen ---------- */

typedef struct {
    const char *title_zh;
    const char *title_ja;
    const char *title_en;
    const char *subtitle;
    const char *asset_rel;
} LicenseDocEntry;

static const LicenseDocEntry g_licenses[] = {
    {
        "ElfHub 开源许可说明",
        "ElfHub ライセンス情報",
        "ElfHub & AI6WIN Notice",
        "ElfHub Switch Multi-NRO Port",
        "support/elfhub-notice.txt",
    },
    {
        "AI5WIN (ai5-sdl2)",
        "AI5WIN (ai5-sdl2)",
        "AI5WIN Engine (ai5-sdl2)",
        "GPL-2.0 License",
        "support/ai5-sdl2.txt",
    },
    {
        "Kosugi 日文字体",
        "Kosugi フォント",
        "Kosugi Font",
        "Apache-2.0 License",
        "support/kosugi-font.txt",
    },
    {
        "DotGothic16 点阵字体",
        "DotGothic16 フォント",
        "DotGothic16 Font",
        "SIL OFL-1.1 License",
        "support/dotgothic16-font.txt",
    },
    {
        "第三方开源组件声明",
        "サードパーティ製コンポーネント",
        "Third-Party Libraries (SDL2, FreeType, libcurl, libarchive, libnx)",
        "MIT / BSD / Zlib / FreeType / ISC",
        "support/third-party.txt",
    },
};

enum {
    ABOUT_VERSION = 0,
    ABOUT_GITHUB,
    ABOUT_LICENSE_BASE
};

static size_t about_row_count(void)
{
    return ABOUT_LICENSE_BASE + sizeof(g_licenses) / sizeof(g_licenses[0]);
}

static HubTextDoc g_lic_doc;
static char g_lic_title[128];

static HubItem about_item(const void *unused, size_t index)
{
    (void)unused;
    static char ver_sub[128];
    if (index == ABOUT_VERSION) {
        snprintf(ver_sub, sizeof(ver_sub), "v%s  (%s, %s)",
                 ELFHUB_APP_VERSION, ELFHUB_GIT_COMMIT, ELFHUB_GIT_TIMESTAMP);
        return (HubItem){hub_tr("ElfHub 版本", "ElfHub バージョン", "ElfHub Version"), ver_sub};
    }
    if (index == ABOUT_GITHUB) {
        return (HubItem){hub_tr("项目主页 (GitHub)", "プロジェクトページ (GitHub)", "Project Repository (GitHub)"),
                         ELFHUB_GITHUB_URL};
    }
    const LicenseDocEntry *e = &g_licenses[index - ABOUT_LICENSE_BASE];
    return (HubItem){hub_tr(e->title_zh, e->title_ja, e->title_en), e->subtitle};
}

static void draw_about(HubApp *app, size_t *focus, const HubGame *unused)
{
    (void)unused;
    size_t count = about_row_count();
    if (*focus == (size_t)-1 || *focus >= count)
        *focus = 0;
    hub_heading(app,
                hub_tr("关于与开源许可", "このアプリとライセンス", "About & Open-Source Licenses"),
                hub_platform_name());
    hub_list(app, count, *focus, about_item, NULL);
    hub_hints_extra(app,
                    (*focus == ABOUT_GITHUB) ? hub_tr("打开网页", "開く", "Open")
                    : (*focus >= ABOUT_LICENSE_BASE) ? hub_tr("查看许可", "表示", "View")
                    : NULL,
                    hub_tr("返回", "戻る", "Back"), NULL, NULL, true);
}

static bool input_about(HubApp *app, size_t *focus, const HubGame *unused, HubInput event)
{
    (void)unused;
    size_t count = about_row_count();
    if (event == HUB_BACK)
        return false;
    if (event != HUB_CONFIRM)
        return hub_move_focus(focus, count, 1, 5, event);
    if (*focus == ABOUT_GITHUB) {
        if (!hub_open_url(ELFHUB_GITHUB_URL)) {
            hub_dialog(app, "GitHub", ELFHUB_GITHUB_URL);
        }
        return true;
    }
    if (*focus >= ABOUT_LICENSE_BASE) {
        const LicenseDocEntry *e = &g_licenses[*focus - ABOUT_LICENSE_BASE];
        hub_text_doc_free(&g_lic_doc);
        snprintf(g_lic_title, sizeof(g_lic_title), "%s", hub_tr(e->title_zh, e->title_ja, e->title_en));
        char path[HUB_PATH_SIZE];
        if (!hub_asset_path(path, e->asset_rel) || !hub_text_doc_load_file(path, 256 * 1024, &g_lic_doc)) {
            hub_text_doc_from_string("License text is bundled with the ElfHub release package.\n"
                                     "See https://github.com/TomorrowX6/ElfHub for full notices.\n",
                                     &g_lic_doc);
        }
        hub_push(app, "support.license", NULL);
        return true;
    }
    return true;
}

static void draw_license(HubApp *app, size_t *focus, const HubGame *unused)
{
    (void)unused;
    if (*focus == (size_t)-1)
        *focus = 0;
    hub_heading(app, g_lic_title[0] ? g_lic_title : "License", "ROMFS");
    if (g_lic_doc.count == 0) {
        hub_empty(app, hub_tr("许可文件为空", "ライセンスが空です", "Empty document"), "");
    } else {
        if (*focus >= g_lic_doc.count)
            *focus = g_lic_doc.count - 1;
        hub_text_lines(app, (const char *const *)g_lic_doc.lines, g_lic_doc.count, *focus);
    }
    hub_hints_extra(app, NULL, hub_tr("返回", "戻る", "Back"), NULL, NULL, true);
}

static bool input_license(HubApp *app, size_t *focus, const HubGame *unused, HubInput event)
{
    (void)app;
    (void)unused;
    if (event == HUB_BACK) {
        hub_text_doc_free(&g_lic_doc);
        return false;
    }
    if (g_lic_doc.count == 0)
        return true;
    return hub_move_focus(focus, g_lic_doc.count, 1, 14, event);
}

static const char *logs_label(void)
{
    return hub_tr("错误与崩溃日志", "ログと診断", "Logs & Diagnostics");
}

static const char *about_label(void)
{
    return hub_tr("关于 ElfHub 与开源许可", "ElfHub について・ライセンス", "About & Open-Source Licenses");
}

void hub_register_support(HubApp *app)
{
    hub_register_support_storage(app);

    static const HubScreen logs_screen = {"support.logs", draw_logs, input_logs};
    static const HubScreen about_screen = {"support.about", draw_about, input_about};
    static const HubScreen lic_screen = {"support.license", draw_license, input_license};
    static const HubActionEntry logs_entry = {.screen_id = "support.logs", .label_fn = logs_label};
    static const HubActionEntry about_entry = {.screen_id = "support.about", .label_fn = about_label};

    hub_register_screen(app, &logs_screen);
    hub_register_screen(app, &about_screen);
    hub_register_screen(app, &lic_screen);
    hub_register_action(app, HUB_SETTING_ENTRY, &logs_entry);
    hub_register_action(app, HUB_SETTING_ENTRY, &about_entry);
}
