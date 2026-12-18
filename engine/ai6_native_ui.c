#include "ai6_runtime.h"
#include "ai6_save.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

static int nui_is_overlay(Ai6ModalMode m) {
    return m == AI6_MODE_SAVE_LOAD || m == AI6_MODE_BACKLOG ||
           m == AI6_MODE_CONFIG || m == AI6_MODE_CONFIRM_EXIT;
}

static Ai6ModalMode nui_safe_restore(const Ai6Runtime *rt) {
    if (!rt) return AI6_MODE_RUNNING;
    return nui_is_overlay(rt->prev_mode) ? AI6_MODE_RUNNING : rt->prev_mode;
}

static int nui_pt_in(int px, int py, int x, int y, int w, int h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}

static void nui_draw_utf8(Ai6Runtime *rt, int x, int y, int max_w, int px_sz,
                          const char *s, uint8_t r, uint8_t g, uint8_t b) {
    if (!rt || !rt->font || !s || !s[0] || max_w <= 0) return;
    ai6_font_set_size(rt->font, px_sz);
    ai6_font_draw_text(rt->font, &rt->screen, x, y, max_w, px_sz + 6, s, AI6_ENC_UTF8, r, g, b, 1);
}

static int nui_try_load_img(Ai6Runtime *rt, Ai6Image *dst, const char *const *cands, int n) {
    if (!rt || !dst || dst->bgra) return dst && dst->bgra ? 1 : 0;
    for (int i = 0; i < n; i++) {
        if (cands[i] && ai6_runtime_load_image(rt, cands[i], dst) == 0 && dst->bgra) {
            return 1;
        }
    }
    return 0;
}

static void nui_try_load_area(Ai6Runtime *rt, Ai6Area *dst, const char *name) {
    if (!rt || !dst || dst->count > 0 || !name || !name[0]) return;
    uint8_t *raw = NULL;
    size_t sz = 0;
    if (ai6_runtime_read_data(rt, name, &raw, &sz) == 0) {
        ai6_area_free(dst);
        ai6_area_parse(raw, sz, dst);
        free(raw);
    }
}

/* Fast nearest/box-filtered BGRA image scaling for Save/Load thumbnails */
static void nui_blit_scaled_opaque(Ai6Image *dst, int dx, int dy, int dw, int dh, const Ai6Image *src) {
    if (!dst || !dst->bgra || !src || !src->bgra || dw <= 0 || dh <= 0 || src->w <= 0 || src->h <= 0) return;
    for (int y = 0; y < dh; y++) {
        int py = dy + y;
        if (py < 0 || py >= dst->h) continue;
        int sy = (int)(((int64_t)y * src->h) / dh);
        if (sy >= src->h) sy = src->h - 1;
        const uint8_t *srow = src->bgra + (size_t)sy * (size_t)src->w * 4u;
        uint8_t *drow = dst->bgra + (size_t)py * (size_t)dst->w * 4u;
        for (int x = 0; x < dw; x++) {
            int px = dx + x;
            if (px < 0 || px >= dst->w) continue;
            int sx = (int)(((int64_t)x * src->w) / dw);
            if (sx >= src->w) sx = src->w - 1;
            const uint8_t *sp = srow + (size_t)sx * 4u;
            uint8_t *dp = drow + (size_t)px * 4u;
            dp[0] = sp[0];
            dp[1] = sp[1];
            dp[2] = sp[2];
            dp[3] = 255;
        }
    }
}

/* Safe clipped blit wrapper */
static void nui_blit(Ai6Image *dst, int dx, int dy, const Ai6Image *src,
                     int sx, int sy, int sw, int sh, int alpha_blend) {
    if (!dst || !dst->bgra || !src || !src->bgra || sw <= 0 || sh <= 0) return;
    if (sx < 0) { dx -= sx; sw += sx; sx = 0; }
    if (sy < 0) { dy -= sy; sh += sy; sy = 0; }
    if (sx + sw > src->w) sw = src->w - sx;
    if (sy + sh > src->h) sh = src->h - sy;
    if (sw <= 0 || sh <= 0) return;
    ai6_image_blit(dst, dx, dy, src, sx, sy, sw, sh, alpha_blend, 255);
}

/* ---- Lazy Native Skin Loader & Cleanup ---- */

static void nui_ensure_skin(Ai6Runtime *rt) {
    if (!rt || rt->ui_skin_probed) return;
    rt->ui_skin_probed = 1;

    int prefer_blue = (rt->profile == AI6_PROFILE_GATENKEI ||
                       rt->profile == AI6_PROFILE_MARO1 ||
                       rt->profile == AI6_PROFILE_MARO2 ||
                       rt->profile == AI6_PROFILE_MARO3);
    int prefer_akb = (prefer_blue || rt->profile == AI6_PROFILE_DEBRIS || rt->profile == AI6_PROFILE_OTTO);

    if (rt->profile == AI6_PROFILE_OTTO) {
        static const char *k_tag[] = { "tag.akb", "tag_p.akb", "tag_p_b.akb", "tag.rmt" };
        nui_try_load_img(rt, &rt->ui_tag, k_tag, 4);
    } else if (prefer_blue) {
        static const char *k_tag[] = { "tag_p_b.akb", "tag_p.akb", "tag.akb", "tag.rmt" };
        nui_try_load_img(rt, &rt->ui_tag, k_tag, 4);
    } else if (prefer_akb) {
        static const char *k_tag[] = { "tag_p.akb", "tag_p_b.akb", "tag.akb", "tag.rmt" };
        nui_try_load_img(rt, &rt->ui_tag, k_tag, 4);
    } else {
        static const char *k_tag[] = { "tag.rmt", "tag_p.akb", "tag_p_b.akb", "tag.akb" };
        nui_try_load_img(rt, &rt->ui_tag, k_tag, 4);
    }

    if (prefer_blue) {
        static const char *k_sm[]  = { "s-menu_b.akb", "s-menu.akb" };
        static const char *k_sl[]  = { "saveload_p_b.akb", "saveload_p.akb", "saveload_p.rmt" };
        static const char *k_cfg[] = { "config_p_b.akb", "config_p.akb", "config_p.rmt" };
        static const char *k_bl[]  = { "backlog_p_b.akb", "backlog_p.akb", "backlog_p.rmt" };
        static const char *k_d3[]  = { "dialog03_b.akb", "Dialog03.akb", "dialog03.akb", "dialog03.rmt" };
        static const char *k_d4[]  = { "dialog04_b.akb", "Dialog04.akb", "dialog04.akb", "dialog04.rmt" };
        nui_try_load_img(rt, &rt->ui_smenu,     k_sm,  2);
        nui_try_load_img(rt, &rt->ui_saveload,  k_sl,  3);
        nui_try_load_img(rt, &rt->ui_config,    k_cfg, 3);
        nui_try_load_img(rt, &rt->ui_backlog,   k_bl,  3);
        nui_try_load_img(rt, &rt->ui_dlg_title, k_d3,  4);
        nui_try_load_img(rt, &rt->ui_dlg_exit,  k_d4,  4);
    } else if (prefer_akb) {
        static const char *k_sm[]  = { "s-menu.akb", "s-menu_b.akb" };
        static const char *k_sl[]  = { "saveload_p.akb", "saveload_p_b.akb", "saveload_p.rmt" };
        static const char *k_cfg[] = { "config_p.akb", "config_p_b.akb", "config_p.rmt" };
        static const char *k_bl[]  = { "backlog_p.akb", "backlog_p_b.akb", "backlog_p.rmt" };
        static const char *k_d3[]  = { "Dialog03.akb", "dialog03.akb", "dialog03_b.akb", "dialog03.rmt" };
        static const char *k_d4[]  = { "Dialog04.akb", "dialog04.akb", "dialog04_b.akb", "dialog04.rmt" };
        nui_try_load_img(rt, &rt->ui_smenu,     k_sm,  2);
        nui_try_load_img(rt, &rt->ui_saveload,  k_sl,  3);
        nui_try_load_img(rt, &rt->ui_config,    k_cfg, 3);
        nui_try_load_img(rt, &rt->ui_backlog,   k_bl,  3);
        nui_try_load_img(rt, &rt->ui_dlg_title, k_d3,  4);
        nui_try_load_img(rt, &rt->ui_dlg_exit,  k_d4,  4);
    } else {
        static const char *k_sl[]  = { "saveload_p.rmt", "saveload_p.akb", "saveload_p_b.akb" };
        static const char *k_sm[]  = { "s-menu.akb", "s-menu_b.akb" };
        static const char *k_cfg[] = { "config_p.rmt", "config_p.akb", "config_p_b.akb" };
        static const char *k_bl[]  = { "backlog_p.rmt", "backlog_p.akb", "backlog_p_b.akb" };
        static const char *k_d3[]  = { "dialog03.rmt", "Dialog03.rmt", "Dialog03.akb", "dialog03_b.akb" };
        static const char *k_d4[]  = { "dialog04.rmt", "Dialog04.rmt", "Dialog04.akb", "dialog04_b.akb" };
        nui_try_load_img(rt, &rt->ui_saveload,  k_sl,  3);
        nui_try_load_img(rt, &rt->ui_smenu,     k_sm,  2);
        nui_try_load_img(rt, &rt->ui_config,    k_cfg, 3);
        nui_try_load_img(rt, &rt->ui_backlog,   k_bl,  3);
        nui_try_load_img(rt, &rt->ui_dlg_title, k_d3,  4);
        nui_try_load_img(rt, &rt->ui_dlg_exit,  k_d4,  4);
    }

    nui_try_load_area(rt, &rt->ui_mes_open,     "mes_open.area");
    nui_try_load_area(rt, &rt->ui_sl_area,      "save_load_00.area");
    nui_try_load_area(rt, &rt->ui_cfg_area[0],  "config_00.area");
    nui_try_load_area(rt, &rt->ui_cfg_area[1],  "config_01.area");
    nui_try_load_area(rt, &rt->ui_cfg_area[2],  "config_02.area");
    nui_try_load_area(rt, &rt->ui_backlog_area, "backlog.area");

    /* Auto-detect UI sheet generation from verified decoded dimensions */
    if (rt->ui_saveload.bgra && rt->ui_saveload.w >= 1500 && rt->ui_saveload.h >= 1000) {
        rt->ui_skin_gen = 1; /* Gen 1: 800x600 RMT (biniku / biniku_gaiden / kawa2) */
    } else if (rt->ui_saveload.bgra && rt->ui_saveload.w >= 1500 && rt->ui_saveload.h < 1000) {
        rt->ui_skin_gen = 3; /* Gen 3: 1024x768 AKB (maro1..3) */
    } else if (rt->ui_saveload.bgra && rt->ui_saveload.w >= 1200 && rt->ui_saveload.h >= 680) {
        rt->ui_skin_gen = 2; /* Gen 2: 800x600 AKB + s-menu (debris / gatenkei) */
    } else {
        rt->ui_skin_gen = 0;
    }
}

void ai6_ui_invalidate_sl_thumbs(Ai6Runtime *rt) {
    if (!rt) return;
    for (int i = 0; i < 10; i++) ai6_image_free(&rt->sl_row_thumbs[i]);
    ai6_image_free(&rt->sl_preview_img);
    rt->sl_thumb_page = -1;
    rt->sl_preview_slot = -1;
}

void ai6_ui_free_native_skin(Ai6Runtime *rt) {
    if (!rt) return;
    ai6_ui_invalidate_sl_thumbs(rt);
    ai6_image_free(&rt->ui_tag);
    ai6_area_free(&rt->ui_mes_open);
    ai6_image_free(&rt->ui_smenu);
    ai6_image_free(&rt->ui_saveload);
    ai6_area_free(&rt->ui_sl_area);
    ai6_image_free(&rt->ui_config);
    for (int i = 0; i < 3; i++) ai6_area_free(&rt->ui_cfg_area[i]);
    ai6_image_free(&rt->ui_backlog);
    ai6_area_free(&rt->ui_backlog_area);
    ai6_image_free(&rt->ui_dlg_title);
    ai6_image_free(&rt->ui_dlg_exit);
    rt->ui_skin_probed = 0;
    rt->ui_skin_gen = 0;
}

/* ---- Save Slot Cache (existence, scenario label, mtime date, latest slot) ---- */

void ai6_ui_refresh_save_slot_cache(Ai6Runtime *rt) {
    if (!rt || rt->sl_cache_valid) return;
    ai6_ui_invalidate_sl_thumbs(rt);
    rt->sl_slot_exists[0] = ai6_save_slot_exists(rt->save_dir, AI6_SAVE_QUICKSAVE_SLOT) ? 1 : 0;
    rt->sl_slot_date[0][0] = 0;
    rt->sl_latest_slot = -1;
    int64_t best_mtime = 0;
    for (int s = 1; s <= 100; s++) {
        char sc_name[128] = "";
        uint32_t ckpt = 0;
        int64_t mtime = 0;
        if (ai6_save_peek_slot_ex(rt->save_dir, s, sc_name, sizeof(sc_name), &ckpt, &mtime)) {
            rt->sl_slot_exists[s] = 1;
            char *dot = strrchr(sc_name, '.');
            if (dot && strcasecmp(dot, ".mes") == 0) *dot = 0;
            if (ckpt == 0xFFFFFFFFu) {
                snprintf(rt->sl_slot_label[s], sizeof(rt->sl_slot_label[s]), "%.32s", sc_name);
            } else {
                snprintf(rt->sl_slot_label[s], sizeof(rt->sl_slot_label[s]), "%.22s #%u", sc_name, ckpt);
            }
            if (mtime > 0) {
                time_t tt = (time_t)mtime;
                struct tm tmv;
                if (localtime_r(&tt, &tmv) != NULL) {
                    if (strftime(rt->sl_slot_date[s], sizeof(rt->sl_slot_date[s]),
                                 "%Y/%m/%d %H:%M", &tmv) == 0) {
                        rt->sl_slot_date[s][0] = 0;
                    }
                } else {
                    rt->sl_slot_date[s][0] = 0;
                }
                if (mtime > best_mtime) {
                    best_mtime = mtime;
                    rt->sl_latest_slot = s;
                }
            } else {
                rt->sl_slot_date[s][0] = 0;
            }
        } else {
            rt->sl_slot_exists[s] = 0;
            rt->sl_slot_label[s][0] = 0;
            rt->sl_slot_date[s][0] = 0;
        }
    }
    rt->sl_cache_valid = 1;
}

static void nui_ensure_sl_page_thumbs(Ai6Runtime *rt, int page) {
    if (!rt || page < 0 || page >= 10) return;
    if (rt->sl_thumb_page == page) return;
    for (int i = 0; i < 10; i++) ai6_image_free(&rt->sl_row_thumbs[i]);
    rt->sl_thumb_page = page;
    for (int i = 0; i < 10; i++) {
        int slot = page * 10 + i + 1;
        if (slot >= 1 && slot <= 100 && rt->sl_slot_exists[slot]) {
            (void)ai6_save_read_thumb(rt->save_dir, slot, &rt->sl_row_thumbs[i]);
        }
    }
}

static void nui_ensure_sl_preview(Ai6Runtime *rt, int slot) {
    if (!rt) return;
    if (slot < 0 || slot > 100 || !rt->sl_slot_exists[slot]) {
        if (rt->sl_preview_slot != -1) {
            ai6_image_free(&rt->sl_preview_img);
            rt->sl_preview_slot = -1;
        }
        return;
    }
    if (rt->sl_preview_slot == slot) return;
    ai6_image_free(&rt->sl_preview_img);
    rt->sl_preview_slot = slot;
    /* Reuse already-loaded page thumb if it's on the current page (zero extra disk I/O!) */
    if (slot >= 1 && rt->sl_thumb_page == (slot - 1) / 10) {
        int idx = (slot - 1) % 10;
        if (rt->sl_row_thumbs[idx].bgra && rt->sl_row_thumbs[idx].w > 0 && rt->sl_row_thumbs[idx].h > 0) {
            if (ai6_image_alloc(&rt->sl_preview_img, rt->sl_row_thumbs[idx].w, rt->sl_row_thumbs[idx].h) == 0) {
                memcpy(rt->sl_preview_img.bgra, rt->sl_row_thumbs[idx].bgra,
                       (size_t)rt->sl_row_thumbs[idx].w * (size_t)rt->sl_row_thumbs[idx].h * 4u);
                return;
            }
        }
    }
    int rslot = (slot == 0) ? AI6_SAVE_QUICKSAVE_SLOT : slot;
    (void)ai6_save_read_thumb(rt->save_dir, rslot, &rt->sl_preview_img);
}

/* ============================================================================
 * 1. NATIVE MESSAGE BOX + BOTTOM TAG BAR (tag.rmt / tag_p.akb / tag_p_b.akb)
 * ============================================================================ */

typedef enum {
    TAG_ACT_NONE = 0,
    TAG_ACT_VOICE,
    TAG_ACT_AUTO,
    TAG_ACT_SKIP,
    TAG_ACT_SAVE,
    TAG_ACT_LOAD,
    TAG_ACT_QSAVE,
    TAG_ACT_QLOAD,
    TAG_ACT_LOG,
    TAG_ACT_EXIT,
    TAG_ACT_SYSTEM,
    TAG_ACT_HIDE
} NuiTagAction;

typedef struct {
    int          dx, dy, dw, dh;  /* visual rect in screen coords */
    int          hx, hy, hw, hh;  /* touch-friendly non-overlapping hitbox */
    int          sx, sw, sh;      /* source column in rt->ui_tag */
    NuiTagAction act;
    const char  *fb_lbl;
} NuiTagBtn;

static void nui_calc_msg_box(const Ai6Runtime *rt, int *bx, int *by, int *bw, int *bh) {
    int W = rt->screen.w, H = rt->screen.h;
    int h;
    if (W == 800 && H == 600) h = 104;       /* AI6WIN.exe 0x45f523 exact: 800x104 at y=496 */
    else if (W >= 1024 && H >= 768) h = 136; /* Gen 3 1024x768 */
    else {
        h = (H * 112) / 600;
        if (h < 92) h = 92;
        if (h > 156) h = 156;
    }
    *bx = 0;
    *bw = W;
    *bh = h;
    *by = H - h;
    if (*by < 0) *by = 0;
}

static int nui_build_tag_buttons(const Ai6Runtime *rt, NuiTagBtn *out, int max_n) {
    int W = rt->screen.w, H = rt->screen.h;
    int cnt = 0;
    int has_tag = (rt->ui_tag.bgra && rt->ui_tag.w >= 672 && rt->ui_tag.h >= 48);

    if (has_tag) {
        int sh = rt->ui_tag.h / 4;
        int dy = H - sh;
        int hit_h = (sh < 28) ? 28 : (sh + 8);
        int hy = H - hit_h;
        int ox = (W >= 1024) ? (W - 1024) / 2 : (W - 800) / 2;

        if (rt->ui_tag.w >= 1100 && sh >= 18) {
            /* Gen 3 1024x768 (maro1..3): 11 cols x 102px (>> | auto | skip | V.loop | log | save | load | Q.save | Q.load | exit | system) */
            static const struct { int col; NuiTagAction act; } k_g3[11] = {
                {  0, TAG_ACT_HIDE   },
                {  1, TAG_ACT_AUTO   },
                {  2, TAG_ACT_SKIP   },
                {  3, TAG_ACT_VOICE  },
                {  4, TAG_ACT_LOG    },
                {  5, TAG_ACT_SAVE   },
                {  6, TAG_ACT_LOAD   },
                {  7, TAG_ACT_QSAVE  },
                {  8, TAG_ACT_QLOAD  },
                {  9, TAG_ACT_EXIT   },
                { 10, TAG_ACT_SYSTEM }
            };
            int cw = rt->ui_tag.w / 11; /* 102 */
            int step = 88;
            for (int i = 0; i < 11 && cnt < max_n; i++) {
                int x = (i == 0) ? ox : (ox + 1024 - cw - (10 - i) * step);
                NuiTagBtn *b = &out[cnt++];
                b->dx = x; b->dy = dy; b->dw = cw; b->dh = sh;
                b->hx = (i == 0) ? x : (x + 7);
                b->hw = (i == 0) ? cw : step;
                b->hy = hy; b->hh = hit_h;
                b->sx = k_g3[i].col * cw; b->sw = cw; b->sh = sh;
                b->act = k_g3[i].act; b->fb_lbl = "";
            }
            return cnt;
        }

        if (rt->profile == AI6_PROFILE_OTTO && rt->ui_tag.w >= 840) {
            /* otto_no_mae tag.akb (840x48): Q.save(0) Q.load(1) Auto(2) Skip(3) Save(4) Load(5) Log(6) Config(7) System(8) Hint(9) */
            static const struct { int col; NuiTagAction act; } k_otto[9] = {
                { 0, TAG_ACT_QSAVE  },
                { 1, TAG_ACT_QLOAD  },
                { 2, TAG_ACT_AUTO   },
                { 3, TAG_ACT_SKIP   },
                { 4, TAG_ACT_SAVE   },
                { 5, TAG_ACT_LOAD   },
                { 6, TAG_ACT_LOG    },
                { 7, TAG_ACT_SYSTEM },
                { 8, TAG_ACT_EXIT   }
            };
            int cw = 84, step = 72;
            for (int i = 0; i < 9 && cnt < max_n; i++) {
                int x = ox + 716 - (8 - i) * step;
                NuiTagBtn *b = &out[cnt++];
                b->dx = x; b->dy = dy; b->dw = cw; b->dh = sh;
                b->hx = x + 6; b->hw = step; b->hy = hy; b->hh = hit_h;
                b->sx = k_otto[i].col * cw; b->sw = cw; b->sh = sh;
                b->act = k_otto[i].act; b->fb_lbl = "";
            }
            return cnt;
        }

        /* Gen 1 (672x48: 8 cols) & Gen 2 (756x48: 9 cols, 840x48: 10 cols) */
        int cw = 84, step = 72;
        if (rt->ui_tag.w >= 840 && cnt < max_n) {
            /* Col 9 ">>" hide/collapse button at left edge x=0 (gatenkei mes_open.area id=512) */
            NuiTagBtn *b = &out[cnt++];
            b->dx = ox; b->dy = dy; b->dw = cw; b->dh = sh;
            b->hx = ox; b->hw = cw; b->hy = hy; b->hh = hit_h;
            b->sx = 9 * cw; b->sw = cw; b->sh = sh;
            b->act = TAG_ACT_HIDE; b->fb_lbl = "";
        }
        if (rt->ui_tag.w >= 756) {
            /* Gen 2 (debris / gatenkei): Q.save(7), Q.load(8), auto(0), skip(1), save(2), load(3), log(4), exit(5), system(6) */
            static const struct { int col; int x; NuiTagAction act; } k_g2[9] = {
                { 7, 140, TAG_ACT_QSAVE  },
                { 8, 212, TAG_ACT_QLOAD  },
                { 0, 284, TAG_ACT_AUTO   },
                { 1, 356, TAG_ACT_SKIP   },
                { 2, 428, TAG_ACT_SAVE   },
                { 3, 500, TAG_ACT_LOAD   },
                { 4, 572, TAG_ACT_LOG    },
                { 5, 644, TAG_ACT_EXIT   },
                { 6, 716, TAG_ACT_SYSTEM }
            };
            for (int i = 0; i < 9 && cnt < max_n; i++) {
                NuiTagBtn *b = &out[cnt++];
                int x = ox + k_g2[i].x;
                b->dx = x; b->dy = dy; b->dw = cw; b->dh = sh;
                b->hx = x + 6; b->hw = step; b->hy = hy; b->hh = hit_h;
                b->sx = k_g2[i].col * cw; b->sw = cw; b->sh = sh;
                b->act = k_g2[i].act; b->fb_lbl = "";
            }
        } else {
            /* Gen 1 (biniku / biniku_gaiden): r.voice(7), auto(0), skip(1), save(2), load(3), log(4), exit(5), system(6) */
            static const struct { int col; int x; NuiTagAction act; } k_g1[8] = {
                { 7, 212, TAG_ACT_VOICE  },
                { 0, 284, TAG_ACT_AUTO   },
                { 1, 356, TAG_ACT_SKIP   },
                { 2, 428, TAG_ACT_SAVE   },
                { 3, 500, TAG_ACT_LOAD   },
                { 4, 572, TAG_ACT_LOG    },
                { 5, 644, TAG_ACT_EXIT   },
                { 6, 716, TAG_ACT_SYSTEM }
            };
            for (int i = 0; i < 8 && cnt < max_n; i++) {
                NuiTagBtn *b = &out[cnt++];
                int x = ox + k_g1[i].x;
                b->dx = x; b->dy = dy; b->dw = cw; b->dh = sh;
                b->hx = x + 6; b->hw = step; b->hy = hy; b->hh = hit_h;
                b->sx = k_g1[i].col * cw; b->sw = cw; b->sh = sh;
                b->act = k_g1[i].act; b->fb_lbl = "";
            }
        }
        return cnt;
    }

    /* Sleek translucent cyan/orange fallback bar when game lacks tag sheet */
    static const struct { NuiTagAction act; const char *lbl; } k_fb[8] = {
        { TAG_ACT_AUTO,   "auto"   },
        { TAG_ACT_SKIP,   "skip"   },
        { TAG_ACT_SAVE,   "save"   },
        { TAG_ACT_LOAD,   "load"   },
        { TAG_ACT_QSAVE,  "Q.save" },
        { TAG_ACT_QLOAD,  "Q.load" },
        { TAG_ACT_LOG,    "log"    },
        { TAG_ACT_SYSTEM, "system" }
    };
    int gap = 4;
    int bw = (W - 24 - 7 * gap) / 8;
    if (bw > 74) bw = 74;
    if (bw < 48) bw = 48;
    int bh = 20;
    int total_w = 8 * bw + 7 * gap;
    int sx0 = W - total_w - 8;
    if (sx0 < 4) sx0 = 4;
    for (int i = 0; i < 8 && cnt < max_n; i++) {
        NuiTagBtn *b = &out[cnt++];
        int x = sx0 + i * (bw + gap);
        b->dx = x; b->dy = H - bh; b->dw = bw; b->dh = bh;
        b->hx = x - 2; b->hw = bw + 4; b->hy = H - 28; b->hh = 28;
        b->sx = 0; b->sw = 0; b->sh = 0;
        b->act = k_fb[i].act;
        b->fb_lbl = k_fb[i].lbl;
    }
    return cnt;
}

static int nui_tag_is_disabled(const Ai6Runtime *rt, NuiTagAction act) {
    if (act == TAG_ACT_VOICE) return !rt->cur_voice[0];
    if (act == TAG_ACT_LOG)   return rt->backlog_count <= 0;
    return 0;
}

static int nui_tag_is_active(const Ai6Runtime *rt, NuiTagAction act) {
    if (act == TAG_ACT_AUTO) return rt->auto_mode != 0;
    if (act == TAG_ACT_SKIP) return rt->skip_mode != 0;
    return 0;
}

void ai6_ui_draw_message_box_native(Ai6Runtime *rt, Ai6Encoding text_enc, size_t total_cps) {
    if (!rt || !rt->msg_visible || rt->msg_hide_ui || !rt->cur_text[0]) return;
    nui_ensure_skin(rt);

    int W = rt->screen.w, H = rt->screen.h;
    int bx, by, bw, bh;
    nui_calc_msg_box(rt, &bx, &by, &bw, &bh);

    /* Full-width translucent PC message window with customizable RGB + Alpha */
    ai6_ui_draw_rect(&rt->screen, bx, by, bw, bh,
                     rt->msg_box_r, rt->msg_box_g, rt->msg_box_b, (uint8_t)rt->msg_box_alpha);
    /* Subtle 1px top hairline matching PC window edge */
    ai6_ui_draw_rect(&rt->screen, bx, by, bw, 1, 120, 175, 195, 90);

    NuiTagBtn btns[12];
    int nbtns = nui_build_tag_buttons(rt, btns, 12);
    int bar_h = (nbtns > 0) ? btns[0].dh : 14;

    /* Draw revealed dialogue glyphs */
    if (rt->font) {
        int fsz = (H < 520) ? 18 : (H >= 720 ? 25 : 22);
        int lh  = fsz + 6;
        int pad_x = (W < 680) ? 14 : 24;
        int pad_y = (H < 520) ? 8 : 10;
        ai6_font_set_size(rt->font, fsz);
        int cx = bx + pad_x, cy = by + pad_y;
        int max_x = bx + bw - pad_x;
        int max_y = H - bar_h - 4;
        size_t p = 0, drawn = 0;
        size_t limit = (size_t)rt->text_reveal_chars;
        while (p < rt->cur_text_len && drawn < limit) {
            uint32_t cp = ai6_decode_next(rt->cur_text, rt->cur_text_len, &p, text_enc);
            if (cp == 0) break;
            drawn++;
            if (cp == '\n') { cx = bx + pad_x; cy += lh; continue; }
            if (cp == '\r') continue;
            int adv = ai6_font_measure_cp(rt->font, cp);
            if (cx + adv > max_x && cx > bx + pad_x) { cx = bx + pad_x; cy += lh; }
            if (cy + fsz <= max_y) {
                ai6_font_draw_cp(rt->font, &rt->screen, cx, cy, cp, 248, 248, 252, 1);
            }
            cx += adv;
        }
    }

    /* Blinking continue indicator above bottom-right tag strip */
    if ((size_t)rt->text_reveal_chars >= total_cps && ((rt->tick_ms / 380u) & 1u)) {
        nui_draw_utf8(rt, bx + bw - 28, H - bar_h - 24, 24, 16, "▼", 80, 220, 245);
    }

    /* Draw native bottom tag strip (or sleek fallback) */
    int has_tag = (rt->ui_tag.bgra && rt->ui_tag.w >= 672 && rt->ui_tag.h >= 48);
    for (int i = 0; i < nbtns; i++) {
        const NuiTagBtn *b = &btns[i];
        int dis = nui_tag_is_disabled(rt, b->act);
        int act = nui_tag_is_active(rt, b->act);
        int hov = !dis && nui_pt_in(rt->mouse_x, rt->mouse_y, b->hx, b->hy, b->hw, b->hh);
        int st = dis ? 3 : (act ? 2 : (hov ? (rt->mouse_down ? 2 : 1) : 0));
        if (has_tag) {
            nui_blit(&rt->screen, b->dx, b->dy, &rt->ui_tag,
                     b->sx, st * b->sh, b->sw, b->sh, 1);
        } else {
            int is_sys = (b->act == TAG_ACT_SYSTEM);
            uint8_t br = dis ? 26 : (act ? 210 : (is_sys ? (hov ? 225 : 175) : (hov ? 35 : 18)));
            uint8_t bg = dis ? 28 : (act ? 120 : (is_sys ? (hov ? 140 : 105) : (hov ? 175 : 112)));
            uint8_t bb = dis ? 34 : (act ? 20  : (is_sys ? (hov ? 30  : 20)  : (hov ? 210 : 142)));
            ai6_ui_draw_rect(&rt->screen, b->dx, b->dy, b->dw, b->dh, br, bg, bb, 215);
            ai6_ui_draw_rect(&rt->screen, b->dx, b->dy, b->dw, 1, 140, 230, 250, 140);
            int lpx = 12;
            int lw = (int)strlen(b->fb_lbl) * 7;
            int lx = b->dx + (b->dw - lw) / 2;
            if (lx < b->dx + 3) lx = b->dx + 3;
            nui_draw_utf8(rt, lx, b->dy + 3, b->dw - 4, lpx, b->fb_lbl,
                          dis ? 120 : 255, dis ? 120 : 252, dis ? 130 : 255);
        }
    }
}

int ai6_ui_handle_message_toolbar_native(Ai6Runtime *rt) {
    if (!rt || !rt->msg_visible || rt->msg_hide_ui || !rt->cur_text[0] || !rt->mouse_clicked) return 0;
    nui_ensure_skin(rt);
    NuiTagBtn btns[12];
    int nbtns = nui_build_tag_buttons(rt, btns, 12);
    for (int i = 0; i < nbtns; i++) {
        const NuiTagBtn *b = &btns[i];
        if (!nui_pt_in(rt->mouse_x, rt->mouse_y, b->hx, b->hy, b->hw, b->hh)) continue;
        rt->mouse_clicked = 0;
        if (nui_tag_is_disabled(rt, b->act)) return 1;
        switch (b->act) {
        case TAG_ACT_VOICE:
            if (rt->cur_voice[0]) ai6_audio_voice_play(rt->audio, rt->cur_voice);
            break;
        case TAG_ACT_AUTO:   ai6_runtime_toggle_auto(rt); break;
        case TAG_ACT_SKIP:   ai6_runtime_toggle_skip(rt); break;
        case TAG_ACT_SAVE:   ai6_runtime_open_save(rt, 1); break;
        case TAG_ACT_LOAD:   ai6_runtime_open_save(rt, 0); break;
        case TAG_ACT_QSAVE:  ai6_runtime_quick_save(rt); break;
        case TAG_ACT_QLOAD:  ai6_runtime_quick_load(rt); break;
        case TAG_ACT_LOG:    ai6_runtime_open_backlog(rt); break;
        case TAG_ACT_SYSTEM: ai6_runtime_open_config(rt); break;
        case TAG_ACT_HIDE:   rt->msg_hide_ui = 1; rt->frame_dirty = 1; break;
        case TAG_ACT_EXIT:
            if (!nui_is_overlay(rt->mode)) rt->prev_mode = rt->mode;
            rt->ui_confirm_kind = 0;
            rt->ui_confirm_hover = 1;
            rt->mode = AI6_MODE_CONFIRM_EXIT;
            rt->frame_dirty = 1;
            break;
        default: break;
        }
        return 1;
    }
    return 0;
}

/* ============================================================================
 * 2. SHARED LEFT SYSTEM SIDEBAR (Option / Save / Load / Log / Title / Exit)
 * ============================================================================ */

/* active_item: 0=Option, 1=Save, 2=Load, 3=Log. Returns 1 if a sidebar navigation occurred. */
static int nui_draw_handle_sidebar(Ai6Runtime *rt, int ox, int oy, int is_hd, int active_item) {
    static const char *k_lbl[6] = { "Option", "Save", "Load", "Log", "Title", "Exit" };
    int script_modal = (rt->config_from_script != 0 || rt->sl_from_title != 0);
    int from_title = (script_modal || rt->prev_mode == AI6_MODE_TITLE);
    int en[6];
    en[0] = !script_modal;                                  /* Option */
    en[1] = !from_title;                                    /* Save */
    en[2] = !rt->config_from_script;                        /* Load */
    en[3] = (!from_title && rt->backlog_count > 0);         /* Log */
    en[4] = !from_title;                                    /* Title */
    en[5] = !script_modal;                                  /* Exit */

    const Ai6Image *sm = NULL;
    int sm_base_y = 0, sm_w = 376, sm_h = 24, sm_pitch = 96;
    int y0 = is_hd ? 468 : 364;
    int step = is_hd ? 46 : 36;
    int hit_w = is_hd ? 280 : 220;

    if (is_hd && rt->ui_smenu.bgra && rt->ui_smenu.w >= 480 && rt->ui_smenu.h >= 768) {
        sm = &rt->ui_smenu; sm_base_y = 0; sm_w = rt->ui_smenu.w; sm_h = 32; sm_pitch = 128;
    } else if (!is_hd && rt->ui_smenu.bgra && rt->ui_smenu.w >= 376 && rt->ui_smenu.h >= 576) {
        sm = &rt->ui_smenu; sm_base_y = 0; sm_w = 376; sm_h = 24; sm_pitch = 96;
    } else if (!is_hd && rt->ui_saveload.bgra && rt->ui_saveload.w >= 1500 && rt->ui_saveload.h >= 1000) {
        sm = &rt->ui_saveload; sm_base_y = 144; sm_w = 376; sm_h = 24; sm_pitch = 96;
    }

    int clicked = -1;
    for (int i = 0; i < 6; i++) {
        int dy = oy + y0 + i * step;
        int hov = en[i] && nui_pt_in(rt->mouse_x, rt->mouse_y, ox, dy - 5, hit_w, sm_h + 10);
        int st = !en[i] ? 3 : (i == active_item ? 2 : (hov ? 1 : 0));
        if (sm) {
            nui_blit(&rt->screen, ox, dy, sm, 0, sm_base_y + i * sm_pitch + st * sm_h, sm_w, sm_h, 1);
        } else {
            uint8_t br = !en[i] ? 20 : (st == 2 ? 20 : (st == 1 ? 30 : 14));
            uint8_t bg = !en[i] ? 24 : (st == 2 ? 175 : (st == 1 ? 140 : 95));
            uint8_t bb = !en[i] ? 30 : (st == 2 ? 215 : (st == 1 ? 175 : 125));
            ai6_ui_draw_rect(&rt->screen, ox, dy, hit_w - 20, sm_h, br, bg, bb, !en[i] ? 150 : 210);
            ai6_ui_draw_rect(&rt->screen, ox, dy, hit_w + 40, 1, 90, 210, 235, !en[i] ? 60 : 170);
            nui_draw_utf8(rt, ox + 16, dy + 3, hit_w - 30, is_hd ? 18 : 16, k_lbl[i],
                          !en[i] ? 110 : (st == 2 ? 255 : 240),
                          !en[i] ? 115 : (st == 2 ? 190 : 248),
                          !en[i] ? 125 : (st == 2 ? 40  : 255));
        }
        if (rt->mouse_clicked && hov && i != active_item) {
            rt->mouse_clicked = 0;
            clicked = i;
        }
    }

    if (clicked < 0) return 0;
    rt->ui_cfg_drag_id = -1;
    if (clicked == 0) {
        rt->config_from_script = 0;
        rt->mode = AI6_MODE_CONFIG;
        rt->frame_dirty = 1;
        return 1;
    } else if (clicked == 1) {
        rt->sl_is_save = 1;
        rt->sl_from_title = 0;
        rt->sl_cache_valid = 0;
        rt->mode = AI6_MODE_SAVE_LOAD;
        rt->frame_dirty = 1;
        return 1;
    } else if (clicked == 2) {
        rt->sl_is_save = 0;
        if (rt->prev_mode != AI6_MODE_TITLE) rt->sl_from_title = 0;
        rt->sl_cache_valid = 0;
        rt->mode = AI6_MODE_SAVE_LOAD;
        rt->frame_dirty = 1;
        return 1;
    } else if (clicked == 3) {
        rt->backlog_scroll = 0;
        rt->mode = AI6_MODE_BACKLOG;
        rt->frame_dirty = 1;
        return 1;
    } else if (clicked == 4) {
        rt->ui_confirm_kind = 1;
        rt->ui_confirm_hover = 1;
        rt->mode = AI6_MODE_CONFIRM_EXIT;
        rt->frame_dirty = 1;
        return 1;
    } else if (clicked == 5) {
        rt->ui_confirm_kind = 0;
        rt->ui_confirm_hover = 1;
        rt->mode = AI6_MODE_CONFIRM_EXIT;
        rt->frame_dirty = 1;
        return 1;
    }
    return 0;
}

/* ============================================================================
 * 3. NATIVE SAVE / LOAD UI (with 336x252 Preview + Per-Row Mini Thumbnails!)
 * ============================================================================ */

static void nui_close_save_load(Ai6Runtime *rt) {
    int from_title = rt->sl_from_title;
    rt->sl_from_title = 0;
    rt->mouse_clicked = 0;
    rt->mouse_rclicked = 0;
    rt->key_cancel = 0;
    if (from_title == 2) rt->mode = AI6_MODE_TITLE;
    else if (from_title == 1) rt->mode = AI6_MODE_RUNNING;
    else rt->mode = nui_safe_restore(rt);
    rt->frame_dirty = 1;
}

void ai6_ui_update_draw_save_load_native(Ai6Runtime *rt) {
    if (!rt) return;
    nui_ensure_skin(rt);
    ai6_ui_refresh_save_slot_cache(rt);

    int W = rt->screen.w, H = rt->screen.h;
    int gen = rt->ui_skin_gen;
    int is_hd = (gen == 3 && W >= 1024 && H >= 768);
    int cw = is_hd ? 1024 : 800;
    int ch = is_hd ? 768 : 600;
    int ox = (W - cw) / 2;
    int oy = (H - ch) / 2;
    if (ox < 0) ox = 0;
    if (oy < 0) oy = 0;

    if (rt->sl_page < 0 || rt->sl_page >= 10) rt->sl_page = 0;
    if (rt->sl_hover < 0 || rt->sl_hover >= 10) rt->sl_hover = 0;

    /* D-pad / keyboard navigation */
    if (rt->key_up)    rt->sl_hover = (rt->sl_hover + 9) % 10;
    if (rt->key_down)  rt->sl_hover = (rt->sl_hover + 1) % 10;
    if (rt->key_left)  rt->sl_page  = (rt->sl_page + 9) % 10;
    if (rt->key_right) rt->sl_page  = (rt->sl_page + 1) % 10;
    if (rt->wheel_delta > 0) rt->sl_page = (rt->sl_page + 9) % 10;
    if (rt->wheel_delta < 0) rt->sl_page = (rt->sl_page + 1) % 10;

    /* 50% translucent black dim backdrop over live game scene */
    ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 0, 0, 0, 140);

    /* Shared left system sidebar (Option / Save / Load / Log / Title / Exit) */
    if (nui_draw_handle_sidebar(rt, ox, oy, is_hd, rt->sl_is_save ? 1 : 2)) {
        return;
    }

    nui_ensure_sl_page_thumbs(rt, rt->sl_page);

    /* Top-Left Mode Header (SAVE MODE / LOAD MODE) */
    if (gen == 1) {
        nui_blit(&rt->screen, ox, oy, &rt->ui_saveload, 376, rt->sl_is_save ? 144 : 172, 240, 28, 1);
    } else if (gen == 2) {
        nui_blit(&rt->screen, ox, oy, &rt->ui_saveload, 0, rt->sl_is_save ? 192 : 220, 250, 28, 1);
    } else if (gen == 3 && is_hd) {
        nui_blit(&rt->screen, ox, oy, &rt->ui_saveload, 0, rt->sl_is_save ? 224 : 260, 320, 36, 1);
    } else {
        ai6_ui_draw_rect(&rt->screen, ox, oy, 220, 28, 16, 108, 138, 220);
        nui_draw_utf8(rt, ox + 12, oy + 4, 200, 20, rt->sl_is_save ? "SAVE MODE" : "LOAD MODE", 245, 252, 255);
    }

    /* Top Page Tabs (page01..page10) */
    int num_pages = (gen == 3) ? 9 : 10;
    if (rt->sl_page >= num_pages) rt->sl_page = 0;
    /* Gen 2/3 games ship save_load_00.area with the screen's own layout: slot rows are
     * ids 0..9 and page tabs ids 256.. Tabs overlap; like the game, the first matching
     * rect takes the pointer, so a lower page wins where its tab covers the next one. */
    const Ai6Area *sl_area = ((gen == 2 && W >= 780) || (gen == 3 && is_hd)) ? &rt->ui_sl_area : NULL;
    /* Use the file only when it has every row and tab, with the tabs above the first row;
     * otherwise keep the whole page on the built-in layout instead of mixing the two. */
    if (sl_area) {
        const Ai6AreaRect *row0 = ai6_area_find(sl_area, 0);
        const Ai6AreaRect *tab0 = ai6_area_find(sl_area, 256);
        if (!row0 || !tab0 || tab0->bottom > row0->top) sl_area = NULL;
        for (int i = 1; sl_area && i < 10; i++) {
            if (!ai6_area_find(sl_area, i)) sl_area = NULL;
        }
        for (int p = 1; sl_area && p < num_pages; p++) {
            if (!ai6_area_find(sl_area, 256 + p)) sl_area = NULL;
        }
    }
    int32_t sl_hit_id = -1;
    if (sl_area) ai6_area_hit(sl_area, rt->mouse_x - ox, rt->mouse_y - oy, &sl_hit_id);
    for (int p = num_pages - 1; p >= 0; p--) {
        int tx, ty, tw, th, htx, htw;
        const Ai6AreaRect *tab_r = sl_area ? ai6_area_find(sl_area, 256 + p) : NULL;
        if (tab_r) {
            tx = ox + tab_r->left; ty = oy + tab_r->top;
            tw = tab_r->right - tab_r->left; th = tab_r->bottom - tab_r->top;
            htx = tx; htw = tw;
        } else if (is_hd && gen == 3) {
            tx = ox + 300 + p * 76; ty = oy; tw = 100; th = 28;
            htx = tx + 12; htw = 76;
        } else if (W >= 780) {
            tx = ox + 204 + p * 56; ty = oy; tw = 92; th = 24;
            htx = tx + 18; htw = 56;
        } else {
            int usable = W - 180;
            tw = usable / num_pages; if (tw < 30) tw = 30;
            tx = 176 + p * tw; ty = oy; th = 24;
            htx = tx; htw = tw;
        }
        int sel = (p == rt->sl_page);
        int hov = tab_r ? (sl_hit_id == 256 + p)
                        : nui_pt_in(rt->mouse_x, rt->mouse_y, htx, ty, htw, th + 12);
        int st = sel ? 2 : (hov ? 1 : 0);
        if (gen == 1) {
            int row = p / 5, col = p % 5;
            nui_blit(&rt->screen, tx, ty, &rt->ui_saveload, col * 92, row * 72 + st * 24, 92, 24, 1);
        } else if (gen == 2) {
            int row = p / 5, col = p % 5;
            nui_blit(&rt->screen, tx, ty, &rt->ui_saveload, col * 92, row * 96 + st * 24, 92, 24, 1);
        } else if (gen == 3 && is_hd) {
            int row = p / 5, col = p % 5;
            nui_blit(&rt->screen, tx, ty, &rt->ui_saveload, col * 110, row * 112 + st * 28, 110, 28, 1);
        } else {
            ai6_ui_draw_rect(&rt->screen, tx, ty, tw - 2, th,
                             sel ? 28 : hov ? 24 : 14,
                             sel ? 185 : hov ? 140 : 88,
                             sel ? 220 : hov ? 175 : 118, 225);
            char pl[12];
            snprintf(pl, sizeof(pl), "P%d", p + 1);
            nui_draw_utf8(rt, tx + 6, ty + 4, tw - 8, 13, pl, sel ? 255 : 230, sel ? 210 : 245, sel ? 60 : 255);
        }
        if (rt->mouse_clicked && hov) {
            rt->mouse_clicked = 0;
            rt->sl_page = p;
            nui_ensure_sl_page_thumbs(rt, rt->sl_page);
        }
    }

    /* Right 10 Slot Bars */
    int list_x = is_hd ? (ox + 448) : (W >= 780 ? (ox + 350) : (W * 42 / 100));
    int list_w = (ox + cw) - list_x;
    if (W < 780) list_w = W - list_x - 8;
    int list_y0 = is_hd ? (oy + 42) : (oy + 32);
    int row_step = is_hd ? 64 : ((gen == 1) ? 54 : 49);
    int row_h    = is_hd ? 50 : ((gen == 1) ? 51 : 42);
    if (W < 780) {
        row_step = (H - 72) / 10;
        if (row_step < 36) row_step = 36;
        row_h = row_step - 3;
    }

    const Ai6AreaRect *row0_r = sl_area ? ai6_area_find(sl_area, 0) : NULL;
    if (row0_r) {
        list_x = ox + row0_r->left;
        list_w = row0_r->right - row0_r->left;
    }

    int hovered_slot = -1;
    for (int i = 0; i < 10; i++) {
        int slot = rt->sl_page * 10 + i + 1;
        const Ai6AreaRect *row_r = sl_area ? ai6_area_find(sl_area, i) : NULL;
        int ry = row_r ? oy + row_r->top : list_y0 + i * row_step;
        int exists = (slot >= 1 && slot <= 100) ? (int)rt->sl_slot_exists[slot] : 0;
        int is_latest = (slot == rt->sl_latest_slot);
        int ptr_hov = row_r ? (sl_hit_id == i)
                            : nui_pt_in(rt->mouse_x, rt->mouse_y, list_x, ry, list_w, row_step);
        if (ptr_hov && (rt->mouse_moved || rt->mouse_clicked)) {
            rt->sl_hover = i;
        }
        int is_hov = ptr_hov || (i == rt->sl_hover);
        if (is_hov) hovered_slot = slot;

        /* Blit native translucent gradient row bar */
        if (gen == 1) {
            int bar_sy = (is_hov ? 540 : 0) + (is_latest ? 54 : 0);
            nui_blit(&rt->screen, list_x, ry, &rt->ui_saveload, 800 + (list_x - ox), bar_sy, list_w, 51, 1);
        } else if (gen == 2) {
            int bar_sy = is_hov ? 46 : (is_latest ? 138 : 0);
            nui_blit(&rt->screen, list_x, ry, &rt->ui_saveload, 460 + (list_x - ox), bar_sy, list_w, 42, 1);
        } else if (gen == 3 && is_hd) {
            int bar_sy = is_hov ? 57 : (is_latest ? 171 : 0);
            nui_blit(&rt->screen, list_x, ry, &rt->ui_saveload, 596 + (list_x - ox), bar_sy, list_w, 50, 1);
        } else {
            ai6_ui_draw_rect(&rt->screen, list_x, ry, list_w, row_h,
                             is_hov ? 26 : (is_latest ? 95 : 14),
                             is_hov ? 165 : (is_latest ? 36 : 82),
                             is_hov ? 195 : (is_latest ? 92 : 112), is_hov ? 220 : 185);
            ai6_ui_draw_rect(&rt->screen, list_x, ry + row_h - 1, list_w, 1, 80, 195, 225, 110);
        }

        /* Mini slot thumbnail on right edge (68x51 in Gen 1, 56x42 in Gen 2, 66x50 in Gen 3) */
        int th_h = row_h;
        int th_w = (th_h * 4) / 3;
        int th_x = list_x + list_w - th_w - 8;
        if (exists && rt->sl_row_thumbs[i].bgra) {
            nui_blit_scaled_opaque(&rt->screen, th_x, ry, th_w, th_h, &rt->sl_row_thumbs[i]);
            ai6_ui_draw_border(&rt->screen, th_x, ry, th_w, th_h, 110, 210, 235, 160);
        }

        /* Slot number + date + scenario label (shifted clear of hover '▶' indicator) */
        int text_x = list_x + (is_hd ? 46 : 38);
        int text_w = th_x - text_x - 8;
        if (text_w < 80) text_w = list_w - 32;
        char hdr[96];
        if (exists) {
            if (rt->sl_slot_date[slot][0]) {
                snprintf(hdr, sizeof(hdr), "No.%03d   %s", slot, rt->sl_slot_date[slot]);
            } else {
                snprintf(hdr, sizeof(hdr), "No.%03d   已保存", slot);
            }
        } else {
            snprintf(hdr, sizeof(hdr), "No.%03d   NO DATA", slot);
        }
        int f_main = is_hd ? 17 : 15;
        int f_sub  = is_hd ? 14 : 12;
        nui_draw_utf8(rt, text_x, ry + (row_h >= 48 ? 6 : 4), text_w, f_main, hdr,
                      exists ? (is_hov ? 255 : 245) : 160,
                      exists ? (is_hov ? 235 : 248) : 170,
                      exists ? (is_hov ? 120 : 255) : 185);
        if (exists && rt->sl_slot_label[slot][0]) {
            nui_draw_utf8(rt, text_x, ry + (row_h >= 48 ? 26 : 21), text_w, f_sub,
                          rt->sl_slot_label[slot], 225, 238, 248);
        }

        if ((rt->mouse_clicked && ptr_hov) || (rt->key_enter && i == rt->sl_hover)) {
            rt->mouse_clicked = 0;
            rt->key_enter = 0;
            if (rt->sl_is_save) {
                if (ai6_runtime_save_slot(rt, slot) == 0) {
                    snprintf(rt->status_msg, sizeof(rt->status_msg), "已保存到 No.%03d", slot);
                    rt->status_timer = 2.4f;
                    rt->sl_from_title = 0;
                    rt->mode = nui_safe_restore(rt);
                    rt->frame_dirty = 1;
                }
                return;
            } else if (exists) {
                rt->status_msg[0] = 0;
                if (ai6_runtime_load_slot(rt, slot) == 0) {
                    snprintf(rt->status_msg, sizeof(rt->status_msg), "已读取 No.%03d", slot);
                    rt->status_timer = 2.4f;
                    return;
                } else {
                    if (!rt->status_msg[0]) {
                        snprintf(rt->status_msg, sizeof(rt->status_msg), "读取 No.%03d 失败", slot);
                        rt->status_timer = 2.6f;
                    }
                }
            }
        }
    }

    /* Left Large Thumbnail Preview Box (sits cleanly at y=52..320 ABOVE QuickLoad y=330 & sidebar y=364!) */
    int pv_fx = ox + (is_hd ? 10 : 6);
    int pv_fy = oy + (is_hd ? 74 : 52);
    int pv_w  = is_hd ? 420 : (W >= 780 ? 336 : (list_x - 20));
    int pv_h  = (pv_w * 3) / 4;
    if (pv_w >= 120) {
        if (gen == 1) {
            nui_blit(&rt->screen, pv_fx, pv_fy, &rt->ui_saveload, 376, 300, 340, 268, 1);
            pv_fx += 2; pv_fy += 14; pv_w = 336; pv_h = 252;
        } else if (gen == 2) {
            nui_blit(&rt->screen, pv_fx, pv_fy, &rt->ui_saveload, 0, 248, 340, 268, 1);
            pv_fx += 2; pv_fy += 14; pv_w = 336; pv_h = 252;
        } else {
            ai6_ui_draw_rect(&rt->screen, pv_fx - 2, pv_fy - 2, pv_w + 4, pv_h + 4, 8, 12, 18, 225);
            ai6_ui_draw_border(&rt->screen, pv_fx - 2, pv_fy - 2, pv_w + 4, pv_h + 4, 65, 195, 225, 220);
        }

        if (hovered_slot >= 1 && hovered_slot <= 100 && rt->sl_slot_exists[hovered_slot]) {
            nui_ensure_sl_preview(rt, hovered_slot);
            if (rt->sl_preview_img.bgra) {
                nui_blit_scaled_opaque(&rt->screen, pv_fx, pv_fy, pv_w, pv_h, &rt->sl_preview_img);
            } else {
                ai6_ui_draw_rect(&rt->screen, pv_fx, pv_fy, pv_w, pv_h, 12, 16, 24, 215);
                nui_draw_utf8(rt, pv_fx + (pv_w - 84) / 2, pv_fy + pv_h / 2 - 10, 120, 18, "无缩略图", 170, 195, 210);
            }
            /* Subtle bottom caption overlay on preview */
            char cap[96];
            snprintf(cap, sizeof(cap), "No.%03d  %s", hovered_slot,
                     rt->sl_slot_label[hovered_slot][0] ? rt->sl_slot_label[hovered_slot] : "");
            ai6_ui_draw_rect(&rt->screen, pv_fx, pv_fy + pv_h - 24, pv_w, 24, 0, 0, 0, 165);
            nui_draw_utf8(rt, pv_fx + 8, pv_fy + pv_h - 20, pv_w - 16, 14, cap, 240, 248, 255);
        } else {
            ai6_ui_draw_rect(&rt->screen, pv_fx, pv_fy, pv_w, pv_h, 10, 14, 20, 210);
            nui_draw_utf8(rt, pv_fx + (pv_w - 76) / 2, pv_fy + pv_h / 2 - 10, 100, 18, "NO DATA", 145, 175, 195);
        }
    }

    /* QuickLoad pill right below preview frame when in Load mode and QFLAG/FLAG101 exists */
    if (!rt->sl_is_save && rt->sl_slot_exists[0]) {
        int qx = ox + 8, qy = oy + (is_hd ? 426 : 330), qw = is_hd ? 156 : 128, qh = 24;
        int qhov = nui_pt_in(rt->mouse_x, rt->mouse_y, qx, qy - 4, qw, qh + 8);
        ai6_ui_draw_rect(&rt->screen, qx, qy, qw, qh, qhov ? 225 : 22, qhov ? 135 : 128, qhov ? 25 : 162, 230);
        ai6_ui_draw_border(&rt->screen, qx, qy, qw, qh, 130, 225, 245, 200);
        nui_draw_utf8(rt, qx + 14, qy + 4, qw - 20, 14, "▶ 快速读档 (Q)", 255, 252, 248);
        if (rt->mouse_clicked && qhov) {
            rt->mouse_clicked = 0;
            rt->status_msg[0] = 0;
            if (ai6_runtime_load_slot(rt, AI6_SAVE_QUICKSAVE_SLOT) == 0) {
                snprintf(rt->status_msg, sizeof(rt->status_msg), "已读取快速存档");
                rt->status_timer = 2.4f;
                return;
            }
            if (!rt->status_msg[0]) {
                snprintf(rt->status_msg, sizeof(rt->status_msg), "读取快速存档失败");
                rt->status_timer = 2.6f;
            }
        }
    }

    /* Bottom-Right Cancel Button */
    int cx = ox + (is_hd ? 812 : 628);
    int cy = oy + (is_hd ? 736 : 576);
    int cbw = is_hd ? 212 : 172;
    int cbh = is_hd ? 32 : 24;
    if (W < 780) { cx = W - 120; cy = H - 28; cbw = 112; cbh = 24; }
    int chov = nui_pt_in(rt->mouse_x, rt->mouse_y, cx, cy - 10, cbw, cbh + 14);
    int cst = chov ? (rt->mouse_down ? 2 : 1) : 0;
    if (gen == 1) {
        nui_blit(&rt->screen, cx, cy, &rt->ui_saveload, 376, 584 + cst * 24, 172, 24, 1);
    } else if (gen == 2) {
        nui_blit(&rt->screen, cx, cy, &rt->ui_saveload, 0, 532 + cst * 24, 172, 24, 1);
    } else if (gen == 3 && is_hd) {
        nui_blit(&rt->screen, cx, cy, &rt->ui_saveload, 0, 662 + cst * 30, 212, 30, 1);
    } else {
        ai6_ui_draw_rect(&rt->screen, cx, cy, cbw, cbh, chov ? 230 : 185, chov ? 140 : 108, 28, 235);
        nui_draw_utf8(rt, cx + (cbw - 52) / 2, cy + 4, cbw - 8, 15, "Cancel", 255, 255, 255);
    }

    if ((rt->mouse_clicked && chov) || rt->mouse_rclicked || rt->key_cancel) {
        nui_close_save_load(rt);
    }
}

/* ============================================================================
 * 4. NATIVE OPTION / CONFIG MODE (OPTION MODE — Text / Sound / Display Tabs)
 * ============================================================================ */

static void nui_sync_audio(Ai6Runtime *rt) {
    if (!rt || !rt->audio) return;
    int bv = (rt->bgm_vol_pct * 127 + 50) / 100;
    int sv = (rt->se_vol_pct * 127 + 50) / 100;
    int vv = (rt->voice_vol_pct * 127 + 50) / 100;
    ai6_audio_set_volumes(rt->audio, bv, sv, vv);
    ai6_audio_set_enables(rt->audio, rt->bgm_on, rt->se_on, rt->voice_on);
}

static void nui_close_config(Ai6Runtime *rt) {
    rt->mouse_clicked = 0;
    rt->mouse_rclicked = 0;
    rt->key_cancel = 0;
    rt->ui_cfg_drag_id = -1;
    ai6_runtime_save_config(rt);
    int from_script = rt->config_from_script;
    rt->config_from_script = 0;
    if (from_script) {
        if (rt->extra_ret_mode != 0) ai6_ui_finish_extra_mode(rt);
        else rt->mode = AI6_MODE_RUNNING;
    } else {
        rt->mode = nui_safe_restore(rt);
    }
    rt->frame_dirty = 1;
}

/* True while slider `drag_key` is tapped or dragged. A press that starts on
 * the slider (`in_hit`) takes the drag; the drag follows the pointer after
 * that until the button is released. */
static int nui_slider_grab(Ai6Runtime *rt, int drag_key, int in_hit) {
    if (!((rt->mouse_down && (rt->ui_cfg_drag_id == drag_key || (rt->ui_cfg_drag_id < 0 && in_hit))) ||
          (rt->mouse_clicked && in_hit)))
        return 0;
    if (rt->mouse_down) rt->ui_cfg_drag_id = drag_key;
    if (rt->mouse_clicked && in_hit) rt->mouse_clicked = 0;
    return 1;
}

/* Interactive horizontal slider supporting BOTH tap & smooth finger drag */
static int nui_slider(Ai6Runtime *rt, int id, int x, int y, int w, int h,
                      int src_y_bar, int val, int vmin, int vmax, int *out_val,
                      uint8_t bar_r, uint8_t bar_g, uint8_t bar_b,
                      const char *lo_lbl, const char *hi_lbl, int has_cfg_sheet) {
    int track_x0 = x + 34;
    int track_w  = w - 70;
    if (track_w < 60) { track_x0 = x + 28; track_w = w - 56; }
    int in_hit = nui_pt_in(rt->mouse_x, rt->mouse_y, x - 4, y - 6, w + 8, h + 12);

    int changed = 0;
    if (nui_slider_grab(rt, id, in_hit)) {
        float t = (float)(rt->mouse_x - track_x0) / (float)track_w;
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;
        int nv = vmin + (int)lroundf(t * (float)(vmax - vmin));
        if (nv < vmin) nv = vmin;
        if (nv > vmax) nv = vmax;
        if (nv != val) {
            *out_val = nv;
            val = nv;
            changed = 1;
        }
    }

    float norm = (vmax > vmin) ? (float)(val - vmin) / (float)(vmax - vmin) : 0.0f;
    if (norm < 0.0f) norm = 0.0f;
    if (norm > 1.0f) norm = 1.0f;
    int knob_x = track_x0 + (int)lroundf(norm * (float)track_w);

    if (has_cfg_sheet) {
        nui_blit(&rt->screen, x, y, &rt->ui_config, 0, src_y_bar, 220, 24, 1);
        /* Native orange/yellow downward triangle pointer at (220, 660, 8x8) */
        nui_blit(&rt->screen, knob_x - 4, y + 2, &rt->ui_config, 220, 660, 8, 8, 1);
    } else {
        nui_draw_utf8(rt, x, y + 4, 34, 12, lo_lbl, 210, 232, 242);
        nui_draw_utf8(rt, track_x0 + track_w + 6, y + 4, 38, 12, hi_lbl, 210, 232, 242);
        int ty = y + h / 2 - 2;
        ai6_ui_draw_rect(&rt->screen, track_x0, ty, track_w, 4, 35, 50, 65, 220);
        int fill_w = knob_x - track_x0;
        if (fill_w > 0) ai6_ui_draw_rect(&rt->screen, track_x0, ty, fill_w, 4, bar_r, bar_g, bar_b, 245);
        ai6_ui_draw_rect(&rt->screen, knob_x - 4, ty - 5, 9, 14, 245, 165, 45, 255);
        ai6_ui_draw_border(&rt->screen, knob_x - 4, ty - 5, 9, 14, 255, 235, 160, 230);
    }
    return changed;
}

/* Native ON/OFF or numbered pill button */
static int nui_cfg_pill(Ai6Runtime *rt, int x, int y, int w, int h,
                        int sx, int sy_base, int sw, int sh,
                        int active, const char *fb_lbl, int has_cfg_sheet) {
    int hov = nui_pt_in(rt->mouse_x, rt->mouse_y, x - 2, y - 4, w + 4, h + 8);
    int st = active ? 2 : (hov ? 1 : 0);
    if (has_cfg_sheet) {
        nui_blit(&rt->screen, x, y, &rt->ui_config, sx, sy_base + st * sh, sw, sh, 1);
    } else {
        ai6_ui_draw_rect(&rt->screen, x, y, w, h,
                         active ? 28 : hov ? 24 : 18,
                         active ? 185 : hov ? 140 : 92,
                         active ? 225 : hov ? 175 : 124, 225);
        ai6_ui_draw_border(&rt->screen, x, y, w, h, 120, 225, 245, active ? 235 : 150);
        nui_draw_utf8(rt, x + (w - (int)strlen(fb_lbl) * 8) / 2, y + 4, w - 6, 13, fb_lbl,
                      active ? 255 : 235, active ? 210 : 245, active ? 65 : 255);
    }
    if (rt->mouse_clicked && hov) {
        rt->mouse_clicked = 0;
        return 1;
    }
    return 0;
}

static void nui_draw_cfg_panel_fb(Ai6Runtime *rt, int x, int y, int w, int h, const char *title) {
    ai6_ui_draw_rect(&rt->screen, x, y, w, 24, 18, 122, 152, 215);
    ai6_ui_draw_rect(&rt->screen, x, y + 24, w, h - 24, 8, 14, 22, 185);
    ai6_ui_draw_border(&rt->screen, x, y + 24, w, h - 24, 60, 190, 220, 195);
    nui_draw_utf8(rt, x + 10, y + 3, w - 16, 15, title, 245, 252, 255);
}

static void nui_config_reset_defaults(Ai6Runtime *rt) {
    rt->msg_box_r = 0;
    rt->msg_box_g = 0;
    rt->msg_box_b = 0;
    rt->msg_box_alpha = 168;
    rt->msg_speed = 80;
    rt->auto_speed = 50;
    rt->skip_unread = 0;
    rt->speed_mult = 1;
    rt->bgm_vol_pct = 85;
    rt->se_vol_pct = 90;
    rt->voice_vol_pct = 95;
    rt->bgm_on = 1;
    rt->se_on = 1;
    rt->voice_on = 1;
    nui_sync_audio(rt);
    ai6_runtime_save_config(rt);
    snprintf(rt->status_msg, sizeof(rt->status_msg), "已恢复默认设置");
    rt->status_timer = 1.8f;
}

/* ---- Gen 3 option screen (maro1 / maro2) ----
 * AI6WIN.exe draws this screen from fixed cells of config_p_b.akb (maro1
 * 0x442790, maro2 0x4436a0) and hit-tests it with config_00/01/02.area.
 * Its sliders run from 0 to 176 and the knob sits at the slider's x + value.
 * Controls without an ElfHub setting are drawn in the sheet's disabled row. */

#define CFG3_BTN_SY  957  /* button rows: normal, hover, active, disabled */
#define CFG3_BTN_H   28
#define CFG3_KNOB_SY 1159
#define CFG3_SLIDER_MAX 176

enum { CFG3_NORMAL, CFG3_HOVER, CFG3_ACTIVE, CFG3_DISABLED };

static int nui_cfg3_available(const Ai6Runtime *rt) {
    return (rt->profile == AI6_PROFILE_MARO1 || rt->profile == AI6_PROFILE_MARO2) &&
           rt->ui_config.bgra && rt->ui_config.w == 960 && rt->ui_config.h >= 1279 &&
           rt->ui_cfg_area[0].count > 0 && rt->ui_cfg_area[1].count > 0 &&
           rt->ui_cfg_area[2].count > 0 && rt->screen.w >= 1024 && rt->screen.h >= 768;
}

/* Slider position to a setting in [lo, hi], truncating like the original's
 * (int)(t * 255 / 176.0) (maro1 0x443700), and back. Rounding up on the way
 * back makes from(to(v)) == v. */
static int nui_cfg3_from_slider(int t, int lo, int hi) {
    return lo + t * (hi - lo) / CFG3_SLIDER_MAX;
}

static int nui_cfg3_to_slider(int v, int lo, int hi) {
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return ((v - lo) * CFG3_SLIDER_MAX + (hi - lo) - 1) / (hi - lo);
}

/* Store v in *field; returns 1 if that changed it. */
static int nui_cfg3_set(int *field, int v) {
    if (*field == v) return 0;
    *field = v;
    return 1;
}

static int nui_cfg3_clicked(Ai6Runtime *rt, int32_t hov_id, int id) {
    if (!rt->mouse_clicked || hov_id != id) return 0;
    rt->mouse_clicked = 0;
    return 1;
}

/* Returns the slider position under the mouse while slider `id` is clicked or
 * dragged, else -1. `x0` is the screen x of position 0 (knob centre). */
static int nui_cfg3_slider_input(Ai6Runtime *rt, int ox, int32_t hov_id, int drag_key, int id, int x0) {
    if (!nui_slider_grab(rt, drag_key, hov_id == id)) return -1;
    int t = rt->mouse_x - ox - x0;
    return t < 0 ? 0 : t > CFG3_SLIDER_MAX ? CFG3_SLIDER_MAX : t;
}

static void nui_cfg3_button(Ai6Runtime *rt, int ox, int oy, int x, int y, int w, int sx,
                            int active, int enabled, int hovered) {
    int row = !enabled ? CFG3_DISABLED : active ? CFG3_ACTIVE : hovered ? CFG3_HOVER : CFG3_NORMAL;
    nui_blit(&rt->screen, ox + x, oy + y, &rt->ui_config, sx, CFG3_BTN_SY + row * CFG3_BTN_H,
             w, CFG3_BTN_H, 1);
}

static void nui_cfg3_knob(Ai6Runtime *rt, int x, int y, int dragging) {
    nui_blit(&rt->screen, x, y, &rt->ui_config, dragging ? 276 : 264, CFG3_KNOB_SY, 12, 10, 1);
}

/* ON at x (area id base + 1), OFF at x + 86 (id base), slider at x + 180
 * (id base + 2); maro1 0x4437f0. `knob` < 0 draws the slider without a knob. */
static void nui_cfg3_row(Ai6Runtime *rt, int ox, int oy, int x, int y, int bar_sy, int base_id,
                         int32_t hov_id, int on, int knob, int enabled, int drag_key) {
    nui_cfg3_button(rt, ox, oy, x, y, 76, 0, on, enabled, hov_id == base_id + 1);
    nui_cfg3_button(rt, ox, oy, x + 86, y, 76, 76, !on, enabled, hov_id == base_id);
    nui_blit(&rt->screen, ox + x + 180, oy + y + 4, &rt->ui_config, 0, bar_sy, 264, 20, 1);
    if (enabled && on && knob >= 0)
        nui_cfg3_knob(rt, ox + x + 218 + knob, oy + y + 1, rt->ui_cfg_drag_id == drag_key);
}

/* A row with no ElfHub setting behind it. */
static void nui_cfg3_disabled_row(Ai6Runtime *rt, int ox, int oy, int x, int y, int bar_sy) {
    nui_cfg3_row(rt, ox, oy, x, y, bar_sy, -1, -1, 0, -1, 0, -1);
}

static void nui_cfg3_disabled_onoff(Ai6Runtime *rt, int ox, int oy, int x, int y) {
    nui_cfg3_button(rt, ox, oy, x, y, 76, 0, 0, 0, 0);
    nui_cfg3_button(rt, ox, oy, x + 86, y, 76, 76, 0, 0, 0);
}

static void nui_cfg3_panel(Ai6Runtime *rt, int ox, int oy, int y, int sx, int sy, int h) {
    nui_blit(&rt->screen, ox + 513, oy + y, &rt->ui_config, sx, sy, 480, h, 1);
}

static int nui_cfg3_text_page(Ai6Runtime *rt, int ox, int oy, int32_t hov_id) {
    int changed = 0;
    nui_cfg3_panel(rt, ox, oy, 57, 480, 123, 204);
    nui_cfg3_panel(rt, ox, oy, 271, 480, 327, 76);
    nui_cfg3_panel(rt, ox, oy, 357, 480, 403, 76);
    nui_cfg3_panel(rt, ox, oy, 443, 480, 479, 76);

    /* Red, green, blue, then transparency; maro1 0x441de0 */
    uint8_t *rgb[3] = { &rt->msg_box_r, &rt->msg_box_g, &rt->msg_box_b };
    for (int i = 0; i < 4; i++) {
        int t = nui_cfg3_slider_input(rt, ox, hov_id, i, i, 692);
        if (t >= 0 && i < 3) {
            int c = nui_cfg3_from_slider(t, 0, 255);
            if (c != *rgb[i]) { *rgb[i] = (uint8_t)c; changed = 1; }
        } else if (t >= 0) {
            int a = nui_cfg3_from_slider(CFG3_SLIDER_MAX - t, 0, 255);
            if (a < 25) a = 25;
            if (a != rt->msg_box_alpha) { rt->msg_box_alpha = a; changed = 1; }
        }
        int cur = i < 3 ? nui_cfg3_to_slider(*rgb[i], 0, 255)
                        : CFG3_SLIDER_MAX - nui_cfg3_to_slider(rt->msg_box_alpha, 0, 255);
        nui_blit(&rt->screen, ox + 648, oy + 100 + 29 * i, &rt->ui_config, 0, 1159 + 20 * i, 264, 20, 1);
        nui_cfg3_knob(rt, ox + 686 + cur, oy + 97 + 29 * i, rt->ui_cfg_drag_id == i);
    }
    ai6_ui_draw_rect(&rt->screen, ox + 527, oy + 217, 452, 34,
                     rt->msg_box_r, rt->msg_box_g, rt->msg_box_b, (uint8_t)rt->msg_box_alpha);

    /* Message speed: OFF shows the whole message at once (msg_speed >= 95). */
    int typing = rt->msg_speed < 95;
    if (nui_cfg3_clicked(rt, hov_id, 257)) {
        if (!typing) changed |= nui_cfg3_set(&rt->msg_speed, 80);
    } else if (nui_cfg3_clicked(rt, hov_id, 256)) {
        changed |= nui_cfg3_set(&rt->msg_speed, 100);
    } else if (typing) {
        int t = nui_cfg3_slider_input(rt, ox, hov_id, 258, 258, 754);
        if (t >= 0) changed |= nui_cfg3_set(&rt->msg_speed, nui_cfg3_from_slider(t, 10, 94));
    }
    typing = rt->msg_speed < 95;
    nui_cfg3_row(rt, ox, oy, 530, 307, 1239, 256, hov_id, typing,
                 nui_cfg3_to_slider(rt->msg_speed, 10, 94), 1, 258);

    /* Read skip: ON skips read text only. ElfHub has no skip speed. */
    if (nui_cfg3_clicked(rt, hov_id, 513)) changed |= nui_cfg3_set(&rt->skip_unread, 0);
    else if (nui_cfg3_clicked(rt, hov_id, 512)) changed |= nui_cfg3_set(&rt->skip_unread, 1);
    nui_cfg3_row(rt, ox, oy, 530, 393, 1239, 512, hov_id, !rt->skip_unread, -1, 1, 514);

    /* Auto mode: the live toggle, which is not saved; its speed is. */
    if (nui_cfg3_clicked(rt, hov_id, 769)) ai6_runtime_set_auto(rt, 1);
    else if (nui_cfg3_clicked(rt, hov_id, 768)) ai6_runtime_set_auto(rt, 0);
    else if (rt->auto_mode) {
        int t = nui_cfg3_slider_input(rt, ox, hov_id, 770, 770, 754);
        if (t >= 0) changed |= nui_cfg3_set(&rt->auto_speed, nui_cfg3_from_slider(t, 0, 100));
    }
    nui_cfg3_row(rt, ox, oy, 530, 479, 1239, 768, hov_id, rt->auto_mode != 0,
                 nui_cfg3_to_slider(rt->auto_speed, 0, 100), 1, 770);
    return changed;
}

static int nui_cfg3_sound_page(Ai6Runtime *rt, int ox, int oy, int32_t hov_id) {
    int changed = 0;
    nui_cfg3_panel(rt, ox, oy, 57, 0, 123, 76);
    nui_cfg3_panel(rt, ox, oy, 143, 0, 199, 76);
    nui_cfg3_panel(rt, ox, oy, 229, 0, 275, 76);
    nui_cfg3_panel(rt, ox, oy, 315, 0, 351, 133);
    if (rt->profile == AI6_PROFILE_MARO2)
        nui_cfg3_panel(rt, ox, oy, 458, 0, 484, 133); /* per-character voice; maro2 0x4436a0 */

    /* Music, effects, H-scene effects, voice. ElfHub has no separate H-scene volume. */
    struct { int *on; int *vol; } rows[4] = {
        { &rt->bgm_on, &rt->bgm_vol_pct },
        { &rt->se_on, &rt->se_vol_pct },
        { NULL, NULL },
        { &rt->voice_on, &rt->voice_vol_pct },
    };
    for (int i = 0; i < 4; i++) {
        int base = i * 256, y = 93 + i * 86;
        if (!rows[i].on) {
            nui_cfg3_disabled_row(rt, ox, oy, 530, y, 1259);
            continue;
        }
        int drag_key = (1 << 12) | (base + 2);
        if (nui_cfg3_clicked(rt, hov_id, base + 1)) changed |= nui_cfg3_set(rows[i].on, 1);
        else if (nui_cfg3_clicked(rt, hov_id, base)) changed |= nui_cfg3_set(rows[i].on, 0);
        else if (*rows[i].on) {
            int t = nui_cfg3_slider_input(rt, ox, hov_id, drag_key, base + 2, 754);
            if (t >= 0) changed |= nui_cfg3_set(rows[i].vol, nui_cfg3_from_slider(t, 0, 100));
        }
        nui_cfg3_row(rt, ox, oy, 530, y, 1259, base, hov_id, *rows[i].on != 0,
                     nui_cfg3_to_slider(*rows[i].vol, 0, 100), 1, drag_key);
    }
    /* Stop voice on click, and maro2's per-character voice toggles */
    nui_cfg3_disabled_onoff(rt, ox, oy, 814, 402);
    if (rt->profile == AI6_PROFILE_MARO2) {
        nui_cfg3_disabled_onoff(rt, ox, oy, 814, 498);
        nui_cfg3_disabled_onoff(rt, ox, oy, 814, 538);
    }
    return changed;
}

static int nui_cfg3_display_page(Ai6Runtime *rt, int ox, int oy, int32_t hov_id) {
    int changed = 0;
    nui_cfg3_panel(rt, ox, oy, 57, 480, 555, 76);
    nui_cfg3_panel(rt, ox, oy, 143, 480, 631, 174);
    nui_cfg3_panel(rt, ox, oy, 327, 480, 805, 76);

    /* Screen effect speed normal / fast / none, mapped onto ElfHub's 1x..4x. */
    static const int k_mult[3] = { 1, 2, 4 };
    for (int k = 0; k < 3; k++) {
        if (nui_cfg3_clicked(rt, hov_id, k)) changed |= nui_cfg3_set(&rt->speed_mult, k_mult[k]);
    }
    int sel = rt->speed_mult <= 1 ? 0 : rt->speed_mult >= 4 ? 2 : 1;
    for (int k = 0; k < 3; k++)
        nui_cfg3_button(rt, ox, oy, 530 + 86 * k, 93, 76, 152 + 76 * k, sel == k, 1, hov_id == k);

    /* Animation, the pre-Vista flicker workaround, and the system screen's
     * first page have no ElfHub setting. */
    nui_cfg3_disabled_onoff(rt, ox, oy, 814, 179);
    nui_cfg3_disabled_onoff(rt, ox, oy, 814, 274);
    for (int k = 0; k < 3; k++)
        nui_cfg3_button(rt, ox, oy, 530 + 138 * k, 363, 128, 380 + 128 * k, 0, 0, 0);
    return changed;
}

static void nui_update_draw_config_gen3(Ai6Runtime *rt) {
    if (!rt->mouse_down) {
        /* The release that ends a slider drag is not a click on what lies under it. */
        if (rt->ui_cfg_drag_id >= 0) rt->mouse_clicked = 0;
        rt->ui_cfg_drag_id = -1;
    }
    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 1024) / 2, oy = (H - 768) / 2;
    if (rt->ui_config_tab < 0 || rt->ui_config_tab > 2) rt->ui_config_tab = 0;

    ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 0, 0, 0, 132);
    if (nui_draw_handle_sidebar(rt, ox, oy, 1, 0)) return;

    int32_t hov_id = -1;
    ai6_area_hit(&rt->ui_cfg_area[rt->ui_config_tab], rt->mouse_x - ox, rt->mouse_y - oy, &hov_id);
    for (int t = 0; t < 3; t++) {
        if (nui_cfg3_clicked(rt, hov_id, 3584 + t) && t != rt->ui_config_tab) {
            rt->ui_config_tab = t;
            rt->ui_cfg_drag_id = -1;
        }
    }
    int tab = rt->ui_config_tab;

    nui_blit(&rt->screen, ox, oy, &rt->ui_config, 0, 0, 368, 33, 1);
    for (int t = 0; t < 3; t++) {
        int row = t == tab ? 2 : hov_id == 3584 + t ? 1 : 0;
        nui_blit(&rt->screen, ox + 463 + 177 * t, oy, &rt->ui_config, t * 207, 33 + row * 30, 207, 30, 1);
    }

    int changed = tab == 0 ? nui_cfg3_text_page(rt, ox, oy, hov_id)
                : tab == 1 ? nui_cfg3_sound_page(rt, ox, oy, hov_id)
                           : nui_cfg3_display_page(rt, ox, oy, hov_id);
    if (changed) {
        if (tab == 1) nui_sync_audio(rt);
        ai6_runtime_save_config(rt);
    }

    /* OK, Default, Cancel; Cancel reuses the tab strip's fourth cell. */
    static const int k_btn_sx[3] = { 0, 207, 621 };
    static const int k_btn_sy[3] = { 1069, 1069, 33 };
    for (int b = 0; b < 3; b++) {
        int hov = hov_id == 3328 + b;
        int row = hov ? (rt->mouse_down ? 2 : 1) : 0;
        nui_blit(&rt->screen, ox + 463 + 177 * b, oy + 738, &rt->ui_config,
                 k_btn_sx[b], k_btn_sy[b] + row * 30, 207, 30, 1);
    }
    if (nui_cfg3_clicked(rt, hov_id, 3329)) {
        nui_config_reset_defaults(rt);
    } else if (nui_cfg3_clicked(rt, hov_id, 3328) || nui_cfg3_clicked(rt, hov_id, 3330) ||
               rt->mouse_rclicked || rt->key_cancel) {
        nui_close_config(rt);
    }
}

void ai6_ui_update_draw_config_native(Ai6Runtime *rt) {
    if (!rt) return;
    nui_ensure_skin(rt);
    if (nui_cfg3_available(rt)) {
        nui_update_draw_config_gen3(rt);
        return;
    }
    if (!rt->mouse_down) rt->ui_cfg_drag_id = -1;

    int W = rt->screen.w, H = rt->screen.h;
    int has_std_cfg = (rt->ui_config.bgra && rt->ui_config.w == 752 && rt->ui_config.h >= 948 && W >= 780 && H >= 580);
    int is_hd = (rt->ui_skin_gen == 3 && W >= 1024 && H >= 768);
    int cw = is_hd ? 1024 : 800;
    int ch = is_hd ? 768 : 600;
    int ox = (W - cw) / 2;
    int oy = (H - ch) / 2;
    if (ox < 0) ox = 0;
    if (oy < 0) oy = 0;

    if (rt->ui_config_tab < 0 || rt->ui_config_tab > 2) rt->ui_config_tab = 0;

    /* 50% translucent black dim backdrop over live scene (so game CG shines through!) */
    ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 0, 0, 0, 132);

    /* Shared left system sidebar (Option highlighted) */
    if (nui_draw_handle_sidebar(rt, ox, oy, is_hd, 0)) {
        return;
    }

    /* Top-left OPTION MODE header */
    if (has_std_cfg) {
        nui_blit(&rt->screen, ox, oy, &rt->ui_config, 0, 0, 240, 28, 1);
    } else if (is_hd && rt->ui_config.bgra && rt->ui_config.w >= 900) {
        nui_blit(&rt->screen, ox, oy, &rt->ui_config, 0, 0, 300, 36, 1);
    } else {
        ai6_ui_draw_rect(&rt->screen, ox, oy, 220, 28, 16, 108, 138, 220);
        nui_draw_utf8(rt, ox + 12, oy + 4, 200, 20, "OPTION MODE", 245, 252, 255);
    }

    /* Top 3 category tabs (text | sound | display) */
    static const char *k_tabs[3] = { "text", "sound", "display" };
    for (int t = 0; t < 3; t++) {
        int tx = has_std_cfg ? (ox + 332 + t * 148) : (ox + (cw - 450) + t * 148);
        int ty = oy;
        int tw = 172, th = 24;
        if (W < 780) { tw = (W - 220) / 3; tx = 210 + t * tw; }
        int sel = (t == rt->ui_config_tab);
        int hov = nui_pt_in(rt->mouse_x, rt->mouse_y, tx + 10, ty, tw - 20, th + 12);
        int st = sel ? 2 : (hov ? 1 : 0);
        if (has_std_cfg) {
            nui_blit(&rt->screen, tx, ty, &rt->ui_config, t * 172, 28 + st * 24, 172, 24, 1);
        } else {
            ai6_ui_draw_rect(&rt->screen, tx, ty, tw - 4, th,
                             sel ? 28 : hov ? 24 : 14,
                             sel ? 185 : hov ? 140 : 92,
                             sel ? 225 : hov ? 175 : 122, 225);
            nui_draw_utf8(rt, tx + (tw - 54) / 2, ty + 4, tw - 12, 15, k_tabs[t],
                          sel ? 255 : 238, sel ? 205 : 246, sel ? 50 : 255);
        }
        if (rt->mouse_clicked && hov) {
            rt->mouse_clicked = 0;
            rt->ui_config_tab = t;
            rt->ui_cfg_drag_id = -1;
        }
    }

    int px = has_std_cfg ? (ox + 400) : (is_hd ? (ox + 460) : (W >= 780 ? (ox + 390) : (W * 38 / 100)));
    int pw = has_std_cfg ? 376 : (is_hd ? 520 : (W - px - 16));
    if (pw < 320) pw = 320;
    int py0 = oy + (is_hd ? 56 : 44);

    int audio_changed = 0;
    int cfg_changed = 0;

    if (rt->ui_config_tab == 0) {
        /* ===== TAB 0: TEXT (Exact match to PC OPTION MODE screenshot!) ===== */
        /* 1. 对话窗口 (Message Window: R, G, B, Alpha + live preview) */
        if (has_std_cfg) {
            nui_blit(&rt->screen, px, py0, &rt->ui_config, 376, 100, 376, 168, 1);
        } else {
            nui_draw_cfg_panel_fb(rt, px, py0, pw, 172, "对话窗口");
            nui_draw_utf8(rt, px + 44, py0 + 32, 70, 14, "红",     240, 248, 255);
            nui_draw_utf8(rt, px + 44, py0 + 56, 70, 14, "绿",     240, 248, 255);
            nui_draw_utf8(rt, px + 44, py0 + 80, 70, 14, "蓝",     240, 248, 255);
            nui_draw_utf8(rt, px + 30, py0 + 104, 70, 14, "透明度", 240, 248, 255);
        }
        int sl_x = has_std_cfg ? (ox + 552) : (px + 126);
        int sl_w = has_std_cfg ? 220 : (pw - 138);
        int r_val = (int)rt->msg_box_r;
        int g_val = (int)rt->msg_box_g;
        int b_val = (int)rt->msg_box_b;
        int a_val = rt->msg_box_alpha;
        if (nui_slider(rt, 0, sl_x, py0 + 30, sl_w, 24, 660, r_val, 0, 255, &r_val, 235, 70, 70, "min", "max", has_std_cfg)) {
            rt->msg_box_r = (uint8_t)r_val; cfg_changed = 1;
        }
        if (nui_slider(rt, 1, sl_x, py0 + 54, sl_w, 24, 684, g_val, 0, 255, &g_val, 70, 225, 95, "min", "max", has_std_cfg)) {
            rt->msg_box_g = (uint8_t)g_val; cfg_changed = 1;
        }
        if (nui_slider(rt, 2, sl_x, py0 + 78, sl_w, 24, 708, b_val, 0, 255, &b_val, 75, 145, 245, "min", "max", has_std_cfg)) {
            rt->msg_box_b = (uint8_t)b_val; cfg_changed = 1;
        }
        if (nui_slider(rt, 3, sl_x, py0 + 102, sl_w, 24, 732, a_val, 25, 255, &a_val, 95, 225, 245, "min", "max", has_std_cfg)) {
            rt->msg_box_alpha = a_val; cfg_changed = 1;
        }
        /* Live message window preview strip inside panel */
        ai6_ui_draw_rect(&rt->screen, px + 14, py0 + 132, pw - 28, 28,
                         rt->msg_box_r, rt->msg_box_g, rt->msg_box_b, (uint8_t)rt->msg_box_alpha);
        nui_draw_utf8(rt, px + 24, py0 + 137, pw - 48, 15, "对话窗口颜色与透明度实时预览", 248, 248, 252);

        /* 2. 对话显示速度 (Text Speed) */
        int p2y = py0 + 172;
        if (has_std_cfg) {
            nui_blit(&rt->screen, px, p2y, &rt->ui_config, 0, 228, 376, 60, 1);
        } else {
            nui_draw_cfg_panel_fb(rt, px, p2y, pw, 62, "对话显示速度");
        }
        int spd = rt->msg_speed;
        if (nui_slider(rt, 4, sl_x, p2y + 28, sl_w, 24, 756, spd, 10, 100, &spd, 85, 220, 245, "slow", "fast", has_std_cfg)) {
            rt->msg_speed = spd; cfg_changed = 1;
        }

        /* 3. 已读跳过 (Skip Read Only ON / All OFF) */
        int p3y = p2y + 64;
        if (has_std_cfg) {
            nui_blit(&rt->screen, px, p3y, &rt->ui_config, 376, 268, 376, 60, 1);
        } else {
            nui_draw_cfg_panel_fb(rt, px, p3y, pw, 62, "已读跳过");
        }
        int rx = px + pw - 144;
        if (nui_cfg_pill(rt, rx, p3y + 28, 64, 24, 0, 780, 64, 24, !rt->skip_unread, "ON", has_std_cfg)) {
            rt->skip_unread = 0; cfg_changed = 1;
        }
        if (nui_cfg_pill(rt, rx + 68, p3y + 28, 64, 24, 64, 780, 64, 24, rt->skip_unread != 0, "OFF", has_std_cfg)) {
            rt->skip_unread = 1; cfg_changed = 1;
        }

        /* 4. 自动阅读 (Auto Read ON/OFF + Speed) */
        int p4y = p3y + 64;
        if (has_std_cfg) {
            nui_blit(&rt->screen, px, p4y, &rt->ui_config, 0, 288, 376, 60, 1);
        } else {
            nui_draw_cfg_panel_fb(rt, px, p4y, pw, 62, "自动阅读");
        }
        if (nui_cfg_pill(rt, px + 12, p4y + 28, 64, 24, 0, 780, 64, 24, rt->auto_mode != 0, "ON", has_std_cfg)) {
            rt->auto_mode = 1; cfg_changed = 1;
        }
        if (nui_cfg_pill(rt, px + 80, p4y + 28, 64, 24, 64, 780, 64, 24, !rt->auto_mode, "OFF", has_std_cfg)) {
            rt->auto_mode = 0; cfg_changed = 1;
        }
        int aspd = rt->auto_speed;
        if (nui_slider(rt, 5, sl_x, p4y + 28, sl_w, 24, 756, aspd, 0, 100, &aspd, 85, 220, 245, "slow", "fast", has_std_cfg)) {
            rt->auto_speed = aspd; cfg_changed = 1;
        }
    } else if (rt->ui_config_tab == 1) {
        /* ===== TAB 1: SOUND (BGM / SE / Voice ON/OFF + Volume Sliders) ===== */
        int sl_x = has_std_cfg ? (ox + 552) : (px + 154);
        int sl_w = has_std_cfg ? 220 : (pw - 166);
        struct {
            const char *name;
            int sx, sy;
            int *on_ptr;
            int *vol_ptr;
            int drag_id;
        } rows[3] = {
            { "音乐 (BGM)",  376, 328, &rt->bgm_on,   &rt->bgm_vol_pct,   10 },
            { "音效 (SE)",     0, 348, &rt->se_on,    &rt->se_vol_pct,    11 },
            { "语音 (VOICE)", 376, 392, &rt->voice_on, &rt->voice_vol_pct, 12 }
        };
        for (int i = 0; i < 3; i++) {
            int ry = py0 + i * 74;
            if (has_std_cfg) {
                nui_blit(&rt->screen, px, ry, &rt->ui_config, rows[i].sx, rows[i].sy, 376, 64, 1);
            } else {
                nui_draw_cfg_panel_fb(rt, px, ry, pw, 66, rows[i].name);
            }
            if (nui_cfg_pill(rt, px + 12, ry + 30, 64, 24, 0, 780, 64, 24, *rows[i].on_ptr != 0, "ON", has_std_cfg)) {
                *rows[i].on_ptr = 1; audio_changed = 1; cfg_changed = 1;
            }
            if (nui_cfg_pill(rt, px + 80, ry + 30, 64, 24, 64, 780, 64, 24, *rows[i].on_ptr == 0, "OFF", has_std_cfg)) {
                *rows[i].on_ptr = 0; audio_changed = 1; cfg_changed = 1;
            }
            int v = *rows[i].vol_ptr;
            if (nui_slider(rt, rows[i].drag_id, sl_x, ry + 30, sl_w, 24, 732, v, 0, 100, &v, 85, 220, 245, "min", "max", has_std_cfg)) {
                *rows[i].vol_ptr = v; audio_changed = 1; cfg_changed = 1;
            }
        }
    } else {
        /* ===== TAB 2: DISPLAY (Speed Multiplier 1x..4x + Dialog Hints) ===== */
        if (has_std_cfg) {
            nui_blit(&rt->screen, px, py0, &rt->ui_config, 376, 520, 376, 60, 1);
        } else {
            nui_draw_cfg_panel_fb(rt, px, py0, pw, 64, "画面效果速度 / 快进倍率");
        }
        static const char *k_mult_lbl[4] = { "1x", "2x", "3x", "4x" };
        for (int k = 1; k <= 4; k++) {
            int bx = px + 88 + (k - 1) * 68;
            int pill_sx = 344 + (k - 1) * 60;
            if (nui_cfg_pill(rt, bx, py0 + 28, 60, 24, pill_sx, 876, 60, 24,
                             rt->speed_mult == k, k_mult_lbl[k - 1], has_std_cfg)) {
                rt->speed_mult = k;
                cfg_changed = 1;
            }
        }
        /* Helpful tip box */
        int tip_y = py0 + 76;
        ai6_ui_draw_rect(&rt->screen, px, tip_y, pw, 84, 8, 14, 22, 180);
        ai6_ui_draw_border(&rt->screen, px, tip_y, pw, 84, 65, 190, 220, 165);
        nui_draw_utf8(rt, px + 14, tip_y + 14, pw - 28, 14, "操作提示：", 120, 230, 250);
        nui_draw_utf8(rt, px + 14, tip_y + 38, pw - 28, 13, "· 直接滑动或点击进度条可实时调节参数", 230, 240, 248);
        nui_draw_utf8(rt, px + 14, tip_y + 58, pw - 28, 13, "· 左侧栏可直接切换 存读档 / 回看 / 标题 / 退出", 230, 240, 248);
    }

    if (audio_changed) nui_sync_audio(rt);
    if (cfg_changed) ai6_runtime_save_config(rt);

    /* Bottom Action Bar: OK | Default | Cancel */
    int by = oy + (is_hd ? 736 : 576);
    int b_h = is_hd ? 32 : 24;
    int ok_x  = has_std_cfg ? (ox + 332) : (ox + cw - 468);
    int def_x = has_std_cfg ? (ox + 480) : (ox + cw - 320);
    int can_x = has_std_cfg ? (ox + 628) : (ox + cw - 172);
    int bw = 172;
    if (W < 780) { bw = 100; can_x = W - 108; def_x = can_x - 106; ok_x = def_x - 106; by = H - 28; }

    int ok_hov  = nui_pt_in(rt->mouse_x, rt->mouse_y, ok_x  + 10, by - 10, bw - 20, b_h + 14);
    int def_hov = nui_pt_in(rt->mouse_x, rt->mouse_y, def_x + 10, by - 10, bw - 20, b_h + 14);
    int can_hov = nui_pt_in(rt->mouse_x, rt->mouse_y, can_x + 10, by - 10, bw - 20, b_h + 14);
    int ok_st  = ok_hov  ? (rt->mouse_down ? 2 : 1) : 0;
    int def_st = def_hov ? (rt->mouse_down ? 2 : 1) : 0;
    int can_st = can_hov ? (rt->mouse_down ? 2 : 1) : 0;

    if (has_std_cfg) {
        nui_blit(&rt->screen, ok_x,  by, &rt->ui_config, 0,   876 + ok_st  * 24, 172, 24, 1);
        nui_blit(&rt->screen, def_x, by, &rt->ui_config, 172, 876 + def_st * 24, 172, 24, 1);
        nui_blit(&rt->screen, can_x, by, &rt->ui_config, 516, 28  + can_st * 24, 172, 24, 1);
    } else {
        ai6_ui_draw_rect(&rt->screen, ok_x,  by, bw - 8, b_h, ok_hov ? 30 : 18, ok_hov ? 180 : 122, ok_hov ? 215 : 155, 230);
        ai6_ui_draw_rect(&rt->screen, def_x, by, bw - 8, b_h, def_hov ? 30 : 18, def_hov ? 180 : 122, def_hov ? 215 : 155, 230);
        ai6_ui_draw_rect(&rt->screen, can_x, by, bw - 8, b_h, can_hov ? 230 : 185, can_hov ? 140 : 108, 28, 235);
        nui_draw_utf8(rt, ok_x  + (bw - 36) / 2, by + 4, bw - 12, 15, "O K",     255, 255, 255);
        nui_draw_utf8(rt, def_x + (bw - 56) / 2, by + 4, bw - 12, 15, "Default", 255, 255, 255);
        nui_draw_utf8(rt, can_x + (bw - 52) / 2, by + 4, bw - 12, 15, "Cancel",  255, 255, 255);
    }

    if (rt->mouse_clicked && def_hov) {
        rt->mouse_clicked = 0;
        nui_config_reset_defaults(rt);
    } else if ((rt->mouse_clicked && (ok_hov || can_hov)) || rt->mouse_rclicked || rt->key_cancel) {
        nui_close_config(rt);
    }
}

/* ============================================================================
 * 5. NATIVE BACKLOG UI (backlog_p.rmt / backlog_p.akb / backlog_p_b.akb)
 * ============================================================================ */

void ai6_ui_update_draw_backlog_native(Ai6Runtime *rt) {
    if (!rt) return;
    nui_ensure_skin(rt);
    if (!rt->mouse_down) rt->ui_backlog_drag = 0;

    int W = rt->screen.w, H = rt->screen.h;
    int has_bl_800 = (rt->ui_backlog.bgra && rt->ui_backlog.w == 800 && rt->ui_backlog.h == 600 && W >= 780 && H >= 580);
    int has_bl_hd  = (rt->ui_backlog.bgra && rt->ui_backlog.w >= 1000 && rt->ui_backlog.h >= 750 && W >= 1024 && H >= 768);
    int cw = has_bl_hd ? 1024 : (has_bl_800 ? 800 : W);
    int ch = has_bl_hd ? 768 : (has_bl_800 ? 600 : H);
    int ox = (W - cw) / 2;
    int oy = (H - ch) / 2;
    if (ox < 0) ox = 0;
    if (oy < 0) oy = 0;

    /* 50% translucent dim backdrop */
    ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 0, 0, 0, 145);

    int visible_rows = 6;
    int max_sc = (rt->backlog_count > visible_rows) ? (rt->backlog_count - visible_rows) : 0;

    /* Scrollbar geometry */
    int sb_x = ox + cw - (has_bl_hd ? 42 : 32);
    int btn_sz = has_bl_hd ? 30 : 24;
    int up_x = sb_x + 4, up_y = oy + 4;
    int dn_x = sb_x + 4, dn_y = oy + ch - btn_sz - 4;
    int tr_y0 = up_y + btn_sz + 4;
    int tr_y1 = dn_y - btn_sz - 4;
    if (tr_y1 < tr_y0 + 1) tr_y1 = tr_y0 + 1;

    int up_hov = nui_pt_in(rt->mouse_x, rt->mouse_y, sb_x - 6, oy, cw - (sb_x - ox) + 6, btn_sz + 14);
    int dn_hov = nui_pt_in(rt->mouse_x, rt->mouse_y, sb_x - 6, dn_y - 10, cw - (sb_x - ox) + 6, btn_sz + 14);
    int tr_hov = nui_pt_in(rt->mouse_x, rt->mouse_y, sb_x - 6, tr_y0, cw - (sb_x - ox) + 6, (dn_y - 10) - tr_y0);

    if (rt->wheel_delta > 0 || rt->key_up || (rt->mouse_clicked && up_hov)) {
        rt->backlog_scroll += (rt->mouse_clicked && up_hov) ? 3 : 1;
        if (rt->mouse_clicked && up_hov) rt->mouse_clicked = 0;
    }
    if (rt->wheel_delta < 0 || rt->key_down || (rt->mouse_clicked && dn_hov)) {
        rt->backlog_scroll -= (rt->mouse_clicked && dn_hov) ? 3 : 1;
        if (rt->mouse_clicked && dn_hov) rt->mouse_clicked = 0;
    }
    if (max_sc > 0 && rt->mouse_down && (rt->ui_backlog_drag || tr_hov)) {
        rt->ui_backlog_drag = 1;
        float t = (float)(rt->mouse_y - tr_y0 - btn_sz / 2) / (float)(tr_y1 - tr_y0);
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;
        /* Top of track = oldest (max_sc), bottom of track = newest (0) */
        rt->backlog_scroll = (int)lroundf((1.0f - t) * (float)max_sc);
    }
    if (rt->backlog_scroll < 0) rt->backlog_scroll = 0;
    if (rt->backlog_scroll > max_sc) rt->backlog_scroll = max_sc;

    /* Draw 6 visible message rows */
    int row_w = sb_x - ox;
    int row_h = ch / visible_rows;
    int text_fsz = has_bl_hd ? 22 : (row_h >= 96 ? 19 : 16);
    int text_lh  = text_fsz + 6;
    int show = (rt->backlog_count < visible_rows) ? rt->backlog_count : visible_rows;
    int start_slot = visible_rows - show; /* bottom-align newest entries like PC CBacklog */

    /* Bottom-right subtle floating Return pill (for effortless 1-tap exit on mobile!) */
    int ret_w = 82, ret_h = 28;
    int ret_x = sb_x - ret_w - 8;
    int ret_y = oy + ch - ret_h - 6;
    int ret_hov = nui_pt_in(rt->mouse_x, rt->mouse_y, ret_x - 4, ret_y - 4, ret_w + 8, ret_h + 8);

    for (int i = 0; i < show; i++) {
        int slot = start_slot + i;
        int age = rt->backlog_scroll + (show - 1 - i);
        int idx = (rt->backlog_head - 1 - age + AI6_MAX_BACKLOG * 2) % AI6_MAX_BACKLOG;
        const Ai6BacklogItem *it = &rt->backlog[idx];
        int ry = oy + slot * row_h;
        int has_v = (it->voice[0] != 0);
        int hov = !ret_hov && nui_pt_in(rt->mouse_x, rt->mouse_y, ox, ry, row_w, row_h);

        if (has_bl_800) {
            int src_y = (hov && has_v) ? 200 : 100;
            if (has_v) {
                nui_blit(&rt->screen, ox, ry, &rt->ui_backlog, 0, src_y, 768, 100, 1);
                if (hov) nui_blit(&rt->screen, ox + 4, ry + 4, &rt->ui_backlog, 4, 4, 24, 24, 1);
            } else {
                /* Unvoiced row: skip speaker icon at x=0..30 while preserving smooth right rounded cap */
                nui_blit(&rt->screen, ox + 16,  ry, &rt->ui_backlog, 32,  src_y, 720, 100, 1);
                nui_blit(&rt->screen, ox + 736, ry, &rt->ui_backlog, 736, src_y, 32,  100, 1);
            }
        } else if (has_bl_hd) {
            int src_y = (hov && has_v) ? 246 : 123;
            if (has_v) {
                nui_blit(&rt->screen, ox, ry, &rt->ui_backlog, 0, src_y, 975, 123, 1);
            } else {
                nui_blit(&rt->screen, ox + 20,  ry, &rt->ui_backlog, 40,  src_y, 915, 123, 1);
                nui_blit(&rt->screen, ox + 935, ry, &rt->ui_backlog, 935, src_y, 40,  123, 1);
            }
        } else {
            ai6_ui_draw_rect(&rt->screen, ox + 6, ry + 3, row_w - 12, row_h - 6,
                             (hov && has_v) ? 28 : 16, (hov && has_v) ? 148 : 96, (hov && has_v) ? 132 : 124, 195);
            ai6_ui_draw_border(&rt->screen, ox + 6, ry + 3, row_w - 12, row_h - 6, 80, 200, 225, 130);
            if (has_v) nui_draw_utf8(rt, ox + 12, ry + 8, 28, 15, "🔊", 130, 240, 255);
        }

        if (rt->font && it->text[0]) {
            ai6_font_set_size(rt->font, text_fsz);
            Ai6Encoding b_enc = (it->enc != AI6_ENC_AUTO)
                                ? it->enc
                                : ai6_detect_text_encoding(it->text, strlen(it->text), rt->encoding);
            ai6_font_draw_text(rt->font, &rt->screen, ox + 36, ry + 10, row_w - 48, text_lh,
                               it->text, b_enc, 248, 250, 255, 1);
        }

        if (rt->mouse_clicked && hov && has_v) {
            rt->mouse_clicked = 0;
            ai6_audio_voice_play(rt->audio, it->voice);
        }
    }

    if (show == 0) {
        nui_draw_utf8(rt, ox + row_w / 2 - 64, oy + ch / 2 - 12, 160, 18, "暂无对话记录", 190, 210, 225);
    }

    /* Native Scrollbar Track + Up / Thumb / Down */
    float thumb_t = (max_sc > 0) ? (1.0f - (float)rt->backlog_scroll / (float)max_sc) : 1.0f;
    int thumb_y = tr_y0 + (int)lroundf(thumb_t * (float)(tr_y1 - tr_y0));
    int up_st = (rt->backlog_scroll >= max_sc) ? 3 : (up_hov ? 1 : 0);
    int dn_st = (rt->backlog_scroll <= 0)      ? 3 : (dn_hov ? 1 : 0);
    int th_st = (max_sc <= 0)                  ? 3 : (rt->ui_backlog_drag ? 2 : (tr_hov ? 1 : 0));

    if (has_bl_800) {
        nui_blit(&rt->screen, ox + 768, oy, &rt->ui_backlog, 768, 0, 32, 600, 1);
        nui_blit(&rt->screen, up_x, up_y,    &rt->ui_backlog, 0,  300 + up_st * 24, 24, 24, 1);
        nui_blit(&rt->screen, up_x, thumb_y, &rt->ui_backlog, 24, 300 + th_st * 24, 24, 24, 1);
        nui_blit(&rt->screen, dn_x, dn_y,    &rt->ui_backlog, 48, 300 + dn_st * 24, 24, 24, 1);
    } else if (has_bl_hd) {
        nui_blit(&rt->screen, ox + 982, oy, &rt->ui_backlog, 975, 0, 40, 764, 1);
        nui_blit(&rt->screen, up_x, up_y,    &rt->ui_backlog, 0,  374 + up_st * 30, 30, 30, 1);
        nui_blit(&rt->screen, up_x, thumb_y, &rt->ui_backlog, 30, 374 + th_st * 30, 30, 30, 1);
        nui_blit(&rt->screen, dn_x, dn_y,    &rt->ui_backlog, 60, 374 + dn_st * 30, 30, 30, 1);
    } else {
        ai6_ui_draw_rect(&rt->screen, sb_x + 4, oy + 4, 24, ch - 8, 12, 22, 32, 200);
        ai6_ui_draw_border(&rt->screen, sb_x + 4, oy + 4, 24, ch - 8, 70, 195, 225, 160);
        ai6_ui_draw_rect(&rt->screen, up_x, up_y, 24, 24, up_hov ? 45 : 22, 165, 195, 225);
        ai6_ui_draw_rect(&rt->screen, dn_x, dn_y, 24, 24, dn_hov ? 45 : 22, 165, 195, 225);
        ai6_ui_draw_rect(&rt->screen, up_x + 2, thumb_y, 20, 24, 95, 220, 245, 235);
    }

    /* Draw mobile-friendly Return pill */
    ai6_ui_draw_rect(&rt->screen, ret_x, ret_y, ret_w, ret_h, ret_hov ? 230 : 185, ret_hov ? 140 : 108, 28, 225);
    ai6_ui_draw_border(&rt->screen, ret_x, ret_y, ret_w, ret_h, 255, 215, 120, 180);
    nui_draw_utf8(rt, ret_x + 24, ret_y + 6, ret_w - 16, 15, "返回", 255, 255, 255);

    if ((rt->mouse_clicked && ret_hov) || rt->mouse_rclicked || rt->key_cancel) {
        rt->mouse_clicked = 0;
        rt->mouse_rclicked = 0;
        rt->key_cancel = 0;
        rt->ui_backlog_drag = 0;
        rt->mode = nui_safe_restore(rt);
        rt->frame_dirty = 1;
    }
}

/* ============================================================================
 * 6. NATIVE CONFIRM DIALOG (dialog03 Return-to-Title / dialog04 Exit Game)
 * ============================================================================ */

void ai6_ui_update_draw_confirm_native(Ai6Runtime *rt) {
    if (!rt) return;
    nui_ensure_skin(rt);

    int W = rt->screen.w, H = rt->screen.h;
    int ox = (W - 800) / 2;
    int oy = (H - 600) / 2;
    if (ox < 0) ox = 0;
    if (oy < 0) oy = 0;

    ai6_ui_draw_rect(&rt->screen, 0, 0, W, H, 0, 0, 0, 145);

    const Ai6Image *dlg = (rt->ui_confirm_kind == 1) ? &rt->ui_dlg_title : &rt->ui_dlg_exit;
    int has_dlg = (dlg->bgra && dlg->w >= 800 && dlg->h >= 156 && W >= 780 && H >= 580);

    if (rt->key_left || rt->key_right) {
        rt->ui_confirm_hover = (rt->ui_confirm_hover == 0) ? 1 : 0;
    }

    int yx, nx, by, bw, bh;
    if (has_dlg) {
        yx = ox + 286; nx = ox + 398; by = oy + 306; bw = 96; bh = 42;
    } else {
        int dw = (W - 32 < 380) ? (W - 32) : 380;
        int dx = (W - dw) / 2;
        int dy = (H - 160) / 2;
        bw = 112; bh = 38;
        yx = dx + dw / 2 - bw - 16;
        nx = dx + dw / 2 + 16;
        by = dy + 100;
    }

    int y_hov = nui_pt_in(rt->mouse_x, rt->mouse_y, yx, by, bw, bh);
    int n_hov = nui_pt_in(rt->mouse_x, rt->mouse_y, nx, by, bw, bh);
    if (rt->mouse_moved || rt->mouse_clicked) {
        if (y_hov) rt->ui_confirm_hover = 0;
        else if (n_hov) rt->ui_confirm_hover = 1;
    }
    int active = y_hov ? 0 : (n_hov ? 1 : rt->ui_confirm_hover);

    if (has_dlg) {
        /* Exact AI6WIN.exe CDialog blit (800x156): banner (0,0,800,96), prompt (0,96,360,20), Yes (540,96+st*20), No (604,96+st*20) */
        nui_blit(&rt->screen, ox, oy + 252, dlg, 0, 0, 800, 96, 1);
        nui_blit(&rt->screen, ox + 272, oy + 266, dlg, 0, 96, 280, 20, 1);
        int st_y = (active == 0) ? (rt->mouse_down ? 2 : 1) : 0;
        int st_n = (active == 1) ? (rt->mouse_down ? 2 : 1) : 0;
        nui_blit(&rt->screen, ox + 300, oy + 318, dlg, 540, 96 + st_y * 20, 64, 20, 1);
        nui_blit(&rt->screen, ox + 408, oy + 318, dlg, 604, 96 + st_n * 20, 80, 20, 1);
    } else {
        int dw = (W - 32 < 380) ? (W - 32) : 380;
        int dh = 160;
        int dx = (W - dw) / 2;
        int dy = (H - dh) / 2;
        ai6_ui_draw_rect(&rt->screen, dx, dy, dw, dh, 10, 24, 34, 232);
        ai6_ui_draw_border(&rt->screen, dx, dy, dw, dh, 75, 205, 235, 220);
        const char *prompt = (rt->ui_confirm_kind == 1) ? "确定要回到标题画面吗？" : "确定要结束游戏吗？";
        nui_draw_utf8(rt, dx + (dw - 210) / 2, dy + 32, dw - 24, 20, prompt, 245, 252, 255);
        ai6_ui_draw_rect(&rt->screen, yx, by, bw, bh, active == 0 ? 225 : 22, active == 0 ? 135 : 118, active == 0 ? 25 : 148, 235);
        ai6_ui_draw_rect(&rt->screen, nx, by, bw, bh, active == 1 ? 30 : 20, active == 1 ? 165 : 68, active == 1 ? 195 : 92, 235);
        nui_draw_utf8(rt, yx + (bw - 20) / 2, by + 9, bw - 8, 18, "是", 255, 255, 255);
        nui_draw_utf8(rt, nx + (bw - 20) / 2, by + 9, bw - 8, 18, "否", 255, 255, 255);
    }

    if ((rt->mouse_clicked && y_hov) || (rt->key_enter && active == 0)) {
        rt->mouse_clicked = 0;
        rt->key_enter = 0;
        if (rt->ui_confirm_kind == 1) {
            rt->ui_confirm_kind = 0;
            ai6_runtime_return_title(rt);
        } else {
            rt->mode = AI6_MODE_QUIT;
        }
    } else if ((rt->mouse_clicked && n_hov) || (rt->key_enter && active == 1) ||
               rt->mouse_rclicked || rt->key_cancel) {
        rt->mouse_clicked = 0;
        rt->mouse_rclicked = 0;
        rt->key_enter = 0;
        rt->key_cancel = 0;
        rt->ui_confirm_kind = 0;
        rt->mode = nui_safe_restore(rt);
        rt->frame_dirty = 1;
    }
}
