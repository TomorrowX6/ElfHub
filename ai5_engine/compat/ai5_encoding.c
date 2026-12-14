/* Self-contained CP932 (Shift-JIS) + CP936 (GBK) + UTF-8 codec for AI5WIN on Android.
 * Replaces iconv and nulib's Shift-JIS-only utfsjis.c with zero external dependencies.
 */

#include <ctype.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <zlib.h>

#include "nulib.h"
#include "nulib/file.h"
#include "nulib/little_endian.h"
#include "nulib/string.h"
#include "nulib/utfsjis.h"

#include "ai5_encoding.h"
#include "ai5_codepages.h"

static atomic_int g_user_enc = AI5_ENC_AUTO;
static atomic_int g_auto_enc = AI5_ENC_CP932;
static atomic_bool g_auto_locked = false;
static atomic_int g_override_enc = -1;

/* Optional BMP Unicode -> Unicode remap table (used by Yukinojou Ai5win_CHS.cpk) */
static uint16_t *g_cp932_remap = NULL;
static bool g_cp932_remap_active = false;

static uint32_t fnv1a_32(const char *s)
{
	uint32_t h = 0x811c9dc5u;
	for (; *s; s++) {
		h ^= (uint8_t)tolower((unsigned char)*s);
		h *= 0x01000193u;
	}
	return h;
}

void ai5_encoding_clear_remap(void)
{
	free(g_cp932_remap);
	g_cp932_remap = NULL;
	g_cp932_remap_active = false;
}

static size_t decode_utf8_one(const uint8_t *p, size_t rem, uint32_t *cp)
{
	if (rem == 0)
		return 0;
	uint8_t b0 = p[0];
	if (b0 < 0x80) {
		*cp = b0;
		return 1;
	}
	if ((b0 & 0xE0) == 0xC0 && rem >= 2) {
		*cp = ((uint32_t)(b0 & 0x1F) << 6) | (p[1] & 0x3F);
		return 2;
	}
	if ((b0 & 0xF0) == 0xE0 && rem >= 3) {
		*cp = ((uint32_t)(b0 & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
		return 3;
	}
	if ((b0 & 0xF8) == 0xF0 && rem >= 4) {
		*cp = ((uint32_t)(b0 & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12)
				| ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
		return 4;
	}
	*cp = b0;
	return 1;
}

bool ai5_encoding_load_cpk_remap(const char *path)
{
	ai5_encoding_clear_remap();
	if (!path || !path[0])
		return false;

	size_t file_sz = 0;
	uint8_t *raw = file_read(path, &file_sz);
	if (!raw || file_sz < 8) {
		free(raw);
		return false;
	}
	if (memcmp(raw, "CPK\0", 4) != 0) {
		free(raw);
		return false;
	}
	uint32_t count = le_get32(raw, 4);
	if (count == 0 || count > 64 || 8ULL + (uint64_t)count * 44ULL > file_sz) {
		free(raw);
		return false;
	}

	uint32_t base_hash = fnv1a_32("jyxjyx1234");
	for (uint32_t idx = 0; idx < count; idx++) {
		size_t ent_off = 8 + (size_t)idx * 44;
		char name[33];
		memcpy(name, raw + ent_off, 32);
		name[32] = '\0';
		uint32_t off = le_get32(raw, ent_off + 32);
		uint32_t csz = le_get32(raw, ent_off + 36);
		uint32_t usz = le_get32(raw, ent_off + 40);
		if (strcasecmp(name, "data2.bin") != 0 && count > 1)
			continue;
		if ((uint64_t)off + csz > file_sz || usz == 0 || usz > 4 * 1024 * 1024)
			continue;

		uint32_t key = base_hash ^ fnv1a_32(name);
		uint8_t key_bytes[4] = {
			(uint8_t)(key & 0xFF),
			(uint8_t)((key >> 8) & 0xFF),
			(uint8_t)((key >> 16) & 0xFF),
			(uint8_t)((key >> 24) & 0xFF),
		};
		uint8_t *comp = malloc(csz);
		uint8_t *uncomp = malloc(usz + 1);
		if (!comp || !uncomp) {
			free(comp);
			free(uncomp);
			free(raw);
			return false;
		}
		for (uint32_t i = 0; i < csz; i++)
			comp[i] = raw[off + i] ^ key_bytes[i & 3];

		uLongf dest_len = (uLongf)usz;
		int zrc = uncompress(uncomp, &dest_len, comp, (uLong)csz);
		free(comp);
		if (zrc != Z_OK || dest_len == 0) {
			free(uncomp);
			continue;
		}
		uncomp[dest_len] = '\0';

		uint16_t *tbl = calloc(65536, sizeof(uint16_t));
		if (!tbl) {
			free(uncomp);
			free(raw);
			return false;
		}
		size_t pos = 0;
		unsigned pairs = 0;
		while (pos < dest_len) {
			uint32_t src_cp = 0, dst_cp = 0;
			size_t n1 = decode_utf8_one(uncomp + pos, dest_len - pos, &src_cp);
			if (!n1 || pos + n1 >= dest_len)
				break;
			pos += n1;
			size_t n2 = decode_utf8_one(uncomp + pos, dest_len - pos, &dst_cp);
			if (!n2)
				break;
			pos += n2;
			if (src_cp < 65536 && dst_cp < 65536) {
				tbl[src_cp] = (uint16_t)dst_cp;
				pairs++;
			}
		}
		free(uncomp);
		free(raw);
		if (pairs > 0) {
			g_cp932_remap = tbl;
			g_cp932_remap_active = true;
			if (atomic_load(&g_user_enc) == AI5_ENC_AUTO) {
				atomic_store(&g_auto_enc, AI5_ENC_CP932);
				atomic_store(&g_auto_locked, true);
			}
			NOTICE("Loaded CPK glyph remap table \"%s\": %u pairs", path, pairs);
			return true;
		}
		free(tbl);
		return false;
	}

	free(raw);
	return false;
}

void ai5_encoding_set(enum ai5_encoding enc)
{
	if (enc < AI5_ENC_AUTO || enc > AI5_ENC_UTF8)
		enc = AI5_ENC_AUTO;
	atomic_store(&g_user_enc, (int)enc);
	atomic_store(&g_auto_locked, false);
}

enum ai5_encoding ai5_encoding_get(void)
{
	return (enum ai5_encoding)atomic_load(&g_user_enc);
}

enum ai5_encoding ai5_encoding_effective(void)
{
	int ov = atomic_load(&g_override_enc);
	if (ov >= AI5_ENC_CP936 && ov <= AI5_ENC_UTF8)
		return (enum ai5_encoding)ov;
	int enc = atomic_load(&g_user_enc);
	if (enc == AI5_ENC_AUTO)
		return (enum ai5_encoding)atomic_load(&g_auto_enc);
	return (enum ai5_encoding)enc;
}

int ai5_encoding_push_override(enum ai5_encoding enc)
{
	int val = (enc >= AI5_ENC_CP936 && enc <= AI5_ENC_UTF8) ? (int)enc : -1;
	return atomic_exchange(&g_override_enc, val);
}

void ai5_encoding_pop_override(int prev)
{
	atomic_store(&g_override_enc, prev);
}

enum ai5_encoding ai5_encoding_parse(const char *str)
{
	if (!str || !*str)
		return AI5_ENC_AUTO;
	if (!strcasecmp(str, "auto"))
		return AI5_ENC_AUTO;
	if (!strcasecmp(str, "cp936") || !strcasecmp(str, "gbk") || !strcasecmp(str, "gb2312") || !strcasecmp(str, "gb18030"))
		return AI5_ENC_CP936;
	if (!strcasecmp(str, "cp932") || !strcasecmp(str, "sjis") || !strcasecmp(str, "shift-jis") || !strcasecmp(str, "shift_jis"))
		return AI5_ENC_CP932;
	if (!strcasecmp(str, "utf8") || !strcasecmp(str, "utf-8"))
		return AI5_ENC_UTF8;
	return AI5_ENC_AUTO;
}

const char *ai5_encoding_name(enum ai5_encoding enc)
{
	switch (enc) {
	case AI5_ENC_AUTO:  return "auto";
	case AI5_ENC_CP936: return "cp936";
	case AI5_ENC_CP932: return "cp932";
	case AI5_ENC_UTF8:  return "utf8";
	default:            return "unknown";
	}
}

void ai5_encoding_reset_auto(void)
{
	atomic_store(&g_auto_enc, AI5_ENC_CP932);
	atomic_store(&g_auto_locked, false);
	atomic_store(&g_override_enc, -1);
	ai5_encoding_clear_remap();
}

void ai5_encoding_lock_auto(enum ai5_encoding enc)
{
	if (ai5_encoding_get() != AI5_ENC_AUTO)
		return;
	atomic_store(&g_auto_enc, enc);
	atomic_store(&g_auto_locked, true);
}

static inline bool is_sjis_lead(uint8_t b)
{
	return (b >= 0x81 && b <= 0x9F) || (b >= 0xE0 && b <= 0xFC);
}

static inline bool is_gbk_lead(uint8_t b)
{
	return b >= 0x81 && b <= 0xFE;
}

bool ai5_encoding_is_2byte(uint8_t b)
{
	enum ai5_encoding enc = ai5_encoding_effective();
	if (enc == AI5_ENC_CP936)
		return is_gbk_lead(b);
	if (enc == AI5_ENC_UTF8)
		return (b & 0xC0) == 0xC0;
	return is_sjis_lead(b);
}

unsigned ai5_encoding_char_len(const char *_s)
{
	const uint8_t *s = (const uint8_t *)_s;
	if (!s || !s[0])
		return 0;
	uint8_t b0 = s[0];
	if (b0 <= 0x7F)
		return 1;
	enum ai5_encoding enc = ai5_encoding_effective();
	if (enc == AI5_ENC_UTF8) {
		if ((b0 & 0xE0) == 0xC0 && s[1] && (s[1] & 0xC0) == 0x80)
			return 2;
		if ((b0 & 0xF0) == 0xE0 && s[1] && (s[1] & 0xC0) == 0x80
				&& s[2] && (s[2] & 0xC0) == 0x80)
			return 3;
		if ((b0 & 0xF8) == 0xF0 && s[1] && (s[1] & 0xC0) == 0x80
				&& s[2] && (s[2] & 0xC0) == 0x80 && s[3] && (s[3] & 0xC0) == 0x80)
			return 4;
		if (is_sjis_lead(b0) && s[1])
			return 2;
		return 1;
	}
	if (enc == AI5_ENC_CP936)
		return (is_gbk_lead(b0) && s[1]) ? 2 : 1;
	return (is_sjis_lead(b0) && s[1]) ? 2 : 1;
}

void ai5_encoding_probe_buffer(const uint8_t *data, size_t len)
{
	if (!data || len < 4)
		return;
	if (atomic_load(&g_user_enc) != AI5_ENC_AUTO)
		return;
	if (atomic_load(&g_auto_locked))
		return;

	int sjis_score = 0;
	int gbk_score = 0;
	int gbk_unambig = 0;
	int utf8_score = 0;

	/* Scan high-byte text runs (at least 4 consecutive high bytes) to avoid
	 * being misled by bytecode opcodes and 32-bit addresses.
	 */
	size_t i = 0;
	while (i < len) {
		if (data[i] < 0x80 || data[i] == 0xFF) {
			i++;
			continue;
		}
		size_t start = i;
		while (i < len && data[i] >= 0x40 && data[i] != 0x7F && data[i] != 0xFF)
			i++;
		if (i == start) {
			i++;
			continue;
		}
		size_t run_len = i - start;
		if (run_len < 4)
			continue;

		/* Score UTF-8 validity over the run */
		size_t u = start;
		bool u_valid = true;
		int u_cjk = 0;
		while (u < i) {
			uint8_t b0 = data[u];
			if (b0 < 0x80) {
				u++;
			} else if ((b0 & 0xE0) == 0xC0 && u + 1 < i && (data[u+1] & 0xC0) == 0x80) {
				u += 2;
			} else if ((b0 & 0xF0) == 0xE0 && u + 2 < i
					&& (data[u+1] & 0xC0) == 0x80 && (data[u+2] & 0xC0) == 0x80) {
				if (b0 >= 0xE3 && b0 <= 0xE9)
					u_cjk++;
				u += 3;
			} else {
				u_valid = false;
				break;
			}
		}
		if (u_valid && u_cjk >= 2)
			utf8_score += u_cjk * 3;

		/* Check if all high bytes in this run fall in Shift-JIS half-width katakana (0xA1..0xDF).
		 * Only treat the run as half-width katakana (and skip GBK scoring) if it has an odd
		 * high-byte sub-run or contains a pair that is not valid GB2312 Level-1 Hanzi / punct;
		 * otherwise even-length Chinese menu strings whose bytes happen to fall in 0xA1..0xDF
		 * (e.g. "开始游戏") would be misclassified as Shift-JIS katakana.
		 */
		bool all_hankaku_range = true;
		bool all_valid_gb2312_pairs = true;
		int hankaku_kana_cnt = 0;
		for (size_t p = start; p < i; ) {
			if (data[p] < 0x80) {
				p++;
				continue;
			}
			size_t hstart = p;
			while (p < i && data[p] >= 0x80) {
				uint8_t b = data[p];
				if (b >= 0xA1 && b <= 0xDF)
					hankaku_kana_cnt++;
				else
					all_hankaku_range = false;
				p++;
			}
			size_t hlen = p - hstart;
			if ((hlen & 1) != 0) {
				all_valid_gb2312_pairs = false;
			} else if (all_hankaku_range && all_valid_gb2312_pairs) {
				for (size_t q = hstart; q < p; q += 2) {
					uint8_t b0 = data[q];
					uint8_t b1 = data[q + 1];
					bool ok_l1 = (b0 >= 0xB0 && b0 <= 0xD7 && b1 >= 0xA1 && b1 <= 0xFE
							&& k_cp936_double[b0 - 0x81][b1 - 0x40] != 0);
					bool ok_punct = ((b0 == 0xA1 || b0 == 0xA3) && b1 >= 0xA1 && b1 <= 0xFE
							&& k_cp936_double[b0 - 0x81][b1 - 0x40] != 0);
					if (!ok_l1 && !ok_punct) {
						all_valid_gb2312_pairs = false;
						break;
					}
				}
			}
		}
		if (all_hankaku_range && hankaku_kana_cnt >= 4 && !all_valid_gb2312_pairs) {
			sjis_score += 2;
			continue;
		}

		/* Score Shift-JIS vs GBK pairs over the run */
		for (size_t p = start; p + 1 < i; ) {
			uint8_t b0 = data[p];
			uint8_t b1 = data[p + 1];
			if (b0 < 0x80) {
				p++;
				continue;
			}
			/* Strong Shift-JIS kana & punctuation */
			if (b0 == 0x82 && b1 >= 0x9F && b1 <= 0xF1) {
				sjis_score += 3;
				p += 2;
				continue;
			}
			if (b0 == 0x83 && b1 >= 0x40 && b1 <= 0x96 && b1 != 0x7F) {
				sjis_score += 3;
				p += 2;
				continue;
			}
			if (b0 == 0x81 && b1 >= 0x40 && b1 <= 0x9F && b1 != 0x7F) {
				sjis_score += 1;
				p += 2;
				continue;
			}
			/* Strong GBK (GB2312 Level-1 Hanzi 0xB0..0xD7 + 0xA1..0xFE, and A1/A3 punct).
			 * Pairs with b0 in 0xA1..0xDF and b1 in 0xE0..0xFE cannot be Shift-JIS half-width
			 * katakana or Shift-JIS 2-byte characters, so count them as unambiguous GBK evidence.
			 */
			if (b0 >= 0xB0 && b0 <= 0xD7 && b1 >= 0xA1 && b1 <= 0xFE) {
				if (k_cp936_double[b0 - 0x81][b1 - 0x40] != 0) {
					gbk_score += 3;
					if (b1 >= 0xE0)
						gbk_unambig++;
					p += 2;
					continue;
				}
			}
			if ((b0 == 0xA1 || b0 == 0xA3) && b1 >= 0xA1 && b1 <= 0xFE) {
				if (k_cp936_double[b0 - 0x81][b1 - 0x40] != 0) {
					gbk_score += 2;
					if (b1 >= 0xE0)
						gbk_unambig++;
					p += 2;
					continue;
				}
			}
			p += 2;
		}
	}

	if (gbk_unambig >= 3 && gbk_score >= 12 && gbk_score > sjis_score * 2) {
		atomic_store(&g_auto_enc, AI5_ENC_CP936);
		atomic_store(&g_auto_locked, true);
	} else if (gbk_unambig >= 2 && gbk_score >= 12 && sjis_score == 0) {
		atomic_store(&g_auto_enc, AI5_ENC_CP936);
	} else if (utf8_score >= 12 && utf8_score > sjis_score * 2 && utf8_score > gbk_score * 2) {
		atomic_store(&g_auto_enc, AI5_ENC_UTF8);
		atomic_store(&g_auto_locked, true);
	} else if (sjis_score >= 6) {
		atomic_store(&g_auto_enc, AI5_ENC_CP932);
	}
}

static uint16_t lookup_cp932(uint8_t b0, uint8_t b1)
{
	int row = -1;
	if (b0 >= 0x81 && b0 <= 0x9F)
		row = b0 - 0x81;
	else if (b0 >= 0xE0 && b0 <= 0xFC)
		row = 31 + (b0 - 0xE0);
	if (row < 0 || b1 < 0x40 || b1 > 0xFC)
		return 0;
	return k_cp932_double[row][b1 - 0x40];
}

static uint16_t lookup_cp936(uint8_t b0, uint8_t b1)
{
	if (b0 < 0x81 || b0 > 0xFE || b1 < 0x40 || b1 > 0xFE)
		return 0;
	return k_cp936_double[b0 - 0x81][b1 - 0x40];
}

static char *decode_char_cp932(const uint8_t *src, size_t max_len, int *dst)
{
	uint8_t b0 = src[0];
	if (b0 <= 0x7F) {
		*dst = b0;
		return (char *)(src + 1);
	}
	if (b0 >= 0xA0 && b0 <= 0xDF) {
		uint16_t cp = k_cp932_single[b0];
		*dst = cp ? cp : (0xFF60 + (b0 - 0xA0));
		return (char *)(src + 1);
	}
	if (max_len < 2 || src[1] == '\0') {
		*dst = '?';
		return (char *)(src + 1);
	}
	uint8_t b1 = src[1];
	if (b1 < 0x40 || b1 == 0x7F || b1 > 0xFC) {
		*dst = '?';
		return (char *)(src + 1);
	}
	uint16_t cp = lookup_cp932(b0, b1);
	if (cp && g_cp932_remap_active && g_cp932_remap[cp])
		cp = g_cp932_remap[cp];
	*dst = cp ? cp : '?';
	return (char *)(src + 2);
}

static char *decode_char_cp936(const uint8_t *src, size_t max_len, int *dst)
{
	uint8_t b0 = src[0];
	if (b0 <= 0x7F) {
		*dst = b0;
		return (char *)(src + 1);
	}
	if (max_len >= 2 && src[1] != '\0') {
		uint8_t b1 = src[1];
		if (b0 >= 0x81 && b0 <= 0xFE && b1 >= 0x40 && b1 <= 0xFE) {
			uint16_t cp = lookup_cp936(b0, b1);
			if (cp) {
				*dst = cp;
				return (char *)(src + 2);
			}
		}
		if (b1 >= 0x40 && b1 <= 0xFC) {
			uint16_t jp = lookup_cp932(b0, b1);
			if (jp) {
				*dst = jp;
				return (char *)(src + 2);
			}
		}
	}
	/* Fallback to CP932 half-width kana if an untranslated JP glyph remains in a CN script */
	if (b0 >= 0xA1 && b0 <= 0xDF) {
		*dst = k_cp932_single[b0];
		return (char *)(src + 1);
	}
	*dst = 0xFFFD;
	return (char *)(src + 1);
}

static char *decode_char_utf8(const uint8_t *src, size_t max_len, int *dst)
{
	uint8_t b0 = src[0];
	if (b0 <= 0x7F) {
		*dst = b0;
		return (char *)(src + 1);
	}
	if ((b0 & 0xE0) == 0xC0 && max_len >= 2 && src[1] && (src[1] & 0xC0) == 0x80) {
		*dst = ((b0 & 0x1F) << 6) | (src[1] & 0x3F);
		return (char *)(src + 2);
	}
	if ((b0 & 0xF0) == 0xE0 && max_len >= 3 && src[1] && src[2]
			&& (src[1] & 0xC0) == 0x80 && (src[2] & 0xC0) == 0x80) {
		*dst = ((b0 & 0x0F) << 12) | ((src[1] & 0x3F) << 6) | (src[2] & 0x3F);
		return (char *)(src + 3);
	}
	if ((b0 & 0xF8) == 0xF0 && max_len >= 4 && src[1] && src[2] && src[3]
			&& (src[1] & 0xC0) == 0x80 && (src[2] & 0xC0) == 0x80 && (src[3] & 0xC0) == 0x80) {
		*dst = ((b0 & 0x07) << 18) | ((src[1] & 0x3F) << 12) | ((src[2] & 0x3F) << 6) | (src[3] & 0x3F);
		return (char *)(src + 4);
	}
	/* Fallback to CP932 if raw legacy bytes are encountered */
	return decode_char_cp932(src, max_len, dst);
}

static char *decode_char_enc_bounded(const uint8_t *src, size_t max_len, int *dst, enum ai5_encoding enc)
{
	if (!src || max_len == 0 || !*src) {
		*dst = 0;
		return (char *)src;
	}
	if (enc == AI5_ENC_AUTO)
		enc = ai5_encoding_effective();
	switch (enc) {
	case AI5_ENC_CP936: return decode_char_cp936(src, max_len, dst);
	case AI5_ENC_UTF8:  return decode_char_utf8(src, max_len, dst);
	case AI5_ENC_CP932:
	default:            return decode_char_cp932(src, max_len, dst);
	}
}

char *ai5_char2unicode_enc(const char *_src, int *dst, enum ai5_encoding enc)
{
	return decode_char_enc_bounded((const uint8_t *)_src, SIZE_MAX, dst, enc);
}

char *sjis_char2unicode(const char *src, int *dst)
{
	return ai5_char2unicode_enc(src, dst, ai5_encoding_effective());
}

bool sjis_char_is_valid(const char *src)
{
	if (!src || !src[0])
		return false;
	uint8_t b1 = (uint8_t)src[0];
	if (b1 < 0x7F)
		return true;
	enum ai5_encoding enc = ai5_encoding_effective();
	if (enc == AI5_ENC_CP936) {
		uint8_t b2 = (uint8_t)src[1];
		if (!b2)
			return false;
		return lookup_cp936(b1, b2) != 0 || lookup_cp932(b1, b2) != 0;
	}
	if (enc == AI5_ENC_UTF8) {
		if ((b1 & 0xE0) == 0xC0)
			return src[1] && (src[1] & 0xC0) == 0x80;
		if ((b1 & 0xF0) == 0xE0)
			return src[1] && (src[1] & 0xC0) == 0x80
				&& src[2] && (src[2] & 0xC0) == 0x80;
		if ((b1 & 0xF8) == 0xF0)
			return src[1] && (src[1] & 0xC0) == 0x80
				&& src[2] && (src[2] & 0xC0) == 0x80
				&& src[3] && (src[3] & 0xC0) == 0x80;
		return false;
	}
	uint8_t b2 = (uint8_t)src[1];
	if (b2 < 0x40 || b2 > 0xFC)
		return false;
	if (lookup_cp932(b1, b2) == 0)
		return b1 == 0x81 && b2 == 0x45;
	return true;
}

int sjis_index(const char *_src, int index)
{
	const uint8_t *src = (const uint8_t *)_src;
	int i = 0, c = 0;
	while (c < index && src[i]) {
		unsigned step = ai5_encoding_char_len((const char *)(src + i));
		if (!step)
			return -1;
		i += (int)step;
		c++;
	}
	return src[i] ? i : -1;
}

static string to_utf8_internal(const char *_src, size_t len, enum ai5_encoding enc)
{
	if (!_src || len == 0)
		return string_new_len("", 0);
	const uint8_t *src = (const uint8_t *)_src;
	const uint8_t *end = src + len;
	string dst = string_new_len(NULL, len * 4 + 1);
	uint8_t *dstp = (uint8_t *)dst;

	while (src < end && *src) {
		int c = 0;
		size_t rem = (size_t)(end - src);
		const uint8_t *next = (const uint8_t *)decode_char_enc_bounded(src, rem, &c, enc);
		if (next <= src || next > end) {
			c = '?';
			src = end;
		} else {
			src = next;
		}

		if (c <= 0x7F) {
			*dstp++ = (uint8_t)c;
		} else if (c <= 0x7FF) {
			*dstp++ = (uint8_t)(0xC0 | (c >> 6));
			*dstp++ = (uint8_t)(0x80 | (c & 0x3F));
		} else if (c <= 0xFFFF) {
			*dstp++ = (uint8_t)(0xE0 | (c >> 12));
			*dstp++ = (uint8_t)(0x80 | ((c >> 6) & 0x3F));
			*dstp++ = (uint8_t)(0x80 | (c & 0x3F));
		} else {
			*dstp++ = (uint8_t)(0xF0 | (c >> 18));
			*dstp++ = (uint8_t)(0x80 | ((c >> 12) & 0x3F));
			*dstp++ = (uint8_t)(0x80 | ((c >> 6) & 0x3F));
			*dstp++ = (uint8_t)(0x80 | (c & 0x3F));
		}
	}
	*dstp = '\0';
	_string_set_length(dst, (size_t)(dstp - (uint8_t *)dst));
	return dst;
}

char *ai5_cstring_to_utf8_enc(const char *src, size_t len, enum ai5_encoding enc)
{
	if (!src)
		return string_new_len("", 0);
	return to_utf8_internal(src, len ? len : strlen(src), enc);
}

string sjis_cstring_to_utf8(const char *src, size_t len)
{
	if (!src)
		return string_new_len("", 0);
	return to_utf8_internal(src, len ? len : strlen(src), ai5_encoding_effective());
}

string sjis_to_utf8(string src)
{
	if (!src)
		return string_new_len("", 0);
	return to_utf8_internal(src, string_length(src), ai5_encoding_effective());
}

static _Atomic(uint16_t *) g_rev_cp932 = NULL;
static _Atomic(uint16_t *) g_rev_cp936 = NULL;

static const uint16_t *get_rev_cp932(void)
{
	uint16_t *tbl = atomic_load_explicit(&g_rev_cp932, memory_order_acquire);
	if (tbl)
		return tbl;
	uint16_t *nt = calloc(65536, sizeof(uint16_t));
	if (!nt)
		return NULL;
	for (int row = 0; row < 60; row++) {
		int b1 = (row < 31) ? (0x81 + row) : (0xE0 + (row - 31));
		for (int col = 0; col < 189; col++) {
			uint16_t cp = k_cp932_double[row][col];
			if (cp != 0 && nt[cp] == 0)
				nt[cp] = (uint16_t)(((unsigned)b1 << 8) | (unsigned)(0x40 + col));
		}
	}
	uint16_t *expected = NULL;
	if (!atomic_compare_exchange_strong_explicit(&g_rev_cp932, &expected, nt,
			memory_order_release, memory_order_acquire)) {
		free(nt);
		return expected;
	}
	return nt;
}

static const uint16_t *get_rev_cp936(void)
{
	uint16_t *tbl = atomic_load_explicit(&g_rev_cp936, memory_order_acquire);
	if (tbl)
		return tbl;
	uint16_t *nt = calloc(65536, sizeof(uint16_t));
	if (!nt)
		return NULL;
	for (int b1 = 0x81; b1 <= 0xFE; b1++) {
		for (int b2 = 0x40; b2 <= 0xFE; b2++) {
			uint16_t cp = k_cp936_double[b1 - 0x81][b2 - 0x40];
			if (cp != 0 && nt[cp] == 0)
				nt[cp] = (uint16_t)(((unsigned)b1 << 8) | (unsigned)b2);
		}
	}
	uint16_t *expected = NULL;
	if (!atomic_compare_exchange_strong_explicit(&g_rev_cp936, &expected, nt,
			memory_order_release, memory_order_acquire)) {
		free(nt);
		return expected;
	}
	return nt;
}

unsigned unicode_to_sjis(unsigned u)
{
	if (u == 0 || u > 0xFFFFu)
		return 0;
	enum ai5_encoding enc = ai5_encoding_effective();
	if (enc == AI5_ENC_CP936) {
		const uint16_t *rev936 = get_rev_cp936();
		if (rev936) {
			if (rev936[u])
				return rev936[u];
		} else {
			for (int b1 = 0x81; b1 <= 0xFE; b1++) {
				for (int b2 = 0x40; b2 <= 0xFE; b2++) {
					if (u == k_cp936_double[b1 - 0x81][b2 - 0x40])
						return ((unsigned)b1 << 8) | (unsigned)b2;
				}
			}
		}
	}
	const uint16_t *rev932 = get_rev_cp932();
	if (rev932)
		return rev932[u];
	for (int row = 0; row < 60; row++) {
		int b1 = (row < 31) ? (0x81 + row) : (0xE0 + (row - 31));
		for (int col = 0; col < 189; col++) {
			if (u == k_cp932_double[row][col])
				return ((unsigned)b1 << 8) | (unsigned)(0x40 + col);
		}
	}
	return 0;
}

static unsigned utf8_char_to_sjis_bounded(char *dst, const char *_src, size_t max_len, const char **out)
{
	const uint8_t *src = (const uint8_t *)_src;
	if (!src || max_len == 0) {
		*out = _src;
		return 0;
	}

	if (*src <= 0x7F) {
		*out = (const char *)(src + 1);
		*dst = (char)*src;
		return 1;
	}

	int u;
	if (*src >= 0xC0 && *src <= 0xDF && max_len >= 2 && src[1] && (src[1] & 0xC0) == 0x80) {
		u = ((src[0] & 0x1F) << 6) | (src[1] & 0x3F);
		*out = (const char *)(src + 2);
	} else if (*src >= 0xE0 && *src <= 0xEF && max_len >= 3 && src[1] && src[2]
			&& (src[1] & 0xC0) == 0x80 && (src[2] & 0xC0) == 0x80) {
		u = ((src[0] & 0x0F) << 12) | ((src[1] & 0x3F) << 6) | (src[2] & 0x3F);
		*out = (const char *)(src + 3);
	} else {
		size_t rem = max_len - 1;
		src++;
		while (rem > 0 && *src && (*src & 0xC0) == 0x80) {
			src++;
			rem--;
		}
		*out = (const char *)src;
		*dst = '?';
		return 1;
	}

	if (ai5_encoding_effective() != AI5_ENC_CP936 && u > 0xFF60 && u <= 0xFF9F) {
		*dst = (char)(u - 0xFF60 + 0xA0);
		return 1;
	}

	unsigned c = unicode_to_sjis((unsigned)u);
	if (c) {
		dst[0] = (char)(c >> 8);
		dst[1] = (char)(c & 0xFF);
		return 2;
	}
	*dst = '?';
	return 1;
}

unsigned utf8_char_to_sjis(char *dst, const char *_src, const char **out)
{
	return utf8_char_to_sjis_bounded(dst, _src, SIZE_MAX, out);
}

unsigned utf8_sjis_char_length(const char *src, const char **out)
{
	char tmp[2];
	return utf8_char_to_sjis(tmp, src, out);
}

size_t utf8_sjis_length(const char *src)
{
	if (!src)
		return 0;
	size_t len = 0;
	while (*src) {
		len += utf8_sjis_char_length(src, &src);
	}
	return len;
}

static string utf8_to_sjis_internal(const char *src, size_t len)
{
	if (!src || len == 0)
		return string_new_len("", 0);
	const char *end = src + len;
	string dst = string_new_len(NULL, len + 1);
	char *dstp = dst;
	while (src < end && *src) {
		dstp += utf8_char_to_sjis_bounded(dstp, src, (size_t)(end - src), &src);
	}
	*dstp = '\0';
	_string_set_length(dst, (size_t)(dstp - dst));
	return dst;
}

string utf8_cstring_to_sjis(const char *src, size_t len)
{
	if (!src)
		return string_new_len("", 0);
	return utf8_to_sjis_internal(src, len ? len : strlen(src));
}

string utf8_to_sjis(string src)
{
	if (!src)
		return string_new_len("", 0);
	return utf8_to_sjis_internal(src, string_length(src));
}

bool sjis_has_hankaku(const char *_src)
{
	const uint8_t *src = (const uint8_t *)_src;
	while (*src) {
		unsigned step = ai5_encoding_char_len((const char *)src);
		if (step <= 1 && !SJIS_2BYTE(*src))
			return true;
		src += step ? step : 1;
	}
	return false;
}

bool sjis_has_zenkaku(const char *_src)
{
	const uint8_t *src = (const uint8_t *)_src;
	while (*src) {
		if (SJIS_2BYTE(*src)) {
			return true;
		}
		src++;
	}
	return false;
}

int sjis_count_char(const char *_src)
{
	const uint8_t *src = (const uint8_t *)_src;
	int c = 0;
	while (*src) {
		unsigned step = ai5_encoding_char_len((const char *)src);
		c++;
		src += step ? step : 1;
	}
	return c;
}

void sjis_toupper(char *_src)
{
	uint8_t *src = (uint8_t *)_src;
	while (*src) {
		unsigned step = ai5_encoding_char_len((const char *)src);
		if (step <= 1 && *src >= 'a' && *src <= 'z') {
			*src &= 0xDF;
		}
		src += step ? step : 1;
	}
}

char *sjis_toupper2(const char *_src, size_t len)
{
	char *dst = malloc(len + 1);
	if (!dst)
		return NULL;
	memcpy(dst, _src, len);
	dst[len] = '\0';
	sjis_toupper(dst);
	return dst;
}
