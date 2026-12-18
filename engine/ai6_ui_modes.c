#include "ai6_runtime.h"
#include "ai6_tables.h"
#include "ai6_debris_tables.h"
#include "ai6_gatenkei_tables.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static int is_overlay_mode(Ai6ModalMode m) {
    return m == AI6_MODE_SAVE_LOAD || m == AI6_MODE_BACKLOG ||
           m == AI6_MODE_CONFIG || m == AI6_MODE_CONFIRM_EXIT;
}

static void set_vm_g0_int(Ai6Runtime *rt, unsigned idx, int32_t val);

static Ai6ModalMode safe_restore_mode(const Ai6Runtime *rt) {
    if (!rt) return AI6_MODE_RUNNING;
    return is_overlay_mode(rt->prev_mode) ? AI6_MODE_RUNNING : rt->prev_mode;
}

static void finish_extra_mode(Ai6Runtime *rt) {
    if (!rt) return;
    if (rt->extra_ret_mode == 1) {
        ai6_vm_push_int(rt->vm, rt->extra_ret_val);
    } else if (rt->extra_ret_mode == 2) {
        set_vm_g0_int(rt, 15, rt->extra_ret_val);
    }
    rt->extra_ret_mode = 0;
    rt->extra_ret_val = 0;
    rt->mode = AI6_MODE_RUNNING;
}

void ai6_ui_finish_extra_mode(Ai6Runtime *rt) {
    finish_extra_mode(rt);
}

static void force_opaque_alpha(Ai6Image *img) {
    if (!img || !img->bgra || img->w <= 0 || img->h <= 0) return;
    size_t n = (size_t)img->w * (size_t)img->h;
    uint8_t *p = img->bgra;
    for (size_t i = 0; i < n; i++, p += 4) p[3] = 255;
}

static inline unsigned ui_div255_u(unsigned x) {
    x += 128u;
    return (x + (x >> 8)) >> 8;
}

void ai6_ui_draw_rect(Ai6Image *dst, int x, int y, int w, int h,
                      uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (!dst || !dst->bgra || dst->w <= 0 || dst->h <= 0 || a == 0 || w <= 0 || h <= 0) return;
    int64_t x0 = (x < 0) ? 0 : (int64_t)x;
    int64_t y0 = (y < 0) ? 0 : (int64_t)y;
    int64_t x1 = (int64_t)x + (int64_t)w;
    int64_t y1 = (int64_t)y + (int64_t)h;
    if (x1 > (int64_t)dst->w) x1 = (int64_t)dst->w;
    if (y1 > (int64_t)dst->h) y1 = (int64_t)dst->h;
    if (x0 >= x1 || y0 >= y1) return;

    int ix0 = (int)x0, iy0 = (int)y0, ix1 = (int)x1, iy1 = (int)y1;
    for (int py = iy0; py < iy1; py++) {
        uint8_t *dp = dst->bgra + ((size_t)py * (size_t)dst->w + (size_t)ix0) * 4u;
        if (a == 255) {
            for (int px = ix0; px < ix1; px++, dp += 4) {
                dp[0] = b; dp[1] = g; dp[2] = r; dp[3] = 255;
            }
        } else {
            unsigned inv = 255u - a;
            unsigned ba = (unsigned)b * (unsigned)a;
            unsigned ga = (unsigned)g * (unsigned)a;
            unsigned ra = (unsigned)r * (unsigned)a;
            for (int px = ix0; px < ix1; px++, dp += 4) {
                unsigned dst_a = dp[3];
                if (dst_a == 255u) {
                    dp[0] = (uint8_t)ui_div255_u(ba + (unsigned)dp[0] * inv);
                    dp[1] = (uint8_t)ui_div255_u(ga + (unsigned)dp[1] * inv);
                    dp[2] = (uint8_t)ui_div255_u(ra + (unsigned)dp[2] * inv);
                    dp[3] = 255;
                } else {
                    unsigned dst_w = ui_div255_u(dst_a * inv);
                    unsigned out_a = (unsigned)a + dst_w;
                    if (out_a > 0u) {
                        dp[0] = (uint8_t)((ba + (unsigned)dp[0] * dst_w + out_a / 2u) / out_a);
                        dp[1] = (uint8_t)((ga + (unsigned)dp[1] * dst_w + out_a / 2u) / out_a);
                        dp[2] = (uint8_t)((ra + (unsigned)dp[2] * dst_w + out_a / 2u) / out_a);
                        dp[3] = (uint8_t)out_a;
                    }
                }
            }
        }
    }
}

void ai6_ui_draw_border(Ai6Image *dst, int x, int y, int w, int h,
                        uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    ai6_ui_draw_rect(dst, x, y, w, 2, r, g, b, a);
    ai6_ui_draw_rect(dst, x, y + h - 2, w, 2, r, g, b, a);
    ai6_ui_draw_rect(dst, x, y, 2, h, r, g, b, a);
    ai6_ui_draw_rect(dst, x + w - 2, y, 2, h, r, g, b, a);
}

static int pt_in(int px, int py, int x, int y, int w, int h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}

static void draw_str_utf8(Ai6Runtime *rt, int x, int y, int max_w, int px_sz,
                          const char *s, uint8_t r, uint8_t g, uint8_t b) {
    if (!rt->font || !s || !s[0]) return;
    ai6_font_set_size(rt->font, px_sz);
    ai6_font_draw_text(rt->font, &rt->screen, x, y, max_w, px_sz + 6, s, AI6_ENC_UTF8, r, g, b, 1);
}

void ai6_ui_composite_scene(Ai6Runtime *rt, Ai6Image *dst, int for_thumbnail) {
    if (!rt || !dst || !dst->bgra) return;
    int W = dst->w, H = dst->h;

    if (!for_thumbnail && rt->mode == AI6_MODE_TRANSITION) {
        if (!rt->trans_from.bgra || !rt->trans_to.bgra ||
            rt->trans_from.w != W || rt->trans_from.h != H ||
            rt->trans_to.w != W || rt->trans_to.h != H) {
            if (rt->layers[0].bgra) {
                ai6_image_blit(dst, 0, 0, &rt->layers[0], 0, 0, W, H, 0, 255);
                force_opaque_alpha(dst);
            }
            return;
        }
        size_t n = (size_t)W * (size_t)H;
        float t = rt->trans_prog;
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;
        const uint8_t *a = rt->trans_from.bgra;
        const uint8_t *b = rt->trans_to.bgra;
        uint8_t *d = dst->bgra;
        if (rt->trans_mode == 3 && rt->trans_mask) {
            int thresh = (int)(t * 280.0f) - 12;
            for (size_t i = 0; i < n; i++, a += 4, b += 4, d += 4) {
                int mv = (int)rt->trans_mask[i];
                int diff = thresh - mv;
                if (diff >= 24) {
                    d[0] = b[0]; d[1] = b[1]; d[2] = b[2]; d[3] = 255;
                } else if (diff <= 0) {
                    d[0] = a[0]; d[1] = a[1]; d[2] = a[2]; d[3] = 255;
                } else {
                    unsigned k = (unsigned)(diff * 255 / 24);
                    unsigned ik = 255u - k;
                    d[0] = (uint8_t)((b[0] * k + a[0] * ik + 127u) / 255u);
                    d[1] = (uint8_t)((b[1] * k + a[1] * ik + 127u) / 255u);
                    d[2] = (uint8_t)((b[2] * k + a[2] * ik + 127u) / 255u);
                    d[3] = 255;
                }
            }
        } else {
            unsigned k = (unsigned)(t * 255.0f);
            unsigned ik = 255u - k;
            for (size_t i = 0; i < n; i++, a += 4, b += 4, d += 4) {
                d[0] = (uint8_t)((b[0] * k + a[0] * ik + 127u) / 255u);
                d[1] = (uint8_t)((b[1] * k + a[1] * ik + 127u) / 255u);
                d[2] = (uint8_t)((b[2] * k + a[2] * ik + 127u) / 255u);
                d[3] = 255;
            }
        }
        return;
    }

    int in_3d = (rt->mode == AI6_MODE_3DMAP) ||
                (for_thumbnail && is_overlay_mode(rt->mode) && rt->prev_mode == AI6_MODE_3DMAP);
    if (in_3d && rt->map3d.loaded) {
        ai6_3dmap_render(&rt->map3d, dst, for_thumbnail ? NULL : rt->font, rt->encoding);
        return;
    }

    /* Standard 2D layer composition: layer[0] + standing character portrait -> dst with optional shake & fade */
    int sx = for_thumbnail ? 0 : rt->shake_x;
    int sy = for_thumbnail ? 0 : rt->shake_y;
    if (rt->layers[0].bgra) {
        if (sx == 0 && sy == 0) {
            ai6_image_blit(dst, 0, 0, &rt->layers[0], 0, 0, W, H, 0, 255);
            force_opaque_alpha(dst);
            ai6_runtime_composite_char(rt, dst, 0, 0);
        } else {
            ai6_image_fill(dst, 0, 0, 0, 255);
            ai6_image_blit(dst, sx, sy, &rt->layers[0], 0, 0, W, H, 0, 255);
            force_opaque_alpha(dst);
            ai6_runtime_composite_char(rt, dst, sx, sy);
        }
    } else {
        ai6_image_fill(dst, 0, 0, 0, 255);
        ai6_runtime_composite_char(rt, dst, sx, sy);
    }
    /* Composite active SC 20 sprites */
    for (int i = 0; i < AI6_MAX_SPRITES; i++) {
        const Ai6Sprite *sp = &rt->sprites[i];
        if (!sp->active || !sp->visible || !sp->img.bgra) continue;
        int sw = (sp->sw > 0) ? sp->sw : sp->img.w;
        int sh = (sp->sh > 0) ? sp->sh : sp->img.h;
        ai6_image_blit(dst, sp->x + sx, sp->y + sy,
                       &sp->img, sp->sx, sp->sy, sw, sh, 1, sp->alpha ? sp->alpha : 255);
    }
    if (rt->fade_alpha > 0.005f) {
        uint8_t fa = (uint8_t)(rt->fade_alpha * 255.0f);
        ai6_ui_draw_rect(dst, 0, 0, W, H, rt->fade_r, rt->fade_g, rt->fade_b, fa);
    }
}

static void composite_base_scene(Ai6Runtime *rt) {
    if (!rt || !rt->screen.bgra) return;
    ai6_ui_composite_scene(rt, &rt->screen, 0);
}

/* ---- Message Box + Quick Toolbar (proportional to W x H) ---- */

static void calc_msg_box(int W, int H, int *bx, int *by, int *bw, int *bh) {
    int margin = (W * 3) / 100;
    if (margin < 10) margin = 10;
    *bx = margin;
    *bw = W - margin * 2;
    int h = (H * 152) / 600;
    if (h < 116) h = 116;
    if (h > 200) h = 200;
    if (h > H - 24) h = H - 24;
    *bh = h;
    int bmargin = (H * 14) / 600;
    if (bmargin < 8) bmargin = 8;
    *by = H - h - bmargin;
    if (*by < 8) *by = 8;
}

static void calc_msg_toolbar(int bx, int by, int bw, int bh,
                             int *sx, int *sy, int *btn_w, int *btn_h, int *gap) {
    *gap = (bw >= 560) ? 6 : 4;
    *btn_h = (bh >= 136) ? 28 : 24;
    int w = (bw - 12 - 6 * (*gap)) / 7;
    if (w > 66) w = 66;
    if (w < 36) w = 36;
    *btn_w = w;
    int total_w = 7 * w + 6 * (*gap);
    *sx = bx + bw - total_w - 6;
    if (*sx < bx + 4) *sx = bx + 4;
    *sy = by + bh - (*btn_h) - 6;
}

static uint32_t hash_bytes_fnv(const char *s, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint32_t)(unsigned char)s[i];
        h *= 16777619u;
    }
    return h;
}

static void resolve_cur_text_info(Ai6Runtime *rt, Ai6Encoding *out_enc, size_t *out_cps) {
    if (!rt || rt->cur_text_len == 0) {
        if (out_enc) *out_enc = rt ? rt->encoding : AI6_ENC_CP932;
        if (out_cps) *out_cps = 0;
        return;
    }
    uint32_t h = hash_bytes_fnv(rt->cur_text, rt->cur_text_len);
    if (rt->cur_text_cache_len != rt->cur_text_len ||
        rt->cur_text_cache_hash != h ||
        rt->cur_text_cache_src_enc != rt->cur_text_enc ||
        rt->cur_text_cache_rt_enc != rt->encoding) {
        Ai6Encoding enc = (rt->cur_text_enc != AI6_ENC_AUTO)
                          ? rt->cur_text_enc
                          : ai6_detect_text_encoding(rt->cur_text, rt->cur_text_len, rt->encoding);
        size_t total_cps = 0, p = 0;
        while (p < rt->cur_text_len) {
            if (ai6_decode_next(rt->cur_text, rt->cur_text_len, &p, enc) == 0) break;
            total_cps++;
        }
        rt->cur_text_cache_len = rt->cur_text_len;
        rt->cur_text_cache_hash = h;
        rt->cur_text_cache_src_enc = rt->cur_text_enc;
        rt->cur_text_cache_rt_enc = rt->encoding;
        rt->cur_text_cache_enc = enc;
        rt->cur_text_total_cps = total_cps;
    }
    if (out_enc) *out_enc = rt->cur_text_cache_enc;
    if (out_cps) *out_cps = rt->cur_text_total_cps;
}

static void advance_text_reveal(Ai6Runtime *rt, float dt_sec, Ai6Encoding *out_enc, size_t *out_total_cps) {
    Ai6Encoding text_enc = rt->encoding;
    size_t total_cps = 0;
    resolve_cur_text_info(rt, &text_enc, &total_cps);
    float cps_rate = 25.0f + (float)rt->msg_speed * 1.4f;
    if (rt->skip_mode) rt->text_reveal_chars = (float)total_cps;
    else if (rt->text_reveal_chars < (float)total_cps) {
        rt->text_reveal_chars += dt_sec * cps_rate * (float)rt->speed_mult;
        if (rt->text_reveal_chars > (float)total_cps) rt->text_reveal_chars = (float)total_cps;
    }
    if (out_enc) *out_enc = text_enc;
    if (out_total_cps) *out_total_cps = total_cps;
}

static void draw_message_box_rendered(Ai6Runtime *rt, Ai6Encoding text_enc, size_t total_cps) {
    ai6_ui_draw_message_box_native(rt, text_enc, total_cps);
}

static void draw_message_box(Ai6Runtime *rt, float dt_sec) {
    if (!rt->msg_visible || rt->msg_hide_ui || !rt->cur_text[0]) return;
    Ai6Encoding text_enc = rt->encoding;
    size_t total_cps = 0;
    advance_text_reveal(rt, dt_sec, &text_enc, &total_cps);
    draw_message_box_rendered(rt, text_enc, total_cps);
}

static int handle_message_toolbar_click(Ai6Runtime *rt) {
    return ai6_ui_handle_message_toolbar_native(rt);
}

/* ---- Title Screen (Native title_00.area / title_p1.rmt + biniku_gaiden title_p.rmt + Touchable Fallback) ---- */

static void refresh_save_slot_cache(Ai6Runtime *rt);

static int gaiden_any_save_exists(Ai6Runtime *rt) {
    if (!rt || !rt->save_dir[0]) return 0;
    refresh_save_slot_cache(rt);
    if (rt->sl_slot_exists[0]) return 1;
    for (int s = 1; s <= 100; s++) {
        if (rt->sl_slot_exists[s]) return 1;
    }
    return 0;
}

static void update_draw_title_gaiden(Ai6Runtime *rt) {
    typedef struct {
        int id;
        int dst_y;
        int sx;
        int base_y;
        int is_load;
        const char *label;
    } GaidenTitleBtn;

    int cleared_both = (rt->vm && rt->vm->bytes[3003] == 1 && rt->vm->bytes[3004] == 1) ? 1 : 0;
    int load_enabled = (rt->vm && !rt->vm->globals[1][53].str && rt->vm->globals[1][53].number == 1) ||
                       gaiden_any_save_exists(rt);

    GaidenTitleBtn btns[5];
    int btn_count = 0;
    const Ai6Area *area = NULL;
    int can_cancel = (rt->title_arg0 != 0);

    if (rt->title_arg0 == 0) {
        area = &rt->title_area[1]; /* title_01.area */
        btn_count = 3;
        btns[0] = (GaidenTitleBtn){ 0, 256, cleared_both ? 284 : 0, cleared_both ? 288 : 0, 0, "开始游戏" };
        btns[1] = (GaidenTitleBtn){ 1, 304, 0, 144, 1, "读取存档" };
        btns[2] = (GaidenTitleBtn){ 2, 352, 0, 432, 0, "结束游戏" };
    } else if (rt->title_arg0 == 1) {
        area = &rt->title_area[0]; /* title_00.area */
        btn_count = 4;
        btns[0] = (GaidenTitleBtn){ 0, 232, 284, 144, 0, "由纪之香" };
        btns[1] = (GaidenTitleBtn){ 1, 280, 284,   0, 0, "律子之叹" };
        btns[2] = (GaidenTitleBtn){ 2, 328,   0, 144, 1, "读取存档" };
        btns[3] = (GaidenTitleBtn){ 3, 376,   0, 432, 0, "结束游戏" };
    } else {
        area = &rt->title_area[2]; /* title_02.area */
        btn_count = 5;
        btns[0] = (GaidenTitleBtn){ 0, 208, 284, 144, 0, "由纪之香" };
        btns[1] = (GaidenTitleBtn){ 1, 256, 284,   0, 0, "律子之叹" };
        btns[2] = (GaidenTitleBtn){ 2, 304,   0, 288, 0, "鉴赏模式" };
        btns[3] = (GaidenTitleBtn){ 3, 352,   0, 144, 1, "读取存档" };
        btns[4] = (GaidenTitleBtn){ 4, 400,   0, 432, 0, "结束游戏" };
    }

    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 800) / 2;
    int oy = (H - 600) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;

    int hover_id = -1;
    if (area && area->count > 0) {
        ai6_area_hit(area, mx, my, &hover_id);
    }
    if (hover_id < 0) {
        for (int i = 0; i < btn_count; i++) {
            if (pt_in(mx, my, 244, btns[i].dst_y, 284, 36)) {
                hover_id = btns[i].id;
                break;
            }
        }
    }
    if (hover_id >= 0 && hover_id < btn_count && btns[hover_id].is_load && !load_enabled) {
        hover_id = -1;
    }

    if (rt->mouse_moved || rt->mouse_clicked) {
        rt->title_hover = hover_id;
    }

    /* Keyboard Up/Down navigation skips disabled Load button */
    if (rt->key_down) {
        int cur = (rt->title_hover >= 0 && rt->title_hover < btn_count) ? rt->title_hover : -1;
        for (int step = 0; step < btn_count; step++) {
            cur = (cur + 1) % btn_count;
            if (!btns[cur].is_load || load_enabled) { rt->title_hover = cur; break; }
        }
    } else if (rt->key_up) {
        int cur = (rt->title_hover >= 0 && rt->title_hover < btn_count) ? rt->title_hover : 0;
        for (int step = 0; step < btn_count; step++) {
            cur = (cur + btn_count - 1) % btn_count;
            if (!btns[cur].is_load || load_enabled) { rt->title_hover = cur; break; }
        }
    }
    if (rt->title_hover >= 0 && rt->title_hover < btn_count &&
        btns[rt->title_hover].is_load && !load_enabled) {
        rt->title_hover = 0;
    }

    int active_hover = (hover_id >= 0) ? hover_id : rt->title_hover;
    int has_sheet = (rt->title_btn_gaiden.bgra &&
                     rt->title_btn_gaiden.w >= 568 && rt->title_btn_gaiden.h >= 720);

    for (int i = 0; i < btn_count; i++) {
        int disabled = (btns[i].is_load && !load_enabled);
        int is_hov = (!disabled && active_hover == btns[i].id);
        int st = is_hov ? (rt->mouse_down ? 2 : 1) : 0;
        int dx = ox + 244;
        int dy = oy + btns[i].dst_y;
        if (has_sheet) {
            int sx = disabled ? 0 : btns[i].sx;
            int sy = disabled ? 252 : (btns[i].base_y + st * 36);
            ai6_image_blit(&rt->screen, dx, dy, &rt->title_btn_gaiden, sx, sy, 284, 36, 1, 255);
        } else {
            ai6_ui_draw_rect(&rt->screen, dx, dy, 284, 36,
                             disabled ? 22 : (is_hov ? 205 : 28),
                             disabled ? 22 : (is_hov ? 60 : 22),
                             disabled ? 28 : (is_hov ? 118 : 38), 215);
            ai6_ui_draw_border(&rt->screen, dx, dy, 284, 36,
                               disabled ? 90 : 240, disabled ? 90 : 180, disabled ? 105 : 200, 200);
            draw_str_utf8(rt, dx + 92, dy + 7, 160, 18, btns[i].label,
                          disabled ? 120 : 255, disabled ? 120 : 250, disabled ? 130 : 252);
        }
    }

    if (can_cancel && (rt->mouse_rclicked || rt->key_cancel)) {
        rt->mouse_rclicked = 0;
        rt->key_cancel = 0;
        ai6_vm_push_int(rt->vm, -1);
        rt->mode = AI6_MODE_RUNNING;
        return;
    }

    if (rt->mouse_clicked && hover_id >= 0 && hover_id < btn_count) {
        rt->mouse_clicked = 0;
        ai6_vm_push_int(rt->vm, hover_id + 1);
        rt->mode = AI6_MODE_RUNNING;
    } else if (rt->key_enter) {
        int sel = (active_hover >= 0 && active_hover < btn_count &&
                   (!btns[active_hover].is_load || load_enabled)) ? active_hover : 0;
        rt->key_enter = 0;
        ai6_vm_push_int(rt->vm, sel + 1);
        rt->mode = AI6_MODE_RUNNING;
    }
}

static void set_vm_g0_int(Ai6Runtime *rt, unsigned idx, int32_t val) {
    if (!rt || !rt->vm || idx >= AI6_VM_GLOBALS_CAP) return;
    ai6_val_free(&rt->vm->globals[0][idx]);
    rt->vm->globals[0][idx] = ai6_val_int(val);
    if (rt->vm->global_count[0] <= idx) rt->vm->global_count[0] = idx + 1u;
}

static void title_open_load_modal(Ai6Runtime *rt) {
    rt->sl_is_save = 0;
    rt->sl_from_title = 2; /* return to AI6_MODE_TITLE on cancel */
    rt->sl_hover = 0;
    rt->sl_cache_valid = 0;
    rt->prev_mode = AI6_MODE_TITLE;
    rt->mode = AI6_MODE_SAVE_LOAD;
    rt->frame_dirty = 1;
}

/* ---- Native kawarazakike2 CTitle (top_bg.rmt + top.rmt 608x660, 52_open, 54_open, 640x480) ---- */
static void update_draw_title_kawa2(Ai6Runtime *rt) {
    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 640) / 2;
    int oy = (H - 480) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;

    /* Bonus Title 1: 52_open.mes (SC 31 sub 62) */
    if (rt->kawa2_title_mode == 52) {
        if (rt->kawa2_52_bg.bgra) {
            ai6_image_blit(&rt->screen, ox, oy, &rt->kawa2_52_bg, 0, 0,
                           rt->kawa2_52_bg.w, rt->kawa2_52_bg.h, 0, 255);
        }
        int has_sheet = (rt->kawa2_52_parts.bgra &&
                         rt->kawa2_52_parts.w >= 288 && rt->kawa2_52_parts.h >= 552);
        if (has_sheet && rt->kawa2_52_parts.w >= 608) {
            ai6_image_blit(&rt->screen, ox + 16, oy + 16, &rt->kawa2_52_parts,
                           0, 0, 608, 120, 1, 255);
        }
        static const char *k_52_lbl[4] = { "第4章 前篇", "第4章 后篇", "读取存档", "返回特典" };
        int btn_count = 4;
        if (rt->title_hover < 0 || rt->title_hover >= btn_count) rt->title_hover = 0;
        if (rt->key_down) rt->title_hover = (rt->title_hover + 1) % btn_count;
        else if (rt->key_up) rt->title_hover = (rt->title_hover + btn_count - 1) % btn_count;

        int hover_id = -1;
        for (int i = 0; i < btn_count; i++) {
            int bx = 48, by = 208 + i * 48, bw = 288, bh = 36;
            if (pt_in(mx, my, bx, by, bw, bh)) {
                hover_id = i;
                if (rt->mouse_moved || rt->mouse_clicked) rt->title_hover = i;
            }
            int is_hov = (i == rt->title_hover);
            int st = is_hov ? (rt->mouse_down ? 2 : 1) : 0;
            if (has_sheet) {
                ai6_image_blit(&rt->screen, ox + bx, oy + by, &rt->kawa2_52_parts,
                               0, 120 + i * 108 + st * 36, bw, bh, 1, 255);
            } else {
                ai6_ui_draw_rect(&rt->screen, ox + bx, oy + by, bw, bh,
                                 is_hov ? 185 : 28, is_hov ? 55 : 22, is_hov ? 105 : 38, 220);
                ai6_ui_draw_border(&rt->screen, ox + bx, oy + by, bw, bh, 230, 185, 200, 200);
                draw_str_utf8(rt, ox + bx + 92, oy + by + 7, bw - 20, 18, k_52_lbl[i], 255, 250, 252);
            }
        }
        if (rt->mouse_rclicked || rt->key_cancel) {
            rt->mouse_rclicked = 0;
            rt->key_cancel = 0;
            rt->kawa2_title_mode = 0;
            ai6_vm_push_int(rt->vm, 2);
            rt->mode = AI6_MODE_RUNNING;
            return;
        }
        int chosen = -1;
        if (rt->mouse_clicked && hover_id >= 0) { rt->mouse_clicked = 0; chosen = hover_id; }
        else if (rt->key_enter) { rt->key_enter = 0; chosen = rt->title_hover; }
        if (chosen < 0) return;
        if (chosen == 0 || chosen == 1) {
            rt->kawa2_title_mode = 0;
            ai6_vm_push_int(rt->vm, chosen);
            rt->mode = AI6_MODE_RUNNING;
        } else if (chosen == 2) {
            title_open_load_modal(rt);
        } else {
            rt->kawa2_title_mode = 0;
            ai6_vm_push_int(rt->vm, 2);
            rt->mode = AI6_MODE_RUNNING;
        }
        return;
    }

    /* Bonus Title 2: 54_open.mes (SC 31 sub 64) */
    if (rt->kawa2_title_mode == 54) {
        int has_sheet = (rt->kawa2_54_parts.bgra &&
                         rt->kawa2_54_parts.w >= 288 && rt->kawa2_54_parts.h >= 468);
        static const char *k_54_lbl[3] = { "开始特别篇", "读取存档", "返回特典" };
        static const int k_54_sy[3] = { 0, 108, 360 };
        int btn_count = 3;
        if (rt->title_hover < 0 || rt->title_hover >= btn_count) rt->title_hover = 0;
        if (rt->key_down) rt->title_hover = (rt->title_hover + 1) % btn_count;
        else if (rt->key_up) rt->title_hover = (rt->title_hover + btn_count - 1) % btn_count;

        int hover_id = -1;
        for (int i = 0; i < btn_count; i++) {
            int bx = 176, by = 300 + i * 48, bw = 288, bh = 36;
            if (pt_in(mx, my, bx, by, bw, bh)) {
                hover_id = i;
                if (rt->mouse_moved || rt->mouse_clicked) rt->title_hover = i;
            }
            int is_hov = (i == rt->title_hover);
            int st = is_hov ? (rt->mouse_down ? 2 : 1) : 0;
            if (has_sheet) {
                ai6_image_blit(&rt->screen, ox + bx, oy + by, &rt->kawa2_54_parts,
                               0, k_54_sy[i] + st * 36, bw, bh, 1, 255);
            } else {
                ai6_ui_draw_rect(&rt->screen, ox + bx, oy + by, bw, bh,
                                 is_hov ? 185 : 28, is_hov ? 55 : 22, is_hov ? 105 : 38, 220);
                ai6_ui_draw_border(&rt->screen, ox + bx, oy + by, bw, bh, 230, 185, 200, 200);
                draw_str_utf8(rt, ox + bx + 92, oy + by + 7, bw - 20, 18, k_54_lbl[i], 255, 250, 252);
            }
        }
        if (rt->mouse_rclicked || rt->key_cancel) {
            rt->mouse_rclicked = 0;
            rt->key_cancel = 0;
            rt->kawa2_title_mode = 0;
            ai6_vm_push_int(rt->vm, 4);
            rt->mode = AI6_MODE_RUNNING;
            return;
        }
        int chosen = -1;
        if (rt->mouse_clicked && hover_id >= 0) { rt->mouse_clicked = 0; chosen = hover_id; }
        else if (rt->key_enter) { rt->key_enter = 0; chosen = rt->title_hover; }
        if (chosen < 0) return;
        if (chosen == 0) {
            rt->kawa2_title_mode = 0;
            ai6_vm_push_int(rt->vm, 1);
            rt->mode = AI6_MODE_RUNNING;
        } else if (chosen == 1) {
            title_open_load_modal(rt);
        } else {
            rt->kawa2_title_mode = 0;
            ai6_vm_push_int(rt->vm, 4);
            rt->mode = AI6_MODE_RUNNING;
        }
        return;
    }

    if (rt->kawa2_top_bg.bgra) {
        ai6_image_blit(&rt->screen, ox, oy, &rt->kawa2_top_bg, 0, 0,
                       rt->kawa2_top_bg.w, rt->kawa2_top_bg.h, 0, 255);
    }

    int has_sheet = (rt->kawa2_top_parts.bgra &&
                     rt->kawa2_top_parts.w >= 576 && rt->kawa2_top_parts.h >= 660);
    if (has_sheet) {
        /* Title logo: (0, 0, 608, 120) -> (16, 16) */
        ai6_image_blit(&rt->screen, ox + 16, oy + 16, &rt->kawa2_top_parts,
                       0, 0, 608, 120, 1, 255);
    }

    /* Col 0 of top.rmt has exactly 4 buttons (New Game, Continue, Extras, Quit);
     * Col 1 has 5 buttons (CG, Music, Scene, Nawatuna, Back). */
    static const char *k_main_lbl[4]  = { "从头开始", "中途继续", "附录",     "结束游戏" };
    static const char *k_omake_lbl[5] = { "CG 鉴赏",  "音乐鉴赏", "场景回想", "特别篇",   "返回标题" };

    int is_omake = (rt->title_subpage != 0);
    int btn_count = is_omake ? 5 : 4;
    if (rt->title_hover < 0 || rt->title_hover >= btn_count) rt->title_hover = 0;
    if (rt->key_down) rt->title_hover = (rt->title_hover + 1) % btn_count;
    else if (rt->key_up) rt->title_hover = (rt->title_hover + btn_count - 1) % btn_count;

    int hover_id = -1;
    for (int i = 0; i < btn_count; i++) {
        int bx = 48, by = 208 + i * 48, bw = 288, bh = 36;
        if (pt_in(mx, my, bx, by, bw, bh)) {
            hover_id = i;
            if (rt->mouse_moved || rt->mouse_clicked) rt->title_hover = i;
        }
        int is_hov = (i == rt->title_hover);
        int st = is_hov ? (rt->mouse_down ? 2 : 1) : 0;
        if (has_sheet) {
            int sx = is_omake ? 288 : 0;
            int sy = 120 + i * 108 + st * 36;
            ai6_image_blit(&rt->screen, ox + bx, oy + by, &rt->kawa2_top_parts,
                           sx, sy, bw, bh, 1, 255);
        } else {
            ai6_ui_draw_rect(&rt->screen, ox + bx, oy + by, bw, bh,
                             is_hov ? 185 : 28, is_hov ? 55 : 22, is_hov ? 105 : 38, 220);
            ai6_ui_draw_border(&rt->screen, ox + bx, oy + by, bw, bh, 230, 185, 200, 200);
            draw_str_utf8(rt, ox + bx + 92, oy + by + 7, bw - 20, 18,
                          is_omake ? k_omake_lbl[i] : k_main_lbl[i], 255, 250, 252);
        }
    }

    if (is_omake && (rt->mouse_rclicked || rt->key_cancel)) {
        rt->mouse_rclicked = 0;
        rt->key_cancel = 0;
        rt->title_subpage = 0;
        rt->title_hover = 0;
        return;
    }

    int chosen = -1;
    if (rt->mouse_clicked && hover_id >= 0) {
        rt->mouse_clicked = 0;
        chosen = hover_id;
    } else if (rt->key_enter) {
        rt->key_enter = 0;
        chosen = rt->title_hover;
    }
    if (chosen < 0) return;

    if (!is_omake) {
        if (chosen == 0) { /* New Game -> open.mes g0[18] == 0 -> s01.mes */
            ai6_vm_push_int(rt->vm, 0);
            rt->mode = AI6_MODE_RUNNING;
        } else if (chosen == 1) { /* Continue -> Load UI (cancel returns to AI6_MODE_TITLE) */
            title_open_load_modal(rt);
        } else if (chosen == 2) { /* Omake / Extras submenu */
            rt->title_subpage = 1;
            rt->title_hover = 0;
        } else if (chosen == 3) { /* Quit */
            rt->prev_mode = AI6_MODE_TITLE;
            rt->ui_confirm_kind = 0;
            rt->ui_confirm_hover = 1;
            rt->mode = AI6_MODE_CONFIRM_EXIT;
        }
    } else {
        if (chosen >= 0 && chosen <= 3) {
            /* 0->CG(1), 1->Music(2), 2->Scene(3), 3->Nawatuna(4) */
            ai6_vm_push_int(rt->vm, chosen + 1);
            rt->mode = AI6_MODE_RUNNING;
        } else {
            rt->title_subpage = 0;
            rt->title_hover = 0;
        }
    }
}

/* ---- Native ningen_debris CTitle (title00/01.area + title_p.akb 1008x512, 800x600) ---- */
static int debris_flag_set(const Ai6Runtime *rt, int flag_idx) {
    /* Binary-verified AI6WIN.exe (0x4683b0): CTitle/CCGMode/CScMode/CMusicMode/CMovieMode read
     * ONLY CFlag::bytes[idx]. NEVER OR gbytes[idx], which stores PC save-slot metadata (54 bytes x 101 slots)! */
    if (!rt || !rt->vm || flag_idx < 0) return 0;
    if ((unsigned)flag_idx < AI6_VM_BYTES_CAP && rt->vm->bytes[flag_idx] != 0) return 1;
    return 0;
}

static int debris_any_cg_unlocked(const Ai6Runtime *rt) {
    for (int f = 2000; f <= 2510; f++) {
        if (debris_flag_set(rt, f)) return 1;
    }
    return 0;
}

static int debris_any_music_unlocked(const Ai6Runtime *rt) {
    for (int f = 3110; f <= 3121; f++) {
        if (debris_flag_set(rt, f)) return 1;
    }
    return 0;
}

static int debris_any_scene_unlocked(const Ai6Runtime *rt) {
    for (int i = 0; i < AI6_DEBRIS_SCENE_COUNT; i++) {
        if (debris_flag_set(rt, k_debris_scenes[i].flag)) return 1;
    }
    return 0;
}

static int debris_any_movie_unlocked(const Ai6Runtime *rt) {
    for (int f = 3400; f < 3400 + AI6_DEBRIS_MOVIE_COUNT; f++) {
        if (debris_flag_set(rt, f)) return 1;
    }
    return 0;
}

static void update_draw_title_debris(Ai6Runtime *rt) {
    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 800) / 2;
    int oy = (H - 600) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;

    int page = (rt->title_subpage != 0) ? 1 : 0;
    const Ai6Area *area = &rt->title_area[page];
    int has_sheet = (rt->title_btn_sheet.bgra &&
                     rt->title_btn_sheet.w >= 1008 && rt->title_btn_sheet.h >= 512);
    if (has_sheet) {
        /* Logo at (0, 360, 420, 152) -> (4, 4) */
        ai6_image_blit(&rt->screen, ox + 4, oy + 4, &rt->title_btn_sheet,
                       0, 360, 420, 152, 1, 255);
    }

    static const char *k_p0_lbl[5] = { "开始游戏", "读取存档", "鉴赏模式", "结束游戏", "环境设定" };
    static const char *k_p1_lbl[5] = { "CG 鉴赏",  "音乐鉴赏", "场景回想", "影片鉴赏", "返回标题" };
    static const int k_p0_rect[5][4] = {
        {548, 406, 252, 36}, {548, 454, 252, 36}, {548, 502, 252, 36},
        {548, 550, 252, 36}, {  0, 550, 252, 36}
    };
    static const int k_p1_rect[5][4] = {
        {548, 358, 252, 36}, {548, 406, 252, 36}, {548, 454, 252, 36},
        {548, 502, 252, 36}, {548, 550, 252, 36}
    };
    /* Binary-verified AI6WIN.exe CTitle sy row table in title_p.akb (1008x512):
     * Page 0: Start=0, Load=36, Extra=72, Quit=108, Config=324
     * Page 1: CG=144, Music=180, Scene=216, Movie=252, Return=288 */
    static const int k_p0_sy[5] = { 0, 36, 72, 108, 324 };
    static const int k_p1_sy[5] = { 144, 180, 216, 252, 288 };

    int load_en = (rt->vm && !rt->vm->globals[1][53].str && rt->vm->globals[1][53].number == 1) ||
                  gaiden_any_save_exists(rt);
    int cg_en    = debris_flag_set(rt, 3100) || debris_any_cg_unlocked(rt);
    int mus_en   = debris_flag_set(rt, 3101) || debris_any_music_unlocked(rt);
    int sc_en    = debris_flag_set(rt, 3102) || debris_any_scene_unlocked(rt);
    int mov_en   = debris_flag_set(rt, 3103) || debris_any_movie_unlocked(rt);
    int extra_en = debris_flag_set(rt, 3002) || cg_en || mus_en || sc_en || mov_en;

    int en[5];
    if (page == 0) {
        en[0] = 1; en[1] = load_en; en[2] = extra_en; en[3] = 1; en[4] = 1;
    } else {
        en[0] = cg_en; en[1] = mus_en; en[2] = sc_en; en[3] = mov_en; en[4] = 1;
    }

    int btn_count = 5;
    if (rt->title_hover < 0 || rt->title_hover >= btn_count || !en[rt->title_hover]) {
        rt->title_hover = 0;
        for (int i = 0; i < btn_count; i++) {
            if (en[i]) { rt->title_hover = i; break; }
        }
    }
    if (rt->key_down) {
        for (int step = 1; step <= btn_count; step++) {
            int cand = (rt->title_hover + step) % btn_count;
            if (en[cand]) { rt->title_hover = cand; break; }
        }
    } else if (rt->key_up) {
        for (int step = 1; step <= btn_count; step++) {
            int cand = (rt->title_hover + btn_count - step) % btn_count;
            if (en[cand]) { rt->title_hover = cand; break; }
        }
    }

    int hover_id = -1;
    if (area && area->count > 0) {
        ai6_area_hit(area, mx, my, &hover_id);
    }
    if (hover_id < 0) {
        for (int i = 0; i < btn_count; i++) {
            const int *rc = page ? k_p1_rect[i] : k_p0_rect[i];
            if (pt_in(mx, my, rc[0], rc[1], rc[2], rc[3])) { hover_id = i; break; }
        }
    }
    if (hover_id >= 0 && hover_id < btn_count && en[hover_id] && (rt->mouse_moved || rt->mouse_clicked)) {
        rt->title_hover = hover_id;
    }

    for (int i = 0; i < btn_count; i++) {
        int bx, by, bw, bh;
        if (area && (uint32_t)i < area->count && area->rects[i].id == i) {
            bx = area->rects[i].left;
            by = area->rects[i].top;
            bw = area->rects[i].right - area->rects[i].left;
            bh = area->rects[i].bottom - area->rects[i].top;
        } else {
            const int *rc = page ? k_p1_rect[i] : k_p0_rect[i];
            bx = rc[0]; by = rc[1]; bw = rc[2]; bh = rc[3];
        }
        int is_hov = (en[i] && i == rt->title_hover);
        int st = !en[i] ? 3 : (is_hov ? (rt->mouse_down ? 2 : 1) : 0);
        if (has_sheet) {
            int sx = st * 252;
            int sy = page ? k_p1_sy[i] : k_p0_sy[i];
            ai6_image_blit(&rt->screen, ox + bx, oy + by, &rt->title_btn_sheet,
                           sx, sy, 252, 36, 1, 255);
        } else {
            ai6_ui_draw_rect(&rt->screen, ox + bx, oy + by, bw, bh,
                             !en[i] ? 18 : is_hov ? 185 : 26,
                             !en[i] ? 16 : is_hov ? 55  : 22,
                             !en[i] ? 24 : is_hov ? 105 : 36, 220);
            ai6_ui_draw_border(&rt->screen, ox + bx, oy + by, bw, bh,
                               en[i] ? 230 : 90, en[i] ? 180 : 80, en[i] ? 195 : 95, 200);
            draw_str_utf8(rt, ox + bx + 78, oy + by + 7, bw - 16, 18,
                          page ? k_p1_lbl[i] : k_p0_lbl[i],
                          en[i] ? 255 : 120, en[i] ? 250 : 120, en[i] ? 252 : 130);
        }
    }

    if (page == 1 && (rt->mouse_rclicked || rt->key_cancel)) {
        rt->mouse_rclicked = 0;
        rt->key_cancel = 0;
        rt->title_subpage = 0;
        rt->title_hover = 0;
        set_vm_g0_int(rt, 10, 0);
        return;
    }

    int chosen = -1;
    if (rt->mouse_clicked && hover_id >= 0 && hover_id < btn_count && en[hover_id]) {
        rt->mouse_clicked = 0;
        chosen = hover_id;
    } else if (rt->key_enter && rt->title_hover >= 0 && rt->title_hover < btn_count && en[rt->title_hover]) {
        rt->key_enter = 0;
        chosen = rt->title_hover;
    }
    if (chosen < 0) return;

    if (page == 0) {
        if (chosen == 0) { set_vm_g0_int(rt, 10, 0); ai6_vm_push_int(rt->vm, 1); rt->mode = AI6_MODE_RUNNING; }
        else if (chosen == 1) { set_vm_g0_int(rt, 10, 0); ai6_vm_push_int(rt->vm, 2); rt->mode = AI6_MODE_RUNNING; }
        else if (chosen == 2) { rt->title_subpage = 1; rt->title_hover = 0; set_vm_g0_int(rt, 10, 1); }
        else if (chosen == 3) { set_vm_g0_int(rt, 10, 0); ai6_vm_push_int(rt->vm, 4); rt->mode = AI6_MODE_RUNNING; }
        else if (chosen == 4) { set_vm_g0_int(rt, 10, 0); ai6_vm_push_int(rt->vm, 5); rt->mode = AI6_MODE_RUNNING; }
    } else {
        if (chosen >= 0 && chosen <= 3) {
            set_vm_g0_int(rt, 10, 1);
            ai6_vm_push_int(rt->vm, 10 + chosen);
            rt->mode = AI6_MODE_RUNNING;
        } else {
            rt->title_subpage = 0;
            rt->title_hover = 0;
            set_vm_g0_int(rt, 10, 0);
        }
    }
}

/* ---- Native gatenkei CTitle & COmake (title1..4.akb + title_icon.akb + omake.area) ---- */
static void update_draw_title_gatenkei(Ai6Runtime *rt) {
    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 800) / 2;
    int oy = (H - 600) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;

    if (rt->title_is_omake) {
        const Ai6Area *area = &rt->title_area[2];
        static const char *k_omake_names[6] = {
            "CG 鉴赏", "场景回想", "音乐鉴赏", "影片鉴赏", "换装间", "结局一览"
        };
        if (rt->title_hover < 0 || rt->title_hover >= 6) rt->title_hover = 0;
        if (rt->key_right) rt->title_hover = (rt->title_hover + 1) % 6;
        else if (rt->key_left) rt->title_hover = (rt->title_hover + 5) % 6;
        else if (rt->key_down) rt->title_hover = (rt->title_hover + 3) % 6;
        else if (rt->key_up) rt->title_hover = (rt->title_hover + 3) % 6;

        int hover_id = -1;
        if (area->count > 0) ai6_area_hit(area, mx, my, &hover_id);
        if (hover_id < 0) {
            for (int i = 0; i < 6; i++) {
                int col = i % 3, row = i / 3;
                if (pt_in(mx, my, 1 + col * 266, 1 + row * 299, 266, 299)) {
                    hover_id = i;
                    break;
                }
            }
        }
        if (hover_id >= 0 && hover_id < 6 && (rt->mouse_moved || rt->mouse_clicked)) {
            rt->title_hover = hover_id;
        }
        int active_id = (hover_id >= 0 && hover_id < 6) ? hover_id : rt->title_hover;
        for (int i = 0; i < 6; i++) {
            int col = i % 3, row = i / 3;
            int px = ox + 1 + col * 266, py = oy + 1 + row * 299, pw = 266, ph = 299;
            int hov = (active_id == i);
            if (hov) {
                ai6_ui_draw_rect(&rt->screen, px, py, pw, ph, 210, 80, 130, 75);
                ai6_ui_draw_border(&rt->screen, px, py, pw, ph, 255, 215, 230, 230);
            } else {
                ai6_ui_draw_border(&rt->screen, px, py, pw, ph, 140, 120, 150, 120);
            }
            ai6_ui_draw_rect(&rt->screen, px + 58, py + ph - 46, 150, 32, 16, 14, 24, 195);
            draw_str_utf8(rt, px + 88, py + ph - 40, 120, 18, k_omake_names[i], 255, 250, 252);
        }
        if (rt->mouse_rclicked || rt->key_cancel) {
            rt->mouse_rclicked = 0;
            rt->key_cancel = 0;
            rt->title_is_omake = 0;
            ai6_vm_push_int(rt->vm, -1);
            rt->mode = AI6_MODE_RUNNING;
            return;
        }
        if (rt->mouse_clicked && hover_id >= 0 && hover_id < 6) {
            rt->mouse_clicked = 0;
            rt->title_is_omake = 0;
            ai6_vm_push_int(rt->vm, hover_id);
            rt->mode = AI6_MODE_RUNNING;
        } else if (rt->key_enter) {
            rt->key_enter = 0;
            rt->title_is_omake = 0;
            ai6_vm_push_int(rt->vm, rt->title_hover);
            rt->mode = AI6_MODE_RUNNING;
        }
        return;
    }

    /* Main Title: active story background (title1..4.akb) + 4 episode panels + 4 bottom-right 78x78 icons */
    int ep_sel = rt->title_subpage & 3;
    if (rt->gatenkei_title_bg[ep_sel].bgra) {
        ai6_image_blit(&rt->screen, ox, oy, &rt->gatenkei_title_bg[ep_sel], 0, 0,
                       rt->gatenkei_title_bg[ep_sel].w, rt->gatenkei_title_bg[ep_sel].h, 0, 255);
    } else if (rt->gatenkei_title_bg[0].bgra) {
        ai6_image_blit(&rt->screen, ox, oy, &rt->gatenkei_title_bg[0], 0, 0,
                       rt->gatenkei_title_bg[0].w, rt->gatenkei_title_bg[0].h, 0, 255);
    }

    /* 8 selectable targets: 0..3 = Episodes 1..4 (group 0, id 1..4); 4..7 = Icons (group 1, id 0..3) */
    if (rt->title_hover < 0 || rt->title_hover >= 8) rt->title_hover = 0;
    if (rt->key_down || rt->key_right) rt->title_hover = (rt->title_hover + 1) % 8;
    else if (rt->key_up || rt->key_left) rt->title_hover = (rt->title_hover + 7) % 8;
    if (rt->title_hover >= 0 && rt->title_hover < 4) rt->title_subpage = rt->title_hover;

    static const char *k_ep_lbl[4] = {
        "第1章  民工女友",
        "第2章  她做过的事与我被做的事",
        "第3章  巨乳妻完全捕获计划",
        "第4章  我的妻子被那家伙NTR了"
    };
    static const char *k_icon_lbl[4] = { "开始", "读档", "鉴赏", "设定" };

    int hover_slot = -1;
    /* Story episode selector buttons along bottom-left */
    for (int i = 0; i < 4; i++) {
        int bx = 24, by = 372 + i * 52, bw = 356, bh = 42;
        if (pt_in(mx, my, bx, by, bw, bh)) {
            hover_slot = i;
            if (rt->mouse_moved || rt->mouse_clicked) {
                rt->title_hover = i;
                rt->title_subpage = i;
            }
        }
        int is_hov = (rt->title_hover == i);
        ai6_ui_draw_rect(&rt->screen, ox + bx, oy + by, bw, bh,
                         is_hov ? 195 : 18, is_hov ? 55 : 16, is_hov ? 105 : 28, is_hov ? 225 : 195);
        ai6_ui_draw_border(&rt->screen, ox + bx, oy + by, bw, bh,
                           is_hov ? 255 : 195, is_hov ? 210 : 165, is_hov ? 225 : 185, 220);
        draw_str_utf8(rt, ox + bx + 16, oy + by + 10, bw - 28, 18, k_ep_lbl[i], 255, 250, 252);
    }

    /* 4 action icons (78x78) along bottom-right */
    int has_icons = (rt->gatenkei_title_icon.bgra &&
                     rt->gatenkei_title_icon.w >= 78 && rt->gatenkei_title_icon.h >= 78);
    for (int i = 0; i < 4; i++) {
        int ix = 446 + i * 86, iy = 500, iw = 78, ih = 78;
        if (pt_in(mx, my, ix, iy, iw, ih)) {
            hover_slot = 4 + i;
            if (rt->mouse_moved || rt->mouse_clicked) rt->title_hover = 4 + i;
        }
        int is_hov = (rt->title_hover == 4 + i);
        int st = is_hov ? (rt->mouse_down ? 2 : 1) : 0;
        int blitted = 0;
        if (has_icons) {
            /* title_icon.akb is 234x312: 3 columns (normal/hover/disabled) x 4 rows (最/途/お/危) */
            int sx = st * 78;
            int sy = i * 78;
            if (sx + 78 <= rt->gatenkei_title_icon.w && sy + 78 <= rt->gatenkei_title_icon.h) {
                ai6_image_blit(&rt->screen, ox + ix, oy + iy, &rt->gatenkei_title_icon,
                               sx, sy, 78, 78, 1, 255);
                blitted = 1;
            }
        }
        if (!blitted) {
            ai6_ui_draw_rect(&rt->screen, ox + ix, oy + iy, iw, ih,
                             is_hov ? 195 : 22, is_hov ? 55 : 18, is_hov ? 105 : 32, 220);
            ai6_ui_draw_border(&rt->screen, ox + ix, oy + iy, iw, ih, 235, 185, 205, 220);
            draw_str_utf8(rt, ox + ix + 20, oy + iy + 28, iw - 12, 18, k_icon_lbl[i], 255, 250, 252);
        }
    }

    int chosen = -1;
    if (rt->mouse_clicked && hover_slot >= 0) {
        rt->mouse_clicked = 0;
        chosen = hover_slot;
    } else if (rt->key_enter) {
        rt->key_enter = 0;
        chosen = rt->title_hover;
    }
    if (chosen < 0) return;

    int ret = (chosen < 4) ? (chosen + 1) : ((1 << 8) | (chosen - 4));
    ai6_vm_push_int(rt->vm, ret);
    rt->mode = AI6_MODE_RUNNING;
}

/* ---- Native MARO1 / MARO2 / MARO3 CTitle (title_p.akb / title2_p.akb + title.area / title01.area) ---- */
static void update_draw_title_maro(Ai6Runtime *rt) {
    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 1024) / 2;
    int oy = (H - 768) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;

    int is_m3 = (rt->profile == AI6_PROFILE_MARO3);
    int page = (rt->title_subpage != 0) ? 1 : 0;
    const Ai6Area *area = (is_m3 && page == 1 && rt->title_area[1].count > 0)
                          ? &rt->title_area[1] : &rt->title_area[0];

    static const char *k_m12_p0[4] = { "开始游戏", "读取存档", "鉴赏模式", "结束游戏" };
    static const char *k_m12_p1[5] = { "CG 鉴赏",  "场景回想", "音乐鉴赏", "影片鉴赏", "返回标题" };
    static const char *k_m3_p1[8]  = {
        "CG 鉴赏", "场景回想", "音乐鉴赏", "影片鉴赏", "更衣室 1", "更衣室 2", "更衣室 3", "返回标题"
    };

    int btn_count = is_m3 ? (page ? 8 : 4) : (page ? 5 : 4);
    if (rt->title_hover < 0 || rt->title_hover >= btn_count) rt->title_hover = 0;
    if (rt->key_down) rt->title_hover = (rt->title_hover + 1) % btn_count;
    else if (rt->key_up) rt->title_hover = (rt->title_hover + btn_count - 1) % btn_count;

    int hover_id = -1;
    if (area && area->count > 0) {
        int hit = -1;
        if (ai6_area_hit(area, mx, my, &hit) >= 0 && hit >= 0 && hit < btn_count) {
            hover_id = hit;
        }
    }
    if (hover_id < 0) {
        int base_x = is_m3 ? 708 : 643;
        int base_y = is_m3 ? (page ? 302 : 530) : 345;
        for (int i = 0; i < btn_count; i++) {
            if (pt_in(mx, my, base_x, base_y + i * 57, 296, 47)) { hover_id = i; break; }
        }
    }
    if (hover_id >= 0 && (rt->mouse_moved || rt->mouse_clicked)) {
        rt->title_hover = hover_id;
    }

    const Ai6Image *sheet = &rt->title_btn_sheet;
    for (int i = 0; i < btn_count; i++) {
        int bx, by, bw = 296, bh = 47;
        if (area && (uint32_t)i < area->count) {
            bx = area->rects[i].left;
            by = area->rects[i].top;
            bw = area->rects[i].right - area->rects[i].left;
            bh = area->rects[i].bottom - area->rects[i].top;
        } else {
            bx = is_m3 ? 708 : 643;
            by = (is_m3 ? (page ? 302 : 530) : 345) + i * 57;
        }
        int is_hov = (i == rt->title_hover);
        int st = is_hov ? (rt->mouse_down ? 2 : 1) : 0;
        int blitted = 0;
        if (sheet->bgra && bw > 0 && bh > 0) {
            /* Standard MARO title_p.akb / title2_p.akb: 296px columns per state or per page */
            int row_idx = page ? ((is_m3 ? 4 : 4) + i) : i;
            if (sheet->w >= bw * 3 && (row_idx + 1) * bh <= sheet->h) {
                ai6_image_blit(&rt->screen, ox + bx, oy + by, sheet,
                               st * bw, row_idx * bh, bw, bh, 1, 255);
                blitted = 1;
            } else if (sheet->w >= bw * 2 && ((i * 3 + st + 1) * bh) <= sheet->h) {
                int sx = page ? bw : 0;
                int sy = (i * 3 + st) * bh;
                ai6_image_blit(&rt->screen, ox + bx, oy + by, sheet, sx, sy, bw, bh, 1, 255);
                blitted = 1;
            }
        }
        if (!blitted) {
            const char *lbl = page ? (is_m3 ? k_m3_p1[i] : k_m12_p1[i]) : k_m12_p0[i];
            ai6_ui_draw_rect(&rt->screen, ox + bx, oy + by, bw, bh,
                             is_hov ? 195 : 24, is_hov ? 55 : 20, is_hov ? 105 : 34, 220);
            ai6_ui_draw_border(&rt->screen, ox + bx, oy + by, bw, bh, 235, 185, 205, 220);
            draw_str_utf8(rt, ox + bx + 98, oy + by + 12, bw - 24, 20, lbl, 255, 250, 252);
        }
    }

    if (page == 1 && (rt->mouse_rclicked || rt->key_cancel)) {
        rt->mouse_rclicked = 0;
        rt->key_cancel = 0;
        rt->title_subpage = 0;
        rt->title_hover = 0;
        set_vm_g0_int(rt, 2, 0);
        return;
    }

    int chosen = -1;
    if (rt->mouse_clicked && hover_id >= 0) {
        rt->mouse_clicked = 0;
        chosen = hover_id;
    } else if (rt->key_enter) {
        rt->key_enter = 0;
        chosen = rt->title_hover;
    }
    if (chosen < 0) return;

    if (page == 0) {
        if (chosen == 2) {
            /* Omake / Extra page */
            rt->title_subpage = 1;
            rt->title_hover = 0;
            set_vm_g0_int(rt, 2, 1);
        } else {
            set_vm_g0_int(rt, 2, 0);
            ai6_vm_push_int(rt->vm, chosen + 1);
            rt->mode = AI6_MODE_RUNNING;
        }
    } else {
        int back_idx = is_m3 ? 7 : 4;
        if (chosen == back_idx) {
            rt->title_subpage = 0;
            rt->title_hover = 0;
            set_vm_g0_int(rt, 2, 0);
        } else {
            set_vm_g0_int(rt, 2, 1);
            ai6_vm_push_int(rt->vm, chosen + 1);
            rt->mode = AI6_MODE_RUNNING;
        }
    }
}

/* ---- Native otto_no_mae CTitleTop / CTitleWaka / CExTitle ---- */
static void update_draw_title_otto(Ai6Runtime *rt) {
    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 800) / 2;
    int oy = (H - 600) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;

    if (rt->title_is_omake) {
        const Ai6Area *area = &rt->title_area[1];
        const Ai6Image *sel_sheet = &rt->title_btn_sheet;
        int valid_ids[32];
        int valid_cnt = 0;
        for (uint32_t i = 0; i < area->count && valid_cnt < 32; i++) {
            if (area->rects[i].id >= 0) valid_ids[valid_cnt++] = area->rects[i].id;
        }
        if (valid_cnt > 0) {
            if (rt->title_hover < 0 || rt->title_hover >= valid_cnt) rt->title_hover = 0;
            if (rt->key_right || rt->key_down) rt->title_hover = (rt->title_hover + 1) % valid_cnt;
            else if (rt->key_left || rt->key_up) rt->title_hover = (rt->title_hover + valid_cnt - 1) % valid_cnt;
        }
        int hover_id = -1;
        if (area->count > 0) ai6_area_hit(area, mx, my, &hover_id);
        if (hover_id >= 0 && (rt->mouse_moved || rt->mouse_clicked)) {
            for (int k = 0; k < valid_cnt; k++) {
                if (valid_ids[k] == hover_id) { rt->title_hover = k; break; }
            }
        }
        int active_id = (hover_id >= 0) ? hover_id : ((valid_cnt > 0 && rt->title_hover >= 0 && rt->title_hover < valid_cnt) ? valid_ids[rt->title_hover] : -1);
        for (uint32_t i = 0; i < area->count; i++) {
            const Ai6AreaRect *r = &area->rects[i];
            if (r->id < 0) continue;
            int hov = (r->id == active_id);
            int st = hov ? (rt->mouse_down ? 2 : 1) : 0;
            int bw = r->right - r->left;
            int bh = r->bottom - r->top;
            int blitted = 0;
            /* top_sel_p.akb is 1208x1296: 4 states across; rows at y=176(id=0),416(id=1),656(id=256),896(id=257) 238x240; y=1136(id=512) 302x160 */
            if (sel_sheet->bgra && sel_sheet->w >= 1208 && sel_sheet->h >= 1296) {
                int sy = -1, cw = 238, ch = 240;
                if (r->id == 0)        { sy = 176; }
                else if (r->id == 1)   { sy = 416; }
                else if (r->id == 256) { sy = 656; }
                else if (r->id == 257) { sy = 896; }
                else if (r->id == 512) { sy = 1136; cw = 302; ch = 160; }
                if (sy >= 0) {
                    ai6_image_blit(&rt->screen, ox + r->left, oy + r->top,
                                   sel_sheet, st * cw, sy, cw, ch, 1, 255);
                    blitted = 1;
                }
            }
            if (!blitted) {
                ai6_ui_draw_border(&rt->screen, ox + r->left, oy + r->top, bw, bh,
                                   hov ? 255 : 180, hov ? 210 : 160, hov ? 120 : 185, hov ? 230 : 130);
            }
        }
        draw_str_utf8(rt, ox + 20, oy + 566, 260, 16, "右键 / 返回键 退出特典", 240, 230, 245);
        if (rt->mouse_rclicked || rt->key_cancel) {
            rt->mouse_rclicked = 0;
            rt->key_cancel = 0;
            rt->title_is_omake = 0;
            ai6_vm_push_int(rt->vm, -1);
            rt->mode = AI6_MODE_RUNNING;
            return;
        }
        if (rt->mouse_clicked && hover_id >= 0) {
            rt->mouse_clicked = 0;
            rt->title_is_omake = 0;
            ai6_vm_push_int(rt->vm, hover_id);
            rt->mode = AI6_MODE_RUNNING;
        } else if (rt->key_enter && active_id >= 0) {
            rt->key_enter = 0;
            rt->title_is_omake = 0;
            ai6_vm_push_int(rt->vm, active_id);
            rt->mode = AI6_MODE_RUNNING;
        }
        return;
    }

    int sg = rt->vm ? (int)rt->vm->bytes[4095] : 0;
    const Ai6Area *area = &rt->title_area[0];
    const Ai6Image *sheet = &rt->title_btn_sheet;

    if (sg == 0) {
        /* CTitleTop: 4 buttons (0=Otto, 1=Waka, 2=Extra, 3=Exit) -> pushes 1..4 */
        static const char *k_top_lbl[4] = {
            "夫の前で犯されて… (人妻篇)",
            "若妻万華鏡 (若妻篇)",
            "特典鉴赏",
            "结束游戏"
        };
        static const int k_top_rect[4][4] = {
            {  0, 472, 568, 124 },
            {274,   4, 484, 124 },
            {584, 496, 204,  43 },
            {584, 544, 204,  44 }
        };
        int btn_count = 4;
        if (rt->title_hover < 0 || rt->title_hover >= btn_count) rt->title_hover = 0;
        if (rt->key_down || rt->key_right) rt->title_hover = (rt->title_hover + 1) % btn_count;
        else if (rt->key_up || rt->key_left) rt->title_hover = (rt->title_hover + btn_count - 1) % btn_count;

        int hover_id = -1;
        if (area->count > 0) ai6_area_hit(area, mx, my, &hover_id);
        if (hover_id < 0) {
            for (int i = 0; i < btn_count; i++) {
                if (pt_in(mx, my, k_top_rect[i][0], k_top_rect[i][1], k_top_rect[i][2], k_top_rect[i][3])) {
                    hover_id = i; break;
                }
            }
        }
        if (hover_id >= 0 && hover_id < btn_count && (rt->mouse_moved || rt->mouse_clicked)) {
            rt->title_hover = hover_id;
        }

        for (int i = 0; i < btn_count; i++) {
            int bx = k_top_rect[i][0], by = k_top_rect[i][1], bw = k_top_rect[i][2], bh = k_top_rect[i][3];
            for (uint32_t j = 0; j < area->count; j++) {
                if (area->rects[j].id == i) {
                    bx = area->rects[j].left; by = area->rects[j].top;
                    bw = area->rects[j].right - area->rects[j].left;
                    bh = area->rects[j].bottom - area->rects[j].top;
                    break;
                }
            }
            int is_hov = (i == rt->title_hover);
            int st = is_hov ? (rt->mouse_down ? 2 : 1) : 0;
            int blitted = 0;
            /* top_p.akb is 692x756:
             *   id=0 (夫の前で): x=0, y=st*124, 568x124 (3 states)
             *   id=1 (若妻万華鏡): x=0, y=372+st*124, 484x124 (3 states)
             *   id=2 (付録): x=484, y=372+st*48, 208x48 (4 states)
             *   id=3 (ゲームを終了する): x=484, y=564+st*48, 208x48 (4 states) */
            if (sheet->bgra && sheet->w >= 692 && sheet->h >= 756) {
                if (i == 0) {
                    ai6_image_blit(&rt->screen, ox + bx, oy + by, sheet, 0, st * 124, 568, 124, 1, 255);
                    blitted = 1;
                } else if (i == 1) {
                    ai6_image_blit(&rt->screen, ox + bx, oy + by, sheet, 0, 372 + st * 124, 484, 124, 1, 255);
                    blitted = 1;
                } else if (i == 2) {
                    ai6_image_blit(&rt->screen, ox + bx - 2, oy + by - 2, sheet, 484, 372 + st * 48, 208, 48, 1, 255);
                    blitted = 1;
                } else if (i == 3) {
                    ai6_image_blit(&rt->screen, ox + bx - 2, oy + by - 2, sheet, 484, 564 + st * 48, 208, 48, 1, 255);
                    blitted = 1;
                }
            }
            if (!blitted) {
                if (i < 2) {
                    if (is_hov) {
                        ai6_ui_draw_rect(&rt->screen, ox + bx, oy + by, bw, bh, 220, 85, 130, 55);
                        ai6_ui_draw_border(&rt->screen, ox + bx, oy + by, bw, bh, 255, 220, 140, 235);
                    } else {
                        ai6_ui_draw_border(&rt->screen, ox + bx, oy + by, bw, bh, 210, 180, 195, 110);
                    }
                } else {
                    ai6_ui_draw_rect(&rt->screen, ox + bx, oy + by, bw, bh,
                                     is_hov ? 195 : 24, is_hov ? 55 : 20, is_hov ? 105 : 36, 215);
                    ai6_ui_draw_border(&rt->screen, ox + bx, oy + by, bw, bh, 235, 185, 205, 210);
                    draw_str_utf8(rt, ox + bx + 62, oy + by + 11, bw - 20, 18, k_top_lbl[i], 255, 250, 252);
                }
            }
        }

        int chosen = -1;
        if (rt->mouse_clicked && hover_id >= 0 && hover_id < btn_count) {
            rt->mouse_clicked = 0;
            chosen = hover_id;
        } else if (rt->key_enter) {
            rt->key_enter = 0;
            chosen = rt->title_hover;
        }
        if (chosen >= 0) {
            if (chosen == 3) {
                rt->prev_mode = AI6_MODE_TITLE;
                rt->ui_confirm_kind = 0;
                rt->ui_confirm_hover = 1;
                rt->mode = AI6_MODE_CONFIRM_EXIT;
            } else {
                ai6_vm_push_int(rt->vm, chosen + 1);
                rt->mode = AI6_MODE_RUNNING;
            }
        }
        return;
    }

    /* CTitleWaka (sg==1) / CTitleOtto (sg==2): 5 buttons 203x43 at (584, 352 + i*48) -> pushes 1..5 */
    static const char *k_sub_lbl[5] = { "开始游戏", "读取存档", "特典鉴赏", "返回选作", "结束游戏" };
    int btn_count = 5;
    if (rt->title_hover < 0 || rt->title_hover >= btn_count) rt->title_hover = 0;
    if (rt->key_down) rt->title_hover = (rt->title_hover + 1) % btn_count;
    else if (rt->key_up) rt->title_hover = (rt->title_hover + btn_count - 1) % btn_count;

    int hover_id = -1;
    if (area->count > 0) ai6_area_hit(area, mx, my, &hover_id);
    if (hover_id < 0) {
        for (int i = 0; i < btn_count; i++) {
            if (pt_in(mx, my, 584, 352 + i * 48, 203, 43)) { hover_id = i; break; }
        }
    }
    if (hover_id >= 0 && hover_id < btn_count && (rt->mouse_moved || rt->mouse_clicked)) {
        rt->title_hover = hover_id;
    }

    for (int i = 0; i < btn_count; i++) {
        int bx = 584, by = 352 + i * 48, bw = 203, bh = 43;
        if ((uint32_t)i < area->count && area->rects[i].id == i) {
            bx = area->rects[i].left; by = area->rects[i].top;
            bw = area->rects[i].right - area->rects[i].left;
            bh = area->rects[i].bottom - area->rects[i].top;
        }
        int is_hov = (i == rt->title_hover);
        int st = is_hov ? (rt->mouse_down ? 2 : 1) : 0;
        int blitted = 0;
        if (sheet->bgra && bw > 0 && bh > 0) {
            /* waka_title_p.akb & otto_title_p.akb are 832x240: 4 cols x 5 rows of 208x48 */
            if (sheet->w == 832 && sheet->h == 240 && i < 5) {
                ai6_image_blit(&rt->screen, ox + bx - 2, oy + by - 2, sheet, st * 208, i * 48, 208, 48, 1, 255);
                blitted = 1;
            } else if (sheet->w >= bw * 3 && (i + 1) * bh <= sheet->h) {
                ai6_image_blit(&rt->screen, ox + bx, oy + by, sheet, st * bw, i * bh, bw, bh, 1, 255);
                blitted = 1;
            } else if (sheet->w >= bw && ((i * 3 + st + 1) * bh) <= sheet->h) {
                ai6_image_blit(&rt->screen, ox + bx, oy + by, sheet, 0, (i * 3 + st) * bh, bw, bh, 1, 255);
                blitted = 1;
            }
        }
        if (!blitted) {
            ai6_ui_draw_rect(&rt->screen, ox + bx, oy + by, bw, bh,
                             is_hov ? 195 : 24, is_hov ? 55 : 20, is_hov ? 105 : 36, 220);
            ai6_ui_draw_border(&rt->screen, ox + bx, oy + by, bw, bh, 235, 185, 205, 210);
            draw_str_utf8(rt, ox + bx + 60, oy + by + 11, bw - 20, 18, k_sub_lbl[i], 255, 250, 252);
        }
    }

    int chosen = -1;
    if (rt->mouse_clicked && hover_id >= 0 && hover_id < btn_count) {
        rt->mouse_clicked = 0;
        chosen = hover_id;
    } else if (rt->key_enter) {
        rt->key_enter = 0;
        chosen = rt->title_hover;
    }
    if (chosen < 0) return;

    if (chosen == 1) {
        title_open_load_modal(rt);
    } else if (chosen == 4) {
        rt->prev_mode = AI6_MODE_TITLE;
        rt->ui_confirm_kind = 0;
        rt->ui_confirm_hover = 1;
        rt->mode = AI6_MODE_CONFIRM_EXIT;
    } else {
        ai6_vm_push_int(rt->vm, chosen + 1);
        rt->mode = AI6_MODE_RUNNING;
    }
}

/* ---- Native words_worth CTitle (title.akb 640x480 + title_bt.akb 1136x600) ---- */
static void update_draw_title_ww(Ai6Runtime *rt) {
    int W = rt->screen.w, H = rt->screen.h;
    int is_extra = (rt->title_subpage != 0);
    static const char *k_main_lbl[5]  = { "开始游戏", "读取存档", "乃々乃番外", "鉴赏模式", "结束游戏" };
    static const char *k_extra_lbl[4] = { "场景回想", "CG 鉴赏",  "音乐 / 制作", "返回主菜单" };
    /* Native title_bt.akb (1136x600 = 4 cols x 284w): exact row (sy, sh) for Main 0..4 and Extra 5..8 */
    static const int k_bt_main[5][2]  = { {0, 28}, {29, 35}, {65, 35}, {101, 35}, {137, 35} };
    static const int k_bt_extra[4][2] = { {173, 31}, {205, 35}, {241, 35}, {277, 35} };
    int btn_count = is_extra ? 4 : 5;

    if (rt->title_hover < 0 || rt->title_hover >= btn_count) rt->title_hover = 0;
    if (rt->key_down) rt->title_hover = (rt->title_hover + 1) % btn_count;
    else if (rt->key_up) rt->title_hover = (rt->title_hover + btn_count - 1) % btn_count;

    const Ai6Image *bt = &rt->title_btn_sheet;
    int has_bt = (bt->bgra && bt->w >= 1136 && bt->h >= 320);
    int bw = has_bt ? 284 : 220;
    int bh = 36, gap = 6;
    int total_h = btn_count * bh + (btn_count - 1) * gap;
    int bx = (W - bw) / 2;
    int by = H - total_h - 24;
    if (by < 16) by = 16;

    /* First pass: hit-test all buttons BEFORE drawing so only one button highlights */
    int hover_id = -1;
    for (int i = 0; i < btn_count; i++) {
        int y = by + i * (bh + gap);
        if (pt_in(rt->mouse_x, rt->mouse_y, bx, y, bw, bh)) {
            hover_id = i;
            if (rt->mouse_moved || rt->mouse_clicked) rt->title_hover = i;
            break;
        }
    }

    for (int i = 0; i < btn_count; i++) {
        int y = by + i * (bh + gap);
        int is_hov = (i == rt->title_hover);
        if (has_bt) {
            int st = is_hov ? (rt->mouse_down ? 2 : 1) : 0;
            int sy = is_extra ? k_bt_extra[i][0] : k_bt_main[i][0];
            int sh = is_extra ? k_bt_extra[i][1] : k_bt_main[i][1];
            int dy = y + (bh - sh) / 2;
            ai6_image_blit(&rt->screen, bx, dy, bt, st * 284, sy, 284, sh, 0, 235);
            ai6_ui_draw_border(&rt->screen, bx, dy, 284, sh,
                               is_hov ? 255 : 190, is_hov ? 235 : 210, is_hov ? 160 : 245,
                               is_hov ? 240 : 150);
        } else {
            ai6_ui_draw_rect(&rt->screen, bx, y, bw, bh,
                             is_hov ? 185 : 18, is_hov ? 50 : 18, is_hov ? 98 : 34, 215);
            ai6_ui_draw_border(&rt->screen, bx, y, bw, bh,
                               is_hov ? 255 : 205, is_hov ? 215 : 175, is_hov ? 150 : 190, 220);
            const char *lbl = is_extra ? k_extra_lbl[i] : k_main_lbl[i];
            draw_str_utf8(rt, bx + 62, y + 8, bw - 20, 17, lbl, 255, 250, 252);
        }
    }

    if (is_extra && (rt->mouse_rclicked || rt->key_cancel)) {
        rt->mouse_rclicked = 0;
        rt->key_cancel = 0;
        rt->title_subpage = 0;
        rt->title_hover = 0;
        set_vm_g0_int(rt, 21, 0);
        return;
    }

    int chosen = -1;
    if (rt->mouse_clicked && hover_id >= 0) {
        rt->mouse_clicked = 0;
        chosen = hover_id;
    } else if (rt->key_enter) {
        rt->key_enter = 0;
        chosen = rt->title_hover;
    }
    if (chosen < 0) return;

    if (!is_extra) {
        if (chosen == 1) {
            title_open_load_modal(rt);
        } else if (chosen == 3) {
            rt->title_subpage = 1;
            rt->title_hover = 0;
            set_vm_g0_int(rt, 21, 1);
        } else {
            set_vm_g0_int(rt, 21, 0);
            ai6_vm_push_int(rt->vm, chosen + 1);
            rt->mode = AI6_MODE_RUNNING;
        }
    } else {
        if (chosen == 3) {
            rt->title_subpage = 0;
            rt->title_hover = 0;
            set_vm_g0_int(rt, 21, 0);
        } else {
            set_vm_g0_int(rt, 21, 1);
            ai6_vm_push_int(rt->vm, chosen + 1);
            rt->mode = AI6_MODE_RUNNING;
        }
    }
}

static void update_draw_title(Ai6Runtime *rt) {
    if (rt->profile == AI6_PROFILE_BINIKU_GAIDEN || rt->is_biniku_gaiden) {
        update_draw_title_gaiden(rt);
        return;
    }
    if (rt->profile == AI6_PROFILE_KAWA2) {
        update_draw_title_kawa2(rt);
        return;
    }
    if (rt->profile == AI6_PROFILE_DEBRIS) {
        update_draw_title_debris(rt);
        return;
    }
    if (rt->profile == AI6_PROFILE_GATENKEI) {
        update_draw_title_gatenkei(rt);
        return;
    }
    if (rt->profile == AI6_PROFILE_MARO1 || rt->profile == AI6_PROFILE_MARO2 ||
        rt->profile == AI6_PROFILE_MARO3) {
        update_draw_title_maro(rt);
        return;
    }
    if (rt->profile == AI6_PROFILE_OTTO) {
        update_draw_title_otto(rt);
        return;
    }
    if (rt->profile == AI6_PROFILE_WORDS_WORTH) {
        update_draw_title_ww(rt);
        return;
    }
    static const char *k_main_labels[5]   = { "开始游戏", "读取存档", "鉴赏模式", "结束游戏", "环境设定" };
    static const char *k_extra_labels[4]  = { "CG 鉴赏", "音乐鉴赏", "场景回想", "返回标题" };
    static const char *k_bangai_labels[2] = { "开始番外", "返回标题" };

    /* arg0==0: main title (title_00 + title_p1 left)
     * arg0==1: extra menu (title_00 + title_p1 right)
     * arg0==2: bangai menu (title_01 + title_p2) */
    const Ai6Area *area   = (rt->title_arg0 == 2) ? &rt->title_area[1] : &rt->title_area[0];
    const Ai6Image *sheet = (rt->title_arg0 == 2) ? &rt->title_btn2 : &rt->title_btn1;
    int W = rt->screen.w, H = rt->screen.h;
    int hover_id = -1;
    int hover_rect = -1;

    /* Count valid clickable buttons in native area */
    int valid_ids[32];
    int btn_count = 0;
    for (uint32_t i = 0; i < area->count && btn_count < 32; i++) {
        if (area->rects[i].id >= 0) {
            valid_ids[btn_count++] = area->rects[i].id;
        }
    }

    if (btn_count > 0) {
        if (rt->title_hover < 0 || rt->title_hover >= btn_count) rt->title_hover = 0;
        if (rt->key_down) {
            rt->title_hover = (rt->title_hover + 1) % btn_count;
        } else if (rt->key_up) {
            rt->title_hover = (rt->title_hover + btn_count - 1) % btn_count;
        }
        hover_rect = ai6_area_hit(area, rt->mouse_x, rt->mouse_y, &hover_id);
        int btn_slot = 0;
        for (uint32_t i = 0; i < area->count; i++) {
            const Ai6AreaRect *r = &area->rects[i];
            if (r->id < 0) continue;
            if ((int)i == hover_rect && (rt->mouse_moved || rt->mouse_clicked)) {
                rt->title_hover = btn_slot;
            }
            int rw = r->right - r->left;
            int rh = r->bottom - r->top;
            int is_hov = (btn_slot == rt->title_hover);
            int blitted = 0;
            if (sheet->bgra && rw > 0 && rh > 0) {
                if (rt->title_arg0 == 2 && (btn_slot + 1) * rw <= sheet->w && 2 * rh <= sheet->h) {
                    int sx = btn_slot * rw;
                    int sy = (is_hov ? 1 : 0) * rh;
                    ai6_image_blit(&rt->screen, r->left, r->top, sheet, sx, sy, rw, rh, 1, 255);
                    blitted = 1;
                } else if (rt->title_arg0 != 2 && (btn_slot * 4 + 2) * rh <= sheet->h) {
                    int sx = (rt->title_arg0 == 1 && rw * 2 <= sheet->w) ? rw : 0;
                    int sy = (btn_slot * 4 + (is_hov ? 1 : 0)) * rh;
                    ai6_image_blit(&rt->screen, r->left, r->top, sheet, sx, sy, rw, rh, 1, 255);
                    blitted = 1;
                }
            }
            if (!blitted) {
                const char *lbl = "选项";
                if (rt->title_arg0 == 2 && r->id >= 0 && r->id < 2) lbl = k_bangai_labels[r->id];
                else if (rt->title_arg0 == 1 && r->id >= 0 && r->id < 4) lbl = k_extra_labels[r->id];
                else if (r->id >= 0 && r->id < 5) lbl = k_main_labels[r->id];
                ai6_ui_draw_rect(&rt->screen, r->left, r->top, rw, rh,
                                 is_hov ? 210 : 28, is_hov ? 65 : 22, is_hov ? 120 : 38, 210);
                ai6_ui_draw_border(&rt->screen, r->left, r->top, rw, rh, 240, 180, 200, 200);
                draw_str_utf8(rt, r->left + 20, r->top + 10, rw - 40, 20, lbl, 255, 250, 252);
            }
            btn_slot++;
        }
    } else {
        /* Fallback touchable title menu for games without title_00.area */
        btn_count = (rt->title_arg0 == 2) ? 2 : (rt->title_arg0 == 1) ? 4 : 5;
        for (int i = 0; i < btn_count; i++) valid_ids[i] = i;
        if (rt->title_hover < 0 || rt->title_hover >= btn_count) rt->title_hover = 0;
        if (rt->key_down) {
            rt->title_hover = (rt->title_hover + 1) % btn_count;
        } else if (rt->key_up) {
            rt->title_hover = (rt->title_hover + btn_count - 1) % btn_count;
        }
        int bw = (W * 34) / 100;
        if (bw < 180) bw = 180;
        if (bw > 280) bw = 280;
        int bh = (H * 40) / 600;
        if (bh < 32) bh = 32;
        if (bh > 46) bh = 46;
        int gap = (H < 500) ? 8 : 10;
        int total_h = btn_count * bh + (btn_count - 1) * gap;
        int bx = (W - bw) / 2;
        int by = H - total_h - (H / 10);
        if (by < 24) by = 24;
        int fsz = (bh < 36) ? 16 : 20;

        for (int i = 0; i < btn_count; i++) {
            int y = by + i * (bh + gap);
            if (pt_in(rt->mouse_x, rt->mouse_y, bx, y, bw, bh)) {
                hover_id = i;
                if (rt->mouse_moved || rt->mouse_clicked) {
                    rt->title_hover = i;
                }
            }
            int is_hov = (rt->title_hover == i);
            const char *lbl = (rt->title_arg0 == 2) ? k_bangai_labels[i]
                            : (rt->title_arg0 == 1) ? k_extra_labels[i]
                            : k_main_labels[i];
            ai6_ui_draw_rect(&rt->screen, bx, y, bw, bh,
                             is_hov ? 205 : 22, is_hov ? 60 : 18, is_hov ? 118 : 34, 215);
            ai6_ui_draw_border(&rt->screen, bx, y, bw, bh,
                               is_hov ? 255 : 200, is_hov ? 210 : 160, is_hov ? 230 : 185, 210);
            int tx = bx + (bw - fsz * 4) / 2;
            if (tx < bx + 12) tx = bx + 12;
            draw_str_utf8(rt, tx, y + (bh - fsz) / 2 - 2, bw - 24, fsz, lbl, 255, 250, 252);
        }
    }

    if (rt->title_arg0 != 0 && (rt->mouse_rclicked || rt->key_cancel)) {
        rt->mouse_rclicked = 0;
        rt->key_cancel = 0;
        ai6_vm_push_int(rt->vm, -1);
        rt->mode = AI6_MODE_RUNNING;
        return;
    }

    if (rt->mouse_clicked && hover_id >= 0) {
        rt->mouse_clicked = 0;
        ai6_vm_push_int(rt->vm, hover_id + 1);
        rt->mode = AI6_MODE_RUNNING;
    } else if (rt->key_enter) {
        int sel_id = 0;
        if (rt->title_hover >= 0 && rt->title_hover < btn_count) {
            sel_id = valid_ids[rt->title_hover];
        } else if (hover_id >= 0) {
            sel_id = hover_id;
        } else if (btn_count > 0) {
            sel_id = valid_ids[0];
        }
        rt->key_enter = 0;
        ai6_vm_push_int(rt->vm, sel_id + 1);
        rt->mode = AI6_MODE_RUNNING;
    }
}

/* ---- Choices (CNormalSelect) ---- */

static void update_draw_choice(Ai6Runtime *rt) {
    int count = rt->choice_count;
    if (count <= 0) { ai6_vm_push_int(rt->vm, 0); rt->mode = AI6_MODE_RUNNING; return; }
    int W = rt->screen.w, H = rt->screen.h;
    int mbx, mby, mbw, mbh;
    calc_msg_box(W, H, &mbx, &mby, &mbw, &mbh);

    /* Keep choice buttons strictly above message box & toolbar */
    int top_pad = 12;
    int limit_bottom = (rt->msg_visible && !rt->msg_hide_ui && rt->cur_text[0]) ? (mby - 8) : (H - 16);
    if (limit_bottom < top_pad + 64) limit_bottom = top_pad + 64;
    int avail_h = limit_bottom - top_pad;

    int bw = (W * 68) / 100;
    if (bw > 560) bw = 560;
    if (bw < 260) bw = 260;
    if (bw > W - 24) bw = W - 24;
    int bh = (H < 520) ? 36 : 44;
    int gap = (H < 520) ? 8 : 12;

    if (rt->choice_hover < 0 || rt->choice_hover >= count) rt->choice_hover = 0;
    if (rt->key_up) rt->choice_hover = (rt->choice_hover + count - 1) % count;
    if (rt->key_down) rt->choice_hover = (rt->choice_hover + 1) % count;

    int start_idx = 0;
    int vis_count = count;
    int paginated = 0;
    int total_h = count * bh + (count - 1) * gap;
    if (total_h > avail_h) {
        gap = 6;
        bh = (avail_h - (count - 1) * gap) / count;
        if (bh < 26) {
            gap = 4;
            bh = 26;
            /* Reserve 30px at bottom of choice area for pagination buttons */
            int page_avail = avail_h - 30;
            if (page_avail < bh) page_avail = bh;
            vis_count = (page_avail + gap) / (bh + gap);
            if (vis_count < 1) vis_count = 1;
            if (vis_count < count) {
                paginated = 1;
                int page = rt->choice_hover / vis_count;
                start_idx = page * vis_count;
                if (start_idx + vis_count > count) vis_count = count - start_idx;
            } else {
                vis_count = count;
            }
        }
        total_h = vis_count * bh + (vis_count - 1) * gap;
    }

    int bx = (W - bw) / 2;
    int block_h = total_h + (paginated ? 30 : 0);
    int by = top_pad + (avail_h - block_h) / 2;
    if (by < top_pad) by = top_pad;

    int fsz = (bh < 30) ? 14 : (bh < 36) ? 16 : (H < 520 ? 17 : 20);
    for (int vi = 0; vi < vis_count; vi++) {
        int i = start_idx + vi;
        int y = by + vi * (bh + gap);
        if ((rt->mouse_moved || rt->mouse_clicked) && pt_in(rt->mouse_x, rt->mouse_y, bx, y, bw, bh)) {
            rt->choice_hover = i;
        }
        int hov = (i == rt->choice_hover);
        ai6_ui_draw_rect(&rt->screen, bx, y, bw, bh, hov ? 195 : 20, hov ? 55 : 18, hov ? 115 : 30, 225);
        ai6_ui_draw_border(&rt->screen, bx, y, bw, bh, hov ? 255 : 180, hov ? 200 : 150, hov ? 225 : 175, 220);
        if (rt->font) {
            ai6_font_set_size(rt->font, fsz);
            Ai6Encoding c_enc = (rt->choices[i].enc != AI6_ENC_AUTO)
                                ? rt->choices[i].enc
                                : ai6_detect_text_encoding(rt->choices[i].label, strlen(rt->choices[i].label), rt->encoding);
            ai6_font_draw_text(rt->font, &rt->screen, bx + 18, y + (bh - fsz) / 2 - 2, bw - 36, fsz + 4,
                               rt->choices[i].label, c_enc, 255, 250, 255, 1);
        }
        if (rt->mouse_clicked && pt_in(rt->mouse_x, rt->mouse_y, bx, y, bw, bh)) {
            rt->mouse_clicked = 0;
            if (rt->choice_pushes_str) {
                rt->choice_pushes_str = 0;
                ai6_vm_push_str(rt->vm, rt->choices[i].str_val);
            } else {
                /* AI6WIN CNormalSelect returns 1-based choice ID (ADDLIST values are 0-based) */
                ai6_vm_push_int(rt->vm, rt->choices[i].value + 1);
            }
            rt->mode = AI6_MODE_RUNNING;
            return;
        }
    }
    if (paginated) {
        int py = by + total_h + 4;
        int pbw = 84, pbh = 24;
        int px_prev = bx;
        int px_next = bx + bw - pbw;
        int hp = pt_in(rt->mouse_x, rt->mouse_y, px_prev, py, pbw, pbh);
        int hn = pt_in(rt->mouse_x, rt->mouse_y, px_next, py, pbw, pbh);
        ai6_ui_draw_rect(&rt->screen, px_prev, py, pbw, pbh, hp ? 180 : 40, hp ? 55 : 34, hp ? 105 : 56, 235);
        draw_str_utf8(rt, px_prev + 16, py + 3, pbw - 16, 14, "上一页", 255, 255, 255);
        ai6_ui_draw_rect(&rt->screen, px_next, py, pbw, pbh, hn ? 180 : 40, hn ? 55 : 34, hn ? 105 : 56, 235);
        draw_str_utf8(rt, px_next + 16, py + 3, pbw - 16, 14, "下一页", 255, 255, 255);
        if (rt->mouse_clicked && hp) {
            rt->mouse_clicked = 0;
            rt->choice_hover = (start_idx > 0) ? (start_idx - 1) : (count - 1);
        } else if (rt->mouse_clicked && hn) {
            rt->mouse_clicked = 0;
            rt->choice_hover = (start_idx + vis_count < count) ? (start_idx + vis_count) : 0;
        }
    }
    if (rt->key_enter && rt->choice_hover >= 0 && rt->choice_hover < count) {
        rt->key_enter = 0;
        if (rt->choice_pushes_str) {
            rt->choice_pushes_str = 0;
            ai6_vm_push_str(rt->vm, rt->choices[rt->choice_hover].str_val);
        } else {
            ai6_vm_push_int(rt->vm, rt->choices[rt->choice_hover].value + 1);
        }
        rt->mode = AI6_MODE_RUNNING;
    }
}

/* ---- Area Select (CAreaSelect) ---- */

static void update_draw_area_select(Ai6Runtime *rt) {
    const Ai6Area *area = &rt->areas[rt->area_slot & 3];
    int W = rt->screen.w, H = rt->screen.h;
    int ref_w = (W > 0) ? W : 800;
    int ref_h = (H > 0) ? H : 600;
    for (uint32_t i = 0; i < area->count; i++) {
        if (area->rects[i].right > ref_w) ref_w = area->rects[i].right;
        if (area->rects[i].bottom > ref_h) ref_h = area->rects[i].bottom;
    }
    int ax = (W > 0 && W != ref_w) ? ((rt->mouse_x * ref_w) / W) : rt->mouse_x;
    int ay = (H > 0 && H != ref_h) ? ((rt->mouse_y * ref_h) / H) : rt->mouse_y;

    int hit_id = -1;
    int hit_idx = ai6_area_hit(area, ax, ay, &hit_id);
    if (hit_idx >= 0) {
        const Ai6AreaRect *r = &area->rects[hit_idx];
        int rx = (ref_w > 0 && W != ref_w) ? ((r->left * W) / ref_w) : r->left;
        int ry = (ref_h > 0 && H != ref_h) ? ((r->top * H) / ref_h) : r->top;
        int rw = (ref_w > 0 && W != ref_w) ? (((r->right - r->left) * W) / ref_w) : (r->right - r->left);
        int rh = (ref_h > 0 && H != ref_h) ? (((r->bottom - r->top) * H) / ref_h) : (r->bottom - r->top);
        ai6_ui_draw_border(&rt->screen, rx, ry, rw, rh, 255, 200, 100, 220);
    }
    if (rt->mouse_clicked && hit_id >= 0) {
        rt->mouse_clicked = 0;
        if (rt->profile == AI6_PROFILE_KAWA2) {
            /* kawarazakike2 CAreaSelect: g0[13] = hit_id & 0xFF, g0[21] = (hit_id >> 8) & 0xFF (NO +1), g0[18] = 0xFFFF */
            set_vm_g0_int(rt, 13, hit_id & 0xFF);
            set_vm_g0_int(rt, 21, (hit_id >> 8) & 0xFF);
            set_vm_g0_int(rt, 18, 0xFFFF);
        } else {
            /* Exact AI6WIN.exe CAreaSelect::OnLClick (0x415c90..0x415da0):
             * g0[21] = (hit_id / 256) + 1, g0[13] = hit_id % 256 */
            set_vm_g0_int(rt, 21, (hit_id / 256) + 1);
            set_vm_g0_int(rt, 13, hit_id % 256);
        }
        rt->mode = AI6_MODE_RUNNING;
    } else if (rt->mouse_rclicked || rt->key_cancel) {
        /* Exact AI6WIN.exe CAreaSelect::OnRClick (0x415dc0): open Save/System menu, never exit with -1 */
        rt->mouse_rclicked = 0;
        rt->key_cancel = 0;
        ai6_runtime_open_save(rt, 1);
    }
}

/* ---- Interactive 3D Mansion Mode ---- */

static void update_draw_3dmap(Ai6Runtime *rt, float dt_sec) {
    (void)dt_sec;
    int W = rt->screen.w, H = rt->screen.h;

    /* Subtle on-screen touch zone hints centered in the bottom-back zone (200..600, 450..599)
     * so tapping directly on "点击下方后退" reliably triggers Backward instead of Left-turn! */
    int hh = 44, hw = 280;
    if (hw > W - 32) hw = W - 32;
    int hx = (W - hw) / 2, hy = H - hh - 10;
    if (rt->map3d.loaded) {
        ai6_ui_draw_rect(&rt->screen, hx, hy, hw, hh, 12, 14, 22, 155);
        draw_str_utf8(rt, hx + 14, hy + 6,  hw - 28, 13, "点击中央前进 · 两侧转向", 220, 225, 238);
        draw_str_utf8(rt, hx + 14, hy + 24, hw - 28, 13, "点击下方后退 · 双指菜单", 180, 190, 210);
    }

    int action = -1;
    if (rt->key_up) action = 0;
    else if (rt->key_down) action = 1;
    else if (rt->key_left) action = 2;
    else if (rt->key_right) action = 3;
    else if (rt->mouse_clicked) {
        int id = -1;
        int ax = (W > 0) ? ((rt->mouse_x * 800) / W) : rt->mouse_x;
        int ay = (H > 0) ? ((rt->mouse_y * 600) / H) : rt->mouse_y;
        if (rt->map_area.count > 0 && ai6_area_hit(&rt->map_area, ax, ay, &id) >= 0) {
            if (id == 0) action = 0;
            else if (id == 256) action = 1;
            else if (id == 512) action = 2;
            else if (id == 768) action = 3;
        } else {
            if (rt->mouse_x < W / 4) action = 2;
            else if (rt->mouse_x >= (W * 3) / 4) action = 3;
            else if (rt->mouse_y >= (H * 3) / 4) action = 1;
            else action = 0;
        }
    }

    if (!rt->map3d.loaded) {
        /* Defensive escape if a corrupted legacy save entered 3D mode with no map loaded */
        if (action == 1 || rt->mouse_rclicked || rt->key_cancel) {
            ai6_vm_push_int(rt->vm, -1);
            rt->mode = AI6_MODE_RUNNING;
        }
        return;
    }

    if (action >= 0) {
        ai6_3dmap_action(&rt->map3d, action);
        int32_t h10 = (int32_t)lroundf((rt->map3d.target_y - 1.5f) * 10.0f);
        int32_t p100 = (int32_t)lroundf(rt->map3d.cam_pitch * 100.0f);
        ai6_val_free(&rt->vm->globals[0][3]);  rt->vm->globals[0][3]  = ai6_val_int(rt->map3d.dir);
        ai6_val_free(&rt->vm->globals[0][7]);  rt->vm->globals[0][7]  = ai6_val_int(h10);
        ai6_val_free(&rt->vm->globals[0][10]); rt->vm->globals[0][10] = ai6_val_int(p100);
        ai6_val_free(&rt->vm->globals[0][23]); rt->vm->globals[0][23] = ai6_val_int(rt->map3d.tile_x);
        ai6_val_free(&rt->vm->globals[0][24]); rt->vm->globals[0][24] = ai6_val_int(rt->map3d.tile_z);
        ai6_val_free(&rt->vm->globals[0][25]); rt->vm->globals[0][25] = ai6_val_int(rt->map3d.dir);
        if (rt->vm->global_count[0] < 26u) rt->vm->global_count[0] = 26u;
        if (strncasecmp(rt->map3d.map_name, "floor02", 7) == 0) {
            int stair_flag = 0;
            if (rt->map3d.tile_x == 5 && rt->map3d.tile_z == 1 && rt->map3d.dir == 3) stair_flag = 1;
            else if (rt->map3d.tile_x == 2 && rt->map3d.tile_z == 5 && rt->map3d.dir == 2) stair_flag = 2;
            ai6_val_free(&rt->vm->globals[1][63]);
            rt->vm->globals[1][63] = ai6_val_int(stair_flag);
            if (rt->vm->global_count[1] < 64u) rt->vm->global_count[1] = 64u;
        }
        int ev = ai6_3dmap_check_event(&rt->map3d);
        if (ev != 0xFFFF) {
            /* Snap camera to destination tile and refresh layers[0..1] before handing off to
             * script so subsequent dialogue/portraits over 3D scenes show the exact current tile & HUD. */
            ai6_3dmap_snap_anim(&rt->map3d);
            ai6_3dmap_render(&rt->map3d, &rt->layers[1], rt->font, rt->encoding);
            ai6_image_blit(&rt->layers[0], 0, 0, &rt->layers[1], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
            rt->map3d_visible = 1;
            rt->last_bg_rmt[0] = 0;
            ai6_vm_push_int(rt->vm, ev);
            rt->mode = AI6_MODE_RUNNING;
        }
    } else if (rt->mouse_rclicked || rt->key_cancel) {
        ai6_runtime_open_save(rt, 1);
    }
}

/* ---- Save / Load, Backlog & Config Overlays (delegated to ai6_native_ui.c) ---- */

static void refresh_save_slot_cache(Ai6Runtime *rt) {
    ai6_ui_refresh_save_slot_cache(rt);
}

static void update_draw_save_load(Ai6Runtime *rt) {
    ai6_ui_update_draw_save_load_native(rt);
}

static void update_draw_backlog(Ai6Runtime *rt) {
    ai6_ui_update_draw_backlog_native(rt);
}

static void update_draw_config(Ai6Runtime *rt) {
    ai6_ui_update_draw_config_native(rt);
}

/* ---- Galleries: CG / NG / BGM / Movie / Scene / Dresser / Credits ---- */

static int cg_item_unlocked(const Ai6Runtime *rt, int item_idx) {
    if (!rt || !rt->vm || item_idx < 0 || item_idx >= AI6_CG_ITEM_COUNT) return 0;
    int fl = k_ai6_cg_items[item_idx].flag;
    if (fl < 0) return 0;
    /* Match AI6WIN.exe CCGMode: read ONLY CFlag::bytes[fl] (gbytes[0..5453] is PC save-slot metadata) */
    if ((unsigned)fl < AI6_VM_BYTES_CAP && rt->vm->bytes[fl] != 0) return 1;
    return 0;
}

static int cg_any_flag_unlocked(const Ai6Runtime *rt) {
    for (int i = 0; i < AI6_CG_ITEM_COUNT; i++) {
        if (cg_item_unlocked(rt, i)) return 1;
    }
    return 0;
}

static void cg_ensure_thumbs_page(Ai6Runtime *rt, int page) {
    if (page < 0 || page >= 6) return;
    if (rt->cg_thumbs_page == page) return;
    ai6_image_free(&rt->cg_thumbs);
    rt->cg_thumbs_page = page;
    char fn[64];
    snprintf(fn, sizeof(fn), "cgmode_thumbs%d.rmt", page + 1);
    (void)ai6_runtime_load_image(rt, fn, &rt->cg_thumbs);
}

static void cg_load_view_item(Ai6Runtime *rt, int group_idx, int var_idx) {
    if (group_idx < 0 || group_idx >= AI6_CG_GROUP_COUNT) return;
    const Ai6CgGroup *grp = &k_ai6_cg_groups[group_idx];
    if (var_idx < 0 || var_idx >= grp->count) return;
    const char *fn = k_ai6_cg_items[grp->start + var_idx].file;
    ai6_image_free(&rt->gallery_img);
    ai6_runtime_load_image(rt, fn, &rt->gallery_img);
    rt->gallery_view_group = group_idx;
    rt->gallery_view_var = var_idx;
    rt->gallery_scroll_y = 0.0f;
}

static void cg_gallery_close(Ai6Runtime *rt) {
    rt->gallery_view_group = -1;
    rt->cg_thumbs_page = -1;
    ai6_image_free(&rt->gallery_img);
    ai6_image_free(&rt->cg_parts);
    ai6_image_free(&rt->cg_thumbs);
    rt->mode = AI6_MODE_RUNNING;
}

static void cg_draw_counter_digit(Ai6Runtime *rt, int dx, int dy, int glyph_idx) {
    /* cgmode_p.rmt: '0'..'9' at x=304+d*12, '/' at x=424, y=106, size=12x18 */
    int sx = 304 + glyph_idx * 12;
    if (sx + 12 <= rt->cg_parts.w && 106 + 18 <= rt->cg_parts.h) {
        ai6_image_blit(&rt->screen, dx, dy, &rt->cg_parts, sx, 106, 12, 18, 1, 255);
    }
}

static void update_draw_simple_extra(Ai6Runtime *rt, const char *title, int push_ret);

/* ---- Native biniku_gaiden 2-Page CCGMode (25 groups / 59 items, AI6WIN.exe 0x4de830) ---- */

static const Ai6MediaEntry k_gaiden_cg_items[59] = {
    /* Page 0 [0..10] (33 items) */
    { "end01a.rmt",   2100 },
    { "ev57.rmt",     2101 },
    { "ev151.rmt",    2102 }, { "ev151a.rmt",   2103 }, { "ev151b.rmt",   2104 },
    { "ev151c_1.rmt", 2105 }, { "ev151e_1.rmt", 2107 }, { "ev151d_1.rmt", 2106 }, { "ev151f_1.rmt", 2108 },
    { "ev152.rmt",    2109 }, { "ev152a.rmt",   2110 }, { "ev152b.rmt",   2111 }, { "ev152c.rmt",   2112 },
    { "ev153.rmt",    2113 }, { "ev153a.rmt",   2114 }, { "ev153b.rmt",   2115 },
    { "ev153d.rmt",   2116 }, { "ev153c.rmt",   2117 }, { "ev153e.rmt",   2162 },
    { "ev154.rmt",    2119 }, { "ev154a.rmt",   2120 }, { "ev154b.rmt",   2121 },
    { "ev155.rmt",    2122 }, { "ev155a.rmt",   2123 },
    { "ev156.rmt",    2124 },
    { "ev157.rmt",    2126 }, { "ev157aa.rmt",  2127 }, { "ev157a.rmt",   2128 },
    { "ev157d.rmt",   2129 }, { "ev157b.rmt",   2130 }, { "ev157c.rmt",   2131 },
    { "ev158.rmt",    2132 },
    { "ev159.rmt",    2133 },
    /* Page 1 [11..24] (26 items) */
    { "ev39.rmt",     2134 }, { "ev39a.rmt",    2135 },
    { "ev160.rmt",    2136 },
    { "ev19.rmt",     2137 }, { "ev19a.rmt",    2138 },
    { "ev161.rmt",    2139 }, { "ev161a.rmt",   2140 },
    { "ev162.rmt",    2141 }, { "ev162a.rmt",   2142 }, { "ev162b.rmt",   2143 },
    { "ev163.rmt",    2144 }, { "ev163a.rmt",   2145 },
    { "ev164.rmt",    2146 }, { "ev164a.rmt",   2147 }, { "ev164b.rmt",   2148 },
    { "ev165.rmt",    2150 },
    { "ev166.rmt",    2151 }, { "ev166a.rmt",   2152 }, { "ev166b.rmt",   2153 },
    { "ev166c.rmt",   2154 }, { "ev166d.rmt",   2155 },
    { "ev168.rmt",    2157 },
    { "ev169.rmt",    2158 },
    { "ev128.rmt",    2159 },
    { "ev129.rmt",    2160 },
    { "ev167.rmt",    2161 }
};

static const Ai6CgGroup k_gaiden_cg_groups[25] = {
    /* Page 0 (11 groups) */
    {  0, 1 }, {  1, 1 }, {  2, 7 }, {  9, 4 }, { 13, 6 }, { 19, 3 },
    { 22, 2 }, { 24, 1 }, { 25, 6 }, { 31, 1 }, { 32, 1 },
    /* Page 1 (14 groups) */
    { 33, 2 }, { 35, 1 }, { 36, 2 }, { 38, 2 }, { 40, 3 }, { 43, 2 }, { 45, 3 },
    { 48, 1 }, { 49, 5 }, { 54, 1 }, { 55, 1 }, { 56, 1 }, { 57, 1 }, { 58, 1 }
};

static int gaiden_cg_item_unlocked(const Ai6Runtime *rt, int item_idx) {
    if (!rt || !rt->vm || item_idx < 0 || item_idx >= 59) return 0;
    int fl = k_gaiden_cg_items[item_idx].flag;
    return (fl >= 0 && (unsigned)fl < AI6_VM_BYTES_CAP && rt->vm->bytes[fl] == 1) ? 1 : 0;
}

static void gaiden_cg_load_view(Ai6Runtime *rt, int group_idx, int var_idx) {
    if (group_idx < 0 || group_idx >= 25) return;
    const Ai6CgGroup *grp = &k_gaiden_cg_groups[group_idx];
    if (var_idx < 0 || var_idx >= grp->count) return;
    ai6_image_free(&rt->gallery_img);
    ai6_runtime_load_image(rt, k_gaiden_cg_items[grp->start + var_idx].file, &rt->gallery_img);
    rt->gallery_view_group = group_idx;
    rt->gallery_view_var = var_idx;
    rt->gallery_scroll_y = 0.0f;
}

static void gaiden_cg_draw_digit(Ai6Runtime *rt, int dx, int dy, int glyph_idx) {
    /* biniku_gaiden cgmode_p.rmt (448x532): '0'..'9' at sx=304+d*12, '/' at sx=424, sy=100, size=12x24 */
    int sx = 304 + glyph_idx * 12;
    if (sx + 12 <= rt->cg_parts.w && 100 + 24 <= rt->cg_parts.h) {
        ai6_image_blit(&rt->screen, dx, dy, &rt->cg_parts, sx, 100, 12, 24, 1, 255);
    }
}

static void update_draw_cg_gallery_gaiden(Ai6Runtime *rt, float dt_sec) {
    static const int k_p0_pos[11][2] = {
        { 62, 104}, {234, 104}, {406, 104}, {578, 104},
        {148, 244}, {320, 244}, {492, 244},
        { 62, 384}, {234, 384}, {406, 384}, {578, 384}
    };
    static const int k_p1_pos[14][2] = {
        {148,  46}, {320,  46}, {492,  46},
        { 62, 178}, {234, 178}, {406, 178}, {578, 178},
        { 62, 310}, {234, 310}, {406, 310}, {578, 310},
        {148, 442}, {320, 442}, {492, 442}
    };

    int W = rt->screen.w, H = rt->screen.h;

    /* Fullscreen CG variation viewer */
    if (rt->gallery_view_group >= 0 && rt->gallery_view_group < 25) {
        const Ai6CgGroup *grp = &k_gaiden_cg_groups[rt->gallery_view_group];
        if (rt->gallery_img.bgra) {
            int max_scroll = rt->gallery_img.h > H ? (rt->gallery_img.h - H) : 0;
            if (max_scroll > 0) {
                if (rt->key_down || rt->wheel_delta < 0) rt->gallery_scroll_y += 60.0f;
                else if (rt->key_up || rt->wheel_delta > 0) rt->gallery_scroll_y -= 60.0f;
                else if (rt->gallery_scroll_y < (float)max_scroll) rt->gallery_scroll_y += dt_sec * 120.0f;
                if (rt->gallery_scroll_y < 0.0f) rt->gallery_scroll_y = 0.0f;
                if (rt->gallery_scroll_y > (float)max_scroll) rt->gallery_scroll_y = (float)max_scroll;
            }
            int sy = (int)rt->gallery_scroll_y;
            int bw = rt->gallery_img.w < W ? rt->gallery_img.w : W;
            int bh = (rt->gallery_img.h - sy) < H ? (rt->gallery_img.h - sy) : H;
            if (bw < W || bh < H) ai6_image_fill(&rt->screen, 0, 0, 0, 255);
            ai6_image_blit(&rt->screen, (W - bw) / 2, (H - bh) / 2, &rt->gallery_img, 0, sy, bw, bh, 0, 255);
        }
        int cur_disp = 0, total_disp = 0;
        for (int v = 0; v < grp->count; v++) {
            if (gaiden_cg_item_unlocked(rt, grp->start + v)) {
                total_disp++;
                if (v <= rt->gallery_view_var) cur_disp++;
            }
        }
        if (total_disp > 1) {
            char info[64];
            snprintf(info, sizeof(info), "CG %d/25  差分 %d/%d",
                     rt->gallery_view_group + 1, cur_disp, total_disp);
            ai6_ui_draw_rect(&rt->screen, 14, 14, 210, 26, 10, 10, 16, 150);
            draw_str_utf8(rt, 22, 17, 196, 14, info, 245, 240, 250);
        }
        if (rt->mouse_clicked || rt->key_enter || rt->key_right) {
            rt->mouse_clicked = 0;
            rt->key_enter = 0;
            int next_v = rt->gallery_view_var + 1;
            while (next_v < grp->count && !gaiden_cg_item_unlocked(rt, grp->start + next_v)) next_v++;
            if (next_v >= grp->count) rt->gallery_view_group = -1;
            else gaiden_cg_load_view(rt, rt->gallery_view_group, next_v);
        } else if (rt->key_left) {
            int prev_v = rt->gallery_view_var - 1;
            while (prev_v >= 0 && !gaiden_cg_item_unlocked(rt, grp->start + prev_v)) prev_v--;
            if (prev_v >= 0) gaiden_cg_load_view(rt, rt->gallery_view_group, prev_v);
        } else if (rt->mouse_rclicked || rt->key_cancel) {
            rt->mouse_rclicked = 0;
            rt->key_cancel = 0;
            rt->gallery_view_group = -1;
        }
        return;
    }

    if (rt->gallery_page < 0 || rt->gallery_page >= 2) rt->gallery_page = 0;
    int page = rt->gallery_page;
    int slot_count = (page == 0) ? 11 : 14;
    int group_base = (page == 0) ? 0 : 11;
    const int (*positions)[2] = (page == 0) ? k_p0_pos : k_p1_pos;

    cg_ensure_thumbs_page(rt, page);
    if (!rt->cg_parts.bgra || rt->cg_parts.w < 448 || rt->cg_parts.h < 532 || !rt->cg_thumbs.bgra) {
        update_draw_simple_extra(rt, "CG 鉴赏 (CG MODE)", 0);
        return;
    }

    int ox = (W - 800) / 2;
    int oy = (H - 600) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;
    const Ai6Area *area = &rt->cg_area_gaiden[page];

    int hover_id = -1;
    if (area->count > 0) {
        ai6_area_hit(area, mx, my, &hover_id);
        if (hover_id < 0 && my >= 24 && my < 42 && mx >= 484 && mx < 800) {
            ai6_area_hit(area, mx, 12, &hover_id);
        }
        if (hover_id < 0 && pt_in(mx, my, 610, 560, 190, 40)) {
            hover_id = 512;
        }
    } else {
        if (pt_in(mx, my, 610, 560, 190, 40)) hover_id = 512;
        else if (my >= 0 && my < 42 && mx >= 484 && mx < 800) hover_id = (mx < 636) ? 256 : 257;
        else {
            for (int s = 0; s < slot_count; s++) {
                if (pt_in(mx, my, positions[s][0], positions[s][1], 160, 120)) { hover_id = s; break; }
            }
        }
    }

    /* 1. Header banner (402x28 from (0,72) -> (ox, oy)) */
    ai6_image_blit(&rt->screen, ox, oy, &rt->cg_parts, 0, 72, 402, 28, 1, 255);

    /* 2. 2 Page tabs (172x24 at ox+484+i*144, oy) */
    for (int i = 0; i < 2; i++) {
        int st = (i == page) ? 2 : ((hover_id == 256 + i) ? 1 : 0);
        ai6_image_blit(&rt->screen, ox + 484 + i * 144, oy, &rt->cg_parts,
                       i * 172, st * 24, 172, 24, 1, 255);
    }

    /* 3. Back button (172x24 at ox+628, oy+576) */
    int st_back = (hover_id == 512) ? (rt->mouse_down ? 2 : 1) : 0;
    ai6_image_blit(&rt->screen, ox + 628, oy + 576, &rt->cg_parts,
                   132, 100 + st_back * 24, 172, 24, 1, 255);

    /* 4. Thumbnail slots (160x120) */
    int clicked_group = -1;
    int clicked_first_var = 0;
    for (int slot = 0; slot < slot_count; slot++) {
        int g = group_base + slot;
        int fx = ox + positions[slot][0];
        int fy = oy + positions[slot][1];

        ai6_image_blit(&rt->screen, fx, fy, &rt->cg_parts, 0, 172, 160, 120, 1, 255);

        const Ai6CgGroup *grp = &k_gaiden_cg_groups[g];
        int unlocked_cnt = 0;
        int first_var = -1;
        for (int v = 0; v < grp->count; v++) {
            if (gaiden_cg_item_unlocked(rt, grp->start + v)) {
                if (first_var < 0) first_var = v;
                unlocked_cnt++;
            }
        }
        if (unlocked_cnt > 0) {
            int tx = (slot % 4) * 160 + 2;
            int ty = (slot / 4) * 120 + 2;
            if (tx + 156 <= rt->cg_thumbs.w && ty + 116 <= rt->cg_thumbs.h) {
                ai6_image_blit(&rt->screen, fx + 2, fy + 2, &rt->cg_thumbs, tx, ty, 156, 116, 0, 255);
            }
            if (hover_id == slot) {
                int ov_sy = rt->mouse_down ? 412 : 292;
                ai6_image_blit(&rt->screen, fx, fy, &rt->cg_parts, 0, ov_sy, 160, 120, 1, 255);
                if (rt->mouse_clicked) {
                    clicked_group = g;
                    clicked_first_var = first_var;
                }
            }
            if (grp->count > 1) {
                int d_un = unlocked_cnt > 9 ? 9 : unlocked_cnt;
                int d_tot = grp->count > 9 ? 9 : grp->count;
                gaiden_cg_draw_digit(rt, fx + 120, fy + 92, d_un);
                gaiden_cg_draw_digit(rt, fx + 132, fy + 92, 10); /* '/' */
                gaiden_cg_draw_digit(rt, fx + 144, fy + 92, d_tot);
            }
        }
    }

    if (clicked_group >= 0) {
        rt->mouse_clicked = 0;
        gaiden_cg_load_view(rt, clicked_group, clicked_first_var);
    } else if (rt->mouse_clicked && (hover_id == 256 || hover_id == 257)) {
        rt->mouse_clicked = 0;
        rt->gallery_page = hover_id - 256;
    } else if ((rt->mouse_clicked && hover_id == 512) || rt->mouse_rclicked || rt->key_cancel) {
        rt->mouse_clicked = 0;
        rt->mouse_rclicked = 0;
        rt->key_cancel = 0;
        cg_gallery_close(rt);
    } else if (rt->key_right || rt->key_left || rt->wheel_delta != 0) {
        rt->gallery_page = (page ^ 1);
    }
}

/* ---- Native kawarazakike2 CG Gallery (SC 31 sub 28: bmptbl.dat + cglist.dat + sp_cg_*.rmt) ---- */

static uint16_t k2_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t k2_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static const char k_k2_cg_tab_ch[7] = { 'a', 'e', 'g', 'f', 'i', 'h', 'k' };
static const char *k_k2_cg_tab_name[7] = { "杏奈", "真纪", "铃音", "美香", "夏子", "其他", "特别" };

static int k2_cg_read_tab(const Ai6Runtime *rt, int tab, int *out_pages, int *out_groups, uint32_t *out_goffs) {
    if (!rt || !rt->k2_cglist || rt->k2_cglist_sz < 28u || tab < 0 || tab >= 7) return 0;
    uint32_t off = k2_le32(rt->k2_cglist + (size_t)tab * 4u);
    if ((uint64_t)off + 2ULL > (uint64_t)rt->k2_cglist_sz) return 0;
    int pages = (int)rt->k2_cglist[off];
    int groups = (int)rt->k2_cglist[off + 1u];
    if ((uint64_t)off + 2ULL + (uint64_t)(unsigned)groups * 4ULL > (uint64_t)rt->k2_cglist_sz) return 0;
    if (out_pages) *out_pages = (pages > 0) ? pages : 1;
    if (out_groups) *out_groups = groups;
    if (out_goffs) *out_goffs = off + 2u;
    return 1;
}

static int k2_cg_read_group(const Ai6Runtime *rt, int tab, int g,
                            uint16_t *out_hdr, int *out_vc, uint32_t *out_vars_off) {
    int groups = 0;
    uint32_t goffs = 0;
    if (!k2_cg_read_tab(rt, tab, NULL, &groups, &goffs) || g < 0 || g >= groups) return 0;
    uint32_t goff = k2_le32(rt->k2_cglist + (size_t)goffs + (size_t)g * 4u);
    if ((uint64_t)goff + 3ULL > (uint64_t)rt->k2_cglist_sz) return 0;
    uint16_t hdr = k2_le16(rt->k2_cglist + goff);
    int vc = (int)rt->k2_cglist[goff + 2u];
    if ((uint64_t)goff + 3ULL + (uint64_t)(unsigned)vc * 6ULL > (uint64_t)rt->k2_cglist_sz) return 0;
    if (out_hdr) *out_hdr = hdr;
    if (out_vc) *out_vc = vc;
    if (out_vars_off) *out_vars_off = goff + 3u;
    return 1;
}

static int k2_cg_real_flag_idx(const Ai6Runtime *rt, int target_tab, int target_g) {
    int real_idx = 0;
    for (int t = 0; t < 7; t++) {
        int groups = 0;
        if (!k2_cg_read_tab(rt, t, NULL, &groups, NULL)) continue;
        for (int g = 0; g < groups; g++) {
            uint16_t hdr = 0xFFFFu;
            int vc = 0;
            if (!k2_cg_read_group(rt, t, g, &hdr, &vc, NULL)) continue;
            if (hdr == 0xFFFFu || vc <= 0) continue;
            if (t == target_tab && g == target_g) return 6001 + real_idx;
            real_idx++;
        }
    }
    return -1;
}

static int k2_cg_any_unlocked(const Ai6Runtime *rt) {
    if (!rt || !rt->vm) return 0;
    for (int f = 6001; f <= 6312 && f < AI6_VM_BYTES_CAP; f++) {
        if (rt->vm->bytes[f] != 0) return 1;
    }
    return 0;
}

static int k2_cg_bmp_name(const Ai6Runtime *rt, uint16_t bmp_id, char *out, size_t cap) {
    if (!rt || !rt->k2_bmptbl || !out || cap < 8u) return 0;
    size_t count = rt->k2_bmptbl_sz / 16u;
    if ((size_t)bmp_id >= count) return 0;
    const char *raw = (const char *)(rt->k2_bmptbl + (size_t)bmp_id * 16u);
    char stem[17];
    memcpy(stem, raw, 16);
    stem[16] = 0;
    if (!stem[0]) return 0;
    snprintf(out, cap, "%s.rmt", stem);
    return 1;
}

static int k2_cg_load_view(Ai6Runtime *rt, int tab, int g, int var_idx) {
    uint16_t hdr = 0xFFFFu;
    int vc = 0;
    uint32_t voff = 0;
    if (!k2_cg_read_group(rt, tab, g, &hdr, &vc, &voff) || hdr == 0xFFFFu || vc <= 0) return -1;
    if (var_idx < 0 || var_idx >= vc) return -1;

    uint16_t l0 = k2_le16(rt->k2_cglist + voff + (size_t)var_idx * 6u + 0u);
    uint16_t l1 = k2_le16(rt->k2_cglist + voff + (size_t)var_idx * 6u + 2u);
    uint16_t l2 = k2_le16(rt->k2_cglist + voff + (size_t)var_idx * 6u + 4u);

    ai6_image_free(&rt->gallery_img);
    char fn[64];
    if (!k2_cg_bmp_name(rt, l0, fn, sizeof(fn)) || ai6_runtime_load_image(rt, fn, &rt->gallery_img) != 0) {
        return -1;
    }
    uint16_t ovs[2] = { l1, l2 };
    for (int k = 0; k < 2; k++) {
        if (ovs[k] == 0) continue; /* 0 = no overlay layer in cglist.dat */
        if (k2_cg_bmp_name(rt, ovs[k], fn, sizeof(fn))) {
            Ai6Image ov;
            memset(&ov, 0, sizeof(ov));
            if (ai6_runtime_load_image(rt, fn, &ov) == 0 && ov.bgra) {
                ai6_image_blit_colorkey(&rt->gallery_img, 0, 0, &ov, 0, 0, ov.w, ov.h, 0x0000FF00u);
                ai6_image_free(&ov);
            }
        }
    }
    force_opaque_alpha(&rt->gallery_img);
    rt->gallery_view_group = g;
    rt->gallery_view_var = var_idx;
    rt->gallery_scroll_y = 0.0f;
    return 0;
}

static void k2_cg_ensure_thumbs(Ai6Runtime *rt, int tab, int page) {
    if (tab < 0 || tab >= 7 || page < 0) return;
    if (rt->k2_cg_loaded_tab == tab && rt->k2_cg_loaded_page == page) return;
    ai6_image_free(&rt->k2_cg_thumbs);
    rt->k2_cg_loaded_tab = tab;
    rt->k2_cg_loaded_page = page;
    char fn[64];
    snprintf(fn, sizeof(fn), "sp_cg_%c%02d.rmt", k_k2_cg_tab_ch[tab], page + 1);
    (void)ai6_runtime_load_image(rt, fn, &rt->k2_cg_thumbs);
}

static void k2_cg_close(Ai6Runtime *rt) {
    rt->gallery_view_group = -1;
    rt->gallery_view_var = 0;
    rt->k2_cg_loaded_tab = -1;
    rt->k2_cg_loaded_page = -1;
    rt->mouse_clicked = 0;
    rt->mouse_rclicked = 0;
    rt->key_enter = 0;
    rt->key_cancel = 0;
    ai6_image_free(&rt->gallery_img);
    ai6_image_free(&rt->k2_cg_bg);
    ai6_image_free(&rt->k2_cg_parts);
    ai6_image_free(&rt->k2_cg_thumbs);
    finish_extra_mode(rt);
}

static void update_draw_cg_gallery_kawa2(Ai6Runtime *rt, float dt_sec) {
    static const int k_k2_cg_pos[14][2] = {
        {168,  48}, {296,  48}, {424,  48},
        { 40, 146}, {168, 146}, {296, 146}, {424, 146},
        { 40, 244}, {168, 244}, {296, 244}, {424, 244},
        { 40, 342}, {168, 342}, {296, 342}
    };

    if (!rt->k2_cglist || !rt->k2_bmptbl) {
        update_draw_simple_extra(rt, "CG 鉴赏 (CG MODE)", 1);
        return;
    }

    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 640) / 2;
    int oy = (H - 480) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;

    if (rt->k2_cg_tab < 0 || rt->k2_cg_tab >= 7) rt->k2_cg_tab = 0;
    int tab = rt->k2_cg_tab;
    int pages = 1, groups = 0;
    if (!k2_cg_read_tab(rt, tab, &pages, &groups, NULL)) {
        k2_cg_close(rt);
        return;
    }
    int calc_pages = (groups + 13) / 14;
    if (calc_pages > pages) pages = calc_pages;
    if (pages < 1) pages = 1;
    if (rt->k2_cg_page < 0 || rt->k2_cg_page >= pages) rt->k2_cg_page = 0;
    int page = rt->k2_cg_page;

    /* Fullscreen CG variation viewer */
    if (rt->gallery_view_group >= 0 && rt->gallery_view_group < groups) {
        uint16_t hdr = 0xFFFFu;
        int vc = 0;
        if (!k2_cg_read_group(rt, tab, rt->gallery_view_group, &hdr, &vc, NULL) || vc <= 0) {
            rt->gallery_view_group = -1;
            return;
        }
        if (rt->gallery_img.bgra) {
            int max_scroll = rt->gallery_img.h > H ? (rt->gallery_img.h - H) : 0;
            if (max_scroll > 0) {
                if (rt->key_down || rt->wheel_delta < 0) rt->gallery_scroll_y += 60.0f;
                else if (rt->key_up || rt->wheel_delta > 0) rt->gallery_scroll_y -= 60.0f;
                else if (rt->gallery_scroll_y < (float)max_scroll) rt->gallery_scroll_y += dt_sec * 120.0f;
                if (rt->gallery_scroll_y < 0.0f) rt->gallery_scroll_y = 0.0f;
                if (rt->gallery_scroll_y > (float)max_scroll) rt->gallery_scroll_y = (float)max_scroll;
            }
            int sy = (int)rt->gallery_scroll_y;
            int bw = rt->gallery_img.w < W ? rt->gallery_img.w : W;
            int bh = (rt->gallery_img.h - sy) < H ? (rt->gallery_img.h - sy) : H;
            if (bw < W || bh < H) ai6_image_fill(&rt->screen, 0, 0, 0, 255);
            ai6_image_blit(&rt->screen, (W - bw) / 2, (H - bh) / 2, &rt->gallery_img, 0, sy, bw, bh, 0, 255);
        }

        int view_hit = -1;
        if (rt->k2_cg_view_area.count > 0) ai6_area_hit(&rt->k2_cg_view_area, mx, my, &view_hit);
        if (view_hit < 0) {
            if (pt_in(mx, my, 208, 424, 48, 28)) view_hit = 256;
            else if (pt_in(mx, my, 256, 424, 48, 28)) view_hit = 257;
            else if (pt_in(mx, my, 328, 424, 96, 28)) view_hit = 512;
        }

        char info[64];
        snprintf(info, sizeof(info), "%s #%02d  差分 %d/%d",
                 k_k2_cg_tab_name[tab], rt->gallery_view_group + 1, rt->gallery_view_var + 1, vc);
        ai6_ui_draw_rect(&rt->screen, ox + 12, oy + 12, 204, 26, 12, 10, 18, 165);
        draw_str_utf8(rt, ox + 20, oy + 15, 190, 14, info, 248, 242, 252);

        /* Subtle viewer bar matching cgview.area (Prev=256, Next=257, Close=512) */
        ai6_ui_draw_rect(&rt->screen, ox + 208, oy + 424, 48, 28, view_hit == 256 ? 195 : 22, view_hit == 256 ? 55 : 20, view_hit == 256 ? 105 : 32, 185);
        draw_str_utf8(rt, ox + 224, oy + 428, 24, 15, "<", 255, 250, 252);
        ai6_ui_draw_rect(&rt->screen, ox + 256, oy + 424, 48, 28, view_hit == 257 ? 195 : 22, view_hit == 257 ? 55 : 20, view_hit == 257 ? 105 : 32, 185);
        draw_str_utf8(rt, ox + 272, oy + 428, 24, 15, ">", 255, 250, 252);
        ai6_ui_draw_rect(&rt->screen, ox + 328, oy + 424, 96, 28, view_hit == 512 ? 195 : 22, view_hit == 512 ? 55 : 20, view_hit == 512 ? 105 : 32, 185);
        draw_str_utf8(rt, ox + 356, oy + 428, 56, 15, "返回", 255, 250, 252);

        if ((rt->mouse_clicked && view_hit == 512) || rt->mouse_rclicked || rt->key_cancel) {
            rt->mouse_clicked = 0;
            rt->mouse_rclicked = 0;
            rt->key_cancel = 0;
            rt->gallery_view_group = -1;
            ai6_image_free(&rt->gallery_img);
        } else if ((rt->mouse_clicked && view_hit == 256) || rt->key_left) {
            rt->mouse_clicked = 0;
            rt->key_left = 0;
            int pv = (rt->gallery_view_var > 0) ? (rt->gallery_view_var - 1) : (vc - 1);
            k2_cg_load_view(rt, tab, rt->gallery_view_group, pv);
        } else if ((rt->mouse_clicked && view_hit == 257) || rt->mouse_clicked || rt->key_enter || rt->key_right) {
            rt->mouse_clicked = 0;
            rt->key_enter = 0;
            rt->key_right = 0;
            int nv = rt->gallery_view_var + 1;
            if (nv >= vc) {
                rt->gallery_view_group = -1;
                ai6_image_free(&rt->gallery_img);
            } else {
                k2_cg_load_view(rt, tab, rt->gallery_view_group, nv);
            }
        }
        return;
    }

    k2_cg_ensure_thumbs(rt, tab, page);
    int all_unlocked = !k2_cg_any_unlocked(rt);

    if (rt->k2_cg_bg.bgra) {
        ai6_image_blit(&rt->screen, ox, oy, &rt->k2_cg_bg, 0, 0, rt->k2_cg_bg.w, rt->k2_cg_bg.h, 0, 255);
    } else {
        ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 14, 12, 22, 245);
    }

    /* D-pad navigation across 14 grid slots */
    if (rt->k2_cg_hover < 0 || rt->k2_cg_hover >= 14) rt->k2_cg_hover = 0;
    if (rt->key_right) {
        if (rt->k2_cg_hover + 1 < 14 && page * 14 + rt->k2_cg_hover + 1 < groups) rt->k2_cg_hover++;
        else if (pages > 1) { rt->k2_cg_page = (page + 1) % pages; rt->k2_cg_hover = 0; page = rt->k2_cg_page; }
    } else if (rt->key_left) {
        if (rt->k2_cg_hover > 0) rt->k2_cg_hover--;
        else if (pages > 1) { rt->k2_cg_page = (page + pages - 1) % pages; rt->k2_cg_hover = 0; page = rt->k2_cg_page; }
    } else if (rt->key_down) {
        int nh = rt->k2_cg_hover + 4;
        if (nh < 14 && page * 14 + nh < groups) rt->k2_cg_hover = nh;
    } else if (rt->key_up) {
        int nh = rt->k2_cg_hover - 4;
        if (nh >= 0) rt->k2_cg_hover = nh;
    }
    if (rt->wheel_delta < 0 && pages > 1) { rt->k2_cg_page = (page + 1) % pages; page = rt->k2_cg_page; }
    else if (rt->wheel_delta > 0 && pages > 1) { rt->k2_cg_page = (page + pages - 1) % pages; page = rt->k2_cg_page; }

    k2_cg_ensure_thumbs(rt, tab, page);

    int hover_id = -1;
    if (rt->k2_cg_area.count > 0) ai6_area_hit(&rt->k2_cg_area, mx, my, &hover_id);
    if (hover_id < 0) {
        for (int t = 0; t < 7; t++) {
            if (pt_in(mx, my, 560, 24 + t * 52, 48, 48)) { hover_id = 256 + t; break; }
        }
        if (hover_id < 0 && pt_in(mx, my, 420, 340, 108, 48)) hover_id = 512;
        if (hover_id < 0 && pt_in(mx, my, 420, 392, 108, 48)) hover_id = 513;
        if (hover_id < 0 && pt_in(mx, my, 532, 388, 92, 52)) hover_id = 768;
    }
    int hover_slot = -1;
    if (hover_id < 0) {
        for (int s = 0; s < 14; s++) {
            if (pt_in(mx, my, k_k2_cg_pos[s][0], k_k2_cg_pos[s][1], 120, 90)) {
                hover_slot = s;
                if (rt->mouse_moved || rt->mouse_clicked) rt->k2_cg_hover = s;
                break;
            }
        }
    }

    int has_parts = (rt->k2_cg_parts.bgra && rt->k2_cg_parts.w >= 432 && rt->k2_cg_parts.h >= 480);

    /* Tab & page header in top-left blank slot (40, 48, 120x90) */
    char hdr_buf[64];
    snprintf(hdr_buf, sizeof(hdr_buf), "CG 鉴赏\n%s\n%d / %d 页", k_k2_cg_tab_name[tab], page + 1, pages);
    ai6_ui_draw_rect(&rt->screen, ox + 40, oy + 48, 120, 90, 16, 14, 26, 190);
    ai6_ui_draw_border(&rt->screen, ox + 40, oy + 48, 120, 90, 190, 155, 180, 175);
    draw_str_utf8(rt, ox + 52, oy + 58, 100, 16, hdr_buf, 250, 235, 245);

    /* 7 Character tabs (256..262) at (560, 24 + t*52) */
    for (int t = 0; t < 7; t++) {
        int st = (t == tab) ? 2 : ((hover_id == 256 + t) ? 1 : 0);
        int dx = ox + 560, dy = oy + 24 + t * 52;
        if (has_parts) {
            int sx = (t < 6) ? (st * 48) : ((st != 0 ? 1 : 0) * 48);
            int sy = (t < 6) ? (144 + t * 48) : 432;
            ai6_image_blit(&rt->screen, dx, dy, &rt->k2_cg_parts, sx, sy, 48, 48, 1, 255);
        } else {
            ai6_ui_draw_rect(&rt->screen, dx, dy, 48, 48, st == 2 ? 200 : st == 1 ? 110 : 32, 34, 62, 230);
            draw_str_utf8(rt, dx + 6, dy + 14, 38, 15, k_k2_cg_tab_name[t], 255, 250, 252);
        }
    }

    /* Prev (512), Next (513), Back (768) */
    int prev_en = (pages > 1);
    int st_prev = !prev_en ? 3 : ((hover_id == 512) ? (rt->mouse_down ? 2 : 1) : 0);
    int st_next = !prev_en ? 3 : ((hover_id == 513) ? (rt->mouse_down ? 2 : 1) : 0);
    int st_back = (hover_id == 768) ? (rt->mouse_down ? 2 : 1) : 0;
    if (has_parts) {
        ai6_image_blit(&rt->screen, ox + 420, oy + 340, &rt->k2_cg_parts, st_prev * 108, 0, 108, 48, 1, 255);
        ai6_image_blit(&rt->screen, ox + 420, oy + 392, &rt->k2_cg_parts, st_next * 108, 48, 108, 48, 1, 255);
        ai6_image_blit(&rt->screen, ox + 532, oy + 388, &rt->k2_cg_parts, st_back * 92, 96, 92, 52, 1, 255);
    } else {
        ai6_ui_draw_rect(&rt->screen, ox + 420, oy + 340, 108, 44, st_prev == 1 ? 185 : 38, 36, 60, 230);
        draw_str_utf8(rt, ox + 448, oy + 352, 64, 16, "上一页", 255, 255, 255);
        ai6_ui_draw_rect(&rt->screen, ox + 420, oy + 392, 108, 44, st_next == 1 ? 185 : 38, 36, 60, 230);
        draw_str_utf8(rt, ox + 448, oy + 404, 64, 16, "下一页", 255, 255, 255);
        ai6_ui_draw_rect(&rt->screen, ox + 532, oy + 388, 92, 52, st_back == 1 ? 200 : 48, 42, 68, 235);
        draw_str_utf8(rt, ox + 558, oy + 404, 52, 17, "返回", 255, 255, 255);
    }

    /* 14 Thumbnail slots */
    int open_g = -1;
    for (int s = 0; s < 14; s++) {
        int g = page * 14 + s;
        if (g >= groups) break;
        uint16_t hdr = 0xFFFFu;
        int vc = 0;
        if (!k2_cg_read_group(rt, tab, g, &hdr, &vc, NULL) || hdr == 0xFFFFu || vc <= 0) continue;

        int fx = ox + k_k2_cg_pos[s][0];
        int fy = oy + k_k2_cg_pos[s][1];
        int fl = k2_cg_real_flag_idx(rt, tab, g);
        int unlocked = all_unlocked || (fl >= 0 && fl < AI6_VM_BYTES_CAP && rt->vm && rt->vm->bytes[fl] != 0);
        int is_hov = (hover_slot == s || (hover_slot < 0 && rt->k2_cg_hover == s));

        if (unlocked && rt->k2_cg_thumbs.bgra) {
            int tx = (s % 4) * 120;
            int ty = (s / 4) * 90;
            if (tx + 120 <= rt->k2_cg_thumbs.w && ty + 90 <= rt->k2_cg_thumbs.h) {
                ai6_image_blit(&rt->screen, fx, fy, &rt->k2_cg_thumbs, tx, ty, 120, 90, 0, 255);
            } else {
                ai6_ui_draw_rect(&rt->screen, fx, fy, 120, 90, 36, 30, 52, 230);
            }
            if (vc > 1) {
                char vb[16];
                snprintf(vb, sizeof(vb), "%d张", vc);
                ai6_ui_draw_rect(&rt->screen, fx + 82, fy + 68, 36, 20, 12, 10, 18, 175);
                draw_str_utf8(rt, fx + 86, fy + 70, 32, 12, vb, 250, 230, 240);
            }
            ai6_ui_draw_border(&rt->screen, fx, fy, 120, 90,
                               is_hov ? 255 : 150, is_hov ? 215 : 130, is_hov ? 130 : 165, is_hov ? 250 : 160);
            if ((rt->mouse_clicked && hover_slot == s) || (rt->key_enter && rt->k2_cg_hover == s)) {
                open_g = g;
            }
        } else {
            ai6_ui_draw_rect(&rt->screen, fx, fy, 120, 90, 18, 16, 26, 215);
            ai6_ui_draw_border(&rt->screen, fx, fy, 120, 90, is_hov ? 180 : 75, is_hov ? 150 : 65, is_hov ? 175 : 95, 190);
            if (!unlocked) {
                draw_str_utf8(rt, fx + 34, fy + 36, 60, 14, "未解锁", 130, 130, 150);
            }
        }
    }

    if (open_g >= 0) {
        rt->mouse_clicked = 0;
        rt->key_enter = 0;
        k2_cg_load_view(rt, tab, open_g, 0);
    } else if (rt->mouse_clicked && hover_id >= 256 && hover_id <= 262) {
        rt->mouse_clicked = 0;
        rt->k2_cg_tab = hover_id - 256;
        rt->k2_cg_page = 0;
        rt->k2_cg_hover = 0;
    } else if (rt->mouse_clicked && hover_id == 512 && pages > 1) {
        rt->mouse_clicked = 0;
        rt->k2_cg_page = (page + pages - 1) % pages;
        rt->k2_cg_hover = 0;
    } else if (rt->mouse_clicked && hover_id == 513 && pages > 1) {
        rt->mouse_clicked = 0;
        rt->k2_cg_page = (page + 1) % pages;
        rt->k2_cg_hover = 0;
    } else if ((rt->mouse_clicked && hover_id == 768) || rt->mouse_rclicked || rt->key_cancel) {
        k2_cg_close(rt);
    }
}

/* ---- Native ningen_debris Galleries (CG / Music / Movie / Scene) ---- */

static void debris_blit_scaled_rect(Ai6Image *dst, int dx, int dy, int dw, int dh,
                                    const Ai6Image *src, int keep_aspect) {
    if (!dst || !dst->bgra || !src || !src->bgra || dw <= 0 || dh <= 0 || src->w <= 0 || src->h <= 0) return;
    int ox = dx, oy = dy, out_w = dw, out_h = dh;
    if (keep_aspect) {
        if ((int64_t)src->w * (int64_t)dh >= (int64_t)src->h * (int64_t)dw) {
            out_w = dw;
            out_h = (int)(((int64_t)src->h * (int64_t)dw) / src->w);
        } else {
            out_h = dh;
            out_w = (int)(((int64_t)src->w * (int64_t)dh) / src->h);
        }
        if (out_w < 1) out_w = 1;
        if (out_h < 1) out_h = 1;
        ox = dx + (dw - out_w) / 2;
        oy = dy + (dh - out_h) / 2;
        ai6_ui_draw_rect(dst, dx, dy, dw, dh, 0, 0, 0, 255);
    }
    uint32_t step_x = (uint32_t)(((uint64_t)(uint32_t)src->w << 16) / (uint32_t)out_w);
    uint32_t step_y = (uint32_t)(((uint64_t)(uint32_t)src->h << 16) / (uint32_t)out_h);
    uint32_t max_sx = (uint32_t)(src->w - 1);
    uint32_t max_sy = (uint32_t)(src->h - 1);
    for (int y = 0; y < out_h; y++) {
        int ty = oy + y;
        if (ty < 0 || ty >= dst->h) continue;
        uint32_t sy = (uint32_t)(((uint64_t)(uint32_t)y * step_y) >> 16);
        if (sy > max_sy) sy = max_sy;
        const uint8_t *sr = src->bgra + (size_t)sy * (size_t)src->w * 4u;
        uint8_t *dr = dst->bgra + (size_t)ty * (size_t)dst->w * 4u;
        for (int x = 0; x < out_w; x++) {
            int tx = ox + x;
            if (tx < 0 || tx >= dst->w) continue;
            uint32_t sx = (uint32_t)(((uint64_t)(uint32_t)x * step_x) >> 16);
            if (sx > max_sx) sx = max_sx;
            const uint8_t *sp = sr + (size_t)sx * 4u;
            uint8_t *dp = dr + (size_t)tx * 4u;
            dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2]; dp[3] = 255;
        }
    }
}

static int debris_area_rect_pos(const Ai6Area *area, int id, int *out_x, int *out_y) {
    if (!area || !area->rects) return 0;
    for (uint32_t i = 0; i < area->count; i++) {
        if (area->rects[i].id == id) {
            if (out_x) *out_x = area->rects[i].left;
            if (out_y) *out_y = area->rects[i].top;
            return 1;
        }
    }
    return 0;
}

static void debris_cg_close(Ai6Runtime *rt) {
    if (rt->debris_cg_end_playing) {
        ai6_movie_stop(&rt->movie);
        rt->debris_cg_end_playing = 0;
    }
    ai6_image_free(&rt->debris_cg_parts);
    ai6_image_free(&rt->debris_cg_page_sheet);
    ai6_image_free(&rt->debris_cg_var_sheet);
    ai6_image_free(&rt->gallery_img);
    rt->debris_cg_loaded_page = -1;
    rt->debris_cg_loaded_group = -1;
    rt->debris_cg_view_stage = 0;
    rt->gallery_view_group = -1;
    rt->gallery_view_var = 0;
    rt->mouse_clicked = 0;
    rt->mouse_rclicked = 0;
    rt->key_enter = 0;
    rt->key_cancel = 0;
    finish_extra_mode(rt);
}

static void debris_cg_ensure_page_sheet(Ai6Runtime *rt, int page) {
    if (page < 0 || page >= 8) return;
    if (rt->debris_cg_loaded_page == page) return;
    ai6_image_free(&rt->debris_cg_page_sheet);
    rt->debris_cg_loaded_page = page;
    char fn[32];
    snprintf(fn, sizeof(fn), "cg_p%02d.akb", page + 1);
    (void)ai6_runtime_load_image(rt, fn, &rt->debris_cg_page_sheet);
}

static void debris_cg_ensure_var_sheet(Ai6Runtime *rt, int group_idx) {
    if (group_idx < 0 || group_idx >= AI6_DEBRIS_CG_GROUP_COUNT) return;
    if (rt->debris_cg_loaded_group == group_idx) return;
    ai6_image_free(&rt->debris_cg_var_sheet);
    rt->debris_cg_loaded_group = group_idx;
    const char *vt = k_debris_cg_groups[group_idx].var_thumb;
    if (vt && vt[0]) {
        (void)ai6_runtime_load_image(rt, vt, &rt->debris_cg_var_sheet);
    }
}

static void debris_cg_load_full(Ai6Runtime *rt, int group_idx, int var_idx) {
    if (group_idx < 0 || group_idx >= AI6_DEBRIS_CG_GROUP_COUNT) return;
    const Ai6DebrisCgGroup *grp = &k_debris_cg_groups[group_idx];
    if (var_idx < 0 || var_idx >= (int)grp->var_count) return;
    rt->gallery_view_group = group_idx;
    rt->gallery_view_var = var_idx;
    rt->gallery_scroll_y = 0.0f;
    rt->gallery_page = group_idx / 20;
    if (rt->debris_cg_end_playing) {
        ai6_movie_stop(&rt->movie);
        rt->debris_cg_end_playing = 0;
    }
    ai6_image_free(&rt->gallery_img);
    const char *stem = grp->stems[var_idx];
    if (stem && strcmp(stem, "cg_end") == 0) {
        ai6_audio_bgm_stop(rt->audio);
        ai6_audio_se_stop(rt->audio, 0);
        if (ai6_movie_play_vsd_direct(&rt->movie, rt->game_dir, "end.VSD", 0, 0, 0) == 0) {
            rt->debris_cg_end_playing = 1;
            rt->debris_cg_view_stage = 2;
            return;
        }
        /* Fallback when end.VSD is not present on disk: show cg_end.akb */
        (void)ai6_runtime_load_image(rt, "cg_end.akb", &rt->gallery_img);
        rt->debris_cg_view_stage = 2;
        return;
    }
    if (stem && stem[0]) {
        char fn[64];
        snprintf(fn, sizeof(fn), "%s.akb", stem);
        (void)ai6_runtime_load_image(rt, fn, &rt->gallery_img);
    }
    rt->debris_cg_view_stage = 2;
}

static void debris_cg_draw_digit(Ai6Runtime *rt, int dx, int dy, int d) {
    if (d < 0 || d > 10) return; /* 0..9 = digits, 10 = '/' */
    int sx = (d == 10) ? 468 : (348 + d * 12);
    ai6_image_blit(&rt->screen, dx, dy, &rt->debris_cg_parts, sx, 236, 12, 20, 1, 255);
}

static void debris_cg_slot_fallback_pos(int page, int slot, int *out_x, int *out_y) {
    static const int k_p7_pos[13][2] = {
        { 46, 142}, {190, 142}, {334, 142}, {478, 142},
        { 46, 254}, {190, 254}, {334, 254}, {478, 254}, {622, 254},
        {190, 366}, {334, 366}, {478, 366}, {622, 366}
    };
    if (page == 7) {
        *out_x = k_p7_pos[slot][0];
        *out_y = k_p7_pos[slot][1];
    } else {
        *out_x = 46 + (slot % 5) * 144;
        *out_y = 86 + (slot / 5) * 112;
    }
}

static void debris_cg_draw_grid(Ai6Runtime *rt, int ox, int oy, int page, int hover_id, int all_unlocked) {
    int has_parts = (rt->debris_cg_parts.bgra && rt->debris_cg_parts.w >= 976 && rt->debris_cg_parts.h >= 516);
    const Ai6Area *area = &rt->debris_cg_area[(page == 7) ? 1 : 0];
    int slot_count = (page == 7) ? 13 : 20;

    /* 50% dim over cgmode.akb in layers[0] */
    ai6_ui_draw_rect(&rt->screen, ox, oy, 800, 600, 0, 0, 0, 128);
    debris_cg_ensure_page_sheet(rt, page);

    if (has_parts) {
        /* Side bars & top title banner */
        ai6_image_blit(&rt->screen, ox + 0,   oy + 46, &rt->debris_cg_parts, 0,   0,   88,  516, 1, 255);
        ai6_image_blit(&rt->screen, ox + 712, oy + 46, &rt->debris_cg_parts, 88,  0,   88,  516, 1, 255);
        ai6_image_blit(&rt->screen, ox + 0,   oy + 0,  &rt->debris_cg_parts, 176, 208, 312, 28,  1, 255);

        /* 8 overlapping page tabs drawn right-to-left (p=7 down to 0) */
        for (int p = 7; p >= 0; p--) {
            int st = (p == page) ? 2 : ((hover_id == 256 + p) ? 1 : 0);
            ai6_image_blit(&rt->screen, ox + 196 + p * 72, oy + 0, &rt->debris_cg_parts,
                           176 + p * 100, st * 24, 100, 24, 1, 255);
        }
    } else {
        draw_str_utf8(rt, ox + 16, oy + 6, 240, 18, "CG MODE", 250, 230, 240);
    }

    for (int s = 0; s < slot_count; s++) {
        int sx_dst = 0, sy_dst = 0;
        if (!debris_area_rect_pos(area, s, &sx_dst, &sy_dst)) {
            debris_cg_slot_fallback_pos(page, s, &sx_dst, &sy_dst);
        }
        int g_idx = page * 20 + s;
        const Ai6DebrisCgGroup *grp = &k_debris_cg_groups[g_idx];

        if (has_parts) {
            ai6_image_blit(&rt->screen, ox + sx_dst, oy + sy_dst, &rt->debris_cg_parts,
                           176, 96, 132, 100, 1, 255);
        } else {
            ai6_ui_draw_rect(&rt->screen, ox + sx_dst, oy + sy_dst, 132, 100, 24, 22, 34, 210);
        }

        int unlocked_vars = 0;
        for (int k = 0; k < (int)grp->var_count; k++) {
            if (all_unlocked || debris_flag_set(rt, grp->flags[k])) unlocked_vars++;
        }
        int main_unlocked = all_unlocked || debris_flag_set(rt, grp->main_flag);

        if (unlocked_vars > 0) {
            int tx = (s % 5) * 128;
            int ty = (s / 5) * 96;
            if (!main_unlocked && page == 0) {
                /* Exact 3 alt-thumbs in row y=384 of cg_p01.akb (AI6WIN.exe CCgMode) */
                if (g_idx == 17 && debris_flag_set(rt, 2040)) { tx = 0; ty = 384; }
                else if (g_idx == 8 && debris_flag_set(rt, 2019)) { tx = 128; ty = 384; }
                else if (g_idx == 9 && debris_flag_set(rt, 2024)) { tx = 256; ty = 384; }
            }
            if (rt->debris_cg_page_sheet.bgra &&
                tx + 128 <= rt->debris_cg_page_sheet.w && ty + 96 <= rt->debris_cg_page_sheet.h) {
                ai6_image_blit(&rt->screen, ox + sx_dst + 2, oy + sy_dst + 2,
                               &rt->debris_cg_page_sheet, tx, ty, 128, 96, 0, 255);
            } else {
                ai6_ui_draw_rect(&rt->screen, ox + sx_dst + 2, oy + sy_dst + 2, 128, 96, 46, 36, 62, 235);
                char lbl[32];
                snprintf(lbl, sizeof(lbl), "CG %03d", g_idx + 1);
                draw_str_utf8(rt, ox + sx_dst + 32, oy + sy_dst + 36, 96, 15, lbl, 240, 235, 248);
            }

            if (has_parts && grp->var_count > 1) {
                /* Exact AI6WIN.exe 0x4b006a..0x4b03b0 count digit placement (sy=236, 12x20) */
                int dy = oy + sy_dst + 76;
                int vc = (int)grp->var_count;
                if (vc < 10) {
                    debris_cg_draw_digit(rt, ox + sx_dst + 80,  dy, unlocked_vars % 10);
                    debris_cg_draw_digit(rt, ox + sx_dst + 92,  dy, 10);
                    debris_cg_draw_digit(rt, ox + sx_dst + 116, dy, vc % 10);
                } else {
                    if (unlocked_vars >= 10) {
                        debris_cg_draw_digit(rt, ox + sx_dst + 68, dy, (unlocked_vars / 10) % 10);
                    }
                    debris_cg_draw_digit(rt, ox + sx_dst + 80,  dy, unlocked_vars % 10);
                    debris_cg_draw_digit(rt, ox + sx_dst + 92,  dy, 10);
                    debris_cg_draw_digit(rt, ox + sx_dst + 104, dy, (vc / 10) % 10);
                    debris_cg_draw_digit(rt, ox + sx_dst + 116, dy, vc % 10);
                }
            }

            if (hover_id == s) {
                if (has_parts) {
                    ai6_image_blit(&rt->screen, ox + sx_dst, oy + sy_dst, &rt->debris_cg_parts,
                                   308, 96, 132, 100, 1, 255);
                } else {
                    ai6_ui_draw_border(&rt->screen, ox + sx_dst, oy + sy_dst, 132, 100, 255, 210, 120, 255);
                }
            }
        }
    }

    if (has_parts) {
        int ret_st = (hover_id == 512) ? (rt->mouse_down ? 2 : 1) : 0;
        ai6_image_blit(&rt->screen, ox + 628, oy + 576, &rt->debris_cg_parts,
                       176, 236 + ret_st * 24, 172, 24, 1, 255);
    } else {
        ai6_ui_draw_rect(&rt->screen, ox + 628, oy + 572, 160, 26, hover_id == 512 ? 190 : 50, 42, 66, 235);
        draw_str_utf8(rt, ox + 682, oy + 576, 90, 15, "返回", 255, 255, 255);
    }
}

static void update_draw_cg_gallery_debris(Ai6Runtime *rt, float dt_sec) {
    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 800) / 2;
    int oy = (H - 600) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;
    int all_unlocked = !debris_any_cg_unlocked(rt);
    int has_parts = (rt->debris_cg_parts.bgra && rt->debris_cg_parts.w >= 976 && rt->debris_cg_parts.h >= 516);

    /* Stage 2: Fullscreen CG Viewer (or end.VSD video playback for cg_end) */
    if (rt->debris_cg_view_stage == 2 &&
        rt->gallery_view_group >= 0 && rt->gallery_view_group < AI6_DEBRIS_CG_GROUP_COUNT) {
        if (rt->debris_cg_end_playing) {
            ai6_image_fill(&rt->screen, 0, 0, 0, 255);
            if (rt->movie.active && rt->movie.bgra) {
                Ai6Image mf = { 0, 0, rt->movie.width, rt->movie.height, rt->movie.bgra };
                debris_blit_scaled_rect(&rt->screen, ox, oy, 800, 600, &mf, 1);
            }
            if (!rt->movie.active || rt->mouse_clicked || rt->mouse_rclicked ||
                rt->key_cancel || rt->key_enter) {
                ai6_movie_stop(&rt->movie);
                rt->debris_cg_end_playing = 0;
                rt->mouse_clicked = 0;
                rt->mouse_rclicked = 0;
                rt->key_cancel = 0;
                rt->key_enter = 0;
                ai6_audio_se_play(rt->audio, 0, "se_fuurin.wav", 1);
                debris_cg_ensure_var_sheet(rt, rt->gallery_view_group);
                rt->debris_cg_view_stage = 1;
            }
            return;
        }

        const Ai6DebrisCgGroup *grp = &k_debris_cg_groups[rt->gallery_view_group];
        if (rt->gallery_img.bgra) {
            int iw = rt->gallery_img.w, ih = rt->gallery_img.h;
            if (ih > H && iw <= W) {
                int max_scroll = ih - H;
                if (rt->key_down || rt->wheel_delta < 0) rt->gallery_scroll_y += 60.0f;
                else if (rt->key_up || rt->wheel_delta > 0) rt->gallery_scroll_y -= 60.0f;
                else if (rt->gallery_scroll_y < (float)max_scroll) rt->gallery_scroll_y += dt_sec * 120.0f;
                if (rt->gallery_scroll_y < 0.0f) rt->gallery_scroll_y = 0.0f;
                if (rt->gallery_scroll_y > (float)max_scroll) rt->gallery_scroll_y = (float)max_scroll;
                int sy = (int)rt->gallery_scroll_y;
                int bh = (ih - sy) < H ? (ih - sy) : H;
                if (iw < W || bh < H) ai6_image_fill(&rt->screen, 0, 0, 0, 255);
                ai6_image_blit(&rt->screen, (W - iw) / 2, (H - bh) / 2,
                               &rt->gallery_img, 0, sy, iw, bh, 0, 255);
            } else if (iw > W || ih > H) {
                debris_blit_scaled_rect(&rt->screen, 0, 0, W, H, &rt->gallery_img, 1);
            } else {
                if (iw < W || ih < H) ai6_image_fill(&rt->screen, 0, 0, 0, 255);
                ai6_image_blit(&rt->screen, (W - iw) / 2, (H - ih) / 2,
                               &rt->gallery_img, 0, 0, iw, ih, 0, 255);
            }
        } else {
            /* Graceful fallback if full CG .akb is absent (e.g. partial archive test) */
            ai6_image_fill(&rt->screen, 16, 14, 24, 255);
            debris_cg_ensure_var_sheet(rt, rt->gallery_view_group);
            if (rt->debris_cg_var_sheet.bgra) {
                int j = rt->gallery_view_var;
                int vx = (j % 5) * 140, vy = (j / 5) * 105;
                if (vx + 140 <= rt->debris_cg_var_sheet.w && vy + 105 <= rt->debris_cg_var_sheet.h) {
                    Ai6Image tile;
                    memset(&tile, 0, sizeof(tile));
                    if (ai6_image_alloc(&tile, 140, 105) == 0) {
                        ai6_image_blit(&tile, 0, 0, &rt->debris_cg_var_sheet, vx, vy, 140, 105, 0, 255);
                        debris_blit_scaled_rect(&rt->screen, ox + 120, oy + 90, 560, 420, &tile, 1);
                        ai6_image_free(&tile);
                    }
                }
            }
            char info[96];
            snprintf(info, sizeof(info), "CG %03d/%d  (%s.akb)",
                     rt->gallery_view_group + 1, AI6_DEBRIS_CG_GROUP_COUNT,
                     grp->stems[rt->gallery_view_var] ? grp->stems[rt->gallery_view_var] : "");
            ai6_ui_draw_rect(&rt->screen, ox + 16, oy + 16, 300, 28, 12, 10, 18, 180);
            draw_str_utf8(rt, ox + 24, oy + 20, 284, 15, info, 245, 240, 250);
        }

        if (rt->mouse_clicked || rt->key_enter || rt->key_right) {
            rt->mouse_clicked = 0;
            rt->key_enter = 0;
            rt->key_right = 0;
            /* Advance to next unlocked variation across cur_group..152 (AI6WIN.exe 0x4add10) */
            int g = rt->gallery_view_group;
            int v = rt->gallery_view_var + 1;
            int found = 0;
            while (g < AI6_DEBRIS_CG_GROUP_COUNT) {
                const Ai6DebrisCgGroup *cg = &k_debris_cg_groups[g];
                while (v < (int)cg->var_count) {
                    if (all_unlocked || debris_flag_set(rt, cg->flags[v])) {
                        found = 1;
                        break;
                    }
                    v++;
                }
                if (found) break;
                g++;
                v = 0;
            }
            if (found) {
                debris_cg_load_full(rt, g, v);
            } else {
                debris_cg_ensure_var_sheet(rt, rt->gallery_view_group);
                rt->gallery_page = rt->gallery_view_group / 20;
                rt->debris_cg_view_stage = 1;
            }
        } else if (rt->mouse_rclicked || rt->key_cancel) {
            rt->mouse_rclicked = 0;
            rt->key_cancel = 0;
            debris_cg_ensure_var_sheet(rt, rt->gallery_view_group);
            rt->gallery_page = rt->gallery_view_group / 20;
            rt->debris_cg_view_stage = 1;
        }
        return;
    }

    /* Stage 1: CCGView Variation Picker (centered 144x109 grid over dimmed Stage 0) */
    if (rt->debris_cg_view_stage == 1 &&
        rt->gallery_view_group >= 0 && rt->gallery_view_group < AI6_DEBRIS_CG_GROUP_COUNT) {
        int g_idx = rt->gallery_view_group;
        const Ai6DebrisCgGroup *grp = &k_debris_cg_groups[g_idx];
        int bg_page = g_idx / 20;
        debris_cg_draw_grid(rt, ox, oy, bg_page, -1, all_unlocked);
        ai6_ui_draw_rect(&rt->screen, ox, oy, 800, 600, 0, 0, 0, 192);
        debris_cg_ensure_var_sheet(rt, g_idx);

        int n = (int)grp->var_count;
        int cols = (n >= 5) ? 5 : n;
        int rows = (n + 4) / 5;
        int grid_w = cols * 144;
        int grid_h = rows * 109;
        int grid_x = (800 - grid_w) / 2;
        int grid_y = (600 - grid_h) / 2;

        int hov_var = -1;
        for (int j = 0; j < n; j++) {
            int tx = grid_x + (j % 5) * 144;
            int ty = grid_y + (j / 5) * 109;
            if (pt_in(mx, my, tx, ty, 144, 109)) {
                hov_var = j;
                break;
            }
        }
        int hov_ret = pt_in(mx, my, 610, 560, 190, 40);

        for (int j = 0; j < n; j++) {
            int cx = ox + grid_x + (j % 5) * 144;
            int cy = oy + grid_y + (j / 5) * 109;
            if (has_parts) {
                ai6_image_blit(&rt->screen, cx, cy, &rt->debris_cg_parts, 176, 308, 144, 109, 1, 255);
            } else {
                ai6_ui_draw_rect(&rt->screen, cx, cy, 144, 109, 26, 22, 38, 220);
            }
            int unlocked = all_unlocked || debris_flag_set(rt, grp->flags[j]);
            if (unlocked) {
                int sx = (j % 5) * 140;
                int sy = (j / 5) * 105;
                if (rt->debris_cg_var_sheet.bgra &&
                    sx + 140 <= rt->debris_cg_var_sheet.w && sy + 105 <= rt->debris_cg_var_sheet.h) {
                    ai6_image_blit(&rt->screen, cx + 2, cy + 2, &rt->debris_cg_var_sheet,
                                   sx, sy, 140, 105, 0, 255);
                } else {
                    ai6_ui_draw_rect(&rt->screen, cx + 2, cy + 2, 140, 105, 48, 38, 66, 235);
                    draw_str_utf8(rt, cx + 12, cy + 42, 120, 14,
                                  grp->stems[j] ? grp->stems[j] : "CG", 240, 235, 248);
                }
                if (hov_var == j) {
                    if (has_parts) {
                        ai6_image_blit(&rt->screen, cx, cy, &rt->debris_cg_parts, 320, 308, 144, 109, 1, 255);
                    } else {
                        ai6_ui_draw_border(&rt->screen, cx, cy, 144, 109, 255, 215, 130, 255);
                    }
                }
            }
        }

        /* Mobile-friendly Return button to close variation picker */
        if (has_parts) {
            int ret_st = hov_ret ? (rt->mouse_down ? 2 : 1) : 0;
            ai6_image_blit(&rt->screen, ox + 628, oy + 576, &rt->debris_cg_parts,
                           176, 236 + ret_st * 24, 172, 24, 1, 255);
        } else {
            ai6_ui_draw_rect(&rt->screen, ox + 628, oy + 572, 160, 26, hov_ret ? 190 : 50, 42, 66, 235);
            draw_str_utf8(rt, ox + 682, oy + 576, 90, 15, "返回", 255, 255, 255);
        }

        if (rt->mouse_clicked && hov_var >= 0 && hov_var < n) {
            rt->mouse_clicked = 0;
            if (all_unlocked || debris_flag_set(rt, grp->flags[hov_var])) {
                debris_cg_load_full(rt, g_idx, hov_var);
            }
        } else if (rt->key_enter) {
            rt->key_enter = 0;
            for (int j = 0; j < n; j++) {
                if (all_unlocked || debris_flag_set(rt, grp->flags[j])) {
                    debris_cg_load_full(rt, g_idx, j);
                    break;
                }
            }
        } else if ((rt->mouse_clicked && hov_ret) || rt->mouse_rclicked || rt->key_cancel) {
            rt->mouse_clicked = 0;
            rt->mouse_rclicked = 0;
            rt->key_cancel = 0;
            rt->gallery_page = g_idx / 20;
            rt->gallery_view_group = -1;
            rt->debris_cg_view_stage = 0;
        }
        return;
    }

    /* Stage 0: 8-page CG Grid (pages 0..6: 20 slots via cgmode00.area; page 7: 13 slots via cgmode01.area) */
    if (rt->gallery_page < 0 || rt->gallery_page >= 8) rt->gallery_page = 0;
    if (rt->wheel_delta < 0 || rt->key_right) rt->gallery_page = (rt->gallery_page + 1) % 8;
    else if (rt->wheel_delta > 0 || rt->key_left) rt->gallery_page = (rt->gallery_page + 7) % 8;
    int page = rt->gallery_page;
    const Ai6Area *area = &rt->debris_cg_area[(page == 7) ? 1 : 0];
    int slot_count = (page == 7) ? 13 : 20;

    int hover_id = -1;
    if (area->count > 0) {
        ai6_area_hit(area, mx, my, &hover_id);
        if (hover_id < 0 && my >= 24 && my < 40 && mx >= 196 && mx < 800) {
            ai6_area_hit(area, mx, 12, &hover_id);
        }
        if (hover_id < 0 && pt_in(mx, my, 610, 560, 190, 40)) {
            hover_id = 512;
        }
    } else {
        if (pt_in(mx, my, 610, 560, 190, 40)) {
            hover_id = 512;
        } else if (my >= 0 && my < 40 && mx >= 196 && mx < 800) {
            int p = (mx - 196) / 72;
            if (p > 7) p = 7;
            hover_id = 256 + p;
        } else {
            for (int s = 0; s < slot_count; s++) {
                int sx_dst, sy_dst;
                debris_cg_slot_fallback_pos(page, s, &sx_dst, &sy_dst);
                if (pt_in(mx, my, sx_dst, sy_dst, 132, 100)) {
                    hover_id = s;
                    break;
                }
            }
        }
    }

    debris_cg_draw_grid(rt, ox, oy, page, hover_id, all_unlocked);

    if (rt->mouse_clicked && hover_id >= 0 && hover_id < slot_count) {
        rt->mouse_clicked = 0;
        int g_idx = page * 20 + hover_id;
        const Ai6DebrisCgGroup *grp = &k_debris_cg_groups[g_idx];
        int any_var = 0;
        for (int k = 0; k < (int)grp->var_count; k++) {
            if (all_unlocked || debris_flag_set(rt, grp->flags[k])) { any_var = 1; break; }
        }
        if (any_var) {
            rt->gallery_view_group = g_idx;
            rt->gallery_view_var = 0;
            debris_cg_ensure_var_sheet(rt, g_idx);
            rt->debris_cg_view_stage = 1;
        }
    } else if (rt->mouse_clicked && hover_id >= 256 && hover_id <= 263) {
        rt->mouse_clicked = 0;
        rt->gallery_page = hover_id - 256;
    } else if ((rt->mouse_clicked && hover_id == 512) || rt->mouse_rclicked || rt->key_cancel) {
        debris_cg_close(rt);
    }
}

static void debris_sc_ensure_branch_flags(Ai6Runtime *rt, int ret_val) {
    /* Four ningen_debris scenes (scene_07/16/24/31) present an initial sub-branch choice gated by
     * extra flags bytes[3310..3327]. If a player unlocks via hex-edited PC FLAG000 (which only sets
     * 3200..3304) or all_unlocked, all branch choices would be hidden and the scene would immediately
     * bounce back to SCENE_MODE. Enable that scene's branch flags in memory if all of them are 0. */
    if (!rt || !rt->vm || ret_val < 0) return;
    int page = (ret_val >> 8) & 0xFF;
    int slot = ret_val & 0xFF;
    int sidx = page * 13 + slot; /* 0-based: scene_(sidx+1).mes */
    int lo = -1, hi = -1;
    if (sidx == 6)       { lo = 3320; hi = 3323; } /* scene_07.mes */
    else if (sidx == 15) { lo = 3324; hi = 3325; } /* scene_16.mes */
    else if (sidx == 23) { lo = 3326; hi = 3327; } /* scene_24.mes */
    else if (sidx == 30) { lo = 3310; hi = 3311; } /* scene_31.mes */
    if (lo < 0) return;
    int any = 0;
    for (int f = lo; f <= hi; f++) {
        if (rt->vm->bytes[f] != 0) { any = 1; break; }
    }
    if (!any) {
        for (int f = lo; f <= hi; f++) rt->vm->bytes[f] = 1;
        if (rt->vm->byte_count <= (unsigned)hi) rt->vm->byte_count = (unsigned)hi + 1u;
    }
}

static void debris_sc_close(Ai6Runtime *rt, int ret_val) {
    debris_sc_ensure_branch_flags(rt, ret_val);
    ai6_image_free(&rt->debris_sc_parts);
    for (int i = 0; i < 13; i++) ai6_image_free(&rt->debris_sc_thumbs[i]);
    rt->debris_sc_thumb_page = -1;
    rt->debris_sc_anim_idx = -1;
    rt->debris_sc_anim_frame = 0;
    rt->debris_sc_anim_timer = 0.0f;
    rt->sc_hover = -1;
    rt->mouse_clicked = 0;
    rt->mouse_rclicked = 0;
    rt->key_enter = 0;
    rt->key_cancel = 0;
    rt->extra_ret_val = ret_val;
    finish_extra_mode(rt);
}

static void debris_sc_ensure_thumbs_page(Ai6Runtime *rt, int page) {
    if (page < 0 || page >= 8) return;
    if (rt->debris_sc_thumb_page == page) return;
    for (int i = 0; i < 13; i++) ai6_image_free(&rt->debris_sc_thumbs[i]);
    rt->debris_sc_thumb_page = page;
    rt->debris_sc_anim_idx = -1;
    rt->debris_sc_anim_frame = 0;
    rt->debris_sc_anim_timer = 0.0f;
    for (int s = 0; s < 13; s++) {
        int idx = page * 13 + s;
        if (idx < AI6_DEBRIS_SCENE_COUNT && k_debris_scenes[idx].thumb) {
            (void)ai6_runtime_load_image(rt, k_debris_scenes[idx].thumb, &rt->debris_sc_thumbs[s]);
        }
    }
}

static void update_draw_scene_mode_debris(Ai6Runtime *rt, float dt_sec) {
    static const int k_sc_pos[13][2] = {
        { 24, 118}, {176, 118}, {328, 118}, {480, 118},
        { 24, 246}, {176, 246}, {328, 246}, {480, 246}, {632, 246},
        {176, 374}, {328, 374}, {480, 374}, {632, 374}
    };
    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 800) / 2;
    int oy = (H - 600) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;

    if (rt->gallery_page < 0 || rt->gallery_page >= 8) rt->gallery_page = 0;
    if (rt->wheel_delta < 0) { rt->gallery_page = (rt->gallery_page + 1) % 8; rt->sc_hover = -1; }
    else if (rt->wheel_delta > 0) { rt->gallery_page = (rt->gallery_page + 7) % 8; rt->sc_hover = -1; }
    if (rt->key_right) {
        if (rt->sc_hover < 0) rt->sc_hover = 0;
        else if (rt->sc_hover < 12) rt->sc_hover++;
        else { rt->gallery_page = (rt->gallery_page + 1) % 8; rt->sc_hover = 0; }
    } else if (rt->key_left) {
        if (rt->sc_hover < 0) rt->sc_hover = 12;
        else if (rt->sc_hover > 0) rt->sc_hover--;
        else { rt->gallery_page = (rt->gallery_page + 7) % 8; rt->sc_hover = 12; }
    } else if (rt->key_down) {
        if (rt->sc_hover < 0) rt->sc_hover = 0;
        else if (rt->sc_hover < 4) rt->sc_hover += 4;
        else if (rt->sc_hover < 9) rt->sc_hover = (rt->sc_hover == 4) ? 9 : (rt->sc_hover + 4);
    } else if (rt->key_up) {
        if (rt->sc_hover < 0) rt->sc_hover = 0;
        else if (rt->sc_hover >= 9) rt->sc_hover -= 4;
        else if (rt->sc_hover >= 4) rt->sc_hover = (rt->sc_hover == 8) ? 3 : (rt->sc_hover - 4);
    }

    int page = rt->gallery_page;
    int all_unlocked = !debris_any_scene_unlocked(rt);
    int has_parts = (rt->debris_sc_parts.bgra && rt->debris_sc_parts.w >= 976 && rt->debris_sc_parts.h >= 516);
    debris_sc_ensure_thumbs_page(rt, page);

    int hover_id = -1;
    if (rt->debris_sc_area.count > 0) {
        ai6_area_hit(&rt->debris_sc_area, mx, my, &hover_id);
        if (hover_id < 0 && my >= 24 && my < 40 && mx >= 196 && mx < 800) {
            ai6_area_hit(&rt->debris_sc_area, mx, 12, &hover_id);
        }
        if (hover_id < 0 && pt_in(mx, my, 610, 560, 190, 40)) {
            hover_id = 512;
        }
    } else {
        if (pt_in(mx, my, 610, 560, 190, 40)) {
            hover_id = 512;
        } else if (my >= 0 && my < 40 && mx >= 196 && mx < 800) {
            int p = (mx - 196) / 72;
            if (p > 7) p = 7;
            hover_id = 256 + p;
        } else {
            for (int s = 0; s < 13; s++) {
                if (pt_in(mx, my, k_sc_pos[s][0], k_sc_pos[s][1], 144, 109)) {
                    hover_id = s;
                    break;
                }
            }
        }
    }
    if ((rt->mouse_moved || rt->mouse_clicked) && hover_id >= 0 && hover_id < 13) {
        rt->sc_hover = hover_id;
    }

    /* Update multi-frame hover preview timer (~1.2s/frame) */
    int anim_slot = (hover_id >= 0 && hover_id < 13) ? hover_id : rt->sc_hover;
    if (anim_slot >= 0 && anim_slot < 13) {
        int sidx = page * 13 + anim_slot;
        int unlocked = all_unlocked || debris_flag_set(rt, k_debris_scenes[sidx].flag);
        int frames = (int)k_debris_scenes[sidx].frames;
        if (unlocked && frames > 1) {
            if (rt->debris_sc_anim_idx != anim_slot) {
                rt->debris_sc_anim_idx = anim_slot;
                rt->debris_sc_anim_frame = 0;
                rt->debris_sc_anim_timer = 0.0f;
            } else {
                rt->debris_sc_anim_timer += dt_sec;
                if (rt->debris_sc_anim_timer >= 1.2f) {
                    rt->debris_sc_anim_timer -= 1.2f;
                    rt->debris_sc_anim_frame = (rt->debris_sc_anim_frame + 1) % frames;
                }
            }
        } else {
            rt->debris_sc_anim_idx = -1;
            rt->debris_sc_anim_frame = 0;
            rt->debris_sc_anim_timer = 0.0f;
        }
    } else {
        rt->debris_sc_anim_idx = -1;
        rt->debris_sc_anim_frame = 0;
        rt->debris_sc_anim_timer = 0.0f;
    }

    /* 50% dim over scenemode.akb in layers[0] */
    ai6_ui_draw_rect(&rt->screen, ox, oy, 800, 600, 0, 0, 0, 128);

    if (has_parts) {
        ai6_image_blit(&rt->screen, ox + 0,   oy + 46, &rt->debris_sc_parts, 0,   0,   88,  516, 1, 255);
        ai6_image_blit(&rt->screen, ox + 712, oy + 46, &rt->debris_sc_parts, 88,  0,   88,  516, 1, 255);
        ai6_image_blit(&rt->screen, ox + 0,   oy + 0,  &rt->debris_sc_parts, 176, 208, 312, 28,  1, 255);
        for (int p = 7; p >= 0; p--) {
            int st = (p == page) ? 2 : ((hover_id == 256 + p) ? 1 : 0);
            ai6_image_blit(&rt->screen, ox + 196 + p * 72, oy + 0, &rt->debris_sc_parts,
                           176 + p * 100, st * 24, 100, 24, 1, 255);
        }
    } else {
        draw_str_utf8(rt, ox + 16, oy + 6, 240, 18, "SCENE MODE", 250, 230, 240);
    }

    int selected_slot = -1;
    for (int s = 0; s < 13; s++) {
        int sx_dst = 0, sy_dst = 0;
        if (!debris_area_rect_pos(&rt->debris_sc_area, s, &sx_dst, &sy_dst)) {
            sx_dst = k_sc_pos[s][0];
            sy_dst = k_sc_pos[s][1];
        }
        int sidx = page * 13 + s;
        int unlocked = all_unlocked || debris_flag_set(rt, k_debris_scenes[sidx].flag);
        int is_hov = (hover_id == s || rt->sc_hover == s);

        if (has_parts) {
            ai6_image_blit(&rt->screen, ox + sx_dst, oy + sy_dst, &rt->debris_sc_parts,
                           176, 96, 144, 109, 1, 255);
        } else {
            ai6_ui_draw_rect(&rt->screen, ox + sx_dst, oy + sy_dst, 144, 109, 24, 22, 34, 215);
        }

        if (unlocked) {
            int fidx = (rt->debris_sc_anim_idx == s) ? rt->debris_sc_anim_frame : 0;
            const Ai6Image *th = &rt->debris_sc_thumbs[s];
            if (th->bgra && th->w >= 140 && th->h >= 105) {
                int src_x = 0, src_y = 0;
                if (th->w >= (fidx + 1) * 140) {
                    src_x = fidx * 140;
                } else if (th->h >= (fidx + 1) * 105) {
                    src_y = fidx * 105;
                }
                ai6_image_blit(&rt->screen, ox + sx_dst + 2, oy + sy_dst + 2,
                               th, src_x, src_y, 140, 105, 0, 255);
            } else {
                ai6_ui_draw_rect(&rt->screen, ox + sx_dst + 2, oy + sy_dst + 2, 140, 105, 44, 34, 62, 235);
                char lbl[32];
                snprintf(lbl, sizeof(lbl), "Scene #%03d", sidx + 1);
                draw_str_utf8(rt, ox + sx_dst + 24, oy + sy_dst + 42, 110, 15, lbl, 240, 235, 248);
            }
            if (is_hov) {
                if (has_parts) {
                    ai6_image_blit(&rt->screen, ox + sx_dst, oy + sy_dst, &rt->debris_sc_parts,
                                   320, 96, 144, 109, 1, 255);
                } else {
                    ai6_ui_draw_border(&rt->screen, ox + sx_dst, oy + sy_dst, 144, 109, 255, 210, 120, 255);
                }
            }
            if ((rt->mouse_clicked && hover_id == s) || (rt->key_enter && rt->sc_hover == s)) {
                selected_slot = s;
            }
        }
    }

    if (has_parts) {
        int ret_st = (hover_id == 512) ? (rt->mouse_down ? 2 : 1) : 0;
        ai6_image_blit(&rt->screen, ox + 628, oy + 576, &rt->debris_sc_parts,
                       176, 236 + ret_st * 24, 172, 24, 1, 255);
    } else {
        ai6_ui_draw_rect(&rt->screen, ox + 628, oy + 572, 160, 26, hover_id == 512 ? 190 : 50, 42, 66, 235);
        draw_str_utf8(rt, ox + 682, oy + 576, 90, 15, "返回", 255, 255, 255);
    }

    if (selected_slot >= 0) {
        debris_sc_close(rt, (page << 8) | selected_slot);
    } else if (rt->mouse_clicked && hover_id >= 256 && hover_id <= 263) {
        rt->mouse_clicked = 0;
        rt->gallery_page = hover_id - 256;
        rt->sc_hover = -1;
    } else if ((rt->mouse_clicked && hover_id == 512) || rt->mouse_rclicked || rt->key_cancel) {
        debris_sc_close(rt, -1);
    }
}

static void debris_music_close(Ai6Runtime *rt) {
    ai6_audio_bgm_stop(rt->audio);
    rt->bgm_playing_idx = -1;
    ai6_image_free(&rt->debris_music_parts);
    rt->mouse_clicked = 0;
    rt->mouse_rclicked = 0;
    rt->key_enter = 0;
    rt->key_cancel = 0;
    finish_extra_mode(rt);
}

static void update_draw_bgm_mode_debris(Ai6Runtime *rt) {
    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 800) / 2;
    int oy = (H - 600) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;
    int all_unlocked = !debris_any_music_unlocked(rt);
    int has_parts = (rt->debris_music_parts.bgra &&
                     rt->debris_music_parts.w >= 1216 && rt->debris_music_parts.h >= 532);

    int hover_id = -1;
    if (rt->debris_music_area.count > 0) {
        ai6_area_hit(&rt->debris_music_area, mx, my, &hover_id);
        if (hover_id < 0 && my >= 560 && my < 576) {
            if (mx >= 628 && mx < 800) hover_id = 257;
            else if (mx >= 480 && mx < 628) hover_id = 256;
        }
    } else {
        if (pt_in(mx, my, 628, 560, 172, 40)) hover_id = 257;
        else if (pt_in(mx, my, 480, 560, 148, 40)) hover_id = 256;
        else {
            for (int i = 0; i < AI6_DEBRIS_BGM_COUNT; i++) {
                if (pt_in(mx, my, 36 + i * 40, 64 + i * 40, 304, 36)) {
                    hover_id = i;
                    break;
                }
            }
        }
    }

    if (has_parts) {
        /* Banner (0, 504, 312x28) -> (0, 0) */
        ai6_image_blit(&rt->screen, ox + 0, oy + 0, &rt->debris_music_parts, 0, 504, 312, 28, 1, 255);
    } else {
        draw_str_utf8(rt, ox + 16, oy + 6, 240, 18, "MUSIC MODE", 250, 230, 240);
    }

    for (int i = 0; i < AI6_DEBRIS_BGM_COUNT; i++) {
        int bx = 36 + i * 40;
        int by = 64 + i * 40;
        int unlocked = all_unlocked || debris_flag_set(rt, 3110 + i);
        int st = !unlocked ? 3 : (rt->bgm_playing_idx == i ? 2 : (hover_id == i ? 1 : 0));
        if (has_parts) {
            ai6_image_blit(&rt->screen, ox + bx, oy + by, &rt->debris_music_parts,
                           st * 304, i * 36, 304, 36, 1, 255);
        } else {
            ai6_ui_draw_rect(&rt->screen, ox + bx, oy + by, 304, 36,
                             !unlocked ? 18 : st == 2 ? 185 : st == 1 ? 75 : 32,
                             !unlocked ? 16 : st == 2 ? 55  : st == 1 ? 45 : 26,
                             !unlocked ? 24 : st == 2 ? 110 : st == 1 ? 90 : 48, 230);
            char lbl[64];
            snprintf(lbl, sizeof(lbl), "Track %02d  %s", i + 1, k_debris_bgms[i]);
            draw_str_utf8(rt, ox + bx + 14, oy + by + 8, 280, 15, lbl,
                          unlocked ? 245 : 110, unlocked ? 240 : 110, unlocked ? 250 : 125);
        }
    }

    /* STOP (id=256 at 480,576) & RETURN (id=257 at 628,576) — exact AI6WIN.exe 0x476cb1 / 0x476d22 */
    if (has_parts) {
        if (rt->bgm_playing_idx < 0) {
            ai6_image_blit(&rt->screen, ox + 480, oy + 576, &rt->debris_music_parts,
                           344, 432, 172, 24, 1, 255);
        } else {
            int st = (hover_id == 256) ? (rt->mouse_down ? 2 : 1) : 0;
            ai6_image_blit(&rt->screen, ox + 480, oy + 576, &rt->debris_music_parts,
                           172, 432 + st * 24, 172, 24, 1, 255);
        }
        int ret_st = (hover_id == 257) ? (rt->mouse_down ? 2 : 1) : 0;
        ai6_image_blit(&rt->screen, ox + 628, oy + 576, &rt->debris_music_parts,
                       0, 432 + ret_st * 24, 172, 24, 1, 255);
    } else {
        ai6_ui_draw_rect(&rt->screen, ox + 480, oy + 572, 136, 26,
                         (rt->bgm_playing_idx >= 0 && hover_id == 256) ? 185 : 44, 38, 62, 235);
        draw_str_utf8(rt, ox + 528, oy + 576, 80, 15, "停止",
                      rt->bgm_playing_idx >= 0 ? 255 : 120,
                      rt->bgm_playing_idx >= 0 ? 255 : 120,
                      rt->bgm_playing_idx >= 0 ? 255 : 130);
        ai6_ui_draw_rect(&rt->screen, ox + 628, oy + 572, 160, 26, hover_id == 257 ? 190 : 50, 42, 66, 235);
        draw_str_utf8(rt, ox + 682, oy + 576, 90, 15, "返回", 255, 255, 255);
    }

    if (rt->mouse_clicked && hover_id >= 0 && hover_id < AI6_DEBRIS_BGM_COUNT) {
        rt->mouse_clicked = 0;
        if (all_unlocked || debris_flag_set(rt, 3110 + hover_id)) {
            rt->bgm_playing_idx = hover_id;
            ai6_audio_bgm_play(rt->audio, k_debris_bgms[hover_id], 1);
        }
    } else if (rt->mouse_clicked && hover_id == 256) {
        rt->mouse_clicked = 0;
        if (rt->bgm_playing_idx >= 0) {
            ai6_audio_bgm_stop(rt->audio);
            rt->bgm_playing_idx = -1;
        }
    } else if (rt->mouse_rclicked) {
        rt->mouse_rclicked = 0;
        if (rt->bgm_playing_idx >= 0) {
            /* Exact AI6WIN.exe CMusicMode: first right-click stops playback without exiting */
            ai6_audio_bgm_stop(rt->audio);
            rt->bgm_playing_idx = -1;
        } else {
            debris_music_close(rt);
        }
    } else if ((rt->mouse_clicked && hover_id == 257) || rt->key_cancel) {
        debris_music_close(rt);
    }
}

static void debris_mov_close(Ai6Runtime *rt, int ret_val) {
    ai6_movie_stop(&rt->movie);
    ai6_image_free(&rt->debris_mov_parts);
    rt->debris_mov_hover = -1;
    rt->debris_mov_preview_idx = -1;
    rt->mouse_clicked = 0;
    rt->mouse_rclicked = 0;
    rt->key_enter = 0;
    rt->key_cancel = 0;
    rt->extra_ret_val = ret_val;
    finish_extra_mode(rt);
}

static void update_draw_movie_view_debris(Ai6Runtime *rt, float dt_sec) {
    (void)dt_sec;
    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 800) / 2;
    int oy = (H - 600) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;
    int all_unlocked = !debris_any_movie_unlocked(rt);
    int has_parts = (rt->debris_mov_parts.bgra &&
                     rt->debris_mov_parts.w >= 609 && rt->debris_mov_parts.h >= 1392);

    int hover_id = -1;
    if (rt->debris_mov_area.count > 0) {
        ai6_area_hit(&rt->debris_mov_area, mx, my, &hover_id);
    } else {
        for (int idx = 0; idx < AI6_DEBRIS_MOVIE_COUNT; idx++) {
            int row = idx / 21, col = idx % 21;
            int bx = 96 + col * 29;
            int by = (row == 0) ? 8 : 187;
            int bh = (row == 0) ? 154 : 153;
            if (pt_in(mx, my, bx, by, 29, bh)) { hover_id = idx; break; }
        }
    }
    if (hover_id >= AI6_DEBRIS_MOVIE_COUNT) hover_id = -1;
    if (hover_id >= 0 && !(all_unlocked || debris_flag_set(rt, 3400 + hover_id))) {
        hover_id = -1;
    }

    int hov_ret = pt_in(mx, my, 644, 560, 140, 32);

    if (rt->mouse_moved || rt->mouse_clicked) {
        rt->debris_mov_hover = hover_id;
    }
    if (rt->key_right || rt->key_left || rt->key_up || rt->key_down) {
        int cur = rt->debris_mov_hover;
        int delta = rt->key_right ? 1 : (rt->key_left ? -1 : (rt->key_down ? 21 : -21));
        if (cur < 0) cur = (delta > 0) ? -1 : AI6_DEBRIS_MOVIE_COUNT;
        for (int step = 1; step <= AI6_DEBRIS_MOVIE_COUNT; step++) {
            int cand = (cur + delta * step) % AI6_DEBRIS_MOVIE_COUNT;
            if (cand < 0) cand += AI6_DEBRIS_MOVIE_COUNT;
            if (all_unlocked || debris_flag_set(rt, 3400 + cand)) {
                rt->debris_mov_hover = cand;
                break;
            }
        }
    }

    int active_hov = (hover_id >= 0) ? hover_id : rt->debris_mov_hover;
    if (active_hov >= 0 && !(all_unlocked || debris_flag_set(rt, 3400 + active_hov))) {
        active_hov = -1;
    }

    /* Check selection / exit BEFORE opening or decoding any new hover preview .vsd */
    if (rt->mouse_clicked && hover_id >= 0) {
        debris_mov_close(rt, hover_id + 1);
        return;
    }
    if (rt->key_enter && active_hov >= 0) {
        debris_mov_close(rt, active_hov + 1);
        return;
    }
    if ((rt->mouse_clicked && hov_ret) || rt->mouse_rclicked || rt->key_cancel) {
        debris_mov_close(rt, -1);
        return;
    }

    /* Draw all unlocked books on the 2x21 bookshelf (moviemode_p.akb 609x1392, 32-bit RGBA) */
    for (int idx = 0; idx < AI6_DEBRIS_MOVIE_COUNT; idx++) {
        if (!(all_unlocked || debris_flag_set(rt, 3400 + idx))) continue;
        int row = idx / 21;
        int col = idx % 21;
        int st = (active_hov == idx) ? ((rt->mouse_down && hover_id == idx) ? 2 : 1) : 0;
        int dx = ox + 96 + col * 29;
        if (has_parts) {
            if (row == 0) {
                ai6_image_blit(&rt->screen, dx, oy + 8, &rt->debris_mov_parts,
                               col * 29, st * 384, 29, 175, 1, 255);
            } else {
                ai6_image_blit(&rt->screen, dx, oy + 187, &rt->debris_mov_parts,
                               col * 29, st * 384 + 175, 29, 209, 1, 255);
            }
        } else {
            int dy = oy + (row == 0 ? 8 : 187);
            int bh = (row == 0) ? 154 : 153;
            ai6_ui_draw_rect(&rt->screen, dx + 1, dy, 27, bh,
                             st > 0 ? 180 : 62, st > 0 ? 70 : 42, st > 0 ? 115 : 58, 235);
            ai6_ui_draw_border(&rt->screen, dx + 1, dy, 27, bh, 210, 170, 185, 220);
        }
    }

    /* Hover preview window at (240, 356, 320x240) */
    if (active_hov >= 0 && active_hov < AI6_DEBRIS_MOVIE_COUNT) {
        if (has_parts) {
            ai6_image_blit(&rt->screen, ox + 240, oy + 356, &rt->debris_mov_parts,
                           0, 1152, 320, 240, 1, 255);
        } else {
            ai6_ui_draw_rect(&rt->screen, ox + 240, oy + 356, 320, 240, 18, 16, 26, 235);
            ai6_ui_draw_border(&rt->screen, ox + 240, oy + 356, 320, 240, 210, 155, 185, 230);
        }
        if (rt->debris_mov_preview_idx != active_hov) {
            ai6_movie_stop(&rt->movie);
            rt->debris_mov_preview_idx = active_hov;
            uint8_t *raw = NULL;
            size_t sz = 0;
            if (ai6_runtime_read_data(rt, k_debris_movies[active_hov], &raw, &sz) == 0 && raw) {
                if (ai6_movie_load_mov(&rt->movie, raw, sz) == 0 && rt->movie.table.count > 0) {
                    Ai6MovEntry *e0 = &rt->movie.table.entries[0];
                    e0->loop = 1;
                    if (e0->seg_count > 0) e0->segs[e0->seg_count - 1].loop = 1;
                    (void)ai6_movie_play_entry(&rt->movie, rt->game_dir, 0);
                }
                free(raw);
            }
        }
        if (rt->movie.active && rt->movie.bgra) {
            Ai6Image mf = { 0, 0, rt->movie.width, rt->movie.height, rt->movie.bgra };
            debris_blit_scaled_rect(&rt->screen, ox + 240, oy + 356, 320, 240, &mf, 1);
        }
    } else if (rt->debris_mov_preview_idx >= 0) {
        ai6_movie_stop(&rt->movie);
        rt->debris_mov_preview_idx = -1;
    }

    /* Mobile-friendly Return button outside books (y<=340) and preview (x<=560) */
    ai6_ui_draw_rect(&rt->screen, ox + 644, oy + 560, 140, 32,
                     hov_ret ? 190 : 34, hov_ret ? 52 : 24, hov_ret ? 95 : 42, 225);
    ai6_ui_draw_border(&rt->screen, ox + 644, oy + 560, 140, 32, 225, 175, 195, 210);
    draw_str_utf8(rt, ox + 676, oy + 566, 96, 16, "返回标题", 255, 248, 252);
}

/* ---- Native gatenkei (Boku no Kanojo wa Gatenkei) CG Mode & Scene Replay ---- */

static int gatenkei_any_cg_unlocked(const Ai6Runtime *rt) {
    for (int g = 0; g < AI6_GATENKEI_CG_GROUP_COUNT; g++) {
        const Ai6GatenkeiCgGroup *grp = &k_gatenkei_cg_groups[g];
        if (debris_flag_set(rt, grp->main_flag)) return 1;
        for (int k = 0; k < (int)grp->var_count; k++) {
            if (debris_flag_set(rt, grp->flags[k])) return 1;
        }
    }
    return 0;
}

static int gatenkei_any_scene_unlocked(const Ai6Runtime *rt) {
    for (int i = 0; i < AI6_GATENKEI_SCENE_COUNT; i++) {
        if (debris_flag_set(rt, k_gatenkei_scenes[i].flag)) return 1;
    }
    return 0;
}

static void gatenkei_cg_close(Ai6Runtime *rt) {
    ai6_image_free(&rt->debris_cg_parts);
    ai6_image_free(&rt->debris_cg_page_sheet);
    ai6_image_free(&rt->debris_cg_var_sheet);
    ai6_image_free(&rt->gallery_img);
    rt->debris_cg_loaded_page = -1;
    rt->debris_cg_loaded_group = -1;
    rt->debris_cg_view_stage = 0;
    rt->gallery_view_group = -1;
    rt->gallery_view_var = 0;
    rt->gallery_scroll_y = 0.0f;
    rt->mouse_clicked = 0;
    rt->mouse_rclicked = 0;
    rt->key_enter = 0;
    rt->key_cancel = 0;
    finish_extra_mode(rt);
}

static void gatenkei_cg_ensure_page_sheet(Ai6Runtime *rt, int page) {
    if (page < 0 || page >= 7) return;
    if (rt->debris_cg_loaded_page == page && rt->debris_cg_page_sheet.bgra) return;
    ai6_image_free(&rt->debris_cg_page_sheet);
    rt->debris_cg_loaded_page = page;
    char fn[32];
    snprintf(fn, sizeof(fn), "cg_p%02d.akb", page + 1);
    (void)ai6_runtime_load_image(rt, fn, &rt->debris_cg_page_sheet);
}

static void gatenkei_cg_ensure_var_sheet(Ai6Runtime *rt, int group_idx) {
    if (group_idx < 0 || group_idx >= AI6_GATENKEI_CG_GROUP_COUNT) return;
    if (rt->debris_cg_loaded_group == group_idx && rt->debris_cg_var_sheet.bgra) return;
    ai6_image_free(&rt->debris_cg_var_sheet);
    rt->debris_cg_loaded_group = group_idx;
    const Ai6GatenkeiCgGroup *grp = &k_gatenkei_cg_groups[group_idx];
    if (grp->var_sheet && grp->var_sheet[0]) {
        (void)ai6_runtime_load_image(rt, grp->var_sheet, &rt->debris_cg_var_sheet);
    }
}

static void gatenkei_cg_load_full(Ai6Runtime *rt, int group_idx, int var_idx) {
    if (group_idx < 0 || group_idx >= AI6_GATENKEI_CG_GROUP_COUNT) return;
    const Ai6GatenkeiCgGroup *grp = &k_gatenkei_cg_groups[group_idx];
    if (var_idx < 0 || var_idx >= (int)grp->var_count) return;
    rt->gallery_view_group = group_idx;
    rt->gallery_view_var = var_idx;
    rt->gallery_scroll_y = 0.0f;
    rt->gallery_page = group_idx / 14;
    rt->debris_cg_view_stage = 2;
    ai6_image_free(&rt->gallery_img);
    const char *stem = grp->stems[var_idx];
    if (stem && stem[0]) {
        char fn[64];
        snprintf(fn, sizeof(fn), "%s.akb", stem);
        (void)ai6_runtime_load_image(rt, fn, &rt->gallery_img);
    }
}

static void gatenkei_cg_slot_fallback_pos(int slot, int *out_x, int *out_y) {
    static const int k_gk_cg_pos[14][2] = {
        { 24, 118}, {176, 118}, {328, 118}, {480, 118}, {632, 118},
        {100, 246}, {252, 246}, {404, 246}, {556, 246},
        { 24, 374}, {176, 374}, {328, 374}, {480, 374}, {632, 374}
    };
    if (slot >= 0 && slot < 14) {
        *out_x = k_gk_cg_pos[slot][0];
        *out_y = k_gk_cg_pos[slot][1];
    } else {
        *out_x = 24;
        *out_y = 118;
    }
}

static void gatenkei_cg_draw_grid(Ai6Runtime *rt, int ox, int oy, int page, int hover_id, int all_unlocked) {
    int has_parts = (rt->debris_cg_parts.bgra && rt->debris_cg_parts.w >= 976 && rt->debris_cg_parts.h >= 516);
    const Ai6Area *area = &rt->debris_cg_area[0];

    /* Solid black background (matches cgmode_bg.akb 800x600 solid #000000 without clobbering layers[0]) */
    ai6_ui_draw_rect(&rt->screen, ox, oy, 800, 600, 0, 0, 0, 255);
    gatenkei_cg_ensure_page_sheet(rt, page);

    if (has_parts) {
        /* Left/right warm amber side bars & top-left CG MODE header */
        ai6_image_blit(&rt->screen, ox + 0,   oy + 46, &rt->debris_cg_parts, 0,   0,   88,  516, 1, 255);
        ai6_image_blit(&rt->screen, ox + 712, oy + 46, &rt->debris_cg_parts, 88,  0,   88,  516, 1, 255);
        ai6_image_blit(&rt->screen, ox + 0,   oy + 0,  &rt->debris_cg_parts, 176, 208, 312, 28,  1, 255);

        /* 7 overlapping page tabs (page1..page7) drawn right-to-left (p=6 down to 0) */
        for (int p = 6; p >= 0; p--) {
            int st = (p == page) ? 2 : ((hover_id == 256 + p) ? 1 : 0);
            ai6_image_blit(&rt->screen, ox + 268 + p * 72, oy + 0, &rt->debris_cg_parts,
                           176 + p * 100, st * 24, 100, 24, 1, 255);
        }
    } else {
        draw_str_utf8(rt, ox + 16, oy + 6, 240, 18, "CG MODE", 250, 232, 200);
    }

    for (int s = 0; s < 14; s++) {
        int sx_dst = 0, sy_dst = 0;
        if (!debris_area_rect_pos(area, s, &sx_dst, &sy_dst)) {
            gatenkei_cg_slot_fallback_pos(s, &sx_dst, &sy_dst);
        }
        int g_idx = page * 14 + s;
        const Ai6GatenkeiCgGroup *grp = &k_gatenkei_cg_groups[g_idx];

        /* 144x109 slot base frame (cgmode_p.akb lower row y=308) */
        if (has_parts) {
            ai6_image_blit(&rt->screen, ox + sx_dst, oy + sy_dst, &rt->debris_cg_parts,
                           176, 308, 144, 109, 1, 255);
        } else {
            ai6_ui_draw_rect(&rt->screen, ox + sx_dst, oy + sy_dst, 144, 109, 20, 22, 30, 220);
        }

        int unlocked_vars = 0;
        for (int k = 0; k < (int)grp->var_count; k++) {
            if (all_unlocked || debris_flag_set(rt, grp->flags[k])) unlocked_vars++;
        }
        if (unlocked_vars == 0 && debris_flag_set(rt, grp->main_flag)) {
            unlocked_vars = 1;
        }

        if (unlocked_vars > 0) {
            /* Exact AI6WIN.exe 0x4b0ed0..0x4b0f1a: tx=(s%5)*140, ty=(s/5)*105 in cg_p01..07.akb */
            int tx = (s % 5) * 140;
            int ty = (s / 5) * 105;
            if (rt->debris_cg_page_sheet.bgra &&
                tx + 140 <= rt->debris_cg_page_sheet.w && ty + 105 <= rt->debris_cg_page_sheet.h) {
                ai6_image_blit(&rt->screen, ox + sx_dst + 2, oy + sy_dst + 2,
                               &rt->debris_cg_page_sheet, tx, ty, 140, 105, 0, 255);
            } else {
                ai6_ui_draw_rect(&rt->screen, ox + sx_dst + 2, oy + sy_dst + 2, 140, 105, 36, 40, 52, 235);
                char lbl[24];
                snprintf(lbl, sizeof(lbl), "CG %02d", g_idx + 1);
                draw_str_utf8(rt, ox + sx_dst + 44, oy + sy_dst + 44, 80, 15, lbl, 245, 240, 230);
            }

            /* Exact AI6WIN.exe 0x4b0fe2..0x4b115b: variation count digits (12x20 at sy=236) */
            if (has_parts && grp->var_count > 1) {
                int dy = oy + sy_dst + 85;
                int vc = (int)grp->var_count;
                if (vc < 10) {
                    debris_cg_draw_digit(rt, ox + sx_dst + 104, dy, unlocked_vars % 10);
                    debris_cg_draw_digit(rt, ox + sx_dst + 116, dy, 10);
                    debris_cg_draw_digit(rt, ox + sx_dst + 128, dy, vc % 10);
                } else {
                    if (unlocked_vars >= 10) {
                        debris_cg_draw_digit(rt, ox + sx_dst + 80, dy, (unlocked_vars / 10) % 10);
                    }
                    debris_cg_draw_digit(rt, ox + sx_dst + 92,  dy, unlocked_vars % 10);
                    debris_cg_draw_digit(rt, ox + sx_dst + 104, dy, 10);
                    debris_cg_draw_digit(rt, ox + sx_dst + 116, dy, (vc / 10) % 10);
                    debris_cg_draw_digit(rt, ox + sx_dst + 128, dy, vc % 10);
                }
            }

            if (hover_id == s) {
                if (has_parts) {
                    ai6_image_blit(&rt->screen, ox + sx_dst, oy + sy_dst, &rt->debris_cg_parts,
                                   320, 308, 144, 109, 1, 255);
                } else {
                    ai6_ui_draw_border(&rt->screen, ox + sx_dst, oy + sy_dst, 144, 109, 255, 200, 100, 255);
                }
            }
        }
    }

    if (has_parts) {
        int ret_st = (hover_id == 512) ? (rt->mouse_down ? 2 : 1) : 0;
        ai6_image_blit(&rt->screen, ox + 628, oy + 576, &rt->debris_cg_parts,
                       176, 236 + ret_st * 24, 172, 24, 1, 255);
    } else {
        ai6_ui_draw_rect(&rt->screen, ox + 628, oy + 572, 160, 26, hover_id == 512 ? 195 : 42, 72, 52, 235);
        draw_str_utf8(rt, ox + 686, oy + 576, 80, 15, "返回", 255, 255, 255);
    }
}

static void update_draw_cg_gallery_gatenkei(Ai6Runtime *rt, float dt_sec) {
    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 800) / 2;
    int oy = (H - 600) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;
    int all_unlocked = !gatenkei_any_cg_unlocked(rt);
    int has_parts = (rt->debris_cg_parts.bgra && rt->debris_cg_parts.w >= 976 && rt->debris_cg_parts.h >= 516);

    /* Stage 2: Fullscreen CG Viewer */
    if (rt->debris_cg_view_stage == 2 &&
        rt->gallery_view_group >= 0 && rt->gallery_view_group < AI6_GATENKEI_CG_GROUP_COUNT) {
        const Ai6GatenkeiCgGroup *grp = &k_gatenkei_cg_groups[rt->gallery_view_group];
        if (rt->gallery_img.bgra) {
            int iw = rt->gallery_img.w, ih = rt->gallery_img.h;
            if (ih > H && iw <= W) {
                int max_scroll = ih - H;
                if (rt->key_down || rt->wheel_delta < 0) rt->gallery_scroll_y += 60.0f;
                else if (rt->key_up || rt->wheel_delta > 0) rt->gallery_scroll_y -= 60.0f;
                else if (rt->gallery_scroll_y < (float)max_scroll) rt->gallery_scroll_y += dt_sec * 120.0f;
                if (rt->gallery_scroll_y < 0.0f) rt->gallery_scroll_y = 0.0f;
                if (rt->gallery_scroll_y > (float)max_scroll) rt->gallery_scroll_y = (float)max_scroll;
                int sy = (int)rt->gallery_scroll_y;
                int bh = (ih - sy) < H ? (ih - sy) : H;
                if (iw < W || bh < H) ai6_image_fill(&rt->screen, 0, 0, 0, 255);
                ai6_image_blit(&rt->screen, (W - iw) / 2, (H - bh) / 2,
                               &rt->gallery_img, 0, sy, iw, bh, 0, 255);
            } else if (iw > W || ih > H) {
                debris_blit_scaled_rect(&rt->screen, 0, 0, W, H, &rt->gallery_img, 1);
            } else {
                if (iw < W || ih < H) ai6_image_fill(&rt->screen, 0, 0, 0, 255);
                ai6_image_blit(&rt->screen, (W - iw) / 2, (H - ih) / 2,
                               &rt->gallery_img, 0, 0, iw, ih, 0, 255);
            }
        } else {
            ai6_image_fill(&rt->screen, 0, 0, 0, 255);
        }

        if (rt->key_left) {
            rt->key_left = 0;
            int g = rt->gallery_view_group, v = rt->gallery_view_var - 1;
            int found = 0;
            while (g >= 0) {
                const Ai6GatenkeiCgGroup *cg = &k_gatenkei_cg_groups[g];
                if (v < 0) {
                    g--;
                    if (g < 0) break;
                    v = (int)k_gatenkei_cg_groups[g].var_count - 1;
                    continue;
                }
                if (all_unlocked || debris_flag_set(rt, cg->flags[v])) { found = 1; break; }
                v--;
            }
            if (found) gatenkei_cg_load_full(rt, g, v);
        } else if (rt->mouse_clicked || rt->key_enter || rt->key_right) {
            rt->mouse_clicked = 0;
            rt->key_enter = 0;
            rt->key_right = 0;
            int g = rt->gallery_view_group, v = rt->gallery_view_var + 1;
            int found = 0;
            while (g < AI6_GATENKEI_CG_GROUP_COUNT) {
                const Ai6GatenkeiCgGroup *cg = &k_gatenkei_cg_groups[g];
                if (v < (int)cg->var_count) {
                    if (all_unlocked || debris_flag_set(rt, cg->flags[v])) { found = 1; break; }
                    v++;
                } else {
                    /* Stay within multi-var group -> return to variation picker; single-var -> advance */
                    if (grp->var_count > 1) break;
                    g++;
                    v = 0;
                }
            }
            if (found) {
                gatenkei_cg_load_full(rt, g, v);
            } else if (grp->var_count > 1) {
                gatenkei_cg_ensure_var_sheet(rt, rt->gallery_view_group);
                rt->gallery_page = rt->gallery_view_group / 14;
                rt->debris_cg_view_stage = 1;
            } else {
                rt->gallery_page = rt->gallery_view_group / 14;
                rt->gallery_view_group = -1;
                rt->debris_cg_view_stage = 0;
            }
        } else if (rt->mouse_rclicked || rt->key_cancel) {
            rt->mouse_rclicked = 0;
            rt->key_cancel = 0;
            rt->gallery_page = rt->gallery_view_group / 14;
            if (grp->var_count > 1) {
                gatenkei_cg_ensure_var_sheet(rt, rt->gallery_view_group);
                rt->debris_cg_view_stage = 1;
            } else {
                rt->gallery_view_group = -1;
                rt->debris_cg_view_stage = 0;
            }
        }
        return;
    }

    /* Stage 1: Variation Picker (centered 144x109 grid over dimmed Stage 0) */
    if (rt->debris_cg_view_stage == 1 &&
        rt->gallery_view_group >= 0 && rt->gallery_view_group < AI6_GATENKEI_CG_GROUP_COUNT) {
        int g_idx = rt->gallery_view_group;
        const Ai6GatenkeiCgGroup *grp = &k_gatenkei_cg_groups[g_idx];
        int bg_page = g_idx / 14;
        gatenkei_cg_draw_grid(rt, ox, oy, bg_page, -1, all_unlocked);
        ai6_ui_draw_rect(&rt->screen, ox, oy, 800, 600, 0, 0, 0, 185);
        gatenkei_cg_ensure_var_sheet(rt, g_idx);

        int n = (int)grp->var_count;
        int cols = (n >= 5) ? 5 : n;
        int rows = (n + 4) / 5;
        int grid_w = cols * 144;
        int grid_h = rows * 109;
        int grid_x = (800 - grid_w) / 2;
        int grid_y = (600 - grid_h) / 2;

        int hov_var = -1;
        for (int j = 0; j < n; j++) {
            int tx = grid_x + (j % 5) * 144;
            int ty = grid_y + (j / 5) * 109;
            if (pt_in(mx, my, tx, ty, 144, 109)) {
                hov_var = j;
                break;
            }
        }
        int hov_ret = pt_in(mx, my, 610, 560, 190, 40);

        for (int j = 0; j < n; j++) {
            int cx = ox + grid_x + (j % 5) * 144;
            int cy = oy + grid_y + (j / 5) * 109;
            if (has_parts) {
                ai6_image_blit(&rt->screen, cx, cy, &rt->debris_cg_parts, 176, 308, 144, 109, 1, 255);
            } else {
                ai6_ui_draw_rect(&rt->screen, cx, cy, 144, 109, 22, 24, 32, 225);
            }
            int unlocked = all_unlocked || debris_flag_set(rt, grp->flags[j]);
            if (unlocked) {
                int sx = (j % 5) * 140;
                int sy = (j / 5) * 105;
                if (rt->debris_cg_var_sheet.bgra &&
                    sx + 140 <= rt->debris_cg_var_sheet.w && sy + 105 <= rt->debris_cg_var_sheet.h) {
                    ai6_image_blit(&rt->screen, cx + 2, cy + 2, &rt->debris_cg_var_sheet,
                                   sx, sy, 140, 105, 0, 255);
                } else {
                    ai6_ui_draw_rect(&rt->screen, cx + 2, cy + 2, 140, 105, 36, 40, 52, 235);
                    draw_str_utf8(rt, cx + 16, cy + 44, 112, 14,
                                  grp->stems[j] ? grp->stems[j] : "CG", 245, 240, 230);
                }
                if (hov_var == j) {
                    if (has_parts) {
                        ai6_image_blit(&rt->screen, cx, cy, &rt->debris_cg_parts, 320, 308, 144, 109, 1, 255);
                    } else {
                        ai6_ui_draw_border(&rt->screen, cx, cy, 144, 109, 255, 200, 100, 255);
                    }
                }
            }
        }

        if (has_parts) {
            int ret_st = hov_ret ? (rt->mouse_down ? 2 : 1) : 0;
            ai6_image_blit(&rt->screen, ox + 628, oy + 576, &rt->debris_cg_parts,
                           176, 236 + ret_st * 24, 172, 24, 1, 255);
        } else {
            ai6_ui_draw_rect(&rt->screen, ox + 628, oy + 572, 160, 26, hov_ret ? 195 : 42, 72, 52, 235);
            draw_str_utf8(rt, ox + 686, oy + 576, 80, 15, "返回", 255, 255, 255);
        }

        if (rt->mouse_clicked && hov_var >= 0 && hov_var < n) {
            rt->mouse_clicked = 0;
            if (all_unlocked || debris_flag_set(rt, grp->flags[hov_var])) {
                gatenkei_cg_load_full(rt, g_idx, hov_var);
            }
        } else if (rt->key_enter) {
            rt->key_enter = 0;
            for (int j = 0; j < n; j++) {
                if (all_unlocked || debris_flag_set(rt, grp->flags[j])) {
                    gatenkei_cg_load_full(rt, g_idx, j);
                    break;
                }
            }
        } else if ((rt->mouse_clicked && hov_ret) || rt->mouse_rclicked || rt->key_cancel) {
            rt->mouse_clicked = 0;
            rt->mouse_rclicked = 0;
            rt->key_cancel = 0;
            rt->gallery_page = g_idx / 14;
            rt->gallery_view_group = -1;
            rt->debris_cg_view_stage = 0;
        }
        return;
    }

    /* Stage 0: 7-page CG Grid (14 staggered 144x109 slots via cgmode00.area + cg_p01..07.akb) */
    if (rt->gallery_page < 0 || rt->gallery_page >= 7) rt->gallery_page = 0;
    if (rt->wheel_delta < 0 || rt->key_right) rt->gallery_page = (rt->gallery_page + 1) % 7;
    else if (rt->wheel_delta > 0 || rt->key_left) rt->gallery_page = (rt->gallery_page + 6) % 7;
    int page = rt->gallery_page;
    const Ai6Area *area = &rt->debris_cg_area[0];

    int hover_id = -1;
    if (area->count > 0) {
        ai6_area_hit(area, mx, my, &hover_id);
        if (hover_id < 0 && my >= 24 && my < 42 && mx >= 268 && mx < 800) {
            ai6_area_hit(area, mx, 12, &hover_id);
        }
        if (hover_id < 0 && pt_in(mx, my, 610, 560, 190, 40)) {
            hover_id = 512;
        }
    } else {
        if (pt_in(mx, my, 610, 560, 190, 40)) {
            hover_id = 512;
        } else if (my >= 0 && my < 42 && mx >= 268 && mx < 800) {
            int p = (mx - 268) / 72;
            if (p > 6) p = 6;
            hover_id = 256 + p;
        } else {
            for (int s = 0; s < 14; s++) {
                int sx_dst, sy_dst;
                gatenkei_cg_slot_fallback_pos(s, &sx_dst, &sy_dst);
                if (pt_in(mx, my, sx_dst, sy_dst, 144, 109)) {
                    hover_id = s;
                    break;
                }
            }
        }
    }

    gatenkei_cg_draw_grid(rt, ox, oy, page, hover_id, all_unlocked);

    if (rt->mouse_clicked && hover_id >= 0 && hover_id < 14) {
        rt->mouse_clicked = 0;
        int g_idx = page * 14 + hover_id;
        const Ai6GatenkeiCgGroup *grp = &k_gatenkei_cg_groups[g_idx];
        int first_var = -1;
        for (int k = 0; k < (int)grp->var_count; k++) {
            if (all_unlocked || debris_flag_set(rt, grp->flags[k])) { first_var = k; break; }
        }
        if (first_var < 0 && debris_flag_set(rt, grp->main_flag)) first_var = 0;
        if (first_var >= 0) {
            if (grp->var_count <= 1) {
                gatenkei_cg_load_full(rt, g_idx, first_var);
            } else {
                rt->gallery_view_group = g_idx;
                rt->gallery_view_var = 0;
                gatenkei_cg_ensure_var_sheet(rt, g_idx);
                rt->debris_cg_view_stage = 1;
            }
        }
    } else if (rt->mouse_clicked && hover_id >= 256 && hover_id <= 262) {
        rt->mouse_clicked = 0;
        rt->gallery_page = hover_id - 256;
    } else if ((rt->mouse_clicked && hover_id == 512) || rt->mouse_rclicked || rt->key_cancel) {
        gatenkei_cg_close(rt);
    }
}

static void gatenkei_sc_close(Ai6Runtime *rt, int ret_val) {
    ai6_image_free(&rt->debris_sc_parts);
    ai6_image_free(&rt->debris_cg_page_sheet);
    for (int i = 0; i < 13; i++) ai6_image_free(&rt->debris_sc_thumbs[i]);
    rt->debris_sc_thumb_page = -1;
    rt->debris_sc_anim_idx = -1;
    rt->debris_sc_anim_frame = 0;
    rt->debris_sc_anim_timer = 0.0f;
    rt->sc_hover = -1;
    rt->mouse_clicked = 0;
    rt->mouse_rclicked = 0;
    rt->key_enter = 0;
    rt->key_cancel = 0;
    rt->extra_ret_val = ret_val;
    finish_extra_mode(rt);
}

static void gatenkei_sc_ensure_page_sheet(Ai6Runtime *rt, int page) {
    if (page < 0 || page >= 5) return;
    if (rt->debris_sc_thumb_page == page && rt->debris_cg_page_sheet.bgra) return;
    ai6_image_free(&rt->debris_cg_page_sheet);
    ai6_image_free(&rt->debris_sc_thumbs[0]);
    rt->debris_sc_thumb_page = page;
    rt->debris_sc_anim_idx = -1;
    rt->debris_sc_anim_frame = 0;
    rt->debris_sc_anim_timer = 0.0f;
    char fn[32];
    snprintf(fn, sizeof(fn), "snp%02d.akb", page + 1);
    (void)ai6_runtime_load_image(rt, fn, &rt->debris_cg_page_sheet);
}

static void update_draw_scene_mode_gatenkei(Ai6Runtime *rt, float dt_sec) {
    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 800) / 2;
    int oy = (H - 600) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;

    if (rt->gallery_page < 0 || rt->gallery_page >= 5) rt->gallery_page = 0;
    if (rt->wheel_delta < 0) { rt->gallery_page = (rt->gallery_page + 1) % 5; rt->sc_hover = -1; }
    else if (rt->wheel_delta > 0) { rt->gallery_page = (rt->gallery_page + 4) % 5; rt->sc_hover = -1; }
    if (rt->key_right) {
        if (rt->sc_hover < 0) rt->sc_hover = 0;
        else if (rt->sc_hover < 14) rt->sc_hover++;
        else { rt->gallery_page = (rt->gallery_page + 1) % 5; rt->sc_hover = 0; }
    } else if (rt->key_left) {
        if (rt->sc_hover < 0) rt->sc_hover = 14;
        else if (rt->sc_hover > 0) rt->sc_hover--;
        else { rt->gallery_page = (rt->gallery_page + 4) % 5; rt->sc_hover = 14; }
    } else if (rt->key_down) {
        if (rt->sc_hover < 0) rt->sc_hover = 0;
        else if (rt->sc_hover + 5 < 15) rt->sc_hover += 5;
    } else if (rt->key_up) {
        if (rt->sc_hover < 0) rt->sc_hover = 0;
        else if (rt->sc_hover >= 5) rt->sc_hover -= 5;
    }

    int page = rt->gallery_page;
    int all_unlocked = !gatenkei_any_scene_unlocked(rt);
    int has_parts = (rt->debris_sc_parts.bgra && rt->debris_sc_parts.w >= 976 && rt->debris_sc_parts.h >= 516);
    gatenkei_sc_ensure_page_sheet(rt, page);

    int hover_id = -1;
    if (rt->debris_sc_area.count > 0) {
        ai6_area_hit(&rt->debris_sc_area, mx, my, &hover_id);
        if (hover_id < 0 && my >= 24 && my < 42 && mx >= 412 && mx < 800) {
            ai6_area_hit(&rt->debris_sc_area, mx, 12, &hover_id);
        }
        if (hover_id < 0 && pt_in(mx, my, 610, 560, 190, 40)) {
            hover_id = 512;
        }
    } else {
        if (pt_in(mx, my, 610, 560, 190, 40)) {
            hover_id = 512;
        } else if (my >= 0 && my < 42 && mx >= 412 && mx < 800) {
            int p = (mx - 412) / 72;
            if (p > 4) p = 4;
            hover_id = 256 + p;
        } else {
            for (int s = 0; s < 15; s++) {
                int sx = 24 + (s % 5) * 152;
                int sy = 118 + (s / 5) * 128;
                if (pt_in(mx, my, sx, sy, 144, 109)) {
                    hover_id = s;
                    break;
                }
            }
        }
    }
    if ((rt->mouse_moved || rt->mouse_clicked) && hover_id >= 0 && hover_id < 15) {
        rt->sc_hover = hover_id;
    }

    /* Lazy single-slot 4-frame hover preview strip (sn_01..64.akb) */
    int anim_slot = (hover_id >= 0 && hover_id < 15) ? hover_id : rt->sc_hover;
    if (anim_slot >= 0 && anim_slot < 15) {
        int sidx = page * 15 + anim_slot;
        int unlocked = all_unlocked || debris_flag_set(rt, k_gatenkei_scenes[sidx].flag);
        int frames = (int)k_gatenkei_scenes[sidx].frames;
        if (unlocked && frames > 1 && k_gatenkei_scenes[sidx].thumb) {
            if (rt->debris_sc_anim_idx != anim_slot) {
                ai6_image_free(&rt->debris_sc_thumbs[0]);
                (void)ai6_runtime_load_image(rt, k_gatenkei_scenes[sidx].thumb, &rt->debris_sc_thumbs[0]);
                rt->debris_sc_anim_idx = anim_slot;
                rt->debris_sc_anim_frame = 0;
                rt->debris_sc_anim_timer = 0.0f;
            } else {
                rt->debris_sc_anim_timer += dt_sec;
                if (rt->debris_sc_anim_timer >= 1.2f) {
                    rt->debris_sc_anim_timer -= 1.2f;
                    rt->debris_sc_anim_frame = (rt->debris_sc_anim_frame + 1) % frames;
                }
            }
        } else if (rt->debris_sc_anim_idx != -1) {
            ai6_image_free(&rt->debris_sc_thumbs[0]);
            rt->debris_sc_anim_idx = -1;
            rt->debris_sc_anim_frame = 0;
            rt->debris_sc_anim_timer = 0.0f;
        }
    } else if (rt->debris_sc_anim_idx != -1) {
        ai6_image_free(&rt->debris_sc_thumbs[0]);
        rt->debris_sc_anim_idx = -1;
        rt->debris_sc_anim_frame = 0;
        rt->debris_sc_anim_timer = 0.0f;
    }

    /* Solid black background (matches scmodebg.akb 800x600 solid #000000 without clobbering layers[0]) */
    ai6_ui_draw_rect(&rt->screen, ox, oy, 800, 600, 0, 0, 0, 255);

    if (has_parts) {
        ai6_image_blit(&rt->screen, ox + 0,   oy + 46, &rt->debris_sc_parts, 0,   0,   88,  516, 1, 255);
        ai6_image_blit(&rt->screen, ox + 712, oy + 46, &rt->debris_sc_parts, 88,  0,   88,  516, 1, 255);
        ai6_image_blit(&rt->screen, ox + 0,   oy + 0,  &rt->debris_sc_parts, 176, 208, 312, 28,  1, 255);

        /* 5 overlapping page tabs (page1..page5) drawn right-to-left (p=4 down to 0) */
        for (int p = 4; p >= 0; p--) {
            int st = (p == page) ? 2 : ((hover_id == 256 + p) ? 1 : 0);
            ai6_image_blit(&rt->screen, ox + 412 + p * 72, oy + 0, &rt->debris_sc_parts,
                           176 + p * 100, st * 24, 100, 24, 1, 255);
        }
    } else {
        draw_str_utf8(rt, ox + 16, oy + 6, 260, 18, "SCENE MODE", 250, 232, 200);
    }

    for (int s = 0; s < 15; s++) {
        int sx_dst = 0, sy_dst = 0;
        if (!debris_area_rect_pos(&rt->debris_sc_area, s, &sx_dst, &sy_dst)) {
            sx_dst = 24 + (s % 5) * 152;
            sy_dst = 118 + (s / 5) * 128;
        }
        int sidx = page * 15 + s;
        int unlocked = all_unlocked || debris_flag_set(rt, k_gatenkei_scenes[sidx].flag);

        if (has_parts) {
            ai6_image_blit(&rt->screen, ox + sx_dst, oy + sy_dst, &rt->debris_sc_parts,
                           176, 96, 144, 109, 1, 255);
        } else {
            ai6_ui_draw_rect(&rt->screen, ox + sx_dst, oy + sy_dst, 144, 109, 20, 22, 30, 220);
        }

        if (unlocked) {
            int drew = 0;
            if (rt->debris_sc_anim_idx == s && rt->debris_sc_thumbs[0].bgra) {
                int f = rt->debris_sc_anim_frame;
                int fx = f * 140;
                if (fx + 140 > rt->debris_sc_thumbs[0].w) fx = 0;
                if (rt->debris_sc_thumbs[0].w >= 140 && rt->debris_sc_thumbs[0].h >= 105) {
                    ai6_image_blit(&rt->screen, ox + sx_dst + 2, oy + sy_dst + 2,
                                   &rt->debris_sc_thumbs[0], fx, 0, 140, 105, 0, 255);
                    drew = 1;
                }
            }
            if (!drew && rt->debris_cg_page_sheet.bgra) {
                int tx = (s % 5) * 140;
                int ty = (s / 5) * 105;
                if (tx + 140 <= rt->debris_cg_page_sheet.w && ty + 105 <= rt->debris_cg_page_sheet.h) {
                    ai6_image_blit(&rt->screen, ox + sx_dst + 2, oy + sy_dst + 2,
                                   &rt->debris_cg_page_sheet, tx, ty, 140, 105, 0, 255);
                    drew = 1;
                }
            }
            if (!drew) {
                ai6_ui_draw_rect(&rt->screen, ox + sx_dst + 2, oy + sy_dst + 2, 140, 105, 36, 40, 52, 235);
                char lbl[32];
                snprintf(lbl, sizeof(lbl), "Scene %02d", sidx + 1);
                draw_str_utf8(rt, ox + sx_dst + 34, oy + sy_dst + 44, 100, 15, lbl, 245, 240, 230);
            }
            if (hover_id == s || rt->sc_hover == s) {
                if (has_parts) {
                    ai6_image_blit(&rt->screen, ox + sx_dst, oy + sy_dst, &rt->debris_sc_parts,
                                   320, 96, 144, 109, 1, 255);
                } else {
                    ai6_ui_draw_border(&rt->screen, ox + sx_dst, oy + sy_dst, 144, 109, 255, 200, 100, 255);
                }
            }
        }
    }

    if (has_parts) {
        int ret_st = (hover_id == 512) ? (rt->mouse_down ? 2 : 1) : 0;
        ai6_image_blit(&rt->screen, ox + 628, oy + 576, &rt->debris_sc_parts,
                       176, 236 + ret_st * 24, 172, 24, 1, 255);
    } else {
        ai6_ui_draw_rect(&rt->screen, ox + 628, oy + 572, 160, 26, hover_id == 512 ? 195 : 42, 72, 52, 235);
        draw_str_utf8(rt, ox + 686, oy + 576, 80, 15, "返回", 255, 255, 255);
    }

    if (rt->mouse_clicked && hover_id >= 0 && hover_id < 15) {
        int sidx = page * 15 + hover_id;
        if (all_unlocked || debris_flag_set(rt, k_gatenkei_scenes[sidx].flag)) {
            gatenkei_sc_close(rt, (page << 8) | hover_id);
        } else {
            rt->mouse_clicked = 0;
        }
    } else if (rt->key_enter && rt->sc_hover >= 0 && rt->sc_hover < 15) {
        int sidx = page * 15 + rt->sc_hover;
        if (all_unlocked || debris_flag_set(rt, k_gatenkei_scenes[sidx].flag)) {
            gatenkei_sc_close(rt, (page << 8) | rt->sc_hover);
        } else {
            rt->key_enter = 0;
        }
    } else if (rt->mouse_clicked && hover_id >= 256 && hover_id <= 260) {
        rt->mouse_clicked = 0;
        rt->gallery_page = hover_id - 256;
        rt->sc_hover = -1;
    } else if ((rt->mouse_clicked && hover_id == 512) || rt->mouse_rclicked || rt->key_cancel) {
        gatenkei_sc_close(rt, -1);
    }
}

/* ---- Functional Generic Galleries for Sibling Late-AI6WIN Games ---- */

static int str_has_prefix_ci(const char *s, const char *pfx) {
    if (!s || !pfx) return 0;
    while (*pfx) {
        int ca = (unsigned char)*s++;
        int cb = (unsigned char)*pfx++;
        if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
        if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
        if (ca != cb) return 0;
    }
    return 1;
}

static int str_has_suffix_ci(const char *s, const char *sfx) {
    if (!s || !sfx) return 0;
    size_t sl = strlen(s), xl = strlen(sfx);
    if (sl < xl) return 0;
    return strcasecmp(s + sl - xl, sfx) == 0;
}

static int gen_cg_name_matches(const char *base, int pass) {
    if (!base || !base[0]) return 0;
    if (!str_has_suffix_ci(base, ".akb") && !str_has_suffix_ci(base, ".rmt")) return 0;
    if (str_has_prefix_ci(base, "cgmode") || str_has_prefix_ci(base, "cg_p")) return 0;
    if (pass == 0) {
        /* Prefer full event CGs (ev*.akb / ev*.rmt) so cg_ev* variation thumb strips don't duplicate them */
        return str_has_prefix_ci(base, "ev");
    }
    if (pass == 1) {
        return str_has_prefix_ci(base, "cg_");
    }
    /* Broad fallback for titles with non-ev CG prefixes */
    if (str_has_prefix_ci(base, "title") || str_has_prefix_ci(base, "sys") ||
        str_has_prefix_ci(base, "win") || str_has_prefix_ci(base, "msg") ||
        str_has_prefix_ci(base, "scmode") || str_has_prefix_ci(base, "music") ||
        str_has_prefix_ci(base, "movie") || str_has_prefix_ci(base, "config")) {
        return 0;
    }
    return (strstr(base, "ev") != NULL || strstr(base, "EV") != NULL ||
            strstr(base, "cg") != NULL || strstr(base, "CG") != NULL);
}

static void gen_cg_clear_thumbs(Ai6Runtime *rt) {
    for (int i = 0; i < 20; i++) ai6_image_free(&rt->gen_cg_thumbs[i]);
    rt->gen_cg_thumb_page = -1;
}

static void gen_cg_make_thumb(const Ai6Image *src, Ai6Image *dst, int tw, int th) {
    if (!src || !src->bgra || src->w <= 0 || src->h <= 0 || !dst || tw <= 0 || th <= 0) return;
    if (ai6_image_alloc(dst, tw, th) != 0) return;
    for (int y = 0; y < th; y++) {
        int sy = (y * src->h) / th;
        if (sy >= src->h) sy = src->h - 1;
        const uint8_t *srow = src->bgra + (size_t)sy * (size_t)src->w * 4u;
        uint8_t *drow = dst->bgra + (size_t)y * (size_t)tw * 4u;
        for (int x = 0; x < tw; x++) {
            int sx = (x * src->w) / tw;
            if (sx >= src->w) sx = src->w - 1;
            const uint8_t *sp = srow + (size_t)sx * 4u;
            drow[x * 4 + 0] = sp[0];
            drow[x * 4 + 1] = sp[1];
            drow[x * 4 + 2] = sp[2];
            drow[x * 4 + 3] = 255;
        }
    }
}

static void gen_cg_ensure_page_thumbs(Ai6Runtime *rt, int page) {
    if (rt->gen_cg_thumb_page == page) return;
    gen_cg_clear_thumbs(rt);
    rt->gen_cg_thumb_page = page;
    int start = page * 20;
    int cnt = rt->gen_cg_count - start;
    if (cnt > 20) cnt = 20;
    for (int k = 0; k < cnt; k++) {
        int arc_idx = rt->gen_cg_arc_indices[start + k];
        if (arc_idx < 0 || (uint32_t)arc_idx >= rt->layer_arc.count) continue;
        Ai6Image full;
        memset(&full, 0, sizeof(full));
        if (ai6_runtime_load_image(rt, rt->layer_arc.entries[arc_idx].name, &full) == 0 && full.bgra) {
            gen_cg_make_thumb(&full, &rt->gen_cg_thumbs[k], 140, 105);
            ai6_image_free(&full);
        }
    }
}

static void gen_cg_ensure_list(Ai6Runtime *rt) {
    int cur_otto = (rt->profile == AI6_PROFILE_OTTO && rt->vm) ? (int)rt->vm->bytes[4095] : -1;
    if (rt->gen_cg_cache_valid && rt->gen_cg_cache_otto_sub == cur_otto) return;
    rt->gen_cg_cache_valid = 1;
    rt->gen_cg_cache_otto_sub = cur_otto;
    rt->gen_cg_count = 0;
    gen_cg_clear_thumbs(rt);

    if (!rt->layer_arc.fp || rt->layer_arc.count == 0) return;
    int use_otto_pfx = (rt->profile == AI6_PROFILE_OTTO && rt->otto_prefix[0] != '\0');

    for (int pass = 0; pass < 3 && rt->gen_cg_count == 0; pass++) {
        for (uint32_t i = 0; i < rt->layer_arc.count && rt->gen_cg_count < 1024; i++) {
            const char *nm = rt->layer_arc.entries[i].name;
            if (!nm || !nm[0]) continue;
            if (use_otto_pfx && !str_has_prefix_ci(nm, rt->otto_prefix)) continue;
            const char *base = nm;
            for (const char *p = nm; *p; p++) {
                if (*p == '/' || *p == '\\') base = p + 1;
            }
            if (gen_cg_name_matches(base, pass)) {
                rt->gen_cg_arc_indices[rt->gen_cg_count++] = (int)i;
            }
        }
    }
}

static void gen_cg_open_idx(Ai6Runtime *rt, int idx) {
    if (idx < 0 || idx >= rt->gen_cg_count) return;
    int arc_idx = rt->gen_cg_arc_indices[idx];
    if (arc_idx < 0 || (uint32_t)arc_idx >= rt->layer_arc.count) return;
    ai6_image_free(&rt->gallery_img);
    rt->gen_cg_view_idx = idx;
    rt->gallery_scroll_y = 0.0f;
    (void)ai6_runtime_load_image(rt, rt->layer_arc.entries[arc_idx].name, &rt->gallery_img);
}

static void update_draw_cg_gallery_generic(Ai6Runtime *rt, float dt_sec) {
    int W = rt->screen.w, H = rt->screen.h;
    int margin = (W * 35) / 1000;
    if (margin < 12) margin = 12;

    /* Words Worth (extra_ret_mode == 2): 14 selectable CG albums -> writes g0[15] = 0..13 (or -1) */
    if (rt->profile == AI6_PROFILE_WORDS_WORTH || rt->extra_ret_mode == 2) {
        const int album_count = 14;
        if (rt->sc_hover < 0 || rt->sc_hover >= album_count) rt->sc_hover = 0;
        if (rt->key_right) rt->sc_hover = (rt->sc_hover + 1) % album_count;
        else if (rt->key_left) rt->sc_hover = (rt->sc_hover + album_count - 1) % album_count;
        else if (rt->key_down) rt->sc_hover = (rt->sc_hover + 5 < album_count) ? (rt->sc_hover + 5) : rt->sc_hover;
        else if (rt->key_up) rt->sc_hover = (rt->sc_hover >= 5) ? (rt->sc_hover - 5) : rt->sc_hover;

        ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 12, 10, 20, 240);
        draw_str_utf8(rt, margin, 16, W - margin * 2 - 100, (H < 520) ? 18 : 22,
                      "CG 鉴赏 (CG ALBUMS)", 250, 220, 240);

        int rw = 76, rh = 28;
        int rx = W - margin - rw, ry = 14;
        int h_ret = pt_in(rt->mouse_x, rt->mouse_y, rx, ry, rw, rh);
        ai6_ui_draw_rect(&rt->screen, rx, ry, rw, rh, h_ret ? 200 : 50, h_ret ? 55 : 42, h_ret ? 95 : 64, 240);
        draw_str_utf8(rt, rx + 20, ry + 5, rw - 16, 15, "返回", 255, 255, 255);

        int cols = 5, rows = 3;
        int gap_x = 12, gap_y = 12, grid_top = 58;
        int cw = (W - margin * 2 - (cols - 1) * gap_x) / cols;
        int ch = (H - grid_top - 20 - (rows - 1) * gap_y) / rows;
        if (ch > 120) ch = 120;
        if (ch < 56) ch = 56;
        int fsz = (cw < 120) ? 14 : 16;

        int chosen = -1;
        for (int k = 0; k < album_count; k++) {
            int col = k % cols, row = k / cols;
            int x = margin + col * (cw + gap_x);
            int y = grid_top + row * (ch + gap_y);
            int hov = pt_in(rt->mouse_x, rt->mouse_y, x, y, cw, ch);
            if (hov && (rt->mouse_moved || rt->mouse_clicked)) rt->sc_hover = k;
            int hi = hov || (rt->sc_hover == k);
            ai6_ui_draw_rect(&rt->screen, x, y, cw, ch, hi ? 86 : 28, hi ? 44 : 24, hi ? 105 : 44, 235);
            ai6_ui_draw_border(&rt->screen, x, y, cw, ch, hi ? 240 : 100, hi ? 130 : 85, hi ? 185 : 120, 220);
            char lbl[32];
            snprintf(lbl, sizeof(lbl), "CG %02d", k + 1);
            draw_str_utf8(rt, x + (cw - 56) / 2, y + (ch - fsz) / 2 - 2, cw - 12, fsz, lbl, 248, 242, 252);
            if ((rt->mouse_clicked && hov) || (rt->key_enter && rt->sc_hover == k)) chosen = k;
        }
        if (chosen >= 0) {
            rt->mouse_clicked = 0;
            rt->key_enter = 0;
            rt->extra_ret_val = chosen;
            finish_extra_mode(rt);
        } else if ((rt->mouse_clicked && h_ret) || rt->mouse_rclicked || rt->key_cancel) {
            rt->mouse_clicked = 0;
            rt->mouse_rclicked = 0;
            rt->key_cancel = 0;
            rt->extra_ret_val = -1;
            finish_extra_mode(rt);
        }
        return;
    }

    /* Dynamic CG browser for gatenkei / maro1 / maro2 / maro3 / otto_no_mae */
    gen_cg_ensure_list(rt);

    if (rt->gen_cg_view_idx >= 0 && rt->gen_cg_view_idx < rt->gen_cg_count) {
        if (rt->gallery_img.bgra) {
            int iw = rt->gallery_img.w, ih = rt->gallery_img.h;
            if (ih > H && iw <= W) {
                int max_scroll = ih - H;
                if (rt->key_down || rt->wheel_delta < 0) rt->gallery_scroll_y += 60.0f;
                else if (rt->key_up || rt->wheel_delta > 0) rt->gallery_scroll_y -= 60.0f;
                else if (rt->gallery_scroll_y < (float)max_scroll) rt->gallery_scroll_y += dt_sec * 120.0f;
                if (rt->gallery_scroll_y < 0.0f) rt->gallery_scroll_y = 0.0f;
                if (rt->gallery_scroll_y > (float)max_scroll) rt->gallery_scroll_y = (float)max_scroll;
                int sy = (int)rt->gallery_scroll_y;
                int bh = (ih - sy) < H ? (ih - sy) : H;
                if (iw < W || bh < H) ai6_image_fill(&rt->screen, 0, 0, 0, 255);
                ai6_image_blit(&rt->screen, (W - iw) / 2, (H - bh) / 2,
                               &rt->gallery_img, 0, sy, iw, bh, 0, 255);
            } else if (iw > W || ih > H) {
                debris_blit_scaled_rect(&rt->screen, 0, 0, W, H, &rt->gallery_img, 1);
            } else {
                if (iw < W || ih < H) ai6_image_fill(&rt->screen, 0, 0, 0, 255);
                ai6_image_blit(&rt->screen, (W - iw) / 2, (H - ih) / 2,
                               &rt->gallery_img, 0, 0, iw, ih, 0, 255);
            }
        } else {
            ai6_image_fill(&rt->screen, 14, 12, 22, 255);
        }
        int arc_idx = rt->gen_cg_arc_indices[rt->gen_cg_view_idx];
        char info[128];
        snprintf(info, sizeof(info), "CG %d/%d  %.48s",
                 rt->gen_cg_view_idx + 1, rt->gen_cg_count, rt->layer_arc.entries[arc_idx].name);
        ai6_ui_draw_rect(&rt->screen, 12, 12, 300, 26, 10, 10, 16, 165);
        draw_str_utf8(rt, 20, 15, 284, 14, info, 245, 240, 252);

        if (rt->mouse_clicked || rt->key_enter || rt->key_right) {
            rt->mouse_clicked = 0; rt->key_enter = 0; rt->key_right = 0;
            if (rt->gen_cg_view_idx + 1 < rt->gen_cg_count) {
                gen_cg_open_idx(rt, rt->gen_cg_view_idx + 1);
                rt->gallery_page = rt->gen_cg_view_idx / 20;
            } else {
                rt->gen_cg_view_idx = -1;
                ai6_image_free(&rt->gallery_img);
            }
        } else if (rt->key_left) {
            rt->key_left = 0;
            if (rt->gen_cg_view_idx > 0) {
                gen_cg_open_idx(rt, rt->gen_cg_view_idx - 1);
                rt->gallery_page = rt->gen_cg_view_idx / 20;
            }
        } else if (rt->mouse_rclicked || rt->key_cancel) {
            rt->mouse_rclicked = 0; rt->key_cancel = 0;
            rt->gen_cg_view_idx = -1;
            ai6_image_free(&rt->gallery_img);
        }
        return;
    }

    int per_page = 20;
    int pages = (rt->gen_cg_count > 0) ? ((rt->gen_cg_count + per_page - 1) / per_page) : 1;
    if (rt->gallery_page < 0 || rt->gallery_page >= pages) rt->gallery_page = 0;
    if (rt->gen_cg_count > 0) gen_cg_ensure_page_thumbs(rt, rt->gallery_page);

    /* Sleek translucent dark slate UI matching native AI6WIN Save/Option chrome */
    ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 8, 11, 16, 200);
    ai6_ui_draw_rect(&rt->screen, 0, 0, W, 48, 14, 18, 26, 235);
    ai6_ui_draw_rect(&rt->screen, 0, 48, W, 1, 215, 165, 85, 170);
    char hdr[96];
    if (rt->gen_cg_count > 0) {
        snprintf(hdr, sizeof(hdr), "CG MODE  %d / %d 页  (共 %d 张)", rt->gallery_page + 1, pages, rt->gen_cg_count);
    } else {
        snprintf(hdr, sizeof(hdr), "CG MODE");
    }
    draw_str_utf8(rt, margin, 13, W - margin * 2 - 236, (H < 520) ? 18 : 20, hdr, 245, 228, 195);

    int bw = 68, bh = 28;
    int bx_ret = W - margin - 76;
    int bx_nxt = bx_ret - bw - 8;
    int bx_prv = bx_nxt - bw - 8;
    int by_hdr = 10;
    int h_ret = pt_in(rt->mouse_x, rt->mouse_y, bx_ret, by_hdr, 76, bh);
    int h_prv = (pages > 1) && pt_in(rt->mouse_x, rt->mouse_y, bx_prv, by_hdr, bw, bh);
    int h_nxt = (pages > 1) && pt_in(rt->mouse_x, rt->mouse_y, bx_nxt, by_hdr, bw, bh);
    if (pages > 1) {
        ai6_ui_draw_rect(&rt->screen, bx_prv, by_hdr, bw, bh, h_prv ? 210 : 28, h_prv ? 135 : 38, h_prv ? 42 : 52, 235);
        ai6_ui_draw_border(&rt->screen, bx_prv, by_hdr, bw, bh, h_prv ? 255 : 130, h_prv ? 215 : 150, h_prv ? 130 : 175, 200);
        draw_str_utf8(rt, bx_prv + 10, by_hdr + 6, bw - 12, 14, "上一页", 250, 248, 242);
        ai6_ui_draw_rect(&rt->screen, bx_nxt, by_hdr, bw, bh, h_nxt ? 210 : 28, h_nxt ? 135 : 38, h_nxt ? 42 : 52, 235);
        ai6_ui_draw_border(&rt->screen, bx_nxt, by_hdr, bw, bh, h_nxt ? 255 : 130, h_nxt ? 215 : 150, h_nxt ? 130 : 175, 200);
        draw_str_utf8(rt, bx_nxt + 10, by_hdr + 6, bw - 12, 14, "下一页", 250, 248, 242);
    }
    ai6_ui_draw_rect(&rt->screen, bx_ret, by_hdr, 76, bh, h_ret ? 54 : 32, h_ret ? 148 : 96, h_ret ? 84 : 62, 240);
    ai6_ui_draw_border(&rt->screen, bx_ret, by_hdr, 76, bh, 130, 225, 165, 200);
    draw_str_utf8(rt, bx_ret + 20, by_hdr + 6, 56, 15, "返回", 255, 255, 255);

    if (rt->gen_cg_count == 0) {
        draw_str_utf8(rt, margin, 90, W - margin * 2, 18, "未在图层包中检测到事件 CG 资源，请点击返回", 205, 215, 228);
    } else {
        int start = rt->gallery_page * per_page;
        int cnt = rt->gen_cg_count - start;
        if (cnt > per_page) cnt = per_page;
        int cols = 5, rows = 4;
        int gap_x = 10, gap_y = 10, grid_top = 58;
        int cw = (W - margin * 2 - (cols - 1) * gap_x) / cols;
        int ch = (H - grid_top - 16 - (rows - 1) * gap_y) / rows;
        if (ch < 56) ch = 56;
        int fsz = (cw < 130) ? 12 : 13;

        for (int k = 0; k < cnt; k++) {
            int idx = start + k;
            int arc_idx = rt->gen_cg_arc_indices[idx];
            int col = k % cols, row = k / cols;
            int x = margin + col * (cw + gap_x);
            int y = grid_top + row * (ch + gap_y);
            int hov = pt_in(rt->mouse_x, rt->mouse_y, x, y, cw, ch);
            ai6_ui_draw_rect(&rt->screen, x, y, cw, ch, 16, 20, 28, 235);
            if (rt->gen_cg_thumbs[k].bgra) {
                debris_blit_scaled_rect(&rt->screen, x + 2, y + 2, cw - 4, ch - 4, &rt->gen_cg_thumbs[k], 0);
            }
            const char *nm = rt->layer_arc.entries[arc_idx].name;
            const char *base = nm;
            for (const char *p = nm; *p; p++) if (*p == '/' || *p == '\\') base = p + 1;
            char stem[48];
            snprintf(stem, sizeof(stem), "%.47s", base);
            char *dot = strrchr(stem, '.');
            if (dot) *dot = '\0';
            char lbl[64];
            snprintf(lbl, sizeof(lbl), "#%03d %s", idx + 1, stem);
            ai6_ui_draw_rect(&rt->screen, x + 2, y + ch - 22, cw - 4, 20, 8, 12, 18, 175);
            draw_str_utf8(rt, x + 6, y + ch - 20, cw - 12, fsz, lbl, 240, 244, 248);
            ai6_ui_draw_border(&rt->screen, x, y, cw, ch,
                               hov ? 255 : 95, hov ? 195 : 120, hov ? 85 : 145, hov ? 255 : 190);
            if (hov) {
                ai6_ui_draw_border(&rt->screen, x + 1, y + 1, cw - 2, ch - 2, 255, 215, 110, 230);
            }
            if (rt->mouse_clicked && hov) {
                rt->mouse_clicked = 0;
                gen_cg_open_idx(rt, idx);
                return;
            }
        }
    }

    if (pages > 1 && ((rt->mouse_clicked && h_nxt) || rt->key_right || rt->wheel_delta < 0)) {
        rt->mouse_clicked = 0;
        rt->gallery_page = (rt->gallery_page + 1) % pages;
    } else if (pages > 1 && ((rt->mouse_clicked && h_prv) || rt->key_left || rt->wheel_delta > 0)) {
        rt->mouse_clicked = 0;
        rt->gallery_page = (rt->gallery_page + pages - 1) % pages;
    } else if ((rt->mouse_clicked && h_ret) || rt->mouse_rclicked || rt->key_cancel) {
        rt->mouse_clicked = 0;
        rt->mouse_rclicked = 0;
        rt->key_cancel = 0;
        rt->gen_cg_view_idx = -1;
        ai6_image_free(&rt->gallery_img);
        gen_cg_clear_thumbs(rt);
        finish_extra_mode(rt);
    }
}

static void update_draw_scene_mode_generic(Ai6Runtime *rt) {
    /* Exact binary-verified page/slot contracts from each title's scmode.mes */
    int page_count = 1;
    int page_slots[8] = { 12, 0, 0, 0, 0, 0, 0, 0 };
    int linear_ret = 0; /* 1 for Words Worth (g0[15] = 0..11), 0 for (page<<8)|slot */

    switch (rt->profile) {
    case AI6_PROFILE_GATENKEI:
        page_count = 5;
        for (int p = 0; p < 5; p++) page_slots[p] = 15;
        break;
    case AI6_PROFILE_MARO1:
        page_count = 3;
        page_slots[0] = 11; page_slots[1] = 11; page_slots[2] = 4;
        break;
    case AI6_PROFILE_MARO2:
        page_count = 3;
        page_slots[0] = 11; page_slots[1] = 11; page_slots[2] = 8;
        break;
    case AI6_PROFILE_MARO3:
        page_count = 6;
        page_slots[0] = 12; page_slots[1] = 12; page_slots[2] = 12;
        page_slots[3] = 12; page_slots[4] = 12; page_slots[5] = 4;
        break;
    case AI6_PROFILE_OTTO:
        page_count = 4;
        for (int p = 0; p < 4; p++) page_slots[p] = 8;
        break;
    case AI6_PROFILE_WORDS_WORTH:
        page_count = 1;
        page_slots[0] = 12;
        linear_ret = 1;
        break;
    default:
        page_count = 1;
        page_slots[0] = 12;
        break;
    }

    int W = rt->screen.w, H = rt->screen.h;
    int margin = (W * 35) / 1000;
    if (margin < 12) margin = 12;

    if (rt->gallery_page < 0 || rt->gallery_page >= page_count) rt->gallery_page = 0;
    if (page_count > 1) {
        if (rt->wheel_delta < 0) { rt->gallery_page = (rt->gallery_page + 1) % page_count; rt->sc_hover = -1; }
        else if (rt->wheel_delta > 0) { rt->gallery_page = (rt->gallery_page + page_count - 1) % page_count; rt->sc_hover = -1; }
    }
    int page = rt->gallery_page;
    int slot_count = page_slots[page];
    int cols = (slot_count <= 8) ? 4 : ((slot_count <= 12) ? 4 : 5);
    int rows = (slot_count + cols - 1) / cols;
    if (rows < 1) rows = 1;

    if (rt->sc_hover >= slot_count) rt->sc_hover = slot_count - 1;
    if (rt->key_right) {
        if (rt->sc_hover < 0) rt->sc_hover = 0;
        else if (rt->sc_hover + 1 < slot_count) rt->sc_hover++;
        else if (page_count > 1) { rt->gallery_page = (page + 1) % page_count; rt->sc_hover = 0; page = rt->gallery_page; slot_count = page_slots[page]; }
    } else if (rt->key_left) {
        if (rt->sc_hover < 0) rt->sc_hover = slot_count - 1;
        else if (rt->sc_hover > 0) rt->sc_hover--;
        else if (page_count > 1) { rt->gallery_page = (page + page_count - 1) % page_count; page = rt->gallery_page; slot_count = page_slots[page]; rt->sc_hover = slot_count - 1; }
    } else if (rt->key_down) {
        if (rt->sc_hover < 0) rt->sc_hover = 0;
        else if (rt->sc_hover + cols < slot_count) rt->sc_hover += cols;
    } else if (rt->key_up) {
        if (rt->sc_hover < 0) rt->sc_hover = 0;
        else if (rt->sc_hover >= cols) rt->sc_hover -= cols;
    }
    cols = (slot_count <= 8) ? 4 : ((slot_count <= 12) ? 4 : 5);
    rows = (slot_count + cols - 1) / cols;
    if (rows < 1) rows = 1;

    int base_num = 0;
    for (int p = 0; p < page; p++) base_num += page_slots[p];

    ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 8, 11, 16, 200);
    ai6_ui_draw_rect(&rt->screen, 0, 0, W, 48, 14, 18, 26, 235);
    ai6_ui_draw_rect(&rt->screen, 0, 48, W, 1, 215, 165, 85, 170);
    char hdr[64];
    if (page_count > 1) snprintf(hdr, sizeof(hdr), "SCENE MODE  %d / %d 页", page + 1, page_count);
    else snprintf(hdr, sizeof(hdr), "SCENE MODE");
    draw_str_utf8(rt, margin, 13, 280, (H < 520) ? 18 : 20, hdr, 245, 228, 195);

    int rw = 76, rh = 28;
    int rx = W - margin - rw, ry = 10;
    int h_ret = pt_in(rt->mouse_x, rt->mouse_y, rx, ry, rw, rh);
    ai6_ui_draw_rect(&rt->screen, rx, ry, rw, rh, h_ret ? 54 : 32, h_ret ? 148 : 96, h_ret ? 84 : 62, 240);
    ai6_ui_draw_border(&rt->screen, rx, ry, rw, rh, 130, 225, 165, 200);
    draw_str_utf8(rt, rx + 20, ry + 6, rw - 16, 15, "返回", 255, 255, 255);

    int clicked_tab = -1;
    if (page_count > 1) {
        int tw = 56, gap = 6;
        int total_tw = page_count * tw + (page_count - 1) * gap;
        int tx0 = rx - 12 - total_tw;
        for (int p = 0; p < page_count; p++) {
            int tx = tx0 + p * (tw + gap);
            int h_tab = pt_in(rt->mouse_x, rt->mouse_y, tx, ry, tw, rh);
            int cur = (p == page);
            ai6_ui_draw_rect(&rt->screen, tx, ry, tw, rh,
                             cur ? 215 : h_tab ? 145 : 26,
                             cur ? 128 : h_tab ? 96  : 36,
                             cur ? 34  : h_tab ? 40  : 50, 240);
            ai6_ui_draw_border(&rt->screen, tx, ry, tw, rh,
                               cur ? 255 : 120, cur ? 215 : 140, cur ? 125 : 165, 205);
            char tlbl[16];
            snprintf(tlbl, sizeof(tlbl), "P%d", p + 1);
            draw_str_utf8(rt, tx + 18, ry + 6, tw - 12, 14, tlbl, 255, 252, 245);
            if (rt->mouse_clicked && h_tab) clicked_tab = p;
        }
    }

    int gap_x = 12, gap_y = 12, grid_top = 60;
    int cw = (W - margin * 2 - (cols - 1) * gap_x) / cols;
    int ch = (H - grid_top - 20 - (rows - 1) * gap_y) / rows;
    if (ch > 125) ch = 125;
    if (ch < 56) ch = 56;
    int fsz = (cw < 130) ? 13 : 15;

    int chosen_slot = -1;
    for (int s = 0; s < slot_count; s++) {
        int col = s % cols, row = s / cols;
        int x = margin + col * (cw + gap_x);
        int y = grid_top + row * (ch + gap_y);
        int hov = pt_in(rt->mouse_x, rt->mouse_y, x, y, cw, ch);
        if (hov && (rt->mouse_moved || rt->mouse_clicked)) rt->sc_hover = s;
        int hi = hov || (rt->sc_hover == s);
        ai6_ui_draw_rect(&rt->screen, x, y, cw, ch, hi ? 46 : 18, hi ? 56 : 24, hi ? 72 : 34, 232);
        ai6_ui_draw_rect(&rt->screen, x, y, cw, 3, hi ? 245 : 70, hi ? 175 : 115, hi ? 65 : 145, 220);
        ai6_ui_draw_border(&rt->screen, x, y, cw, ch, hi ? 255 : 85, hi ? 195 : 108, hi ? 85 : 132, 220);
        char lbl[48];
        snprintf(lbl, sizeof(lbl), "Scene #%02d\n点击回想", base_num + s + 1);
        draw_str_utf8(rt, x + 12, y + (ch - fsz * 2 - 6) / 2, cw - 20, fsz, lbl,
                      hi ? 255 : 235, hi ? 245 : 240, hi ? 210 : 248);
        if ((rt->mouse_clicked && hov) || (rt->key_enter && rt->sc_hover == s)) chosen_slot = s;
    }

    if (chosen_slot >= 0) {
        rt->mouse_clicked = 0;
        rt->key_enter = 0;
        rt->sc_hover = -1;
        rt->extra_ret_val = linear_ret ? chosen_slot : ((page << 8) | chosen_slot);
        finish_extra_mode(rt);
    } else if (clicked_tab >= 0) {
        rt->mouse_clicked = 0;
        rt->gallery_page = clicked_tab;
        rt->sc_hover = -1;
    } else if ((rt->mouse_clicked && h_ret) || rt->mouse_rclicked || rt->key_cancel) {
        rt->mouse_clicked = 0;
        rt->mouse_rclicked = 0;
        rt->key_cancel = 0;
        rt->sc_hover = -1;
        rt->extra_ret_val = -1;
        finish_extra_mode(rt);
    }
}

static void update_draw_movie_view_generic(Ai6Runtime *rt) {
    /* Exact binary-verified contracts from each title's movie.mes:
     * gatenkei: 31 -> 1..31; maro1: 27 -> 1..27; maro2: 25 -> 1..25; maro3: 20 -> 1..20;
     * otto: 2 pages x 18 slots (36) -> (page<<8)|slot */
    int total_movies = 20;
    int per_page = 20;
    int otto_paged = 0;
    switch (rt->profile) {
    case AI6_PROFILE_GATENKEI: total_movies = 31; per_page = 20; break;
    case AI6_PROFILE_MARO1:    total_movies = 27; per_page = 20; break;
    case AI6_PROFILE_MARO2:    total_movies = 25; per_page = 20; break;
    case AI6_PROFILE_MARO3:    total_movies = 20; per_page = 20; break;
    case AI6_PROFILE_OTTO:     total_movies = 36; per_page = 18; otto_paged = 1; break;
    default:                   total_movies = 20; per_page = 20; break;
    }

    int pages = (total_movies + per_page - 1) / per_page;
    if (pages < 1) pages = 1;
    if (rt->gallery_page < 0 || rt->gallery_page >= pages) rt->gallery_page = 0;
    if (pages > 1) {
        if (rt->wheel_delta < 0) rt->gallery_page = (rt->gallery_page + 1) % pages;
        else if (rt->wheel_delta > 0) rt->gallery_page = (rt->gallery_page + pages - 1) % pages;
    }
    int page = rt->gallery_page;
    int start = page * per_page;
    int cnt = total_movies - start;
    if (cnt > per_page) cnt = per_page;

    int W = rt->screen.w, H = rt->screen.h;
    int margin = (W * 35) / 1000;
    if (margin < 12) margin = 12;

    ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 12, 10, 20, 240);
    char hdr[64];
    if (pages > 1) snprintf(hdr, sizeof(hdr), "动态影像鉴赏 (%d/%d页)", page + 1, pages);
    else snprintf(hdr, sizeof(hdr), "动态影像鉴赏 (MOVIE)");
    draw_str_utf8(rt, margin, 16, 280, (H < 520) ? 18 : 22, hdr, 250, 220, 240);

    int rw = 72, rh = 28;
    int rx = W - margin - rw, ry = 14;
    int h_ret = pt_in(rt->mouse_x, rt->mouse_y, rx, ry, rw, rh);
    ai6_ui_draw_rect(&rt->screen, rx, ry, rw, rh, h_ret ? 200 : 50, h_ret ? 55 : 42, h_ret ? 95 : 64, 240);
    draw_str_utf8(rt, rx + 18, ry + 5, rw - 16, 15, "返回", 255, 255, 255);

    int clicked_tab = -1;
    if (pages > 1) {
        int tw = 56, gap = 6;
        int tx0 = rx - 12 - (pages * tw + (pages - 1) * gap);
        for (int p = 0; p < pages; p++) {
            int tx = tx0 + p * (tw + gap);
            int h_tab = pt_in(rt->mouse_x, rt->mouse_y, tx, ry, tw, rh);
            int cur = (p == page);
            ai6_ui_draw_rect(&rt->screen, tx, ry, tw, rh,
                             cur ? 190 : h_tab ? 110 : 42,
                             cur ? 55  : h_tab ? 48  : 36,
                             cur ? 115 : h_tab ? 95  : 58, 240);
            char tlbl[16];
            snprintf(tlbl, sizeof(tlbl), "P%d", p + 1);
            draw_str_utf8(rt, tx + 18, ry + 5, tw - 12, 14, tlbl, 255, 255, 255);
            if (rt->mouse_clicked && h_tab) clicked_tab = p;
        }
    }

    int cols = otto_paged ? 6 : 5;
    int rows = (cnt + cols - 1) / cols;
    if (rows < 1) rows = 1;
    int gap_x = 10, gap_y = 12, grid_top = 58;
    int cw = (W - margin * 2 - (cols - 1) * gap_x) / cols;
    int ch = (H - grid_top - 20 - (rows - 1) * gap_y) / rows;
    if (ch > 110) ch = 110;
    if (ch < 52) ch = 52;
    int fsz = (cw < 120) ? 13 : 15;

    int chosen_slot = -1;
    for (int s = 0; s < cnt; s++) {
        int col = s % cols, row = s / cols;
        int x = margin + col * (cw + gap_x);
        int y = grid_top + row * (ch + gap_y);
        int hov = pt_in(rt->mouse_x, rt->mouse_y, x, y, cw, ch);
        ai6_ui_draw_rect(&rt->screen, x, y, cw, ch, hov ? 86 : 28, hov ? 44 : 24, hov ? 105 : 44, 235);
        ai6_ui_draw_border(&rt->screen, x, y, cw, ch, hov ? 240 : 100, hov ? 125 : 85, hov ? 180 : 120, 220);
        char lbl[40];
        snprintf(lbl, sizeof(lbl), "Movie #%02d", start + s + 1);
        draw_str_utf8(rt, x + 10, y + (ch - fsz) / 2 - 2, cw - 16, fsz, lbl, 245, 240, 252);
        if (rt->mouse_clicked && hov) chosen_slot = s;
    }

    if (chosen_slot >= 0) {
        rt->mouse_clicked = 0;
        rt->extra_ret_val = otto_paged ? ((page << 8) | chosen_slot) : (start + chosen_slot + 1);
        finish_extra_mode(rt);
    } else if (clicked_tab >= 0) {
        rt->mouse_clicked = 0;
        rt->gallery_page = clicked_tab;
    } else if (pages > 1 && rt->key_right) {
        rt->gallery_page = (page + 1) % pages;
    } else if (pages > 1 && rt->key_left) {
        rt->gallery_page = (page + pages - 1) % pages;
    } else if ((rt->mouse_clicked && h_ret) || rt->mouse_rclicked || rt->key_cancel) {
        rt->mouse_clicked = 0;
        rt->mouse_rclicked = 0;
        rt->key_cancel = 0;
        rt->extra_ret_val = -1;
        finish_extra_mode(rt);
    }
}

static void update_draw_cg_gallery(Ai6Runtime *rt, float dt_sec) {
    if (rt->profile == AI6_PROFILE_DEBRIS) {
        update_draw_cg_gallery_debris(rt, dt_sec);
        return;
    }
    if (rt->profile == AI6_PROFILE_GATENKEI) {
        update_draw_cg_gallery_gatenkei(rt, dt_sec);
        return;
    }
    if (rt->profile == AI6_PROFILE_KAWA2) {
        update_draw_cg_gallery_kawa2(rt, dt_sec);
        return;
    }
    if (rt->is_biniku_gaiden) {
        update_draw_cg_gallery_gaiden(rt, dt_sec);
        return;
    }
    if (!rt->is_biniku) {
        update_draw_cg_gallery_generic(rt, dt_sec);
        return;
    }
    int W = rt->screen.w, H = rt->screen.h;
    int all_unlocked = !cg_any_flag_unlocked(rt);

    if (rt->gallery_view_group >= 0) {
        const Ai6CgGroup *grp = &k_ai6_cg_groups[rt->gallery_view_group];
        if (rt->gallery_img.bgra) {
            int max_scroll = rt->gallery_img.h > H ? (rt->gallery_img.h - H) : 0;
            if (max_scroll > 0) {
                if (rt->key_down || rt->wheel_delta < 0) rt->gallery_scroll_y += 60.0f;
                else if (rt->key_up || rt->wheel_delta > 0) rt->gallery_scroll_y -= 60.0f;
                else if (rt->gallery_scroll_y < (float)max_scroll) {
                    rt->gallery_scroll_y += dt_sec * 120.0f;
                }
                if (rt->gallery_scroll_y < 0.0f) rt->gallery_scroll_y = 0.0f;
                if (rt->gallery_scroll_y > (float)max_scroll) rt->gallery_scroll_y = (float)max_scroll;
            }
            int sy = (int)rt->gallery_scroll_y;
            int bw = rt->gallery_img.w < W ? rt->gallery_img.w : W;
            int bh = (rt->gallery_img.h - sy) < H ? (rt->gallery_img.h - sy) : H;
            if (bw < W || bh < H) ai6_image_fill(&rt->screen, 0, 0, 0, 255);
            ai6_image_blit(&rt->screen, (W - bw) / 2, (H - bh) / 2, &rt->gallery_img, 0, sy, bw, bh, 0, 255);
        }
        int cur_disp = 0, total_disp = 0;
        for (int v = 0; v < grp->count; v++) {
            if (all_unlocked || cg_item_unlocked(rt, grp->start + v)) {
                total_disp++;
                if (v <= rt->gallery_view_var) cur_disp++;
            }
        }
        if (total_disp > 1) {
            char info[64];
            snprintf(info, sizeof(info), "CG %d/%d  差分 %d/%d",
                     rt->gallery_view_group + 1, AI6_CG_GROUP_COUNT, cur_disp, total_disp);
            ai6_ui_draw_rect(&rt->screen, 14, 14, 210, 26, 10, 10, 16, 150);
            draw_str_utf8(rt, 22, 17, 196, 14, info, 245, 240, 250);
        }
        if (rt->mouse_clicked || rt->key_enter || rt->key_right) {
            int next_v = rt->gallery_view_var + 1;
            while (next_v < grp->count && !all_unlocked && !cg_item_unlocked(rt, grp->start + next_v)) {
                next_v++;
            }
            if (next_v >= grp->count) {
                rt->gallery_view_group = -1;
            } else {
                cg_load_view_item(rt, rt->gallery_view_group, next_v);
            }
        } else if (rt->mouse_rclicked || rt->key_cancel) {
            rt->gallery_view_group = -1;
        }
        return;
    }

    /* Native AI6WIN CCGMode UI (omake.rmt + cgmode_p.rmt + cgmode_thumbs1..6.rmt + cgmode.area)
     * Pixel-identical at 800x600 (ox=0, oy=0), centered on larger resolutions (e.g. 1024x768). */
    if (W >= 800 && H >= 600 && rt->cg_parts.bgra && rt->cg_parts.w >= 672 && rt->cg_parts.h >= 300) {
        if (rt->gallery_page < 0 || rt->gallery_page >= 6) rt->gallery_page = 0;
        cg_ensure_thumbs_page(rt, rt->gallery_page);

        if (rt->cg_thumbs.bgra) {
            int ox = (W - 800) / 2;
            int oy = (H - 600) / 2;
            int mx = rt->mouse_x - ox;
            int my = rt->mouse_y - oy;
            int page = rt->gallery_page;
            int hover_id = -1;
            if (rt->cg_area.count > 0) {
                ai6_area_hit(&rt->cg_area, mx, my, &hover_id);
                if (hover_id < 0 && my >= 24 && my < 42 && mx >= 268 && mx < 800) {
                    ai6_area_hit(&rt->cg_area, mx, 12, &hover_id);
                }
                if (hover_id < 0 && pt_in(mx, my, 610, 562, 190, 38)) {
                    hover_id = 512;
                }
            } else {
                /* Direct coordinate hit-test matching cgmode.area (with mobile touch padding on tabs/back) */
                if (pt_in(mx, my, 610, 562, 190, 38)) {
                    hover_id = 512;
                } else if (my >= 0 && my < 42 && mx >= 268 && mx < 800) {
                    int tab = (mx - 268) / 84;
                    if (tab > 5) tab = 5;
                    hover_id = 256 + tab;
                } else {
                    for (int s = 0; s < 25; s++) {
                        int sx = (s % 5) * 144 + 48;
                        int sy = (s / 5) * 104 + 48;
                        if (pt_in(mx, my, sx, sy, 128, 96)) {
                            hover_id = s;
                            break;
                        }
                    }
                }
            }

            /* 1. Header banner "CG MODE" (402x28 from (0,72) -> (ox+0, oy+0)) */
            ai6_image_blit(&rt->screen, ox, oy, &rt->cg_parts, 0, 72, 402, 28, 1, 255);

            /* 2. Page tabs page1..page6 (112x24 at x=ox+268+i*84, y=oy) */
            for (int i = 0; i < 6; i++) {
                int state = (i == page) ? 2 : ((hover_id == 256 + i) ? 1 : 0);
                ai6_image_blit(&rt->screen, ox + 268 + i * 84, oy, &rt->cg_parts,
                               i * 112, state * 24, 112, 24, 1, 255);
            }

            /* 3. Back button (172x24 from (132, 100+state*24) -> (ox+628, oy+576)) */
            int back_state = (hover_id == 512) ? 1 : 0;
            ai6_image_blit(&rt->screen, ox + 628, oy + 576, &rt->cg_parts,
                           132, 100 + back_state * 24, 172, 24, 1, 255);

            /* 4. 5x5 thumbnail grid (25 groups per page) */
            int clicked_group = -1;
            int clicked_first_var = 0;
            for (int slot = 0; slot < 25; slot++) {
                int g = page * 25 + slot;
                if (g >= AI6_CG_GROUP_COUNT) break;
                int col = slot % 5;
                int row = slot / 5;
                int fx = ox + col * 144 + 46;
                int fy = oy + row * 104 + 46;

                /* Base cyan-bordered dark frame */
                ai6_image_blit(&rt->screen, fx, fy, &rt->cg_parts, 0, 100, 132, 100, 1, 255);

                const Ai6CgGroup *grp = &k_ai6_cg_groups[g];
                int unlocked_cnt = 0;
                int first_var = -1;
                for (int v = 0; v < grp->count; v++) {
                    if (all_unlocked || cg_item_unlocked(rt, grp->start + v)) {
                        if (first_var < 0) first_var = v;
                        unlocked_cnt++;
                    }
                }

                if (unlocked_cnt > 0) {
                    int tx = col * 128;
                    int ty = row * 96;
                    /* Exact AI6WIN CCGMode special alternate thumbnail positions for page 2 & page 6 */
                    if (page == 1 && slot == 3 && first_var > 0) {
                        tx = (first_var - 1) * 128;
                        ty = 480;
                    } else if (page == 1 && slot == 4 && first_var > 0) {
                        tx = (first_var - 1) * 128;
                        ty = 576;
                    } else if (page == 5 && slot == 0 && first_var > 0) {
                        tx = (first_var < 3) ? 0 : 128;
                        ty = 480;
                    } else if (page == 5 && slot == 1 && first_var > 0) {
                        tx = 256;
                        ty = 480;
                    } else if (page == 5 && slot == 3 && first_var > 0) {
                        tx = (first_var + 2) * 128;
                        ty = 480;
                    }
                    if (tx < 0 || ty < 0 || tx + 128 > rt->cg_thumbs.w || ty + 96 > rt->cg_thumbs.h) {
                        tx = col * 128;
                        ty = row * 96;
                    }
                    if (tx + 128 <= rt->cg_thumbs.w && ty + 96 <= rt->cg_thumbs.h) {
                        ai6_image_blit(&rt->screen, fx + 2, fy + 2, &rt->cg_thumbs,
                                       tx, ty, 128, 96, 0, 255);
                    }

                    /* Variation counter (unlocked/total) for multi-variation groups */
                    if (grp->count > 1) {
                        int d_un = unlocked_cnt > 9 ? 9 : unlocked_cnt;
                        int d_tot = grp->count > 9 ? 9 : grp->count;
                        int cy = oy + row * 104 + 124;
                        cg_draw_counter_digit(rt, ox + col * 144 + 138, cy, d_un);
                        cg_draw_counter_digit(rt, ox + col * 144 + 150, cy, 10); /* '/' */
                        cg_draw_counter_digit(rt, ox + col * 144 + 162, cy, d_tot);
                    }

                    /* Orange hover highlight frame */
                    if (hover_id == slot) {
                        ai6_image_blit(&rt->screen, fx, fy, &rt->cg_parts, 0, 200, 132, 100, 1, 255);
                        if (rt->mouse_clicked) {
                            clicked_group = g;
                            clicked_first_var = first_var;
                        }
                    }
                }
            }

            if (clicked_group >= 0) {
                cg_load_view_item(rt, clicked_group, clicked_first_var);
            } else if (rt->mouse_clicked && hover_id >= 256 && hover_id <= 261) {
                rt->gallery_page = hover_id - 256;
            } else if ((rt->mouse_clicked && hover_id == 512) || rt->mouse_rclicked || rt->key_cancel) {
                cg_gallery_close(rt);
            } else if (rt->key_right || rt->wheel_delta < 0) {
                rt->gallery_page = (rt->gallery_page + 1) % 6;
            } else if (rt->key_left || rt->wheel_delta > 0) {
                rt->gallery_page = (rt->gallery_page + 5) % 6;
            }
            return;
        }
    }

    /* Fallback CG gallery for AI6WIN titles without cgmode_p.rmt / cgmode_thumbs*.rmt */
    ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 12, 10, 20, 240);
    int margin = (W * 35) / 1000;
    if (margin < 12) margin = 12;
    char hdr[64];
    int pages = (AI6_CG_GROUP_COUNT + 11) / 12;
    if (rt->gallery_page < 0 || rt->gallery_page >= pages) rt->gallery_page = 0;
    snprintf(hdr, sizeof(hdr), "CG 鉴赏  (%d / %d 页)", rt->gallery_page + 1, pages);
    draw_str_utf8(rt, margin, 16, W - margin * 2 - 230, (H < 520) ? 18 : 22, hdr, 250, 220, 240);

    int bw = 64, bh = 28;
    int bx_ret = W - margin - bw;
    int bx_nxt = bx_ret - bw - 8;
    int bx_prv = bx_nxt - bw - 8;
    int by_hdr = 14;
    int h_prv = pt_in(rt->mouse_x, rt->mouse_y, bx_prv, by_hdr, bw, bh);
    int h_nxt = pt_in(rt->mouse_x, rt->mouse_y, bx_nxt, by_hdr, bw, bh);
    int h_ret = pt_in(rt->mouse_x, rt->mouse_y, bx_ret, by_hdr, bw, bh);
    ai6_ui_draw_rect(&rt->screen, bx_prv, by_hdr, bw, bh, h_prv ? 180 : 48, h_prv ? 55 : 40, h_prv ? 95 : 64, 240);
    draw_str_utf8(rt, bx_prv + 8, by_hdr + 5, bw - 12, 14, "上一页", 255, 255, 255);
    ai6_ui_draw_rect(&rt->screen, bx_nxt, by_hdr, bw, bh, h_nxt ? 180 : 48, h_nxt ? 55 : 40, h_nxt ? 95 : 64, 240);
    draw_str_utf8(rt, bx_nxt + 8, by_hdr + 5, bw - 12, 14, "下一页", 255, 255, 255);
    ai6_ui_draw_rect(&rt->screen, bx_ret, by_hdr, bw, bh, h_ret ? 200 : 50, h_ret ? 55 : 42, h_ret ? 95 : 64, 240);
    draw_str_utf8(rt, bx_ret + 16, by_hdr + 5, bw - 16, 14, "返回", 255, 255, 255);

    int gap_x = 12, gap_y = 12;
    int grid_top = 58;
    int cw = (W - margin * 2 - 3 * gap_x) / 4;
    int ch = (H - grid_top - 16 - 2 * gap_y) / 3;
    if (ch < 60) ch = 60;
    int fsz = (cw < 140 || ch < 100) ? 13 : 15;

    for (int i = 0; i < 12; i++) {
        int g = rt->gallery_page * 12 + i;
        if (g >= AI6_CG_GROUP_COUNT) break;
        int col = i % 4, row = i / 4;
        int x = margin + col * (cw + gap_x);
        int y = grid_top + row * (ch + gap_y);
        int hov = pt_in(rt->mouse_x, rt->mouse_y, x, y, cw, ch);
        const Ai6CgGroup *grp = &k_ai6_cg_groups[g];
        int unlocked_cnt = 0;
        int first_var = -1;
        for (int v = 0; v < grp->count; v++) {
            if (all_unlocked || cg_item_unlocked(rt, grp->start + v)) {
                if (first_var < 0) first_var = v;
                unlocked_cnt++;
            }
        }
        int is_open = (unlocked_cnt > 0);
        ai6_ui_draw_rect(&rt->screen, x, y, cw, ch,
                         (is_open && hov) ? 78 : is_open ? 28 : 18,
                         (is_open && hov) ? 42 : is_open ? 24 : 18,
                         (is_open && hov) ? 88 : is_open ? 42 : 26, 235);
        ai6_ui_draw_border(&rt->screen, x, y, cw, ch,
                           (is_open && hov) ? 240 : is_open ? 100 : 55,
                           (is_open && hov) ? 120 : is_open ? 85  : 50,
                           (is_open && hov) ? 175 : is_open ? 120 : 68, 220);
        char lbl[64];
        if (is_open) {
            snprintf(lbl, sizeof(lbl), "#%03d\n%s\n(%d/%d张)",
                     g + 1, k_ai6_cg_items[grp->start + first_var].file, unlocked_cnt, grp->count);
            draw_str_utf8(rt, x + 10, y + 16, cw - 20, fsz, lbl, 240, 235, 245);
            if (rt->mouse_clicked && hov) {
                cg_load_view_item(rt, g, first_var);
            }
        } else {
            snprintf(lbl, sizeof(lbl), "#%03d\n未解锁", g + 1);
            draw_str_utf8(rt, x + 10, y + 16, cw - 20, fsz, lbl, 120, 120, 138);
        }
    }
    if ((rt->mouse_clicked && h_nxt) || rt->key_right || rt->wheel_delta < 0) rt->gallery_page = (rt->gallery_page + 1) % pages;
    if ((rt->mouse_clicked && h_prv) || rt->key_left  || rt->wheel_delta > 0) rt->gallery_page = (rt->gallery_page + pages - 1) % pages;
    if ((rt->mouse_clicked && h_ret) || rt->mouse_rclicked || rt->key_cancel) cg_gallery_close(rt);
}

static int ng_item_unlocked(const Ai6Runtime *rt, int idx) {
    if (!rt || !rt->vm || idx < 0 || idx >= AI6_NG_COUNT) return 0;
    int fl = k_ai6_ngs[idx].flag;
    if (fl < 0) return 0;
    /* Match AI6WIN.exe CNGMode: read ONLY CFlag::bytes[fl] (gbytes[0..5453] is PC save-slot metadata) */
    if ((unsigned)fl < AI6_VM_BYTES_CAP && rt->vm->bytes[fl] != 0) return 1;
    return 0;
}

static int ng_any_flag_unlocked(const Ai6Runtime *rt) {
    for (int i = 0; i < AI6_NG_COUNT; i++) {
        if (ng_item_unlocked(rt, i)) return 1;
    }
    return 0;
}

static void ng_load_view(Ai6Runtime *rt, int idx, int layer) {
    if (idx < 0 || idx >= AI6_NG_COUNT) return;
    if (layer < 0) layer = 0;
    if (layer > 2) layer = 2;
    const Ai6NgEntry *e = &k_ai6_ngs[idx];
    const char *fn = (layer == 0) ? e->base_rmt : (layer == 1) ? e->ng0_rmt : e->ng1_rmt;
    ai6_image_free(&rt->gallery_img);
    if (fn && fn[0]) {
        ai6_runtime_load_image(rt, fn, &rt->gallery_img);
    }
    rt->ng_view_idx = idx;
    rt->ng_view_layer = layer;
}

static void ng_gallery_close(Ai6Runtime *rt) {
    rt->ng_view_idx = -1;
    rt->ng_view_layer = 0;
    ai6_image_free(&rt->gallery_img);
    ai6_image_free(&rt->ng_thumbs);
    rt->mode = AI6_MODE_RUNNING;
}

static void update_draw_ng_gallery(Ai6Runtime *rt) {
    if (!rt->is_biniku) {
        update_draw_simple_extra(rt, "NG CG 鉴赏", 0);
        return;
    }
    int W = rt->screen.w, H = rt->screen.h;
    int margin = (W * 35) / 1000;
    if (margin < 12) margin = 12;
    int all_unlocked = !ng_any_flag_unlocked(rt);

    if (rt->ng_view_idx >= 0 && rt->ng_view_idx < AI6_NG_COUNT) {
        if (rt->gallery_img.bgra) {
            int bw = rt->gallery_img.w < W ? rt->gallery_img.w : W;
            int bh = rt->gallery_img.h < H ? rt->gallery_img.h : H;
            if (bw < W || bh < H) ai6_image_fill(&rt->screen, 0, 0, 0, 255);
            ai6_image_blit(&rt->screen, (W - bw) / 2, (H - bh) / 2, &rt->gallery_img, 0, 0, bw, bh, 0, 255);
        }
        char info[64];
        snprintf(info, sizeof(info), "NG %d/%d  差分 %d/3", rt->ng_view_idx + 1, AI6_NG_COUNT, rt->ng_view_layer + 1);
        ai6_ui_draw_rect(&rt->screen, 14, 14, 200, 28, 10, 10, 16, 165);
        draw_str_utf8(rt, 22, 18, 186, 14, info, 245, 240, 250);

        int rw = 72, rh = 28;
        int rx = W - margin - rw, ry = 14;
        int h_ret = pt_in(rt->mouse_x, rt->mouse_y, rx, ry, rw, rh);
        ai6_ui_draw_rect(&rt->screen, rx, ry, rw, rh, h_ret ? 200 : 50, h_ret ? 55 : 42, h_ret ? 95 : 64, 230);
        draw_str_utf8(rt, rx + 18, ry + 5, rw - 16, 15, "返回", 255, 255, 255);

        if ((rt->mouse_clicked && h_ret) || rt->mouse_rclicked || rt->key_cancel) {
            rt->mouse_clicked = 0;
            rt->ng_view_idx = -1;
            ai6_image_free(&rt->gallery_img);
        } else if (rt->key_left) {
            if (rt->ng_view_layer > 0) ng_load_view(rt, rt->ng_view_idx, rt->ng_view_layer - 1);
        } else if (rt->mouse_clicked || rt->key_enter || rt->key_right) {
            rt->mouse_clicked = 0;
            if (rt->ng_view_layer + 1 < 3) {
                ng_load_view(rt, rt->ng_view_idx, rt->ng_view_layer + 1);
            } else {
                rt->ng_view_idx = -1;
                ai6_image_free(&rt->gallery_img);
            }
        }
        return;
    }

    ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 12, 10, 20, 240);
    draw_str_utf8(rt, margin, 16, W - margin * 2 - 90, (H < 520) ? 18 : 22, "NG CG 鉴赏 (NG MODE)", 250, 220, 240);

    int rw = 72, rh = 28;
    int rx = W - margin - rw, ry = 14;
    int h_ret = pt_in(rt->mouse_x, rt->mouse_y, rx, ry, rw, rh);
    ai6_ui_draw_rect(&rt->screen, rx, ry, rw, rh, h_ret ? 200 : 50, h_ret ? 55 : 42, h_ret ? 95 : 64, 240);
    draw_str_utf8(rt, rx + 18, ry + 5, rw - 16, 15, "返回", 255, 255, 255);

    int cols = 4, rows = 4;
    int gap_x = 12, gap_y = 10;
    int grid_top = 56;
    int cw = (W - margin * 2 - (cols - 1) * gap_x) / cols;
    int ch = (H - grid_top - 14 - (rows - 1) * gap_y) / rows;
    if (ch < 56) ch = 56;
    int fsz = (cw < 140 || ch < 86) ? 13 : 15;

    for (int i = 0; i < AI6_NG_COUNT; i++) {
        int col = i % cols, row = i / cols;
        int x = margin + col * (cw + gap_x);
        int y = grid_top + row * (ch + gap_y);
        int hov = pt_in(rt->mouse_x, rt->mouse_y, x, y, cw, ch);
        int unlocked = all_unlocked || ng_item_unlocked(rt, i);

        ai6_ui_draw_rect(&rt->screen, x, y, cw, ch,
                         (unlocked && hov) ? 84 : unlocked ? 28 : 18,
                         (unlocked && hov) ? 44 : unlocked ? 24 : 18,
                         (unlocked && hov) ? 94 : unlocked ? 42 : 26, 235);

        if (unlocked && rt->ng_thumbs.bgra &&
            (col + 1) * 140 <= rt->ng_thumbs.w && (row + 1) * 108 <= rt->ng_thumbs.h) {
            int tw = (cw - 4 < 140) ? (cw - 4) : 140;
            int th = (ch - 4 < 108) ? (ch - 4) : 108;
            int ox = x + (cw - tw) / 2;
            int oy = y + (ch - th) / 2;
            ai6_image_blit(&rt->screen, ox, oy, &rt->ng_thumbs,
                           col * 140 + (140 - tw) / 2, row * 108 + (108 - th) / 2,
                           tw, th, 0, 255);
        } else {
            char lbl[64];
            if (unlocked) snprintf(lbl, sizeof(lbl), "NG #%02d\n%s", i + 1, k_ai6_ngs[i].base_rmt);
            else snprintf(lbl, sizeof(lbl), "NG #%02d\n未解锁", i + 1);
            draw_str_utf8(rt, x + 10, y + 14, cw - 20, fsz, lbl,
                          unlocked ? 240 : 120, unlocked ? 235 : 120, unlocked ? 245 : 138);
        }
        ai6_ui_draw_border(&rt->screen, x, y, cw, ch,
                           (unlocked && hov) ? 245 : unlocked ? 110 : 55,
                           (unlocked && hov) ? 130 : unlocked ? 90  : 50,
                           (unlocked && hov) ? 180 : unlocked ? 130 : 68, 220);

        if (unlocked && rt->mouse_clicked && hov) {
            rt->mouse_clicked = 0;
            ng_load_view(rt, i, 0);
            return;
        }
    }

    if ((rt->mouse_clicked && h_ret) || rt->mouse_rclicked || rt->key_cancel) {
        rt->mouse_clicked = 0;
        ng_gallery_close(rt);
    }
}

/* ---- Native kawarazakike2 Music Gallery (SC 31 sub 25: sp_bgm.rmt + sp_bgm_p.rmt + music.area) ---- */
static void update_draw_bgm_mode_kawa2(Ai6Runtime *rt) {
    static const char *k_k2_bgms[16] = {
        "bgm01.wav",  "bgm01b.wav", "bgm03.wav", "bgm04.wav",
        "bgm06.wav",  "bgm07.wav",  "bgm08.wav", "bgm09.wav",
        "bgm10.wav",  "bgm11.wav",  "bgm12.wav", "bgm13.wav",
        "bgm14.wav",  "bgm15.wav",  "bgm16.wav", "bgm17.wav"
    };
    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 640) / 2;
    int oy = (H - 480) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;

    int any_flag = 0;
    if (rt->vm) {
        for (int i = 0; i < 16; i++) {
            if (rt->vm->bytes[2900 + i] != 0) { any_flag = 1; break; }
        }
    }
    int all_unlocked = !any_flag;

    if (rt->k2_music_bg.bgra) {
        ai6_image_blit(&rt->screen, ox, oy, &rt->k2_music_bg, 0, 0, rt->k2_music_bg.w, rt->k2_music_bg.h, 0, 255);
    } else {
        ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 14, 12, 22, 245);
    }

    if (rt->k2_music_hover < 0 || rt->k2_music_hover >= 18) rt->k2_music_hover = 0;
    if (rt->key_down) rt->k2_music_hover = (rt->k2_music_hover + 1) % 18;
    else if (rt->key_up) rt->k2_music_hover = (rt->k2_music_hover + 17) % 18;
    else if (rt->key_right && rt->k2_music_hover < 16) rt->k2_music_hover = 16;
    else if (rt->key_left && rt->k2_music_hover >= 16) rt->k2_music_hover = 0;

    int hover_id = -1;
    if (rt->k2_music_area.count > 0) ai6_area_hit(&rt->k2_music_area, mx, my, &hover_id);
    if (hover_id < 0) {
        for (int i = 0; i < 16; i++) {
            if (pt_in(mx, my, 24, 20 + i * 28, 232, 20)) { hover_id = i; break; }
        }
        if (hover_id < 0 && pt_in(mx, my, 340, 420, 120, 28)) hover_id = 256;
        if (hover_id < 0 && pt_in(mx, my, 484, 420, 72, 28)) hover_id = 257;
    }
    if (rt->mouse_moved || rt->mouse_clicked) {
        if (hover_id >= 0 && hover_id < 16) rt->k2_music_hover = hover_id;
        else if (hover_id == 256) rt->k2_music_hover = 16;
        else if (hover_id == 257) rt->k2_music_hover = 17;
    }

    int has_parts = (rt->k2_music_parts.bgra && rt->k2_music_parts.w >= 584 && rt->k2_music_parts.h >= 640);
    int active_id = (hover_id >= 0) ? hover_id
                  : ((rt->k2_music_hover < 16) ? rt->k2_music_hover : (rt->k2_music_hover == 16 ? 256 : 257));

    for (int i = 0; i < 16; i++) {
        int unlocked = all_unlocked || (rt->vm && rt->vm->bytes[2900 + i] != 0);
        int playing = (rt->bgm_playing_idx == i);
        int is_hov = (active_id == i);
        int dx = ox + 24, dy = oy + 20 + i * 28;
        if (has_parts) {
            int sx = 0, sy = i * 20;
            if (!unlocked) { sx = 0; sy = 320 + i * 20; }
            else if (playing) { sx = 232; sy = 320 + i * 20; }
            else if (is_hov) { sx = 232; sy = i * 20; }
            ai6_image_blit(&rt->screen, dx, dy, &rt->k2_music_parts, sx, sy, 232, 20, 1, 255);
        } else {
            ai6_ui_draw_rect(&rt->screen, dx, dy, 232, 22,
                             playing ? 195 : is_hov ? 78 : 26,
                             playing ? 55  : is_hov ? 46 : 22,
                             playing ? 115 : is_hov ? 88 : 38, 225);
            char lbl[48];
            snprintf(lbl, sizeof(lbl), "Track %02d  %s", i + 1, unlocked ? k_k2_bgms[i] : "未解锁");
            draw_str_utf8(rt, dx + 8, dy + 3, 216, 14, lbl, unlocked ? 250 : 120, unlocked ? 245 : 120, unlocked ? 252 : 140);
        }
    }

    int st_stop = (rt->bgm_playing_idx < 0) ? 3 : ((active_id == 256) ? (rt->mouse_down ? 2 : 1) : 0);
    int st_back = (active_id == 257) ? (rt->mouse_down ? 2 : 1) : 0;
    if (has_parts) {
        ai6_image_blit(&rt->screen, ox + 340, oy + 420, &rt->k2_music_parts, 464, st_stop * 28, 120, 28, 1, 255);
        ai6_image_blit(&rt->screen, ox + 484, oy + 420, &rt->k2_music_parts, 464, 112 + st_back * 28, 72, 28, 1, 255);
    } else {
        ai6_ui_draw_rect(&rt->screen, ox + 340, oy + 420, 120, 28, active_id == 256 ? 185 : 46, 38, 66, 235);
        draw_str_utf8(rt, ox + 378, oy + 425, 60, 15, "停止", 255, 255, 255);
        ai6_ui_draw_rect(&rt->screen, ox + 484, oy + 420, 72, 28, active_id == 257 ? 200 : 48, 42, 68, 235);
        draw_str_utf8(rt, ox + 502, oy + 425, 48, 15, "返回", 255, 255, 255);
    }

    int chosen = -1;
    if (rt->mouse_clicked && hover_id >= 0) { rt->mouse_clicked = 0; chosen = hover_id; }
    else if (rt->key_enter) { rt->key_enter = 0; chosen = active_id; }

    if (chosen >= 0 && chosen < 16) {
        int unlocked = all_unlocked || (rt->vm && rt->vm->bytes[2900 + chosen] != 0);
        if (unlocked) {
            rt->bgm_playing_idx = chosen;
            ai6_audio_bgm_play(rt->audio, k_k2_bgms[chosen], 1);
        }
    } else if (chosen == 256) {
        rt->bgm_playing_idx = -1;
        ai6_audio_bgm_stop(rt->audio);
    } else if (chosen == 257 || rt->mouse_rclicked || rt->key_cancel) {
        rt->mouse_clicked = 0;
        rt->mouse_rclicked = 0;
        rt->key_enter = 0;
        rt->key_cancel = 0;
        ai6_image_free(&rt->k2_music_bg);
        ai6_image_free(&rt->k2_music_parts);
        finish_extra_mode(rt);
    }
}

static void update_draw_bgm_mode(Ai6Runtime *rt) {
    if (rt->profile == AI6_PROFILE_DEBRIS) {
        update_draw_bgm_mode_debris(rt);
        return;
    }
    if (rt->profile == AI6_PROFILE_KAWA2) {
        update_draw_bgm_mode_kawa2(rt);
        return;
    }
    int W = rt->screen.w, H = rt->screen.h;
    int margin = (W * 35) / 1000;
    if (margin < 12) margin = 12;

    const char *tracks[64];
    int track_count = 0;
    if (rt->is_biniku) {
        track_count = AI6_BGM_COUNT;
        for (int i = 0; i < track_count && i < 64; i++) tracks[i] = k_ai6_bgms[i].file;
    } else if (rt->music_arc.fp && rt->music_arc.count > 0) {
        int use_otto_pfx = (rt->profile == AI6_PROFILE_OTTO && rt->otto_prefix[0] != '\0');
        for (uint32_t i = 0; i < rt->music_arc.count && track_count < 64; i++) {
            const char *nm = rt->music_arc.entries[i].name;
            if (use_otto_pfx && !str_has_prefix_ci(nm, rt->otto_prefix)) continue;
            tracks[track_count++] = nm;
        }
        if (track_count == 0 && use_otto_pfx) {
            for (uint32_t i = 0; i < rt->music_arc.count && track_count < 64; i++) {
                tracks[track_count++] = rt->music_arc.entries[i].name;
            }
        }
    }

    int per_page = (H < 540) ? 16 : 32;
    int pages = (track_count > 0) ? ((track_count + per_page - 1) / per_page) : 1;
    if (pages < 1) pages = 1;
    if (rt->gallery_page < 0 || rt->gallery_page >= pages) rt->gallery_page = 0;

    ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 12, 10, 20, 240);
    char hdr[64];
    if (pages > 1) snprintf(hdr, sizeof(hdr), "音乐鉴赏 (%d/%d页)", rt->gallery_page + 1, pages);
    else snprintf(hdr, sizeof(hdr), "音乐鉴赏 (BGM MODE)");
    draw_str_utf8(rt, margin, 16, W - margin * 2 - (pages > 1 ? 310 : 170), (H < 520) ? 18 : 22, hdr, 250, 220, 240);

    int rw = 72, rh = 28;
    int rx = W - margin - rw, ry = 14;
    int sx = rx - rw - 8;
    int h_ret = pt_in(rt->mouse_x, rt->mouse_y, rx, ry, rw, rh);
    int h_stop = pt_in(rt->mouse_x, rt->mouse_y, sx, ry, rw, rh);
    ai6_ui_draw_rect(&rt->screen, sx, ry, rw, rh,
                     (rt->bgm_playing_idx >= 0 && h_stop) ? 200 : (rt->bgm_playing_idx >= 0 ? 70 : 34),
                     (rt->bgm_playing_idx >= 0 && h_stop) ? 55  : (rt->bgm_playing_idx >= 0 ? 46 : 30),
                     (rt->bgm_playing_idx >= 0 && h_stop) ? 95  : (rt->bgm_playing_idx >= 0 ? 82 : 46), 240);
    draw_str_utf8(rt, sx + 18, ry + 5, rw - 16, 15, "停止",
                  rt->bgm_playing_idx >= 0 ? 255 : 130,
                  rt->bgm_playing_idx >= 0 ? 255 : 130,
                  rt->bgm_playing_idx >= 0 ? 255 : 145);
    ai6_ui_draw_rect(&rt->screen, rx, ry, rw, rh, h_ret ? 200 : 50, h_ret ? 55 : 42, h_ret ? 95 : 64, 240);
    draw_str_utf8(rt, rx + 18, ry + 5, rw - 16, 15, "返回", 255, 255, 255);

    int h_prv = 0, h_nxt = 0;
    if (pages > 1) {
        int bw = 64;
        int bx_nxt = sx - bw - 8;
        int bx_prv = bx_nxt - bw - 8;
        h_prv = pt_in(rt->mouse_x, rt->mouse_y, bx_prv, ry, bw, rh);
        h_nxt = pt_in(rt->mouse_x, rt->mouse_y, bx_nxt, ry, bw, rh);
        ai6_ui_draw_rect(&rt->screen, bx_prv, ry, bw, rh, h_prv ? 180 : 48, h_prv ? 55 : 40, h_prv ? 95 : 64, 240);
        draw_str_utf8(rt, bx_prv + 8, ry + 5, bw - 12, 14, "上一页", 255, 255, 255);
        ai6_ui_draw_rect(&rt->screen, bx_nxt, ry, bw, rh, h_nxt ? 180 : 48, h_nxt ? 55 : 40, h_nxt ? 95 : 64, 240);
        draw_str_utf8(rt, bx_nxt + 8, ry + 5, bw - 12, 14, "下一页", 255, 255, 255);
    }

    if (track_count == 0) {
        draw_str_utf8(rt, margin, 90, W - margin * 2, 18, "未在音乐包中检测到曲目资源，请点击返回", 205, 205, 225);
    } else {
        int start_idx = rt->gallery_page * per_page;
        int page_cnt = track_count - start_idx;
        if (page_cnt > per_page) page_cnt = per_page;

        int col_gap = 16;
        int cw = (W - margin * 2 - col_gap) / 2;
        int grid_top = 56;
        int row_gap = (H < 520) ? 6 : 8;
        int rows = (page_cnt + 1) / 2;
        if (rows < 1) rows = 1;
        int ch = (H - grid_top - 14 - (rows - 1) * row_gap) / rows;
        if (ch > 52) ch = 52;
        if (ch < 26) ch = 26;
        int fsz = (ch < 38) ? 14 : 17;

        for (int k = 0; k < page_cnt; k++) {
            int i = start_idx + k;
            int col = k / rows, row = k % rows;
            int x = margin + col * (cw + col_gap);
            int y = grid_top + row * (ch + row_gap);
            int hov = pt_in(rt->mouse_x, rt->mouse_y, x, y, cw, ch);
            int playing = (rt->bgm_playing_idx == i);
            ai6_ui_draw_rect(&rt->screen, x, y, cw, ch,
                             playing ? 195 : hov ? 66 : 28,
                             playing ? 55  : hov ? 44 : 24,
                             playing ? 115 : hov ? 82 : 42, 235);
            char lbl[96];
            snprintf(lbl, sizeof(lbl), "Track %02d  -  %.60s", i + 1, tracks[i]);
            draw_str_utf8(rt, x + 14, y + (ch - fsz) / 2 - 2, cw - 28, fsz, lbl, 250, 245, 250);
            if (rt->mouse_clicked && hov) {
                rt->mouse_clicked = 0;
                rt->bgm_playing_idx = i;
                ai6_audio_bgm_play(rt->audio, tracks[i], 1);
            }
        }
    }
    if (rt->mouse_clicked && h_stop) {
        rt->mouse_clicked = 0;
        ai6_audio_bgm_stop(rt->audio);
        rt->bgm_playing_idx = -1;
    } else if (pages > 1 && ((rt->mouse_clicked && h_nxt) || rt->key_right || rt->wheel_delta < 0)) {
        rt->mouse_clicked = 0;
        rt->gallery_page = (rt->gallery_page + 1) % pages;
    } else if (pages > 1 && ((rt->mouse_clicked && h_prv) || rt->key_left || rt->wheel_delta > 0)) {
        rt->mouse_clicked = 0;
        rt->gallery_page = (rt->gallery_page + pages - 1) % pages;
    } else if ((rt->mouse_clicked && h_ret) || rt->mouse_rclicked || rt->key_cancel) {
        rt->mouse_clicked = 0;
        rt->mouse_rclicked = 0;
        rt->key_cancel = 0;
        if (rt->extra_ret_mode != 0) finish_extra_mode(rt);
        else rt->mode = AI6_MODE_RUNNING;
    }
}

static void update_draw_gaiden_bookshelf(Ai6Runtime *rt) {
    /* Exact AI6WIN biniku_gaiden SC 31 sub 28 Bookshelf (0x45fa40..0x46007b):
     * layers[0] already holds book_a.rmt or book_b.rmt; book_p.rmt (1240x520) uses #00FF00 colorkey! */
    static const int k_book_dst[6][4] = {
        {156,  80, 100, 520}, /* id=0: CG鑑賞 -> pushes 1 */
        {224,  80, 112, 520}, /* id=1: シーン鑑賞 -> pushes 2 */
        {316, 116,  92, 484}, /* id=2: 1巻 -> pushes 3 */
        {388, 116,  92, 484}, /* id=3: 2巻 -> pushes 4 */
        {468, 116,  88, 484}, /* id=4: 3巻 -> pushes 5 */
        {544, 116,  92, 484}  /* id=5: 4巻 (bytes[2156]==1 only) -> pushes 6 */
    };
    static const int k_book_hit[6][4] = {
        {156,  80,  85, 374},
        {241,  80,  80, 374},
        {321, 133,  77, 321},
        {398, 132,  75, 322},
        {473, 132,  75, 322},
        {548, 132,  76, 322}
    };

    if (!rt->heya_parts.bgra || rt->heya_parts.w < 1240 || rt->heya_parts.h < 520) {
        update_draw_simple_extra(rt, "鉴赏模式 (BOOKSHELF)", 1);
        return;
    }

    int has_vol4 = (rt->vm && rt->vm->bytes[2156] == 1) ? 1 : 0;
    int max_books = has_vol4 ? 6 : 5;

    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 800) / 2;
    int oy = (H - 600) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;

    int hover_id = -1;
    if (rt->heya_area.count > 0) {
        ai6_area_hit(&rt->heya_area, mx, my, &hover_id);
    } else {
        for (int i = 0; i < max_books; i++) {
            if (pt_in(mx, my, k_book_hit[i][0], k_book_hit[i][1], k_book_hit[i][2], k_book_hit[i][3])) {
                hover_id = i;
                break;
            }
        }
    }
    if (hover_id >= max_books) hover_id = -1;

    if (rt->mouse_moved || rt->mouse_clicked) {
        rt->heya_hover = hover_id;
    }
    if (rt->key_right) {
        rt->heya_hover = (rt->heya_hover < 0) ? 0 : ((rt->heya_hover + 1) % max_books);
    } else if (rt->key_left) {
        rt->heya_hover = (rt->heya_hover < 0) ? (max_books - 1) : ((rt->heya_hover + max_books - 1) % max_books);
    }
    if (rt->heya_hover >= max_books) rt->heya_hover = max_books - 1;

    int active_hover = (hover_id >= 0) ? hover_id : rt->heya_hover;

    for (int id = 0; id < max_books; id++) {
        int st = (active_hover == id) ? 1 : 0;
        int sx = 0;
        switch (id) {
        case 0: sx = st * 100; break;
        case 1: sx = 200 + st * 112; break;
        case 2: sx = 424 + st * 92; break;
        case 3: sx = 608 + st * 92; break;
        case 4: sx = (st == 1) ? 968 : (has_vol4 ? 880 : 792); break;
        case 5: sx = 1056 + st * 92; break;
        default: break;
        }
        ai6_image_blit_colorkey(&rt->screen, ox + k_book_dst[id][0], oy + k_book_dst[id][1],
                                &rt->heya_parts, sx, 0, k_book_dst[id][2], k_book_dst[id][3],
                                0x0000FF00u);
    }

    if (rt->mouse_clicked && hover_id >= 0 && hover_id < max_books) {
        rt->mouse_clicked = 0;
        ai6_image_free(&rt->heya_parts);
        ai6_vm_push_int(rt->vm, hover_id + 1);
        rt->mode = AI6_MODE_RUNNING;
    } else if (rt->key_enter && active_hover >= 0 && active_hover < max_books) {
        rt->key_enter = 0;
        ai6_image_free(&rt->heya_parts);
        ai6_vm_push_int(rt->vm, active_hover + 1);
        rt->mode = AI6_MODE_RUNNING;
    } else if (rt->mouse_rclicked || rt->key_cancel) {
        rt->mouse_rclicked = 0;
        rt->key_cancel = 0;
        ai6_image_free(&rt->heya_parts);
        ai6_vm_push_int(rt->vm, -1);
        rt->mode = AI6_MODE_RUNNING;
    }
}

static void update_draw_movie_view(Ai6Runtime *rt, float dt_sec) {
    if (rt->profile == AI6_PROFILE_DEBRIS) {
        update_draw_movie_view_debris(rt, dt_sec);
        return;
    }
    if (rt->is_biniku_gaiden) {
        update_draw_gaiden_bookshelf(rt);
        return;
    }
    if (rt->movie.active) {
        if (rt->mouse_rclicked || rt->key_cancel || rt->mouse_clicked) {
            ai6_movie_stop(&rt->movie);
            ai6_audio_se_stop(rt->audio, 2);
        }
        return;
    }
    if (!rt->is_biniku) {
        update_draw_movie_view_generic(rt);
        return;
    }
    int W = rt->screen.w, H = rt->screen.h;
    int margin = (W * 35) / 1000;
    if (margin < 12) margin = 12;

    ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 12, 10, 20, 240);
    draw_str_utf8(rt, margin, 16, W - margin * 2 - 310, (H < 520) ? 18 : 22, "动态影像鉴赏 (MOVIE)", 250, 220, 240);

    int rw = 72, rh = 28;
    int rx = W - margin - rw, ry = 14;
    int h_ret = pt_in(rt->mouse_x, rt->mouse_y, rx, ry, rw, rh);
    ai6_ui_draw_rect(&rt->screen, rx, ry, rw, rh, h_ret ? 200 : 50, h_ret ? 55 : 42, h_ret ? 95 : 64, 240);
    draw_str_utf8(rt, rx + 18, ry + 5, rw - 16, 15, "返回", 255, 255, 255);

    /* shosai.mes returns: 256 -> ngmode.mes (bytes[805]==1), 512 -> omake.mes (bytes[806]==1) */
    int ng_open = (rt->vm && rt->vm->bytes[805] != 0);
    int om_open = (rt->vm && rt->vm->bytes[806] != 0);
    int om_w = 104, ng_w = 92;
    int om_x = rx - om_w - 8;
    int ng_x = om_x - ng_w - 8;
    int h_om = om_open && pt_in(rt->mouse_x, rt->mouse_y, om_x, ry, om_w, rh);
    int h_ng = ng_open && pt_in(rt->mouse_x, rt->mouse_y, ng_x, ry, ng_w, rh);
    if (ng_open) {
        ai6_ui_draw_rect(&rt->screen, ng_x, ry, ng_w, rh, h_ng ? 205 : 68, h_ng ? 62 : 42, h_ng ? 120 : 88, 240);
        ai6_ui_draw_border(&rt->screen, ng_x, ry, ng_w, rh, 230, 150, 195, 200);
        draw_str_utf8(rt, ng_x + 12, ry + 5, ng_w - 16, 15, "NG 鉴赏", 255, 248, 252);
    }
    if (om_open) {
        ai6_ui_draw_rect(&rt->screen, om_x, ry, om_w, rh, h_om ? 205 : 68, h_om ? 62 : 42, h_om ? 120 : 88, 240);
        ai6_ui_draw_border(&rt->screen, om_x, ry, om_w, rh, 230, 150, 195, 200);
        draw_str_utf8(rt, om_x + 14, ry + 5, om_w - 16, 15, "特典房间", 255, 248, 252);
    }

    int any_mov_flag = 0;
    for (int i = 0; i < AI6_MOVIE_COUNT; i++) {
        int fl = k_ai6_movies[i].flag;
        if (rt->vm && ((unsigned)fl < AI6_VM_BYTES_CAP && rt->vm->bytes[fl] != 0)) {
            any_mov_flag = 1;
            break;
        }
    }

    int cols = 4;
    int rows = (AI6_MOVIE_COUNT + cols - 1) / cols;
    if (rows < 1) rows = 1;
    int gap_x = 12, gap_y = 10;
    int grid_top = 56;
    int cw = (W - margin * 2 - (cols - 1) * gap_x) / cols;
    int ch = (H - grid_top - 14 - (rows - 1) * gap_y) / rows;
    if (ch > 62) ch = 62;
    if (ch < 32) ch = 32;
    int fsz = (ch < 44 || cw < 140) ? 13 : 15;

    for (int i = 0; i < AI6_MOVIE_COUNT; i++) {
        int col = i % cols, row = i / cols;
        int x = margin + col * (cw + gap_x);
        int y = grid_top + row * (ch + gap_y);
        int hov = pt_in(rt->mouse_x, rt->mouse_y, x, y, cw, ch);
        int fl = k_ai6_movies[i].flag;
        int unlocked = !any_mov_flag || (rt->vm && (unsigned)fl < AI6_VM_BYTES_CAP && rt->vm->bytes[fl] != 0);
        ai6_ui_draw_rect(&rt->screen, x, y, cw, ch,
                         (unlocked && hov) ? 86 : unlocked ? 28 : 18,
                         (unlocked && hov) ? 44 : unlocked ? 24 : 18,
                         (unlocked && hov) ? 96 : unlocked ? 42 : 26, 235);
        ai6_ui_draw_border(&rt->screen, x, y, cw, ch,
                           (unlocked && hov) ? 240 : unlocked ? 100 : 55,
                           (unlocked && hov) ? 120 : unlocked ? 85  : 50,
                           (unlocked && hov) ? 175 : unlocked ? 120 : 68, 220);
        char lbl[64];
        if (unlocked) snprintf(lbl, sizeof(lbl), "#%02d %s", i + 1, k_ai6_movies[i].file);
        else snprintf(lbl, sizeof(lbl), "#%02d 未解锁", i + 1);
        draw_str_utf8(rt, x + 8, y + (ch - fsz) / 2 - 2, cw - 16, fsz, lbl,
                      unlocked ? 245 : 120, unlocked ? 240 : 120, unlocked ? 250 : 138);
        if (unlocked && rt->mouse_clicked && hov) {
            rt->mouse_clicked = 0;
            /* If unlocked via real script flag, return slot index 0..27 to shosai.mes so it plays
             * the full native movie scene; otherwise play raw .mov directly as preview fallback. */
            if (rt->vm && (unsigned)fl < AI6_VM_BYTES_CAP && rt->vm->bytes[fl] != 0) {
                ai6_vm_push_int(rt->vm, i);
                rt->mode = AI6_MODE_RUNNING;
                return;
            }
            uint8_t *raw = NULL; size_t sz = 0;
            if (ai6_runtime_read_data(rt, k_ai6_movies[i].file, &raw, &sz) == 0) {
                ai6_movie_load_mov(&rt->movie, raw, sz);
                free(raw);
                if (ai6_movie_play_entry(&rt->movie, rt->game_dir, 0) == 0) {
                    const Ai6MovEntry *e = &rt->movie.table.entries[0];
                    if (e->wav_name[0]) ai6_audio_se_play(rt->audio, 2, e->wav_name, 0);
                }
            }
        }
    }
    if (rt->mouse_clicked && h_ng) {
        rt->mouse_clicked = 0;
        ai6_vm_push_int(rt->vm, 256);
        rt->mode = AI6_MODE_RUNNING;
    } else if (rt->mouse_clicked && h_om) {
        rt->mouse_clicked = 0;
        ai6_vm_push_int(rt->vm, 512);
        rt->mode = AI6_MODE_RUNNING;
    } else if ((rt->mouse_clicked && h_ret) || rt->mouse_rclicked || rt->key_cancel) {
        rt->mouse_clicked = 0;
        ai6_vm_push_int(rt->vm, -1);
        rt->mode = AI6_MODE_RUNNING;
    }
}

static int sc_item_unlocked(const Ai6Runtime *rt, int flag_idx) {
    if (!rt || !rt->vm || flag_idx < 0) return 0;
    /* Match AI6WIN.exe CScMode: read ONLY CFlag::bytes[flag_idx] (gbytes[0..5453] is PC save-slot metadata) */
    if ((unsigned)flag_idx < AI6_VM_BYTES_CAP && rt->vm->bytes[flag_idx] != 0) return 1;
    return 0;
}

static void sc_ensure_thumbs_page(Ai6Runtime *rt, int page) {
    if (page < 0 || page >= 7) return;
    if (rt->sc_thumbs_page == page) return;
    ai6_image_free(&rt->sc_thumbs);
    rt->sc_thumbs_page = page;
    char fn[64];
    snprintf(fn, sizeof(fn), "scmode_thumbs%d.rmt", page + 1);
    (void)ai6_runtime_load_image(rt, fn, &rt->sc_thumbs);
}

static void sc_mode_close(Ai6Runtime *rt, int ret_val) {
    rt->sc_thumbs_page = -1;
    rt->sc_hover = -1;
    rt->mouse_clicked = 0;
    rt->mouse_rclicked = 0;
    rt->key_enter = 0;
    rt->key_cancel = 0;
    ai6_image_free(&rt->sc_parts);
    ai6_image_free(&rt->sc_thumbs);
    ai6_vm_push_int(rt->vm, ret_val);
    rt->mode = AI6_MODE_RUNNING;
}

static void update_draw_scene_mode_gaiden(Ai6Runtime *rt) {
    /* Exact AI6WIN biniku_gaiden CScMode (0x46cb70..0x46dfab):
     * 2 pages: Page 0 = 10 slots (bytes[2002..2011]), Page 1 = 15 slots (bytes[2012..2026]),
     * thumbs are 5 cols of 144x108 (scmode_thumbs1.rmt 720x216, scmode_thumbs2.rmt 720x324). */
    static const int k_gsc_p0_pos[10][2] = {
        {176, 110}, {328, 110}, {480, 110},
        {100, 250}, {252, 250}, {404, 250}, {556, 250},
        {176, 390}, {328, 390}, {480, 390}
    };

    if (rt->gallery_page < 0 || rt->gallery_page >= 2) rt->gallery_page = 0;
    int page = rt->gallery_page;
    int slot_count = (page == 0) ? 10 : 15;
    int flag_base = (page == 0) ? 2002 : 2012;
    if (rt->sc_hover >= slot_count) rt->sc_hover = slot_count - 1;

    /* Keyboard / D-pad navigation */
    if (rt->key_right) {
        if (rt->sc_hover < 0) rt->sc_hover = 0;
        else if (rt->sc_hover + 1 < slot_count) rt->sc_hover++;
        else { rt->gallery_page = page ^ 1; page = rt->gallery_page; slot_count = (page == 0) ? 10 : 15; flag_base = (page == 0) ? 2002 : 2012; rt->sc_hover = 0; }
    } else if (rt->key_left) {
        if (rt->sc_hover < 0) rt->sc_hover = slot_count - 1;
        else if (rt->sc_hover > 0) rt->sc_hover--;
        else { rt->gallery_page = page ^ 1; page = rt->gallery_page; slot_count = (page == 0) ? 10 : 15; flag_base = (page == 0) ? 2002 : 2012; rt->sc_hover = slot_count - 1; }
    } else if (rt->key_down) {
        if (rt->sc_hover < 0) rt->sc_hover = 0;
        else if (page == 1) { if (rt->sc_hover + 5 < 15) rt->sc_hover += 5; }
        else {
            if (rt->sc_hover < 3) rt->sc_hover += 3;
            else if (rt->sc_hover < 7) rt->sc_hover = (rt->sc_hover <= 4) ? 7 : (rt->sc_hover == 5 ? 8 : 9);
        }
    } else if (rt->key_up) {
        if (rt->sc_hover < 0) rt->sc_hover = 0;
        else if (page == 1) { if (rt->sc_hover >= 5) rt->sc_hover -= 5; }
        else {
            if (rt->sc_hover >= 7) rt->sc_hover -= 3;
            else if (rt->sc_hover >= 3) rt->sc_hover = (rt->sc_hover <= 4) ? 0 : (rt->sc_hover == 5 ? 1 : 2);
        }
    }
    if (rt->wheel_delta != 0) {
        rt->gallery_page = page ^ 1;
        page = rt->gallery_page;
        slot_count = (page == 0) ? 10 : 15;
        flag_base = (page == 0) ? 2002 : 2012;
        rt->sc_hover = -1;
    }

    sc_ensure_thumbs_page(rt, page);
    if (!rt->sc_parts.bgra || rt->sc_parts.w < 448 || rt->sc_parts.h < 496 || !rt->sc_thumbs.bgra) {
        update_draw_simple_extra(rt, "场景回想 (SCENE REPLAY)", 1);
        return;
    }

    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 800) / 2;
    int oy = (H - 600) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;
    const Ai6Area *area = &rt->sc_area[page];

    int hover_id = -1;
    if (area->count > 0) {
        ai6_area_hit(area, mx, my, &hover_id);
        if (hover_id < 0 && my >= 24 && my < 42 && mx >= 484 && mx < 800) {
            ai6_area_hit(area, mx, 12, &hover_id);
        }
        if (hover_id < 0 && pt_in(mx, my, 610, 560, 190, 40)) {
            hover_id = 512;
        }
    } else {
        if (pt_in(mx, my, 610, 560, 190, 40)) hover_id = 512;
        else if (my >= 0 && my < 42 && mx >= 484 && mx < 800) hover_id = (mx < 636) ? 256 : 257;
        else {
            for (int s = 0; s < slot_count; s++) {
                int sx = (page == 0) ? k_gsc_p0_pos[s][0] : (24 + (s % 5) * 152);
                int sy = (page == 0) ? k_gsc_p0_pos[s][1] : (110 + (s / 5) * 140);
                if (pt_in(mx, my, sx, sy, 144, 108)) { hover_id = s; break; }
            }
        }
    }
    if ((rt->mouse_moved || rt->mouse_clicked) && hover_id >= 0 && hover_id < slot_count) {
        rt->sc_hover = hover_id;
    }

    /* 1. Header banner (402x28 from (0,72) -> (ox, oy)) */
    ai6_image_blit(&rt->screen, ox, oy, &rt->sc_parts, 0, 72, 402, 28, 1, 255);

    /* 2. 2 Page tabs (172x24 at ox+484+i*144, oy) */
    for (int i = 0; i < 2; i++) {
        int st = (i == page) ? 2 : ((hover_id == 256 + i) ? 1 : 0);
        ai6_image_blit(&rt->screen, ox + 484 + i * 144, oy, &rt->sc_parts,
                       i * 172, st * 24, 172, 24, 1, 255);
    }

    /* 3. Back button (172x24 at ox+628, oy+576) */
    int st_back = (hover_id == 512) ? (rt->mouse_down ? 2 : 1) : 0;
    ai6_image_blit(&rt->screen, ox + 628, oy + 576, &rt->sc_parts,
                   132, 100 + st_back * 24, 172, 24, 1, 255);

    /* 4. Scene thumbnail slots (144x108, 5 cols in scmode_thumbs1/2.rmt) */
    int selected_slot = -1;
    for (int slot = 0; slot < slot_count; slot++) {
        int fx = ox + ((page == 0) ? k_gsc_p0_pos[slot][0] : (24 + (slot % 5) * 152));
        int fy = oy + ((page == 0) ? k_gsc_p0_pos[slot][1] : (110 + (slot / 5) * 140));

        ai6_image_blit(&rt->screen, fx, fy, &rt->sc_parts, 0, 172, 144, 108, 1, 255);

        int fl = flag_base + slot;
        int unlocked = (rt->vm && (unsigned)fl < AI6_VM_BYTES_CAP && rt->vm->bytes[fl] == 1) ? 1 : 0;
        int is_hov = (hover_id == slot || rt->sc_hover == slot);
        if (unlocked) {
            int tx = (slot % 5) * 144 + 2;
            int ty = (slot / 5) * 108 + 2;
            if (tx + 140 <= rt->sc_thumbs.w && ty + 104 <= rt->sc_thumbs.h) {
                ai6_image_blit(&rt->screen, fx + 2, fy + 2, &rt->sc_thumbs, tx, ty, 140, 104, 0, 255);
            }
            if (is_hov) {
                int ov_sy = (hover_id == slot && rt->mouse_down) ? 388 : 280;
                ai6_image_blit(&rt->screen, fx, fy, &rt->sc_parts, 0, ov_sy, 144, 108, 1, 255);
            }
            if ((rt->mouse_clicked && hover_id == slot) || (rt->key_enter && rt->sc_hover == slot)) {
                selected_slot = slot;
            }
        } else if (rt->sc_hover == slot) {
            ai6_ui_draw_border(&rt->screen, fx + 2, fy + 2, 140, 104, 180, 150, 175, 190);
        }
    }

    if (selected_slot >= 0) {
        sc_mode_close(rt, (page << 8) | selected_slot);
    } else if (rt->mouse_clicked && (hover_id == 256 || hover_id == 257)) {
        rt->mouse_clicked = 0;
        rt->gallery_page = hover_id - 256;
        rt->sc_hover = -1;
    } else if ((rt->mouse_clicked && hover_id == 512) || rt->mouse_rclicked || rt->key_cancel) {
        sc_mode_close(rt, -1);
    }
}

/* ---- Native kawarazakike2 Scene Replay (SC 31 sub 27: sp_ev_bg05 + sp_ev_{a,e,g,f,i} + scmode07/09/11.area) ---- */
static void update_draw_scene_mode_kawa2(Ai6Runtime *rt) {
    static const struct { char ch; int count; int area_idx; int flag_base; const char *name; } k_tabs[5] = {
        { 'a', 11, 2, 2801, "杏奈" },
        { 'e', 11, 2, 2812, "真纪" },
        { 'g', 11, 2, 2823, "铃音" },
        { 'f',  9, 1, 2834, "美香" },
        { 'i',  7, 0, 2843, "夏子" }
    };
    static const int k_fb_07[7][2] = {
        {40,64},{232,64},{424,64},{232,192},{40,318},{232,318},{424,318}
    };
    static const int k_fb_09[9][2] = {
        {40,64},{232,64},{424,64},{40,192},{232,192},{424,192},{40,318},{232,318},{424,318}
    };
    static const int k_fb_11[11][2] = {
        {40,64},{168,64},{296,64},{424,64},{40,192},{232,192},{424,192},{40,318},{168,318},{296,318},{424,318}
    };

    if (rt->k2_sc_tab < 0 || rt->k2_sc_tab >= 5) rt->k2_sc_tab = 0;
    int tab = rt->k2_sc_tab;
    int cnt = k_tabs[tab].count;
    const Ai6Area *area = &rt->k2_sc_area[k_tabs[tab].area_idx];

    if (rt->k2_sc_loaded_tab != tab) {
        ai6_image_free(&rt->k2_sc_thumbs);
        rt->k2_sc_loaded_tab = tab;
        char fn[64];
        snprintf(fn, sizeof(fn), "sp_ev_%c.rmt", k_tabs[tab].ch);
        (void)ai6_runtime_load_image(rt, fn, &rt->k2_sc_thumbs);
    }

    int any_flag = 0;
    if (rt->vm) {
        for (int f = 2801; f <= 2849; f++) {
            if (rt->vm->bytes[f] != 0) { any_flag = 1; break; }
        }
    }
    int all_unlocked = !any_flag;

    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 640) / 2;
    int oy = (H - 480) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;

    if (rt->sc_hover < 0 || rt->sc_hover >= cnt) rt->sc_hover = 0;
    if (rt->key_right) rt->sc_hover = (rt->sc_hover + 1) % cnt;
    else if (rt->key_left) rt->sc_hover = (rt->sc_hover + cnt - 1) % cnt;
    else if (rt->key_down) { rt->k2_sc_tab = (tab + 1) % 5; rt->sc_hover = 0; return; }
    else if (rt->key_up)   { rt->k2_sc_tab = (tab + 4) % 5; rt->sc_hover = 0; return; }

    if (rt->k2_sc_bg.bgra) {
        ai6_image_blit(&rt->screen, ox, oy, &rt->k2_sc_bg, 0, 0, rt->k2_sc_bg.w, rt->k2_sc_bg.h, 0, 255);
    } else {
        ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 14, 12, 22, 245);
    }

    int hover_id = -1;
    if (area->count > 0) ai6_area_hit(area, mx, my, &hover_id);
    if (hover_id < 0) {
        if (pt_in(mx, my, 549, 400, 62, 30)) hover_id = 0;
        for (int t = 0; t < 5 && hover_id < 0; t++) {
            if (pt_in(mx, my, 560, 48 + t * 56, 48, 48)) hover_id = 100 + t;
        }
    }
    if ((rt->mouse_moved || rt->mouse_clicked) && hover_id >= 10 && hover_id < 10 + cnt) {
        rt->sc_hover = hover_id - 10;
    }

    /* 5 Character tabs (100..104) at (560, 48 + t*56) */
    int has_tab_parts = (rt->k2_cg_parts.bgra && rt->k2_cg_parts.w >= 144 && rt->k2_cg_parts.h >= 384);
    for (int t = 0; t < 5; t++) {
        int st = (t == tab) ? 2 : ((hover_id == 100 + t) ? 1 : 0);
        int dx = ox + 560, dy = oy + 48 + t * 56;
        if (has_tab_parts) {
            ai6_image_blit(&rt->screen, dx, dy, &rt->k2_cg_parts, st * 48, 144 + t * 48, 48, 48, 1, 255);
        } else {
            ai6_ui_draw_rect(&rt->screen, dx, dy, 48, 48, st == 2 ? 200 : st == 1 ? 105 : 32, 34, 62, 230);
            draw_str_utf8(rt, dx + 6, dy + 14, 38, 15, k_tabs[t].name, 255, 250, 252);
        }
    }

    /* Back button (id=0 at 549,400,62x30) */
    int back_hov = (hover_id == 0);
    ai6_ui_draw_rect(&rt->screen, ox + 549, oy + 400, 62, 30,
                     back_hov ? 200 : 32, back_hov ? 55 : 26, back_hov ? 105 : 48, 215);
    ai6_ui_draw_border(&rt->screen, ox + 549, oy + 400, 62, 30, 235, 190, 210, 210);
    draw_str_utf8(rt, ox + 564, oy + 406, 40, 15, "返回", 255, 250, 252);

    /* Scene thumbnails (id = 10..10+cnt-1) */
    int chosen_s = -1;
    const int (*fb_pos)[2] = (cnt == 7) ? k_fb_07 : (cnt == 9 ? k_fb_09 : k_fb_11);
    for (int s = 0; s < cnt; s++) {
        int rx = fb_pos[s][0], ry = fb_pos[s][1];
        for (uint32_t i = 0; i < area->count; i++) {
            const Ai6AreaRect *r = &area->rects[i];
            if (r->id == 10 + s && r->right > r->left && r->bottom > r->top) {
                rx = r->left; ry = r->top;
                break;
            }
        }
        int fx = ox + rx, fy = oy + ry;
        int unlocked = all_unlocked || (rt->vm && rt->vm->bytes[k_tabs[tab].flag_base + s] != 0);
        int is_hov = (hover_id == 10 + s || (hover_id < 0 && rt->sc_hover == s));
        if (unlocked && rt->k2_sc_thumbs.bgra && (s + 1) * 90 <= rt->k2_sc_thumbs.h) {
            int sx = (is_hov && rt->k2_sc_thumbs.w >= 240) ? 120 : 0;
            ai6_image_blit(&rt->screen, fx, fy, &rt->k2_sc_thumbs, sx, s * 90, 120, 90, 0, 255);
            ai6_ui_draw_border(&rt->screen, fx, fy, 120, 90,
                               is_hov ? 255 : 140, is_hov ? 215 : 125, is_hov ? 130 : 160, is_hov ? 250 : 155);
            if ((rt->mouse_clicked && hover_id == 10 + s) || (rt->key_enter && rt->sc_hover == s)) {
                chosen_s = s;
            }
        } else {
            ai6_ui_draw_rect(&rt->screen, fx, fy, 120, 90, 18, 16, 26, 215);
            ai6_ui_draw_border(&rt->screen, fx, fy, 120, 90, is_hov ? 180 : 75, 65, 95, 190);
            draw_str_utf8(rt, fx + 34, fy + 36, 60, 14, unlocked ? "场景" : "未解锁", 130, 130, 150);
        }
    }

    if (chosen_s >= 0) {
        rt->mouse_clicked = 0;
        rt->key_enter = 0;
        if (rt->vm) rt->vm->bytes[1] = (uint8_t)tab;
        rt->k2_sc_loaded_tab = -1;
        rt->extra_ret_mode = 0;
        rt->extra_ret_val = 0;
        ai6_image_free(&rt->k2_sc_bg);
        ai6_image_free(&rt->k2_sc_thumbs);
        ai6_vm_push_int(rt->vm, tab * 100 + (chosen_s + 1));
        rt->mode = AI6_MODE_RUNNING;
    } else if (rt->mouse_clicked && hover_id >= 100 && hover_id <= 104) {
        rt->mouse_clicked = 0;
        rt->k2_sc_tab = hover_id - 100;
        rt->sc_hover = 0;
    } else if ((rt->mouse_clicked && hover_id == 0) || rt->mouse_rclicked || rt->key_cancel) {
        rt->mouse_clicked = 0;
        rt->mouse_rclicked = 0;
        rt->key_enter = 0;
        rt->key_cancel = 0;
        rt->k2_sc_loaded_tab = -1;
        ai6_image_free(&rt->k2_sc_bg);
        ai6_image_free(&rt->k2_sc_thumbs);
        finish_extra_mode(rt);
    }
}

/* ---- Native kawarazakike2 Nawatuna (SC 31 sub 26: nawatuna.rmt + nawatuna.area) ---- */
static void update_draw_kawa2_nawatuna(Ai6Runtime *rt) {
    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 640) / 2;
    int oy = (H - 480) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;

    int any_flag = 0;
    if (rt->vm) {
        for (int i = 0; i < 40; i++) {
            if (rt->vm->bytes[6321 + i] != 0) { any_flag = 1; break; }
        }
    }
    int all_unlocked = !any_flag;

    if (rt->k2_nawa_bg.bgra) {
        ai6_image_blit(&rt->screen, ox, oy, &rt->k2_nawa_bg, 0, 0, rt->k2_nawa_bg.w, rt->k2_nawa_bg.h, 0, 255);
    } else {
        ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 14, 12, 22, 245);
    }

    /* D-pad cursor: 0..39 = event spines, 40..42 = bonus 256..258 */
    if (rt->key_right) rt->k2_nawa_hover = (rt->k2_nawa_hover < 0) ? 0 : ((rt->k2_nawa_hover + 1) % 43);
    else if (rt->key_left) rt->k2_nawa_hover = (rt->k2_nawa_hover < 0) ? 42 : ((rt->k2_nawa_hover + 42) % 43);
    else if (rt->key_down) {
        if (rt->k2_nawa_hover < 0) rt->k2_nawa_hover = 0;
        else if (rt->k2_nawa_hover < 20) rt->k2_nawa_hover += 20;
        else if (rt->k2_nawa_hover < 40) rt->k2_nawa_hover = 40;
        else rt->k2_nawa_hover = 0;
    } else if (rt->key_up) {
        if (rt->k2_nawa_hover < 0) rt->k2_nawa_hover = 0;
        else if (rt->k2_nawa_hover >= 40) rt->k2_nawa_hover = 20;
        else if (rt->k2_nawa_hover >= 20) rt->k2_nawa_hover -= 20;
        else rt->k2_nawa_hover = 40;
    }

    int hover_id = -1;
    if (pt_in(mx, my, 532, 424, 92, 38)) {
        hover_id = 999;
    } else if (rt->k2_nawa_area.count > 0) {
        ai6_area_hit(&rt->k2_nawa_area, mx, my, &hover_id);
    }
    if (rt->mouse_moved || rt->mouse_clicked) {
        if (hover_id >= 0 && hover_id < 40) rt->k2_nawa_hover = hover_id;
        else if (hover_id >= 256 && hover_id <= 258) rt->k2_nawa_hover = 40 + (hover_id - 256);
    }

    int active_id = (hover_id >= 0 && hover_id != 999) ? hover_id
                  : ((rt->k2_nawa_hover >= 0 && rt->k2_nawa_hover < 40) ? rt->k2_nawa_hover
                     : ((rt->k2_nawa_hover >= 40 && rt->k2_nawa_hover <= 42) ? (256 + (rt->k2_nawa_hover - 40)) : -1));

    /* Draw subtle highlights over nawatuna.area spines & bonus hotspots */
    for (uint32_t i = 0; i < rt->k2_nawa_area.count; i++) {
        const Ai6AreaRect *r = &rt->k2_nawa_area.rects[i];
        int rw = r->right - r->left;
        int rh = r->bottom - r->top;
        if (rw <= 0 || rh <= 0) continue;
        int is_event = (r->id >= 0 && r->id < 40);
        int unlocked = !is_event || all_unlocked || (rt->vm && rt->vm->bytes[6321 + r->id] != 0);
        int is_hov = (r->id == active_id);
        if (!unlocked) {
            ai6_ui_draw_rect(&rt->screen, ox + r->left, oy + r->top, rw, rh, 8, 8, 14, 150);
        } else if (is_hov) {
            ai6_ui_draw_rect(&rt->screen, ox + r->left, oy + r->top, rw, rh, 240, 175, 95, 75);
            ai6_ui_draw_border(&rt->screen, ox + r->left, oy + r->top, rw, rh, 255, 225, 130, 235);
        }
    }

    /* Info bar + Back button (out of all 44 rects, y=424..462) */
    char info[96];
    if (active_id >= 0 && active_id < 40) {
        int unlocked = all_unlocked || (rt->vm && rt->vm->bytes[6321 + active_id] != 0);
        snprintf(info, sizeof(info), "特别篇 / 书架  —  记忆片段 #%02d (%s)", active_id + 1, unlocked ? "点击观看" : "未解锁");
    } else if (active_id == 256) {
        snprintf(info, sizeof(info), "特别篇 / 书架  —  隐藏特典 1 (Episode 4)");
    } else if (active_id == 257) {
        snprintf(info, sizeof(info), "特别篇 / 书架  —  隐藏特典 2 (特别启动)");
    } else if (active_id == 258) {
        snprintf(info, sizeof(info), "特别篇 / 书架  —  隐藏特典 3 (特别篇)");
    } else {
        snprintf(info, sizeof(info), "特别篇 / 书架  —  点击书脊或物品观看特典");
    }
    ai6_ui_draw_rect(&rt->screen, ox + 20, oy + 424, 500, 38, 14, 12, 22, 210);
    ai6_ui_draw_border(&rt->screen, ox + 20, oy + 424, 500, 38, 195, 165, 185, 180);
    draw_str_utf8(rt, ox + 32, oy + 434, 476, 16, info, 250, 244, 252);

    int back_hov = (hover_id == 999);
    ai6_ui_draw_rect(&rt->screen, ox + 532, oy + 424, 92, 38,
                     back_hov ? 200 : 48, back_hov ? 55 : 40, back_hov ? 105 : 66, 235);
    ai6_ui_draw_border(&rt->screen, ox + 532, oy + 424, 92, 38, 235, 190, 210, 210);
    draw_str_utf8(rt, ox + 558, oy + 433, 52, 17, "返回", 255, 250, 252);

    int chosen = -1;
    if (rt->mouse_clicked && hover_id >= 0) { rt->mouse_clicked = 0; chosen = hover_id; }
    else if (rt->key_enter && active_id >= 0) { rt->key_enter = 0; chosen = active_id; }

    if (chosen >= 0 && chosen < 40) {
        int unlocked = all_unlocked || (rt->vm && rt->vm->bytes[6321 + chosen] != 0);
        if (unlocked) {
            set_vm_g0_int(rt, 21, 0);
            set_vm_g0_int(rt, 13, chosen);
            rt->extra_ret_mode = 0;
            rt->extra_ret_val = 0;
            ai6_image_free(&rt->k2_nawa_bg);
            ai6_image_free(&rt->k2_nawa_parts);
            ai6_vm_push_int(rt->vm, 1);
            rt->mode = AI6_MODE_RUNNING;
        }
    } else if (chosen >= 256 && chosen <= 258) {
        set_vm_g0_int(rt, 21, 1);
        set_vm_g0_int(rt, 13, chosen - 256);
        rt->extra_ret_mode = 0;
        rt->extra_ret_val = 0;
        ai6_image_free(&rt->k2_nawa_bg);
        ai6_image_free(&rt->k2_nawa_parts);
        ai6_vm_push_int(rt->vm, 1);
        rt->mode = AI6_MODE_RUNNING;
    } else if (chosen == 999 || rt->mouse_rclicked || rt->key_cancel) {
        rt->mouse_clicked = 0;
        rt->mouse_rclicked = 0;
        rt->key_enter = 0;
        rt->key_cancel = 0;
        ai6_image_free(&rt->k2_nawa_bg);
        ai6_image_free(&rt->k2_nawa_parts);
        finish_extra_mode(rt);
    }
}

static void update_draw_scene_mode(Ai6Runtime *rt, float dt_sec) {
    if (rt->profile == AI6_PROFILE_DEBRIS) {
        update_draw_scene_mode_debris(rt, dt_sec);
        return;
    }
    if (rt->profile == AI6_PROFILE_GATENKEI) {
        update_draw_scene_mode_gatenkei(rt, dt_sec);
        return;
    }
    if (rt->profile == AI6_PROFILE_KAWA2) {
        update_draw_scene_mode_kawa2(rt);
        return;
    }
    if (rt->is_biniku_gaiden) {
        update_draw_scene_mode_gaiden(rt);
        return;
    }
    if (!rt->is_biniku) {
        update_draw_scene_mode_generic(rt);
        return;
    }

    /* Exact AI6WIN CScMode (0x4709d0..0x472020): 7 pages = 62 scenes (bytes[2600..2661])
     * Pages 0..4 = main/route scenes (2600..2643); Pages 5..6 = BE end01..14 + Otoha/Kaori/True Ends (2644..2661) */
    static const int k_sc_page_base[7]  = { 2600, 2608, 2618, 2626, 2636, 2644, 2654 };
    static const int k_sc_page_count[7] = { 8, 10, 8, 10, 8, 10, 8 };
    static const int k_sc_pos_even[8][2] = {
        {108,  72}, {304,  72}, {500,  72},
        {206, 232}, {402, 232},
        {108, 392}, {304, 392}, {500, 392}
    };
    static const int k_sc_pos_odd[10][2] = {
        {108,  72}, {304,  72}, {500,  72},
        { 10, 232}, {206, 232}, {402, 232}, {598, 232},
        {108, 392}, {304, 392}, {500, 392}
    };

    int W = rt->screen.w, H = rt->screen.h;
    if (rt->gallery_page < 0 || rt->gallery_page >= 7) rt->gallery_page = 0;
    int page = rt->gallery_page;
    int slot_count = k_sc_page_count[page];
    int flag_base = k_sc_page_base[page];
    if (rt->sc_hover >= slot_count) rt->sc_hover = slot_count - 1;

    /* D-pad / keyboard navigation */
    if (rt->key_down) {
        if (rt->sc_hover < 0) rt->sc_hover = 0;
        else if ((page & 1) == 0) {
            if (rt->sc_hover < 3) rt->sc_hover = (rt->sc_hover == 0) ? 3 : (rt->sc_hover == 1 ? 3 : 4);
            else if (rt->sc_hover < 5) rt->sc_hover = (rt->sc_hover == 3) ? 5 : 7;
        } else {
            if (rt->sc_hover < 3) rt->sc_hover = rt->sc_hover + 3;
            else if (rt->sc_hover < 7) rt->sc_hover = (rt->sc_hover <= 4) ? 7 : (rt->sc_hover == 5 ? 8 : 9);
        }
    } else if (rt->key_up) {
        if (rt->sc_hover < 0) rt->sc_hover = 0;
        else if ((page & 1) == 0) {
            if (rt->sc_hover >= 5) rt->sc_hover = (rt->sc_hover <= 6) ? 3 : 4;
            else if (rt->sc_hover >= 3) rt->sc_hover = (rt->sc_hover == 3) ? 0 : 2;
        } else {
            if (rt->sc_hover >= 7) rt->sc_hover = rt->sc_hover - 3;
            else if (rt->sc_hover >= 3) rt->sc_hover = (rt->sc_hover <= 4) ? 0 : (rt->sc_hover == 5 ? 1 : 2);
        }
    } else if (rt->key_right) {
        if (rt->sc_hover < 0) {
            rt->gallery_page = (page + 1) % 7;
            page = rt->gallery_page;
            slot_count = k_sc_page_count[page];
            flag_base = k_sc_page_base[page];
        } else if (rt->sc_hover + 1 < slot_count) {
            rt->sc_hover++;
        } else {
            rt->gallery_page = (page + 1) % 7;
            page = rt->gallery_page;
            slot_count = k_sc_page_count[page];
            flag_base = k_sc_page_base[page];
            rt->sc_hover = 0;
        }
    } else if (rt->key_left) {
        if (rt->sc_hover < 0) {
            rt->gallery_page = (page + 6) % 7;
            page = rt->gallery_page;
            slot_count = k_sc_page_count[page];
            flag_base = k_sc_page_base[page];
        } else if (rt->sc_hover > 0) {
            rt->sc_hover--;
        } else {
            rt->gallery_page = (page + 6) % 7;
            page = rt->gallery_page;
            slot_count = k_sc_page_count[page];
            flag_base = k_sc_page_base[page];
            rt->sc_hover = slot_count - 1;
        }
    }

    if (rt->wheel_delta < 0) {
        rt->gallery_page = (page + 1) % 7;
        rt->sc_hover = -1;
        page = rt->gallery_page;
        slot_count = k_sc_page_count[page];
        flag_base = k_sc_page_base[page];
    } else if (rt->wheel_delta > 0) {
        rt->gallery_page = (page + 6) % 7;
        rt->sc_hover = -1;
        page = rt->gallery_page;
        slot_count = k_sc_page_count[page];
        flag_base = k_sc_page_base[page];
    }

    /* Native AI6WIN CScMode UI (omake.rmt + scmode_p.rmt + scmode_thumbs1..7.rmt + scmode_00/01.area) */
    if (W >= 800 && H >= 600 && rt->sc_parts.bgra && rt->sc_parts.w >= 784 && rt->sc_parts.h >= 460) {
        sc_ensure_thumbs_page(rt, page);
        if (rt->sc_thumbs.bgra) {
            int ox = (W - 800) / 2;
            int oy = (H - 600) / 2;
            int mx = rt->mouse_x - ox;
            int my = rt->mouse_y - oy;
            const Ai6Area *area = &rt->sc_area[page & 1];
            const int (*positions)[2] = (page & 1) ? k_sc_pos_odd : k_sc_pos_even;
            int hover_id = -1;

            if (area->count > 0) {
                ai6_area_hit(area, mx, my, &hover_id);
                if (hover_id < 0 && my >= 24 && my < 44 && mx >= 184 && mx < 800) {
                    ai6_area_hit(area, mx, 12, &hover_id);
                }
                if (hover_id < 0 && pt_in(mx, my, 610, 556, 190, 44)) {
                    hover_id = 512;
                }
            } else {
                if (pt_in(mx, my, 610, 556, 190, 44)) {
                    hover_id = 512;
                } else if (my >= 0 && my < 44 && mx >= 184 && mx < 800) {
                    int tab = (mx - 184) / 84;
                    if (tab > 6) tab = 6;
                    hover_id = 256 + tab;
                } else {
                    for (int s = 0; s < slot_count; s++) {
                        if (pt_in(mx, my, positions[s][0], positions[s][1], 192, 144)) {
                            hover_id = s;
                            break;
                        }
                    }
                }
            }
            if ((rt->mouse_moved || rt->mouse_clicked) && hover_id >= 0 && hover_id < slot_count) {
                rt->sc_hover = hover_id;
            }

            /* 1. Header banner "SCENE MODE" (402x28 from (0,72) -> (ox, oy)) */
            ai6_image_blit(&rt->screen, ox, oy, &rt->sc_parts, 0, 72, 402, 28, 1, 255);

            /* 2. 7 Page tabs (112x24 at x=ox+184+i*84, y=oy) */
            for (int i = 0; i < 7; i++) {
                int state = (i == page) ? 2 : ((hover_id == 256 + i) ? 1 : 0);
                ai6_image_blit(&rt->screen, ox + 184 + i * 84, oy, &rt->sc_parts,
                               i * 112, state * 24, 112, 24, 1, 255);
            }

            /* 3. Back button (172x24 from (132, 100+state*24) -> (ox+628, oy+576)) */
            int back_state = (hover_id == 512) ? 1 : 0;
            ai6_image_blit(&rt->screen, ox + 628, oy + 576, &rt->sc_parts,
                           132, 100 + back_state * 24, 172, 24, 1, 255);

            /* 4. Scene thumbnail slots (8 on even pages, 10 on odd pages) */
            int selected_slot = -1;
            for (int slot = 0; slot < slot_count; slot++) {
                int fx = ox + positions[slot][0];
                int fy = oy + positions[slot][1];

                /* Base cyan-bordered dark frame from scmode_p.rmt (0, 172, 192x144) */
                ai6_image_blit(&rt->screen, fx, fy, &rt->sc_parts, 0, 172, 192, 144, 1, 255);

                int unlocked = sc_item_unlocked(rt, flag_base + slot);
                int is_hov = (hover_id == slot || rt->sc_hover == slot);
                if (unlocked) {
                    int tx = (slot & 3) * 192;
                    int ty = (slot >> 2) * 144;
                    if (tx + 192 <= rt->sc_thumbs.w && ty + 144 <= rt->sc_thumbs.h) {
                        /* Inner 188x140 opaque blit keeps the crisp 2px frame border intact */
                        ai6_image_blit(&rt->screen, fx + 2, fy + 2, &rt->sc_thumbs,
                                       tx + 2, ty + 2, 188, 140, 0, 255);
                    }
                    if (is_hov) {
                        ai6_image_blit(&rt->screen, fx, fy, &rt->sc_parts, 0, 316, 192, 144, 1, 255);
                    }
                    if ((rt->mouse_clicked && hover_id == slot) || (rt->key_enter && rt->sc_hover == slot)) {
                        selected_slot = slot;
                    }
                } else if (rt->sc_hover == slot) {
                    ai6_ui_draw_border(&rt->screen, fx + 2, fy + 2, 188, 140, 180, 150, 175, 190);
                }
            }

            if (selected_slot >= 0) {
                sc_mode_close(rt, (page << 8) | selected_slot);
            } else if (rt->mouse_clicked && hover_id >= 256 && hover_id <= 262) {
                rt->mouse_clicked = 0;
                rt->gallery_page = hover_id - 256;
                rt->sc_hover = -1;
            } else if ((rt->mouse_clicked && hover_id == 512) || rt->mouse_rclicked || rt->key_cancel) {
                sc_mode_close(rt, -1);
            }
            return;
        }
    }

    /* Fallback text-card scene selector if scmode_p.rmt / scmode_thumbs*.rmt are unavailable */
    ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 12, 10, 20, 240);
    int margin = (W * 35) / 1000;
    if (margin < 12) margin = 12;
    char hdr[64];
    snprintf(hdr, sizeof(hdr), "场景回想  (%d / 7 页)", page + 1);
    draw_str_utf8(rt, margin, 16, W - margin * 2 - 230, (H < 520) ? 18 : 22, hdr, 250, 220, 240);

    int bw = 64, bh = 28;
    int bx_ret = W - margin - bw;
    int bx_nxt = bx_ret - bw - 8;
    int bx_prv = bx_nxt - bw - 8;
    int by_hdr = 14;
    int h_prv = pt_in(rt->mouse_x, rt->mouse_y, bx_prv, by_hdr, bw, bh);
    int h_nxt = pt_in(rt->mouse_x, rt->mouse_y, bx_nxt, by_hdr, bw, bh);
    int h_ret = pt_in(rt->mouse_x, rt->mouse_y, bx_ret, by_hdr, bw, bh);
    ai6_ui_draw_rect(&rt->screen, bx_prv, by_hdr, bw, bh, h_prv ? 180 : 48, h_prv ? 55 : 40, h_prv ? 95 : 64, 240);
    draw_str_utf8(rt, bx_prv + 8, by_hdr + 5, bw - 12, 14, "上一页", 255, 255, 255);
    ai6_ui_draw_rect(&rt->screen, bx_nxt, by_hdr, bw, bh, h_nxt ? 180 : 48, h_nxt ? 55 : 40, h_nxt ? 95 : 64, 240);
    draw_str_utf8(rt, bx_nxt + 8, by_hdr + 5, bw - 12, 14, "下一页", 255, 255, 255);
    ai6_ui_draw_rect(&rt->screen, bx_ret, by_hdr, bw, bh, h_ret ? 200 : 50, h_ret ? 55 : 42, h_ret ? 95 : 64, 240);
    draw_str_utf8(rt, bx_ret + 16, by_hdr + 5, bw - 16, 14, "返回", 255, 255, 255);

    int cols = (slot_count > 8) ? 5 : 4;
    int rows = 2;
    int gap_x = 12, gap_y = 12;
    int grid_top = 58;
    int cw = (W - margin * 2 - (cols - 1) * gap_x) / cols;
    int ch = (H - grid_top - 20 - (rows - 1) * gap_y) / rows;
    if (ch < 60) ch = 60;
    int fsz = (cw < 130) ? 13 : 15;

    for (int slot = 0; slot < slot_count; slot++) {
        int col = slot % cols, row = slot / cols;
        int x = margin + col * (cw + gap_x);
        int y = grid_top + row * (ch + gap_y);
        int hov = pt_in(rt->mouse_x, rt->mouse_y, x, y, cw, ch);
        int unlocked = sc_item_unlocked(rt, flag_base + slot);
        int scene_num = (flag_base - 2600) + slot + 1;
        ai6_ui_draw_rect(&rt->screen, x, y, cw, ch,
                         (unlocked && hov) ? 78 : unlocked ? 28 : 18,
                         (unlocked && hov) ? 42 : unlocked ? 24 : 18,
                         (unlocked && hov) ? 88 : unlocked ? 42 : 26, 235);
        ai6_ui_draw_border(&rt->screen, x, y, cw, ch,
                           (unlocked && hov) ? 240 : unlocked ? 100 : 55,
                           (unlocked && hov) ? 120 : unlocked ? 85  : 50,
                           (unlocked && hov) ? 175 : unlocked ? 120 : 68, 220);
        char lbl[64];
        if (unlocked) snprintf(lbl, sizeof(lbl), "Scene #%02d\n点击回想", scene_num);
        else snprintf(lbl, sizeof(lbl), "Scene #%02d\n未解锁", scene_num);
        draw_str_utf8(rt, x + 10, y + 16, cw - 20, fsz, lbl,
                      unlocked ? 240 : 120, unlocked ? 235 : 120, unlocked ? 245 : 138);
        if (unlocked && ((rt->mouse_clicked && hov) || (rt->key_enter && rt->sc_hover == slot))) {
            sc_mode_close(rt, (page << 8) | slot);
            return;
        }
    }
    if (rt->mouse_clicked && h_nxt) { rt->mouse_clicked = 0; rt->gallery_page = (page + 1) % 7; rt->sc_hover = -1; }
    else if (rt->mouse_clicked && h_prv) { rt->mouse_clicked = 0; rt->gallery_page = (page + 6) % 7; rt->sc_hover = -1; }
    else if ((rt->mouse_clicked && h_ret) || rt->mouse_rclicked || rt->key_cancel) { sc_mode_close(rt, -1); }
}

static void update_draw_simple_extra(Ai6Runtime *rt, const char *title, int push_ret) {
    int W = rt->screen.w, H = rt->screen.h;
    int margin = (W * 45) / 1000;
    if (margin < 16) margin = 16;
    ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 12, 10, 20, 235);
    draw_str_utf8(rt, margin, 26, W - margin * 2 - 90, (H < 520) ? 20 : 24, title, 250, 225, 240);

    int rw = 72, rh = 30;
    int rx = W - margin - rw, ry = 20;
    int h_ret = pt_in(rt->mouse_x, rt->mouse_y, rx, ry, rw, rh);
    ai6_ui_draw_rect(&rt->screen, rx, ry, rw, rh, h_ret ? 200 : 50, h_ret ? 55 : 42, h_ret ? 95 : 64, 240);
    draw_str_utf8(rt, rx + 18, ry + 5, rw - 16, 16, "返回", 255, 255, 255);

    draw_str_utf8(rt, margin, 82, W - margin * 2, 18, "点击屏幕、右键或按返回键退出此鉴赏模式", 200, 205, 225);
    if ((rt->mouse_clicked && h_ret) || rt->mouse_rclicked || rt->key_cancel || rt->mouse_clicked || rt->key_enter) {
        rt->mouse_clicked = 0;
        rt->mouse_rclicked = 0;
        rt->key_cancel = 0;
        rt->key_enter = 0;
        if (rt->extra_ret_mode != 0) {
            finish_extra_mode(rt);
        } else {
            if (push_ret) ai6_vm_push_int(rt->vm, -1);
            rt->mode = AI6_MODE_RUNNING;
        }
    }
}

/* ---- Native Biniku Dresser Mode (CDrChar SC 31 sub 27 + CDresser SC 31 sub 26) ---- */

typedef struct {
    const char *sheet;
    int slot_count;
    int outfit_count;
    int reset_idx;
} Ai6DresserCharInfo;

static const Ai6DresserCharInfo k_dresser_chars[9] = {
    { "dr_akihiko.rmt",   1, 3, 8 }, /* 0: Akihiko */
    { "dr_kaori.rmt",     7, 9, 1 }, /* 1: Kaori */
    { "dr_matutarou.rmt", 3, 5, 5 }, /* 2: Matutarou */
    { "dr_otoha.rmt",     5, 8, 0 }, /* 3: Otoha */
    { "dr_rituko.rmt",    2, 5, 3 }, /* 4: Rituko */
    { "dr_saya.rmt",      5, 8, 2 }, /* 5: Saya */
    { "dr_takasi.rmt",    2, 4, 6 }, /* 6: Takasi */
    { "dr_tokie.rmt",     1, 2, 7 }, /* 7: Tokie */
    { "dr_yuki.rmt",      3, 6, 4 }  /* 8: Yuki */
};

static const int k_drchar_btn_to_ch[9] = { 3, 1, 5, 4, 8, 2, 6, 7, 0 };

static void dr_load_area(Ai6Runtime *rt, Ai6Area *dst, const char *name) {
    if (!rt || !dst || dst->count > 0 || !name || !name[0]) return;
    uint8_t *raw = NULL;
    size_t sz = 0;
    if (ai6_runtime_read_data(rt, name, &raw, &sz) == 0) {
        ai6_area_free(dst);
        ai6_area_parse(raw, sz, dst);
        free(raw);
    }
}

static void dr_free_textures(Ai6Runtime *rt) {
    if (!rt) return;
    ai6_image_free(&rt->dr_kigae_p);
    ai6_image_free(&rt->dr_dialog05);
    ai6_image_free(&rt->dr_ui);
    ai6_image_free(&rt->dr_char_sheet);
    rt->dr_loaded_char = -1;
}

void ai6_ui_enter_dresser_char(Ai6Runtime *rt) {
    if (!rt) return;
    dr_load_area(rt, &rt->dr_char_area, "dr_char.area");
    dr_load_area(rt, &rt->dr_dlg_area, "loaddlg.area");
    if (!rt->dr_kigae_p.bgra) {
        ai6_runtime_load_image(rt, "kigae_p.rmt", &rt->dr_kigae_p);
    }
    if (!rt->dr_dialog05.bgra) {
        ai6_runtime_load_image(rt, "Dialog05.rmt", &rt->dr_dialog05);
    }
    if (!rt->layer_loaded[0] || !rt->layers[0].bgra) {
        ai6_runtime_load_rmt_to_layer(rt, 0, "kigae.rmt");
    }
    rt->dresser_char = 0;
    rt->dresser_push_ret = 1;
    rt->dr_char_hover = -1;
    rt->dr_char_cursor = 0;
    rt->dr_reset_modal = 0;
    rt->dr_reset_hover = 1;
    rt->msg_visible = 0;
    rt->char_visible = 0;
    rt->mode = AI6_MODE_DRESSER_CHAR;
    rt->frame_dirty = 1;
}

void ai6_ui_enter_dresser(Ai6Runtime *rt, int ch) {
    if (!rt || !rt->vm) return;
    if (ch < 0 || ch >= 9) ch = 0;
    const Ai6DresserCharInfo *info = &k_dresser_chars[ch];

    dr_load_area(rt, &rt->dr_8_area, "dr_8.area");
    if (!rt->dr_ui.bgra) {
        ai6_runtime_load_image(rt, "dresser.rmt", &rt->dr_ui);
    }
    if (rt->dr_loaded_char != ch || !rt->dr_char_sheet.bgra) {
        ai6_image_free(&rt->dr_char_sheet);
        rt->dr_loaded_char = -1;
        if (ai6_runtime_load_image(rt, info->sheet, &rt->dr_char_sheet) == 0 && rt->dr_char_sheet.bgra) {
            rt->dr_loaded_char = ch;
        }
    }
    if (!rt->layer_loaded[0] || !rt->layers[0].bgra) {
        ai6_runtime_load_rmt_to_layer(rt, 0, "kigae.rmt");
    }

    if (rt->vm->word_count < 90u) rt->vm->word_count = 90u;
    for (int s = 0; s < info->slot_count; s++) {
        if (rt->vm->words[ch * 10 + s] >= (uint16_t)info->outfit_count) {
            rt->vm->words[ch * 10 + s] = (uint16_t)s;
        }
    }
    for (int i = 0; i < 10; i++) {
        rt->dr_backup_words[i] = rt->vm->words[ch * 10 + i];
    }

    rt->dresser_char = ch;
    rt->dresser_outfit = 0;
    rt->dresser_push_ret = 0;
    rt->dr_sel_slot = -1;
    rt->dr_all_mode = 0;
    rt->dr_preview_outfit = (int)rt->vm->words[ch * 10 + 0];
    if (rt->dr_preview_outfit < 0 || rt->dr_preview_outfit >= info->outfit_count) {
        rt->dr_preview_outfit = 0;
    }
    for (int k = 0; k < info->outfit_count; k++) {
        rt->dr_wheel_order[k] = k;
    }
    rt->dr_hover = -1;
    rt->dr_cursor_slot = 0;
    rt->dr_wheel_anim = 0;
    rt->dr_wheel_anim_t = 1.0f;
    rt->dr_wheel_anim_dur = 0.20f;
    rt->dr_wheel_rot_from = 0.0f;
    rt->msg_visible = 0;
    rt->char_visible = 0;
    rt->mode = AI6_MODE_DRESSER;
    rt->frame_dirty = 1;
}

static void update_draw_dresser_char(Ai6Runtime *rt) {
    if (!rt->is_biniku || !rt->dr_kigae_p.bgra ||
        rt->dr_kigae_p.w < 960 || rt->dr_kigae_p.h < 892) {
        update_draw_simple_extra(rt, "换装模式 (DRESSER)", 1);
        return;
    }

    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 800) / 2;
    int oy = (H - 600) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;

    /* 1. 50% dim over layers[0] (kigae.rmt) + header banner */
    ai6_ui_draw_rect(&rt->screen, ox, oy, 800, 600, 0, 0, 0, 128);
    ai6_image_blit(&rt->screen, ox, oy, &rt->dr_kigae_p, 0, 640, 800, 252, 1, 255);

    int hover_id = -1;
    if (!rt->dr_reset_modal) {
        if (rt->dr_char_area.count > 0) {
            ai6_area_hit(&rt->dr_char_area, mx, my, &hover_id);
        } else {
            for (int b = 0; b < 9; b++) {
                int row = b / 5, col = b % 5;
                int bx = col * 160 + (row ? 80 : 0);
                int by = 252 + row * 160;
                if (pt_in(mx, my, bx, by, 160, 160)) { hover_id = b; break; }
            }
            if (hover_id < 0 && pt_in(mx, my, 0, 576, 234, 24)) hover_id = 256;
            if (hover_id < 0 && pt_in(mx, my, 566, 576, 234, 24)) hover_id = 257;
        }

        if (rt->mouse_moved || rt->mouse_clicked) {
            rt->dr_char_hover = hover_id;
            if (hover_id >= 0) rt->dr_char_cursor = hover_id;
        }

        /* Keyboard / D-pad navigation */
        if (rt->key_left || rt->key_right || rt->key_up || rt->key_down) {
            int c = rt->dr_char_cursor;
            if (c < 0) c = 0;
            if (rt->key_right) {
                if (c < 4) c++;
                else if (c == 4) c = 0;
                else if (c >= 5 && c < 8) c++;
                else if (c == 8) c = 5;
                else if (c == 256) c = 257;
                else c = 256;
            } else if (rt->key_left) {
                if (c > 0 && c <= 4) c--;
                else if (c == 0) c = 4;
                else if (c > 5 && c <= 8) c--;
                else if (c == 5) c = 8;
                else if (c == 257) c = 256;
                else c = 257;
            } else if (rt->key_down) {
                if (c <= 4) c = 5 + (c < 4 ? c : 3);
                else if (c <= 8) c = (c <= 6) ? 256 : 257;
                else c = (c == 256) ? 0 : 4;
            } else if (rt->key_up) {
                if (c >= 5 && c <= 8) c = c - 5;
                else if (c == 256) c = 5;
                else if (c == 257) c = 8;
                else c = (c <= 2) ? 256 : 257;
            }
            rt->dr_char_cursor = c;
            rt->dr_char_hover = c;
        }
    }

    int active_hover = (!rt->dr_reset_modal) ? ((hover_id >= 0) ? hover_id : rt->dr_char_hover) : -1;

    /* 2. Nine character portrait buttons */
    for (int b = 0; b < 9; b++) {
        int row = b / 5, col = b % 5;
        int dx = ox + col * 160 + (row ? 80 : 0);
        int dy = oy + 252 + row * 160;
        int is_hov = (active_hover == b);
        int pressed = (is_hov && rt->mouse_down);
        int st = pressed ? 2 : (is_hov ? 1 : 0);
        ai6_image_blit(&rt->screen, dx, dy, &rt->dr_kigae_p,
                       col * 160, row * 320 + (pressed ? 160 : 0), 160, 160, 1, 255);
        ai6_image_blit(&rt->screen, dx, dy, &rt->dr_kigae_p,
                       800, st * 160, 160, 160, 1, 255);
    }

    /* 3. Bottom-left Reset All (256) & bottom-right Exit (257) */
    int st_rst = (active_hover == 256) ? (rt->mouse_down ? 2 : 1) : 0;
    ai6_image_blit(&rt->screen, ox + 0, oy + 576, &rt->dr_kigae_p,
                   640, 480 + st_rst * 24, 234, 24, 1, 255);
    int st_exit = (active_hover == 257) ? (rt->mouse_down ? 2 : 1) : 0;
    ai6_image_blit(&rt->screen, ox + 566, oy + 576, &rt->dr_kigae_p,
                   640, 552 + st_exit * 24, 234, 24, 1, 255);

    /* 4. Reset-All confirmation modal (Dialog05.rmt + loaddlg.area) */
    if (rt->dr_reset_modal) {
        ai6_ui_draw_rect(&rt->screen, ox, oy, 800, 600, 0, 0, 0, 128);
        int dlg_hit = -1;
        if (rt->dr_dlg_area.count > 0) {
            ai6_area_hit(&rt->dr_dlg_area, mx, my, &dlg_hit);
        }
        if (dlg_hit < 0) {
            /* Touch-friendly non-overlapping hit fallback around Yes (300,412,64x20) / No (408,412,80x20) */
            if (pt_in(mx, my, 290, 402, 84, 40)) dlg_hit = 0;
            else if (pt_in(mx, my, 398, 402, 100, 40)) dlg_hit = 1;
        }
        if (rt->mouse_moved || rt->mouse_clicked) {
            if (dlg_hit >= 0) rt->dr_reset_hover = dlg_hit;
        }
        if (rt->key_left || rt->key_right) {
            rt->dr_reset_hover = (rt->dr_reset_hover == 0) ? 1 : 0;
        }
        int dlg_active = (dlg_hit >= 0) ? dlg_hit : rt->dr_reset_hover;

        if (rt->dr_dialog05.bgra && rt->dr_dialog05.w >= 800 && rt->dr_dialog05.h >= 156) {
            ai6_image_blit(&rt->screen, ox, oy + 344, &rt->dr_dialog05, 0, 0, 800, 96, 1, 255);
            ai6_image_blit(&rt->screen, ox + 272, oy + 352, &rt->dr_dialog05, 0, 96, 256, 20, 1, 255);
            int st_y = (dlg_active == 0) ? (rt->mouse_down ? 2 : 1) : 0;
            int st_n = (dlg_active == 1) ? (rt->mouse_down ? 2 : 1) : 0;
            ai6_image_blit(&rt->screen, ox + 300, oy + 412, &rt->dr_dialog05,
                           540, 96 + st_y * 20, 64, 20, 1, 255);
            ai6_image_blit(&rt->screen, ox + 408, oy + 412, &rt->dr_dialog05,
                           604, 96 + st_n * 20, 80, 20, 1, 255);
        } else {
            ai6_ui_draw_rect(&rt->screen, ox + 200, oy + 340, 400, 110, 20, 18, 30, 240);
            ai6_ui_draw_border(&rt->screen, ox + 200, oy + 340, 400, 110, 230, 100, 150, 230);
            draw_str_utf8(rt, ox + 250, oy + 356, 300, 18, "确定要重置所有角色的服装吗？", 255, 245, 250);
            draw_str_utf8(rt, ox + 312, oy + 412, 60, 18, "是", dlg_active == 0 ? 255 : 190, 240, 245);
            draw_str_utf8(rt, ox + 428, oy + 412, 60, 18, "否", dlg_active == 1 ? 255 : 190, 240, 245);
        }

        if ((rt->mouse_clicked && dlg_hit == 0) || (rt->key_enter && rt->dr_reset_hover == 0)) {
            if (rt->vm) {
                for (int c = 0; c < 9; c++) {
                    for (int s = 0; s < k_dresser_chars[c].slot_count; s++) {
                        rt->vm->words[c * 10 + s] = (uint16_t)s;
                    }
                }
                if (rt->vm->word_count < 90u) rt->vm->word_count = 90u;
                ai6_save_write_range(rt->save_dir, 0, rt->vm, 8, 0, 90);
            }
            ai6_audio_se_play(rt->audio, 0, "sys_01.wav", 0);
            rt->dr_reset_modal = 0;
            rt->mouse_clicked = 0;
            rt->key_enter = 0;
        } else if ((rt->mouse_clicked && dlg_hit == 1) || (rt->key_enter && rt->dr_reset_hover == 1) ||
                   rt->mouse_rclicked || rt->key_cancel) {
            ai6_audio_se_play(rt->audio, 0, "sys_03.wav", 0);
            rt->dr_reset_modal = 0;
            rt->mouse_clicked = 0;
            rt->mouse_rclicked = 0;
            rt->key_enter = 0;
            rt->key_cancel = 0;
        }
        return;
    }

    /* 5. Main CDrChar actions (single-tap works immediately on Android touch) */
    int chosen_btn = -1;
    if (rt->mouse_clicked && hover_id >= 0) {
        chosen_btn = hover_id;
    } else if (rt->key_enter && active_hover >= 0) {
        chosen_btn = active_hover;
    }

    if (chosen_btn >= 0 && chosen_btn <= 8) {
        int ch = k_drchar_btn_to_ch[chosen_btn];
        ai6_audio_se_play(rt->audio, 0, "sys_01.wav", 0);
        rt->mouse_clicked = 0;
        rt->key_enter = 0;
        ai6_vm_push_int(rt->vm, ch);
        rt->mode = AI6_MODE_RUNNING;
    } else if (chosen_btn == 256) {
        ai6_audio_se_play(rt->audio, 0, "sys_01.wav", 0);
        rt->dr_reset_modal = 1;
        rt->dr_reset_hover = 1;
        rt->mouse_clicked = 0;
        rt->key_enter = 0;
    } else if (chosen_btn == 257 || rt->mouse_rclicked || rt->key_cancel) {
        ai6_audio_se_play(rt->audio, 0, "sys_03.wav", 0);
        dr_free_textures(rt);
        rt->mouse_clicked = 0;
        rt->mouse_rclicked = 0;
        rt->key_enter = 0;
        rt->key_cancel = 0;
        ai6_vm_push_int(rt->vm, -1);
        rt->mode = AI6_MODE_RUNNING;
    }
}

static void dresser_wheel_pos(int k, int outfit_count, double radius, double rot_deg, int *out_x, int *out_y) {
    double deg = (double)k * (360.0 / (double)outfit_count) - 90.0 + rot_deg;
    double rad = deg * (3.14159265358979323846 / 180.0);
    *out_x = (int)(cos(rad) * radius + 482.0) - 52;
    *out_y = (int)(sin(rad) * radius + 296.0) - 52;
}

static void dresser_open_wheel_slot(Ai6Runtime *rt, int ch, int slot, int outfit_count) {
    rt->dr_all_mode = 0;
    rt->dr_sel_slot = slot;
    rt->dr_cursor_slot = slot;
    int cur = (int)rt->vm->words[ch * 10 + slot];
    if (cur < 0 || cur >= outfit_count) cur = 0;
    rt->dr_preview_outfit = cur;
    for (int j = 0; j < outfit_count; j++) {
        rt->dr_wheel_order[j] = (cur + j) % outfit_count;
    }
    rt->dr_wheel_anim = 1;
    rt->dr_wheel_anim_t = 0.0f;
    rt->dr_wheel_anim_dur = 0.20f;
    rt->dr_wheel_rot_from = 0.0f;
    ai6_audio_se_play(rt->audio, 0, "sys_01.wav", 0);
}

static void dresser_rotate_to_k(Ai6Runtime *rt, int ch, int slot_count, int outfit_count, int k) {
    if (k < 0 || k >= outfit_count) return;
    if (k == 0 && !rt->dr_all_mode) return;
    int chosen = rt->dr_wheel_order[k];
    if (chosen < 0 || chosen >= outfit_count) chosen = 0;
    rt->dr_preview_outfit = chosen;
    if (rt->dr_all_mode) {
        for (int s = 0; s < slot_count; s++) {
            rt->vm->words[ch * 10 + s] = (uint16_t)chosen;
        }
    } else if (rt->dr_sel_slot >= 0 && rt->dr_sel_slot < slot_count) {
        rt->vm->words[ch * 10 + rt->dr_sel_slot] = (uint16_t)chosen;
    }
    if (k > 0) {
        double step = 360.0 / (double)outfit_count;
        double delta = (double)k * step;
        if (delta > 180.0) delta -= 360.0;
        rt->dr_wheel_rot_from = (float)delta;
        rt->dr_wheel_anim = 3;
        rt->dr_wheel_anim_t = 0.0f;
        rt->dr_wheel_anim_dur = 0.20f;
        for (int j = 0; j < outfit_count; j++) {
            rt->dr_wheel_order[j] = (chosen + j) % outfit_count;
        }
    }
    ai6_audio_se_play(rt->audio, 0, "sys_02.wav", 0);
}

static void update_draw_dresser(Ai6Runtime *rt, float dt_sec) {
    int ch = rt->dresser_char;
    if (ch < 0 || ch >= 9) ch = 0;
    const Ai6DresserCharInfo *info = &k_dresser_chars[ch];
    int slot_count = info->slot_count;
    int outfit_count = info->outfit_count;

    if (!rt->is_biniku || !rt->dr_ui.bgra || !rt->dr_char_sheet.bgra ||
        rt->dr_ui.w < 676 || rt->dr_ui.h < 708) {
        update_draw_simple_extra(rt, "换装模式 (DRESSER)", 0);
        return;
    }

    if (rt->dr_wheel_anim != 0) {
        float dur = (rt->dr_wheel_anim_dur > 0.01f) ? rt->dr_wheel_anim_dur : 0.20f;
        rt->dr_wheel_anim_t += dt_sec / dur;
        if (rt->dr_wheel_anim_t >= 1.0f) {
            rt->dr_wheel_anim_t = 1.0f;
            rt->dr_wheel_anim = 0;
        }
        rt->frame_dirty = 1;
    }

    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 800) / 2;
    int oy = (H - 600) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;

    /* Hit-test wheel icons FIRST when wheel is open (k=0 on top at 12 o'clock) */
    int hover_id = -1;
    if (rt->dr_sel_slot != -1) {
        for (int k = 0; k < outfit_count; k++) {
            int wx, wy;
            dresser_wheel_pos(k, outfit_count, 158.0, 0.0, &wx, &wy);
            if (pt_in(mx, my, wx, wy, 104, 104)) {
                hover_id = 256 + k;
                break;
            }
        }
    }
    if (hover_id < 0 && rt->dr_8_area.count > 0) {
        int32_t aid = -1;
        if (ai6_area_hit(&rt->dr_8_area, mx, my, &aid) >= 0) {
            /* Ignore dummy id=7 and unused slots >= slot_count */
            if (!(aid >= slot_count && aid < 256)) {
                hover_id = aid;
            }
        }
    }
    if (hover_id < 0) {
        /* Fallback / touch-friendly coverage for left slot bar tail & right buttons */
        for (int s = 0; s < slot_count; s++) {
            if (pt_in(mx, my, 6, 14 + s * 82, 224, 80)) { hover_id = s; break; }
        }
        if (hover_id < 0 && mx >= 588 && mx < 800) {
            if (my >= 472 && my < 500) hover_id = 512;
            else if (my >= 502 && my < 530) hover_id = 513;
            else if (my >= 532 && my < 560) hover_id = 514;
            else if (my >= 572 && my < 600) hover_id = 515;
        }
    }

    if (rt->mouse_moved || rt->mouse_clicked) {
        rt->dr_hover = hover_id;
        if (hover_id >= 0 && hover_id < slot_count) {
            rt->dr_cursor_slot = hover_id;
        }
    }

    /* Hover preview when wheel is closed */
    if (rt->dr_sel_slot == -1) {
        if (hover_id >= 0 && hover_id < slot_count) {
            rt->dr_preview_outfit = (int)rt->vm->words[ch * 10 + hover_id];
        } else if (rt->mouse_moved) {
            rt->dr_preview_outfit = (int)rt->vm->words[ch * 10 + 0];
        }
    }

    /* Keyboard / D-pad navigation */
    if (rt->dr_sel_slot == -1) {
        if (rt->key_up && slot_count > 0) {
            rt->dr_cursor_slot = (rt->dr_cursor_slot + slot_count - 1) % slot_count;
            rt->dr_hover = rt->dr_cursor_slot;
            rt->dr_preview_outfit = (int)rt->vm->words[ch * 10 + rt->dr_cursor_slot];
        } else if (rt->key_down && slot_count > 0) {
            rt->dr_cursor_slot = (rt->dr_cursor_slot + 1) % slot_count;
            rt->dr_hover = rt->dr_cursor_slot;
            rt->dr_preview_outfit = (int)rt->vm->words[ch * 10 + rt->dr_cursor_slot];
        }
    } else if (outfit_count > 1) {
        if (rt->wheel_delta < 0 || rt->key_right) {
            dresser_rotate_to_k(rt, ch, slot_count, outfit_count, 1);
        } else if (rt->wheel_delta > 0 || rt->key_left) {
            dresser_rotate_to_k(rt, ch, slot_count, outfit_count, outfit_count - 1);
        }
    }

    int active_hover = (hover_id >= 0) ? hover_id : rt->dr_hover;
    int prev = rt->dr_preview_outfit;
    if (prev < 0 || prev >= outfit_count) prev = 0;

    /* 1. layers[0] (kigae.rmt) already composited without dim; draw full-body preview at (ox+366, oy+0) */
    ai6_image_blit(&rt->screen, ox + 366, oy + 0, &rt->dr_char_sheet,
                   prev * 228, 0, 228, 600, 1, 255);

    /* 2. Left outfit slots (0 .. slot_count-1) */
    for (int s = 0; s < slot_count; s++) {
        int dy = oy + 14 + s * 82;
        int cur = (int)rt->vm->words[ch * 10 + s];
        if (cur < 0 || cur >= outfit_count) cur = 0;
        ai6_image_blit(&rt->screen, ox + 6, dy, &rt->dr_ui, 348, 240, 224, 80, 1, 255);
        ai6_image_blit(&rt->screen, ox + 6, dy, &rt->dr_char_sheet, s * 80, 600, 80, 80, 1, 255);
        ai6_image_blit(&rt->screen, ox + 98, dy, &rt->dr_char_sheet, cur * 80, 600, 80, 80, 1, 255);
        int frame_sy = (rt->dr_all_mode || rt->dr_sel_slot == s) ? 160
                     : ((!rt->dr_all_mode && active_hover == s) ? 80 : 0);
        ai6_image_blit(&rt->screen, ox + 6, dy, &rt->dr_ui, 348, frame_sy, 224, 80, 1, 255);
    }

    /* 3. Right-bottom 4 buttons (dx = ox+588, 212x24) */
    int st_all = rt->dr_all_mode ? 2 : (active_hover == 512 ? 1 : 0);
    ai6_image_blit(&rt->screen, ox + 588, oy + 474, &rt->dr_ui,
                   0, 348 + st_all * 24, 212, 24, 1, 255);

    int r_idx = info->reset_idx / 3;
    int c_idx = info->reset_idx % 3;
    int st_rst = (active_hover == 513) ? (rt->mouse_down ? 2 : 1) : 0;
    ai6_image_blit(&rt->screen, ox + 588, oy + 504, &rt->dr_ui,
                   c_idx * 212, 420 + (r_idx * 3 + st_rst) * 24, 212, 24, 1, 255);

    int st_ok = (active_hover == 514) ? (rt->mouse_down ? 2 : 1) : 0;
    ai6_image_blit(&rt->screen, ox + 588, oy + 534, &rt->dr_ui,
                   0, 636 + st_ok * 24, 212, 24, 1, 255);

    int sx_back = (rt->dr_sel_slot == -1) ? 212 : 424;
    int st_back = (active_hover == 515) ? (rt->mouse_down ? 2 : 1) : 0;
    ai6_image_blit(&rt->screen, ox + 588, oy + 576, &rt->dr_ui,
                   sx_back, 348 + st_back * 24, 212, 24, 1, 255);

    /* 4. Circular wheel (drawn when sel_slot != -1 or animating close) */
    if (rt->dr_sel_slot != -1 || rt->dr_wheel_anim == 2) {
        float t = rt->dr_wheel_anim_t;
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;
        float e = 1.0f - (1.0f - t) * (1.0f - t);

        double radius = 158.0;
        double rot_off = 0.0;
        uint8_t ring_alpha = 255;
        if (rt->dr_wheel_anim == 1) {
            radius = 158.0 * (double)e;
            ring_alpha = (uint8_t)(e * 255.0f);
        } else if (rt->dr_wheel_anim == 2) {
            radius = 158.0 * (double)(1.0f - e);
            ring_alpha = (uint8_t)((1.0f - e) * 255.0f);
        } else if (rt->dr_wheel_anim == 3) {
            rot_off = (double)rt->dr_wheel_rot_from * (double)(1.0f - e);
        }

        ai6_image_blit(&rt->screen, ox + 308, oy + 124, &rt->dr_ui, 0, 0, 348, 348, 1, ring_alpha);
        for (int k = outfit_count - 1; k >= 0; k--) {
            int o = rt->dr_wheel_order[k];
            if (o < 0 || o >= outfit_count) o = 0;
            int wx, wy;
            dresser_wheel_pos(k, outfit_count, radius, rot_off, &wx, &wy);
            ai6_image_blit(&rt->screen, ox + wx + 12, oy + wy + 12, &rt->dr_char_sheet,
                           o * 80, 680, 80, 80, 1, ring_alpha);
            int f_sy = (k == 0) ? 208 : ((active_hover == 256 + k) ? 104 : 0);
            ai6_image_blit(&rt->screen, ox + wx, oy + wy, &rt->dr_ui,
                           572, f_sy, 104, 104, 1, ring_alpha);
        }
    }

    /* 5. Click / keyboard actions */
    if (rt->mouse_clicked) {
        rt->mouse_clicked = 0;
        if (hover_id >= 0 && hover_id < slot_count) {
            dresser_open_wheel_slot(rt, ch, hover_id, outfit_count);
        } else if (rt->dr_sel_slot != -1 && hover_id >= 256 && hover_id < 256 + outfit_count) {
            dresser_rotate_to_k(rt, ch, slot_count, outfit_count, hover_id - 256);
        } else if (hover_id == 512) {
            if (!rt->dr_all_mode) {
                rt->dr_all_mode = 1;
                rt->dr_sel_slot = 10;
                rt->dr_preview_outfit = 0;
                for (int j = 0; j < outfit_count; j++) rt->dr_wheel_order[j] = j;
                rt->dr_wheel_anim = 1;
                rt->dr_wheel_anim_t = 0.0f;
                rt->dr_wheel_anim_dur = 0.20f;
                rt->dr_wheel_rot_from = 0.0f;
                ai6_audio_se_play(rt->audio, 0, "sys_01.wav", 0);
            } else {
                rt->dr_all_mode = 0;
                rt->dr_sel_slot = -1;
                rt->dr_wheel_anim = 2;
                rt->dr_wheel_anim_t = 0.0f;
                rt->dr_wheel_anim_dur = 0.20f;
                rt->dr_preview_outfit = (int)rt->vm->words[ch * 10 + 0];
                ai6_audio_se_play(rt->audio, 0, "sys_03.wav", 0);
            }
        } else if (hover_id == 513) {
            if (rt->dr_sel_slot != -1) {
                rt->dr_wheel_anim = 2;
                rt->dr_wheel_anim_t = 0.0f;
                rt->dr_wheel_anim_dur = 0.20f;
                ai6_audio_se_play(rt->audio, 0, "sys_03.wav", 0);
            } else {
                ai6_audio_se_play(rt->audio, 0, "sys_01.wav", 0);
            }
            rt->dr_all_mode = 0;
            rt->dr_sel_slot = -1;
            for (int s = 0; s < slot_count; s++) {
                rt->vm->words[ch * 10 + s] = (uint16_t)s;
            }
            rt->dr_preview_outfit = 0;
        } else if (hover_id == 514) {
            ai6_audio_se_play(rt->audio, 0, "sys_01.wav", 0);
            rt->dr_sel_slot = -1;
            rt->dr_all_mode = 0;
            rt->dr_wheel_anim = 0;
            rt->mode = AI6_MODE_RUNNING;
        } else if (hover_id == 515) {
            if (rt->dr_sel_slot != -1) {
                rt->dr_sel_slot = -1;
                rt->dr_all_mode = 0;
                rt->dr_wheel_anim = 2;
                rt->dr_wheel_anim_t = 0.0f;
                rt->dr_wheel_anim_dur = 0.20f;
                rt->dr_preview_outfit = (int)rt->vm->words[ch * 10 + 0];
                ai6_audio_se_play(rt->audio, 0, "sys_03.wav", 0);
            } else {
                for (int s = 0; s < slot_count; s++) {
                    rt->vm->words[ch * 10 + s] = rt->dr_backup_words[s];
                }
                ai6_audio_se_play(rt->audio, 0, "sys_03.wav", 0);
                rt->dr_wheel_anim = 0;
                rt->mode = AI6_MODE_RUNNING;
            }
        }
    } else if (rt->key_enter) {
        rt->key_enter = 0;
        if (rt->dr_sel_slot == -1) {
            int s = rt->dr_cursor_slot;
            if (s < 0 || s >= slot_count) s = 0;
            dresser_open_wheel_slot(rt, ch, s, outfit_count);
        } else {
            ai6_audio_se_play(rt->audio, 0, "sys_01.wav", 0);
            rt->dr_sel_slot = -1;
            rt->dr_all_mode = 0;
            rt->dr_wheel_anim = 0;
            rt->mode = AI6_MODE_RUNNING;
        }
    } else if (rt->mouse_rclicked || rt->key_cancel) {
        rt->mouse_rclicked = 0;
        rt->key_cancel = 0;
        if (rt->dr_sel_slot != -1) {
            rt->dr_sel_slot = -1;
            rt->dr_all_mode = 0;
            rt->dr_wheel_anim = 2;
            rt->dr_wheel_anim_t = 0.0f;
            rt->dr_wheel_anim_dur = 0.20f;
            rt->dr_preview_outfit = (int)rt->vm->words[ch * 10 + 0];
            ai6_audio_se_play(rt->audio, 0, "sys_03.wav", 0);
        } else {
            for (int s = 0; s < slot_count; s++) {
                rt->vm->words[ch * 10 + s] = rt->dr_backup_words[s];
            }
            ai6_audio_se_play(rt->audio, 0, "sys_03.wav", 0);
            rt->dr_wheel_anim = 0;
            rt->mode = AI6_MODE_RUNNING;
        }
    }
}

static void update_draw_option(Ai6Runtime *rt) {
    /* biniku_gaiden SC 31 sub 38 COption first-boot notice button (etc.rmt + etc_p.rmt 152x72 + option.area) */
    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 800) / 2;
    int oy = (H - 600) / 2;
    int mx = rt->mouse_x - ox;
    int my = rt->mouse_y - oy;

    int hit = -1;
    if (rt->option_area.count > 0) {
        ai6_area_hit(&rt->option_area, mx, my, &hit);
    }
    if (hit < 0 && pt_in(mx, my, 310, 538, 180, 44)) {
        hit = 0;
    }
    int st = (hit == 0) ? (rt->mouse_down ? 2 : 1) : 0;
    if (rt->option_parts.bgra && rt->option_parts.w >= 152 && rt->option_parts.h >= 72) {
        ai6_image_blit(&rt->screen, ox + 324, oy + 548, &rt->option_parts, 0, st * 24, 152, 24, 1, 255);
    } else {
        ai6_ui_draw_rect(&rt->screen, ox + 324, oy + 548, 152, 24,
                         hit == 0 ? 195 : 48, hit == 0 ? 60 : 40, hit == 0 ? 110 : 64, 230);
        draw_str_utf8(rt, ox + 372, oy + 551, 80, 16, "OK", 255, 255, 255);
    }

    if ((rt->mouse_clicked && hit == 0) || rt->key_enter || rt->mouse_rclicked || rt->key_cancel) {
        rt->mouse_clicked = 0;
        rt->mouse_rclicked = 0;
        rt->key_enter = 0;
        rt->key_cancel = 0;
        ai6_image_free(&rt->option_parts);
        rt->mode = AI6_MODE_RUNNING;
    }
}

static int is_static_idle_mode(Ai6ModalMode m) {
    switch (m) {
    case AI6_MODE_TITLE:
    case AI6_MODE_CHOICE:
    case AI6_MODE_AREA_SELECT:
    case AI6_MODE_3DMAP:
    case AI6_MODE_SAVE_LOAD:
    case AI6_MODE_BACKLOG:
    case AI6_MODE_CONFIG:
    case AI6_MODE_CG_GALLERY:
    case AI6_MODE_NG_GALLERY:
    case AI6_MODE_BGM_MODE:
    case AI6_MODE_MOVIE_VIEW:
    case AI6_MODE_SCENE_MODE:
    case AI6_MODE_DRESSER_CHAR:
    case AI6_MODE_DRESSER:
    case AI6_MODE_OPTION:
    case AI6_MODE_KAWA2_NAWATUNA:
    case AI6_MODE_CONFIRM_EXIT:
        return 1;
    default:
        return 0;
    }
}

static int ui_has_any_input(const Ai6Runtime *rt) {
    return rt->mouse_moved || rt->mouse_clicked || rt->mouse_rclicked ||
           rt->wheel_delta != 0 || rt->mouse_down != rt->ui_last_mouse_down ||
           rt->ui_cfg_drag_id >= 0 || rt->ui_backlog_drag ||
           rt->key_enter || rt->key_cancel || rt->key_ctrl ||
           rt->key_up || rt->key_down || rt->key_left || rt->key_right;
}

static int can_idle_skip_static_mode(Ai6Runtime *rt, int map3d_was_moving, int had_input) {
    if (!is_static_idle_mode(rt->mode)) return 0;
    if (had_input || rt->frame_dirty || rt->ui_last_mode != (int)rt->mode) return 0;
    if (rt->char_dirty && rt->char_visible && rt->char_base.bgra) return 0;
    if (rt->status_timer > 0.0f || rt->shake_frames > 0 || rt->movie.active) return 0;

    switch (rt->mode) {
    case AI6_MODE_3DMAP:
        if (map3d_was_moving || rt->map3d.moving) return 0;
        break;
    case AI6_MODE_CHOICE: {
        size_t total_cps = 0;
        resolve_cur_text_info(rt, NULL, &total_cps);
        int blink_on = 0;
        if (rt->msg_visible && !rt->msg_hide_ui && rt->cur_text[0]) {
            if ((size_t)rt->text_reveal_chars < total_cps) return 0;
            blink_on = (int)((rt->tick_ms / 380u) & 1u);
        }
        int auto_skip = (rt->auto_mode ? 1 : 0) | (rt->skip_mode ? 2 : 0);
        if (blink_on != rt->ui_last_blink_on ||
            rt->msg_hide_ui != rt->ui_last_msg_hide ||
            auto_skip != rt->ui_last_auto_skip) {
            return 0;
        }
        break;
    }
    case AI6_MODE_SAVE_LOAD:
        if (!rt->sl_cache_valid) return 0;
        break;
    case AI6_MODE_CG_GALLERY:
        if (rt->debris_cg_end_playing) return 0;
        if (rt->gallery_img.bgra && rt->gallery_img.h > rt->screen.h &&
            rt->gallery_scroll_y < (float)(rt->gallery_img.h - rt->screen.h)) {
            return 0;
        }
        break;
    case AI6_MODE_SCENE_MODE:
        if (rt->debris_sc_anim_idx >= 0) return 0;
        break;
    case AI6_MODE_DRESSER:
        if (rt->dr_wheel_anim != 0) return 0;
        break;
    default:
        break;
    }
    return 1;
}

void ai6_ui_update_and_draw(Ai6Runtime *rt, float dt_sec) {
    if (!rt || !rt->screen.bgra) return;

    /* Handle AI6_MODE_WAIT_CLICK input & immediate VM advance BEFORE compositing so tapping
     * to advance dialogue renders the next line on the SAME frame (zero 1-frame stale lag),
     * and truly idle frames skip full-screen CPU recomposition + GPU texture upload. */
    if (rt->mode == AI6_MODE_WAIT_CLICK) {
        Ai6Encoding text_enc = rt->encoding;
        size_t total_cps = 0;
        if (rt->msg_visible && !rt->msg_hide_ui && rt->cur_text[0]) {
            advance_text_reveal(rt, dt_sec, &text_enc, &total_cps);
        } else {
            resolve_cur_text_info(rt, &text_enc, &total_cps);
        }

        if (handle_message_toolbar_click(rt)) {
            rt->frame_dirty = 1;
        } else if (rt->mouse_rclicked || rt->key_cancel) {
            rt->mouse_rclicked = 0;
            rt->key_cancel = 0;
            rt->msg_hide_ui = !rt->msg_hide_ui;
            rt->frame_dirty = 1;
        } else if (rt->wheel_delta > 0) {
            ai6_runtime_open_backlog(rt);
            rt->frame_dirty = 1;
        } else {
            int text_done = ((size_t)rt->text_reveal_chars >= total_cps);
            int advance_line = 0;
            if (rt->auto_mode && text_done && !ai6_audio_voice_playing(rt->audio)) {
                rt->auto_timer += dt_sec;
                float auto_delay = 2.2f - ((float)rt->auto_speed * 0.0185f);
                if (auto_delay < 0.35f) auto_delay = 0.35f;
                if (rt->auto_timer >= auto_delay) advance_line = 1;
            }
            if (rt->skip_mode || rt->key_ctrl) {
                advance_line = 1;
            } else if (rt->mouse_clicked || rt->key_enter) {
                rt->mouse_clicked = 0;
                rt->key_enter = 0;
                if (rt->msg_hide_ui) {
                    rt->msg_hide_ui = 0;
                    rt->frame_dirty = 1;
                } else if (!text_done) {
                    rt->text_reveal_chars = (float)total_cps;
                    rt->frame_dirty = 1;
                } else {
                    advance_line = 1;
                }
            }
            if (advance_line) {
                rt->cur_speaker[0] = 0;
                rt->cur_text[0] = 0;
                rt->cur_text_len = 0;
                rt->mode = AI6_MODE_RUNNING;
                rt->frame_dirty = 1;
                ai6_runtime_step_vm(rt);
                if (rt->mode == AI6_MODE_WAIT_CLICK && rt->msg_visible && !rt->msg_hide_ui && rt->cur_text[0]) {
                    advance_text_reveal(rt, dt_sec, &text_enc, &total_cps);
                }
            }
        }

        if (rt->mode == AI6_MODE_WAIT_CLICK) {
            size_t cur_drawn = (size_t)rt->text_reveal_chars;
            if (cur_drawn > total_cps) cur_drawn = total_cps;
            int blink_on = (cur_drawn >= total_cps && rt->msg_visible && !rt->msg_hide_ui && rt->cur_text[0])
                ? (int)((rt->tick_ms / 380u) & 1u) : 0;
            int auto_skip = (rt->auto_mode ? 1 : 0) | (rt->skip_mode ? 2 : 0);
            int char_needs_draw = (rt->char_dirty && rt->char_visible && rt->char_base.bgra);
            int need_draw = (rt->frame_dirty || char_needs_draw ||
                             rt->ui_last_mode != (int)AI6_MODE_WAIT_CLICK ||
                             rt->ui_last_drawn_chars != cur_drawn ||
                             rt->ui_last_blink_on != blink_on ||
                             rt->ui_last_msg_hide != rt->msg_hide_ui ||
                             rt->ui_last_auto_skip != auto_skip ||
                             rt->mouse_down != rt->ui_last_mouse_down ||
                             rt->status_timer > 0.0f ||
                             rt->mouse_moved || rt->shake_frames > 0);
            if (!need_draw) {
                return;
            }
            composite_base_scene(rt);
            draw_message_box_rendered(rt, text_enc, total_cps);
            if (rt->status_timer > 0.0f) {
                rt->status_timer -= dt_sec;
                if (rt->status_timer <= 0.0f) {
                    rt->status_timer = 0.0f;
                } else if (rt->status_msg[0]) {
                    int W = rt->screen.w;
                    int tw = 340;
                    if (tw > W - 32) tw = W - 32;
                    int th = 34;
                    int tx = (W - tw) / 2;
                    int ty = 56;
                    ai6_ui_draw_rect(&rt->screen, tx, ty, tw, th, 10, 24, 34, 224);
                    ai6_ui_draw_border(&rt->screen, tx, ty, tw, th, 70, 205, 235, 220);
                    draw_str_utf8(rt, tx + 14, ty + 7, tw - 28, 16, rt->status_msg, 245, 252, 255);
                }
            }
            rt->frame_dirty = 0;
            rt->screen_dirty = 1;
            rt->ui_last_mode = (int)AI6_MODE_WAIT_CLICK;
            rt->ui_last_drawn_chars = cur_drawn;
            rt->ui_last_blink_on = blink_on;
            rt->ui_last_msg_hide = rt->msg_hide_ui;
            rt->ui_last_auto_skip = auto_skip;
            rt->ui_last_mouse_down = rt->mouse_down;
            return;
        }
    }

    /* Advance 3D mansion camera interpolation BEFORE compositing so the rendered pose is
     * current-frame (not 1 frame behind), and record map3d_was_moving so the final settled
     * frame is never skipped. */
    int map3d_was_moving = 0;
    if (rt->mode == AI6_MODE_3DMAP && rt->map3d.loaded && rt->map3d.moving) {
        map3d_was_moving = 1;
        ai6_3dmap_step_anim(&rt->map3d, dt_sec);
    }

    /* Idle skip for AI6_MODE_MOVIE_WAIT on vblanks without a new decoded movie frame */
    if (rt->mode == AI6_MODE_MOVIE_WAIT &&
        !rt->frame_dirty && !(rt->char_dirty && rt->char_visible && rt->char_base.bgra) &&
        rt->ui_last_mode == (int)AI6_MODE_MOVIE_WAIT &&
        rt->status_timer <= 0.0f && rt->shake_frames == 0) {
        return;
    }

    /* Conservative idle-redraw skip for static UI modes when nothing changed */
    int had_input = ui_has_any_input(rt);
    if (can_idle_skip_static_mode(rt, map3d_was_moving, had_input)) {
        return;
    }

    composite_base_scene(rt);

    Ai6ModalMode drawn_mode = rt->mode;
    int W = rt->screen.w, H = rt->screen.h;
    switch (rt->mode) {
    case AI6_MODE_MOVIE_WAIT:   break;
    case AI6_MODE_TITLE:
        update_draw_title(rt);
        if (rt->mode != AI6_MODE_TITLE && rt->mode != AI6_MODE_SAVE_LOAD) {
            rt->sl_from_title = 0;
        }
        break;
    case AI6_MODE_CHOICE:
        draw_message_box(rt, dt_sec);
        if (!handle_message_toolbar_click(rt)) update_draw_choice(rt);
        break;
    case AI6_MODE_AREA_SELECT:  update_draw_area_select(rt); break;
    case AI6_MODE_3DMAP:        update_draw_3dmap(rt, dt_sec); break;
    case AI6_MODE_SAVE_LOAD:    update_draw_save_load(rt); break;
    case AI6_MODE_BACKLOG:      update_draw_backlog(rt); break;
    case AI6_MODE_CONFIG:       update_draw_config(rt); break;
    case AI6_MODE_CG_GALLERY:   update_draw_cg_gallery(rt, dt_sec); break;
    case AI6_MODE_BGM_MODE:     update_draw_bgm_mode(rt); break;
    case AI6_MODE_MOVIE_VIEW:   update_draw_movie_view(rt, dt_sec); break;
    case AI6_MODE_NG_GALLERY:   update_draw_ng_gallery(rt); break;
    case AI6_MODE_SCENE_MODE:   update_draw_scene_mode(rt, dt_sec); break;
    case AI6_MODE_DRESSER_CHAR: update_draw_dresser_char(rt); break;
    case AI6_MODE_DRESSER:      update_draw_dresser(rt, dt_sec); break;
    case AI6_MODE_OPTION:       update_draw_option(rt); break;
    case AI6_MODE_KAWA2_NAWATUNA: update_draw_kawa2_nawatuna(rt); break;
    case AI6_MODE_CREDITS: {
        rt->credits_scroll += dt_sec * 40.0f;
        const char *skip_hint = rt->is_biniku ? "Staff Roll — 点击跳过" : "点击继续";
        int hint_w = rt->is_biniku ? 240 : 120;
        draw_str_utf8(rt, (W - hint_w) / 2, H - 56, hint_w + 20, 18, skip_hint, 240, 235, 245);
        int skipped = (rt->mouse_clicked || rt->mouse_rclicked || rt->key_enter || rt->key_cancel);
        if (skipped || rt->credits_scroll > 400.0f) {
            rt->mouse_clicked = 0;
            rt->mouse_rclicked = 0;
            rt->key_enter = 0;
            rt->key_cancel = 0;
            if (rt->extra_ret_mode != 0) {
                finish_extra_mode(rt);
            } else {
                /* AI6WIN.exe 0x476910..0x476e09: push 0 on natural completion, 1 on user skip */
                ai6_vm_push_int(rt->vm, skipped ? 1 : 0);
                rt->mode = AI6_MODE_RUNNING;
            }
        }
        break;
    }
    case AI6_MODE_CONFIRM_EXIT:
        ai6_ui_update_draw_confirm_native(rt);
        break;
    default:
        draw_message_box(rt, dt_sec);
        break;
    }

    if (rt->status_timer > 0.0f) {
        rt->status_timer -= dt_sec;
        if (rt->status_timer <= 0.0f) {
            rt->status_timer = 0.0f;
        } else if (rt->status_msg[0]) {
            int tw = 340;
            if (tw > W - 32) tw = W - 32;
            int th = 34;
            int tx = (W - tw) / 2;
            int ty = (rt->mode == AI6_MODE_SAVE_LOAD) ? 92 : 56;
            ai6_ui_draw_rect(&rt->screen, tx, ty, tw, th, 10, 24, 34, 224);
            ai6_ui_draw_border(&rt->screen, tx, ty, tw, th, 70, 205, 235, 220);
            draw_str_utf8(rt, tx + 14, ty + 7, tw - 28, 16, rt->status_msg, 245, 252, 255);
        }
    }
    if (drawn_mode == AI6_MODE_CHOICE && rt->mode == AI6_MODE_CHOICE) {
        size_t total_cps = 0;
        resolve_cur_text_info(rt, NULL, &total_cps);
        int blink_on = ((size_t)rt->text_reveal_chars >= total_cps &&
                        rt->msg_visible && !rt->msg_hide_ui && rt->cur_text[0])
            ? (int)((rt->tick_ms / 380u) & 1u) : 0;
        rt->ui_last_blink_on  = blink_on;
        rt->ui_last_msg_hide  = rt->msg_hide_ui;
        rt->ui_last_auto_skip = (rt->auto_mode ? 1 : 0) | (rt->skip_mode ? 2 : 0);
    }
    rt->screen_dirty = 1;
    if (rt->mode != drawn_mode) {
        /* Mode transitioned during update_draw_*; force immediate redraw of the new mode */
        rt->frame_dirty = 1;
        rt->ui_last_mode = -1;
    } else if (had_input) {
        /* Allow 1 settle frame so post-draw input mutations (page switch, sliders, hover) appear */
        rt->frame_dirty = 1;
        rt->ui_last_mode = (int)drawn_mode;
    } else {
        rt->frame_dirty = 0;
        rt->ui_last_mode = (int)drawn_mode;
    }
    rt->ui_last_mouse_down = rt->mouse_down;
}
