#include "dk4_scene.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "nulib.h"
#include "ai5/arc.h"
#include "ai5/cg.h"
#include "asset.h"

void dk4_scene_free(struct dk4_scene *scene)
{
	for (size_t i = 0; i < scene->mesh_count; i++)
		ai6_xmesh_free(&scene->meshes[i]);
	for (size_t i = 0; i < scene->texture_count; i++) {
		if (scene->textures[i])
			cg_free(scene->textures[i]);
		free(scene->texture_names[i]);
	}
	free(scene->textures);
	free(scene->texture_names);
	free(scene->meshes);
	free(scene->placement_mesh);
	dk4_map_free(&scene->map);
	*scene = (struct dk4_scene){0};
}

static int load_texture(struct dk4_scene *scene, const char *path)
{
	const char *base = path;
	for (const char *p = path; *p; p++) {
		if (*p == '/' || *p == '\\')
			base = p + 1;
	}
	const char *ext = strrchr(base, '.');
	size_t len = ext ? (size_t)(ext - base) : strlen(base);
	if (!len)
		return -1;
	char name[sizeof(((Ai6XMaterial *)0)->tex_name) + sizeof(".MMO")];
	snprintf(name, sizeof(name), "%.*s.MMO", (int)len, base);
	for (size_t i = 0; i < scene->texture_count; i++) {
		if (!strcasecmp(scene->texture_names[i], name))
			return scene->textures[i] ? (int)i : -1;
	}
	if (scene->texture_count == INT_MAX)
		return -1;
	size_t i = scene->texture_count++;
	scene->texture_names = xrealloc(scene->texture_names, scene->texture_count * sizeof(*scene->texture_names));
	scene->textures = xrealloc(scene->textures, scene->texture_count * sizeof(*scene->textures));
	scene->texture_names[i] = xstrdup(name);
	struct archive_data *file = asset_load(ASSET_BG, name);
	scene->textures[i] = file ? asset_cg_decode(file) : NULL;
	if (file)
		archive_data_release(file);
	if (!scene->textures[i]) {
		WARNING("DK4: could not load scene texture \"%s\"", name);
		return -1;
	}
	return (int)i;
}

static bool load_mesh(struct dk4_scene *scene, const char *name, size_t *index)
{
	for (size_t i = 0; i < scene->mesh_count; i++) {
		if (!strcasecmp(scene->meshes[i].name, name)) {
			*index = i;
			return true;
		}
	}
	struct archive_data *file = asset_load(ASSET_DATA, name);
	if (!file)
		return false;
	Ai6XMesh mesh;
	int result = ai6_xmesh_parse(name, file->data, file->size, &mesh);
	archive_data_release(file);
	if (result != 0 || !mesh.tri_count) {
		ai6_xmesh_free(&mesh);
		return false;
	}
	for (uint32_t i = 0; i < mesh.mat_count; i++)
		mesh.mats[i].tex_idx = load_texture(scene, mesh.mats[i].tex_name);
	*index = scene->mesh_count++;
	scene->meshes[*index] = mesh;
	return true;
}

bool dk4_scene_load(struct dk4_scene *scene, const char *map_name, const char *model_name)
{
	struct dk4_scene next = {0};
	struct archive_data *file = asset_load(ASSET_DATA, map_name);
	if (!file)
		return false;
	bool decoded = dk4_map_decode(&next.map, file->data, file->size);
	archive_data_release(file);
	if (!decoded)
		return false;

	next.meshes = xcalloc(next.map.object_count + 1, sizeof(*next.meshes));
	next.placement_mesh = next.map.object_count
			? xcalloc(next.map.object_count, sizeof(*next.placement_mesh)) : NULL;
	size_t base_mesh;
	if (!load_mesh(&next, model_name, &base_mesh))
		goto fail;
	for (size_t i = 0; i < next.map.object_count; i++) {
		if (!load_mesh(&next, next.map.objects[i].model, &next.placement_mesh[i]))
			goto fail;
	}
	dk4_scene_free(scene);
	*scene = next;
	return true;

fail:
	dk4_scene_free(&next);
	return false;
}
