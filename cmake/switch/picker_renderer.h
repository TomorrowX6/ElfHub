#ifndef ELFHUB_PICKER_RENDERER_H
#define ELFHUB_PICKER_RENDERER_H

#include "hub/model.h"

#ifdef ELFHUB_LINUX
#include <SDL.h>
#include <png.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>
#include "hub/platform.h"
#ifndef ELFHUB_LINUX_U_TYPES
#define ELFHUB_LINUX_U_TYPES
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#endif
#ifndef RGB565_FROM_RGB8
#define RGB565_FROM_RGB8(r, g, b) \
    ((u16)((((unsigned)(r) & 0xf8u) << 8) | (((unsigned)(g) & 0xfcu) << 3) | (((unsigned)(b) & 0xf8u) >> 3)))
#endif
#else
#include <switch.h>
#endif

#include <ctype.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#if defined(ELFHUB_PICKER_COMPRESSED_FONT_SIZE) || defined(ELFHUB_LINUX)
#include <zlib.h>
#endif

enum {
    PICKER_WIDTH = 1280,
    PICKER_HEIGHT = 720,
    CARD_COUNT = 4,
    CARD_WIDTH = 274,
    ART_WIDTH = 250,
    ART_HEIGHT = 194,
    PICKER_GLYPH_CACHE_SETS = 512,
    PICKER_GLYPH_CACHE_WAYS = 4,
    PICKER_GLYPH_CACHE_SIZE = PICKER_GLYPH_CACHE_SETS * PICKER_GLYPH_CACHE_WAYS,
};

typedef struct {
    u32 codepoint;
    uint16_t size;
    int16_t advance_x;
    int16_t bitmap_left;
    int16_t bitmap_top;
    uint16_t width;
    uint16_t rows;
    u8 *bitmap;
    uint32_t cap;
    uint32_t stamp;
    bool valid;
} PickerCachedGlyph;

/* Dynamic theme accessors — read from Picker->theme (updated instantly on Theme/Palette change). */
#define PICKER_COL_INK(p)        ((p)->theme.ink)
#define PICKER_COL_MUTED(p)      ((p)->theme.muted)
#define PICKER_COL_PRIMARY(p)    ((p)->theme.primary)
#define PICKER_COL_ON_PRIMARY(p) ((p)->theme.on_primary)
#define PICKER_COL_SURFACE(p)    ((p)->theme.surface)
#define PICKER_COL_VARIANT(p)    ((p)->theme.variant)
#define PICKER_COL_CHIP(p)       ((p)->theme.chip)
#define PICKER_COL_OUTLINE(p)    ((p)->theme.outline)
#define PICKER_COL_WARN(p)       ((p)->theme.warn)

#ifdef ELFHUB_LINUX
enum { PICKER_MAX_FACES = 16 };

typedef struct {
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Texture *texture;
    uint16_t *staging;
    bool quit_requested;
    bool fullscreen;
    FT_Library library;
    FT_Face faces[PICKER_MAX_FACES];
    int face_sizes[PICKER_MAX_FACES];
    size_t face_count;
    unsigned char *fallback_data;
    int text_size;
    PickerCachedGlyph *glyph_cache;
    uint32_t glyph_clock;
    HubThemeColors theme;
    u16 *pixels;
    u32 stride;
} Picker;

static inline ssize_t picker_decode_utf8(u32 *out, const u8 *in)
{
    u8 b0 = in[0];
    if (b0 < 0x80) {
        *out = b0;
        return 1;
    }
    if ((b0 & 0xe0u) == 0xc0u) {
        u8 b1 = in[1];
        if ((b1 & 0xc0u) != 0x80u) return -1;
        u32 cp = ((u32)(b0 & 0x1fu) << 6) | (u32)(b1 & 0x3fu);
        if (cp < 0x80u) return -1;
        *out = cp;
        return 2;
    }
    if ((b0 & 0xf0u) == 0xe0u) {
        u8 b1 = in[1], b2 = in[2];
        if ((b1 & 0xc0u) != 0x80u || (b2 & 0xc0u) != 0x80u) return -1;
        u32 cp = ((u32)(b0 & 0x0fu) << 12) | ((u32)(b1 & 0x3fu) << 6) | (u32)(b2 & 0x3fu);
        if (cp < 0x800u || (cp >= 0xd800u && cp <= 0xdfffu)) return -1;
        *out = cp;
        return 3;
    }
    if ((b0 & 0xf8u) == 0xf0u) {
        u8 b1 = in[1], b2 = in[2], b3 = in[3];
        if ((b1 & 0xc0u) != 0x80u || (b2 & 0xc0u) != 0x80u || (b3 & 0xc0u) != 0x80u) return -1;
        u32 cp = ((u32)(b0 & 0x07u) << 18) | ((u32)(b1 & 0x3fu) << 12) |
                 ((u32)(b2 & 0x3fu) << 6) | (u32)(b3 & 0x3fu);
        if (cp < 0x10000u || cp > 0x10ffffu) return -1;
        *out = cp;
        return 4;
    }
    return -1;
}

static inline void picker_add_font_file(Picker *picker, const char *path)
{
    if (!path || !*path || picker->face_count >= PICKER_MAX_FACES)
        return;
    FT_Face face = NULL;
    if (!FT_New_Face(picker->library, path, 0, &face)) {
        FT_Set_Pixel_Sizes(face, 0, (FT_UInt)picker->text_size);
        picker->face_sizes[picker->face_count] = picker->text_size;
        picker->faces[picker->face_count++] = face;
    }
}
#else
typedef struct {
    Framebuffer fb;
    FT_Library library;
    FT_Face bundled[2];
    int bundled_sizes[2];
    unsigned char *fallback_data;
    FT_Face shared[PlSharedFontType_Total];
    int shared_sizes[PlSharedFontType_Total];
    bool shared_attempted;
    bool shared_open;
    int text_size;
    PickerCachedGlyph *glyph_cache;
    uint32_t glyph_clock;
    HubThemeColors theme;
    u16 *pixels;
    u32 stride;
} Picker;

static inline ssize_t picker_decode_utf8(u32 *out, const u8 *in)
{
    return decode_utf8(out, in);
}
#endif

static inline void picker_set_theme(Picker *picker, HubThemeColors theme)
{
    if (picker)
        picker->theme = theme;
}

#ifndef ELFHUB_LINUX
static inline void picker_try_load_shared_fonts(Picker *picker)
{
    if (picker->shared_attempted)
        return;
    picker->shared_attempted = true;
    picker->shared_open = R_SUCCEEDED(plInitialize(PlServiceType_User));
    if (!picker->shared_open)
        return;
    static const int order[] = {
        PlSharedFontType_ChineseSimplified,
        PlSharedFontType_Standard,
        PlSharedFontType_ExtChineseSimplified,
        PlSharedFontType_ChineseTraditional,
        PlSharedFontType_KO,
    };
    for (size_t k = 0; k < sizeof(order) / sizeof(*order); ++k) {
        int t = order[k];
        if (t < 0 || t >= PlSharedFontType_Total || picker->shared[t])
            continue;
        PlFontData font;
        if (R_SUCCEEDED(plGetSharedFontByType(&font, t)) &&
            !FT_New_Memory_Face(picker->library, font.address, font.size, 0, &picker->shared[t])) {
            FT_Set_Pixel_Sizes(picker->shared[t], 0, (FT_UInt)picker->text_size);
            picker->shared_sizes[t] = picker->text_size;
        }
    }
}
#endif

static inline bool picker_load_fonts(Picker *picker)
{
    picker->text_size = 24;
    if (!picker->glyph_cache)
        picker->glyph_cache = calloc(PICKER_GLYPH_CACHE_SIZE, sizeof(*picker->glyph_cache));
    if (FT_Init_FreeType(&picker->library))
        return false;
#ifdef ELFHUB_LINUX
    static const char *const system_cjk_fonts[] = {
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    };
    for (size_t i = 0; i < sizeof(system_cjk_fonts) / sizeof(*system_cjk_fonts); ++i)
        picker_add_font_file(picker, system_cjk_fonts[i]);
    return picker->face_count > 0;
#else
    /* Prefer Switch built-in shared fonts first (full Simplified Chinese + Japanese + Latin),
     * complemented by bundled Kosugi-Regular / SD fonts. */
    picker_try_load_shared_fonts(picker);

#ifdef ELFHUB_PICKER_COMPRESSED_FONT_SIZE
    gzFile compressed = gzopen("romfs:/fonts/Kosugi-Regular.ttf.gz", "rb");
    if (compressed) {
        const int size = ELFHUB_PICKER_COMPRESSED_FONT_SIZE;
        unsigned char *data = malloc((size_t)size);
        int bytes = data ? gzread(compressed, data, (unsigned)size) : -1;
        if (gzclose(compressed) == Z_OK && bytes == size &&
            !FT_New_Memory_Face(picker->library, data, size, 0, &picker->bundled[0])) {
            picker->fallback_data = data;
            FT_Set_Pixel_Sizes(picker->bundled[0], 0, 24);
            picker->bundled_sizes[0] = 24;
        } else {
            free(data);
        }
    }
#endif
    static const char *const sd_candidates[] = {
        "sdmc:/switch/elfhub/assets/fonts/NotoSansCJK-Regular.ttc",
        "sdmc:/switch/elfhub/assets/fonts/HanaMinA.ttf",
        "sdmc:/switch/elfhub/assets/fonts/Kosugi-Regular.ttf",
        "sdmc:/switch/elfhub/assets/fonts/DotGothic16-Regular.ttf",
    };
    for (size_t i = 0; i < sizeof(sd_candidates) / sizeof(*sd_candidates); ++i) {
        FT_Face *slot = !picker->bundled[0] ? &picker->bundled[0]
                      : (!picker->bundled[1] ? &picker->bundled[1] : NULL);
        if (!slot)
            break;
        if (!FT_New_Face(picker->library, sd_candidates[i], 0, slot)) {
            size_t idx = (size_t)(slot - picker->bundled);
            FT_Set_Pixel_Sizes(*slot, 0, 24);
            picker->bundled_sizes[idx] = 24;
        }
    }
    for (int i = 0; i < PlSharedFontType_Total; ++i)
        if (picker->shared[i])
            return true;
    return picker->bundled[0] != NULL || picker->bundled[1] != NULL;
#endif
}

static inline void picker_ensure_face_size(FT_Face face, int *cached_size, int target_size)
{
    if (*cached_size != target_size) {
        FT_Set_Pixel_Sizes(face, 0, (FT_UInt)target_size);
        *cached_size = target_size;
    }
}

static inline FT_GlyphSlot picker_glyph(Picker *picker, u32 codepoint)
{
#ifdef ELFHUB_LINUX
    for (size_t i = 0; i < picker->face_count; ++i) {
        FT_Face face = picker->faces[i];
        if (face && FT_Get_Char_Index(face, codepoint)) {
            picker_ensure_face_size(face, &picker->face_sizes[i], picker->text_size);
            if (!FT_Load_Char(face, codepoint, FT_LOAD_RENDER | FT_LOAD_NO_BITMAP))
                return face->glyph;
        }
    }
    if (picker->face_count && picker->faces[0]) {
        picker_ensure_face_size(picker->faces[0], &picker->face_sizes[0], picker->text_size);
        if (!FT_Load_Char(picker->faces[0], '?', FT_LOAD_RENDER | FT_LOAD_NO_BITMAP))
            return picker->faces[0]->glyph;
    }
    return NULL;
#else
    /* Prefer Switch OS shared fonts for CJK + Latin crispness, then bundled fallback faces. */
    static const int shared_pref[] = {
        PlSharedFontType_Standard,
        PlSharedFontType_ChineseSimplified,
        PlSharedFontType_ExtChineseSimplified,
        PlSharedFontType_ChineseTraditional,
        PlSharedFontType_KO,
    };
    for (size_t k = 0; k < sizeof(shared_pref) / sizeof(*shared_pref); ++k) {
        int idx = shared_pref[k];
        FT_Face face = picker->shared[idx];
        if (face && FT_Get_Char_Index(face, codepoint)) {
            picker_ensure_face_size(face, &picker->shared_sizes[idx], picker->text_size);
            if (!FT_Load_Char(face, codepoint, FT_LOAD_RENDER | FT_LOAD_NO_BITMAP))
                return face->glyph;
        }
    }
    for (size_t i = 0; i < sizeof(picker->bundled) / sizeof(*picker->bundled); ++i) {
        FT_Face face = picker->bundled[i];
        if (face && FT_Get_Char_Index(face, codepoint)) {
            picker_ensure_face_size(face, &picker->bundled_sizes[i], picker->text_size);
            if (!FT_Load_Char(face, codepoint, FT_LOAD_RENDER | FT_LOAD_NO_BITMAP))
                return face->glyph;
        }
    }
    for (size_t k = 0; k < sizeof(shared_pref) / sizeof(*shared_pref); ++k) {
        int idx = shared_pref[k];
        if (picker->shared[idx]) {
            picker_ensure_face_size(picker->shared[idx], &picker->shared_sizes[idx], picker->text_size);
            return !FT_Load_Char(picker->shared[idx], '?', FT_LOAD_RENDER | FT_LOAD_NO_BITMAP) ? picker->shared[idx]->glyph : NULL;
        }
    }
    if (picker->bundled[0]) {
        picker_ensure_face_size(picker->bundled[0], &picker->bundled_sizes[0], picker->text_size);
        return !FT_Load_Char(picker->bundled[0], '?', FT_LOAD_RENDER | FT_LOAD_NO_BITMAP) ? picker->bundled[0]->glyph : NULL;
    }
    return NULL;
#endif
}

static inline const PickerCachedGlyph *picker_glyph_cached(Picker *picker, u32 codepoint)
{
    if (!picker->glyph_cache || picker->text_size <= 0 || picker->text_size > 0xffff)
        return NULL;
    size_t set = (((size_t)codepoint * 2654435761u) ^ ((size_t)picker->text_size * 40503u)) &
                 (PICKER_GLYPH_CACHE_SETS - 1);
    size_t base = set * PICKER_GLYPH_CACHE_WAYS;
    PickerCachedGlyph *victim = &picker->glyph_cache[base];
    uint32_t oldest = UINT32_MAX;
    for (size_t w_idx = 0; w_idx < PICKER_GLYPH_CACHE_WAYS; ++w_idx) {
        PickerCachedGlyph *cand = &picker->glyph_cache[base + w_idx];
        if (cand->valid && cand->codepoint == codepoint && cand->size == (uint16_t)picker->text_size) {
            cand->stamp = ++picker->glyph_clock;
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
    PickerCachedGlyph *e = victim;
    FT_GlyphSlot slot = picker_glyph(picker, codepoint);
    if (!slot)
        return NULL;
    const FT_Bitmap *bmp = &slot->bitmap;
    unsigned w = 0, h = 0;
    if (bmp->pixel_mode == FT_PIXEL_MODE_GRAY && bmp->buffer &&
        bmp->pitch >= 0 && (unsigned)bmp->pitch >= bmp->width &&
        bmp->width <= 0xffffu && bmp->rows <= 0xffffu) {
        w = bmp->width;
        h = bmp->rows;
    }
    uint32_t need = (uint32_t)w * (uint32_t)h;
    if (need > e->cap) {
        u8 *buf = realloc(e->bitmap, need);
        if (!buf) {
            e->valid = false;
            return NULL;
        }
        e->bitmap = buf;
        e->cap = need;
    }
    for (unsigned r = 0; r < h; ++r)
        memcpy(e->bitmap + (size_t)r * w, bmp->buffer + (size_t)r * (size_t)bmp->pitch, w);
    e->codepoint = codepoint;
    e->size = (uint16_t)picker->text_size;
    e->advance_x = (int16_t)(slot->advance.x >> 6);
    e->bitmap_left = (int16_t)slot->bitmap_left;
    e->bitmap_top = (int16_t)slot->bitmap_top;
    e->width = (uint16_t)w;
    e->rows = (uint16_t)h;
    e->stamp = ++picker->glyph_clock;
    e->valid = true;
    return e;
}

static inline void picker_font_size(Picker *picker, int size)
{
    picker->text_size = size;
}

static inline u16 picker_rgb(unsigned color)
{
    return RGB565_FROM_RGB8((color >> 16) & 255, (color >> 8) & 255, color & 255);
}

static inline unsigned picker_mix(unsigned from, unsigned to, unsigned alpha)
{
    unsigned rb = ((from & 0xff00ffu) * (255u - alpha) + (to & 0xff00ffu) * alpha) >> 8;
    unsigned g = ((from & 0x00ff00u) * (255u - alpha) + (to & 0x00ff00u) * alpha) >> 8;
    return (rb & 0xff00ffu) | (g & 0x00ff00u);
}

static inline void picker_text(Picker *picker, int x, int baseline, int right, unsigned color, const char *text)
{
    if (!text)
        return;
    u16 fg_rgb = picker_rgb(color);
    while (*text && x < right) {
        u32 codepoint = 0;
        ssize_t bytes = picker_decode_utf8(&codepoint, (const u8 *)text);
        if (bytes <= 0) {
            codepoint = '?';
            bytes = 1;
        }
        text += bytes;
        if (codepoint < 0x20 || codepoint == 0x7f)
            codepoint = '?';
        const PickerCachedGlyph *cached = picker_glyph_cached(picker, codepoint);
        if (!cached)
            continue;
        bool cropped = x + cached->advance_x + (*text ? 12 : 0) > right;
        if (cropped && !(cached = picker_glyph_cached(picker, 0x2026)))
            break;
        for (unsigned row = 0; row < cached->rows; ++row) {
            int y = baseline - cached->bitmap_top + (int)row;
            if (y < 0 || y >= PICKER_HEIGHT)
                continue;
            u16 *dst = picker->pixels + y * picker->stride;
            const u8 *src = cached->bitmap + (size_t)row * cached->width;
            for (unsigned col = 0; col < cached->width; ++col) {
                int px = x + cached->bitmap_left + (int)col;
                u8 shade = src[col];
                if (px >= 0 && px < right && px < PICKER_WIDTH && shade) {
                    if (shade == 255) {
                        dst[px] = fg_rgb;
                    } else {
                        u16 bg = dst[px];
                        unsigned background = ((bg & 0xf800u) << 8) | ((bg & 0x07e0u) << 5) | ((bg & 0x001fu) << 3);
                        dst[px] = picker_rgb(picker_mix(background, color, shade));
                    }
                }
            }
        }
        x += cached->advance_x;
        if (cropped)
            break;
    }
}

static inline void picker_begin(Picker *picker, bool clear)
{
#ifdef ELFHUB_LINUX
    picker->pixels = picker->staging;
    picker->stride = PICKER_WIDTH;
    if (clear && picker->pixels)
        memset(picker->pixels, 0, PICKER_WIDTH * PICKER_HEIGHT * sizeof(*picker->pixels));
#else
    u32 stride;
    picker->pixels = framebufferBegin(&picker->fb, &stride);
    picker->stride = stride / sizeof(*picker->pixels);
    if (clear)
        memset(picker->pixels, 0, stride * PICKER_HEIGHT);
#endif
}

static inline void picker_present(Picker *picker)
{
#ifdef ELFHUB_LINUX
    if (!picker->renderer || !picker->texture || !picker->staging)
        return;
    SDL_UpdateTexture(picker->texture, NULL, picker->staging, PICKER_WIDTH * (int)sizeof(uint16_t));
    SDL_SetRenderDrawColor(picker->renderer, 0x0e, 0x10, 0x14, 0xff);
    SDL_RenderClear(picker->renderer);
    SDL_RenderCopy(picker->renderer, picker->texture, NULL, NULL);
    SDL_RenderPresent(picker->renderer);
#else
    framebufferEnd(&picker->fb);
#endif
}

static inline void picker_label(Picker *picker, int x, int baseline, int right, int size, unsigned color, const char *text)
{
    picker_font_size(picker, size);
    picker_text(picker, x, baseline, right, color, text);
}

static inline int picker_rounded_inset(int w, int h, int radius, int y)
{
    int dy = radius - (y < h / 2 ? y : h - y - 1);
    int inset = 0;
    if (dy > 0)
        while (inset < w / 2 && (radius - inset) * (radius - inset) + dy * dy > radius * radius)
            ++inset;
    return inset;
}

static inline void picker_panel(Picker *picker, int x, int y, int w, int h, int radius, unsigned color)
{
    u16 fill = picker_rgb(color);
    uint64_t fill64 = (uint64_t)fill | ((uint64_t)fill << 16) |
                      ((uint64_t)fill << 32) | ((uint64_t)fill << 48);
    for (int row = 0; row < h; ++row) {
        int py = y + row;
        if (py < 0 || py >= PICKER_HEIGHT)
            continue;
        int inset = picker_rounded_inset(w, h, radius, row);
        int c0 = x + inset;
        int c1 = x + w - inset;
        if (c0 < 0) c0 = 0;
        if (c1 > PICKER_WIDTH) c1 = PICKER_WIDTH;
        if (c0 >= c1)
            continue;
        u16 *p = picker->pixels + py * picker->stride + c0;
        int count = c1 - c0;
        while (count > 0 && ((uintptr_t)p & 7u)) {
            *p++ = fill;
            --count;
        }
        uint64_t *p64 = (uint64_t *)(void *)p;
        while (count >= 4) {
            *p64++ = fill64;
            count -= 4;
        }
        p = (u16 *)(void *)p64;
        while (count-- > 0)
            *p++ = fill;
    }
}

static inline void picker_image(Picker *picker, int x, int y, int w, int h, int radius, const u16 *image)
{
    for (int row = 0; row < h; ++row) {
        int py = y + row;
        if (py < 0 || py >= PICKER_HEIGHT)
            continue;
        int inset = picker_rounded_inset(w, h, radius, row);
        if (x + inset >= 0 && x + w - inset <= PICKER_WIDTH) {
            memcpy(picker->pixels + py * picker->stride + x + inset,
                   image + row * w + inset, (size_t)(w - 2 * inset) * sizeof(*image));
        }
    }
}

static inline void picker_placeholder(Picker *picker, int x, int y, const char *name)
{
    static const unsigned tones[][2] = {
        {0x483B88, 0x211B45}, {0x246152, 0x143533},
        {0x743F59, 0x3A223D}, {0x345D87, 0x192D4E},
    };
    unsigned hash = 0;
    for (const unsigned char *p = (const unsigned char *)(name ? name : "?"); *p; ++p)
        hash = hash * 31u + *p;
    const unsigned *tone = tones[hash % 4u];
    for (int row = 0; row < ART_HEIGHT; ++row) {
        int py = y + row;
        if (py < 0 || py >= PICKER_HEIGHT)
            continue;
        int inset = picker_rounded_inset(ART_WIDTH, ART_HEIGHT, 16, row);
        int col_start = inset;
        int col_end = ART_WIDTH - inset;
        if (x + col_start < 0)
            col_start = -x;
        if (x + col_end > PICKER_WIDTH)
            col_end = PICKER_WIDTH - x;
        if (col_start >= col_end)
            continue;
        unsigned gradient = picker_mix(tone[0], tone[1], (unsigned)(row * 255 / ART_HEIGHT));
        u16 normal = picker_rgb(gradient);
        u16 ring = picker_rgb(picker_mix(gradient, picker->theme.primary, 32));
        u16 *row_pixels = picker->pixels + py * picker->stride;
        for (int col = col_start; col < col_end; ++col) {
            int dx = col - 187, dy = row - 65;
            int d2 = dx * dx + dy * dy;
            row_pixels[x + col] = (d2 >= 70 * 70 && d2 <= 72 * 72) ||
                                  (d2 >= 100 * 100 && d2 <= 102 * 102) ? ring : normal;
        }
    }
    const u8 *initial = (const u8 *)(name && *name ? name : "?");
    u32 cp = '?';
    ssize_t bytes = picker_decode_utf8(&cp, initial);
    char monogram[5] = "?";
    if (bytes > 0 && bytes <= 4) {
        memcpy(monogram, initial, (size_t)bytes);
        monogram[bytes] = '\0';
        if (bytes == 1)
            monogram[0] = (char)toupper((unsigned char)monogram[0]);
    }
    picker_label(picker, x + 22, y + 136, x + ART_WIDTH - 20, 78, 0xF0F2FA, monogram);
}

static inline void picker_hint(Picker *picker, int x, const char *key, const char *label, bool accent)
{
    picker_panel(picker, x, 652, 34, 34, 17, accent ? picker->theme.primary : picker->theme.variant);
    picker_label(picker, x + 10, 676, x + 32, 18, accent ? picker->theme.on_primary : picker->theme.ink, key);
    picker_label(picker, x + 44, 676, x + 240, 21, picker->theme.ink, label);
}

static inline void picker_close(Picker *picker)
{
    if (picker->glyph_cache) {
        for (size_t i = 0; i < PICKER_GLYPH_CACHE_SIZE; ++i)
            free(picker->glyph_cache[i].bitmap);
        free(picker->glyph_cache);
        picker->glyph_cache = NULL;
    }
#ifdef ELFHUB_LINUX
    free(picker->staging);
    picker->staging = NULL;
    if (picker->texture) { SDL_DestroyTexture(picker->texture); picker->texture = NULL; }
    if (picker->renderer) { SDL_DestroyRenderer(picker->renderer); picker->renderer = NULL; }
    if (picker->window) { SDL_DestroyWindow(picker->window); picker->window = NULL; }
    for (size_t i = 0; i < picker->face_count; ++i) {
        if (picker->faces[i]) FT_Done_Face(picker->faces[i]);
        picker->faces[i] = NULL;
    }
    picker->face_count = 0;
    if (picker->library) { FT_Done_FreeType(picker->library); picker->library = NULL; }
    free(picker->fallback_data);
    picker->fallback_data = NULL;
    SDL_Quit();
#else
    framebufferClose(&picker->fb);
    if (picker->library) {
        FT_Done_FreeType(picker->library);
        picker->library = NULL;
    }
    free(picker->fallback_data);
    picker->fallback_data = NULL;
    if (picker->shared_open) {
        plExit();
        picker->shared_open = false;
    }
#endif
}

static inline bool picker_open(Picker *picker)
{
    picker->theme = hub_theme_colors(HUB_THEME_SYSTEM, HUB_PALETTE_INDIGO);
#ifdef ELFHUB_LINUX
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0)
        return false;
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    picker->window = SDL_CreateWindow("ElfHub", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                      PICKER_WIDTH, PICKER_HEIGHT,
                                      SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!picker->window)
        return false;
    picker->renderer = SDL_CreateRenderer(picker->window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!picker->renderer)
        picker->renderer = SDL_CreateRenderer(picker->window, -1, SDL_RENDERER_SOFTWARE);
    if (!picker->renderer)
        return false;
    SDL_RenderSetLogicalSize(picker->renderer, PICKER_WIDTH, PICKER_HEIGHT);
    picker->texture = SDL_CreateTexture(picker->renderer, SDL_PIXELFORMAT_RGB565,
                                        SDL_TEXTUREACCESS_STREAMING, PICKER_WIDTH, PICKER_HEIGHT);
    picker->staging = calloc(PICKER_WIDTH * PICKER_HEIGHT, sizeof(*picker->staging));
    if (!picker->texture || !picker->staging)
        return false;
    return picker_load_fonts(picker);
#else
    NWindow *window = nwindowGetDefault();
    return picker_load_fonts(picker) && window &&
           R_SUCCEEDED(nwindowSetDimensions(window, PICKER_WIDTH, PICKER_HEIGHT)) &&
           R_SUCCEEDED(framebufferCreate(&picker->fb, window, PICKER_WIDTH, PICKER_HEIGHT, PIXEL_FORMAT_RGB_565, 2)) &&
           R_SUCCEEDED(framebufferMakeLinear(&picker->fb));
#endif
}

#endif /* ELFHUB_PICKER_RENDERER_H */
