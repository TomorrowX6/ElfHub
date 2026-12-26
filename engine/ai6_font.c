#include "ai6_font.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define GLYPH_CACHE_SLOTS 2048
#define GLYPH_CACHE_WAYS  4
#define GLYPH_CACHE_SETS  (GLYPH_CACHE_SLOTS / GLYPH_CACHE_WAYS)

typedef struct {
    uint32_t key; /* (size << 21) | (cp & 0x1FFFFF) */
    int valid;
    uint32_t last_use;
    int bw, bh;
    int left, top;
    int advance;
    uint8_t *alpha;
} CachedGlyph;

struct Ai6Font {
    FT_Library lib;
    FT_Face face;
    int cur_size;
    uint32_t use_clock;
    CachedGlyph cache[GLYPH_CACHE_SLOTS];
};

static const char *k_fallback_fonts[] = {
    /* Nintendo Switch SD fonts */
    "sdmc:/switch/elfhub/assets/fonts/HanaMinA.ttf",
    "sdmc:/switch/elfhub/assets/fonts/VL-Gothic-Regular.ttf",
    "sdmc:/switch/elfhub/assets/fonts/MTLc3m.ttf",
    /* iOS system CJK & UI fonts */
    "/System/Library/Fonts/CoreAddition/PingFang.ttc",
    "/System/Library/Fonts/Core/PingFang.ttc",
    "/System/Library/Fonts/LanguageSupport/PingFang.ttc",
    "/System/Library/Fonts/LanguageSupport/HiraginoSans-W3.ttc",
    "/System/Library/Fonts/CoreAddition/HiraginoSans-W3.ttc",
    "/System/Library/Fonts/Core/HiraginoSans-W3.ttc",
    "/System/Library/Fonts/Core/HelveticaNeue.ttc",
    /* Android system & OEM CJK fonts */
    "/system/fonts/NotoSansCJK-Regular.ttc",
    "/system/fonts/NotoSerifCJK-Regular.ttc",
    "/system/fonts/NotoSansSC-Regular.otf",
    "/system/fonts/NotoSansHans-Regular.otf",
    "/system/fonts/NotoSansJP-Regular.otf",
    "/system/fonts/SEC-NotoSansCJK-Regular.ttc",
    "/system/fonts/MiSans-Regular.ttf",
    "/system/fonts/HarmonyOS_Sans_SC_Regular.ttf",
    "/system/fonts/SysSans-Hans-Regular.ttf",
    "/system/fonts/OPPOSans-Regular.ttf",
    "/system/fonts/DroidSansFallback.ttf",
    "/system/fonts/Roboto-Regular.ttf",
    /* Linux system CJK fonts */
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    NULL
};

static int ascii_strcasecmp(const char *a, const char *b) {
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return (int)ca - (int)cb;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static FT_Long preferred_face_index(const char *path, Ai6Encoding enc) {
    if (!path || !path[0]) return 0;
    if (enc != AI6_ENC_CP936 && enc != AI6_ENC_UTF8) return 0;
    const char *base = path;
    const char *slash = strrchr(path, '/');
    const char *bslash = strrchr(path, '\\');
    if (slash && slash + 1 > base) base = slash + 1;
    if (bslash && bslash + 1 > base) base = bslash + 1;
    if (ascii_strcasecmp(base, "NotoSansCJK-Regular.ttc") == 0 ||
        ascii_strcasecmp(base, "NotoSerifCJK-Regular.ttc") == 0) {
        return 2; /* Simplified Chinese face in Noto CJK super-OTC */
    }
    return 0;
}

static int open_face_with_pref(FT_Library lib, const char *path, Ai6Encoding enc, FT_Face *out_face) {
    if (!lib || !path || !path[0] || !out_face) return 0;
    FT_Long idx = preferred_face_index(path, enc);
    if (FT_New_Face(lib, path, idx, out_face) == 0) return 1;
    if (idx != 0 && FT_New_Face(lib, path, 0, out_face) == 0) return 1;
    return 0;
}

static int face_renders_cjk(FT_Face face, int restore_px_size) {
    if (!face) return 0;
    FT_Select_Charmap(face, FT_ENCODING_UNICODE);
    int sized = 0;
    if (FT_IS_SCALABLE(face)) {
        sized = (FT_Set_Pixel_Sizes(face, 0, 22) == 0);
    } else if (face->num_fixed_sizes > 0) {
        sized = (FT_Select_Size(face, 0) == 0);
    }
    if (!sized) return 0;

    static const uint32_t k_probes[] = { 0x3042u, 0x4E2Du }; /* あ, 中 */
    int ok = 1;
    for (size_t i = 0; i < sizeof(k_probes) / sizeof(k_probes[0]); i++) {
        FT_UInt gi = FT_Get_Char_Index(face, k_probes[i]);
        if (gi == 0) { ok = 0; break; }
        FT_Error err = FT_Load_Glyph(face, gi, FT_LOAD_RENDER | FT_LOAD_NO_BITMAP);
        if (err != 0) err = FT_Load_Glyph(face, gi, FT_LOAD_RENDER);
        if (err != 0 || face->glyph->bitmap.width == 0 || face->glyph->bitmap.rows == 0) {
            ok = 0;
            break;
        }
    }
    if (restore_px_size > 0 && FT_IS_SCALABLE(face)) {
        FT_Set_Pixel_Sizes(face, 0, (FT_UInt)restore_px_size);
    }
    return ok;
}

Ai6Font *ai6_font_create_for_encoding(const char *font_path, Ai6Encoding enc) {
    Ai6Font *f = (Ai6Font *)calloc(1, sizeof(Ai6Font));
    if (!f) return NULL;
    if (FT_Init_FreeType(&f->lib) != 0) { free(f); return NULL; }

    int loaded = 0;
    if (font_path && font_path[0]) {
        if (open_face_with_pref(f->lib, font_path, enc, &f->face)) loaded = 1;
    }
    if (!loaded) {
        const char *fallback_non_cjk = NULL;
        for (int i = 0; k_fallback_fonts[i]; i++) {
            FT_Face cand = NULL;
            if (!open_face_with_pref(f->lib, k_fallback_fonts[i], enc, &cand)) continue;
            if (face_renders_cjk(cand, 0)) {
                f->face = cand;
                loaded = 1;
                break;
            }
            if (!fallback_non_cjk) fallback_non_cjk = k_fallback_fonts[i];
            FT_Done_Face(cand);
        }
        if (!loaded && fallback_non_cjk) {
            if (open_face_with_pref(f->lib, fallback_non_cjk, enc, &f->face)) loaded = 1;
        }
    }
    if (!loaded) {
        FT_Done_FreeType(f->lib);
        free(f);
        return NULL;
    }
    FT_Select_Charmap(f->face, FT_ENCODING_UNICODE);
    f->cur_size = 22;
    FT_Set_Pixel_Sizes(f->face, 0, (FT_UInt)f->cur_size);
    return f;
}

Ai6Font *ai6_font_create(const char *font_path) {
    return ai6_font_create_for_encoding(font_path, AI6_ENC_AUTO);
}

int ai6_font_renders_cjk(Ai6Font *f) {
    if (!f || !f->face) return 0;
    return face_renders_cjk(f->face, f->cur_size);
}

void ai6_font_destroy(Ai6Font *f) {
    if (!f) return;
    for (int i = 0; i < GLYPH_CACHE_SLOTS; i++) free(f->cache[i].alpha);
    if (f->face) FT_Done_Face(f->face);
    if (f->lib) FT_Done_FreeType(f->lib);
    free(f);
}

int ai6_font_set_size(Ai6Font *f, int px_size) {
    if (!f) return -1;
    if (px_size < 10) px_size = 10;
    if (px_size > 96) px_size = 96;
    if (f->cur_size != px_size) {
        f->cur_size = px_size;
        FT_Set_Pixel_Sizes(f->face, 0, (FT_UInt)px_size);
    }
    return 0;
}

static const CachedGlyph *get_glyph(Ai6Font *f, uint32_t cp) {
    uint32_t key = ((uint32_t)f->cur_size << 21) | (cp & 0x1FFFFFu);
    uint32_t mix = (key ^ (key >> 16)) * 2654435761u;
    unsigned set_base = ((mix >> 12) & (GLYPH_CACHE_SETS - 1u)) * GLYPH_CACHE_WAYS;

    int free_w = -1;
    int lru_w = 0;
    uint32_t lru_clock = UINT32_MAX;
    for (int w = 0; w < GLYPH_CACHE_WAYS; w++) {
        CachedGlyph *cand = &f->cache[set_base + (unsigned)w];
        if (cand->valid) {
            if (cand->key == key) {
                cand->last_use = ++f->use_clock;
                return cand;
            }
            if (cand->last_use < lru_clock) {
                lru_clock = cand->last_use;
                lru_w = w;
            }
        } else if (free_w < 0) {
            free_w = w;
        }
    }

    CachedGlyph *g = &f->cache[set_base + (unsigned)(free_w >= 0 ? free_w : lru_w)];
    free(g->alpha);
    memset(g, 0, sizeof(*g));
    g->key = key;
    g->valid = 1;
    g->last_use = ++f->use_clock;

    FT_UInt gi = FT_Get_Char_Index(f->face, cp);
    if (gi == 0 && cp == 0x3000) {
        g->advance = f->cur_size;
        return g;
    }
    if (FT_Load_Glyph(f->face, gi, FT_LOAD_RENDER | FT_LOAD_NO_BITMAP) != 0) {
        g->advance = (cp < 0x80) ? (f->cur_size / 2) : f->cur_size;
        return g;
    }
    FT_GlyphSlot slot = f->face->glyph;
    g->bw = (int)slot->bitmap.width;
    g->bh = (int)slot->bitmap.rows;
    g->left = slot->bitmap_left;
    g->top = slot->bitmap_top;
    g->advance = (int)(slot->advance.x >> 6);
    if (g->advance < 0) g->advance = 0;
    if (g->advance == 0 && (gi == 0 || cp == ' ' || cp == '\t' || cp == 0x00A0u || cp == 0x3000u)) {
        g->advance = (cp < 0x80u) ? (f->cur_size / 2) : f->cur_size;
    }

    int pitch = slot->bitmap.pitch;
    int abs_pitch = (pitch < 0) ? -pitch : pitch;
    unsigned char pmode = slot->bitmap.pixel_mode;

    if (slot->bitmap.buffer != NULL && g->bw > 0 && g->bh > 0 &&
        g->bw <= 512 && g->bh <= 512 && abs_pitch > 0) {
        if (pmode == FT_PIXEL_MODE_GRAY && abs_pitch >= g->bw) {
            g->alpha = (uint8_t *)malloc((size_t)g->bw * (size_t)g->bh);
            if (g->alpha) {
                unsigned short ngrays = slot->bitmap.num_grays;
                for (int r = 0; r < g->bh; r++) {
                    const uint8_t *src_row = (pitch >= 0)
                        ? (slot->bitmap.buffer + (size_t)r * (size_t)abs_pitch)
                        : (slot->bitmap.buffer + (size_t)(g->bh - 1 - r) * (size_t)abs_pitch);
                    uint8_t *dst_row = g->alpha + (size_t)r * (size_t)g->bw;
                    if (ngrays == 256 || ngrays == 0) {
                        memcpy(dst_row, src_row, (size_t)g->bw);
                    } else if (ngrays > 1) {
                        for (int c = 0; c < g->bw; c++) {
                            unsigned v = ((unsigned)src_row[c] * 255u) / (unsigned)(ngrays - 1u);
                            dst_row[c] = (uint8_t)(v > 255u ? 255u : v);
                        }
                    } else {
                        memset(dst_row, 0, (size_t)g->bw);
                    }
                }
            }
        } else if (pmode == FT_PIXEL_MODE_MONO && abs_pitch >= (g->bw + 7) / 8) {
            g->alpha = (uint8_t *)malloc((size_t)g->bw * (size_t)g->bh);
            if (g->alpha) {
                for (int r = 0; r < g->bh; r++) {
                    const uint8_t *src_row = (pitch >= 0)
                        ? (slot->bitmap.buffer + (size_t)r * (size_t)abs_pitch)
                        : (slot->bitmap.buffer + (size_t)(g->bh - 1 - r) * (size_t)abs_pitch);
                    uint8_t *dst_row = g->alpha + (size_t)r * (size_t)g->bw;
                    for (int c = 0; c < g->bw; c++) {
                        dst_row[c] = (src_row[c >> 3] & (0x80u >> (c & 7))) ? 255 : 0;
                    }
                }
            }
        } else {
            g->bw = 0;
            g->bh = 0;
        }
    } else {
        g->bw = 0;
        g->bh = 0;
    }
    return g;
}

static inline unsigned font_div255_u(unsigned x) {
    x += 128u;
    return (x + (x >> 8)) >> 8;
}

static void blend_glyph(Ai6Image *dst, const CachedGlyph *g, int gx, int gy,
                        uint8_t r, uint8_t gcol, uint8_t b, uint8_t alpha_scale) {
    if (!g || !g->alpha || !dst || !dst->bgra || alpha_scale == 0) return;
    int r0 = (gy < 0) ? -gy : 0;
    int r1 = (gy + g->bh > dst->h) ? (dst->h - gy) : g->bh;
    int c0 = (gx < 0) ? -gx : 0;
    int c1 = (gx + g->bw > dst->w) ? (dst->w - gx) : g->bw;
    if (r0 >= r1 || c0 >= c1) return;

    int cols = c1 - c0;
    if (alpha_scale == 255) {
        for (int row = r0; row < r1; row++) {
            const uint8_t *sp = g->alpha + (size_t)row * (size_t)g->bw + (size_t)c0;
            uint8_t *dp = dst->bgra + ((size_t)(gy + row) * (size_t)dst->w + (size_t)(gx + c0)) * 4u;
            for (int col = 0; col < cols; col++, dp += 4) {
                unsigned a = sp[col];
                if (a == 0u) continue;
                if (a == 255u) {
                    dp[0] = b; dp[1] = gcol; dp[2] = r; dp[3] = 255;
                } else {
                    unsigned inv = 255u - a;
                    dp[0] = (uint8_t)font_div255_u(b * a + dp[0] * inv);
                    dp[1] = (uint8_t)font_div255_u(gcol * a + dp[1] * inv);
                    dp[2] = (uint8_t)font_div255_u(r * a + dp[2] * inv);
                    dp[3] = 255;
                }
            }
        }
    } else {
        for (int row = r0; row < r1; row++) {
            const uint8_t *sp = g->alpha + (size_t)row * (size_t)g->bw + (size_t)c0;
            uint8_t *dp = dst->bgra + ((size_t)(gy + row) * (size_t)dst->w + (size_t)(gx + c0)) * 4u;
            for (int col = 0; col < cols; col++, dp += 4) {
                unsigned sa = sp[col];
                if (sa == 0u) continue;
                unsigned a = font_div255_u(sa * alpha_scale);
                if (a == 0u) continue;
                unsigned inv = 255u - a;
                dp[0] = (uint8_t)font_div255_u(b * a + dp[0] * inv);
                dp[1] = (uint8_t)font_div255_u(gcol * a + dp[1] * inv);
                dp[2] = (uint8_t)font_div255_u(r * a + dp[2] * inv);
                dp[3] = 255;
            }
        }
    }
}

int ai6_font_measure_cp(Ai6Font *font, uint32_t cp) {
    if (!font) return 12;
    const CachedGlyph *g = get_glyph(font, cp);
    return g ? g->advance : font->cur_size;
}

static int draw_cached_glyph(const Ai6Font *font, Ai6Image *dst, const CachedGlyph *gl,
                             int x, int y, uint8_t r, uint8_t g, uint8_t b, int shadow) {
    if (!gl) return 0;
    int baseline = y + (font->cur_size * 84) / 100;
    int gx = x + gl->left;
    int gy = baseline - gl->top;
    if (shadow) {
        blend_glyph(dst, gl, gx + 1, gy + 1, 0, 0, 0, 210);
        blend_glyph(dst, gl, gx + 2, gy + 2, 0, 0, 0, 140);
    }
    blend_glyph(dst, gl, gx, gy, r, g, b, 255);
    return gl->advance;
}

int ai6_font_draw_cp(Ai6Font *font, Ai6Image *dst, int x, int y, uint32_t cp,
                     uint8_t r, uint8_t g, uint8_t b, int shadow) {
    if (!font || !dst) return 0;
    return draw_cached_glyph(font, dst, get_glyph(font, cp), x, y, r, g, b, shadow);
}

void ai6_font_draw_text(Ai6Font *font, Ai6Image *dst, int x, int y, int max_w, int line_h,
                        const char *text, Ai6Encoding enc,
                        uint8_t r, uint8_t g, uint8_t b, int shadow) {
    if (!font || !dst || !text) return;
    if (line_h <= 0) line_h = font->cur_size + 4;
    size_t len = strlen(text), pos = 0;
    int cx = x, cy = y;
    while (pos < len) {
        uint32_t cp = ai6_decode_next(text, len, &pos, enc);
        if (cp == 0) break;
        if (cp == '\n') { cx = x; cy += line_h; continue; }
        if (cp == '\r') continue;
        const CachedGlyph *gl = get_glyph(font, cp);
        int adv = gl ? gl->advance : font->cur_size;
        if (max_w > 0 && cx > x && cx + adv > x + max_w) {
            cx = x;
            cy += line_h;
        }
        if (gl) draw_cached_glyph(font, dst, gl, cx, cy, r, g, b, shadow);
        cx += adv;
    }
}
