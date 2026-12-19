#include "hub.h"
#include "platform.h"

#include <stdio.h>

enum {
    SET_LANGUAGE = 0,
    SET_THEME,
    SET_PALETTE,
    SET_ENCODING,
    SET_FILTER,
    SET_SORT,
    SET_TARGET_FPS,
    SET_VSYNC,
    SET_RESCAN,
    SET_STATIC_COUNT
};

static char g_lang_sub[64];
static char g_fps_sub[32];

static const char *sort_label(HubSort sort)
{
    switch (sort) {
    case HUB_SORT_ENGINE:  return hub_tr("按引擎", "エンジン順", "By Engine");
    case HUB_SORT_CATALOG: return hub_tr("按官方目录", "カタログ順", "By Catalog");
    default:               return hub_tr("按名称", "名前順", "By Name");
    }
}

static const char *fps_label(int target_fps)
{
    if (target_fps == 30 || target_fps == 60) {
        snprintf(g_fps_sub, sizeof(g_fps_sub), "%d FPS", target_fps);
        return g_fps_sub;
    }
    return hub_tr("自动", "自動", "Auto");
}

static int cycle_target_fps(int current, int delta)
{
    static const int options[3] = {0, 30, 60};
    int idx = 0;
    for (int i = 0; i < 3; ++i) {
        if (options[i] == current) {
            idx = i;
            break;
        }
    }
    idx = (idx + 3 + delta) % 3;
    return options[idx];
}

static size_t count_actions(HubApp *app)
{
    size_t n = 0;
    while (hub_action_entry(app, HUB_SETTING_ENTRY, NULL, n))
        ++n;
    return n;
}

static HubItem settings_item(const void *data, size_t index)
{
    HubApp *app = *(HubApp *const *)data;
    const HubSettings *cfg = hub_settings(app);
    switch (index) {
    case SET_LANGUAGE:
        if (cfg->language == HUB_LANG_AUTO) {
            snprintf(g_lang_sub, sizeof(g_lang_sub), "%s (%s)",
                     hub_language_name(HUB_LANG_AUTO), hub_language_name(hub_effective_language()));
            return (HubItem){hub_tr("界面语言", "表示言語", "Language"), g_lang_sub};
        }
        return (HubItem){hub_tr("界面语言", "表示言語", "Language"), hub_language_name(cfg->language)};
    case SET_THEME:
        return (HubItem){hub_tr("界面主题", "テーマ", "Theme"), hub_theme_name(cfg->theme)};
    case SET_PALETTE:
        return (HubItem){hub_tr("强调色板", "カラーパレット", "Accent Palette"), hub_palette_name(cfg->palette)};
    case SET_ENCODING:
        return (HubItem){hub_tr("默认文字编码", "既定の文字コード", "Default Encoding"),
                         hub_text_encoding_label(cfg->default_encoding)};
    case SET_FILTER:
        return (HubItem){hub_tr("游戏库筛选", "ライブラリ表示", "Library Filter"),
                         hub_filter_name(cfg->filter)};
    case SET_SORT:
        return (HubItem){hub_tr("游戏库排序", "並び順", "Library Sort"), sort_label(cfg->sort)};
    case SET_TARGET_FPS:
        return (HubItem){hub_tr("目标帧率 (Target FPS)", "目標フレームレート (FPS)", "Target FPS"),
                         fps_label(cfg->target_fps)};
    case SET_VSYNC:
        return (HubItem){hub_tr("垂直同步 (VSync)", "垂直同期 (VSync)", "VSync"),
                         hub_vsync_name(cfg->vsync_mode)};
    case SET_RESCAN:
        return (HubItem){hub_tr("重新扫描游戏库", "ライブラリを再スキャン", "Rescan Game Library"),
                         hub_storage_label()};
    default: {
        const HubActionEntry *e = hub_action_entry(app, HUB_SETTING_ENTRY, NULL, index - SET_STATIC_COUNT);
        return (HubItem){hub_action_label(e), NULL};
    }
    }
}

static void save_or_dialog(HubApp *app, const HubSettings *next)
{
    if (!hub_apply_settings(app, next)) {
        hub_dialog(app, hub_tr("无法保存设置", "設定を保存できません", "Could not save settings"),
                   hub_tr("请检查 SD 卡写入权限。", "SD カードの書き込み権限を確認してください。", "Check SD card write permissions."));
    }
}

static void draw(HubApp *app, size_t *focus, const HubGame *unused)
{
    (void)unused;
    size_t count = SET_STATIC_COUNT + count_actions(app);
    if (*focus >= count)
        *focus = 0;
    hub_heading(app, hub_tr("设置", "設定", "Settings"),
                hub_tr("全局设置  /  ELFHUB SWITCH", "全体設定  /  ELFHUB SWITCH", "GLOBAL  /  ELFHUB SWITCH"));
    hub_list(app, count, *focus, settings_item, &app);
    bool is_cycle = (*focus < SET_RESCAN);
    hub_hints_extra(app,
                    is_cycle ? hub_tr("切换", "切替", "Cycle") : hub_tr("打开", "開く", "Open"),
                    hub_tr("返回", "戻る", "Back"), NULL, NULL, count > 5);
}

static bool input(HubApp *app, size_t *focus, const HubGame *unused, HubInput event)
{
    (void)unused;
    size_t count = SET_STATIC_COUNT + count_actions(app);
    if (*focus < SET_RESCAN && (event == HUB_LEFT || event == HUB_RIGHT || event == HUB_CONFIRM)) {
        int delta = (event == HUB_LEFT) ? -1 : 1;
        HubSettings next = *hub_settings(app);
        switch (*focus) {
        case SET_LANGUAGE:
            next.language = (HubLanguage)(((int)next.language + HUB_LANG_COUNT + delta) % HUB_LANG_COUNT);
            break;
        case SET_THEME:
            next.theme = (HubTheme)(((int)next.theme + HUB_THEME_COUNT + delta) % HUB_THEME_COUNT);
            break;
        case SET_PALETTE:
            next.palette = (HubPalette)(((int)next.palette + HUB_PALETTE_COUNT + delta) % HUB_PALETTE_COUNT);
            break;
        case SET_ENCODING:
            next.default_encoding = (HubTextEncoding)(((int)next.default_encoding + HUB_ENCODING_COUNT + delta) % HUB_ENCODING_COUNT);
            break;
        case SET_FILTER:
            next.filter = (HubLibraryFilter)(((int)next.filter + HUB_FILTER_COUNT + delta) % HUB_FILTER_COUNT);
            break;
        case SET_SORT:
            next.sort = (HubSort)(((int)next.sort + HUB_SORT_COUNT + delta) % HUB_SORT_COUNT);
            break;
        case SET_TARGET_FPS:
            next.target_fps = cycle_target_fps(next.target_fps, delta);
            break;
        case SET_VSYNC:
            next.vsync_mode = (HubVsyncMode)(((int)next.vsync_mode + HUB_VSYNC_COUNT + delta) % HUB_VSYNC_COUNT);
            break;
        default:
            break;
        }
        save_or_dialog(app, &next);
        return true;
    }
    if (event != HUB_CONFIRM)
        return hub_move_focus(focus, count, 1, 5, event);

    if (*focus == SET_RESCAN) {
        hub_toast(app, hub_refresh_library(app)
            ? hub_tr("游戏库已刷新", "ライブラリを更新しました", "Library refreshed")
            : hub_tr("无法扫描游戏库", "ライブラリをスキャンできません", "Could not scan library"));
    } else if (*focus >= SET_STATIC_COUNT) {
        const HubActionEntry *entry = hub_action_entry(app, HUB_SETTING_ENTRY, NULL, *focus - SET_STATIC_COUNT);
        if (entry)
            hub_push(app, entry->screen_id, NULL);
    }
    return true;
}

bool hub_register_settings_screen(HubApp *app)
{
    static const HubScreen screen = {"settings", draw, input};
    return hub_register_screen(app, &screen);
}
