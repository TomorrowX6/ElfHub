#include "ai6_area.h"
#include <stdlib.h>
#include <string.h>

static int32_t le32s(const uint8_t *p) {
    return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                     ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

void ai6_area_free(Ai6Area *area) {
    if (!area) return;
    free(area->rects);
    memset(area, 0, sizeof(*area));
}

int ai6_area_parse(const uint8_t *data, size_t size, Ai6Area *out) {
    memset(out, 0, sizeof(*out));
    if (!data || size < 4) return -1;
    uint32_t n = (uint32_t)le32s(data);
    if (n > 4096 || 4u + (size_t)n * 20u > size) return -1;
    out->rects = (Ai6AreaRect *)calloc(n ? n : 1, sizeof(Ai6AreaRect));
    if (!out->rects) return -1;
    out->count = n;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *p = data + 4 + (size_t)i * 20u;
        out->rects[i].id     = le32s(p + 0);
        out->rects[i].left   = le32s(p + 4);
        out->rects[i].top    = le32s(p + 8);
        out->rects[i].right  = le32s(p + 12);
        out->rects[i].bottom = le32s(p + 16);
    }
    return 0;
}

int ai6_area_hit(const Ai6Area *area, int x, int y, int32_t *out_id) {
    if (!area || !area->rects) return -1;
    for (uint32_t i = 0; i < area->count; i++) {
        const Ai6AreaRect *r = &area->rects[i];
        if (r->id < 0) continue;
        if (x >= r->left && x < r->right && y >= r->top && y < r->bottom) {
            if (out_id) *out_id = r->id;
            return (int)i;
        }
    }
    return -1;
}

const Ai6AreaRect *ai6_area_find(const Ai6Area *area, int32_t id) {
    if (!area || !area->rects) return NULL;
    for (uint32_t i = 0; i < area->count; i++) {
        if (area->rects[i].id == id) return &area->rects[i];
    }
    return NULL;
}
