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

struct dk4_map {
	struct dk4_map_object *objects;
	size_t object_count;
	struct dk4_map_actor *actors;
	size_t actor_count;
};

bool dk4_map_decode(struct dk4_map *map, const uint8_t *data, size_t size);
void dk4_map_free(struct dk4_map *map);

#endif
