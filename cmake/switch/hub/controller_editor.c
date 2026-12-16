#include "hub.h"
#include "controller_profile.h"
#include "platform.h"

#include <stdio.h>
#include <string.h>

enum {
    CE_TOUCH = 0,
    CE_DEADZONE,
    CE_SENSITIVITY,
    CE_FIRST_BUTTON,
    CE_RESET = CE_FIRST_BUTTON + CP_BUTTONS,
    CE_ROW_COUNT
};

static ControllerProfile g_prof;
static ControllerProfileScope g_scope;
static bool g_loaded;
static char g_val_bufs[4][48];

static void load_prof(const HubGame *game)
{
    g_scope = controller_profile_load(hub_root(), game, &g_prof);
    g_loaded = true;
}

static HubItem ce_item(const void *unused, size_t index)
{
    (void)unused;
    if (index == CE_TOUCH) {
        return (HubItem){
            hub_tr("虚拟触控按键层", "仮想タッチボタン表示", "Virtual Touch Overlay"),
            g_prof.touch_enabled ? hub_tr("开启", "オン", "On") : hub_tr("关闭", "オフ", "Off")
        };
    }
    if (index == CE_DEADZONE) {
        snprintf(g_val_bufs[0], sizeof(g_val_bufs[0]), "%u%%", (unsigned)g_prof.deadzone_pct);
        return (HubItem){hub_tr("左摇杆死区", "スティック デッドゾーン", "Stick Deadzone"), g_val_bufs[0]};
    }
    if (index == CE_SENSITIVITY) {
        snprintf(g_val_bufs[1], sizeof(g_val_bufs[1]), "%u%%", (unsigned)g_prof.sensitivity_pct);
        return (HubItem){hub_tr("光标移动灵敏度", "カーソル感度", "Cursor Sensitivity"), g_val_bufs[1]};
    }
    if (index == CE_RESET) {
        return (HubItem){hub_tr("恢复默认按键配置", "既定設定に戻す", "Reset to Defaults"), NULL};
    }
    size_t b = index - CE_FIRST_BUTTON;
    snprintf(g_val_bufs[2], sizeof(g_val_bufs[2]), "%s  ->  %s",
             controller_button_names[b],
             controller_button_names[g_prof.binding[b] <= CP_BUTTONS ? g_prof.binding[b] : CP_BUTTONS]);
    return (HubItem){
        controller_button_names[b],
        controller_button_names[g_prof.binding[b] <= CP_BUTTONS ? g_prof.binding[b] : CP_BUTTONS]
    };
}

static void draw(HubApp *app, size_t *focus, const HubGame *game)
{
    if (*focus == (size_t)-1 || !g_loaded)
        load_prof(game);
    if (*focus >= CE_ROW_COUNT)
        *focus = 0;

    char sub[128];
    const char *scope_txt = (g_scope == CP_GAME) ? hub_tr("游戏独立配置", "ゲーム個別設定", "Per-Game Override")
                          : (g_scope == CP_GLOBAL) ? hub_tr("全局配置", "全体設定", "Global Profile")
                          : hub_tr("默认配置", "既定値", "Default Profile");
    snprintf(sub, sizeof(sub), "%.64s  /  %.48s", game ? game->name : "ElfHub", scope_txt);
    hub_heading(app, hub_tr("手柄与触控配置", "コントローラー設定", "Controller Profile"), sub);
    hub_list(app, CE_ROW_COUNT, *focus, ce_item, NULL);
    hub_hints_extra(app, hub_tr("调整 / 映射", "変更", "Change"),
                    hub_tr("返回", "戻る", "Back"), NULL, NULL, true);
}

static bool input(HubApp *app, size_t *focus, const HubGame *game, HubInput event)
{
    if (event == HUB_BACK) {
        g_loaded = false;
        return false;
    }
    if (event != HUB_CONFIRM && event != HUB_LEFT && event != HUB_RIGHT)
        return hub_move_focus(focus, CE_ROW_COUNT, 1, 5, event);

    int delta = (event == HUB_LEFT) ? -1 : 1;
    if (*focus == CE_TOUCH) {
        g_prof.touch_enabled = !g_prof.touch_enabled;
    } else if (*focus == CE_DEADZONE) {
        int dz = (int)g_prof.deadzone_pct + delta * 5;
        if (dz < 0) dz = 0;
        if (dz > CP_DEADZONE_MAX) dz = CP_DEADZONE_MAX;
        g_prof.deadzone_pct = (uint8_t)dz;
    } else if (*focus == CE_SENSITIVITY) {
        int s = (int)g_prof.sensitivity_pct + delta * 15;
        if (s < CP_SENSITIVITY_MIN) s = CP_SENSITIVITY_MIN;
        if (s > CP_SENSITIVITY_MAX) s = CP_SENSITIVITY_MAX;
        g_prof.sensitivity_pct = (uint16_t)s;
    } else if (*focus == CE_RESET) {
        if (event != HUB_CONFIRM)
            return true;
        controller_profile_reset(hub_root(), game);
        load_prof(game);
        hub_toast(app, hub_tr("已恢复默认配置", "既定値に戻しました", "Profile reset to defaults"));
        return true;
    } else if (*focus >= CE_FIRST_BUTTON && *focus < CE_RESET) {
        size_t b = *focus - CE_FIRST_BUTTON;
        int next = ((int)g_prof.binding[b] + (CP_BUTTONS + 1) + delta) % (CP_BUTTONS + 1);
        g_prof.binding[b] = (uint8_t)next;
    }

    if (controller_profile_save(hub_root(), game, &g_prof)) {
        g_scope = game ? CP_GAME : CP_GLOBAL;
    } else {
        hub_toast(app, hub_tr("保存配置失败", "保存できませんでした", "Failed to save profile"));
    }
    return true;
}

static const char *ce_label(void)
{
    return hub_tr("手柄按键与摇杆配置", "コントローラー設定", "Controller Profile");
}

void hub_register_controller_profiles(HubApp *app)
{
    static const HubScreen screen = {"controller.profile", draw, input};
    static const HubActionEntry setting_entry = {.screen_id = "controller.profile", .label_fn = ce_label};
    static const HubActionEntry detail_entry = {.screen_id = "controller.profile", .label_fn = ce_label};
    hub_register_screen(app, &screen);
    hub_register_action(app, HUB_SETTING_ENTRY, &setting_entry);
    hub_register_action(app, HUB_DETAIL_ACTION, &detail_entry);
}
