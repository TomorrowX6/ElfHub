#include "dk4_scene.h"

#include <math.h>
#include <string.h>

#include "ai5/cg.h"

/* Perspective-correct triangle rasterization adapted from ai6_3dmap.c. */
typedef struct {
    float x, y, z; /* view-space or projected screen x, y, inv_z */
    float u, v;    /* u*inv_z, v*inv_z after projection */
    float shade;
} ClipVert;

static ClipVert lerp_v(const ClipVert *a, const ClipVert *b, float t) {
    ClipVert r;
    r.x = a->x + (b->x - a->x) * t;
    r.y = a->y + (b->y - a->y) * t;
    r.z = a->z + (b->z - a->z) * t;
    r.u = a->u + (b->u - a->u) * t;
    r.v = a->v + (b->v - a->v) * t;
    r.shade = a->shade + (b->shade - a->shade) * t;
    return r;
}

static void raster_tri(struct cg *dst, float *zbuf, uint16_t *selection, uint16_t id,
                       const ClipVert *p0, const ClipVert *p1, const ClipVert *p2,
                       const struct cg *tex, float mr, float mg, float mb, unsigned alpha_cut) {
    const int W = dst->metrics.w, H = dst->metrics.h;
    /* Backface / degenerate check (screen-space signed area) */
    float area = (p1->x - p0->x) * (p2->y - p0->y) - (p2->x - p0->x) * (p1->y - p0->y);
    if (!isfinite(area) || fabsf(area) < 0.5f) return;
    /* Ensure counter-clockwise orientation in screen coords for edge functions */
    const ClipVert *v0 = p0, *v1 = p1, *v2 = p2;
    if (area < 0.0f) { v1 = p2; v2 = p1; area = -area; }
    float inv_area = 1.0f / area;

    float fminx = fminf(v0->x, fminf(v1->x, v2->x));
    float fmaxx = fmaxf(v0->x, fmaxf(v1->x, v2->x));
    float fminy = fminf(v0->y, fminf(v1->y, v2->y));
    float fmaxy = fmaxf(v0->y, fmaxf(v1->y, v2->y));
    if (!isfinite(fminx) || !isfinite(fmaxx) || !isfinite(fminy) || !isfinite(fmaxy)) return;
    if (fmaxx < 0.0f || fmaxy < 0.0f || fminx >= (float)W || fminy >= (float)H) return;
    int minx = (fminx <= 0.0f) ? 0 : (int)floorf(fminx);
    int maxx = (fmaxx >= (float)(W - 1)) ? (W - 1) : (int)ceilf(fmaxx);
    int miny = (fminy <= 0.0f) ? 0 : (int)floorf(fminy);
    int maxy = (fmaxy >= (float)(H - 1)) ? (H - 1) : (int)ceilf(fmaxy);
    if (minx > maxx || miny > maxy) return;

    float dx12 = v2->x - v1->x, dy12 = v2->y - v1->y;
    float dx20 = v0->x - v2->x, dy20 = v0->y - v2->y;
    float dx01 = v1->x - v0->x, dy01 = v1->y - v0->y;

    int tw = tex ? tex->metrics.w : 0;
    int th = tex ? tex->metrics.h : 0;
    const uint8_t *tpx = tex ? tex->pixels : NULL;

    for (int y = miny; y <= maxy; y++) {
        float py = (float)y + 0.5f;
        float px0 = (float)minx + 0.5f;
        float w0 = (py - v1->y) * dx12 - (px0 - v1->x) * dy12;
        float w1 = (py - v2->y) * dx20 - (px0 - v2->x) * dy20;
        float w2 = (py - v0->y) * dx01 - (px0 - v0->x) * dy01;

        size_t row_off = (size_t)y * (size_t)W;
        for (int x = minx; x <= maxx; x++, w0 -= dy12, w1 -= dy20, w2 -= dy01) {
            if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;
            float b0 = w0 * inv_area;
            float b1 = w1 * inv_area;
            float b2 = w2 * inv_area;

            float inv_z = b0 * v0->z + b1 * v1->z + b2 * v2->z; /* z stores 1/z_view */
            size_t idx = row_off + (size_t)x;
            if (inv_z <= zbuf[idx]) continue; /* larger 1/z = closer */

            float z = 1.0f / inv_z;
            float sh = (b0 * v0->shade + b1 * v1->shade + b2 * v2->shade);

            uint8_t cr, cg, cb;
            uint8_t ca = 255;
            if (tpx && tw > 0 && th > 0) {
                float u = (b0 * v0->u + b1 * v1->u + b2 * v2->u) * z;
                float v = (b0 * v0->v + b1 * v1->v + b2 * v2->v) * z;
                if (!isfinite(u) || !isfinite(v)) continue;
                u = u - floorf(u);
                v = v - floorf(v);
                int tx = (int)(u * (float)tw);
                int ty = (int)(v * (float)th);
                if (tx < 0) tx = 0; else if (tx >= tw) tx = tw - 1;
                if (ty < 0) ty = 0; else if (ty >= th) ty = th - 1;
                size_t pixel = (size_t)ty * tw + tx;
                const uint8_t *sp = tex->palette
                    ? tex->palette + 4u * tpx[pixel] : tpx + 4u * pixel;
                ca = tex->metrics.has_alpha && !tex->palette ? sp[3] : 255;
                if (ca == 0) continue;
                cb = (uint8_t)fmaxf(0.0f, fminf(255.0f, sp[tex->palette ? 0 : 2] * mb * sh));
                cg = (uint8_t)fmaxf(0.0f, fminf(255.0f, sp[1] * mg * sh));
                cr = (uint8_t)fmaxf(0.0f, fminf(255.0f, sp[tex->palette ? 2 : 0] * mr * sh));
            } else {
                cb = (uint8_t)fmaxf(0.0f, fminf(255.0f, 200.0f * mb * sh));
                cg = (uint8_t)fmaxf(0.0f, fminf(255.0f, 200.0f * mg * sh));
                cr = (uint8_t)fmaxf(0.0f, fminf(255.0f, 200.0f * mr * sh));
            }

            if (ca <= alpha_cut) continue;
            if (ca >= 128) {
                zbuf[idx] = inv_z;
                if (selection) selection[idx] = id;
            }
            ca -= alpha_cut;
            uint8_t *dp = dst->pixels + idx * 4u;
            if (ca == 255) {
                dp[0] = cr; dp[1] = cg; dp[2] = cb; dp[3] = 255;
            } else {
                unsigned a = ca;
                unsigned inv = 255u - a;
                unsigned background = (dp[3] * inv + 127u) / 255u;
                unsigned alpha = a + background;
                dp[0] = (uint8_t)((cr * a + dp[0] * background + alpha / 2u) / alpha);
                dp[1] = (uint8_t)((cg * a + dp[1] * background + alpha / 2u) / alpha);
                dp[2] = (uint8_t)((cb * a + dp[2] * background + alpha / 2u) / alpha);
                dp[3] = (uint8_t)alpha;
            }
        }
    }
}

static void render_mesh(const struct dk4_scene *scene, struct cg *dst, float *depth,
		uint16_t *selection, uint16_t id,
		size_t index, float x, float y, float z, float rotation, unsigned alpha_cut)
{
	const Ai6XMesh *mesh = &scene->meshes[index];
	const float radians = (float)(M_PI / 180.0);
	float yaw = scene->yaw * radians, pitch = scene->pitch * radians;
	float cy = cosf(yaw), sy = sinf(yaw), cp = cosf(pitch), sp = sinf(pitch);
	float c = cosf(rotation * radians), s = sinf(rotation * radians);
	float h = dst->metrics.h * 0.5f, w = dst->metrics.w * 0.5f;
	float focal_x = w / tanf(22.5f * radians);
	float focal_y = h / tanf(22.5f * radians);
	const float near = 0.1f, far = 50.0f;
	for (uint32_t i = 0; i < mesh->tri_count; i++) {
		const Ai6XTri *tri = &mesh->tris[i];
		uint32_t indices[] = {tri->i0, tri->i1, tri->i2};
		ClipVert view[3], clipped[4], polygon[5];
		for (int j = 0; j < 3; j++) {
			const Ai6XVertex *v = &mesh->verts[indices[j]];
			float vx = v->x * c + v->z * s + x - scene->x;
			float vy = v->y + y - scene->y;
			float vz = v->z * c - v->x * s + z - scene->z;
			float forward = vx * sy + vz * cy;
			view[j] = (ClipVert){
				vx * cy - vz * sy, vy * cp - forward * sp,
				vy * sp + forward * cp + scene->distance,
				v->u, v->v, 1.0f
			};
		}
		int count = 0;
		for (int j = 0; j < 3; j++) {
			const ClipVert *a = &view[j], *b = &view[(j + 1) % 3];
			if (a->z >= near)
				clipped[count++] = *a;
			if ((a->z >= near) != (b->z >= near)) {
				clipped[count] = lerp_v(a, b, (near - a->z) / (b->z - a->z));
				clipped[count++].z = near;
			}
		}
		int visible = 0;
		for (int j = 0; j < count; j++) {
			const ClipVert *a = &clipped[j], *b = &clipped[(j + 1) % count];
			if (a->z <= far)
				polygon[visible++] = *a;
			if ((a->z <= far) != (b->z <= far)) {
				polygon[visible] = lerp_v(a, b, (far - a->z) / (b->z - a->z));
				polygon[visible++].z = far;
			}
		}
		count = visible;
		for (int j = 0; j < count; j++) {
			ClipVert *v = &polygon[j];
			v->z = 1.0f / v->z;
			v->x = w + v->x * focal_x * v->z;
			v->y = h - v->y * focal_y * v->z;
			v->u *= v->z;
			v->v *= v->z;
		}
		const struct cg *texture = NULL;
		float r = 1.0f, g = 1.0f, b = 1.0f;
		if (tri->mat >= 0 && (uint32_t)tri->mat < mesh->mat_count) {
			const Ai6XMaterial *mat = &mesh->mats[tri->mat];
			r = mat->diffuse[0];
			g = mat->diffuse[1];
			b = mat->diffuse[2];
			if (mat->tex_idx >= 0)
				texture = scene->textures[mat->tex_idx];
		}
		for (int j = 1; j + 1 < count; j++)
			raster_tri(dst, depth, selection, id, polygon, &polygon[j], &polygon[j + 1],
					texture, r, g, b, alpha_cut);
	}
}

void dk4_scene_render(const struct dk4_scene *scene, struct cg *dst, float *depth,
		uint16_t *selection, unsigned alpha_cut)
{
	size_t size = (size_t)dst->metrics.w * dst->metrics.h;
	memset(depth, 0, size * sizeof(*depth));
	if (selection)
		memset(selection, 0xff, size * sizeof(*selection));
	memset(dst->pixels, 0, size * 4);
	if (!scene->mesh_count)
		return;
	render_mesh(scene, dst, depth, selection, UINT16_MAX, 0, 0, 0, 0, 0, alpha_cut);
	for (size_t i = 0; i < scene->map.object_count; i++) {
		const struct dk4_map_object *obj = &scene->map.objects[i];
		if (obj->hidden)
			continue;
		uint16_t id = UINT16_MAX;
		if (selection) {
			for (size_t j = 0; j < scene->map.actor_count; j++) {
				if (scene->map.actors[j].placement == i
						&& scene->map.actors[j].id < UINT16_MAX) {
					id = scene->map.actors[j].id;
					break;
				}
			}
		}
		render_mesh(scene, dst, depth, selection, id, scene->placement_mesh[i],
				obj->x, obj->y, obj->z, obj->yaw_degrees, alpha_cut);
	}
}

bool dk4_scene_unproject(const struct dk4_scene *scene, int width, int height,
		int px, int py, float depth, float *x, float *z)
{
	if (depth <= 0.0f)
		return false;
	const float radians = (float)(M_PI / 180.0);
	float yaw = scene->yaw * radians, pitch = scene->pitch * radians;
	float scale = tanf(22.5f * radians) / depth;
	float right = (2.0f * (px + 0.5f) / width - 1.0f) * scale;
	float up = (1.0f - 2.0f * (py + 0.5f) / height) * scale;
	float forward = (1.0f / depth - scene->distance) * cosf(pitch) - up * sinf(pitch);
	*x = scene->x + right * cosf(yaw) + forward * sinf(yaw);
	*z = scene->z - right * sinf(yaw) + forward * cosf(yaw);
	return true;
}
