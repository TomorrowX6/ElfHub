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

static bool looks_like_ai6_ini(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return false;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[n] = '\0';
    return contains_icase(buf, "[Script]") &&
           (contains_icase(buf, "StartUp=") || contains_icase(buf, "Encode=") || contains_icase(buf, "Arc="));
}

static bool valid_ai6_name(const unsigned char *raw, size_t nlen, int obf_mode)
{
    if (nlen == 0 || nlen > 260)
        return false;
    bool has_dot = false;
    for (size_t k = 0; k < nlen; ++k) {
        unsigned b = raw[k];
        if (obf_mode == 1)
            b = (b - (unsigned)(nlen - k + 1)) & 0xFFu;
        else if (obf_mode == 2)
            b = (b - (unsigned)(nlen - k)) & 0xFFu;
        if (b < 0x20u || b == 0x7Fu)
            return false;
        if (b == '.')
            has_dot = true;
    }
    return has_dot;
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
                        size_t nlen = vhdr[4];
                        if (nlen == 0 || 5 + nlen + 12 > want)
                            continue;
                        if (!valid_ai6_name(vhdr + 5, nlen, modes[mi]))
                            continue;
                        size_t meta = 5 + nlen;
                        uint32_t packed = le ? read_le32(vhdr + meta) : read_be32(vhdr + meta);
                        uint32_t eoff   = le ? read_le32(vhdr + meta + 8) : read_be32(vhdr + meta + 8);
                        if ((packed > 0 && (uint64_t)eoff >= hdr_end && (uint64_t)eoff <= file_len &&
                             (uint64_t)packed <= file_len - (uint64_t)eoff) ||
                            (packed == 0 && (uint64_t)eoff <= file_len)) {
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

static bool looks_like_ai5_archive(const char *path)
{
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
    return !strcasecmp(n, "ai6win.exe") || !strcasecmp(n, "ai6win.ini") ||
           !strcasecmp(n, "ai6win_cn.exe") || !strcasecmp(n, "ai6win_cn.ini") ||
           !strcasecmp(n, "ai6win_chs.exe") || !strcasecmp(n, "ai6win_chs.ini") ||
           !strcasecmp(n, "xermaoarchive.bin") || !strcasecmp(n, "layer.arc") ||
           !strncasecmp(n, "ai6win", 6);
}

static bool is_ai5_exact(const char *n)
{
    return !strcasecmp(n, "ai5win.exe") || !strcasecmp(n, "ai5win.ini") ||
           !strcasecmp(n, "ai5eng.exe") || !strcasecmp(n, "ai5eng.ini") ||
           !strcasecmp(n, "ai5win_cn.exe") || !strcasecmp(n, "ai5win_chs.exe") ||
           !strcasecmp(n, "aiwin.ini") || !strcasecmp(n, "syuusaku.ini") ||
           !strcasecmp(n, "shuusaku.ini") || !strcasecmp(n, "kisakudvd.ini") ||
           !strcasecmp(n, "hagesaku.ini") || !strcasecmp(n, "fanclub.ini") ||
           !strncasecmp(n, "ai5win", 6) || !strncasecmp(n, "ai5eng", 6);
}

static bool is_generic_ai5_arc(const char *n)
{
    return !strcasecmp(n, "bg.arc") || !strcasecmp(n, "bgm.arc") ||
           !strcasecmp(n, "voice.arc") || !strcasecmp(n, "se.arc") ||
           !strcasecmp(n, "pic.arc") || !strcasecmp(n, "seq.arc") ||
           !strcasecmp(n, "sysse.arc") || !strcasecmp(n, "priv.arc") ||
           !strcasecmp(n, "chip.arc") || !strcasecmp(n, "cg.arc");
}

bool hub_detect_elf_engine(const char *dir, HubEngine *engine_out)
{
    if (!dir || !engine_out)
        return false;
    DIR *d = opendir(dir);
    if (!d)
        return false;

    bool has_ai6 = false, has_ai5 = false;
    bool has_music_arc = false, has_effect_arc = false, has_generic_arc = false;
    bool has_loose_ai5 = false;
    char mes_arc[HUB_PATH_SIZE] = {0};
    char data_arc[HUB_PATH_SIZE] = {0};
    char generic_arc[HUB_PATH_SIZE] = {0};
    char ini_candidates[8][HUB_PATH_SIZE];
    size_t ini_count = 0;

    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        const char *n = ent->d_name;
        if (n[0] == '.')
            continue;
        if (is_ai6_exact(n))
            has_ai6 = true;
        if (is_ai5_exact(n))
            has_ai5 = true;
        if (!strcasecmp(n, "music.arc"))
            has_music_arc = true;
        if (!strcasecmp(n, "effect.arc"))
            has_effect_arc = true;
        if (!strcasecmp(n, "mes.arc") || !strcasecmp(n, "mes_cn.arc") ||
            !strcasecmp(n, "mes_chs.arc") || !strcasecmp(n, "mes_sc.arc")) {
            if (!mes_arc[0])
                snprintf(mes_arc, sizeof(mes_arc), "%s/%s", dir, n);
        } else if (!strcasecmp(n, "data.arc")) {
            if (!data_arc[0])
                snprintf(data_arc, sizeof(data_arc), "%s/%s", dir, n);
        } else if (is_generic_ai5_arc(n)) {
            has_generic_arc = true;
            if (!generic_arc[0])
                snprintf(generic_arc, sizeof(generic_arc), "%s/%s", dir, n);
        }
        if (has_suffix_ci(n, ".ini") && strcasecmp(n, "id.ini") && strcasecmp(n, "desktop.ini") &&
            ini_count < 8) {
            snprintf(ini_candidates[ini_count++], HUB_PATH_SIZE, "%s/%s", dir, n);
        }
        if (!strcasecmp(n, "start.mes") || !strcasecmp(n, "main.mes") ||
            has_suffix_ci(n, ".gpx") || has_suffix_ci(n, ".gp8") ||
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
    const char *probes[3] = {mes_arc, data_arc, generic_arc};
    int mes_ai6 = -1;
    for (int i = 0; i < 3; ++i) {
        if (!probes[i][0])
            continue;
        int is6 = looks_like_ai6_archive(probes[i]);
        if (i == 0)
            mes_ai6 = is6;
        if (is6 == 1) {
            *engine_out = HUB_AI6WIN;
            return true;
        }
    }
    if (mes_arc[0] && mes_ai6 == 0) {
        *engine_out = HUB_AI5WIN;
        return true;
    }
    if (data_arc[0] && looks_like_ai5_archive(data_arc)) {
        *engine_out = HUB_AI5WIN;
        return true;
    }
    if (has_music_arc && has_effect_arc) {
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
    return true;
}

bool hub_detect_ai5_game_id(const char *dir, const char *folder_name, char out[64])
{
    if (!out)
        return false;
    out[0] = '\0';
    if (dir && hub_game_ai5_edition_get(dir, out) && out[0])
        return true;

    if (dir) {
        /* Check explicit online marker first */
        char marker[HUB_PATH_SIZE], slug[64];
        if ((size_t)snprintf(marker, sizeof(marker), "%s/%s", dir, HUB_ONLINE_MARKER) < sizeof(marker) &&
            read_small_text(marker, slug, sizeof(slug)) && slug[0]) {
            const ElfCatalogItem *item = hub_catalog_find(slug);
            if (item && item->ai5_game_id && item->ai5_game_id[0]) {
                snprintf(out, 64, "%s", item->ai5_game_id);
                /* Special check for YU-NO English edition */
                if (!strcmp(out, "yuno")) {
                    char eng[HUB_PATH_SIZE];
                    if ((size_t)snprintf(eng, sizeof(eng), "%s/AI5ENG.EXE", dir) < sizeof(eng) &&
                        access(eng, F_OK) == 0)
                        snprintf(out, 64, "yuno-eng");
                }
                return true;
            }
        }
        char eng[HUB_PATH_SIZE];
        if ((size_t)snprintf(eng, sizeof(eng), "%s/AI5ENG.EXE", dir) < sizeof(eng) &&
            access(eng, F_OK) == 0) {
            snprintf(out, 64, "yuno-eng");
            return true;
        }
        if ((size_t)snprintf(eng, sizeof(eng), "%s/ai5eng.exe", dir) < sizeof(eng) &&
            access(eng, F_OK) == 0) {
            snprintf(out, 64, "yuno-eng");
            return true;
        }
    }

    const char *hint = folder_name;
    if ((!hint || !*hint) && dir) {
        const char *slash = strrchr(dir, '/');
        hint = slash ? slash + 1 : dir;
    }
    if (hint && *hint) {
        const ElfCatalogItem *item = hub_catalog_match_name(hint);
        if (item && item->ai5_game_id && item->ai5_game_id[0]) {
            snprintf(out, 64, "%s", item->ai5_game_id);
            return true;
        }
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
    };
}

static bool settings_path(const char *root, char out[HUB_PATH_SIZE])
{
    int n = snprintf(out, HUB_PATH_SIZE, "%s/settings.ini", root);
    return n > 0 && (size_t)n < HUB_PATH_SIZE;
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
            int p = atoi(v);
            if (p >= 0 && p < HUB_PALETTE_COUNT) settings->palette = (HubPalette)p;
            else valid = false;
        } else if (!strcmp(k, "encoding")) {
            settings->default_encoding = parse_encoding(v);
        }
    }
    bool err = ferror(fp) != 0;
    fclose(fp);
    return !err && valid;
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
    char buf[256];
    int n = snprintf(buf, sizeof(buf),
                     "sort=%s\nlanguage=%s\ntheme=%s\npalette=%d\nencoding=%s\n",
                     sort_str, lang_str, theme_str, (int)settings->palette,
                     hub_text_encoding_cli(settings->default_encoding));
    return n > 0 && (size_t)n < sizeof(buf) && hub_atomic_write_file(path, buf, (size_t)n);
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
 * Built-in 44-Game Catalog Lookups
 * ========================================================================= */

#ifdef ELFHUB_HAS_CATALOG
static int cmp_alias_key(const void *key, const void *entry)
{
    return strcmp((const char *)key, ((const OnlineSlugAlias *)entry)->alias);
}

static bool normalize_lookup_key(const char *name, char out[128])
{
    if (!name || !*name)
        return false;
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
        if (n + 1 >= 128)
            break;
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
    char key[128];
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
