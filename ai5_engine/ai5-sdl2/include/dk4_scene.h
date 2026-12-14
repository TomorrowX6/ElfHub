#ifndef DK4_SCENE_H
#define DK4_SCENE_H

#include "ai6_xmesh.h"
#include "dk4_map.h"

struct cg;

struct dk4_scene {
	struct dk4_map map;
	Ai6XMesh *meshes;
	size_t mesh_count;
	size_t *placement_mesh;
	struct cg **textures;
	char **texture_names;
	size_t texture_count;
};

bool dk4_scene_load(struct dk4_scene *scene, const char *map_name, const char *model_name);
void dk4_scene_free(struct dk4_scene *scene);

#endif
