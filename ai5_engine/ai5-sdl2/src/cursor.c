/* Copyright (C) 2023 Nunuhara Cabbage <nunuhara@haniwa.technology>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://gnu.org/licenses/>.
 */

#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#include <SDL.h>

#include "nulib.h"
#include "nulib/buffer.h"
#include "nulib/file.h"
#include "nulib/little_endian.h"

#include "ai5.h"
#include "ai5/cg.h"
#include "ai5_platform.h"
#include "ai5_android.h"
#include "cursor.h"
#include "gfx_private.h"
#include "input.h"

#pragma pack(1)

#define NR_DIRECTORY_ENTRIES 16
#define SECTION_NAME_SIZE 8
#define DIRECTORY_ENTRY_RESOURCE 2
#define IMAGE_SCN_CNT_UNINITIALIZED_DATA 0x80

struct dos_header {
	uint16_t magic;
	uint16_t cblp;
	uint16_t cp;
	uint16_t crlc;
	uint16_t cparhdr;
	uint16_t minalloc;
	uint16_t maxalloc;
	uint16_t ss;
	uint16_t sp;
	uint16_t csum;
	uint16_t ip;
	uint16_t cs;
	uint16_t lfarlc;
	uint16_t ovno;
	uint16_t res[4];
	uint16_t oemid;
	uint16_t oeminfo;
	uint16_t res2[10];
	uint32_t lfanew;
};

// COFF header
struct coff_header {
	uint16_t machine;
	uint16_t number_of_sections;
	uint32_t time_date_stamp;
	uint32_t pointer_to_symbol_table;
	uint32_t number_of_symbols;
	uint16_t size_of_optional_header;
	uint16_t characteristics;
};

struct data_directory {
	uint32_t virtual_address;
	uint32_t size;
};

// PE optional header
struct optional_header {
	uint16_t magic;
	uint8_t major_linker_version;
	uint8_t minor_linker_version;
	uint32_t size_of_code;
	uint32_t size_of_initialized_data;
	uint32_t size_of_uninitialized_data;
	uint32_t address_of_entry_point;
	uint32_t base_of_code;
	uint32_t base_of_data;
	uint32_t image_base;
	uint32_t section_alignment;
	uint32_t file_alignment;
	uint16_t major_operating_system_version;
	uint16_t minor_operating_system_version;
	uint16_t major_image_version;
	uint16_t minor_image_version;
	uint16_t major_subsystem_version;
	uint16_t minor_subsystem_version;
	uint32_t win32_version_value;
	uint32_t size_of_image;
	uint32_t size_of_headers;
	uint32_t checksum;
	uint16_t subsystem;
	uint16_t dll_characteristics;
	uint32_t size_of_stack_reserve;
	uint32_t size_of_stack_commit;
	uint32_t size_of_heap_reserve;
	uint32_t size_of_heap_commit;
	uint32_t loader_flags;
	uint32_t number_of_rva_and_sizes;
	struct data_directory data_directory[NR_DIRECTORY_ENTRIES];
};

struct pe_header {
	uint32_t signature;
	struct coff_header coff;
	struct optional_header opt;
};

// header describing section in executable image
struct section_header {
	uint8_t name[SECTION_NAME_SIZE];
	union {
		uint32_t physical_address;
		uint32_t virtual_size;
	} misc;
	uint32_t virtual_address;
	uint32_t size_of_raw_data;
	uint32_t pointer_to_raw_data;
	uint32_t pointer_to_relocations;
	uint32_t pointer_to_linenumbers;
	uint16_t number_of_relocations;
	uint16_t number_of_linenumbers;
	uint32_t characteristics;
};

// resource directory table
struct res_dir_table {
	uint32_t characteristics;
	uint32_t time_date_stamp;
	uint16_t major_version;
	uint16_t minor_version;
	uint16_t number_of_named_entries;
	uint16_t number_of_id_entries;
};

// entry in resource directory table
struct res_dir_entry {
	uint32_t id;
	uint32_t off;
};

// leaf data of resource directory table
struct res_data_entry {
	uint32_t offset_to_data;
	uint32_t size;
	uint32_t code_page;
	uint32_t resource_handle;
};

// group_cursor resource data (table header)
struct cursor_dir {
	uint16_t reserved;
	uint16_t type;
	uint16_t count;
};

// entry in group_cursor table
struct cursor_dir_entry {
	uint16_t width;
	uint16_t height;
	uint16_t plane_count;
	uint16_t bit_count;
	uint32_t bytes_in_res;
	uint16_t res_id;
};

// group_icon resource data (table header)
struct icon_dir {
	uint16_t reserved;
	uint16_t type;
	uint16_t count;
};

// entry in group_icon table
struct icon_dir_entry {
	uint8_t width;
	uint8_t height;
	uint8_t color_count;
	uint8_t reserved;
	uint16_t plane_count;
	uint16_t bit_count;
	uint32_t bytes_in_res;
	uint16_t res_id;
};

// BITMAPINFOHEADER
struct bitmap_info {
	uint32_t size;
	uint32_t width;
	uint32_t height;
	uint16_t planes;
	uint16_t bpp;
	uint32_t compression;
	uint32_t size_image;
	uint32_t ppm_x;
	uint32_t ppm_y;
	uint32_t colors_used;
	uint32_t colors_important;
};

struct color_map {
	struct { uint8_t b, g, r, u; } colors[256];
};

// cursor resource data
struct cursor_data {
	uint16_t hotspot_x;
	uint16_t hotspot_y;
	struct bitmap_info bm_info;
	struct color_map colors;
};

// icon resource data
struct icon_data {
	struct bitmap_info bm_info;
	struct color_map colors;
};

struct resource {
	uint32_t id;
	struct resource *children;
	unsigned nr_children;
	struct {
		uint32_t addr;
		uint32_t size;
	} leaf;
};

struct vma {
	uint32_t virt_addr;
	uint32_t size;
	uint32_t raw_addr;
	bool initialized;
};

// TODO: use this abstraction for memory reads on executable image
struct vmm {
	struct vma *vmas;
	unsigned nr_vmas;
	struct buffer exe;
};

uint8_t *vmm_lookup(uint32_t ptr);

#pragma pack()

static bool buffer_expect_string(struct buffer *buf, const char *magic, size_t magic_size)
{
	if (buffer_remaining(buf) < magic_size)
		return false;
	return !strncmp(buffer_strdata(buf), magic, magic_size);
}

static uint16_t buffer_read_u16_at(struct buffer *buf, size_t off)
{
	size_t tmp = buf->index;
	buf->index = off;
	uint32_t v = buffer_read_u16(buf);
	buf->index = tmp;
	return v;
}

static uint32_t buffer_read_u32_at(struct buffer *buf, size_t off)
{
	size_t tmp = buf->index;
	buf->index = off;
	uint32_t v = buffer_read_u32(buf);
	buf->index = tmp;
	return v;
}

#define read_member16(b, s, m) \
	buffer_read_u16_at(b, b->index + offsetof(s, m));
#define read_member32(b, s, m) \
	buffer_read_u32_at(b, b->index + offsetof(s, m));

static bool read_pe_header(struct buffer *buf, uint32_t *addr_out, uint32_t *size_out,
		struct vma **vma_out, uint16_t *nr_vmas_out)
{
	attr_unused size_t pe_loc = buf->index;
	if (buffer_remaining(buf) < sizeof(struct pe_header))
		return false;

	if (buffer_read_u32(buf) != 0x4550)
		return false;

	uint16_t nr_sections = read_member16(buf, struct coff_header, number_of_sections);
	uint16_t opt_size = read_member16(buf, struct coff_header, size_of_optional_header);

	buffer_skip(buf, sizeof(struct coff_header));
#ifdef AI5_EMBEDDED
	if (buf->index != pe_loc + offsetof(struct pe_header, opt))
		return false;
#else
	assert(buf->index == pe_loc + offsetof(struct pe_header, opt));
#endif
	size_t opt_pos = buf->index;
	buffer_skip(buf, offsetof(struct optional_header, data_directory));
	buffer_skip(buf, sizeof(struct data_directory) * DIRECTORY_ENTRY_RESOURCE);

	*addr_out = read_member32(buf, struct data_directory, virtual_address);
	*size_out = read_member32(buf, struct data_directory, size);

	buffer_seek(buf, opt_pos + opt_size);
	if (buffer_remaining(buf) < nr_sections * sizeof(struct section_header))
		return false;

	struct vma *vma = xmalloc(nr_sections * sizeof(struct vma));
	for (int i = 0; i < nr_sections; i++) {
		vma[i].virt_addr = read_member32(buf, struct section_header, virtual_address);
		vma[i].size = read_member32(buf, struct section_header, size_of_raw_data);
		vma[i].raw_addr = read_member32(buf, struct section_header, pointer_to_raw_data);
		uint32_t characteristics = read_member32(buf, struct section_header, characteristics);
		vma[i].initialized = !(characteristics & IMAGE_SCN_CNT_UNINITIALIZED_DATA);
		buffer_skip(buf, sizeof(struct section_header));
	}

	*vma_out = vma;
	*nr_vmas_out = nr_sections;
	return true;
}

static bool read_res_dir_table(struct buffer *b, struct res_dir_entry **entry_out,
		uint16_t *nr_named_out, uint16_t *nr_id_out)
{
	if (buffer_remaining(b) < sizeof(struct res_dir_table))
		return false;

	uint16_t nr_named = read_member16(b, struct res_dir_table, number_of_named_entries);
	uint16_t nr_id = read_member16(b, struct res_dir_table, number_of_id_entries);
	unsigned nr_entries = nr_named + nr_id;
	buffer_skip(b, sizeof(struct res_dir_table));
	if (buffer_remaining(b) < nr_entries * sizeof(struct res_dir_entry))
		return false;

	struct res_dir_entry *entry = xmalloc(nr_entries * sizeof(struct res_dir_entry));
	for (unsigned i = 0; i < nr_entries; i++) {
		entry[i].id = buffer_read_u32(b);
		entry[i].off = buffer_read_u32(b);
	}

	*entry_out = entry;
	*nr_named_out = nr_named;
	*nr_id_out = nr_id;
	return true;
}

bool read_resource_data(struct buffer *b, struct resource *node)
{
	if (buffer_remaining(b) < sizeof(struct res_data_entry))
		return false;
	node->leaf.addr = buffer_read_u32(b);
	node->leaf.size = buffer_read_u32(b);
	return true;
}

void _free_resources(struct resource *res);

bool read_resource_table(struct buffer *b, struct resource *node, uint32_t res_base, int depth)
{
	if (depth > 8)
		return false;
	uint16_t nr_named, nr_id;
	struct res_dir_entry *entry = NULL;
	if (!read_res_dir_table(b, &entry, &nr_named, &nr_id))
		goto error;

	node->nr_children = nr_named + nr_id;
	if (node->nr_children > 4096)
		goto error;
	node->children = xcalloc(node->nr_children, sizeof(struct resource));

	for (unsigned i = 0; i < node->nr_children; i++) {
		node->children[i].id = entry[i].id;
		size_t target = (size_t)res_base + (entry[i].off & 0x7fffffff);
		if (target >= b->size)
			goto error;
		buffer_seek(b, target);
		if (entry[i].off & 0x80000000) {
			if (!read_resource_table(b, &node->children[i], res_base, depth + 1))
				goto error;
		} else {
			if (!read_resource_data(b, &node->children[i]))
				goto error;
		}
	}

	free(entry);
	return true;
error:
	free(entry);
	if (node->children) {
		for (unsigned i = 0; i < node->nr_children; i++)
			_free_resources(&node->children[i]);
		free(node->children);
		node->children = NULL;
		node->nr_children = 0;
	}
	return false;
}

struct resource *read_resources(struct buffer *b)
{
	struct resource *root = xcalloc(1, sizeof(struct resource));
	if (read_resource_table(b, root, b->index, 0))
		return root;

	free(root);
	return NULL;
}

void _free_resources(struct resource *res)
{
	for (unsigned i = 0; i < res->nr_children; i++) {
		_free_resources(&res->children[i]);
	}
	free(res->children);
}

void free_resources(struct resource *root)
{
	_free_resources(root);
	free(root);
}

void read_bitmap_info(struct buffer *b, struct bitmap_info *bm_info)
{
	bm_info->size = buffer_read_u32(b);
	bm_info->width = buffer_read_u32(b);
	bm_info->height = buffer_read_u32(b);
	bm_info->planes = buffer_read_u16(b);
	bm_info->bpp = buffer_read_u16(b);
	bm_info->compression = buffer_read_u32(b);
	bm_info->size_image = buffer_read_u32(b);
	bm_info->ppm_x = buffer_read_u32(b);
	bm_info->ppm_y = buffer_read_u32(b);
	bm_info->colors_used = buffer_read_u32(b);
	bm_info->colors_important = buffer_read_u32(b);
}

bool read_cursor_data(struct buffer *b, struct cursor_data *cur, uint8_t **xor_bitmap,
		uint8_t **and_bitmap)
{
	if (buffer_remaining(b) < 4 + sizeof(struct bitmap_info))
		return false;
	cur->hotspot_x = buffer_read_u16(b);
	cur->hotspot_y = buffer_read_u16(b);
	read_bitmap_info(b, &cur->bm_info);
	if (cur->bm_info.width == 0 || cur->bm_info.width > 256
			|| cur->bm_info.height < 2 || cur->bm_info.height > 512)
		return false;
	// support monochrome, 4bpp, and 8bpp cursor bitmaps
	if (cur->bm_info.planes != 1)
		return false;
	if (cur->bm_info.bpp != 1 && cur->bm_info.bpp != 4 && cur->bm_info.bpp != 8)
		return false;
	if (cur->bm_info.compression != 0)
		return false;
	unsigned max_colors = 1u << cur->bm_info.bpp;
	if (max_colors > 256)
		max_colors = 256;
	unsigned nr_colors = cur->bm_info.colors_used ? cur->bm_info.colors_used : max_colors;
	if (nr_colors > 256 || buffer_remaining(b) < 4u * nr_colors)
		return false;
	memset(&cur->colors, 0, sizeof(cur->colors));
	for (unsigned i = 0; i < nr_colors; i++) {
		cur->colors.colors[i].b = buffer_read_u8(b);
		cur->colors.colors[i].g = buffer_read_u8(b);
		cur->colors.colors[i].r = buffer_read_u8(b);
		cur->colors.colors[i].u = buffer_read_u8(b);
	}
	unsigned h = cur->bm_info.height / 2;
	unsigned mask_stride = (((cur->bm_info.width + 7) / 8) + 3) & ~3u;
	size_t mask_size = (size_t)h * mask_stride;
	size_t xor_stride;
	if (cur->bm_info.bpp == 8)
		xor_stride = (((size_t)cur->bm_info.width + 3) & ~3u);
	else if (cur->bm_info.bpp == 4)
		xor_stride = ((((size_t)cur->bm_info.width + 1) / 2 + 3) & ~3u);
	else
		xor_stride = (size_t)mask_stride;
	size_t xor_size = (size_t)h * xor_stride;
	if (buffer_remaining(b) < xor_size + mask_size)
		return false;
	*xor_bitmap = (uint8_t*)buffer_strdata(b);
	buffer_skip(b, xor_size);
	*and_bitmap = (uint8_t*)buffer_strdata(b);
	return true;
}

static struct cg *load_bmp_8bpp(struct bitmap_info *bm_info, struct color_map *colors,
		uint8_t *pixels, uint8_t *bitmask)
{
	unsigned w = bm_info->width;
	unsigned h = bm_info->height / 2;
	unsigned mask_stride = (((w + 7) / 8) + 3) & ~3u;
	unsigned pix_stride = (w + 3) & ~3u;

	// expand mask
	uint8_t *mask = xmalloc(w * h);
	for (unsigned row = 0; row < h; row++) {
		uint8_t *dst = mask + row * w;
		uint8_t *src = bitmask + row * mask_stride;
		for (int bit = 0x80, col = 0; col < (int)w; bit >>= 1, col++, dst++) {
			if (bit == 0) {
				bit = 0x80;
				src++;
			}
			*dst = (*src & bit) ? 0 : 255;
		}
	}

	// convert pixels/mask to RGBA CG
	struct cg *cg = cg_alloc_direct(w, h);
	for (unsigned row = 0; row < h; row++) {
		uint8_t *dst = cg->pixels + row * w * 4;
		uint8_t *p_src = pixels + (h - (row + 1)) * pix_stride;
		uint8_t *m_src = mask + (h - (row + 1)) * w;
		for (unsigned col = 0; col < w; col++, p_src++, m_src++, dst += 4) {
			uint8_t c = *p_src;
			dst[0] = colors->colors[c].r;
			dst[1] = colors->colors[c].g;
			dst[2] = colors->colors[c].b;
			dst[3] = *m_src;
		}
	}

	free(mask);
	return cg;
}

static struct cg *load_bmp_4bpp(struct bitmap_info *bm_info, struct color_map *colors,
		uint8_t *pixels, uint8_t *bitmask)
{
	unsigned w = bm_info->width;
	unsigned h = bm_info->height / 2;
	unsigned mask_stride = (((w + 7) / 8) + 3) & ~3u;
	unsigned pix_stride = ((((w + 1) / 2) + 3) & ~3u);

	// expand mask
	uint8_t *mask = xmalloc(w * h);
	for (unsigned row = 0; row < h; row++) {
		uint8_t *dst = mask + row * w;
		uint8_t *src = bitmask + row * mask_stride;
		for (int bit = 0x80, col = 0; col < (int)w; bit >>= 1, col++, dst++) {
			if (bit == 0) {
				bit = 0x80;
				src++;
			}
			*dst = (*src & bit) ? 0 : 255;
		}
	}

	// convert pixels/mask to RGBA CG
	struct cg *cg = cg_alloc_direct(w, h);
	for (unsigned row = 0; row < h; row++) {
		uint8_t *dst = cg->pixels + row * w * 4;
		uint8_t *p_src = pixels + (h - (row + 1)) * pix_stride;
		uint8_t *m_src = mask + (h - (row + 1)) * w;
		for (unsigned col = 0; col < w; col += 2, p_src++) {
			uint8_t c = *p_src >> 4;
			dst[0] = colors->colors[c].r;
			dst[1] = colors->colors[c].g;
			dst[2] = colors->colors[c].b;
			dst[3] = m_src[0];
			dst += 4;
			m_src++;
			if (col + 1 < w) {
				c = *p_src & 0xf;
				dst[0] = colors->colors[c].r;
				dst[1] = colors->colors[c].g;
				dst[2] = colors->colors[c].b;
				dst[3] = m_src[0];
				dst += 4;
				m_src++;
			}
		}
	}

	free(mask);
	return cg;
}

struct cursor_sprite {
	SDL_Surface *surface;
	SDL_Texture *texture;
	SDL_Renderer *tex_renderer;
	int hot_x;
	int hot_y;
};

static SDL_Surface *clone_rgba32_surface(const uint8_t *pixels, int w, int h)
{
	if (!pixels || w <= 0 || h <= 0)
		return NULL;
	SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_RGBA32);
	if (!s)
		return NULL;
	for (int row = 0; row < h; row++) {
		memcpy((uint8_t*)s->pixels + row * s->pitch, pixels + (size_t)row * (size_t)w * 4u,
				(size_t)w * 4u);
	}
	SDL_SetSurfaceBlendMode(s, SDL_BLENDMODE_BLEND);
	return s;
}

static SDL_Cursor *load_color_cursor(struct cursor_data *data, uint8_t *pixels,
		uint8_t *bitmask, struct cursor_sprite *sprite_out)
{
	struct cg *cg = (data->bm_info.bpp == 4)
		? load_bmp_4bpp(&data->bm_info, &data->colors, pixels, bitmask)
		: load_bmp_8bpp(&data->bm_info, &data->colors, pixels, bitmask);
	if (sprite_out) {
		sprite_out->surface = clone_rgba32_surface(cg->pixels, cg->metrics.w, cg->metrics.h);
		sprite_out->hot_x = data->hotspot_x;
		sprite_out->hot_y = data->hotspot_y;
	}
#ifdef AI5_EMBEDDED
	cg_free(cg);
	return NULL;
#else
	SDL_Surface *s;
	SDL_CTOR(SDL_CreateRGBSurfaceWithFormatFrom, s, cg->pixels, cg->metrics.w,
			cg->metrics.h, 32, cg->metrics.w * 4, SDL_PIXELFORMAT_RGBA32);

	SDL_Cursor *c = SDL_CreateColorCursor(s, data->hotspot_x, data->hotspot_y);
	if (!c)
		WARNING("SDL_CreateColorCursor: %s", SDL_GetError());
	SDL_FreeSurface(s);
	cg_free(cg);
	return c;
#endif
}

static SDL_Cursor *load_monochrome_cursor(struct cursor_data *cur, uint8_t *xor_bitmap,
		uint8_t *and_bitmap, struct cursor_sprite *sprite_out)
{
	int w = (int)cur->bm_info.width;
	int stride = cur->bm_info.width / 8 + (cur->bm_info.width % 8 ? 1 : 0);
	stride = (stride + 3) & ~3;
	int h = cur->bm_info.height / 2;
	int row_bytes = (cur->bm_info.width + 7) / 8;
	if (w <= 0 || h <= 0 || stride <= 0 || row_bytes <= 0)
		return NULL;

	// convert masks to format expected by SDL (SDL expects tightly packed ceil(w/8) bytes/row)
	uint8_t *data = xcalloc(h, stride);
	uint8_t *mask = xcalloc(h, stride);
	uint8_t *rgba = sprite_out ? xcalloc((size_t)w * (size_t)h, 4u) : NULL;
	for (int row = 0; row < h; row++) {
		int dst_row = h - (row + 1);
		int dst_byte = dst_row * row_bytes;
		int src_byte = row * stride;
		int px = 0;
		for (int col = 0; col < row_bytes; col++) {
			for (int bit = 7; bit >= 0; bit--, px++) {
				uint8_t xor = (xor_bitmap[src_byte] >> bit) & 1;
				uint8_t and = (and_bitmap[src_byte] >> bit) & 1;

				if (and) {
					// nothing (transparent)
				} else if (!xor) {
					// black
					data[dst_byte] |= 1 << bit;
					mask[dst_byte] |= 1 << bit;
					if (rgba && px < w) {
						uint8_t *p = rgba + ((size_t)dst_row * (size_t)w + (size_t)px) * 4u;
						p[0] = 0; p[1] = 0; p[2] = 0; p[3] = 255;
					}
				} else {
					// white
					mask[dst_byte] |= 1 << bit;
					if (rgba && px < w) {
						uint8_t *p = rgba + ((size_t)dst_row * (size_t)w + (size_t)px) * 4u;
						p[0] = 255; p[1] = 255; p[2] = 255; p[3] = 255;
					}
				}
			}
			dst_byte++;
			src_byte++;
		}
	}

	if (sprite_out && rgba) {
		sprite_out->surface = clone_rgba32_surface(rgba, w, h);
		sprite_out->hot_x = cur->hotspot_x;
		sprite_out->hot_y = cur->hotspot_y;
	}
	free(rgba);
#ifdef AI5_EMBEDDED
	free(data);
	free(mask);
	return NULL;
#else
	SDL_Cursor *c = SDL_CreateCursor(data, mask,
			cur->bm_info.width, h,
			cur->hotspot_x, cur->hotspot_y);
	free(data);
	free(mask);
	if (!c)
		WARNING("SDL_CreateCursor: %s", SDL_GetError());
	return c;
#endif
}

SDL_Cursor *read_cursor(struct buffer *b, struct resource *res, struct cursor_sprite *sprite_out)
{
	struct cursor_data cur = {0};
	uint8_t *xor_bitmap = NULL;
	uint8_t *and_bitmap = NULL;
	if (res->leaf.addr >= b->size)
		return NULL;
	buffer_seek(b, res->leaf.addr);
	if (!read_cursor_data(b, &cur, &xor_bitmap, &and_bitmap))
		return NULL;

	if (cur.bm_info.bpp == 8 || cur.bm_info.bpp == 4)
		return load_color_cursor(&cur, xor_bitmap, and_bitmap, sprite_out);
	return load_monochrome_cursor(&cur, xor_bitmap, and_bitmap, sprite_out);
}

int read_group_cursor(struct buffer *b, struct resource *res)
{
	if (res->leaf.addr >= b->size)
		return -1;
	buffer_seek(b, res->leaf.addr);
	if (buffer_remaining(b) < sizeof(struct cursor_dir) + sizeof(struct cursor_dir_entry))
		return -1;

	uint16_t count = read_member16(b, struct cursor_dir, count);
	if (count < 1) {
		WARNING("group_cursor directory contains no entries");
		return -1;
	}
	if (count > 1)
		WARNING("Ignoring additional entries in group_cursor directory");

	buffer_skip(b, sizeof(struct cursor_dir));
	buffer_skip(b, offsetof(struct cursor_dir_entry, res_id));
	return buffer_read_u16(b);
}

bool read_icon_data(struct buffer *b, struct icon_data *icon, uint8_t **image, uint8_t **bitmask)
{
	if (buffer_remaining(b) < sizeof(struct bitmap_info))
		return false;
	read_bitmap_info(b, &icon->bm_info);
	if (icon->bm_info.width == 0 || icon->bm_info.width > 256
			|| icon->bm_info.height < 2 || icon->bm_info.height > 512)
		return false;
	if (icon->bm_info.planes != 1)
		return false;
	if (icon->bm_info.bpp != 8 && icon->bm_info.bpp != 4)
		return false;
	if (icon->bm_info.compression != 0)
		return false;

	unsigned nr_colors = icon->bm_info.colors_used;
	if (!nr_colors) {
		if (icon->bm_info.bpp == 4)
			nr_colors = 16;
		else
			nr_colors = 256;
	}
	if (nr_colors > 256 || buffer_remaining(b) < 4u * nr_colors)
		return false;

	unsigned h = icon->bm_info.height / 2;
	size_t pix_stride = (icon->bm_info.bpp == 4)
		? ((((size_t)icon->bm_info.width + 1) / 2 + 3) & ~3u)
		: (((size_t)icon->bm_info.width + 3) & ~3u);
	size_t image_size = (size_t)h * pix_stride;
	size_t mask_stride = (((icon->bm_info.width + 7) / 8) + 3) & ~3u;
	size_t mask_size = (size_t)h * mask_stride;
	if (buffer_remaining(b) < 4u * nr_colors + image_size + mask_size)
		return false;

	memset(&icon->colors, 0, sizeof(icon->colors));
	for (unsigned i = 0; i < nr_colors; i++) {
		icon->colors.colors[i].b = buffer_read_u8(b);
		icon->colors.colors[i].g = buffer_read_u8(b);
		icon->colors.colors[i].r = buffer_read_u8(b);
		icon->colors.colors[i].u = buffer_read_u8(b);
	}
	*image = (uint8_t*)buffer_strdata(b);
	buffer_skip(b, image_size);
	*bitmask = (uint8_t*)buffer_strdata(b);
	return true;
}

SDL_Surface *read_icon(struct buffer *b, struct resource *res, struct cg **cg_out)
{
	struct icon_data icon = {0};
	uint8_t *image;
	uint8_t *bitmask;
	if (res->leaf.addr >= b->size)
		return NULL;
	buffer_seek(b, res->leaf.addr);
	if (!read_icon_data(b, &icon, &image, &bitmask)) {
		//WARNING("failed to read icon data");
		return NULL;
	}

	struct cg *cg;
	if (icon.bm_info.bpp == 8) {
		cg = load_bmp_8bpp(&icon.bm_info, &icon.colors, image, bitmask);
	} else if (icon.bm_info.bpp == 4) {
		cg = load_bmp_4bpp(&icon.bm_info, &icon.colors, image, bitmask);
	} else {
		WARNING("invalid bpp: %d", icon.bm_info.bpp);
		return NULL;
	}
	SDL_Surface *s;
	SDL_CTOR(SDL_CreateRGBSurfaceWithFormatFrom, s, cg->pixels, cg->metrics.w,
		cg->metrics.h, 32, cg->metrics.w * 4, SDL_PIXELFORMAT_RGBA32);
	*cg_out = cg;
	return s;
}

int read_group_icon(struct buffer *b, struct resource *res)
{
	if (res->leaf.addr >= b->size)
		return -1;
	buffer_seek(b, res->leaf.addr);
	if (buffer_remaining(b) < sizeof(struct icon_dir) + sizeof(struct icon_dir_entry))
		return -1;

	uint16_t count = read_member16(b, struct icon_dir, count);
	if (count < 1) {
		WARNING("group_icon directory contains no entries");
		return -1;
	}
	//if (count > 1)
	//	WARNING("Ignoring additional entries in group_icon directory");

	buffer_skip(b, sizeof(struct icon_dir));
	buffer_skip(b, offsetof(struct icon_dir_entry, res_id));
	return buffer_read_u16(b);
}

#define CURSOR_MAX_FRAMES 4
static SDL_Cursor *system_cursor = NULL;
static SDL_Cursor **cursors = NULL;
static struct cursor_sprite *cursor_sprites = NULL;
static int nr_cursors = 0;
static int current_cursor = 0;
static bool cursor_animating = false;
static bool cursor_loaded = false;
static bool cursor_visible = false;
static atomic_bool cursor_dirty = false;
static atomic_uint cursor_nr_frames = 2;
static atomic_uint cursor_frame = 0;
static atomic_uint cursor_frame_time[CURSOR_MAX_FRAMES] = { 500, 500 };
static _Atomic int cursor_last_x = 0;
static _Atomic int cursor_last_y = 0;
static enum cursor_direction cursor_dir = CURSOR_DIR_NONE;

static int nr_icons = 0;
static SDL_Surface **icons = NULL;
static struct cg **icon_cgs = NULL;
static SDL_TimerID cursor_timer_id = 0;

void cursor_mark_dirty(void)
{
#ifdef AI5_EMBEDDED
	if (cursor_visible && cursor_loaded && cursor_sprites && nr_cursors > 0)
		atomic_store(&cursor_dirty, true);
#endif
}

bool cursor_is_dirty(void)
{
	return atomic_load(&cursor_dirty);
}

void cursor_clear_dirty(void)
{
	atomic_store(&cursor_dirty, false);
}

bool cursor_is_visible(void)
{
	return cursor_visible;
}

void cursor_invalidate_textures(void)
{
	if (!cursor_sprites)
		return;
	for (int i = 0; i < nr_cursors; i++) {
		if (cursor_sprites[i].texture) {
			SDL_DestroyTexture(cursor_sprites[i].texture);
			cursor_sprites[i].texture = NULL;
			cursor_sprites[i].tex_renderer = NULL;
		}
	}
}

void cursor_render_software(SDL_Renderer *renderer)
{
#ifdef AI5_EMBEDDED
	if (!renderer || !cursor_visible || !cursor_loaded || !cursor_sprites || nr_cursors <= 0)
		return;
	unsigned frame = atomic_load(&cursor_frame);
	int idx = current_cursor + (int)frame;
	if (idx < 0 || idx >= nr_cursors)
		idx = current_cursor;
	if (idx < 0 || idx >= nr_cursors)
		return;
	struct cursor_sprite *sp = &cursor_sprites[idx];
	if (!sp->surface)
		return;
	if (sp->texture && sp->tex_renderer != renderer) {
		SDL_DestroyTexture(sp->texture);
		sp->texture = NULL;
		sp->tex_renderer = NULL;
	}
	if (!sp->texture) {
		sp->texture = SDL_CreateTextureFromSurface(renderer, sp->surface);
		if (!sp->texture)
			return;
		SDL_SetTextureBlendMode(sp->texture, SDL_BLENDMODE_BLEND);
		sp->tex_renderer = renderer;
	}
	unsigned cx = 0, cy = 0;
	cursor_get_pos(&cx, &cy);
	SDL_Rect dst = {
		(int)cx - sp->hot_x,
		(int)cy - sp->hot_y,
		sp->surface->w,
		sp->surface->h
	};
	SDL_RenderCopy(renderer, sp->texture, NULL, &dst);
#else
	(void)renderer;
#endif
}

void read_cursors(struct buffer *b, struct resource *root)
{
	struct resource *cursor = NULL;
	struct resource *group_cursor = NULL;
	struct resource *icon = NULL;
	struct resource *group_icon = NULL;
	for (unsigned i = 0; i < root->nr_children; i++) {
		if (root->children[i].id == 1) {
			cursor = &root->children[i];
		} else if (root->children[i].id == 12) {
			group_cursor = &root->children[i];
		} else if (root->children[i].id == 3) {
			icon = &root->children[i];
		} else if (root->children[i].id == 14) {
			group_icon = &root->children[i];
		}
	}
	if (!cursor || !group_cursor) {
		WARNING("No cursors found in executable");
		return;
	}

	nr_cursors = group_cursor->nr_children;
	cursors = xcalloc(nr_cursors, sizeof(struct SDL_Cursor*));
	cursor_sprites = xcalloc(nr_cursors, sizeof(struct cursor_sprite));
	for (unsigned i = 0; i < group_cursor->nr_children; i++) {
		struct resource *child = &group_cursor->children[i];
		if (child->nr_children != 1 || child->children[0].nr_children != 0) {
			WARNING("Unexpected resource layout (cursor %d)", i);
			continue;
		}
		int res_id = read_group_cursor(b, &child->children[0]);
		if (res_id < 0)
			continue;

		// get the corresponding cursor resource
		struct resource *cur_res = NULL;
		for (unsigned j = 0; j < cursor->nr_children; j++) {
			struct resource *child = &cursor->children[j];
			if (child->id == res_id) {
				if (child->nr_children != 1 || child->children[0].nr_children != 0) {
					WARNING("Unexpected resource layout (cursor %d)", i);
					continue;
				}
				cur_res = &child->children[0];
			}
		}
		if (!cur_res) {
			WARNING("Couldn't find cursor for group_cursor %d", i);
			continue;
		}
		cursors[i] = read_cursor(b, cur_res, &cursor_sprites[i]);
	}

	if (!icon || !group_icon)
		return;

	nr_icons = group_icon->nr_children;
	icons = xcalloc(nr_icons, sizeof(struct SDL_Surface*));
	icon_cgs = xcalloc(nr_icons, sizeof(struct cg*));
	for (unsigned i = 0; i < group_icon->nr_children; i++) {
		struct resource *child = &group_icon->children[i];
		if (child->nr_children != 1 || child->children[0].nr_children != 0) {
			WARNING("Unexpected resource layout (icon %d)", i);
			continue;
		}
		int res_id = read_group_icon(b, &child->children[0]);
		if (res_id < 0)
			continue;

		// get the corresponding icon resource
		struct resource *icon_res = NULL;
		for (unsigned j = 0; j < icon->nr_children; j++) {
			struct resource *child = &icon->children[j];
			if (child->id == res_id) {
				if (child->nr_children != 1 || child->children[0].nr_children != 0) {
					WARNING("Unexpected resource layout (icon %d)", i);
					continue;
				}
				icon_res = &child->children[0];
			}
		}
		if (!icon_res) {
			WARNING("Couldn't find icon for group_icon %d", i);
			continue;
		}
		icons[i] = read_icon(b, icon_res, &icon_cgs[i]);
	}
}

SDL_Surface *icon_get(unsigned no)
{
	return no < nr_icons ? icons[no] : NULL;
}

void cursor_fini(void)
{
	if (cursor_timer_id) {
		SDL_RemoveTimer(cursor_timer_id);
		cursor_timer_id = 0;
	}
	for (int i = 0; i < nr_cursors; i++) {
		if (cursors && cursors[i])
			SDL_FreeCursor(cursors[i]);
		if (cursor_sprites) {
			if (cursor_sprites[i].texture)
				SDL_DestroyTexture(cursor_sprites[i].texture);
			if (cursor_sprites[i].surface)
				SDL_FreeSurface(cursor_sprites[i].surface);
		}
	}
	free(cursors);
	cursors = NULL;
	free(cursor_sprites);
	cursor_sprites = NULL;
	nr_cursors = 0;
	for (int i = 0; i < nr_icons; i++) {
		if (icons[i])
			SDL_FreeSurface(icons[i]);
		if (icon_cgs[i])
			cg_free(icon_cgs[i]);
	}
	free(icons);
	free(icon_cgs);
	icons = NULL;
	icon_cgs = NULL;
	nr_icons = 0;
	if (system_cursor) {
		SDL_FreeCursor(system_cursor);
		system_cursor = NULL;
	}
	current_cursor = 0;
	cursor_animating = false;
	cursor_loaded = false;
	cursor_visible = false;
	atomic_store(&cursor_dirty, false);
	atomic_store(&cursor_nr_frames, 2);
	atomic_store(&cursor_frame, 0);
	atomic_store(&cursor_frame_time[0], 500);
	atomic_store(&cursor_frame_time[1], 500);
	for (int i = 2; i < CURSOR_MAX_FRAMES; i++)
		atomic_store(&cursor_frame_time[i], 0);
	atomic_store_explicit(&cursor_last_x, 0, memory_order_relaxed);
	atomic_store_explicit(&cursor_last_y, 0, memory_order_relaxed);
	cursor_dir = CURSOR_DIR_NONE;
}

static uint32_t anim_cb(uint32_t interval, void *_)
{
	SDL_Event event = {0};
	event.type = cursor_swap_event;
	SDL_PushEvent(&event);
	unsigned nf = atomic_load(&cursor_nr_frames);
	if (!nf)
		return 500;
	unsigned next_t = atomic_load(&cursor_frame_time[(atomic_load(&cursor_frame) + 1) % nf]);
	return next_t ? next_t : 500;
}

void cursor_init(const char *exe_path)
{
#ifndef AI5_EMBEDDED
	system_cursor = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_ARROW);
#endif
	if (!exe_path || !exe_path[0])
		return;

	struct buffer buf = {0};
	struct vma *vma = NULL;
	struct res_dir_entry *entry = NULL;

	buf.buf = file_read(exe_path, &buf.size);
	buf.index = 0;
	if (!buf.buf) {
		WARNING("Failed to read executable");
		return;
	}
	size_t orig_size = buf.size;

	// expect DOS header
	if (!buffer_expect_string(&buf, "MZ", 2))
		goto error;
	if (buffer_remaining(&buf) < sizeof(struct dos_header))
		goto error;

	// seek to PE header
	buffer_skip(&buf, offsetof(struct dos_header, lfanew));
	uint32_t pe_off = buffer_read_u32(&buf);
	if (pe_off >= buf.size)
		goto error;
	buffer_seek(&buf, pe_off);
	if (!buffer_expect_string(&buf, "PE\0\0", 4))
		goto error;

	// read relevant data from PE header
	uint32_t res_virt_addr;
	uint32_t res_virt_size;
	uint16_t nr_vmas;
	if (!read_pe_header(&buf, &res_virt_addr, &res_virt_size, &vma, &nr_vmas))
		goto error;

	// calculate size of expanded process image
	size_t vma_size = 0;
	for (int i = 0; i < nr_vmas; i++) {
		uint64_t end = (uint64_t)vma[i].virt_addr + (uint64_t)vma[i].size;
		if (end > 64u * 1024u * 1024u)
			goto error;
		if (end > vma_size)
			vma_size = (size_t)end;
	}
	if (vma_size == 0 || vma_size > 64u * 1024u * 1024u)
		goto error;

	// load sections into a clean zeroed image buffer (avoids overlapping memmove corruption)
	uint8_t *image = calloc(1, vma_size);
	if (!image)
		goto error;
	for (int i = 0; i < nr_vmas; i++) {
		if (!vma[i].initialized || vma[i].size == 0)
			continue;
		if ((uint64_t)vma[i].virt_addr + vma[i].size > vma_size)
			continue;
		if ((uint64_t)vma[i].raw_addr + vma[i].size > orig_size)
			continue;
		memcpy(image + vma[i].virt_addr, buf.buf + vma[i].raw_addr, vma[i].size);
	}
	free(buf.buf);
	buf.buf = image;
	buf.size = vma_size;

	if ((uint64_t)res_virt_addr + res_virt_size > buf.size)
		goto error;

	buffer_seek(&buf, res_virt_addr);
	struct resource *root = read_resources(&buf);
	if (!root)
		goto error;

	read_cursors(&buf, root);
#ifndef AI5_EMBEDDED
	atexit(cursor_fini);
#endif

	if (nr_cursors > 0)
		cursor_timer_id = SDL_AddTimer(cursor_frame_time[0], anim_cb, NULL);

	free_resources(root);
	free(buf.buf);
	free(vma);
	free(entry);
	return;
error:
	WARNING("Invalid/unexpected executable format: %s", exe_path);
	free(buf.buf);
	free(vma);
	free(entry);
}

#if 0
#define CURSOR_LOG(...) NOTICE(__VA_ARGS__)
#else
#define CURSOR_LOG(...)
#endif

void cursor_load(unsigned no, unsigned nr_frames, unsigned *frame_time)
{
	CURSOR_LOG("cursor_load(%u,%u)", no, nr_frames);
	if (nr_frames == 0 || nr_frames > CURSOR_MAX_FRAMES) {
		WARNING("Invalid cursor frame count: %u", nr_frames);
		return;
	}
	if (nr_cursors <= 0 || no > (unsigned)nr_cursors || nr_frames > (unsigned)nr_cursors - no) {
		WARNING("Invalid cursor number: %u+%u", no, nr_frames);
		return;
	}
	for (unsigned i = 0; i < nr_frames; i++) {
		bool frame_ok = (cursors && cursors[no + i])
				|| (cursor_sprites && cursor_sprites[no + i].surface);
		if (!frame_ok) {
			WARNING("Frame %u not loaded for cursor %u", i, no);
			return;
		}
	}
	current_cursor = no;
	if (frame_time) {
		for (unsigned i = 0; i < nr_frames; i++) {
			cursor_frame_time[i] = frame_time[i] ? frame_time[i] : 500;
		}
	} else {
		for (unsigned i = 0; i < nr_frames; i++) {
			cursor_frame_time[i] = 500;
		}
	}
	cursor_nr_frames = nr_frames;
	cursor_frame = nr_frames - 1;
	cursor_animating = true;
	cursor_loaded = true;
	cursor_swap();
	cursor_mark_dirty();
}

void cursor_unload(void)
{
	CURSOR_LOG("cursor_unload()");
	cursor_animating = false;
	cursor_loaded = false;
#ifndef AI5_EMBEDDED
	if (system_cursor)
		SDL_SetCursor(system_cursor);
#endif
	atomic_store(&cursor_dirty, true);
}

void cursor_reload(void)
{
	CURSOR_LOG("cursor_reload()");
	unsigned frame_time[CURSOR_MAX_FRAMES];
	for (int i = 0; i < cursor_nr_frames; i++) {
		frame_time[i] = cursor_frame_time[i];
	}
	cursor_load(current_cursor, cursor_nr_frames, frame_time);
}

void cursor_show(void)
{
	CURSOR_LOG("cursor_show()");
	cursor_visible = true;
	if (cursor_loaded)
		cursor_animating = true;
#ifndef AI5_EMBEDDED
	SDL_ShowCursor(SDL_ENABLE);
#endif
	cursor_mark_dirty();
}

void cursor_hide(void)
{
	CURSOR_LOG("cursor_hide()");
	bool was_visible = cursor_visible;
	cursor_visible = false;
	cursor_animating = false;
#ifndef AI5_EMBEDDED
	SDL_ShowCursor(SDL_DISABLE);
#endif
	if (was_visible)
		atomic_store(&cursor_dirty, true);
}

void cursor_record_pos(unsigned x, unsigned y)
{
	atomic_store_explicit(&cursor_last_x, (int)x, memory_order_relaxed);
	atomic_store_explicit(&cursor_last_y, (int)y, memory_order_relaxed);
}

void cursor_get_last_pos(unsigned *x_out, unsigned *y_out)
{
	if (ai5_touch_get_pos(x_out, y_out))
		return;
	int lx = atomic_load_explicit(&cursor_last_x, memory_order_relaxed);
	int ly = atomic_load_explicit(&cursor_last_y, memory_order_relaxed);
	if (x_out)
		*x_out = lx > 0 ? (unsigned)lx : 0;
	if (y_out)
		*y_out = ly > 0 ? (unsigned)ly : 0;
}

void cursor_set_pos(unsigned x, unsigned y)
{
	CURSOR_LOG("cursor_set_pos(%u,%u)", x, y);
	if (config.no_warp_mouse)
		return;
	if (gfx_view.w > 0 && x >= gfx_view.w)
		x = gfx_view.w - 1;
	if (gfx_view.h > 0 && y >= gfx_view.h)
		y = gfx_view.h - 1;
	ai5_touch_set_pos(x, y);
	cursor_record_pos(x, y);
	cursor_mark_dirty();
#ifndef AI5_EMBEDDED
	if (gfx.renderer && gfx.window) {
		int wx, wy;
		SDL_RenderLogicalToWindow(gfx.renderer, x, y, &wx, &wy);
		SDL_WarpMouseInWindow(gfx.window, wx, wy);
	}
#endif
}

void cursor_get_pos(unsigned *x_out, unsigned *y_out)
{
	unsigned lx = 0, ly = 0;
	if (ai5_touch_get_pos(&lx, &ly)) {
		cursor_record_pos(lx, ly);
		if (x_out) *x_out = lx;
		if (y_out) *y_out = ly;
		return;
	}

	int x, y;
	SDL_GetMouseState(&x, &y);

	float fx = (float)x, fy = (float)y;
	if (gfx.renderer)
		SDL_RenderWindowToLogical(gfx.renderer, x, y, &fx, &fy);
	lx = (fx < 0 || gfx_view.w == 0) ? 0
		: (fx >= gfx_view.w ? gfx_view.w - 1 : (unsigned)fx);
	ly = (fy < 0 || gfx_view.h == 0) ? 0
		: (fy >= gfx_view.h ? gfx_view.h - 1 : (unsigned)fy);
	cursor_record_pos(lx, ly);
	if (x_out) *x_out = lx;
	if (y_out) *y_out = ly;
}

void cursor_swap(void)
{
	unsigned nf = atomic_load(&cursor_nr_frames);
	if (!cursor_animating || !nf)
		return;

	unsigned next = (atomic_load(&cursor_frame) + 1) % nf;
	atomic_store(&cursor_frame, next);
#ifndef AI5_EMBEDDED
	if (cursors && cursors[current_cursor + next])
		SDL_SetCursor(cursors[current_cursor + next]);
#endif
	cursor_mark_dirty();
}

void cursor_set_direction(enum cursor_direction dir)
{
	cursor_dir = dir;
}

enum cursor_direction cursor_get_direction(void)
{
	return cursor_dir;
}
