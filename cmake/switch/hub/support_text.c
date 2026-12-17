#include "support_text.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool push_line(HubTextDoc *doc, size_t *cap, const char *start, size_t len)
{
    if (doc->count == *cap) {
        size_t next = *cap ? *cap * 2 : 64;
        char **grown = realloc(doc->lines, next * sizeof(*grown));
        if (!grown)
            return false;
        doc->lines = grown;
        *cap = next;
    }
    char *copy = malloc(len + 1);
    if (!copy)
        return false;
    memcpy(copy, start, len);
    copy[len] = '\0';
    doc->lines[doc->count++] = copy;
    return true;
}

bool hub_text_doc_from_string(const char *text, HubTextDoc *doc)
{
    if (!doc)
        return false;
    memset(doc, 0, sizeof(*doc));
    if (!text)
        return true;
    size_t cap = 0;
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len > 0 && p[len - 1] == '\r')
            --len;
        /* Soft-wrap lines wider than 84 bytes for 1280px Switch viewer */
        size_t off = 0;
        do {
            size_t chunk = len - off;
            if (chunk > 84) {
                chunk = 84;
                while (chunk > 1 && ((unsigned char)p[off + chunk] & 0xC0u) == 0x80u)
                    --chunk;
            }
            if (!push_line(doc, &cap, p + off, chunk)) {
                hub_text_doc_free(doc);
                return false;
            }
            off += chunk;
        } while (off < len);
        if (!nl)
            break;
        p = nl + 1;
    }
    return true;
}

bool hub_text_doc_load_file(const char *path, size_t max_bytes, HubTextDoc *doc)
{
    if (!path || !doc)
        return false;
    memset(doc, 0, sizeof(*doc));
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return false;
    size_t cap = max_bytes ? max_bytes : 256 * 1024;
    char *buf = malloc(cap + 1);
    if (!buf) {
        fclose(fp);
        return false;
    }
    size_t n = fread(buf, 1, cap, fp);
    fclose(fp);
    buf[n] = '\0';
    bool ok = hub_text_doc_from_string(buf, doc);
    free(buf);
    return ok;
}

void hub_text_doc_free(HubTextDoc *doc)
{
    if (!doc)
        return;
    for (size_t i = 0; i < doc->count; ++i)
        free(doc->lines[i]);
    free(doc->lines);
    doc->lines = NULL;
    doc->count = 0;
}
