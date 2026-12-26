#ifndef AI6_FONT_H
#define AI6_FONT_H

#include "ai6_rmt.h"
#include "ai6_encoding.h"
#include <stdint.h>

typedef struct Ai6Font Ai6Font;

Ai6Font *ai6_font_create(const char *font_path);
Ai6Font *ai6_font_create_for_encoding(const char *font_path, Ai6Encoding enc);
void     ai6_font_destroy(Ai6Font *font);
int      ai6_font_set_size(Ai6Font *font, int px_size);
int      ai6_font_renders_cjk(Ai6Font *font);

/* Draw a single Unicode codepoint at (x, y) top-left cell with optional 1px black drop-shadow.
 * Returns horizontal advance in pixels. */
int ai6_font_draw_cp(Ai6Font *font, Ai6Image *dst, int x, int y, uint32_t cp,
                     uint8_t r, uint8_t g, uint8_t b, int shadow);

/* Draw encoded text string at (x, y) with max_width wrapping. Returns total advance or final Y. */
void ai6_font_draw_text(Ai6Font *font, Ai6Image *dst, int x, int y, int max_w, int line_h,
                        const char *text, Ai6Encoding enc,
                        uint8_t r, uint8_t g, uint8_t b, int shadow);

int ai6_font_measure_cp(Ai6Font *font, uint32_t cp);

#endif /* AI6_FONT_H */
