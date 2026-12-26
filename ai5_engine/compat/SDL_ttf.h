/* Minimal drop-in SDL_ttf.h shim backed by FreeType2 for ElfHub AI5WIN. */
#ifndef AI5_COMPAT_SDL_TTF_H
#define AI5_COMPAT_SDL_TTF_H

#include <SDL.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TTF_STYLE_NORMAL        0x00
#define TTF_STYLE_BOLD          0x01
#define TTF_STYLE_ITALIC        0x02
#define TTF_STYLE_UNDERLINE     0x04
#define TTF_STYLE_STRIKETHROUGH 0x08

typedef struct _TTF_Font TTF_Font;

int TTF_Init(void);
void TTF_Quit(void);
const char *TTF_GetError(void);

TTF_Font *TTF_OpenFontIndex(const char *file, int ptsize, long index);
TTF_Font *TTF_OpenFontIndexRW(SDL_RWops *src, int freesrc, int ptsize, long index);
void TTF_CloseFont(TTF_Font *font);
int TTF_FontFileCanOpen(const char *file, long index);
int TTF_FontFileRendersCJK(const char *file, long index);
int TTF_FontRendersCJK(TTF_Font *font);

int TTF_FontAscent(const TTF_Font *font);
int TTF_FontDescent(const TTF_Font *font);
int TTF_FontHeight(const TTF_Font *font);

void TTF_SetFontOutline(TTF_Font *font, int outline);
int TTF_GetFontOutline(const TTF_Font *font);
void TTF_SetFontStyle(TTF_Font *font, int style);
int TTF_GetFontStyle(const TTF_Font *font);

int TTF_GlyphMetrics32(TTF_Font *font, Uint32 ch,
		int *minx, int *maxx, int *miny, int *maxy, int *advance);

SDL_Surface *TTF_RenderGlyph32_Solid(TTF_Font *font, Uint32 ch, SDL_Color fg);
SDL_Surface *TTF_RenderGlyph32_Blended(TTF_Font *font, Uint32 ch, SDL_Color fg);
SDL_Surface *TTF_RenderUTF8_Solid(TTF_Font *font, const char *text, SDL_Color fg);
int TTF_MeasureUTF8(TTF_Font *font, const char *text, int measure_width, int *extent, int *count);

#ifdef __cplusplus
}
#endif

#endif /* AI5_COMPAT_SDL_TTF_H */
