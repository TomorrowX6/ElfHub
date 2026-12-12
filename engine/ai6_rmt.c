#include "ai6_rmt.h"
#include "ai6_lzss.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static uint16_t le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t le32u(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int32_t le32s(const uint8_t *p) {
    return (int32_t)le32u(p);
}

static uint32_t be32u(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int valid_image_dims(int w, int h) {
    if (w <= 0 || h <= 0 || w > AI6_IMAGE_MAX_DIM || h > AI6_IMAGE_MAX_DIM) return 0;
    return ((uint64_t)w * (uint64_t)h <= (uint64_t)AI6_IMAGE_MAX_PIXELS);
}

static inline unsigned div255_u(unsigned x) {
    x += 128u;
    return (x + (x >> 8)) >> 8;
}

static inline void blend_pixel_over(uint8_t *dp, uint8_t sb, uint8_t sg, uint8_t sr, unsigned a) {
    if (a == 0u) return;
    if (a >= 255u) {
        dp[0] = sb; dp[1] = sg; dp[2] = sr; dp[3] = 255;
        return;
    }
    unsigned dst_a = dp[3];
    unsigned inv = 255u - a;
    if (dst_a == 255u) {
        dp[0] = (uint8_t)div255_u(sb * a + dp[0] * inv);
        dp[1] = (uint8_t)div255_u(sg * a + dp[1] * inv);
        dp[2] = (uint8_t)div255_u(sr * a + dp[2] * inv);
        return;
    }
    unsigned dst_w = div255_u(dst_a * inv);
    unsigned out_a = a + dst_w;
    if (out_a == 0u) {
        dp[0] = dp[1] = dp[2] = dp[3] = 0;
    } else {
        dp[0] = (uint8_t)((sb * a + dp[0] * dst_w + out_a / 2u) / out_a);
        dp[1] = (uint8_t)((sg * a + dp[1] * dst_w + out_a / 2u) / out_a);
        dp[2] = (uint8_t)((sr * a + dp[2] * dst_w + out_a / 2u) / out_a);
        dp[3] = (uint8_t)out_a;
    }
}

void ai6_image_free(Ai6Image *img) {
    if (!img) return;
    free(img->bgra);
    memset(img, 0, sizeof(*img));
}

int ai6_image_alloc(Ai6Image *img, int w, int h) {
    if (!img) return -1;
    ai6_image_free(img);
    if (!valid_image_dims(w, h)) return -1;
    img->bgra = (uint8_t *)calloc((size_t)w * (size_t)h, 4u);
    if (!img->bgra) return -1;
    img->w = w;
    img->h = h;
    return 0;
}

void ai6_image_fill(Ai6Image *img, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (!img || !img->bgra || img->w <= 0 || img->h <= 0) return;
    size_t n = (size_t)img->w * (size_t)img->h;
    uint8_t *p = img->bgra;
    for (size_t i = 0; i < n; i++) {
        p[0] = b; p[1] = g; p[2] = r; p[3] = a;
        p += 4;
    }
}

static int decode_akb(const uint8_t *data, size_t size,
                      Ai6ImageBaseResolver resolver, void *ctx, int depth,
                      Ai6Image *out, int is_plus) {
    size_t hdr_size = is_plus ? 64u : 32u;
    if (size < hdr_size) return -1;
    int w = (int)le16(data + 4);
    int h = (int)le16(data + 6);
    uint32_t flags = le32u(data + 8);
    uint8_t fill_b = data[12], fill_g = data[13], fill_r = data[14], fill_a = data[15];
    int32_t left   = le32s(data + 16);
    int32_t top    = le32s(data + 20);
    int32_t right  = le32s(data + 24);
    int32_t bottom = le32s(data + 28);
    if (!valid_image_dims(w, h)) return -1;

    /* Reject negative or out-of-bounds AKB rects */
    if (left < 0 || top < 0 || right < left || bottom < top || right > w || bottom > h) {
        return -1;
    }

    int bpp = (flags & 0x40000000u) ? 3 : 4;
    /* All 32-bit AKB images carry an 8-bit alpha channel (bit 31 indicates cropped/border-fill, NOT alpha presence).
     * If an uncropped 32-bit AKB has flags bit 31 == 0 and all decoded pixels have alpha == 0, promote to opaque 255 below. */
    int has_alpha = (bpp == 4);
    int has_base = 0;

    if (is_plus && resolver != NULL && depth < 8) {
        char base_name[33];
        memcpy(base_name, data + 32, 32);
        base_name[32] = 0;
        if (base_name[0]) {
            uint8_t *base_raw = NULL;
            size_t base_sz = 0;
            if (resolver(ctx, base_name, &base_raw, &base_sz) == 0 && base_raw) {
                Ai6Image base_img;
                memset(&base_img, 0, sizeof(base_img));
                int brc = ai6_rmt_decode_ex(base_raw, base_sz, resolver, ctx, depth + 1, &base_img);
                free(base_raw);
                if (brc == 0 && base_img.bgra) {
                    if (base_img.w == w && base_img.h == h) {
                        *out = base_img;
                        out->x = 0;
                        out->y = 0;
                        has_base = 1;
                    } else if (ai6_image_alloc(out, w, h) == 0) {
                        uint8_t bg_a = has_alpha ? fill_a : 255;
                        ai6_image_fill(out, fill_r, fill_g, fill_b, bg_a);
                        ai6_image_blit(out, base_img.x, base_img.y, &base_img, 0, 0,
                                       base_img.w, base_img.h, 0, 255);
                        ai6_image_free(&base_img);
                        has_base = 1;
                    } else {
                        ai6_image_free(&base_img);
                        return -1;
                    }
                }
            }
        }
    }

    if (!has_base) {
        if (ai6_image_alloc(out, w, h) != 0) return -1;
        uint8_t bg_a = is_plus ? 0 : (has_alpha ? fill_a : 255);
        ai6_image_fill(out, fill_r, fill_g, fill_b, bg_a);
        out->x = 0;
        out->y = 0;
    }

    if (left == right || top == bottom) {
        if (!has_base && !is_plus && bpp == 4 && (flags & 0x80000000u) == 0 && fill_a == 0) {
            ai6_image_fill(out, fill_r, fill_g, fill_b, 255);
        }
        return 0; /* valid solid-fill or unchanged-base AKB */
    }

    int iw = (int)(right - left);
    int ih = (int)(bottom - top);
    const uint8_t *payload = data + hdr_size;
    size_t payload_len = size - hdr_size;
    /* The gatenkei Chinese patch (SF-Express.exe) replaces some sheets with a "KYUU" payload:
     * a pixel count, raw 32-bit rows (bottom-up, no delta, as wide as the whole image, one per
     * rect row), then 2 zero bytes. Anything that does not fit that exactly is refused. */
    int kyuu = (payload_len >= 8u && memcmp(payload, "KYUU", 4) == 0);
    if (kyuu) {
        uint64_t count = le32u(payload + 4);
        uint64_t body = payload_len - 8u;
        if (bpp != 4 || left != 0 || count != (uint64_t)w * (uint64_t)ih ||
            (body != count * 4u && body != count * 4u + 2u)) {
            ai6_image_free(out);
            return -1;
        }
        iw = w;
    }
    size_t istride = (size_t)iw * (size_t)bpp;
    size_t raw_size = istride * (size_t)ih;
    uint8_t *raw = (uint8_t *)malloc(raw_size);
    if (!raw) { ai6_image_free(out); return -1; }
    if (kyuu) {
        memcpy(raw, payload + 8, raw_size);
    } else {
        if (ai6_lzss_decompress(payload, payload_len, raw, raw_size) != 0) {
            free(raw);
            ai6_image_free(out);
            return -1;
        }
        /* AKB stores LZSS scanlines bottom-up, then applies top-down delta (GARbro ImageAKB.cs / libai5 akb.c):
         * visual top row is raw[ih - 1] (horizontal left-delta), then rows ih - 2 down to 0 add row + 1 (above). */
        uint8_t *top_row = raw + (size_t)(ih - 1) * istride;
        for (size_t i = (size_t)bpp; i < istride; i++) {
            top_row[i] = (uint8_t)(top_row[i] + top_row[i - (size_t)bpp]);
        }
        for (int row = ih - 2; row >= 0; row--) {
            uint8_t *cur = raw + (size_t)row * istride;
            const uint8_t *above = cur + istride;
            for (size_t i = 0; i < istride; i++) cur[i] = (uint8_t)(cur[i] + above[i]);
        }
    }
    int any_nonzero_alpha = 0;
    for (int row = 0; row < ih; row++) {
        const uint8_t *sp = raw + (size_t)(ih - 1 - row) * istride;
        uint8_t *dp = out->bgra + ((size_t)(top + row) * (size_t)w + (size_t)left) * 4u;
        for (int col = 0; col < iw; col++, dp += 4, sp += bpp) {
            if (is_plus && has_base) {
                /* GARbro ImageAKB.cs: AKB+ delta uses #00FF00 (B=0,G=255,R=0) chroma-key for both 24bpp and 32bpp */
                if (sp[0] == 0x00 && sp[1] == 0xFF && sp[2] == 0x00) {
                    continue;
                }
                dp[0] = sp[0];
                dp[1] = sp[1];
                dp[2] = sp[2];
                dp[3] = has_alpha ? sp[3] : 255;
            } else {
                dp[0] = sp[0];
                dp[1] = sp[1];
                dp[2] = sp[2];
                if (is_plus && sp[0] == 0x00 && sp[1] == 0xFF && sp[2] == 0x00) {
                    dp[3] = 0; /* AKB+ delta chroma-key transparent pixel when base is absent */
                } else {
                    dp[3] = has_alpha ? sp[3] : 255;
                }
            }
            if (bpp == 4 && dp[3] != 0) any_nonzero_alpha = 1;
        }
    }
    if (bpp == 4 && !is_plus && !has_base && (flags & 0x80000000u) == 0 && !any_nonzero_alpha) {
        size_t total = (size_t)w * (size_t)h;
        for (size_t i = 0; i < total; i++) out->bgra[i * 4u + 3u] = 255;
    } else if (is_plus && bpp == 4 && (flags & 0x80000000u) == 0 && !any_nonzero_alpha) {
        for (int row = 0; row < ih; row++) {
            const uint8_t *sp = raw + (size_t)(ih - 1 - row) * istride;
            uint8_t *dp = out->bgra + ((size_t)(top + row) * (size_t)w + (size_t)left) * 4u;
            for (int col = 0; col < iw; col++, dp += 4, sp += 4) {
                if (sp[0] != 0x00 || sp[1] != 0xFF || sp[2] != 0x00) {
                    dp[3] = 255;
                }
            }
        }
    }
    free(raw);
    return 0;
}

static uint8_t extract_masked_u8(uint32_t v, uint32_t mask) {
    if (mask == 0) return 0;
    unsigned shift = 0;
    while (((mask >> shift) & 1u) == 0u && shift < 32u) shift++;
    uint32_t m = mask >> shift;
    unsigned bits = 0;
    while (((m >> bits) & 1u) != 0u && bits < 32u) bits++;
    if (bits == 0) return 0;
    uint32_t comp = (v & mask) >> shift;
    if (bits >= 8u) return (uint8_t)(comp >> (bits - 8u));
    uint32_t maxv = (1u << bits) - 1u;
    return (uint8_t)((comp * 255u + maxv / 2u) / maxv);
}

static int decode_bmp(const uint8_t *data, size_t size, Ai6Image *out) {
    if (size < 54u || data[0] != 'B' || data[1] != 'M') return -1;
    uint32_t bf_off = le32u(data + 10);
    uint32_t dib_sz = le32u(data + 14);
    if (dib_sz < 40u || dib_sz > size - 14u || bf_off > size) return -1;

    int32_t w = le32s(data + 18);
    int32_t h_signed = le32s(data + 22);
    if (h_signed == INT32_MIN) return -1;
    int top_down = (h_signed < 0);
    int32_t h = top_down ? -h_signed : h_signed;
    uint16_t bpp = le16(data + 28);
    uint32_t comp = le32u(data + 30);
    if (!valid_image_dims(w, h)) return -1;
    if (bpp != 8u && bpp != 16u && bpp != 24u && bpp != 32u) return -1;
    if (comp != 0u && !(comp == 3u && (bpp == 16u || bpp == 32u))) return -1;

    uint32_t r_mask = 0x7C00u, g_mask = 0x03E0u, b_mask = 0x001Fu, a_mask = 0u;
    if (bpp == 32u) {
        r_mask = 0x00FF0000u; g_mask = 0x0000FF00u; b_mask = 0x000000FFu; a_mask = 0xFF000000u;
    }
    if (comp == 3u) {
        size_t mask_off = 14u + ((dib_sz >= 52u) ? 40u : dib_sz);
        if (mask_off + 12u > size) return -1;
        r_mask = le32u(data + mask_off);
        g_mask = le32u(data + mask_off + 4u);
        b_mask = le32u(data + mask_off + 8u);
        if (dib_sz >= 56u && mask_off + 16u <= size) {
            a_mask = le32u(data + mask_off + 12u);
        }
    }

    uint8_t pal[256][4];
    memset(pal, 0, sizeof(pal));
    if (bpp == 8u) {
        size_t pal_off = 14u + (size_t)dib_sz;
        uint32_t clr_used = le32u(data + 46);
        if (clr_used == 0u || clr_used > 256u) clr_used = 256u;
        if (pal_off > size) return -1;
        size_t avail_entries = (size - pal_off) / 4u;
        if (clr_used > avail_entries) clr_used = (uint32_t)avail_entries;
        for (uint32_t i = 0; i < clr_used; i++) {
            pal[i][0] = data[pal_off + i * 4u + 0u];
            pal[i][1] = data[pal_off + i * 4u + 1u];
            pal[i][2] = data[pal_off + i * 4u + 2u];
            pal[i][3] = 255;
        }
    }

    size_t row_bytes = (size_t)w * (size_t)(bpp / 8u);
    size_t stride = (row_bytes + 3u) & ~3u;
    if ((uint64_t)stride * (uint64_t)h > (uint64_t)(size - bf_off)) return -1;

    if (ai6_image_alloc(out, w, h) != 0) return -1;
    out->x = 0;
    out->y = 0;

    int any_nonzero_alpha = 0;
    const uint8_t *px_base = data + bf_off;
    for (int y = 0; y < h; y++) {
        const uint8_t *sr = px_base + (size_t)y * stride;
        int dst_y = top_down ? y : (h - 1 - y);
        uint8_t *dp = out->bgra + (size_t)dst_y * (size_t)w * 4u;
        if (bpp == 8u) {
            for (int x = 0; x < w; x++, dp += 4) {
                const uint8_t *c = pal[sr[x]];
                dp[0] = c[0]; dp[1] = c[1]; dp[2] = c[2]; dp[3] = 255;
            }
        } else if (bpp == 16u) {
            for (int x = 0; x < w; x++, dp += 4) {
                uint16_t p = le16(sr + (size_t)x * 2u);
                if (comp == 3u) {
                    dp[0] = extract_masked_u8(p, b_mask);
                    dp[1] = extract_masked_u8(p, g_mask);
                    dp[2] = extract_masked_u8(p, r_mask);
                } else {
                    uint8_t r5 = (uint8_t)((p >> 10) & 31u);
                    uint8_t g5 = (uint8_t)((p >> 5) & 31u);
                    uint8_t b5 = (uint8_t)(p & 31u);
                    dp[0] = (uint8_t)((b5 << 3) | (b5 >> 2));
                    dp[1] = (uint8_t)((g5 << 3) | (g5 >> 2));
                    dp[2] = (uint8_t)((r5 << 3) | (r5 >> 2));
                }
                dp[3] = 255;
            }
        } else if (bpp == 24u) {
            for (int x = 0; x < w; x++, dp += 4) {
                dp[0] = sr[(size_t)x * 3u + 0u];
                dp[1] = sr[(size_t)x * 3u + 1u];
                dp[2] = sr[(size_t)x * 3u + 2u];
                dp[3] = 255;
            }
        } else { /* 32-bit */
            for (int x = 0; x < w; x++, dp += 4) {
                if (comp == 3u) {
                    uint32_t p = le32u(sr + (size_t)x * 4u);
                    dp[0] = extract_masked_u8(p, b_mask);
                    dp[1] = extract_masked_u8(p, g_mask);
                    dp[2] = extract_masked_u8(p, r_mask);
                    dp[3] = a_mask ? extract_masked_u8(p, a_mask) : 255;
                } else {
                    dp[0] = sr[(size_t)x * 4u + 0u];
                    dp[1] = sr[(size_t)x * 4u + 1u];
                    dp[2] = sr[(size_t)x * 4u + 2u];
                    dp[3] = sr[(size_t)x * 4u + 3u];
                }
                if (dp[3] != 0) any_nonzero_alpha = 1;
            }
        }
    }
    if (bpp == 32u && !any_nonzero_alpha) {
        size_t n = (size_t)w * (size_t)h;
        for (size_t i = 0; i < n; i++) out->bgra[i * 4u + 3u] = 255;
    }
    return 0;
}

static uint8_t paeth_pred(int a, int b, int c) {
    int p = a + b - c;
    int pa = p >= a ? (p - a) : (a - p);
    int pb = p >= b ? (p - b) : (b - p);
    int pc = p >= c ? (p - c) : (c - p);
    if (pa <= pb && pa <= pc) return (uint8_t)a;
    if (pb <= pc) return (uint8_t)b;
    return (uint8_t)c;
}

static int decode_png(const uint8_t *data, size_t size, Ai6Image *out) {
    static const uint8_t k_sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    if (size < 33u || memcmp(data, k_sig, 8) != 0) return -1;

    int has_ihdr = 0, has_plte = 0, has_trns = 0, seen_iend = 0;
    int w = 0, h = 0;
    uint8_t color_type = 0;
    uint8_t plte[256][3];
    uint8_t plte_a[256];
    uint32_t plte_cnt = 0;
    uint16_t trns_gray = 0, trns_r = 0, trns_g = 0, trns_b = 0;
    memset(plte, 0, sizeof(plte));
    memset(plte_a, 255, sizeof(plte_a));

    size_t bpp = 0, scanline_bytes = 0, row_stride = 0, total_raw = 0;
    uint8_t *raw = NULL;
    z_stream zs;
    int z_init = 0;
    int z_done = 0;
    memset(&zs, 0, sizeof(zs));

    size_t pos = 8u;
    while (pos <= size && size - pos >= 12u) {
        uint32_t clen = be32u(data + pos);
        const uint8_t *ctype = data + pos + 4u;
        if ((uint64_t)clen > (uint64_t)(size - pos - 12u)) goto fail;
        const uint8_t *cpay = data + pos + 8u;
        pos += 12u + (size_t)clen;

        if (memcmp(ctype, "IHDR", 4) == 0) {
            if (has_ihdr || clen != 13u) goto fail;
            uint32_t uw = be32u(cpay);
            uint32_t uh = be32u(cpay + 4u);
            if (uw == 0 || uh == 0 || uw > AI6_IMAGE_MAX_DIM || uh > AI6_IMAGE_MAX_DIM) goto fail;
            w = (int)uw;
            h = (int)uh;
            if (!valid_image_dims(w, h)) goto fail;
            uint8_t bit_depth = cpay[8];
            color_type = cpay[9];
            uint8_t comp = cpay[10];
            uint8_t filt = cpay[11];
            uint8_t interlace = cpay[12];
            if (bit_depth != 8u || comp != 0u || filt != 0u || interlace != 0u) goto fail;
            switch (color_type) {
            case 0: bpp = 1u; break;
            case 2: bpp = 3u; break;
            case 3: bpp = 1u; break;
            case 4: bpp = 2u; break;
            case 6: bpp = 4u; break;
            default: goto fail;
            }
            scanline_bytes = (size_t)w * bpp;
            row_stride = 1u + scanline_bytes;
            if (row_stride > SIZE_MAX / (size_t)h) goto fail;
            total_raw = row_stride * (size_t)h;
            raw = (uint8_t *)malloc(total_raw);
            if (!raw) goto fail;
            if (inflateInit(&zs) != Z_OK) goto fail;
            z_init = 1;
            zs.next_out = raw;
            zs.avail_out = (uInt)total_raw;
            has_ihdr = 1;
        } else if (memcmp(ctype, "PLTE", 4) == 0) {
            if (!has_ihdr || clen == 0 || (clen % 3u) != 0 || clen > 768u) goto fail;
            plte_cnt = clen / 3u;
            for (uint32_t i = 0; i < plte_cnt; i++) {
                plte[i][0] = cpay[i * 3u + 0u];
                plte[i][1] = cpay[i * 3u + 1u];
                plte[i][2] = cpay[i * 3u + 2u];
            }
            has_plte = 1;
        } else if (memcmp(ctype, "tRNS", 4) == 0) {
            if (!has_ihdr) goto fail;
            if (color_type == 3u) {
                uint32_t n = clen > 256u ? 256u : clen;
                for (uint32_t i = 0; i < n; i++) plte_a[i] = cpay[i];
                has_trns = 1;
            } else if (color_type == 0u && clen == 2u) {
                trns_gray = (uint16_t)(((uint16_t)cpay[0] << 8) | cpay[1]);
                has_trns = 1;
            } else if (color_type == 2u && clen == 6u) {
                trns_r = (uint16_t)(((uint16_t)cpay[0] << 8) | cpay[1]);
                trns_g = (uint16_t)(((uint16_t)cpay[2] << 8) | cpay[3]);
                trns_b = (uint16_t)(((uint16_t)cpay[4] << 8) | cpay[5]);
                has_trns = 1;
            }
        } else if (memcmp(ctype, "IDAT", 4) == 0) {
            if (!has_ihdr || !z_init) goto fail;
            if (clen > 0 && !z_done) {
                zs.next_in = (Bytef *)cpay;
                zs.avail_in = (uInt)clen;
                while (zs.avail_in > 0 && !z_done) {
                    int zrc = inflate(&zs, Z_NO_FLUSH);
                    if (zrc == Z_STREAM_END) {
                        z_done = 1;
                        break;
                    }
                    if (zrc != Z_OK && zrc != Z_BUF_ERROR) goto fail;
                    if (zrc == Z_BUF_ERROR) break;
                }
            }
        } else if (memcmp(ctype, "IEND", 4) == 0) {
            seen_iend = 1;
            break;
        }
    }

    if (!has_ihdr || !seen_iend || (color_type == 3u && !has_plte)) goto fail;
    if (!z_done) {
        int zrc = inflate(&zs, Z_FINISH);
        if (zrc == Z_STREAM_END) z_done = 1;
    }
    size_t produced = (size_t)zs.total_out;
    inflateEnd(&zs);
    z_init = 0;
    if (!z_done || produced != total_raw) goto fail;

    /* Unfilter all 5 PNG scanline filters in-place */
    for (int y = 0; y < h; y++) {
        uint8_t *row = raw + (size_t)y * row_stride;
        uint8_t ftype = row[0];
        uint8_t *cur = row + 1u;
        const uint8_t *prev = (y > 0) ? (cur - row_stride) : NULL;
        switch (ftype) {
        case 0: /* None */
            break;
        case 1: /* Sub */
            for (size_t i = bpp; i < scanline_bytes; i++) {
                cur[i] = (uint8_t)(cur[i] + cur[i - bpp]);
            }
            break;
        case 2: /* Up */
            if (prev) {
                for (size_t i = 0; i < scanline_bytes; i++) {
                    cur[i] = (uint8_t)(cur[i] + prev[i]);
                }
            }
            break;
        case 3: /* Average */
            for (size_t i = 0; i < scanline_bytes; i++) {
                int a = (i >= bpp) ? cur[i - bpp] : 0;
                int b = prev ? prev[i] : 0;
                cur[i] = (uint8_t)(cur[i] + ((a + b) >> 1));
            }
            break;
        case 4: /* Paeth */
            for (size_t i = 0; i < scanline_bytes; i++) {
                int a = (i >= bpp) ? cur[i - bpp] : 0;
                int b = prev ? prev[i] : 0;
                int c = (prev && i >= bpp) ? prev[i - bpp] : 0;
                cur[i] = (uint8_t)(cur[i] + paeth_pred(a, b, c));
            }
            break;
        default:
            goto fail;
        }
    }

    if (ai6_image_alloc(out, w, h) != 0) goto fail;
    out->x = 0;
    out->y = 0;
    for (int y = 0; y < h; y++) {
        const uint8_t *sp = raw + (size_t)y * row_stride + 1u;
        uint8_t *dp = out->bgra + (size_t)y * (size_t)w * 4u;
        if (color_type == 6u) { /* RGBA */
            for (int x = 0; x < w; x++, sp += 4, dp += 4) {
                dp[0] = sp[2]; dp[1] = sp[1]; dp[2] = sp[0]; dp[3] = sp[3];
            }
        } else if (color_type == 2u) { /* RGB */
            for (int x = 0; x < w; x++, sp += 3, dp += 4) {
                dp[0] = sp[2]; dp[1] = sp[1]; dp[2] = sp[0];
                dp[3] = (has_trns && sp[0] == trns_r && sp[1] == trns_g && sp[2] == trns_b) ? 0 : 255;
            }
        } else if (color_type == 0u) { /* Gray */
            for (int x = 0; x < w; x++, sp += 1, dp += 4) {
                dp[0] = dp[1] = dp[2] = sp[0];
                dp[3] = (has_trns && sp[0] == trns_gray) ? 0 : 255;
            }
        } else if (color_type == 4u) { /* GrayA */
            for (int x = 0; x < w; x++, sp += 2, dp += 4) {
                dp[0] = dp[1] = dp[2] = sp[0];
                dp[3] = sp[1];
            }
        } else { /* Palette */
            for (int x = 0; x < w; x++, sp += 1, dp += 4) {
                uint8_t idx = sp[0];
                if (idx < plte_cnt) {
                    dp[0] = plte[idx][2];
                    dp[1] = plte[idx][1];
                    dp[2] = plte[idx][0];
                    dp[3] = plte_a[idx];
                } else {
                    dp[0] = dp[1] = dp[2] = 0;
                    dp[3] = 255;
                }
            }
        }
    }
    free(raw);
    return 0;

fail:
    if (z_init) inflateEnd(&zs);
    free(raw);
    ai6_image_free(out);
    return -1;
}

static int convert_gxx_raw(const uint8_t *raw, int x, int y, int w, int h, int bpp, Ai6Image *out) {
    size_t stride = (((size_t)(bpp / 8) * (size_t)w) + 3u) & ~3u;
    if (ai6_image_alloc(out, w, h) != 0) return -1;
    out->x = x;
    out->y = y;

    int any_alpha = 0;
    for (int row = 0; row < h; row++) {
        const uint8_t *sp = raw + (size_t)(h - 1 - row) * stride;
        uint8_t *dp = out->bgra + (size_t)row * (size_t)w * 4u;
        if (bpp == 16) {
            for (int col = 0; col < w; col++, dp += 4) {
                uint16_t c = le16(sp + (size_t)col * 2u);
                uint8_t r5 = (uint8_t)((c >> 10) & 31u);
                uint8_t g5 = (uint8_t)((c >> 5) & 31u);
                uint8_t b5 = (uint8_t)(c & 31u);
                dp[0] = (uint8_t)((b5 << 3) | (b5 >> 2));
                dp[1] = (uint8_t)((g5 << 3) | (g5 >> 2));
                dp[2] = (uint8_t)((r5 << 3) | (r5 >> 2));
                dp[3] = 255;
            }
        } else if (bpp == 24) {
            for (int col = 0; col < w; col++, dp += 4) {
                dp[0] = sp[(size_t)col * 3u + 0u];
                dp[1] = sp[(size_t)col * 3u + 1u];
                dp[2] = sp[(size_t)col * 3u + 2u];
                dp[3] = 255;
            }
        } else {
            for (int col = 0; col < w; col++, dp += 4) {
                dp[0] = sp[(size_t)col * 4u + 0u];
                dp[1] = sp[(size_t)col * 4u + 1u];
                dp[2] = sp[(size_t)col * 4u + 2u];
                dp[3] = sp[(size_t)col * 4u + 3u];
                if (dp[3] != 0) any_alpha = 1;
            }
        }
    }
    if (bpp == 32 && !any_alpha) {
        size_t n = (size_t)w * (size_t)h;
        for (size_t i = 0; i < n; i++) out->bgra[i * 4u + 3u] = 255;
    }
    return 0;
}

int ai6_gxx_decode(const uint8_t *data, size_t size, int bpp, Ai6Image *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (!data || size <= 8u || (bpp != 16 && bpp != 24 && bpp != 32)) return -1;
    int x = (int)le16(data + 0);
    int y = (int)le16(data + 2);
    int w = (int)le16(data + 4);
    int h = (int)le16(data + 6);
    if (!valid_image_dims(w, h)) return -1;
    size_t stride = (((size_t)(bpp / 8) * (size_t)w) + 3u) & ~3u;
    size_t expected = stride * (size_t)h;
    uint8_t *raw = (uint8_t *)malloc(expected);
    if (!raw) return -1;
    if (ai6_lzss_decompress(data + 8u, size - 8u, raw, expected) != 0) {
        free(raw);
        return -1;
    }
    int rc = convert_gxx_raw(raw, x, y, w, h, bpp, out);
    free(raw);
    return rc;
}

static int try_decode_gxx_auto(const uint8_t *data, size_t size, Ai6Image *out) {
    if (size <= 8u) return -1;
    int x = (int)le16(data + 0);
    int y = (int)le16(data + 2);
    int w = (int)le16(data + 4);
    int h = (int)le16(data + 6);
    if (x > 2048 || y > 2048 || !valid_image_dims(w, h)) return -1;

    size_t s32 = (((size_t)w * 4u) + 3u) & ~3u;
    size_t s24 = (((size_t)w * 3u) + 3u) & ~3u;
    size_t s16 = (((size_t)w * 2u) + 3u) & ~3u;
    size_t e32 = s32 * (size_t)h;
    size_t e24 = s24 * (size_t)h;
    size_t e16 = s16 * (size_t)h;
    size_t cap = e32 + 1u;

    uint8_t *raw = (uint8_t *)malloc(cap);
    if (!raw) return -1;
    size_t written = 0;
    int rc = -1;
    if (ai6_lzss_decompress_ex(data + 8u, size - 8u, raw, cap, &written) == 0) {
        if (written == e32) rc = convert_gxx_raw(raw, x, y, w, h, 32, out);
        else if (written == e24) rc = convert_gxx_raw(raw, x, y, w, h, 24, out);
        else if (written == e16) rc = convert_gxx_raw(raw, x, y, w, h, 16, out);
    }
    free(raw);
    return rc;
}

int ai6_rmt_decode_ex(const uint8_t *data, size_t size,
                      Ai6ImageBaseResolver resolver, void *ctx,
                      int depth, Ai6Image *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (!data || size < 8u) return -1;

    if (size >= 32u && memcmp(data, "AKB ", 4) == 0) {
        return decode_akb(data, size, resolver, ctx, depth, out, 0);
    }
    if (size >= 64u && memcmp(data, "AKB+", 4) == 0) {
        return decode_akb(data, size, resolver, ctx, depth, out, 1);
    }
    if (size >= 54u && data[0] == 'B' && data[1] == 'M') {
        return decode_bmp(data, size, out);
    }
    if (size >= 33u && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G') {
        return decode_png(data, size, out);
    }
    if (size >= 20u && memcmp(data, "RMT", 3) == 0 && (data[3] == ' ' || data[3] == '\0')) {
        int32_t x = le32s(data + 4);
        int32_t y = le32s(data + 8);
        int32_t w = le32s(data + 12);
        int32_t h = le32s(data + 16);
        if (!valid_image_dims(w, h)) return -1;

        size_t stride = (size_t)w * 4u;
        size_t raw_size = stride * (size_t)h;
        uint8_t *raw = (uint8_t *)malloc(raw_size);
        if (!raw) return -1;

        if (ai6_lzss_decompress(data + 20, size - 20, raw, raw_size) != 0) {
            free(raw);
            return -1;
        }

        for (size_t i = 4; i < stride; i++) {
            raw[i] = (uint8_t)(raw[i] + raw[i - 4]);
        }
        for (int32_t row = 1; row < h; row++) {
            uint8_t *cur = raw + (size_t)row * stride;
            const uint8_t *prev = cur - stride;
            for (size_t i = 0; i < stride; i++) {
                cur[i] = (uint8_t)(cur[i] + prev[i]);
            }
        }

        if (h > 1) {
            uint8_t *tmp_row = (uint8_t *)malloc(stride);
            if (!tmp_row) { free(raw); return -1; }
            for (int32_t row = 0; row < h / 2; row++) {
                uint8_t *top_p = raw + (size_t)row * stride;
                uint8_t *bot_p = raw + (size_t)(h - 1 - row) * stride;
                memcpy(tmp_row, top_p, stride);
                memcpy(top_p, bot_p, stride);
                memcpy(bot_p, tmp_row, stride);
            }
            free(tmp_row);
        }

        out->x = x;
        out->y = y;
        out->w = w;
        out->h = h;
        out->bgra = raw;
        return 0;
    }

    return try_decode_gxx_auto(data, size, out);
}

int ai6_rmt_decode(const uint8_t *data, size_t size, Ai6Image *out) {
    return ai6_rmt_decode_ex(data, size, NULL, NULL, 0, out);
}

void ai6_image_blit(Ai6Image *dst, int dx, int dy, const Ai6Image *src,
                    int sx, int sy, int sw, int sh, int use_alpha, uint8_t opacity) {
    if (!dst || !dst->bgra || !src || !src->bgra || opacity == 0) return;
    if (dst->w <= 0 || dst->h <= 0 || src->w <= 0 || src->h <= 0) return;
    if (sw == 0 || sh == 0) return;

    int64_t sxi = sx, syi = sy, dxi = dx, dyi = dy;
    int64_t swi = (sw < 0) ? (int64_t)src->w : (int64_t)sw;
    int64_t shi = (sh < 0) ? (int64_t)src->h : (int64_t)sh;

    if (sxi < 0) { dxi -= sxi; swi += sxi; sxi = 0; }
    if (syi < 0) { dyi -= syi; shi += syi; syi = 0; }
    if (dxi < 0) { sxi -= dxi; swi += dxi; dxi = 0; }
    if (dyi < 0) { syi -= dyi; shi += dyi; dyi = 0; }
    if (sxi >= src->w || syi >= src->h || dxi >= dst->w || dyi >= dst->h) return;
    if (sxi + swi > src->w) swi = (int64_t)src->w - sxi;
    if (syi + shi > src->h) shi = (int64_t)src->h - syi;
    if (dxi + swi > dst->w) swi = (int64_t)dst->w - dxi;
    if (dyi + shi > dst->h) shi = (int64_t)dst->h - dyi;
    if (swi <= 0 || shi <= 0) return;

    sx = (int)sxi; sy = (int)syi;
    dx = (int)dxi; dy = (int)dyi;
    sw = (int)swi; sh = (int)shi;

    int rev_rows = (src == dst && dy > sy);
    int rev_cols = (src == dst && dy == sy && dx > sx);
    int r_start  = rev_rows ? (sh - 1) : 0;
    int r_end    = rev_rows ? -1 : sh;
    int r_step   = rev_rows ? -1 : 1;

    for (int row = r_start; row != r_end; row += r_step) {
        uint8_t *dp = dst->bgra + ((size_t)(dy + row) * (size_t)dst->w + (size_t)dx) * 4u;
        const uint8_t *sp = src->bgra + ((size_t)(sy + row) * (size_t)src->w + (size_t)sx) * 4u;
        if (!use_alpha && opacity == 255) {
            memmove(dp, sp, (size_t)sw * 4u);
        } else if (rev_cols) {
            for (int col = sw - 1; col >= 0; col--) {
                uint8_t *d = dp + (size_t)col * 4u;
                const uint8_t *s = sp + (size_t)col * 4u;
                unsigned a = use_alpha ? ((opacity == 255) ? (unsigned)s[3] : div255_u((unsigned)s[3] * opacity)) : opacity;
                blend_pixel_over(d, s[0], s[1], s[2], a);
            }
        } else if (use_alpha && opacity == 255) {
            for (int col = 0; col < sw; col++, dp += 4, sp += 4) {
                unsigned a = sp[3];
                if (a == 0u) continue;
                if (a == 255u) {
                    dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2]; dp[3] = 255;
                } else {
                    blend_pixel_over(dp, sp[0], sp[1], sp[2], a);
                }
            }
        } else if (!use_alpha) {
            unsigned a = opacity;
            for (int col = 0; col < sw; col++, dp += 4, sp += 4) {
                blend_pixel_over(dp, sp[0], sp[1], sp[2], a);
            }
        } else {
            for (int col = 0; col < sw; col++, dp += 4, sp += 4) {
                unsigned sa = sp[3];
                if (sa == 0u) continue;
                unsigned a = div255_u(sa * opacity);
                blend_pixel_over(dp, sp[0], sp[1], sp[2], a);
            }
        }
    }
}

static int clip_blit_rect(const Ai6Image *dst, int *dx, int *dy,
                          const Ai6Image *src, int *sx, int *sy, int *sw, int *sh) {
    if (!dst || !dst->bgra || !src || !src->bgra) return 0;
    if (dst->w <= 0 || dst->h <= 0 || src->w <= 0 || src->h <= 0) return 0;
    if (*sw == 0 || *sh == 0) return 0;

    int64_t sxi = *sx, syi = *sy, dxi = *dx, dyi = *dy;
    int64_t swi = (*sw < 0) ? (int64_t)src->w : (int64_t)*sw;
    int64_t shi = (*sh < 0) ? (int64_t)src->h : (int64_t)*sh;

    if (sxi < 0) { dxi -= sxi; swi += sxi; sxi = 0; }
    if (syi < 0) { dyi -= syi; shi += syi; syi = 0; }
    if (dxi < 0) { sxi -= dxi; swi += dxi; dxi = 0; }
    if (dyi < 0) { syi -= dyi; shi += dyi; dyi = 0; }
    if (sxi >= src->w || syi >= src->h || dxi >= dst->w || dyi >= dst->h) return 0;
    if (sxi + swi > src->w) swi = (int64_t)src->w - sxi;
    if (syi + shi > src->h) shi = (int64_t)src->h - syi;
    if (dxi + swi > dst->w) swi = (int64_t)dst->w - dxi;
    if (dyi + shi > dst->h) shi = (int64_t)dst->h - dyi;
    if (swi <= 0 || shi <= 0) return 0;

    *sx = (int)sxi; *sy = (int)syi;
    *dx = (int)dxi; *dy = (int)dyi;
    *sw = (int)swi; *sh = (int)shi;
    return 1;
}

void ai6_image_blit_copy(Ai6Image *dst, int dx, int dy, const Ai6Image *src,
                         int sx, int sy, int sw, int sh, int copy_alpha) {
    if (!clip_blit_rect(dst, &dx, &dy, src, &sx, &sy, &sw, &sh)) return;
    int rev_rows = (src == dst && dy > sy);
    int rev_cols = (src == dst && dy == sy && dx > sx);
    int r_start  = rev_rows ? (sh - 1) : 0;
    int r_end    = rev_rows ? -1 : sh;
    int r_step   = rev_rows ? -1 : 1;

    for (int row = r_start; row != r_end; row += r_step) {
        uint8_t *dp = dst->bgra + ((size_t)(dy + row) * (size_t)dst->w + (size_t)dx) * 4u;
        const uint8_t *sp = src->bgra + ((size_t)(sy + row) * (size_t)src->w + (size_t)sx) * 4u;
        if (copy_alpha) {
            memmove(dp, sp, (size_t)sw * 4u);
        } else if (rev_cols) {
            for (int col = sw - 1; col >= 0; col--) {
                uint8_t *d = dp + (size_t)col * 4u;
                const uint8_t *s = sp + (size_t)col * 4u;
                d[0] = s[0]; d[1] = s[1]; d[2] = s[2];
            }
        } else {
            for (int col = 0; col < sw; col++, dp += 4, sp += 4) {
                dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2];
            }
        }
    }
}

void ai6_image_blit_colorkey(Ai6Image *dst, int dx, int dy, const Ai6Image *src,
                             int sx, int sy, int sw, int sh, uint32_t colorkey) {
    if (!clip_blit_rect(dst, &dx, &dy, src, &sx, &sy, &sw, &sh)) return;
    uint8_t kb = (uint8_t)(colorkey & 0xFFu);
    uint8_t kg = (uint8_t)((colorkey >> 8) & 0xFFu);
    uint8_t kr = (uint8_t)((colorkey >> 16) & 0xFFu);
    int rev_rows = (src == dst && dy > sy);
    int rev_cols = (src == dst && dy == sy && dx > sx);
    int r_start  = rev_rows ? (sh - 1) : 0;
    int r_end    = rev_rows ? -1 : sh;
    int r_step   = rev_rows ? -1 : 1;

    for (int row = r_start; row != r_end; row += r_step) {
        uint8_t *dp = dst->bgra + ((size_t)(dy + row) * (size_t)dst->w + (size_t)dx) * 4u;
        const uint8_t *sp = src->bgra + ((size_t)(sy + row) * (size_t)src->w + (size_t)sx) * 4u;
        if (rev_cols) {
            for (int col = sw - 1; col >= 0; col--) {
                uint8_t *d = dp + (size_t)col * 4u;
                const uint8_t *s = sp + (size_t)col * 4u;
                if (s[0] != kb || s[1] != kg || s[2] != kr) {
                    d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255;
                }
            }
        } else {
            for (int col = 0; col < sw; col++, dp += 4, sp += 4) {
                if (sp[0] != kb || sp[1] != kg || sp[2] != kr) {
                    dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2]; dp[3] = 255;
                }
            }
        }
    }
}

void ai6_image_fill_rect_argb(Ai6Image *dst, int x, int y, int w, int h,
                              uint32_t color, int write_alpha) {
    if (!dst || !dst->bgra || dst->w <= 0 || dst->h <= 0 || w <= 0 || h <= 0) return;
    int64_t x0 = (x < 0) ? 0 : (int64_t)x;
    int64_t y0 = (y < 0) ? 0 : (int64_t)y;
    int64_t x1 = (int64_t)x + (int64_t)w;
    int64_t y1 = (int64_t)y + (int64_t)h;
    if (x1 > (int64_t)dst->w) x1 = (int64_t)dst->w;
    if (y1 > (int64_t)dst->h) y1 = (int64_t)dst->h;
    if (x0 >= x1 || y0 >= y1) return;

    uint8_t b = (uint8_t)(color & 0xFFu);
    uint8_t g = (uint8_t)((color >> 8) & 0xFFu);
    uint8_t r = (uint8_t)((color >> 16) & 0xFFu);
    uint8_t a = (uint8_t)((color >> 24) & 0xFFu);
    int ix0 = (int)x0, iy0 = (int)y0, ix1 = (int)x1, iy1 = (int)y1;

    for (int py = iy0; py < iy1; py++) {
        uint8_t *dp = dst->bgra + ((size_t)py * (size_t)dst->w + (size_t)ix0) * 4u;
        if (write_alpha) {
            for (int px = ix0; px < ix1; px++, dp += 4) {
                dp[0] = b; dp[1] = g; dp[2] = r; dp[3] = a;
            }
        } else {
            for (int px = ix0; px < ix1; px++, dp += 4) {
                dp[0] = b; dp[1] = g; dp[2] = r;
            }
        }
    }
}
