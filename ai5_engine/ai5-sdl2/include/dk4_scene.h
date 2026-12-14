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
	float x, y, z, yaw, pitch, distance;
	size_t object_mesh;
	bool has_object_mesh;
};

bool dk4_scene_load(struct dk4_scene *scene, const char *map_name, const char *model_name);
void dk4_scene_free(struct dk4_scene *scene);
bool dk4_scene_register_object_model(struct dk4_scene *scene, const char *name);
struct dk4_map_object *dk4_scene_actor(struct dk4_scene *scene, uint32_t id);
void dk4_scene_render(const struct dk4_scene *scene, struct cg *dst, float *depth,
		uint16_t *selection, unsigned alpha_cut);
bool dk4_scene_unproject(const struct dk4_scene *scene, int width, int height,
		int px, int py, float depth, float *x, float *z);

#endif
