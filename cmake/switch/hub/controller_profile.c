#include "controller_profile.h"
#include "fs_util.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

const char *const controller_button_names[CP_BUTTONS + 1] = {
    "Up", "Down", "Left", "Right", "A", "B", "X", "Y", "L", "R", "ZL", "ZR",
    "Minus", "Plus", "Left Stick", "Right Stick", "Unbound"
};

void controller_profile_defaults(ControllerProfile *profile)
{
    *profile = (ControllerProfile){
        .touch_enabled = false,
        .deadzone_pct = CP_DEADZONE_DEFAULT,
        .sensitivity_pct = CP_SENSITIVITY_DEFAULT,
        .touch = {
            {CP_UP, 2, 5}, {CP_DOWN, 2, 7}, {CP_LEFT, 1, 6}, {CP_RIGHT, 3, 6},
            {CP_A, 14, 6}, {CP_B, 13, 7}, {CP_X, 13, 5}, {CP_Y, 12, 6}
        },
    };
    for (unsigned i = 0; i < CP_BUTTONS; ++i)
        profile->binding[i] = (uint8_t)i;
}

bool controller_profile_move(ControllerProfile *profile, size_t slot, unsigned column, unsigned row)
{
    if (!profile || slot >= CP_TOUCH_BUTTONS || column >= CP_COLUMNS || row >= CP_ROWS)
        return false;
    ControllerTouchButton *button = &profile->touch[slot];
    for (size_t i = 0; i < CP_TOUCH_BUTTONS; ++i) {
        if (i != slot && profile->touch[i].column == column && profile->touch[i].row == row) {
            profile->touch[i].column = button->column;
            profile->touch[i].row = button->row;
            break;
        }
    }
    button->column = (uint8_t)column;
    button->row = (uint8_t)row;
    return true;
}

uint32_t controller_profile_map(const ControllerProfile *profile, uint32_t physical)
{
    uint32_t result = 0;
    if (!profile)
        return physical;
    for (unsigned i = 0; i < CP_BUTTONS; ++i) {
        if ((physical & (1u << i)) && profile->binding[i] < CP_BUTTONS)
            result |= 1u << profile->binding[i];
    }
    return result;
}

int controller_profile_hit(const ControllerProfile *profile, float x, float y)
{
    if (!profile || !profile->touch_enabled || !(x >= 0.0f && x < 1.0f && y >= 0.0f && y < 1.0f))
        return -1;
    unsigned col = (unsigned)(x * (float)CP_COLUMNS);
    unsigned row = (unsigned)(y * (float)CP_ROWS);
    for (size_t i = 0; i < CP_TOUCH_BUTTONS; ++i) {
        if (profile->touch[i].button < CP_BUTTONS &&
            profile->touch[i].column == col &&
            profile->touch[i].row == row)
            return (int)i;
    }
    return -1;
}

static bool valid_profile(const ControllerProfile *profile)
{
    if (!profile || profile->deadzone_pct > CP_DEADZONE_MAX ||
        profile->sensitivity_pct < CP_SENSITIVITY_MIN ||
        profile->sensitivity_pct > CP_SENSITIVITY_MAX)
        return false;
    for (size_t i = 0; i < CP_BUTTONS; ++i)
        if (profile->binding[i] > CP_BUTTONS)
            return false;
    bool occupied[CP_ROWS][CP_COLUMNS] = {{0}};
    for (size_t i = 0; i < CP_TOUCH_BUTTONS; ++i) {
        ControllerTouchButton b = profile->touch[i];
        if (b.button > CP_BUTTONS || b.column >= CP_COLUMNS || b.row >= CP_ROWS ||
            occupied[b.row][b.column])
            return false;
        occupied[b.row][b.column] = true;
    }
    return true;
}

static bool read_uint(FILE *file, unsigned limit, unsigned *out)
{
    int c;
    do {
        c = fgetc(file);
    } while (c == ' ' || c == '\n' || c == '\r' || c == '\t');
    unsigned value = 0, digits = 0;
    for (; c >= '0' && c <= '9'; c = fgetc(file)) {
        value = value * 10u + (unsigned)(c - '0');
        if (++digits > 3 || value > limit)
            return false;
    }
    if (!digits || (c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != EOF))
        return false;
    *out = value;
    return true;
}

static bool profile_read(FILE *file, ControllerProfile *profile)
{
    char header[32];
    unsigned n = 0;
    if (!fgets(header, sizeof(header), file) || strcmp(header, "elfhub-controller 1\n") != 0 ||
        !read_uint(file, 1, &n))
        return false;
    ControllerProfile parsed = {
        .touch_enabled = n != 0,
        .deadzone_pct = CP_DEADZONE_DEFAULT,
        .sensitivity_pct = CP_SENSITIVITY_DEFAULT,
    };
    for (size_t i = 0; i < CP_BUTTONS; ++i) {
        if (!read_uint(file, CP_BUTTONS, &n))
            return false;
        parsed.binding[i] = (uint8_t)n;
    }
    for (size_t i = 0; i < CP_TOUCH_BUTTONS; ++i) {
        unsigned button = 0, column = 0, row = 0;
        if (!read_uint(file, CP_BUTTONS, &button) ||
            !read_uint(file, CP_COLUMNS - 1, &column) ||
            !read_uint(file, CP_ROWS - 1, &row))
            return false;
        parsed.touch[i] = (ControllerTouchButton){(uint8_t)button, (uint8_t)column, (uint8_t)row};
    }
    int next = fgetc(file);
    if (next != EOF) {
        if (ungetc(next, file) == EOF)
            return false;
        char extra[64];
        if (!fgets(extra, sizeof(extra), file))
            return false;
        unsigned dz = 0, sens = 0;
        int consumed = 0;
        if (sscanf(extra, "tuning %u %u%n", &dz, &sens, &consumed) != 2 ||
            (extra[consumed] != '\n' && extra[consumed] != '\r' && extra[consumed] != '\0') ||
            dz > CP_DEADZONE_MAX || sens < CP_SENSITIVITY_MIN || sens > CP_SENSITIVITY_MAX)
            return false;
        parsed.deadzone_pct = (uint8_t)dz;
        parsed.sensitivity_pct = (uint16_t)sens;
    }
    if (ferror(file) || !valid_profile(&parsed))
        return false;
    *profile = parsed;
    return true;
}

enum { PROFILE_PATH_SIZE = HUB_PATH_SIZE + HUB_NAME_SIZE + 64 };

static bool profile_base(const char *root, const HubGame *game, bool create,
                         char path[PROFILE_PATH_SIZE])
{
    if (!root)
        return false;
    if (!game) {
        if (create && !hub_mkdir_p(root))
            return false;
        return (size_t)snprintf(path, PROFILE_PATH_SIZE, "%s/controller-profile", root) < PROFILE_PATH_SIZE;
    }
    HubGame checked;
    if (!hub_game_init(&checked, game->engine, game->name))
        return false;
    char dir[PROFILE_PATH_SIZE];
    int n = snprintf(dir, sizeof(dir), "%s/controller-profiles/%s/%s",
                     root, hub_engines[game->engine].id, checked.name);
    if (n <= 0 || (size_t)n >= sizeof(dir))
        return false;
    if (create && !hub_mkdir_p(dir))
        return false;
    return (size_t)snprintf(path, PROFILE_PATH_SIZE, "%s/profile", dir) < PROFILE_PATH_SIZE;
}

static ControllerProfileScope load_one(const char *root, const HubGame *game, ControllerProfile *profile)
{
    char path[PROFILE_PATH_SIZE + 8];
    if (!profile_base(root, game, false, path))
        return CP_UNREADABLE;
    FILE *file = fopen(path, "rb");
    if (!file && errno == ENOENT) {
        strcat(path, ".old");
        file = fopen(path, "rb");
    }
    if (!file)
        return errno == ENOENT ? CP_DEFAULTS : CP_UNREADABLE;
    bool ok = profile_read(file, profile);
    fclose(file);
    return ok ? (game ? CP_GAME : CP_GLOBAL) : CP_UNREADABLE;
}

ControllerProfileScope controller_profile_load(const char *root, const HubGame *game, ControllerProfile *profile)
{
    controller_profile_defaults(profile);
    if (game) {
        ControllerProfileScope scope = load_one(root, game, profile);
        if (scope == CP_GAME)
            return scope;
        if (scope == CP_UNREADABLE) {
            load_one(root, NULL, profile);
            return CP_UNREADABLE;
        }
    }
    return load_one(root, NULL, profile);
}

bool controller_profile_save(const char *root, const HubGame *game, const ControllerProfile *profile)
{
    char path[PROFILE_PATH_SIZE];
    if (!valid_profile(profile) || !profile_base(root, game, true, path))
        return false;
    char buf[512];
    int pos = snprintf(buf, sizeof(buf), "elfhub-controller 1\n%d\n", profile->touch_enabled ? 1 : 0);
    if (pos <= 0) return false;
    for (size_t i = 0; i < CP_BUTTONS; ++i) {
        int w = snprintf(buf + pos, sizeof(buf) - (size_t)pos, "%u%c",
                         (unsigned)profile->binding[i], i + 1 == CP_BUTTONS ? '\n' : ' ');
        if (w <= 0 || (size_t)(pos + w) >= sizeof(buf)) return false;
        pos += w;
    }
    for (size_t i = 0; i < CP_TOUCH_BUTTONS; ++i) {
        ControllerTouchButton b = profile->touch[i];
        int w = snprintf(buf + pos, sizeof(buf) - (size_t)pos, "%u %u %u\n",
                         (unsigned)b.button, (unsigned)b.column, (unsigned)b.row);
        if (w <= 0 || (size_t)(pos + w) >= sizeof(buf)) return false;
        pos += w;
    }
    if (profile->deadzone_pct != CP_DEADZONE_DEFAULT ||
        profile->sensitivity_pct != CP_SENSITIVITY_DEFAULT) {
        int w = snprintf(buf + pos, sizeof(buf) - (size_t)pos, "tuning %u %u\n",
                         (unsigned)profile->deadzone_pct, (unsigned)profile->sensitivity_pct);
        if (w <= 0 || (size_t)(pos + w) >= sizeof(buf)) return false;
        pos += w;
    }
    return hub_atomic_write_file(path, buf, (size_t)pos);
}

bool controller_profile_reset(const char *root, const HubGame *game)
{
    char path[PROFILE_PATH_SIZE + 8];
    if (!profile_base(root, game, false, path))
        return false;
    if (remove(path) != 0 && errno != ENOENT)
        return false;
    strcat(path, ".old");
    return remove(path) == 0 || errno == ENOENT;
}
