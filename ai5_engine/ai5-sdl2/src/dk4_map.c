#include "dk4_map.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "nulib/little_endian.h"

enum {
	DK4_MAP_HEADER_SIZE = 24,
	DK4_MAP_OBJECT_SIZE = 0x410,
};

static float read_float(const uint8_t *data, size_t offset)
{
	uint32_t bits = le_get32(data, offset);
	float value;
	memcpy(&value, &bits, sizeof(value));
	return value;
}

bool dk4_map_decode(struct dk4_map *map, const uint8_t *data, size_t size)
{
	if (size < DK4_MAP_HEADER_SIZE || le_get32(data, 0) != 0x10005)
		return false;
	size_t count = le_get32(data, 12);
	if (count > (size - DK4_MAP_HEADER_SIZE) / DK4_MAP_OBJECT_SIZE)
		return false;

	struct dk4_map parsed = {0};
	if (count != 0) {
		parsed.objects = calloc(count, sizeof(*parsed.objects));
		if (!parsed.objects)
			return false;
	}
	parsed.object_count = count;
	for (size_t i = 0; i < count; ++i) {
		const uint8_t *record = data + DK4_MAP_HEADER_SIZE + i * DK4_MAP_OBJECT_SIZE;
		struct dk4_map_object *object = &parsed.objects[i];
		memcpy(object->model, record, sizeof(object->model) - 1);
		object->x = read_float(record, 0x400);
		object->y = read_float(record, 0x404);
		object->z = read_float(record, 0x408);
		uint32_t yaw = le_get32(record, 0x40c);
		object->yaw_degrees = yaw <= INT32_MAX ? (int32_t)yaw : -1 - (int32_t)(UINT32_MAX - yaw);
		if (!isfinite(object->x) || !isfinite(object->y) || !isfinite(object->z)) {
			dk4_map_free(&parsed);
			return false;
		}
	}
	dk4_map_free(map);
	*map = parsed;
	return true;
}

void dk4_map_free(struct dk4_map *map)
{
	free(map->objects);
	*map = (struct dk4_map){0};
}
