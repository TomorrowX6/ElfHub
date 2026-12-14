#ifndef AI5_COMPAT_ENCODING_H
#define AI5_COMPAT_ENCODING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum ai5_encoding {
	AI5_ENC_AUTO  = 0,
	AI5_ENC_CP936 = 1, /* GBK (Simplified Chinese) */
	AI5_ENC_CP932 = 2, /* Shift-JIS (Japanese) */
	AI5_ENC_UTF8  = 3, /* UTF-8 */
};

void ai5_encoding_set(enum ai5_encoding enc);
enum ai5_encoding ai5_encoding_get(void);
enum ai5_encoding ai5_encoding_effective(void);
enum ai5_encoding ai5_encoding_parse(const char *str);
const char *ai5_encoding_name(enum ai5_encoding enc);

void ai5_encoding_reset_auto(void);
void ai5_encoding_lock_auto(enum ai5_encoding enc);
void ai5_encoding_probe_buffer(const uint8_t *data, size_t len);
bool ai5_encoding_is_2byte(uint8_t b);
unsigned ai5_encoding_char_len(const char *s);

/* Decode a single character using a specific encoding (returns pointer after char). */
char *ai5_char2unicode_enc(const char *src, int *dst, enum ai5_encoding enc);

/* Convert a C string using a specific encoding into a nulib string (UTF-8). */
char *ai5_cstring_to_utf8_enc(const char *src, size_t len, enum ai5_encoding enc);

/* Load optional CN glyph substitution table (e.g. Yukinojou Ai5win_CHS.cpk). */
bool ai5_encoding_load_cpk_remap(const char *path);
void ai5_encoding_clear_remap(void);

/* Scoped per-draw encoding override (e.g. UTF-8 output from mes_chs.bin). */
int ai5_encoding_push_override(enum ai5_encoding enc);
void ai5_encoding_pop_override(int prev);

#endif /* AI5_COMPAT_ENCODING_H */
