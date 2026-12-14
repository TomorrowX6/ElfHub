#include "dk4_map.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "nulib/little_endian.h"

enum {
	DK4_MAP_HEADER_SIZE = 24,
	DK4_MAP_OBJECT_SIZE = 0x410,
	DK4_MAP_ACTOR_SIZE = 0x10c,
	DK4_MAP_REGION_SIZE = 0x120,
	DK4_GRID_SUBDIVISIONS = 20,
	DK4_GRID_SCALE = 10,
};

static float read_float(const uint8_t *data, size_t offset)
{
	uint32_t bits = le_get32(data, offset);
	float value;
	memcpy(&value, &bits, sizeof(value));
	return value;
}

static bool grid_cell(const struct dk4_map *map, float x, float z,
		size_t *col, size_t *row)
{
	double grid_x = (double)x * DK4_GRID_SCALE;
	double grid_z = (double)z * DK4_GRID_SCALE;
	if (!(grid_x >= 0 && grid_x < map->width && grid_z >= 0 && grid_z < map->height))
		return false;
	*col = (size_t)grid_x;
	*row = (size_t)grid_z;
	return true;
}

uint16_t dk4_map_pick(const struct dk4_map *map, float x, float z)
{
	size_t col, row;
	if (!grid_cell(map, x, z, &col, &row))
		return UINT16_MAX;
	uint8_t id = map->selection[row * map->width + col].ids[0];
	return id == UINT8_MAX ? UINT16_MAX : id;
}

bool dk4_map_can_walk(const struct dk4_map *map, float x0, float z0, float x1, float z1)
{
	size_t col, row, end_col, end_row;
	if (!grid_cell(map, x0, z0, &col, &row)
			|| !grid_cell(map, x1, z1, &end_col, &end_row))
		return false;

	double gx = (double)x0 * DK4_GRID_SCALE, gz = (double)z0 * DK4_GRID_SCALE;
	double dx = ((double)x1 - x0) * DK4_GRID_SCALE;
	double dz = ((double)z1 - z0) * DK4_GRID_SCALE;
	while (col != end_col || row != end_row) {
		double tx = col == end_col ? INFINITY : (col + (dx > 0) - gx) / dx;
		double tz = row == end_row ? INFINITY : (row + (dz > 0) - gz) / dz;
		if (tx <= tz)
			col = dx > 0 ? col + 1 : col - 1;
		if (tz <= tx)
			row = dz > 0 ? row + 1 : row - 1;
		if (map->collision[row * map->width + col] != 0)
			return false;
	}
	return map->collision[end_row * map->width + end_col] == 0;
}

static size_t region_bound(float value, size_t limit)
{
	double scaled = (double)value * DK4_GRID_SCALE;
	return scaled <= 0 ? 0 : scaled >= limit ? limit : (size_t)scaled;
}

bool dk4_map_decode(struct dk4_map *map, const uint8_t *data, size_t size)
{
	if (size < DK4_MAP_HEADER_SIZE || le_get32(data, 0) != 0x10005)
		return false;
	size_t count = le_get32(data, 12);
	if (count > (size - DK4_MAP_HEADER_SIZE) / DK4_MAP_OBJECT_SIZE)
		return false;
	size_t actor_offset = DK4_MAP_HEADER_SIZE + count * DK4_MAP_OBJECT_SIZE;
	size_t actor_count = le_get32(data, 16);
	if (actor_count > (size - actor_offset) / DK4_MAP_ACTOR_SIZE)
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
		size_t name_start = 0, name_end = 0;
		while (name_end < 0x400 && record[name_end]) {
			uint8_t ch = record[name_end++];
			if (((ch >= 0x81 && ch <= 0x9f) || (ch >= 0xe0 && ch <= 0xfc))
					&& name_end < 0x400 && record[name_end])
				name_end++;
			else if (ch == '/' || ch == '\\')
				name_start = name_end;
		}
		size_t name_len = name_end - name_start;
		if (name_len >= sizeof(object->model))
			goto fail;
		memcpy(object->model, record + name_start, name_len);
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
	if (actor_count) {
		parsed.actors = calloc(actor_count, sizeof(*parsed.actors));
		if (!parsed.actors) {
			dk4_map_free(&parsed);
			return false;
		}
	}
	parsed.actor_count = actor_count;
	for (size_t i = 0; i < actor_count; i++) {
		const uint8_t *record = data + actor_offset + i * DK4_MAP_ACTOR_SIZE;
		size_t placement = le_get32(record, 0);
		if (placement >= count) {
			dk4_map_free(&parsed);
			return false;
		}
		parsed.actors[i] = (struct dk4_map_actor){le_get32(record, 4), placement};
	}
	size_t region_offset = actor_offset + actor_count * DK4_MAP_ACTOR_SIZE;
	size_t region_count = le_get32(data, 20);
	if (region_count > (size - region_offset) / DK4_MAP_REGION_SIZE)
		goto fail;
	size_t collision_offset = region_offset + region_count * DK4_MAP_REGION_SIZE;
	size_t width = le_get32(data, 4), height = le_get32(data, 8);
	if (!width || !height || width > (size - collision_offset)
			/ DK4_GRID_SUBDIVISIONS / DK4_GRID_SUBDIVISIONS / height)
		goto fail;
	parsed.width = width * DK4_GRID_SUBDIVISIONS;
	parsed.height = height * DK4_GRID_SUBDIVISIONS;
	size_t cells = parsed.width * parsed.height;
	if (cells > SIZE_MAX / sizeof(*parsed.selection))
		goto fail;
	parsed.selection = malloc(cells * sizeof(*parsed.selection));
	if (!parsed.selection)
		goto fail;
	memset(parsed.selection, UINT8_MAX, cells * sizeof(*parsed.selection));
	for (size_t i = region_count; i > 0; i--) {
		const uint8_t *record = data + region_offset + (i - 1) * DK4_MAP_REGION_SIZE;
		float x0 = read_float(record, 4), z0 = read_float(record, 12);
		float x1 = read_float(record, 16), z1 = read_float(record, 24);
		if (!isfinite(x0) || !isfinite(z0) || !isfinite(x1) || !isfinite(z1))
			goto fail;
		if (record[0] == UINT8_MAX)
			continue;
		size_t col0 = region_bound(x0, parsed.width), col1 = region_bound(x1, parsed.width);
		size_t row0 = region_bound(z0, parsed.height), row1 = region_bound(z1, parsed.height);
		for (size_t row = row0; row < row1; row++) {
			for (size_t col = col0; col < col1; col++) {
				struct dk4_map_cell *cell = &parsed.selection[row * parsed.width + col];
				for (size_t slot = 0; slot < sizeof(cell->ids); slot++) {
					if (cell->ids[slot] == UINT8_MAX) {
						cell->ids[slot] = record[0];
						break;
					}
				}
			}
		}
	}
	parsed.collision = malloc(cells);
	if (!parsed.collision)
		goto fail;
	memcpy(parsed.collision, data + collision_offset, cells);
	dk4_map_free(map);
	*map = parsed;
	return true;
fail:
	dk4_map_free(&parsed);
	return false;
}

void dk4_map_free(struct dk4_map *map)
{
	free(map->objects);
	free(map->actors);
	free(map->selection);
	free(map->collision);
	*map = (struct dk4_map){0};
}
