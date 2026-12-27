#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif

#include "ai6_uif.h"
#include "ai6_arc.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define AI6_UIF_MAX_FILE_BYTES   (16u * 1024u * 1024u)
#define AI6_UIF_MAX_TOTAL_BYTES  (64u * 1024u * 1024u)
#define AI6_UIF_MAX_DIR_FILES    512
#define AI6_UIF_MAX_STR_ENTRIES  262144u

static uint32_t uif_hash_u32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static uint32_t uif_hash_str(const char *s, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint8_t)s[i];
        h *= 16777619u;
    }
    return h ? h : 1u;
}

static uint32_t next_pow2(uint32_t v) {
    if (v < 16u) return 16u;
    v--;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
    return v + 1u;
}

static size_t encode_utf8_cp(uint32_t cp, char *dst, size_t cap) {
    if (cp == 0 || cap == 0) return 0;
    if (cp < 0x80u) {
        if (cap < 1u) return 0;
        dst[0] = (char)cp;
        return 1u;
    } else if (cp < 0x800u) {
        if (cap < 2u) return 0;
        dst[0] = (char)(0xC0u | (cp >> 6));
        dst[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2u;
    } else if (cp < 0x10000u) {
        if (cap < 3u) return 0;
        dst[0] = (char)(0xE0u | (cp >> 12));
        dst[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        dst[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3u;
    } else if (cp <= 0x10FFFFu) {
        if (cap < 4u) return 0;
        dst[0] = (char)(0xF0u | (cp >> 18));
        dst[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        dst[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        dst[3] = (char)(0x80u | (cp & 0x3Fu));
        return 4u;
    }
    return 0;
}

void ai6_uif_init(Ai6UifState *uif) {
    if (!uif) return;
    memset(uif, 0, sizeof(*uif));
}

void ai6_uif_close(Ai6UifState *uif) {
    if (!uif) return;
    free(uif->char_ht);
    if (uif->str_ht) {
        for (uint32_t i = 0; i < uif->str_cap; i++) {
            free(uif->str_ht[i].key);
            free(uif->str_ht[i].val);
        }
        free(uif->str_ht);
    }
    memset(uif, 0, sizeof(*uif));
}

/* ---- Character substitution hash table ---- */

static int uif_char_put(Ai6UifState *uif, uint32_t src_cp, uint32_t dst_cp) {
    if (!uif || src_cp == 0 || dst_cp == 0 || src_cp == dst_cp) return 0;
    if (!uif->char_ht || (uif->char_count + 1u) * 2u >= (uif->char_mask + 1u)) {
        uint32_t new_cap = uif->char_ht ? (uif->char_mask + 1u) * 2u : 256u;
        if (new_cap > 262144u) return -1;
        Ai6UifCharEntry *nht = (Ai6UifCharEntry *)calloc(new_cap, sizeof(Ai6UifCharEntry));
        if (!nht) return -1;
        uint32_t nmask = new_cap - 1u;
        if (uif->char_ht) {
            uint32_t old_cap = uif->char_mask + 1u;
            for (uint32_t i = 0; i < old_cap; i++) {
                if (uif->char_ht[i].src_cp != 0) {
                    uint32_t h = uif_hash_u32(uif->char_ht[i].src_cp) & nmask;
                    while (nht[h].src_cp != 0) h = (h + 1u) & nmask;
                    nht[h] = uif->char_ht[i];
                }
            }
            free(uif->char_ht);
        }
        uif->char_ht = nht;
        uif->char_mask = nmask;
    }
    uint32_t h = uif_hash_u32(src_cp) & uif->char_mask;
    while (uif->char_ht[h].src_cp != 0) {
        if (uif->char_ht[h].src_cp == src_cp) {
            uif->char_ht[h].dst_cp = dst_cp;
            return 1;
        }
        h = (h + 1u) & uif->char_mask;
    }
    uif->char_ht[h].src_cp = src_cp;
    uif->char_ht[h].dst_cp = dst_cp;
    uif->char_count++;
    uif->has_charmap = 1;
    return 1;
}

static uint32_t uif_char_lookup(const Ai6UifState *uif, uint32_t cp) {
    if (!uif || !uif->char_ht || cp == 0) return cp;
    uint32_t h = uif_hash_u32(cp) & uif->char_mask;
    while (uif->char_ht[h].src_cp != 0) {
        if (uif->char_ht[h].src_cp == cp) return uif->char_ht[h].dst_cp;
        h = (h + 1u) & uif->char_mask;
    }
    return cp;
}

/* ---- String translation hash table ---- */

static int uif_str_rehash(Ai6UifState *uif, uint32_t new_cap) {
    new_cap = next_pow2(new_cap);
    if (new_cap > AI6_UIF_MAX_STR_ENTRIES * 2u) return -1;
    Ai6UifStrEntry *nht = (Ai6UifStrEntry *)calloc(new_cap, sizeof(Ai6UifStrEntry));
    if (!nht) return -1;
    uint32_t mask = new_cap - 1u;
    if (uif->str_ht) {
        for (uint32_t i = 0; i < uif->str_cap; i++) {
            if (uif->str_ht[i].key) {
                uint32_t h = uif->str_ht[i].hash & mask;
                while (nht[h].key) h = (h + 1u) & mask;
                nht[h] = uif->str_ht[i];
            }
        }
        free(uif->str_ht);
    }
    uif->str_ht = nht;
    uif->str_cap = new_cap;
    return 0;
}

static int uif_str_put(Ai6UifState *uif, const char *key, size_t klen,
                       const char *val, size_t vlen) {
    if (!uif || !key || !val || klen == 0 || vlen == 0) return 0;
    if (klen > 4000u || vlen > 4000u) return 0;
    if (klen == vlen && memcmp(key, val, klen) == 0) return 0;
    if (uif->str_count >= AI6_UIF_MAX_STR_ENTRIES) return 0;

    if (!uif->str_ht || (uif->str_count + 1u) * 10u >= uif->str_cap * 7u) {
        uint32_t next_cap = uif->str_cap ? uif->str_cap * 2u : 1024u;
        if (uif_str_rehash(uif, next_cap) != 0) return -1;
    }

    uint32_t hash = uif_hash_str(key, klen);
    uint32_t mask = uif->str_cap - 1u;
    uint32_t h = hash & mask;
    while (uif->str_ht[h].key) {
        if (uif->str_ht[h].hash == hash &&
            strlen(uif->str_ht[h].key) == klen &&
            memcmp(uif->str_ht[h].key, key, klen) == 0) {
            char *nv = (char *)malloc(vlen + 1u);
            if (!nv) return -1;
            memcpy(nv, val, vlen);
            nv[vlen] = '\0';
            free(uif->str_ht[h].val);
            uif->str_ht[h].val = nv;
            return 1;
        }
        h = (h + 1u) & mask;
    }

    char *nk = (char *)malloc(klen + 1u);
    char *nv = (char *)malloc(vlen + 1u);
    if (!nk || !nv) {
        free(nk);
        free(nv);
        return -1;
    }
    memcpy(nk, key, klen);
    nk[klen] = '\0';
    memcpy(nv, val, vlen);
    nv[vlen] = '\0';
    uif->str_ht[h].key = nk;
    uif->str_ht[h].val = nv;
    uif->str_ht[h].hash = hash;
    uif->str_count++;
    uif->has_textmap = 1;
    return 1;
}

static const char *uif_str_get(const Ai6UifState *uif, const char *key, size_t klen) {
    if (!uif || !uif->str_ht || uif->str_cap == 0 || !key || klen == 0) return NULL;
    uint32_t hash = uif_hash_str(key, klen);
    uint32_t mask = uif->str_cap - 1u;
    uint32_t h = hash & mask;
    while (uif->str_ht[h].key) {
        if (uif->str_ht[h].hash == hash &&
            strlen(uif->str_ht[h].key) == klen &&
            memcmp(uif->str_ht[h].key, key, klen) == 0) {
            return uif->str_ht[h].val;
        }
        h = (h + 1u) & mask;
    }
    return NULL;
}

/* ---- Minimal Zero-Dependency JSON Scanner ---- */

typedef struct {
    const char *buf;
    size_t      len;
    size_t      pos;
} JsonCur;

static void json_skip_ws(JsonCur *c) {
    while (c->pos < c->len) {
        unsigned char ch = (unsigned char)c->buf[c->pos];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            c->pos++;
        } else if (ch == '/' && c->pos + 1u < c->len && c->buf[c->pos + 1u] == '/') {
            c->pos += 2u;
            while (c->pos < c->len && c->buf[c->pos] != '\n') c->pos++;
        } else {
            break;
        }
    }
}

static int hex_val(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
    return -1;
}

static int parse_hex4(const char *s, uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int d = hex_val(s[i]);
        if (d < 0) return -1;
        v = (v << 4) | (uint32_t)d;
    }
    *out = v;
    return 0;
}

static char *json_parse_string(JsonCur *c, size_t *out_len) {
    if (out_len) *out_len = 0;
    json_skip_ws(c);
    if (c->pos >= c->len || c->buf[c->pos] != '"') return NULL;
    c->pos++; /* skip opening '"' */

    size_t cap = 64u;
    size_t len = 0;
    char *out = (char *)malloc(cap);
    if (!out) return NULL;

    while (c->pos < c->len) {
        unsigned char ch = (unsigned char)c->buf[c->pos++];
        if (ch == '"') {
            out[len] = '\0';
            if (out_len) *out_len = len;
            return out;
        }
        if (len + 8u >= cap) {
            if (cap > AI6_UIF_MAX_FILE_BYTES) {
                free(out);
                return NULL;
            }
            size_t ncap = cap * 2u;
            char *nb = (char *)realloc(out, ncap);
            if (!nb) {
                free(out);
                return NULL;
            }
            out = nb;
            cap = ncap;
        }
        if (ch == '\\') {
            if (c->pos >= c->len) {
                free(out);
                return NULL;
            }
            char esc = c->buf[c->pos++];
            switch (esc) {
            case '"':  out[len++] = '"';  break;
            case '\\': out[len++] = '\\'; break;
            case '/':  out[len++] = '/';  break;
            case 'b':  out[len++] = '\b'; break;
            case 'f':  out[len++] = '\f'; break;
            case 'n':  out[len++] = '\n'; break;
            case 'r':  out[len++] = '\r'; break;
            case 't':  out[len++] = '\t'; break;
            case 'u': {
                if (c->len - c->pos < 4u) {
                    free(out);
                    return NULL;
                }
                uint32_t u1 = 0;
                if (parse_hex4(c->buf + c->pos, &u1) != 0) {
                    free(out);
                    return NULL;
                }
                c->pos += 4u;
                uint32_t cp = u1;
                if (u1 >= 0xD800u && u1 <= 0xDBFFu &&
                    c->len - c->pos >= 6u &&
                    c->buf[c->pos] == '\\' && c->buf[c->pos + 1u] == 'u') {
                    uint32_t u2 = 0;
                    if (parse_hex4(c->buf + c->pos + 2u, &u2) == 0 &&
                        u2 >= 0xDC00u && u2 <= 0xDFFFu) {
                        c->pos += 6u;
                        cp = 0x10000u + (((u1 - 0xD800u) << 10) | (u2 - 0xDC00u));
                    }
                }
                len += encode_utf8_cp(cp, out + len, cap - len - 1u);
                break;
            }
            default:
                out[len++] = esc;
                break;
            }
        } else {
            out[len++] = (char)ch;
        }
    }
    free(out);
    return NULL;
}

static int json_skip_value(JsonCur *c, int depth);

static int json_skip_object(JsonCur *c, int depth) {
    if (depth > 32) return -1;
    json_skip_ws(c);
    if (c->pos >= c->len || c->buf[c->pos] != '{') return -1;
    c->pos++;
    json_skip_ws(c);
    if (c->pos < c->len && c->buf[c->pos] == '}') {
        c->pos++;
        return 0;
    }
    while (c->pos < c->len) {
        char *k = json_parse_string(c, NULL);
        if (!k) return -1;
        free(k);
        json_skip_ws(c);
        if (c->pos >= c->len || c->buf[c->pos] != ':') return -1;
        c->pos++;
        if (json_skip_value(c, depth + 1) != 0) return -1;
        json_skip_ws(c);
        if (c->pos < c->len && c->buf[c->pos] == ',') {
            c->pos++;
            json_skip_ws(c);
            if (c->pos < c->len && c->buf[c->pos] == '}') {
                c->pos++;
                return 0;
            }
            continue;
        }
        if (c->pos < c->len && c->buf[c->pos] == '}') {
            c->pos++;
            return 0;
        }
        return -1;
    }
    return -1;
}

static int json_skip_array(JsonCur *c, int depth) {
    if (depth > 32) return -1;
    json_skip_ws(c);
    if (c->pos >= c->len || c->buf[c->pos] != '[') return -1;
    c->pos++;
    json_skip_ws(c);
    if (c->pos < c->len && c->buf[c->pos] == ']') {
        c->pos++;
        return 0;
    }
    while (c->pos < c->len) {
        if (json_skip_value(c, depth + 1) != 0) return -1;
        json_skip_ws(c);
        if (c->pos < c->len && c->buf[c->pos] == ',') {
            c->pos++;
            json_skip_ws(c);
            if (c->pos < c->len && c->buf[c->pos] == ']') {
                c->pos++;
                return 0;
            }
            continue;
        }
        if (c->pos < c->len && c->buf[c->pos] == ']') {
            c->pos++;
            return 0;
        }
        return -1;
    }
    return -1;
}

static int json_skip_value(JsonCur *c, int depth) {
    if (depth > 32) return -1;
    json_skip_ws(c);
    if (c->pos >= c->len) return -1;
    char ch = c->buf[c->pos];
    if (ch == '"') {
        char *s = json_parse_string(c, NULL);
        if (!s) return -1;
        free(s);
        return 0;
    }
    if (ch == '{') return json_skip_object(c, depth + 1);
    if (ch == '[') return json_skip_array(c, depth + 1);
    if (c->len - c->pos >= 4u && memcmp(c->buf + c->pos, "true", 4) == 0) {
        c->pos += 4u;
        return 0;
    }
    if (c->len - c->pos >= 5u && memcmp(c->buf + c->pos, "false", 5) == 0) {
        c->pos += 5u;
        return 0;
    }
    if (c->len - c->pos >= 4u && memcmp(c->buf + c->pos, "null", 4) == 0) {
        c->pos += 4u;
        return 0;
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
        c->pos++;
        while (c->pos < c->len) {
            char n = c->buf[c->pos];
            if ((n >= '0' && n <= '9') || n == '.' || n == 'e' || n == 'E' || n == '+' || n == '-') {
                c->pos++;
            } else {
                break;
            }
        }
        return 0;
    }
    return -1;
}

static char *read_file_bounded(const char *path, size_t max_bytes, size_t *out_len) {
    *out_len = 0;
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return NULL;
    if (st.st_size <= 0 || (uint64_t)st.st_size > (uint64_t)max_bytes) return NULL;
    size_t sz = (size_t)st.st_size;
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    char *buf = (char *)malloc(sz + 1u);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    size_t got = fread(buf, 1, sz, fp);
    fclose(fp);
    if (got != sz) {
        free(buf);
        return NULL;
    }
    buf[sz] = '\0';
    *out_len = sz;
    return buf;
}

/* ---- uif_config.json parser ---- */

static int parse_uif_char_sub_obj(Ai6UifState *uif, JsonCur *c) {
    json_skip_ws(c);
    if (c->pos >= c->len || c->buf[c->pos] != '{') return -1;
    c->pos++;

    int enabled = 1;
    char *src_chars = NULL;
    size_t src_len = 0;
    char *dst_chars = NULL;
    size_t dst_len = 0;

    json_skip_ws(c);
    if (c->pos < c->len && c->buf[c->pos] == '}') {
        c->pos++;
        return 0;
    }

    while (c->pos < c->len) {
        char *key = json_parse_string(c, NULL);
        if (!key) break;
        json_skip_ws(c);
        if (c->pos >= c->len || c->buf[c->pos] != ':') {
            free(key);
            break;
        }
        c->pos++;
        json_skip_ws(c);

        if (strcasecmp(key, "enable") == 0 || strcasecmp(key, "enabled") == 0) {
            if (c->len - c->pos >= 5u && memcmp(c->buf + c->pos, "false", 5) == 0) {
                enabled = 0;
                c->pos += 5u;
            } else if (c->len - c->pos >= 4u && memcmp(c->buf + c->pos, "true", 4) == 0) {
                enabled = 1;
                c->pos += 4u;
            } else if (c->pos < c->len && c->buf[c->pos] == '0') {
                enabled = 0;
                json_skip_value(c, 0);
            } else {
                json_skip_value(c, 0);
            }
        } else if ((strcasecmp(key, "source_characters") == 0 || strcasecmp(key, "source_chars") == 0) &&
                   c->pos < c->len && c->buf[c->pos] == '"') {
            free(src_chars);
            src_chars = json_parse_string(c, &src_len);
        } else if ((strcasecmp(key, "target_characters") == 0 || strcasecmp(key, "target_chars") == 0) &&
                   c->pos < c->len && c->buf[c->pos] == '"') {
            free(dst_chars);
            dst_chars = json_parse_string(c, &dst_len);
        } else {
            if (json_skip_value(c, 0) != 0) {
                free(key);
                break;
            }
        }
        free(key);

        json_skip_ws(c);
        if (c->pos < c->len && c->buf[c->pos] == ',') {
            c->pos++;
            json_skip_ws(c);
            if (c->pos < c->len && c->buf[c->pos] == '}') {
                c->pos++;
                break;
            }
            continue;
        }
        if (c->pos < c->len && c->buf[c->pos] == '}') {
            c->pos++;
            break;
        }
        break;
    }

    int added = 0;
    if (enabled && src_chars && dst_chars && src_len > 0 && dst_len > 0) {
        size_t sp = 0, dp = 0;
        while (sp < src_len && dp < dst_len) {
            uint32_t sc = ai6_decode_next(src_chars, src_len, &sp, AI6_ENC_UTF8);
            uint32_t dc = ai6_decode_next(dst_chars, dst_len, &dp, AI6_ENC_UTF8);
            if (sc == 0 || dc == 0) break;
            if (uif_char_put(uif, sc, dc) > 0) added++;
        }
    }
    free(src_chars);
    free(dst_chars);
    return added;
}

static int load_uif_config_file(Ai6UifState *uif, const char *path) {
    size_t len = 0;
    char *buf = read_file_bounded(path, AI6_UIF_MAX_FILE_BYTES, &len);
    if (!buf) return 0;

    JsonCur c = { buf, len, 0 };
    if (len >= 3u && (uint8_t)buf[0] == 0xEF && (uint8_t)buf[1] == 0xBB && (uint8_t)buf[2] == 0xBF) {
        c.pos = 3u;
    }
    json_skip_ws(&c);
    if (c.pos >= c.len || c.buf[c.pos] != '{') {
        free(buf);
        return 0;
    }
    c.pos++;

    int added = 0;
    char *top_src = NULL;
    size_t top_src_len = 0;
    char *top_dst = NULL;
    size_t top_dst_len = 0;

    json_skip_ws(&c);
    while (c.pos < c.len && c.buf[c.pos] != '}') {
        char *key = json_parse_string(&c, NULL);
        if (!key) break;
        json_skip_ws(&c);
        if (c.pos >= c.len || c.buf[c.pos] != ':') {
            free(key);
            break;
        }
        c.pos++;
        json_skip_ws(&c);

        if (strcasecmp(key, "character_substitution") == 0 && c.pos < c.len && c.buf[c.pos] == '{') {
            int n = parse_uif_char_sub_obj(uif, &c);
            if (n > 0) added += n;
        } else if ((strcasecmp(key, "source_characters") == 0 || strcasecmp(key, "source_chars") == 0) &&
                   c.pos < c.len && c.buf[c.pos] == '"') {
            free(top_src);
            top_src = json_parse_string(&c, &top_src_len);
        } else if ((strcasecmp(key, "target_characters") == 0 || strcasecmp(key, "target_chars") == 0) &&
                   c.pos < c.len && c.buf[c.pos] == '"') {
            free(top_dst);
            top_dst = json_parse_string(&c, &top_dst_len);
        } else {
            if (json_skip_value(&c, 0) != 0) {
                free(key);
                break;
            }
        }
        free(key);

        json_skip_ws(&c);
        if (c.pos < c.len && c.buf[c.pos] == ',') {
            c.pos++;
            json_skip_ws(&c);
            continue;
        }
        break;
    }

    if (added == 0 && top_src && top_dst && top_src_len > 0 && top_dst_len > 0) {
        size_t sp = 0, dp = 0;
        while (sp < top_src_len && dp < top_dst_len) {
            uint32_t sc = ai6_decode_next(top_src, top_src_len, &sp, AI6_ENC_UTF8);
            uint32_t dc = ai6_decode_next(top_dst, top_dst_len, &dp, AI6_ENC_UTF8);
            if (sc == 0 || dc == 0) break;
            if (uif_char_put(uif, sc, dc) > 0) added++;
        }
    }

    free(top_src);
    free(top_dst);
    free(buf);
    return added > 0 ? 1 : 0;
}

/* ---- External JSON translation table parser ---- */

static int is_ignored_map_key(const char *k) {
    return strcasecmp(k, "version") == 0 || strcasecmp(k, "enable") == 0 ||
           strcasecmp(k, "enabled") == 0 || strcasecmp(k, "font") == 0 ||
           strcasecmp(k, "charset") == 0 || strcasecmp(k, "locale") == 0 ||
           strcasecmp(k, "source_characters") == 0 || strcasecmp(k, "target_characters") == 0 ||
           strcasecmp(k, "title") == 0 || strcasecmp(k, "encoding") == 0;
}

static int parse_trans_array_entry(Ai6UifState *uif, JsonCur *c) {
    json_skip_ws(c);
    if (c->pos >= c->len || c->buf[c->pos] != '{') {
        return json_skip_value(c, 0) == 0 ? 0 : -1;
    }
    c->pos++;

    char *orig = NULL;
    size_t orig_len = 0;
    char *trans = NULL;
    size_t trans_len = 0;
    char *orig_name = NULL;
    size_t orig_name_len = 0;
    char *trans_name = NULL;
    size_t trans_name_len = 0;
    int orig_prio = 0;
    int trans_prio = 0;

    json_skip_ws(c);
    if (c->pos < c->len && c->buf[c->pos] == '}') {
        c->pos++;
        return 0;
    }

    while (c->pos < c->len) {
        char *key = json_parse_string(c, NULL);
        if (!key) break;
        json_skip_ws(c);
        if (c->pos >= c->len || c->buf[c->pos] != ':') {
            free(key);
            break;
        }
        c->pos++;
        json_skip_ws(c);

        if (c->pos < c->len && c->buf[c->pos] == '"') {
            size_t vlen = 0;
            char *val = json_parse_string(c, &vlen);
            if (!val) {
                free(key);
                break;
            }
            int op = 0, tp = 0;
            if (strcasecmp(key, "ori") == 0 || strcasecmp(key, "orig") == 0 ||
                strcasecmp(key, "original") == 0 || strcasecmp(key, "org") == 0 ||
                strcasecmp(key, "pre_jp") == 0) {
                op = 3;
            } else if (strcasecmp(key, "post_jp") == 0 || strcasecmp(key, "jp") == 0 ||
                       strcasecmp(key, "ja") == 0 || strcasecmp(key, "src") == 0 ||
                       strcasecmp(key, "source") == 0 || strcasecmp(key, "raw") == 0) {
                op = 2;
            } else if (strcasecmp(key, "post_zh_preview") == 0 || strcasecmp(key, "post_zh") == 0 ||
                       strcasecmp(key, "trans") == 0 || strcasecmp(key, "tra") == 0 ||
                       strcasecmp(key, "translated") == 0 || strcasecmp(key, "translation") == 0 ||
                       strcasecmp(key, "cn") == 0 || strcasecmp(key, "chs") == 0 ||
                       strcasecmp(key, "zh") == 0 || strcasecmp(key, "dst") == 0 ||
                       strcasecmp(key, "target") == 0) {
                tp = 3;
            } else if (strcasecmp(key, "message") == 0 || strcasecmp(key, "text") == 0) {
                tp = 2;
            } else if (strcasecmp(key, "ori_name") == 0 || strcasecmp(key, "orig_name") == 0 ||
                       strcasecmp(key, "name_jp") == 0 || strcasecmp(key, "src_name") == 0) {
                free(orig_name);
                orig_name = val;
                orig_name_len = vlen;
                val = NULL;
            } else if (strcasecmp(key, "name") == 0 || strcasecmp(key, "name_cn") == 0 ||
                       strcasecmp(key, "name_zh") == 0 || strcasecmp(key, "dst_name") == 0) {
                free(trans_name);
                trans_name = val;
                trans_name_len = vlen;
                val = NULL;
            }

            if (val && op > orig_prio && vlen > 0) {
                free(orig);
                orig = val;
                orig_len = vlen;
                orig_prio = op;
                val = NULL;
            } else if (val && tp > trans_prio && vlen > 0) {
                free(trans);
                trans = val;
                trans_len = vlen;
                trans_prio = tp;
                val = NULL;
            }
            free(val);
        } else {
            if (json_skip_value(c, 0) != 0) {
                free(key);
                break;
            }
        }
        free(key);

        json_skip_ws(c);
        if (c->pos < c->len && c->buf[c->pos] == ',') {
            c->pos++;
            json_skip_ws(c);
            if (c->pos < c->len && c->buf[c->pos] == '}') {
                c->pos++;
                break;
            }
            continue;
        }
        if (c->pos < c->len && c->buf[c->pos] == '}') {
            c->pos++;
            break;
        }
        break;
    }

    int added = 0;
    if (orig && trans && orig_len > 0 && trans_len > 0) {
        if (uif_str_put(uif, orig, orig_len, trans, trans_len) > 0) added++;
    }
    if (orig_name && trans_name && orig_name_len > 0 && trans_name_len > 0) {
        if (uif_str_put(uif, orig_name, orig_name_len, trans_name, trans_name_len) > 0) added++;
    }
    free(orig);
    free(trans);
    free(orig_name);
    free(trans_name);
    return added;
}

static int parse_trans_array(Ai6UifState *uif, JsonCur *c) {
    json_skip_ws(c);
    if (c->pos >= c->len || c->buf[c->pos] != '[') return 0;
    c->pos++;
    json_skip_ws(c);
    if (c->pos < c->len && c->buf[c->pos] == ']') {
        c->pos++;
        return 0;
    }
    int added = 0;
    while (c->pos < c->len) {
        int n = parse_trans_array_entry(uif, c);
        if (n < 0) break;
        added += n;
        json_skip_ws(c);
        if (c->pos < c->len && c->buf[c->pos] == ',') {
            c->pos++;
            json_skip_ws(c);
            if (c->pos < c->len && c->buf[c->pos] == ']') {
                c->pos++;
                break;
            }
            continue;
        }
        if (c->pos < c->len && c->buf[c->pos] == ']') {
            c->pos++;
            break;
        }
        break;
    }
    return added;
}

static int parse_trans_object(Ai6UifState *uif, JsonCur *c, int depth) {
    if (depth > 4) return 0;
    json_skip_ws(c);
    if (c->pos >= c->len || c->buf[c->pos] != '{') return 0;
    c->pos++;
    json_skip_ws(c);
    if (c->pos < c->len && c->buf[c->pos] == '}') {
        c->pos++;
        return 0;
    }
    int added = 0;
    while (c->pos < c->len) {
        size_t klen = 0;
        char *key = json_parse_string(c, &klen);
        if (!key) break;
        json_skip_ws(c);
        if (c->pos >= c->len || c->buf[c->pos] != ':') {
            free(key);
            break;
        }
        c->pos++;
        json_skip_ws(c);

        if (c->pos < c->len && c->buf[c->pos] == '"') {
            size_t vlen = 0;
            char *val = json_parse_string(c, &vlen);
            if (val && klen > 0 && vlen > 0 && !is_ignored_map_key(key)) {
                if (uif_str_put(uif, key, klen, val, vlen) > 0) added++;
            }
            free(val);
        } else if (c->pos < c->len && c->buf[c->pos] == '[' &&
                   (strcasecmp(key, "data") == 0 || strcasecmp(key, "messages") == 0 ||
                    strcasecmp(key, "lines") == 0 || strcasecmp(key, "entries") == 0 ||
                    strcasecmp(key, "translations") == 0 || strcasecmp(key, "items") == 0)) {
            added += parse_trans_array(uif, c);
        } else if (c->pos < c->len && c->buf[c->pos] == '{' &&
                   (strcasecmp(key, "strings") == 0 || strcasecmp(key, "translations") == 0 ||
                    strcasecmp(key, "text") == 0 || strcasecmp(key, "dict") == 0 ||
                    strcasecmp(key, "map") == 0)) {
            added += parse_trans_object(uif, c, depth + 1);
        } else {
            if (json_skip_value(c, 0) != 0) {
                free(key);
                break;
            }
        }
        free(key);

        json_skip_ws(c);
        if (c->pos < c->len && c->buf[c->pos] == ',') {
            c->pos++;
            json_skip_ws(c);
            if (c->pos < c->len && c->buf[c->pos] == '}') {
                c->pos++;
                break;
            }
            continue;
        }
        if (c->pos < c->len && c->buf[c->pos] == '}') {
            c->pos++;
            break;
        }
        break;
    }
    return added;
}

static int load_trans_json_file(Ai6UifState *uif, const char *path, size_t *budget_bytes) {
    if (!budget_bytes || *budget_bytes == 0) return 0;
    size_t max_one = *budget_bytes < AI6_UIF_MAX_FILE_BYTES ? *budget_bytes : AI6_UIF_MAX_FILE_BYTES;
    size_t len = 0;
    char *buf = read_file_bounded(path, max_one, &len);
    if (!buf) return 0;
    *budget_bytes -= len;

    JsonCur c = { buf, len, 0 };
    if (len >= 3u && (uint8_t)buf[0] == 0xEF && (uint8_t)buf[1] == 0xBB && (uint8_t)buf[2] == 0xBF) {
        c.pos = 3u;
    }
    json_skip_ws(&c);
    int added = 0;
    if (c.pos < c.len && c.buf[c.pos] == '{') {
        added = parse_trans_object(uif, &c, 0);
    } else if (c.pos < c.len && c.buf[c.pos] == '[') {
        added = parse_trans_array(uif, &c);
    }
    free(buf);
    return added > 0 ? 1 : 0;
}

static int is_skip_json_filename(const char *name) {
    return strcasecmp(name, "uif_config.json") == 0 ||
           strcasecmp(name, "config.json") == 0 ||
           strcasecmp(name, "settings.json") == 0 ||
           strcasecmp(name, "manifest.json") == 0 ||
           strcasecmp(name, "package.json") == 0 ||
           strcasecmp(name, "tsconfig.json") == 0 ||
           strcasecmp(name, "subs_cn_jp.json") == 0;
}

static int find_subdir_ci(const char *parent, const char *sub_name, char *out, size_t cap) {
    DIR *d = opendir(parent);
    if (!d) return -1;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcasecmp(de->d_name, sub_name) == 0) {
            if ((size_t)snprintf(out, cap, "%s/%s", parent, de->d_name) < cap) {
                struct stat st;
                if (stat(out, &st) == 0 && S_ISDIR(st.st_mode)) {
                    closedir(d);
                    return 0;
                }
            }
        }
    }
    closedir(d);
    return -1;
}

static int load_all_json_in_dir(Ai6UifState *uif, const char *dir, size_t *budget_bytes) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    int loaded = 0;
    int seen = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && seen < AI6_UIF_MAX_DIR_FILES && *budget_bytes > 0) {
        size_t nl = strlen(de->d_name);
        if (nl < 6 || strcasecmp(de->d_name + nl - 5, ".json") != 0) continue;
        if (is_skip_json_filename(de->d_name)) continue;
        char full[768];
        if ((size_t)snprintf(full, sizeof(full), "%s/%s", dir, de->d_name) >= sizeof(full)) continue;
        seen++;
        loaded += load_trans_json_file(uif, full, budget_bytes);
    }
    closedir(d);
    return loaded;
}

int ai6_uif_load_dir(Ai6UifState *uif, const char *game_dir) {
    if (!uif || !game_dir || !game_dir[0]) return 0;
    int sources = 0;
    size_t budget = AI6_UIF_MAX_TOTAL_BYTES;
    char p[768];

    /* 1. UniversalInjectorFramework uif_config.json (root, patch/, or parent of ELFIMAGE/) */
    if (ai6_find_file_ci(game_dir, "uif_config.json", p, sizeof(p)) == 0) {
        sources += load_uif_config_file(uif, p);
    }
    if (!uif->has_charmap) {
        char sub[640];
        if (find_subdir_ci(game_dir, "patch", sub, sizeof(sub)) == 0 &&
            ai6_find_file_ci(sub, "uif_config.json", p, sizeof(p)) == 0) {
            sources += load_uif_config_file(uif, p);
        }
    }
    if (!uif->has_charmap) {
        const char *sl = strrchr(game_dir, '/');
        if (sl && sl > game_dir &&
            (strcasecmp(sl + 1, "ELFIMAGE") == 0 || strcasecmp(sl + 1, "data") == 0)) {
            char parent_dir[512];
            size_t plen = (size_t)(sl - game_dir);
            if (plen > 0 && plen < sizeof(parent_dir)) {
                memcpy(parent_dir, game_dir, plen);
                parent_dir[plen] = '\0';
                if (ai6_find_file_ci(parent_dir, "uif_config.json", p, sizeof(p)) == 0) {
                    sources += load_uif_config_file(uif, p);
                }
            }
        }
    }

    /* 2. Direct named JSON translation dictionaries in game_dir */
    static const char *k_trans_files[] = {
        "trans.json", "text.json", "translation.json", "translations.json",
        "cn.json", "chs.json", "zh.json", "ai_trans.json",
        "dict.json", "strings.json", "subs.json", "manual_trans.json",
        "galtransl.json", "text_cn.json", "text_chs.json",
        "mes_cn.json", "mes_chs.json", "chs_text.json",
        "otto_cn.json", "waka_cn.json"
    };
    for (size_t i = 0; i < sizeof(k_trans_files) / sizeof(k_trans_files[0]); i++) {
        if (ai6_find_file_ci(game_dir, k_trans_files[i], p, sizeof(p)) == 0) {
            sources += load_trans_json_file(uif, p, &budget);
        }
    }

    /* 3. GalTransl / hook JSON subdirectories */
    static const char *k_trans_dirs[] = {
        "gt_output", "trans", "translations", "patch", "cn", "chs"
    };
    for (size_t i = 0; i < sizeof(k_trans_dirs) / sizeof(k_trans_dirs[0]); i++) {
        char sub[640];
        if (find_subdir_ci(game_dir, k_trans_dirs[i], sub, sizeof(sub)) == 0) {
            sources += load_all_json_in_dir(uif, sub, &budget);
        }
    }

    return sources;
}

/* ---- Runtime text translation & character substitution ---- */

static size_t normalize_newlines_and_trim(const char *src, size_t len, char *dst, size_t cap) {
    size_t out = 0;
    for (size_t i = 0; i < len && out + 1u < cap; i++) {
        if (src[i] == '\r') {
            if (i + 1u < len && src[i + 1u] == '\n') continue;
            dst[out++] = '\n';
        } else {
            dst[out++] = src[i];
        }
    }
    while (out > 0 && (dst[out - 1u] == '\n' || dst[out - 1u] == ' ' || dst[out - 1u] == '\t')) {
        out--;
    }
    dst[out] = '\0';
    return out;
}

static const char *uif_lookup_utf8_with_speaker(Ai6UifState *uif, const char *utf8, size_t ulen) {
    if (!utf8 || ulen == 0) return NULL;

    /* 1. Exact UTF-8 lookup */
    const char *hit = uif_str_get(uif, utf8, ulen);
    if (hit) {
        snprintf(uif->scratch, sizeof(uif->scratch), "%s", hit);
        return uif->scratch;
    }

    /* 2. Trimmed / normalized-newline lookup */
    char norm[2048];
    size_t nlen = normalize_newlines_and_trim(utf8, ulen, norm, sizeof(norm));
    if (nlen > 0 && (nlen != ulen || memcmp(norm, utf8, ulen) != 0)) {
        hit = uif_str_get(uif, norm, nlen);
        if (hit) {
            snprintf(uif->scratch, sizeof(uif->scratch), "%s", hit);
            return uif->scratch;
        }
    }

    /* 3. Speaker-prefix split lookup for GalTransl-style split entries:
     *    e.g. "［千尋］：おはよう" -> speaker="千尋", body="おはよう" */
    size_t p = 0;
    uint32_t open_cp = ai6_decode_next(norm, nlen, &p, AI6_ENC_UTF8);
    if (open_cp == 0xFF3Bu || open_cp == 0x3010u || open_cp == 0x3008u) {
        uint32_t close_cp = (open_cp == 0xFF3Bu) ? 0xFF3Du
                          : (open_cp == 0x3010u) ? 0x3011u : 0x3009u;
        size_t inner_start = p;
        size_t inner_end = 0;
        size_t after_close = 0;
        int found = 0;
        for (int cnt = 0; p < nlen && cnt < 48; cnt++) {
            size_t before = p;
            uint32_t cp = ai6_decode_next(norm, nlen, &p, AI6_ENC_UTF8);
            if (cp == 0) break;
            if (cp == close_cp) {
                inner_end = before;
                after_close = p;
                found = 1;
                break;
            }
        }
        if (found && inner_end > inner_start && after_close < nlen) {
            size_t body_start = after_close;
            size_t sep_end = after_close;
            /* Skip optional fullwidth/ASCII colon and whitespace after closing bracket */
            while (body_start < nlen) {
                size_t probe = body_start;
                uint32_t cp = ai6_decode_next(norm, nlen, &probe, AI6_ENC_UTF8);
                if (cp == 0xFF1Au || cp == ':' || cp == ' ' || cp == '\t' || cp == 0x3000u || cp == '\n') {
                    body_start = probe;
                    sep_end = probe;
                } else {
                    break;
                }
            }
            if (body_start < nlen) {
                const char *body = norm + body_start;
                size_t blen = nlen - body_start;
                const char *body_tr = uif_str_get(uif, body, blen);
                if (body_tr) {
                    const char *spk = norm + inner_start;
                    size_t slen = inner_end - inner_start;
                    const char *spk_tr = uif_str_get(uif, spk, slen);
                    size_t open_len = inner_start;
                    size_t close_sep_len = sep_end - inner_end;
                    size_t pos = 0;
                    if (open_len < sizeof(uif->scratch) - 1u) {
                        memcpy(uif->scratch + pos, norm, open_len);
                        pos += open_len;
                    }
                    const char *use_spk = spk_tr ? spk_tr : spk;
                    size_t use_slen = spk_tr ? strlen(spk_tr) : slen;
                    if (pos + use_slen < sizeof(uif->scratch) - 1u) {
                        memcpy(uif->scratch + pos, use_spk, use_slen);
                        pos += use_slen;
                    }
                    if (pos + close_sep_len < sizeof(uif->scratch) - 1u) {
                        memcpy(uif->scratch + pos, norm + inner_end, close_sep_len);
                        pos += close_sep_len;
                    }
                    size_t btr_len = strlen(body_tr);
                    size_t avail = sizeof(uif->scratch) - 1u - pos;
                    if (btr_len > avail) btr_len = avail;
                    memcpy(uif->scratch + pos, body_tr, btr_len);
                    pos += btr_len;
                    uif->scratch[pos] = '\0';
                    return uif->scratch;
                }
            }
        }
    }
    return NULL;
}

const char *ai6_uif_translate(Ai6UifState *uif, const char *raw, Ai6Encoding base_enc,
                              Ai6Encoding *out_enc) {
    if (!uif || !raw || !raw[0]) return NULL;
    size_t rlen = strlen(raw);

    /* 1. External JSON text translation dictionary */
    if (uif->has_textmap) {
        char utf8[2048];
        Ai6Encoding primary_enc = (base_enc == AI6_ENC_UTF8) ? AI6_ENC_UTF8 : AI6_ENC_CP932;
        size_t ulen = ai6_to_utf8(raw, rlen, primary_enc, utf8, sizeof(utf8));
        const char *hit = uif_lookup_utf8_with_speaker(uif, utf8, ulen);
        if (!hit && base_enc == AI6_ENC_CP936) {
            ulen = ai6_to_utf8(raw, rlen, AI6_ENC_CP936, utf8, sizeof(utf8));
            hit = uif_lookup_utf8_with_speaker(uif, utf8, ulen);
        }
        if (hit) {
            if (out_enc) *out_enc = AI6_ENC_UTF8;
            return hit;
        }
    }

    /* 2. UniversalInjectorFramework Shift-JIS character substitution tunnel */
    if (uif->has_charmap) {
        Ai6Encoding src_enc = (base_enc == AI6_ENC_UTF8) ? AI6_ENC_UTF8 : AI6_ENC_CP932;
        size_t pos = 0;
        size_t out = 0;
        int changed = 0;
        while (pos < rlen && out + 5u < sizeof(uif->scratch)) {
            uint32_t cp = ai6_decode_next(raw, rlen, &pos, src_enc);
            if (cp == 0) break;
            uint32_t mapped = uif_char_lookup(uif, cp);
            if (mapped != cp) changed = 1;
            out += encode_utf8_cp(mapped, uif->scratch + out, sizeof(uif->scratch) - 1u - out);
        }
        if (changed && out > 0) {
            uif->scratch[out] = '\0';
            if (out_enc) *out_enc = AI6_ENC_UTF8;
            return uif->scratch;
        }
    }

    return NULL;
}
