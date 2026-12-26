/* FreeType2-backed implementation of SDL_ttf subset used by ai5-sdl2. */

#include "SDL_ttf.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_GLYPH_H
#include FT_STROKER_H
#include FT_SYNTHESIS_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FT_FLOOR(X) (((X) & -64) / 64)
#define FT_CEIL(X)  ((((X) + 63) & -64) / 64)

#define TTF_CACHE_WAYS  4
#define TTF_CACHE_SETS  128
#define TTF_CACHE_SLOTS (TTF_CACHE_WAYS * TTF_CACHE_SETS)

typedef struct {
	bool valid;
	bool load_ok;
	Uint32 ch;
	int style;
	int outline;
	int hinting;
	uint32_t last_use;
	int minx, maxx, miny, maxy, advance;
	int render_advance;
	int bmp_left, bmp_top;
	int bmp_w, bmp_h;
	int dilate;
	uint8_t *alpha;
} CachedFTGlyph;

struct _TTF_Font {
	FT_Face face;
	FT_Stroker stroker;
	int stroker_outline;
	unsigned char *mem_buf;
	int ptsize;
	int style;
	int outline;
	int ascent;
	int descent;
	int height;
	int line_skip;
	uint32_t cache_clock;
	CachedFTGlyph cache[TTF_CACHE_SLOTS];
};

static FT_Library g_ft_lib = NULL;
static int g_ttf_init_count = 0;
static char g_ttf_error[256] = "";

static void set_error(const char *msg)
{
	if (!msg)
		g_ttf_error[0] = '\0';
	else
		snprintf(g_ttf_error, sizeof(g_ttf_error), "%s", msg);
}

int TTF_Init(void)
{
	if (g_ttf_init_count == 0) {
		FT_Error err = FT_Init_FreeType(&g_ft_lib);
		if (err) {
			set_error("FT_Init_FreeType failed");
			return -1;
		}
	}
	g_ttf_init_count++;
	return 0;
}

void TTF_Quit(void)
{
	if (g_ttf_init_count > 0) {
		g_ttf_init_count--;
		if (g_ttf_init_count == 0 && g_ft_lib) {
			FT_Done_FreeType(g_ft_lib);
			g_ft_lib = NULL;
		}
	}
}

const char *TTF_GetError(void)
{
	return g_ttf_error;
}

static void font_compute_metrics(TTF_Font *font)
{
	FT_Face face = font->face;
	if (FT_IS_SCALABLE(face)) {
		FT_Fixed scale = face->size->metrics.y_scale;
		font->ascent = FT_CEIL(FT_MulFix(face->ascender, scale));
		font->descent = FT_CEIL(FT_MulFix(face->descender, scale));
		font->height = font->ascent - font->descent + 1;
		font->line_skip = FT_CEIL(FT_MulFix(face->height, scale));
	} else {
		font->ascent = FT_CEIL(face->size->metrics.ascender);
		font->descent = FT_FLOOR(face->size->metrics.descender);
		font->height = FT_CEIL(face->size->metrics.height);
		font->line_skip = font->height;
	}
	if (font->height < 1)
		font->height = font->ptsize > 0 ? font->ptsize : 16;
	if (font->ascent < 1)
		font->ascent = font->height;
}

static int font_set_size(TTF_Font *font, int ptsize)
{
	if (ptsize <= 0)
		ptsize = 16;
	font->ptsize = ptsize;

	FT_Face face = font->face;
	if (FT_IS_SCALABLE(face)) {
		if (FT_Set_Pixel_Sizes(face, 0, (FT_UInt)ptsize) != 0) {
			set_error("FT_Set_Pixel_Sizes failed");
			return -1;
		}
	} else if (face->num_fixed_sizes > 0) {
		int best = 0;
		int best_diff = 100000;
		for (int i = 0; i < face->num_fixed_sizes; i++) {
			int h = face->available_sizes[i].height;
			int d = h > ptsize ? (h - ptsize) : (ptsize - h);
			if (d < best_diff) {
				best_diff = d;
				best = i;
			}
		}
		if (FT_Select_Size(face, best) != 0) {
			set_error("FT_Select_Size failed");
			return -1;
		}
	}

	if (FT_Select_Charmap(face, FT_ENCODING_UNICODE) != 0) {
		/* Ignore if font has a default charmap already */
	}
	font_compute_metrics(font);
	return 0;
}

TTF_Font *TTF_OpenFontIndex(const char *file, int ptsize, long index)
{
	if (!g_ft_lib && TTF_Init() != 0)
		return NULL;
	if (!file || !*file) {
		set_error("Empty font path");
		return NULL;
	}

	TTF_Font *font = (TTF_Font *)calloc(1, sizeof(TTF_Font));
	if (!font) {
		set_error("Out of memory");
		return NULL;
	}

	if (index < 0)
		index = 0;
	FT_Error err = FT_New_Face(g_ft_lib, file, index, &font->face);
	if (err && index > 0)
		err = FT_New_Face(g_ft_lib, file, 0, &font->face);
	if (err) {
		snprintf(g_ttf_error, sizeof(g_ttf_error), "FT_New_Face failed for '%s' (err=%d)", file, (int)err);
		free(font);
		return NULL;
	}

	if (font_set_size(font, ptsize) != 0) {
		FT_Done_Face(font->face);
		free(font);
		return NULL;
	}
	font->stroker_outline = -1;
	return font;
}

TTF_Font *TTF_OpenFontIndexRW(SDL_RWops *src, int freesrc, int ptsize, long index)
{
	if (!g_ft_lib && TTF_Init() != 0)
		return NULL;
	if (!src) {
		set_error("NULL SDL_RWops");
		return NULL;
	}

	Sint64 size = SDL_RWsize(src);
	if (size <= 0) {
		set_error("Invalid font RWops size");
		if (freesrc)
			SDL_RWclose(src);
		return NULL;
	}

	/* Always rewind to 0 because ai5-sdl2 reuses the same embedded SDL_RWops across sizes */
	SDL_RWseek(src, 0, RW_SEEK_SET);
	unsigned char *buf = (unsigned char *)malloc((size_t)size);
	if (!buf) {
		set_error("Out of memory");
		if (freesrc)
			SDL_RWclose(src);
		return NULL;
	}
	size_t nread = SDL_RWread(src, buf, 1, (size_t)size);
	if (freesrc)
		SDL_RWclose(src);
	if (nread != (size_t)size) {
		set_error("Short read from font RWops");
		free(buf);
		return NULL;
	}

	TTF_Font *font = (TTF_Font *)calloc(1, sizeof(TTF_Font));
	if (!font) {
		set_error("Out of memory");
		free(buf);
		return NULL;
	}
	font->mem_buf = buf;

	if (index < 0)
		index = 0;
	FT_Error err = FT_New_Memory_Face(g_ft_lib, buf, (FT_Long)size, index, &font->face);
	if (err && index > 0)
		err = FT_New_Memory_Face(g_ft_lib, buf, (FT_Long)size, 0, &font->face);
	if (err) {
		snprintf(g_ttf_error, sizeof(g_ttf_error), "FT_New_Memory_Face failed (err=%d)", (int)err);
		free(buf);
		free(font);
		return NULL;
	}

	if (font_set_size(font, ptsize) != 0) {
		FT_Done_Face(font->face);
		free(buf);
		free(font);
		return NULL;
	}
	font->stroker_outline = -1;
	return font;
}

void TTF_CloseFont(TTF_Font *font)
{
	if (!font)
		return;
	for (int i = 0; i < TTF_CACHE_SLOTS; i++)
		free(font->cache[i].alpha);
	if (font->stroker)
		FT_Stroker_Done(font->stroker);
	if (font->face)
		FT_Done_Face(font->face);
	free(font->mem_buf);
	free(font);
}

static int ft_face_renders_cjk(FT_Face face, int restore_ptsize)
{
	if (!face)
		return 0;
	FT_Select_Charmap(face, FT_ENCODING_UNICODE);
	int sized = 0;
	if (FT_IS_SCALABLE(face)) {
		sized = (FT_Set_Pixel_Sizes(face, 0, 16) == 0);
	} else if (face->num_fixed_sizes > 0) {
		sized = (FT_Select_Size(face, 0) == 0);
	}
	if (!sized)
		return 0;

	static const Uint32 k_probes[] = { 0x3042u, 0x4E2Du }; /* あ, 中 */
	int ok = 1;
	for (size_t i = 0; i < sizeof(k_probes) / sizeof(k_probes[0]); i++) {
		FT_UInt idx = FT_Get_Char_Index(face, k_probes[i]);
		if (idx == 0) {
			ok = 0;
			break;
		}
		FT_Error err = FT_Load_Glyph(face, idx, FT_LOAD_RENDER | FT_LOAD_NO_BITMAP);
		if (err != 0)
			err = FT_Load_Glyph(face, idx, FT_LOAD_RENDER);
		if (err != 0 || face->glyph->bitmap.width == 0 || face->glyph->bitmap.rows == 0) {
			ok = 0;
			break;
		}
	}
	if (restore_ptsize > 0 && FT_IS_SCALABLE(face)) {
		FT_Set_Pixel_Sizes(face, 0, (FT_UInt)restore_ptsize);
	}
	return ok;
}

int TTF_FontFileCanOpen(const char *file, long index)
{
	if (!file || !*file)
		return 0;
	bool own_init = false;
	if (!g_ft_lib) {
		if (TTF_Init() != 0)
			return 0;
		own_init = true;
	}
	if (index < 0)
		index = 0;
	FT_Face face = NULL;
	FT_Error err = FT_New_Face(g_ft_lib, file, index, &face);
	if (err && index > 0)
		err = FT_New_Face(g_ft_lib, file, 0, &face);
	int ok = (err == 0 && face != NULL);
	if (face)
		FT_Done_Face(face);
	if (own_init)
		TTF_Quit();
	return ok;
}

int TTF_FontFileRendersCJK(const char *file, long index)
{
	if (!file || !*file)
		return 0;
	bool own_init = false;
	if (!g_ft_lib) {
		if (TTF_Init() != 0)
			return 0;
		own_init = true;
	}
	if (index < 0)
		index = 0;
	FT_Face face = NULL;
	FT_Error err = FT_New_Face(g_ft_lib, file, index, &face);
	if (err && index > 0)
		err = FT_New_Face(g_ft_lib, file, 0, &face);
	int ok = 0;
	if (err == 0 && face) {
		ok = ft_face_renders_cjk(face, 0);
		FT_Done_Face(face);
	}
	if (own_init)
		TTF_Quit();
	return ok;
}

int TTF_FontRendersCJK(TTF_Font *font)
{
	if (!font || !font->face)
		return 0;
	return ft_face_renders_cjk(font->face, font->ptsize);
}

int TTF_FontAscent(const TTF_Font *font)
{
	return font ? font->ascent : 0;
}

int TTF_FontDescent(const TTF_Font *font)
{
	return font ? font->descent : 0;
}

int TTF_FontHeight(const TTF_Font *font)
{
	return font ? font->height : 0;
}

void TTF_SetFontOutline(TTF_Font *font, int outline)
{
	if (font)
		font->outline = outline > 0 ? outline : 0;
}

int TTF_GetFontOutline(const TTF_Font *font)
{
	return font ? font->outline : 0;
}

void TTF_SetFontStyle(TTF_Font *font, int style)
{
	if (font)
		font->style = style;
}

int TTF_GetFontStyle(const TTF_Font *font)
{
	return font ? font->style : TTF_STYLE_NORMAL;
}

static FT_UInt lookup_glyph_index(FT_Face face, Uint32 ch)
{
	FT_UInt idx = FT_Get_Char_Index(face, ch);
	if (idx == 0 && ch == 0x3000)
		idx = FT_Get_Char_Index(face, ' ');
	return idx;
}

static inline uint8_t ft_bitmap_sample(const FT_Bitmap *bm, int x, int y)
{
	if (x < 0 || y < 0 || x >= (int)bm->width || y >= (int)bm->rows)
		return 0;
	int row_pitch = bm->pitch;
	const uint8_t *row = (row_pitch >= 0)
		? (bm->buffer + y * row_pitch)
		: (bm->buffer + ((int)bm->rows - 1 - y) * (-row_pitch));
	if (bm->pixel_mode == FT_PIXEL_MODE_MONO) {
		return (row[x >> 3] & (0x80u >> (x & 7))) ? 255 : 0;
	}
	if (bm->pixel_mode == FT_PIXEL_MODE_GRAY) {
		return row[x];
	}
	return 0;
}

static const CachedFTGlyph *get_cached_glyph(TTF_Font *font, Uint32 ch, int outline)
{
	int style = font->style;
	int hinting = 0;
	uint32_t h = ((uint32_t)ch * 2654435761u) ^ ((uint32_t)style * 40503u) ^ ((uint32_t)outline * 65537u);
	unsigned set_base = ((h ^ (h >> 16)) & (TTF_CACHE_SETS - 1u)) * TTF_CACHE_WAYS;

	int free_w = -1;
	int lru_w = 0;
	uint32_t lru_clock = UINT32_MAX;
	for (int w = 0; w < TTF_CACHE_WAYS; w++) {
		CachedFTGlyph *cand = &font->cache[set_base + (unsigned)w];
		if (cand->valid) {
			if (cand->ch == ch && cand->style == style &&
			    cand->outline == outline && cand->hinting == hinting) {
				cand->last_use = ++font->cache_clock;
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

	CachedFTGlyph *e = &font->cache[set_base + (unsigned)(free_w >= 0 ? free_w : lru_w)];
	free(e->alpha);
	memset(e, 0, sizeof(*e));
	e->valid = true;
	e->ch = ch;
	e->style = style;
	e->outline = outline;
	e->hinting = hinting;
	e->last_use = ++font->cache_clock;

	FT_Face face = font->face;
	FT_UInt idx = lookup_glyph_index(face, ch);
	FT_Int32 load_flags = FT_LOAD_DEFAULT;
	if (outline > 0 && FT_IS_SCALABLE(face))
		load_flags |= FT_LOAD_NO_BITMAP;

	if (FT_Load_Glyph(face, idx, load_flags) != 0) {
		e->load_ok = false;
		e->advance = font->ptsize / 2;
		e->render_advance = font->ptsize > 0 ? font->ptsize / 2 : 8;
		return e;
	}
	e->load_ok = true;

	FT_Glyph_Metrics *m = &face->glyph->metrics;
	int bold_extra = (style & TTF_STYLE_BOLD) ? 1 : 0;
	int out_extra = outline * 2;
	e->minx = FT_FLOOR(m->horiBearingX);
	e->maxx = FT_CEIL(m->horiBearingX + m->width) + bold_extra + out_extra;
	e->maxy = FT_CEIL(m->horiBearingY);
	e->miny = FT_FLOOR(m->horiBearingY - m->height) - out_extra;
	e->advance = FT_CEIL(m->horiAdvance);
	if (ch == 0x3000 && e->advance < font->ptsize)
		e->advance = font->ptsize;

	if (style & TTF_STYLE_BOLD)
		FT_GlyphSlot_Embolden(face->glyph);

	int radv = FT_CEIL(face->glyph->metrics.horiAdvance);
	if (ch == 0x3000 && radv < font->ptsize)
		radv = font->ptsize;
	e->render_advance = radv;

	FT_Glyph glyph = NULL;
	if (FT_Get_Glyph(face->glyph, &glyph) != 0) {
		return e;
	}

	bool used_stroker = false;
	if (outline > 0 && glyph->format == FT_GLYPH_FORMAT_OUTLINE) {
		if (!font->stroker) {
			if (FT_Stroker_New(g_ft_lib, &font->stroker) != 0)
				font->stroker = NULL;
			font->stroker_outline = -1;
		}
		if (font->stroker) {
			if (font->stroker_outline != outline) {
				FT_Stroker_Set(font->stroker, (FT_Fixed)outline * 64,
						FT_STROKER_LINECAP_ROUND, FT_STROKER_LINEJOIN_ROUND, 0);
				font->stroker_outline = outline;
			}
			if (FT_Glyph_StrokeBorder(&glyph, font->stroker, 0, 1) == 0)
				used_stroker = true;
		}
	}

	if (glyph->format != FT_GLYPH_FORMAT_BITMAP) {
		if (FT_Glyph_To_Bitmap(&glyph, FT_RENDER_MODE_NORMAL, NULL, 1) != 0) {
			FT_Done_Glyph(glyph);
			return e;
		}
	}

	FT_BitmapGlyph bg = (FT_BitmapGlyph)glyph;
	e->bmp_left = bg->left;
	e->bmp_top = bg->top;
	e->dilate = (outline > 0 && !used_stroker) ? outline : 0;

	int bw = (int)bg->bitmap.width;
	int bh = (int)bg->bitmap.rows;
	if (bw > 0 && bh > 0 && bw <= 1024 && bh <= 1024 && bg->bitmap.buffer) {
		uint8_t *alpha = (uint8_t *)malloc((size_t)bw * (size_t)bh);
		if (alpha) {
			if (bg->bitmap.pixel_mode == FT_PIXEL_MODE_GRAY) {
				int pitch = bg->bitmap.pitch;
				for (int y = 0; y < bh; y++) {
					const uint8_t *src_row = (pitch >= 0)
						? (bg->bitmap.buffer + (size_t)y * (size_t)pitch)
						: (bg->bitmap.buffer + (size_t)(bh - 1 - y) * (size_t)(-pitch));
					memcpy(alpha + (size_t)y * (size_t)bw, src_row, (size_t)bw);
				}
			} else {
				for (int y = 0; y < bh; y++) {
					uint8_t *dst_row = alpha + (size_t)y * (size_t)bw;
					for (int x = 0; x < bw; x++)
						dst_row[x] = ft_bitmap_sample(&bg->bitmap, x, y);
				}
			}
			e->bmp_w = bw;
			e->bmp_h = bh;
			e->alpha = alpha;
		}
	}

	FT_Done_Glyph(glyph);
	return e;
}

int TTF_GlyphMetrics32(TTF_Font *font, Uint32 ch,
		int *minx, int *maxx, int *miny, int *maxy, int *advance)
{
	if (!font || !font->face) {
		set_error("Invalid font");
		return -1;
	}
	const CachedFTGlyph *g = get_cached_glyph(font, ch, font->outline);
	if (minx) *minx = g->minx;
	if (maxx) *maxx = g->maxx;
	if (miny) *miny = g->miny;
	if (maxy) *maxy = g->maxy;
	if (advance) *advance = g->advance;
	return 0;
}

static SDL_Surface *create_solid_surface(int w, int h, SDL_Color fg)
{
	if (w < 1) w = 1;
	if (h < 1) h = 1;
	SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 8, SDL_PIXELFORMAT_INDEX8);
	if (!s) {
		set_error(SDL_GetError());
		return NULL;
	}
	SDL_Color pal[2];
	pal[0].r = 0; pal[0].g = 0; pal[0].b = 0; pal[0].a = 0;
	pal[1].r = fg.r; pal[1].g = fg.g; pal[1].b = fg.b; pal[1].a = 255;
	SDL_SetPaletteColors(s->format->palette, pal, 0, 2);
	SDL_SetColorKey(s, SDL_TRUE, 0);
	memset(s->pixels, 0, (size_t)s->pitch * (size_t)h);
	return s;
}

static SDL_Surface *create_blended_surface(int w, int h)
{
	if (w < 1) w = 1;
	if (h < 1) h = 1;
	SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
	if (!s) {
		set_error(SDL_GetError());
		return NULL;
	}
	SDL_SetSurfaceBlendMode(s, SDL_BLENDMODE_BLEND);
	memset(s->pixels, 0, (size_t)s->pitch * (size_t)h);
	return s;
}

static void blit_cached_alpha_to_surface(const CachedFTGlyph *g, int dst_x, int dst_y,
		int dilate, bool solid, SDL_Color fg, SDL_Surface *s)
{
	int bw = g->bmp_w;
	int bh = g->bmp_h;
	if (bw <= 0 || bh <= 0 || !g->alpha)
		return;

	uint32_t fg_rgb = ((uint32_t)fg.r << 16) | ((uint32_t)fg.g << 8) | (uint32_t)fg.b;

	if (dilate == 0) {
		int sy0 = (dst_y < 0) ? -dst_y : 0;
		int sy1 = (dst_y + bh > s->h) ? (s->h - dst_y) : bh;
		int sx0 = (dst_x < 0) ? -dst_x : 0;
		int sx1 = (dst_x + bw > s->w) ? (s->w - dst_x) : bw;
		if (sy0 >= sy1 || sx0 >= sx1)
			return;
		if (solid) {
			for (int sy = sy0; sy < sy1; sy++) {
				const uint8_t *src_row = g->alpha + (size_t)sy * (size_t)bw;
				uint8_t *dst_row = (uint8_t *)s->pixels + (size_t)(dst_y + sy) * (size_t)s->pitch;
				for (int sx = sx0; sx < sx1; sx++) {
					if (src_row[sx] >= 96)
						dst_row[dst_x + sx] = 1;
				}
			}
		} else {
			for (int sy = sy0; sy < sy1; sy++) {
				const uint8_t *src_row = g->alpha + (size_t)sy * (size_t)bw;
				uint32_t *dst_row = (uint32_t *)((uint8_t *)s->pixels + (size_t)(dst_y + sy) * (size_t)s->pitch);
				for (int sx = sx0; sx < sx1; sx++) {
					uint8_t cov = src_row[sx];
					if (cov == 0)
						continue;
					int px = dst_x + sx;
					uint8_t old_a = (uint8_t)(dst_row[px] >> 24);
					uint8_t new_a = cov > old_a ? cov : old_a;
					dst_row[px] = ((uint32_t)new_a << 24) | fg_rgb;
				}
			}
		}
		return;
	}

	for (int sy = 0; sy < bh; sy++) {
		const uint8_t *src_row = g->alpha + (size_t)sy * (size_t)bw;
		for (int sx = 0; sx < bw; sx++) {
			uint8_t cov = src_row[sx];
			if (solid) {
				if (cov < 96)
					continue;
				for (int dy = -dilate; dy <= dilate; dy++) {
					int py = dst_y + sy + dy;
					if (py < 0 || py >= s->h)
						continue;
					uint8_t *dst_row = (uint8_t *)s->pixels + py * s->pitch;
					for (int dx = -dilate; dx <= dilate; dx++) {
						int px = dst_x + sx + dx;
						if (px >= 0 && px < s->w)
							dst_row[px] = 1;
					}
				}
			} else {
				if (cov == 0)
					continue;
				for (int dy = -dilate; dy <= dilate; dy++) {
					int py = dst_y + sy + dy;
					if (py < 0 || py >= s->h)
						continue;
					uint32_t *dst_row = (uint32_t *)((uint8_t *)s->pixels + py * s->pitch);
					for (int dx = -dilate; dx <= dilate; dx++) {
						int px = dst_x + sx + dx;
						if (px < 0 || px >= s->w)
							continue;
						uint8_t old_a = (uint8_t)(dst_row[px] >> 24);
						uint8_t new_a = cov > old_a ? cov : old_a;
						dst_row[px] = ((uint32_t)new_a << 24) | fg_rgb;
					}
				}
			}
		}
	}
}

static SDL_Surface *render_glyph_internal(TTF_Font *font, Uint32 ch, SDL_Color fg, bool solid)
{
	if (!font || !font->face) {
		set_error("Invalid font");
		return NULL;
	}

	int outline = font->outline;
	int base_h = font->height > 0 ? font->height : font->ptsize;
	int surf_h = base_h + outline * 2;

	const CachedFTGlyph *g = get_cached_glyph(font, ch, outline);
	if (!g->load_ok) {
		int w = (font->ptsize > 0 ? font->ptsize / 2 : 8) + outline * 2;
		return solid ? create_solid_surface(w, surf_h, fg) : create_blended_surface(w, surf_h);
	}

	int adv = g->render_advance;
	if (!g->alpha) {
		int w = (adv > 0 ? adv : 1) + outline * 2;
		return solid ? create_solid_surface(w, surf_h, fg) : create_blended_surface(w, surf_h);
	}

	int bmp_left = g->bmp_left;
	int bmp_top = g->bmp_top;
	int bmp_w = g->bmp_w;
	int dilate = g->dilate;

	/* Match SDL2_ttf width calculation: preserve exact alignment between base glyph
	 * drawn at (x, y) and outline glyph drawn at (x - outline, y - outline).
	 */
	int x_shift = 0;
	if (bmp_left < -outline)
		x_shift = -outline - bmp_left;

	int min_w = adv + outline * 2;
	int bmp_right = bmp_left + x_shift + outline + bmp_w + dilate;
	int surf_w = bmp_right > min_w ? bmp_right : min_w;
	if (surf_w < 1) surf_w = 1;

	SDL_Surface *s = solid ? create_solid_surface(surf_w, surf_h, fg)
	                       : create_blended_surface(surf_w, surf_h);
	if (s) {
		int dst_x = bmp_left + x_shift + outline;
		int dst_y = font->ascent - bmp_top + outline;
		blit_cached_alpha_to_surface(g, dst_x, dst_y, dilate, solid, fg, s);
	}
	return s;
}

SDL_Surface *TTF_RenderGlyph32_Solid(TTF_Font *font, Uint32 ch, SDL_Color fg)
{
	return render_glyph_internal(font, ch, fg, true);
}

SDL_Surface *TTF_RenderGlyph32_Blended(TTF_Font *font, Uint32 ch, SDL_Color fg)
{
	return render_glyph_internal(font, ch, fg, false);
}

static Uint32 next_utf8(const char **p)
{
	const uint8_t *s = (const uint8_t *)(*p);
	if (!*s)
		return 0;
	if (s[0] < 0x80) {
		*p += 1;
		return s[0];
	}
	if ((s[0] & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
		Uint32 cp = ((Uint32)(s[0] & 0x1F) << 6) | (Uint32)(s[1] & 0x3F);
		*p += 2;
		return cp;
	}
	if ((s[0] & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
		Uint32 cp = ((Uint32)(s[0] & 0x0F) << 12) | ((Uint32)(s[1] & 0x3F) << 6) | (Uint32)(s[2] & 0x3F);
		*p += 3;
		return cp;
	}
	if ((s[0] & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
		Uint32 cp = ((Uint32)(s[0] & 0x07) << 18) | ((Uint32)(s[1] & 0x3F) << 12)
		          | ((Uint32)(s[2] & 0x3F) << 6) | (Uint32)(s[3] & 0x3F);
		*p += 4;
		return cp;
	}
	*p += 1;
	return 0xFFFD;
}

int TTF_MeasureUTF8(TTF_Font *font, const char *text, int measure_width, int *extent, int *count)
{
	if (!font || !font->face || !text) {
		set_error("Invalid arguments to TTF_MeasureUTF8");
		return -1;
	}
	int x = 0;
	int n = 0;
	const char *p = text;
	while (*p) {
		Uint32 ch = next_utf8(&p);
		if (!ch)
			break;
		int adv = 0;
		TTF_GlyphMetrics32(font, ch, NULL, NULL, NULL, NULL, &adv);
		if (measure_width > 0 && x + adv > measure_width)
			break;
		x += adv;
		n++;
	}
	if (extent) *extent = x;
	if (count) *count = n;
	return 0;
}

SDL_Surface *TTF_RenderUTF8_Solid(TTF_Font *font, const char *text, SDL_Color fg)
{
	if (!font || !font->face || !text) {
		set_error("Invalid arguments to TTF_RenderUTF8_Solid");
		return NULL;
	}

	int total_w = 0;
	TTF_MeasureUTF8(font, text, 0, &total_w, NULL);
	int surf_w = total_w + font->outline * 2 + 2;
	int surf_h = font->height + font->outline * 2;
	SDL_Surface *s = create_solid_surface(surf_w, surf_h, fg);
	if (!s)
		return NULL;

	int pen_x = font->outline;
	const char *p = text;
	while (*p) {
		Uint32 ch = next_utf8(&p);
		if (!ch)
			break;
		const CachedFTGlyph *g = get_cached_glyph(font, ch, 0);
		if (!g->load_ok)
			continue;
		if (g->alpha) {
			int dst_x = pen_x + g->bmp_left;
			int dst_y = font->ascent - g->bmp_top + font->outline;
			blit_cached_alpha_to_surface(g, dst_x, dst_y, 0, true, fg, s);
		}
		pen_x += g->render_advance;
	}
	return s;
}
