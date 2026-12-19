#include "model.h"
#include "fs_util.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __SWITCH__
#include <switch.h>
#endif

#ifdef ELFHUB_HAS_CATALOG
#define ELFHUB_CATALOG_ONLY
#define ELFHUB_CATALOG_TABLE
#define ELFHUB_ONLINE_ALIASES
#include "online_catalog.inc"
#undef ELFHUB_CATALOG_ONLY
#undef ELFHUB_CATALOG_TABLE
#undef ELFHUB_ONLINE_ALIASES
#endif

const HubEngineInfo hub_engines[HUB_ENGINE_COUNT] = {
    {"ai5win", "AI5WIN", "sdmc:/switch/ai5win.nro"},
    {"ai6win", "AI6WIN", "sdmc:/switch/ai6win.nro"},
};

static HubLanguage g_active_lang = HUB_LANG_EN;

void hub_language_apply(HubLanguage setting, int system_lang)
{
    if (setting == HUB_LANG_ZH || setting == HUB_LANG_JA || setting == HUB_LANG_EN) {
        g_active_lang = setting;
        return;
    }
    if (system_lang == 2)
        g_active_lang = HUB_LANG_ZH;
    else if (system_lang == 1)
        g_active_lang = HUB_LANG_JA;
    else
        g_active_lang = HUB_LANG_EN;
}

HubLanguage hub_effective_language(void)
{
    return g_active_lang;
}

const char *hub_tr(const char *zh, const char *ja, const char *en)
{
    switch (g_active_lang) {
    case HUB_LANG_ZH: return (zh && *zh) ? zh : en;
    case HUB_LANG_JA: return (ja && *ja) ? ja : en;
    default:          return (en && *en) ? en : (zh ? zh : "");
    }
}

const char *hub_language_name(HubLanguage language)
{
    switch (language) {
    case HUB_LANG_AUTO: return hub_tr("跟随系统", "システム言語", "Auto");
    case HUB_LANG_ZH:   return "简体中文";
    case HUB_LANG_JA:   return "日本語";
    case HUB_LANG_EN:   return "English";
    default:            return "Auto";
    }
}

const char *hub_theme_name(HubTheme theme)
{
    switch (theme) {
    case HUB_THEME_SYSTEM: return hub_tr("跟随系统", "システム", "System");
    case HUB_THEME_LIGHT:  return hub_tr("浅色", "ライト", "Light");
    case HUB_THEME_DARK:   return hub_tr("深色", "ダーク", "Dark");
    default:               return hub_tr("跟随系统", "システム", "System");
    }
}

const char *hub_palette_name(HubPalette palette)
{
    switch (palette) {
    case HUB_PALETTE_INDIGO: return hub_tr("靛蓝 (Indigo)", "インディゴ", "Indigo");
    case HUB_PALETTE_SAKURA: return hub_tr("樱粉 (Sakura)", "サクラ", "Sakura");
    case HUB_PALETTE_OCEAN:  return hub_tr("蔚蓝 (Ocean)", "オーシャン", "Ocean");
    case HUB_PALETTE_FOREST: return hub_tr("森绿 (Forest)", "フォレスト", "Forest");
    case HUB_PALETTE_AMBER:  return hub_tr("琥珀 (Amber)", "アンバー", "Amber");
    case HUB_PALETTE_VIOLET: return hub_tr("紫罗兰 (Violet)", "バイオレット", "Violet");
    default:                 return "Indigo";
    }
}

HubThemeColors hub_theme_colors(HubTheme theme, HubPalette palette)
{
    /* Dark primary, dark chip, light primary, light chip */
    static const unsigned accents[HUB_PALETTE_COUNT][4] = {
        {0xACC4FF, 0x263558, 0x24448D, 0xE0E8FF}, /* Indigo */
        {0xFFB5CB, 0x58263E, 0x8B2951, 0xFFE1EA}, /* Sakura */
        {0x9BE7FF, 0x1F4358, 0x14546F, 0xD9F5FF}, /* Ocean */
        {0xB4E9B4, 0x274B37, 0x255732, 0xD8F4DD}, /* Forest */
        {0xFFD591, 0x503B24, 0x744807, 0xFFEACB}, /* Amber */
        {0xD9BAFF, 0x42305C, 0x603A83, 0xEEE0FF}, /* Violet */
    };
    unsigned pal = (unsigned)palette < HUB_PALETTE_COUNT ? (unsigned)palette : 0u;
    bool light = (theme == HUB_THEME_LIGHT);
#ifdef __SWITCH__
    if (theme == HUB_THEME_SYSTEM && R_SUCCEEDED(setsysInitialize())) {
        ColorSetId mode;
        if (R_SUCCEEDED(setsysGetColorSetId(&mode)) && mode == ColorSetId_Light)
            light = true;
        setsysExit();
    }
#endif
    if (light) {
        return (HubThemeColors){
            .bg_top = 0xE9EDF8,
            .bg_bottom = 0xDCE3F2,
            .surface = 0xF5F7FF,
            .variant = 0xE4E9F6,
            .ink = 0x1B2032,
            .muted = 0x4E5A74,
            .primary = accents[pal][2],
            .on_primary = 0xFFFFFF,
            .chip = accents[pal][3],
            .outline = 0xA8B4CD,
            .warn = 0xA85800,
            .is_light = true,
        };
    }
    return (HubThemeColors){
        .bg_top = 0x171C2E,
        .bg_bottom = 0x0E1014,
        .surface = 0x181B23,
        .variant = 0x242834,
        .ink = 0xECEEF4,
        .muted = 0xA4AAB8,
        .primary = accents[pal][0],
        .on_primary = 0x0F1A5C,
        .chip = accents[pal][1],
        .outline = 0x383F52,
        .warn = 0xFFCB6B,
        .is_light = false,
    };
}

static bool valid_folder_name(const char *name)
{
    if (!name || !*name || name[0] == '.' || strlen(name) >= HUB_NAME_SIZE)
        return false;
    if (!strcmp(name, ".") || !strcmp(name, ".."))
        return false;
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
        if (*p == '/' || *p == '\\' || *p < 0x20 || *p == 0x7f)
            return false;
    }
    return true;
}

bool hub_game_init(HubGame *game, HubEngine engine, const char *name)
{
    if (!game || (unsigned)engine >= HUB_ENGINE_COUNT || !valid_folder_name(name))
        return false;
    memset(game, 0, sizeof(*game));
    game->engine = engine;
    snprintf(game->name, sizeof(game->name), "%s", name);
    snprintf(game->game_id, sizeof(game->game_id), "%s", name);
    snprintf(game->instance_id, sizeof(game->instance_id), "%s:%s", hub_engines[engine].id, name);
    return true;
}

bool hub_game_path(const char *root, const HubGame *game, char path[HUB_PATH_SIZE])
{
    if (!root || !game || (unsigned)game->engine >= HUB_ENGINE_COUNT || !valid_folder_name(game->name))
        return false;
    int n = snprintf(path, HUB_PATH_SIZE, "%s/%s/games/%s", root, hub_engines[game->engine].id, game->name);
    return n > 0 && (size_t)n < HUB_PATH_SIZE;
}

bool hub_game_save_path(const char *root, const HubGame *game, char path[HUB_PATH_SIZE])
{
    if (!root || !game || (unsigned)game->engine >= HUB_ENGINE_COUNT || !valid_folder_name(game->name))
        return false;
    int n = snprintf(path, HUB_PATH_SIZE, "%s/%s/saves/%s", root, hub_engines[game->engine].id, game->name);
    return n > 0 && (size_t)n < HUB_PATH_SIZE;
}

bool hub_library_scan(HubLibrary *library, const char *root)
{
    if (!library || !root)
        return false;
    hub_library_free(library);
    HubGame *games = NULL;
    size_t count = 0, cap = 0;

    for (unsigned e = 0; e < HUB_ENGINE_COUNT; ++e) {
        char games_dir[HUB_PATH_SIZE];
        int n = snprintf(games_dir, sizeof(games_dir), "%s/%s/games", root, hub_engines[e].id);
        if (n <= 0 || (size_t)n >= sizeof(games_dir))
            continue;
        DIR *dir = opendir(games_dir);
        if (!dir)
            continue;
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            if (!valid_folder_name(ent->d_name))
                continue;
            char full[HUB_PATH_SIZE];
            int m = snprintf(full, sizeof(full), "%s/%s", games_dir, ent->d_name);
            if (m <= 0 || (size_t)m >= sizeof(full))
                continue;
            struct stat st;
            if (stat(full, &st) != 0 || !S_ISDIR(st.st_mode))
                continue;
            HubGame g;
            if (!hub_game_init(&g, (HubEngine)e, ent->d_name))
                continue;
            if (count == cap) {
                size_t next = cap ? cap * 2 : 16;
                HubGame *grown = realloc(games, next * sizeof(*grown));
                if (!grown) {
                    closedir(dir);
                    free(games);
                    return false;
                }
                games = grown;
                cap = next;
            }
            games[count++] = g;
        }
        closedir(dir);
    }
    library->games = games;
    library->count = count;
    return true;
}

void hub_library_free(HubLibrary *library)
{
    if (!library)
        return;
    free(library->games);
    library->games = NULL;
    library->count = 0;
}

static int cmp_game_name(const void *a, const void *b)
{
    const HubGame *ga = a, *gb = b;
    int r = strcasecmp(ga->name, gb->name);
    if (r != 0)
        return r;
    return (int)ga->engine - (int)gb->engine;
}

static int cmp_game_engine(const void *a, const void *b)
{
    const HubGame *ga = a, *gb = b;
    if (ga->engine != gb->engine)
        return (int)gb->engine - (int)ga->engine; /* AI6WIN first, then AI5WIN */
    return strcasecmp(ga->name, gb->name);
}

static int cmp_game_catalog(const void *a, const void *b)
{
    const HubGame *ga = a, *gb = b;
    int oa = hub_catalog_order_for_name(ga->name);
    int ob = hub_catalog_order_for_name(gb->name);
    if (oa != ob)
        return oa - ob;
    return cmp_game_name(a, b);
}

void hub_library_sort(HubLibrary *library, HubSort sort)
{
    if (!library || library->count < 2)
        return;
    int (*cmp)(const void *, const void *) = cmp_game_name;
    if (sort == HUB_SORT_ENGINE)
        cmp = cmp_game_engine;
    else if (sort == HUB_SORT_CATALOG)
        cmp = cmp_game_catalog;
    qsort(library->games, library->count, sizeof(*library->games), cmp);
}

static bool contains_icase(const char *hay, const char *needle)
{
    if (!hay || !needle || !*needle)
        return true;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            ++i;
        if (i == nlen)
            return true;
    }
    return false;
}

bool hub_game_matches(const HubGame *game, const char *query)
{
    if (!game)
        return false;
    if (!query || !*query)
        return true;
    if (contains_icase(game->name, query) ||
        contains_icase(hub_engines[game->engine].id, query))
        return true;
    const ElfCatalogItem *item = hub_catalog_match_name(game->name);
    if (item) {
        if (contains_icase(item->id, query) ||
            contains_icase(item->title_zh, query) ||
            contains_icase(item->title_ja, query) ||
            contains_icase(item->title_en, query))
            return true;
    }
    return false;
}

/* =========================================================================
 * Per-game settings (.elfhub-text-encoding, .elfhub-speed, .elfhub-ai5-edition)
 * ========================================================================= */

static bool read_small_text(const char *path, char *buf, size_t cap)
{
    if (!path || !buf || cap < 2)
        return false;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return false;
    size_t n = fread(buf, 1, cap - 1, fp);
    bool err = ferror(fp) != 0;
    fclose(fp);
    if (err)
        return false;
    buf[n] = '\0';
    while (n > 0 && (buf[n - 1] == '\r' || buf[n - 1] == '\n' || buf[n - 1] == ' ' || buf[n - 1] == '\t'))
        buf[--n] = '\0';
    return true;
}

const char *hub_text_encoding_cli(HubTextEncoding encoding)
{
    switch (encoding) {
    case HUB_ENCODING_CP932: return "cp932";
    case HUB_ENCODING_CP936: return "cp936";
    case HUB_ENCODING_UTF8:  return "utf8";
    case HUB_ENCODING_AUTO:
    default:                 return "auto";
    }
}

const char *hub_text_encoding_label(HubTextEncoding encoding)
{
    switch (encoding) {
    case HUB_ENCODING_CP932: return "Shift-JIS (CP932)";
    case HUB_ENCODING_CP936: return "GBK (CP936)";
    case HUB_ENCODING_UTF8:  return "UTF-8";
    case HUB_ENCODING_AUTO:
    default:                 return hub_tr("自动检测", "自動検出", "Auto");
    }
}

static HubTextEncoding parse_encoding(const char *s)
{
    if (!s || !*s)
        return HUB_ENCODING_AUTO;
    if (!strcasecmp(s, "cp932") || !strcasecmp(s, "sjis") || !strcasecmp(s, "shift-jis"))
        return HUB_ENCODING_CP932;
    if (!strcasecmp(s, "cp936") || !strcasecmp(s, "gbk") || !strcasecmp(s, "gb2312"))
        return HUB_ENCODING_CP936;
    if (!strcasecmp(s, "utf8") || !strcasecmp(s, "utf-8"))
        return HUB_ENCODING_UTF8;
    return HUB_ENCODING_AUTO;
}

HubTextEncoding hub_game_encoding_get(const char *dir)
{
    if (!dir)
        return HUB_ENCODING_AUTO;
    char path[HUB_PATH_SIZE], val[32];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, HUB_ENCODING_SETTING);
    if (n <= 0 || (size_t)n >= sizeof(path))
        return HUB_ENCODING_AUTO;
    if (!read_small_text(path, val, sizeof(val)))
        return HUB_ENCODING_AUTO;
    return parse_encoding(val);
}

bool hub_game_encoding_set(const char *dir, HubTextEncoding encoding)
{
    if (!dir || (unsigned)encoding >= HUB_ENCODING_COUNT)
        return false;
    char path[HUB_PATH_SIZE];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, HUB_ENCODING_SETTING);
    if (n <= 0 || (size_t)n >= sizeof(path))
        return false;
    if (encoding == HUB_ENCODING_AUTO)
        return unlink(path) == 0 || errno == ENOENT;
    char buf[32];
    int len = snprintf(buf, sizeof(buf), "%s\n", hub_text_encoding_cli(encoding));
    return len > 0 && hub_atomic_write_file(path, buf, (size_t)len);
}

int hub_game_speed_get(const char *dir)
{
    if (!dir)
        return 1;
    char path[HUB_PATH_SIZE], val[32];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, HUB_SPEED_SETTING);
    if (n <= 0 || (size_t)n >= sizeof(path))
        return 1;
    if (!read_small_text(path, val, sizeof(val)))
        return 1;
    int spd = atoi(val);
    if (spd < 1 || spd > 4)
        return 1;
    return spd;
}

bool hub_game_speed_set(const char *dir, int speed)
{
    if (!dir || speed < 1 || speed > 4)
        return false;
    char path[HUB_PATH_SIZE];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, HUB_SPEED_SETTING);
    if (n <= 0 || (size_t)n >= sizeof(path))
        return false;
    if (speed == 1)
        return unlink(path) == 0 || errno == ENOENT;
    char buf[16];
    int len = snprintf(buf, sizeof(buf), "%d\n", speed);
    return len > 0 && hub_atomic_write_file(path, buf, (size_t)len);
}

bool hub_game_ai5_edition_get(const char *dir, char edition[64])
{
    if (!edition)
        return false;
    edition[0] = '\0';
    if (!dir)
        return false;
    char path[HUB_PATH_SIZE], val[64];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, HUB_AI5_EDITION_SETTING);
    if (n <= 0 || (size_t)n >= sizeof(path))
        return false;
    if (!read_small_text(path, val, sizeof(val)) || !val[0])
        return false;
    for (const char *p = val; *p; ++p) {
        if (!isalnum((unsigned char)*p) && *p != '_' && *p != '-')
            return false;
    }
    snprintf(edition, 64, "%s", val);
    return true;
}

bool hub_game_ai5_edition_set(const char *dir, const char *edition)
{
    if (!dir)
        return false;
    char path[HUB_PATH_SIZE];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, HUB_AI5_EDITION_SETTING);
    if (n <= 0 || (size_t)n >= sizeof(path))
        return false;
    if (!edition || !*edition)
        return unlink(path) == 0 || errno == ENOENT;
    char buf[80];
    int len = snprintf(buf, sizeof(buf), "%s\n", edition);
    return len > 0 && (size_t)len < sizeof(buf) && hub_atomic_write_file(path, buf, (size_t)len);
}

/* =========================================================================
 * AI6WIN / AI5WIN Engine Detection (mirrors GameCatalog.kt)
 * ========================================================================= */

static uint32_t read_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t read_be32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static bool has_suffix_ci(const char *s, const char *suf)
{
    size_t sl = strlen(s), fl = strlen(suf);
    return sl >= fl && strcasecmp(s + sl - fl, suf) == 0;
}

static bool is_reg_file(const char *path)
{
    struct stat st;
    return path && *path && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static bool is_dir_entry(const char *path)
{
    struct stat st;
    return path && *path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool looks_like_utf16le(const unsigned char *bytes, size_t len)
{
    if (len >= 2 && bytes[0] == 0xFFu && bytes[1] == 0xFEu)
        return true;
    if (len < 4 || (len & 1u) != 0)
        return false;
    size_t pairs = len / 2;
    if (pairs > 128)
        pairs = 128;
    size_t zero_high = 0, zero_low = 0;
    for (size_t i = 0; i < pairs; ++i) {
        unsigned lo = bytes[i * 2];
        unsigned hi = bytes[i * 2 + 1];
        if (hi == 0 && lo >= 0x09 && lo <= 0x7E)
            ++zero_high;
        if (lo == 0 && hi >= 0x09 && hi <= 0x7E)
            ++zero_low;
    }
    size_t thresh = pairs / 3;
    if (thresh < 4)
        thresh = 4;
    return zero_high >= thresh && zero_low == 0;
}

/* Decode raw INI bytes (handling UTF-16LE with or without BOM, or raw UTF-8/SJIS/GBK bytes) into out. */
static size_t decode_ini_text(const unsigned char *raw, size_t raw_len, char *out, size_t out_cap)
{
    if (!out || out_cap == 0)
        return 0;
    out[0] = '\0';
    if (!raw || raw_len == 0)
        return 0;

    if (looks_like_utf16le(raw, raw_len)) {
        size_t pos = (raw_len >= 2 && raw[0] == 0xFFu && raw[1] == 0xFEu) ? 2 : 0;
        size_t o = 0;
        while (pos + 1 < raw_len && o + 4 < out_cap) {
            unsigned cp = (unsigned)raw[pos] | ((unsigned)raw[pos + 1] << 8);
            pos += 2;
            if (cp == 0)
                break;
            if (cp < 0x80u) {
                out[o++] = (char)cp;
            } else if (cp < 0x800u) {
                out[o++] = (char)(0xC0u | (cp >> 6));
                out[o++] = (char)(0x80u | (cp & 0x3Fu));
            } else {
                out[o++] = (char)(0xE0u | (cp >> 12));
                out[o++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
                out[o++] = (char)(0x80u | (cp & 0x3Fu));
            }
        }
        out[o] = '\0';
        return o;
    }

    size_t start = (raw_len >= 3 && raw[0] == 0xEFu && raw[1] == 0xBBu && raw[2] == 0xBFu) ? 3 : 0;
    size_t avail = raw_len - start;
    if (avail >= out_cap)
        avail = out_cap - 1;
    size_t o = 0;
    for (size_t i = 0; i < avail; ++i) {
        if (raw[start + i] == 0)
            break;
        out[o++] = (char)raw[start + i];
    }
    out[o] = '\0';
    return o;
}

static bool looks_like_ai6_ini(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > 128 * 1024)
        return false;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return false;
    unsigned char raw[8192];
    size_t n = fread(raw, 1, sizeof(raw), fp);
    fclose(fp);
    if (n == 0)
        return false;
    char text[8192];
    decode_ini_text(raw, n, text, sizeof(text));
    return contains_icase(text, "[script]") &&
           (contains_icase(text, "startup") || contains_icase(text, "encode") ||
            contains_icase(text, "[layer]") || contains_icase(text, "arc="));
}

static bool valid_ai6_name(const unsigned char *raw, size_t nlen, int obf_mode)
{
    if (nlen == 0 || nlen > 260)
        return false;
    bool has_dot = false;
    bool has_non_space = false;
    for (size_t k = 0; k < nlen; ++k) {
        unsigned b = raw[k];
        if (obf_mode == 1)
            b = (b - (unsigned)(nlen - k + 1)) & 0xFFu;
        else if (obf_mode == 2)
            b = (b - (unsigned)(nlen - k)) & 0xFFu;
        if (b < 0x20u || b == 0x7Fu)
            return false;
        if (b == '<' || b == '>' || b == ':' || b == '"' || b == '|' || b == '?' || b == '*')
            return false;
        if (b != 0x20u)
            has_non_space = true;
        if (b == '.')
            has_dot = true;
    }
    return has_non_space && has_dot;
}

static bool valid_ai6_fixed_entry(const unsigned char *hdr, size_t off, int obf_mode,
                                  bool le, uint64_t hdr_end, uint64_t file_len)
{
    size_t nlen = 0;
    while (nlen < 260 && hdr[off + nlen] != 0)
        ++nlen;
    if (!valid_ai6_name(hdr + off, nlen, obf_mode))
        return false;
    uint32_t packed = le ? read_le32(hdr + off + 260) : read_be32(hdr + off + 260);
    uint32_t raw_sz = le ? read_le32(hdr + off + 264) : read_be32(hdr + off + 264);
    uint32_t eoff   = le ? read_le32(hdr + off + 268) : read_be32(hdr + off + 268);
    (void)raw_sz;
    if (packed > 0)
        return (uint64_t)eoff >= hdr_end && (uint64_t)eoff <= file_len && (uint64_t)packed <= file_len - (uint64_t)eoff;
    return (uint64_t)eoff <= file_len;
}

static int valid_ai6_var_entry(const unsigned char *vhdr, size_t vlen, size_t entry_off,
                               uint64_t idx_end, int obf_mode, bool le, uint64_t file_len)
{
    if (entry_off + 14 > vlen)
        return -1;
    size_t n = vhdr[entry_off];
    size_t entry_bytes = 1 + n + 12;
    if (n == 0 || entry_off + entry_bytes > vlen || (uint64_t)(entry_off + entry_bytes) > idx_end)
        return -1;
    size_t an = 0;
    while (an < n && vhdr[entry_off + 1 + an] != 0)
        ++an;
    if (an == 0 || !valid_ai6_name(vhdr + entry_off + 1, an, obf_mode))
        return -1;
    size_t moff = entry_off + 1 + n;
    uint32_t packed = le ? read_le32(vhdr + moff) : read_be32(vhdr + moff);
    uint32_t eoff   = le ? read_le32(vhdr + moff + 8) : read_be32(vhdr + moff + 8);
    bool bounds_ok = packed > 0
        ? ((uint64_t)eoff >= idx_end && (uint64_t)eoff <= file_len && (uint64_t)packed <= file_len - (uint64_t)eoff)
        : ((uint64_t)eoff <= file_len);
    return bounds_ok ? (int)(entry_off + entry_bytes) : -1;
}

static int looks_like_ai6_archive(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 18)
        return -1;
    uint64_t file_len = (uint64_t)st.st_size;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return -1;

    if (file_len >= 276) {
        unsigned char hdr[4 + 272 * 2];
        size_t want = file_len < sizeof(hdr) ? (size_t)file_len : sizeof(hdr);
        if (fread(hdr, 1, want, fp) == want) {
            uint64_t count_u = read_le32(hdr);
            uint64_t hdr_end = 4u + count_u * 272u;
            if (count_u >= 1 && count_u <= 1000000u && hdr_end <= file_len) {
                bool need_second = count_u >= 2 && want >= 4 + 272 * 2;
                static const int modes[3] = {1, 2, 0};
                for (int mi = 0; mi < 3; ++mi) {
                    for (int le = 0; le <= 1; ++le) {
                        if (!valid_ai6_fixed_entry(hdr, 4, modes[mi], le != 0, hdr_end, file_len))
                            continue;
                        if (!need_second || valid_ai6_fixed_entry(hdr, 4 + 272, modes[mi], le != 0, hdr_end, file_len)) {
                            fclose(fp);
                            return 1;
                        }
                    }
                }
            }
        }
    }

    /* Silky / variable-length index table */
    if (fseek(fp, 0, SEEK_SET) == 0) {
        unsigned char vhdr[640];
        size_t want = file_len < sizeof(vhdr) ? (size_t)file_len : sizeof(vhdr);
        if (want >= 18 && fread(vhdr, 1, want, fp) == want) {
            uint64_t idx_sz = read_le32(vhdr);
            uint64_t hdr_end = 4u + idx_sz;
            if (idx_sz >= 14 && idx_sz <= 32u * 1024u * 1024u && hdr_end <= file_len) {
                static const int modes[3] = {2, 1, 0};
                for (int mi = 0; mi < 3; ++mi) {
                    for (int le = 0; le <= 1; ++le) {
                        int next_off = valid_ai6_var_entry(vhdr, want, 4, hdr_end, modes[mi], le != 0, file_len);
                        if (next_off < 0)
                            continue;
                        if ((uint64_t)next_off >= hdr_end ||
                            valid_ai6_var_entry(vhdr, want, (size_t)next_off, hdr_end, modes[mi], le != 0, file_len) >= 0) {
                            fclose(fp);
                            return 1;
                        }
                    }
                }
            }
        }
    }

    fclose(fp);
    return 0;
}

/* Kisaku Animation Complete's 272-byte BE32 sub-(n-k+1) archive format (AI5WIN, not AI6WIN). */
static bool looks_like_kisaku_anim_archive(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 276)
        return false;
    uint64_t file_len = (uint64_t)st.st_size;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return false;
    unsigned char hdr[4 + 272 * 2];
    size_t want = file_len < sizeof(hdr) ? (size_t)file_len : sizeof(hdr);
    bool got = fread(hdr, 1, want, fp) == want;
    fclose(fp);
    if (!got)
        return false;
    uint64_t count_u = read_le32(hdr);
    uint64_t hdr_end = 4u + count_u * 272u;
    if (count_u < 1 || count_u > 1000000u || hdr_end > file_len)
        return false;
    if (!valid_ai6_fixed_entry(hdr, 4, 1, false, hdr_end, file_len))
        return false;
    if (count_u < 2)
        return true;
    return want >= 4 + 272 * 2 && valid_ai6_fixed_entry(hdr, 4 + 272, 1, false, hdr_end, file_len);
}

/* S-box from libai5/src/arc/open.c for deterministic Doukyuusei 2 DL archive detection. */
static const uint8_t k_doukyuusei2_dl_sbox[256] = {
    0x63, 0x93, 0x0B, 0xCD, 0x51, 0x8A, 0x60, 0xC5, 0xB0, 0xF0, 0x26, 0xF6, 0xA5, 0x3D, 0x34, 0x9E,
    0x84, 0xFB, 0x1D, 0xDA, 0x62, 0xD1, 0xDC, 0xE1, 0x24, 0x7C, 0xA3, 0x95, 0x48, 0xA1, 0x3B, 0xD9,
    0x41, 0x1C, 0xEA, 0x90, 0xA9, 0xCE, 0x01, 0xF1, 0x45, 0xFF, 0x92, 0x1F, 0x61, 0x50, 0x2F, 0xF5,
    0x8C, 0x85, 0x87, 0x71, 0x66, 0x8E, 0x17, 0x59, 0x9C, 0x91, 0x79, 0xEB, 0xF2, 0x68, 0x69, 0x7F,
    0x52, 0x42, 0xB7, 0xED, 0x4F, 0x14, 0x35, 0x94, 0xAD, 0x4B, 0xCA, 0x4C, 0xA2, 0xD3, 0xD5, 0x09,
    0x64, 0x19, 0x5D, 0x27, 0x76, 0x31, 0x22, 0xD4, 0xBB, 0xA6, 0x0F, 0x0D, 0x56, 0xDD, 0x80, 0x13,
    0xBF, 0x72, 0x5B, 0xA4, 0x70, 0xF3, 0x4E, 0x53, 0xB9, 0xC0, 0x5C, 0xFE, 0x55, 0xA8, 0xE3, 0x07,
    0x0E, 0x00, 0x7E, 0xEF, 0x44, 0x20, 0x9F, 0xBE, 0x3C, 0x0A, 0x2E, 0xC7, 0x28, 0xB8, 0xE0, 0x33,
    0x3E, 0xD8, 0x7D, 0x32, 0x11, 0x6F, 0xB2, 0x67, 0x2C, 0x40, 0x1A, 0xE6, 0x8F, 0xB6, 0x49, 0x1B,
    0x46, 0x6C, 0xE2, 0xDB, 0x75, 0x77, 0x6E, 0x2D, 0x89, 0xE8, 0x96, 0xA7, 0x97, 0x99, 0xE9, 0x47,
    0x81, 0xD6, 0xFA, 0x36, 0xC3, 0xDE, 0x6D, 0xE4, 0x5E, 0x58, 0x02, 0xE5, 0x18, 0xCF, 0xCC, 0x65,
    0xAB, 0x04, 0xF7, 0x54, 0x78, 0x30, 0x5A, 0xB3, 0xA0, 0x0C, 0x06, 0xD0, 0xFC, 0xC6, 0x03, 0xD7,
    0x74, 0x3A, 0xBD, 0xB5, 0xC8, 0xB1, 0x6B, 0x6A, 0x2B, 0x43, 0xC1, 0x8D, 0x12, 0x15, 0x8B, 0x88,
    0xC4, 0xBA, 0xCB, 0xDF, 0x3F, 0x38, 0x73, 0xF4, 0x98, 0x23, 0x9D, 0x10, 0xD2, 0xAF, 0xEC, 0x7B,
    0x1E, 0xF8, 0xB4, 0xC2, 0xF9, 0x82, 0x29, 0xEE, 0x9B, 0x2A, 0x5F, 0xBC, 0x4D, 0x16, 0xFD, 0x9A,
    0x4A, 0xC9, 0xE7, 0x57, 0x21, 0x83, 0x05, 0x25, 0xAE, 0x39, 0x7A, 0x08, 0xAC, 0x86, 0x37, 0xAA,
};

static bool check_doukyuusei2_dl_entry(const unsigned char *buf, size_t buf_len, size_t off,
                                       uint64_t hdr_end, uint64_t file_len)
{
    if (off + 39 > buf_len)
        return false;
    unsigned char dec[39];
    for (size_t i = 0; i < 39; ++i) {
        unsigned idx = (41u - (unsigned)buf[off + i]) & 0xFFu;
        dec[i] = k_doukyuusei2_dl_sbox[idx];
    }
    if (dec[38] != 0)
        return false;
    uint64_t entry_off = read_le32(dec);
    uint64_t entry_sz  = read_le32(dec + 4);
    if (entry_sz > 0) {
        if (entry_off < hdr_end || entry_off > file_len || entry_sz > file_len - entry_off)
            return false;
    } else if (entry_off > file_len) {
        return false;
    }
    size_t nlen = 0;
    while (nlen < 30 && dec[8 + nlen] != 0)
        ++nlen;
    if (nlen == 0)
        return false;
    return valid_ai6_name(dec + 8, nlen, 0);
}

static bool looks_like_doukyuusei2_dl_archive(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 43)
        return false;
    uint64_t file_len = (uint64_t)st.st_size;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return false;
    unsigned char buf[4 + 39 * 2];
    size_t want = file_len < sizeof(buf) ? (size_t)file_len : sizeof(buf);
    bool got = fread(buf, 1, want, fp) == want;
    fclose(fp);
    if (!got)
        return false;
    uint64_t count_u = read_le32(buf);
    uint64_t hdr_end = 4u + count_u * 39u;
    if (count_u < 1 || count_u > 100000u || hdr_end > file_len)
        return false;
    if (!check_doukyuusei2_dl_entry(buf, want, 4, hdr_end, file_len))
        return false;
    if (count_u < 2)
        return true;
    return check_doukyuusei2_dl_entry(buf, want, 4 + 39, hdr_end, file_len);
}

static bool looks_like_ai6_script(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size < 12 || st.st_size > 16 * 1024 * 1024)
        return false;
    uint64_t file_len = (uint64_t)st.st_size;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return false;
    unsigned char buf[512];
    size_t sample = file_len < sizeof(buf) ? (size_t)file_len : sizeof(buf);
    bool got = fread(buf, 1, sample, fp) == sample;
    fclose(fp);
    if (!got || sample < 12)
        return false;
    uint64_t ckpt_cnt = read_le32(buf);
    uint64_t base = 4u + ckpt_cnt * 4u;
    if (ckpt_cnt > 65536u || base >= file_len || base + 4u > sample)
        return false;
    size_t p = (size_t)base;
    int ops = 0;
    while (p < sample && ops < 12) {
        unsigned op = buf[p++];
        bool valid = op <= 0x1Du || (op >= 0x32u && op <= 0x43u) || op >= 0xFAu;
        if (!valid)
            return false;
        if (op == 0x0Au || op == 0x0Bu || op == 0x33u) {
            while (p < sample && buf[p] != 0)
                ++p;
            if (p >= sample)
                break;
            ++p;
        } else if (op == 0x14u || op == 0x15u || op == 0x16u ||
                   op == 0x19u || op == 0x1Au || op == 0x32u) {
            if (p + 4 > sample)
                break;
            p += 4;
        } else if (op == 0x1Bu) {
            if (p + 1 > sample)
                break;
            p += 1;
        }
        ++ops;
    }
    return ops >= 3;
}

static bool looks_like_ai5_archive(const char *path)
{
    if (looks_like_doukyuusei2_dl_archive(path))
        return true;
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 24)
        return false;
    uint64_t file_len = (uint64_t)st.st_size;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return false;
    unsigned char buf[4 + 0x318];
    size_t want = file_len < sizeof(buf) ? (size_t)file_len : sizeof(buf);
    size_t got = fread(buf, 1, want, fp);
    fclose(fp);
    if (got < 24)
        return false;

    uint64_t count_u = read_le32(buf);
    if (count_u < 1 || count_u > 200000u)
        return false;
    size_t avail = got - 4;
    static const size_t name_lens[] = {0x0C, 0x10, 0x14, 0x18, 0x1E, 0x20, 0x100};
    for (size_t i = 0; i < sizeof(name_lens) / sizeof(*name_lens); ++i) {
        size_t nlen = name_lens[i];
        size_t esz = nlen + 8;
        uint64_t hdr_end = 4u + count_u * (uint64_t)esz;
        if (hdr_end > file_len)
            continue;
        if (count_u >= 2 && avail >= esz * 2) {
            unsigned char nkey = buf[4 + nlen - 1];
            bool ok = true, has_ch = false;
            for (size_t j = 0; j < nlen; ++j) {
                unsigned char dec = (unsigned char)(buf[4 + j] ^ nkey);
                if (dec == 0)
                    break;
                if (dec < 0x20 || dec == 0x7F) {
                    ok = false;
                    break;
                }
                has_ch = true;
            }
            if (!ok || !has_ch)
                continue;
            uint64_t a0 = read_le32(buf + 4 + nlen);
            uint64_t b0 = read_le32(buf + 4 + nlen + 4);
            uint64_t a1 = read_le32(buf + 4 + esz + nlen);
            uint64_t b1 = read_le32(buf + 4 + esz + nlen + 4);
            for (int off_first = 0; off_first <= 1; ++off_first) {
                uint64_t raw_off0 = off_first ? a0 : b0;
                uint64_t raw_sz0  = off_first ? b0 : a0;
                uint64_t raw_off1 = off_first ? a1 : b1;
                uint64_t raw_sz1  = off_first ? b1 : a1;
                uint64_t off_key = raw_off0 ^ hdr_end;
                uint64_t off1 = raw_off1 ^ off_key;
                if (off1 < hdr_end || off1 > file_len)
                    continue;
                uint64_t sz0 = off1 - hdr_end;
                uint64_t sz_key = raw_sz0 ^ sz0;
                uint64_t sz1 = raw_sz1 ^ sz_key;
                if (off1 + sz1 <= file_len) {
                    if (count_u == 2 && off1 + sz1 == file_len)
                        return true;
                    if (count_u >= 3 && avail >= esz * 3) {
                        uint64_t raw_off2 = off_first
                            ? read_le32(buf + 4 + esz * 2 + nlen)
                            : read_le32(buf + 4 + esz * 2 + nlen + 4);
                        uint64_t off2 = raw_off2 ^ off_key;
                        if (off2 == off1 + sz1 && off2 <= file_len)
                            return true;
                    }
                }
            }
        } else if (count_u == 1 && avail >= esz) {
            if (buf[4 + nlen - 1] != 0 || buf[4] == 0)
                continue;
            bool ok = true;
            for (size_t j = 0; j < nlen; ++j) {
                unsigned char c = buf[4 + j];
                if (c == 0)
                    break;
                if (c < 0x20 || c == 0x7F) {
                    ok = false;
                    break;
                }
            }
            if (!ok)
                continue;
            uint64_t a = read_le32(buf + 4 + nlen);
            uint64_t b = read_le32(buf + 4 + nlen + 4);
            if ((b == hdr_end && b + a == file_len) || (a == hdr_end && a + b == file_len))
                return true;
        }
    }
    return false;
}

static bool is_ai6_exact(const char *n)
{
    return !strncasecmp(n, "ai6win", 6) ||
           !strcasecmp(n, "ai6.exe") ||
           !strcasecmp(n, "xermaoarchive.bin") ||
           !strcasecmp(n, "layer.arc");
}

static bool is_ai5_exact(const char *n)
{
    if (!strncasecmp(n, "ai5win", 6) || !strncasecmp(n, "ai5eng", 6))
        return true;
    static const char *const k_ai5_exact[] = {
        "ai5chn.exe", "ai5chn.ini", "ai5sdl2.ini",
        "hagesaku.ini", "kisakudvd.ini", "syuusaku.ini", "shuusaku.ini",
        "syuusaku.exe", "shuusaku.exe", "aiwin.ini", "fanclub.ini",
        "mes.dat", "pic.dat", "seq.dat", "movie.dat",
        "bgm.awd", "se.awd", "sysse.awd", "voice.awd",
        "bgm.awf", "se.awf", "voice.awf",
        "meschn.arc", "bgchn.arc", "script.arc", "scriph.arc",
        "bitmap.arc", "gcc.arc", "sequence.arc", "priv.arc",
        "event.arc", "every.arc", "voicemen.arc", "voicegirls.arc",
        "voiceother.arc", "voice1.arc", "voice2.arc", "voice3.arc",
    };
    for (size_t i = 0; i < sizeof(k_ai5_exact) / sizeof(*k_ai5_exact); ++i)
        if (!strcasecmp(n, k_ai5_exact[i]))
            return true;
    return false;
}

static bool is_generic_ai5_arc(const char *n)
{
    return !strcasecmp(n, "bg.arc") || !strcasecmp(n, "bgm.arc") ||
           !strcasecmp(n, "pic.arc") || !strcasecmp(n, "seq.arc") ||
           !strcasecmp(n, "sysse.arc");
}

bool hub_has_explicit_engine_files(const char *dir, HubEngine engine)
{
    if (!dir || (unsigned)engine >= HUB_ENGINE_COUNT)
        return false;
    DIR *d = opendir(dir);
    if (!d)
        return false;

    bool has_layer = false, has_music = false, has_effect = false;
    char ini_candidates[8][HUB_PATH_SIZE];
    char arc_candidates[12][HUB_PATH_SIZE];
    size_t ini_count = 0, arc_count = 0;
    bool found_exact = false;

    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        const char *n = ent->d_name;
        if (n[0] == '.')
            continue;
        char full[HUB_PATH_SIZE];
        if ((size_t)snprintf(full, sizeof(full), "%s/%s", dir, n) >= sizeof(full))
            continue;
        if (!is_reg_file(full))
            continue;
        if (engine == HUB_AI6WIN) {
            if (is_ai6_exact(n)) {
                found_exact = true;
                break;
            }
            if (!strcasecmp(n, "layer.arc")) has_layer = true;
            if (!strcasecmp(n, "music.arc")) has_music = true;
            if (!strcasecmp(n, "effect.arc")) has_effect = true;
            if (has_suffix_ci(n, ".ini") && strcasecmp(n, "id.ini") && strcasecmp(n, "desktop.ini") &&
                ini_count < 8) {
                snprintf(ini_candidates[ini_count++], HUB_PATH_SIZE, "%s", full);
            }
            if ((!strcasecmp(n, "mes.arc") || !strcasecmp(n, "mes_cn.arc") ||
                 !strcasecmp(n, "mes_chs.arc") || !strcasecmp(n, "mes_sc.arc") ||
                 !strcasecmp(n, "data.arc") || is_generic_ai5_arc(n)) &&
                arc_count < 12) {
                snprintf(arc_candidates[arc_count++], HUB_PATH_SIZE, "%s", full);
            }
        } else {
            if (is_ai5_exact(n)) {
                found_exact = true;
                break;
            }
            if ((!strcasecmp(n, "mes.arc") || !strcasecmp(n, "data.arc") || is_generic_ai5_arc(n)) &&
                arc_count < 12) {
                snprintf(arc_candidates[arc_count++], HUB_PATH_SIZE, "%s", full);
            }
        }
    }
    closedir(d);

    if (found_exact)
        return true;

    if (engine == HUB_AI6WIN) {
        for (size_t i = 0; i < ini_count; ++i)
            if (looks_like_ai6_ini(ini_candidates[i]))
                return true;
        bool has_ai6_only_arcs = has_layer || (has_music && has_effect);
        for (size_t i = 0; i < arc_count; ++i) {
            if (looks_like_ai6_archive(arc_candidates[i]) == 1 &&
                (has_ai6_only_arcs || !looks_like_kisaku_anim_archive(arc_candidates[i])))
                return true;
        }
        return false;
    }

    for (size_t i = 0; i < arc_count; ++i)
        if (looks_like_ai5_archive(arc_candidates[i]))
            return true;
    return false;
}

bool hub_detect_elf_engine(const char *dir, HubEngine *engine_out)
{
    if (!dir || !engine_out)
        return false;
    DIR *d = opendir(dir);
    if (!d)
        return false;

    bool has_ai6 = false, has_ai5 = false;
    bool has_layer_arc = false, has_music_arc = false, has_effect_arc = false;
    bool has_rapidfire_arc = false, has_generic_arc = false, has_loose_ai5 = false;
    char mes_arc[HUB_PATH_SIZE] = {0};
    char data_arc[HUB_PATH_SIZE] = {0};
    char loose_mes[HUB_PATH_SIZE] = {0};
    char generic_arcs[6][HUB_PATH_SIZE];
    char other_arcs[8][HUB_PATH_SIZE];
    char ini_candidates[8][HUB_PATH_SIZE];
    size_t generic_count = 0, other_arc_count = 0, ini_count = 0;

    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        const char *n = ent->d_name;
        if (n[0] == '.')
            continue;
        char full[HUB_PATH_SIZE];
        if ((size_t)snprintf(full, sizeof(full), "%s/%s", dir, n) >= sizeof(full))
            continue;
        if (!is_reg_file(full))
            continue;
        if (is_ai6_exact(n))
            has_ai6 = true;
        if (is_ai5_exact(n))
            has_ai5 = true;
        if (!strcasecmp(n, "layer.arc"))
            has_layer_arc = true;
        if (!strcasecmp(n, "music.arc"))
            has_music_arc = true;
        if (!strcasecmp(n, "effect.arc"))
            has_effect_arc = true;
        if (!strcasecmp(n, "rapidfire.arc"))
            has_rapidfire_arc = true;
        if (!strcasecmp(n, "mes.arc") || !strcasecmp(n, "mes_cn.arc") ||
            !strcasecmp(n, "mes_chs.arc") || !strcasecmp(n, "mes_sc.arc")) {
            if (!mes_arc[0] || !strcasecmp(n, "mes.arc"))
                snprintf(mes_arc, sizeof(mes_arc), "%s", full);
        } else if (!strcasecmp(n, "data.arc")) {
            if (!data_arc[0])
                snprintf(data_arc, sizeof(data_arc), "%s", full);
        } else if (is_generic_ai5_arc(n)) {
            has_generic_arc = true;
            if (generic_count < 6)
                snprintf(generic_arcs[generic_count++], HUB_PATH_SIZE, "%s", full);
        } else if (has_suffix_ci(n, ".arc") && other_arc_count < 8) {
            snprintf(other_arcs[other_arc_count++], HUB_PATH_SIZE, "%s", full);
        }
        if (has_suffix_ci(n, ".ini") && strcasecmp(n, "id.ini") && strcasecmp(n, "desktop.ini") &&
            ini_count < 8) {
            snprintf(ini_candidates[ini_count++], HUB_PATH_SIZE, "%s", full);
        }
        if (!strcasecmp(n, "start.mes") || !strcasecmp(n, "main.mes")) {
            if (!loose_mes[0] || !strcasecmp(n, "start.mes"))
                snprintf(loose_mes, sizeof(loose_mes), "%s", full);
            has_loose_ai5 = true;
        } else if (has_suffix_ci(n, ".gpx") || has_suffix_ci(n, ".gp8") ||
                   has_suffix_ci(n, ".gcc") || has_suffix_ci(n, ".g24") ||
                   has_suffix_ci(n, ".akb")) {
            has_loose_ai5 = true;
        }
    }
    closedir(d);

    if (has_ai6) {
        *engine_out = HUB_AI6WIN;
        return true;
    }
    if (has_ai5) {
        *engine_out = HUB_AI5WIN;
        return true;
    }
    for (size_t i = 0; i < ini_count; ++i) {
        if (looks_like_ai6_ini(ini_candidates[i])) {
            *engine_out = HUB_AI6WIN;
            return true;
        }
    }

    bool has_ai6_only_arcs = has_layer_arc || (has_music_arc && has_effect_arc);
    const char *probes[8];
    size_t probe_count = 0;
    if (mes_arc[0]) probes[probe_count++] = mes_arc;
    if (data_arc[0]) probes[probe_count++] = data_arc;
    for (size_t i = 0; i < generic_count && probe_count < 8; ++i)
        probes[probe_count++] = generic_arcs[i];

    int mes_ai6 = -1;
    bool mes_kisaku_anim = false;
    for (size_t i = 0; i < probe_count; ++i) {
        int is6 = looks_like_ai6_archive(probes[i]);
        if (probes[i] == mes_arc)
            mes_ai6 = is6;
        if (is6 == 1) {
            bool is_kisaku = !has_ai6_only_arcs && looks_like_kisaku_anim_archive(probes[i]);
            if (probes[i] == mes_arc)
                mes_kisaku_anim = is_kisaku;
            if (!is_kisaku) {
                *engine_out = HUB_AI6WIN;
                return true;
            }
        }
    }

    if (mes_arc[0] && (mes_ai6 == 0 || mes_kisaku_anim)) {
        *engine_out = HUB_AI5WIN;
        return true;
    }
    if (data_arc[0] && looks_like_ai5_archive(data_arc)) {
        *engine_out = HUB_AI5WIN;
        return true;
    }
    if (has_music_arc && has_effect_arc && !has_rapidfire_arc) {
        bool any_ai6_arc = has_layer_arc;
        for (size_t i = 0; !any_ai6_arc && i < other_arc_count; ++i)
            if (looks_like_ai6_archive(other_arcs[i]) == 1)
                any_ai6_arc = true;
        if (any_ai6_arc) {
            *engine_out = HUB_AI6WIN;
            return true;
        }
    }
    if (loose_mes[0] && looks_like_ai6_script(loose_mes)) {
        *engine_out = HUB_AI6WIN;
        return true;
    }
    if (has_generic_arc || has_loose_ai5) {
        *engine_out = HUB_AI5WIN;
        return true;
    }
    return false;
}

bool hub_validate_engine_dir(const char *dir, HubEngine engine, char *reason, size_t reason_size)
{
    HubEngine detected = HUB_AI5WIN;
    struct stat st;
    if (!dir || stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
        if (reason && reason_size)
            snprintf(reason, reason_size, "Cannot open the game folder");
        return false;
    }
    if (!hub_detect_elf_engine(dir, &detected)) {
        if (reason && reason_size) {
            snprintf(reason, reason_size, "%s",
                     engine == HUB_AI6WIN
                         ? "No readable AI6WIN archives or INI found"
                         : "No readable AI5WIN archives, INI, or MES scripts found");
        }
        return false;
    }
    if (detected != engine) {
        if (reason && reason_size) {
            snprintf(reason, reason_size, "Game folder is %s, not %s",
                     hub_engines[detected].label, hub_engines[engine].label);
        }
        return false;
    }
    return true;
}

static bool dir_has_doukyuusei2_dl_arc(const char *dir, char arcs[][HUB_PATH_SIZE], size_t arc_count)
{
    (void)dir;
    for (size_t i = 0; i < arc_count; ++i)
        if (looks_like_doukyuusei2_dl_archive(arcs[i]))
            return true;
    return false;
}

static bool dir_has_kisaku_anim_arc(char arcs[][HUB_PATH_SIZE], size_t arc_count)
{
    for (size_t i = 0; i < arc_count; ++i)
        if (looks_like_kisaku_anim_archive(arcs[i]))
            return true;
    return false;
}

static bool read_marker_slug(const char *dir, char slug[64])
{
    static const char *const markers[] = {HUB_ONLINE_SLUG_MARKER, HUB_ONLINE_MARKER};
    slug[0] = '\0';
    for (size_t i = 0; i < sizeof(markers) / sizeof(*markers); ++i) {
        char path[HUB_PATH_SIZE];
        if ((size_t)snprintf(path, sizeof(path), "%s/%s", dir, markers[i]) < sizeof(path) &&
            read_small_text(path, slug, 64) && slug[0])
            return true;
    }
    return false;
}

static bool detect_ai5_from_ini_titles(char inis[][HUB_PATH_SIZE], size_t ini_count, char out[64])
{
    static const struct { const char *needle; const char *id; } title_map[] = {
        {"YU-NO - The Girl that Chants Love at the Edge of the World", "yuno-eng"},
        {"この世の果てで恋を唄う少女YU-NO", "yuno"},
        {"～この世の果てで恋を唄う少女～", "yuno"},
        {"ｼｬﾝｸﾞﾘﾗ2", "shangrlia2"},
        {"シャングリラ2", "shangrlia2"},
        {"ｼｬﾝｸﾞﾘﾗ", "shangrlia"},
        {"Isaku98", "isaku"},
        {"遺作９８", "isaku"},
        {"AISHIMAI", "aishimai"},
        {"DOUKYUSEI", "doukyuusei"},
        {"同級生２", "doukyuusei2"},
        {"Be-Yond", "beyond"},
        {"下級生", "kakyuusei"},
        {"臭作", "shuusaku"},
        {"Refrain Blue", "refrain_blue"},
        {"リフレインブルー", "refrain_blue"},
    };
    for (size_t i = 0; i < ini_count; ++i) {
        FILE *fp = fopen(inis[i], "rb");
        if (!fp)
            continue;
        unsigned char raw[4096];
        size_t n = fread(raw, 1, sizeof(raw), fp);
        fclose(fp);
        if (n == 0)
            continue;
        char text[4096];
        decode_ini_text(raw, n, text, sizeof(text));
        char *saveptr = NULL;
        for (char *line = strtok_r(text, "\r\n", &saveptr); line; line = strtok_r(NULL, "\r\n", &saveptr)) {
            while (*line == ' ' || *line == '\t')
                ++line;
            if (!*line || *line == ';' || *line == '#')
                continue;
            char *eq = strchr(line, '=');
            if (!eq)
                continue;
            *eq = '\0';
            char *k = line;
            char *kend = eq;
            while (kend > k && (kend[-1] == ' ' || kend[-1] == '\t'))
                *--kend = '\0';
            if (strcasecmp(k, "title") != 0 && strcasecmp(k, "apptitle") != 0 && strcasecmp(k, "name") != 0)
                continue;
            char *v = eq + 1;
            while (*v == ' ' || *v == '\t' || *v == '"')
                ++v;
            size_t vl = strlen(v);
            while (vl > 0 && (v[vl - 1] == ' ' || v[vl - 1] == '\t' || v[vl - 1] == '"'))
                v[--vl] = '\0';
            for (size_t m = 0; m < sizeof(title_map) / sizeof(*title_map); ++m) {
                if (!strcasecmp(v, title_map[m].needle) || contains_icase(v, title_map[m].needle)) {
                    snprintf(out, 64, "%s", title_map[m].id);
                    return true;
                }
            }
        }
    }
    return false;
}

bool hub_detect_ai5_game_id(const char *dir, const char *folder_name, char out[64])
{
    if (!out)
        return false;
    out[0] = '\0';
    if (dir && hub_game_ai5_edition_get(dir, out) && out[0])
        return true;

    bool has_ai5eng = false;
    bool has_shuusaku = false;
    bool has_event_arc = false, has_every_arc = false;
    bool has_voicemen = false, has_voicegirls = false;
    bool has_voice1 = false, has_voice2 = false, has_voice3 = false;
    bool has_savedatsui3 = false, has_aa_mj_voice = false, has_ha_voice = false, has_gcc_arc = false;
    bool has_shangrlia2_file = false;
    bool has_kisaku_aiwin = false, has_kisaku_anim_ext = false;
    bool has_ai6_only_arcs = false, has_music = false, has_effect = false, has_layer = false;
    char arc_paths[8][HUB_PATH_SIZE];
    char ini_paths[6][HUB_PATH_SIZE];
    size_t arc_count = 0, ini_count = 0;

    if (dir) {
        DIR *d = opendir(dir);
        if (d) {
            struct dirent *ent;
            while ((ent = readdir(d)) != NULL) {
                const char *n = ent->d_name;
                if (n[0] == '.')
                    continue;
                char full[HUB_PATH_SIZE];
                if ((size_t)snprintf(full, sizeof(full), "%s/%s", dir, n) >= sizeof(full))
                    continue;
                if (is_dir_entry(full)) {
                    if (!strcasecmp(n, "savedatsui3"))
                        has_savedatsui3 = true;
                    continue;
                }
                if (!is_reg_file(full))
                    continue;
                if (!strcasecmp(n, "ai5eng.exe") || !strcasecmp(n, "ai5eng.ini"))
                    has_ai5eng = true;
                if (!strcasecmp(n, "syuusaku.ini") || !strcasecmp(n, "shuusaku.ini") ||
                    !strcasecmp(n, "syuusaku.exe") || !strcasecmp(n, "shuusaku.exe"))
                    has_shuusaku = true;
                if (!strcasecmp(n, "event.arc")) has_event_arc = true;
                if (!strcasecmp(n, "every.arc")) has_every_arc = true;
                if (!strcasecmp(n, "voicemen.arc")) has_voicemen = true;
                if (!strcasecmp(n, "voicegirls.arc")) has_voicegirls = true;
                if (!strcasecmp(n, "voice1.arc")) has_voice1 = true;
                if (!strcasecmp(n, "voice2.arc")) has_voice2 = true;
                if (!strcasecmp(n, "voice3.arc")) has_voice3 = true;
                if (!strcasecmp(n, "aa_mj_voice.arc")) has_aa_mj_voice = true;
                if (!strcasecmp(n, "ha_voice.arc")) has_ha_voice = true;
                if (!strcasecmp(n, "gcc.arc")) has_gcc_arc = true;
                if (!strcasecmp(n, "layer.arc")) has_layer = true;
                if (!strcasecmp(n, "music.arc")) has_music = true;
                if (!strcasecmp(n, "effect.arc")) has_effect = true;
                if (contains_icase(n, "shangrlia2"))
                    has_shangrlia2_file = true;
                if (!strcasecmp(n, "mes.dat") || !strcasecmp(n, "pic.dat") || !strcasecmp(n, "seq.dat") ||
                    !strcasecmp(n, "kisakudvd.ini") || !strcasecmp(n, "kisakudvd.exe") ||
                    !strcasecmp(n, "script.arc") || !strcasecmp(n, "scriph.arc") ||
                    has_suffix_ci(n, ".awd") || has_suffix_ci(n, ".awf"))
                    has_kisaku_aiwin = true;
                if (has_suffix_ci(n, ".g24") || has_suffix_ci(n, ".akb") || has_suffix_ci(n, ".gcc"))
                    has_kisaku_anim_ext = true;
                if (has_suffix_ci(n, ".arc") && arc_count < 8) {
                    /* Prioritize mes.arc / data.arc / bg.arc at front */
                    if ((!strcasecmp(n, "mes.arc") || !strcasecmp(n, "data.arc") || !strcasecmp(n, "bg.arc")) &&
                        arc_count > 0) {
                        memcpy(arc_paths[arc_count++], arc_paths[0], HUB_PATH_SIZE);
                        snprintf(arc_paths[0], HUB_PATH_SIZE, "%s", full);
                    } else {
                        snprintf(arc_paths[arc_count++], HUB_PATH_SIZE, "%s", full);
                    }
                }
                if ((has_suffix_ci(n, ".ini") || has_suffix_ci(n, ".cini")) &&
                    strcasecmp(n, "ai5sdl2.ini") && strcasecmp(n, "desktop.ini") &&
                    ini_count < 6) {
                    snprintf(ini_paths[ini_count++], HUB_PATH_SIZE, "%s", full);
                }
            }
            closedir(d);
        }
    }
    has_ai6_only_arcs = has_layer || (has_music && has_effect);

    /* Unambiguous file-level fingerprints (mirrors GameCatalog.kt detectAi5GameId) */
    if (has_ai5eng) {
        snprintf(out, 64, "yuno-eng");
        return true;
    }
    if (has_shuusaku) {
        snprintf(out, 64, "shuusaku");
        return true;
    }
    if (has_event_arc && has_every_arc) {
        snprintf(out, 64, "kakyuusei");
        return true;
    }
    if (has_voicemen || has_voicegirls || (has_voice1 && has_voice2 && has_voice3)) {
        snprintf(out, 64, "refrain_blue");
        return true;
    }
    if (has_savedatsui3 || has_aa_mj_voice || (has_ha_voice && has_gcc_arc)) {
        snprintf(out, 64, "datsuijan3");
        return true;
    }

    const char *hint = folder_name;
    if ((!hint || !*hint) && dir) {
        const char *slash = strrchr(dir, '/');
        hint = slash ? slash + 1 : dir;
    }

    const ElfCatalogItem *item = NULL;
    if (dir) {
        char slug[64];
        if (read_marker_slug(dir, slug))
            item = hub_catalog_find(slug);
    }
    if (!item && hint && *hint)
        item = hub_catalog_match_name(hint);

    if (item && item->ai5_game_id && item->ai5_game_id[0]) {
        if (!strcmp(item->id, "yuno")) {
            char ini_id[64] = {0};
            if (detect_ai5_from_ini_titles(ini_paths, ini_count, ini_id) && !strcmp(ini_id, "yuno-eng")) {
                snprintf(out, 64, "yuno-eng");
                return true;
            }
            if (hint && (contains_icase(hint, "yuno-eng") || contains_icase(hint, "yuno eng") ||
                         contains_icase(hint, "ai5eng"))) {
                snprintf(out, 64, "yuno-eng");
                return true;
            }
            snprintf(out, 64, "yuno");
            return true;
        }
        if (!strcmp(item->id, "shangrlia")) {
            if (has_shangrlia2_file ||
                (hint && (contains_icase(hint, "shangrlia2") || contains_icase(hint, "shangrlia 2") ||
                          strstr(hint, "ｼｬﾝｸﾞﾘﾗ2") || strstr(hint, "シャングリラ2")))) {
                snprintf(out, 64, "shangrlia2");
                return true;
            }
            snprintf(out, 64, "shangrlia");
            return true;
        }
        if (!strcmp(item->id, "doukyuusei2")) {
            if (dir_has_doukyuusei2_dl_arc(dir, arc_paths, arc_count) ||
                (hint && (contains_icase(hint, "doukyuusei2-dl") || contains_icase(hint, "dmm") ||
                          strstr(hint, "復刻") || contains_icase(hint, " dl")))) {
                snprintf(out, 64, "doukyuusei2-dl");
                return true;
            }
            snprintf(out, 64, "doukyuusei2");
            return true;
        }
        if (!strcmp(item->id, "kisaku")) {
            if (dir_has_kisaku_anim_arc(arc_paths, arc_count)) {
                snprintf(out, 64, "kisaku-anim");
                return true;
            }
            if (has_kisaku_aiwin) {
                snprintf(out, 64, "kisaku");
                return true;
            }
            if (has_kisaku_anim_ext ||
                (hint && (contains_icase(hint, "anim") || strstr(hint, "アニメーション") ||
                          strstr(hint, "完全版")))) {
                snprintf(out, 64, "kisaku-anim");
                return true;
            }
            snprintf(out, 64, "kisaku");
            return true;
        }
        snprintf(out, 64, "%s", item->ai5_game_id);
        return true;
    }

    if (detect_ai5_from_ini_titles(ini_paths, ini_count, out))
        return true;
    if (dir_has_doukyuusei2_dl_arc(dir, arc_paths, arc_count)) {
        snprintf(out, 64, "doukyuusei2-dl");
        return true;
    }
    if (!has_ai6_only_arcs && dir_has_kisaku_anim_arc(arc_paths, arc_count)) {
        snprintf(out, 64, "kisaku-anim");
        return true;
    }
    if (has_shangrlia2_file ||
        (hint && (contains_icase(hint, "shangrlia2") || contains_icase(hint, "shangrlia 2")))) {
        snprintf(out, 64, "shangrlia2");
        return true;
    }
    return false;
}

bool hub_dir_has_cn_backup(const char *dir)
{
    if (!dir)
        return false;
    char path[HUB_PATH_SIZE];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, HUB_BACKUP_DIR);
    if (n <= 0 || (size_t)n >= sizeof(path))
        return false;
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* =========================================================================
 * Global Hub Settings
 * ========================================================================= */

void hub_audio_mixer_defaults(HubAudioMixerConfig *cfg)
{
    if (!cfg)
        return;
    for (int i = 0; i < HUB_AUDIO_BUS_COUNT; ++i)
        cfg->volume_pct[i] = 100;
    cfg->mute_mask = 0;
}

void hub_audio_mixer_normalize(HubAudioMixerConfig *cfg)
{
    if (!cfg)
        return;
    for (int i = 0; i < HUB_AUDIO_BUS_COUNT; ++i) {
        if (cfg->volume_pct[i] < 0)
            cfg->volume_pct[i] = 0;
        if (cfg->volume_pct[i] > 100)
            cfg->volume_pct[i] = 100;
    }
    cfg->mute_mask &= (1u << HUB_AUDIO_BUS_COUNT) - 1u;
}

const char *hub_vsync_name(HubVsyncMode mode)
{
    switch (mode) {
    case HUB_VSYNC_ON:  return hub_tr("开启", "オン", "On");
    case HUB_VSYNC_OFF: return hub_tr("关闭", "オフ", "Off");
    default:            return hub_tr("自动", "自動", "Auto");
    }
}

const char *hub_filter_name(HubLibraryFilter filter)
{
    switch (filter) {
    case HUB_FILTER_FAVORITES: return hub_tr("收藏", "お気に入り", "Favorites");
    case HUB_FILTER_INSTALLED: return hub_tr("已安装", "導入済み", "Installed");
    default:                   return hub_tr("全部", "すべて", "All");
    }
}

void hub_settings_defaults(HubSettings *settings)
{
    if (!settings)
        return;
    *settings = (HubSettings){
        .sort = HUB_SORT_NAME,
        .language = HUB_LANG_AUTO,
        .theme = HUB_THEME_SYSTEM,
        .palette = HUB_PALETTE_INDIGO,
        .default_encoding = HUB_ENCODING_AUTO,
        .filter = HUB_FILTER_ALL,
        .vsync_mode = HUB_VSYNC_AUTO,
        .target_fps = 0,
    };
    hub_audio_mixer_defaults(&settings->audio);
}

static bool settings_path(const char *root, char out[HUB_PATH_SIZE])
{
    int n = snprintf(out, HUB_PATH_SIZE, "%s/settings.ini", root);
    return n > 0 && (size_t)n < HUB_PATH_SIZE;
}

static bool parse_int_strict(const char *s, long min_val, long max_val, long *out)
{
    if (!s || !*s || !out)
        return false;
    char *end = NULL;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno != 0 || !end || *end != '\0' || v < min_val || v > max_val)
        return false;
    *out = v;
    return true;
}

bool hub_settings_load(const char *root, HubSettings *settings)
{
    if (!root || !settings)
        return false;
    hub_settings_defaults(settings);
    char path[HUB_PATH_SIZE];
    if (!settings_path(root, path))
        return false;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return errno == ENOENT;
    char line[128];
    bool valid = true;
    while (fgets(line, sizeof(line), fp)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!line[0] || line[0] == '#')
            continue;
        char *eq = strchr(line, '=');
        if (!eq) {
            valid = false;
            continue;
        }
        *eq = '\0';
        const char *k = line;
        const char *v = eq + 1;
        long parsed = 0;
        if (!strcmp(k, "sort")) {
            if (!strcmp(v, "engine")) settings->sort = HUB_SORT_ENGINE;
            else if (!strcmp(v, "catalog")) settings->sort = HUB_SORT_CATALOG;
            else if (!strcmp(v, "name")) settings->sort = HUB_SORT_NAME;
            else valid = false;
        } else if (!strcmp(k, "language")) {
            if (!strcmp(v, "zh")) settings->language = HUB_LANG_ZH;
            else if (!strcmp(v, "ja")) settings->language = HUB_LANG_JA;
            else if (!strcmp(v, "en")) settings->language = HUB_LANG_EN;
            else if (!strcmp(v, "auto")) settings->language = HUB_LANG_AUTO;
            else valid = false;
        } else if (!strcmp(k, "theme")) {
            if (!strcmp(v, "light")) settings->theme = HUB_THEME_LIGHT;
            else if (!strcmp(v, "dark")) settings->theme = HUB_THEME_DARK;
            else if (!strcmp(v, "system")) settings->theme = HUB_THEME_SYSTEM;
            else valid = false;
        } else if (!strcmp(k, "palette")) {
            if (parse_int_strict(v, 0, HUB_PALETTE_COUNT - 1, &parsed))
                settings->palette = (HubPalette)parsed;
            else
                valid = false;
        } else if (!strcmp(k, "encoding")) {
            if (!strcasecmp(v, "auto"))
                settings->default_encoding = HUB_ENCODING_AUTO;
            else if (!strcasecmp(v, "cp932") || !strcasecmp(v, "sjis") || !strcasecmp(v, "shift-jis"))
                settings->default_encoding = HUB_ENCODING_CP932;
            else if (!strcasecmp(v, "cp936") || !strcasecmp(v, "gbk") || !strcasecmp(v, "gb2312"))
                settings->default_encoding = HUB_ENCODING_CP936;
            else if (!strcasecmp(v, "utf8") || !strcasecmp(v, "utf-8"))
                settings->default_encoding = HUB_ENCODING_UTF8;
            else
                valid = false;
        } else if (!strcmp(k, "filter")) {
            if (!strcmp(v, "all")) settings->filter = HUB_FILTER_ALL;
            else if (!strcmp(v, "favorites")) settings->filter = HUB_FILTER_FAVORITES;
            else if (!strcmp(v, "installed")) settings->filter = HUB_FILTER_INSTALLED;
            else valid = false;
        } else if (!strcmp(k, "vsync")) {
            if (!strcmp(v, "auto")) settings->vsync_mode = HUB_VSYNC_AUTO;
            else if (!strcmp(v, "on")) settings->vsync_mode = HUB_VSYNC_ON;
            else if (!strcmp(v, "off")) settings->vsync_mode = HUB_VSYNC_OFF;
            else valid = false;
        } else if (!strcmp(k, "target_fps")) {
            if (parse_int_strict(v, 0, 60, &parsed) && (parsed == 0 || parsed == 30 || parsed == 60))
                settings->target_fps = (int)parsed;
            else
                valid = false;
        } else if (!strcmp(k, "audio_master")) {
            if (parse_int_strict(v, 0, 100, &parsed)) settings->audio.volume_pct[HUB_AUDIO_BUS_MASTER] = (int)parsed;
            else valid = false;
        } else if (!strcmp(k, "audio_bgm")) {
            if (parse_int_strict(v, 0, 100, &parsed)) settings->audio.volume_pct[HUB_AUDIO_BUS_BGM] = (int)parsed;
            else valid = false;
        } else if (!strcmp(k, "audio_se")) {
            if (parse_int_strict(v, 0, 100, &parsed)) settings->audio.volume_pct[HUB_AUDIO_BUS_SE] = (int)parsed;
            else valid = false;
        } else if (!strcmp(k, "audio_voice")) {
            if (parse_int_strict(v, 0, 100, &parsed)) settings->audio.volume_pct[HUB_AUDIO_BUS_VOICE] = (int)parsed;
            else valid = false;
        } else if (!strcmp(k, "audio_mute")) {
            if (parse_int_strict(v, 0, 15, &parsed)) settings->audio.mute_mask = (unsigned)parsed;
            else valid = false;
        }
    }
    bool err = ferror(fp) != 0;
    fclose(fp);
    if (err || !valid) {
        hub_settings_defaults(settings);
        return false;
    }
    hub_audio_mixer_normalize(&settings->audio);
    return true;
}

bool hub_settings_save(const char *root, const HubSettings *settings)
{
    if (!root || !settings || !hub_mkdir_p(root))
        return false;
    char path[HUB_PATH_SIZE];
    if (!settings_path(root, path))
        return false;
    const char *sort_str = settings->sort == HUB_SORT_ENGINE ? "engine"
                         : settings->sort == HUB_SORT_CATALOG ? "catalog" : "name";
    const char *lang_str = settings->language == HUB_LANG_ZH ? "zh"
                         : settings->language == HUB_LANG_JA ? "ja"
                         : settings->language == HUB_LANG_EN ? "en" : "auto";
    const char *theme_str = settings->theme == HUB_THEME_LIGHT ? "light"
                          : settings->theme == HUB_THEME_DARK ? "dark" : "system";
    const char *filter_str = settings->filter == HUB_FILTER_FAVORITES ? "favorites"
                           : settings->filter == HUB_FILTER_INSTALLED ? "installed" : "all";
    const char *vsync_str = settings->vsync_mode == HUB_VSYNC_ON ? "on"
                          : settings->vsync_mode == HUB_VSYNC_OFF ? "off" : "auto";
    int fps = (settings->target_fps == 30 || settings->target_fps == 60) ? settings->target_fps : 0;
    HubAudioMixerConfig audio = settings->audio;
    hub_audio_mixer_normalize(&audio);

    char buf[512];
    int n = snprintf(buf, sizeof(buf),
                     "sort=%s\nlanguage=%s\ntheme=%s\npalette=%d\nencoding=%s\n"
                     "filter=%s\nvsync=%s\ntarget_fps=%d\n"
                     "audio_master=%d\naudio_bgm=%d\naudio_se=%d\naudio_voice=%d\naudio_mute=%u\n",
                     sort_str, lang_str, theme_str, (int)settings->palette,
                     hub_text_encoding_cli(settings->default_encoding),
                     filter_str, vsync_str, fps,
                     audio.volume_pct[HUB_AUDIO_BUS_MASTER],
                     audio.volume_pct[HUB_AUDIO_BUS_BGM],
                     audio.volume_pct[HUB_AUDIO_BUS_SE],
                     audio.volume_pct[HUB_AUDIO_BUS_VOICE],
                     audio.mute_mask);
    return n > 0 && (size_t)n < sizeof(buf) && hub_atomic_write_file(path, buf, (size_t)n);
}

/* =========================================================================
 * Favorites Persistence (favorites.txt)
 * ========================================================================= */

static bool favorites_path(const char *root, char out[HUB_PATH_SIZE])
{
    int n = snprintf(out, HUB_PATH_SIZE, "%s/favorites.txt", root);
    return n > 0 && (size_t)n < HUB_PATH_SIZE;
}

void hub_favorites_free(HubFavorites *favs)
{
    if (!favs)
        return;
    for (size_t i = 0; i < favs->count; ++i)
        free(favs->ids[i]);
    free(favs->ids);
    favs->ids = NULL;
    favs->count = 0;
}

bool hub_favorites_contains(const HubFavorites *favs, const char *instance_id)
{
    if (!favs || !instance_id || !*instance_id)
        return false;
    for (size_t i = 0; i < favs->count; ++i) {
        if (favs->ids[i] && strcmp(favs->ids[i], instance_id) == 0)
            return true;
    }
    return false;
}

bool hub_favorites_load(const char *root, HubFavorites *favs)
{
    if (!root || !favs)
        return false;
    hub_favorites_free(favs);
    char path[HUB_PATH_SIZE];
    if (!favorites_path(root, path))
        return false;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return errno == ENOENT;
    char line[HUB_ID_SIZE + 8];
    size_t cap = 0;
    while (fgets(line, sizeof(line), fp)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!line[0] || hub_favorites_contains(favs, line))
            continue;
        if (favs->count == cap) {
            size_t next = cap ? cap * 2 : 16;
            char **grown = realloc(favs->ids, next * sizeof(*grown));
            if (!grown) {
                fclose(fp);
                hub_favorites_free(favs);
                return false;
            }
            favs->ids = grown;
            cap = next;
        }
        char *dup = strdup(line);
        if (!dup) {
            fclose(fp);
            hub_favorites_free(favs);
            return false;
        }
        favs->ids[favs->count++] = dup;
    }
    bool err = ferror(fp) != 0;
    fclose(fp);
    if (err) {
        hub_favorites_free(favs);
        return false;
    }
    return true;
}

bool hub_favorites_save(const char *root, const HubFavorites *favs)
{
    if (!root || !favs || !hub_mkdir_p(root))
        return false;
    char path[HUB_PATH_SIZE];
    if (!favorites_path(root, path))
        return false;
    size_t total = 0;
    for (size_t i = 0; i < favs->count; ++i) {
        if (favs->ids[i] && favs->ids[i][0])
            total += strlen(favs->ids[i]) + 1;
    }
    char *buf = malloc(total + 1);
    if (!buf)
        return false;
    size_t pos = 0;
    for (size_t i = 0; i < favs->count; ++i) {
        if (favs->ids[i] && favs->ids[i][0]) {
            size_t len = strlen(favs->ids[i]);
            memcpy(buf + pos, favs->ids[i], len);
            pos += len;
            buf[pos++] = '\n';
        }
    }
    buf[pos] = '\0';
    bool ok = hub_atomic_write_file(path, buf, pos);
    free(buf);
    return ok;
}

bool hub_favorites_toggle(const char *root, HubFavorites *favs, const char *instance_id)
{
    if (!root || !favs || !instance_id || !*instance_id)
        return false;
    for (size_t i = 0; i < favs->count; ++i) {
        if (favs->ids[i] && strcmp(favs->ids[i], instance_id) == 0) {
            free(favs->ids[i]);
            if (i + 1 < favs->count)
                memmove(&favs->ids[i], &favs->ids[i + 1], (favs->count - i - 1) * sizeof(*favs->ids));
            favs->count--;
            return hub_favorites_save(root, favs);
        }
    }
    char *dup = strdup(instance_id);
    if (!dup)
        return false;
    char **grown = realloc(favs->ids, (favs->count + 1) * sizeof(*grown));
    if (!grown) {
        free(dup);
        return false;
    }
    favs->ids = grown;
    favs->ids[favs->count++] = dup;
    return hub_favorites_save(root, favs);
}

/* =========================================================================
 * Handoff Protocol (hub.request / hub.return)
 * ========================================================================= */

static bool handoff_path(const char *root, bool returning, char out[HUB_PATH_SIZE])
{
    int n = snprintf(out, HUB_PATH_SIZE, "%s/%s", root, returning ? "hub.return" : "hub.request");
    return n > 0 && (size_t)n < HUB_PATH_SIZE;
}

bool hub_handoff_parse(FILE *file, HubHandoff *handoff)
{
    if (!file || !handoff)
        return false;
    memset(handoff, 0, sizeof(*handoff));
    char header[64], eng_line[64], name_line[HUB_NAME_SIZE + 8], err_line[520];
    if (!fgets(header, sizeof(header), file) || strcmp(header, "elfhub-handoff 1\n") != 0)
        return false;
    if (!fgets(eng_line, sizeof(eng_line), file) || !fgets(name_line, sizeof(name_line), file))
        return false;
    eng_line[strcspn(eng_line, "\r\n")] = '\0';
    name_line[strcspn(name_line, "\r\n")] = '\0';

    HubEngine engine = HUB_ENGINE_COUNT;
    for (unsigned i = 0; i < HUB_ENGINE_COUNT; ++i) {
        if (!strcmp(hub_engines[i].id, eng_line)) {
            engine = (HubEngine)i;
            break;
        }
    }
    if (engine == HUB_ENGINE_COUNT || !hub_game_init(&handoff->game, engine, name_line))
        return false;
    if (fgets(err_line, sizeof(err_line), file)) {
        err_line[strcspn(err_line, "\r\n")] = '\0';
        snprintf(handoff->error, sizeof(handoff->error), "%.*s", (int)(sizeof(handoff->error) - 1), err_line);
    }
    return !ferror(file);
}

bool hub_handoff_write(const char *root, bool returning, const HubHandoff *handoff)
{
    if (!root || !handoff || (unsigned)handoff->game.engine >= HUB_ENGINE_COUNT ||
        !valid_folder_name(handoff->game.name) || !hub_mkdir_p(root))
        return false;
    char path[HUB_PATH_SIZE];
    if (!handoff_path(root, returning, path))
        return false;
    char safe_err[512];
    size_t elen = strcspn(handoff->error, "\r\n");
    if (elen >= sizeof(safe_err))
        elen = sizeof(safe_err) - 1;
    memcpy(safe_err, handoff->error, elen);
    safe_err[elen] = '\0';

    char buf[1200];
    int n = snprintf(buf, sizeof(buf), "elfhub-handoff 1\n%s\n%s\n%s\n",
                     hub_engines[handoff->game.engine].id, handoff->game.name, safe_err);
    return n > 0 && (size_t)n < sizeof(buf) && hub_atomic_write_file(path, buf, (size_t)n);
}

bool hub_handoff_take(const char *root, bool returning, HubHandoff *handoff)
{
    char path[HUB_PATH_SIZE];
    if (!root || !handoff || !handoff_path(root, returning, path))
        return false;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return false;
    bool ok = hub_handoff_parse(fp, handoff);
    fclose(fp);
    unlink(path);
    return ok;
}

void hub_handoff_clear(const char *root, bool returning)
{
    char path[HUB_PATH_SIZE];
    if (root && handoff_path(root, returning, path))
        unlink(path);
}

/* =========================================================================
 * Dynamic NRO Directory Resolution (from argv[0])
 * ========================================================================= */

static char g_nro_dir[HUB_PATH_SIZE] = "sdmc:/switch";

void hub_set_nro_dir_from_argv0(const char *argv0)
{
    if (!argv0 || !*argv0)
        return;
    const char *slash = strrchr(argv0, '/');
    if (!slash)
        return;
    size_t len = (size_t)(slash - argv0);
    if (len == 0)
        return;
    if (!strncmp(argv0, "sdmc:/", 6)) {
        if (len < sizeof(g_nro_dir)) {
            memcpy(g_nro_dir, argv0, len);
            g_nro_dir[len] = '\0';
        }
    } else if (argv0[0] == '/') {
#ifdef __SWITCH__
        if (len + 5 < sizeof(g_nro_dir)) {
            memcpy(g_nro_dir, "sdmc:", 5);
            memcpy(g_nro_dir + 5, argv0, len);
            g_nro_dir[5 + len] = '\0';
        }
#else
        if (len < sizeof(g_nro_dir)) {
            memcpy(g_nro_dir, argv0, len);
            g_nro_dir[len] = '\0';
        }
#endif
    }
    size_t dlen = strlen(g_nro_dir);
    while (dlen > 1 && g_nro_dir[dlen - 1] == '/' &&
           !(dlen == 6 && !strncmp(g_nro_dir, "sdmc:/", 6)))
        g_nro_dir[--dlen] = '\0';
}

const char *hub_nro_dir(void)
{
    return g_nro_dir;
}

bool hub_nro_path(char out[HUB_PATH_SIZE], const char *filename)
{
    if (!out || !filename || !*filename)
        return false;
    return hub_join(out, HUB_PATH_SIZE, g_nro_dir, filename);
}

/* =========================================================================
 * Built-in 44-Game Catalog Lookups
 * ========================================================================= */

#ifdef ELFHUB_HAS_CATALOG
static int cmp_alias_key(const void *key, const void *entry)
{
    return strcmp((const char *)key, ((const OnlineSlugAlias *)entry)->alias);
}

static bool normalize_lookup_key(const char *name, char out[256])
{
    if (!name || !*name)
        return false;
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
        if (n + 1 >= 256)
            return false;
        if (*p >= 'A' && *p <= 'Z')
            out[n++] = (char)(*p - 'A' + 'a');
        else if (*p >= 0x80 || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9'))
            out[n++] = (char)*p;
    }
    out[n] = '\0';
    return n > 0;
}
#endif

size_t hub_catalog_count(void)
{
#ifdef ELFHUB_HAS_CATALOG
    return sizeof(elf_catalog_items) / sizeof(*elf_catalog_items);
#else
    return 0;
#endif
}

const ElfCatalogItem *hub_catalog_at(size_t index)
{
#ifdef ELFHUB_HAS_CATALOG
    size_t count = sizeof(elf_catalog_items) / sizeof(*elf_catalog_items);
    return index < count ? &elf_catalog_items[index] : NULL;
#else
    (void)index;
    return NULL;
#endif
}

const ElfCatalogItem *hub_catalog_find(const char *id)
{
#ifdef ELFHUB_HAS_CATALOG
    if (!id || !*id)
        return NULL;
    size_t count = sizeof(elf_catalog_items) / sizeof(*elf_catalog_items);
    for (size_t i = 0; i < count; ++i)
        if (!strcasecmp(elf_catalog_items[i].id, id))
            return &elf_catalog_items[i];
#else
    (void)id;
#endif
    return NULL;
}

const ElfCatalogItem *hub_catalog_match_name(const char *name)
{
#ifdef ELFHUB_HAS_CATALOG
    if (!name || !*name)
        return NULL;
    const ElfCatalogItem *direct = hub_catalog_find(name);
    if (direct)
        return direct;
    char key[256];
    if (!normalize_lookup_key(name, key))
        return NULL;
    const OnlineSlugAlias *found = bsearch(
        key, online_slug_aliases,
        sizeof(online_slug_aliases) / sizeof(*online_slug_aliases),
        sizeof(*online_slug_aliases), cmp_alias_key);
    return found ? hub_catalog_find(found->slug) : NULL;
#else
    (void)name;
    return NULL;
#endif
}

const char *hub_catalog_localized_title(const ElfCatalogItem *item)
{
    if (!item)
        return "";
    return hub_tr(item->title_zh, item->title_ja, item->title_en);
}

int hub_catalog_order_for_name(const char *name)
{
#ifdef ELFHUB_HAS_CATALOG
    const ElfCatalogItem *item = hub_catalog_match_name(name);
    if (item)
        return (int)(item - elf_catalog_items);
#else
    (void)name;
#endif
    return 10000;
}
