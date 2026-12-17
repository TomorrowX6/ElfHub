#include "hub_json.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum {
    JSON_DEFAULT_MAX_BYTES = 4 * 1024 * 1024,
    JSON_MAX_DEPTH = 32,
};

struct HubJson {
    HubJsonType type;
    bool boolean;
    double number;
    char *str;
    struct HubJson **items;
    char **keys;
    size_t count;
    size_t cap;
};

typedef struct {
    const char *p;
    const char *end;
    unsigned depth;
} Parser;

static void skip_ws(Parser *st)
{
    while (st->p < st->end) {
        char c = *st->p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
            ++st->p;
        else
            break;
    }
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool buf_append(char **buf, size_t *len, size_t *cap, const char *data, size_t n)
{
    if (*len + n + 1 > *cap) {
        size_t next = *cap ? *cap * 2 : 64;
        while (next < *len + n + 1)
            next *= 2;
        char *grown = realloc(*buf, next);
        if (!grown)
            return false;
        *buf = grown;
        *cap = next;
    }
    memcpy(*buf + *len, data, n);
    *len += n;
    (*buf)[*len] = '\0';
    return true;
}

static bool buf_append_cp(char **buf, size_t *len, size_t *cap, uint32_t cp)
{
    char tmp[4];
    size_t n = 0;
    if (cp == 0 || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu))
        return false;
    if (cp < 0x80u) {
        tmp[n++] = (char)cp;
    } else if (cp < 0x800u) {
        tmp[n++] = (char)(0xC0u | (cp >> 6));
        tmp[n++] = (char)(0x80u | (cp & 0x3Fu));
    } else if (cp < 0x10000u) {
        tmp[n++] = (char)(0xE0u | (cp >> 12));
        tmp[n++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        tmp[n++] = (char)(0x80u | (cp & 0x3Fu));
    } else {
        tmp[n++] = (char)(0xF0u | (cp >> 18));
        tmp[n++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        tmp[n++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        tmp[n++] = (char)(0x80u | (cp & 0x3Fu));
    }
    return buf_append(buf, len, cap, tmp, n);
}

static bool parse_hex4(Parser *st, uint32_t *out)
{
    if (st->end - st->p < 4)
        return false;
    int h0 = hex_digit(st->p[0]);
    int h1 = hex_digit(st->p[1]);
    int h2 = hex_digit(st->p[2]);
    int h3 = hex_digit(st->p[3]);
    if (h0 < 0 || h1 < 0 || h2 < 0 || h3 < 0)
        return false;
    *out = ((uint32_t)h0 << 12) | ((uint32_t)h1 << 8) | ((uint32_t)h2 << 4) | (uint32_t)h3;
    st->p += 4;
    return true;
}

static char *parse_raw_string(Parser *st)
{
    if (st->p >= st->end || *st->p != '"')
        return NULL;
    ++st->p;
    char *out = NULL;
    size_t len = 0, cap = 0;
    if (!buf_append(&out, &len, &cap, "", 0))
        return NULL;
    while (st->p < st->end) {
        unsigned char c = (unsigned char)*st->p++;
        if (c == '"')
            return out;
        if (c < 0x20u)
            goto fail;
        if (c == '\\') {
            if (st->p >= st->end)
                goto fail;
            char esc = *st->p++;
            char lit = 0;
            switch (esc) {
            case '"':  lit = '"'; break;
            case '\\': lit = '\\'; break;
            case '/':  lit = '/'; break;
            case 'b':  lit = '\b'; break;
            case 'f':  lit = '\f'; break;
            case 'n':  lit = '\n'; break;
            case 'r':  lit = '\r'; break;
            case 't':  lit = '\t'; break;
            case 'u': {
                uint32_t cp = 0;
                if (!parse_hex4(st, &cp))
                    goto fail;
                if (cp >= 0xD800u && cp <= 0xDBFFu) {
                    if (st->end - st->p < 2 || st->p[0] != '\\' || st->p[1] != 'u')
                        goto fail;
                    st->p += 2;
                    uint32_t low = 0;
                    if (!parse_hex4(st, &low) || low < 0xDC00u || low > 0xDFFFu)
                        goto fail;
                    cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                }
                if (!buf_append_cp(&out, &len, &cap, cp))
                    goto fail;
                continue;
            }
            default:
                goto fail;
            }
            if (!buf_append(&out, &len, &cap, &lit, 1))
                goto fail;
        } else {
            char ch = (char)c;
            if (!buf_append(&out, &len, &cap, &ch, 1))
                goto fail;
        }
    }
fail:
    free(out);
    return NULL;
}

static HubJson *parse_value(Parser *st);

static bool container_grow(HubJson *node, bool with_keys)
{
    if (node->count < node->cap)
        return true;
    size_t next = node->cap ? node->cap * 2 : 8;
    HubJson **items = realloc(node->items, next * sizeof(*items));
    if (!items)
        return false;
    node->items = items;
    if (with_keys) {
        char **keys = realloc(node->keys, next * sizeof(*keys));
        if (!keys)
            return false;
        node->keys = keys;
    }
    node->cap = next;
    return true;
}

static HubJson *parse_array(Parser *st)
{
    if (st->depth >= JSON_MAX_DEPTH)
        return NULL;
    ++st->p;
    ++st->depth;
    HubJson *node = calloc(1, sizeof(*node));
    if (!node)
        goto fail;
    node->type = HUB_JSON_ARRAY;
    skip_ws(st);
    if (st->p < st->end && *st->p == ']') {
        ++st->p;
        --st->depth;
        return node;
    }
    for (;;) {
        skip_ws(st);
        HubJson *elem = parse_value(st);
        if (!elem || !container_grow(node, false)) {
            hub_json_free(elem);
            goto fail;
        }
        node->items[node->count++] = elem;
        skip_ws(st);
        if (st->p >= st->end)
            goto fail;
        if (*st->p == ']') {
            ++st->p;
            --st->depth;
            return node;
        }
        if (*st->p != ',')
            goto fail;
        ++st->p;
    }
fail:
    --st->depth;
    hub_json_free(node);
    return NULL;
}

static HubJson *parse_object(Parser *st)
{
    if (st->depth >= JSON_MAX_DEPTH)
        return NULL;
    ++st->p;
    ++st->depth;
    HubJson *node = calloc(1, sizeof(*node));
    if (!node)
        goto fail;
    node->type = HUB_JSON_OBJECT;
    skip_ws(st);
    if (st->p < st->end && *st->p == '}') {
        ++st->p;
        --st->depth;
        return node;
    }
    for (;;) {
        skip_ws(st);
        char *key = parse_raw_string(st);
        if (!key)
            goto fail;
        skip_ws(st);
        if (st->p >= st->end || *st->p != ':') {
            free(key);
            goto fail;
        }
        ++st->p;
        skip_ws(st);
        HubJson *val = parse_value(st);
        if (!val || !container_grow(node, true)) {
            free(key);
            hub_json_free(val);
            goto fail;
        }
        node->keys[node->count] = key;
        node->items[node->count] = val;
        ++node->count;
        skip_ws(st);
        if (st->p >= st->end)
            goto fail;
        if (*st->p == '}') {
            ++st->p;
            --st->depth;
            return node;
        }
        if (*st->p != ',')
            goto fail;
        ++st->p;
    }
fail:
    --st->depth;
    hub_json_free(node);
    return NULL;
}

static HubJson *parse_number(Parser *st)
{
    const char *start = st->p;
    if (st->p < st->end && *st->p == '-')
        ++st->p;
    if (st->p >= st->end)
        return NULL;
    if (*st->p == '0') {
        ++st->p;
    } else if (*st->p >= '1' && *st->p <= '9') {
        while (st->p < st->end && *st->p >= '0' && *st->p <= '9')
            ++st->p;
    } else {
        return NULL;
    }
    if (st->p < st->end && *st->p == '.') {
        ++st->p;
        if (st->p >= st->end || *st->p < '0' || *st->p > '9')
            return NULL;
        while (st->p < st->end && *st->p >= '0' && *st->p <= '9')
            ++st->p;
    }
    if (st->p < st->end && (*st->p == 'e' || *st->p == 'E')) {
        ++st->p;
        if (st->p < st->end && (*st->p == '+' || *st->p == '-'))
            ++st->p;
        if (st->p >= st->end || *st->p < '0' || *st->p > '9')
            return NULL;
        while (st->p < st->end && *st->p >= '0' && *st->p <= '9')
            ++st->p;
    }
    size_t len = (size_t)(st->p - start);
    if (len == 0 || len >= 128)
        return NULL;
    char tmp[128];
    memcpy(tmp, start, len);
    tmp[len] = '\0';
    errno = 0;
    char *endptr = NULL;
    double val = strtod(tmp, &endptr);
    if (errno == ERANGE || endptr != tmp + len || !isfinite(val))
        return NULL;
    HubJson *node = calloc(1, sizeof(*node));
    if (!node)
        return NULL;
    node->type = HUB_JSON_NUMBER;
    node->number = val;
    return node;
}

static HubJson *parse_value(Parser *st)
{
    skip_ws(st);
    if (st->p >= st->end)
        return NULL;
    char c = *st->p;
    if (c == '{')
        return parse_object(st);
    if (c == '[')
        return parse_array(st);
    if (c == '"') {
        char *s = parse_raw_string(st);
        if (!s)
            return NULL;
        HubJson *node = calloc(1, sizeof(*node));
        if (!node) {
            free(s);
            return NULL;
        }
        node->type = HUB_JSON_STRING;
        node->str = s;
        return node;
    }
    if (c == '-' || (c >= '0' && c <= '9'))
        return parse_number(st);
    if (st->end - st->p >= 4 && memcmp(st->p, "true", 4) == 0) {
        st->p += 4;
        HubJson *node = calloc(1, sizeof(*node));
        if (!node) return NULL;
        node->type = HUB_JSON_BOOL;
        node->boolean = true;
        return node;
    }
    if (st->end - st->p >= 5 && memcmp(st->p, "false", 5) == 0) {
        st->p += 5;
        HubJson *node = calloc(1, sizeof(*node));
        if (!node) return NULL;
        node->type = HUB_JSON_BOOL;
        node->boolean = false;
        return node;
    }
    if (st->end - st->p >= 4 && memcmp(st->p, "null", 4) == 0) {
        st->p += 4;
        HubJson *node = calloc(1, sizeof(*node));
        if (!node) return NULL;
        node->type = HUB_JSON_NULL;
        return node;
    }
    return NULL;
}

HubJson *hub_json_parse(const char *text, size_t max_bytes)
{
    if (!text)
        return NULL;
    size_t limit = max_bytes ? max_bytes : JSON_DEFAULT_MAX_BYTES;
    size_t len = strnlen(text, limit + 1);
    if (len == 0 || len > limit)
        return NULL;
    Parser st = {.p = text, .end = text + len, .depth = 0};
    HubJson *root = parse_value(&st);
    if (!root)
        return NULL;
    skip_ws(&st);
    if (st.p != st.end) {
        hub_json_free(root);
        return NULL;
    }
    return root;
}

void hub_json_free(HubJson *node)
{
    if (!node)
        return;
    free(node->str);
    if (node->items) {
        for (size_t i = 0; i < node->count; ++i)
            hub_json_free(node->items[i]);
        free(node->items);
    }
    if (node->keys) {
        for (size_t i = 0; i < node->count; ++i)
            free(node->keys[i]);
        free(node->keys);
    }
    free(node);
}

HubJsonType hub_json_type(const HubJson *node) { return node ? node->type : HUB_JSON_NULL; }
bool hub_json_is_object(const HubJson *node) { return node && node->type == HUB_JSON_OBJECT; }
bool hub_json_is_array(const HubJson *node)  { return node && node->type == HUB_JSON_ARRAY; }
bool hub_json_is_string(const HubJson *node) { return node && node->type == HUB_JSON_STRING; }
bool hub_json_is_number(const HubJson *node) { return node && node->type == HUB_JSON_NUMBER; }
bool hub_json_is_bool(const HubJson *node)   { return node && node->type == HUB_JSON_BOOL; }

const char *hub_json_string(const HubJson *node)
{
    return (node && node->type == HUB_JSON_STRING) ? node->str : NULL;
}

bool hub_json_bool(const HubJson *node, bool fallback)
{
    return (node && node->type == HUB_JSON_BOOL) ? node->boolean : fallback;
}

bool hub_json_number(const HubJson *node, double *out)
{
    if (!node || node->type != HUB_JSON_NUMBER || !out)
        return false;
    *out = node->number;
    return true;
}

bool hub_json_uint64(const HubJson *node, uint64_t *out)
{
    if (!node || node->type != HUB_JSON_NUMBER || !out)
        return false;
    if (node->number < 0.0 || node->number > 9007199254740991.0)
        return false;
    uint64_t v = (uint64_t)node->number;
    if ((double)v != node->number)
        return false;
    *out = v;
    return true;
}

bool hub_json_int64(const HubJson *node, int64_t *out)
{
    if (!node || node->type != HUB_JSON_NUMBER || !out)
        return false;
    if (node->number < -9007199254740991.0 || node->number > 9007199254740991.0)
        return false;
    int64_t v = (int64_t)node->number;
    if ((double)v != node->number)
        return false;
    *out = v;
    return true;
}

size_t hub_json_len(const HubJson *node)
{
    if (!node || (node->type != HUB_JSON_ARRAY && node->type != HUB_JSON_OBJECT))
        return 0;
    return node->count;
}

const HubJson *hub_json_at(const HubJson *node, size_t index)
{
    if (!node || (node->type != HUB_JSON_ARRAY && node->type != HUB_JSON_OBJECT) || index >= node->count)
        return NULL;
    return node->items[index];
}

const char *hub_json_key_at(const HubJson *object, size_t index)
{
    if (!object || object->type != HUB_JSON_OBJECT || index >= object->count)
        return NULL;
    return object->keys[index];
}

const HubJson *hub_json_get(const HubJson *object, const char *key)
{
    if (!object || object->type != HUB_JSON_OBJECT || !key)
        return NULL;
    for (size_t i = 0; i < object->count; ++i)
        if (!strcmp(object->keys[i], key))
            return object->items[i];
    return NULL;
}

const char *hub_json_get_string(const HubJson *object, const char *key)
{
    return hub_json_string(hub_json_get(object, key));
}
