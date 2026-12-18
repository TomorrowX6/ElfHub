/* Self-contained libsndfile shim for ElfHub AI5WIN (Android arm64-v8a).
 * Supports:
 *   - RIFF WAVE: PCM (8/16/24/32-bit), IEEE Float (32/64-bit), MS-ADPCM, IMA-ADPCM,
 *                WAVE_FORMAT_EXTENSIBLE, and 'smpl' loop chunk
 *   - Ogg Vorbis: libvorbisfile (with LOOPSTART/LOOPLENGTH/LOOPEND comments)
 *   - MP3: dr_mp3 (for AIWIN AWD_MP3 archives)
 */

#include "sndfile.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <vorbis/vorbisfile.h>

#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#include "dr_mp3.h"

enum audio_kind {
	KIND_NONE = 0,
	KIND_WAV,
	KIND_OGG,
	KIND_MP3,
};

struct wav_state {
	uint16_t format_tag;
	uint16_t channels;
	uint32_t sample_rate;
	uint16_t block_align;
	uint16_t bits_per_sample;
	uint16_t samples_per_block;
	sf_count_t data_offset;
	sf_count_t data_size;
	sf_count_t total_frames;
	sf_count_t cur_frame;

	/* MS-ADPCM coefficients */
	int num_coef;
	int16_t coef1[32];
	int16_t coef2[32];

	/* ADPCM block decode cache */
	int64_t cached_block;
	float *block_pcm;
	uint8_t *block_raw;
};

struct SNDFILE_tag {
	enum audio_kind kind;
	int err;
	char errmsg[128];

	SF_VIRTUAL_IO vio;
	void *user_data;
	SF_INFO info;

	int has_instrument;
	SF_INSTRUMENT instrument;

	struct wav_state wav;
	OggVorbis_File ov;
	int ov_open;
	drmp3 mp3;
	int mp3_open;
	drmp3_seek_point *mp3_seek_points;
	drmp3_uint32 mp3_seek_point_count;
	int mp3_seek_table_built;
};

static uint16_t rd16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
	     | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int16_t rds16(const uint8_t *p)
{
	return (int16_t)rd16(p);
}

static int32_t clamp_s16(int32_t v)
{
	if (v < -32768) return -32768;
	if (v > 32767) return 32767;
	return v;
}

/* ---------------- Ogg Vorbis callbacks ---------------- */

static size_t ov_read_cb(void *ptr, size_t size, size_t nmemb, void *datasource)
{
	SNDFILE *sf = (SNDFILE *)datasource;
	if (size == 0 || nmemb == 0 || nmemb > (size_t)INT64_MAX / size)
		return 0;
	sf_count_t want = (sf_count_t)(size * nmemb);
	if (want <= 0)
		return 0;
	sf_count_t got = sf->vio.read(ptr, want, sf->user_data);
	if (got <= 0)
		return 0;
	return (size_t)(got / (sf_count_t)size);
}

static int ov_seek_cb(void *datasource, ogg_int64_t offset, int whence)
{
	SNDFILE *sf = (SNDFILE *)datasource;
	sf_count_t r = sf->vio.seek((sf_count_t)offset, whence, sf->user_data);
	return r < 0 ? -1 : 0;
}

static long ov_tell_cb(void *datasource)
{
	SNDFILE *sf = (SNDFILE *)datasource;
	return (long)sf->vio.tell(sf->user_data);
}

static int open_ogg(SNDFILE *sf)
{
	sf->vio.seek(0, SEEK_SET, sf->user_data);
	ov_callbacks cbs = {
		.read_func  = ov_read_cb,
		.seek_func  = ov_seek_cb,
		.close_func = NULL,
		.tell_func  = ov_tell_cb,
	};
	if (ov_open_callbacks(sf, &sf->ov, NULL, 0, cbs) != 0)
		return 0;

	vorbis_info *vi = ov_info(&sf->ov, -1);
	if (!vi || vi->channels <= 0 || vi->rate <= 0) {
		ov_clear(&sf->ov);
		return 0;
	}
	sf->kind = KIND_OGG;
	sf->ov_open = 1;
	sf->info.samplerate = (int)vi->rate;
	sf->info.channels = vi->channels;
	ogg_int64_t total = ov_pcm_total(&sf->ov, -1);
	sf->info.frames = total > 0 ? (sf_count_t)total : 0;
	sf->info.seekable = 1;

	/* Parse Vorbis loop tags if present */
	vorbis_comment *vc = ov_comment(&sf->ov, -1);
	if (vc) {
		int64_t loop_start = -1, loop_len = -1, loop_end = -1;
		for (int i = 0; i < vc->comments; i++) {
			const char *c = vc->user_comments[i];
			if (!strncasecmp(c, "LOOPSTART=", 10))
				loop_start = strtoll(c + 10, NULL, 10);
			else if (!strncasecmp(c, "LOOPLENGTH=", 11))
				loop_len = strtoll(c + 11, NULL, 10);
			else if (!strncasecmp(c, "LOOPEND=", 8))
				loop_end = strtoll(c + 8, NULL, 10);
		}
		if (loop_start >= 0) {
			if (loop_end < 0 && loop_len > 0)
				loop_end = loop_start + loop_len;
			else if (loop_end < 0 && sf->info.frames > loop_start)
				loop_end = sf->info.frames;
			if (loop_end > loop_start) {
				sf->has_instrument = 1;
				sf->instrument.loop_count = 1;
				sf->instrument.loops[0].start = (uint32_t)loop_start;
				sf->instrument.loops[0].end = (uint32_t)loop_end;
				sf->instrument.loops[0].count = 0; /* infinite */
			}
		}
	}
	return 1;
}

/* ---------------- MP3 (dr_mp3) callbacks ---------------- */

static size_t mp3_read_cb(void *pUserData, void *pBufferOut, size_t bytesToRead)
{
	SNDFILE *sf = (SNDFILE *)pUserData;
	sf_count_t got = sf->vio.read(pBufferOut, (sf_count_t)bytesToRead, sf->user_data);
	return got > 0 ? (size_t)got : 0;
}

static drmp3_bool32 mp3_seek_cb(void *pUserData, int offset, drmp3_seek_origin origin)
{
	SNDFILE *sf = (SNDFILE *)pUserData;
	int whence = SEEK_SET;
	if (origin == DRMP3_SEEK_CUR) whence = SEEK_CUR;
	else if (origin == DRMP3_SEEK_END) whence = SEEK_END;
	return sf->vio.seek((sf_count_t)offset, whence, sf->user_data) >= 0 ? DRMP3_TRUE : DRMP3_FALSE;
}

static drmp3_bool32 mp3_tell_cb(void *pUserData, drmp3_int64 *pCursor)
{
	SNDFILE *sf = (SNDFILE *)pUserData;
	sf_count_t pos = sf->vio.tell(sf->user_data);
	if (pos < 0)
		return DRMP3_FALSE;
	*pCursor = (drmp3_int64)pos;
	return DRMP3_TRUE;
}

static int open_mp3(SNDFILE *sf)
{
	sf->vio.seek(0, SEEK_SET, sf->user_data);
	if (!drmp3_init(&sf->mp3, mp3_read_cb, mp3_seek_cb, mp3_tell_cb, NULL, sf, NULL))
		return 0;
	if (sf->mp3.channels == 0 || sf->mp3.sampleRate == 0) {
		drmp3_uninit(&sf->mp3);
		return 0;
	}
	sf->kind = KIND_MP3;
	sf->mp3_open = 1;
	sf->info.samplerate = (int)sf->mp3.sampleRate;
	sf->info.channels = (int)sf->mp3.channels;
	sf->info.frames = 0;
	sf->info.seekable = 1;
	return 1;
}

/* ---------------- WAV decoder (PCM, IEEE Float, MS-ADPCM, IMA-ADPCM) ---------------- */

static const int16_t k_ms_adpcm_adapt[16] = {
	230, 230, 230, 230, 307, 409, 512, 614,
	768, 614, 512, 409, 307, 230, 230, 230
};

static const int16_t k_ms_adpcm_def_c1[7] = { 256, 512, 0, 192, 240, 460, 392 };
static const int16_t k_ms_adpcm_def_c2[7] = { 0, -256, 0, 64, 0, -208, -232 };

static const int16_t k_ima_step[89] = {
	7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
	19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
	50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
	130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
	337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
	876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
	2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
	5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
	15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static const int8_t k_ima_idx[16] = {
	-1, -1, -1, -1, 2, 4, 6, 8,
	-1, -1, -1, -1, 2, 4, 6, 8
};

static int decode_ms_adpcm_block(struct wav_state *w, const uint8_t *src, size_t src_len, float *out)
{
	int ch = w->channels;
	size_t hdr_size = (size_t)ch * 7;
	if (src_len < hdr_size || ch < 1 || ch > 2)
		return 0;

	int pred_idx[2];
	int32_t delta[2], s1[2], s2[2];
	size_t pos = 0;
	for (int c = 0; c < ch; c++) {
		pred_idx[c] = src[pos++];
		if (pred_idx[c] >= w->num_coef) pred_idx[c] = 0;
	}
	for (int c = 0; c < ch; c++) { delta[c] = rds16(src + pos); pos += 2; }
	for (int c = 0; c < ch; c++) { s1[c] = rds16(src + pos); pos += 2; }
	for (int c = 0; c < ch; c++) { s2[c] = rds16(src + pos); pos += 2; }

	int spb = w->samples_per_block;
	int out_f = 0;
	if (out_f < spb) {
		for (int c = 0; c < ch; c++)
			out[out_f * ch + c] = (float)s2[c] / 32768.0f;
		out_f++;
	}
	if (out_f < spb) {
		for (int c = 0; c < ch; c++)
			out[out_f * ch + c] = (float)s1[c] / 32768.0f;
		out_f++;
	}

	int cur_ch = 0;
	while (pos < src_len && out_f < spb) {
		uint8_t byte = src[pos++];
		for (int nib_i = 0; nib_i < 2 && out_f < spb; nib_i++) {
			uint8_t raw = (nib_i == 0) ? (byte >> 4) : (byte & 0x0F);
			int32_t signed_nib = (raw >= 8) ? ((int32_t)raw - 16) : (int32_t)raw;
			int c = cur_ch;
			int32_t c1 = w->coef1[pred_idx[c]];
			int32_t c2 = w->coef2[pred_idx[c]];
			int32_t pred = ((s1[c] * c1) + (s2[c] * c2)) / 256 + signed_nib * delta[c];
			pred = clamp_s16(pred);
			s2[c] = s1[c];
			s1[c] = pred;
			int64_t next_delta = ((int64_t)delta[c] * (int64_t)k_ms_adpcm_adapt[raw]) / 256;
			if (next_delta < 16) next_delta = 16;
			else if (next_delta > 0x7fff) next_delta = 0x7fff;
			delta[c] = (int32_t)next_delta;

			out[out_f * ch + c] = (float)pred / 32768.0f;
			cur_ch++;
			if (cur_ch >= ch) {
				cur_ch = 0;
				out_f++;
			}
		}
	}
	return out_f;
}

static inline int32_t ima_step_sample(uint8_t nib, int32_t *pred, int *step_idx)
{
	int step = k_ima_step[*step_idx];
	int diff = step >> 3;
	if (nib & 1) diff += step >> 2;
	if (nib & 2) diff += step >> 1;
	if (nib & 4) diff += step;
	if (nib & 8) *pred -= diff;
	else         *pred += diff;
	*pred = clamp_s16(*pred);
	*step_idx += k_ima_idx[nib & 0x0F];
	if (*step_idx < 0) *step_idx = 0;
	if (*step_idx > 88) *step_idx = 88;
	return *pred;
}

static int decode_ima_adpcm_block(struct wav_state *w, const uint8_t *src, size_t src_len, float *out)
{
	int ch = w->channels;
	size_t hdr_size = (size_t)ch * 4;
	if (src_len < hdr_size || ch < 1 || ch > 2)
		return 0;

	int32_t pred[2];
	int step_idx[2];
	size_t pos = 0;
	for (int c = 0; c < ch; c++) {
		pred[c] = rds16(src + pos);
		step_idx[c] = src[pos + 2];
		if (step_idx[c] > 88) step_idx[c] = 88;
		pos += 4;
	}

	int spb = w->samples_per_block;
	int out_f = 0;
	if (out_f < spb) {
		for (int c = 0; c < ch; c++)
			out[out_f * ch + c] = (float)pred[c] / 32768.0f;
		out_f++;
	}

	while (pos + (size_t)ch * 4 <= src_len && out_f < spb) {
		for (int c = 0; c < ch; c++) {
			const uint8_t *p = src + pos + (size_t)c * 4;
			int f = out_f;
			for (int b = 0; b < 4 && f < spb; b++) {
				uint8_t byte = p[b];
				int32_t s = ima_step_sample(byte & 0x0F, &pred[c], &step_idx[c]);
				out[f * ch + c] = (float)s / 32768.0f;
				f++;
				if (f < spb) {
					s = ima_step_sample(byte >> 4, &pred[c], &step_idx[c]);
					out[f * ch + c] = (float)s / 32768.0f;
					f++;
				}
			}
		}
		pos += (size_t)ch * 4;
		out_f += 8;
		if (out_f > spb)
			out_f = spb;
	}
	return out_f;
}

static int open_wav(SNDFILE *sf)
{
	sf->vio.seek(0, SEEK_SET, sf->user_data);
	uint8_t riff[12];
	if (sf->vio.read(riff, 12, sf->user_data) != 12)
		return 0;
	if (memcmp(riff, "RIFF", 4) != 0 || memcmp(riff + 8, "WAVE", 4) != 0)
		return 0;

	struct wav_state *w = &sf->wav;
	memset(w, 0, sizeof(*w));
	w->cached_block = -1;
	w->num_coef = 7;
	memcpy(w->coef1, k_ms_adpcm_def_c1, sizeof(k_ms_adpcm_def_c1));
	memcpy(w->coef2, k_ms_adpcm_def_c2, sizeof(k_ms_adpcm_def_c2));

	sf_count_t file_len = sf->vio.get_filelen(sf->user_data);
	sf_count_t pos = 12;
	int got_fmt = 0, got_data = 0;
	uint32_t fact_samples = 0;

	while (pos + 8 <= file_len) {
		uint8_t chdr[8];
		sf->vio.seek(pos, SEEK_SET, sf->user_data);
		if (sf->vio.read(chdr, 8, sf->user_data) != 8)
			break;
		uint32_t csize = rd32(chdr + 4);
		sf_count_t cdata = pos + 8;
		if (cdata > file_len)
			break;
		sf_count_t avail = file_len - cdata;
		sf_count_t chunk_bytes = (sf_count_t)csize <= avail ? (sf_count_t)csize : avail;

		if (memcmp(chdr, "fmt ", 4) == 0 && chunk_bytes >= 16) {
			uint8_t *fbuf = (uint8_t *)malloc((size_t)chunk_bytes);
			if (fbuf && sf->vio.read(fbuf, chunk_bytes, sf->user_data) == chunk_bytes) {
				w->format_tag = rd16(fbuf + 0);
				w->channels = rd16(fbuf + 2);
				w->sample_rate = rd32(fbuf + 4);
				w->block_align = rd16(fbuf + 12);
				w->bits_per_sample = rd16(fbuf + 14);

				if (w->format_tag == 0xFFFE && chunk_bytes >= 40) {
					uint16_t subfmt = rd16(fbuf + 24);
					w->format_tag = subfmt;
				}
				if (w->format_tag == 0x0002 && chunk_bytes >= 22) {
					w->samples_per_block = rd16(fbuf + 18);
					uint16_t nc = rd16(fbuf + 20);
					if (nc > 0 && nc <= 32 && chunk_bytes >= (sf_count_t)(22 + nc * 4)) {
						w->num_coef = nc;
						for (int i = 0; i < nc; i++) {
							w->coef1[i] = rds16(fbuf + 22 + i * 4);
							w->coef2[i] = rds16(fbuf + 24 + i * 4);
						}
					}
				} else if (w->format_tag == 0x0011 && chunk_bytes >= 20) {
					w->samples_per_block = rd16(fbuf + 18);
				}
				got_fmt = 1;
			}
			free(fbuf);
		} else if (memcmp(chdr, "fact", 4) == 0 && chunk_bytes >= 4) {
			uint8_t fb[4];
			if (sf->vio.read(fb, 4, sf->user_data) == 4)
				fact_samples = rd32(fb);
		} else if (memcmp(chdr, "data", 4) == 0) {
			w->data_offset = cdata;
			w->data_size = chunk_bytes;
			got_data = 1;
		} else if (memcmp(chdr, "smpl", 4) == 0 && chunk_bytes >= 36) {
			uint8_t *sbuf = (uint8_t *)malloc((size_t)chunk_bytes);
			if (sbuf && sf->vio.read(sbuf, chunk_bytes, sf->user_data) == chunk_bytes) {
				uint32_t nloops = rd32(sbuf + 28);
				if (nloops > 16) nloops = 16;
				int count = 0;
				for (uint32_t i = 0; i < nloops; i++) {
					sf_count_t off = 36 + (sf_count_t)i * 24;
					if (off + 24 > chunk_bytes)
						break;
					sf->instrument.loops[count].mode = (int)rd32(sbuf + off + 4);
					sf->instrument.loops[count].start = rd32(sbuf + off + 8);
					sf->instrument.loops[count].end = rd32(sbuf + off + 12);
					sf->instrument.loops[count].count = rd32(sbuf + off + 20);
					count++;
				}
				if (count > 0) {
					sf->has_instrument = 1;
					sf->instrument.loop_count = count;
				}
			}
			free(sbuf);
		}

		sf_count_t step = (sf_count_t)csize + (sf_count_t)(csize & 1);
		if (step > file_len - cdata)
			break;
		pos = cdata + step;
	}

	if (!got_fmt || !got_data || w->channels == 0 || w->channels > 2 || w->sample_rate == 0)
		return 0;

	if (w->format_tag == 1 || w->format_tag == 3) {
		if (w->format_tag == 1) {
			if (w->bits_per_sample != 8 && w->bits_per_sample != 16
					&& w->bits_per_sample != 24 && w->bits_per_sample != 32)
				return 0;
		} else {
			if (w->bits_per_sample != 32 && w->bits_per_sample != 64)
				return 0;
		}
		uint32_t frame_bytes = (uint32_t)w->channels * (uint32_t)(w->bits_per_sample / 8);
		if (frame_bytes == 0 || frame_bytes > 4096)
			return 0;
		w->block_align = (uint16_t)frame_bytes;
		w->total_frames = w->data_size / (sf_count_t)frame_bytes;
	} else if (w->format_tag == 2 || w->format_tag == 0x11) {
		if (w->block_align == 0)
			return 0;
		if (w->format_tag == 2 && w->block_align < 7 * w->channels)
			return 0;
		if (w->format_tag == 0x11 && w->block_align < 4 * w->channels)
			return 0;
		if (w->samples_per_block == 0) {
			if (w->format_tag == 2)
				w->samples_per_block = (uint16_t)(((w->block_align - 7 * w->channels) * 2) / w->channels + 2);
			else
				w->samples_per_block = (uint16_t)(((w->block_align - 4 * w->channels) * 2) / w->channels + 1);
		}
		if (w->samples_per_block == 0 || w->samples_per_block > 16384)
			return 0;
		sf_count_t nblocks = (w->data_size + w->block_align - 1) / w->block_align;
		w->total_frames = nblocks * (sf_count_t)w->samples_per_block;
		if (fact_samples > 0 && (sf_count_t)fact_samples < w->total_frames)
			w->total_frames = (sf_count_t)fact_samples;
		w->block_pcm = (float *)calloc((size_t)w->samples_per_block * w->channels, sizeof(float));
		w->block_raw = (uint8_t *)malloc(w->block_align);
		if (!w->block_pcm || !w->block_raw) {
			free(w->block_pcm);
			free(w->block_raw);
			w->block_pcm = NULL;
			w->block_raw = NULL;
			return 0;
		}
	} else {
		return 0;
	}

	sf->kind = KIND_WAV;
	sf->info.samplerate = (int)w->sample_rate;
	sf->info.channels = (int)w->channels;
	sf->info.frames = w->total_frames;
	sf->info.seekable = 1;
	w->cur_frame = 0;
	return 1;
}

static sf_count_t wav_readf_float(SNDFILE *sf, float *out, sf_count_t frames)
{
	struct wav_state *w = &sf->wav;
	if (frames <= 0 || w->cur_frame >= w->total_frames)
		return 0;
	sf_count_t rem = w->total_frames - w->cur_frame;
	if (frames > rem)
		frames = rem;

	int ch = w->channels;
	if (w->format_tag == 1 || w->format_tag == 3) {
		uint8_t tmp[4096];
		if (w->block_align == 0 || w->block_align > sizeof(tmp))
			return 0;
		sf_count_t byte_off = w->data_offset + w->cur_frame * w->block_align;
		sf->vio.seek(byte_off, SEEK_SET, sf->user_data);

		sf_count_t done = 0;
		sf_count_t max_chunk = (sf_count_t)(sizeof(tmp) / w->block_align);

		while (done < frames) {
			sf_count_t chunk = frames - done;
			if (chunk > max_chunk) chunk = max_chunk;
			sf_count_t want_bytes = chunk * w->block_align;
			sf_count_t got_bytes = sf->vio.read(tmp, want_bytes, sf->user_data);
			if (got_bytes <= 0)
				break;
			sf_count_t got_frames = got_bytes / w->block_align;
			if (got_frames <= 0)
				break;

			sf_count_t samples = got_frames * ch;
			float *dst = out + done * ch;
			if (w->format_tag == 1) {
				if (w->bits_per_sample == 8) {
					for (sf_count_t i = 0; i < samples; i++)
						dst[i] = ((int)tmp[i] - 128) / 128.0f;
				} else if (w->bits_per_sample == 16) {
					for (sf_count_t i = 0; i < samples; i++)
						dst[i] = (float)rds16(tmp + i * 2) / 32768.0f;
				} else if (w->bits_per_sample == 24) {
					for (sf_count_t i = 0; i < samples; i++) {
						int32_t v = (int32_t)tmp[i * 3]
						          | ((int32_t)tmp[i * 3 + 1] << 8)
						          | ((int32_t)(int8_t)tmp[i * 3 + 2] << 16);
						dst[i] = (float)v / 8388608.0f;
					}
				} else if (w->bits_per_sample == 32) {
					for (sf_count_t i = 0; i < samples; i++) {
						int32_t v = (int32_t)rd32(tmp + i * 4);
						dst[i] = (float)((double)v / 2147483648.0);
					}
				}
			} else {
				if (w->bits_per_sample == 32) {
					memcpy(dst, tmp, (size_t)(samples * 4));
				} else if (w->bits_per_sample == 64) {
					for (sf_count_t i = 0; i < samples; i++) {
						double d;
						memcpy(&d, tmp + i * 8, 8);
						dst[i] = (float)d;
					}
				}
			}
			done += got_frames;
		}
		w->cur_frame += done;
		return done;
	}

	/* ADPCM block streaming */
	if (w->samples_per_block == 0 || w->block_align == 0 || !w->block_pcm || !w->block_raw)
		return 0;
	sf_count_t done = 0;
	while (done < frames) {
		int64_t blk = w->cur_frame / w->samples_per_block;
		int64_t in_blk = w->cur_frame % w->samples_per_block;

		if (blk != w->cached_block) {
			sf_count_t blk_off = w->data_offset + (sf_count_t)blk * w->block_align;
			sf_count_t max_bytes = w->data_offset + w->data_size - blk_off;
			if (max_bytes <= 0)
				break;
			sf_count_t read_bytes = max_bytes < w->block_align ? max_bytes : w->block_align;
			sf->vio.seek(blk_off, SEEK_SET, sf->user_data);
			sf_count_t got = sf->vio.read(w->block_raw, read_bytes, sf->user_data);
			if (got <= 0)
				break;
			memset(w->block_pcm, 0, (size_t)w->samples_per_block * ch * sizeof(float));
			if (w->format_tag == 2)
				decode_ms_adpcm_block(w, w->block_raw, (size_t)got, w->block_pcm);
			else
				decode_ima_adpcm_block(w, w->block_raw, (size_t)got, w->block_pcm);
			w->cached_block = blk;
		}

		sf_count_t take = w->samples_per_block - in_blk;
		if (take > frames - done)
			take = frames - done;
		memcpy(out + done * ch, w->block_pcm + in_blk * ch, (size_t)(take * ch) * sizeof(float));
		done += take;
		w->cur_frame += take;
	}
	return done;
}

/* ---------------- Public libsndfile API ---------------- */

SNDFILE *sf_open_virtual(SF_VIRTUAL_IO *sfvirtual, int mode, SF_INFO *sfinfo, void *user_data)
{
	(void)mode;
	if (!sfvirtual || !sfinfo)
		return NULL;

	SNDFILE *sf = (SNDFILE *)calloc(1, sizeof(SNDFILE));
	if (!sf)
		return NULL;
	sf->vio = *sfvirtual;
	sf->user_data = user_data;
	sf->err = SF_ERR_NO_ERROR;

	uint8_t magic[4] = {0};
	sf->vio.seek(0, SEEK_SET, sf->user_data);
	sf_count_t got = sf->vio.read(magic, 4, sf->user_data);
	sf->vio.seek(0, SEEK_SET, sf->user_data);

	int ok = 0;
	if (got == 4 && memcmp(magic, "RIFF", 4) == 0) {
		ok = open_wav(sf);
	} else if (got == 4 && memcmp(magic, "OggS", 4) == 0) {
		ok = open_ogg(sf);
	} else {
		ok = open_mp3(sf);
		if (!ok)
			ok = open_ogg(sf);
		if (!ok)
			ok = open_wav(sf);
	}

	if (!ok) {
		sf->err = SF_ERR_UNRECOGNISED_FORMAT;
		snprintf(sf->errmsg, sizeof(sf->errmsg), "Unrecognised audio format");
		free(sf);
		return NULL;
	}

	*sfinfo = sf->info;
	return sf;
}

int sf_error(SNDFILE *sndfile)
{
	if (!sndfile)
		return SF_ERR_UNRECOGNISED_FORMAT;
	return sndfile->err;
}

const char *sf_strerror(SNDFILE *sndfile)
{
	if (!sndfile)
		return "Failed to open audio stream";
	return sndfile->errmsg[0] ? sndfile->errmsg : "No error";
}

sf_count_t sf_seek(SNDFILE *sndfile, sf_count_t frames, int whence)
{
	if (!sndfile)
		return -1;

	sf_count_t target = frames;
	if (whence == SEEK_END) {
		if (sndfile->kind == KIND_MP3 && sndfile->info.frames == 0) {
			sndfile->info.frames = (sf_count_t)drmp3_get_pcm_frame_count(&sndfile->mp3);
		}
		target = sndfile->info.frames + frames;
	} else if (whence == SEEK_CUR) {
		if (sndfile->kind == KIND_WAV)
			target = sndfile->wav.cur_frame + frames;
		else if (sndfile->kind == KIND_OGG)
			target = (sf_count_t)ov_pcm_tell(&sndfile->ov) + frames;
		else if (sndfile->kind == KIND_MP3)
			target = (sf_count_t)sndfile->mp3.currentPCMFrame + frames;
	}
	if (target < 0) target = 0;
	if (sndfile->info.frames > 0 && target > sndfile->info.frames)
		target = sndfile->info.frames;

	if (sndfile->kind == KIND_WAV) {
		sndfile->wav.cur_frame = target;
		return target;
	}
	if (sndfile->kind == KIND_OGG) {
		if (ov_pcm_seek(&sndfile->ov, (ogg_int64_t)target) != 0)
			return -1;
		return target;
	}
	if (sndfile->kind == KIND_MP3) {
		if (target > 0 && !sndfile->mp3_seek_table_built) {
			sndfile->mp3_seek_table_built = 1;
			drmp3_uint32 count = 64;
			drmp3_seek_point *pts = (drmp3_seek_point *)malloc(count * sizeof(drmp3_seek_point));
			if (pts) {
				/* Reset to start before building table so drmp3_calculate_seek_points
				 * doesn't waste a brute-force pass seeking back to the old cursor. */
				drmp3_seek_to_pcm_frame(&sndfile->mp3, 0);
				if (drmp3_calculate_seek_points(&sndfile->mp3, &count, pts) && count > 0
						&& drmp3_bind_seek_table(&sndfile->mp3, count, pts)) {
					sndfile->mp3_seek_points = pts;
					sndfile->mp3_seek_point_count = count;
				} else {
					free(pts);
				}
			}
		}
		if (!drmp3_seek_to_pcm_frame(&sndfile->mp3, (drmp3_uint64)target))
			return -1;
		return target;
	}
	return -1;
}

sf_count_t sf_readf_float(SNDFILE *sndfile, float *ptr, sf_count_t frames)
{
	if (!sndfile || !ptr || frames <= 0)
		return 0;

	if (sndfile->kind == KIND_WAV)
		return wav_readf_float(sndfile, ptr, frames);

	if (sndfile->kind == KIND_OGG) {
		sf_count_t done = 0;
		int ch = sndfile->info.channels;
		if (ch <= 0)
			return 0;
		int bitstream = 0;
		while (done < frames) {
			float **pcm = NULL;
			sf_count_t rem = frames - done;
			int req = rem > INT_MAX ? INT_MAX : (int)rem;
			long got = ov_read_float(&sndfile->ov, &pcm, req, &bitstream);
			if (got == OV_HOLE)
				continue;
			if (got <= 0)
				break;
			vorbis_info *vi = ov_info(&sndfile->ov, bitstream);
			if (!vi || vi->channels <= 0 || !pcm)
				break;
			int src_ch = vi->channels;
			float *dst = ptr + done * ch;
			if (ch == 1) {
				memcpy(dst, pcm[0], (size_t)got * sizeof(float));
			} else if (src_ch == 1) {
				for (long i = 0; i < got; i++) {
					float s = pcm[0][i];
					for (int c = 0; c < ch; c++)
						dst[i * ch + c] = s;
				}
			} else {
				int copy_ch = src_ch < ch ? src_ch : ch;
				for (long i = 0; i < got; i++) {
					for (int c = 0; c < copy_ch; c++)
						dst[i * ch + c] = pcm[c][i];
					for (int c = copy_ch; c < ch; c++)
						dst[i * ch + c] = 0.0f;
				}
			}
			done += got;
		}
		return done;
	}

	if (sndfile->kind == KIND_MP3) {
		drmp3_uint64 got = drmp3_read_pcm_frames_f32(&sndfile->mp3, (drmp3_uint64)frames, ptr);
		return (sf_count_t)got;
	}

	return 0;
}

int sf_command(SNDFILE *sndfile, int command, void *data, int datasize)
{
	if (!sndfile)
		return SF_FALSE;
	if (command == SFC_GET_INSTRUMENT && data && datasize >= (int)sizeof(SF_INSTRUMENT)) {
		if (sndfile->has_instrument) {
			memcpy(data, &sndfile->instrument, sizeof(SF_INSTRUMENT));
			return SF_TRUE;
		}
		return SF_FALSE;
	}
	return SF_FALSE;
}

int sf_close(SNDFILE *sndfile)
{
	if (!sndfile)
		return 0;
	if (sndfile->ov_open)
		ov_clear(&sndfile->ov);
	if (sndfile->mp3_open) {
		drmp3_bind_seek_table(&sndfile->mp3, 0, NULL);
		drmp3_uninit(&sndfile->mp3);
	}
	free(sndfile->mp3_seek_points);
	free(sndfile->wav.block_pcm);
	free(sndfile->wav.block_raw);
	free(sndfile);
	return 0;
}
