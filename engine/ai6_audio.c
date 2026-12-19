#include "ai6_audio.h"
#include <SDL.h>
#include <vorbis/vorbisfile.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#ifndef _WIN32
#include <pthread.h>
#endif

#define MIX_RATE 44100
#define AI6_AUDIO_MIX_CHUNK    8192u
#define AI6_AUDIO_MIN_RATE     4000
#define AI6_AUDIO_MAX_RATE     192000
#define AI6_AUDIO_MAX_CHANNELS 8
#define AI6_AUDIO_MAX_FRAMES   (44100u * 60u * 15u) /* 15 min cap */
#define AI6_AUDIO_MAX_PCM_BYTES (128u * 1024u * 1024u)
#define AI6_SE_CACHE_MAX_ENTRIES 24
#define AI6_SE_CACHE_MAX_CLIP_BYTES (2u * 1024u * 1024u)
#define AI6_SE_CACHE_MAX_TOTAL_BYTES (8u * 1024u * 1024u)

typedef struct {
    _Atomic int refcnt;
    int16_t    *pcm;       /* interleaved stereo 44100 Hz (owned) */
    size_t      frames;    /* stereo frame count */
    size_t      bytes;     /* frames * 2 * sizeof(int16_t) */
} AudioPcmBuf;

typedef struct {
    char         name[128];
    AudioPcmBuf *buf;
    uint64_t     last_use;
} SeCacheEntry;

typedef struct {
    AudioPcmBuf *buf;      /* refcounted read-only stereo 44100 Hz PCM */
    size_t       pos;
    int          loop;
    _Atomic int  playing;
    float        fade_vol;
    float        fade_step; /* per mixed frame */
} AudioChannel;

struct Ai6Audio {
    int headless;
    _Atomic SDL_AudioDeviceID dev;
    _Atomic int paused;
#ifndef _WIN32
    pthread_mutex_t dev_mtx;
#endif
    Ai6Archive *music_arc;
    Ai6Archive *effect_arc;
    Ai6Archive *voice_arc;
    Ai6Archive *patch_arcs;
    int         patch_arc_count;
    Ai6Archive *extra_arcs;
    int         extra_arc_count;
    Ai6ZipOverlay *zip_overlay;
    AudioChannel bgm;
    AudioChannel se[AI6_SE_CHANNELS];
    int         se_rr;
    AudioChannel voice;
    float bgm_vol;
    float se_vol;
    float voice_vol;
    int bgm_on;
    int se_on;
    int voice_on;
    SeCacheEntry se_cache[AI6_SE_CACHE_MAX_ENTRIES];
    size_t       se_cache_bytes;
    uint64_t     se_cache_clock;
    float mix_buf[AI6_AUDIO_MIX_CHUNK * 2u];
};

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int resample_to_stereo_44100(const int16_t *src, size_t src_frames, int channels, int rate,
                                    int16_t **out_pcm, size_t *out_frames) {
    if (!src || src_frames == 0 || src_frames > AI6_AUDIO_MAX_FRAMES ||
        channels < 1 || channels > AI6_AUDIO_MAX_CHANNELS ||
        rate < AI6_AUDIO_MIN_RATE || rate > AI6_AUDIO_MAX_RATE) {
        return -1;
    }
    uint64_t dst_u64 = (rate == MIX_RATE)
        ? (uint64_t)src_frames
        : (((uint64_t)src_frames * (uint64_t)MIX_RATE + (uint64_t)(rate / 2)) / (uint64_t)rate);
    if (dst_u64 == 0 || dst_u64 > (uint64_t)AI6_AUDIO_MAX_FRAMES) return -1;
    size_t dst_frames = (size_t)dst_u64;

    int16_t *dst = (int16_t *)malloc(dst_frames * 2u * sizeof(int16_t));
    if (!dst) return -1;

    if (rate == MIX_RATE && channels == 2) {
        memcpy(dst, src, dst_frames * 2u * sizeof(int16_t));
    } else {
        double ratio = (double)rate / (double)MIX_RATE;
        for (size_t i = 0; i < dst_frames; i++) {
            double sp = (double)i * ratio;
            size_t idx = (size_t)sp;
            if (idx >= src_frames) idx = src_frames - 1u;
            int16_t l, r;
            if (channels == 1) {
                l = r = src[idx];
            } else {
                l = src[idx * (size_t)channels];
                r = src[idx * (size_t)channels + 1u];
            }
            dst[i * 2u]      = l;
            dst[i * 2u + 1u] = r;
        }
    }
    *out_pcm = dst;
    *out_frames = dst_frames;
    return 0;
}

/* Zero-copy ownership transfer when caller already owns a stereo 44100 Hz heap buffer. */
static int resample_to_stereo_44100_take(int16_t **src_owned, size_t src_frames, size_t src_cap_samples,
                                         int channels, int rate,
                                         int16_t **out_pcm, size_t *out_frames) {
    if (!src_owned || !*src_owned) return -1;
    if (rate == MIX_RATE && channels == 2 && src_frames > 0 && src_frames <= AI6_AUDIO_MAX_FRAMES) {
        int16_t *buf = *src_owned;
        *src_owned = NULL;
        /* Trim significant overallocation (e.g., OGG streams without ov_pcm_total) in-place if possible */
        size_t used_samples = src_frames * 2u;
        if (src_cap_samples > used_samples + 65536u) {
            int16_t *shrunk = (int16_t *)realloc(buf, used_samples * sizeof(int16_t));
            if (shrunk) buf = shrunk;
        }
        *out_pcm = buf;
        *out_frames = src_frames;
        return 0;
    }
    int rc = resample_to_stereo_44100(*src_owned, src_frames, channels, rate, out_pcm, out_frames);
    free(*src_owned);
    *src_owned = NULL;
    return rc;
}

static const int16_t k_ima_step[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
    253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
    1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
    3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
    11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static const int8_t k_ima_index[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};

static int16_t ima_decode_nibble(uint8_t nib, int *pred, int *idx) {
    int step = k_ima_step[*idx];
    int diff = step >> 3;
    if (nib & 1u) diff += step >> 2;
    if (nib & 2u) diff += step >> 1;
    if (nib & 4u) diff += step;
    if (nib & 8u) *pred -= diff;
    else *pred += diff;
    if (*pred > 32767) *pred = 32767;
    else if (*pred < -32768) *pred = -32768;
    *idx += k_ima_index[nib & 15u];
    if (*idx < 0) *idx = 0;
    else if (*idx > 88) *idx = 88;
    return (int16_t)*pred;
}

static int decode_wav_ima_adpcm(const uint8_t *pcm_data, size_t pcm_bytes,
                                int ch, int rate, int block_align,
                                int16_t **out_pcm, size_t *out_frames) {
    if ((ch != 1 && ch != 2) || block_align < 4 * ch) return -1;
    size_t num_blocks = (pcm_bytes + (size_t)block_align - 1u) / (size_t)block_align;
    size_t max_frames_per_blk = 1u + ((size_t)(block_align - 4 * ch) * 2u) / (size_t)ch;
    uint64_t cap_frames = (uint64_t)num_blocks * (uint64_t)max_frames_per_blk;
    if (cap_frames == 0) return -1;
    if (cap_frames > AI6_AUDIO_MAX_FRAMES) cap_frames = AI6_AUDIO_MAX_FRAMES;

    int16_t *tmp = (int16_t *)malloc((size_t)cap_frames * (size_t)ch * sizeof(int16_t));
    if (!tmp) return -1;
    size_t frames_out = 0;

    for (size_t off = 0; off < pcm_bytes && frames_out < (size_t)cap_frames; off += (size_t)block_align) {
        size_t blen = pcm_bytes - off;
        if (blen > (size_t)block_align) blen = (size_t)block_align;
        if (blen < (size_t)(4 * ch)) break;
        const uint8_t *blk = pcm_data + off;

        int pred[2] = { 0, 0 };
        int idx[2]  = { 0, 0 };
        for (int c = 0; c < ch; c++) {
            pred[c] = (int16_t)le16(blk + (size_t)c * 4u);
            idx[c]  = (int)blk[(size_t)c * 4u + 2u];
            if (idx[c] < 0) idx[c] = 0;
            else if (idx[c] > 88) idx[c] = 88;
            tmp[frames_out * (size_t)ch + (size_t)c] = (int16_t)pred[c];
        }
        frames_out++;

        size_t pos = (size_t)(4 * ch);
        if (ch == 1) {
            while (pos < blen && frames_out < (size_t)cap_frames) {
                uint8_t byte = blk[pos++];
                tmp[frames_out++] = ima_decode_nibble(byte & 0x0Fu, &pred[0], &idx[0]);
                if (frames_out < (size_t)cap_frames) {
                    tmp[frames_out++] = ima_decode_nibble((byte >> 4) & 0x0Fu, &pred[0], &idx[0]);
                }
            }
        } else {
            while (pos + 8u <= blen && frames_out < (size_t)cap_frames) {
                int16_t ls[8], rs[8];
                for (int k = 0; k < 4; k++) {
                    uint8_t b = blk[pos + (size_t)k];
                    ls[k * 2]     = ima_decode_nibble(b & 0x0Fu, &pred[0], &idx[0]);
                    ls[k * 2 + 1] = ima_decode_nibble((b >> 4) & 0x0Fu, &pred[0], &idx[0]);
                }
                for (int k = 0; k < 4; k++) {
                    uint8_t b = blk[pos + 4u + (size_t)k];
                    rs[k * 2]     = ima_decode_nibble(b & 0x0Fu, &pred[1], &idx[1]);
                    rs[k * 2 + 1] = ima_decode_nibble((b >> 4) & 0x0Fu, &pred[1], &idx[1]);
                }
                pos += 8u;
                for (int k = 0; k < 8 && frames_out < (size_t)cap_frames; k++) {
                    tmp[frames_out * 2u + 0u] = ls[k];
                    tmp[frames_out * 2u + 1u] = rs[k];
                    frames_out++;
                }
            }
        }
    }

    if (frames_out == 0) { free(tmp); return -1; }
    return resample_to_stereo_44100_take(&tmp, frames_out, (size_t)cap_frames * (size_t)ch, ch, rate, out_pcm, out_frames);
}

static const int k_ms_adapt[16] = {
    230, 230, 230, 230, 307, 409, 512, 614,
    768, 614, 512, 409, 307, 230, 230, 230
};

static int decode_wav_ms_adpcm(const uint8_t *pcm_data, size_t pcm_bytes,
                               const uint8_t *fmt_ptr, size_t fmt_len,
                               int ch, int rate, int block_align,
                               int16_t **out_pcm, size_t *out_frames) {
    if ((ch != 1 && ch != 2) || block_align < 7 * ch) return -1;

    int16_t coef1[32] = { 256, 512, 0, 192, 240, 460, 392 };
    int16_t coef2[32] = { 0, -256, 0, 64, 0, -208, -232 };
    int num_coef = 7;
    if (fmt_ptr && fmt_len >= 22u) {
        int nc = (int)le16(fmt_ptr + 20);
        if (nc > 0 && nc <= 32 && fmt_len >= 22u + (size_t)nc * 4u) {
            num_coef = nc;
            for (int i = 0; i < nc; i++) {
                coef1[i] = (int16_t)le16(fmt_ptr + 22u + (size_t)i * 4u);
                coef2[i] = (int16_t)le16(fmt_ptr + 22u + (size_t)i * 4u + 2u);
            }
        }
    }

    size_t num_blocks = (pcm_bytes + (size_t)block_align - 1u) / (size_t)block_align;
    size_t max_frames_per_blk = 2u + ((size_t)(block_align - 7 * ch) * 2u) / (size_t)ch;
    uint64_t cap_frames = (uint64_t)num_blocks * (uint64_t)max_frames_per_blk;
    if (cap_frames == 0) return -1;
    if (cap_frames > AI6_AUDIO_MAX_FRAMES) cap_frames = AI6_AUDIO_MAX_FRAMES;

    int16_t *tmp = (int16_t *)malloc((size_t)cap_frames * (size_t)ch * sizeof(int16_t));
    if (!tmp) return -1;
    size_t frames_out = 0;

    for (size_t off = 0; off < pcm_bytes && frames_out < (size_t)cap_frames; off += (size_t)block_align) {
        size_t blen = pcm_bytes - off;
        if (blen > (size_t)block_align) blen = (size_t)block_align;
        if (blen < (size_t)(7 * ch)) break;
        const uint8_t *blk = pcm_data + off;

        int bpred[2] = { 0, 0 };
        int delta[2] = { 16, 16 };
        int s1[2]    = { 0, 0 };
        int s2[2]    = { 0, 0 };
        for (int c = 0; c < ch; c++) {
            bpred[c] = blk[c];
            if (bpred[c] >= num_coef) bpred[c] = 0;
        }
        size_t hp = (size_t)ch;
        for (int c = 0; c < ch; c++, hp += 2u) {
            delta[c] = (int16_t)le16(blk + hp);
            if (delta[c] < 16) delta[c] = 16;
        }
        for (int c = 0; c < ch; c++, hp += 2u) s1[c]    = (int16_t)le16(blk + hp);
        for (int c = 0; c < ch; c++, hp += 2u) s2[c]    = (int16_t)le16(blk + hp);

        if (frames_out < (size_t)cap_frames) {
            for (int c = 0; c < ch; c++) tmp[frames_out * (size_t)ch + (size_t)c] = (int16_t)s2[c];
            frames_out++;
        }
        if (frames_out < (size_t)cap_frames) {
            for (int c = 0; c < ch; c++) tmp[frames_out * (size_t)ch + (size_t)c] = (int16_t)s1[c];
            frames_out++;
        }

        int cur_ch = 0;
        for (size_t pos = hp; pos < blen && frames_out < (size_t)cap_frames; pos++) {
            uint8_t byte = blk[pos];
            for (int half = 0; half < 2 && frames_out < (size_t)cap_frames; half++) {
                int nib = (half == 0) ? ((byte >> 4) & 0x0F) : (byte & 0x0F);
                int sn = (nib >= 8) ? (nib - 16) : nib;
                int c = cur_ch;
                int64_t pred64 = (((int64_t)s1[c] * (int64_t)coef1[bpred[c]] +
                                   (int64_t)s2[c] * (int64_t)coef2[bpred[c]]) / 256) +
                                 (int64_t)sn * (int64_t)delta[c];
                int pred = (pred64 > 32767) ? 32767 : (pred64 < -32768) ? -32768 : (int)pred64;
                s2[c] = s1[c];
                s1[c] = pred;
                int64_t next_delta = ((int64_t)delta[c] * (int64_t)k_ms_adapt[nib]) / 256;
                if (next_delta < 16) next_delta = 16;
                else if (next_delta > 0x7FFF) next_delta = 0x7FFF;
                delta[c] = (int)next_delta;

                tmp[frames_out * (size_t)ch + (size_t)c] = (int16_t)pred;
                if (++cur_ch >= ch) {
                    cur_ch = 0;
                    frames_out++;
                }
            }
        }
    }

    if (frames_out == 0) { free(tmp); return -1; }
    return resample_to_stereo_44100_take(&tmp, frames_out, (size_t)cap_frames * (size_t)ch, ch, rate, out_pcm, out_frames);
}

static int decode_wav(const uint8_t *data, size_t size, int16_t **out_pcm, size_t *out_frames) {
    if (!data || size < 44 || memcmp(data, "RIFF", 4) != 0 || memcmp(data + 8, "WAVE", 4) != 0) return -1;
    int fmt = 0, ch = 0, rate = 0, block_align = 0, bps = 0;
    const uint8_t *fmt_ptr = NULL;
    size_t fmt_len = 0;
    const uint8_t *pcm_data = NULL;
    size_t pcm_bytes = 0;
    size_t p = 12;
    while (p <= size && size - p >= 8u) {
        uint32_t csz = le32(data + p + 4);
        size_t avail = size - (p + 8u);
        size_t chunk_len = ((size_t)csz > avail) ? avail : (size_t)csz;
        if (memcmp(data + p, "fmt ", 4) == 0 && chunk_len >= 16u) {
            fmt_ptr     = data + p + 8;
            fmt_len     = chunk_len;
            fmt         = (int)le16(data + p + 8);
            ch          = (int)le16(data + p + 10);
            rate        = (int)le32(data + p + 12);
            block_align = (int)le16(data + p + 20);
            bps         = (int)le16(data + p + 22);
        } else if (memcmp(data + p, "data", 4) == 0) {
            pcm_data = data + p + 8;
            pcm_bytes = chunk_len;
        }
        size_t step = 8u + chunk_len + (chunk_len & 1u);
        if (step > size - p) break;
        p += step;
    }
    if (!pcm_data || pcm_bytes == 0 || pcm_bytes > AI6_AUDIO_MAX_PCM_BYTES ||
        ch < 1 || ch > AI6_AUDIO_MAX_CHANNELS ||
        rate < AI6_AUDIO_MIN_RATE || rate > AI6_AUDIO_MAX_RATE) {
        return -1;
    }
    if (fmt == 17) { /* IMA-ADPCM */
        return decode_wav_ima_adpcm(pcm_data, pcm_bytes, ch, rate, block_align, out_pcm, out_frames);
    }
    if (fmt == 2) { /* MS-ADPCM */
        return decode_wav_ms_adpcm(pcm_data, pcm_bytes, fmt_ptr, fmt_len, ch, rate, block_align, out_pcm, out_frames);
    }
    if (fmt != 1) return -1;

    if (bps == 16) {
        size_t frames = pcm_bytes / (size_t)(ch * 2);
        if (frames == 0 || frames > AI6_AUDIO_MAX_FRAMES) return -1;
        if (((uintptr_t)pcm_data & 1u) != 0) {
            size_t copy_bytes = frames * (size_t)ch * 2u;
            int16_t *aligned = (int16_t *)malloc(copy_bytes);
            if (!aligned) return -1;
            memcpy(aligned, pcm_data, copy_bytes);
            return resample_to_stereo_44100_take(&aligned, frames, frames * (size_t)ch, ch, rate, out_pcm, out_frames);
        }
        return resample_to_stereo_44100((const int16_t *)pcm_data, frames, ch, rate, out_pcm, out_frames);
    } else if (bps == 24) {
        size_t frames = pcm_bytes / (size_t)(ch * 3);
        if (frames == 0 || frames > AI6_AUDIO_MAX_FRAMES) return -1;
        size_t samples = frames * (size_t)ch;
        int16_t *tmp = (int16_t *)malloc(samples * sizeof(int16_t));
        if (!tmp) return -1;
        for (size_t i = 0; i < samples; i++) {
            const uint8_t *sp = pcm_data + i * 3u;
            tmp[i] = (int16_t)((uint16_t)sp[1] | ((uint16_t)sp[2] << 8));
        }
        return resample_to_stereo_44100_take(&tmp, frames, samples, ch, rate, out_pcm, out_frames);
    } else if (bps == 8) {
        size_t frames = pcm_bytes / (size_t)ch;
        if (frames == 0 || frames > AI6_AUDIO_MAX_FRAMES) return -1;
        size_t samples = frames * (size_t)ch;
        int16_t *tmp = (int16_t *)malloc(samples * sizeof(int16_t));
        if (!tmp) return -1;
        for (size_t i = 0; i < samples; i++) tmp[i] = (int16_t)(((int)pcm_data[i] - 128) << 8);
        return resample_to_stereo_44100_take(&tmp, frames, samples, ch, rate, out_pcm, out_frames);
    }
    return -1;
}

int ai6_audio_decode_wav(const uint8_t *data, size_t size, int16_t **out_pcm, size_t *out_frames) {
    return decode_wav(data, size, out_pcm, out_frames);
}

typedef struct { const uint8_t *buf; size_t size; size_t pos; } MemOgg;

static size_t ogg_read(void *ptr, size_t sz, size_t nm, void *ds) {
    MemOgg *m = (MemOgg *)ds;
    if (sz == 0 || nm == 0 || m->pos >= m->size) return 0;
    size_t want = sz * nm;
    size_t avail = m->size - m->pos;
    if (want > avail) want = avail;
    memcpy(ptr, m->buf + m->pos, want);
    m->pos += want;
    return want / sz;
}
static int ogg_seek(void *ds, ogg_int64_t off, int whence) {
    MemOgg *m = (MemOgg *)ds;
    int64_t base = (whence == SEEK_SET) ? 0 : (whence == SEEK_CUR) ? (int64_t)m->pos : (int64_t)m->size;
    int64_t np = base + off;
    if (np < 0 || (uint64_t)np > (uint64_t)m->size) return -1;
    m->pos = (size_t)np;
    return 0;
}
static long ogg_tell(void *ds) { return (long)((MemOgg *)ds)->pos; }

static int decode_ogg(const uint8_t *data, size_t size, int16_t **out_pcm, size_t *out_frames) {
    if (!data || size < 16) return -1;
    MemOgg mem = { data, size, 0 };
    ov_callbacks cbs = { ogg_read, ogg_seek, NULL, ogg_tell };
    OggVorbis_File vf;
    if (ov_open_callbacks(&mem, &vf, NULL, 0, cbs) != 0) return -1;
    vorbis_info *vi = ov_info(&vf, -1);
    if (!vi || vi->channels < 1 || vi->channels > AI6_AUDIO_MAX_CHANNELS ||
        vi->rate < AI6_AUDIO_MIN_RATE || vi->rate > AI6_AUDIO_MAX_RATE) {
        ov_clear(&vf);
        return -1;
    }
    int ch = vi->channels;
    int rate = (int)vi->rate;
    size_t max_samples = (size_t)AI6_AUDIO_MAX_FRAMES * (size_t)ch;

    ogg_int64_t total = ov_pcm_total(&vf, -1);
    size_t cap = 65536u;
    if (total > 0 && (uint64_t)total <= (uint64_t)AI6_AUDIO_MAX_FRAMES) {
        cap = (size_t)total * (size_t)ch;
        if (cap < 4096u) cap = 4096u;
    }
    int16_t *pcm = (int16_t *)malloc(cap * sizeof(int16_t));
    if (!pcm) { ov_clear(&vf); return -1; }

    size_t got_samples = 0;
    int section = 0;
    int holes = 0;
    char tmp[8192];
    for (;;) {
        long n = ov_read(&vf, tmp, sizeof(tmp), 0, 2, 1, &section);
        if (n == OV_HOLE) {
            if (++holes > 64) break;
            continue;
        }
        if (n <= 0) break;
        size_t s = (size_t)n / 2u;
        if (s > max_samples - got_samples) {
            s = max_samples - got_samples;
        }
        if (s == 0) break;
        if (got_samples + s > cap) {
            size_t new_cap = (got_samples + s) * 2u;
            if (new_cap < got_samples + s || new_cap > max_samples) new_cap = max_samples;
            int16_t *np = (int16_t *)realloc(pcm, new_cap * sizeof(int16_t));
            if (!np) { free(pcm); ov_clear(&vf); return -1; }
            pcm = np;
            cap = new_cap;
        }
        memcpy(pcm + got_samples, tmp, s * 2u);
        got_samples += s;
        if (got_samples >= max_samples) break;
    }
    ov_clear(&vf);
    if (got_samples < (size_t)ch) { free(pcm); return -1; }
    return resample_to_stereo_44100_take(&pcm, got_samples / (size_t)ch, cap, ch, rate, out_pcm, out_frames);
}

static AudioPcmBuf *pcm_buf_create_take(int16_t *pcm, size_t frames) {
    if (!pcm || frames == 0) {
        free(pcm);
        return NULL;
    }
    AudioPcmBuf *b = (AudioPcmBuf *)malloc(sizeof(AudioPcmBuf));
    if (!b) {
        free(pcm);
        return NULL;
    }
    atomic_init(&b->refcnt, 1);
    b->pcm = pcm;
    b->frames = frames;
    b->bytes = frames * 2u * sizeof(int16_t);
    return b;
}

static AudioPcmBuf *pcm_buf_retain(AudioPcmBuf *b) {
    if (b) {
        atomic_fetch_add_explicit(&b->refcnt, 1, memory_order_relaxed);
    }
    return b;
}

static void pcm_buf_release(AudioPcmBuf *b) {
    if (!b) return;
    if (atomic_fetch_sub_explicit(&b->refcnt, 1, memory_order_acq_rel) == 1) {
        free(b->pcm);
        free(b);
    }
}

static void mix_channel(AudioChannel *ch, float gain, float *accum, size_t frames) {
    if (!atomic_load(&ch->playing) || !ch->buf || !ch->buf->pcm || ch->buf->frames == 0) return;
    const int16_t *pcm = ch->buf->pcm;
    size_t total_frames = ch->buf->frames;
    for (size_t i = 0; i < frames; i++) {
        if (ch->fade_step != 0.0f) {
            ch->fade_vol += ch->fade_step;
            if (ch->fade_step < 0.0f && ch->fade_vol <= 0.0f) {
                ch->fade_vol = 0.0f;
                ch->fade_step = 0.0f;
                atomic_store(&ch->playing, 0);
                break;
            } else if (ch->fade_step > 0.0f && ch->fade_vol >= 1.0f) {
                ch->fade_vol = 1.0f;
                ch->fade_step = 0.0f;
            }
        }
        if (ch->pos >= total_frames) {
            if (ch->loop) ch->pos = 0;
            else { atomic_store(&ch->playing, 0); break; }
        }
        float g = gain * ch->fade_vol;
        if (g > 0.0f) {
            accum[i * 2u]      += (float)pcm[ch->pos * 2u]      * g;
            accum[i * 2u + 1u] += (float)pcm[ch->pos * 2u + 1u] * g;
        }
        ch->pos++;
    }
}

static _Atomic int g_ai6_user_permille[4] = { 1000, 1000, 1000, 1000 };
static _Atomic int g_ai6_user_muted[4] = { 0, 0, 0, 0 };

static inline float ai6_user_bus_gain(int bus) {
    if (bus < 0 || bus >= 4) return 1.0f;
    if (atomic_load_explicit(&g_ai6_user_muted[bus], memory_order_relaxed)) return 0.0f;
    int pm = atomic_load_explicit(&g_ai6_user_permille[bus], memory_order_relaxed);
    if (pm <= 0) return 0.0f;
    if (pm >= 1000) return 1.0f;
    return (float)pm * 0.001f;
}

void ai6_audio_set_user_bus(int bus, float linear_gain, int muted) {
    if (bus < 0 || bus >= 4) return;
    if (linear_gain < 0.0f) linear_gain = 0.0f;
    if (linear_gain > 1.0f) linear_gain = 1.0f;
    int pm = (int)(linear_gain * 1000.0f + 0.5f);
    atomic_store_explicit(&g_ai6_user_permille[bus], pm, memory_order_relaxed);
    atomic_store_explicit(&g_ai6_user_muted[bus], muted ? 1 : 0, memory_order_relaxed);
}

void ai6_audio_get_user_bus(int bus, float *gain_out, int *muted_out) {
    if (bus < 0 || bus >= 4) {
        if (gain_out) *gain_out = 1.0f;
        if (muted_out) *muted_out = 0;
        return;
    }
    if (gain_out) *gain_out = (float)atomic_load_explicit(&g_ai6_user_permille[bus], memory_order_relaxed) * 0.001f;
    if (muted_out) *muted_out = atomic_load_explicit(&g_ai6_user_muted[bus], memory_order_relaxed) ? 1 : 0;
}

static void audio_callback(void *userdata, Uint8 *stream, int len) {
    Ai6Audio *a = (Ai6Audio *)userdata;
    if (!a || !stream || len <= 0) return;
    int16_t *out = (int16_t *)stream;
    size_t total_frames = (size_t)len / 4u;
    size_t done = 0;

    while (done < total_frames) {
        size_t chunk = total_frames - done;
        if (chunk > AI6_AUDIO_MIX_CHUNK) chunk = AI6_AUDIO_MIX_CHUNK;
        float *accum = a->mix_buf;
        memset(accum, 0, chunk * 2u * sizeof(float));

        /* Always advance channels even when muted (gain = 0.0f) so Auto Mode & wait loops finish */
        float u_master = ai6_user_bus_gain(0);
        float bgm_gain = (a->bgm_on ? a->bgm_vol : 0.0f) * u_master * ai6_user_bus_gain(1);
        float se_gain = (a->se_on ? a->se_vol : 0.0f) * u_master * ai6_user_bus_gain(2);
        float voice_gain = (a->voice_on ? a->voice_vol : 0.0f) * u_master * ai6_user_bus_gain(3);
        mix_channel(&a->bgm, bgm_gain, accum, chunk);
        for (int i = 0; i < AI6_SE_CHANNELS; i++) mix_channel(&a->se[i], se_gain, accum, chunk);
        mix_channel(&a->voice, voice_gain, accum, chunk);

        int16_t *dst = out + done * 2u;
        for (size_t i = 0; i < chunk * 2u; i++) {
            float v = accum[i];
            if (v > 32767.0f) v = 32767.0f;
            else if (v < -32768.0f) v = -32768.0f;
            dst[i] = (int16_t)v;
        }
        done += chunk;
    }
}

static SDL_AudioDeviceID lock_audio(Ai6Audio *a) {
    SDL_AudioDeviceID dev = atomic_load(&a->dev);
    if (dev) SDL_LockAudioDevice(dev);
    return dev;
}
static void unlock_audio(SDL_AudioDeviceID dev) {
    if (dev) SDL_UnlockAudioDevice(dev);
}

/* Takes ownership of caller's reference to buf. Releases any previous buffer outside audio lock. */
static void chan_set(Ai6Audio *a, AudioChannel *ch, AudioPcmBuf *buf, int loop) {
    if (atomic_load(&a->dev) == 0) {
        AudioPcmBuf *old = ch->buf;
        ch->buf = NULL;
        ch->pos = 0;
        ch->loop = 0;
        atomic_store(&ch->playing, 0);
        pcm_buf_release(buf);
        pcm_buf_release(old);
        return;
    }
    SDL_AudioDeviceID dev = lock_audio(a);
    AudioPcmBuf *old = ch->buf;
    ch->buf = buf;
    ch->pos = 0;
    ch->loop = loop;
    atomic_store(&ch->playing, (buf && buf->pcm && buf->frames > 0) ? 1 : 0);
    ch->fade_vol = 1.0f;
    ch->fade_step = 0.0f;
    unlock_audio(dev);
    /* Release outside audio mutex so real-time callback thread is never blocked on munmap/free */
    pcm_buf_release(old);
}

static void chan_stop(Ai6Audio *a, AudioChannel *ch) {
    AudioPcmBuf *old = NULL;
    SDL_AudioDeviceID dev = lock_audio(a);
    atomic_store(&ch->playing, 0);
    ch->fade_step = 0.0f;
    old = ch->buf;
    ch->buf = NULL;
    ch->pos = 0;
    ch->loop = 0;
    unlock_audio(dev);
    pcm_buf_release(old);
}

void ai6_audio_reap_stopped(Ai6Audio *a) {
    if (!a) return;
    AudioPcmBuf *to_release[AI6_SE_CHANNELS + 2];
    int n = 0;
    SDL_AudioDeviceID dev = lock_audio(a);
    if (!atomic_load(&a->bgm.playing) && a->bgm.buf) {
        to_release[n++] = a->bgm.buf;
        a->bgm.buf = NULL;
        a->bgm.pos = 0;
    }
    for (int i = 0; i < AI6_SE_CHANNELS; i++) {
        if (!atomic_load(&a->se[i].playing) && a->se[i].buf) {
            to_release[n++] = a->se[i].buf;
            a->se[i].buf = NULL;
            a->se[i].pos = 0;
        }
    }
    if (!atomic_load(&a->voice.playing) && a->voice.buf) {
        to_release[n++] = a->voice.buf;
        a->voice.buf = NULL;
        a->voice.pos = 0;
    }
    unlock_audio(dev);
    for (int i = 0; i < n; i++) pcm_buf_release(to_release[i]);
}

static void chan_fade(Ai6Audio *a, AudioChannel *ch, int frames_60hz) {
    if (frames_60hz <= 0) { chan_stop(a, ch); return; }
    float dur_samples = ((float)frames_60hz / 60.0f) * (float)MIX_RATE;
    SDL_AudioDeviceID dev = lock_audio(a);
    if (atomic_load(&ch->playing)) ch->fade_step = -ch->fade_vol / (dur_samples > 1.0f ? dur_samples : 1.0f);
    unlock_audio(dev);
}

static void chan_fade_in(Ai6Audio *a, AudioChannel *ch, int frames_60hz) {
    SDL_AudioDeviceID dev = lock_audio(a);
    if (atomic_load(&ch->playing)) {
        if (frames_60hz <= 0) {
            ch->fade_vol = 1.0f;
            ch->fade_step = 0.0f;
        } else {
            float dur_samples = ((float)frames_60hz / 60.0f) * (float)MIX_RATE;
            ch->fade_vol = 0.0f;
            ch->fade_step = 1.0f / (dur_samples > 1.0f ? dur_samples : 1.0f);
        }
    }
    unlock_audio(dev);
}

static void dev_lock(Ai6Audio *a) {
#ifndef _WIN32
    pthread_mutex_lock(&a->dev_mtx);
#else
    (void)a;
#endif
}

static void dev_unlock(Ai6Audio *a) {
#ifndef _WIN32
    pthread_mutex_unlock(&a->dev_mtx);
#else
    (void)a;
#endif
}

static void open_audio_device_locked(Ai6Audio *a) {
    if (!a || a->headless) return;
    if (atomic_load(&a->dev) != 0) return;
    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
            return;
        }
    }
    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = MIX_RATE;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    want.callback = audio_callback;
    want.userdata = a;
    SDL_AudioDeviceID dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (dev != 0) {
        atomic_store(&a->dev, dev);
        SDL_PauseAudioDevice(dev, atomic_load(&a->paused) ? 1 : 0);
    }
}

Ai6Audio *ai6_audio_create(int headless) {
    Ai6Audio *a = (Ai6Audio *)calloc(1, sizeof(Ai6Audio));
    if (!a) return NULL;
#ifndef _WIN32
    pthread_mutex_init(&a->dev_mtx, NULL);
#endif
    a->headless = headless;
    a->bgm_vol = 0.85f;
    a->se_vol = 0.90f;
    a->voice_vol = 0.95f;
    a->bgm_on = a->se_on = a->voice_on = 1;
    atomic_store(&a->dev, 0);
    atomic_store(&a->paused, 0);

    if (!headless && SDL_WasInit(SDL_INIT_AUDIO)) {
        dev_lock(a);
        open_audio_device_locked(a);
        dev_unlock(a);
    }
    return a;
}

static int eq_ci_audio(const char *a, const char *b) {
    while (*a && *b) {
        int ca = (unsigned char)*a++;
        int cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
        if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
        if (ca != cb) return 0;
    }
    return *a == *b;
}

static void se_cache_clear(Ai6Audio *a) {
    if (!a) return;
    for (int i = 0; i < AI6_SE_CACHE_MAX_ENTRIES; i++) {
        pcm_buf_release(a->se_cache[i].buf);
        memset(&a->se_cache[i], 0, sizeof(a->se_cache[i]));
    }
    a->se_cache_bytes = 0;
    a->se_cache_clock = 0;
}

static AudioPcmBuf *se_cache_get(Ai6Audio *a, const char *name) {
    for (int i = 0; i < AI6_SE_CACHE_MAX_ENTRIES; i++) {
        SeCacheEntry *e = &a->se_cache[i];
        if (!e->buf) continue;
        if (eq_ci_audio(e->name, name)) {
            e->last_use = ++a->se_cache_clock;
            return pcm_buf_retain(e->buf);
        }
    }
    return NULL;
}

static void se_cache_put(Ai6Audio *a, const char *name, AudioPcmBuf *buf) {
    if (!a || !name || !buf || !buf->pcm || buf->frames == 0) return;
    size_t nlen = strlen(name);
    if (nlen == 0 || nlen >= sizeof(a->se_cache[0].name)) return;
    size_t bytes = buf->bytes;
    if (bytes > AI6_SE_CACHE_MAX_CLIP_BYTES) return;

    /* Avoid duplicate entries */
    for (int i = 0; i < AI6_SE_CACHE_MAX_ENTRIES; i++) {
        if (a->se_cache[i].buf && eq_ci_audio(a->se_cache[i].name, name)) {
            a->se_cache[i].last_use = ++a->se_cache_clock;
            return;
        }
    }

    /* Evict LRU entries until total size fits within budget and a free slot exists */
    for (;;) {
        int free_idx = -1;
        int lru_idx = -1;
        uint64_t lru_clock = UINT64_MAX;
        for (int i = 0; i < AI6_SE_CACHE_MAX_ENTRIES; i++) {
            if (!a->se_cache[i].buf) {
                if (free_idx < 0) free_idx = i;
            } else if (a->se_cache[i].last_use < lru_clock) {
                lru_clock = a->se_cache[i].last_use;
                lru_idx = i;
            }
        }
        if (free_idx >= 0 && a->se_cache_bytes + bytes <= AI6_SE_CACHE_MAX_TOTAL_BYTES) {
            SeCacheEntry *e = &a->se_cache[free_idx];
            memcpy(e->name, name, nlen + 1u);
            e->buf = pcm_buf_retain(buf);
            e->last_use = ++a->se_cache_clock;
            a->se_cache_bytes += bytes;
            return;
        }
        if (lru_idx < 0) {
            return;
        }
        a->se_cache_bytes -= a->se_cache[lru_idx].buf->bytes;
        pcm_buf_release(a->se_cache[lru_idx].buf);
        memset(&a->se_cache[lru_idx], 0, sizeof(a->se_cache[lru_idx]));
    }
}

void ai6_audio_destroy(Ai6Audio *a) {
    if (!a) return;
    dev_lock(a);
    SDL_AudioDeviceID dev = atomic_exchange(&a->dev, 0);
    if (dev) {
        SDL_PauseAudioDevice(dev, 1);
        SDL_CloseAudioDevice(dev);
    }
    dev_unlock(a);
    se_cache_clear(a);
    pcm_buf_release(a->bgm.buf);
    for (int i = 0; i < AI6_SE_CHANNELS; i++) pcm_buf_release(a->se[i].buf);
    pcm_buf_release(a->voice.buf);
#ifndef _WIN32
    pthread_mutex_destroy(&a->dev_mtx);
#endif
    free(a);
}

void ai6_audio_set_archives(Ai6Audio *a, Ai6Archive *music, Ai6Archive *effect, Ai6Archive *voice) {
    if (!a) return;
    se_cache_clear(a);
    a->music_arc = music;
    a->effect_arc = effect;
    a->voice_arc = voice;
}

void ai6_audio_set_extra_archives(Ai6Audio *a, Ai6Archive *patch_arcs, int patch_count,
                                  Ai6Archive *extra_arcs, int extra_count) {
    if (!a) return;
    se_cache_clear(a);
    a->patch_arcs = patch_arcs;
    a->patch_arc_count = patch_count > 0 ? patch_count : 0;
    a->extra_arcs = extra_arcs;
    a->extra_arc_count = extra_count > 0 ? extra_count : 0;
}

void ai6_audio_set_zip_overlay(Ai6Audio *a, Ai6ZipOverlay *zip) {
    if (!a) return;
    se_cache_clear(a);
    a->zip_overlay = zip;
}

void ai6_audio_set_volumes(Ai6Audio *a, int bgm_vol, int se_vol, int voice_vol) {
    if (!a) return;
    SDL_AudioDeviceID dev = lock_audio(a);
    a->bgm_vol   = (bgm_vol < 0 ? 0 : bgm_vol > 127 ? 127 : bgm_vol) / 127.0f;
    a->se_vol    = (se_vol < 0 ? 0 : se_vol > 127 ? 127 : se_vol) / 127.0f;
    a->voice_vol = (voice_vol < 0 ? 0 : voice_vol > 127 ? 127 : voice_vol) / 127.0f;
    unlock_audio(dev);
}

void ai6_audio_set_enables(Ai6Audio *a, int bgm_on, int se_on, int voice_on) {
    if (!a) return;
    SDL_AudioDeviceID dev = lock_audio(a);
    a->bgm_on = bgm_on ? 1 : 0;
    a->se_on = se_on ? 1 : 0;
    a->voice_on = voice_on ? 1 : 0;
    unlock_audio(dev);
}

static int read_audio_single(Ai6Audio *a, Ai6Archive *primary, const char *name,
                             uint8_t **raw, size_t *sz) {
    /* Priority: loose files -> ZIP overlay -> patch_arcs -> primary arc -> extra_arcs */
    if (primary && primary->dir[0]) {
        if (ai6_arc_read_loose(primary->dir, primary->stem, name, raw, sz) == 0) return 0;
    }
    if (a->zip_overlay && a->zip_overlay->fp) {
        if (ai6_zip_read_name(a->zip_overlay, name, raw, sz) == 0) return 0;
    }
    for (int i = 0; i < a->patch_arc_count; i++) {
        int idx = ai6_arc_find(&a->patch_arcs[i], name);
        if (idx >= 0 && ai6_arc_read_index(&a->patch_arcs[i], (uint32_t)idx, raw, sz) == 0) return 0;
    }
    if (primary && primary->fp) {
        int idx = ai6_arc_find(primary, name);
        if (idx >= 0 && ai6_arc_read_index(primary, (uint32_t)idx, raw, sz) == 0) return 0;
    }
    for (int i = 0; i < a->extra_arc_count; i++) {
        int idx = ai6_arc_find(&a->extra_arcs[i], name);
        if (idx >= 0 && ai6_arc_read_index(&a->extra_arcs[i], (uint32_t)idx, raw, sz) == 0) return 0;
    }
    return -1;
}

static int read_audio_with_fallback(Ai6Audio *a, Ai6Archive *arc, const char *name,
                                    uint8_t **raw, size_t *sz) {
    if (read_audio_single(a, arc, name, raw, sz) == 0) return 0;

    /* Try .ogg / .wav extension fallback */
    const char *dot = strrchr(name, '.');
    const char *slash = strrchr(name, '/');
    const char *bslash = strrchr(name, '\\');
    if (dot && ((slash && dot < slash) || (bslash && dot < bslash))) dot = NULL;

    size_t stem_len = dot ? (size_t)(dot - name) : strlen(name);
    char alt[256];
    if (stem_len > sizeof(alt) - 5u) stem_len = sizeof(alt) - 5u;
    memcpy(alt, name, stem_len);

    memcpy(alt + stem_len, ".ogg", 5u);
    if (read_audio_single(a, arc, alt, raw, sz) == 0) return 0;

    memcpy(alt + stem_len, ".wav", 5u);
    if (read_audio_single(a, arc, alt, raw, sz) == 0) return 0;

    return -1;
}

static int play_from_arc(Ai6Audio *a, Ai6Archive *arc, AudioChannel *ch, const char *name, int loop, int use_se_cache) {
    if (!a || !arc || !name || !name[0]) return -1;
    if (atomic_load(&a->dev) == 0) {
        chan_set(a, ch, NULL, 0);
        return 0;
    }
    if (use_se_cache) {
        AudioPcmBuf *cached = se_cache_get(a, name);
        if (cached) {
            chan_set(a, ch, cached, loop);
            return 0;
        }
    }
    /* Release old channel PCM before loading/decoding large WAV/OGG to prevent 2-3x RAM spikes */
    chan_stop(a, ch);
    uint8_t *raw = NULL;
    size_t sz = 0;
    if (read_audio_with_fallback(a, arc, name, &raw, &sz) != 0) return -1;
    int16_t *pcm = NULL;
    size_t frames = 0;
    int rc = -1;
    if (sz >= 4 && memcmp(raw, "RIFF", 4) == 0) rc = decode_wav(raw, sz, &pcm, &frames);
    else if (sz >= 4 && memcmp(raw, "OggS", 4) == 0) rc = decode_ogg(raw, sz, &pcm, &frames);
    free(raw);
    if (rc != 0) return -1;
    AudioPcmBuf *buf = pcm_buf_create_take(pcm, frames);
    if (!buf) return -1;
    if (use_se_cache) {
        se_cache_put(a, name, buf);
    }
    chan_set(a, ch, buf, loop);
    return 0;
}

int  ai6_audio_bgm_play(Ai6Audio *a, const char *name, int loop) {
    return a ? play_from_arc(a, a->music_arc, &a->bgm, name, loop, 0) : -1;
}
void ai6_audio_bgm_stop(Ai6Audio *a) { if (a) chan_stop(a, &a->bgm); }
void ai6_audio_bgm_fade(Ai6Audio *a, int frames) { if (a) chan_fade(a, &a->bgm, frames); }
void ai6_audio_bgm_fade_in(Ai6Audio *a, int frames) { if (a) chan_fade_in(a, &a->bgm, frames); }
int  ai6_audio_bgm_playing(Ai6Audio *a) { return a ? atomic_load(&a->bgm.playing) : 0; }

int  ai6_audio_se_play(Ai6Audio *a, int ch, const char *name, int loop) {
    if (!a || ch >= AI6_SE_CHANNELS) return -1;
    if (ch < 0) {
        /* Auto-pick first idle SE slot (skipping ch 2 used for movie audio when possible) */
        int picked = -1;
        for (int i = 0; i < AI6_SE_CHANNELS; i++) {
            if (i == 2) continue;
            if (!atomic_load(&a->se[i].playing)) { picked = i; break; }
        }
        if (picked < 0) {
            if (!atomic_load(&a->se[2].playing)) picked = 2;
            else {
                picked = a->se_rr % AI6_SE_CHANNELS;
                a->se_rr = (a->se_rr + 1) % AI6_SE_CHANNELS;
            }
        }
        ch = picked;
    }
    return play_from_arc(a, a->effect_arc, &a->se[ch], name, loop, 1);
}
void ai6_audio_se_stop(Ai6Audio *a, int ch) {
    if (a && ch >= 0 && ch < AI6_SE_CHANNELS) chan_stop(a, &a->se[ch]);
}
void ai6_audio_se_fade(Ai6Audio *a, int ch, int frames) {
    if (a && ch >= 0 && ch < AI6_SE_CHANNELS) chan_fade(a, &a->se[ch], frames);
}
void ai6_audio_se_fade_in(Ai6Audio *a, int ch, int frames) {
    if (a && ch >= 0 && ch < AI6_SE_CHANNELS) chan_fade_in(a, &a->se[ch], frames);
}
int  ai6_audio_se_playing(Ai6Audio *a, int ch) {
    return (a && ch >= 0 && ch < AI6_SE_CHANNELS) ? atomic_load(&a->se[ch].playing) : 0;
}

int  ai6_audio_voice_play(Ai6Audio *a, const char *name) {
    if (!a || !a->voice_arc || !name || !name[0]) return -1;
    return play_from_arc(a, a->voice_arc, &a->voice, name, 0, 0);
}
void ai6_audio_voice_stop(Ai6Audio *a) { if (a) chan_stop(a, &a->voice); }
void ai6_audio_voice_fade(Ai6Audio *a, int frames) { if (a) chan_fade(a, &a->voice, frames); }
void ai6_audio_voice_fade_in(Ai6Audio *a, int frames) { if (a) chan_fade_in(a, &a->voice, frames); }
int  ai6_audio_voice_playing(Ai6Audio *a) { return a ? atomic_load(&a->voice.playing) : 0; }

void ai6_audio_set_paused(Ai6Audio *a, int paused) {
    if (!a) return;
    int p = paused ? 1 : 0;
    dev_lock(a);
    atomic_store(&a->paused, p);
    SDL_AudioDeviceID dev = atomic_load(&a->dev);
    if (dev != 0) SDL_PauseAudioDevice(dev, p);
    dev_unlock(a);
}

void ai6_audio_pause_all(Ai6Audio *a, int paused) {
    ai6_audio_set_paused(a, paused);
}

void ai6_audio_retry_device(Ai6Audio *a) {
    if (!a || a->headless) return;
    dev_lock(a);
    SDL_AudioDeviceID dev = atomic_load(&a->dev);
    if (dev != 0) {
        if (SDL_GetAudioDeviceStatus(dev) == SDL_AUDIO_STOPPED) {
            atomic_store(&a->dev, 0);
            SDL_CloseAudioDevice(dev);
            open_audio_device_locked(a);
        } else {
            SDL_PauseAudioDevice(dev, atomic_load(&a->paused) ? 1 : 0);
        }
        dev_unlock(a);
        return;
    }
    open_audio_device_locked(a);
    dev_unlock(a);
}
