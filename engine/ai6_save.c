#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "ai6_save.h"
#include <dirent.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <zlib.h>

void ai6_save_ext_free(Ai6SaveExtV3 *ext) {
    if (!ext) return;
    free(ext->snap_zbuf);
    ext->snap_zbuf = NULL;
    ext->snap_w = 0;
    ext->snap_h = 0;
    ext->snap_zlen = 0;
}

int ai6_save_ext_capture_layer(Ai6SaveExtV3 *ext, const Ai6Image *img) {
    if (!ext || !img || !img->bgra || img->w <= 0 || img->h <= 0 ||
        img->w > 1920 || img->h > 1200) return -1;
    ai6_save_ext_free(ext);
    size_t px_cnt = (size_t)img->w * (size_t)img->h;
    size_t rgb_len = px_cnt * 3u;
    uint8_t *rgb = (uint8_t *)malloc(rgb_len);
    if (!rgb) return -1;
    const uint8_t *sp = img->bgra;
    uint8_t *dp = rgb;
    for (size_t i = 0; i < px_cnt; i++, sp += 4, dp += 3) {
        dp[0] = sp[2];
        dp[1] = sp[1];
        dp[2] = sp[0];
    }
    uLongf zcap = compressBound((uLong)rgb_len);
    uint8_t *zbuf = (uint8_t *)malloc((size_t)zcap);
    if (!zbuf) { free(rgb); return -1; }
    int zrc = compress2(zbuf, &zcap, rgb, (uLong)rgb_len, 1);
    free(rgb);
    if (zrc != Z_OK || zcap == 0 || zcap > 8u * 1024u * 1024u) {
        free(zbuf);
        return -1;
    }
    ext->snap_w = (uint32_t)img->w;
    ext->snap_h = (uint32_t)img->h;
    ext->snap_zlen = (uint32_t)zcap;
    ext->snap_zbuf = zbuf;
    return 0;
}

int ai6_save_ext_restore_layer(const Ai6SaveExtV3 *ext, Ai6Image *dst) {
    if (!ext || !ext->snap_zbuf || ext->snap_zlen == 0 ||
        ext->snap_w == 0 || ext->snap_h == 0 ||
        ext->snap_w > 1920u || ext->snap_h > 1200u || !dst) return -1;
    int sw = (int)ext->snap_w, sh = (int)ext->snap_h;
    size_t rgb_len = (size_t)sw * (size_t)sh * 3u;
    uint8_t *rgb = (uint8_t *)malloc(rgb_len);
    if (!rgb) return -1;
    uLongf out_len = (uLongf)rgb_len;
    int zrc = uncompress(rgb, &out_len, ext->snap_zbuf, (uLong)ext->snap_zlen);
    if (zrc != Z_OK || (size_t)out_len != rgb_len) {
        free(rgb);
        return -1;
    }
    if (!dst->bgra) {
        if (ai6_image_alloc(dst, sw, sh) != 0) { free(rgb); return -1; }
    }
    if (dst->w == sw && dst->h == sh) {
        size_t px_cnt = (size_t)sw * (size_t)sh;
        const uint8_t *sp = rgb;
        uint8_t *dp = dst->bgra;
        for (size_t i = 0; i < px_cnt; i++, sp += 3, dp += 4) {
            dp[0] = sp[2];
            dp[1] = sp[1];
            dp[2] = sp[0];
            dp[3] = 255;
        }
    } else {
        ai6_image_fill(dst, 0, 0, 0, 255);
        int cw = (sw < dst->w) ? sw : dst->w;
        int ch = (sh < dst->h) ? sh : dst->h;
        for (int y = 0; y < ch; y++) {
            const uint8_t *sp = rgb + (size_t)y * (size_t)sw * 3u;
            uint8_t *dp = dst->bgra + (size_t)y * (size_t)dst->w * 4u;
            for (int x = 0; x < cw; x++, sp += 3, dp += 4) {
                dp[0] = sp[2];
                dp[1] = sp[1];
                dp[2] = sp[0];
                dp[3] = 255;
            }
        }
    }
    free(rgb);
    return 0;
}

static int w_u16(FILE *fp, uint16_t v) {
    uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    return (fwrite(b, 1, 2, fp) == 2) ? 0 : -1;
}

static int r_u16(FILE *fp, uint16_t *out) {
    uint8_t b[2];
    if (fread(b, 1, 2, fp) != 2) return -1;
    *out = (uint16_t)b[0] | ((uint16_t)b[1] << 8);
    return 0;
}

static int w_u32(FILE *fp, uint32_t v) {
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    return (fwrite(b, 1, 4, fp) == 4) ? 0 : -1;
}

static int r_u32(FILE *fp, uint32_t *out) {
    uint8_t b[4];
    if (fread(b, 1, 4, fp) != 4) return -1;
    *out = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
    return 0;
}

static int resolve_save_file_ci(const char *save_dir, const char *canon_name,
                                char *out, size_t cap, int *out_found) {
    if (out_found) *out_found = 0;
    if (!save_dir || !save_dir[0] || !canon_name || !canon_name[0] || !out || cap == 0) return -1;
    if ((size_t)snprintf(out, cap, "%s/%s", save_dir, canon_name) >= cap) return -1;
    struct stat st;
    if (stat(out, &st) == 0 && S_ISREG(st.st_mode)) {
        if (out_found) *out_found = 1;
        return 0;
    }
    DIR *d = opendir(save_dir);
    if (!d) return 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcasecmp(de->d_name, canon_name) == 0) {
            char cand[768];
            if ((size_t)snprintf(cand, sizeof(cand), "%s/%s", save_dir, de->d_name) < sizeof(cand) &&
                stat(cand, &st) == 0 && S_ISREG(st.st_mode)) {
                if ((size_t)snprintf(out, cap, "%s", cand) < cap) {
                    if (out_found) *out_found = 1;
                    closedir(d);
                    return 0;
                }
            }
        }
    }
    closedir(d);
    return 0;
}

int ai6_replace_file(const char *tmp, const char *dst) {
    if (!tmp || !tmp[0] || !dst || !dst[0]) return -1;
    if (rename(tmp, dst) == 0) return 0;
#if defined(__SWITCH__) || defined(ELFHUB_SWITCH)
    {
        struct stat st;
        if (stat(dst, &st) != 0) return -1;
        size_t dst_len = strlen(dst);
        char *bak = (char *)malloc(dst_len + 5u);
        if (!bak) return -1;
        memcpy(bak, dst, dst_len);
        memcpy(bak + dst_len, ".bak", 5u);
        remove(bak);
        if (rename(dst, bak) != 0) {
            free(bak);
            return -1;
        }
        if (rename(tmp, dst) == 0) {
            remove(bak);
            free(bak);
            return 0;
        }
        (void)rename(bak, dst);
        free(bak);
    }
#elif defined(_WIN32)
    remove(dst);
    if (rename(tmp, dst) == 0) return 0;
#endif
    return -1;
}

static void remove_other_case_variants(const char *save_dir, const char *canon_name) {
#if defined(ELFHUB_IOS) || defined(ELFHUB_SWITCH)
    (void)save_dir;
    (void)canon_name;
    return;
#else
    if (!save_dir || !save_dir[0] || !canon_name || !canon_name[0]) return;
    char canon_p[768];
    if ((size_t)snprintf(canon_p, sizeof(canon_p), "%s/%s", save_dir, canon_name) >= sizeof(canon_p)) return;
    struct stat canon_st;
    if (stat(canon_p, &canon_st) != 0) return;
    DIR *d = opendir(save_dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, canon_name) != 0 && strcasecmp(de->d_name, canon_name) == 0) {
            char dup_p[768];
            if ((size_t)snprintf(dup_p, sizeof(dup_p), "%s/%s", save_dir, de->d_name) < sizeof(dup_p)) {
                struct stat dup_st;
                if (stat(dup_p, &dup_st) == 0 &&
                    (dup_st.st_dev != canon_st.st_dev || dup_st.st_ino != canon_st.st_ino)) {
                    remove(dup_p);
                }
            }
        }
    }
    closedir(d);
#endif
}

static int format_flag_name(int slot, char *out, size_t cap) {
    if (!out || cap == 0) return -1;
    if (slot == AI6_SAVE_QUICKSAVE_SLOT) {
        return ((size_t)snprintf(out, cap, "QFLAG") < cap) ? 0 : -1;
    }
    if (slot < 0) return -1;
    return ((size_t)snprintf(out, cap, "FLAG%03d", slot) < cap) ? 0 : -1;
}

static int format_flag_path_read(const char *save_dir, int slot, char *out, size_t cap) {
    char name[32];
    if (format_flag_name(slot, name, sizeof(name)) != 0) return -1;
    int found = 0;
    if (resolve_save_file_ci(save_dir, name, out, cap, &found) != 0) return -1;
    if (!found && slot == AI6_SAVE_QUICKSAVE_SLOT) {
        /* PC AI6WIN (ningen_debris / gatenkei / maro1..3) stores QuickSave in FLAG101 */
        char fb[768];
        int fb_found = 0;
        if (resolve_save_file_ci(save_dir, "FLAG101", fb, sizeof(fb), &fb_found) == 0 && fb_found) {
            if ((size_t)snprintf(out, cap, "%s", fb) < cap) return 0;
        }
    }
    return 0;
}

static int format_flag_path_write(const char *save_dir, int slot, char *out, size_t cap, char *out_canon, size_t canon_cap) {
    char name[32];
    if (format_flag_name(slot, name, sizeof(name)) != 0) return -1;
    if (out_canon && canon_cap > 0) snprintf(out_canon, canon_cap, "%s", name);
    return ((size_t)snprintf(out, cap, "%s/%s", save_dir, name) < cap) ? 0 : -1;
}

static int format_thumb_name(int slot, char *out, size_t cap) {
    if (!out || cap == 0) return -1;
    if (slot == AI6_SAVE_QUICKSAVE_SLOT) {
        return ((size_t)snprintf(out, cap, "QThm") < cap) ? 0 : -1;
    }
    if (slot < 0) return -1;
    return ((size_t)snprintf(out, cap, "Thm%03d", slot) < cap) ? 0 : -1;
}

static int format_thumb_path_read(const char *save_dir, int slot, char *out, size_t cap) {
    char name[32];
    if (format_thumb_name(slot, name, sizeof(name)) != 0) return -1;
    int found = 0;
    if (resolve_save_file_ci(save_dir, name, out, cap, &found) != 0) return -1;
    if (!found && slot == AI6_SAVE_QUICKSAVE_SLOT) {
        char fb[768];
        int fb_found = 0;
        if (resolve_save_file_ci(save_dir, "Thm101", fb, sizeof(fb), &fb_found) == 0 && fb_found) {
            if ((size_t)snprintf(out, cap, "%s", fb) < cap) return 0;
        }
    }
    return 0;
}

static int format_thumb_path_write(const char *save_dir, int slot, char *out, size_t cap, char *out_canon, size_t canon_cap) {
    char name[32];
    if (format_thumb_name(slot, name, sizeof(name)) != 0) return -1;
    if (out_canon && canon_cap > 0) snprintf(out_canon, canon_cap, "%s", name);
    return ((size_t)snprintf(out, cap, "%s/%s", save_dir, name) < cap) ? 0 : -1;
}

static int format_savedata_name(int slot, char *out, size_t cap) {
    if (!out || cap == 0) return -1;
    if (slot == AI6_SAVE_QUICKSAVE_SLOT) {
        return ((size_t)snprintf(out, cap, "QSaveData.dat") < cap) ? 0 : -1;
    }
    if (slot < 0) return -1;
    return ((size_t)snprintf(out, cap, "SaveData%03d.dat", slot) < cap) ? 0 : -1;
}

static int format_savedata_path_read(const char *save_dir, int slot, char *out, size_t cap) {
    char name[40];
    if (format_savedata_name(slot, name, sizeof(name)) != 0) return -1;
    int found = 0;
    if (resolve_save_file_ci(save_dir, name, out, cap, &found) != 0) return -1;
    if (!found && slot == AI6_SAVE_QUICKSAVE_SLOT) {
        char fb[768];
        int fb_found = 0;
        if (resolve_save_file_ci(save_dir, "SaveData101.dat", fb, sizeof(fb), &fb_found) == 0 && fb_found) {
            if ((size_t)snprintf(out, cap, "%s", fb) < cap) return 0;
        }
    }
    return 0;
}

static void normalize_script_name(char *s) {
    if (!s || !s[0]) return;
    /* Strip leading "./" or ".\" and trim trailing whitespace, keeping subdirs like "waka/..." intact */
    char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    while (p[0] == '.' && (p[1] == '/' || p[1] == '\\')) p += 2;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n')) {
        s[--len] = 0;
    }
}

static void ensure_dir(const char *path) {
    if (!path || !path[0]) return;
    char tmp[768];
    size_t len = strlen(path);
    if (len >= sizeof(tmp)) len = sizeof(tmp) - 1;
    memcpy(tmp, path, len);
    tmp[len] = 0;

    /* Skip device root prefix like "sdmc:/" or "C:/" */
    size_t start = 1;
    const char *colon = strchr(tmp, ':');
    const char *first_sep = NULL;
    for (const char *q = tmp; *q; q++) {
        if (*q == '/' || *q == '\\') { first_sep = q; break; }
    }
    if (colon && colon > tmp && (!first_sep || colon < first_sep)) {
        start = (size_t)(colon - tmp + 1);
        while (tmp[start] == '/' || tmp[start] == '\\') start++;
        if (tmp[start] == '\0') return;
    } else if (tmp[0] == '/' || tmp[0] == '\\') {
        while (tmp[start] == '/' || tmp[start] == '\\') start++;
        if (tmp[start] == '\0') return;
    }

    while (len > start && (tmp[len - 1] == '/' || tmp[len - 1] == '\\')) tmp[--len] = 0;
    for (char *p = tmp + start; *p; p++) {
        if (*p == '/' || *p == '\\') {
            char saved = *p;
            *p = 0;
            mkdir(tmp, 0755);
            *p = saved;
        }
    }
    mkdir(tmp, 0755);
}

static int write_globals(FILE *fp, const Ai6Value *arr, uint32_t count, int override_idx, int32_t override_num) {
    if (w_u32(fp, count) != 0) return -1;
    for (uint32_t i = 0; i < count; i++) {
        if (override_idx >= 0 && i == (uint32_t)override_idx) {
            if (w_u32(fp, 0) != 0 || w_u32(fp, (uint32_t)override_num) != 0 || w_u32(fp, 0) != 0) return -1;
        } else if (arr[i].str) {
            uint32_t sl = (uint32_t)strlen(arr[i].str);
            if (w_u32(fp, 1) != 0 || w_u32(fp, 0) != 0 || w_u32(fp, sl) != 0) return -1;
            if (sl > 0 && fwrite(arr[i].str, 1, sl, fp) != sl) return -1;
        } else {
            if (w_u32(fp, 0) != 0 || w_u32(fp, (uint32_t)arr[i].number) != 0 || w_u32(fp, 0) != 0) return -1;
        }
    }
    return 0;
}

static int read_globals(FILE *fp, Ai6Value *arr, unsigned max_cap, int apply, uint32_t *out_count) {
    uint32_t count = 0;
    if (r_u32(fp, &count) != 0 || count > 4096u) return -1;
    if (out_count) *out_count = count;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t type = 0, num = 0, sl = 0;
        if (r_u32(fp, &type) != 0 || r_u32(fp, &num) != 0 || r_u32(fp, &sl) != 0) return -1;
        if (sl > 65536u) return -1;
        char *s = NULL;
        if (sl > 0) {
            s = (char *)malloc((size_t)sl + 1u);
            if (!s || fread(s, 1, sl, fp) != sl) { free(s); return -1; }
            s[sl] = 0;
        }
        if (apply && i < max_cap) {
            ai6_val_free(&arr[i]);
            if (type == 1) {
                arr[i].str = s ? s : strdup("");
                arr[i].number = 0;
                s = NULL;
            } else {
                arr[i].number = (int32_t)num;
                arr[i].str = NULL;
            }
        }
        free(s);
    }
    return 0;
}

static uint32_t effective_gword_count(const Ai6Vm *vm) {
    uint32_t cnt = vm->gword_count;
    if (cnt > AI6_VM_WORDS_CAP) cnt = AI6_VM_WORDS_CAP;
    for (uint32_t i = AI6_VM_WORDS_CAP; i > cnt; i--) {
        if (vm->gwords[i - 1u] != 0) { cnt = i; break; }
    }
    return cnt;
}

static uint32_t effective_gdword_count(const Ai6Vm *vm) {
    uint32_t cnt = vm->gdword_count;
    if (cnt > AI6_VM_WORDS_CAP) cnt = AI6_VM_WORDS_CAP;
    for (uint32_t i = AI6_VM_WORDS_CAP; i > cnt; i--) {
        if (vm->gdwords[i - 1u] != 0) { cnt = i; break; }
    }
    return cnt;
}

int ai6_save_is_valid_script_name(const char *sname) {
    if (!sname || !sname[0]) return 0;
    if (strcasecmp(sname, "flagini.mes") == 0) return 0;
    if (strcasecmp(sname, "liblary.lib") == 0) return 0;
    if (strcasecmp(sname, "library.lib") == 0) return 0;
    size_t len = strlen(sname);
    if (len >= 4 && strcasecmp(sname + len - 4, ".lib") == 0) return 0;
    return 1;
}

static int is_boot_script_name(const char *sname) {
    return sname && (strcasecmp(sname, "main.mes") == 0 || strcasecmp(sname, "start.mes") == 0);
}

int ai6_save_peek_slot_ex(const char *save_dir, int slot,
                          char *out_script, size_t script_cap,
                          uint32_t *out_ckpt, int64_t *out_mtime) {
    if (out_script && script_cap > 0) out_script[0] = 0;
    if (out_ckpt) *out_ckpt = 0xFFFFFFFFu;
    if (out_mtime) *out_mtime = 0;
    char p[768];
    if (format_flag_path_read(save_dir, slot, p, sizeof(p)) != 0) return 0;
    struct stat st;
    if (stat(p, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 264) return 0;
    if (out_mtime) *out_mtime = (int64_t)st.st_mtime;
    FILE *fp = fopen(p, "rb");
    if (!fp) return 0;
    char name_buf[260];
    if (fread(name_buf, 1, 260, fp) != 260) { fclose(fp); return 0; }
    name_buf[259] = 0;
    normalize_script_name(name_buf);
    if (!ai6_save_is_valid_script_name(name_buf)) { fclose(fp); return 0; }

    uint32_t ckpt = 0xFFFFFFFFu;
    uint32_t g0_cnt = 0;
    if (r_u32(fp, &g0_cnt) == 0 && g0_cnt > 48u && g0_cnt <= 4096u) {
        for (uint32_t i = 0; i <= 48u; i++) {
            uint32_t type = 0, num = 0, sl = 0;
            if (r_u32(fp, &type) != 0 || r_u32(fp, &num) != 0 || r_u32(fp, &sl) != 0) break;
            if (sl > 65536u) break;
            if (sl > 0 && fseek(fp, (long)sl, SEEK_CUR) != 0) break;
            if (i == 48u && type == 0) ckpt = num;
        }
    }
    fclose(fp);
    /* Reject title/boot main.mes/start.mes saves that lack a real checkpoint */
    if (is_boot_script_name(name_buf) && ckpt == 0xFFFFFFFFu) return 0;
    if (out_script && script_cap > 0) snprintf(out_script, script_cap, "%s", name_buf);
    if (out_ckpt) *out_ckpt = ckpt;
    return 1;
}

int ai6_save_peek_slot(const char *save_dir, int slot,
                       char *out_script, size_t script_cap, uint32_t *out_ckpt) {
    return ai6_save_peek_slot_ex(save_dir, slot, out_script, script_cap, out_ckpt, NULL);
}

int ai6_save_slot_exists(const char *save_dir, int slot) {
    return ai6_save_peek_slot(save_dir, slot, NULL, 0, NULL);
}

static int write_flag_internal(const char *save_dir, int slot, const Ai6Vm *vm,
                               const char *script_name, uint32_t ckpt_id,
                               const char *bg_name, const char *bgm_name,
                               const Ai6SavedScriptFrame *override_stack, uint32_t override_stack_cnt,
                               const Ai6SaveExtV3 *ext, int write_trailer) {
    if (!vm) return -1;
    char p[768], tmp_p[800], canon_name[32];
    if (format_flag_path_write(save_dir, slot, p, sizeof(p), canon_name, sizeof(canon_name)) != 0) return -1;
    ensure_dir(save_dir);
    snprintf(tmp_p, sizeof(tmp_p), "%s.tmp", p);
    FILE *fp = fopen(tmp_p, "wb");
    if (!fp) return -1;

    int ok = 1;
    char name_buf[260];
    memset(name_buf, 0, sizeof(name_buf));
    snprintf(name_buf, sizeof(name_buf), "%s", script_name ? script_name : "");
    if (fwrite(name_buf, 1, 260, fp) != 260) ok = 0;

    /* Preserve g0[48] = ckpt_id during write; clamp g0 count to [51, AI6_VM_GLOBALS_CAP] */
    uint32_t g0_cnt = vm->global_count[0];
    if (g0_cnt < 51u) g0_cnt = 51u;
    if (g0_cnt > AI6_VM_GLOBALS_CAP) g0_cnt = AI6_VM_GLOBALS_CAP;
    if (ok && write_globals(fp, vm->globals[0], g0_cnt, 48, (int32_t)ckpt_id) != 0) ok = 0;

    uint32_t bc = vm->byte_count ? vm->byte_count : 4096u;
    if (bc > AI6_VM_BYTES_CAP) bc = AI6_VM_BYTES_CAP;
    if (ok && (w_u32(fp, bc) != 0 || fwrite(vm->bytes, 1, bc, fp) != bc)) ok = 0;

    uint32_t wc = vm->word_count ? vm->word_count : 300u;
    if (wc > AI6_VM_WORDS_CAP) wc = AI6_VM_WORDS_CAP;
    if (ok && w_u32(fp, wc) != 0) ok = 0;
    for (uint32_t i = 0; ok && i < wc; i++) {
        if (w_u16(fp, vm->words[i]) != 0) ok = 0;
    }

    uint32_t g1_cnt = vm->global_count[1] ? vm->global_count[1] : 100u;
    if (g1_cnt > AI6_VM_GLOBALS_CAP) g1_cnt = AI6_VM_GLOBALS_CAP;
    if (ok && write_globals(fp, vm->globals[1], g1_cnt, -1, 0) != 0) ok = 0;

    uint32_t gbc = vm->gbyte_count ? vm->gbyte_count : 6000u;
    if (gbc > AI6_VM_GBYTES_CAP) gbc = AI6_VM_GBYTES_CAP;
    if (ok && (w_u32(fp, gbc) != 0 || fwrite(vm->gbytes, 1, gbc, fp) != gbc)) ok = 0;

    /* Backward-compatible AI6E v4 trailer: v1+v2+v3 fields + v4 char portrait & optional layer0 RGB24 snapshot */
    if (write_trailer) {
        uint32_t gwc  = effective_gword_count(vm);
        uint32_t gdwc = effective_gdword_count(vm);
        const char *bg_s  = bg_name  ? bg_name  : "";
        const char *bgm_s = bgm_name ? bgm_name : "";
        uint32_t bg_len  = (uint32_t)strlen(bg_s);
        uint32_t bgm_len = (uint32_t)strlen(bgm_s);
        if (bg_len > 256u) bg_len = 256u;
        if (bgm_len > 256u) bgm_len = 256u;

        if (ok && (fwrite("AI6E", 1, 4, fp) != 4 || w_u32(fp, 4u) != 0)) ok = 0;
        if (ok && w_u32(fp, gwc) != 0) ok = 0;
        for (uint32_t i = 0; ok && i < gwc; i++) {
            if (w_u16(fp, vm->gwords[i]) != 0) ok = 0;
        }
        if (ok && w_u32(fp, gdwc) != 0) ok = 0;
        for (uint32_t i = 0; ok && i < gdwc; i++) {
            if (w_u32(fp, vm->gdwords[i]) != 0) ok = 0;
        }
        if (ok && (w_u32(fp, bg_len) != 0 || (bg_len > 0 && fwrite(bg_s, 1, bg_len, fp) != bg_len))) ok = 0;
        if (ok && (w_u32(fp, bgm_len) != 0 || (bgm_len > 0 && fwrite(bgm_s, 1, bgm_len, fp) != bgm_len))) ok = 0;

        if (override_stack) {
            uint32_t sc_cnt = (slot != 0 && override_stack_cnt <= AI6_VM_MAX_SCRIPTS) ? override_stack_cnt : 0u;
            if (ok && w_u32(fp, sc_cnt) != 0) ok = 0;
            for (uint32_t i = 0; ok && i < sc_cnt; i++) {
                uint32_t mn_len = (uint32_t)strlen(override_stack[i].name);
                if (mn_len > 127u) mn_len = 127u;
                if (w_u32(fp, mn_len) != 0 || (mn_len > 0 && fwrite(override_stack[i].name, 1, mn_len, fp) != mn_len) ||
                    w_u32(fp, override_stack[i].ip) != 0) ok = 0;
            }
        } else {
            uint32_t sc_cnt = (slot != 0 && vm->script_depth <= AI6_VM_MAX_SCRIPTS) ? vm->script_depth : 0u;
            if (ok && w_u32(fp, sc_cnt) != 0) ok = 0;
            for (uint32_t i = 0; ok && i < sc_cnt; i++) {
                int mid = vm->scripts[i].module;
                const char *mname = (mid >= 0 && (unsigned)mid < vm->module_count) ? vm->modules[mid].name : "";
                uint32_t mn_len = (uint32_t)strlen(mname);
                if (mn_len > 127u) mn_len = 127u;
                uint32_t ret_ip = (uint32_t)vm->scripts[i].ip;
                if (w_u32(fp, mn_len) != 0 || (mn_len > 0 && fwrite(mname, 1, mn_len, fp) != mn_len) ||
                    w_u32(fp, ret_ip) != 0) ok = 0;
            }
        }

        /* AI6E v3 extension block: map3d + areas[0..3] + SC 20 sprites */
        uint32_t has_v3 = (slot != 0 && ext != NULL) ? 1u : 0u;
        if (ok && w_u32(fp, has_v3) != 0) ok = 0;
        if (ok && has_v3) {
            const Ai6Saved3dState *m3 = &ext->map3d;
            uint32_t mn_len = (uint32_t)strlen(m3->map_name);
            if (mn_len > 63u) mn_len = 63u;
            uint32_t ov_cnt = m3->override_count <= AI6_SAVE_MAX_3D_OVERRIDES ? m3->override_count : AI6_SAVE_MAX_3D_OVERRIDES;
            if (w_u32(fp, (uint32_t)m3->loaded) != 0 ||
                w_u32(fp, mn_len) != 0 ||
                (mn_len > 0 && fwrite(m3->map_name, 1, mn_len, fp) != mn_len) ||
                w_u32(fp, (uint32_t)m3->tile_x) != 0 ||
                w_u32(fp, (uint32_t)m3->tile_z) != 0 ||
                w_u32(fp, (uint32_t)m3->dir) != 0 ||
                w_u32(fp, (uint32_t)m3->light_mode) != 0 ||
                w_u32(fp, (uint32_t)m3->show_minimap) != 0 ||
                w_u32(fp, ov_cnt) != 0) ok = 0;
            for (uint32_t i = 0; ok && i < ov_cnt; i++) {
                uint8_t ov_v = m3->overrides[i].val;
                if (w_u16(fp, (uint16_t)m3->overrides[i].tx) != 0 ||
                    w_u16(fp, (uint16_t)m3->overrides[i].tz) != 0 ||
                    fwrite(&ov_v, 1, 1, fp) != 1) ok = 0;
            }

            if (ok && w_u32(fp, AI6_SAVE_MAX_AREAS) != 0) ok = 0;
            for (uint32_t i = 0; ok && i < AI6_SAVE_MAX_AREAS; i++) {
                uint32_t alen = (uint32_t)strlen(ext->area_names[i]);
                if (alen > 63u) alen = 63u;
                if (w_u32(fp, alen) != 0 || (alen > 0 && fwrite(ext->area_names[i], 1, alen, fp) != alen)) ok = 0;
            }

            uint32_t sp_cnt = ext->sprite_count <= AI6_SAVE_MAX_SPRITES ? ext->sprite_count : AI6_SAVE_MAX_SPRITES;
            if (ok && w_u32(fp, sp_cnt) != 0) ok = 0;
            for (uint32_t i = 0; ok && i < sp_cnt; i++) {
                const Ai6SavedSpriteState *sp = &ext->sprites[i];
                uint32_t slen = (uint32_t)strlen(sp->name);
                if (slen > 127u) slen = 127u;
                if (w_u32(fp, (uint32_t)sp->slot_idx) != 0 ||
                    w_u32(fp, (uint32_t)sp->visible) != 0 ||
                    w_u32(fp, slen) != 0 ||
                    (slen > 0 && fwrite(sp->name, 1, slen, fp) != slen) ||
                    w_u32(fp, (uint32_t)sp->x) != 0 ||
                    w_u32(fp, (uint32_t)sp->y) != 0 ||
                    w_u32(fp, (uint32_t)sp->sx) != 0 ||
                    w_u32(fp, (uint32_t)sp->sy) != 0 ||
                    w_u32(fp, (uint32_t)sp->sw) != 0 ||
                    w_u32(fp, (uint32_t)sp->sh) != 0 ||
                    w_u32(fp, (uint32_t)sp->alpha) != 0) ok = 0;
            }

            /* AI6E v4 extension: standing portrait state + optional zlib RGB24 layers[0] snapshot */
            const Ai6SavedCharState *ch = &ext->ch;
            uint32_t blen = (uint32_t)strlen(ch->base_name);
            uint32_t alen = (uint32_t)strlen(ch->anim_name);
            uint32_t xlen = (uint32_t)strlen(ch->ax_name);
            if (blen > 127u) blen = 127u;
            if (alen > 127u) alen = 127u;
            if (xlen > 127u) xlen = 127u;
            if (ok && (w_u32(fp, (uint32_t)ch->visible) != 0 ||
                       w_u32(fp, blen) != 0 || (blen > 0 && fwrite(ch->base_name, 1, blen, fp) != blen) ||
                       w_u32(fp, alen) != 0 || (alen > 0 && fwrite(ch->anim_name, 1, alen, fp) != alen) ||
                       w_u32(fp, xlen) != 0 || (xlen > 0 && fwrite(ch->ax_name, 1, xlen, fp) != xlen) ||
                       w_u32(fp, (uint32_t)ch->expr_bank) != 0 ||
                       w_u32(fp, (uint32_t)ch->expr_cell) != 0)) ok = 0;

            if (ok) {
                if (ext->snap_zbuf && ext->snap_w > 0 && ext->snap_h > 0 &&
                    ext->snap_zlen > 0 && ext->snap_zlen <= 8u * 1024u * 1024u) {
                    if (w_u32(fp, ext->snap_w) != 0 || w_u32(fp, ext->snap_h) != 0 ||
                        w_u32(fp, ext->snap_zlen) != 0 ||
                        fwrite(ext->snap_zbuf, 1, ext->snap_zlen, fp) != ext->snap_zlen) ok = 0;
                } else {
                    if (w_u32(fp, 0u) != 0 || w_u32(fp, 0u) != 0 || w_u32(fp, 0u) != 0) ok = 0;
                }
            }
        }
    }

    if (ok && (fflush(fp) != 0 || ferror(fp))) ok = 0;
    if (fclose(fp) != 0) ok = 0;
    if (!ok) {
        remove(tmp_p);
        return -1;
    }
    if (ai6_replace_file(tmp_p, p) != 0) {
        remove(tmp_p);
        return -1;
    }
    remove_other_case_variants(save_dir, canon_name);
    return 0;
}

int ai6_save_write_flag_v3(const char *save_dir, int slot, const Ai6Vm *vm,
                           const char *script_name, uint32_t ckpt_id,
                           const char *bg_name, const char *bgm_name,
                           const Ai6SaveExtV3 *ext) {
    return write_flag_internal(save_dir, slot, vm, script_name, ckpt_id,
                               bg_name, bgm_name, NULL, 0, ext, 1);
}

int ai6_save_write_flag_ex(const char *save_dir, int slot, const Ai6Vm *vm,
                           const char *script_name, uint32_t ckpt_id,
                           const char *bg_name, const char *bgm_name) {
    return write_flag_internal(save_dir, slot, vm, script_name, ckpt_id,
                               bg_name, bgm_name, NULL, 0, NULL, 1);
}

int ai6_save_write_flag(const char *save_dir, int slot, const Ai6Vm *vm,
                        const char *script_name, uint32_t ckpt_id) {
    return write_flag_internal(save_dir, slot, vm, script_name, ckpt_id,
                               NULL, NULL, NULL, 0, NULL, 1);
}

int ai6_save_read_flag_v3(const char *save_dir, int slot, Ai6Vm *vm,
                          char *out_script_name, size_t script_cap,
                          char *out_bg_name, size_t bg_cap,
                          char *out_bgm_name, size_t bgm_cap,
                          Ai6SavedScriptFrame *out_stack, unsigned max_stack,
                          unsigned *out_stack_count,
                          Ai6SaveExtV3 *out_ext, int load_global_only) {
    if (out_bg_name && bg_cap > 0) out_bg_name[0] = 0;
    if (out_bgm_name && bgm_cap > 0) out_bgm_name[0] = 0;
    if (out_stack_count) *out_stack_count = 0;
    if (out_ext) {
        memset(out_ext, 0, sizeof(*out_ext));
        out_ext->ch.expr_bank = -1;
        out_ext->ch.expr_cell = -1;
    }
    if (!vm) return -1;
    char p[768];
    if (format_flag_path_read(save_dir, slot, p, sizeof(p)) != 0) return -1;
    FILE *fp = fopen(p, "rb");
    if (!fp) return -1;

    Ai6Vm *tmp = ai6_vm_create();
    if (!tmp) { fclose(fp); return -1; }

    char name_buf[260];
    if (fread(name_buf, 1, 260, fp) != 260) goto fail;
    name_buf[259] = 0;
    normalize_script_name(name_buf);

    uint32_t g0_cnt = 0;
    if (read_globals(fp, tmp->globals[0], AI6_VM_GLOBALS_CAP, !load_global_only, &g0_cnt) != 0) goto fail;

    uint32_t bc = 0;
    if (r_u32(fp, &bc) != 0 || bc > AI6_VM_BYTES_CAP) goto fail;
    if (!load_global_only) {
        if (bc > 0 && fread(tmp->bytes, 1, bc, fp) != bc) goto fail;
        tmp->byte_count = bc;
    } else {
        if (fseek(fp, (long)bc, SEEK_CUR) != 0) goto fail;
    }

    uint32_t wc = 0;
    if (r_u32(fp, &wc) != 0 || wc > AI6_VM_WORDS_CAP) goto fail;
    if (!load_global_only) {
        for (uint32_t i = 0; i < wc; i++) {
            if (r_u16(fp, &tmp->words[i]) != 0) goto fail;
        }
        tmp->word_count = wc;
    } else {
        if (fseek(fp, (long)(wc * 2u), SEEK_CUR) != 0) goto fail;
    }

    uint32_t g1_cnt = 0;
    if (read_globals(fp, tmp->globals[1], AI6_VM_GLOBALS_CAP, !load_global_only, &g1_cnt) != 0) goto fail;

    int has_gbytes = 0;
    uint32_t gbc = 0;
    if (r_u32(fp, &gbc) == 0) {
        if (gbc > AI6_VM_GBYTES_CAP) goto fail;
        if (gbc > 0 && fread(tmp->gbytes, 1, gbc, fp) != gbc) goto fail;
        tmp->gbyte_count = gbc;
        has_gbytes = 1;
    }

    /* Optional backward-compatible AI6E trailer (v1, v2, v3, or v4) */
    int has_trailer = 0;
    char tr_bg[257] = "";
    char tr_bgm[257] = "";
    Ai6SavedScriptFrame tr_stack[AI6_VM_MAX_SCRIPTS];
    unsigned tr_stack_cnt = 0;
    Ai6SaveExtV3 tr_ext;
    memset(&tr_ext, 0, sizeof(tr_ext));
    tr_ext.ch.expr_bank = -1;
    tr_ext.ch.expr_cell = -1;
    int tr_has_ext = 0;

    char magic[4];
    if (has_gbytes && fread(magic, 1, 4, fp) == 4 && memcmp(magic, "AI6E", 4) == 0) {
        uint32_t ver = 0, gwc = 0, gdwc = 0, bgl = 0, bgml = 0;
        if (r_u32(fp, &ver) == 0 && (ver >= 1u && ver <= 4u) &&
            r_u32(fp, &gwc) == 0 && gwc <= AI6_VM_WORDS_CAP) {
            int ok_tr = 1;
            for (uint32_t i = 0; ok_tr && i < gwc; i++) {
                if (r_u16(fp, &tmp->gwords[i]) != 0) ok_tr = 0;
            }
            if (ok_tr && (r_u32(fp, &gdwc) != 0 || gdwc > AI6_VM_WORDS_CAP)) ok_tr = 0;
            for (uint32_t i = 0; ok_tr && i < gdwc; i++) {
                if (r_u32(fp, &tmp->gdwords[i]) != 0) ok_tr = 0;
            }
            if (ok_tr && (r_u32(fp, &bgl) != 0 || bgl > 256u)) ok_tr = 0;
            if (ok_tr && bgl > 0) {
                if (fread(tr_bg, 1, bgl, fp) != bgl) ok_tr = 0;
                else tr_bg[bgl] = 0;
            }
            if (ok_tr && (r_u32(fp, &bgml) != 0 || bgml > 256u)) ok_tr = 0;
            if (ok_tr && bgml > 0) {
                if (fread(tr_bgm, 1, bgml, fp) != bgml) ok_tr = 0;
                else tr_bgm[bgml] = 0;
            }
            if (ok_tr && ver >= 2u) {
                uint32_t sc_cnt = 0;
                if (r_u32(fp, &sc_cnt) != 0 || sc_cnt > AI6_VM_MAX_SCRIPTS) {
                    ok_tr = 0;
                } else {
                    for (uint32_t i = 0; ok_tr && i < sc_cnt; i++) {
                        uint32_t mnl = 0, rip = 0;
                        if (r_u32(fp, &mnl) != 0 || mnl > 127u) { ok_tr = 0; break; }
                        memset(&tr_stack[i], 0, sizeof(tr_stack[i]));
                        if (mnl > 0 && fread(tr_stack[i].name, 1, mnl, fp) != mnl) { ok_tr = 0; break; }
                        tr_stack[i].name[mnl] = 0;
                        if (r_u32(fp, &rip) != 0) { ok_tr = 0; break; }
                        tr_stack[i].ip = rip;
                    }
                    if (ok_tr) tr_stack_cnt = sc_cnt;
                }
            }
            if (ok_tr && ver >= 3u) {
                uint32_t has_v3 = 0;
                if (r_u32(fp, &has_v3) != 0) {
                    ok_tr = 0;
                } else if (has_v3) {
                    uint32_t loaded = 0, mn_len = 0, u_tx = 0, u_tz = 0, u_dir = 0, u_lm = 0, u_mm = 0, ov_cnt = 0;
                    if (r_u32(fp, &loaded) != 0 || r_u32(fp, &mn_len) != 0 || mn_len > 63u) {
                        ok_tr = 0;
                    } else {
                        tr_ext.map3d.loaded = (int)loaded;
                        if (mn_len > 0 && fread(tr_ext.map3d.map_name, 1, mn_len, fp) != mn_len) ok_tr = 0;
                        tr_ext.map3d.map_name[mn_len] = 0;
                    }
                    if (ok_tr && (r_u32(fp, &u_tx) != 0 || r_u32(fp, &u_tz) != 0 || r_u32(fp, &u_dir) != 0 ||
                                  r_u32(fp, &u_lm) != 0 || r_u32(fp, &u_mm) != 0 ||
                                  r_u32(fp, &ov_cnt) != 0 || ov_cnt > AI6_SAVE_MAX_3D_OVERRIDES)) {
                        ok_tr = 0;
                    } else if (ok_tr) {
                        tr_ext.map3d.tile_x = (int32_t)u_tx;
                        tr_ext.map3d.tile_z = (int32_t)u_tz;
                        tr_ext.map3d.dir = (int32_t)u_dir;
                        tr_ext.map3d.light_mode = (int32_t)u_lm;
                        tr_ext.map3d.show_minimap = (int32_t)u_mm;
                        tr_ext.map3d.override_count = ov_cnt;
                        for (uint32_t i = 0; ok_tr && i < ov_cnt; i++) {
                            uint16_t ox = 0, oz = 0;
                            uint8_t oval = 0;
                            if (r_u16(fp, &ox) != 0 || r_u16(fp, &oz) != 0 || fread(&oval, 1, 1, fp) != 1) {
                                ok_tr = 0;
                                break;
                            }
                            tr_ext.map3d.overrides[i].tx = (int16_t)ox;
                            tr_ext.map3d.overrides[i].tz = (int16_t)oz;
                            tr_ext.map3d.overrides[i].val = oval;
                        }
                    }

                    uint32_t area_cnt = 0;
                    if (ok_tr && (r_u32(fp, &area_cnt) != 0 || area_cnt > 16u)) ok_tr = 0;
                    for (uint32_t i = 0; ok_tr && i < area_cnt; i++) {
                        uint32_t alen = 0;
                        if (r_u32(fp, &alen) != 0 || alen > 63u) { ok_tr = 0; break; }
                        char abuf[64];
                        if (alen > 0 && fread(abuf, 1, alen, fp) != alen) { ok_tr = 0; break; }
                        abuf[alen] = 0;
                        if (i < AI6_SAVE_MAX_AREAS) snprintf(tr_ext.area_names[i], sizeof(tr_ext.area_names[i]), "%s", abuf);
                    }

                    uint32_t sp_cnt = 0;
                    if (ok_tr && (r_u32(fp, &sp_cnt) != 0 || sp_cnt > AI6_SAVE_MAX_SPRITES)) ok_tr = 0;
                    if (ok_tr) tr_ext.sprite_count = sp_cnt;
                    for (uint32_t i = 0; ok_tr && i < sp_cnt; i++) {
                        uint32_t u_slot = 0, u_vis = 0, slen = 0;
                        uint32_t ux = 0, uy = 0, usx = 0, usy = 0, usw = 0, ush = 0, ua = 0;
                        if (r_u32(fp, &u_slot) != 0 || r_u32(fp, &u_vis) != 0 ||
                            r_u32(fp, &slen) != 0 || slen > 127u) {
                            ok_tr = 0;
                            break;
                        }
                        Ai6SavedSpriteState *sp = &tr_ext.sprites[i];
                        memset(sp, 0, sizeof(*sp));
                        sp->slot_idx = (int32_t)u_slot;
                        sp->visible = (int32_t)u_vis;
                        if (slen > 0 && fread(sp->name, 1, slen, fp) != slen) { ok_tr = 0; break; }
                        sp->name[slen] = 0;
                        if (r_u32(fp, &ux) != 0 || r_u32(fp, &uy) != 0 ||
                            r_u32(fp, &usx) != 0 || r_u32(fp, &usy) != 0 ||
                            r_u32(fp, &usw) != 0 || r_u32(fp, &ush) != 0 ||
                            r_u32(fp, &ua) != 0) {
                            ok_tr = 0;
                            break;
                        }
                        sp->x = (int32_t)ux; sp->y = (int32_t)uy;
                        sp->sx = (int32_t)usx; sp->sy = (int32_t)usy;
                        sp->sw = (int32_t)usw; sp->sh = (int32_t)ush;
                        sp->alpha = (uint8_t)(ua & 0xFFu);
                    }
                    if (ok_tr && ver >= 4u) {
                        uint32_t u_cvis = 0, blen = 0, alen = 0, xlen = 0, u_eb = 0, u_ec = 0;
                        if (r_u32(fp, &u_cvis) != 0 || r_u32(fp, &blen) != 0 || blen > 127u) {
                            ok_tr = 0;
                        } else {
                            tr_ext.ch.visible = (int32_t)u_cvis;
                            if (blen > 0 && fread(tr_ext.ch.base_name, 1, blen, fp) != blen) ok_tr = 0;
                            tr_ext.ch.base_name[blen] = 0;
                        }
                        if (ok_tr && (r_u32(fp, &alen) != 0 || alen > 127u)) {
                            ok_tr = 0;
                        } else if (ok_tr) {
                            if (alen > 0 && fread(tr_ext.ch.anim_name, 1, alen, fp) != alen) ok_tr = 0;
                            tr_ext.ch.anim_name[alen] = 0;
                        }
                        if (ok_tr && (r_u32(fp, &xlen) != 0 || xlen > 127u)) {
                            ok_tr = 0;
                        } else if (ok_tr) {
                            if (xlen > 0 && fread(tr_ext.ch.ax_name, 1, xlen, fp) != xlen) ok_tr = 0;
                            tr_ext.ch.ax_name[xlen] = 0;
                        }
                        if (ok_tr && (r_u32(fp, &u_eb) != 0 || r_u32(fp, &u_ec) != 0)) {
                            ok_tr = 0;
                        } else if (ok_tr) {
                            tr_ext.ch.expr_bank = (int32_t)u_eb;
                            tr_ext.ch.expr_cell = (int32_t)u_ec;
                        }
                        uint32_t sw = 0, sh = 0, zlen = 0;
                        if (ok_tr && (r_u32(fp, &sw) != 0 || r_u32(fp, &sh) != 0 || r_u32(fp, &zlen) != 0)) {
                            ok_tr = 0;
                        } else if (ok_tr && zlen > 0) {
                            if (sw == 0 || sh == 0 || sw > 1920u || sh > 1200u || zlen > 8u * 1024u * 1024u) {
                                ok_tr = 0;
                            } else {
                                tr_ext.snap_zbuf = (uint8_t *)malloc(zlen);
                                if (!tr_ext.snap_zbuf || fread(tr_ext.snap_zbuf, 1, zlen, fp) != zlen) {
                                    ai6_save_ext_free(&tr_ext);
                                    ok_tr = 0;
                                } else {
                                    tr_ext.snap_w = sw;
                                    tr_ext.snap_h = sh;
                                    tr_ext.snap_zlen = zlen;
                                }
                            }
                        }
                    }
                    if (ok_tr) tr_has_ext = 1;
                    else ai6_save_ext_free(&tr_ext);
                }
            }
            if (ok_tr) {
                tmp->gword_count = gwc;
                tmp->gdword_count = gdwc;
                has_trailer = 1;
            } else {
                ai6_save_ext_free(&tr_ext);
            }
        }
    }

    fclose(fp);

    /* Commit validated data into live VM (zeroing all tail regions cleanly) */
    if (out_script_name && script_cap > 0) snprintf(out_script_name, script_cap, "%s", name_buf);
    if (!load_global_only) {
        uint32_t n0 = g0_cnt < AI6_VM_GLOBALS_CAP ? g0_cnt : AI6_VM_GLOBALS_CAP;
        for (uint32_t i = 0; i < n0; i++) {
            ai6_val_free(&vm->globals[0][i]);
            vm->globals[0][i] = tmp->globals[0][i];
            tmp->globals[0][i].str = NULL;
            tmp->globals[0][i].number = 0;
        }
        for (uint32_t i = n0; i < AI6_VM_GLOBALS_CAP; i++) {
            ai6_val_free(&vm->globals[0][i]);
        }
        vm->global_count[0] = n0;

        if (tmp->byte_count > 0) memcpy(vm->bytes, tmp->bytes, tmp->byte_count);
        if (tmp->byte_count < AI6_VM_BYTES_CAP) {
            memset(vm->bytes + tmp->byte_count, 0, AI6_VM_BYTES_CAP - tmp->byte_count);
        }
        vm->byte_count = tmp->byte_count;

        if (tmp->word_count > 0) memcpy(vm->words, tmp->words, (size_t)tmp->word_count * 2u);
        if (tmp->word_count < AI6_VM_WORDS_CAP) {
            memset(vm->words + tmp->word_count, 0, (size_t)(AI6_VM_WORDS_CAP - tmp->word_count) * 2u);
        }
        vm->word_count = tmp->word_count;

        uint32_t n1 = g1_cnt < AI6_VM_GLOBALS_CAP ? g1_cnt : AI6_VM_GLOBALS_CAP;
        for (uint32_t i = 0; i < n1; i++) {
            ai6_val_free(&vm->globals[1][i]);
            vm->globals[1][i] = tmp->globals[1][i];
            tmp->globals[1][i].str = NULL;
            tmp->globals[1][i].number = 0;
        }
        for (uint32_t i = n1; i < AI6_VM_GLOBALS_CAP; i++) {
            ai6_val_free(&vm->globals[1][i]);
        }
        vm->global_count[1] = n1;
    }
    if (has_gbytes) {
        if (tmp->gbyte_count > 0) memcpy(vm->gbytes, tmp->gbytes, tmp->gbyte_count);
        if (tmp->gbyte_count < AI6_VM_GBYTES_CAP) {
            memset(vm->gbytes + tmp->gbyte_count, 0, AI6_VM_GBYTES_CAP - tmp->gbyte_count);
        }
        vm->gbyte_count = tmp->gbyte_count;
    }
    if (has_trailer) {
        if (tmp->gword_count > 0) memcpy(vm->gwords, tmp->gwords, (size_t)tmp->gword_count * 2u);
        if (tmp->gword_count < AI6_VM_WORDS_CAP) {
            memset(vm->gwords + tmp->gword_count, 0, (size_t)(AI6_VM_WORDS_CAP - tmp->gword_count) * 2u);
        }
        vm->gword_count = tmp->gword_count;

        if (tmp->gdword_count > 0) memcpy(vm->gdwords, tmp->gdwords, (size_t)tmp->gdword_count * 4u);
        if (tmp->gdword_count < AI6_VM_WORDS_CAP) {
            memset(vm->gdwords + tmp->gdword_count, 0, (size_t)(AI6_VM_WORDS_CAP - tmp->gdword_count) * 4u);
        }
        vm->gdword_count = tmp->gdword_count;

        if (out_bg_name && bg_cap > 0) snprintf(out_bg_name, bg_cap, "%s", tr_bg);
        if (out_bgm_name && bgm_cap > 0) snprintf(out_bgm_name, bgm_cap, "%s", tr_bgm);
        if (out_stack && max_stack > 0 && tr_stack_cnt > 0) {
            unsigned copy_cnt = tr_stack_cnt < max_stack ? tr_stack_cnt : max_stack;
            memcpy(out_stack, tr_stack, (size_t)copy_cnt * sizeof(Ai6SavedScriptFrame));
            if (out_stack_count) *out_stack_count = copy_cnt;
        }
        if (out_ext) {
            if (tr_has_ext) {
                *out_ext = tr_ext;
                tr_ext.snap_zbuf = NULL;
            }
            out_ext->has_ai6e_trailer = 1;
        }
    }

    ai6_save_ext_free(&tr_ext);
    ai6_vm_destroy(tmp);
    return 0;

fail:
    fclose(fp);
    ai6_vm_destroy(tmp);
    return -1;
}

int ai6_save_read_flag_v2(const char *save_dir, int slot, Ai6Vm *vm,
                          char *out_script_name, size_t script_cap,
                          char *out_bg_name, size_t bg_cap,
                          char *out_bgm_name, size_t bgm_cap,
                          Ai6SavedScriptFrame *out_stack, unsigned max_stack,
                          unsigned *out_stack_count, int load_global_only) {
    return ai6_save_read_flag_v3(save_dir, slot, vm, out_script_name, script_cap,
                                 out_bg_name, bg_cap, out_bgm_name, bgm_cap,
                                 out_stack, max_stack, out_stack_count,
                                 NULL, load_global_only);
}

int ai6_save_read_flag_ex(const char *save_dir, int slot, Ai6Vm *vm,
                          char *out_script_name, size_t script_cap,
                          char *out_bg_name, size_t bg_cap,
                          char *out_bgm_name, size_t bgm_cap,
                          int load_global_only) {
    return ai6_save_read_flag_v2(save_dir, slot, vm, out_script_name, script_cap,
                                 out_bg_name, bg_cap, out_bgm_name, bgm_cap,
                                 NULL, 0, NULL, load_global_only);
}

int ai6_save_read_flag(const char *save_dir, int slot, Ai6Vm *vm,
                       char *out_script_name, size_t script_cap, int load_global_only) {
    return ai6_save_read_flag_ex(save_dir, slot, vm, out_script_name, script_cap,
                                 NULL, 0, NULL, 0, load_global_only);
}

int ai6_save_load_global(const char *save_dir, Ai6Vm *vm) {
    return ai6_save_read_flag(save_dir, 0, vm, NULL, 0, 1);
}

int ai6_save_write_global(const char *save_dir, const Ai6Vm *vm) {
    return ai6_save_write_flag(save_dir, 0, vm, "flagini.mes", 0);
}

static int merge_global(const char *save_dir, const Ai6Vm *vm, int create_missing) {
    if (!save_dir || !save_dir[0] || !vm) return -1;
    Ai6Vm *tmp = ai6_vm_create();
    if (!tmp) return -1;
    tmp->byte_count = vm->byte_count;
    tmp->word_count = vm->word_count;
    tmp->gbyte_count = vm->gbyte_count;
    tmp->gword_count = vm->gword_count;
    tmp->gdword_count = vm->gdword_count;
    tmp->global_count[0] = vm->global_count[0];
    tmp->global_count[1] = vm->global_count[1];
    if (ai6_save_read_flag(save_dir, 0, tmp, NULL, 0, 0) == 0) {
        unsigned bc = vm->byte_count ? vm->byte_count : 4096u;
        if (bc > AI6_VM_BYTES_CAP) bc = AI6_VM_BYTES_CAP;
        if (bc > tmp->byte_count) tmp->byte_count = bc;
        for (unsigned i = 0; i < bc; i++) {
            if (vm->bytes[i] > tmp->bytes[i]) tmp->bytes[i] = vm->bytes[i];
        }
        if (vm->global_count[1] > 53u && !vm->globals[1][53].str &&
            !tmp->globals[1][53].str && vm->globals[1][53].number > tmp->globals[1][53].number) {
            tmp->globals[1][53].number = vm->globals[1][53].number;
            if (tmp->global_count[1] <= 53u) tmp->global_count[1] = 54u;
        }
        unsigned gbc = vm->gbyte_count ? vm->gbyte_count : 6000u;
        if (gbc > AI6_VM_GBYTES_CAP) gbc = AI6_VM_GBYTES_CAP;
        if (gbc > tmp->gbyte_count) tmp->gbyte_count = gbc;
        for (unsigned i = 0; i < gbc; i++) {
            if (vm->gbytes[i] > tmp->gbytes[i]) tmp->gbytes[i] = vm->gbytes[i];
        }
        uint32_t gwc = effective_gword_count(vm);
        if (gwc > tmp->gword_count) tmp->gword_count = gwc;
        for (uint32_t i = 0; i < gwc; i++) {
            if (vm->gwords[i] != 0) tmp->gwords[i] = vm->gwords[i];
        }
        uint32_t gdwc = effective_gdword_count(vm);
        if (gdwc > tmp->gdword_count) tmp->gdword_count = gdwc;
        for (uint32_t i = 0; i < gdwc; i++) {
            if (vm->gdwords[i] != 0) tmp->gdwords[i] = vm->gdwords[i];
        }
    } else if (!create_missing) {
        ai6_vm_destroy(tmp);
        return 0;
    } else {
        /* Avoid creating a brand-new all-zero FLAG000 if the VM has no initialized state yet
         * (e.g., exiting during start.mes logo before main.mes sets dresser identity defaults). */
        int has_any = 0;
        for (unsigned i = 0; !has_any && i < AI6_VM_BYTES_CAP; i++) if (vm->bytes[i] != 0) has_any = 1;
        for (unsigned i = 0; !has_any && i < AI6_VM_WORDS_CAP; i++) if (vm->words[i] != 0) has_any = 1;
        for (unsigned i = 0; !has_any && i < AI6_VM_GBYTES_CAP; i++) if (vm->gbytes[i] != 0) has_any = 1;
        for (unsigned i = 0; !has_any && i < AI6_VM_WORDS_CAP; i++) if (vm->gwords[i] != 0 || vm->gdwords[i] != 0) has_any = 1;
        if (!has_any && vm->global_count[1] > 53u && !vm->globals[1][53].str && vm->globals[1][53].number != 0) {
            has_any = 1;
        }
        if (!has_any) {
            ai6_vm_destroy(tmp);
            return 0;
        }
        memcpy(tmp->bytes, vm->bytes, sizeof(tmp->bytes));
        memcpy(tmp->words, vm->words, sizeof(tmp->words));
        memcpy(tmp->gbytes, vm->gbytes, sizeof(tmp->gbytes));
        memcpy(tmp->gwords, vm->gwords, sizeof(tmp->gwords));
        memcpy(tmp->gdwords, vm->gdwords, sizeof(tmp->gdwords));
        for (int g = 0; g < 2; g++) {
            for (unsigned i = 0; i < AI6_VM_GLOBALS_CAP; i++) {
                ai6_val_free(&tmp->globals[g][i]);
                tmp->globals[g][i] = ai6_val_dup(&vm->globals[g][i]);
            }
        }
    }
    int rc = ai6_save_write_flag(save_dir, 0, tmp, "flagini.mes", 0);
    ai6_vm_destroy(tmp);
    return rc;
}

int ai6_save_merge_global(const char *save_dir, const Ai6Vm *vm) {
    return merge_global(save_dir, vm, 1);
}

int ai6_save_merge_existing_global(const char *save_dir, const Ai6Vm *vm) {
    return merge_global(save_dir, vm, 0);
}

int ai6_save_remerge_global_into_vm_ex(const char *save_dir, Ai6Vm *vm,
                                       int merge_bytes_from, int merge_bytes_to,
                                       int biniku_dresser_keys) {
    if (!save_dir || !save_dir[0] || !vm) return -1;
    Ai6Vm *tmp = ai6_vm_create();
    if (!tmp) return -1;
    int load_global_only = (merge_bytes_from < 0 && !biniku_dresser_keys) ? 1 : 0;
    int rc = ai6_save_read_flag(save_dir, 0, tmp, NULL, 0, load_global_only);
    if (rc == 0) {
        if (merge_bytes_from >= 0 || biniku_dresser_keys) {
            unsigned bc = tmp->byte_count < AI6_VM_BYTES_CAP ? tmp->byte_count : AI6_VM_BYTES_CAP;
            unsigned end = bc;
            if (merge_bytes_to > 0 && (unsigned)merge_bytes_to < end) {
                end = (unsigned)merge_bytes_to;
            }
            if (biniku_dresser_keys) {
                /* Biniku-ONLY persistent global flags outside [2000..4095]:
                 * - bytes[800..810]: Mansion Keys 1..3 + Route/Ending clear flags (Otoha/Kaori/End15/Bangai)
                 * - globals[1][53]: has-saved-game flag used by Title Load button
                 * - words[0..89]: Dresser outfit unlocks persisted via SC 14 sub 8 in kigae.mes */
                if (bc > vm->byte_count) vm->byte_count = bc;
                for (unsigned i = 800u; i <= 810u && i < bc; i++) {
                    if (tmp->bytes[i] > vm->bytes[i]) vm->bytes[i] = tmp->bytes[i];
                }
                if (tmp->global_count[1] > 53u && !tmp->globals[1][53].str &&
                    !vm->globals[1][53].str && tmp->globals[1][53].number > vm->globals[1][53].number) {
                    vm->globals[1][53].number = tmp->globals[1][53].number;
                    if (vm->global_count[1] <= 53u) vm->global_count[1] = 54u;
                }
                if (tmp->word_count >= 90u) {
                    /* FLAG000 exists and holds persisted Dresser outfit mappings (even if all 0). */
                    memcpy(vm->words, tmp->words, 90u * sizeof(uint16_t));
                    if (vm->word_count < 90u) vm->word_count = 90u;
                }
            }
            if (merge_bytes_from >= 0 && (unsigned)merge_bytes_from < end) {
                if (end > vm->byte_count) vm->byte_count = end;
                for (unsigned i = (unsigned)merge_bytes_from; i < end; i++) {
                    if (tmp->bytes[i] > vm->bytes[i]) vm->bytes[i] = tmp->bytes[i];
                }
            }
        }
        unsigned gbc = tmp->gbyte_count < AI6_VM_GBYTES_CAP ? tmp->gbyte_count : AI6_VM_GBYTES_CAP;
        if (gbc > vm->gbyte_count) vm->gbyte_count = gbc;
        for (unsigned i = 0; i < gbc; i++) {
            if (tmp->gbytes[i] > vm->gbytes[i]) vm->gbytes[i] = tmp->gbytes[i];
        }
        uint32_t gwc = effective_gword_count(tmp);
        if (gwc > vm->gword_count) vm->gword_count = gwc;
        for (uint32_t i = 0; i < gwc; i++) {
            if (tmp->gwords[i] != 0) vm->gwords[i] = tmp->gwords[i];
        }
        uint32_t gdwc = effective_gdword_count(tmp);
        if (gdwc > vm->gdword_count) vm->gdword_count = gdwc;
        for (uint32_t i = 0; i < gdwc; i++) {
            if (tmp->gdwords[i] != 0) vm->gdwords[i] = tmp->gdwords[i];
        }
    }
    ai6_vm_destroy(tmp);
    return rc;
}

int ai6_save_remerge_global_into_vm(const char *save_dir, Ai6Vm *vm) {
    return ai6_save_remerge_global_into_vm_ex(save_dir, vm, -1, 0, 0);
}

int ai6_save_read_range(const char *save_dir, int slot, Ai6Vm *vm, int kind, int start, int count) {
    if (!save_dir || !vm || slot < 0 || start < 0 || count <= 0) return -1;
    Ai6Vm *tmp = ai6_vm_create();
    if (!tmp) return -1;
    /* PC-accurate: if FLAG%03d does not exist yet (e.g. fresh startup when main.mes calls
     * SC 14 sub 4(0, 0, 90) after setting identity defaults), leave existing VM values intact! */
    if (ai6_save_read_flag(save_dir, slot, tmp, NULL, 0, 0) != 0) {
        ai6_vm_destroy(tmp);
        return -1;
    }
    if (kind == 3) {
        if (start < AI6_VM_BYTES_CAP) {
            unsigned end = (unsigned)start;
            for (int i = 0; i < count && i < AI6_VM_BYTES_CAP - start; i++) {
                vm->bytes[start + i] = tmp->bytes[start + i];
                end = (unsigned)(start + i + 1);
            }
            if (end > (unsigned)AI6_VM_BYTES_CAP) end = AI6_VM_BYTES_CAP;
            if (end > (unsigned)start && end > vm->byte_count) vm->byte_count = end;
        }
    } else if (kind == 4) {
        if (start < AI6_VM_WORDS_CAP) {
            unsigned end = (unsigned)start;
            for (int i = 0; i < count && i < AI6_VM_WORDS_CAP - start; i++) {
                vm->words[start + i] = tmp->words[start + i];
                end = (unsigned)(start + i + 1);
            }
            if (end > (unsigned)AI6_VM_WORDS_CAP) end = AI6_VM_WORDS_CAP;
            if (end > (unsigned)start && end > vm->word_count) vm->word_count = end;
        }
    } else if (kind == 5) {
        if (start < AI6_VM_GBYTES_CAP) {
            unsigned end = (unsigned)start;
            for (int i = 0; i < count && i < AI6_VM_GBYTES_CAP - start; i++) {
                vm->gbytes[start + i] = tmp->gbytes[start + i];
                end = (unsigned)(start + i + 1);
            }
            if (end > (unsigned)AI6_VM_GBYTES_CAP) end = AI6_VM_GBYTES_CAP;
            if (end > (unsigned)start && end > vm->gbyte_count) vm->gbyte_count = end;
        }
    } else if (kind == 6) {
        if (start < AI6_VM_GLOBALS_CAP) {
            unsigned end = (unsigned)start;
            for (int i = 0; i < count && i < AI6_VM_GLOBALS_CAP - start; i++) {
                ai6_val_free(&vm->globals[1][start + i]);
                vm->globals[1][start + i] = ai6_val_dup(&tmp->globals[1][start + i]);
                end = (unsigned)(start + i + 1);
            }
            if (end > (unsigned)AI6_VM_GLOBALS_CAP) end = AI6_VM_GLOBALS_CAP;
            if (end > (unsigned)start && end > vm->global_count[1]) vm->global_count[1] = end;
        }
    }
    ai6_vm_destroy(tmp);
    return 0;
}

int ai6_save_write_range(const char *save_dir, int slot, const Ai6Vm *vm, int kind, int start, int count) {
    if (!save_dir || !save_dir[0] || !vm || slot < 0 || start < 0 || count <= 0) return -1;
    Ai6Vm *tmp = ai6_vm_create();
    if (!tmp) return -1;

    char sname[260] = "";
    char tr_bg[257] = "";
    char tr_bgm[257] = "";
    Ai6SavedScriptFrame saved_stack[AI6_VM_MAX_SCRIPTS];
    unsigned saved_stack_cnt = 0;
    Ai6SaveExtV3 ext;
    memset(&ext, 0, sizeof(ext));

    int existed = (ai6_save_read_flag_v3(save_dir, slot, tmp, sname, sizeof(sname),
                                         tr_bg, sizeof(tr_bg), tr_bgm, sizeof(tr_bgm),
                                         saved_stack, AI6_VM_MAX_SCRIPTS, &saved_stack_cnt,
                                         &ext, 0) == 0);
    if (!existed) {
        if (slot == 0) snprintf(sname, sizeof(sname), "flagini.mes");
        tmp->byte_count = vm->byte_count;
        tmp->word_count = vm->word_count;
        tmp->gbyte_count = vm->gbyte_count;
        tmp->gword_count = vm->gword_count;
        tmp->gdword_count = vm->gdword_count;
        tmp->global_count[0] = vm->global_count[0];
        tmp->global_count[1] = vm->global_count[1];
        if (slot == 0) {
            memcpy(tmp->words, vm->words, sizeof(tmp->words));
            memcpy(tmp->gbytes, vm->gbytes, sizeof(tmp->gbytes));
            memcpy(tmp->gwords, vm->gwords, sizeof(tmp->gwords));
            memcpy(tmp->gdwords, vm->gdwords, sizeof(tmp->gdwords));
        }
    }

    if (kind == 7) {
        if (start < AI6_VM_BYTES_CAP) {
            unsigned end = (unsigned)start;
            for (int i = 0; i < count && i < AI6_VM_BYTES_CAP - start; i++) {
                tmp->bytes[start + i] = vm->bytes[start + i];
                end = (unsigned)(start + i + 1);
            }
            if (end > (unsigned)AI6_VM_BYTES_CAP) end = AI6_VM_BYTES_CAP;
            if (end > (unsigned)start && end > tmp->byte_count) tmp->byte_count = end;
        }
    } else if (kind == 8) {
        if (start < AI6_VM_WORDS_CAP) {
            unsigned end = (unsigned)start;
            for (int i = 0; i < count && i < AI6_VM_WORDS_CAP - start; i++) {
                tmp->words[start + i] = vm->words[start + i];
                end = (unsigned)(start + i + 1);
            }
            if (end > (unsigned)AI6_VM_WORDS_CAP) end = AI6_VM_WORDS_CAP;
            if (end > (unsigned)start && end > tmp->word_count) tmp->word_count = end;
        }
    } else if (kind == 9) {
        if (start < AI6_VM_GBYTES_CAP) {
            unsigned end = (unsigned)start;
            for (int i = 0; i < count && i < AI6_VM_GBYTES_CAP - start; i++) {
                tmp->gbytes[start + i] = vm->gbytes[start + i];
                end = (unsigned)(start + i + 1);
            }
            if (end > (unsigned)AI6_VM_GBYTES_CAP) end = AI6_VM_GBYTES_CAP;
            if (end > (unsigned)start && end > tmp->gbyte_count) tmp->gbyte_count = end;
        }
    } else if (kind == 10) {
        if (start < AI6_VM_GLOBALS_CAP) {
            unsigned end = (unsigned)start;
            for (int i = 0; i < count && i < AI6_VM_GLOBALS_CAP - start; i++) {
                ai6_val_free(&tmp->globals[1][start + i]);
                tmp->globals[1][start + i] = ai6_val_dup(&vm->globals[1][start + i]);
                end = (unsigned)(start + i + 1);
            }
            if (end > (unsigned)AI6_VM_GLOBALS_CAP) end = AI6_VM_GLOBALS_CAP;
            if (end > (unsigned)start && end > tmp->global_count[1]) tmp->global_count[1] = end;
        }
    }

    uint32_t ckpt = (uint32_t)tmp->globals[0][48].number;
    int write_trailer = (slot == 0) ? 1 : (existed && ext.has_ai6e_trailer);
    int rc = write_flag_internal(save_dir, slot, tmp, sname, ckpt,
                                 tr_bg, tr_bgm,
                                 saved_stack, saved_stack_cnt,
                                 (slot != 0 && existed && ext.has_ai6e_trailer) ? &ext : NULL,
                                 write_trailer);
    ai6_save_ext_free(&ext);
    ai6_vm_destroy(tmp);
    return rc;
}

/* Thumbnail: 200x150 BGRA stored atomically as raw 12-byte header + BGRA */
int ai6_save_write_thumb(const char *save_dir, int slot, const Ai6Image *screen) {
    if (!screen || !screen->bgra || screen->w <= 0 || screen->h <= 0) return -1;
    char p[768], tmp_p[800], canon_name[32];
    if (format_thumb_path_write(save_dir, slot, p, sizeof(p), canon_name, sizeof(canon_name)) != 0) return -1;
    ensure_dir(save_dir);
    snprintf(tmp_p, sizeof(tmp_p), "%s.tmp", p);
    FILE *fp = fopen(tmp_p, "wb");
    if (!fp) return -1;

    int ok = 1;
    int tw = 200, th = 150;
    if (fwrite("THM2", 1, 4, fp) != 4 || w_u32(fp, (uint32_t)tw) != 0 || w_u32(fp, (uint32_t)th) != 0) {
        ok = 0;
    }
    uint8_t row[200 * 4];
    for (int y = 0; ok && y < th; y++) {
        int sy = (y * screen->h) / th;
        if (sy >= screen->h) sy = screen->h - 1;
        for (int x = 0; x < tw; x++) {
            int sx = (x * screen->w) / tw;
            if (sx >= screen->w) sx = screen->w - 1;
            const uint8_t *sp = screen->bgra + ((size_t)sy * (size_t)screen->w + (size_t)sx) * 4u;
            row[x * 4 + 0] = sp[0];
            row[x * 4 + 1] = sp[1];
            row[x * 4 + 2] = sp[2];
            row[x * 4 + 3] = 255;
        }
        if (fwrite(row, 1, sizeof(row), fp) != sizeof(row)) ok = 0;
    }
    if (ok && (fflush(fp) != 0 || ferror(fp))) ok = 0;
    if (fclose(fp) != 0) ok = 0;
    if (!ok) {
        remove(tmp_p);
        return -1;
    }
    if (ai6_replace_file(tmp_p, p) != 0) {
        remove(tmp_p);
        return -1;
    }
    remove_other_case_variants(save_dir, canon_name);
    return 0;
}

int ai6_save_read_thumb(const char *save_dir, int slot, Ai6Image *out_img) {
    if (!out_img) return -1;
    char p[768];
    if (format_thumb_path_read(save_dir, slot, p, sizeof(p)) != 0) return -1;
    FILE *fp = fopen(p, "rb");
    if (!fp) return -1;
    uint8_t magic[4];
    if (fread(magic, 1, 4, fp) != 4) { fclose(fp); return -1; }
    if (memcmp(magic, "THM2", 4) == 0) {
        uint32_t tw = 0, th = 0;
        if (r_u32(fp, &tw) != 0 || r_u32(fp, &th) != 0 || tw == 0 || th == 0 || tw > 2048 || th > 2048) {
            fclose(fp);
            return -1;
        }
        if (ai6_image_alloc(out_img, (int)tw, (int)th) != 0) { fclose(fp); return -1; }
        size_t n = (size_t)tw * (size_t)th * 4u;
        if (fread(out_img->bgra, 1, n, fp) != n) { ai6_image_free(out_img); fclose(fp); return -1; }
        fclose(fp);
        return 0;
    }
    if (fseek(fp, 0, SEEK_END) == 0) {
        long sz = ftell(fp);
        /* Arbitrary valid BMP thumbnail (le32 w/h, bfOffBits, 8/16/24/32-bit, up to 2048x2048) */
        if (magic[0] == 'B' && magic[1] == 'M' && sz >= 54 && sz <= 32 * 1024 * 1024 && fseek(fp, 0, SEEK_SET) == 0) {
            uint8_t *buf = (uint8_t *)malloc((size_t)sz);
            if (buf) {
                int rc = -1;
                if (fread(buf, 1, (size_t)sz, fp) == (size_t)sz) {
                    Ai6Image img;
                    if (ai6_rmt_decode(buf, (size_t)sz, &img) == 0) {
                        if (img.w > 0 && img.w <= 2048 && img.h > 0 && img.h <= 2048) {
                            ai6_image_free(out_img);
                            *out_img = img;
                            rc = 0;
                        } else {
                            ai6_image_free(&img);
                        }
                    }
                }
                free(buf);
                fclose(fp);
                return rc;
            }
        }
        /* PC AI6WIN raw uncompressed BGRA/BGR thumbnails (e.g. biniku/debris/gatenkei 336x252x4 = 338688 bytes) */
        static const struct { int w, h, bpp; } k_pc_thumbs[] = {
            { 336, 252, 4 }, { 320, 240, 4 }, { 256, 192, 4 }, { 200, 150, 4 },
            { 184, 138, 4 }, { 160, 120, 4 }, { 144, 108, 4 }, { 128,  96, 4 },
            { 120,  90, 4 }, { 336, 252, 3 }, { 320, 240, 3 }, { 200, 150, 3 },
            { 160, 120, 3 }
        };
        for (size_t i = 0; i < sizeof(k_pc_thumbs) / sizeof(k_pc_thumbs[0]); i++) {
            long expect = (long)k_pc_thumbs[i].w * (long)k_pc_thumbs[i].h * (long)k_pc_thumbs[i].bpp;
            if (sz == expect && fseek(fp, 0, SEEK_SET) == 0) {
                int tw = k_pc_thumbs[i].w, th = k_pc_thumbs[i].h, bpp = k_pc_thumbs[i].bpp;
                Ai6Image img;
                memset(&img, 0, sizeof(img));
                if (ai6_image_alloc(&img, tw, th) == 0) {
                    int ok = 0;
                    /* PC AI6WIN writes raw Thm%03u directly from a Windows bottom-up DIBSection
                     * (row 0 in file = bottom of image), so flip rows vertically into top-down BGRA. */
                    if (bpp == 4) {
                        size_t row_bytes = (size_t)tw * 4u;
                        ok = 1;
                        for (int y = th - 1; y >= 0; y--) {
                            uint8_t *dst = img.bgra + (size_t)y * row_bytes;
                            if (fread(dst, 1, row_bytes, fp) != row_bytes) {
                                ok = 0;
                                break;
                            }
                            for (int x = 0; x < tw; x++) dst[x * 4 + 3] = 255;
                        }
                    } else {
                        size_t row_bytes = (size_t)tw * 3u;
                        uint8_t *raw = (uint8_t *)malloc(row_bytes);
                        if (raw) {
                            ok = 1;
                            for (int y = th - 1; y >= 0; y--) {
                                if (fread(raw, 1, row_bytes, fp) != row_bytes) {
                                    ok = 0;
                                    break;
                                }
                                uint8_t *dst = img.bgra + (size_t)y * (size_t)tw * 4u;
                                for (int x = 0; x < tw; x++) {
                                    dst[x * 4 + 0] = raw[x * 3 + 0];
                                    dst[x * 4 + 1] = raw[x * 3 + 1];
                                    dst[x * 4 + 2] = raw[x * 3 + 2];
                                    dst[x * 4 + 3] = 255;
                                }
                            }
                            free(raw);
                        }
                    }
                    if (ok) {
                        ai6_image_free(out_img);
                        *out_img = img;
                        fclose(fp);
                        return 0;
                    }
                    ai6_image_free(&img);
                }
                break;
            }
        }
    }
    fclose(fp);
    return -1;
}

int ai6_onemes_load(const char *save_dir, uint8_t *bits, size_t bit_bytes) {
    if (!save_dir || !save_dir[0] || !bits || bit_bytes == 0) return -1;
    char p[768];
    int found = 0;
    if (resolve_save_file_ci(save_dir, "onemes.dat", p, sizeof(p), &found) != 0 || !found) return -1;
    FILE *fp = fopen(p, "rb");
    if (!fp) return -1;
    size_t n = fread(bits, 1, bit_bytes, fp);
    fclose(fp);
    return (n > 0) ? 0 : -1;
}

int ai6_onemes_save(const char *save_dir, const uint8_t *bits, size_t bit_bytes) {
    if (!save_dir || !save_dir[0] || !bits || bit_bytes == 0) return -1;
    ensure_dir(save_dir);
    char p[768], tmp_p[800];
    snprintf(p, sizeof(p), "%s/onemes.dat", save_dir);
    snprintf(tmp_p, sizeof(tmp_p), "%s.tmp", p);
    FILE *fp = fopen(tmp_p, "wb");
    if (!fp) return -1;
    int ok = (fwrite(bits, 1, bit_bytes, fp) == bit_bytes);
    if (ok && (fflush(fp) != 0 || ferror(fp))) ok = 0;
    if (fclose(fp) != 0) ok = 0;
    if (!ok) {
        remove(tmp_p);
        return -1;
    }
    if (ai6_replace_file(tmp_p, p) != 0) {
        remove(tmp_p);
        return -1;
    }
    remove_other_case_variants(save_dir, "onemes.dat");
    return 0;
}

/* ---- PC SaveData%03u.dat (SC 28 CFuncSave) key-value store ---- */

void ai6_savedata_init(Ai6SaveData *sd) {
    if (!sd) return;
    sd->entries = NULL;
    sd->count = 0;
    sd->cap = 0;
}

void ai6_savedata_clear(Ai6SaveData *sd) {
    if (!sd) return;
    for (uint32_t i = 0; i < sd->count; i++) {
        for (uint32_t j = 0; j < sd->entries[i].val_count; j++) {
            ai6_val_free(&sd->entries[i].vals[j]);
        }
        free(sd->entries[i].vals);
    }
    sd->count = 0;
}

void ai6_savedata_free(Ai6SaveData *sd) {
    if (!sd) return;
    ai6_savedata_clear(sd);
    free(sd->entries);
    sd->entries = NULL;
    sd->cap = 0;
}

int ai6_savedata_copy(Ai6SaveData *dst, const Ai6SaveData *src) {
    if (!dst || !src) return -1;
    if (dst == src) return 0;
    ai6_savedata_clear(dst);
    for (uint32_t i = 0; i < src->count; i++) {
        uint16_t cat = (uint16_t)(src->entries[i].key >> 16);
        uint16_t id  = (uint16_t)(src->entries[i].key & 0xFFFFu);
        if (ai6_savedata_set(dst, cat, id, src->entries[i].vals, src->entries[i].val_count) != 0) {
            return -1;
        }
    }
    return 0;
}

int ai6_savedata_set(Ai6SaveData *sd, uint16_t cat, uint16_t id, const Ai6Value *vals, uint32_t count) {
    if (!sd || count > 256u) return -1;
    uint32_t key = ((uint32_t)cat << 16) | (uint32_t)id;
    Ai6Value *copy = NULL;
    if (count > 0) {
        if (!vals) return -1;
        copy = (Ai6Value *)calloc(count, sizeof(Ai6Value));
        if (!copy) return -1;
        for (uint32_t i = 0; i < count; i++) {
            copy[i] = ai6_val_dup(&vals[i]);
        }
    }
    for (uint32_t i = 0; i < sd->count; i++) {
        if (sd->entries[i].key == key) {
            for (uint32_t j = 0; j < sd->entries[i].val_count; j++) {
                ai6_val_free(&sd->entries[i].vals[j]);
            }
            free(sd->entries[i].vals);
            sd->entries[i].vals = copy;
            sd->entries[i].val_count = count;
            return 0;
        }
    }
    if (sd->count >= 4096u) {
        for (uint32_t j = 0; j < count; j++) ai6_val_free(&copy[j]);
        free(copy);
        return -1;
    }
    if (sd->count == sd->cap) {
        uint32_t ncap = sd->cap ? (sd->cap * 2u) : 32u;
        if (ncap > 4096u) ncap = 4096u;
        Ai6SaveDataEntry *ne = (Ai6SaveDataEntry *)realloc(sd->entries, (size_t)ncap * sizeof(Ai6SaveDataEntry));
        if (!ne) {
            for (uint32_t j = 0; j < count; j++) ai6_val_free(&copy[j]);
            free(copy);
            return -1;
        }
        sd->entries = ne;
        sd->cap = ncap;
    }
    sd->entries[sd->count].key = key;
    sd->entries[sd->count].val_count = count;
    sd->entries[sd->count].vals = copy;
    sd->count++;
    return 0;
}

const Ai6SaveDataEntry *ai6_savedata_get(const Ai6SaveData *sd, uint16_t cat, uint16_t id) {
    if (!sd) return NULL;
    uint32_t key = ((uint32_t)cat << 16) | (uint32_t)id;
    for (uint32_t i = 0; i < sd->count; i++) {
        if (sd->entries[i].key == key) return &sd->entries[i];
    }
    return NULL;
}

uint32_t ai6_savedata_list_ids(const Ai6SaveData *sd, uint16_t cat, uint16_t *out_ids, uint32_t max_ids) {
    if (!sd) return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < sd->count; i++) {
        if ((uint16_t)(sd->entries[i].key >> 16) == cat) {
            if (out_ids && n < max_ids) {
                out_ids[n] = (uint16_t)(sd->entries[i].key & 0xFFFFu);
            }
            n++;
        }
    }
    return n;
}

void ai6_savedata_delete(Ai6SaveData *sd, uint16_t cat, uint16_t id) {
    if (!sd) return;
    uint32_t key = ((uint32_t)cat << 16) | (uint32_t)id;
    for (uint32_t i = 0; i < sd->count; i++) {
        if (sd->entries[i].key == key) {
            for (uint32_t j = 0; j < sd->entries[i].val_count; j++) {
                ai6_val_free(&sd->entries[i].vals[j]);
            }
            free(sd->entries[i].vals);
            if (i + 1u < sd->count) {
                memmove(&sd->entries[i], &sd->entries[i + 1u],
                        (size_t)(sd->count - i - 1u) * sizeof(Ai6SaveDataEntry));
            }
            sd->count--;
            return;
        }
    }
}

void ai6_savedata_delete_cat(Ai6SaveData *sd, uint16_t cat) {
    if (!sd) return;
    uint32_t dst = 0;
    for (uint32_t i = 0; i < sd->count; i++) {
        if ((uint16_t)(sd->entries[i].key >> 16) == cat) {
            for (uint32_t j = 0; j < sd->entries[i].val_count; j++) {
                ai6_val_free(&sd->entries[i].vals[j]);
            }
            free(sd->entries[i].vals);
        } else {
            if (dst != i) sd->entries[dst] = sd->entries[i];
            dst++;
        }
    }
    sd->count = dst;
}

int ai6_savedata_has_scene_records(const Ai6SaveData *sd) {
    if (!sd) return 0;
    for (uint32_t i = 0; i < sd->count; i++) {
        if ((uint16_t)(sd->entries[i].key >> 16) != 0xFFFFu) return 1;
    }
    return 0;
}

int ai6_savedata_read(const char *save_dir, int slot, Ai6SaveData *sd) {
    if (!save_dir || !save_dir[0] || !sd) return -1;
    char p[768];
    if (format_savedata_path_read(save_dir, slot, p, sizeof(p)) != 0) return -1;
    FILE *fp = fopen(p, "rb");
    if (!fp) return -1;

    uint32_t rec_cnt = 0;
    if (r_u32(fp, &rec_cnt) != 0 || rec_cnt > 4096u) {
        fclose(fp);
        return -1;
    }
    Ai6SaveData tmp;
    ai6_savedata_init(&tmp);
    int ok = 1;
    for (uint32_t r = 0; ok && r < rec_cnt; r++) {
        uint32_t key = 0, vc = 0;
        if (r_u32(fp, &key) != 0 || r_u32(fp, &vc) != 0 || vc > 256u) {
            ok = 0;
            break;
        }
        Ai6Value *vals = NULL;
        if (vc > 0) {
            vals = (Ai6Value *)calloc(vc, sizeof(Ai6Value));
            if (!vals) { ok = 0; break; }
        }
        for (uint32_t j = 0; ok && j < vc; j++) {
            uint32_t type = 0, num = 0, sl = 0;
            if (r_u32(fp, &type) != 0 || r_u32(fp, &num) != 0 || r_u32(fp, &sl) != 0 || sl > 65536u) {
                ok = 0;
                break;
            }
            char *s = NULL;
            if (sl > 0) {
                s = (char *)malloc((size_t)sl + 1u);
                if (!s || fread(s, 1, sl, fp) != sl) {
                    free(s);
                    ok = 0;
                    break;
                }
                s[sl] = 0;
            }
            if (type == 1) {
                vals[j].str = s ? s : strdup("");
                vals[j].number = 0;
            } else {
                free(s);
                vals[j].str = NULL;
                vals[j].number = (int32_t)num;
            }
        }
        if (ok) {
            uint16_t cat = (uint16_t)(key >> 16);
            uint16_t id  = (uint16_t)(key & 0xFFFFu);
            if (ai6_savedata_set(&tmp, cat, id, vals, vc) != 0) ok = 0;
        }
        if (vals) {
            for (uint32_t j = 0; j < vc; j++) ai6_val_free(&vals[j]);
            free(vals);
        }
    }
    fclose(fp);
    if (!ok) {
        ai6_savedata_free(&tmp);
        return -1;
    }
    ai6_savedata_free(sd);
    *sd = tmp;
    return 0;
}

int ai6_savedata_write(const char *save_dir, int slot, const Ai6SaveData *sd) {
    if (!save_dir || !save_dir[0] || !sd) return -1;
    char canon_name[40];
    if (format_savedata_name(slot, canon_name, sizeof(canon_name)) != 0) return -1;
    char p[768], tmp_p[800];
    if ((size_t)snprintf(p, sizeof(p), "%s/%s", save_dir, canon_name) >= sizeof(p)) return -1;
    ensure_dir(save_dir);
    snprintf(tmp_p, sizeof(tmp_p), "%s.tmp", p);
    FILE *fp = fopen(tmp_p, "wb");
    if (!fp) return -1;

    int ok = (w_u32(fp, sd->count) == 0);
    for (uint32_t i = 0; ok && i < sd->count; i++) {
        const Ai6SaveDataEntry *e = &sd->entries[i];
        if (w_u32(fp, e->key) != 0 || w_u32(fp, e->val_count) != 0) { ok = 0; break; }
        for (uint32_t j = 0; ok && j < e->val_count; j++) {
            if (e->vals[j].str) {
                uint32_t sl = (uint32_t)strlen(e->vals[j].str);
                if (w_u32(fp, 1u) != 0 || w_u32(fp, 0u) != 0 || w_u32(fp, sl) != 0) { ok = 0; break; }
                if (sl > 0 && fwrite(e->vals[j].str, 1, sl, fp) != sl) { ok = 0; break; }
            } else {
                if (w_u32(fp, 0u) != 0 || w_u32(fp, (uint32_t)e->vals[j].number) != 0 || w_u32(fp, 0u) != 0) {
                    ok = 0;
                    break;
                }
            }
        }
    }
    if (ok && (fflush(fp) != 0 || ferror(fp))) ok = 0;
    if (fclose(fp) != 0) ok = 0;
    if (!ok) {
        remove(tmp_p);
        return -1;
    }
    if (ai6_replace_file(tmp_p, p) != 0) {
        remove(tmp_p);
        return -1;
    }
    remove_other_case_variants(save_dir, canon_name);
    return 0;
}

/* ---- One-time safe import of PC <game_dir>/save/ into save_dir when save_dir has no saves yet ---- */

static int parse_fixed_digits(const char *s, int len, int *out_val) {
    int v = 0;
    for (int i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') return 0;
        v = v * 10 + (s[i] - '0');
    }
    if (out_val) *out_val = v;
    return 1;
}

static int canonicalize_pc_save_filename(const char *name, char *out, size_t cap) {
    if (!name || !name[0] || !out || cap == 0) return 0;
    size_t len = strlen(name);
    int num = 0;
    if (len == 7 && strncasecmp(name, "flag", 4) == 0 && parse_fixed_digits(name + 4, 3, &num) && num >= 0 && num <= 101) {
        snprintf(out, cap, "FLAG%03d", num);
        return 1;
    }
    if (strcasecmp(name, "qflag") == 0) {
        snprintf(out, cap, "QFLAG");
        return 1;
    }
    if (len == 15 && strncasecmp(name, "savedata", 8) == 0 &&
        strcasecmp(name + 11, ".dat") == 0 && parse_fixed_digits(name + 8, 3, &num) && num >= 0 && num <= 101) {
        snprintf(out, cap, "SaveData%03d.dat", num);
        return 1;
    }
    if (strcasecmp(name, "qsavedata.dat") == 0) {
        snprintf(out, cap, "QSaveData.dat");
        return 1;
    }
    if (len == 6 && strncasecmp(name, "thm", 3) == 0 && parse_fixed_digits(name + 3, 3, &num) && num >= 0 && num <= 101) {
        snprintf(out, cap, "Thm%03d", num);
        return 1;
    }
    if (strcasecmp(name, "qthm") == 0) {
        snprintf(out, cap, "QThm");
        return 1;
    }
    if (strcasecmp(name, "onemes.dat") == 0) {
        snprintf(out, cap, "onemes.dat");
        return 1;
    }
    return 0;
}

static int flag000_has_nonzero_progress(const char *dir) {
    Ai6Vm *tmp = ai6_vm_create();
    if (!tmp) return 0;
    int has = 0;
    if (ai6_save_read_flag(dir, 0, tmp, NULL, 0, 0) == 0) {
        for (unsigned i = 0; !has && i < tmp->byte_count && i < AI6_VM_BYTES_CAP; i++) {
            if (tmp->bytes[i] != 0) has = 1;
        }
        /* Skip words[0..89] because fresh biniku FLAG000 contains default dresser identity mappings
         * (words[11..82] = 1..6) even when zero routes/CGs/saves exist. */
        for (unsigned i = 90u; !has && i < tmp->word_count && i < AI6_VM_WORDS_CAP; i++) {
            if (tmp->words[i] != 0) has = 1;
        }
        for (unsigned i = 0; !has && i < tmp->gbyte_count && i < AI6_VM_GBYTES_CAP; i++) {
            if (tmp->gbytes[i] != 0) has = 1;
        }
        if (!has && tmp->global_count[1] > 53u && !tmp->globals[1][53].str && tmp->globals[1][53].number != 0) {
            has = 1;
        }
    }
    ai6_vm_destroy(tmp);
    return has;
}

static int dir_has_any_ai6_save_files(const char *dir) {
    char p[768];
    int found = 0;
    if (resolve_save_file_ci(dir, "FLAG000", p, sizeof(p), &found) == 0 && found) return 1;
    if (ai6_save_slot_exists(dir, AI6_SAVE_QUICKSAVE_SLOT)) return 1;
    for (int s = 1; s <= 101; s++) {
        if (ai6_save_slot_exists(dir, s)) return 1;
    }
    return 0;
}

int ai6_save_flag000_is_biniku_signature(const char *dir) {
    if (!dir || !dir[0]) return 0;
    Ai6Vm *tmp = ai6_vm_create();
    if (!tmp) return 0;
    int is_biniku = 0;
    if (ai6_save_read_flag(dir, 0, tmp, NULL, 0, 0) == 0 && tmp->word_count >= 83u) {
        /* Biniku no Kaori FLAGINI.mes initializes words[11..82] (72 dresser outfit slots)
         * to non-zero character/outfit indices 1..6. Other AI6WIN titles (gatenkei, debris,
         * maro1..3, etc.) leave words[11..82] at 0 in FLAG000. */
        int in_range = 0, out_range = 0;
        for (unsigned i = 11u; i <= 82u; i++) {
            uint16_t w = tmp->words[i];
            if (w >= 1u && w <= 6u) in_range++;
            else if (w != 0u) out_range++;
        }
        if (in_range >= 48 && out_range == 0) {
            is_biniku = 1;
        }
    }
    ai6_vm_destroy(tmp);
    return is_biniku;
}

static int copy_file_atomic(const char *src_path, const char *dst_path) {
    char tmp_p[800];
    if ((size_t)snprintf(tmp_p, sizeof(tmp_p), "%s.tmp", dst_path) >= sizeof(tmp_p)) return -1;
    struct stat src_st;
    int have_src_st = (stat(src_path, &src_st) == 0);
    FILE *in = fopen(src_path, "rb");
    if (!in) return -1;
    FILE *out = fopen(tmp_p, "wb");
    if (!out) { fclose(in); return -1; }
    uint8_t buf[32768];
    int ok = 1;
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) { ok = 0; break; }
    }
    if (ferror(in)) ok = 0;
    if (ok && (fflush(out) != 0 || ferror(out))) ok = 0;
    fclose(in);
    if (fclose(out) != 0) ok = 0;
    if (!ok || ai6_replace_file(tmp_p, dst_path) != 0) {
        remove(tmp_p);
        return -1;
    }
    if (have_src_st && src_st.st_mtime > 0) {
        struct timeval tv[2];
        tv[0].tv_sec = src_st.st_atime;
        tv[0].tv_usec = 0;
        tv[1].tv_sec = src_st.st_mtime;
        tv[1].tv_usec = 0;
        (void)utimes(dst_path, tv);
    }
    return 0;
}

int ai6_save_import_pc_dir_if_empty_ex(const char *game_dir, const char *save_dir,
                                       Ai6SaveCompatCheckFn compat_fn, void *compat_ctx) {
    if (!game_dir || !game_dir[0] || !save_dir || !save_dir[0]) return 0;
    /* Find <game_dir>/save (case-insensitive) */
    char pc_dir[768] = "";
    DIR *gd = opendir(game_dir);
    if (!gd) return 0;
    struct dirent *de;
    while ((de = readdir(gd)) != NULL) {
        if (strcasecmp(de->d_name, "save") == 0) {
            char cand[768];
            struct stat st;
            if ((size_t)snprintf(cand, sizeof(cand), "%s/%s", game_dir, de->d_name) < sizeof(cand) &&
                stat(cand, &st) == 0 && S_ISDIR(st.st_mode)) {
                snprintf(pc_dir, sizeof(pc_dir), "%s", cand);
                break;
            }
        }
    }
    closedir(gd);
    if (!pc_dir[0]) return 0;
    /* Skip if save_dir points to the same directory */
    struct stat st_pc, st_dst;
    if (stat(pc_dir, &st_pc) == 0 && stat(save_dir, &st_dst) == 0 &&
        st_pc.st_dev == st_dst.st_dev && st_pc.st_ino == st_dst.st_ino) {
        return 0;
    }
    /* Never overwrite an existing save_dir that already has saves or FLAG000 */
    if (dir_has_any_ai6_save_files(save_dir)) return 0;

    /* Check that <game_dir>/save/ actually has real non-empty PC progress (not just flagini.mes templates!) */
    int has_progress = flag000_has_nonzero_progress(pc_dir);
    if (!has_progress && ai6_save_slot_exists(pc_dir, AI6_SAVE_QUICKSAVE_SLOT)) has_progress = 1;
    for (int s = 1; !has_progress && s <= 101; s++) {
        if (ai6_save_slot_exists(pc_dir, s)) has_progress = 1;
    }
    if (!has_progress) return 0;

    /* Cross-game compatibility guard: never import saves from another AI6WIN title */
    if (compat_fn && !compat_fn(pc_dir, compat_ctx)) return 0;

    ensure_dir(save_dir);
    DIR *sd = opendir(pc_dir);
    if (!sd) return 0;
    int copied = 0;
    while ((de = readdir(sd)) != NULL) {
        char canon[40];
        if (!canonicalize_pc_save_filename(de->d_name, canon, sizeof(canon))) continue;
        /* Skip empty flagini.mes slot placeholders so we don't bloat save_dir with 100 empty slots */
        int slot_num = 0;
        if (strlen(canon) == 7 && strncmp(canon, "FLAG", 4) == 0 &&
            parse_fixed_digits(canon + 4, 3, &slot_num) && slot_num >= 1 && slot_num <= 101) {
            if (!ai6_save_slot_exists(pc_dir, slot_num)) continue;
        }
        if (strlen(canon) == 15 && strncmp(canon, "SaveData", 8) == 0 &&
            parse_fixed_digits(canon + 8, 3, &slot_num) && slot_num >= 1 && slot_num <= 101) {
            if (!ai6_save_slot_exists(pc_dir, slot_num)) continue;
        }
        if (strlen(canon) == 6 && strncmp(canon, "Thm", 3) == 0 &&
            parse_fixed_digits(canon + 3, 3, &slot_num) && slot_num >= 1 && slot_num <= 101) {
            if (!ai6_save_slot_exists(pc_dir, slot_num)) continue;
        }
        char src_p[768], dst_p[768];
        struct stat st;
        if ((size_t)snprintf(src_p, sizeof(src_p), "%s/%s", pc_dir, de->d_name) >= sizeof(src_p)) continue;
        if (stat(src_p, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if ((size_t)snprintf(dst_p, sizeof(dst_p), "%s/%s", save_dir, canon) >= sizeof(dst_p)) continue;
        if (copy_file_atomic(src_p, dst_p) == 0) copied++;
    }
    closedir(sd);
    return copied;
}

int ai6_save_import_pc_dir_if_empty(const char *game_dir, const char *save_dir) {
    return ai6_save_import_pc_dir_if_empty_ex(game_dir, save_dir, NULL, NULL);
}
