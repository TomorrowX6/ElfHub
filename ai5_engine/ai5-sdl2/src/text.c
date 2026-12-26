/* Copyright (C) 2023 Nunuhara Cabbage <nunuhara@haniwa.technology>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://gnu.org/licenses/>.
 */

#include <SDL_ttf.h>

#include "nulib.h"
#include "nulib/file.h"
#include "ai5/mes.h"

#include "ai5.h"
#include "ai5_ai_translate.h"
#include "ai5_encoding.h"
#include "game.h"
#include "gfx_private.h"
#include "gfx.h"
#include "memory.h"

#ifndef AI5_DATA_DIR
#define AI5_DATA_DIR "."
#endif

#ifdef EMBED_DOTGOTHIC
extern unsigned char font_dotgothic[];
extern unsigned int  font_dotgothic_len;
#endif
#ifdef EMBED_KOSUGI
extern unsigned char font_kosugi[];
extern unsigned int  font_kosugi_len;
#endif
#ifdef EMBED_NOTO
extern unsigned char font_noto[];
extern unsigned int  font_noto_len;
#endif
#ifdef EMBED_TAHOMA
extern const unsigned char font_tahoma[];
extern const unsigned int  font_tahoma_len;
#endif

struct font {
	int size;
	int y_off;
	TTF_Font *id;
	TTF_Font *id_outline;
};

#define MAX_FONTS 256
static struct font fonts[MAX_FONTS] = {0};
static int nr_fonts = 0;
static struct font *cur_font = NULL;

enum font_type {
	FONT_SMALL,
	FONT_LARGE,
	FONT_ENG,
	FONT_UI,
#define NR_FONT_TYPES (FONT_UI+1)
};

struct font_spec {
	bool embedded;
	union {
		struct {
			SDL_RWops *rwops;
			SDL_RWops *rwops_outline;
		};
		char *path;
	};
	unsigned face;
} font_spec[NR_FONT_TYPES] = {0};

bool text_antialias = false;
enum text_shadow_type text_shadow = false;

static struct font *font_lookup(int size)
{
	for (int i = 0; i < nr_fonts; i++) {
		if (fonts[i].size == size)
			return &fonts[i];
	}
	return NULL;
}

static struct font *font_insert(int size, TTF_Font *id, TTF_Font *id_outline)
{
	int min_x, max_x, min_y, max_y, adv;
	int ascent = TTF_FontAscent(id);
	TTF_GlyphMetrics32(id, 'A', &min_x, &max_x, &min_y, &max_y, &adv);

	// Calculate the y-offset for the font. This is a bit hacky, but it
	// works reasonably well for most fonts.
	int y_off = ascent - size;         // align baseline to point size
	y_off += (size - (max_y - 2)) / 2; // center based on height of 'A'
	if (game->bpp == 8)
		y_off -= 1;
	else
		y_off -= 2;

	if (nr_fonts >= MAX_FONTS)
		ERROR("Font table is full");
	fonts[nr_fonts].size = size;
	fonts[nr_fonts].y_off = y_off;
	fonts[nr_fonts].id = id;
	fonts[nr_fonts].id_outline = id_outline;
	return &fonts[nr_fonts++];
}

#define EMBEDDED_FONT(name) (struct font_spec) { \
	.embedded = true, \
	.rwops = SDL_RWFromConstMem(font_##name, font_##name##_len), \
	.rwops_outline = SDL_RWFromConstMem(font_##name, font_##name##_len), \
}

static const char *find_fallback_font_path(void)
{
	static const char *candidates[] = {
#if defined(ELFHUB_IOS)
		"/System/Library/Fonts/CoreAddition/PingFang.ttc",
		"/System/Library/Fonts/Core/PingFang.ttc",
		"/System/Library/Fonts/LanguageSupport/PingFang.ttc",
		"/System/Library/Fonts/LanguageSupport/HiraginoSans-W3.ttc",
		"/System/Library/Fonts/CoreAddition/HiraginoSans-W3.ttc",
		"/System/Library/Fonts/Core/HiraginoSans-W3.ttc",
		"/System/Library/Fonts/Core/HelveticaNeue.ttc",
#elif defined(__SWITCH__) || defined(ELFHUB_SWITCH)
		"sdmc:/switch/elfhub/assets/fonts/HanaMinA.ttf",
		"sdmc:/switch/elfhub/assets/fonts/VL-Gothic-Regular.ttf",
		"sdmc:/switch/elfhub/assets/fonts/MTLc3m.ttf",
#endif
		"/system/fonts/NotoSansCJK-Regular.ttc",
		"/system/fonts/NotoSerifCJK-Regular.ttc",
		"/system/fonts/NotoSansSC-Regular.otf",
		"/system/fonts/NotoSansHans-Regular.otf",
		"/system/fonts/MiSans-Regular.ttf",
		"/system/fonts/HarmonyOS_Sans_SC_Regular.ttf",
		"/system/fonts/SysSans-Hans-Regular.ttf",
		"/system/fonts/OPPOSans-Regular.ttf",
		"/system/fonts/NotoSansJP-Regular.otf",
		"/system/fonts/DroidSansFallback.ttf",
		"/system/fonts/Roboto-Regular.ttf",
		"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
		"/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
		"/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
		"/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
		AI5_DATA_DIR "/fonts/DotGothic16-Regular.ttf",
		"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
	};
	const char *first_openable = NULL;
	for (unsigned i = 0; i < ARRAY_SIZE(candidates); i++) {
		if (!file_exists(candidates[i]))
			continue;
		if (TTF_FontFileRendersCJK(candidates[i], 0))
			return candidates[i];
		if (!first_openable && TTF_FontFileCanOpen(candidates[i], 0))
			first_openable = candidates[i];
	}
	return first_openable;
}

static int preferred_font_face(const char *path, int face, bool for_eng)
{
	if (face >= 0)
		return face;
	const char *base = path ? path_basename(path) : NULL;
	if (!base)
		return 0;
	if (for_eng && !strcasecmp(base, "msgothic.ttc"))
		return 1; // MS PGothic
	if (!strcasecmp(base, "NotoSansCJK-Regular.ttc") ||
			!strcasecmp(base, "NotoSerifCJK-Regular.ttc")) {
		/* Prefer Simplified Chinese face (index 2) for Cai5*, CP936/UTF-8, or AI inject;
		 * open_font() automatically falls back to face 0 if the TTC has fewer faces. */
		if ((game && game_is_cai5(game->id)) ||
				ai5_encoding_effective() == AI5_ENC_CP936 ||
				ai5_encoding_effective() == AI5_ENC_UTF8 ||
				ai5_ai_inject_is_enabled()) {
			return 2;
		}
	}
	return 0;
}

static void set_spec_path(struct font_spec *spec, const char *path, int face)
{
	spec->embedded = false;
	spec->path = xstrdup(path);
	spec->face = face >= 0 ? (unsigned)face : 0;
}

static void init_ui_font(void)
{
#ifdef EMBED_TAHOMA
	font_spec[FONT_UI] = EMBEDDED_FONT(tahoma);
#else
	const char *fb = find_fallback_font_path();
	if (file_exists(AI5_DATA_DIR "/fonts/wine_tahoma.ttf"))
		set_spec_path(&font_spec[FONT_UI], AI5_DATA_DIR "/fonts/wine_tahoma.ttf", 0);
	else if (fb)
		set_spec_path(&font_spec[FONT_UI], fb, 0);
	else
		font_spec[FONT_UI].path = xstrdup(AI5_DATA_DIR "/fonts/wine_tahoma.ttf");
#endif
}

static void init_fonts_standard(void)
{
	const char *fb = find_fallback_font_path();
	int fb_face = fb ? preferred_font_face(fb, -1, false) : 0;
	if (game && game_is_cai5(game->id) && fb) {
		set_spec_path(&font_spec[FONT_SMALL], fb, fb_face);
		set_spec_path(&font_spec[FONT_LARGE], fb, fb_face);
		set_spec_path(&font_spec[FONT_ENG], fb, fb_face);
		return;
	}
#ifdef EMBED_DOTGOTHIC
	font_spec[FONT_SMALL] = EMBEDDED_FONT(dotgothic);
#else
	if (file_exists(AI5_DATA_DIR "/fonts/DotGothic16-Regular.ttf"))
		set_spec_path(&font_spec[FONT_SMALL], AI5_DATA_DIR "/fonts/DotGothic16-Regular.ttf", 0);
	else if (fb)
		set_spec_path(&font_spec[FONT_SMALL], fb, fb_face);
#ifdef EMBED_TAHOMA
	else
		font_spec[FONT_SMALL] = EMBEDDED_FONT(tahoma);
#else
	else
		font_spec[FONT_SMALL].path = xstrdup(AI5_DATA_DIR "/fonts/DotGothic16-Regular.ttf");
#endif
#endif
#ifdef EMBED_KOSUGI
	font_spec[FONT_LARGE] = EMBEDDED_FONT(kosugi);
#else
	if (file_exists(AI5_DATA_DIR "/fonts/Kosugi-Regular.ttf"))
		set_spec_path(&font_spec[FONT_LARGE], AI5_DATA_DIR "/fonts/Kosugi-Regular.ttf", 0);
	else if (fb)
		set_spec_path(&font_spec[FONT_LARGE], fb, fb_face);
#ifdef EMBED_TAHOMA
	else
		font_spec[FONT_LARGE] = EMBEDDED_FONT(tahoma);
#else
	else
		font_spec[FONT_LARGE].path = xstrdup(AI5_DATA_DIR "/fonts/Kosugi-Regular.ttf");
#endif
#endif
#ifdef EMBED_NOTO
	font_spec[FONT_ENG] = EMBEDDED_FONT(noto);
#else
	if (file_exists(AI5_DATA_DIR "/fonts/NotoSansJP-Thin.ttf"))
		set_spec_path(&font_spec[FONT_ENG], AI5_DATA_DIR "/fonts/NotoSansJP-Thin.ttf", 0);
	else if (fb)
		set_spec_path(&font_spec[FONT_ENG], fb, preferred_font_face(fb, -1, true));
#ifdef EMBED_TAHOMA
	else
		font_spec[FONT_ENG] = EMBEDDED_FONT(tahoma);
#else
	else
		font_spec[FONT_ENG].path = xstrdup(AI5_DATA_DIR "/fonts/NotoSansJP-Thin.ttf");
#endif
#endif
}

void gfx_text_init(const char *font_path, int face)
{
	if (TTF_Init() == -1)
		ERROR("TTF_Init: %s", TTF_GetError());

	memset(font_spec, 0, sizeof(font_spec));
	init_ui_font();
	if (font_path && font_path[0] && file_exists(font_path) &&
			TTF_FontFileCanOpen(font_path, face >= 0 ? face : 0)) {
		int face_main = preferred_font_face(font_path, face, false);
		int face_eng = preferred_font_face(font_path, face, true);

		set_spec_path(&font_spec[FONT_SMALL], font_path, face_main);
		set_spec_path(&font_spec[FONT_LARGE], font_path, face_main);
		set_spec_path(&font_spec[FONT_ENG], font_path, face_eng);
	} else {
		if (font_path && font_path[0])
			WARNING("Specified font not found or unreadable: \"%s\", using fallback font", font_path);
#ifdef _WIN32
		if (game->bpp == 8) {
			// XXX: We only use MS Gothic for indexed color, since direct color
			//      games render text with an outline and SDL_ttf can't render
			//      an outline on MS Gothic for some reason.
			font_spec[FONT_SMALL].path = xstrdup("C:/Windows/Fonts/msgothic.ttc");
			font_spec[FONT_LARGE].path = xstrdup(font_spec[FONT_SMALL].path);
			font_spec[FONT_ENG].path = xstrdup(font_spec[FONT_SMALL].path);
			font_spec[FONT_ENG].face = 1;
		} else {
			init_fonts_standard();
		}
#else
		init_fonts_standard();
#endif // _WIN32
	}
	int font_h = (mes_sysvar16_font_height != MES_CODE_INVALID)
			? mem_get_sysvar16(mes_sysvar16_font_height) : 16;
	if (font_h <= 0)
		font_h = 16;
	int font_w = (mes_sysvar16_font_weight != MES_CODE_INVALID)
			? mem_get_sysvar16(mes_sysvar16_font_weight) : 0;
	gfx_text_set_size(font_h, font_w);
}

void gfx_text_set_colors(uint32_t bg, uint32_t fg)
{
	gfx.text.bg = bg;
	gfx.text.fg = fg;
	if (game->bpp == 16) {
		gfx.text.bg_color = gfx_decode_bgr555(bg);
		gfx.text.fg_color = gfx_decode_bgr555(fg);
	}
	else if (game->bpp == 24) {
		if (game_is_cai5(game->id)) {
			gfx.text.bg_color = gfx_decode_rgb(bg);
			gfx.text.fg_color = gfx_decode_rgb(fg);
		} else {
			gfx.text.bg_color = gfx_decode_bgr(bg);
			gfx.text.fg_color = gfx_decode_bgr(fg);
		}
	}
}

void gfx_text_get_colors(uint32_t *bg, uint32_t *fg)
{
	*bg = gfx.text.bg;
	*fg = gfx.text.fg;
}

void gfx_text_fill(int x, int y, int w, int h, unsigned i)
{
	gfx_fill(x, y, w, h, i, gfx.text.bg);
}

void gfx_text_swap_colors(int x, int y, int w, int h, unsigned i)
{
	gfx_swap_colors(x, y, w, h, i, gfx.text.bg, gfx.text.fg);
}

// XXX: We have to blit manually so that the correct foreground index is written.
static void glyph_blit_indexed(SDL_Surface *glyph, int dst_x, int dst_y, SDL_Surface *s)
{
	int glyph_x = 0;
	int glyph_y = 0;
	int glyph_w = glyph->w;
	int glyph_h = glyph->h;
	if (unlikely(dst_x < 0)) {
		glyph_w += dst_x;
		glyph_x -= dst_x;
		dst_x = 0;
	}
	if (unlikely(dst_y < 0)) {
		glyph_h += dst_y;
		glyph_y -= dst_y;
		dst_y = 0;
	}
	if (unlikely(dst_x + glyph_w > s->w))
		glyph_w = s->w - dst_x;
	if (unlikely(dst_y + glyph_h > s->h))
		glyph_h = s->h - dst_y;
	if (unlikely(glyph_w <= 0 || glyph_h <= 0))
		return;

	// XXX: prevent text from overflowing at bottom
	glyph_h = min(cur_font->y_off + cur_font->size, glyph_h);

	if (SDL_MUSTLOCK(glyph))
		SDL_CALL(SDL_LockSurface, glyph);
	if (SDL_MUSTLOCK(s))
		SDL_CALL(SDL_LockSurface, s);

	uint8_t *src_base = glyph->pixels + glyph_y * glyph->pitch + glyph_x;
	uint8_t *dst_base = s->pixels + dst_y * s->pitch + dst_x;
	for (int row = 0; row < glyph_h; row++) {
		uint8_t *src_p = src_base + row * glyph->pitch;
		uint8_t *dst_p = dst_base + row * s->pitch;
		for (int col = 0; col < glyph_w; col++, dst_p++, src_p++) {
			if (*src_p != 0) {
				*dst_p = gfx.text.fg;
				if (text_shadow == TEXT_SHADOW_A) {
					if (dst_x + col + 1 < s->w) {
						dst_p[1] = gfx.text.bg;
						if (dst_y + row + 1 < s->h)
							*(dst_p + s->pitch + 1) = gfx.text.bg;
					}
					if (dst_x + col + 2 < s->w)
						dst_p[2] = gfx.text.bg;
				} else if (text_shadow == TEXT_SHADOW_B) {
					if (dst_x + col + 2 < s->w && dst_y + row + 2 < s->h)
						*(dst_p + s->pitch * 2 + 2) = gfx.text.bg;
				}
			}
		}
	}

	if (SDL_MUSTLOCK(s))
		SDL_UnlockSurface(s);
	if (SDL_MUSTLOCK(glyph))
		SDL_UnlockSurface(glyph);
}

static unsigned gfx_text_draw_glyph_indexed(SDL_Surface *dst, int x, int y, uint32_t ch,
		SDL_Rect *damage_out)
{
	if (unlikely(!dst->format->palette || dst->format->palette->ncolors <= 0)) {
		*damage_out = (SDL_Rect) { 0, 0, 0, 0 };
		return 0;
	}
	uint32_t fg_idx = gfx.text.fg;
	if (unlikely(fg_idx >= (uint32_t)dst->format->palette->ncolors)) {
		WARNING("Text foreground index %u out of palette range (%d)",
				fg_idx, dst->format->palette->ncolors);
		fg_idx = (uint32_t)(dst->format->palette->ncolors - 1);
	}
	SDL_Color fg = dst->format->palette->colors[fg_idx];
	SDL_Surface *s = TTF_RenderGlyph32_Solid(cur_font->id, ch, fg);
	if (!s) {
		WARNING("TTF_RenderGlyph32_Solid(U+%04X): %s", ch, TTF_GetError());
		*damage_out = (SDL_Rect) { 0, 0, 0, 0 };
		return 0;
	}

	y -= cur_font->y_off;
	unsigned w = s->w;
	glyph_blit_indexed(s, x, y, dst);
	*damage_out = (SDL_Rect) { x, y, s->w, s->h };
	SDL_FreeSurface(s);
	return w;
}

static void glyph_blit_direct_alpha(SDL_Surface *glyph, int dst_x, int dst_y,
		SDL_Surface *dst, uint8_t *dst_alpha, SDL_Color color)
{
	int gx = 0, gy = 0, gw = glyph->w, gh = glyph->h;
	if (dst_x < 0) { gw += dst_x; gx -= dst_x; dst_x = 0; }
	if (dst_y < 0) { gh += dst_y; gy -= dst_y; dst_y = 0; }
	if (dst_x + gw > dst->w) gw = dst->w - dst_x;
	if (dst_y + gh > dst->h) gh = dst->h - dst_y;
	if (gw <= 0 || gh <= 0)
		return;

	if (SDL_MUSTLOCK(glyph)) SDL_CALL(SDL_LockSurface, glyph);
	if (SDL_MUSTLOCK(dst)) SDL_CALL(SDL_LockSurface, dst);

	bool is_indexed = (glyph->format->BytesPerPixel == 1);
	for (int row = 0; row < gh; row++) {
		uint8_t *dp = (uint8_t*)dst->pixels + (size_t)(dst_y + row) * dst->pitch + dst_x * 3;
		uint8_t *da = dst_alpha + (size_t)(dst_y + row) * dst->w + dst_x;
		if (is_indexed) {
			const uint8_t *sp = (const uint8_t*)glyph->pixels + (size_t)(gy + row) * glyph->pitch + gx;
			for (int col = 0; col < gw; col++, dp += 3) {
				if (sp[col]) {
					dp[0] = color.r;
					dp[1] = color.g;
					dp[2] = color.b;
					da[col] = 0xff;
				}
			}
		} else {
			const uint32_t *sp = (const uint32_t*)((const uint8_t*)glyph->pixels + (size_t)(gy + row) * glyph->pitch) + gx;
			for (int col = 0; col < gw; col++, dp += 3) {
				uint8_t sr, sg, sb, sa;
				SDL_GetRGBA(sp[col], glyph->format, &sr, &sg, &sb, &sa);
				if (sa == 0)
					continue;
				if (sa == 255 || da[col] == 0) {
					dp[0] = color.r;
					dp[1] = color.g;
					dp[2] = color.b;
					if (sa > da[col]) da[col] = sa;
				} else {
					uint32_t inv = 255u - sa;
					dp[0] = (uint8_t)((color.r * (uint32_t)sa + dp[0] * inv + 127u) / 255u);
					dp[1] = (uint8_t)((color.g * (uint32_t)sa + dp[1] * inv + 127u) / 255u);
					dp[2] = (uint8_t)((color.b * (uint32_t)sa + dp[2] * inv + 127u) / 255u);
					uint32_t oa = sa + (da[col] * inv + 127u) / 255u;
					da[col] = oa > 255u ? 255u : (uint8_t)oa;
				}
			}
		}
	}

	if (SDL_MUSTLOCK(dst)) SDL_UnlockSurface(dst);
	if (SDL_MUSTLOCK(glyph)) SDL_UnlockSurface(glyph);
}

static unsigned gfx_text_draw_glyph_direct(SDL_Surface *dst, uint8_t *dst_alpha,
		int x, int y, uint32_t ch, SDL_Rect *damage_out)
{
	SDL_Surface *outline, *glyph;
	if (!text_antialias) {
		// XXX: Antialiasing can cause issues if the text is rendered to a surface
		//      filled with the mask color and then copied to the main surface with
		//      copy_masked (e.g. Doukyuusei does this).
		outline = TTF_RenderGlyph32_Solid(cur_font->id_outline, ch, gfx.text.bg_color);
		glyph = TTF_RenderGlyph32_Solid(cur_font->id, ch, gfx.text.fg_color);
	} else {
		outline = TTF_RenderGlyph32_Blended(cur_font->id_outline, ch, gfx.text.bg_color);
		glyph = TTF_RenderGlyph32_Blended(cur_font->id, ch, gfx.text.fg_color);
	}
	if (!outline || !glyph) {
		WARNING("TTF_RenderGlyph32(U+%04X): %s", ch, TTF_GetError());
		if (glyph)
			SDL_FreeSurface(glyph);
		if (outline)
			SDL_FreeSurface(outline);
		*damage_out = (SDL_Rect) { 0, 0, 0, 0 };
		return 0;
	}

	y -= cur_font->y_off;

	SDL_Rect outline_r = { x-1, y-1, outline->w, outline->h };
	SDL_Rect glyph_r = { x, y, glyph->w, glyph->h };
	if (dst_alpha) {
		glyph_blit_direct_alpha(outline, x-1, y-1, dst, dst_alpha, gfx.text.bg_color);
		glyph_blit_direct_alpha(glyph, x, y, dst, dst_alpha, gfx.text.fg_color);
	} else {
		if (SDL_BlitSurface(outline, NULL, dst, &outline_r) < 0)
			WARNING("SDL_BlitSurface(outline) failed: %s", SDL_GetError());
		if (SDL_BlitSurface(glyph, NULL, dst, &glyph_r) < 0)
			WARNING("SDL_BlitSurface(glyph) failed: %s", SDL_GetError());
	}
	*damage_out = (SDL_Rect) { x-1, y-1, outline->w, outline->h };
	SDL_FreeSurface(glyph);
	SDL_FreeSurface(outline);
	return glyph_r.w;
}

unsigned _gfx_text_draw_glyph(SDL_Surface *dst, int x, int y, uint32_t ch)
{
	if (!cur_font)
		return 0;
	SDL_Rect damage;
	if (game->bpp == 8)
		return gfx_text_draw_glyph_indexed(dst, x, y, ch, &damage);
	return gfx_text_draw_glyph_direct(dst, NULL, x, y, ch, &damage);
}

unsigned gfx_text_draw_glyph(int x, int y, unsigned i, uint32_t ch)
{
	if (!cur_font)
		return 0;

	SDL_Surface *dst = gfx_get_surface(i);
	uint8_t *dst_alpha = (i < GFX_NR_SURFACES) ? gfx.surface[i].alpha : NULL;

	unsigned r;
	SDL_Rect damage;
	if (game->bpp == 8)
		r = gfx_text_draw_glyph_indexed(dst, x, y, ch, &damage);
	else
		r = gfx_text_draw_glyph_direct(dst, dst_alpha, x, y, ch, &damage);
	gfx_dirty(i, damage.x, damage.y, damage.w, damage.h);
	return r;
}

#define UI_FONT_SIZE 12
static TTF_Font *ui_font = NULL;
int ui_ascent = 0;

static bool ui_font_init(void)
{
	if (ui_font)
		return true;
	struct font_spec *spec = &font_spec[FONT_UI];
	if (spec->embedded)
		ui_font = TTF_OpenFontIndexRW(spec->rwops, false, UI_FONT_SIZE, spec->face);
	else {
		ui_font = TTF_OpenFontIndex(spec->path, UI_FONT_SIZE, spec->face);
	}
	if (!ui_font) {
		WARNING("TTF_OpenFont: %s", TTF_GetError());
		return false;
	}
	// calculate ASCII ascent based on height of 'A' character.
	int min_x, max_x, min_y, max_y, adv;
	TTF_GlyphMetrics32(ui_font, 'A', &min_x, &max_x, &min_y, &max_y, &adv);
	ui_ascent = max_y;
	return true;
}

void ui_draw_text(SDL_Surface *s, int x, int y, const char *text, SDL_Color color)
{
	if (!s || !text || !text[0])
		return;
	if (!ui_font && !ui_font_init()) {
		return;
	}
	SDL_Surface *text_s = TTF_RenderUTF8_Solid(ui_font, text, color);
	if (!text_s) {
		WARNING("TTF_RenderUTF8_Solid: %s", TTF_GetError());
		return;
	}
	SDL_Rect text_r = { x, y - (TTF_FontAscent(ui_font) - ui_ascent) - ui_ascent / 2, text_s->w, text_s->h };
	SDL_CALL(SDL_BlitSurface, text_s, NULL, s, &text_r);
	SDL_FreeSurface(text_s);
}

int ui_measure_text(const char *text)
{
	if (!ui_font && !ui_font_init())
		return 0;

	int extent, count;
	if (TTF_MeasureUTF8(ui_font, text, 10000, &extent, &count)) {
		WARNING("TTF_MeasureUTF8: %s", TTF_GetError());
		return 0;
	}
	return extent;
}

static void open_font(struct font_spec *spec, int size, TTF_Font **out, TTF_Font **outline_out)
{
	if (spec->embedded) {
		*out = TTF_OpenFontIndexRW(spec->rwops, false, size, spec->face);
		*outline_out = TTF_OpenFontIndexRW(spec->rwops_outline, false, size, spec->face);
	} else {
		*out = TTF_OpenFontIndex(spec->path, size, spec->face);
		*outline_out = TTF_OpenFontIndex(spec->path, size, spec->face);
		if ((!*out || !*outline_out) && spec->face != 0) {
			if (*out) TTF_CloseFont(*out);
			if (*outline_out) TTF_CloseFont(*outline_out);
			*out = TTF_OpenFontIndex(spec->path, size, 0);
			*outline_out = TTF_OpenFontIndex(spec->path, size, 0);
		}
	}
	if (!*out || !*outline_out)
		ERROR("TTF_OpenFont: %s", TTF_GetError());
	TTF_SetFontOutline(*outline_out, 1);
}

void gfx_text_set_size(int size, int weight)
{
	if (size <= 0)
		size = 16;
	struct font *font = font_lookup(size);
	if (!font) {
		TTF_Font *f;
		TTF_Font *f_outline = NULL;
		enum font_type type = yuno_eng ? FONT_ENG : (size <= 18 ? FONT_SMALL : FONT_LARGE);
		open_font(&font_spec[type], size, &f, &f_outline);
		font = font_insert(size, f, f_outline);
	}
	int style = weight ? TTF_STYLE_BOLD : TTF_STYLE_NORMAL;
	TTF_SetFontStyle(font->id, style);
	TTF_SetFontStyle(font->id_outline, style);
	cur_font = font;
	gfx.text.size = size;
}

void gfx_text_set_weight(int weight)
{
	if (!cur_font)
		return;
	int style = weight ? TTF_STYLE_BOLD : TTF_STYLE_NORMAL;
	if (TTF_GetFontStyle(cur_font->id) != style) {
		TTF_SetFontStyle(cur_font->id, style);
		TTF_SetFontStyle(cur_font->id_outline, style);
	}
}

unsigned gfx_text_size_char(uint32_t ch)
{
	if (!cur_font)
		return 0;
	int minx, maxx, miny, maxy, advance;
	TTF_GlyphMetrics32(cur_font->id, ch, &minx, &maxx, &miny, &maxy, &advance);
	return advance;
}

void gfx_text_fini(void)
{
	for (int i = 0; i < nr_fonts; i++) {
		TTF_CloseFont(fonts[i].id);
		TTF_CloseFont(fonts[i].id_outline);
	}
	memset(fonts, 0, sizeof(fonts));
	nr_fonts = 0;
	cur_font = NULL;
	if (ui_font) {
		TTF_CloseFont(ui_font);
		ui_font = NULL;
	}
	for (int i = 0; i < NR_FONT_TYPES; i++) {
		if (font_spec[i].embedded) {
			if (font_spec[i].rwops) SDL_RWclose(font_spec[i].rwops);
			if (font_spec[i].rwops_outline) SDL_RWclose(font_spec[i].rwops_outline);
		} else {
			free(font_spec[i].path);
		}
	}
	memset(font_spec, 0, sizeof(font_spec));
	memset(&gfx.text, 0, sizeof(gfx.text));
	text_antialias = false;
	text_shadow = TEXT_SHADOW_NONE;
	ui_ascent = 0;
	TTF_Quit();
}
