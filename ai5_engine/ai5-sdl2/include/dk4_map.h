#ifndef DK4_MAP_H
#define DK4_MAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct dk4_map_object {
	char model[33];
	float x, y, z;
	int32_t yaw_degrees;
	bool hidden;
};

struct dk4_map_actor {
	uint32_t id;
	size_t placement;
};

struct dk4_map_cell {
	uint8_t ids[4];
};

struct dk4_map {
	struct dk4_map_object *objects;
	size_t object_count;
	struct dk4_map_actor *actors;
	size_t actor_count;
	struct dk4_map_cell *selection;
	uint8_t *collision;
	size_t width, height;
};

bool dk4_map_decode(struct dk4_map *map, const uint8_t *data, size_t size);
uint16_t dk4_map_pick(const struct dk4_map *map, float x, float z);
bool dk4_map_can_walk(const struct dk4_map *map, float x0, float z0, float x1, float z1);
void dk4_map_free(struct dk4_map *map);

#endif
