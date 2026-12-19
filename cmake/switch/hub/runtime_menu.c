#include "runtime_menu.h"
#include "model.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef __SWITCH__
#include <switch.h>
#endif

enum {
    PANEL_W = 580,
    PANEL_H = 380,
    VISIBLE_ROWS = 7,
    MAX_ROWS = 16,
    GLYPH_CACHE_SETS = 256,
    GLYPH_CACHE_WAYS = 4,
    GLYPH_CACHE_SLOTS = GLYPH_CACHE_SETS * GLYPH_CACHE_WAYS,
    MAX_FACES = 6,
};

typedef struct {
    uint32_t cp;
    int size;
    int adv;
    int left;
    int top;
    unsigned w;
    unsigned h;
    unsigned char *bmp;
    size_t cap;
    uint32_t stamp;
    bool valid;
} MenuGlyph;

typedef enum {
    MENU_PAGE_MAIN = 0,
    MENU_PAGE_AUDIO = 1
} MenuPage;

typedef struct {
    RuntimeMenuAction action;
    const char *label;
    char value[36];
    int bar_pct; /* -1 = no bar, 0..100 = draw audio slider bar */
    bool bar_muted;
    bool adjustable;
    bool confirm_needed;
    bool close_after;
} MenuRow;

static struct {
    bool initialized;
    bool open;
    bool wait_release;
    bool dirty;
    bool confirm_armed;
    RuntimeMenuAction confirm_action;
    MenuPage page;
    size_t focus;
    size_t top;
    size_t main_focus;
    size_t main_top;
    char engine_id[32];
    char game_name[128];
    char status[96];
    char toast[96];
    uint64_t toast_until_ms;
    uint64_t repeat_next_ms;
    unsigned repeat_dir;

    FT_Library ft_lib;
    FT_Face faces[MAX_FACES];
    int face_sizes[MAX_FACES];
    size_t face_count;
#ifdef __SWITCH__
    bool pl_open;
#endif
    MenuGlyph *glyphs;
    uint32_t glyph_clock;

    SDL_Surface *panel;
    SDL_Surface *toast_surf;
    SDL_Renderer *cached_ren;
    SDL_Texture *panel_tex;
    SDL_Texture *toast_tex;
    bool panel_tex_dirty;
    bool toast_dirty;
    bool toast_tex_dirty;
    bool last_presented_open;
    bool last_presented_toast;
} g_menu;

static uint64_t now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

static void add_face(FT_Face face)
{
    if (!face)
        return;
    if (g_menu.face_count >= MAX_FACES) {
        FT_Done_Face(face);
        return;
    }
    g_menu.faces[g_menu.face_count] = face;
    g_menu.face_sizes[g_menu.face_count] = 0;
    g_menu.face_count++;
}

static void ensure_fonts(void)
{
    if (g_menu.ft_lib)
        return;
    if (FT_Init_FreeType(&g_menu.ft_lib) != 0) {
        g_menu.ft_lib = NULL;
        return;
    }
    g_menu.glyphs = calloc(GLYPH_CACHE_SLOTS, sizeof(*g_menu.glyphs));
#ifdef __SWITCH__
    if (R_SUCCEEDED(plInitialize(PlServiceType_User))) {
        g_menu.pl_open = true;
        static const int order[] = {
            PlSharedFontType_Standard,
            PlSharedFontType_ChineseSimplified,
            PlSharedFontType_ExtChineseSimplified,
            PlSharedFontType_ChineseTraditional,
        };
        for (size_t i = 0; i < sizeof(order) / sizeof(*order); ++i) {
            PlFontData fd;
            FT_Face face = NULL;
            if (R_SUCCEEDED(plGetSharedFontByType(&fd, order[i])) &&
                FT_New_Memory_Face(g_menu.ft_lib, fd.address, fd.size, 0, &face) == 0)
                add_face(face);
        }
    }
    if (g_menu.face_count == 0) {
        static const char *const sd_fonts[] = {
            "sdmc:/switch/elfhub/assets/fonts/NotoSansCJK-Regular.ttc",
            "sdmc:/switch/elfhub/assets/fonts/Kosugi-Regular.ttf",
            "sdmc:/switch/elfhub/assets/fonts/DotGothic16-Regular.ttf",
        };
        for (size_t i = 0; i < sizeof(sd_fonts) / sizeof(*sd_fonts); ++i) {
            FT_Face face = NULL;
            if (FT_New_Face(g_menu.ft_lib, sd_fonts[i], 0, &face) == 0)
                add_face(face);
        }
    }
#else
    static const char *const host_fonts[] = {
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    };
    for (size_t i = 0; i < sizeof(host_fonts) / sizeof(*host_fonts); ++i) {
        FT_Face face = NULL;
        if (FT_New_Face(g_menu.ft_lib, host_fonts[i], 0, &face) == 0)
            add_face(face);
    }
#endif
}

static uint32_t decode_cp(const char **pp)
{
    const unsigned char *s = (const unsigned char *)*pp;
    unsigned char c0 = s[0];
    if (c0 < 0x80) { *pp += 1; return c0; }
    if ((c0 & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
        *pp += 2;
        return ((uint32_t)(c0 & 0x1F) << 6) | (uint32_t)(s[1] & 0x3F);
    }
    if ((c0 & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        *pp += 3;
        return ((uint32_t)(c0 & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (uint32_t)(s[2] & 0x3F);
    }
    if ((c0 & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
        *pp += 4;
        return ((uint32_t)(c0 & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) |
               ((uint32_t)(s[2] & 0x3F) << 6) | (uint32_t)(s[3] & 0x3F);
    }
    *pp += 1;
    return '?';
}

static const MenuGlyph *get_glyph(uint32_t cp, int size)
{
    if (!g_menu.ft_lib || g_menu.face_count == 0 || !g_menu.glyphs)
        return NULL;
    size_t set = (((size_t)cp * 2654435761u) ^ ((size_t)size * 40503u)) & (GLYPH_CACHE_SETS - 1);
    size_t base = set * GLYPH_CACHE_WAYS;
    MenuGlyph *victim = &g_menu.glyphs[base];
    uint32_t oldest = UINT32_MAX;
    for (size_t w_idx = 0; w_idx < GLYPH_CACHE_WAYS; ++w_idx) {
        MenuGlyph *cand = &g_menu.glyphs[base + w_idx];
        if (cand->valid && cand->cp == cp && cand->size == size) {
            cand->stamp = ++g_menu.glyph_clock;
            return cand;
        }
        if (!cand->valid) {
            victim = cand;
            oldest = 0;
        } else if (oldest != 0 && cand->stamp < oldest) {
            oldest = cand->stamp;
            victim = cand;
        }
    }
    MenuGlyph *g = victim;

    size_t chosen = 0;
    for (size_t i = 0; i < g_menu.face_count; ++i) {
        if (FT_Get_Char_Index(g_menu.faces[i], cp) != 0) {
            chosen = i;
            break;
        }
    }
    FT_Face face = g_menu.faces[chosen];
    if (g_menu.face_sizes[chosen] != size) {
        FT_Set_Pixel_Sizes(face, 0, (FT_UInt)size);
        g_menu.face_sizes[chosen] = size;
    }
    if (FT_Load_Char(face, cp, FT_LOAD_RENDER | FT_LOAD_NO_BITMAP) != 0)
        return NULL;
    FT_GlyphSlot slot = face->glyph;
    FT_Bitmap *bmp = &slot->bitmap;
    unsigned w = 0, h = 0;
    if (bmp->pixel_mode == FT_PIXEL_MODE_GRAY && bmp->buffer &&
        bmp->pitch >= 0 && (unsigned)bmp->pitch >= bmp->width &&
        bmp->width <= 0xffffu && bmp->rows <= 0xffffu) {
        w = bmp->width;
        h = bmp->rows;
    }
    size_t need = (size_t)w * (size_t)h;
    if (need > g->cap) {
        unsigned char *buf = realloc(g->bmp, need);
        if (!buf) {
            g->valid = false;
            return NULL;
        }
        g->bmp = buf;
        g->cap = need;
    }
    for (unsigned r = 0; r < h; ++r)
        memcpy(g->bmp + (size_t)r * w, bmp->buffer + (size_t)r * (size_t)bmp->pitch, w);
    g->cp = cp;
    g->size = size;
    g->adv = (int)(slot->advance.x >> 6);
    g->left = slot->bitmap_left;
    g->top = slot->bitmap_top;
    g->w = w;
    g->h = h;
    g->stamp = ++g_menu.glyph_clock;
    g->valid = true;
    return g;
}

static void surf_fill(SDL_Surface *s, int x, int y, int w, int h, Uint32 rgba)
{
    SDL_Rect r = {x, y, w, h};
    SDL_FillRect(s, &r, SDL_MapRGBA(s->format, (rgba >> 24) & 0xFF, (rgba >> 16) & 0xFF,
                                    (rgba >> 8) & 0xFF, rgba & 0xFF));
}

static void surf_border(SDL_Surface *s, int x, int y, int w, int h, int b, Uint32 rgba)
{
    surf_fill(s, x, y, w, b, rgba);
    surf_fill(s, x, y + h - b, w, b, rgba);
    surf_fill(s, x, y, b, h, rgba);
    surf_fill(s, x + w - b, y, b, h, rgba);
}

static void surf_text(SDL_Surface *s, int x, int y, int limit, int size, Uint32 rgb, const char *str)
{
    if (!s || !str || !*str)
        return;
    ensure_fonts();
    unsigned cr = (rgb >> 16) & 0xFF;
    unsigned cg = (rgb >> 8) & 0xFF;
    unsigned cb = rgb & 0xFF;
    while (*str && x < limit) {
        uint32_t cp = decode_cp(&str);
        const MenuGlyph *g = get_glyph(cp, size);
        if (!g) {
            x += size / 2;
            continue;
        }
        for (unsigned row = 0; row < g->h; ++row) {
            int py = y - g->top + (int)row;
            if (py < 0 || py >= s->h)
                continue;
            Uint8 *dst = (Uint8 *)s->pixels + py * s->pitch;
            const unsigned char *src = g->bmp + (size_t)row * g->w;
            for (unsigned col = 0; col < g->w; ++col) {
                int px = x + g->left + (int)col;
                if (px < 0 || px >= limit || px >= s->w)
                    continue;
                unsigned a = src[col];
                if (!a)
                    continue;
                Uint8 *p = dst + px * 4;
                unsigned inv = 255u - a;
                p[0] = (Uint8)((p[0] * inv + cr * a) / 255u);
                p[1] = (Uint8)((p[1] * inv + cg * a) / 255u);
                p[2] = (Uint8)((p[2] * inv + cb * a) / 255u);
                p[3] = 255;
            }
        }
        x += g->adv > 0 ? g->adv : size / 2;
    }
}

static MenuRow make_row(RuntimeMenuAction action, const char *label, const char *val,
                        bool adjustable, bool confirm_needed, bool close_after)
{
    MenuRow r;
    memset(&r, 0, sizeof(r));
    r.action = action;
    r.label = label;
    if (val && *val)
        snprintf(r.value, sizeof(r.value), "%s", val);
    r.bar_pct = -1;
    r.adjustable = adjustable;
    r.confirm_needed = confirm_needed;
    r.close_after = close_after;
    return r;
}

static MenuRow make_audio_row(RuntimeMenuAction action, const char *label, int pct, bool muted)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    MenuRow r = make_row(action, label, "", true, false, false);
    r.bar_pct = pct;
    r.bar_muted = muted;
    if (muted)
        snprintf(r.value, sizeof(r.value), "%s (%d%%)", hub_tr("静音", "ミュート", "MUTE"), pct);
    else
        snprintf(r.value, sizeof(r.value), "%d%%", pct);
    return r;
}

static size_t build_rows(const RuntimeMenuHost *host, MenuRow rows[MAX_ROWS])
{
    size_t n = 0;
    if (g_menu.page == MENU_PAGE_AUDIO) {
        HubAudioMixerConfig audio;
        if (host)
            audio = host->audio;
        else
            hub_audio_mixer_defaults(&audio);
        hub_audio_mixer_normalize(&audio);

        rows[n++] = make_audio_row(RT_ACT_AUDIO_MASTER,
                                   hub_tr("主音量 (Master)", "マスター音量", "Master Volume"),
                                   audio.volume_pct[HUB_AUDIO_BUS_MASTER],
                                   (audio.mute_mask & (1u << HUB_AUDIO_BUS_MASTER)) != 0);
        rows[n++] = make_audio_row(RT_ACT_AUDIO_BGM,
                                   hub_tr("背景音乐 (BGM)", "BGM 音量", "BGM Volume"),
                                   audio.volume_pct[HUB_AUDIO_BUS_BGM],
                                   (audio.mute_mask & (1u << HUB_AUDIO_BUS_BGM)) != 0);
        rows[n++] = make_audio_row(RT_ACT_AUDIO_SE,
                                   hub_tr("音效 (SE)", "効果音 (SE)", "SE Volume"),
                                   audio.volume_pct[HUB_AUDIO_BUS_SE],
                                   (audio.mute_mask & (1u << HUB_AUDIO_BUS_SE)) != 0);
        rows[n++] = make_audio_row(RT_ACT_AUDIO_VOICE,
                                   hub_tr("语音 (Voice)", "ボイス音量", "Voice Volume"),
                                   audio.volume_pct[HUB_AUDIO_BUS_VOICE],
                                   (audio.mute_mask & (1u << HUB_AUDIO_BUS_VOICE)) != 0);
        rows[n++] = make_row(RT_ACT_AUDIO_RESET,
                             hub_tr("重置音频混音器", "ミキサーをリセット", "Reset Audio Mixer"),
                             "100%", false, false, false);
        rows[n++] = make_row(RT_ACT_AUDIO_BACK,
                             hub_tr("返回主菜单", "メインメニューに戻る", "Back to Menu"),
                             "<", false, false, false);
        return n;
    }

    rows[n++] = make_row(RT_ACT_RESUME, hub_tr("继续游戏", "ゲームに戻る", "Resume"), "", false, false, true);
    rows[n++] = make_row(RT_ACT_SCREENSHOT, hub_tr("保存截图", "スクリーンショット", "Save Screenshot"), "BMP", false, false, false);

    rows[n++] = make_row(RT_ACT_SKIP, hub_tr("快进模式 (Skip)", "スキップモード", "Skip Mode"),
                         host && host->skip_active ? hub_tr("开启", "オン", "ON") : hub_tr("关闭", "オフ", "OFF"),
                         true, false, false);

    if (host && host->is_ai6) {
        rows[n++] = make_row(RT_ACT_AUTO, hub_tr("自动阅读 (Auto)", "オートモード", "Auto Mode"),
                             host->auto_active ? hub_tr("开启", "オン", "ON") : hub_tr("关闭", "オフ", "OFF"),
                             true, false, false);

        char spd_val[16];
        snprintf(spd_val, sizeof(spd_val), "%dx", host->speed >= 1 && host->speed <= 4 ? host->speed : 1);
        rows[n++] = make_row(RT_ACT_SPEED, hub_tr("运行倍速", "ゲーム速度", "Game Speed"), spd_val, true, false, false);
    }

    rows[n++] = make_row(RT_ACT_AUDIO_MIXER,
                         hub_tr("音频混音器 (Audio Mixer)", "オーディオミキサー", "Audio Mixer"),
                         ">", false, false, false);

    if (host && host->is_ai6) {
        rows[n++] = make_row(RT_ACT_QUICKSAVE, hub_tr("快速存档", "クイックセーブ", "Quick Save"), "", false, false, true);
        rows[n++] = make_row(RT_ACT_QUICKLOAD, hub_tr("快速读档", "クイックロード", "Quick Load"), "", false, true, true);
        rows[n++] = make_row(RT_ACT_BACKLOG, hub_tr("历史文本", "バックログ", "Backlog"), "", false, false, true);
        rows[n++] = make_row(RT_ACT_SAVE, hub_tr("打开存档界面", "セーブ画面", "Save Menu"), "", false, false, true);
        rows[n++] = make_row(RT_ACT_LOAD, hub_tr("打开读档界面", "ロード画面", "Load Menu"), "", false, false, true);
        rows[n++] = make_row(RT_ACT_CONFIG, hub_tr("游戏设置", "コンフィグ", "Config"), "", false, false, true);
        rows[n++] = make_row(RT_ACT_RETURN_TITLE, hub_tr("返回标题画面", "タイトルに戻る", "Return to Title"), "", false, true, true);
    }

    rows[n++] = make_row(RT_ACT_EXIT_HUB, hub_tr("返回 ElfHub", "ElfHub に戻る", "Exit to Hub"), "", false, true, true);
    return n;
}

void runtime_menu_init(const char *engine_id, const char *game_name, const RuntimeMenuHost *host)
{
    (void)host;
    runtime_menu_fini();
    memset(&g_menu, 0, sizeof(g_menu));
    g_menu.initialized = true;
    snprintf(g_menu.engine_id, sizeof(g_menu.engine_id), "%s", engine_id ? engine_id : "elfhub");
    snprintf(g_menu.game_name, sizeof(g_menu.game_name), "%s", game_name ? game_name : "ElfHub");
}

void runtime_menu_fini(void)
{
    if (g_menu.panel_tex) { SDL_DestroyTexture(g_menu.panel_tex); g_menu.panel_tex = NULL; }
    if (g_menu.toast_tex) { SDL_DestroyTexture(g_menu.toast_tex); g_menu.toast_tex = NULL; }
    if (g_menu.panel) { SDL_FreeSurface(g_menu.panel); g_menu.panel = NULL; }
    if (g_menu.toast_surf) { SDL_FreeSurface(g_menu.toast_surf); g_menu.toast_surf = NULL; }
    g_menu.cached_ren = NULL;
    if (g_menu.glyphs) {
        for (size_t i = 0; i < GLYPH_CACHE_SLOTS; ++i)
            free(g_menu.glyphs[i].bmp);
        free(g_menu.glyphs);
        g_menu.glyphs = NULL;
    }
    for (size_t i = 0; i < g_menu.face_count; ++i) {
        if (g_menu.faces[i]) FT_Done_Face(g_menu.faces[i]);
        g_menu.faces[i] = NULL;
    }
    g_menu.face_count = 0;
    if (g_menu.ft_lib) { FT_Done_FreeType(g_menu.ft_lib); g_menu.ft_lib = NULL; }
#ifdef __SWITCH__
    if (g_menu.pl_open) { plExit(); g_menu.pl_open = false; }
#endif
    g_menu.open = false;
    g_menu.initialized = false;
}

void runtime_menu_open(void)
{
    g_menu.open = true;
    g_menu.wait_release = true;
    g_menu.page = MENU_PAGE_MAIN;
    g_menu.focus = 0;
    g_menu.top = 0;
    g_menu.main_focus = 0;
    g_menu.main_top = 0;
    g_menu.confirm_armed = false;
    g_menu.status[0] = '\0';
    g_menu.dirty = true;
}

void runtime_menu_close(void)
{
    g_menu.open = false;
    g_menu.page = MENU_PAGE_MAIN;
    g_menu.confirm_armed = false;
    g_menu.status[0] = '\0';
}

bool runtime_menu_is_open(void)
{
    return g_menu.open;
}

bool runtime_menu_overlay_dirty(void)
{
    if (!g_menu.initialized)
        return false;
    if (g_menu.open != g_menu.last_presented_open)
        return true;
    if (g_menu.open)
        return g_menu.dirty || g_menu.panel_tex_dirty || !g_menu.panel || !g_menu.panel_tex;
    bool toast_vis = g_menu.toast[0] != '\0' && now_ms() < g_menu.toast_until_ms;
    if (toast_vis != g_menu.last_presented_toast)
        return true;
    if (toast_vis)
        return g_menu.toast_dirty || g_menu.toast_tex_dirty || !g_menu.toast_surf || !g_menu.toast_tex;
    if (g_menu.toast[0] != '\0')
        return true;
    return false;
}

void runtime_menu_show_toast(const char *message)
{
    if (!message || !*message)
        return;
    snprintf(g_menu.toast, sizeof(g_menu.toast), "%s", message);
    g_menu.toast_until_ms = now_ms() + 2400u;
    g_menu.toast_dirty = true;
    g_menu.toast_tex_dirty = true;
}

bool runtime_menu_step(unsigned held_mask, unsigned edge_mask, const RuntimeMenuHost *host)
{
    if (!g_menu.open)
        return false;
    if (g_menu.wait_release) {
        if (held_mask == 0)
            g_menu.wait_release = false;
        return false;
    }

    uint64_t t = now_ms();
    unsigned dir = held_mask & (RT_INPUT_UP | RT_INPUT_DOWN | RT_INPUT_LEFT | RT_INPUT_RIGHT);
    unsigned nav = edge_mask;
    if (dir && dir == g_menu.repeat_dir) {
        if (t >= g_menu.repeat_next_ms) {
            nav |= dir;
            g_menu.repeat_next_ms = t + 110u;
        }
    } else {
        g_menu.repeat_dir = dir;
        g_menu.repeat_next_ms = dir ? (t + 300u) : 0;
    }

    MenuRow rows[MAX_ROWS];
    size_t count = build_rows(host, rows);
    if (count == 0) {
        runtime_menu_close();
        return false;
    }
    if (g_menu.focus >= count)
        g_menu.focus = count - 1;

    if (nav & RT_INPUT_BACK) {
        if (g_menu.confirm_armed) {
            g_menu.confirm_armed = false;
            g_menu.status[0] = '\0';
            g_menu.dirty = true;
            return false;
        }
        if (g_menu.page == MENU_PAGE_AUDIO) {
            g_menu.page = MENU_PAGE_MAIN;
            g_menu.focus = g_menu.main_focus;
            g_menu.top = g_menu.main_top;
            g_menu.status[0] = '\0';
            g_menu.dirty = true;
            return false;
        }
        runtime_menu_close();
        return false;
    }
    if (nav & RT_INPUT_UP) {
        g_menu.focus = g_menu.focus > 0 ? g_menu.focus - 1 : count - 1;
        g_menu.confirm_armed = false;
        g_menu.dirty = true;
    } else if (nav & RT_INPUT_DOWN) {
        g_menu.focus = (g_menu.focus + 1) % count;
        g_menu.confirm_armed = false;
        g_menu.dirty = true;
    }
    if (g_menu.focus < g_menu.top)
        g_menu.top = g_menu.focus;
    else if (g_menu.focus >= g_menu.top + VISIBLE_ROWS)
        g_menu.top = g_menu.focus - VISIBLE_ROWS + 1;

    const MenuRow *row = &rows[g_menu.focus];
    int delta = 0;
    bool trigger = false;
    bool is_audio_bus = (row->action == RT_ACT_AUDIO_MASTER || row->action == RT_ACT_AUDIO_BGM ||
                         row->action == RT_ACT_AUDIO_SE || row->action == RT_ACT_AUDIO_VOICE);
    if (nav & RT_INPUT_LEFT) {
        if (row->adjustable) { delta = is_audio_bus ? -5 : -1; trigger = true; }
    } else if (nav & RT_INPUT_RIGHT) {
        if (row->adjustable) { delta = is_audio_bus ? 5 : 1; trigger = true; }
    } else if (nav & RT_INPUT_ACCEPT) {
        delta = is_audio_bus ? 0 : 1;
        trigger = true;
    }

    if (!trigger)
        return false;

    if (row->action == RT_ACT_RESUME) {
        runtime_menu_close();
        return false;
    }
    if (row->action == RT_ACT_AUDIO_MIXER) {
        g_menu.main_focus = g_menu.focus;
        g_menu.main_top = g_menu.top;
        g_menu.page = MENU_PAGE_AUDIO;
        g_menu.focus = 0;
        g_menu.top = 0;
        g_menu.confirm_armed = false;
        g_menu.status[0] = '\0';
        g_menu.dirty = true;
        return false;
    }
    if (row->action == RT_ACT_AUDIO_BACK) {
        g_menu.page = MENU_PAGE_MAIN;
        g_menu.focus = g_menu.main_focus;
        g_menu.top = g_menu.main_top;
        g_menu.status[0] = '\0';
        g_menu.dirty = true;
        return false;
    }

    if (row->confirm_needed && !(g_menu.confirm_armed && g_menu.confirm_action == row->action)) {
        g_menu.confirm_armed = true;
        g_menu.confirm_action = row->action;
        snprintf(g_menu.status, sizeof(g_menu.status), "%s",
                 hub_tr("再按一次 A 确认，按 B 取消", "もう一度 A で確定、B でキャンセル", "Press A again to confirm, B to cancel"));
        g_menu.dirty = true;
        return false;
    }
    g_menu.confirm_armed = false;

    bool request_exit = false;
    char st[96] = {0};
    if (host && host->on_action)
        host->on_action(host->ctx, row->action, delta, st, &request_exit);
    if (st[0]) {
        snprintf(g_menu.status, sizeof(g_menu.status), "%s", st);
        runtime_menu_show_toast(st);
    }
    g_menu.dirty = true;
    if (request_exit) {
        runtime_menu_close();
        return true;
    }
    if (row->close_after)
        runtime_menu_close();
    return false;
}

static void render_panel(const RuntimeMenuHost *host)
{
    if (!g_menu.panel) {
        g_menu.panel = SDL_CreateRGBSurfaceWithFormat(0, PANEL_W, PANEL_H, 32, SDL_PIXELFORMAT_RGBA32);
        if (!g_menu.panel)
            return;
    }
    SDL_Surface *s = g_menu.panel;
    surf_fill(s, 0, 0, PANEL_W, PANEL_H, 0x151A28F2u);
    surf_border(s, 0, 0, PANEL_W, PANEL_H, 2, 0x7A93D9FFu);

    /* Header */
    surf_fill(s, 2, 2, PANEL_W - 4, 54, 0x1E253AF8u);
    char hdr[192];
    if (g_menu.page == MENU_PAGE_AUDIO) {
        snprintf(hdr, sizeof(hdr), "ElfHub (%s)  -  %s", g_menu.engine_id,
                 hub_tr("音频混音器", "オーディオミキサー", "Audio Mixer"));
    } else {
        snprintf(hdr, sizeof(hdr), "ElfHub (%s)  -  %s", g_menu.engine_id, g_menu.game_name);
    }
    surf_text(s, 20, 36, PANEL_W - 20, 20, 0xF0F4FFu, hdr);

    MenuRow rows[MAX_ROWS];
    size_t count = build_rows(host, rows);
    for (size_t i = 0; i < VISIBLE_ROWS && g_menu.top + i < count; ++i) {
        size_t idx = g_menu.top + i;
        int y = 66 + (int)i * 36;
        bool focused = (idx == g_menu.focus);
        if (focused) {
            surf_fill(s, 16, y, PANEL_W - 32, 32, 0x2B3B68FFu);
            surf_border(s, 16, y, PANEL_W - 32, 32, 1, 0xACC4FFFFu);
        } else {
            surf_fill(s, 16, y, PANEL_W - 32, 32, 0x1B2133FFu);
        }
        int label_limit = rows[idx].bar_pct >= 0 ? PANEL_W - 275 : PANEL_W - 150;
        surf_text(s, 30, y + 22, label_limit, 18, focused ? 0xFFFFFFu : 0xD0D8EAu, rows[idx].label);
        if (rows[idx].bar_pct >= 0) {
            int bar_x = PANEL_W - 265;
            int bar_y = y + 11;
            int bar_w = 110;
            int bar_h = 10;
            surf_fill(s, bar_x, bar_y, bar_w, bar_h, 0x101522FFu);
            int fill_w = (bar_w * rows[idx].bar_pct) / 100;
            if (fill_w > 0) {
                surf_fill(s, bar_x, bar_y, fill_w, bar_h,
                          rows[idx].bar_muted ? 0x8A3B42FFu : 0x7FA8FFFFu);
            }
            surf_border(s, bar_x, bar_y, bar_w, bar_h, 1, 0x4A5B82FFu);
            if (rows[idx].value[0]) {
                surf_text(s, PANEL_W - 144, y + 22, PANEL_W - 24, 16,
                          rows[idx].bar_muted ? 0xFF8A8Au : 0xACC4FFu, rows[idx].value);
            }
        } else if (rows[idx].value[0]) {
            surf_text(s, PANEL_W - 140, y + 22, PANEL_W - 26, 17, 0xACC4FFu, rows[idx].value);
        }
    }

    /* Footer & status */
    if (g_menu.status[0]) {
        surf_fill(s, 16, PANEL_H - 60, PANEL_W - 32, 26, 0x352915FFu);
        surf_text(s, 24, PANEL_H - 42, PANEL_W - 24, 15, 0xFFCB6Bu, g_menu.status);
    }
    if (g_menu.page == MENU_PAGE_AUDIO) {
        surf_text(s, 20, PANEL_H - 14, PANEL_W - 20, 14, 0x9CA6BFu,
                  hub_tr("←/→ 调音量 (5%)  A 静音/恢复  B 返回主菜单",
                         "←/→ 音量 (5%)  A ミュート切替  B 戻る",
                         "Left/Right Volume (5%)   A Toggle Mute   B Back"));
    } else {
        surf_text(s, 20, PANEL_H - 14, PANEL_W - 20, 14, 0x9CA6BFu,
                  hub_tr("A 确认  B 返回  方向键 选择/调整  L+R 关闭",
                         "A 決定  B 戻る  十字キー 選択/変更  L+R 閉じる",
                         "A Confirm   B Close   D-Pad Select/Adjust   L+R Toggle"));
    }
    g_menu.dirty = false;
    g_menu.panel_tex_dirty = true;
}

void runtime_menu_present(SDL_Renderer *renderer, const RuntimeMenuHost *host)
{
    if (!renderer)
        return;
    if (g_menu.cached_ren != renderer) {
        if (g_menu.panel_tex) { SDL_DestroyTexture(g_menu.panel_tex); g_menu.panel_tex = NULL; }
        if (g_menu.toast_tex) { SDL_DestroyTexture(g_menu.toast_tex); g_menu.toast_tex = NULL; }
        g_menu.cached_ren = renderer;
        g_menu.dirty = true;
        g_menu.panel_tex_dirty = true;
        g_menu.toast_dirty = true;
        g_menu.toast_tex_dirty = true;
    }

    int rw = 0, rh = 0;
    SDL_RenderGetLogicalSize(renderer, &rw, &rh);
    if (rw <= 0 || rh <= 0)
        SDL_GetRendererOutputSize(renderer, &rw, &rh);
    if (rw <= 0 || rh <= 0) { rw = 800; rh = 600; }

    g_menu.last_presented_open = g_menu.open;

    if (g_menu.open) {
        g_menu.last_presented_toast = false;
        if (g_menu.dirty || !g_menu.panel)
            render_panel(host);
        if (g_menu.panel) {
            if (!g_menu.panel_tex) {
                g_menu.panel_tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                                     SDL_TEXTUREACCESS_STREAMING, PANEL_W, PANEL_H);
                if (g_menu.panel_tex) {
                    SDL_SetTextureBlendMode(g_menu.panel_tex, SDL_BLENDMODE_BLEND);
                    g_menu.panel_tex_dirty = true;
                }
            }
            if (g_menu.panel_tex) {
                if (g_menu.panel_tex_dirty) {
                    SDL_UpdateTexture(g_menu.panel_tex, NULL, g_menu.panel->pixels, g_menu.panel->pitch);
                    g_menu.panel_tex_dirty = false;
                }
                /* Dim background behind menu */
                SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColor(renderer, 0, 0, 0, 130);
                SDL_Rect full = {0, 0, rw, rh};
                SDL_RenderFillRect(renderer, &full);

                int dst_w = (rw * 78) / 100;
                int dst_h = (dst_w * PANEL_H) / PANEL_W;
                if (dst_h > (rh * 84) / 100) {
                    dst_h = (rh * 84) / 100;
                    dst_w = (dst_h * PANEL_W) / PANEL_H;
                }
                SDL_Rect dst = {(rw - dst_w) / 2, (rh - dst_h) / 2, dst_w, dst_h};
                SDL_RenderCopy(renderer, g_menu.panel_tex, NULL, &dst);
            }
        }
        return;
    }

    /* Toast pill when menu is closed */
    uint64_t t = now_ms();
    if (g_menu.toast[0] && t < g_menu.toast_until_ms) {
        enum { TOAST_W = 420, TOAST_H = 38 };
        g_menu.last_presented_toast = true;
        if (g_menu.toast_dirty || !g_menu.toast_surf) {
            if (!g_menu.toast_surf)
                g_menu.toast_surf = SDL_CreateRGBSurfaceWithFormat(0, TOAST_W, TOAST_H, 32, SDL_PIXELFORMAT_RGBA32);
            if (g_menu.toast_surf) {
                surf_fill(g_menu.toast_surf, 0, 0, TOAST_W, TOAST_H, 0x1E2845ECu);
                surf_border(g_menu.toast_surf, 0, 0, TOAST_W, TOAST_H, 1, 0xACC4FFFFu);
                surf_text(g_menu.toast_surf, 16, 25, TOAST_W - 16, 17, 0xF4F7FFu, g_menu.toast);
            }
            g_menu.toast_dirty = false;
            g_menu.toast_tex_dirty = true;
        }
        if (g_menu.toast_surf) {
            if (!g_menu.toast_tex) {
                g_menu.toast_tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                                     SDL_TEXTUREACCESS_STREAMING, TOAST_W, TOAST_H);
                if (g_menu.toast_tex) {
                    SDL_SetTextureBlendMode(g_menu.toast_tex, SDL_BLENDMODE_BLEND);
                    g_menu.toast_tex_dirty = true;
                }
            }
            if (g_menu.toast_tex) {
                if (g_menu.toast_tex_dirty) {
                    SDL_UpdateTexture(g_menu.toast_tex, NULL, g_menu.toast_surf->pixels, g_menu.toast_surf->pitch);
                    g_menu.toast_tex_dirty = false;
                }
                int tw = (rw * 46) / 100;
                int th = (tw * TOAST_H) / TOAST_W;
                SDL_Rect dst = {(rw - tw) / 2, 14, tw, th};
                SDL_RenderCopy(renderer, g_menu.toast_tex, NULL, &dst);
            }
        }
    } else {
        g_menu.last_presented_toast = false;
        if (g_menu.toast[0])
            g_menu.toast[0] = '\0';
    }
}
