#ifndef AI6_AREA_H
#define AI6_AREA_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int32_t id;
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
} Ai6AreaRect;

typedef struct {
    uint32_t count;
    Ai6AreaRect *rects;
} Ai6Area;

int  ai6_area_parse(const uint8_t *data, size_t size, Ai6Area *out);
void ai6_area_free(Ai6Area *area);
/* Returns matching rect index (or -1) and optionally writes its id. */
int  ai6_area_hit(const Ai6Area *area, int x, int y, int32_t *out_id);
/* Returns the first rect with this id, or NULL. */
const Ai6AreaRect *ai6_area_find(const Ai6Area *area, int32_t id);

#endif /* AI6_AREA_H */
