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

#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>

#if defined(_WIN32) || defined(__SWITCH__) || defined(ELFHUB_SWITCH)
#define mmap(...) (ERROR("mmap not supported on this platform"), NULL)
#define munmap(...) (ERROR("munmap not supported on this platform"), -1)
#define MAP_FAILED 0
#else
#include <sys/mman.h>
#endif

#include "nulib.h"
#include "nulib/file.h"
#include "nulib/hashtable.h"
#include "nulib/little_endian.h"
#include "nulib/string.h"
#include "nulib/utfsjis.h"
#include "nulib/vector.h"
#include "ai5/arc.h"
#include "ai5/lzss.h"
#include "ai5/game.h"

#define MAX_SANE_FILES 100000
#define DEFAULT_CACHE_SIZE 16

define_hashtable_string(arcindex, int);

static off_t get_file_size(FILE *fp)
{
	// get size of archive
	if (fseek(fp, 0, SEEK_END)) {
		WARNING("fseek: %s", strerror(errno));
		return 0;
	}
	off_t r = ftell(fp);
	if (r < 0) {
		WARNING("ftell: %s", strerror(errno));
		return 0;
	}
	if (fseek(fp, 0, SEEK_SET)) {
		WARNING("fseek: %s", strerror(errno));
		return 0;
	}
	return r;
}

static bool get_offset_and_size_key(
		uint32_t off_enc, uint32_t off_next_enc, uint32_t off_next2_enc,
		uint32_t size_enc, uint32_t size_next_enc, uint32_t size_next2_enc,
		bool has_4th, uint32_t off_next3_enc, uint32_t size_next3_enc,
		uint32_t off_guess, struct arc_metadata *meta)
{
	uint32_t off_key = off_enc ^ off_guess;
	uint32_t off_next = off_next_enc ^ off_key;
	if (off_next < off_guess)
		return false;

	uint32_t size_guess = off_next - off_guess;
	uint32_t size_key = size_enc ^ size_guess;
	uint32_t size_next = size_next_enc ^ size_key;
	if ((uint64_t)off_guess + size_guess > (uint64_t)meta->arc_size
			|| (uint64_t)off_next + size_next > (uint64_t)meta->arc_size)
		return false;

	uint32_t off_next2 = off_next2_enc ^ off_key;
	uint32_t size_next2 = size_next2_enc ^ size_key;
	if (off_next + size_next != off_next2)
		return false;
	if ((uint64_t)off_next2 + size_next2 > (uint64_t)meta->arc_size)
		return false;

	// If leading entries are 0-byte directory entries (e.g. "." and ".." in kakyuusei2/mes.arc),
	// verify the 4th entry as well so we don't false-match on identical encrypted fields.
	if (off_next == off_guess) {
		if (has_4th) {
			uint32_t off_next3 = off_next3_enc ^ off_key;
			uint32_t size_next3 = size_next3_enc ^ size_key;
			if (off_next2 + size_next2 != off_next3)
				return false;
			if ((uint64_t)off_next3 + size_next3 > (uint64_t)meta->arc_size)
				return false;
			if (size_next == 0 && size_next2 == 0 && size_next3 == 0)
				return false;
		} else if (size_next == 0 && size_next2 == 0) {
			return false;
		}
	}

	meta->offset_key = off_key;
	meta->size_key = size_key;
	return true;
}

static bool get_offset_and_size_key_2(
		uint32_t off_enc, uint32_t off_next_enc,
		uint32_t size_enc, uint32_t size_next_enc,
		uint32_t off_guess, struct arc_metadata *meta)
{
	uint32_t off_key = off_enc ^ off_guess;
	uint32_t off_next = off_next_enc ^ off_key;
	if (off_next < off_guess)
		return false;

	uint32_t size_guess = off_next - off_guess;
	uint32_t size_key = size_enc ^ size_guess;
	uint32_t size_next = size_next_enc ^ size_key;
	if ((uint64_t)off_next + size_next != (uint64_t)meta->arc_size)
		return false;
	if (size_guess == 0 && size_next == 0)
		return false;

	meta->offset_key = off_key;
	meta->size_key = size_key;
	return true;
}

static bool arc_get_size_and_count(FILE *fp, struct arc_metadata *meta)
{
	// get size of archive
	if (!(meta->arc_size = get_file_size(fp)))
		return false;

	// get number of files in archive
	uint8_t nr_files_buf[4];
	if (fread(nr_files_buf, 4, 1, fp) != 1) {
		WARNING("fread: %s", strerror(errno));
		return false;
	}
	if ((meta->nr_files = le_get32(nr_files_buf, 0)) > MAX_SANE_FILES) {
		WARNING("archive file count is not sane: %u", meta->nr_files);
		return false;
	}
	return true;
}

static bool arc_try_typical_metadata(FILE *fp, struct arc_metadata *meta_out)
{
	struct arc_metadata meta = {
		.index_off = 4,
		.type = ARCHIVE_TYPE_ARC,
	};

	if (fseek(fp, 0, SEEK_SET)) {
		WARNING("fseek: %s", strerror(errno));
		return false;
	}
	if (!arc_get_size_and_count(fp, &meta))
		return false;

	if (meta.nr_files == 0) {
		WARNING("archive has zero files");
		return false;
	}

	// read up to 4 entries (4th entry disambiguates leading 0-byte "."/".." dir entries)
	uint8_t entry[0x420];
	size_t avail = fread(entry, 1, sizeof(entry), fp);
	if (avail < 20) {
		WARNING("fread: short archive index (%zu bytes)", avail);
		return false;
	}

	const unsigned name_lengths[] = { 0xc, 0x10, 0x14, 0x18, 0x1e, 0x20, 0x100 };
	for (int i = 0; i < ARRAY_SIZE(name_lengths); i++) {
		const unsigned len = name_lengths[i];
		const unsigned esz = len + 8;
		if (meta.nr_files >= 3 && avail < esz * 3)
			continue;
		if (meta.nr_files == 2 && avail < esz * 2)
			continue;
		if (meta.nr_files < 2)
			break;
		uint8_t name_key = entry[len - 1];

		// check that name is valid with key
		for (unsigned j = 0; j < len && entry[j] != name_key; j++) {
			uint8_t c = entry[j] ^ name_key;
			if (c < 0x20 || c == 0x7f)
				goto next;
		}

		uint8_t *entry2 = entry + esz;
		uint32_t fst_a = le_get32(entry, len);
		uint32_t fst_b = le_get32(entry, len + 4);
		uint32_t snd_a = le_get32(entry2, len);
		uint32_t snd_b = le_get32(entry2, len + 4);
		uint32_t off_guess = 4 + meta.nr_files * esz;

		if (meta.nr_files >= 3) {
			uint8_t *entry3 = entry + esz * 2;
			uint32_t thd_a = le_get32(entry3, len);
			uint32_t thd_b = le_get32(entry3, len + 4);
			bool has_4th = (meta.nr_files >= 4 && avail >= esz * 4);
			uint32_t fth_a = has_4th ? le_get32(entry + esz * 3, len) : 0;
			uint32_t fth_b = has_4th ? le_get32(entry + esz * 3, len + 4) : 0;

			// name / size / offset
			if (get_offset_and_size_key(fst_b, snd_b, thd_b, fst_a, snd_a, thd_a,
					has_4th, fth_b, fth_a, off_guess, &meta)) {
				meta.name_length = len;
				meta.name_key = name_key;
				meta.offset_off = len + 4;
				meta.size_off = len;
				meta.name_off = 0;
				break;
			}
			// name / offset / size
			if (get_offset_and_size_key(fst_a, snd_a, thd_a, fst_b, snd_b, thd_b,
					has_4th, fth_a, fth_b, off_guess, &meta)) {
				meta.name_length = len;
				meta.name_key = name_key;
				meta.offset_off = len;
				meta.size_off = len + 4;
				meta.name_off = 0;
				break;
			}
		} else {
			// 2-file archive: match exact EOF
			if (get_offset_and_size_key_2(fst_b, snd_b, fst_a, snd_a, off_guess, &meta)) {
				meta.name_length = len;
				meta.name_key = name_key;
				meta.offset_off = len + 4;
				meta.size_off = len;
				meta.name_off = 0;
				break;
			}
			if (get_offset_and_size_key_2(fst_a, snd_a, fst_b, snd_b, off_guess, &meta)) {
				meta.name_length = len;
				meta.name_key = name_key;
				meta.offset_off = len;
				meta.size_off = len + 4;
				meta.name_off = 0;
				break;
			}
		}
next: ;
	}
	if (!meta.name_length && ai5_target_game == GAME_RAIMUIRO_RYUUKITAN_X
			&& meta.nr_files >= 3 && avail >= 120) {
		const unsigned name_len = 24, entry_size = 40;
		const uint8_t *e2 = entry + entry_size, *e3 = e2 + entry_size;
		uint8_t name_key = entry[name_len - 1];
		uint32_t first_offset = 4 + meta.nr_files * entry_size;
		if (name_key && le_get32(entry, 24) == 0 && le_get32(entry, 28) == 0
				&& le_get32(e2, 24) == 0 && le_get32(e2, 28) == 0
				&& le_get32(e3, 24) == 0 && le_get32(e3, 28) == 0
				&& get_offset_and_size_key(le_get32(entry, 36), le_get32(e2, 36),
					le_get32(e3, 36), le_get32(entry, 32), le_get32(e2, 32),
					le_get32(e3, 32), false, 0, 0, first_offset, &meta)) {
			meta.name_length = name_len;
			meta.name_key = name_key;
			meta.size_off = 32;
			meta.offset_off = 36;
			meta.entry_size = entry_size;
		}
	}
	if (!meta.name_length && ai5_target_game == GAME_REFRAIN_BLUE && avail >= 28) {
		uint32_t off0 = le_get32(entry, 24) ^ 0x55AA55AAu;
		uint32_t sz0 = le_get32(entry, 20) ^ 0xAA55AA55u;
		uint32_t expected_off0 = 4 + meta.nr_files * 28;
		if (off0 == expected_off0 && (uint64_t)off0 + sz0 <= (uint64_t)meta.arc_size) {
			meta.name_length = 20;
			meta.name_key = 0x55;
			meta.size_key = 0xAA55AA55u;
			meta.offset_key = 0x55AA55AAu;
			meta.size_off = 20;
			meta.offset_off = 24;
			meta.name_off = 0;
		}
	}
	if (!meta.name_length && meta.nr_files == 1) {
		// Unencrypted 1-file archive fallback
		for (int i = 0; i < ARRAY_SIZE(name_lengths); i++) {
			const unsigned len = name_lengths[i];
			const unsigned esz = len + 8;
			if (avail < esz || entry[len - 1] != 0)
				continue;
			bool valid = entry[0] != 0;
			for (unsigned j = 0; j < len && entry[j] != 0; j++) {
				if (entry[j] < 0x20 || entry[j] == 0x7f) {
					valid = false;
					break;
				}
			}
			if (!valid)
				continue;
			uint32_t expected_off = 4 + esz;
			uint32_t a = le_get32(entry, len);
			uint32_t b = le_get32(entry, len + 4);
			if (b == expected_off && (uint64_t)b + a == (uint64_t)meta.arc_size) {
				meta.name_length = len;
				meta.name_key = 0;
				meta.offset_off = len + 4;
				meta.size_off = len;
				meta.name_off = 0;
				break;
			}
			if (a == expected_off && (uint64_t)a + b == (uint64_t)meta.arc_size) {
				meta.name_length = len;
				meta.name_key = 0;
				meta.offset_off = len;
				meta.size_off = len + 4;
				meta.name_off = 0;
				break;
			}
		}
		// XOR-encrypted 1-file archive fallback (e.g. datsuijan3 ha_voice.arc)
		if (!meta.name_length && (uint64_t)meta.arc_size <= UINT32_MAX) {
			for (int i = ARRAY_SIZE(name_lengths) - 1; i >= 0; i--) {
				const unsigned len = name_lengths[i];
				const unsigned esz = len + 8;
				if (avail < esz || (uint64_t)4 + esz > (uint64_t)meta.arc_size)
					continue;
				uint8_t name_key = entry[len - 1];
				if (name_key == 0 || entry[0] == name_key)
					continue;
				bool valid = true;
				bool has_dot = false;
				bool in_pad = false;
				for (unsigned j = 0; j < len; j++) {
					uint8_t c = entry[j] ^ name_key;
					if (!in_pad) {
						if (c == 0) {
							in_pad = true;
						} else if (c < 0x20 || c == 0x7f) {
							valid = false;
							break;
						} else if (c == '.') {
							has_dot = true;
						}
					} else if (c != 0) {
						valid = false;
						break;
					}
				}
				if (!valid || !in_pad || !has_dot)
					continue;
				uint32_t expected_off = 4 + esz;
				uint32_t expected_sz = (uint32_t)((uint64_t)meta.arc_size - expected_off);
				meta.name_length = len;
				meta.name_key = name_key;
				meta.size_off = len;
				meta.offset_off = len + 4;
				meta.size_key = le_get32(entry, len) ^ expected_sz;
				meta.offset_key = le_get32(entry, len + 4) ^ expected_off;
				meta.name_off = 0;
				break;
			}
		}
	}
	if (!meta.name_length)
		return false;

	if (!meta.entry_size)
		meta.entry_size = meta.name_length + 8;
	if ((uint64_t)meta.index_off + (uint64_t)meta.nr_files * meta.entry_size > (uint64_t)meta.arc_size)
		return false;
	meta.scheme = ARCHIVE_SCHEME_TYPICAL;
	*meta_out = meta;
	return true;
}

static bool arc_try_game_specific_metadata(FILE *fp, enum ai5_game_id gid, struct arc_metadata *meta_out)
{
	struct arc_metadata meta = {
		.index_off = 4,
		.type = ARCHIVE_TYPE_ARC,
	};

	if (fseek(fp, 0, SEEK_SET)) {
		WARNING("fseek: %s", strerror(errno));
		return false;
	}
	if (!arc_get_size_and_count(fp, &meta))
		return false;
	if (meta.nr_files == 0)
		return false;

	switch (gid) {
	case GAME_DOUKYUUSEI2_DL:
		meta.entry_size = 39;
		meta.name_length = 31;
		break;
	case GAME_DATSUIJAN2:
		meta.entry_size = 40;
		meta.name_length = 32;
		break;
	case GAME_YUKINOJOU2:
		meta.entry_size = 32;
		meta.name_length = 24;
		break;
	case GAME_KAKYUUSEI:
		meta.entry_size = 20;
		meta.name_length = 12;
		break;
	case GAME_KISAKU_ANIM:
		meta.entry_size = 272;
		meta.name_length = 260;
		break;
	default:
		return false;
	}
	if ((uint64_t)meta.index_off + (uint64_t)meta.nr_files * meta.entry_size > (uint64_t)meta.arc_size)
		return false;
	meta.scheme = ARCHIVE_SCHEME_GAME_SPECIFIC;
	*meta_out = meta;
	return true;
}

static bool arc_get_metadata(FILE *fp, struct arc_metadata *meta_out)
{
	if (ai5_target_game == GAME_DOUKYUUSEI2_DL
			|| ai5_target_game == GAME_DATSUIJAN2
			|| ai5_target_game == GAME_YUKINOJOU2
			|| ai5_target_game == GAME_KAKYUUSEI
			|| ai5_target_game == GAME_KISAKU_ANIM) {
		if (arc_try_game_specific_metadata(fp, ai5_target_game, meta_out))
			return true;
	}
	return arc_try_typical_metadata(fp, meta_out);
}

static bool dat_get_metadata(FILE *fp, struct arc_metadata *meta_out)
{
	struct arc_metadata meta = {
		.index_off = 8,
		.entry_size = 28,
		.name_length = 20,
		.offset_off = 4,
		.size_off = 0,
		.name_off = 8,
		.scheme = ARCHIVE_SCHEME_TYPICAL,
		.type = ARCHIVE_TYPE_DAT,
	};

	// get size of archive
	if (!(meta.arc_size = get_file_size(fp)))
		return false;

	uint8_t buf[0x24];
	if (fread(buf, 0x24, 1, fp) != 1) {
		WARNING("fread: %s", strerror(errno));
		return false;
	}

	uint32_t key = le_get32(buf, 4);
	if ((meta.nr_files = le_get32(buf, 0) ^ key) == 0 || meta.nr_files > MAX_SANE_FILES) {
		WARNING("archive file count is not sane: %u", meta.nr_files);
		return false;
	}
	if ((uint64_t)meta.index_off + (uint64_t)meta.nr_files * meta.entry_size > (uint64_t)meta.arc_size) {
		WARNING("dat archive index extends beyond eof");
		return false;
	}

	meta.offset_key = key;
	meta.size_key = key;
	meta.name_key = buf[0x23];
	*meta_out = meta;
	return true;
}

static bool awd_get_metadata(FILE *fp, struct arc_metadata *meta_out)
{
	struct arc_metadata meta = {
		.index_off = 4,
		.entry_size = 38,
		.name_length = 16,
		.name_off = 0,
		.offset_off = 18,
		.size_off = 22,
		.awd_type_off = 16,
		.loop_start_off = 26,
		.loop_end_off = 30,
		.scheme = ARCHIVE_SCHEME_TYPICAL,
		.type = ARCHIVE_TYPE_AWD,
	};

	// heuristic to detect older awd format (shuusaku cd version)
	uint8_t bytes[2];
	if (fseek(fp, 22, SEEK_SET)) {
		WARNING("fseek: %s", strerror(errno));
		return false;
	}
	if (fread(bytes, 2, 1, fp) != 1) {
		WARNING("fread: %s", strerror(errno));
		return false;
	}
	if (bytes[0] == 0 && bytes[1] == 0) {
		meta.offset_off += 2;
		meta.size_off += 2;
		meta.loop_start_off += 2;
		meta.loop_end_off += 2;
		meta.entry_size += 2;
	}

	if (!arc_get_size_and_count(fp, &meta))
		return false;
	if ((uint64_t)meta.index_off + (uint64_t)meta.nr_files * meta.entry_size > (uint64_t)meta.arc_size)
		return false;
	*meta_out = meta;
	return true;
}

static bool awf_get_metadata(FILE *fp, struct arc_metadata *meta_out)
{
	struct arc_metadata meta = {
		.index_off = 4,
		.entry_size = 52,
		.name_length = 32,
		.name_off = 0,
		.offset_off = 32,
		.size_off = 36,
		.loop_start_off = 40,
		.loop_end_off = 44,
		.scheme = ARCHIVE_SCHEME_TYPICAL,
		.type = ARCHIVE_TYPE_AWF,
	};
	if (!arc_get_size_and_count(fp, &meta))
		return false;
	if ((uint64_t)meta.index_off + (uint64_t)meta.nr_files * meta.entry_size > (uint64_t)meta.arc_size)
		return false;
	*meta_out = meta;
	return true;
}

static void create_index(struct archive *arc)
{
	for (int i = 0; i < vector_length(arc->files); i++) {
		// upcase filename
		char *name = vector_A(arc->files, i).name;
		if (!name || !name[0] || !strcmp(name, ".") || !strcmp(name, ".."))
			continue;
		for (int j = 0; name[j]; j++) {
			name[j] = toupper((unsigned char)name[j]);
		}

		int ret;
		hashtable_iter_t k = hashtable_put(arcindex, &arc->index,
				vector_A(arc->files, i).name,
				&ret);
		if (ret == HASHTABLE_KEY_PRESENT) {
			WARNING("skipping duplicate file name in archive");
			continue;
		}
		hashtable_val(&arc->index, k) = i;
	}
}

static bool validate_entry_name(const uint8_t *name, size_t len)
{
	if (!len || !name[0])
		return false;
	for (size_t i = 0; i < len && name[i]; i++) {
		uint8_t c = name[i];
		if (c < 0x20 || c == 0x7f)
			return false;
	}
	return true;
}

static void arc_clear_files(struct archive *arc)
{
	for (unsigned i = 0; i < vector_length(arc->files); i++) {
		if (vector_A(arc->files, i).name) {
			string_free(vector_A(arc->files, i).name);
			vector_A(arc->files, i).name = NULL;
		}
	}
	vector_destroy(arc->files);
	vector_init(arc->files);
}

static bool read_index(FILE *fp, struct archive *arc,
		bool(*read_entry)(struct archive*,struct archive_data*,uint8_t*))
{
	const size_t buf_len = (size_t)arc->meta.nr_files * arc->meta.entry_size;
	if ((uint64_t)arc->meta.index_off + buf_len > (uint64_t)arc->meta.arc_size) {
		WARNING("archive index extends beyond eof");
		return false;
	}
	size_t buf_pos = 0;
	uint8_t *buf = xmalloc(buf_len ? buf_len : 1);
	if (buf_len > 0 && fread(buf, buf_len, 1, fp) != 1) {
		WARNING("fread: %s", strerror(errno));
		free(buf);
		return false;
	}

	// read file entries
	vector_init(arc->files);
	vector_resize(struct archive_data, arc->files, arc->meta.nr_files);
	memset(arc->files.a, 0, sizeof(struct archive_data) * arc->meta.nr_files);
	for (int i = 0; i < arc->meta.nr_files; i++, buf_pos += arc->meta.entry_size) {
		struct archive_data *file = &vector_A(arc->files, i);
		if (!read_entry(arc, file, buf + buf_pos)) {
			WARNING("Failed to read archive entry %d", i);
			arc_clear_files(arc);
			free(buf);
			return false;
		}
		file->archive = arc;
	}

	free(buf);
	create_index(arc);
	return true;
}

static bool typical_read_entry(struct archive *arc, struct archive_data *file, uint8_t *buf)
{
	const struct arc_metadata *meta = &arc->meta;

	int name_len;
	uint8_t *name = buf + meta->name_off;

	// decode file name
	for (name_len = 0; name_len < meta->name_length; name_len++) {
		name[name_len] ^= meta->name_key;
		if (name[name_len] == 0)
			break;
	}

	file->offset = le_get32(buf, meta->offset_off) ^ meta->offset_key;
	file->raw_size = le_get32(buf, meta->size_off) ^ meta->size_key;
	if ((uint64_t)file->offset + (uint64_t)file->raw_size > (uint64_t)meta->arc_size) {
		WARNING("entry @ %x + %x extends beyond eof (%x)", file->offset,
				file->raw_size, (unsigned)meta->arc_size);
		return false;
	}
	// XXX: name is not necessarily null-terminated (happens in Kawa95)
	file->name = sjis_cstring_to_utf8((const char*)name, name_len);

	if (arc->meta.type == ARCHIVE_TYPE_AWD) {
		file->meta.type = le_get16(buf, meta->awd_type_off);
		file->meta.loop_start = le_get32(buf, meta->loop_start_off);
		file->meta.loop_end = le_get32(buf, meta->loop_end_off);
	} else if (arc->meta.type == ARCHIVE_TYPE_AWF) {
		file->meta.type = AWD_PCM;
		file->meta.loop_start = le_get32(buf, meta->loop_start_off);
		file->meta.loop_end = le_get32(buf, meta->loop_end_off);
	}

	return true;
}

static uint8_t doukyuusei_2_dl_sbox[256] = {
	// 0
	0x63, 0x93,  0xB, 0xCD, 0x51, 0x8A, 0x60, 0xC5,
	0xB0, 0xF0, 0x26, 0xF6, 0xA5, 0x3D, 0x34, 0x9E,
	0x84, 0xFB, 0x1D, 0xDA, 0x62, 0xD1, 0xDC, 0xE1,
	0x24, 0x7C, 0xA3, 0x95, 0x48, 0xA1, 0x3B, 0xD9,
	// 32
	0x41, 0x1C, 0xEA, 0x90, 0xA9, 0xCE,  0x1, 0xF1,
	0x45, 0xFF, 0x92, 0x1F, 0x61, 0x50, 0x2F, 0xF5,
	0x8C, 0x85, 0x87, 0x71, 0x66, 0x8E, 0x17, 0x59,
	0x9C, 0x91, 0x79, 0xEB, 0xF2, 0x68, 0x69, 0x7F,
	// 64
	0x52, 0x42, 0xB7, 0xED, 0x4F, 0x14, 0x35, 0x94,
	0xAD, 0x4B, 0xCA, 0x4C, 0xA2, 0xD3, 0xD5,  0x9,
	0x64, 0x19, 0x5D, 0x27, 0x76, 0x31, 0x22, 0xD4,
	0xBB, 0xA6,  0xF,  0xD, 0x56, 0xDD, 0x80, 0x13,
	// 96
	0xBF, 0x72, 0x5B, 0xA4, 0x70, 0xF3, 0x4E, 0x53,
	0xB9, 0xC0, 0x5C, 0xFE, 0x55, 0xA8, 0xE3,  0x7,
	0xE,   0x0, 0x7E, 0xEF, 0x44, 0x20, 0x9F, 0xBE,
	0x3C,  0xA, 0x2E, 0xC7, 0x28, 0xB8, 0xE0, 0x33,
	// 128
	0x3E, 0xD8, 0x7D, 0x32, 0x11, 0x6F, 0xB2, 0x67,
	0x2C, 0x40, 0x1A, 0xE6, 0x8F, 0xB6, 0x49, 0x1B,
	0x46, 0x6C, 0xE2, 0xDB, 0x75, 0x77, 0x6E, 0x2D,
	0x89, 0xE8, 0x96, 0xA7, 0x97, 0x99, 0xE9, 0x47,
	// 160
	0x81, 0xD6, 0xFA, 0x36, 0xC3, 0xDE, 0x6D, 0xE4,
	0x5E, 0x58,  0x2, 0xE5, 0x18, 0xCF, 0xCC, 0x65,
	0xAB,  0x4, 0xF7, 0x54, 0x78, 0x30, 0x5A, 0xB3,
	0xA0,  0xC,  0x6, 0xD0, 0xFC, 0xC6,  0x3, 0xD7,
	// 192
	0x74, 0x3A, 0xBD, 0xB5, 0xC8, 0xB1, 0x6B, 0x6A,
	0x2B, 0x43, 0xC1, 0x8D, 0x12, 0x15, 0x8B, 0x88,
	0xC4, 0xBA, 0xCB, 0xDF, 0x3F, 0x38, 0x73, 0xF4,
	0x98, 0x23, 0x9D, 0x10, 0xD2, 0xAF, 0xEC, 0x7B,
	// 224
	0x1E, 0xF8, 0xB4, 0xC2, 0xF9, 0x82, 0x29, 0xEE,
	0x9B, 0x2A, 0x5F, 0xBC, 0x4D, 0x16, 0xFD, 0x9A,
	0x4A, 0xC9, 0xE7, 0x57, 0x21, 0x83,  0x5, 0x25,
	0xAE, 0x39, 0x7A,  0x8, 0xAC, 0x86, 0x37, 0xAA
};

static bool doukyuusei_2_dl_read_entry(struct archive *arc, struct archive_data *file,
		uint8_t *entry)
{
	// decode entry
	for (int i = 0; i < 39; i++) {
		uint8_t sbox_i = (uint8_t)41 - entry[i];
		entry[i] = doukyuusei_2_dl_sbox[sbox_i];
	}
	if (entry[38]) {
		WARNING("name is not null-terminated");
		return false;
	}

	file->offset = le_get32(entry, 0);
	file->raw_size = le_get32(entry, 4);
	uint64_t hdr_end = (uint64_t)arc->meta.index_off + (uint64_t)arc->meta.nr_files * 39;
	if ((uint64_t)file->offset + (uint64_t)file->raw_size > (uint64_t)arc->meta.arc_size
			|| (file->raw_size > 0 && file->offset < hdr_end)) {
		WARNING("doukyuusei2-dl entry @ %x + %x out of bounds (%x)",
				file->offset, file->raw_size, (unsigned)arc->meta.arc_size);
		return false;
	}
	size_t nlen = strnlen((const char*)entry + 8, 30);
	if (!validate_entry_name(entry + 8, nlen)) {
		WARNING("doukyuusei2-dl entry has invalid filename");
		return false;
	}
	file->name = sjis_cstring_to_utf8((char*)entry + 8, 0);
	return true;
}

static bool kakyuusei_read_index(FILE *fp, struct archive *arc)
{
	// encrypted bytes of index are out of order
	static uint8_t shuffle_table[20] = {
		17, 2, 8, 19, 0, 5, 10, 13, 1, 15, 6, 4, 11, 16, 3, 9, 18, 12, 7, 14
	};

	const size_t buf_len = (size_t)arc->meta.nr_files * arc->meta.entry_size;
	const uint64_t hdr_end = (uint64_t)arc->meta.index_off + buf_len;
	if (arc->meta.nr_files == 0 || hdr_end > (uint64_t)arc->meta.arc_size) {
		WARNING("kakyuusei archive index extends beyond eof");
		return false;
	}
	size_t buf_pos = 0;
	uint8_t *buf = xmalloc(buf_len);
	if (fread(buf, buf_len, 1, fp) != 1) {
		WARNING("fread: %s", strerror(errno));
		free(buf);
		return false;
	}

	// read file entries
	uint8_t dec[20];
	uint8_t key = arc->meta.nr_files;
	vector_init(arc->files);
	vector_resize(struct archive_data, arc->files, arc->meta.nr_files);
	memset(arc->files.a, 0, sizeof(struct archive_data) * arc->meta.nr_files);
	for (int i = 0; i < arc->meta.nr_files; i++, buf_pos += 20) {
		struct archive_data *file = &vector_A(arc->files, i);
		for (int j = 0; j < 20; j++) {
			dec[shuffle_table[j]] = buf[buf_pos + j] ^ key;
			key = ((int)key * 3 + 1) & 0xff;
		}
		file->offset = le_get32(dec, 16);
		file->raw_size = le_get32(dec, 12);
		if ((uint64_t)file->offset + (uint64_t)file->raw_size > (uint64_t)arc->meta.arc_size
				|| (file->raw_size > 0 && file->offset < hdr_end)) {
			WARNING("kakyuusei entry %d @ %x + %x out of bounds (%x)",
					i, file->offset, file->raw_size, (unsigned)arc->meta.arc_size);
			arc_clear_files(arc);
			free(buf);
			return false;
		}
		dec[12] = '\0';
		size_t nlen = strnlen((const char*)dec, 12);
		if (!validate_entry_name(dec, nlen)) {
			WARNING("kakyuusei entry %d has invalid filename", i);
			arc_clear_files(arc);
			free(buf);
			return false;
		}
		file->name = sjis_cstring_to_utf8((char*)dec, 0);
		file->archive = arc;
	}

	free(buf);
	create_index(arc);
	return true;
}

static bool kisaku_anim_read_index(FILE *fp, struct archive *arc)
{
	const size_t buf_len = (size_t)arc->meta.nr_files * arc->meta.entry_size;
	const uint64_t hdr_end = (uint64_t)arc->meta.index_off + buf_len;
	if (arc->meta.nr_files == 0 || hdr_end > (uint64_t)arc->meta.arc_size) {
		WARNING("kisaku-anim archive index extends beyond eof");
		return false;
	}
	size_t buf_pos = 0;
	uint8_t *buf = xmalloc(buf_len);
	if (fread(buf, buf_len, 1, fp) != 1) {
		WARNING("fread: %s", strerror(errno));
		free(buf);
		return false;
	}

	// read file entries
	uint8_t dec[261];
	vector_init(arc->files);
	vector_resize(struct archive_data, arc->files, arc->meta.nr_files);
	memset(arc->files.a, 0, sizeof(struct archive_data) * arc->meta.nr_files);
	for (int i = 0; i < arc->meta.nr_files; i++, buf_pos += 272) {
		int name_len = strnlen((char*)buf + buf_pos, 260);
		for (int j = 0, key = name_len + 1; j < name_len; j++, key--) {
			dec[j] = buf[buf_pos + j] - key;
		}
		dec[name_len] = '\0';
		uint32_t raw_size = be_get32(buf, buf_pos + 260);
		uint32_t offset = be_get32(buf, buf_pos + 268);
		if ((uint64_t)offset + (uint64_t)raw_size > (uint64_t)arc->meta.arc_size
				|| (raw_size > 0 && offset < hdr_end)
				|| !validate_entry_name(dec, (size_t)name_len)) {
			WARNING("kisaku-anim entry %d out of bounds or invalid name", i);
			arc_clear_files(arc);
			free(buf);
			return false;
		}
		struct archive_data *file = &vector_A(arc->files, i);
		*file = (struct archive_data) {
			.raw_size = raw_size,
			.offset = offset,
			.name = sjis_cstring_to_utf8((char*)dec, 0),
			.archive = arc
		};
	}

	free(buf);
	create_index(arc);
	return true;
}

static const uint8_t datsuijan2_sbox_dec[256] = {
	0x55,0xc0,0xc4,0xa4,0x50,0x40,0x2c,0xc7,0x86,0x5c,0x2b,0x74,0x76,0x53,0x05,0x54,
	0xdd,0x24,0xa5,0x0a,0x2a,0xdc,0x1c,0x31,0x46,0x4f,0xb2,0x21,0xa3,0x5d,0xef,0x77,
	0x5f,0xf4,0x78,0xdf,0x36,0x06,0xa7,0x0d,0xbd,0xd1,0x82,0x4c,0xe5,0x70,0xda,0x57,
	0x0b,0x89,0x16,0xfe,0x26,0x37,0x49,0xeb,0xa6,0x98,0xd9,0x09,0xf8,0x32,0xff,0xe8,
	0x0c,0xba,0x33,0xac,0x4b,0x8e,0x6f,0xb8,0xb5,0x1d,0xd8,0xbc,0xb1,0xb9,0xad,0xee,
	0x39,0xc5,0xb7,0xd2,0xb0,0x01,0x72,0xf9,0x34,0x2e,0x6e,0x9c,0x8f,0x79,0xc6,0x19,
	0x3c,0x07,0x35,0xd3,0x8c,0x52,0x63,0xf0,0x04,0x59,0x17,0xc9,0xd5,0xf3,0x6d,0xe3,
	0x83,0x61,0x1b,0xcd,0xf2,0xa2,0x71,0xa9,0x3f,0xed,0x92,0xc2,0x18,0x9d,0xec,0x14,
	0x02,0x67,0xb6,0x5e,0xe2,0x97,0x58,0xce,0x65,0xa8,0x44,0xe4,0x9a,0x69,0x3e,0x30,
	0x3d,0x23,0x88,0x3a,0x6a,0xf1,0x60,0x66,0x7c,0x00,0x4e,0x4a,0x42,0xfc,0xf7,0x73,
	0x47,0x12,0x8a,0x2f,0xbf,0x2d,0x91,0x6c,0xc3,0x90,0x96,0xfa,0x7d,0xa1,0x7a,0x64,
	0x10,0x7e,0xe7,0x6b,0x7b,0xd7,0xfb,0x1a,0x9b,0xae,0xaf,0xbb,0x13,0x87,0xbe,0x5b,
	0x29,0x4d,0xea,0x9f,0x95,0xb4,0x94,0x85,0xe6,0xe0,0x22,0x7f,0xab,0xca,0x62,0xde,
	0x0f,0x84,0xfd,0x11,0x03,0x45,0x28,0x75,0x20,0x15,0x0e,0x81,0x48,0xe1,0x68,0x27,
	0x3b,0xb3,0xf5,0xcf,0x8d,0x08,0x43,0xcb,0x38,0x8b,0xd6,0x1e,0x51,0xc8,0xcc,0x25,
	0x41,0x80,0x99,0x93,0xf6,0xc1,0xd4,0x9e,0xdb,0xd0,0x5a,0xa0,0xe9,0x56,0xaa,0x1f,
};

static bool datsuijan2_read_entry(struct archive *arc, struct archive_data *file,
		uint8_t *entry)
{
	for (int i = 0; i < 40; i++) {
		uint8_t sbox_i = (uint8_t)(0x22 - entry[i]);
		entry[i] = datsuijan2_sbox_dec[sbox_i];
	}
	if (entry[39]) {
		WARNING("datsuijan2 entry name is not null-terminated");
		return false;
	}

	file->offset = le_get32(entry, 0);
	file->raw_size = le_get32(entry, 4);
	uint64_t hdr_end = (uint64_t)arc->meta.index_off + (uint64_t)arc->meta.nr_files * 40;
	if ((uint64_t)file->offset + (uint64_t)file->raw_size > (uint64_t)arc->meta.arc_size
			|| (file->raw_size > 0 && file->offset < hdr_end)) {
		WARNING("datsuijan2 entry @ %x + %x out of bounds (%x)",
				file->offset, file->raw_size, (unsigned)arc->meta.arc_size);
		return false;
	}
	size_t nlen = strnlen((const char*)entry + 8, 31);
	if (!validate_entry_name(entry + 8, nlen)) {
		WARNING("datsuijan2 entry has invalid filename");
		return false;
	}
	file->name = sjis_cstring_to_utf8((char*)entry + 8, 0);
	return true;
}

static const uint8_t yukinojou2_key[8] = {
	0x51, 0x92, 0xAB, 0xF1, 0x6E, 0x30, 0x7D, 0x48
};

static bool yukinojou2_read_entry(struct archive *arc, struct archive_data *file,
		uint8_t *entry)
{
	uint8_t name[25];
	for (int j = 0; j < 24; j++)
		name[j] = entry[j] ^ yukinojou2_key[j & 7];
	name[24] = '\0';

	uint32_t x = le_get32(entry, 24) ^ 0x7D306EF1u;
	uint32_t size = ((x & 0x00FF00FFu) << 8) | ((x >> 8) & 0x00FF00FFu);
	uint32_t y = le_get32(entry, 28) ^ 0x6EF1AB92u;
	uint32_t off = ((y & 0x00FF00FFu) << 8) | ((y >> 8) & 0x00FF00FFu);

	uint64_t hdr_end = (uint64_t)arc->meta.index_off + (uint64_t)arc->meta.nr_files * 32;
	if ((uint64_t)off + (uint64_t)size > (uint64_t)arc->meta.arc_size
			|| (size > 0 && off < hdr_end)) {
		WARNING("yukinojou2 entry @ %x + %x out of bounds (%x)",
				off, size, (unsigned)arc->meta.arc_size);
		return false;
	}
	size_t nlen = strnlen((const char*)name, 24);
	if (!validate_entry_name(name, nlen)) {
		WARNING("yukinojou2 entry has invalid filename");
		return false;
	}
	file->offset = off;
	file->raw_size = size;
	file->name = sjis_cstring_to_utf8((const char*)name, nlen);
	return true;
}

static bool arc_read_index_for_game(FILE *fp, struct archive *arc, enum ai5_game_id gid)
{
	if (fseek(fp, arc->meta.index_off, SEEK_SET)) {
		WARNING("fseek: %s", strerror(errno));
		return false;
	}

	if (arc->meta.scheme == ARCHIVE_SCHEME_GAME_SPECIFIC) {
		switch (gid) {
		case GAME_DOUKYUUSEI2_DL:
			return read_index(fp, arc, doukyuusei_2_dl_read_entry);
		case GAME_DATSUIJAN2:
			return read_index(fp, arc, datsuijan2_read_entry);
		case GAME_YUKINOJOU2:
			return read_index(fp, arc, yukinojou2_read_entry);
		case GAME_KAKYUUSEI:
			return kakyuusei_read_index(fp, arc);
		case GAME_KISAKU_ANIM:
			return kisaku_anim_read_index(fp, arc);
		default:
			WARNING("Game-specific archive type but no game specified");
			return false;
		}
	}

	return read_index(fp, arc, typical_read_entry);
}

static bool arc_read_index(FILE *fp, struct archive *arc)
{
	return arc_read_index_for_game(fp, arc, ai5_target_game);
}

static bool archive_load_index(FILE *fp, struct archive *arc, const char *path)
{
	const char *ext = file_extension(path);
	if (ext && !strcasecmp(ext, "dat")) {
		if (dat_get_metadata(fp, &arc->meta) && arc_read_index(fp, arc))
			return true;
		arc_clear_files(arc);
		memset(&arc->meta, 0, sizeof(arc->meta));
		// Fallback: some fan-repacked .dat files use standard .arc layout
		if (arc_try_typical_metadata(fp, &arc->meta) && arc_read_index(fp, arc))
			return true;
		return false;
	}
	if (ext && !strcasecmp(ext, "awd")) {
		return awd_get_metadata(fp, &arc->meta) && arc_read_index(fp, arc);
	}
	if (ext && !strcasecmp(ext, "awf")) {
		return awf_get_metadata(fp, &arc->meta) && arc_read_index(fp, arc);
	}

	// Primary attempt (game-specific cipher first for Kakyuusei / Doukyuusei2-DL / Kisaku-Anim)
	if (arc_get_metadata(fp, &arc->meta) && arc_read_index(fp, arc))
		return true;
	arc_clear_files(arc);
	memset(&arc->meta, 0, sizeof(arc->meta));

	// Automatic cipher fallback:
	// - Kakyuusei / Doukyuusei2-DL / Kisaku-Anim / Datsuijan2 / Yukinojou2 repacked using standard XOR
	if (ai5_target_game == GAME_KAKYUUSEI
			|| ai5_target_game == GAME_DOUKYUUSEI2_DL
			|| ai5_target_game == GAME_DATSUIJAN2
			|| ai5_target_game == GAME_YUKINOJOU2
			|| ai5_target_game == GAME_KISAKU_ANIM) {
		if (arc_try_typical_metadata(fp, &arc->meta) && arc_read_index(fp, arc)) {
			NOTICE("Opened \"%s\" with standard AI5WIN XOR archive fallback", path);
			return true;
		}
		arc_clear_files(arc);
		memset(&arc->meta, 0, sizeof(arc->meta));
	}
	// - Doukyuusei 2 DL/DMM edition imported under generic "doukyuusei2" ID
	if (ai5_target_game == GAME_DOUKYUUSEI2) {
		if (arc_try_game_specific_metadata(fp, GAME_DOUKYUUSEI2_DL, &arc->meta)
				&& arc_read_index_for_game(fp, arc, GAME_DOUKYUUSEI2_DL)) {
			NOTICE("Opened \"%s\" with Doukyuusei 2 DL archive cipher fallback", path);
			return true;
		}
		arc_clear_files(arc);
		memset(&arc->meta, 0, sizeof(arc->meta));
	}
	// - Auto-probe Datsuijan 2 (40-byte S-box cipher) so probe_game_media() & generic callers open it
	if (ai5_target_game != GAME_DATSUIJAN2
			&& arc_try_game_specific_metadata(fp, GAME_DATSUIJAN2, &arc->meta)) {
		uint8_t probe[40];
		if (fseek(fp, arc->meta.index_off, SEEK_SET) == 0
				&& fread(probe, 1, sizeof(probe), fp) == sizeof(probe)) {
			for (int i = 0; i < 40; i++)
				probe[i] = datsuijan2_sbox_dec[(uint8_t)(0x22 - probe[i])];
			uint32_t off0 = le_get32(probe, 0);
			uint32_t sz0 = le_get32(probe, 4);
			uint32_t hdr_end = 4 + arc->meta.nr_files * 40;
			if (probe[39] == 0 && off0 == hdr_end
					&& (uint64_t)off0 + sz0 <= (uint64_t)arc->meta.arc_size
					&& validate_entry_name(probe + 8, strnlen((const char*)probe + 8, 31))) {
				if (arc_read_index_for_game(fp, arc, GAME_DATSUIJAN2)) {
					NOTICE("Opened \"%s\" with Datsuijan 2 S-box archive cipher", path);
					return true;
				}
			}
		}
		arc_clear_files(arc);
		memset(&arc->meta, 0, sizeof(arc->meta));
	}
	// - Auto-probe Yukinojou 2 (32-byte 8B-XOR + byte-pair swap cipher)
	if (ai5_target_game != GAME_YUKINOJOU2
			&& arc_try_game_specific_metadata(fp, GAME_YUKINOJOU2, &arc->meta)) {
		uint8_t probe[64];
		size_t need = arc->meta.nr_files >= 2 ? 64 : 32;
		if (fseek(fp, arc->meta.index_off, SEEK_SET) == 0
				&& fread(probe, 1, need, fp) == need) {
			uint8_t n0[25];
			for (int j = 0; j < 24; j++)
				n0[j] = probe[j] ^ yukinojou2_key[j & 7];
			n0[24] = '\0';
			uint32_t x0 = le_get32(probe, 24) ^ 0x7D306EF1u;
			uint32_t sz0 = ((x0 & 0x00FF00FFu) << 8) | ((x0 >> 8) & 0x00FF00FFu);
			uint32_t y0 = le_get32(probe, 28) ^ 0x6EF1AB92u;
			uint32_t off0 = ((y0 & 0x00FF00FFu) << 8) | ((y0 >> 8) & 0x00FF00FFu);
			uint32_t hdr_end = 4 + arc->meta.nr_files * 32;
			bool ok = (off0 == hdr_end
					&& (uint64_t)off0 + sz0 <= (uint64_t)arc->meta.arc_size
					&& validate_entry_name(n0, strnlen((const char*)n0, 24)));
			if (ok && arc->meta.nr_files >= 2) {
				uint32_t y1 = le_get32(probe, 32 + 28) ^ 0x6EF1AB92u;
				uint32_t off1 = ((y1 & 0x00FF00FFu) << 8) | ((y1 >> 8) & 0x00FF00FFu);
				if (off1 != off0 + sz0)
					ok = false;
			}
			if (ok && arc_read_index_for_game(fp, arc, GAME_YUKINOJOU2)) {
				NOTICE("Opened \"%s\" with Yukinojou 2 archive cipher", path);
				return true;
			}
		}
		arc_clear_files(arc);
		memset(&arc->meta, 0, sizeof(arc->meta));
	}
	return false;
}

struct archive *archive_open(const char *path, unsigned flags)
{
#if defined(_WIN32) || defined(__SWITCH__) || defined(ELFHUB_SWITCH)
	flags &= ~ARCHIVE_MMAP;
#endif
	FILE *fp = NULL;
	struct archive *arc = xcalloc(1, sizeof(struct archive));
	TAILQ_INIT(&arc->cache);
	if (flags & ARCHIVE_CACHE)
		arc->cache_size = DEFAULT_CACHE_SIZE;

	// open archive file
	if (!(fp = file_open_utf8(path, "rb"))) {
		WARNING("file_open_utf8: %s", strerror(errno));
		goto error;
	}
#if defined(__SWITCH__) || defined(ELFHUB_SWITCH)
	setvbuf(fp, NULL, _IOFBF, 65536);
#endif

	if (!archive_load_index(fp, arc, path)) {
		WARNING("Failed to read archive metadata/index: %s", path);
		goto error;
	}

	// store either mmap ptr/size or FILE* depending on flags
	if (flags & ARCHIVE_MMAP) {
		int fd = fileno(fp);
		if (fd == -1) {
			WARNING("fileno: %s", strerror(errno));
			goto error;
		}
		arc->map.data = mmap(0, arc->meta.arc_size, PROT_READ, MAP_SHARED, fd, 0);
		arc->map.size = arc->meta.arc_size;
		if (arc->map.data == MAP_FAILED) {
			arc->map.data = NULL;
			arc->map.size = 0;
			WARNING("mmap: %s", strerror(errno));
			goto error;
		}
		arc->mapped = true;
		int close_rc = fclose(fp);
		fp = NULL;
		if (close_rc) {
			WARNING("fclose: %s", strerror(errno));
			goto error;
		}
	} else {
		arc->fp = fp;
	}

	arc->flags = flags;
	return arc;
error:
	if (arc->mapped && arc->map.data) {
		if (munmap(arc->map.data, arc->map.size))
			WARNING("munmap: %s", strerror(errno));
		arc->map.data = NULL;
		arc->map.size = 0;
		arc->mapped = false;
	}
	arc_clear_files(arc);
	hashtable_destroy(arcindex, &arc->index);
	free(arc);
	if (fp && fclose(fp))
		WARNING("fclose: %s", strerror(errno));
	return NULL;
}

void archive_set_cache_size(struct archive *arc, unsigned cache_size);

void archive_close(struct archive *arc)
{
	archive_set_cache_size(arc, 0);
	for (unsigned i = 0; i < vector_length(arc->files); i++) {
		struct archive_data *f = &vector_A(arc->files, i);
		if (f->data && !f->mapped) {
			free(f->data);
			f->data = NULL;
		}
		string_free(f->name);
	}
	if (arc->mapped) {
		if (munmap(arc->map.data, arc->map.size))
			WARNING("munmap: %s", strerror(errno));
	} else {
		if (fclose(arc->fp))
			WARNING("fclose: %s", strerror(errno));
	}
	vector_destroy(arc->files);
	hashtable_destroy(arcindex, &arc->index);
	free(arc);
}

static uint8_t *pack_wav(uint8_t *data_in, size_t size_in, size_t *size_out, bool stereo)
{
	uint8_t *data = xmalloc(size_in + 44);
	// master RIFF chunk
	memcpy(data, "RIFF", 4);
	le_put32(data, 4, size_in + 36);
	memcpy(data + 8, "WAVE", 4);
	// chunk describing the data format
	memcpy(data + 12, "fmt ", 4);
	le_put32(data, 16, 0x10);
	le_put16(data, 20, 1); // format (PCM integer)
	if (stereo) {
		le_put16(data, 22, 2);      // channels
		le_put32(data, 24, 44100);  // frequency
		le_put32(data, 28, 176400); // bytes per second
		le_put16(data, 32, 4);      // bytes per block
	} else {
		le_put16(data, 22, 1);     // channels
		le_put32(data, 24, 44100); // frequency
		le_put32(data, 28, 88200); // bytes per second
		le_put16(data, 32, 2);     // bytes per block
	}
	le_put16(data, 34, 16); // bits per sample
	// chunk containing the sampled data
	memcpy(data + 36, "data", 4);
	le_put32(data, 40, size_in);
	memcpy(data + 44, data_in, size_in);
	*size_out = size_in + 44;
	return data;
}

static bool awf_has_mp3_header(const uint8_t *data, size_t size)
{
	if (size < 4)
		return false;
	if (!memcmp(data, "ID3", 3))
		return true;
	return data[0] == 0xff && (data[1] & 0xe6) == 0xe2
		&& (data[1] & 0x18) != 0x08 && (data[2] & 0xf0) != 0xf0
		&& (data[2] & 0x0c) != 0x0c;
}

/*
 * Decompress compressed file types.
 */
static bool data_decompress(struct archive_data *file)
{
	uint8_t *data;
	size_t data_size;

	if (file->archive->meta.type == ARCHIVE_TYPE_AWD
			|| file->archive->meta.type == ARCHIVE_TYPE_AWF) {
		if (file->archive->meta.type == ARCHIVE_TYPE_AWF
				&& ai5_target_game == GAME_KISAKU
				&& awf_has_mp3_header(file->data, file->raw_size))
			return true;
		if (file->meta.type == AWD_PCM) {
			// raw s16le PCM data: convert to WAV
			bool stereo = file->archive->flags & ARCHIVE_STEREO;
			data = pack_wav(file->data, file->raw_size, &data_size, stereo);
		} else {
			// mp3: do nothing
			if (file->meta.type != AWD_MP3)
				WARNING("Unknown AWD file type: %u", file->meta.type);
			return true;
		}
	} else if (file->archive->flags & ARCHIVE_DK4_DATA) {
		const char *ext = file_extension(file->name);
		if (!ext || strcasecmp(ext, "3dm"))
			return true;
		data = lzss_decompress(file->data, file->raw_size, &data_size);
	} else if ((file->archive->flags & ARCHIVE_RAW)
			|| (ai5_target_game == GAME_KAKYUUSEI2 && file_extension(file->name)
				&& (!strcasecmp(file_extension(file->name), "mpx")
					|| !strcasecmp(file_extension(file->name), "chr")))) {
		return true;
	} else if (game_is_aiwin()) {
		// LZSS compressed (bitwise): decompress
		data = lzss_bw_decompress(file->data, file->raw_size, &data_size);
	} else {
		// LZSS compressed: decompress
		data = lzss_decompress(file->data, file->raw_size, &data_size);
	}

	if (!file->mapped)
		free(file->data);
	file->mapped = false;
	if (!data) {
		WARNING("lzss_decompress failed");
		file->data = NULL;
		file->size = 0;
		return false;
	}
	file->data = data;
	file->size = data_size;
	return true;
}

void archive_set_cache_size(struct archive *arc, unsigned cache_size)
{
	if (cache_size)
		arc->flags |= ARCHIVE_CACHE;
	else
		arc->flags &= ~ARCHIVE_CACHE;

	arc->cache_size = cache_size;
	while (arc->nr_cached > cache_size) {
		struct archive_data *evicted = TAILQ_LAST(&arc->cache, cache_head);
		TAILQ_REMOVE(&arc->cache, evicted, entry);
		evicted->cached = 0;
		archive_data_release(evicted);
		arc->nr_cached--;
	}
}

static void archive_cache_add(struct archive_data *data)
{
	struct archive *arc = data->archive;
	if (!arc || !(arc->flags & ARCHIVE_CACHE))
		return;

	// already cached: move to front
	if (data->cached) {
		if (!data->ref) {
			WARNING("Cached archive entry \"%s\" had ref == 0", data->name ? data->name : "");
			data->ref = 1;
		}
		if (data != TAILQ_FIRST(&arc->cache)) {
			TAILQ_REMOVE(&arc->cache, data, entry);
			TAILQ_INSERT_HEAD(&arc->cache, data, entry);
		}
		return;
	}

	// evict least recently used file
	if (arc->nr_cached == arc->cache_size) {
		struct archive_data *evicted = TAILQ_LAST(&arc->cache, cache_head);
		TAILQ_REMOVE(&arc->cache, evicted, entry);
		evicted->cached = 0;
		archive_data_release(evicted);
	} else {
		arc->nr_cached++;
	}

	// add to front of cache
	TAILQ_INSERT_HEAD(&arc->cache, data, entry);
	data->cached = 1;
	data->ref++;
}

bool archive_data_load(struct archive_data *data)
{
	// data already loaded by another caller
	if (data->ref) {
		archive_cache_add(data);
		data->ref++;
		return true;
	}
	if (data->cached) {
		WARNING("Unreferenced archive entry \"%s\" still marked cached", data->name ? data->name : "");
		data->cached = 0;
	}
	if (data->data) {
		WARNING("Unreferenced archive entry \"%s\" still has data pointer", data->name ? data->name : "");
		if (!data->mapped)
			free(data->data);
		data->data = NULL;
		data->size = 0;
		data->mapped = 0;
	}
	if (!data->archive)
		return false;

	// load data
	if (data->archive->mapped) {
		data->data = data->archive->map.data + data->offset;
		data->size = data->raw_size;
		data->mapped = true;
	} else {
		if (fseek(data->archive->fp, data->offset, SEEK_SET)) {
			WARNING("fseek: %s", strerror(errno));
			return false;
		}
		data->data = xmalloc(data->raw_size);
		if (data->raw_size > 0 && fread(data->data, data->raw_size, 1, data->archive->fp) != 1) {
			WARNING("fread: %s", strerror(errno));
			free(data->data);
			data->data = NULL;
			return false;
		}
		data->size = data->raw_size;
	}

	if (!data_decompress(data))
		return false;

	archive_cache_add(data);
	data->ref++;
	return true;
}

int archive_get_index(struct archive *arc, const char *name)
{
	// convert name to uppercase
	int i;
	char upname[264];
	for (i = 0; name[i] && i < (int)sizeof(upname) - 1; i++) {
		upname[i] = toupper((unsigned char)name[i]);
	}
	upname[i] = 0;

	hashtable_iter_t k = hashtable_get(arcindex, &arc->index, upname);
	if (k == hashtable_end(&arc->index))
		return -1;
	return hashtable_val(&arc->index, k);
}

struct archive_data *archive_get(struct archive *arc, const char *name)
{
	int i = archive_get_index(arc, name);
	if (i < 0)
		return NULL;

	// XXX: Because we're giving out pointers into arc->files, the vector must
	//      never be resized.
	struct archive_data *data = &vector_A(arc->files, i);
	if (archive_data_load(data))
		return data;
	return NULL;
}

struct archive_data *archive_get_by_index(struct archive *arc, unsigned i)
{
	if (i >= vector_length(arc->files))
		return NULL;

	struct archive_data *data = &vector_A(arc->files, i);
	if (archive_data_load(data))
		return data;
	return NULL;
}

void archive_data_release(struct archive_data *data)
{
	if (data->ref == 0)
		ERROR("double-free of archive data");
	if (--data->ref == 0) {
		if (!data->mapped)
			free(data->data);
		data->data = NULL;
		data->size = 0;
		if (data->allocated) {
			string_free(data->name);
			free(data);
		}
	}
}
