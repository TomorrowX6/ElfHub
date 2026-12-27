#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "ai6_runtime.h"
#include "ai6_ai_translate.h"
#include "ai6_lzss.h"
#include "ai6_tables.h"
#include "ai6_debris_tables.h"
#include "ai6_gatenkei_tables.h"
#include <SDL.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#ifdef __ANDROID__
#include <android/log.h>
#endif

static void log_msg(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
#ifdef __ANDROID__
    __android_log_vprint(ANDROID_LOG_INFO, "ElfHub-AI6", fmt, ap);
#else
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
#endif
    va_end(ap);
}

static _Atomic int g_crash_log_started = 0;

void ai6_runtime_reset_session_globals(void) {
    atomic_store(&g_crash_log_started, 0);
    ai6_ai_capture_reset();
    ai6_ai_prefetch_reset_dedup();
}

void ai6_write_crash_log(const char *msg) {
    if (!msg) return;
    const char *crash_path = getenv("ELFHUB_CRASH_LOG_PATH");
    if (!crash_path || !crash_path[0]) return;
    int first = (atomic_exchange(&g_crash_log_started, 1) == 0);
    FILE *fp = fopen(crash_path, first ? "wb" : "ab");
    if (!fp) return;
    if (first) {
        time_t now = time(NULL);
        struct tm utc;
        if (gmtime_r(&now, &utc)) {
            fprintf(fp, "Timestamp: %04d-%02d-%02dT%02d:%02d:%02dZ\n",
                    utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday,
                    utc.tm_hour, utc.tm_min, utc.tm_sec);
        } else {
            fprintf(fp, "Timestamp: epoch:%lld\n", (long long)now);
        }
    }
    fprintf(fp, "[AI6WIN] %s\n", msg);
    fflush(fp);
    fclose(fp);
}

static void log_crash_diag_rt(const char *fmt, ...) {
    char msg[1536];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    log_msg("%s", msg);
    ai6_write_crash_log(msg);
}

static Ai6ZipOverlay *rt_zip(Ai6Runtime *rt) {
    return (rt && rt->has_zip_overlay) ? &rt->zip_overlay : NULL;
}

static int is_overlay_mode(Ai6ModalMode m) {
    return m == AI6_MODE_SAVE_LOAD || m == AI6_MODE_BACKLOG ||
           m == AI6_MODE_CONFIG || m == AI6_MODE_CONFIRM_EXIT;
}

typedef struct {
    char file[64];
    int encode;
} Ai6IniExtraArc;

typedef struct {
    int width, height;
    int has_explicit_w, has_explicit_h;
    int has_explicit_res;
    int codepage;
    Ai6Encoding ini_enc;
    int has_ini_enc;
    int script_encode;
    int data_encode;
    int layer_encode;
    int music_encode;
    int effect_encode;
    int voice_encode;
    char startup[64];
    char mes_arc[64];
    char data_arc[64];
    char layer_arc[64];
    char music_arc[64];
    char effect_arc[64];
    char voice_arc[64];
    int has_layer_arc;
    Ai6IniExtraArc extra_arcs[AI6_MAX_EXTRA_ARCS];
    int extra_arc_count;
} Ai6IniCfg;

static void trim_ws(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = 0;
    char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

static void clean_ini_value(char *v) {
    trim_ws(v);
    if (!v[0]) return;
    /* Strip inline ';' comment when preceded by whitespace and outside quotes */
    int in_quote = 0;
    char qch = 0;
    for (char *p = v; *p; p++) {
        if (!in_quote && (*p == '"' || *p == '\'')) {
            in_quote = 1;
            qch = *p;
        } else if (in_quote && *p == qch) {
            in_quote = 0;
        } else if (!in_quote && *p == ';' && p > v && (p[-1] == ' ' || p[-1] == '\t')) {
            *p = 0;
            break;
        }
    }
    trim_ws(v);
    size_t n = strlen(v);
    if (n >= 2 && ((v[0] == '"' && v[n - 1] == '"') || (v[0] == '\'' && v[n - 1] == '\''))) {
        v[n - 1] = 0;
        memmove(v, v + 1, n - 1);
        trim_ws(v);
    }
}

static void sanitize_ini_filename(const char *src, char *dst, size_t dst_cap) {
    if (!src || !dst || dst_cap == 0) return;
    const char *p = src;
    /* Strip leading .\ or ./ */
    while ((p[0] == '.' && (p[1] == '\\' || p[1] == '/'))) p += 2;
    /* If absolute Windows drive path (e.g. D:\game\mes.arc), keep basename only */
    if (isalpha((unsigned char)p[0]) && p[1] == ':') {
        const char *slash = strrchr(p, '/');
        const char *bslash = strrchr(p, '\\');
        const char *last = (bslash && (!slash || bslash > slash)) ? bslash : slash;
        if (last && last[1]) p = last + 1;
    }
    /* Normalize backslashes to '/' and collapse repeated separators (e.g. ELFIMAGE\\mes.arc, data\mes.arc) */
    size_t n = 0;
    for (; *p && n + 1 < dst_cap; p++) {
        char c = (*p == '\\') ? '/' : *p;
        if (c == '/' && n > 0 && dst[n - 1] == '/') continue;
        dst[n++] = c;
    }
    dst[n] = 0;
}

/* Reads an INI file as UTF-8/ANSI text, decoding UTF-16LE if detected. */
static char *read_ini_text(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long len = ftell(fp);
    if (len <= 0 || len > 512 * 1024 || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }
    uint8_t *raw = (uint8_t *)malloc((size_t)len + 2u);
    if (!raw) { fclose(fp); return NULL; }
    if (fread(raw, 1, (size_t)len, fp) != (size_t)len) {
        free(raw);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    raw[len] = 0;
    raw[len + 1] = 0;

    int is_utf16le = 0;
    size_t start = 0;
    if (len >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
        is_utf16le = 1;
        start = 2;
    } else if (len >= 16) {
        int odd_nul = 0, sample = len < 64 ? (int)len : 64;
        for (int i = 1; i < sample; i += 2) {
            if (raw[i] == 0) odd_nul++;
        }
        if (odd_nul * 3 >= sample) is_utf16le = 1;
    }

    if (is_utf16le) {
        size_t units = ((size_t)len - start) / 2u;
        char *utf8 = (char *)malloc(units * 3u + 1u);
        if (!utf8) { free(raw); return NULL; }
        size_t o = 0;
        for (size_t i = 0; i < units; i++) {
            uint16_t ch = (uint16_t)raw[start + i * 2u] | ((uint16_t)raw[start + i * 2u + 1u] << 8);
            if (ch == 0) continue;
            if (ch < 0x80u) {
                utf8[o++] = (char)ch;
            } else if (ch < 0x800u) {
                utf8[o++] = (char)(0xC0u | (ch >> 6));
                utf8[o++] = (char)(0x80u | (ch & 0x3Fu));
            } else {
                utf8[o++] = (char)(0xE0u | (ch >> 12));
                utf8[o++] = (char)(0x80u | ((ch >> 6) & 0x3Fu));
                utf8[o++] = (char)(0x80u | (ch & 0x3Fu));
            }
        }
        utf8[o] = 0;
        free(raw);
        return utf8;
    }

    if (len >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) {
        memmove(raw, raw + 3, (size_t)len - 2u);
    }
    return (char *)raw;
}

static int parse_size_wxh(const char *v, int *out_w, int *out_h) {
    if (!v || !v[0]) return 0;
    char *end1 = NULL;
    long w = strtol(v, &end1, 10);
    if (!end1 || end1 == v) return 0;
    while (*end1 == ' ' || *end1 == '\t') end1++;
    if (*end1 != 'x' && *end1 != 'X' && *end1 != '*' && *end1 != ',' && *end1 != ':') return 0;
    end1++;
    while (*end1 == ' ' || *end1 == '\t') end1++;
    char *end2 = NULL;
    long h = strtol(end1, &end2, 10);
    if (!end2 || end2 == end1) return 0;
    if (w >= 320 && w <= 1920 && h >= 240 && h <= 1200) {
        *out_w = (int)w;
        *out_h = (int)h;
        return 1;
    }
    return 0;
}

static void add_cfg_extra_arc(Ai6IniCfg *cfg, const char *filename, int encode_mode) {
    if (!cfg || !filename || !filename[0]) return;
    for (int i = 0; i < cfg->extra_arc_count; i++) {
        if (strcasecmp(cfg->extra_arcs[i].file, filename) == 0) {
            if (encode_mode >= 0) cfg->extra_arcs[i].encode = encode_mode;
            return;
        }
    }
    if (cfg->extra_arc_count >= AI6_MAX_EXTRA_ARCS) return;
    Ai6IniExtraArc *ea = &cfg->extra_arcs[cfg->extra_arc_count++];
    snprintf(ea->file, sizeof(ea->file), "%.63s", filename);
    ea->encode = encode_mode;
}

static int parse_ini_encoding_str(const char *v, Ai6Encoding *out_enc) {
    if (!v || !v[0]) return 0;
    if (strcasecmp(v, "cp936") == 0 || strcasecmp(v, "936") == 0 ||
        strcasecmp(v, "gbk") == 0 || strcasecmp(v, "gb2312") == 0 ||
        strcasecmp(v, "gb18030") == 0 || strcasecmp(v, "chs") == 0 ||
        strcasecmp(v, "cn") == 0 || strcasecmp(v, "zh") == 0) {
        *out_enc = AI6_ENC_CP936;
        return 1;
    }
    if (strcasecmp(v, "cp932") == 0 || strcasecmp(v, "932") == 0 ||
        strcasecmp(v, "sjis") == 0 || strcasecmp(v, "shift-jis") == 0 ||
        strcasecmp(v, "shift_jis") == 0 || strcasecmp(v, "jp") == 0) {
        *out_enc = AI6_ENC_CP932;
        return 1;
    }
    if (strcasecmp(v, "utf8") == 0 || strcasecmp(v, "utf-8") == 0 || strcasecmp(v, "65001") == 0) {
        *out_enc = AI6_ENC_UTF8;
        return 1;
    }
    return 0;
}

static int is_display_section(const char *sec) {
    return strcasecmp(sec, "Display") == 0 || strcasecmp(sec, "Screen") == 0 ||
           strcasecmp(sec, "Window") == 0 || strcasecmp(sec, "System") == 0 ||
           strcasecmp(sec, "AI6Win") == 0 || strcasecmp(sec, "Graph") == 0 ||
           strcasecmp(sec, "Main") == 0;
}

static int is_extra_arc_section(const char *sec) {
    return strcasecmp(sec, "Image") == 0 || strcasecmp(sec, "BG") == 0 ||
           strcasecmp(sec, "CG") == 0 || strcasecmp(sec, "Chip") == 0 ||
           strcasecmp(sec, "Sys") == 0 || strcasecmp(sec, "Movie") == 0 ||
           strcasecmp(sec, "Anime") == 0;
}

static int parse_ai6_ini(const char *path, Ai6IniCfg *cfg, int require_script_section) {
    char *text = read_ini_text(path);
    if (!text) return 0;

    if (require_script_section) {
        int found = 0;
        const char *p = text;
        while (*p) {
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
            if (strncasecmp(p, "[Script]", 8) == 0 || strncasecmp(p, "[Mes]", 5) == 0 ||
                strncasecmp(p, "[AI6Win]", 8) == 0) {
                found = 1;
                break;
            }
            while (*p && *p != '\n') p++;
        }
        if (!found) {
            free(text);
            return 0;
        }
    }

    char sec[64] = "";
    char cur_extra_file[64] = "";
    int cur_extra_enc = -1;
    char *cur = text;
    while (cur && *cur) {
        char *nl = strchr(cur, '\n');
        size_t llen = nl ? (size_t)(nl - cur) : strlen(cur);
        char line[512];
        if (llen >= sizeof(line)) llen = sizeof(line) - 1;
        memcpy(line, cur, llen);
        line[llen] = 0;
        cur = nl ? (nl + 1) : (cur + strlen(cur));

        trim_ws(line);
        if (!line[0] || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '[') {
            if (cur_extra_file[0]) {
                add_cfg_extra_arc(cfg, cur_extra_file, cur_extra_enc);
                cur_extra_file[0] = 0;
                cur_extra_enc = -1;
            }
            char *r = strchr(line, ']');
            if (r) {
                *r = 0;
                snprintf(sec, sizeof(sec), "%.63s", line + 1);
                trim_ws(sec);
            }
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = line, *v = eq + 1;
        trim_ws(k);
        clean_ini_value(v);
        if (!v[0]) continue;

        if (strcasecmp(k, "CodePage") == 0) {
            cfg->codepage = atoi(v);
        } else if (strcasecmp(k, "Encoding") == 0 || strcasecmp(k, "Charset") == 0) {
            Ai6Encoding parsed_enc;
            if (parse_ini_encoding_str(v, &parsed_enc)) {
                cfg->ini_enc = parsed_enc;
                cfg->has_ini_enc = 1;
            }
        }

        if (is_display_section(sec)) {
            if (strcasecmp(k, "Width") == 0 || strcasecmp(k, "ScreenWidth") == 0 ||
                strcasecmp(k, "WindowWidth") == 0 || strcasecmp(k, "WinWidth") == 0 ||
                strcasecmp(k, "DispWidth") == 0 || strcasecmp(k, "ResX") == 0) {
                int wv = atoi(v);
                if (wv >= 320 && wv <= 1920) { cfg->width = wv; cfg->has_explicit_w = 1; }
            } else if (strcasecmp(k, "Height") == 0 || strcasecmp(k, "ScreenHeight") == 0 ||
                       strcasecmp(k, "WindowHeight") == 0 || strcasecmp(k, "WinHeight") == 0 ||
                       strcasecmp(k, "DispHeight") == 0 || strcasecmp(k, "ResY") == 0) {
                int hv = atoi(v);
                if (hv >= 240 && hv <= 1200) { cfg->height = hv; cfg->has_explicit_h = 1; }
            } else if (strcasecmp(k, "Size") == 0 || strcasecmp(k, "Resolution") == 0) {
                int sw = 0, sh = 0;
                if (parse_size_wxh(v, &sw, &sh)) {
                    cfg->width = sw; cfg->height = sh;
                    cfg->has_explicit_w = 1; cfg->has_explicit_h = 1;
                }
            }
        }

        if (strcasecmp(sec, "Script") == 0 || strcasecmp(sec, "Mes") == 0 ||
            strcasecmp(sec, "System") == 0 || strcasecmp(sec, "Main") == 0 ||
            strcasecmp(sec, "AI6Win") == 0) {
            if (strcasecmp(k, "StartUp") == 0 || strcasecmp(k, "Start") == 0 ||
                strcasecmp(k, "StartMes") == 0 || strcasecmp(k, "StartScript") == 0) {
                sanitize_ini_filename(v, cfg->startup, sizeof(cfg->startup));
            }
        }

        if (strcasecmp(sec, "Script") == 0 || strcasecmp(sec, "Mes") == 0) {
            if (strcasecmp(k, "File") == 0 || strcasecmp(k, "Archive") == 0) sanitize_ini_filename(v, cfg->mes_arc, sizeof(cfg->mes_arc));
            else if (strcasecmp(k, "Encode") == 0) cfg->script_encode = atoi(v) ? 1 : 0;
        } else if (strcasecmp(sec, "Layer") == 0 || strcasecmp(sec, "Graph") == 0) {
            if (strcasecmp(k, "File") == 0 || strcasecmp(k, "Archive") == 0) {
                sanitize_ini_filename(v, cfg->layer_arc, sizeof(cfg->layer_arc));
                cfg->has_layer_arc = 1;
            } else if (strcasecmp(k, "Encode") == 0) {
                cfg->layer_encode = atoi(v) ? 1 : 0;
            }
        } else if (is_extra_arc_section(sec)) {
            if (strcasecmp(k, "File") == 0 || strcasecmp(k, "Archive") == 0) {
                sanitize_ini_filename(v, cur_extra_file, sizeof(cur_extra_file));
                if (!cfg->has_layer_arc &&
                    (strcasecmp(sec, "CG") == 0 || strcasecmp(sec, "BG") == 0 || strcasecmp(sec, "Image") == 0)) {
                    snprintf(cfg->layer_arc, sizeof(cfg->layer_arc), "%.63s", cur_extra_file);
                }
            } else if (strcasecmp(k, "Encode") == 0) {
                cur_extra_enc = atoi(v) ? 1 : 0;
            }
        } else if (strcasecmp(sec, "Data") == 0) {
            if (strcasecmp(k, "File") == 0 || strcasecmp(k, "Archive") == 0) sanitize_ini_filename(v, cfg->data_arc, sizeof(cfg->data_arc));
            else if (strcasecmp(k, "Encode") == 0) cfg->data_encode = atoi(v) ? 1 : 0;
        } else if (strcasecmp(sec, "Music") == 0 || strcasecmp(sec, "BGM") == 0) {
            if (strcasecmp(k, "File") == 0 || strcasecmp(k, "Archive") == 0) sanitize_ini_filename(v, cfg->music_arc, sizeof(cfg->music_arc));
            else if (strcasecmp(k, "Encode") == 0) cfg->music_encode = atoi(v) ? 1 : 0;
        } else if (strcasecmp(sec, "Effect") == 0 || strcasecmp(sec, "SE") == 0) {
            if (strcasecmp(k, "File") == 0 || strcasecmp(k, "Archive") == 0) sanitize_ini_filename(v, cfg->effect_arc, sizeof(cfg->effect_arc));
            else if (strcasecmp(k, "Encode") == 0) cfg->effect_encode = atoi(v) ? 1 : 0;
        } else if (strcasecmp(sec, "Voice") == 0) {
            if (strcasecmp(k, "File") == 0 || strcasecmp(k, "Archive") == 0) sanitize_ini_filename(v, cfg->voice_arc, sizeof(cfg->voice_arc));
            else if (strcasecmp(k, "Encode") == 0) cfg->voice_encode = atoi(v) ? 1 : 0;
        } else {
            /* Catch-all for custom INI archive sections (e.g. [FD], [Extra], [Scenario], [Patch]) */
            if (strcasecmp(k, "File") == 0 || strcasecmp(k, "Archive") == 0) {
                char tmp_arc[64] = "";
                sanitize_ini_filename(v, tmp_arc, sizeof(tmp_arc));
                size_t tl = strlen(tmp_arc);
                if (tl >= 5 && strcasecmp(tmp_arc + tl - 4, ".arc") == 0) {
                    snprintf(cur_extra_file, sizeof(cur_extra_file), "%.63s", tmp_arc);
                }
            } else if (cur_extra_file[0] && strcasecmp(k, "Encode") == 0) {
                cur_extra_enc = atoi(v) ? 1 : 0;
            }
        }
    }
    if (cur_extra_file[0]) {
        add_cfg_extra_arc(cfg, cur_extra_file, cur_extra_enc);
    }
    if (cfg->has_explicit_w && cfg->has_explicit_h) {
        cfg->has_explicit_res = 1;
    }
    free(text);
    return 1;
}

static int file_has_zip_magic(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    uint8_t sig[4] = {0, 0, 0, 0};
    size_t n = fread(sig, 1, 4, fp);
    fclose(fp);
    return (n == 4 && sig[0] == 'P' && sig[1] == 'K' && sig[2] == 0x03 && sig[3] == 0x04);
}

static int is_patch_arc_name(const char *name) {
    if (!name || !name[0]) return 0;
    const char *bn = name;
    for (const char *p = name; *p; p++) {
        if (*p == '/' || *p == '\\') bn = p + 1;
    }
    size_t len = strlen(bn);
    if (len < 5 || strcasecmp(bn + len - 4, ".arc") != 0) return 0;
    char stem[256];
    size_t slen = len - 4;
    if (slen == 0 || slen >= sizeof(stem)) return 0;
    for (size_t i = 0; i < slen; i++) {
        stem[i] = (char)tolower((unsigned char)bn[i]);
    }
    stem[slen] = '\0';

    /* Exact CN / AI / patch archive stems */
    static const char *k_exact[] = {
        "patch", "cn", "chs", "sc", "cht", "zh", "gb", "gbk",
        "ai", "trans", "han", "mescn", "meschs", "meschn", "mesai",
        "datacn", "datachs", "layercn", "layerchs", "cgcn", "cgchs",
        "msg2chs", "bgchn", "scriph"
    };
    for (size_t i = 0; i < sizeof(k_exact) / sizeof(k_exact[0]); i++) {
        if (strcmp(stem, k_exact[i]) == 0) return 1;
    }

    /* Prefix markers (patch_*, cn_*, chs_*, sc_*, zh_*, ai_*, trans_*, han_*) */
    static const char *k_prefixes[] = {
        "patch_", "cn_", "chs_", "sc_", "cht_", "zh_", "gb_", "gbk_",
        "ai_", "gpt_", "trans_", "han_"
    };
    for (size_t i = 0; i < sizeof(k_prefixes) / sizeof(k_prefixes[0]); i++) {
        size_t pl = strlen(k_prefixes[i]);
        if (slen > pl && strncmp(stem, k_prefixes[i], pl) == 0) return 1;
    }

    /* Suffix markers (*_patch, *_cn, *_chs, *_sc, *_cht, *_zh, *_gb, *_gbk, *_ai, *_gpt, *_trans, *_han) */
    static const char *k_suffixes[] = {
        "_patch", "_cn", "_chs", "_sc", "_cht", "_zh", "_gb", "_gbk",
        "_ai", "_gpt", "_trans", "_han"
    };
    for (size_t i = 0; i < sizeof(k_suffixes) / sizeof(k_suffixes[0]); i++) {
        size_t sufl = strlen(k_suffixes[i]);
        if (slen > sufl && strcmp(stem + slen - sufl, k_suffixes[i]) == 0) return 1;
    }
    return 0;
}

static int ini_cn_rank(const char *name) {
    /* Higher rank = parsed later (overrides earlier INIs) */
    if (strcasecmp(name, "AI6Win.ini") == 0) return 20;
    if (strncasecmp(name, "AI6Win_", 7) == 0) {
        if (strcasestr(name, "_cn") != NULL) return 36;
        if (strcasestr(name, "_chs") != NULL) return 35;
        if (strcasestr(name, "_sc") != NULL) return 34;
        if (strcasestr(name, "_cht") != NULL) return 33;
        if (strcasestr(name, "_zh") != NULL) return 32;
        if (strcasestr(name, "_gb") != NULL || strcasestr(name, "_ai") != NULL ||
            strcasestr(name, "_trans") != NULL || strcasestr(name, "_han") != NULL ||
            strcasestr(name, "_patch") != NULL) return 31;
        return 30;
    }
    /* Non-AI6Win CN / AI / patch INIs must outrank base AI6Win.ini (20) so they override it */
    if (strcasecmp(name, "cn.ini") == 0 || strcasecmp(name, "chs.ini") == 0 ||
        strcasecmp(name, "sc.ini") == 0 || strcasecmp(name, "cht.ini") == 0 ||
        strcasecmp(name, "zh.ini") == 0 || strcasecmp(name, "ai.ini") == 0 ||
        strcasecmp(name, "patch.ini") == 0 ||
        strncasecmp(name, "cn_", 3) == 0 || strncasecmp(name, "chs_", 4) == 0 ||
        strncasecmp(name, "patch_", 6) == 0 ||
        strcasestr(name, "_cn.") != NULL || strcasestr(name, "_chs.") != NULL ||
        strcasestr(name, "_sc.") != NULL || strcasestr(name, "_cht.") != NULL ||
        strcasestr(name, "_zh.") != NULL || strcasestr(name, "_gb.") != NULL ||
        strcasestr(name, "_ai.") != NULL || strcasestr(name, "_trans.") != NULL ||
        strcasestr(name, "_han.") != NULL || strcasestr(name, "_patch.") != NULL ||
        strstr(name, "\xE6\xB1\x89\xE5\x8C\x96") != NULL || /* 汉化 */
        strstr(name, "\xE4\xB8\xAD\xE6\x96\x87") != NULL || /* 中文 */
        strstr(name, "\xE7\xBF\xBB\xE8\xAF\x91") != NULL) { /* 翻译 */
        return 28;
    }
    return 10;
}

typedef struct {
    char name[256];
    int rank;
    int is_standard;
} IniCandidate;

static int cmp_ini_candidate(const void *a, const void *b) {
    const IniCandidate *ia = (const IniCandidate *)a;
    const IniCandidate *ib = (const IniCandidate *)b;
    if (ia->rank != ib->rank) return (ia->rank < ib->rank) ? -1 : 1;
    return strcasecmp(ia->name, ib->name);
}

static void detect_ini_and_encoding(Ai6Runtime *rt, Ai6Encoding req_enc, int init_w, int init_h, Ai6IniCfg *cfg) {
    char p[768];
    memset(cfg, 0, sizeof(*cfg));
    cfg->width = AI6_SCREEN_W;
    cfg->height = AI6_SCREEN_H;
    if (init_w >= 320 && init_w <= 1920 && init_h >= 240 && init_h <= 1200) {
        cfg->width = init_w;
        cfg->height = init_h;
        /* Keep has_explicit_res = 0 for CLI hints; only explicit INI dimensions lock resolution */
    }
    cfg->script_encode = 1;
    cfg->data_encode = 1;
    cfg->layer_encode = -1;
    cfg->music_encode = -1;
    cfg->effect_encode = -1;
    cfg->voice_encode = -1;
    snprintf(cfg->startup, sizeof(cfg->startup), "start.mes");
    snprintf(cfg->mes_arc, sizeof(cfg->mes_arc), "mes.arc");
    snprintf(cfg->data_arc, sizeof(cfg->data_arc), "data.arc");
    snprintf(cfg->layer_arc, sizeof(cfg->layer_arc), "layer.arc");
    snprintf(cfg->music_arc, sizeof(cfg->music_arc), "music.arc");
    snprintf(cfg->effect_arc, sizeof(cfg->effect_arc), "effect.arc");
    snprintf(cfg->voice_arc, sizeof(cfg->voice_arc), "voice.arc");

    /* Collect and deterministically sort all INI files so _CN/_CHS always override base AI6Win.ini */
    IniCandidate cands[64];
    int cand_cnt = 0;
    int has_cn_ini = 0;
    DIR *d = opendir(rt->game_dir);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL && cand_cnt < 64) {
            size_t nl = strlen(de->d_name);
            if (nl < 5 || strcasecmp(de->d_name + nl - 4, ".ini") != 0) continue;
            if (strcasecmp(de->d_name, "id.ini") == 0 ||
                strcasecmp(de->d_name, "desktop.ini") == 0) continue;
            IniCandidate *c = &cands[cand_cnt++];
            snprintf(c->name, sizeof(c->name), "%.255s", de->d_name);
            c->rank = ini_cn_rank(de->d_name);
            c->is_standard = (strncasecmp(de->d_name, "ai6win", 6) == 0);
        }
        closedir(d);
    }
    if (cand_cnt > 1) {
        qsort(cands, (size_t)cand_cnt, sizeof(IniCandidate), cmp_ini_candidate);
    }
    for (int i = 0; i < cand_cnt; i++) {
        if ((size_t)snprintf(p, sizeof(p), "%s/%s", rt->game_dir, cands[i].name) < sizeof(p)) {
            if (parse_ai6_ini(p, cfg, cands[i].is_standard ? 0 : 1)) {
                log_msg("[ai6] Parsed INI: %s", cands[i].name);
                if (cands[i].rank >= 25) has_cn_ini = 1;
            }
        }
    }
    if (cfg->width < 320 || cfg->width > 1920) cfg->width = AI6_SCREEN_W;
    if (cfg->height < 240 || cfg->height > 1200) cfg->height = AI6_SCREEN_H;

    /* Discover existing loose override subdirectories once (patch/, cn/, chs/, mes_cn/, mes_chs/) */
    rt->loose_override_dir_count = 0;
    {
        static const char *k_loose_ov[] = { "patch", "cn", "chs", "mes_cn", "mes_chs" };
        DIR *od = opendir(rt->game_dir);
        if (od) {
            struct dirent *de;
            while ((de = readdir(od)) != NULL && rt->loose_override_dir_count < AI6_MAX_LOOSE_OVERRIDE_DIRS) {
                for (size_t k = 0; k < sizeof(k_loose_ov) / sizeof(k_loose_ov[0]); k++) {
                    if (strcasecmp(de->d_name, k_loose_ov[k]) == 0) {
                        char sub[640];
                        if ((size_t)snprintf(sub, sizeof(sub), "%s/%s", rt->game_dir, de->d_name) < sizeof(sub)) {
                            struct stat st;
                            if (stat(sub, &st) == 0 && S_ISDIR(st.st_mode)) {
                                snprintf(rt->loose_override_dirs[rt->loose_override_dir_count++],
                                         sizeof(rt->loose_override_dirs[0]), "%s", sub);
                            }
                        }
                        break;
                    }
                }
            }
            closedir(od);
        }
    }

    /* Load UniversalInjectorFramework uif_config.json & external JSON translation dictionaries */
    ai6_uif_init(&rt->uif);
    if (ai6_uif_load_dir(&rt->uif, rt->game_dir) > 0) {
        log_msg("[ai6] Loaded UIF/JSON translation data: %u char subs, %u text entries",
                rt->uif.char_count, rt->uif.str_count);
    }

    /* Auto-detect xermaoarchive.bin or any ZIP-format patch overlay containing game assets */
    if (ai6_find_file_ci(rt->game_dir, "xermaoarchive.bin", p, sizeof(p)) == 0) {
        if (ai6_zip_open(&rt->zip_overlay, p) == 0) {
            if (ai6_zip_has_game_assets(&rt->zip_overlay)) {
                rt->has_zip_overlay = 1;
                log_msg("[ai6] Loaded Chinese patch overlay: %s (%u files)", p, rt->zip_overlay.count);
            } else {
                ai6_zip_close(&rt->zip_overlay);
            }
        }
    }
    if (!rt->has_zip_overlay) {
        const char *scan_dirs[1 + AI6_MAX_LOOSE_OVERRIDE_DIRS];
        int nscan_dirs = 0;
        scan_dirs[nscan_dirs++] = rt->game_dir;
        for (int i = 0; i < rt->loose_override_dir_count; i++) {
            scan_dirs[nscan_dirs++] = rt->loose_override_dirs[i];
        }
        for (int di = 0; di < nscan_dirs && !rt->has_zip_overlay; di++) {
            DIR *zd = opendir(scan_dirs[di]);
            if (!zd) continue;
            struct dirent *de;
            while ((de = readdir(zd)) != NULL) {
                size_t nl = strlen(de->d_name);
                if (nl < 4) continue;
                int ok_ext = (nl >= 5 && (strcasecmp(de->d_name + nl - 4, ".bin") == 0 ||
                                          strcasecmp(de->d_name + nl - 4, ".zip") == 0 ||
                                          strcasecmp(de->d_name + nl - 4, ".cpk") == 0 ||
                                          strcasecmp(de->d_name + nl - 4, ".pak") == 0 ||
                                          strcasecmp(de->d_name + nl - 4, ".dat") == 0 ||
                                          strcasecmp(de->d_name + nl - 4, ".chs") == 0)) ||
                             (nl >= 4 && strcasecmp(de->d_name + nl - 3, ".cn") == 0);
                if (!ok_ext) continue;
                if ((size_t)snprintf(p, sizeof(p), "%s/%s", scan_dirs[di], de->d_name) >= sizeof(p)) continue;
                if (file_has_zip_magic(p) && ai6_zip_open(&rt->zip_overlay, p) == 0) {
                    if (ai6_zip_has_game_assets(&rt->zip_overlay)) {
                        rt->has_zip_overlay = 1;
                        log_msg("[ai6] Loaded ZIP patch overlay: %s (%u files)", p, rt->zip_overlay.count);
                        break;
                    }
                    ai6_zip_close(&rt->zip_overlay);
                }
            }
            closedir(zd);
        }
    }
    /* Defense-in-depth: if launched directly inside ELFIMAGE/ or data/, check parent dir for xermaoarchive.bin */
    if (!rt->has_zip_overlay) {
        const char *sl = strrchr(rt->game_dir, '/');
        if (sl && sl > rt->game_dir &&
            (strcasecmp(sl + 1, "ELFIMAGE") == 0 || strcasecmp(sl + 1, "data") == 0)) {
            char parent_dir[512];
            size_t plen = (size_t)(sl - rt->game_dir);
            if (plen > 0 && plen < sizeof(parent_dir)) {
                memcpy(parent_dir, rt->game_dir, plen);
                parent_dir[plen] = 0;
                if (ai6_find_file_ci(parent_dir, "xermaoarchive.bin", p, sizeof(p)) == 0 &&
                    ai6_zip_open(&rt->zip_overlay, p) == 0) {
                    if (ai6_zip_has_game_assets(&rt->zip_overlay)) {
                        rt->has_zip_overlay = 1;
                        log_msg("[ai6] Loaded parent Chinese patch overlay: %s (%u files)", p, rt->zip_overlay.count);
                    } else {
                        ai6_zip_close(&rt->zip_overlay);
                    }
                }
            }
        }
    }
    /* Mount native MoleBox 4 CN patch overlays (debris_chs.exe/.dat and gatenkei SF-Express.exe) */
    if (ai6_find_file_ci(rt->game_dir, "debris_chs.exe", p, sizeof(p)) == 0) {
        if (ai6_mb4_kyuu_open(&rt->mb4_kyuu, p) == 0) {
            log_msg("[ai6] Loaded MoleBox4 .kyuu CN string table: %s (%u entries)",
                    p, rt->mb4_kyuu.entry_count);
        }
    }
    if (ai6_find_file_ci(rt->game_dir, "debris_chs.dat", p, sizeof(p)) == 0) {
        if (ai6_mb4_vfs_open(&rt->mb4_vfs, p) == 0) {
            log_msg("[ai6] Loaded MoleBox4 VFS overlay: %s (%u files)",
                    p, rt->mb4_vfs.entry_count);
        }
    }
    if (ai6_find_file_ci(rt->game_dir, "SF-Express.exe", p, sizeof(p)) == 0) {
        if (ai6_mb4_sf_open(&rt->mb4_sf, p) == 0) {
            log_msg("[ai6] Loaded MoleBox4 STELPACK overlay: %s (%u files, %u CN strings)",
                    p, rt->mb4_sf.file_count, rt->mb4_sf.str_entry_count);
        }
    }

    int has_hook_cf = (ai6_find_file_ci(rt->game_dir, "HookCreatFileA.dll", p, sizeof(p)) == 0 ||
                       ai6_find_file_ci(rt->game_dir, "xermaohook.dll", p, sizeof(p)) == 0);
    if (!has_hook_cf) {
        const char *sl = strrchr(rt->game_dir, '/');
        if (sl && sl > rt->game_dir && strcasecmp(sl + 1, "ELFIMAGE") == 0) {
            char parent_dir[512];
            size_t plen = (size_t)(sl - rt->game_dir);
            if (plen > 0 && plen < sizeof(parent_dir)) {
                memcpy(parent_dir, rt->game_dir, plen);
                parent_dir[plen] = 0;
                if (ai6_find_file_ci(parent_dir, "HookCreatFileA.dll", p, sizeof(p)) == 0 ||
                    ai6_find_file_ci(parent_dir, "xermaohook.dll", p, sizeof(p)) == 0 ||
                    ai6_find_file_ci(parent_dir, "AI6WIN_CN.exe", p, sizeof(p)) == 0) {
                    has_hook_cf = 1;
                }
            }
        }
    }

    int has_cn_patch_arc = 0;
    {
        DIR *pd = opendir(rt->game_dir);
        if (pd) {
            struct dirent *de;
            while ((de = readdir(pd)) != NULL) {
                if (is_patch_arc_name(de->d_name)) {
                    has_cn_patch_arc = 1;
                    break;
                }
            }
            closedir(pd);
        }
    }

    if (req_enc == AI6_ENC_AUTO) {
        if (cfg->has_ini_enc) {
            rt->encoding = cfg->ini_enc;
        } else if (cfg->codepage == 936) {
            rt->encoding = AI6_ENC_CP936;
        } else if (cfg->codepage == 932) {
            rt->encoding = AI6_ENC_CP932;
        } else if (cfg->codepage == 65001) {
            rt->encoding = AI6_ENC_UTF8;
        } else if (rt->uif.has_charmap) {
            /* UIF SJIS-tunnel patches encode scripts in CP932 with mapped glyphs in uif_config.json */
            rt->encoding = AI6_ENC_CP932;
        } else if (rt->has_zip_overlay || has_cn_ini || has_cn_patch_arc ||
            rt->mb4_kyuu.loaded || has_hook_cf ||
            (rt->game_id[0] && strcasecmp(rt->game_id, "kawarazakike2") == 0) ||
            ai6_find_file_ci(rt->game_dir, "AI6WIN_CN.exe", p, sizeof(p)) == 0 ||
            ai6_find_file_ci(rt->game_dir, "AI6WIN_CHS.exe", p, sizeof(p)) == 0 ||
            ai6_find_file_ci(rt->game_dir, "AI6WIN_SC.exe", p, sizeof(p)) == 0 ||
            ai6_find_file_ci(rt->game_dir, "AI6WIN_CHT.exe", p, sizeof(p)) == 0 ||
            ai6_find_file_ci(rt->game_dir, "AI6WIN_ZH.exe", p, sizeof(p)) == 0) {
            rt->encoding = AI6_ENC_CP936;
        } else {
            /* Note: gatenkei with SF-Express.exe and JSON-table hooks keep CP932 base encoding for unmatched lines */
            rt->encoding = AI6_ENC_CP932;
        }
    } else {
        rt->encoding = req_enc;
    }
}

static int is_standard_canvas_size(int w, int h) {
    return (w == 640 && h == 480) || (w == 800 && h == 600) || (w == 1024 && h == 768) ||
           (w == 1280 && h == 720) || (w == 1280 && h == 800) || (w == 1280 && h == 960) ||
           (w == 640 && h == 400);
}

static int rt_vfs_read_overrides(Ai6Runtime *rt, Ai6Archive *primary,
                                 const char *name, const char *exclude_other_pfx,
                                 uint8_t **out_data, size_t *out_size,
                                 Ai6Archive **out_arc, int *out_arc_idx, int *out_decompressed) {
    *out_data = NULL;
    *out_size = 0;
    if (out_arc) *out_arc = NULL;
    if (out_arc_idx) *out_arc_idx = -1;
    if (out_decompressed) *out_decompressed = 0;
    if (!rt || !name || !name[0]) return -1;

    const char *stem = (primary && primary->stem[0]) ? primary->stem : "";

    /* 1a. Loose override subdirectories (patch/, cn/, chs/, mes_cn/, mes_chs/) FIRST */
    for (int i = 0; i < rt->loose_override_dir_count; i++) {
        if (ai6_arc_read_loose(rt->loose_override_dirs[i], stem, name, out_data, out_size) == 0) {
            return 0;
        }
    }

    /* 1b. Loose files in game_dir (<stem>/name, game_dir/name) and primary->dir */
    if (ai6_arc_read_loose(rt->game_dir, stem, name, out_data, out_size) == 0) {
        return 0;
    }
    if (primary && primary->dir[0] && strcmp(primary->dir, rt->game_dir) != 0) {
        if (ai6_arc_read_loose(primary->dir, stem, name, out_data, out_size) == 0) {
            return 0;
        }
    }

    char other_pref[320] = "";
    if (exclude_other_pfx && exclude_other_pfx[0]) {
        snprintf(other_pref, sizeof(other_pref), "%s/%s", exclude_other_pfx, name);
    }

    /* 2. ZIP overlay SECOND */
    if (rt->has_zip_overlay && rt->zip_overlay.fp) {
        if (!other_pref[0] || !ai6_zip_has_name(&rt->zip_overlay, other_pref)) {
            if (ai6_zip_read_name(&rt->zip_overlay, name, out_data, out_size) == 0) {
                return 0;
            }
        }
    }

    /* 2b. Mounted MoleBox 4 VFS overlays (debris_chs.dat 75 .akbs & SF-Express.exe 6 *_b.akbs) */
    if (rt->mb4_vfs.loaded) {
        if (ai6_mb4_vfs_read(&rt->mb4_vfs, name, out_data, out_size) == 0) {
            return 0;
        }
    }
    if (rt->mb4_sf.loaded) {
        if (ai6_mb4_sf_vfs_read(&rt->mb4_sf, name, out_data, out_size) == 0) {
            return 0;
        }
    }

    /* 3. Patch archives THIRD */
    for (int i = 0; i < rt->patch_arc_count; i++) {
        Ai6Archive *a = &rt->patch_arcs[i];
        if (!a->fp) continue;
        if (other_pref[0] && ai6_arc_find(a, other_pref) >= 0) continue;
        int idx = ai6_arc_find(a, name);
        if (idx >= 0 && ai6_arc_read_index(a, (uint32_t)idx, out_data, out_size) == 0) {
            if (out_arc) *out_arc = a;
            if (out_arc_idx) *out_arc_idx = idx;
            if (out_decompressed) {
                const Ai6ArcEntry *e = &a->entries[idx];
                *out_decompressed = (a->encode_mode != 0 && e->packed > 0 && e->size > 0 && e->packed != e->size) ? 1 : 0;
            }
            return 0;
        }
    }
    return -1;
}

static int rt_vfs_read_base(Ai6Runtime *rt, Ai6Archive *primary, Ai6Archive *secondary,
                            const char *name, uint8_t **out_data, size_t *out_size,
                            Ai6Archive **out_arc, int *out_arc_idx, int *out_decompressed) {
    *out_data = NULL;
    *out_size = 0;
    if (out_arc) *out_arc = NULL;
    if (out_arc_idx) *out_arc_idx = -1;
    if (out_decompressed) *out_decompressed = 0;
    if (!rt || !name || !name[0]) return -1;

    /* 4. Primary archive FOURTH */
    if (primary && primary->fp) {
        int idx = ai6_arc_find(primary, name);
        if (idx >= 0 && ai6_arc_read_index(primary, (uint32_t)idx, out_data, out_size) == 0) {
            if (out_arc) *out_arc = primary;
            if (out_arc_idx) *out_arc_idx = idx;
            if (out_decompressed) {
                const Ai6ArcEntry *e = &primary->entries[idx];
                *out_decompressed = (primary->encode_mode != 0 && e->packed > 0 && e->size > 0 && e->packed != e->size) ? 1 : 0;
            }
            return 0;
        }
    }

    /* 5. Extra mounted archives FIFTH */
    for (int i = 0; i < rt->extra_arc_count; i++) {
        Ai6Archive *a = &rt->extra_arcs[i];
        if (!a->fp) continue;
        int idx = ai6_arc_find(a, name);
        if (idx >= 0 && ai6_arc_read_index(a, (uint32_t)idx, out_data, out_size) == 0) {
            if (out_arc) *out_arc = a;
            if (out_arc_idx) *out_arc_idx = idx;
            if (out_decompressed) {
                const Ai6ArcEntry *e = &a->entries[idx];
                *out_decompressed = (a->encode_mode != 0 && e->packed > 0 && e->size > 0 && e->packed != e->size) ? 1 : 0;
            }
            return 0;
        }
    }

    /* 6. Optional secondary base archive fallback */
    if (secondary && secondary->fp && secondary != primary) {
        int idx = ai6_arc_find(secondary, name);
        if (idx >= 0 && ai6_arc_read_index(secondary, (uint32_t)idx, out_data, out_size) == 0) {
            if (out_arc) *out_arc = secondary;
            if (out_arc_idx) *out_arc_idx = idx;
            if (out_decompressed) {
                const Ai6ArcEntry *e = &secondary->entries[idx];
                *out_decompressed = (secondary->encode_mode != 0 && e->packed > 0 && e->size > 0 && e->packed != e->size) ? 1 : 0;
            }
            return 0;
        }
    }
    return -1;
}

static int rt_vfs_read_single(Ai6Runtime *rt, Ai6Archive *primary, Ai6Archive *secondary,
                              const char *name, uint8_t **out_data, size_t *out_size,
                              Ai6Archive **out_arc, int *out_arc_idx, int *out_decompressed) {
    if (rt_vfs_read_overrides(rt, primary, name, NULL, out_data, out_size,
                              out_arc, out_arc_idx, out_decompressed) == 0) {
        return 0;
    }
    return rt_vfs_read_base(rt, primary, secondary, name, out_data, out_size,
                            out_arc, out_arc_idx, out_decompressed);
}

static int rt_vfs_read_ex(Ai6Runtime *rt, Ai6Archive *primary, Ai6Archive *secondary,
                          const char *name, uint8_t **out_data, size_t *out_size,
                          Ai6Archive **out_arc, int *out_arc_idx, int *out_decompressed) {
    if (!rt || !name || !name[0]) {
        *out_data = NULL;
        *out_size = 0;
        return -1;
    }
    /* AI6_PROFILE_OTTO sub-game directory prefix ("waka/" when bytes[4095]==1, "otto/" when ==2):
     * Always check patch/loose/ZIP overrides (prefixed first, then flat with cross-prefix guard)
     * BEFORE falling back to base archives, so flat standalone CN/AI patch archives work cleanly! */
    if (rt->profile == AI6_PROFILE_OTTO && rt->vm &&
        (rt->vm->bytes[4095] == 1 || rt->vm->bytes[4095] == 2) &&
        !strchr(name, '/') && !strchr(name, '\\')) {
        char prefixed[320];
        const char *pfx = (rt->vm->bytes[4095] == 1) ? "waka" : "otto";
        const char *other_pfx = (rt->vm->bytes[4095] == 1) ? "otto" : "waka";
        snprintf(prefixed, sizeof(prefixed), "%s/%s", pfx, name);
        if (rt_vfs_read_overrides(rt, primary, prefixed, NULL, out_data, out_size,
                                  out_arc, out_arc_idx, out_decompressed) == 0) {
            return 0;
        }
        if (rt_vfs_read_overrides(rt, primary, name, other_pfx, out_data, out_size,
                                  out_arc, out_arc_idx, out_decompressed) == 0) {
            return 0;
        }
        if (rt_vfs_read_base(rt, primary, secondary, prefixed, out_data, out_size,
                             out_arc, out_arc_idx, out_decompressed) == 0) {
            return 0;
        }
        return rt_vfs_read_base(rt, primary, secondary, name, out_data, out_size,
                                out_arc, out_arc_idx, out_decompressed);
    }
    return rt_vfs_read_single(rt, primary, secondary, name, out_data, out_size,
                              out_arc, out_arc_idx, out_decompressed);
}

int ai6_runtime_read_data(Ai6Runtime *rt, const char *name, uint8_t **out_data, size_t *out_size) {
    return rt_vfs_read_ex(rt, &rt->data_arc, &rt->layer_arc, name, out_data, out_size, NULL, NULL, NULL);
}

static int rt_movie_file_reader(void *ctx, const char *name, uint8_t **out_data, size_t *out_size) {
    Ai6Runtime *rt = (Ai6Runtime *)ctx;
    if (!rt || !name || !name[0]) return -1;
    if (rt_vfs_read_ex(rt, &rt->data_arc, NULL, name, out_data, out_size, NULL, NULL, NULL) == 0) return 0;
    const char *dot = strrchr(name, '.');
    if (!dot) {
        static const char *k_mexts[] = { ".vsd", ".mpg", ".mpeg" };
        char alt[256];
        for (size_t i = 0; i < sizeof(k_mexts) / sizeof(k_mexts[0]); i++) {
            snprintf(alt, sizeof(alt), "%s%s", name, k_mexts[i]);
            if (rt_vfs_read_ex(rt, &rt->data_arc, NULL, alt, out_data, out_size, NULL, NULL, NULL) == 0) return 0;
        }
    }
    return -1;
}

int ai6_runtime_load_script(Ai6Runtime *rt, const char *name) {
    if (!rt || !rt->vm || !name || !name[0]) return -1;

    /* For otto_no_mae, disambiguate waka/<name> vs otto/<name> in the VM module cache
     * while passing unprefixed `name` to rt_vfs_read_ex so patch/loose/ZIP overrides
     * (both prefixed and flat) always take priority over base mes.arc. */
    char cache_name[320];
    snprintf(cache_name, sizeof(cache_name), "%.319s", name);
    if (rt->profile == AI6_PROFILE_OTTO &&
        (rt->vm->bytes[4095] == 1 || rt->vm->bytes[4095] == 2) &&
        !strchr(name, '/') && !strchr(name, '\\')) {
        const char *pfx = (rt->vm->bytes[4095] == 1) ? "waka" : "otto";
        snprintf(cache_name, sizeof(cache_name), "%s/%.310s", pfx, name);
    }

    int existing = ai6_vm_find_module(rt->vm, cache_name);
    if (existing >= 0) return existing;
    uint8_t *buf = NULL;
    size_t sz = 0;
    Ai6Archive *src_arc = NULL;
    int src_idx = -1;
    int was_decompressed = 0;
    if (rt_vfs_read_ex(rt, &rt->mes_arc, NULL, name, &buf, &sz, &src_arc, &src_idx, &was_decompressed) != 0) {
        log_msg("[ai6] Failed to load script: %s", name);
        return -1;
    }
    int id = ai6_vm_add_module(rt->vm, cache_name, buf, sz);

    /* Fallback 1: repacked uncompressed archive whose INI still has Encode=1 */
    if (id < 0 && src_arc && src_idx >= 0 && was_decompressed) {
        uint8_t *raw = NULL;
        size_t rsz = 0;
        if (ai6_arc_read_index_raw(src_arc, (uint32_t)src_idx, &raw, &rsz) == 0) {
            id = ai6_vm_add_module(rt->vm, cache_name, raw, rsz);
            free(raw);
            if (id >= 0) {
                log_msg("[ai6] Auto-detected uncompressed script archive (switching Encode=0) on %s", cache_name);
                ai6_arc_set_encode_mode(src_arc, 0);
            }
        }
    }

    /* Fallback 2: loose, ZIP, or packed==size LZSS-compressed .mes file (never double-decompress!) */
    if (id < 0 && sz > 0 && !was_decompressed) {
        size_t cap = sz * 8u + 4096u;
        if (cap > 16u * 1024u * 1024u) cap = 16u * 1024u * 1024u;
        uint8_t *dec = (uint8_t *)malloc(cap + 1u);
        if (dec) {
            size_t written = 0;
            if (ai6_lzss_decompress_ex(buf, sz, dec, cap, &written) == 0 && written >= 4u) {
                dec[written] = 0;
                id = ai6_vm_add_module(rt->vm, cache_name, dec, written);
                if (id >= 0) {
                    log_msg("[ai6] Loaded LZSS-decompressed script fallback: %s (%zu -> %zu bytes)",
                            cache_name, sz, written);
                }
            }
            free(dec);
        }
    }
    free(buf);

    if (id >= 0) {
        rt->vm->error[0] = 0;
    } else {
        log_msg("[ai6] Failed to parse script %s: %s", cache_name, rt->vm->error);
    }
    return id;
}

static int read_graphic_bytes(Ai6Runtime *rt, const char *name,
                              uint8_t **out_data, size_t *out_size,
                              char *matched_name, size_t matched_cap) {
    if (rt_vfs_read_ex(rt, &rt->layer_arc, &rt->data_arc, name, out_data, out_size, NULL, NULL, NULL) == 0) {
        if (matched_name && matched_cap > 0) snprintf(matched_name, matched_cap, "%s", name);
        return 0;
    }
    const char *dot = strrchr(name, '.');
    const char *slash = strrchr(name, '/');
    const char *bslash = strrchr(name, '\\');
    if (dot && ((slash && dot < slash) || (bslash && dot < bslash))) dot = NULL;
    size_t stem_len = dot ? (size_t)(dot - name) : strlen(name);
    char alt[256];
    if (stem_len > sizeof(alt) - 6u) stem_len = sizeof(alt) - 6u;
    memcpy(alt, name, stem_len);

    static const char *k_img_exts[] = { ".rmt", ".akb", ".bmp", ".png", ".g32", ".g24", ".g16" };
    for (size_t i = 0; i < sizeof(k_img_exts) / sizeof(k_img_exts[0]); i++) {
        snprintf(alt + stem_len, sizeof(alt) - stem_len, "%s", k_img_exts[i]);
        if (strcasecmp(alt, name) == 0) continue;
        if (rt_vfs_read_ex(rt, &rt->layer_arc, &rt->data_arc, alt, out_data, out_size, NULL, NULL, NULL) == 0) {
            if (matched_name && matched_cap > 0) snprintf(matched_name, matched_cap, "%s", alt);
            return 0;
        }
    }
    return -1;
}

static int akb_base_resolver(void *ctx, const char *base_name, uint8_t **out_data, size_t *out_size) {
    return read_graphic_bytes((Ai6Runtime *)ctx, base_name, out_data, out_size, NULL, 0);
}

static int ext_gxx_bpp(const char *fn) {
    size_t n = strlen(fn);
    if (n < 4) return 0;
    if (strcasecmp(fn + n - 4, ".g32") == 0) return 32;
    if (strcasecmp(fn + n - 4, ".g24") == 0) return 24;
    if (strcasecmp(fn + n - 4, ".g16") == 0) return 16;
    return 0;
}

int ai6_runtime_load_image(Ai6Runtime *rt, const char *name, Ai6Image *out) {
    if (!rt || !name || !name[0] || !out) return -1;
    uint8_t *raw = NULL;
    size_t sz = 0;
    char matched[256] = "";
    if (read_graphic_bytes(rt, name, &raw, &sz, matched, sizeof(matched)) != 0) return -1;
    int rc = -1;
    int g_bpp = ext_gxx_bpp(matched);
    if (g_bpp > 0) {
        rc = ai6_gxx_decode(raw, sz, g_bpp, out);
    }
    if (rc != 0) {
        rc = ai6_rmt_decode_ex(raw, sz, akb_base_resolver, rt, 0, out);
    }
    free(raw);
    return rc;
}

static int load_rmt_decoded(Ai6Runtime *rt, const char *name, Ai6Image *out) {
    return ai6_runtime_load_image(rt, name, out);
}

static int is_mov_filename(const char *fn) {
    if (!fn) return 0;
    size_t n = strlen(fn);
    return (n >= 4 && strcasecmp(fn + n - 4, ".mov") == 0);
}

static int resolve_layer_id(const Ai6Runtime *rt, int lid) {
    /* Exact AI6WIN.exe (0x4598a0) GetLayer(-1):
     * while fade overlay is visible, draw straight onto layers[0] behind the veil;
     * otherwise compose onto backbuffer layers[1] for subsequent transition. */
    if (lid == -1) return (rt && rt->fade_visible) ? 0 : 1;
    return lid;
}

static int get_3d_tod_mode(const Ai6Runtime *rt) {
    if (!rt || !rt->vm || rt->vm->globals[1][65].str) return 0;
    int32_t v = rt->vm->globals[1][65].number;
    return (v >= 0 && v <= 4) ? (int)v : 0;
}

static void load_mov_file(Ai6Runtime *rt, const char *name) {
    if (!rt || !name || !name[0]) return;
    uint8_t *raw = NULL;
    size_t sz = 0;
    if (ai6_runtime_read_data(rt, name, &raw, &sz) == 0) {
        ai6_movie_load_mov(&rt->movie, raw, sz);
        free(raw);
    }
}

static void rt_present_movie_frame(Ai6Runtime *rt);

int ai6_runtime_resize_screen(Ai6Runtime *rt, int w, int h) {
    if (!rt || w < 320 || w > 1920 || h < 240 || h > 1200) return -1;
    int all_match = (rt->screen_w == w && rt->screen_h == h &&
                     rt->screen.bgra && rt->screen.w == w && rt->screen.h == h &&
                     rt->trans_from.bgra && rt->trans_from.w == w && rt->trans_from.h == h &&
                     rt->trans_to.bgra && rt->trans_to.w == w && rt->trans_to.h == h);
    for (int i = 0; all_match && i < 6; i++) {
        if (!rt->layers[i].bgra || rt->layers[i].w != w || rt->layers[i].h != h) {
            all_match = 0;
        }
    }
    if (all_match) return 0;

    Ai6Image n_screen = {0}, n_from = {0}, n_to = {0};
    Ai6Image n_layers[6];
    memset(n_layers, 0, sizeof(n_layers));
    int ok = (ai6_image_alloc(&n_screen, w, h) == 0 &&
              ai6_image_alloc(&n_from, w, h) == 0 &&
              ai6_image_alloc(&n_to, w, h) == 0);
    for (int i = 0; ok && i < 6; i++) {
        if (ai6_image_alloc(&n_layers[i], w, h) != 0) ok = 0;
    }
    if (!ok) {
        ai6_image_free(&n_screen);
        ai6_image_free(&n_from);
        ai6_image_free(&n_to);
        for (int i = 0; i < 6; i++) ai6_image_free(&n_layers[i]);
        return -1;
    }

    ai6_image_fill(&n_screen, 0, 0, 0, 255);
    ai6_image_fill(&n_layers[0], 0, 0, 0, 255);
    ai6_image_fill(&n_layers[1], 0, 0, 0, 255);

    ai6_image_free(&rt->screen);     rt->screen = n_screen;
    ai6_image_free(&rt->trans_from); rt->trans_from = n_from;
    ai6_image_free(&rt->trans_to);   rt->trans_to = n_to;
    for (int i = 0; i < 6; i++) {
        ai6_image_free(&rt->layers[i]);
        rt->layers[i] = n_layers[i];
        rt->layer_loaded[i] = 0;
    }
    free(rt->trans_mask);
    rt->trans_mask = NULL;
    ai6_image_free(&rt->char_composed);
    rt->char_dirty = 1;
    rt->screen_w = w;
    rt->screen_h = h;
    rt->frame_dirty = 1;
    rt->screen_dirty = 1;
    rt->ui_last_mode = -1;
    log_msg("[ai6] Resized screen canvas to %dx%d (all layers 0..5)", w, h);
    return 0;
}

static void char_clear_all(Ai6Runtime *rt) {
    if (!rt) return;
    ai6_ax_free(&rt->ax);
    rt->ax_is_char = 0;
    ai6_image_free(&rt->char_base);
    ai6_image_free(&rt->char_anim);
    ai6_image_free(&rt->char_composed);
    rt->char_base_name[0] = 0;
    rt->char_anim_name[0] = 0;
    rt->char_ax_name[0] = 0;
    rt->char_visible = 0;
    rt->char_dirty = 0;
    rt->char_expr_valid = 0;
    rt->char_blink_valid = 0;
    rt->char_expr_bank = -1;
    rt->char_expr_cell = -1;
    rt->frame_dirty = 1;
    rt->screen_dirty = 1;
    rt->ui_last_mode = -1;
}

static void blit_char_ax_desc(Ai6Image *dst, const Ai6Image *src, const Ai6AxDesc *d) {
    if (!dst || !dst->bgra || !src || !src->bgra || !d) return;
    int sx = d->sx - src->x;
    int sy = d->sy - src->y;
    if (d->kind == 0 || d->kind == 3 || d->kind == 4) {
        /* Raw BGRA+Alpha replacement (AI6WIN.exe 0x457a50 -> 0x4587f0) so shifted/tilted
         * expression cells cleanly overwrite and erase stale char_base pixels underneath. */
        ai6_image_blit_copy(dst, d->dx, d->dy, src, sx, sy, d->sw, d->sh, 1);
    } else if (d->kind == 1) {
        ai6_image_blit_colorkey(dst, d->dx, d->dy, src, sx, sy, d->sw, d->sh, 0x00FF00u);
    }
    /* kind == 2 or other: no-op */
}

static void char_rebuild_composed(Ai6Runtime *rt) {
    if (!rt || !rt->char_base.bgra) {
        if (rt) {
            ai6_image_free(&rt->char_composed);
            rt->char_dirty = 0;
        }
        return;
    }
    int bx = rt->char_base.x;
    int by = rt->char_base.y;
    int cw = (bx > 0 ? bx : 0) + rt->char_base.w;
    int ch = (by > 0 ? by : 0) + rt->char_base.h;
    if (bx != 0 || by != 0 || cw < rt->screen_w || ch < rt->screen_h) {
        if (rt->screen_w > cw) cw = rt->screen_w;
        if (rt->screen_h > ch) ch = rt->screen_h;
    }
    if (!rt->char_composed.bgra || rt->char_composed.w != cw || rt->char_composed.h != ch) {
        if (ai6_image_alloc(&rt->char_composed, cw, ch) != 0) {
            rt->char_dirty = 0;
            return;
        }
    } else {
        memset(rt->char_composed.bgra, 0, (size_t)cw * (size_t)ch * 4u);
    }
    ai6_image_blit_copy(&rt->char_composed, bx, by, &rt->char_base, 0, 0,
                        rt->char_base.w, rt->char_base.h, 1);
    if (rt->char_anim.bgra) {
        if (rt->char_expr_valid) {
            blit_char_ax_desc(&rt->char_composed, &rt->char_anim, &rt->char_expr_desc);
        }
        if (rt->char_blink_valid) {
            blit_char_ax_desc(&rt->char_composed, &rt->char_anim, &rt->char_blink_desc);
        }
    }
    rt->char_dirty = 0;
}

static int biniku_is_no_anim_stem(const char *stem) {
    if (!stem || !stem[0]) return 0;
    return strcasecmp(stem, "matutarou5") == 0 ||
           strcasecmp(stem, "matutarou6") == 0 ||
           strcasecmp(stem, "matutarou7") == 0 ||
           strcasecmp(stem, "matutarou10") == 0 ||
           strcasecmp(stem, "matutarou11") == 0;
}

static int biniku_fmt_simple_stem(const char *base, unsigned w, char *out, size_t cap) {
    if (w == 0u) return snprintf(out, cap, "%s", base) > 0;
    return snprintf(out, cap, "%s%u", base, w + 1u) > 0;
}

/* Exact Biniku standing portrait outfit remapping (AI6WIN.exe 0x420c00).
 * Returns 1 and writes remapped stem to out_stem if filename is a Dresser-managed portrait;
 * returns 0 if unchanged / fallback to original filename. */
static int biniku_remap_dresser_stem(const Ai6Vm *vm, const char *filename,
                                     char *out_stem, size_t out_cap) {
    if (!vm || !filename || !filename[0] || !out_stem || out_cap < 16) return 0;
    const char *fn = filename;
    const char *sl = strrchr(fn, '/');
    const char *bs = strrchr(fn, '\\');
    if (bs && (!sl || bs > sl)) sl = bs;
    if (sl && sl[1]) fn = sl + 1;

    char lc[64];
    size_t n = 0;
    while (fn[n] && fn[n] != '.' && n + 1 < sizeof(lc)) {
        char c = fn[n];
        if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
        lc[n++] = c;
    }
    lc[n] = 0;
    if (n == 0) return 0;

    int orig_slot = 0;
    char base[64];
    memcpy(base, lc, n + 1);
    if (n >= 2 && base[n - 1] >= '0' && base[n - 1] <= '9') {
        orig_slot = (int)(base[n - 1] - '1');
        base[n - 1] = 0;
    }
    if (orig_slot < 0) return 0;

    if (strcmp(base, "akihiko") == 0) {
        if (orig_slot >= 1) return 0;
        unsigned w = vm->words[0];
        if (w >= 3u) w = 0u;
        return biniku_fmt_simple_stem("akihiko", w, out_stem, out_cap);
    }
    if (strcmp(base, "kaori") == 0) {
        if (orig_slot >= 7) return 0;
        unsigned w = vm->words[10 + orig_slot];
        if (w >= 9u) return 0;
        return biniku_fmt_simple_stem("kaori", w, out_stem, out_cap);
    }
    if (strcmp(base, "otoha") == 0) {
        if (orig_slot >= 5) return 0;
        unsigned w = vm->words[30 + orig_slot];
        if (w >= 8u) return 0;
        return biniku_fmt_simple_stem("otoha", w, out_stem, out_cap);
    }
    if (strcmp(base, "saya") == 0) {
        if (orig_slot >= 5) return 0;
        unsigned w = vm->words[50 + orig_slot];
        if (w >= 8u) return 0;
        return biniku_fmt_simple_stem("saya", w, out_stem, out_cap);
    }
    if (strcmp(base, "takasi") == 0) {
        if (orig_slot >= 2) return 0;
        unsigned w = vm->words[60 + orig_slot];
        if (w >= 4u) return 0;
        return biniku_fmt_simple_stem("takasi", w, out_stem, out_cap);
    }
    if (strcmp(base, "tokie") == 0) {
        if (orig_slot >= 1) return 0;
        unsigned w = vm->words[70 + orig_slot];
        if (w >= 2u) return 0;
        return biniku_fmt_simple_stem("tokie", w, out_stem, out_cap);
    }
    if (strcmp(base, "rituko") == 0) {
        static const char *k_rituko[5] = { "rituko", "rituko2", "rituko4", "rituko5", "rituko6" };
        if (orig_slot == 2) {
            snprintf(out_stem, out_cap, "rituko3");
            return 1;
        }
        if (orig_slot >= 2) return 0;
        unsigned w = vm->words[40 + orig_slot];
        if (w >= 5u) return 0;
        snprintf(out_stem, out_cap, "%s", k_rituko[w]);
        return 1;
    }
    if (strcmp(base, "yuki") == 0) {
        static const char *k_yuki[6] = { "yuki", "yuki2", "yuki3", "yuki5", "yuki6", "yuki7" };
        if (orig_slot == 3) {
            snprintf(out_stem, out_cap, "yuki4");
            return 1;
        }
        if (orig_slot >= 3) return 0;
        unsigned w = vm->words[80 + orig_slot];
        if (w >= 6u) return 0;
        snprintf(out_stem, out_cap, "%s", k_yuki[w]);
        return 1;
    }
    if (strcmp(base, "matutarou") == 0) {
        unsigned w;
        if (orig_slot == 0 || orig_slot == 1 || orig_slot == 4) w = vm->words[20];
        else if (orig_slot == 2 || orig_slot == 5) w = vm->words[21];
        else if (orig_slot == 3 || orig_slot == 6) w = vm->words[22];
        else return 0;
        if (w >= 5u) return 0;
        const char *res = NULL;
        int is_alt = (orig_slot >= 4);
        switch (w) {
        case 0u: res = is_alt ? "matutarou5" : (orig_slot == 1 ? "matutarou2" : "matutarou"); break;
        case 1u: res = is_alt ? "matutarou6"  : "matutarou3"; break;
        case 2u: res = is_alt ? "matutarou7"  : "matutarou4"; break;
        case 3u: res = is_alt ? "matutarou10" : "matutarou8"; break;
        case 4u: res = is_alt ? "matutarou11" : "matutarou9"; break;
        default: return 0;
        }
        snprintf(out_stem, out_cap, "%s", res);
        return 1;
    }
    return 0;
}

void ai6_runtime_composite_char(Ai6Runtime *rt, Ai6Image *dst, int off_x, int off_y) {
    if (!rt || !rt->char_visible || !rt->char_base.bgra || !dst || !dst->bgra) return;
    if (rt->char_dirty || !rt->char_composed.bgra) {
        char_rebuild_composed(rt);
    }
    if (rt->char_composed.bgra) {
        ai6_image_blit(dst, off_x, off_y, &rt->char_composed, 0, 0,
                       rt->char_composed.w, rt->char_composed.h, 1, 255);
    }
}

static int load_rmt_to_layer_ex(Ai6Runtime *rt, int layer, const char *name, int update_g0_rect) {
    if (layer < 0 || layer >= AI6_MAX_LAYERS || !name || !name[0]) return -1;
    Ai6Image decoded;
    if (load_rmt_decoded(rt, name, &decoded) != 0) return -1;

    int rx = decoded.x, ry = decoded.y, rw = decoded.w, rh = decoded.h;

    /* Auto-resize canvas on first full-frame background image if INI had no explicit dimensions */
    if (!rt->has_explicit_res && layer <= 2 && decoded.x == 0 && decoded.y == 0 &&
        is_standard_canvas_size(decoded.w, decoded.h)) {
        rt->has_explicit_res = 1;
        if (decoded.w != rt->screen_w || decoded.h != rt->screen_h) {
            ai6_runtime_resize_screen(rt, decoded.w, decoded.h);
        }
    }

    if (decoded.x != 0 || decoded.y != 0) {
        /* Offset/sub-rect graphic: ensure canvas covers (x+w, y+h). For scratch/source layers >= 2,
         * clear to transparent and copy raw BGRA+alpha (matching AI6WIN.exe 0x45981f) so stale pixels
         * or opaque alpha from prior loads never bleed into subsequent SC 19 sub 5 alpha blits. */
        int need_w = (decoded.x + decoded.w > rt->screen_w) ? (decoded.x + decoded.w) : rt->screen_w;
        int need_h = (decoded.y + decoded.h > rt->screen_h) ? (decoded.y + decoded.h) : rt->screen_h;
        if (!rt->layers[layer].bgra || rt->layers[layer].w < need_w || rt->layers[layer].h < need_h) {
            if (need_w > 0 && need_h > 0 && need_w <= 4096 && need_h <= 4096) {
                ai6_image_alloc(&rt->layers[layer], need_w, need_h);
                if (layer < 2 && rt->layers[layer].bgra) {
                    ai6_image_fill(&rt->layers[layer], 0, 0, 0, 255);
                }
            }
        }
        if (rt->layers[layer].bgra) {
            if (layer >= 2) {
                memset(rt->layers[layer].bgra, 0, (size_t)rt->layers[layer].w * (size_t)rt->layers[layer].h * 4u);
                ai6_image_blit_copy(&rt->layers[layer], decoded.x, decoded.y, &decoded, 0, 0, decoded.w, decoded.h, 1);
            } else {
                ai6_image_blit(&rt->layers[layer], decoded.x, decoded.y, &decoded, 0, 0, decoded.w, decoded.h, 1, 255);
            }
        }
        ai6_image_free(&decoded);
    } else if (layer >= 2 && (decoded.w < rt->screen_w || decoded.h < rt->screen_h)) {
        int need_w = (decoded.w > rt->screen_w) ? decoded.w : rt->screen_w;
        int need_h = (decoded.h > rt->screen_h) ? decoded.h : rt->screen_h;
        if (!rt->layers[layer].bgra || rt->layers[layer].w < need_w || rt->layers[layer].h < need_h) {
            if (need_w > 0 && need_h > 0 && need_w <= 4096 && need_h <= 4096) {
                ai6_image_alloc(&rt->layers[layer], need_w, need_h);
            }
        }
        if (rt->layers[layer].bgra) {
            memset(rt->layers[layer].bgra, 0, (size_t)rt->layers[layer].w * (size_t)rt->layers[layer].h * 4u);
            ai6_image_blit_copy(&rt->layers[layer], 0, 0, &decoded, 0, 0, decoded.w, decoded.h, 1);
        }
        ai6_image_free(&decoded);
    } else if (!rt->layers[layer].bgra ||
               layer >= 2 ||
               (decoded.w >= rt->layers[layer].w && decoded.h >= rt->layers[layer].h) ||
               (decoded.w == rt->screen_w && decoded.h == rt->screen_h)) {
        ai6_image_free(&rt->layers[layer]);
        rt->layers[layer] = decoded;
    } else {
        ai6_image_blit(&rt->layers[layer], 0, 0, &decoded, 0, 0, decoded.w, decoded.h, 1, 255);
        ai6_image_free(&decoded);
    }

    /* Populate g0[38..41] = (left, top, right, bottom) on SC 19 sub 1 (AI6WIN.exe 0x44adc9..0x44ae84) */
    if (update_g0_rect && rt->vm) {
        Ai6Vm *v = rt->vm;
        ai6_val_free(&v->globals[0][38]); v->globals[0][38] = ai6_val_int(rx);
        ai6_val_free(&v->globals[0][39]); v->globals[0][39] = ai6_val_int(ry);
        ai6_val_free(&v->globals[0][40]); v->globals[0][40] = ai6_val_int(rx + rw);
        ai6_val_free(&v->globals[0][41]); v->globals[0][41] = ai6_val_int(ry + rh);
        if (v->global_count[0] < 42u) v->global_count[0] = 42u;
    }

    int is_full = (rx == 0 && ry == 0 && rw >= rt->screen_w && rh >= rt->screen_h);
    if (is_full && layer <= 2 && rt->layers[layer].bgra) {
        int corners_opaque = 0;
        if (layer == 0) {
            corners_opaque = 1;
        } else {
            const Ai6Image *li = &rt->layers[layer];
            if (li->w > 0 && li->h > 0) {
                uint8_t a0 = li->bgra[3];
                uint8_t a1 = li->bgra[((size_t)(li->w - 1)) * 4u + 3u];
                uint8_t a2 = li->bgra[((size_t)(li->h - 1) * (size_t)li->w) * 4u + 3u];
                uint8_t a3 = li->bgra[((size_t)(li->h - 1) * (size_t)li->w + (size_t)(li->w - 1)) * 4u + 3u];
                corners_opaque = (a0 >= 250 && a1 >= 250 && a2 >= 250 && a3 >= 250);
            }
        }
        if (corners_opaque) {
            snprintf(rt->last_bg_rmt, sizeof(rt->last_bg_rmt), "%.127s", name);
        }
    }
    rt->layer_loaded[layer] = 1;
    if (layer == 0) rt->map3d_visible = 0;
    rt->frame_dirty = 1;
    return 0;
}

int ai6_runtime_load_rmt_to_layer(Ai6Runtime *rt, int layer, const char *name) {
    return load_rmt_to_layer_ex(rt, layer, name, 0);
}

static void load_area_file(Ai6Runtime *rt, Ai6Area *dst, const char *name) {
    uint8_t *raw = NULL;
    size_t sz = 0;
    if (ai6_runtime_read_data(rt, name, &raw, &sz) == 0) {
        ai6_area_free(dst);
        ai6_area_parse(raw, sz, dst);
        free(raw);
    }
}

static void ax_draw_callback(const Ai6AxDesc *desc, unsigned cell_idx, void *ctx) {
    Ai6Runtime *rt = (Ai6Runtime *)ctx;
    if (!rt || !desc) return;
    if (rt->ax_is_char && rt->char_anim.bgra && rt->char_base.bgra) {
        if (desc->kind != 0 && desc->kind != 1 && desc->kind != 3 && desc->kind != 4) {
            return;
        }
        unsigned bank = cell_idx / AI6_AX_CELLS_PER_BANK;
        if (bank == 0u) {
            rt->char_expr_desc = *desc;
            rt->char_expr_valid = 1;
        } else {
            rt->char_blink_desc = *desc;
            rt->char_blink_valid = 1;
        }
        rt->char_dirty = 1;
        rt->frame_dirty = 1;
        return;
    }
    /* SC 13 CAnimeManager (AI6WIN.exe 0x411c70 / 0x411d50) & SC 31 sub 37 (kind==5): layers[5] -> layers[0] */
    if (rt->layers[5].bgra && rt->layers[0].bgra) {
        if (desc->kind == 0 || desc->kind == 5) {
            ai6_image_blit_copy(&rt->layers[0], desc->dx, desc->dy, &rt->layers[5],
                                desc->sx, desc->sy, desc->sw, desc->sh, 1);
            rt->frame_dirty = 1;
        } else if (desc->kind == 1) {
            ai6_image_blit_colorkey(&rt->layers[0], desc->dx, desc->dy, &rt->layers[5],
                                    desc->sx, desc->sy, desc->sw, desc->sh, 0x00FF00u);
            rt->frame_dirty = 1;
        }
        /* kind >= 2 (other than 5): no-op */
    }
}

typedef struct {
    Ai6Runtime *rt;
    int lid;
} Ai6AxLayerCtx;

static void ax_draw_layer_cb(const Ai6AxDesc *desc, unsigned cell_idx, void *ctx) {
    (void)cell_idx;
    Ai6AxLayerCtx *lc = (Ai6AxLayerCtx *)ctx;
    if (!lc || !lc->rt || !desc) return;
    Ai6Runtime *rt = lc->rt;
    int lid = lc->lid;
    if (lid < 0 || lid >= AI6_MAX_LAYERS || !rt->layers[5].bgra || !rt->layers[lid].bgra) return;
    if (desc->kind == 0 || desc->kind == 5) {
        ai6_image_blit_copy(&rt->layers[lid], desc->dx, desc->dy, &rt->layers[5],
                            desc->sx, desc->sy, desc->sw, desc->sh, 1);
    } else if (desc->kind == 1) {
        ai6_image_blit_colorkey(&rt->layers[lid], desc->dx, desc->dy, &rt->layers[5],
                                desc->sx, desc->sy, desc->sw, desc->sh, 0x00FF00u);
    }
}

static void char_select_expr(Ai6Runtime *rt, int bank, int cell) {
    if (!rt || !rt->ax.data || !rt->ax_is_char || bank < 0 || cell < 0) return;
    ai6_ax_control(&rt->ax, 10, 0, 0);
    if (bank == 0) {
        rt->char_expr_valid = 0;
    }
    rt->char_blink_valid = 0;
    rt->char_expr_bank = bank;
    rt->char_expr_cell = cell;
    ai6_ax_first_frame(&rt->ax, (unsigned)bank, (unsigned)cell, ax_draw_callback, rt);
    ai6_ax_control(&rt->ax, 1, (unsigned)bank, (unsigned)cell);
    if (bank == 0) {
        /* Bank 1 holds the matching eye-blink animation loop for expression `cell` */
        ai6_ax_control(&rt->ax, 1, 1u, (unsigned)cell);
    }
    rt->char_dirty = 1;
    rt->frame_dirty = 1;
}

static void push_backlog(Ai6Runtime *rt, const char *speaker, const char *text,
                         const char *voice, Ai6Encoding enc) {
    if (!text || !text[0]) return;
    Ai6BacklogItem *it = &rt->backlog[rt->backlog_head];
    snprintf(it->speaker, sizeof(it->speaker), "%.63s", speaker ? speaker : "");
    snprintf(it->text, sizeof(it->text), "%.511s", text);
    snprintf(it->voice, sizeof(it->voice), "%.63s", voice ? voice : "");
    it->enc = enc;
    rt->backlog_head = (rt->backlog_head + 1) % AI6_MAX_BACKLOG;
    if (rt->backlog_count < AI6_MAX_BACKLOG) rt->backlog_count++;
}

static void start_transition(Ai6Runtime *rt, int mode, float dur_sec) {
    rt->map3d_visible = 0;
    rt->fade_visible = 0;
    rt->fade_alpha = 0.0f;
    if (rt->profile == AI6_PROFILE_KAWA2 && !rt->ax_is_char && rt->ax.data) {
        ai6_ax_control(&rt->ax, 10, 0, 0);
        rt->ax.accum_ms = 0;
    }
    if (rt->layers[1].bgra) {
        ai6_image_blit(&rt->layers[0], 0, 0, &rt->layers[1], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
    }
    if (dur_sec <= 0.01f || rt->skip_mode) {
        rt->frame_dirty = 1;
        return;
    }
    ai6_image_blit(&rt->trans_from, 0, 0, &rt->screen, 0, 0, rt->screen_w, rt->screen_h, 0, 255);
    ai6_ui_composite_scene(rt, &rt->trans_to, 1);
    rt->trans_mode = mode;
    rt->trans_prog = 0.0f;
    rt->trans_dur = dur_sec / (float)(rt->speed_mult > 0 ? rt->speed_mult : 1);
    rt->mode = AI6_MODE_TRANSITION;
}

static void start_fade_in(Ai6Runtime *rt, float dur_sec) {
    /* Exact AI6WIN.exe (0x43fdb0 / 0x450403): lift fade curtain off layers[0],
     * NEVER copy layers[1] over layers[0]! No-op if fade overlay is not visible. */
    if (!rt->fade_visible) return;
    rt->fade_visible = 0;
    rt->fade_alpha = 0.0f;
    if (dur_sec <= 0.01f || rt->skip_mode) {
        rt->frame_dirty = 1;
        return;
    }
    ai6_image_fill(&rt->trans_from, rt->fade_r, rt->fade_g, rt->fade_b, 255);
    ai6_ui_composite_scene(rt, &rt->trans_to, 1);
    rt->trans_mode = 0;
    rt->trans_prog = 0.0f;
    rt->trans_dur = dur_sec / (float)(rt->speed_mult > 0 ? rt->speed_mult : 1);
    rt->mode = AI6_MODE_TRANSITION;
    rt->frame_dirty = 1;
}

static void start_char_transition(Ai6Runtime *rt, float dur_sec) {
    rt->fade_visible = 0;
    rt->fade_alpha = 0.0f;
    if (dur_sec <= 0.01f || rt->skip_mode || !rt->layers[0].bgra) {
        rt->frame_dirty = 1;
        return;
    }
    ai6_image_blit(&rt->trans_from, 0, 0, &rt->screen, 0, 0, rt->screen_w, rt->screen_h, 0, 255);
    ai6_ui_composite_scene(rt, &rt->trans_to, 1);
    rt->trans_mode = 0;
    rt->trans_prog = 0.0f;
    rt->trans_dur = dur_sec / (float)(rt->speed_mult > 0 ? rt->speed_mult : 1);
    rt->mode = AI6_MODE_TRANSITION;
    rt->frame_dirty = 1;
}

static void ensure_dir_rt(const char *path) {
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

static void sprites_clear_all(Ai6Runtime *rt) {
    if (!rt) return;
    for (int i = 0; i < AI6_MAX_SPRITES; i++) {
        ai6_image_free(&rt->sprites[i].img);
        memset(&rt->sprites[i], 0, sizeof(rt->sprites[i]));
    }
}

static void ini_store_set(Ai6Runtime *rt, const char *sec, const char *key,
                          const char *str_val, int is_int, int32_t int_val) {
    if (!rt || !key || !key[0]) return;
    const char *s = sec ? sec : "";
    for (int i = 0; i < rt->ini_store_count; i++) {
        if (strcasecmp(rt->ini_store[i].section, s) == 0 &&
            strcasecmp(rt->ini_store[i].key, key) == 0) {
            rt->ini_store[i].is_int = is_int;
            rt->ini_store[i].int_val = int_val;
            if (is_int) snprintf(rt->ini_store[i].value, sizeof(rt->ini_store[i].value), "%d", int_val);
            else snprintf(rt->ini_store[i].value, sizeof(rt->ini_store[i].value), "%.255s", str_val ? str_val : "");
            return;
        }
    }
    if (rt->ini_store_count >= AI6_MAX_INI_KV) return;
    Ai6IniKv *kv = &rt->ini_store[rt->ini_store_count++];
    snprintf(kv->section, sizeof(kv->section), "%.63s", s);
    snprintf(kv->key, sizeof(kv->key), "%.63s", key);
    kv->is_int = is_int;
    kv->int_val = int_val;
    if (is_int) snprintf(kv->value, sizeof(kv->value), "%d", int_val);
    else snprintf(kv->value, sizeof(kv->value), "%.255s", str_val ? str_val : "");
}

static const Ai6IniKv *ini_store_find(const Ai6Runtime *rt, const char *sec, const char *key) {
    if (!rt || !key || !key[0]) return NULL;
    const char *s = sec ? sec : "";
    for (int i = 0; i < rt->ini_store_count; i++) {
        if (strcasecmp(rt->ini_store[i].section, s) == 0 &&
            strcasecmp(rt->ini_store[i].key, key) == 0) {
            return &rt->ini_store[i];
        }
    }
    return NULL;
}

static void ini_store_load(Ai6Runtime *rt) {
    if (!rt || !rt->save_dir[0]) return;
    char p[768];
    snprintf(p, sizeof(p), "%s/ai6_user.ini", rt->save_dir);
    char *text = read_ini_text(p);
    if (!text) return;
    char sec[64] = "";
    char *cur = text;
    while (cur && *cur) {
        char *nl = strchr(cur, '\n');
        size_t llen = nl ? (size_t)(nl - cur) : strlen(cur);
        char line[512];
        if (llen >= sizeof(line)) llen = sizeof(line) - 1;
        memcpy(line, cur, llen);
        line[llen] = 0;
        cur = nl ? (nl + 1) : (cur + strlen(cur));
        trim_ws(line);
        if (!line[0] || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '[') {
            char *r = strchr(line, ']');
            if (r) { *r = 0; snprintf(sec, sizeof(sec), "%.63s", line + 1); trim_ws(sec); }
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = line, *v = eq + 1;
        trim_ws(k); trim_ws(v);
        if (!k[0]) continue;
        char *endp = NULL;
        long iv = strtol(v, &endp, 10);
        int is_int = (v[0] != 0 && endp && *endp == 0);
        ini_store_set(rt, sec, k, v, is_int, (int32_t)iv);
    }
    free(text);
}

static void ini_store_save(const Ai6Runtime *rt) {
    if (!rt || !rt->save_dir[0]) return;
    ensure_dir_rt(rt->save_dir);
    char p[768], tmp_p[800];
    snprintf(p, sizeof(p), "%s/ai6_user.ini", rt->save_dir);
    snprintf(tmp_p, sizeof(tmp_p), "%s.tmp", p);
    FILE *fp = fopen(tmp_p, "wb");
    if (!fp) return;
    for (int i = 0; i < rt->ini_store_count; i++) {
        const Ai6IniKv *kv = &rt->ini_store[i];
        fprintf(fp, "[%s]\n%s=%s\n", kv->section, kv->key, kv->value);
    }
    int ok = (fflush(fp) == 0 && !ferror(fp));
    if (fclose(fp) != 0) ok = 0;
    if (ok) {
        if (ai6_replace_file(tmp_p, p) != 0) remove(tmp_p);
    } else {
        remove(tmp_p);
    }
}

static void apply_audio_config(Ai6Runtime *rt) {
    if (!rt || !rt->audio) return;
    int bv = (rt->bgm_vol_pct * 127 + 50) / 100;
    int sv = (rt->se_vol_pct * 127 + 50) / 100;
    int vv = (rt->voice_vol_pct * 127 + 50) / 100;
    ai6_audio_set_volumes(rt->audio, bv, sv, vv);
    ai6_audio_set_enables(rt->audio, rt->bgm_on, rt->se_on, rt->voice_on);
}

void ai6_runtime_load_config(Ai6Runtime *rt) {
    if (!rt || !rt->save_dir[0]) return;
    char p[768];
    snprintf(p, sizeof(p), "%s/elfhub_ai6.cfg", rt->save_dir);
    FILE *fp = fopen(p, "rb");
    if (!fp) return;
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        trim_ws(line);
        if (!line[0] || line[0] == '#' || line[0] == ';') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = line, *v = eq + 1;
        trim_ws(k);
        trim_ws(v);
        int iv = atoi(v);
        if (strcasecmp(k, "text_speed") == 0) {
            if (iv < 10) iv = 10; else if (iv > 100) iv = 100;
            rt->msg_speed = iv;
        } else if (strcasecmp(k, "msg_alpha") == 0) {
            if (iv < 25) iv = 25; else if (iv > 255) iv = 255;
            rt->msg_box_alpha = iv;
        } else if (strcasecmp(k, "msg_r") == 0) {
            if (iv < 0) iv = 0; else if (iv > 255) iv = 255;
            rt->msg_box_r = (uint8_t)iv;
        } else if (strcasecmp(k, "msg_g") == 0) {
            if (iv < 0) iv = 0; else if (iv > 255) iv = 255;
            rt->msg_box_g = (uint8_t)iv;
        } else if (strcasecmp(k, "msg_b") == 0) {
            if (iv < 0) iv = 0; else if (iv > 255) iv = 255;
            rt->msg_box_b = (uint8_t)iv;
        } else if (strcasecmp(k, "auto_speed") == 0) {
            if (iv < 0) iv = 0; else if (iv > 100) iv = 100;
            rt->auto_speed = iv;
        } else if (strcasecmp(k, "skip_unread") == 0) {
            rt->skip_unread = iv ? 1 : 0;
        } else if (strcasecmp(k, "speed_mult") == 0) {
            if (iv < 1) iv = 1; else if (iv > 4) iv = 4;
            rt->speed_mult = iv;
        } else if (strcasecmp(k, "bgm_vol") == 0) {
            if (iv < 0) iv = 0; else if (iv > 100) iv = 100;
            rt->bgm_vol_pct = iv;
        } else if (strcasecmp(k, "se_vol") == 0) {
            if (iv < 0) iv = 0; else if (iv > 100) iv = 100;
            rt->se_vol_pct = iv;
        } else if (strcasecmp(k, "voice_vol") == 0) {
            if (iv < 0) iv = 0; else if (iv > 100) iv = 100;
            rt->voice_vol_pct = iv;
        } else if (strcasecmp(k, "bgm_on") == 0) {
            rt->bgm_on = iv ? 1 : 0;
        } else if (strcasecmp(k, "se_on") == 0) {
            rt->se_on = iv ? 1 : 0;
        } else if (strcasecmp(k, "voice_on") == 0) {
            rt->voice_on = iv ? 1 : 0;
        }
    }
    fclose(fp);
    apply_audio_config(rt);
}

void ai6_runtime_save_config(const Ai6Runtime *rt) {
    if (!rt || !rt->save_dir[0]) return;
    ensure_dir_rt(rt->save_dir);
    char p[768], tmp_p[800];
    snprintf(p, sizeof(p), "%s/elfhub_ai6.cfg", rt->save_dir);
    snprintf(tmp_p, sizeof(tmp_p), "%s.tmp", p);
    FILE *fp = fopen(tmp_p, "wb");
    if (!fp) return;
    fprintf(fp, "text_speed=%d\n", rt->msg_speed);
    fprintf(fp, "msg_alpha=%d\n", rt->msg_box_alpha);
    fprintf(fp, "msg_r=%u\n", (unsigned)rt->msg_box_r);
    fprintf(fp, "msg_g=%u\n", (unsigned)rt->msg_box_g);
    fprintf(fp, "msg_b=%u\n", (unsigned)rt->msg_box_b);
    fprintf(fp, "auto_speed=%d\n", rt->auto_speed);
    fprintf(fp, "skip_unread=%d\n", rt->skip_unread ? 1 : 0);
    fprintf(fp, "speed_mult=%d\n", rt->speed_mult);
    fprintf(fp, "bgm_vol=%d\n", rt->bgm_vol_pct);
    fprintf(fp, "se_vol=%d\n", rt->se_vol_pct);
    fprintf(fp, "voice_vol=%d\n", rt->voice_vol_pct);
    fprintf(fp, "bgm_on=%d\n", rt->bgm_on ? 1 : 0);
    fprintf(fp, "se_on=%d\n", rt->se_on ? 1 : 0);
    fprintf(fp, "voice_on=%d\n", rt->voice_on ? 1 : 0);
    int ok = (fflush(fp) == 0 && !ferror(fp));
    if (fclose(fp) != 0) ok = 0;
    if (ok) {
        if (ai6_replace_file(tmp_p, p) != 0) remove(tmp_p);
    } else {
        remove(tmp_p);
    }
}

typedef struct {
    char paths[64][768];
    int count;
} MountedArcSet;

static int arc_set_contains(const MountedArcSet *set, const char *path) {
    for (int i = 0; i < set->count; i++) {
        if (strcasecmp(set->paths[i], path) == 0) return 1;
    }
    return 0;
}

static void arc_set_add(MountedArcSet *set, const char *path) {
    if (set->count < 64 && !arc_set_contains(set, path)) {
        snprintf(set->paths[set->count++], 768, "%.767s", path);
    }
}

static int open_archive_ci_tracked(Ai6Archive *arc, const char *dir, const char *name,
                                   MountedArcSet *mounted) {
    if (!name || !name[0]) return 0;
    char path[768];
    int found = (ai6_find_file_ci(dir, name, path, sizeof(path)) == 0);
    if (!found) {
        const char *sl = strrchr(name, '/');
        const char *bs = strrchr(name, '\\');
        if (bs && (!sl || bs > sl)) sl = bs;
        if (sl && sl[1]) {
            found = (ai6_find_file_ci(dir, sl + 1, path, sizeof(path)) == 0);
        }
    }
    if (found) {
        if (mounted && arc_set_contains(mounted, path)) return 0;
        if (ai6_arc_open(arc, path) == 0) {
            if (mounted) arc_set_add(mounted, path);
            log_msg("[ai6] Opened %s (%u entries)", name, arc->count);
            return 1;
        }
    }
    return 0;
}

static int arc_contains_mes_entry(const Ai6Archive *arc) {
    if (!arc || !arc->entries) return 0;
    for (uint32_t i = 0; i < arc->count; i++) {
        size_t len = strlen(arc->entries[i].name);
        if (len >= 5 && strcasecmp(arc->entries[i].name + len - 4, ".mes") == 0) return 1;
    }
    return 0;
}

static int cmp_str_ci(const void *a, const void *b) {
    return strcasecmp((const char *)a, (const char *)b);
}

static int is_skip_scan_subdir(const char *name) {
    if (!name || !name[0] || name[0] == '.') return 1;
    return strcasecmp(name, "save") == 0 || strcasecmp(name, "savedata") == 0 ||
           strcasecmp(name, "directx") == 0 || strcasecmp(name, "redist") == 0 ||
           strcasecmp(name, "__macosx") == 0 || strcasecmp(name, "screenshots") == 0 ||
           strcasecmp(name, "manual") == 0 || strcasecmp(name, "omake") == 0;
}

static int score_ai6_asset_dir(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    int arcs = 0, mes = 0, inis = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        size_t nl = strlen(de->d_name);
        if (nl >= 5 && strcasecmp(de->d_name + nl - 4, ".arc") == 0) arcs++;
        else if (nl >= 5 && strcasecmp(de->d_name + nl - 4, ".mes") == 0) mes++;
        else if (strncasecmp(de->d_name, "ai6win", 6) == 0 && nl >= 5 &&
                 strcasecmp(de->d_name + nl - 4, ".ini") == 0) inis++;
    }
    closedir(d);
    if (arcs == 0 && mes == 0 && inis == 0) return 0;
    return arcs * 10 + mes * 4 + inis * 2;
}

static void find_best_ai6_asset_subdir(const char *dir, int depth, char *best_dir, size_t best_cap, int *best_score) {
    if (depth <= 0) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (is_skip_scan_subdir(de->d_name)) continue;
        char sub[768];
        if ((size_t)snprintf(sub, sizeof(sub), "%s/%s", dir, de->d_name) >= sizeof(sub)) continue;
        struct stat st;
        if (stat(sub, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        int sc = score_ai6_asset_dir(sub);
        if (sc > *best_score && strlen(sub) < best_cap) {
            *best_score = sc;
            memcpy(best_dir, sub, strlen(sub) + 1);
        }
        find_best_ai6_asset_subdir(sub, depth - 1, best_dir, best_cap, best_score);
    }
    closedir(d);
}

static void append_failed_arc_diag(char *diag, size_t cap, const char *name, const char *path) {
    if (!diag || cap == 0) return;
    size_t cur = strlen(diag);
    if (cur + 32 >= cap) return;
    struct stat st;
    long long fsz = (stat(path, &st) == 0) ? (long long)st.st_size : -1LL;
    uint8_t hdr[16];
    memset(hdr, 0, sizeof(hdr));
    size_t hn = 0;
    FILE *fp = fopen(path, "rb");
    if (fp) {
        hn = fread(hdr, 1, sizeof(hdr), fp);
        fclose(fp);
    }
    char hex[33];
    for (size_t i = 0; i < hn; i++) {
        snprintf(hex + i * 2, 3, "%02x", hdr[i]);
    }
    hex[hn * 2] = 0;
    snprintf(diag + cur, cap - cur, "%s%s(%lld:%s)", cur ? "," : "", name, fsz, hex);
}

static void format_dir_listing_diag(const char *dir, char *out, size_t cap, int *out_errno) {
    out[0] = 0;
    if (out_errno) *out_errno = 0;
    errno = 0;
    DIR *d = opendir(dir);
    if (!d) {
        if (out_errno) *out_errno = errno;
        return;
    }
    int shown = 0, total = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        total++;
        if (shown < 12) {
            char fp[768];
            struct stat st;
            int is_dir = 0;
            long long sz = -1;
            if ((size_t)snprintf(fp, sizeof(fp), "%s/%s", dir, de->d_name) < sizeof(fp) &&
                stat(fp, &st) == 0) {
                is_dir = S_ISDIR(st.st_mode);
                sz = (long long)st.st_size;
            }
            size_t cur = strlen(out);
            if (cur + 48 < cap) {
                if (is_dir) {
                    snprintf(out + cur, cap - cur, "%s%s/", cur ? "," : "", de->d_name);
                } else {
                    snprintf(out + cur, cap - cur, "%s%s(%lld)", cur ? "," : "", de->d_name, sz);
                }
                shown++;
            }
        }
    }
    closedir(d);
    if (total > shown) {
        size_t cur = strlen(out);
        if (cur + 16 < cap) {
            snprintf(out + cur, cap - cur, ",+%d", total - shown);
        }
    }
}

static void init_archive_loose_fallback(Ai6Archive *arc, const char *dir, const char *stem) {
    if (!arc->fp) {
        snprintf(arc->dir, sizeof(arc->dir), "%.511s", dir);
        snprintf(arc->stem, sizeof(arc->stem), "%.127s", stem);
    }
}

static void otto_sync_prefix(Ai6Runtime *rt);

static int rt_flag000_is_foreign(const Ai6Runtime *rt) {
    if (!rt || !rt->save_dir[0]) return 0;
    if (!rt->is_biniku && !rt->is_biniku_gaiden && ai6_save_flag000_is_biniku_signature(rt->save_dir)) {
        return 1;
    }
    return 0;
}

static void rt_remerge_global(Ai6Runtime *rt) {
    if (!rt || !rt->vm) return;
    if (rt_flag000_is_foreign(rt)) return;
    if (rt->is_biniku) {
        ai6_save_remerge_global_into_vm_ex(rt->save_dir, rt->vm, 2000, 0, 1);
    } else if (rt->is_biniku_gaiden) {
        ai6_save_remerge_global_into_vm_ex(rt->save_dir, rt->vm, 2000, 0, 0);
    } else if (rt->profile == AI6_PROFILE_KAWA2) {
        ai6_save_remerge_global_into_vm_ex(rt->save_dir, rt->vm, 2000, 7000, 0);
    } else if (rt->profile == AI6_PROFILE_DEBRIS) {
        ai6_save_remerge_global_into_vm_ex(rt->save_dir, rt->vm, 2000, 4096, 0);
    } else if (rt->profile == AI6_PROFILE_GATENKEI) {
        /* gatenkei stores title1..4 chapter progression in bytes[500..520] and omake/gallery flags in bytes[2000..4095] */
        ai6_save_remerge_global_into_vm_ex(rt->save_dir, rt->vm, 500, 4096, 0);
    } else if (rt->profile == AI6_PROFILE_MARO1 || rt->profile == AI6_PROFILE_MARO2 ||
               rt->profile == AI6_PROFILE_MARO3 || rt->profile == AI6_PROFILE_OTTO) {
        ai6_save_remerge_global_into_vm_ex(rt->save_dir, rt->vm, 3000, 4095, 0);
    } else {
        ai6_save_remerge_global_into_vm_ex(rt->save_dir, rt->vm, -1, 0, 0);
    }
}

static void rt_free_gallery_and_dresser_textures(Ai6Runtime *rt) {
    if (!rt) return;
    ai6_image_free(&rt->gallery_img);
    ai6_image_free(&rt->cg_parts);
    ai6_image_free(&rt->cg_thumbs);
    ai6_image_free(&rt->sc_parts);
    ai6_image_free(&rt->sc_thumbs);
    ai6_image_free(&rt->ng_thumbs);
    ai6_image_free(&rt->heya_parts);
    ai6_image_free(&rt->option_parts);
    ai6_image_free(&rt->dr_kigae_p);
    ai6_image_free(&rt->dr_dialog05);
    ai6_image_free(&rt->dr_ui);
    ai6_image_free(&rt->dr_char_sheet);
    ai6_image_free(&rt->k2_music_bg);
    ai6_image_free(&rt->k2_music_parts);
    ai6_image_free(&rt->k2_cg_bg);
    ai6_image_free(&rt->k2_cg_parts);
    ai6_image_free(&rt->k2_cg_thumbs);
    ai6_image_free(&rt->k2_sc_bg);
    ai6_image_free(&rt->k2_sc_thumbs);
    ai6_image_free(&rt->k2_nawa_bg);
    ai6_image_free(&rt->k2_nawa_parts);
    ai6_image_free(&rt->debris_cg_parts);
    ai6_image_free(&rt->debris_cg_page_sheet);
    ai6_image_free(&rt->debris_cg_var_sheet);
    ai6_image_free(&rt->debris_sc_parts);
    for (int i = 0; i < 13; i++) ai6_image_free(&rt->debris_sc_thumbs[i]);
    ai6_image_free(&rt->debris_music_parts);
    ai6_image_free(&rt->debris_mov_parts);
    for (int i = 0; i < 20; i++) ai6_image_free(&rt->gen_cg_thumbs[i]);
    rt->gen_cg_thumb_page = -1;
    rt->cg_thumbs_page = -1;
    rt->sc_thumbs_page = -1;
    rt->dr_loaded_char = -1;
    rt->k2_cg_loaded_tab = -1;
    rt->k2_cg_loaded_page = -1;
    rt->k2_sc_loaded_tab = -1;
    rt->debris_cg_loaded_page = -1;
    rt->debris_cg_loaded_group = -1;
    rt->debris_cg_view_stage = 0;
    rt->debris_cg_end_playing = 0;
    rt->debris_sc_thumb_page = -1;
    rt->debris_sc_anim_idx = -1;
    rt->debris_sc_anim_frame = 0;
    rt->debris_sc_anim_timer = 0.0f;
    rt->debris_mov_hover = -1;
    rt->debris_mov_preview_idx = -1;
    rt->gen_cg_view_idx = -1;
}

/* ---- Cross-game save compatibility validation (prevents importing/loading another title's PC saves) ---- */

static int rt_has_ext_ci(const char *s, const char *ext) {
    if (!s || !ext) return 0;
    size_t sl = strlen(s), el = strlen(ext);
    return (sl > el && strcasecmp(s + sl - el, ext) == 0);
}

static int rt_file_in_arc_or_dir(const Ai6Runtime *rt, const Ai6Archive *primary, const char *name) {
    if (!rt || !name || !name[0]) return 0;
    for (int k = 0; k < rt->patch_arc_count; k++) {
        if (ai6_arc_find(&rt->patch_arcs[k], name) >= 0) return 1;
    }
    if (rt->has_zip_overlay && ai6_zip_has_name(&rt->zip_overlay, name)) return 1;
    if (primary && primary->fp && ai6_arc_find(primary, name) >= 0) return 1;
    for (int k = 0; k < rt->extra_arc_count; k++) {
        if (ai6_arc_find(&rt->extra_arcs[k], name) >= 0) return 1;
    }
    char p[768];
    struct stat st;
    for (int i = 0; i < rt->loose_override_dir_count; i++) {
        if ((size_t)snprintf(p, sizeof(p), "%s/%s", rt->loose_override_dirs[i], name) < sizeof(p) &&
            stat(p, &st) == 0 && S_ISREG(st.st_mode)) return 1;
    }
    if ((size_t)snprintf(p, sizeof(p), "%s/%s", rt->game_dir, name) < sizeof(p) &&
        stat(p, &st) == 0 && S_ISREG(st.st_mode)) return 1;
    return 0;
}

static int rt_script_exists_in_game(const Ai6Runtime *rt, const char *sname) {
    if (!rt || !sname || !sname[0]) return 0;
    if (rt_file_in_arc_or_dir(rt, &rt->mes_arc, sname)) return 1;
    if (rt->profile == AI6_PROFILE_OTTO) {
        char prefixed[300];
        snprintf(prefixed, sizeof(prefixed), "waka/%s", sname);
        if (rt_file_in_arc_or_dir(rt, &rt->mes_arc, prefixed)) return 1;
        snprintf(prefixed, sizeof(prefixed), "otto/%s", sname);
        if (rt_file_in_arc_or_dir(rt, &rt->mes_arc, prefixed)) return 1;
    }
    char p[768];
    struct stat st;
    if ((size_t)snprintf(p, sizeof(p), "%s/mes/%s", rt->game_dir, sname) < sizeof(p) &&
        stat(p, &st) == 0 && S_ISREG(st.st_mode)) return 1;
    return 0;
}

static int rt_game_image_format(const Ai6Runtime *rt) {
    /* 1 = AKB-only late AI6WIN, -1 = RMT-only classic AI6WIN, 0 = mixed/unknown */
    if (!rt) return 0;
    if (rt->profile == AI6_PROFILE_GATENKEI || rt->profile == AI6_PROFILE_DEBRIS ||
        rt->profile == AI6_PROFILE_MARO1 || rt->profile == AI6_PROFILE_MARO2 ||
        rt->profile == AI6_PROFILE_MARO3) {
        return 1;
    }
    if (rt->is_biniku || rt->is_biniku_gaiden || rt->profile == AI6_PROFILE_KAWA2) {
        return -1;
    }
    return 0;
}

static int rt_savedata_compatible(const Ai6Runtime *rt, const Ai6SaveData *sd) {
    if (!rt || !sd || sd->count == 0) return 1;
    int img_fmt = rt_game_image_format(rt);
    int found = 0, missing = 0;
    for (uint32_t i = 0; i < sd->count; i++) {
        const Ai6SaveDataEntry *e = &sd->entries[i];
        for (uint32_t j = 0; j < e->val_count; j++) {
            const char *s = e->vals[j].str;
            if (!s || strlen(s) < 5 || strlen(s) > 120) continue;
            if (rt_has_ext_ci(s, ".rmt")) {
                if (img_fmt == 1) return 0; /* RMT asset in AKB-only game (e.g. biniku save in gatenkei) */
                if (rt_file_in_arc_or_dir(rt, &rt->layer_arc, s)) found++; else missing++;
            } else if (rt_has_ext_ci(s, ".akb")) {
                if (img_fmt == -1) return 0; /* AKB asset in RMT-only game */
                if (rt_file_in_arc_or_dir(rt, &rt->layer_arc, s)) found++; else missing++;
            } else if (rt_has_ext_ci(s, ".mes")) {
                if (rt_script_exists_in_game(rt, s)) found++; else missing++;
            } else if (rt_has_ext_ci(s, ".area") || rt_has_ext_ci(s, ".ax")) {
                if (rt_file_in_arc_or_dir(rt, &rt->data_arc, s)) found++; else missing++;
            } else if (rt_has_ext_ci(s, ".ogg") || rt_has_ext_ci(s, ".wav")) {
                if (rt_file_in_arc_or_dir(rt, &rt->music_arc, s) ||
                    rt_file_in_arc_or_dir(rt, &rt->effect_arc, s) ||
                    rt_file_in_arc_or_dir(rt, &rt->voice_arc, s)) found++; else missing++;
            }
        }
    }
    if (missing >= 2 && missing > found) return 0;
    return 1;
}

static int rt_pc_save_dir_compatible(const char *pc_dir, void *ctx) {
    const Ai6Runtime *rt = (const Ai6Runtime *)ctx;
    if (!rt || !pc_dir || !pc_dir[0]) return 1;

    /* 1. Reject Biniku no Kaori FLAG000 dresser signature in non-Biniku games */
    if (!rt->is_biniku && !rt->is_biniku_gaiden && ai6_save_flag000_is_biniku_signature(pc_dir)) {
        log_msg("[ai6] Rejected PC save auto-import from %s: FLAG000 matches Biniku signature", pc_dir);
        return 0;
    }

    /* 2. Reject wildly mismatched onemes.dat size (e.g. biniku 50600B in gatenkei 5100B) */
    if (rt->profile == AI6_PROFILE_GATENKEI) {
        char om_p[768];
        struct stat st;
        if ((size_t)snprintf(om_p, sizeof(om_p), "%s/onemes.dat", pc_dir) < sizeof(om_p) &&
            stat(om_p, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 20000) {
            log_msg("[ai6] Rejected PC save auto-import from %s: onemes.dat size %ld incompatible with gatenkei",
                    pc_dir, (long)st.st_size);
            return 0;
        }
    }

    /* 3. Verify saved scenario scripts & SaveData assets actually belong to this game */
    int checked_slots = 0;
    int slots_to_check[102];
    slots_to_check[0] = AI6_SAVE_QUICKSAVE_SLOT;
    for (int s = 1; s <= 101; s++) slots_to_check[s] = s;
    for (int i = 0; i < 102 && checked_slots < 20; i++) {
        int slot = slots_to_check[i];
        char sname[260] = "";
        if (!ai6_save_peek_slot(pc_dir, slot, sname, sizeof(sname), NULL)) continue;
        checked_slots++;
        if (!rt_script_exists_in_game(rt, sname)) {
            log_msg("[ai6] Rejected PC save auto-import from %s: script '%s' not found in this game", pc_dir, sname);
            return 0;
        }
        Ai6SaveData sd;
        ai6_savedata_init(&sd);
        if (ai6_savedata_read(pc_dir, slot, &sd) == 0) {
            int ok = rt_savedata_compatible(rt, &sd);
            ai6_savedata_free(&sd);
            if (!ok) {
                log_msg("[ai6] Rejected PC save auto-import from %s: SaveData assets belong to another game", pc_dir);
                return 0;
            }
        }
    }
    return 1;
}

Ai6Runtime *ai6_runtime_create(const char *game_dir, const char *save_dir,
                               const char *font_path, Ai6Encoding enc, int headless) {
    return ai6_runtime_create_ex(game_dir, save_dir, font_path, enc, headless, NULL, 0, 0);
}

Ai6Runtime *ai6_runtime_create_ex(const char *game_dir, const char *save_dir,
                                  const char *font_path, Ai6Encoding enc, int headless,
                                  const char *game_id, int init_w, int init_h) {
    Ai6Runtime *rt = (Ai6Runtime *)calloc(1, sizeof(Ai6Runtime));
    if (!rt) return NULL;
    snprintf(rt->game_dir, sizeof(rt->game_dir), "%.511s", game_dir ? game_dir : ".");
    if (save_dir && save_dir[0]) {
        snprintf(rt->save_dir, sizeof(rt->save_dir), "%.511s", save_dir);
    } else {
        snprintf(rt->save_dir, sizeof(rt->save_dir), "%.500s/save", rt->game_dir);
    }
    ai6_arc_clear_dir_cache();
    ai6_arc_set_nocache_dir(rt->save_dir);
    if (game_id && game_id[0]) {
        snprintf(rt->game_id, sizeof(rt->game_id), "%.63s", game_id);
    }
    rt->headless = headless;
    rt->speed_mult = 1;
    rt->msg_box_r = 0;
    rt->msg_box_g = 0;
    rt->msg_box_b = 0;
    rt->msg_box_alpha = 168;
    rt->msg_speed = 80;
    rt->auto_speed = 50;
    rt->bgm_vol_pct = 85;
    rt->se_vol_pct = 90;
    rt->voice_vol_pct = 95;
    rt->bgm_on = 1;
    rt->se_on = 1;
    rt->voice_on = 1;
    rt->ui_tag_open = 1;
    rt->ui_cfg_drag_id = -1;
    rt->sl_thumb_page = -1;
    rt->sl_preview_slot = -1;
    rt->title_hover = -1;
    rt->choice_hover = -1;
    rt->area_hover = -1;
    rt->gallery_view_group = -1;
    rt->cg_thumbs_page = -1;
    rt->sc_thumbs_page = -1;
    rt->sc_hover = -1;
    rt->ng_view_idx = -1;
    rt->heya_hover = -1;
    rt->bgm_playing_idx = -1;
    rt->debris_cg_loaded_page = -1;
    rt->debris_cg_loaded_group = -1;
    rt->debris_sc_thumb_page = -1;
    rt->debris_sc_anim_idx = -1;
    rt->debris_mov_hover = -1;
    rt->debris_mov_preview_idx = -1;
    rt->gen_cg_cache_otto_sub = -1;
    rt->gen_cg_view_idx = -1;
    rt->gen_cg_thumb_page = -1;
    rt->dr_loaded_char = -1;
    rt->dr_char_hover = -1;
    rt->dr_reset_hover = -1;
    rt->dr_sel_slot = -1;
    rt->dr_hover = -1;
    rt->char_expr_bank = -1;
    rt->char_expr_cell = -1;
    rt->frame_dirty = 1;
    rt->screen_dirty = 1;
    rt->ui_last_mode = -1;
    rt->k2_music_hover = -1;
    rt->k2_cg_loaded_tab = -1;
    rt->k2_cg_loaded_page = -1;
    rt->k2_sc_loaded_tab = -1;
    rt->k2_nawa_hover = -1;

    /* If game_dir has no .arc/.mes files at root (e.g., outer launcher dir with assets in a child folder),
     * descend 1..2 levels to locate the actual AI6WIN asset directory. */
    if (score_ai6_asset_dir(rt->game_dir) == 0) {
        char sub_dir[512] = "";
        int sub_score = 0;
        find_best_ai6_asset_subdir(rt->game_dir, 2, sub_dir, sizeof(sub_dir), &sub_score);
        if (sub_score > 0 && sub_dir[0]) {
            log_msg("[ai6] Auto-resolved nested game asset directory: %s -> %s", rt->game_dir, sub_dir);
            snprintf(rt->game_dir, sizeof(rt->game_dir), "%.511s", sub_dir);
        }
    }

    Ai6IniCfg ini;
    detect_ini_and_encoding(rt, enc, init_w, init_h, &ini);
    rt->screen_w = ini.width;
    rt->screen_h = ini.height;
    rt->has_explicit_res = ini.has_explicit_res;
    snprintf(rt->startup_script, sizeof(rt->startup_script), "%.63s", ini.startup);

    MountedArcSet mounted;
    memset(&mounted, 0, sizeof(mounted));

    /* 1. Mount partial CN / AI / patch archives FIRST into patch_arcs[] so they override base archives
     *    without hiding unpatched assets in base mes.arc/data.arc/layer.arc/cg.arc! */
    static const char *k_patch_arcs[] = {
        "patch.arc", "patch_cn.arc", "patch_chs.arc", "patch_sc.arc",
        "mes_cn.arc", "mes_chs.arc", "mes_sc.arc", "mes_cht.arc", "mes_zh.arc", "mes_ai.arc",
        "data_cn.arc", "data_chs.arc", "layer_cn.arc", "layer_chs.arc",
        "cg_cn.arc", "cg_chs.arc", "cn.arc", "chs.arc"
    };
    for (size_t i = 0; i < sizeof(k_patch_arcs) / sizeof(k_patch_arcs[0]) && rt->patch_arc_count < AI6_MAX_PATCH_ARCS; i++) {
        Ai6Archive *pa = &rt->patch_arcs[rt->patch_arc_count];
        if (open_archive_ci_tracked(pa, rt->game_dir, k_patch_arcs[i], &mounted)) {
            if (strncasecmp(k_patch_arcs[i], "mes_", 4) == 0 ||
                strncasecmp(k_patch_arcs[i], "patch", 5) == 0 ||
                strcasecmp(k_patch_arcs[i], "cn.arc") == 0 ||
                strcasecmp(k_patch_arcs[i], "chs.arc") == 0) {
                ai6_arc_set_encode_mode(pa, ini.script_encode);
            } else if (strncasecmp(k_patch_arcs[i], "data_", 5) == 0) {
                ai6_arc_set_encode_mode(pa, ini.data_encode);
            } else {
                ai6_arc_set_encode_mode(pa, -1);
            }
            rt->patch_arc_count++;
        }
    }
    /* Auto-mount ANY other CN/AI/patch *.arc in game_dir or loose override subdirs (e.g. otto_cn.arc, patch/mes_ai.arc) */
    {
        const char *scan_dirs[1 + AI6_MAX_LOOSE_OVERRIDE_DIRS];
        int nscan_dirs = 0;
        scan_dirs[nscan_dirs++] = rt->game_dir;
        for (int i = 0; i < rt->loose_override_dir_count; i++) {
            scan_dirs[nscan_dirs++] = rt->loose_override_dirs[i];
        }
        for (int di = 0; di < nscan_dirs && rt->patch_arc_count < AI6_MAX_PATCH_ARCS; di++) {
            char pnames[64][256];
            int pcnt = 0;
            DIR *pd = opendir(scan_dirs[di]);
            if (!pd) continue;
            struct dirent *de;
            while ((de = readdir(pd)) != NULL && pcnt < 64) {
                size_t nl = strlen(de->d_name);
                if (nl < 5 || strcasecmp(de->d_name + nl - 4, ".arc") != 0) continue;
                /* In loose override subdirs (patch/, cn/, chs/), ANY .arc is a patch override */
                if (di == 0 && !is_patch_arc_name(de->d_name)) continue;
                snprintf(pnames[pcnt++], sizeof(pnames[0]), "%.255s", de->d_name);
            }
            closedir(pd);
            if (pcnt > 1) qsort(pnames, (size_t)pcnt, sizeof(pnames[0]), cmp_str_ci);
            for (int i = 0; i < pcnt && rt->patch_arc_count < AI6_MAX_PATCH_ARCS; i++) {
                char fullp[768];
                if ((size_t)snprintf(fullp, sizeof(fullp), "%s/%s", scan_dirs[di], pnames[i]) >= sizeof(fullp)) continue;
                if (arc_set_contains(&mounted, fullp)) continue;
                Ai6Archive *pa = &rt->patch_arcs[rt->patch_arc_count];
                if (ai6_arc_open(pa, fullp) == 0) {
                    arc_set_add(&mounted, fullp);
                    ai6_arc_set_encode_mode(pa, arc_contains_mes_entry(pa) ? ini.script_encode : -1);
                    log_msg("[ai6] Auto-mounted CN/patch archive %s (%u entries)", pnames[i], pa->count);
                    rt->patch_arc_count++;
                } else if (!rt->has_zip_overlay && file_has_zip_magic(fullp) &&
                           ai6_zip_open(&rt->zip_overlay, fullp) == 0) {
                    if (ai6_zip_has_game_assets(&rt->zip_overlay)) {
                        rt->has_zip_overlay = 1;
                        arc_set_add(&mounted, fullp);
                        log_msg("[ai6] Mounted ZIP-format patch .arc overlay: %s (%u files)", pnames[i], rt->zip_overlay.count);
                    } else {
                        ai6_zip_close(&rt->zip_overlay);
                    }
                }
            }
        }
    }
    /* If a custom INI overrides [Script] File=<custom.arc> while base mes.arc also exists,
     * mount the INI script archive into patch_arcs[] so base mes.arc stays available as fallback. */
    if (ini.mes_arc[0] && strcasecmp(ini.mes_arc, "mes.arc") != 0 &&
        !is_patch_arc_name(ini.mes_arc) && rt->patch_arc_count < AI6_MAX_PATCH_ARCS) {
        char base_mes_p[768];
        if (ai6_find_file_ci(rt->game_dir, "mes.arc", base_mes_p, sizeof(base_mes_p)) == 0) {
            Ai6Archive *pa = &rt->patch_arcs[rt->patch_arc_count];
            if (open_archive_ci_tracked(pa, rt->game_dir, ini.mes_arc, &mounted)) {
                ai6_arc_set_encode_mode(pa, ini.script_encode);
                log_msg("[ai6] Mounted INI override script archive %s ahead of mes.arc", ini.mes_arc);
                rt->patch_arc_count++;
            }
        }
    }

    /* 2. Mount primary base archives (mes, data, layer, music, effect, voice) */
    if (!is_patch_arc_name(ini.mes_arc)) {
        open_archive_ci_tracked(&rt->mes_arc, rt->game_dir, ini.mes_arc, &mounted);
    }
    if (!rt->mes_arc.fp) open_archive_ci_tracked(&rt->mes_arc, rt->game_dir, "mes.arc", &mounted);
    if (!rt->mes_arc.fp) open_archive_ci_tracked(&rt->mes_arc, rt->game_dir, "script.arc", &mounted);
    ai6_arc_set_encode_mode(&rt->mes_arc, ini.script_encode);
    init_archive_loose_fallback(&rt->mes_arc, rt->game_dir, "mes");

    if (!is_patch_arc_name(ini.data_arc)) {
        open_archive_ci_tracked(&rt->data_arc, rt->game_dir, ini.data_arc, &mounted);
    }
    if (!rt->data_arc.fp) open_archive_ci_tracked(&rt->data_arc, rt->game_dir, "data.arc", &mounted);
    ai6_arc_set_encode_mode(&rt->data_arc, ini.data_encode);
    init_archive_loose_fallback(&rt->data_arc, rt->game_dir, "data");

    if (!is_patch_arc_name(ini.layer_arc)) {
        open_archive_ci_tracked(&rt->layer_arc, rt->game_dir, ini.layer_arc, &mounted);
    }
    if (!rt->layer_arc.fp) open_archive_ci_tracked(&rt->layer_arc, rt->game_dir, "layer.arc", &mounted);
    if (!rt->layer_arc.fp) open_archive_ci_tracked(&rt->layer_arc, rt->game_dir, "rmt.arc", &mounted);
    if (!rt->layer_arc.fp) open_archive_ci_tracked(&rt->layer_arc, rt->game_dir, "cg.arc", &mounted);
    if (!rt->layer_arc.fp) open_archive_ci_tracked(&rt->layer_arc, rt->game_dir, "image.arc", &mounted);
    if (!rt->layer_arc.fp) open_archive_ci_tracked(&rt->layer_arc, rt->game_dir, "grp.arc", &mounted);
    if (!rt->layer_arc.fp) open_archive_ci_tracked(&rt->layer_arc, rt->game_dir, "graphic.arc", &mounted);
    if (!rt->layer_arc.fp) open_archive_ci_tracked(&rt->layer_arc, rt->game_dir, "chip.arc", &mounted);
    if (!rt->layer_arc.fp) open_archive_ci_tracked(&rt->layer_arc, rt->game_dir, "bg.arc", &mounted);
    ai6_arc_set_encode_mode(&rt->layer_arc, ini.layer_encode);
    init_archive_loose_fallback(&rt->layer_arc, rt->game_dir, "layer");

    open_archive_ci_tracked(&rt->music_arc, rt->game_dir, ini.music_arc, &mounted);
    if (!rt->music_arc.fp) open_archive_ci_tracked(&rt->music_arc, rt->game_dir, "music.arc", &mounted);
    if (!rt->music_arc.fp) open_archive_ci_tracked(&rt->music_arc, rt->game_dir, "bgm.arc", &mounted);
    ai6_arc_set_encode_mode(&rt->music_arc, ini.music_encode);
    init_archive_loose_fallback(&rt->music_arc, rt->game_dir, "music");

    open_archive_ci_tracked(&rt->effect_arc, rt->game_dir, ini.effect_arc, &mounted);
    if (!rt->effect_arc.fp) open_archive_ci_tracked(&rt->effect_arc, rt->game_dir, "effect.arc", &mounted);
    if (!rt->effect_arc.fp) open_archive_ci_tracked(&rt->effect_arc, rt->game_dir, "se.arc", &mounted);
    ai6_arc_set_encode_mode(&rt->effect_arc, ini.effect_encode);
    init_archive_loose_fallback(&rt->effect_arc, rt->game_dir, "effect");

    open_archive_ci_tracked(&rt->voice_arc, rt->game_dir, ini.voice_arc, &mounted);
    if (!rt->voice_arc.fp) open_archive_ci_tracked(&rt->voice_arc, rt->game_dir, "voice.arc", &mounted);
    ai6_arc_set_encode_mode(&rt->voice_arc, ini.voice_encode);
    init_archive_loose_fallback(&rt->voice_arc, rt->game_dir, "voice");

    /* 3. Mount all INI extra archive sections + multi-archive VFS companions simultaneously */
    for (int i = 0; i < ini.extra_arc_count && rt->extra_arc_count < AI6_MAX_EXTRA_ARCS; i++) {
        Ai6Archive *ea = &rt->extra_arcs[rt->extra_arc_count];
        if (open_archive_ci_tracked(ea, rt->game_dir, ini.extra_arcs[i].file, &mounted)) {
            ai6_arc_set_encode_mode(ea, ini.extra_arcs[i].encode);
            rt->extra_arc_count++;
        }
    }
    static const char *k_extra_arcs[] = {
        "bg.arc", "cg.arc", "image.arc", "grp.arc", "graphic.arc", "rmt.arc",
        "chip.arc", "sys.arc", "anime.arc", "bgm.arc", "se.arc", "sysse.arc",
        "movie.arc", "mov.arc", "layer.arc", "data.arc", "mes.arc", "script.arc"
    };
    for (size_t i = 0; i < sizeof(k_extra_arcs) / sizeof(k_extra_arcs[0]) && rt->extra_arc_count < AI6_MAX_EXTRA_ARCS; i++) {
        Ai6Archive *ea = &rt->extra_arcs[rt->extra_arc_count];
        if (open_archive_ci_tracked(ea, rt->game_dir, k_extra_arcs[i], &mounted)) {
            ai6_arc_set_encode_mode(ea, -1);
            rt->extra_arc_count++;
        }
    }

    /* 4. Auto-discover and mount ANY remaining *.arc files in game_dir (handles custom archive names
     *    such as fandisk/gaiden packs, renamed CN archives, or ZIP-wrapped .arc files). */
    char failed_arcs_diag[384] = "";
    {
        char disc_names[64][256];
        int disc_cnt = 0;
        DIR *ad = opendir(rt->game_dir);
        if (ad) {
            struct dirent *de;
            while ((de = readdir(ad)) != NULL && disc_cnt < 64) {
                size_t nl = strlen(de->d_name);
                if (nl < 5 || strcasecmp(de->d_name + nl - 4, ".arc") != 0) continue;
                snprintf(disc_names[disc_cnt++], sizeof(disc_names[0]), "%.255s", de->d_name);
            }
            closedir(ad);
        }
        if (disc_cnt > 1) {
            qsort(disc_names, (size_t)disc_cnt, sizeof(disc_names[0]), cmp_str_ci);
        }
        for (int i = 0; i < disc_cnt; i++) {
            char fullp[768];
            if ((size_t)snprintf(fullp, sizeof(fullp), "%s/%s", rt->game_dir, disc_names[i]) >= sizeof(fullp)) continue;
            if (arc_set_contains(&mounted, fullp)) continue;
            Ai6Archive tmp;
            if (ai6_arc_open(&tmp, fullp) == 0) {
                arc_set_add(&mounted, fullp);
                if (!rt->mes_arc.fp && arc_contains_mes_entry(&tmp)) {
                    rt->mes_arc = tmp;
                    ai6_arc_set_encode_mode(&rt->mes_arc, ini.script_encode);
                    log_msg("[ai6] Auto-mounted script archive %s (%u entries)", disc_names[i], rt->mes_arc.count);
                } else if (rt->extra_arc_count < AI6_MAX_EXTRA_ARCS) {
                    rt->extra_arcs[rt->extra_arc_count] = tmp;
                    ai6_arc_set_encode_mode(&rt->extra_arcs[rt->extra_arc_count], -1);
                    log_msg("[ai6] Auto-mounted extra archive %s (%u entries)", disc_names[i], tmp.count);
                    rt->extra_arc_count++;
                } else {
                    ai6_arc_close(&tmp);
                }
            } else if (!rt->has_zip_overlay && file_has_zip_magic(fullp) &&
                       ai6_zip_open(&rt->zip_overlay, fullp) == 0) {
                if (ai6_zip_has_game_assets(&rt->zip_overlay)) {
                    rt->has_zip_overlay = 1;
                    arc_set_add(&mounted, fullp);
                    log_msg("[ai6] Mounted ZIP-format .arc overlay: %s (%u files)", disc_names[i], rt->zip_overlay.count);
                } else {
                    ai6_zip_close(&rt->zip_overlay);
                    append_failed_arc_diag(failed_arcs_diag, sizeof(failed_arcs_diag), disc_names[i], fullp);
                }
            } else {
                append_failed_arc_diag(failed_arcs_diag, sizeof(failed_arcs_diag), disc_names[i], fullp);
            }
        }
    }

    /* Detect exact AI6WIN game profile (from game_id first, then archive signatures) */
    rt->profile = AI6_PROFILE_GENERIC;
    if (rt->game_id[0]) {
        if (strcasecmp(rt->game_id, "biniku_gaiden") == 0) rt->profile = AI6_PROFILE_BINIKU_GAIDEN;
        else if (strcasecmp(rt->game_id, "biniku") == 0 || strcasecmp(rt->game_id, "biniku_no_kaori") == 0) rt->profile = AI6_PROFILE_BINIKU;
        else if (strcasecmp(rt->game_id, "kawarazakike2") == 0) rt->profile = AI6_PROFILE_KAWA2;
        else if (strcasecmp(rt->game_id, "ningen_debris") == 0) rt->profile = AI6_PROFILE_DEBRIS;
        else if (strcasecmp(rt->game_id, "gatenkei") == 0) rt->profile = AI6_PROFILE_GATENKEI;
        else if (strcasecmp(rt->game_id, "maro1") == 0) rt->profile = AI6_PROFILE_MARO1;
        else if (strcasecmp(rt->game_id, "maro2") == 0) rt->profile = AI6_PROFILE_MARO2;
        else if (strcasecmp(rt->game_id, "maro3") == 0) rt->profile = AI6_PROFILE_MARO3;
        else if (strcasecmp(rt->game_id, "otto_no_mae") == 0) rt->profile = AI6_PROFILE_OTTO;
        else if (strcasecmp(rt->game_id, "elf_wonderland") == 0 || strcasecmp(rt->game_id, "elf_wonderland2") == 0) rt->profile = AI6_PROFILE_ELF_WONDERLAND;
        else if (strcasecmp(rt->game_id, "words_worth") == 0) rt->profile = AI6_PROFILE_WORDS_WORTH;
    }
    if (rt->profile == AI6_PROFILE_GENERIC) {
        char probe[768];
        if (ai6_arc_find(&rt->data_arc, "heya.area") >= 0 &&
            ai6_arc_find(&rt->layer_arc, "book_p.rmt") >= 0 &&
            ai6_arc_find(&rt->data_arc, "title_02.area") >= 0) {
            rt->profile = AI6_PROFILE_BINIKU_GAIDEN;
        } else if (ai6_find_file_ci(rt->game_dir, "ev132a.vsd", probe, sizeof(probe)) == 0 ||
                   (ai6_arc_find(&rt->layer_arc, "cgmode_p.rmt") >= 0 &&
                    ai6_arc_find(&rt->data_arc, "floor01.3dm") >= 0)) {
            rt->profile = AI6_PROFILE_BINIKU;
        } else if (ai6_arc_find(&rt->mes_arc, "nawatuna.mes") >= 0) {
            rt->profile = AI6_PROFILE_KAWA2;
        } else if (ai6_arc_find(&rt->mes_arc, "waka/open.mes") >= 0 ||
                   rt_file_in_arc_or_dir(rt, &rt->mes_arc, "waka/open.mes") ||
                   rt_file_in_arc_or_dir(rt, &rt->mes_arc, "otto/open.mes")) {
            rt->profile = AI6_PROFILE_OTTO;
        } else if (ai6_arc_find(&rt->data_arc, "title00.area") >= 0 &&
                   ai6_arc_find(&rt->data_arc, "movie.area") >= 0) {
            rt->profile = AI6_PROFILE_DEBRIS;
        } else if (ai6_arc_find(&rt->data_arc, "omake.area") >= 0 &&
                   (ai6_arc_find(&rt->layer_arc, "title1.akb") >= 0 ||
                    ai6_arc_find(&rt->data_arc, "end_mode.area") >= 0 ||
                    rt->mb4_sf.loaded)) {
            rt->profile = AI6_PROFILE_GATENKEI;
        } else if (ai6_arc_find(&rt->layer_arc, "title2_p.akb") >= 0 ||
                   (ai6_arc_find(&rt->data_arc, "title.area") >= 0 &&
                    ai6_arc_find(&rt->data_arc, "title01.area") >= 0 &&
                    ai6_arc_find(&rt->data_arc, "closetmode.area") >= 0)) {
            rt->profile = AI6_PROFILE_MARO3;
        } else if (ai6_arc_find(&rt->data_arc, "title.area") >= 0 &&
                   ai6_arc_find(&rt->mes_arc, "stage13.mes") >= 0) {
            rt->profile = AI6_PROFILE_MARO2;
        } else if (ai6_arc_find(&rt->data_arc, "title.area") >= 0 &&
                   ai6_arc_find(&rt->mes_arc, "stage00.mes") >= 0 &&
                   rt->screen_w == 1024 && rt->screen_h == 768) {
            rt->profile = AI6_PROFILE_MARO1;
        } else if (ai6_arc_find(&rt->data_arc, "3DMAP.X") >= 0 &&
                   ai6_arc_find(&rt->mes_arc, "FLOOR05.mes") >= 0) {
            rt->profile = AI6_PROFILE_WORDS_WORTH;
        } else if (rt->screen_w == 800 && rt->screen_h == 500 &&
                   (strcasecmp(ini.mes_arc, "data/mes.arc") == 0 ||
                    ai6_arc_find(&rt->mes_arc, "s01_00.mes") >= 0)) {
            rt->profile = AI6_PROFILE_ELF_WONDERLAND;
        }
    }
    rt->is_biniku_gaiden = (rt->profile == AI6_PROFILE_BINIKU_GAIDEN) ? 1 : 0;
    rt->is_biniku        = (rt->profile == AI6_PROFILE_BINIKU) ? 1 : 0;
    if (enc == AI6_ENC_AUTO && rt->profile == AI6_PROFILE_KAWA2) {
        rt->encoding = AI6_ENC_CP936;
    }
    log_msg("[ai6] Detected profile=%d encoding=%d res=%dx%d",
            (int)rt->profile, (int)rt->encoding, rt->screen_w, rt->screen_h);

    if (!rt->mes_arc.fp && rt->patch_arc_count == 0) {
        log_msg("[ai6] Note: script archive not found in %s; attempting loose-file fallback", rt->game_dir);
    }
    if (!rt->layer_arc.fp && rt->extra_arc_count == 0) {
        log_msg("[ai6] Note: layer archive not found in %s; attempting loose-file fallback", rt->game_dir);
    }

    rt->vm = ai6_vm_create();
    if (!rt->vm) {
        log_msg("[ai6] ERROR: Failed to allocate VM");
        ai6_runtime_destroy(rt);
        return NULL;
    }
    rt->font = ai6_font_create_for_encoding(font_path, rt->encoding);
    rt->audio = ai6_audio_create(headless);
    if (rt->audio) {
        ai6_audio_set_archives(rt->audio, &rt->music_arc, &rt->effect_arc, &rt->voice_arc);
        ai6_audio_set_extra_archives(rt->audio, rt->patch_arcs, rt->patch_arc_count,
                                     rt->extra_arcs, rt->extra_arc_count);
        ai6_audio_set_zip_overlay(rt->audio, rt_zip(rt));
    }
    ai6_movie_init(&rt->movie);
    ai6_movie_set_reader(&rt->movie, rt_movie_file_reader, rt);
    ai6_ax_init(&rt->ax);
    ai6_3dmap_init(&rt->map3d);
    ai6_savedata_init(&rt->savedata);
    ai6_savedata_init(&rt->ckpt_savedata);

    if (ai6_image_alloc(&rt->screen, rt->screen_w, rt->screen_h) != 0 ||
        ai6_image_alloc(&rt->trans_from, rt->screen_w, rt->screen_h) != 0 ||
        ai6_image_alloc(&rt->trans_to, rt->screen_w, rt->screen_h) != 0) {
        log_msg("[ai6] ERROR: Failed to allocate screen buffers (%dx%d)", rt->screen_w, rt->screen_h);
        ai6_runtime_destroy(rt);
        return NULL;
    }
    for (int i = 0; i < 6; i++) {
        if (ai6_image_alloc(&rt->layers[i], rt->screen_w, rt->screen_h) != 0) {
            log_msg("[ai6] ERROR: Failed to allocate layer %d (%dx%d)", i, rt->screen_w, rt->screen_h);
            ai6_runtime_destroy(rt);
            return NULL;
        }
    }
    ai6_image_fill(&rt->screen, 0, 0, 0, 255);
    ai6_image_fill(&rt->layers[0], 0, 0, 0, 255);
    ai6_image_fill(&rt->layers[1], 0, 0, 0, 255);

    /* Preload UI areas & title button sprites */
    load_area_file(rt, &rt->title_area[0], "title_00.area");
    load_area_file(rt, &rt->title_area[1], "title_01.area");
    load_area_file(rt, &rt->title_area[2], "title_02.area");
    load_area_file(rt, &rt->map_area, "map.area");

    if (rt->is_biniku_gaiden) {
        ai6_runtime_load_image(rt, "title_p.rmt", &rt->title_btn_gaiden);
    } else {
        ai6_runtime_load_image(rt, "title_p1.rmt", &rt->title_btn1);
        ai6_runtime_load_image(rt, "title_p2.rmt", &rt->title_btn2);
    }

    /* One-time import of non-empty PC saves from <game_dir>/save/ if save_dir has no saves yet
     * AND the saves pass strict cross-game compatibility validation. */
    int pc_imported = ai6_save_import_pc_dir_if_empty_ex(rt->game_dir, rt->save_dir,
                                                         rt_pc_save_dir_compatible, rt);
    if (pc_imported > 0) {
        log_msg("[ai6] Imported %d PC save file(s) from %s/save into %s", pc_imported, rt->game_dir, rt->save_dir);
    }

    /* Load existing global flags, read bitset, persistent SC 26 INI store & user config */
    if (rt_flag000_is_foreign(rt)) {
        log_msg("[ai6] WARNING: %s/FLAG000 matches another game (Biniku); skipping global flag load", rt->save_dir);
        snprintf(rt->status_msg, sizeof(rt->status_msg), "检测到其它游戏的存档，请在存档管理中清理");
        rt->status_timer = 5.0f;
    } else {
        ai6_save_load_global(rt->save_dir, rt->vm);
        rt_remerge_global(rt);
        ai6_onemes_load(rt->save_dir, rt->onemes, sizeof(rt->onemes));
    }
    ini_store_load(rt);
    ai6_runtime_load_config(rt);

    /* Boot startup script (INI StartUp -> common fallbacks -> first .mes in patch/mes/extra arcs) */
    int start_mod = ai6_runtime_load_script(rt, rt->startup_script);
    if (start_mod < 0) {
        static const char *k_startup_fallbacks[] = { "start.mes", "main.mes", "open.mes", "title.mes" };
        for (size_t i = 0; i < sizeof(k_startup_fallbacks) / sizeof(k_startup_fallbacks[0]) && start_mod < 0; i++) {
            if (strcasecmp(rt->startup_script, k_startup_fallbacks[i]) == 0) continue;
            start_mod = ai6_runtime_load_script(rt, k_startup_fallbacks[i]);
            if (start_mod >= 0) {
                snprintf(rt->startup_script, sizeof(rt->startup_script), "%.63s", k_startup_fallbacks[i]);
            }
        }
    }
    if (start_mod < 0) {
        Ai6Archive *scan_arcs[1 + AI6_MAX_PATCH_ARCS + AI6_MAX_EXTRA_ARCS];
        int nscan = 0;
        for (int k = 0; k < rt->patch_arc_count; k++) scan_arcs[nscan++] = &rt->patch_arcs[k];
        if (rt->mes_arc.fp) scan_arcs[nscan++] = &rt->mes_arc;
        for (int k = 0; k < rt->extra_arc_count; k++) scan_arcs[nscan++] = &rt->extra_arcs[k];
        for (int a = 0; a < nscan && start_mod < 0; a++) {
            for (uint32_t i = 0; i < scan_arcs[a]->count; i++) {
                const char *en = scan_arcs[a]->entries[i].name;
                size_t el = strlen(en);
                if (el >= 4 && strcasecmp(en + el - 4, ".mes") == 0) {
                    start_mod = ai6_runtime_load_script(rt, en);
                    if (start_mod >= 0) {
                        snprintf(rt->startup_script, sizeof(rt->startup_script), "%.63s", en);
                        break;
                    }
                }
            }
        }
    }
    if (start_mod < 0 && rt->has_zip_overlay && rt->zip_overlay.entries) {
        for (uint32_t i = 0; i < rt->zip_overlay.count && start_mod < 0; i++) {
            const char *en = rt->zip_overlay.entries[i].name;
            size_t el = strlen(en);
            if (el >= 5 && strcasecmp(en + el - 4, ".mes") == 0) {
                start_mod = ai6_runtime_load_script(rt, en);
                if (start_mod >= 0) {
                    snprintf(rt->startup_script, sizeof(rt->startup_script), "%.63s", en);
                }
            }
        }
    }
    if (start_mod < 0) {
        static const char *k_loose_dirs[2] = { "", "mes" };
        for (int di = 0; di < 2 && start_mod < 0; di++) {
            char ldir[768];
            if (k_loose_dirs[di][0]) {
                if ((size_t)snprintf(ldir, sizeof(ldir), "%s/%s", rt->game_dir, k_loose_dirs[di]) >= sizeof(ldir)) continue;
            } else {
                snprintf(ldir, sizeof(ldir), "%s", rt->game_dir);
            }
            DIR *ld = opendir(ldir);
            if (!ld) continue;
            struct dirent *de;
            while ((de = readdir(ld)) != NULL && start_mod < 0) {
                size_t el = strlen(de->d_name);
                if (el >= 5 && strcasecmp(de->d_name + el - 4, ".mes") == 0) {
                    start_mod = ai6_runtime_load_script(rt, de->d_name);
                    if (start_mod >= 0) {
                        snprintf(rt->startup_script, sizeof(rt->startup_script), "%.63s", de->d_name);
                    }
                }
            }
            closedir(ld);
        }
    }
    if (start_mod < 0) {
        char dir_list[384];
        int dir_err = 0;
        format_dir_listing_diag(rt->game_dir, dir_list, sizeof(dir_list), &dir_err);
        if (rt->mes_arc.count == 0 && rt->data_arc.count == 0 && rt->layer_arc.count == 0 &&
            rt->extra_arc_count == 0 && failed_arcs_diag[0] != '\0') {
            log_crash_diag_rt("No .arc archive could be opened by AI6WIN (unsupported format, unreadable or damaged files, or DRM)");
        }
        log_crash_diag_rt("Missing/invalid startup script (%s) in %s [mes_arc=%u data_arc=%u layer_arc=%u patch=%d extra=%d zip=%u encode=%d ini_mes=%s dir_err=%d vm_err=%s files=[%s] failed_arcs=[%s]]",
                          rt->startup_script, rt->game_dir,
                          rt->mes_arc.count, rt->data_arc.count, rt->layer_arc.count,
                          rt->patch_arc_count, rt->extra_arc_count,
                          rt->has_zip_overlay ? rt->zip_overlay.count : 0u,
                          rt->mes_arc.encode_mode, ini.mes_arc, dir_err,
                          rt->vm ? rt->vm->error : "",
                          dir_list, failed_arcs_diag);
        ai6_runtime_destroy(rt);
        return NULL;
    }
    ai6_vm_start(rt->vm, start_mod);
    rt->mode = AI6_MODE_RUNNING;
    rt->initialized = 1;
    return rt;
}

void ai6_runtime_destroy(Ai6Runtime *rt) {
    if (!rt) return;
    if (rt->initialized && rt->vm) {
        ai6_save_merge_global(rt->save_dir, rt->vm);
        ai6_onemes_save(rt->save_dir, rt->onemes, sizeof(rt->onemes));
    }
    ai6_3dmap_unload(&rt->map3d);
    ai6_savedata_free(&rt->savedata);
    ai6_savedata_free(&rt->ckpt_savedata);
    ai6_ax_free(&rt->ax);
    ai6_movie_free(&rt->movie);
    ai6_audio_destroy(rt->audio);
    ai6_font_destroy(rt->font);
    ai6_vm_destroy(rt->vm);
    for (int i = 0; i < AI6_MAX_LAYERS; i++) ai6_image_free(&rt->layers[i]);
    sprites_clear_all(rt);
    ai6_image_free(&rt->screen);
    ai6_image_free(&rt->trans_from);
    ai6_image_free(&rt->trans_to);
    ai6_image_free(&rt->char_base);
    ai6_image_free(&rt->char_anim);
    ai6_image_free(&rt->char_composed);
    ai6_image_free(&rt->title_btn1);
    ai6_image_free(&rt->title_btn2);
    ai6_image_free(&rt->title_btn_gaiden);
    ai6_image_free(&rt->title_btn_sheet);
    ai6_image_free(&rt->kawa2_top_bg);
    ai6_image_free(&rt->kawa2_top_parts);
    ai6_image_free(&rt->kawa2_52_bg);
    ai6_image_free(&rt->kawa2_52_parts);
    ai6_image_free(&rt->kawa2_54_parts);
    for (int i = 0; i < 4; i++) ai6_image_free(&rt->gatenkei_title_bg[i]);
    ai6_image_free(&rt->gatenkei_title_icon);
    rt_free_gallery_and_dresser_textures(rt);
    ai6_ui_free_native_skin(rt);
    ai6_area_free(&rt->cg_area);
    ai6_area_free(&rt->cg_area_gaiden[0]);
    ai6_area_free(&rt->cg_area_gaiden[1]);
    ai6_area_free(&rt->sc_area[0]);
    ai6_area_free(&rt->sc_area[1]);
    ai6_area_free(&rt->heya_area);
    ai6_area_free(&rt->option_area);
    ai6_area_free(&rt->k2_music_area);
    ai6_area_free(&rt->k2_cg_area);
    ai6_area_free(&rt->k2_cg_view_area);
    for (int i = 0; i < 3; i++) ai6_area_free(&rt->k2_sc_area[i]);
    ai6_area_free(&rt->k2_nawa_area);
    ai6_area_free(&rt->debris_cg_area[0]);
    ai6_area_free(&rt->debris_cg_area[1]);
    ai6_area_free(&rt->debris_sc_area);
    ai6_area_free(&rt->debris_music_area);
    ai6_area_free(&rt->debris_mov_area);
    free(rt->k2_bmptbl);
    free(rt->k2_cglist);
    ai6_area_free(&rt->dr_char_area);
    ai6_area_free(&rt->dr_dlg_area);
    ai6_area_free(&rt->dr_8_area);
    free(rt->trans_mask);
    for (int i = 0; i < 4; i++) ai6_area_free(&rt->areas[i]);
    ai6_area_free(&rt->title_area[0]);
    ai6_area_free(&rt->title_area[1]);
    ai6_area_free(&rt->title_area[2]);
    ai6_area_free(&rt->map_area);
    ai6_zip_close(&rt->zip_overlay);
    ai6_mb4_kyuu_close(&rt->mb4_kyuu);
    ai6_mb4_vfs_close(&rt->mb4_vfs);
    ai6_mb4_sf_close(&rt->mb4_sf);
    ai6_uif_close(&rt->uif);
    for (int i = 0; i < rt->patch_arc_count; i++) ai6_arc_close(&rt->patch_arcs[i]);
    for (int i = 0; i < rt->extra_arc_count; i++) ai6_arc_close(&rt->extra_arcs[i]);
    ai6_arc_close(&rt->mes_arc);
    ai6_arc_close(&rt->data_arc);
    ai6_arc_close(&rt->layer_arc);
    ai6_arc_close(&rt->music_arc);
    ai6_arc_close(&rt->effect_arc);
    ai6_arc_close(&rt->voice_arc);
    ai6_arc_clear_dir_cache();
    free(rt);
}

static void set_status_toast(Ai6Runtime *rt, const char *msg) {
    if (!rt || !msg) return;
    snprintf(rt->status_msg, sizeof(rt->status_msg), "%s", msg);
    rt->status_timer = 2.6f;
    rt->frame_dirty = 1;
}

static int is_boot_script_rt(const char *s) {
    return s && (strcasecmp(s, "main.mes") == 0 || strcasecmp(s, "start.mes") == 0);
}

static int is_non_gameplay_mode(Ai6ModalMode m) {
    return m == AI6_MODE_TITLE || m == AI6_MODE_CG_GALLERY || m == AI6_MODE_NG_GALLERY ||
           m == AI6_MODE_BGM_MODE || m == AI6_MODE_MOVIE_VIEW || m == AI6_MODE_SCENE_MODE ||
           m == AI6_MODE_DRESSER_CHAR || m == AI6_MODE_DRESSER || m == AI6_MODE_OPTION ||
           m == AI6_MODE_CREDITS || m == AI6_MODE_QUIT || m == AI6_MODE_KAWA2_NAWATUNA;
}

static const char *resolve_save_script_name(const Ai6Runtime *rt, uint32_t *out_ckpt) {
    if (out_ckpt) *out_ckpt = 0xFFFFFFFFu;
    if (!rt || !rt->vm) return NULL;
    Ai6ModalMode eff = is_overlay_mode(rt->mode) ? rt->prev_mode : rt->mode;
    if (rt->sl_from_title || is_non_gameplay_mode(rt->mode) || is_non_gameplay_mode(eff)) {
        return NULL;
    }
    const Ai6Vm *v = rt->vm;

    /* Walk out of any DEFLIB call frames (e.g. liblary.lib during choices/3D map/waits)
     * to find the active scenario .mes script module. */
    unsigned base_depth = v->script_depth ? v->scripts[v->script_depth - 1].depth : 0;
    int scen_mod = (v->depth > base_depth) ? v->frames[base_depth].module : v->module;
    if (scen_mod >= 0 && (unsigned)scen_mod < v->module_count) {
        const char *cand = v->modules[scen_mod].name;
        if (ai6_save_is_valid_script_name(cand)) {
            int has_ckpt = (rt->last_ckpt_valid && strcasecmp(rt->last_ckpt_script, cand) == 0);
            if (!is_boot_script_rt(cand) || has_ckpt) {
                if (out_ckpt) *out_ckpt = has_ckpt ? rt->last_ckpt_id : 0xFFFFFFFFu;
                return cand;
            }
        }
    }
    if (rt->last_ckpt_valid && ai6_save_is_valid_script_name(rt->last_ckpt_script)) {
        if (out_ckpt) *out_ckpt = rt->last_ckpt_id;
        return rt->last_ckpt_script;
    }
    return NULL;
}

static int vm_has_any_libfunc(const Ai6Vm *v) {
    if (!v) return 0;
    for (unsigned i = 0; i < AI6_VM_MAX_FUNCS; i++) {
        if (v->functions[i].valid) return 1;
    }
    return 0;
}

static int module_has_pc_restore_prologue(const Ai6Vm *v, int mod) {
    if (!v || mod < 0 || (unsigned)mod >= v->module_count) return 0;
    const Ai6Module *m = &v->modules[mod];
    if (!m->code || !m->boundaries || m->code_size < 0x46) return 0;
    int saw_mask_1000 = 0, saw_calllib = 0, saw_sc28_10 = 0;
    int prev_push1 = -1, prev_push2 = -1;
    size_t limit = m->code_size < 128 ? m->code_size : 128;
    for (size_t ip = 0; ip < limit; ip++) {
        if (!m->boundaries[ip]) continue;
        uint8_t op = m->code[ip];
        if (op == 0x32 && ip + 5 <= m->code_size) {
            int32_t imm = (int32_t)(((uint32_t)m->code[ip + 1] << 24) |
                                    ((uint32_t)m->code[ip + 2] << 16) |
                                    ((uint32_t)m->code[ip + 3] << 8)  |
                                    (uint32_t)m->code[ip + 4]);
            if (imm == 0x1000) saw_mask_1000 = 1;
            prev_push2 = prev_push1;
            prev_push1 = imm;
        } else {
            if (op == 0x17) saw_calllib = 1;
            else if (op == 0x18 && prev_push1 == 28 && prev_push2 == 10) saw_sc28_10 = 1;
            prev_push2 = prev_push1;
            prev_push1 = -1;
        }
    }
    return saw_mask_1000 && saw_calllib && saw_sc28_10;
}

static void savedata_write_script_stack(const Ai6Runtime *rt, Ai6SaveData *sd,
                                        const char *top_sname, uint32_t top_ckpt) {
    if (!rt || !rt->vm || !sd) return;
    const Ai6Vm *v = rt->vm;
    ai6_savedata_delete_cat(sd, 0xFFFFu);
    uint16_t next_id = 0;
    for (unsigned i = 0; i < v->script_depth && i < AI6_VM_MAX_SCRIPTS; i++) {
        int mid = v->scripts[i].module;
        const char *mname = (mid >= 0 && (unsigned)mid < v->module_count) ? v->modules[mid].name : "";
        if (!mname[0]) continue;
        Ai6Value vals[3];
        vals[0] = ai6_val_str(mname);
        vals[1] = ai6_val_int((int32_t)v->scripts[i].ip);
        vals[2] = ai6_val_int(0);
        ai6_savedata_set(sd, 0xFFFFu, next_id++, vals, 3u);
        ai6_val_free(&vals[0]);
    }
    if (top_sname && top_sname[0]) {
        Ai6Value vals[3];
        vals[0] = ai6_val_str(top_sname);
        vals[1] = ai6_val_int((int32_t)top_ckpt);
        vals[2] = ai6_val_int(1);
        ai6_savedata_set(sd, 0xFFFFu, next_id++, vals, 3u);
        ai6_val_free(&vals[0]);
    }
}

static void savedata_restore_caller_stack(Ai6Runtime *rt, const Ai6SaveData *sd) {
    if (!rt || !rt->vm || !sd) return;
    unsigned restored = 0;
    for (uint16_t id = 0; id < AI6_VM_MAX_SCRIPTS && restored < AI6_VM_MAX_SCRIPTS; id++) {
        const Ai6SaveDataEntry *e = ai6_savedata_get(sd, 0xFFFFu, id);
        if (!e) break;
        if (e->val_count >= 3u && !e->vals[2].str && e->vals[2].number != 0) break;
        if (e->val_count < 2u || !e->vals[0].str || !e->vals[0].str[0]) break;
        int cmod = ai6_runtime_load_script(rt, e->vals[0].str);
        if (cmod < 0) {
            /* Do not leave VM poisoned with AI6_VM_ERROR if an optional caller script failed to load */
            rt->vm->status = AI6_VM_READY;
            rt->vm->error[0] = 0;
            break;
        }
        const Ai6Module *cm = &rt->vm->modules[cmod];
        uint32_t ret_ip = (uint32_t)e->vals[1].number;
        if (ret_ip > cm->code_size || !cm->boundaries[ret_ip]) break;
        rt->vm->scripts[restored].module = cmod;
        rt->vm->scripts[restored].ip = ret_ip;
        rt->vm->scripts[restored].depth = 0;
        restored++;
    }
    rt->vm->script_depth = restored;
}

int ai6_runtime_save_slot(Ai6Runtime *rt, int slot) {
    if (!rt || !rt->vm || (slot != AI6_SAVE_QUICKSAVE_SLOT && (slot < 0 || slot > 101))) return -1;
    const char *sname = NULL;
    uint32_t ckpt = 0;
    if (slot == 0) {
        sname = "flagini.mes";
        ckpt = 0;
    } else {
        sname = resolve_save_script_name(rt, &ckpt);
        if (!sname) {
            set_status_toast(rt, "当前界面无法存档");
            return -1;
        }
    }

    Ai6SaveExtV3 ext;
    memset(&ext, 0, sizeof(ext));
    ext.ch.expr_bank = -1;
    ext.ch.expr_cell = -1;
    if (slot != 0) {
        ext.map3d.loaded = (rt->map3d.loaded ? 1 : 0) | ((rt->map3d.loaded && rt->map3d_visible) ? 2 : 0);
        snprintf(ext.map3d.map_name, sizeof(ext.map3d.map_name), "%.63s", rt->map3d.map_name);
        ext.map3d.tile_x = rt->map3d.tile_x;
        ext.map3d.tile_z = rt->map3d.tile_z;
        ext.map3d.dir = rt->map3d.dir;
        ext.map3d.light_mode = (rt->map3d.light_mode & 0xFF) | (rt->map3d.alt_tex ? 0x100 : 0);
        ext.map3d.show_minimap = rt->map3d.show_minimap;
        int ov_n = rt->map3d.override_count;
        if (ov_n < 0) ov_n = 0;
        if (ov_n > AI6_SAVE_MAX_3D_OVERRIDES) ov_n = AI6_SAVE_MAX_3D_OVERRIDES;
        ext.map3d.override_count = (uint32_t)ov_n;
        for (int i = 0; i < ov_n; i++) {
            ext.map3d.overrides[i].tx = rt->map3d.overrides[i].tx;
            ext.map3d.overrides[i].tz = rt->map3d.overrides[i].tz;
            ext.map3d.overrides[i].val = rt->map3d.overrides[i].val;
        }
        for (int i = 0; i < AI6_SAVE_MAX_AREAS; i++) {
            snprintf(ext.area_names[i], sizeof(ext.area_names[i]), "%.63s", rt->area_names[i]);
        }
        for (int i = 0; i < AI6_MAX_SPRITES && ext.sprite_count < AI6_SAVE_MAX_SPRITES; i++) {
            const Ai6Sprite *sp = &rt->sprites[i];
            if (!sp->active || !sp->name[0]) continue;
            Ai6SavedSpriteState *ds = &ext.sprites[ext.sprite_count++];
            ds->slot_idx = i;
            ds->visible = sp->visible ? 1 : 0;
            snprintf(ds->name, sizeof(ds->name), "%.127s", sp->name);
            ds->x = sp->x; ds->y = sp->y;
            ds->sx = sp->sx; ds->sy = sp->sy;
            ds->sw = sp->sw; ds->sh = sp->sh;
            ds->alpha = sp->alpha;
        }
        if (rt->char_base.bgra && rt->char_base_name[0]) {
            ext.ch.visible = rt->char_visible ? 1 : 0;
            snprintf(ext.ch.base_name, sizeof(ext.ch.base_name), "%.127s", rt->char_base_name);
            snprintf(ext.ch.anim_name, sizeof(ext.ch.anim_name), "%.127s", rt->char_anim_name);
            snprintf(ext.ch.ax_name, sizeof(ext.ch.ax_name), "%.127s", rt->char_ax_name);
            ext.ch.expr_bank = rt->char_expr_bank;
            ext.ch.expr_cell = rt->char_expr_cell;
        }
        if (!rt->map3d_visible && rt->layers[0].bgra) {
            ai6_save_ext_capture_layer(&ext, &rt->layers[0]);
        }
    }

    const char *save_bg = (rt->map3d.loaded && rt->map3d_visible) ? "" : rt->last_bg_rmt;
    int rc = ai6_save_write_flag_v3(rt->save_dir, slot, rt->vm, sname, ckpt,
                                    save_bg, rt->last_bgm,
                                    (slot != 0) ? &ext : NULL);
    ai6_save_ext_free(&ext);
    if (rc == 0 && (slot > 0 || slot == AI6_SAVE_QUICKSAVE_SLOT)) {
        /* Persist companion PC-compatible SaveData%03u.dat alongside FLAG%03u */
        Ai6SaveData sd_out;
        ai6_savedata_init(&sd_out);
        const Ai6SaveData *src_sd = (rt->ckpt_savedata.count > 0) ? &rt->ckpt_savedata : &rt->savedata;
        if (ai6_savedata_copy(&sd_out, src_sd) == 0) {
            savedata_write_script_stack(rt, &sd_out, sname, ckpt);
            ai6_savedata_write(rt->save_dir, slot, &sd_out);
        }
        ai6_savedata_free(&sd_out);

        /* Render clean game scene (without Save Menu overlay) for save thumbnail */
        Ai6Image thumb_src;
        memset(&thumb_src, 0, sizeof(thumb_src));
        if (ai6_image_alloc(&thumb_src, rt->screen_w, rt->screen_h) == 0) {
            ai6_ui_composite_scene(rt, &thumb_src, 1);
            ai6_save_write_thumb(rt->save_dir, slot, &thumb_src);
            ai6_image_free(&thumb_src);
        } else {
            ai6_save_write_thumb(rt->save_dir, slot, rt->layers[0].bgra ? &rt->layers[0] : &rt->screen);
        }
        if (slot >= 1 && slot <= 100) {
            rt->sl_slot_exists[slot] = 1;
            rt->sl_cache_valid = 0;
            ai6_ui_invalidate_sl_thumbs(rt);
        } else if (slot == AI6_SAVE_QUICKSAVE_SLOT || slot == 101) {
            rt->sl_slot_exists[0] = 1;
            rt->sl_cache_valid = 0;
            ai6_ui_invalidate_sl_thumbs(rt);
        }
    }
    if (rc == 0 && slot != 0 && rt->vm && (rt->is_biniku || rt->is_biniku_gaiden) && AI6_VM_GLOBALS_CAP > 53u) {
        /* Match AI6WIN.exe CSaveDialog (0x4693a7): mark has-saved-game flag in g1[53] */
        ai6_val_free(&rt->vm->globals[1][53]);
        rt->vm->globals[1][53] = ai6_val_int(1);
        if (rt->vm->global_count[1] <= 53u) rt->vm->global_count[1] = 54u;
    }
    if (slot != 0) ai6_save_merge_global(rt->save_dir, rt->vm);
    return rc;
}

int ai6_runtime_load_slot(Ai6Runtime *rt, int slot) {
    if (!rt || !rt->vm || (slot != AI6_SAVE_QUICKSAVE_SLOT && (slot < 1 || slot > 101))) return -1;
    /* Peek first so empty / pre-created flagini.mes / liblary.lib slots never mutate live VM state */
    char peek_name[260] = "";
    if (!ai6_save_peek_slot(rt->save_dir, slot, peek_name, sizeof(peek_name), NULL)) {
        return -1;
    }

    /* Persist any live global/CG/BE/Scene/Key/Clear unlocks before loading overwrites rt->vm */
    ai6_save_merge_global(rt->save_dir, rt->vm);
    ai6_onemes_save(rt->save_dir, rt->onemes, sizeof(rt->onemes));

    char sname[260] = "";
    char tr_bg[128] = "";
    char tr_bgm[64] = "";
    Ai6SavedScriptFrame saved_stack[AI6_VM_MAX_SCRIPTS];
    unsigned saved_stack_cnt = 0;
    Ai6SaveExtV3 ext;
    memset(&ext, 0, sizeof(ext));
    ext.ch.expr_bank = -1;
    ext.ch.expr_cell = -1;
    Ai6Vm *tmp = ai6_vm_create();
    if (!tmp) {
        return -1;
    }
    /* Seed tmp's persistent global arrays from live VM so legacy saves without gbytes/trailer
     * preserve current global flags identically to loading in-place. */
    memcpy(tmp->gbytes, rt->vm->gbytes, sizeof(tmp->gbytes));
    tmp->gbyte_count = rt->vm->gbyte_count;
    memcpy(tmp->gwords, rt->vm->gwords, sizeof(tmp->gwords));
    tmp->gword_count = rt->vm->gword_count;
    memcpy(tmp->gdwords, rt->vm->gdwords, sizeof(tmp->gdwords));
    tmp->gdword_count = rt->vm->gdword_count;

    if (ai6_save_read_flag_v3(rt->save_dir, slot, tmp, sname, sizeof(sname),
                              tr_bg, sizeof(tr_bg), tr_bgm, sizeof(tr_bgm),
                              saved_stack, AI6_VM_MAX_SCRIPTS, &saved_stack_cnt,
                              &ext, 0) != 0) {
        ai6_vm_destroy(tmp);
        ai6_save_ext_free(&ext);
        return -1;
    }
    if (!ai6_save_is_valid_script_name(sname)) {
        ai6_vm_destroy(tmp);
        ai6_save_ext_free(&ext);
        return -1;
    }

    uint32_t ckpt = (uint32_t)tmp->globals[0][48].number;
    if (is_boot_script_rt(sname) && ckpt == 0xFFFFFFFFu) {
        ai6_vm_destroy(tmp);
        ai6_save_ext_free(&ext);
        return -1;
    }

    /* Reject cross-game SaveData before mutating live VM state (e.g. biniku save accidentally placed in gatenkei) */
    {
        Ai6SaveData probe_sd;
        ai6_savedata_init(&probe_sd);
        if (ai6_savedata_read(rt->save_dir, slot, &probe_sd) == 0) {
            int compat = rt_savedata_compatible(rt, &probe_sd);
            ai6_savedata_free(&probe_sd);
            if (!compat) {
                snprintf(rt->status_msg, sizeof(rt->status_msg), "该存档不属于当前游戏，请在存档管理中清理");
                rt->status_timer = 3.2f;
                rt->frame_dirty = 1;
                ai6_vm_destroy(tmp);
                ai6_save_ext_free(&ext);
                return -1;
            }
        }
    }

    /* Validate target script availability BEFORE committing tmp into live rt->vm.
     * Temporarily mirror bytes[4095] for otto_no_mae prefix resolution and restore on failure. */
    uint8_t saved_otto_b4095 = rt->vm->bytes[4095];
    Ai6VmStatus saved_vm_status = rt->vm->status;
    char saved_vm_err[sizeof(rt->vm->error)];
    memcpy(saved_vm_err, rt->vm->error, sizeof(saved_vm_err));
    if (rt->profile == AI6_PROFILE_OTTO) {
        rt->vm->bytes[4095] = tmp->bytes[4095];
    }
    int mod = ai6_runtime_load_script(rt, sname);
    if (mod < 0) {
        rt->vm->bytes[4095] = saved_otto_b4095;
        rt->vm->status = saved_vm_status;
        memcpy(rt->vm->error, saved_vm_err, sizeof(saved_vm_err));
        ai6_vm_destroy(tmp);
        ai6_save_ext_free(&ext);
        return -1;
    }

    /* All checks passed — atomically commit validated save state from tmp into rt->vm. */
    for (int g = 0; g < 2; g++) {
        for (unsigned i = 0; i < AI6_VM_GLOBALS_CAP; i++) {
            ai6_val_free(&rt->vm->globals[g][i]);
            rt->vm->globals[g][i] = tmp->globals[g][i];
            tmp->globals[g][i].str = NULL;
            tmp->globals[g][i].number = 0;
        }
        rt->vm->global_count[g] = tmp->global_count[g];
    }
    memcpy(rt->vm->bytes, tmp->bytes, sizeof(rt->vm->bytes));
    rt->vm->byte_count = tmp->byte_count;
    memcpy(rt->vm->words, tmp->words, sizeof(rt->vm->words));
    rt->vm->word_count = tmp->word_count;
    memcpy(rt->vm->gbytes, tmp->gbytes, sizeof(rt->vm->gbytes));
    rt->vm->gbyte_count = tmp->gbyte_count;
    memcpy(rt->vm->gwords, tmp->gwords, sizeof(rt->vm->gwords));
    rt->vm->gword_count = tmp->gword_count;
    memcpy(rt->vm->gdwords, tmp->gdwords, sizeof(rt->vm->gdwords));
    rt->vm->gdword_count = tmp->gdword_count;
    ai6_vm_destroy(tmp);

    /* Re-merge persistent FLAG000 global flags so loading older slots never loses unlocks */
    rt_remerge_global(rt);
    if (rt->profile == AI6_PROFILE_OTTO) {
        otto_sync_prefix(rt);
    }

    ai6_vm_start(rt->vm, mod);

    /* Load companion PC SaveData%03u.dat (if present) into rt->savedata */
    ai6_savedata_clear(&rt->savedata);
    ai6_savedata_clear(&rt->ckpt_savedata);
    int has_savedata = (ai6_savedata_read(rt->save_dir, slot, &rt->savedata) == 0);
    if (has_savedata) {
        ai6_savedata_copy(&rt->ckpt_savedata, &rt->savedata);
    }

    /* Restore SC 22 sub 1/2 caller script stack from AI6E trailer, or fallback to PC SaveData cat=0xFFFF */
    if (saved_stack_cnt > 0) {
        unsigned restored = 0;
        for (unsigned i = 0; i < saved_stack_cnt && restored < AI6_VM_MAX_SCRIPTS; i++) {
            if (!saved_stack[i].name[0]) break;
            int cmod = ai6_runtime_load_script(rt, saved_stack[i].name);
            if (cmod < 0) {
                /* Do not leave VM poisoned with AI6_VM_ERROR if an optional caller script failed to load */
                rt->vm->status = AI6_VM_READY;
                rt->vm->error[0] = 0;
                break;
            }
            const Ai6Module *cm = &rt->vm->modules[cmod];
            if (saved_stack[i].ip > cm->code_size || !cm->boundaries[saved_stack[i].ip]) break;
            rt->vm->scripts[restored].module = cmod;
            rt->vm->scripts[restored].ip = saved_stack[i].ip;
            rt->vm->scripts[restored].depth = 0;
            restored++;
        }
        rt->vm->script_depth = restored;
    } else if (has_savedata) {
        savedata_restore_caller_stack(rt, &rt->savedata);
    }

    /* For raw PC saves (no AI6E trailer) that ship with SaveData%03u.dat scene records:
     * run the script from ip=0 with g0[50] |= 0x1000 so the game's own liblary.lib restore
     * routine replays BG, standing portraits, 3D map, BGM, SE, areas & fade via SC 28 sub 2/3,
     * and then SC 28 sub 10 jumps directly to checkpoint(ckpt). */
    int use_pc_savedata_restore = 0;
    size_t ckpt_ip = 0;
    int has_ckpt_ip = (ai6_vm_checkpoint_offset(rt->vm, mod, ckpt, &ckpt_ip) == 0);
    if (!ext.has_ai6e_trailer && has_savedata && ai6_savedata_has_scene_records(&rt->savedata) &&
        has_ckpt_ip && vm_has_any_libfunc(rt->vm) && module_has_pc_restore_prologue(rt->vm, mod)) {
        use_pc_savedata_restore = 1;
        /* Ensure cat=0xFFFF has a top entry with val[2]=1 and val[1]=ckpt so SC 28 sub 10 always lands on ckpt */
        int has_top = 0;
        for (uint32_t i = 0; i < rt->savedata.count; i++) {
            const Ai6SaveDataEntry *e = &rt->savedata.entries[i];
            if ((uint16_t)(e->key >> 16) == 0xFFFFu && e->val_count >= 3u &&
                !e->vals[2].str && e->vals[2].number != 0) {
                has_top = 1;
                break;
            }
        }
        if (!has_top) {
            Ai6Value top_vals[3];
            top_vals[0] = ai6_val_str(sname);
            top_vals[1] = ai6_val_int((int32_t)ckpt);
            top_vals[2] = ai6_val_int(1);
            ai6_savedata_set(&rt->savedata, 0xFFFFu, (uint16_t)rt->vm->script_depth, top_vals, 3u);
            ai6_val_free(&top_vals[0]);
        }
        if (!rt->vm->globals[0][50].str) {
            rt->vm->globals[0][50].number |= 0x1000;
        }
        if (rt->vm->global_count[0] <= 50u) rt->vm->global_count[0] = 51u;
        rt->vm->ip = 0;
        rt->last_ckpt_id = ckpt;
        rt->last_ckpt_valid = 1;
    } else {
        /* Always clear PC restore bit 0x1000 on direct jump so subsequent script transitions never trigger restore */
        if (!rt->vm->globals[0][50].str) {
            rt->vm->globals[0][50].number &= ~0x1000;
        }
        if (has_ckpt_ip) {
            rt->vm->ip = ckpt_ip;
            rt->last_ckpt_id = ckpt;
            rt->last_ckpt_valid = 1;
        } else {
            rt->last_ckpt_id = 0;
            rt->last_ckpt_valid = 0;
        }
    }
    snprintf(rt->last_ckpt_script, sizeof(rt->last_ckpt_script), "%.127s", sname);

    /* Reset ALL stale layers, overlays, audio, 3D map, areas, movie, and UI textures BEFORE restoring */
    for (int i = 0; i < AI6_MAX_LAYERS; i++) {
        if (i < 2) {
            if (rt->layers[i].bgra) ai6_image_fill(&rt->layers[i], 0, 0, 0, 255);
        } else if (i < 6) {
            if (rt->layers[i].bgra) {
                memset(rt->layers[i].bgra, 0, (size_t)rt->layers[i].w * (size_t)rt->layers[i].h * 4u);
            }
        } else {
            ai6_image_free(&rt->layers[i]);
        }
    }
    memset(rt->layer_loaded, 0, sizeof(rt->layer_loaded));
    rt->last_bg_rmt[0] = 0;
    rt->last_bgm[0] = 0;
    char_clear_all(rt);
    sprites_clear_all(rt);
    for (int i = 0; i < 4; i++) {
        ai6_area_free(&rt->areas[i]);
        rt->area_names[i][0] = 0;
    }
    ai6_movie_stop(&rt->movie);
    rt->movie_wait_push = 0;
    rt->screen_dirty = 1;
    rt->ui_last_mode = -1;
    ai6_audio_bgm_stop(rt->audio);
    for (int ch = 0; ch < AI6_SE_CHANNELS; ch++) {
        ai6_audio_se_stop(rt->audio, ch);
    }
    ai6_audio_voice_stop(rt->audio);
    ai6_3dmap_unload(&rt->map3d);
    rt->map3d_visible = 0;
    rt->choice_pushes_str = 0;
    rt->prev_mode = AI6_MODE_RUNNING;
    rt->title_is_omake = 0;
    rt->title_subpage = 0;
    rt->kawa2_title_mode = 0;
    rt->extra_ret_mode = 0;
    rt->extra_ret_val = 0;
    rt->gallery_view_group = -1;
    rt->ng_view_idx = -1;
    rt->dr_reset_modal = 0;
    rt->dr_sel_slot = -1;
    rt_free_gallery_and_dresser_textures(rt);
    ai6_ui_free_native_skin(rt);

    int bg_restored = 0;
    int bgm_restored = 0;
    int want_3d = ((ext.map3d.loaded & 2) != 0) || (ext.map3d.loaded == 1 && !tr_bg[0]);

    /* Restore 2D background (zlib RGB24 snapshot or tr_bg) ONLY when !want_3d */
    if (!want_3d) {
        if (ext.snap_zbuf && ai6_save_ext_restore_layer(&ext, &rt->layers[0]) == 0) {
            if (rt->layers[1].bgra) {
                ai6_image_blit(&rt->layers[1], 0, 0, &rt->layers[0], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
            }
            rt->layer_loaded[0] = 1;
            rt->layer_loaded[1] = 1;
            if (tr_bg[0]) snprintf(rt->last_bg_rmt, sizeof(rt->last_bg_rmt), "%.127s", tr_bg);
            bg_restored = 1;
        } else if (tr_bg[0]) {
            if (ai6_runtime_load_rmt_to_layer(rt, 2, tr_bg) == 0) {
                ai6_image_blit(&rt->layers[1], 0, 0, &rt->layers[2], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
                ai6_image_blit(&rt->layers[0], 0, 0, &rt->layers[1], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
                rt->layer_loaded[0] = 1;
                rt->layer_loaded[1] = 1;
                snprintf(rt->last_bg_rmt, sizeof(rt->last_bg_rmt), "%.127s", tr_bg);
                bg_restored = 1;
            }
        }
    }

    /* Restore AI6E v3/v4 extended state: .area/.mov files, SC 20 sprites, and 3D mansion map */
    for (int i = 0; i < 4; i++) {
        if (ext.area_names[i][0]) {
            snprintf(rt->area_names[i], sizeof(rt->area_names[i]), "%.63s", ext.area_names[i]);
            if (is_mov_filename(rt->area_names[i])) {
                load_mov_file(rt, rt->area_names[i]);
            } else {
                load_area_file(rt, &rt->areas[i], rt->area_names[i]);
            }
        }
    }
    for (uint32_t i = 0; i < ext.sprite_count && i < AI6_SAVE_MAX_SPRITES; i++) {
        const Ai6SavedSpriteState *ss = &ext.sprites[i];
        if (ss->slot_idx < 0 || ss->slot_idx >= AI6_MAX_SPRITES || !ss->name[0]) continue;
        Ai6Image dec;
        memset(&dec, 0, sizeof(dec));
        if (ai6_runtime_load_image(rt, ss->name, &dec) == 0) {
            Ai6Sprite *ds = &rt->sprites[ss->slot_idx];
            ai6_image_free(&ds->img);
            ds->img = dec;
            snprintf(ds->name, sizeof(ds->name), "%.127s", ss->name);
            ds->x = ss->x; ds->y = ss->y;
            ds->sx = ss->sx; ds->sy = ss->sy;
            ds->sw = ss->sw > 0 ? ss->sw : dec.w;
            ds->sh = ss->sh > 0 ? ss->sh : dec.h;
            ds->alpha = ss->alpha ? ss->alpha : 255;
            ds->active = 1;
            ds->visible = ss->visible ? 1 : 0;
        }
    }
    if ((ext.map3d.loaded & 1) && ext.map3d.map_name[0]) {
        if (ai6_3dmap_load(&rt->map3d, &rt->data_arc, &rt->layer_arc,
                           rt_zip(rt), ext.map3d.map_name) == 0) {
            for (uint32_t i = 0; i < ext.map3d.override_count && i < AI6_SAVE_MAX_3D_OVERRIDES; i++) {
                ai6_3dmap_set_tile_walkable(&rt->map3d, ext.map3d.overrides[i].tx,
                                            ext.map3d.overrides[i].tz, ext.map3d.overrides[i].val);
            }
            /* Re-apply Biniku Mansion Key doors (DEFLIB 26 / cmd 22) after restoring global keys */
            if (rt->is_biniku && strcasecmp(rt->map3d.map_name, "floor01.3dm") == 0) {
                if (rt->vm->bytes[0x320] == 1) ai6_3dmap_set_tile_walkable(&rt->map3d, 12, 25, 0);
                if (rt->vm->bytes[0x321] == 1) ai6_3dmap_set_tile_walkable(&rt->map3d, 2, 19, 0);
                if (rt->vm->bytes[0x322] == 1) ai6_3dmap_set_tile_walkable(&rt->map3d, 1, 17, 0);
            }
            int saved_tod = ext.map3d.light_mode & 0xFF;
            int saved_alt = (ext.map3d.light_mode & 0x100) ? 1 : 0;
            /* Heal legacy saves where cmd 9 height (e.g. 30) was mistakenly stored in light_mode */
            if (saved_tod < 0 || saved_tod > 4) saved_tod = get_3d_tod_mode(rt);
            ai6_3dmap_set_tod_and_alt(&rt->map3d, saved_tod, saved_alt, &rt->layer_arc, rt_zip(rt));
            rt->map3d.show_minimap = 1;
            if (!rt->vm->globals[0][7].str && rt->vm->globals[0][7].number > 0) {
                rt->map3d.script_floor_y = (float)rt->vm->globals[0][7].number / 10.0f;
                rt->map3d.has_script_floor_y = 1;
            }
            ai6_3dmap_set_pos(&rt->map3d, ext.map3d.tile_x, ext.map3d.tile_z, ext.map3d.dir);
            if (!rt->vm->globals[0][10].str && rt->vm->globals[0][10].number != 0) {
                ai6_3dmap_set_pitch(&rt->map3d, (float)rt->vm->globals[0][10].number / 100.0f);
            }
            if (want_3d) {
                ai6_3dmap_render(&rt->map3d, &rt->layers[1], rt->font, rt->encoding);
                ai6_image_blit(&rt->layers[0], 0, 0, &rt->layers[1], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
                rt->map3d_visible = 1;
                rt->last_bg_rmt[0] = 0;
                bg_restored = 1;
            }
        }
    }

    /* Restore AI6E v4 standing character portrait directly BEFORE legacy Biniku g1[0] fallback */
    if (ext.ch.base_name[0]) {
        Ai6Image dec;
        memset(&dec, 0, sizeof(dec));
        if (load_rmt_decoded(rt, ext.ch.base_name, &dec) == 0) {
            rt->char_base = dec;
            snprintf(rt->char_base_name, sizeof(rt->char_base_name), "%.127s", ext.ch.base_name);
            memset(&dec, 0, sizeof(dec));
            if (ext.ch.anim_name[0] && load_rmt_decoded(rt, ext.ch.anim_name, &dec) == 0) {
                rt->char_anim = dec;
                snprintf(rt->char_anim_name, sizeof(rt->char_anim_name), "%.127s", ext.ch.anim_name);
            }
            if (ext.ch.ax_name[0]) {
                uint8_t *raw = NULL; size_t sz = 0;
                if (ai6_runtime_read_data(rt, ext.ch.ax_name, &raw, &sz) == 0) {
                    if (ai6_ax_load(&rt->ax, ext.ch.ax_name, raw, sz) == 0) {
                        rt->ax_is_char = 1;
                        snprintf(rt->char_ax_name, sizeof(rt->char_ax_name), "%.127s", ext.ch.ax_name);
                        if (ext.ch.expr_bank >= 0 && ext.ch.expr_cell >= 0) {
                            char_select_expr(rt, ext.ch.expr_bank, ext.ch.expr_cell);
                        }
                    }
                    free(raw);
                }
            }
            rt->char_visible = ext.ch.visible ? 1 : 0;
            rt->char_dirty = 1;
        }
    }

    /* Legacy Biniku-specific g1[0]/g1[1]/g1[2]/g1[52] restore (skip when native PC SaveData replay will run) */
    if (!use_pc_savedata_restore && rt->is_biniku) {
        if (rt->vm->globals[1][0].str && rt->vm->globals[1][0].str[0]) {
            const char *g0s = rt->vm->globals[1][0].str;
            const char *g1s = (rt->vm->globals[1][1].str && rt->vm->globals[1][1].str[0])
                              ? rt->vm->globals[1][1].str : NULL;
            size_t g0len = strlen(g0s);
            if (!ext.ch.base_name[0] && !rt->map3d_visible &&
                g1s && strstr(g1s, ".ax") && g0len > 6 &&
                strcasecmp(g0s + g0len - 6, "an.rmt") == 0) {
                char base_name[160], load_base[160], load_anim[160], load_ax[160];
                size_t stem = g0len - 6;
                if (stem > sizeof(base_name) - 5) stem = sizeof(base_name) - 5;
                memcpy(base_name, g0s, stem);
                memcpy(base_name + stem, ".rmt", 5);
                snprintf(load_base, sizeof(load_base), "%.159s", base_name);
                snprintf(load_anim, sizeof(load_anim), "%.159s", g0s);
                snprintf(load_ax, sizeof(load_ax), "%.159s", g1s);
                int skip_anim = 0;
                char mapped[64];
                if (biniku_remap_dresser_stem(rt->vm, base_name, mapped, sizeof(mapped))) {
                    snprintf(load_base, sizeof(load_base), "%.150s.rmt", mapped);
                    if (biniku_is_no_anim_stem(mapped)) {
                        skip_anim = 1;
                    } else {
                        snprintf(load_anim, sizeof(load_anim), "%.148san.rmt", mapped);
                        snprintf(load_ax, sizeof(load_ax), "%.150s.ax", mapped);
                    }
                }
                Ai6Image dec;
                memset(&dec, 0, sizeof(dec));
                if (load_rmt_decoded(rt, load_base, &dec) == 0) {
                    rt->char_base = dec;
                    snprintf(rt->char_base_name, sizeof(rt->char_base_name), "%.127s", load_base);
                    if (!skip_anim) {
                        memset(&dec, 0, sizeof(dec));
                        if (load_rmt_decoded(rt, load_anim, &dec) == 0) {
                            rt->char_anim = dec;
                            snprintf(rt->char_anim_name, sizeof(rt->char_anim_name), "%.127s", load_anim);
                        }
                        uint8_t *raw = NULL; size_t sz = 0;
                        if (ai6_runtime_read_data(rt, load_ax, &raw, &sz) == 0) {
                            if (ai6_ax_load(&rt->ax, load_ax, raw, sz) == 0) {
                                rt->ax_is_char = 1;
                                snprintf(rt->char_ax_name, sizeof(rt->char_ax_name), "%.127s", load_ax);
                                char_select_expr(rt, 0, rt->vm->globals[1][2].number);
                            }
                            free(raw);
                        }
                    }
                    rt->char_visible = 1;
                    rt->char_dirty = 1;
                }
            } else if (!bg_restored && !want_3d && ai6_runtime_load_rmt_to_layer(rt, 2, g0s) == 0) {
                ai6_image_blit(&rt->layers[1], 0, 0, &rt->layers[2], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
                ai6_image_blit(&rt->layers[0], 0, 0, &rt->layers[1], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
                rt->layer_loaded[0] = 1;
                rt->layer_loaded[1] = 1;
                snprintf(rt->last_bg_rmt, sizeof(rt->last_bg_rmt), "%.127s", g0s);
                bg_restored = 1;
            }
        }
        if (rt->vm->globals[1][52].str && rt->vm->globals[1][52].str[0]) {
            snprintf(rt->last_bgm, sizeof(rt->last_bgm), "%.63s", rt->vm->globals[1][52].str);
            ai6_audio_bgm_play(rt->audio, rt->vm->globals[1][52].str, 1);
            bgm_restored = 1;
        }
    }

    /* Fallback for PC FLAG-only saves (when SaveData%03u.dat was not copied alongside FLAG%03u) */
    if (!use_pc_savedata_restore && !rt->is_biniku) {
        if (!bg_restored && !want_3d && rt->vm->globals[1][61].str && rt->vm->globals[1][61].str[0]) {
            const char *g61 = rt->vm->globals[1][61].str;
            if (ai6_runtime_load_rmt_to_layer(rt, 2, g61) == 0) {
                ai6_image_blit(&rt->layers[1], 0, 0, &rt->layers[2], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
                ai6_image_blit(&rt->layers[0], 0, 0, &rt->layers[1], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
                rt->layer_loaded[0] = 1;
                rt->layer_loaded[1] = 1;
                snprintf(rt->last_bg_rmt, sizeof(rt->last_bg_rmt), "%.127s", g61);
                bg_restored = 1;
            }
        }
        if (!bgm_restored && rt->vm->globals[1][52].str && rt->vm->globals[1][52].str[0]) {
            snprintf(rt->last_bgm, sizeof(rt->last_bgm), "%.63s", rt->vm->globals[1][52].str);
            ai6_audio_bgm_play(rt->audio, rt->vm->globals[1][52].str, 1);
            bgm_restored = 1;
        }
    }

    if (!use_pc_savedata_restore && !bgm_restored && tr_bgm[0]) {
        snprintf(rt->last_bgm, sizeof(rt->last_bgm), "%.63s", tr_bgm);
        ai6_audio_bgm_play(rt->audio, tr_bgm, 1);
    }

    ai6_save_ext_free(&ext);

    /* Reset all transient modal, playback, and input edge state cleanly */
    rt->cur_speaker[0] = 0;
    rt->cur_text[0] = 0;
    rt->cur_text_len = 0;
    rt->inline_value_appended = 0;
    rt->msg_visible = 0;
    rt->msg_hide_ui = 0;
    rt->skip_mode = 0;
    rt->auto_mode = 0;
    rt->auto_timer = 0.0f;
    rt->choice_count = 0;
    rt->choice_hover = 0;
    rt->wait_timer_sec = 0.0f;
    rt->trans_prog = 0.0f;
    rt->fade_alpha = 0.0f;
    rt->fade_visible = 0;
    rt->shake_frames = 0;
    rt->shake_x = 0;
    rt->shake_y = 0;
    rt->mouse_clicked = 0;
    rt->mouse_rclicked = 0;
    rt->key_enter = 0;
    rt->key_cancel = 0;
    rt->sl_from_title = 0;
    rt->sl_cache_valid = 0;
    rt->config_from_script = 0;
    rt->ui_confirm_kind = 0;
    rt->ui_cfg_drag_id = -1;
    rt->ui_backlog_drag = 0;
    rt->vm_err_streak = 0;
    rt->vm->status = AI6_VM_READY;
    rt->vm->error[0] = 0;
    rt->mode = AI6_MODE_RUNNING;
    rt->frame_dirty = 1;
    return 0;
}

/* ---- Syscall Helpers ---- */

static int pop_i(Ai6Vm *v) {
    int32_t x = 0;
    if (ai6_vm_pop_int(v, &x) != 0) return 0;
    return x;
}

static void pop_s(Ai6Vm *v, char *dst, size_t cap) {
    dst[0] = 0;
    Ai6Value val;
    if (ai6_vm_pop(v, &val) != 0) return;
    if (val.str) snprintf(dst, cap, "%s", val.str);
    else snprintf(dst, cap, "%d", val.number);
    ai6_val_free(&val);
}

static const char *rt_translate_text(const Ai6Runtime *rt, const char *raw,
                                     uint32_t str_ip, int is_text_op,
                                     Ai6Encoding *out_enc) {
    if (!raw) {
        if (out_enc) *out_enc = rt ? rt->encoding : AI6_ENC_CP932;
        return "";
    }
    if (rt && rt->mb4_kyuu.loaded && is_text_op) {
        const char *tr = ai6_mb4_kyuu_lookup(&rt->mb4_kyuu, raw, str_ip);
        if (tr && tr[0]) {
            if (out_enc) *out_enc = AI6_ENC_CP936;
            return tr;
        }
    }
    if (rt && rt->mb4_sf.loaded && rt->mb4_sf.has_str_table) {
        const char *tr = ai6_mb4_sf_lookup(&rt->mb4_sf, raw);
        if (tr && tr[0]) {
            if (out_enc) *out_enc = AI6_ENC_CP936;
            return tr;
        }
    }
    if (rt && (rt->uif.has_textmap || rt->uif.has_charmap)) {
        Ai6Encoding uenc = AI6_ENC_UTF8;
        const char *tr = ai6_uif_translate(&((Ai6Runtime *)rt)->uif, raw, rt->encoding, &uenc);
        if (tr && tr[0]) {
            if (out_enc) *out_enc = uenc;
            return tr;
        }
    }
    if (out_enc) {
        *out_enc = ai6_detect_text_encoding(raw, strlen(raw), rt ? rt->encoding : AI6_ENC_CP932);
    }
    return raw;
}

static int ai6_translate_abort_cb(void *ud) {
    const Ai6Runtime *rt = (const Ai6Runtime *)ud;
    if (!rt) return 1;
    if (rt->skip_mode || rt->key_ctrl || rt->mode == AI6_MODE_QUIT) return 1;
    if (ai6_ai_is_quit_requested() || ai6_ai_is_app_paused()) return 1;
    return 0;
}

static void ai6_translate_flush_stale_input(Ai6Runtime *rt) {
    SDL_FlushEvents(SDL_MOUSEBUTTONDOWN, SDL_MOUSEBUTTONUP);
    SDL_FlushEvents(SDL_FINGERDOWN, SDL_FINGERUP);
    if (rt) {
        rt->mouse_clicked = 0;
        rt->key_enter = 0;
    }
}

static const char *ai6_translate_map_cb(void *ud, const char *raw, uint32_t text_off, Ai6Encoding *out_enc) {
    Ai6Runtime *rt = (Ai6Runtime *)ud;
    return rt_translate_text(rt, raw, text_off, 1, out_enc);
}

static void ai6_ai_prefetch_upcoming(Ai6Runtime *rt) {
    if (!rt || !rt->vm || rt->skip_mode || rt->key_ctrl) return;
    if (rt->vm->module < 0 || (unsigned)rt->vm->module >= rt->vm->module_count) return;
    const Ai6Module *m = &rt->vm->modules[rt->vm->module];
    if (!ai6_ai_prefetch_should_run(m, rt->vm->ip, SDL_GetTicks())) return;

    char *items[AI6_AI_PREFETCH_MAX];
    size_t count = ai6_ai_scan_upcoming_texts(
        m, rt->vm->ip, rt->encoding, ai6_translate_map_cb, rt, items, AI6_AI_PREFETCH_MAX);
    if (count > 0) {
        ai6_ai_prefetch_batch((const char *const *)items, count, 0);
        for (size_t i = 0; i < count; i++) {
            free(items[i]);
        }
    }
}

static void collect_choices_from_list(Ai6Runtime *rt, int32_t list_id) {
    rt->choice_count = 0;
    rt->choice_hover = 0;
    rt->choice_pushes_str = 0;
    Ai6ListGroup *lg = ai6_vm_list_find(rt->vm, list_id);
    if (!lg) return;
    for (unsigned i = 0; i < lg->count && rt->choice_count < AI6_MAX_CHOICES; i++) {
        Ai6ListItem *it = &lg->items[i];
        Ai6ChoiceItem *ci = &rt->choices[rt->choice_count++];
        memset(ci, 0, sizeof(*ci));
        ci->value = it->value;
        ci->module = it->module;
        ci->ip = it->ip;
        ci->enc = rt->encoding;
        /* Scan the choice body for the first PUSH_STR / TEXT string */
        if (it->module >= 0 && (unsigned)it->module < rt->vm->module_count) {
            const Ai6Module *m = &rt->vm->modules[it->module];
            size_t p = it->ip;
            for (int guard = 0; guard < 32 && p < m->code_size; guard++) {
                uint8_t op = m->code[p++];
                if (op == 0x0a || op == 0x0b || op == 0x33) {
                    const uint8_t *nul = (const uint8_t *)memchr(m->code + p, 0, m->code_size - p);
                    if (!nul) break;
                    const char *s = (const char *)(m->code + p);
                    if (s[0] && ci->label[0] == 0) {
                        Ai6Encoding c_enc = rt->encoding;
                        const char *tr = rt_translate_text(rt, s, (uint32_t)p, (op == 0x0a || op == 0x0b), &c_enc);
                        snprintf(ci->label, sizeof(ci->label), "%s", tr);
                        ci->enc = c_enc;
                        break;
                    }
                    p = (size_t)(nul - m->code) + 1u;
                } else if (op == 0x14 || op == 0x15 || op == 0x16 || op == 0x19 || op == 0x1a || op == 0x32) {
                    if (m->code_size - p < 4u) break;
                    p += 4u;
                } else if (op == 0x1b) {
                    if (m->code_size - p < 1u) break;
                    p += 1u;
                } else if (op == 0x00 || op == 0x01) {
                    break;
                }
            }
        }
        if (!ci->label[0]) {
            snprintf(ci->label, sizeof(ci->label), "Option %d", rt->choice_count);
            ci->enc = AI6_ENC_UTF8;
        }
    }
    if (ai6_ai_inject_is_enabled() && rt->choice_count > 0) {
        char utf8_labels[AI6_MAX_CHOICES][512];
        const char *batch_ptrs[AI6_MAX_CHOICES];
        size_t batch_count = 0;
        for (int i = 0; i < rt->choice_count; i++) {
            Ai6ChoiceItem *ci = &rt->choices[i];
            utf8_labels[i][0] = '\0';
            if (!ci->label[0]) continue;
            Ai6Encoding c_enc = (ci->enc == AI6_ENC_AUTO)
                ? ai6_detect_text_encoding(ci->label, strlen(ci->label), rt->encoding)
                : ci->enc;
            size_t ulen = ai6_to_utf8(ci->label, strlen(ci->label), c_enc,
                                      utf8_labels[i], sizeof(utf8_labels[i]));
            if (ulen > 0) {
                batch_ptrs[batch_count++] = utf8_labels[i];
            }
        }
        if (batch_count > 0) {
            ai6_ai_prefetch_batch(batch_ptrs, batch_count, 1);
            int total_waited_ms = 0;
            for (int i = 0; i < rt->choice_count; i++) {
                if (!utf8_labels[i][0]) continue;
                char translated[sizeof(rt->choices[0].label)];
                int waited_ms = 0;
                if (ai6_ai_translate_utf8(utf8_labels[i], 0, ai6_translate_abort_cb, rt,
                                          translated, sizeof(translated), &waited_ms) &&
                    translated[0]) {
                    /* Replace display label only; NEVER modify ci->str_val */
                    memcpy(rt->choices[i].label, translated, sizeof(rt->choices[i].label));
                    rt->choices[i].label[sizeof(rt->choices[i].label) - 1] = '\0';
                    rt->choices[i].enc = AI6_ENC_UTF8;
                }
                total_waited_ms += waited_ms;
            }
            if (total_waited_ms >= 20) {
                ai6_translate_flush_stale_input(rt);
            }
        }
    }
}

static void sync_3dmap_globals(Ai6Runtime *rt) {
    if (!rt || !rt->vm) return;
    Ai6Vm *v = rt->vm;
    int32_t h10 = (int32_t)lroundf((rt->map3d.cam_y - 1.5f) * 10.0f);
    int32_t p100 = (int32_t)lroundf(rt->map3d.cam_pitch * 100.0f);
    ai6_val_free(&v->globals[0][7]);  v->globals[0][7]  = ai6_val_int(h10);
    ai6_val_free(&v->globals[0][10]); v->globals[0][10] = ai6_val_int(p100);
    ai6_val_free(&v->globals[0][23]); v->globals[0][23] = ai6_val_int(rt->map3d.tile_x);
    ai6_val_free(&v->globals[0][24]); v->globals[0][24] = ai6_val_int(rt->map3d.tile_z);
    ai6_val_free(&v->globals[0][25]); v->globals[0][25] = ai6_val_int(rt->map3d.dir);
    if (v->global_count[0] < 26u) v->global_count[0] = 26u;
    if (strncasecmp(rt->map3d.map_name, "floor02", 7) == 0) {
        int stair_flag = 0;
        if (rt->map3d.tile_x == 5 && rt->map3d.tile_z == 1 && rt->map3d.dir == 3) stair_flag = 1;
        else if (rt->map3d.tile_x == 2 && rt->map3d.tile_z == 5 && rt->map3d.dir == 2) stair_flag = 2;
        ai6_val_free(&v->globals[1][63]);
        v->globals[1][63] = ai6_val_int(stair_flag);
        if (v->global_count[1] < 64u) v->global_count[1] = 64u;
    }
}

static void render_3dmap_to_layers(Ai6Runtime *rt) {
    if (!rt || !rt->map3d.loaded) return;
    ai6_3dmap_render(&rt->map3d, &rt->layers[1], rt->font, rt->encoding);
    ai6_image_blit(&rt->layers[0], 0, 0, &rt->layers[1], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
    rt->map3d_visible = 1;
    rt->last_bg_rmt[0] = 0;
    rt->frame_dirty = 1;
}

static void handle_3dmap_cmd(Ai6Runtime *rt) {
    Ai6Vm *v = rt->vm;
    int cmd = pop_i(v);
    switch (cmd) {
    case 0: { /* Load .3dm & apply current g1[65] time-of-day textures */
        char fn[128]; pop_s(v, fn, sizeof(fn));
        log_msg("[3d] Load3DM: %s", fn);
        if (ai6_3dmap_load(&rt->map3d, &rt->data_arc, &rt->layer_arc,
                           rt_zip(rt), fn) == 0) {
            ai6_3dmap_set_tod_and_alt(&rt->map3d, get_3d_tod_mode(rt), 0, &rt->layer_arc, rt_zip(rt));
            rt->map3d.show_minimap = 1;
        }
        break;
    }
    case 1: { /* Run interactive 3D exploration -> pushes event_id */
        rt->msg_visible = 0;
        rt->char_visible = 0;
        if (!rt->fade_visible) rt->fade_alpha = 0.0f;
        rt->last_bg_rmt[0] = 0;
        if (rt->map3d.loaded) {
            ai6_3dmap_set_tod_and_alt(&rt->map3d, get_3d_tod_mode(rt), rt->map3d.alt_tex,
                                      &rt->layer_arc, rt_zip(rt));
        }
        rt->map3d_visible = 1;
        rt->mode = AI6_MODE_3DMAP;
        rt->frame_dirty = 1;
        break;
    }
    case 2: { /* Unload / release 3D map (called before cmd 0 Load3DM and in DEFLIB 26 cleanup) */
        ai6_3dmap_unload(&rt->map3d);
        rt->map3d_visible = 0;
        break;
    }
    case 3: { /* SetPos(tx, tz, dir) — popped top->bottom: tx, tz, dir */
        int tx = pop_i(v);
        int tz = pop_i(v);
        int dir = pop_i(v);
        ai6_3dmap_set_pos(&rt->map3d, tx, tz, dir);
        sync_3dmap_globals(rt);
        render_3dmap_to_layers(rt);
        break;
    }
    case 4: /* Step forward in cutscene */
        ai6_3dmap_action(&rt->map3d, 0);
        rt->map3d.cam_x = rt->map3d.target_x;
        rt->map3d.cam_y = rt->map3d.target_y;
        rt->map3d.cam_z = rt->map3d.target_z;
        rt->map3d.moving = 0;
        sync_3dmap_globals(rt);
        render_3dmap_to_layers(rt);
        break;
    case 5: /* Step backward in cutscene */
        ai6_3dmap_action(&rt->map3d, 1);
        rt->map3d.cam_x = rt->map3d.target_x;
        rt->map3d.cam_y = rt->map3d.target_y;
        rt->map3d.cam_z = rt->map3d.target_z;
        rt->map3d.moving = 0;
        sync_3dmap_globals(rt);
        render_3dmap_to_layers(rt);
        break;
    case 6: /* Turn right (+90 deg CW) in cutscene */
        ai6_3dmap_action(&rt->map3d, 3);
        rt->map3d.cam_yaw = rt->map3d.target_yaw;
        rt->map3d.moving = 0;
        sync_3dmap_globals(rt);
        render_3dmap_to_layers(rt);
        break;
    case 7: /* Turn left (-90 deg CCW) in cutscene */
        ai6_3dmap_action(&rt->map3d, 2);
        rt->map3d.cam_yaw = rt->map3d.target_yaw;
        rt->map3d.moving = 0;
        sync_3dmap_globals(rt);
        render_3dmap_to_layers(rt);
        break;
    case 8: { /* SetDir(dir) */
        int dir = pop_i(v);
        ai6_3dmap_set_dir(&rt->map3d, dir);
        sync_3dmap_globals(rt);
        render_3dmap_to_layers(rt);
        break;
    }
    case 9: { /* AI6WIN.exe 0x403160: SetFloorHeight(arg / 10.0f) -> ONLY update g0[7], never clobber g0[3]/g0[23..25] */
        int h10 = pop_i(v);
        ai6_3dmap_set_floor_y(&rt->map3d, (float)h10 / 10.0f);
        ai6_val_free(&v->globals[0][7]);
        v->globals[0][7] = ai6_val_int(h10);
        if (v->global_count[0] < 8u) v->global_count[0] = 8u;
        if (rt->map3d_visible) render_3dmap_to_layers(rt);
        break;
    }
    case 10: { /* Teleport(tx, tz, dir) & query current tile event ID (AI6WIN.exe 0x4032d6 writes g0[3] too) */
        int tx = pop_i(v);
        int tz = pop_i(v);
        int dir = pop_i(v);
        ai6_3dmap_set_pos(&rt->map3d, tx, tz, dir);
        sync_3dmap_globals(rt);
        ai6_val_free(&v->globals[0][3]);
        v->globals[0][3] = ai6_val_int(rt->map3d.dir);
        render_3dmap_to_layers(rt);
        int ev = ai6_3dmap_query_tile_event(&rt->map3d);
        ai6_vm_push_int(v, ev);
        break;
    }
    case 11: { /* Set tile blocked / door state: top->bottom: x, z, blocked (1=locked, 0=unlocked) */
        int x = pop_i(v), z = pop_i(v), val = pop_i(v);
        ai6_3dmap_set_tile_walkable(&rt->map3d, x, z, val);
        break;
    }
    case 12: { /* AI6WIN.exe 0x447b1b -> 0x404110 -> 0x459f30: query walkable (1=walkable, 0=blocked) */
        int tx = pop_i(v);
        int tz = pop_i(v);
        ai6_vm_push_int(v, ai6_3dmap_can_walk(&rt->map3d, tx, tz) ? 1 : 0);
        break;
    }
    case 13: { /* Query current tile event ID (-1 if none) */
        int ev = ai6_3dmap_query_tile_event(&rt->map3d);
        ai6_vm_push_int(v, ev);
        break;
    }
    case 14: { /* AI6WIN.exe 0x404920: tilt camera pitch to arg degrees (ONLY update g0[10]) */
        int deg = pop_i(v);
        ai6_3dmap_set_pitch(&rt->map3d, (float)deg);
        ai6_val_free(&v->globals[0][10]);
        v->globals[0][10] = ai6_val_int((int32_t)lroundf(rt->map3d.cam_pitch * 100.0f));
        if (v->global_count[0] < 11u) v->global_count[0] = 11u;
        if (rt->map3d_visible) render_3dmap_to_layers(rt);
        break;
    }
    case 15: { /* AI6WIN.exe 0x4049d0: reset camera pitch to 0 degrees (ONLY update g0[10]) */
        ai6_3dmap_set_pitch(&rt->map3d, 0.0f);
        ai6_val_free(&v->globals[0][10]);
        v->globals[0][10] = ai6_val_int((int32_t)lroundf(rt->map3d.cam_pitch * 100.0f));
        if (v->global_count[0] < 11u) v->global_count[0] = 11u;
        if (rt->map3d_visible) render_3dmap_to_layers(rt);
        break;
    }
    case 16: { /* AI6WIN.exe 0x404a80: swap tex_0_<tod>[_a].rmt using g1[65] & arg (never hides minimap!) */
        int alt = pop_i(v);
        ai6_3dmap_set_tod_and_alt(&rt->map3d, get_3d_tod_mode(rt), (alt == 1) ? 1 : 0,
                                  &rt->layer_arc, rt_zip(rt));
        if (rt->map3d_visible) render_3dmap_to_layers(rt);
        break;
    }
    case 17: { /* Re-enable / render current 3D map into layer 0/1 (called when exiting 2D rooms) */
        if (rt->map3d.loaded) {
            ai6_3dmap_set_tod_and_alt(&rt->map3d, get_3d_tod_mode(rt), rt->map3d.alt_tex,
                                      &rt->layer_arc, rt_zip(rt));
        }
        render_3dmap_to_layers(rt);
        break;
    }
    case 18: /* AI6WIN.exe 0x447c5c: disable 3D scene display (2D BG mode) */
        rt->map3d_visible = 0;
        break;
    case 19: { (void)pop_i(v); break; }
    case 20: { (void)pop_i(v); break; }
    case 21: { /* AI6WIN.exe 0x4040e0: set camera pitch = arg / 100.0f degrees (ONLY update g0[10]) */
        int p100 = pop_i(v);
        ai6_3dmap_set_pitch(&rt->map3d, (float)p100 / 100.0f);
        ai6_val_free(&v->globals[0][10]);
        v->globals[0][10] = ai6_val_int((int32_t)lroundf(rt->map3d.cam_pitch * 100.0f));
        if (v->global_count[0] < 11u) v->global_count[0] = 11u;
        if (rt->map3d_visible) render_3dmap_to_layers(rt);
        break;
    }
    case 22: {
        if (strcasecmp(rt->map3d.map_name, "floor01.3dm") == 0) {
            if (v->bytes[0x320] == 1) ai6_3dmap_set_tile_walkable(&rt->map3d, 12, 25, 0);
            if (v->bytes[0x321] == 1) ai6_3dmap_set_tile_walkable(&rt->map3d, 2, 19, 0);
            if (v->bytes[0x322] == 1) ai6_3dmap_set_tile_walkable(&rt->map3d, 1, 17, 0);
        }
        break;
    }
    default: break;
    }
}

static void handle_exec_syscall_biniku(Ai6Runtime *rt, int sub) {
    Ai6Vm *v = rt->vm;
    switch (sub) {
    case 0: case 1: { /* CMesWait / read-message mark (DEFLIB 8/9: SC 31 sub 0/1(msg_id) -> 0=continue, 1=abort) */
        int msg_id = pop_i(v);
        if (msg_id >= 0 && msg_id < AI6_ONEMES_BITS) {
            rt->onemes[msg_id >> 3] |= (uint8_t)(1u << (msg_id & 7));
        }
        ai6_vm_push_int(v, 0);
        break;
    }
    case 2: { /* Screen shake / scroll offset (AI6WIN.exe 0x444860: a==0 pops 2, a==1 pops 3, else pops 1) */
        int a = pop_i(v);
        if (a == 0) {
            int b = pop_i(v);
            rt->shake_x = b;
            rt->shake_y = 0;
            rt->shake_frames = b ? 8 : 0;
        } else if (a == 1) {
            int b = pop_i(v);
            int c = pop_i(v);
            rt->shake_x = c;
            rt->shake_y = b;
            rt->shake_frames = (b || c) ? 12 : 0;
        }
        break;
    }
    case 3: /* Exit confirmation */
        if (!is_overlay_mode(rt->mode)) rt->prev_mode = rt->mode;
        rt->ui_confirm_kind = 0;
        rt->ui_confirm_hover = 1;
        rt->mode = AI6_MODE_CONFIRM_EXIT;
        rt->frame_dirty = 1;
        break;
    case 4:
        rt->mode = AI6_MODE_QUIT;
        break;
    case 10: { /* CMesWnd command (subcmd on stack!) */
        int mcmd = pop_i(v);
        switch (mcmd) {
        case 0: /* Clear text buffer */
            rt->cur_text[0] = 0;
            rt->cur_text_len = 0;
            rt->text_reveal_chars = 0.0f;
            break;
        case 1: /* Hide / close message box */
            rt->msg_visible = 0;
            break;
        case 2: /* Show message box */
            rt->msg_visible = 1;
            break;
        case 3: { /* CMesWnd mcmd==3 pops 3 args (e.g. liblary.lib 0x1aca) */
            int a0 = pop_i(v), a1 = pop_i(v), a2 = pop_i(v);
            (void)a0; (void)a1; (void)a2;
            break;
        }
        case 4: case 5: case 6: { /* Box param / wait / alpha / color */
            int arg = pop_i(v);
            (void)arg;
            break;
        }
        default: break;
        }
        rt->frame_dirty = 1;
        break;
    }
    case 11: { /* CNormalSelect -> collect list 0 or active list, push chosen value */
        int lid = (v->current_list >= 0) ? v->lists[v->current_list].id : 0;
        collect_choices_from_list(rt, lid);
        if (rt->choice_count > 0) rt->mode = AI6_MODE_CHOICE;
        else ai6_vm_push_int(v, 0);
        break;
    }
    case 12: { /* Message box show/hide/clear */
        int op = pop_i(v);
        if (op == 0) rt->msg_visible = 1;
        else if (op == 1) rt->msg_visible = 0;
        else { rt->cur_text[0] = 0; rt->cur_text_len = 0; }
        rt->frame_dirty = 1;
        break;
    }
    case 13: { /* CScriptAnime (standing character portrait + .ax expression/blink overlay) */
        int acmd = pop_i(v);
        if (acmd == 8) { /* Load base character standing portrait .rmt (1 arg: filename in layer.arc) */
            char fn[128]; pop_s(v, fn, sizeof(fn));
            /* Stop/free any prior .ax, anim sheet, and old char_base before loading new portrait */
            ai6_ax_free(&rt->ax);
            rt->ax_is_char = 0;
            ai6_image_free(&rt->char_base);
            ai6_image_free(&rt->char_anim);
            rt->char_base_name[0] = 0;
            rt->char_anim_name[0] = 0;
            rt->char_ax_name[0] = 0;
            rt->char_expr_valid = 0;
            rt->char_blink_valid = 0;
            rt->char_expr_bank = -1;
            rt->char_expr_cell = -1;
            rt->char_dirty = 1;

            char load_fn[128];
            snprintf(load_fn, sizeof(load_fn), "%.127s", fn);
            if (rt->is_biniku && v) {
                char mapped[64];
                if (biniku_remap_dresser_stem(v, fn, mapped, sizeof(mapped))) {
                    snprintf(load_fn, sizeof(load_fn), "%.120s.rmt", mapped);
                }
            }
            Ai6Image dec;
            const char *loaded_name = load_fn;
            int ok = (load_rmt_decoded(rt, load_fn, &dec) == 0);
            if (!ok && strcasecmp(load_fn, fn) != 0) {
                loaded_name = fn;
                ok = (load_rmt_decoded(rt, fn, &dec) == 0);
            }
            if (ok) {
                ai6_image_free(&rt->char_base);
                rt->char_base = dec;
                snprintf(rt->char_base_name, sizeof(rt->char_base_name), "%.127s", loaded_name);
                rt->char_dirty = 1;
                rt->frame_dirty = 1;
            } else {
                /* Fallback for non-portrait .ax callers passing an .ax file to acmd 8 */
                uint8_t *raw = NULL; size_t sz = 0;
                if (ai6_runtime_read_data(rt, fn, &raw, &sz) == 0) {
                    ai6_ax_load(&rt->ax, fn, raw, sz);
                    free(raw);
                }
            }
        } else if (acmd == 0) { /* Reset animation/expression sheet (keep char_base loaded by acmd 8) */
            ai6_ax_free(&rt->ax);
            rt->ax_is_char = 0;
            ai6_image_free(&rt->char_anim);
            rt->char_anim_name[0] = 0;
            rt->char_ax_name[0] = 0;
            rt->char_expr_valid = 0;
            rt->char_blink_valid = 0;
            rt->char_expr_bank = -1;
            rt->char_expr_cell = -1;
            rt->char_dirty = 1;
        } else if (acmd == 5) { /* Setup .ax + anim .rmt + initial (bank, cell): top->bot: ax, anim_rmt, bank, cell */
            char ax_fn[128], anim_rmt[128];
            pop_s(v, ax_fn, sizeof(ax_fn));
            pop_s(v, anim_rmt, sizeof(anim_rmt));
            int bank = pop_i(v);
            int cell = pop_i(v);
            /* Always clear previous .ax/anim state BEFORE loading new sheet */
            ai6_ax_free(&rt->ax);
            rt->ax_is_char = 0;
            ai6_image_free(&rt->char_anim);
            rt->char_anim_name[0] = 0;
            rt->char_ax_name[0] = 0;
            rt->char_expr_valid = 0;
            rt->char_blink_valid = 0;
            rt->char_expr_bank = -1;
            rt->char_expr_cell = -1;
            rt->char_dirty = 1;

            char load_ax[128], load_anim[128];
            snprintf(load_ax, sizeof(load_ax), "%.127s", ax_fn);
            snprintf(load_anim, sizeof(load_anim), "%.127s", anim_rmt);
            int skip_anim = 0;
            if (rt->is_biniku && v) {
                char mapped[64];
                int remapped = 0;
                if (ax_fn[0] && biniku_remap_dresser_stem(v, ax_fn, mapped, sizeof(mapped))) {
                    remapped = 1;
                } else if (anim_rmt[0]) {
                    size_t alen = strlen(anim_rmt);
                    if (alen > 6 && strcasecmp(anim_rmt + alen - 6, "an.rmt") == 0) {
                        char tmp_fn[128];
                        size_t slen = alen - 6;
                        if (slen > sizeof(tmp_fn) - 5) slen = sizeof(tmp_fn) - 5;
                        memcpy(tmp_fn, anim_rmt, slen);
                        memcpy(tmp_fn + slen, ".rmt", 5);
                        if (biniku_remap_dresser_stem(v, tmp_fn, mapped, sizeof(mapped))) {
                            remapped = 1;
                        }
                    }
                }
                if (remapped) {
                    if (biniku_is_no_anim_stem(mapped)) {
                        skip_anim = 1;
                    } else {
                        if (ax_fn[0]) snprintf(load_ax, sizeof(load_ax), "%.120s.ax", mapped);
                        if (anim_rmt[0]) snprintf(load_anim, sizeof(load_anim), "%.118san.rmt", mapped);
                    }
                }
            }
            if (!skip_anim) {
                if (load_anim[0]) {
                    Ai6Image dec;
                    if (load_rmt_decoded(rt, load_anim, &dec) == 0) {
                        rt->char_anim = dec;
                        snprintf(rt->char_anim_name, sizeof(rt->char_anim_name), "%.127s", load_anim);
                    }
                }
                if (load_ax[0]) {
                    uint8_t *raw = NULL; size_t sz = 0;
                    if (ai6_runtime_read_data(rt, load_ax, &raw, &sz) == 0) {
                        if (ai6_ax_load(&rt->ax, load_ax, raw, sz) == 0) {
                            rt->ax_is_char = 1;
                            snprintf(rt->char_ax_name, sizeof(rt->char_ax_name), "%.127s", load_ax);
                            char_select_expr(rt, bank, cell);
                        }
                        free(raw);
                    }
                }
            } else {
                rt->frame_dirty = 1;
            }
        } else if (acmd == 6 || acmd == 7) { /* Expression change: top->bot: bank, cell */
            int bank = pop_i(v);
            int cell = pop_i(v);
            char_select_expr(rt, bank, cell);
        } else if (acmd == 1) { /* Show character immediately (e.g., while faded out / save restore) */
            rt->char_visible = 1;
            rt->char_dirty = 1;
            rt->frame_dirty = 1;
        } else if (acmd == 2) { /* Hide character immediately */
            rt->char_visible = 0;
            rt->char_expr_valid = 0;
            rt->char_blink_valid = 0;
            rt->char_expr_bank = -1;
            rt->char_expr_cell = -1;
            rt->ax_is_char = 0;
            ai6_ax_free(&rt->ax);
            ai6_image_free(&rt->char_anim);
            rt->char_anim_name[0] = 0;
            rt->char_ax_name[0] = 0;
            rt->char_dirty = 1;
            rt->frame_dirty = 1;
        } else if (acmd == 3) { /* Show character with smooth crossfade */
            rt->char_visible = 1;
            rt->char_dirty = 1;
            start_char_transition(rt, 0.22f);
        } else if (acmd == 4) { /* Hide character with smooth crossfade */
            rt->char_visible = 0;
            rt->char_expr_valid = 0;
            rt->char_blink_valid = 0;
            rt->char_expr_bank = -1;
            rt->char_expr_cell = -1;
            rt->ax_is_char = 0;
            ai6_ax_free(&rt->ax);
            ai6_image_free(&rt->char_anim);
            rt->char_anim_name[0] = 0;
            rt->char_ax_name[0] = 0;
            rt->char_dirty = 1;
            start_char_transition(rt, 0.22f);
        }
        break;
    }
    case 14: { /* CAreaSelect: wait for user click inside loaded areas[0] -> sets g0[21], g0[13] */
        rt->area_slot = 0;
        rt->area_hover = -1;
        rt->mode = AI6_MODE_AREA_SELECT;
        break;
    }
    case 15:
        handle_3dmap_cmd(rt);
        break;
    case 16: /* CLoadDialog from Title */
        rt->sl_is_save = 0;
        rt->sl_from_title = 1;
        rt->sl_cache_valid = 0;
        rt->prev_mode = AI6_MODE_RUNNING;
        rt->mode = AI6_MODE_SAVE_LOAD;
        break;
    case 17: /* Hide character + transition to new background (g1[54]==2) */
    case 20: { /* Show staged character + transition to new background (g1[54]==1) */
        int speed = pop_i(v);
        float dur = (speed > 0) ? (float)speed / 60.0f : 0.2f;
        if (dur > 1.5f) dur = 1.5f;
        if (sub == 17) {
            rt->char_visible = 0;
            ai6_ax_control(&rt->ax, 10, 0, 0);
        } else if (sub == 20 && rt->char_base.bgra) {
            rt->char_visible = 1;
            rt->char_dirty = 1;
        }
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        start_transition(rt, 0, dur);
        break;
    }
    case 21: { /* AI6WIN.exe 0x4456e0: pop subcmd; if subcmd==0 pop 1 more */
        int subcmd = pop_i(v);
        if (subcmd == 0) (void)pop_i(v);
        rt->frame_dirty = 1;
        break;
    }
    case 22: { /* AI6WIN.exe 0x445d70: pop 2 */
        (void)pop_i(v);
        (void)pop_i(v);
        rt->frame_dirty = 1;
        break;
    }
    case 23: { /* AI6WIN.exe 0x4461a0: special effect, pop 3 */
        (void)pop_i(v);
        (void)pop_i(v);
        (void)pop_i(v);
        rt->frame_dirty = 1;
        break;
    }
    case 24: { /* AI6WIN.exe 0x446da0: pop 1 (filename), push 1 (0 = not preloaded from raw cache) */
        Ai6Value arg;
        if (ai6_vm_pop(v, &arg) == 0) ai6_val_free(&arg);
        ai6_vm_push_int(v, 0);
        break;
    }
    case 25: { /* Floor move transition (move.rmt) */
        int arg = pop_i(v);
        (void)arg;
        start_transition(rt, 0, 0.25f);
        break;
    }
    case 26: { /* CDresser (Biniku-only; AI6WIN.exe 0x446390: pops 1, pushes 0) */
        int ch = pop_i(v);
        if (rt->is_biniku) {
            ai6_ui_enter_dresser(rt, ch);
        } else {
            rt->frame_dirty = 1;
        }
        break;
    }
    case 27: /* CDrChar (Biniku-only; AI6WIN.exe 0x4464a0: pops 0, pushes 1) */
        if (rt->is_biniku) {
            ai6_ui_enter_dresser_char(rt);
        } else {
            ai6_vm_push_int(v, 0);
        }
        break;
    case 28: /* CMovieView (base biniku) / Bookshelf room (biniku_gaiden heya.area + book_p.rmt) */
        rt->gallery_page = 0;
        rt->extra_ret_mode = 0;
        rt_remerge_global(rt);
        if (rt->is_biniku_gaiden) {
            if (rt->heya_area.count == 0) {
                load_area_file(rt, &rt->heya_area, "heya.area");
            }
            ai6_image_free(&rt->heya_parts);
            ai6_runtime_load_image(rt, "book_p.rmt", &rt->heya_parts);
            rt->heya_hover = -1;
            rt->msg_visible = 0;
            rt->char_visible = 0;
        }
        rt->mode = AI6_MODE_MOVIE_VIEW;
        rt->frame_dirty = 1;
        break;
    case 29: /* Credits (staff2.rmt + ev*_end.rmt) */
        rt->credits_scroll = 0.0f;
        rt->credits_img_idx = 0;
        rt->extra_ret_mode = 0;
        rt->mode = AI6_MODE_CREDITS;
        break;
    case 30: /* CCGMode */
        rt->gallery_page = 0;
        rt->gallery_view_group = -1;
        rt->gallery_view_var = 0;
        rt->gallery_scroll_y = 0.0f;
        rt->cg_thumbs_page = -1;
        rt->extra_ret_mode = 0;
        ai6_image_free(&rt->gallery_img);
        ai6_image_free(&rt->cg_parts);
        ai6_image_free(&rt->cg_thumbs);
        rt_remerge_global(rt);
        if (rt->is_biniku) {
            if (rt->cg_area.count == 0) {
                load_area_file(rt, &rt->cg_area, "cgmode.area");
            }
            if (ai6_runtime_load_image(rt, "cgmode_p.rmt", &rt->cg_parts) == 0 && rt->cg_parts.bgra) {
                ai6_runtime_load_rmt_to_layer(rt, 0, "omake.rmt");
            }
        } else if (rt->is_biniku_gaiden) {
            if (rt->cg_area_gaiden[0].count == 0) load_area_file(rt, &rt->cg_area_gaiden[0], "cgmode_00.area");
            if (rt->cg_area_gaiden[1].count == 0) load_area_file(rt, &rt->cg_area_gaiden[1], "cgmode_01.area");
            ai6_runtime_load_image(rt, "cgmode_p.rmt", &rt->cg_parts);
            rt->msg_visible = 0;
            rt->char_visible = 0;
        }
        rt->mode = AI6_MODE_CG_GALLERY;
        rt->frame_dirty = 1;
        break;
    case 31: /* CBGMMode */
        rt->gallery_page = 0;
        rt->extra_ret_mode = 0;
        rt->mode = AI6_MODE_BGM_MODE;
        rt->frame_dirty = 1;
        break;
    case 32: { /* CTitle(page_mode, extra_flag) -> pushes selected button id (or -1 on cancel when arg0!=0) */
        int arg0 = pop_i(v);
        int arg1 = pop_i(v);
        rt->title_arg0 = arg0;
        rt->title_has_extra = (arg1 != 0) ? 1 : 0;
        /* arg0==0: main title (title_00 + title_p1 left), arg0==1: extra (title_00 + title_p1 right),
         * arg0==2: bangai menu (title_01 + title_p2) — biniku_gaiden uses title_p.rmt + title_00/01/02.area */
        rt->title_page = (arg0 == 2) ? 1 : 0;
        rt->title_hover = -1;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        if (rt->is_biniku_gaiden && !rt->title_btn_gaiden.bgra) {
            ai6_runtime_load_image(rt, "title_p.rmt", &rt->title_btn_gaiden);
        }
        /* AI6-P1-1: main.mes loads title1.rmt into layers[2] when returning from CG Gallery (omake.rmt);
         * blit layers[2] onto layers[0..1] if layers[2] is a full-screen background. */
        if (rt->layer_loaded[2] && rt->layers[2].bgra && rt->layers[0].bgra &&
            rt->layers[2].w >= rt->screen_w && rt->layers[2].h >= rt->screen_h) {
            ai6_image_blit(&rt->layers[0], 0, 0, &rt->layers[2], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
            if (rt->layers[1].bgra) {
                ai6_image_blit(&rt->layers[1], 0, 0, &rt->layers[2], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
            }
            rt->map3d_visible = 0;
        }
        rt->mode = AI6_MODE_TITLE;
        rt->frame_dirty = 1;
        break;
    }
    case 33: { /* CScMode(page) -> pushes (page << 8) | slot, or -1 on exit */
        int arg = pop_i(v);
        int max_pages = rt->is_biniku_gaiden ? 2 : 7;
        rt->gallery_page = (arg >= 0 && arg < max_pages) ? arg : 0;
        rt->sc_thumbs_page = -1;
        rt->sc_hover = -1;
        rt->extra_ret_mode = 0;
        rt->msg_visible = 0;
        rt->char_visible = 0;
        ai6_image_free(&rt->sc_parts);
        ai6_image_free(&rt->sc_thumbs);
        rt_remerge_global(rt);
        if (rt->is_biniku) {
            if (rt->sc_area[0].count == 0) load_area_file(rt, &rt->sc_area[0], "scmode_00.area");
            if (rt->sc_area[1].count == 0) load_area_file(rt, &rt->sc_area[1], "scmode_01.area");
            if (ai6_runtime_load_image(rt, "scmode_p.rmt", &rt->sc_parts) == 0 && rt->sc_parts.bgra) {
                ai6_runtime_load_rmt_to_layer(rt, 0, "omake.rmt");
            }
        } else if (rt->is_biniku_gaiden) {
            if (rt->sc_area[0].count == 0) load_area_file(rt, &rt->sc_area[0], "scmode_00.area");
            if (rt->sc_area[1].count == 0) load_area_file(rt, &rt->sc_area[1], "scmode_01.area");
            ai6_runtime_load_image(rt, "scmode_p.rmt", &rt->sc_parts);
        }
        rt->mode = AI6_MODE_SCENE_MODE;
        rt->frame_dirty = 1;
        break;
    }
    case 35: { /* Dialog07 (NG unlock/confirm check) -> pushes 1 int (0=proceed) */
        ai6_vm_push_int(v, 0);
        break;
    }
    case 36: /* CNGMode */
        rt->gallery_page = 0;
        rt->ng_view_idx = -1;
        rt->ng_view_layer = 0;
        rt->extra_ret_mode = 0;
        ai6_image_free(&rt->gallery_img);
        ai6_image_free(&rt->ng_thumbs);
        if (rt->is_biniku) {
            rt_remerge_global(rt);
            ai6_runtime_load_image(rt, "ng_thumbs.rmt", &rt->ng_thumbs);
        }
        rt->mode = AI6_MODE_NG_GALLERY;
        break;
    case 37: { /* BG/Event .ax Animation (AI6WIN.exe 0x4437c0) */
        int cmd = pop_i(v);
        if (cmd == 0) {
            char stem[128];
            pop_s(v, stem, sizeof(stem));
            if (stem[0]) {
                size_t slen = strlen(stem);
                if (slen > 4 && (strcasecmp(stem + slen - 4, ".rmt") == 0 ||
                                 strcasecmp(stem + slen - 4, ".ax") == 0)) {
                    stem[slen - 4] = 0;
                }
                char anim_fn[140], ax_fn[140];
                snprintf(anim_fn, sizeof(anim_fn), "%.120san.rmt", stem);
                snprintf(ax_fn, sizeof(ax_fn), "%.120s.ax", stem);
                ai6_runtime_load_rmt_to_layer(rt, 5, anim_fn);
                uint8_t *raw = NULL; size_t sz = 0;
                if (ai6_runtime_read_data(rt, ax_fn, &raw, &sz) == 0) {
                    rt->ax_is_char = 0;
                    if (ai6_ax_load(&rt->ax, ax_fn, raw, sz) == 0) {
                        ai6_ax_control(&rt->ax, 1, 0, 0);
                    }
                    free(raw);
                }
            }
        } else if (cmd == 1) {
            if (!rt->ax_is_char) ai6_ax_free(&rt->ax);
        } else if (cmd == 2) {
            (void)pop_i(v);
        }
        break;
    }
    case 38: { /* COption first-boot notice button (AI6WIN.exe 0x443910: etc.rmt + etc_p.rmt + option.area) */
        if (rt->option_area.count == 0) {
            load_area_file(rt, &rt->option_area, "option.area");
        }
        ai6_image_free(&rt->option_parts);
        ai6_runtime_load_image(rt, "etc_p.rmt", &rt->option_parts);
        rt->msg_visible = 0;
        rt->char_visible = 0;
        rt->mode = AI6_MODE_OPTION;
        rt->frame_dirty = 1;
        break;
    }
    case 39: /* Startup check (AI6WIN.exe 0x4439e0): pops 0, unconditionally pushes 1 */
        ai6_vm_push_int(v, 1);
        break;
    default:
        break;
    }
}

/* ---- Profile-Specific SC 31 Dispatchers ---- */

static void pop_discard(Ai6Vm *v, int n) {
    for (int i = 0; i < n; i++) {
        Ai6Value tmp;
        if (ai6_vm_pop(v, &tmp) == 0) ai6_val_free(&tmp);
    }
}

static void handle_exec_common_basic(Ai6Runtime *rt, int sub) {
    Ai6Vm *v = rt->vm;
    switch (sub) {
    case 0: case 1: {
        int msg_id = pop_i(v);
        if (msg_id >= 0 && msg_id < AI6_ONEMES_BITS) {
            rt->onemes[msg_id >> 3] |= (uint8_t)(1u << (msg_id & 7));
        }
        ai6_vm_push_int(v, 0);
        break;
    }
    case 2: {
        int a = pop_i(v);
        if (a == 0) {
            int b = pop_i(v);
            rt->shake_x = b; rt->shake_y = 0; rt->shake_frames = b ? 8 : 0;
        } else if (a == 1) {
            int b = pop_i(v), c = pop_i(v);
            rt->shake_x = c; rt->shake_y = b; rt->shake_frames = (b || c) ? 12 : 0;
        }
        break;
    }
    case 3:
        if (!is_overlay_mode(rt->mode)) rt->prev_mode = rt->mode;
        rt->ui_confirm_kind = 0;
        rt->ui_confirm_hover = 1;
        rt->mode = AI6_MODE_CONFIRM_EXIT;
        rt->frame_dirty = 1;
        break;
    case 4:
        rt->mode = AI6_MODE_QUIT;
        break;
    case 10: {
        int mcmd = pop_i(v);
        switch (mcmd) {
        case 0: rt->cur_text[0] = 0; rt->cur_text_len = 0; rt->text_reveal_chars = 0.0f; break;
        case 1: rt->msg_visible = 0; break;
        case 2: rt->msg_visible = 1; break;
        case 3: pop_discard(v, 3); break;
        case 4: case 5: case 6: pop_discard(v, 1); break;
        default: break;
        }
        rt->frame_dirty = 1;
        break;
    }
    case 11: {
        int lid = (v->current_list >= 0) ? v->lists[v->current_list].id : 0;
        collect_choices_from_list(rt, lid);
        if (rt->choice_count > 0) rt->mode = AI6_MODE_CHOICE;
        else ai6_vm_push_int(v, 0);
        break;
    }
    case 12: {
        int op = pop_i(v);
        if (op == 0) rt->msg_visible = 1;
        else if (op == 1) rt->msg_visible = 0;
        else { rt->cur_text[0] = 0; rt->cur_text_len = 0; }
        rt->frame_dirty = 1;
        break;
    }
    default:
        break;
    }
}

/* 1. AI6_PROFILE_KAWA2 (kawarazakike2: 30 SC 31 sub-commands) */
static void handle_exec_syscall_kawa2(Ai6Runtime *rt, int sub) {
    Ai6Vm *v = rt->vm;
    switch (sub) {
    case 0: case 1: case 2: case 3: case 4:
        handle_exec_common_basic(rt, sub);
        break;
    case 10: { /* CMesWnd (cmd 0..4; cmd 4 pops 2) */
        int mcmd = pop_i(v);
        if (mcmd == 0) { rt->cur_text[0] = 0; rt->cur_text_len = 0; rt->text_reveal_chars = 0.0f; }
        else if (mcmd == 1) rt->msg_visible = 0;
        else if (mcmd == 2) rt->msg_visible = 1;
        else if (mcmd == 4) pop_discard(v, 2);
        rt->frame_dirty = 1;
        break;
    }
    case 11: { /* CMamDataCtrl */
        int cmd = pop_i(v);
        if (cmd == 1) {
            int expr = pop_i(v);
            int lid  = resolve_layer_id(rt, pop_i(v));
            if (rt->ax.data && !rt->ax_is_char && expr >= 0 &&
                lid >= 0 && lid < AI6_MAX_LAYERS &&
                rt->layers[5].bgra && rt->layers[lid].bgra) {
                Ai6AxLayerCtx lctx = { rt, lid };
                ai6_ax_first_frame(&rt->ax, 0u, (unsigned)expr, ax_draw_layer_cb, &lctx);
                rt->frame_dirty = 1;
            }
        } else if (cmd == 0 || cmd == 2 || cmd == 5) {
            pop_discard(v, 1);
        }
        break;
    }
    case 12: { /* CTitle: top_bg.rmt + top.rmt -> pushes 0..4 */
        if (!rt->kawa2_top_bg.bgra) ai6_runtime_load_image(rt, "top_bg.rmt", &rt->kawa2_top_bg);
        if (!rt->kawa2_top_parts.bgra) ai6_runtime_load_image(rt, "top.rmt", &rt->kawa2_top_parts);
        rt->kawa2_title_mode = 0;
        rt->title_subpage = 0;
        rt->title_hover = 0;
        rt->title_is_omake = 0;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        rt->mode = AI6_MODE_TITLE;
        rt->frame_dirty = 1;
        break;
    }
    case 13: { /* CMesFadeSprite */
        int cmd = pop_i(v);
        if (cmd == 0 || cmd == 1) rt->msg_visible = 0;
        else if (cmd == 2) rt->msg_visible = 1;
        else if (cmd == 3) pop_discard(v, 3);
        else if (cmd == 4) pop_discard(v, 1);
        rt->frame_dirty = 1;
        break;
    }
    case 14: { /* CNormalSelect */
        int lid = (v->current_list >= 0) ? v->lists[v->current_list].id : 0;
        collect_choices_from_list(rt, lid);
        if (rt->choice_count > 0) rt->mode = AI6_MODE_CHOICE;
        else ai6_vm_push_int(v, 0);
        break;
    }
    case 15: /* Scroll/pan transition */
        pop_discard(v, 4);
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        start_transition(rt, 0, 0.2f);
        break;
    case 16: /* Wipe transition */
        pop_discard(v, 3);
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        start_transition(rt, 0, 0.2f);
        break;
    case 17:
        rt->frame_dirty = 1;
        break;
    case 18: { /* NVL fullscreen message wait/control */
        int cmd = pop_i(v);
        if (cmd == 1) {
            int msg_id = pop_i(v);
            if (msg_id >= 0 && msg_id < AI6_ONEMES_BITS) {
                rt->onemes[msg_id >> 3] |= (uint8_t)(1u << (msg_id & 7));
            }
            ai6_vm_push_int(v, 0);
        }
        break;
    }
    case 20: /* Credits */
        rt->credits_scroll = 0.0f;
        rt->credits_img_idx = 0;
        rt->extra_ret_mode = 1;
        rt->extra_ret_val = 0;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        rt->mode = AI6_MODE_CREDITS;
        rt->frame_dirty = 1;
        break;
    case 21: /* CNaviWindow */
        pop_discard(v, 1);
        break;
    case 22: /* pop 0 */
        break;
    case 23: { /* CNaviMap: pop 4 total when mode==1 else pop 3 total */
        int mode = pop_i(v);
        pop_discard(v, (mode == 1) ? 3 : 2);
        break;
    }
    case 24: /* elf logo */
        break;
    case 25: { /* Kawa2 Music Gallery (sp_bgm.rmt + sp_bgm_p.rmt + music.area) */
        rt_remerge_global(rt);
        if (rt->k2_music_area.count == 0) load_area_file(rt, &rt->k2_music_area, "music.area");
        ai6_image_free(&rt->k2_music_bg);
        ai6_image_free(&rt->k2_music_parts);
        ai6_runtime_load_image(rt, "sp_bgm.rmt", &rt->k2_music_bg);
        ai6_runtime_load_image(rt, "sp_bgm_p.rmt", &rt->k2_music_parts);
        rt->k2_music_hover = 0;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        rt->extra_ret_mode = 1;
        rt->extra_ret_val = 0;
        rt->mode = AI6_MODE_BGM_MODE;
        rt->frame_dirty = 1;
        break;
    }
    case 26: { /* Kawa2 Nawatuna (nawatuna.rmt + nawatuna_p.rmt + nawatuna.area) */
        rt_remerge_global(rt);
        if (rt->k2_nawa_area.count == 0) load_area_file(rt, &rt->k2_nawa_area, "nawatuna.area");
        ai6_image_free(&rt->k2_nawa_bg);
        ai6_image_free(&rt->k2_nawa_parts);
        ai6_runtime_load_image(rt, "nawatuna.rmt", &rt->k2_nawa_bg);
        ai6_runtime_load_image(rt, "nawatuna_p.rmt", &rt->k2_nawa_parts);
        rt->k2_nawa_hover = -1;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        rt->extra_ret_mode = 1;
        rt->extra_ret_val = 0;
        rt->mode = AI6_MODE_KAWA2_NAWATUNA;
        rt->frame_dirty = 1;
        break;
    }
    case 27: { /* Kawa2 Scene Replay (sp_ev_bg05.rmt + sp_ev_{a,e,g,f,i}.rmt + scmode07/09/11.area) */
        rt_remerge_global(rt);
        if (rt->k2_sc_area[0].count == 0) load_area_file(rt, &rt->k2_sc_area[0], "scmode07.area");
        if (rt->k2_sc_area[1].count == 0) load_area_file(rt, &rt->k2_sc_area[1], "scmode09.area");
        if (rt->k2_sc_area[2].count == 0) load_area_file(rt, &rt->k2_sc_area[2], "scmode11.area");
        ai6_image_free(&rt->k2_sc_bg);
        ai6_image_free(&rt->k2_sc_thumbs);
        ai6_runtime_load_image(rt, "sp_ev_bg05.rmt", &rt->k2_sc_bg);
        if (!rt->k2_cg_parts.bgra) ai6_runtime_load_image(rt, "sp_cg_p.rmt", &rt->k2_cg_parts);
        int tab = (v && v->bytes[1] < 5) ? (int)v->bytes[1] : 0;
        rt->k2_sc_tab = tab;
        rt->k2_sc_loaded_tab = -1;
        rt->sc_hover = 0;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        rt->extra_ret_mode = 1;
        rt->extra_ret_val = 0;
        rt->mode = AI6_MODE_SCENE_MODE;
        rt->frame_dirty = 1;
        break;
    }
    case 28: { /* Kawa2 CG Gallery (bmptbl.dat + cglist.dat + sp_cg_p.rmt + sp_cg_bg14/05.rmt) */
        rt_remerge_global(rt);
        if (!rt->k2_bmptbl) {
            ai6_runtime_read_data(rt, "bmptbl.dat", &rt->k2_bmptbl, &rt->k2_bmptbl_sz);
        }
        if (!rt->k2_cglist) {
            ai6_runtime_read_data(rt, "cglist.dat", &rt->k2_cglist, &rt->k2_cglist_sz);
        }
        if (rt->k2_cg_area.count == 0) load_area_file(rt, &rt->k2_cg_area, "cgmode.area");
        if (rt->k2_cg_view_area.count == 0) load_area_file(rt, &rt->k2_cg_view_area, "cgview.area");
        ai6_image_free(&rt->gallery_img);
        ai6_image_free(&rt->k2_cg_bg);
        ai6_image_free(&rt->k2_cg_parts);
        ai6_image_free(&rt->k2_cg_thumbs);
        if (ai6_runtime_load_image(rt, "sp_cg_bg14.rmt", &rt->k2_cg_bg) != 0) {
            ai6_runtime_load_image(rt, "sp_cg_bg05.rmt", &rt->k2_cg_bg);
        }
        ai6_runtime_load_image(rt, "sp_cg_p.rmt", &rt->k2_cg_parts);
        rt->k2_cg_tab = 0;
        rt->k2_cg_page = 0;
        rt->k2_cg_loaded_tab = -1;
        rt->k2_cg_loaded_page = -1;
        rt->k2_cg_hover = 0;
        rt->gallery_view_group = -1;
        rt->gallery_view_var = 0;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        rt->extra_ret_mode = 1;
        rt->extra_ret_val = 0;
        rt->mode = AI6_MODE_CG_GALLERY;
        rt->frame_dirty = 1;
        break;
    }
    case 29: /* CFlagDlg */
        ai6_vm_push_int(v, 0);
        break;
    case 30: /* CDialog2 */
        ai6_vm_push_int(v, 1);
        break;
    case 60: { /* CAreaSelect / 52_* sprite helper */
        Ai6Value a0;
        if (ai6_vm_pop(v, &a0) == 0) {
            if (a0.str && a0.str[0]) {
                snprintf(rt->area_names[0], sizeof(rt->area_names[0]), "%.63s", a0.str);
                load_area_file(rt, &rt->areas[0], a0.str);
                rt->area_slot = 0;
                rt->area_hover = -1;
                rt->mode = AI6_MODE_AREA_SELECT;
            } else if (!a0.str && a0.number == 0) {
                char fn[128];
                pop_s(v, fn, sizeof(fn));
                pop_discard(v, 3);
                size_t fl = strlen(fn);
                if (fl >= 5 && strcasecmp(fn + fl - 5, ".area") == 0) {
                    snprintf(rt->area_names[0], sizeof(rt->area_names[0]), "%.63s", fn);
                    load_area_file(rt, &rt->areas[0], fn);
                    rt->area_slot = 0;
                    rt->area_hover = -1;
                    rt->mode = AI6_MODE_AREA_SELECT;
                }
            }
            ai6_val_free(&a0);
        }
        break;
    }
    case 66: { /* CAreaSelectEx(area_filename) */
        char fn[128];
        pop_s(v, fn, sizeof(fn));
        if (fn[0]) {
            snprintf(rt->area_names[0], sizeof(rt->area_names[0]), "%.63s", fn);
            load_area_file(rt, &rt->areas[0], fn);
        }
        rt->area_slot = 0;
        rt->area_hover = -1;
        rt->mode = AI6_MODE_AREA_SELECT;
        break;
    }
    case 62: { /* 52_open.mes title & fade helper */
        int cmd = pop_i(v);
        if (cmd == 0) {
            if (!rt->kawa2_52_bg.bgra) ai6_runtime_load_image(rt, "52_top_bg.rmt", &rt->kawa2_52_bg);
            if (!rt->kawa2_52_parts.bgra) ai6_runtime_load_image(rt, "52_top.rmt", &rt->kawa2_52_parts);
            rt->kawa2_title_mode = 52;
            rt->title_subpage = 0;
            rt->title_hover = 0;
            rt->title_is_omake = 0;
            rt->msg_visible = 0;
            rt->fade_visible = 0;
            rt->fade_alpha = 0.0f;
            rt->mode = AI6_MODE_TITLE;
            rt->frame_dirty = 1;
        } else if (cmd == 1) {
            pop_discard(v, 3);
        }
        break;
    }
    case 63: pop_discard(v, 1); break;
    case 64: { /* 54_open.mes title helper */
        int cmd = pop_i(v);
        if (cmd == 0) {
            if (!rt->kawa2_54_parts.bgra) ai6_runtime_load_image(rt, "54_title_p.rmt", &rt->kawa2_54_parts);
            if (!rt->layer_loaded[0] || !rt->layers[0].bgra) {
                ai6_runtime_load_rmt_to_layer(rt, 0, "54_title_a.rmt");
            }
            rt->kawa2_title_mode = 54;
            rt->title_subpage = 0;
            rt->title_hover = 0;
            rt->title_is_omake = 0;
            rt->msg_visible = 0;
            rt->fade_visible = 0;
            rt->fade_alpha = 0.0f;
            rt->mode = AI6_MODE_TITLE;
            rt->frame_dirty = 1;
        }
        break;
    }
    case 65: pop_discard(v, 3); break;
    case 67: pop_discard(v, 1); break;
    default: break;
    }
}

/* 2. Late AI6WIN games: DEBRIS, GATENKEI, MARO1, MARO2, MARO3 */
static void handle_exec_syscall_late(Ai6Runtime *rt, int sub) {
    Ai6Vm *v = rt->vm;
    switch (sub) {
    case 0: case 1: case 2: case 3: case 4:
    case 10: case 11: case 12:
        handle_exec_common_basic(rt, sub);
        break;
    case 13: { /* CScriptAnime + acmd 10 push 0 for GATENKEI/MARO1..3 */
        int acmd = pop_i(v);
        if (acmd == 10) {
            ai6_vm_push_int(v, 0);
        } else {
            /* Push acmd back and delegate to standard CScriptAnime logic */
            ai6_vm_push_int(v, acmd);
            handle_exec_syscall_biniku(rt, 13);
        }
        break;
    }
    case 14:
        rt->area_slot = 0;
        rt->area_hover = -1;
        rt->mode = AI6_MODE_AREA_SELECT;
        break;
    case 15: { /* DEBRIS C3DMap exact stack counts; no-op for GATENKEI/MARO1..3 */
        int cmd = pop_i(v);
        if (rt->profile == AI6_PROFILE_DEBRIS) {
            switch (cmd) {
            case 0: pop_discard(v, 2); break;
            case 1: pop_discard(v, 1); ai6_vm_push_int(v, 1); break;
            case 3: pop_discard(v, 5); break;
            case 8: case 9: case 19: case 22: case 23: case 24: case 25:
                pop_discard(v, 1); break;
            case 10: pop_discard(v, 6); break;
            case 11: pop_discard(v, 5); break;
            case 12: pop_discard(v, 4); ai6_vm_push_int(v, 1); break;
            case 13: ai6_vm_push_int(v, 1); break;
            default: break;
            }
        }
        break;
    }
    case 16: /* CLoadDialog from Title */
        rt->sl_is_save = 0;
        rt->sl_from_title = 1;
        rt->sl_cache_valid = 0;
        rt->prev_mode = AI6_MODE_RUNNING;
        rt->mode = AI6_MODE_SAVE_LOAD;
        break;
    case 17:
    case 20:
        handle_exec_syscall_biniku(rt, sub);
        break;
    case 18: { /* CTitle for DEBRIS / GATENKEI / MARO1..3 */
        rt->title_is_omake = 0;
        rt->title_hover = 0;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        if (rt->profile == AI6_PROFILE_DEBRIS) {
            int page = pop_i(v);
            rt_remerge_global(rt);
            rt->title_subpage = (page != 0) ? 1 : 0;
            if (rt->title_area[0].count == 0) load_area_file(rt, &rt->title_area[0], "title00.area");
            if (rt->title_area[1].count == 0) load_area_file(rt, &rt->title_area[1], "title01.area");
            if (!rt->title_btn_sheet.bgra) ai6_runtime_load_image(rt, "title_p.akb", &rt->title_btn_sheet);
            if (!rt->layer_loaded[0] || !rt->layers[0].bgra) {
                ai6_runtime_load_rmt_to_layer(rt, 0, "title.akb");
            }
        } else if (rt->profile == AI6_PROFILE_GATENKEI) {
            /* pop 0 */
            for (int i = 0; i < 4; i++) {
                if (!rt->gatenkei_title_bg[i].bgra) {
                    char fn[32];
                    snprintf(fn, sizeof(fn), "title%d.akb", i + 1);
                    ai6_runtime_load_image(rt, fn, &rt->gatenkei_title_bg[i]);
                }
            }
            if (!rt->gatenkei_title_icon.bgra) {
                ai6_runtime_load_image(rt, "title_icon.akb", &rt->gatenkei_title_icon);
            }
            rt->title_subpage = 0;
        } else if (rt->profile == AI6_PROFILE_MARO1 || rt->profile == AI6_PROFILE_MARO2) {
            int page = pop_i(v);
            rt->title_subpage = (page != 0) ? 1 : 0;
            if (rt->title_area[0].count == 0) load_area_file(rt, &rt->title_area[0], "title.area");
            if (!rt->title_btn_sheet.bgra) ai6_runtime_load_image(rt, "title_p.akb", &rt->title_btn_sheet);
            if (rt->layer_loaded[2] && rt->layers[2].bgra && rt->layers[0].bgra &&
                rt->layers[2].w >= rt->screen_w && rt->layers[2].h >= rt->screen_h) {
                ai6_image_blit(&rt->layers[0], 0, 0, &rt->layers[2], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
            }
        } else if (rt->profile == AI6_PROFILE_MARO3) {
            int page = pop_i(v);
            rt->title_subpage = (page != 0) ? 1 : 0;
            if (rt->title_area[0].count == 0) load_area_file(rt, &rt->title_area[0], "title.area");
            if (rt->title_area[1].count == 0) load_area_file(rt, &rt->title_area[1], "title01.area");
            if (!rt->title_btn_sheet.bgra) {
                if (ai6_runtime_load_image(rt, "title2_p.akb", &rt->title_btn_sheet) != 0) {
                    ai6_runtime_load_image(rt, "title_p.akb", &rt->title_btn_sheet);
                }
            }
            if (rt->layer_loaded[2] && rt->layers[2].bgra && rt->layers[0].bgra &&
                rt->layers[2].w >= rt->screen_w && rt->layers[2].h >= rt->screen_h) {
                ai6_image_blit(&rt->layers[0], 0, 0, &rt->layers[2], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
            }
        }
        rt->mode = AI6_MODE_TITLE;
        rt->frame_dirty = 1;
        break;
    }
    case 19: /* DEBRIS -> Config (0 push); GATENKEI -> Config (push 0 on exit) */
        if (rt->profile == AI6_PROFILE_DEBRIS) {
            rt->prev_mode = AI6_MODE_RUNNING;
            rt->extra_ret_mode = 0;
            rt->extra_ret_val = 0;
            rt->config_from_script = 1;
            rt->mode = AI6_MODE_CONFIG;
            rt->frame_dirty = 1;
        } else if (rt->profile == AI6_PROFILE_GATENKEI) {
            rt->prev_mode = AI6_MODE_RUNNING;
            rt->extra_ret_mode = 1;
            rt->extra_ret_val = 0;
            rt->config_from_script = 1;
            rt->mode = AI6_MODE_CONFIG;
            rt->frame_dirty = 1;
        }
        break;
    case 21: {
        int scmd = pop_i(v);
        if (scmd == 0) pop_discard(v, 1);
        break;
    }
    case 22: case 25: /* no-op (pop 0, push 0) */
        break;
    case 23: pop_discard(v, 3); break;
    case 24: pop_discard(v, 1); ai6_vm_push_int(v, 0); break;
    case 26: /* [CONFIG] Movie flag -> push 1 */
        ai6_vm_push_int(v, 1);
        break;
    case 27: /* voice/char ID -> pop 1, push 0 */
        pop_discard(v, 1);
        break;
    case 28: /* DEBRIS effect / GATENKEI closet unlock -> pop 1, push 0 */
        pop_discard(v, 1);
        if (rt->profile == AI6_PROFILE_GATENKEI) v->bytes[3006] = 1;
        break;
    case 29: { /* CG unlock: pop 1 str, push 0, NEVER enter AI6_MODE_CREDITS! */
        if (rt->profile == AI6_PROFILE_DEBRIS) {
            char s[128];
            pop_s(v, s, sizeof(s));
            int fl = ai6_debris_lookup_cg_flag(s);
            if (fl >= 0 && fl < AI6_VM_BYTES_CAP) {
                v->bytes[fl] = 1;
                if ((unsigned)fl >= v->byte_count) v->byte_count = (unsigned)fl + 1u;
                v->bytes[3002] = 1;
                v->bytes[3100] = 1;
                if (v->byte_count <= 3100u) v->byte_count = 3101u;
            }
        } else if (rt->profile == AI6_PROFILE_GATENKEI) {
            char s[128];
            pop_s(v, s, sizeof(s));
            int fl = ai6_gatenkei_lookup_cg_flag(s);
            if (fl >= 0 && fl < AI6_VM_BYTES_CAP) {
                v->bytes[fl] = 1;
                if ((unsigned)fl >= v->byte_count) v->byte_count = (unsigned)fl + 1u;
            }
            v->bytes[3002] = 1;
        } else {
            pop_discard(v, 1);
            v->bytes[3002] = 1;
        }
        break;
    }
    case 30: { /* Movie unlock: MARO2/MARO3 pop 2, DEBRIS/GATENKEI/MARO1 pop 1 */
        if (rt->profile == AI6_PROFILE_DEBRIS) {
            char s[128];
            pop_s(v, s, sizeof(s));
            int fl = ai6_debris_lookup_mov_flag(s);
            if (fl >= 0 && fl < AI6_VM_BYTES_CAP) {
                v->bytes[fl] = 1;
                if ((unsigned)fl >= v->byte_count) v->byte_count = (unsigned)fl + 1u;
                v->bytes[3002] = 1;
                v->bytes[3103] = 1;
                if (v->byte_count <= 3103u) v->byte_count = 3104u;
            }
        } else if (rt->profile == AI6_PROFILE_MARO2 || rt->profile == AI6_PROFILE_MARO3) {
            pop_discard(v, 2);
            v->bytes[3007] = 1;
        } else {
            pop_discard(v, 1);
            v->bytes[3007] = 1;
        }
        break;
    }
    case 31: {
        if (rt->profile == AI6_PROFILE_DEBRIS) {
            int init_page = pop_i(v);
            rt_remerge_global(rt);
            if (rt->debris_sc_area.count == 0) {
                load_area_file(rt, &rt->debris_sc_area, "scmode.area");
            }
            ai6_image_free(&rt->debris_sc_parts);
            ai6_runtime_load_image(rt, "scenemode_p.akb", &rt->debris_sc_parts);
            if (!rt->layer_loaded[0] || !rt->layers[0].bgra) {
                ai6_runtime_load_rmt_to_layer(rt, 0, "scenemode.akb");
            }
            for (int i = 0; i < 13; i++) ai6_image_free(&rt->debris_sc_thumbs[i]);
            rt->debris_sc_thumb_page = -1;
            rt->gallery_page = (init_page >= 0 && init_page < 8) ? init_page : 0;
            rt->sc_hover = -1;
            rt->debris_sc_anim_idx = -1;
            rt->debris_sc_anim_frame = 0;
            rt->debris_sc_anim_timer = 0.0f;
            rt->msg_visible = 0;
            rt->fade_visible = 0;
            rt->fade_alpha = 0.0f;
            rt->extra_ret_mode = 1;
            rt->extra_ret_val = -1;
            rt->mode = AI6_MODE_SCENE_MODE;
            rt->frame_dirty = 1;
        } else if (rt->profile == AI6_PROFILE_MARO2 || rt->profile == AI6_PROFILE_MARO3) {
            char s[128]; pop_s(v, s, sizeof(s));
            if (s[0] == 's' || s[0] == 'S') v->bytes[3006] = 1;
            else if (s[0] == 'y' || s[0] == 'Y') v->bytes[3012] = 1;
            else if (s[0] == 't' || s[0] == 'T') v->bytes[3013] = 1;
        }
        break;
    }
    case 32: {
        if (rt->profile == AI6_PROFILE_DEBRIS) {
            rt_remerge_global(rt);
            if (rt->debris_cg_area[0].count == 0) {
                load_area_file(rt, &rt->debris_cg_area[0], "cgmode00.area");
            }
            if (rt->debris_cg_area[1].count == 0) {
                load_area_file(rt, &rt->debris_cg_area[1], "cgmode01.area");
            }
            ai6_image_free(&rt->debris_cg_parts);
            ai6_runtime_load_image(rt, "cgmode_p.akb", &rt->debris_cg_parts);
            if (!rt->layer_loaded[0] || !rt->layers[0].bgra) {
                ai6_runtime_load_rmt_to_layer(rt, 0, "cgmode.akb");
            }
            ai6_image_free(&rt->debris_cg_page_sheet);
            ai6_image_free(&rt->debris_cg_var_sheet);
            ai6_image_free(&rt->gallery_img);
            rt->debris_cg_loaded_page = -1;
            rt->debris_cg_loaded_group = -1;
            rt->debris_cg_view_stage = 0;
            rt->debris_cg_end_playing = 0;
            rt->gallery_view_group = -1;
            rt->gallery_view_var = 0;
            rt->gallery_scroll_y = 0.0f;
            rt->gallery_page = 0;
            rt->msg_visible = 0;
            rt->fade_visible = 0;
            rt->fade_alpha = 0.0f;
            rt->extra_ret_mode = 0;
            rt->extra_ret_val = 0;
            rt->mode = AI6_MODE_CG_GALLERY;
            rt->frame_dirty = 1;
        } else if (rt->profile == AI6_PROFILE_GATENKEI) {
            if (rt->title_area[2].count == 0) load_area_file(rt, &rt->title_area[2], "omake.area");
            rt->title_is_omake = 1;
            rt->title_hover = 0;
            rt->msg_visible = 0;
            rt->fade_visible = 0;
            rt->fade_alpha = 0.0f;
            rt->mode = AI6_MODE_TITLE;
            rt->frame_dirty = 1;
        }
        break;
    }
    case 33: {
        if (rt->profile == AI6_PROFILE_DEBRIS) {
            rt_remerge_global(rt);
            if (rt->debris_music_area.count == 0) {
                load_area_file(rt, &rt->debris_music_area, "musicmode.area");
            }
            ai6_image_free(&rt->debris_music_parts);
            ai6_runtime_load_image(rt, "music_p.akb", &rt->debris_music_parts);
            if (!rt->layer_loaded[0] || !rt->layers[0].bgra) {
                ai6_runtime_load_rmt_to_layer(rt, 0, "music.akb");
            }
            rt->bgm_playing_idx = -1;
            rt->msg_visible = 0;
            rt->fade_visible = 0;
            rt->fade_alpha = 0.0f;
            rt->extra_ret_mode = 0;
            rt->extra_ret_val = 0;
            rt->mode = AI6_MODE_BGM_MODE;
            rt->frame_dirty = 1;
        } else if (rt->profile == AI6_PROFILE_GATENKEI) {
            int init_page = pop_i(v);
            rt_remerge_global(rt);
            if (rt->debris_sc_area.count == 0) {
                load_area_file(rt, &rt->debris_sc_area, "scmode.area");
            }
            ai6_image_free(&rt->debris_sc_parts);
            ai6_runtime_load_image(rt, "scenemode_p.akb", &rt->debris_sc_parts);
            if (!rt->layer_loaded[0] || !rt->layers[0].bgra) {
                ai6_runtime_load_rmt_to_layer(rt, 0, "scmodebg.akb");
            }
            ai6_image_free(&rt->debris_cg_page_sheet);
            for (int i = 0; i < 13; i++) ai6_image_free(&rt->debris_sc_thumbs[i]);
            rt->debris_sc_thumb_page = -1;
            rt->debris_sc_anim_idx = -1;
            rt->debris_sc_anim_frame = 0;
            rt->debris_sc_anim_timer = 0.0f;
            rt->gallery_page = (init_page >= 0 && init_page < 5) ? init_page : 0;
            rt->sc_hover = -1;
            rt->msg_visible = 0;
            rt->fade_visible = 0;
            rt->fade_alpha = 0.0f;
            rt->extra_ret_mode = 1;
            rt->extra_ret_val = -1;
            rt->mode = AI6_MODE_SCENE_MODE;
            rt->frame_dirty = 1;
        } else {
            int init_page = pop_i(v);
            rt_remerge_global(rt);
            rt->gallery_page = (init_page >= 0 && init_page < 16) ? init_page : 0;
            rt->sc_hover = -1;
            rt->msg_visible = 0;
            rt->fade_visible = 0;
            rt->fade_alpha = 0.0f;
            rt->extra_ret_mode = 1;
            rt->extra_ret_val = -1;
            rt->mode = AI6_MODE_SCENE_MODE;
            rt->frame_dirty = 1;
        }
        break;
    }
    case 34: {
        if (rt->profile == AI6_PROFILE_DEBRIS) {
            ai6_audio_bgm_play(rt->audio, "be_a_happy.wav", 0);
        } else if (rt->profile == AI6_PROFILE_GATENKEI) {
            rt_remerge_global(rt);
            if (rt->debris_cg_area[0].count == 0) {
                load_area_file(rt, &rt->debris_cg_area[0], "cgmode00.area");
            }
            ai6_image_free(&rt->debris_cg_parts);
            ai6_runtime_load_image(rt, "cgmode_p.akb", &rt->debris_cg_parts);
            if (!rt->layer_loaded[0] || !rt->layers[0].bgra) {
                ai6_runtime_load_rmt_to_layer(rt, 0, "cgmode_bg.akb");
            }
            ai6_image_free(&rt->debris_cg_page_sheet);
            ai6_image_free(&rt->debris_cg_var_sheet);
            ai6_image_free(&rt->gallery_img);
            rt->debris_cg_loaded_page = -1;
            rt->debris_cg_loaded_group = -1;
            rt->debris_cg_view_stage = 0;
            rt->gallery_view_group = -1;
            rt->gallery_view_var = 0;
            rt->gallery_scroll_y = 0.0f;
            rt->gallery_page = 0;
            rt->msg_visible = 0;
            rt->fade_visible = 0;
            rt->fade_alpha = 0.0f;
            rt->extra_ret_mode = 0;
            rt->extra_ret_val = 0;
            rt->mode = AI6_MODE_CG_GALLERY;
            rt->frame_dirty = 1;
        } else {
            rt_remerge_global(rt);
            rt->gallery_page = 0;
            rt->gen_cg_view_idx = -1;
            rt->gallery_scroll_y = 0.0f;
            rt->msg_visible = 0;
            rt->fade_visible = 0;
            rt->fade_alpha = 0.0f;
            rt->extra_ret_mode = 0;
            rt->extra_ret_val = 0;
            rt->mode = AI6_MODE_CG_GALLERY;
            rt->frame_dirty = 1;
        }
        break;
    }
    case 35:
        rt_remerge_global(rt);
        rt->gallery_page = 0;
        rt->bgm_playing_idx = -1;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        rt->extra_ret_mode = 0;
        rt->extra_ret_val = 0;
        rt->mode = AI6_MODE_BGM_MODE;
        rt->frame_dirty = 1;
        break;
    case 36: {
        if (rt->profile == AI6_PROFILE_GATENKEI) {
            int cmd = pop_i(v);
            if (cmd == 1) ai6_vm_push_int(v, 1);
        }
        break;
    }
    case 37:
        if (rt->profile == AI6_PROFILE_MARO3) pop_discard(v, 1);
        rt->extra_ret_mode = 0;
        rt->mode = AI6_MODE_DRESSER;
        rt->frame_dirty = 1;
        break;
    case 38:
        pop_discard(v, 1);
        rt_remerge_global(rt);
        rt->gallery_page = 0;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        rt->extra_ret_mode = 1;
        rt->extra_ret_val = -1;
        rt->mode = AI6_MODE_MOVIE_VIEW;
        rt->frame_dirty = 1;
        break;
    case 39:
        if (rt->profile == AI6_PROFILE_MARO3) {
            pop_discard(v, 1);
            v->bytes[3002] = 1;
        }
        break;
    case 40: {
        if (rt->profile == AI6_PROFILE_DEBRIS) {
            rt_remerge_global(rt);
            if (rt->debris_mov_area.count == 0) {
                load_area_file(rt, &rt->debris_mov_area, "movie.area");
            }
            ai6_image_free(&rt->debris_mov_parts);
            ai6_runtime_load_image(rt, "moviemode_p.akb", &rt->debris_mov_parts);
            if (!rt->layer_loaded[0] || !rt->layers[0].bgra) {
                ai6_runtime_load_rmt_to_layer(rt, 0, "moviemode.akb");
            }
            ai6_movie_stop(&rt->movie);
            rt->debris_mov_hover = -1;
            rt->debris_mov_preview_idx = -1;
            rt->gallery_page = 0;
            rt->msg_visible = 0;
            rt->fade_visible = 0;
            rt->fade_alpha = 0.0f;
            rt->extra_ret_mode = 1;
            rt->extra_ret_val = -1;
            rt->mode = AI6_MODE_MOVIE_VIEW;
            rt->frame_dirty = 1;
        } else {
            int cmd = pop_i(v);
            if (cmd == 1) ai6_vm_push_int(v, 1);
        }
        break;
    }
    default: break;
    }
}

/* 3. AI6_PROFILE_OTTO (otto_no_mae) */
static void otto_sync_prefix(Ai6Runtime *rt) {
    if (!rt || !rt->vm) return;
    if (rt->vm->bytes[4095] == 1) snprintf(rt->otto_prefix, sizeof(rt->otto_prefix), "waka/");
    else if (rt->vm->bytes[4095] == 2) snprintf(rt->otto_prefix, sizeof(rt->otto_prefix), "otto/");
    else rt->otto_prefix[0] = 0;
}

static void handle_exec_syscall_otto(Ai6Runtime *rt, int sub) {
    Ai6Vm *v = rt->vm;
    switch (sub) {
    case 0: case 1: case 2: case 3: case 4:
    case 10: case 11:
        handle_exec_common_basic(rt, sub);
        break;
    case 12: pop_discard(v, 4); break;
    case 13: { /* CTitleTop / CTitleWaka(arg) */
        int arg = pop_i(v);
        otto_sync_prefix(rt);
        int sg = (int)v->bytes[4095];
        if (arg == 1) {
            /* Composite base title background onto layer 0 and return immediately (push 0) */
            if (sg == 0) {
                ai6_runtime_load_rmt_to_layer(rt, 0, "top.akb");
                if (rt->layers[0].bgra && rt->layers[1].bgra) {
                    ai6_image_blit(&rt->layers[1], 0, 0, &rt->layers[0], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
                }
            } else {
                if (ai6_runtime_load_rmt_to_layer(rt, 0, "title.akb") != 0 && rt->layer_loaded[2] && rt->layers[2].bgra) {
                    ai6_image_blit(&rt->layers[0], 0, 0, &rt->layers[2], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
                }
            }
            rt->frame_dirty = 1;
            break;
        }
        /* arg == 0: interactive CTitleTop (sg==0) or CTitleWaka/Otto (sg==1|2) */
        load_area_file(rt, &rt->title_area[0], "title00.area");
        ai6_image_free(&rt->title_btn_sheet);
        if (sg == 0) {
            ai6_runtime_load_image(rt, "top_p.akb", &rt->title_btn_sheet);
            if (!rt->layer_loaded[0]) ai6_runtime_load_rmt_to_layer(rt, 0, "top.akb");
        } else if (sg == 1) {
            if (ai6_runtime_load_image(rt, "waka_title_p.akb", &rt->title_btn_sheet) != 0) {
                ai6_runtime_load_image(rt, "title_p.akb", &rt->title_btn_sheet);
            }
            if (rt->layer_loaded[2] && rt->layers[2].bgra && rt->layers[0].bgra &&
                rt->layers[2].w >= rt->screen_w && rt->layers[2].h >= rt->screen_h) {
                ai6_image_blit(&rt->layers[0], 0, 0, &rt->layers[2], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
            }
        } else {
            if (ai6_runtime_load_image(rt, "otto_title_p.akb", &rt->title_btn_sheet) != 0) {
                ai6_runtime_load_image(rt, "title_p.akb", &rt->title_btn_sheet);
            }
            if (rt->layer_loaded[2] && rt->layers[2].bgra && rt->layers[0].bgra &&
                rt->layers[2].w >= rt->screen_w && rt->layers[2].h >= rt->screen_h) {
                ai6_image_blit(&rt->layers[0], 0, 0, &rt->layers[2], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
            }
        }
        rt->title_is_omake = 0;
        rt->title_subpage = sg;
        rt->title_hover = 0;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        rt->mode = AI6_MODE_TITLE;
        rt->frame_dirty = 1;
        break;
    }
    case 14: pop_discard(v, 5); break;
    case 15: { /* timed wait pop 1 push 0 */
        int ms = pop_i(v);
        if (ms > 0 && ms <= 5000 && !rt->skip_mode) {
            rt->wait_timer_sec = (float)ms / 1000.0f;
            rt->mode = AI6_MODE_WAIT_TIMER;
        }
        break;
    }
    case 16: case 17: break; /* pop 0 */
    case 18: { /* CExTitle(arg) -> push -1 or id */
        (void)pop_i(v);
        load_area_file(rt, &rt->title_area[1], "title01.area");
        ai6_image_free(&rt->title_btn_sheet);
        ai6_runtime_load_image(rt, "top_sel_p.akb", &rt->title_btn_sheet);
        rt->title_is_omake = 1;
        rt->title_hover = 0;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        rt->mode = AI6_MODE_TITLE;
        rt->frame_dirty = 1;
        break;
    }
    case 19: {
        int cmd = pop_i(v);
        if (cmd == 0 || cmd == 1) pop_discard(v, 2);
        break;
    }
    case 20: pop_discard(v, 1); v->bytes[3002] = 1; break;
    case 21: pop_discard(v, 1); v->bytes[3003] = 1; break;
    case 30:
        rt_remerge_global(rt);
        rt->gallery_page = 0;
        rt->gen_cg_view_idx = -1;
        rt->gallery_scroll_y = 0.0f;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        rt->extra_ret_mode = 0;
        rt->mode = AI6_MODE_CG_GALLERY;
        rt->frame_dirty = 1;
        break;
    case 31: {
        int init_page = pop_i(v);
        rt_remerge_global(rt);
        rt->gallery_page = (init_page >= 0 && init_page < 4) ? init_page : 0;
        rt->sc_hover = -1;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        rt->extra_ret_mode = 1;
        rt->extra_ret_val = -1;
        rt->mode = AI6_MODE_SCENE_MODE;
        rt->frame_dirty = 1;
        break;
    }
    case 32:
        rt_remerge_global(rt);
        rt->gallery_page = 0;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        rt->extra_ret_mode = 1;
        rt->extra_ret_val = -1;
        rt->mode = AI6_MODE_MOVIE_VIEW;
        rt->frame_dirty = 1;
        break;
    case 33:
        rt_remerge_global(rt);
        rt->gallery_page = 0;
        rt->bgm_playing_idx = -1;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        rt->extra_ret_mode = 1;
        rt->extra_ret_val = 0;
        rt->mode = AI6_MODE_BGM_MODE;
        rt->frame_dirty = 1;
        break;
    case 34: v->bytes[4090] = 1; break; /* pop 0, push 0 */
    case 40: { /* Sub-game switch + mirror unlock flags */
        int sg = pop_i(v);
        v->bytes[4095] = (uint8_t)sg;
        otto_sync_prefix(rt);
        if (v->bytes[3001]) { for (int k = 4030; k <= 4034; k++) v->bytes[k] = 1; }
        if (v->bytes[3002]) { for (int k = 4035; k <= 4039; k++) v->bytes[k] = 1; }
        if (v->bytes[3003]) { for (int k = 4040; k <= 4043; k++) v->bytes[k] = 1; }
        break;
    }
    default: break;
    }
}

/* 4. AI6_PROFILE_ELF_WONDERLAND (retro Katakana command AVG) */
static void elfw_add_cmd_choice(Ai6Runtime *rt, const char *display_utf8, const char *cp932_val) {
    if (rt->choice_count >= AI6_MAX_CHOICES) return;
    Ai6ChoiceItem *ci = &rt->choices[rt->choice_count++];
    memset(ci, 0, sizeof(*ci));
    snprintf(ci->label, sizeof(ci->label), "%s", display_utf8);
    snprintf(ci->str_val, sizeof(ci->str_val), "%s", cp932_val);
    ci->enc = AI6_ENC_UTF8;
    ci->value = rt->choice_count - 1;
}

static void handle_exec_syscall_elfw(Ai6Runtime *rt, int sub) {
    Ai6Vm *v = rt->vm;
    switch (sub) {
    case 0: case 1: case 2: case 3: case 4: case 10:
        handle_exec_common_basic(rt, sub);
        break;
    case 12: {
        int cmd = pop_i(v);
        if (cmd == 2) pop_discard(v, 2);
        break;
    }
    case 13: { /* Katakana command input/selector */
        int cmd = pop_i(v);
        if (cmd == 0) {
            rt->choice_count = 0;
            rt->choice_hover = 0;
            rt->choice_pushes_str = 1;
            const char *cur_mod = (v->module >= 0 && (unsigned)v->module < v->module_count)
                                  ? v->modules[v->module].name : "";
            /* Check if we are in the startup title prompt (main.mes -> ﾊｼﾞﾒｶﾗ / ﾄﾁｭｳｶﾗ) */
            if (strcasecmp(cur_mod, "main.mes") == 0 ||
                (v->depth > 0 && v->frames[0].module >= 0 &&
                 strcasecmp(v->modules[v->frames[0].module].name, "main.mes") == 0)) {
                elfw_add_cmd_choice(rt, "ﾊｼﾞﾒｶﾗ  (开始游戏)", "\xCA\xBC\xDE\xD2\xB6\xD7");
                elfw_add_cmd_choice(rt, "ﾄﾁｭｳｶﾗ  (继续游戏)", "\xC4\xC1\xAD\xB3\xB6\xD7");
            } else {
                elfw_add_cmd_choice(rt, "ﾐﾙ  (看)",       "\xD0\xD9");
                elfw_add_cmd_choice(rt, "ｼﾗﾍﾞﾙ  (调查)",  "\xBC\xD7\xCD\xDE\xD9");
                elfw_add_cmd_choice(rt, "ﾊﾅｽ  (交谈)",    "\xCA\xC5\xBD");
                elfw_add_cmd_choice(rt, "ｲﾄﾞｳ  (移动)",   "\xB2\xC4\xDE\xB3");
                elfw_add_cmd_choice(rt, "ﾄﾙ  (拿取)",     "\xC4\xD9");
                elfw_add_cmd_choice(rt, "ﾓﾁﾓﾉ  (道具)",   "\xD3\xC1\xD3\xC9");
                elfw_add_cmd_choice(rt, "ｾｰﾌﾞ  (存档)",   "\xBE\xB0\xCC\xDE");
                elfw_add_cmd_choice(rt, "ﾛｰﾄﾞ  (读档)",   "\xDB\xB0\xC4\xDE");
            }
            rt->mode = AI6_MODE_CHOICE;
            rt->frame_dirty = 1;
        } else if (cmd == 1) {
            pop_discard(v, 1);
        } else if (cmd == 2) {
            pop_discard(v, 2);
        }
        break;
    }
    case 14: {
        int cmd = pop_i(v);
        if (cmd == 1) pop_discard(v, 1);
        else if (cmd == 2) { pop_discard(v, 1); ai6_vm_push_int(v, 0); }
        break;
    }
    case 15: { /* cmd 0: pop 1 total (cmd); cmd 1: pop 2 total (cmd + speed) */
        int cmd = pop_i(v);
        if (cmd == 1) pop_discard(v, 1);
        break;
    }
    case 16: { /* NO-OP (NEVER Biniku CLoadDialog!): cmd 0 pop 2, cmd 1 pop 1, cmd 2 pop 0, cmd 3 pop 3 */
        int cmd = pop_i(v);
        if (cmd == 0) pop_discard(v, 2);
        else if (cmd == 1) pop_discard(v, 1);
        else if (cmd == 3) pop_discard(v, 3);
        break;
    }
    case 17: { /* Timed interruptible wait: pop 2, push 0/1 */
        int a = pop_i(v), b = pop_i(v);
        (void)a; (void)b;
        ai6_vm_push_int(v, 0);
        break;
    }
    default: break;
    }
}

/* 5. AI6_PROFILE_WORDS_WORTH (Win10 AI6WIN) */
static void handle_exec_syscall_ww(Ai6Runtime *rt, int sub) {
    Ai6Vm *v = rt->vm;
    switch (sub) {
    case 0: case 1: case 4: case 11:
        handle_exec_common_basic(rt, sub);
        break;
    case 10: pop_discard(v, 2); break;
    case 12: case 13: pop_discard(v, 1); break;
    case 14: { /* Inline protagonist name (アストラル in CP932) */
        pop_discard(v, 1);
        static const char k_ww_name[] = "\x83\x41\x83\x58\x83\x67\x83\x89\x83\x8b";
        size_t n = sizeof(k_ww_name) - 1u;
        if (rt->cur_text_len + n < sizeof(rt->cur_text)) {
            if (rt->cur_text_len == 0) rt->cur_text_enc = AI6_ENC_CP932;
            memcpy(rt->cur_text + rt->cur_text_len, k_ww_name, n);
            rt->cur_text_len += n;
            rt->cur_text[rt->cur_text_len] = 0;
            rt->inline_value_appended = 1;
            rt->msg_visible = 1;
            rt->frame_dirty = 1;
        }
        break;
    }
    case 15: {
        int cmd = pop_i(v);
        if (cmd == 0) pop_discard(v, 3);
        break;
    }
    case 16: pop_discard(v, 1); break;
    case 17: case 18: pop_discard(v, 2); break;
    case 19: case 24: case 25: case 29:
    case 31: case 32: case 33: case 34: case 35: case 36:
        break;
    case 26:
        if (!is_overlay_mode(rt->mode)) rt->prev_mode = rt->mode;
        rt->ui_confirm_kind = 0;
        rt->ui_confirm_hover = 1;
        rt->mode = AI6_MODE_CONFIRM_EXIT;
        rt->frame_dirty = 1;
        break;
    case 20: case 21: case 30: pop_discard(v, 1); break;
    case 22: case 23: case 39: ai6_vm_push_int(v, 1); break;
    case 27: pop_discard(v, 1); ai6_vm_push_int(v, 1); break;
    case 28: pop_discard(v, 3); break;
    case 37:
        pop_discard(v, 2);
        rt->gallery_page = 0;
        rt->sc_hover = -1;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        rt->extra_ret_mode = 2;
        rt->extra_ret_val = -1;
        rt->mode = AI6_MODE_SCENE_MODE;
        rt->frame_dirty = 1;
        break;
    case 38:
        pop_discard(v, 2);
        rt->gallery_page = 0;
        rt->gen_cg_view_idx = -1;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        rt->extra_ret_mode = 2;
        rt->extra_ret_val = -1;
        rt->mode = AI6_MODE_CG_GALLERY;
        rt->frame_dirty = 1;
        break;
    case 40: { /* CTitle(mode): 0=Main (1..5), 1=Extra (1..4) */
        int mode = pop_i(v);
        rt->title_subpage = (mode != 0) ? 1 : 0;
        rt->title_is_omake = 0;
        rt->title_hover = 0;
        rt->msg_visible = 0;
        rt->fade_visible = 0;
        rt->fade_alpha = 0.0f;
        ai6_image_free(&rt->title_btn_sheet);
        ai6_runtime_load_image(rt, "title_bt.akb", &rt->title_btn_sheet);
        if (rt->layer_loaded[2] && rt->layers[2].bgra && rt->layers[0].bgra &&
            rt->layers[2].w >= rt->screen_w && rt->layers[2].h >= rt->screen_h) {
            ai6_image_blit(&rt->layers[0], 0, 0, &rt->layers[2], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
        } else if (!rt->layer_loaded[0]) {
            ai6_runtime_load_rmt_to_layer(rt, 0, "title.akb");
        }
        rt->mode = AI6_MODE_TITLE;
        rt->frame_dirty = 1;
        break;
    }
    case 110: { /* 3D dungeon dispatcher: exact stack pop/push counts */
        int cmd = pop_i(v);
        switch (cmd) {
        case 0: pop_discard(v, 2); break;
        case 3: case 10: case 13: case 24: pop_discard(v, 3); break;
        case 4: ai6_vm_push_int(v, 0); break;
        case 5: case 6: case 7: case 8: case 9:
        case 22: case 23: case 25: case 26:
            pop_discard(v, 1); break;
        case 20: pop_discard(v, 2); break;
        default: break;
        }
        break;
    }
    default: break;
    }
}

/* 6. Safe generic SC 31 (never falls into Biniku-only 15/16/26..33/36) */
static void handle_exec_syscall_generic(Ai6Runtime *rt, int sub) {
    switch (sub) {
    case 0: case 1: case 2: case 3: case 4:
    case 10: case 11: case 12:
        handle_exec_common_basic(rt, sub);
        break;
    case 13: case 14: case 17: case 20: case 21: case 22: case 23: case 24: case 25:
        handle_exec_syscall_biniku(rt, sub);
        break;
    default:
        break;
    }
}

static void handle_exec_syscall(Ai6Runtime *rt, int sub) {
    switch (rt->profile) {
    case AI6_PROFILE_BINIKU:
    case AI6_PROFILE_BINIKU_GAIDEN:
        handle_exec_syscall_biniku(rt, sub);
        break;
    case AI6_PROFILE_KAWA2:
        handle_exec_syscall_kawa2(rt, sub);
        break;
    case AI6_PROFILE_DEBRIS:
    case AI6_PROFILE_GATENKEI:
    case AI6_PROFILE_MARO1:
    case AI6_PROFILE_MARO2:
    case AI6_PROFILE_MARO3:
        handle_exec_syscall_late(rt, sub);
        break;
    case AI6_PROFILE_OTTO:
        handle_exec_syscall_otto(rt, sub);
        break;
    case AI6_PROFILE_ELF_WONDERLAND:
        handle_exec_syscall_elfw(rt, sub);
        break;
    case AI6_PROFILE_WORDS_WORTH:
        handle_exec_syscall_ww(rt, sub);
        break;
    default:
        handle_exec_syscall_generic(rt, sub);
        break;
    }
}

static void dispatch_syscall(Ai6Runtime *rt) {
    Ai6Vm *v = rt->vm;
    int sc = v->syscall_id;
    int sub = pop_i(v);

    switch (sc) {
    case 1: { /* List group clear */
        if (sub == 0) {
            int gid = pop_i(v);
            ai6_vm_list_clear(v, gid);
        }
        break;
    }
    case 10: { /* CFuncFont (AI6WIN.exe 0x44a3e0: only pops when sub == 0) */
        if (sub == 0) {
            int h = pop_i(v), w = pop_i(v);
            (void)w;
            if (rt->font && h >= 12 && h <= 64) ai6_font_set_size(rt->font, h);
        }
        break;
    }
    case 11: { /* CFuncValue (AI6WIN.exe 0x451510: only pops when sub == 0) */
        if (sub == 0) {
            int val = pop_i(v);
            char buf[32];
            int n = snprintf(buf, sizeof(buf), "%d", val);
            if (n > 0 && rt->cur_text_len + (size_t)n < sizeof(rt->cur_text)) {
                memcpy(rt->cur_text + rt->cur_text_len, buf, (size_t)n);
                rt->cur_text_len += (size_t)n;
                rt->cur_text[rt->cur_text_len] = 0;
                rt->inline_value_appended = 1;
                rt->msg_visible = 1;
                rt->frame_dirty = 1;
            }
        }
        break;
    }
    case 12: { /* CFuncMouse (AI6WIN.exe 0x44bcc0) */
        if (sub == 0 || sub == 1) {
            /* Show/Hide cursor: 0 pops, 0 pushes */
        } else if (sub == 2) {
            /* GetCursorPos -> g0[27] = x, g0[28] = y (0 pushes) */
            ai6_val_free(&v->globals[0][27]); v->globals[0][27] = ai6_val_int(rt->mouse_x);
            ai6_val_free(&v->globals[0][28]); v->globals[0][28] = ai6_val_int(rt->mouse_y);
            if (v->global_count[0] < 29u) v->global_count[0] = 29u;
        } else if (sub == 3) {
            /* SetCursorPos: exact 0x44be30 pops mx first, my second */
            int mx = pop_i(v);
            int my = pop_i(v);
            if (mx >= 0 && mx < rt->screen_w) rt->mouse_x = mx;
            if (my >= 0 && my < rt->screen_h) rt->mouse_y = my;
        } else if (sub == 4) {
            ai6_vm_push_int(v, rt->mouse_down ? 1 : 0);
        } else if (sub == 5 || sub == 6) {
            (void)pop_i(v);
        }
        break;
    }
    case 13: { /* CFuncAnime (AI6WIN.exe 0x4428d0) */
        if (sub == 0) {
            char fn[128];
            pop_s(v, fn, sizeof(fn));
            ai6_ax_free(&rt->ax);
            rt->ax_is_char = 0;
            uint8_t *raw = NULL;
            size_t sz = 0;
            if (fn[0] && ai6_runtime_read_data(rt, fn, &raw, &sz) == 0) {
                ai6_ax_load(&rt->ax, fn, raw, sz);
                free(raw);
            }
        } else if ((sub >= 1 && sub <= 5) || sub == 8 || sub == 9) {
            int bank = pop_i(v);
            int cell = pop_i(v);
            if (!rt->ax_is_char && rt->ax.data && bank >= 0 && cell >= 0) {
                unsigned cmd = (unsigned)sub;
                if (rt->profile == AI6_PROFILE_KAWA2) {
                    if (sub == 2) cmd = 1u;      /* kawa2 sub 2 = play/start */
                    else if (sub == 5) cmd = 3u; /* kawa2 sub 5 = play-and-wait */
                }
                ai6_ax_control(&rt->ax, cmd, (unsigned)bank, (unsigned)cell);
            }
        } else if (sub == 6 || sub == 7 || sub == 10 || sub == 11) {
            if (!rt->ax_is_char && rt->ax.data) {
                if (rt->profile == AI6_PROFILE_KAWA2 && sub == 7) {
                    ai6_ax_control(&rt->ax, 10u, 0, 0);
                    rt->ax.accum_ms = 0;
                } else {
                    ai6_ax_control(&rt->ax, (unsigned)sub, 0, 0);
                }
            }
        }
        break;
    }
    case 14: { /* CFuncFlag */
        switch (sub) {
        case 0: {
            int bc = pop_i(v), wc = pop_i(v), gbc = pop_i(v), gc = pop_i(v);
            if (bc > 0)  v->byte_count      = (unsigned)(bc  > AI6_VM_BYTES_CAP   ? AI6_VM_BYTES_CAP   : bc);
            if (wc > 0)  v->word_count      = (unsigned)(wc  > AI6_VM_WORDS_CAP   ? AI6_VM_WORDS_CAP   : wc);
            if (gbc > 0) v->gbyte_count     = (unsigned)(gbc > AI6_VM_GBYTES_CAP  ? AI6_VM_GBYTES_CAP  : gbc);
            if (gc > 0)  v->global_count[1] = (unsigned)(gc  > AI6_VM_GLOBALS_CAP ? AI6_VM_GLOBALS_CAP : gc);
            break;
        }
        case 1: { int slot = pop_i(v); ai6_runtime_load_slot(rt, slot); break; }
        case 2: { int slot = pop_i(v); ai6_runtime_save_slot(rt, slot); break; }
        case 3: /* restore bytes[start..start+cnt] from FLAG%03d */
        case 4: /* restore words[start..start+cnt] from FLAG%03d */
        case 5: /* restore gbytes[start..start+cnt] from FLAG%03d (AI6WIN.exe 0x448fe0) */
        case 6: { /* restore globals[1][start..start+cnt] from FLAG%03d */
            int slot = pop_i(v), start = pop_i(v), cnt = pop_i(v);
            if (!(slot == 0 && rt_flag000_is_foreign(rt))) {
                ai6_save_read_range(rt->save_dir, slot, v, sub, start, cnt);
            }
            break;
        }
        case 7: /* save bytes[start..start+cnt] into FLAG%03d */
        case 8: /* save words[start..start+cnt] into FLAG%03d */
        case 9: /* save gbytes[start..start+cnt] into FLAG%03d (AI6WIN.exe 0x4498d0) */
        case 10: { /* save globals[1][start..start+cnt] into FLAG%03d */
            int slot = pop_i(v), start = pop_i(v), cnt = pop_i(v);
            ai6_save_write_range(rt->save_dir, slot, v, sub, start, cnt);
            break;
        }
        case 11: {
            int slot = pop_i(v);
            /* AI6WIN.exe raises the FLAG file's bytes to the VM's (max) and writes it back
             * (Biniku Gaiden 0x446af0 -> 0x446b30, Elf Wonderland 0x46b310 -> 0x46b700).
             * main.mes runs this right before SC 14 sub 3 restores bytes[0..4095] from
             * FLAG000, so flags an ending sets just before SC 22 "main.mes" survive.
             * Only merge into an existing FLAG000: creating one here would make the later
             * SC 14 sub 4 read zeros over the fresh-start Dresser defaults. */
            if (!(slot == 0 && rt_flag000_is_foreign(rt))) {
                if (slot == 0) ai6_save_merge_existing_global(rt->save_dir, v);
                ai6_save_read_flag(rt->save_dir, slot, v, NULL, 0, 1);
            }
            break;
        }
        case 12: { (void)pop_i(v); ai6_save_merge_global(rt->save_dir, v); break; }
        case 13: { /* clear game variables (preserving g0; otto preserves sub-game flag bytes[4095]) */
            uint8_t saved_otto_sg = v->bytes[4095];
            memset(v->bytes, 0, sizeof(v->bytes));
            if (rt->profile == AI6_PROFILE_OTTO) v->bytes[4095] = saved_otto_sg;
            memset(v->words, 0, sizeof(v->words));
            for (int i = 0; i < AI6_VM_GLOBALS_CAP; i++) {
                ai6_val_free(&v->globals[1][i]);
                v->globals[1][i] = ai6_val_int(0);
            }
            break;
        }
        default: break;
        }
        break;
    }
    case 15: { /* CFuncMusic (BGM) */
        if (sub == 0 || sub == 6) { (void)pop_i(v); }
        else if (sub == 1 || sub == 5) {
            char fn[128]; pop_s(v, fn, sizeof(fn));
            int ch = pop_i(v); (void)ch;
            snprintf(rt->last_bgm, sizeof(rt->last_bgm), "%.63s", fn);
            ai6_audio_bgm_play(rt->audio, fn, 1);
        } else if (sub == 2) { (void)pop_i(v); rt->last_bgm[0] = 0; ai6_audio_bgm_stop(rt->audio); }
        else if (sub == 3) { int fr = pop_i(v); (void)pop_i(v); rt->last_bgm[0] = 0; ai6_audio_bgm_fade(rt->audio, fr); }
        else if (sub == 4) { int fr = pop_i(v); (void)pop_i(v); ai6_audio_bgm_fade_in(rt->audio, fr); }
        else if (sub == 7) { (void)pop_i(v); ai6_vm_push_int(v, ai6_audio_bgm_playing(rt->audio)); }
        else if (sub == 8) { (void)pop_i(v); ai6_vm_push_int(v, 0); }
        break;
    }
    case 16: { /* CFuncEffectEx (SE) */
        if (sub == 0 || sub == 6) { (void)pop_i(v); }
        else if (sub == 1 || sub == 5) {
            char fn[128]; pop_s(v, fn, sizeof(fn));
            int ch = pop_i(v);
            ai6_audio_se_play(rt->audio, ch, fn, sub == 5 ? 1 : 0);
        } else if (sub == 2) { int ch = pop_i(v); ai6_audio_se_stop(rt->audio, ch); }
        else if (sub == 3) { int fr = pop_i(v), ch = pop_i(v); ai6_audio_se_fade(rt->audio, ch, fr); }
        else if (sub == 4) { int fr = pop_i(v), ch = pop_i(v); ai6_audio_se_fade_in(rt->audio, ch, fr); }
        else if (sub == 7) { int ch = pop_i(v); ai6_vm_push_int(v, ai6_audio_se_playing(rt->audio, ch)); }
        else if (sub == 8) { (void)pop_i(v); ai6_vm_push_int(v, 0); }
        break;
    }
    case 17: { /* CFuncVoice */
        if (sub == 0 || sub == 6) { (void)pop_i(v); }
        else if (sub == 1 || sub == 5) {
            char fn[128]; pop_s(v, fn, sizeof(fn));
            (void)pop_i(v);
            snprintf(rt->cur_voice, sizeof(rt->cur_voice), "%.63s", fn);
            ai6_audio_voice_play(rt->audio, fn);
        } else if (sub == 2) { (void)pop_i(v); ai6_audio_voice_stop(rt->audio); }
        else if (sub == 3) { int fr = pop_i(v); (void)pop_i(v); ai6_audio_voice_fade(rt->audio, fr); }
        else if (sub == 4) { int fr = pop_i(v); (void)pop_i(v); ai6_audio_voice_fade_in(rt->audio, fr); }
        else if (sub == 7) { (void)pop_i(v); ai6_vm_push_int(v, ai6_audio_voice_playing(rt->audio)); }
        else if (sub == 8) { (void)pop_i(v); ai6_vm_push_int(v, 0); }
        break;
    }
    case 18: { /* CFuncFile (.area / .mov generic file slot loader, AI6WIN.exe 0x447fb0) */
        if (sub == 0) { (void)pop_i(v); }
        else if (sub == 1) {
            char fn[128]; pop_s(v, fn, sizeof(fn));
            int slot = pop_i(v);
            if (slot >= 0 && slot < 4) {
                snprintf(rt->area_names[slot], sizeof(rt->area_names[slot]), "%.63s", fn);
            }
            if (is_mov_filename(fn)) {
                load_mov_file(rt, fn);
            } else if (slot >= 0 && slot < 4) {
                load_area_file(rt, &rt->areas[slot], fn);
            }
        } else if (sub == 2) {
            char fn[128]; pop_s(v, fn, sizeof(fn));
            (void)pop_i(v);
        }
        break;
    }
    case 19: { /* CFuncLayer (AI6WIN.exe 0x44aaa0 + GetLayer(-1) 0x4598a0) */
        switch (sub) {
        case 0: { (void)pop_i(v); break; }
        case 1: { /* Load RMT: pop name, pop layer */
            char fn[128]; pop_s(v, fn, sizeof(fn));
            int raw_lid = pop_i(v);
            int lid = resolve_layer_id(rt, raw_lid);
            if (load_rmt_to_layer_ex(rt, lid, fn, 1) == 0 &&
                raw_lid == -1 && rt->fade_visible && rt->layers[0].bgra && rt->layers[1].bgra) {
                ai6_image_blit_copy(&rt->layers[1], 0, 0, &rt->layers[0], 0, 0, rt->screen_w, rt->screen_h, 1);
                rt->layer_loaded[1] = 1;
            }
            break;
        }
        case 2: { /* Alloc layer: pop w, h, layer */
            int w = pop_i(v), h = pop_i(v), lid = resolve_layer_id(rt, pop_i(v));
            if ((lid == 0 || lid == 1) && is_standard_canvas_size(w, h) &&
                (w != rt->screen_w || h != rt->screen_h)) {
                ai6_runtime_resize_screen(rt, w, h);
            } else if (lid >= 0 && lid < AI6_MAX_LAYERS) {
                if (ai6_image_alloc(&rt->layers[lid], w, h) == 0 && (lid == 0 || lid == 1)) {
                    ai6_image_fill(&rt->layers[lid], 0, 0, 0, 255);
                }
                rt->layer_loaded[lid] = 0;
            }
            break;
        }
        case 3: { /* Copy rect (AI6WIN.exe 0x44af50 -> 0x44b110): dx, dy, w, h, dst, sx, sy, src, copy_alpha */
            int dx = pop_i(v), dy = pop_i(v), w = pop_i(v), h = pop_i(v);
            int raw_dst = pop_i(v);
            int dst = resolve_layer_id(rt, raw_dst);
            int sx = pop_i(v), sy = pop_i(v);
            int src = resolve_layer_id(rt, pop_i(v));
            int copy_alpha = pop_i(v);
            if (src >= 0 && src < AI6_MAX_LAYERS && dst >= 0 && dst < AI6_MAX_LAYERS &&
                rt->layers[src].bgra && rt->layers[dst].bgra) {
                ai6_image_blit_copy(&rt->layers[dst], dx, dy, &rt->layers[src], sx, sy, w, h, copy_alpha != 0);
                if (raw_dst == -1 && rt->fade_visible && rt->layers[1].bgra) {
                    ai6_image_blit_copy(&rt->layers[1], dx, dy, &rt->layers[src], sx, sy, w, h, copy_alpha != 0);
                }
                if (dst == 0 && w >= rt->screen_w / 2 && h >= rt->screen_h / 2) {
                    rt->map3d_visible = 0;
                }
                rt->frame_dirty = 1;
            }
            break;
        }
        case 4: { /* Colorkey blit (AI6WIN.exe 0x44b190 -> 0x458bf0): dx, dy, w, h, dst, sx, sy, src, colorkey */
            int dx = pop_i(v), dy = pop_i(v), w = pop_i(v), h = pop_i(v);
            int raw_dst = pop_i(v);
            int dst = resolve_layer_id(rt, raw_dst);
            int sx = pop_i(v), sy = pop_i(v);
            int src = resolve_layer_id(rt, pop_i(v));
            uint32_t colorkey = (uint32_t)pop_i(v);
            if (src >= 0 && src < AI6_MAX_LAYERS && dst >= 0 && dst < AI6_MAX_LAYERS &&
                rt->layers[src].bgra && rt->layers[dst].bgra) {
                ai6_image_blit_colorkey(&rt->layers[dst], dx, dy, &rt->layers[src], sx, sy, w, h, colorkey);
                if (raw_dst == -1 && rt->fade_visible && rt->layers[1].bgra) {
                    ai6_image_blit_colorkey(&rt->layers[1], dx, dy, &rt->layers[src], sx, sy, w, h, colorkey);
                }
                rt->frame_dirty = 1;
            }
            break;
        }
        case 5: { /* Alpha-blended blit (AI6WIN.exe 0x44b3d0 -> 0x44b560, 8 args): dx, dy, w, h, dst, sx, sy, src */
            int dx = pop_i(v), dy = pop_i(v), w = pop_i(v), h = pop_i(v);
            int raw_dst = pop_i(v);
            int dst = resolve_layer_id(rt, raw_dst);
            int sx = pop_i(v), sy = pop_i(v);
            int src = resolve_layer_id(rt, pop_i(v));
            if (src >= 0 && src < AI6_MAX_LAYERS && dst >= 0 && dst < AI6_MAX_LAYERS &&
                rt->layers[src].bgra && rt->layers[dst].bgra) {
                ai6_image_blit(&rt->layers[dst], dx, dy, &rt->layers[src], sx, sy, w, h, 1, 255);
                if (raw_dst == -1 && rt->fade_visible && rt->layers[1].bgra) {
                    ai6_image_blit(&rt->layers[1], dx, dy, &rt->layers[src], sx, sy, w, h, 1, 255);
                }
                if (dst == 0 && w >= rt->screen_w / 2 && h >= rt->screen_h / 2) {
                    rt->map3d_visible = 0;
                }
                rt->frame_dirty = 1;
            }
            break;
        }
        case 6: { /* Fill rect (AI6WIN.exe 0x44b5e0 -> 0x458f50, 7 args): x, y, w, h, dst, color, alpha_mode */
            int x = pop_i(v), y = pop_i(v), w = pop_i(v), h = pop_i(v);
            int raw_lid = pop_i(v);
            int lid = resolve_layer_id(rt, raw_lid);
            uint32_t color = (uint32_t)pop_i(v);
            int alpha_mode = pop_i(v);
            if (lid >= 0 && lid < AI6_MAX_LAYERS && rt->layers[lid].bgra) {
                ai6_image_fill_rect_argb(&rt->layers[lid], x, y, w, h, color, alpha_mode != 0);
                if (raw_lid == -1 && rt->fade_visible && rt->layers[1].bgra) {
                    ai6_image_fill_rect_argb(&rt->layers[1], x, y, w, h, color, alpha_mode != 0);
                }
                if (lid == 0 && w >= rt->screen_w / 2 && h >= rt->screen_h / 2) {
                    rt->map3d_visible = 0;
                }
                rt->frame_dirty = 1;
            }
            break;
        }
        case 7: { (void)pop_i(v); (void)pop_i(v); (void)pop_i(v); (void)pop_i(v); (void)pop_i(v); break; }
        case 8: { /* Global opacity blit (AI6WIN.exe 0x44b8d0 -> 0x44ba90): dx, dy, w, h, dst, sx, sy, src, opacity */
            int dx = pop_i(v), dy = pop_i(v), w = pop_i(v), h = pop_i(v);
            int raw_dst = pop_i(v);
            int dst = resolve_layer_id(rt, raw_dst);
            int sx = pop_i(v), sy = pop_i(v);
            int src = resolve_layer_id(rt, pop_i(v));
            int opacity = pop_i(v);
            if (src >= 0 && src < AI6_MAX_LAYERS && dst >= 0 && dst < AI6_MAX_LAYERS &&
                rt->layers[src].bgra && rt->layers[dst].bgra) {
                uint8_t op = (opacity < 0) ? 0 : (opacity > 255) ? 255 : (uint8_t)opacity;
                ai6_image_blit(&rt->layers[dst], dx, dy, &rt->layers[src], sx, sy, w, h, 0, op);
                if (raw_dst == -1 && rt->fade_visible && rt->layers[1].bgra) {
                    ai6_image_blit(&rt->layers[1], dx, dy, &rt->layers[src], sx, sy, w, h, 0, op);
                }
                if (dst == 0 && w >= rt->screen_w / 2 && h >= rt->screen_h / 2) {
                    rt->map3d_visible = 0;
                }
                rt->frame_dirty = 1;
            }
            break;
        }
        case 9: { (void)pop_i(v); (void)pop_i(v); (void)pop_i(v); (void)pop_i(v); (void)pop_i(v); (void)pop_i(v); break; }
        default: break;
        }
        break;
    }
    case 20: { /* CFuncSprite (AI6WIN.exe 0x4508c0 + sprite slots) */
        if (sub == 0) {
            Ai6Value arg;
            if (ai6_vm_pop(v, &arg) == 0) ai6_val_free(&arg);
            sprites_clear_all(rt);
            rt->frame_dirty = 1;
        } else if (sub == 1) {
            Ai6Value arg;
            if (ai6_vm_pop(v, &arg) == 0) {
                if (arg.str && arg.str[0]) {
                    Ai6Image dec;
                    if (ai6_runtime_load_image(rt, arg.str, &dec) == 0) {
                        ai6_image_free(&rt->sprites[0].img);
                        rt->sprites[0].img = dec;
                        snprintf(rt->sprites[0].name, sizeof(rt->sprites[0].name), "%.127s", arg.str);
                        rt->sprites[0].x = dec.x;
                        rt->sprites[0].y = dec.y;
                        rt->sprites[0].sx = 0; rt->sprites[0].sy = 0;
                        rt->sprites[0].sw = dec.w; rt->sprites[0].sh = dec.h;
                        rt->sprites[0].alpha = 255;
                        rt->sprites[0].active = 1;
                        rt->sprites[0].visible = 1;
                        rt->frame_dirty = 1;
                    }
                } else if (arg.number >= 0 && arg.number < AI6_MAX_SPRITES) {
                    ai6_image_free(&rt->sprites[arg.number].img);
                    memset(&rt->sprites[arg.number], 0, sizeof(rt->sprites[arg.number]));
                    rt->frame_dirty = 1;
                }
                ai6_val_free(&arg);
            }
        } else if (sub == 2) {
            char fn[128]; pop_s(v, fn, sizeof(fn));
            int slot = pop_i(v);
            if (slot >= 0 && slot < AI6_MAX_SPRITES && fn[0]) {
                Ai6Image dec;
                if (ai6_runtime_load_image(rt, fn, &dec) == 0) {
                    ai6_image_free(&rt->sprites[slot].img);
                    rt->sprites[slot].img = dec;
                    snprintf(rt->sprites[slot].name, sizeof(rt->sprites[slot].name), "%.127s", fn);
                    rt->sprites[slot].x = dec.x;
                    rt->sprites[slot].y = dec.y;
                    rt->sprites[slot].sx = 0; rt->sprites[slot].sy = 0;
                    rt->sprites[slot].sw = dec.w; rt->sprites[slot].sh = dec.h;
                    rt->sprites[slot].alpha = 255;
                    rt->sprites[slot].active = 1;
                    rt->sprites[slot].visible = 1;
                    rt->frame_dirty = 1;
                }
            }
        } else if (sub == 3) {
            int y = pop_i(v), x = pop_i(v), slot = pop_i(v);
            if (slot >= 0 && slot < AI6_MAX_SPRITES && rt->sprites[slot].active) {
                rt->sprites[slot].x = x;
                rt->sprites[slot].y = y;
                rt->frame_dirty = 1;
            }
        } else if (sub == 4) {
            int vis = pop_i(v), slot = pop_i(v);
            if (slot >= 0 && slot < AI6_MAX_SPRITES && rt->sprites[slot].active) {
                rt->sprites[slot].visible = vis ? 1 : 0;
                if (vis > 1 && vis <= 255) rt->sprites[slot].alpha = (uint8_t)vis;
                rt->frame_dirty = 1;
            }
        } else if (sub == 5) {
            int sh = pop_i(v), sw = pop_i(v), sy = pop_i(v), sx = pop_i(v);
            int y = pop_i(v), x = pop_i(v), slot = pop_i(v);
            if (slot >= 0 && slot < AI6_MAX_SPRITES && rt->sprites[slot].active) {
                rt->sprites[slot].x = x; rt->sprites[slot].y = y;
                rt->sprites[slot].sx = sx; rt->sprites[slot].sy = sy;
                rt->sprites[slot].sw = sw; rt->sprites[slot].sh = sh;
                rt->frame_dirty = 1;
            }
        } else if (sub == 6) {
            int slot = pop_i(v);
            if (slot >= 0 && slot < AI6_MAX_SPRITES) {
                ai6_image_free(&rt->sprites[slot].img);
                memset(&rt->sprites[slot], 0, sizeof(rt->sprites[slot]));
                rt->frame_dirty = 1;
            }
        }
        break;
    }
    case 21: { /* CFuncScreen (Fade Overlay) */
        switch (sub) {
        case 0: { /* Fade OUT overlay: push dur, color -> pop color, dur */
            int col = pop_i(v), steps = pop_i(v);
            if (col != -1) {
                rt->fade_b = (uint8_t)(col & 0xFF);
                rt->fade_g = (uint8_t)((col >> 8) & 0xFF);
                rt->fade_r = (uint8_t)((col >> 16) & 0xFF);
            }
            rt->fade_visible = 1;
            rt->fade_alpha = 1.0f;
            if (steps > 0 && !rt->skip_mode) {
                ai6_image_blit(&rt->trans_from, 0, 0, &rt->screen, 0, 0, rt->screen_w, rt->screen_h, 0, 255);
                ai6_image_fill(&rt->trans_to, rt->fade_r, rt->fade_g, rt->fade_b, 255);
                rt->trans_mode = 0;
                rt->trans_prog = 0.0f;
                float dur = (float)steps / 60.0f;
                if (dur > 1.5f) dur = 1.5f;
                rt->trans_dur = dur / (float)(rt->speed_mult > 0 ? rt->speed_mult : 1);
                rt->mode = AI6_MODE_TRANSITION;
            }
            rt->frame_dirty = 1;
            break;
        }
        case 1: { /* Fade IN overlay (reveal layers[0], NEVER copy layers[1]): pop steps */
            int steps = pop_i(v);
            float dur = (steps > 0) ? (float)steps / 60.0f : 0.2f;
            if (dur > 1.5f) dur = 1.5f;
            start_fade_in(rt, dur);
            break;
        }
        case 2: { /* Fade rect out (7 args): push speed, dir, color, h, w, y, x */
            int x = pop_i(v), y = pop_i(v), w = pop_i(v), h = pop_i(v);
            int color = pop_i(v), dir = pop_i(v), speed = pop_i(v);
            (void)x; (void)y; (void)w; (void)h; (void)dir;
            float dur = (speed > 0) ? (float)speed / 60.0f : 0.25f;
            if (dur > 1.5f) dur = 1.5f;
            uint8_t c = (color == 0xFFFFFF) ? 255 : 0;
            rt->fade_r = rt->fade_g = rt->fade_b = c;
            rt->fade_visible = 1;
            rt->fade_alpha = 1.0f;
            ai6_image_blit(&rt->trans_from, 0, 0, &rt->screen, 0, 0, rt->screen_w, rt->screen_h, 0, 255);
            ai6_image_fill(&rt->trans_to, c, c, c, 255);
            rt->trans_mode = 0;
            rt->trans_prog = 0.0f;
            rt->trans_dur = dur / (float)(rt->speed_mult > 0 ? rt->speed_mult : 1);
            if (!rt->skip_mode && dur > 0.01f) rt->mode = AI6_MODE_TRANSITION;
            rt->frame_dirty = 1;
            break;
        }
        case 3: { /* Fade rect IN (6 args, reveal layers[0]): pop x, y, w, h, mode, speed */
            int x = pop_i(v), y = pop_i(v), w = pop_i(v), h = pop_i(v);
            int mode = pop_i(v), speed = pop_i(v);
            (void)x; (void)y; (void)w; (void)h; (void)mode;
            float dur = (speed > 0) ? (float)speed / 60.0f : 0.2f;
            if (dur > 1.5f) dur = 1.5f;
            start_fade_in(rt, dur);
            break;
        }
        case 4:
            ai6_vm_push_int(v, rt->fade_visible ? 1 : 0);
            break;
        default: break;
        }
        break;
    }
    case 22: { /* CFuncScript */
        char fn[128]; pop_s(v, fn, sizeof(fn));
        int mod = ai6_runtime_load_script(rt, fn);
        if (mod >= 0) {
            int is_lib = (strlen(fn) >= 4 && strcasecmp(fn + strlen(fn) - 4, ".lib") == 0);
            if (!is_lib) {
                rt->last_ckpt_valid = 0;
                rt->last_ckpt_id = 0;
            }
            if (sub == 0) ai6_vm_start(v, mod);
            else if (sub == 1 || sub == 2) ai6_vm_call_module(v, mod);
        }
        break;
    }
    case 23: { /* CFuncBackLog */
        if (sub == 0) { (void)pop_i(v); }
        else if (sub == 1) { rt->backlog_count = rt->backlog_head = 0; }
        else if (sub == 2) { /* Mark voice/speaker */ }
        else if (sub == 3) { /* Commit text to backlog */ }
        else if (sub == 4) { ai6_vm_push_int(v, rt->backlog_count); }
        else if (sub >= 5 && sub <= 7) { (void)pop_i(v); ai6_vm_push_int(v, 0); }
        break;
    }
    case 24: { /* CFuncMovie (.mov / .vsd) */
        if (rt->profile == AI6_PROFILE_KAWA2 ||
            rt->profile == AI6_PROFILE_DEBRIS ||
            rt->profile == AI6_PROFILE_GATENKEI ||
            rt->profile == AI6_PROFILE_MARO1 ||
            rt->profile == AI6_PROFILE_MARO2 ||
            rt->profile == AI6_PROFILE_MARO3 ||
            rt->profile == AI6_PROFILE_OTTO) {
            /* Late-AI6WIN CFuncMovie (AI6WIN.exe 0x4d11b0, sub 0..6):
             * 0=PlayRawVsd(1), 1=PlayMov(2: mov, entry), 2=Stop(0), 3=Wait(0)->push 0/1,
             * 4=Pause(0), 5=Resume(0), 6=ChangeEntry(1) */
            switch (sub) {
            case 0: {
                char fn[128]; pop_s(v, fn, sizeof(fn));
                ai6_audio_se_stop(rt->audio, 2);
                if (fn[0] && ai6_movie_play_vsd_direct(&rt->movie, rt->game_dir, fn, 0, 0, 0) == 0) {
                    rt_present_movie_frame(rt);
                }
                break;
            }
            case 1: {
                Ai6Value v0, v1;
                char fn[128] = "";
                int entry = 0;
                if (ai6_vm_pop(v, &v0) == 0) {
                    if (v0.str && v0.str[0]) snprintf(fn, sizeof(fn), "%.127s", v0.str);
                    else entry = v0.number;
                    ai6_val_free(&v0);
                }
                if (ai6_vm_pop(v, &v1) == 0) {
                    if (v1.str && v1.str[0] && !fn[0]) snprintf(fn, sizeof(fn), "%.127s", v1.str);
                    else if (!v1.str) entry = v1.number;
                    ai6_val_free(&v1);
                }
                ai6_audio_se_stop(rt->audio, 2);
                if (fn[0]) {
                    if (is_mov_filename(fn)) {
                        load_mov_file(rt, fn);
                        if (ai6_movie_play_entry(&rt->movie, rt->game_dir, entry) == 0) {
                            rt_present_movie_frame(rt);
                            if (rt->movie.cur_wav[0]) {
                                ai6_audio_se_play(rt->audio, 2, rt->movie.cur_wav, 0);
                            }
                        }
                    } else if (ai6_movie_play_vsd_direct(&rt->movie, rt->game_dir, fn, 0, 0, entry ? 1 : 0) == 0) {
                        rt_present_movie_frame(rt);
                    }
                }
                break;
            }
            case 2:
                ai6_movie_stop(&rt->movie);
                ai6_audio_se_stop(rt->audio, 2);
                rt->movie_wait_push = 0;
                break;
            case 3: /* Wait + push (0=completed, 1=skipped) */
                if (rt->movie.active && !rt->skip_mode) {
                    rt->movie_wait_push = 1;
                    rt->mode = AI6_MODE_MOVIE_WAIT;
                } else {
                    ai6_vm_push_int(v, 0);
                }
                break;
            case 4:
                rt->movie.paused = 1;
                ai6_audio_se_stop(rt->audio, 2);
                break;
            case 5:
                rt->movie.paused = 0;
                break;
            case 6: {
                int entry = pop_i(v);
                if (ai6_movie_change_entry(&rt->movie, entry) != 0 && rt->movie.table.count > 0) {
                    ai6_audio_se_stop(rt->audio, 2);
                    if (ai6_movie_play_entry(&rt->movie, rt->game_dir, entry) == 0) {
                        rt_present_movie_frame(rt);
                        if (rt->movie.cur_wav[0]) {
                            ai6_audio_se_play(rt->audio, 2, rt->movie.cur_wav, 0);
                        }
                    }
                }
                break;
            }
            default: break;
            }
            break;
        }
        if (rt->profile == AI6_PROFILE_WORDS_WORTH) {
            switch (sub) {
            case 0: {
                char fn[128]; pop_s(v, fn, sizeof(fn));
                ai6_audio_se_stop(rt->audio, 2);
                if (fn[0] && ai6_movie_play_vsd_direct(&rt->movie, rt->game_dir, fn, 0, 0, 0) == 0) {
                    rt_present_movie_frame(rt);
                }
                break;
            }
            case 2:
                ai6_movie_stop(&rt->movie);
                ai6_audio_se_stop(rt->audio, 2);
                break;
            case 3: /* wait/play (pop 0) */
                if (rt->movie.active && !rt->skip_mode) {
                    rt->movie_wait_push = 0;
                    rt->mode = AI6_MODE_MOVIE_WAIT;
                }
                break;
            default: break;
            }
            break;
        }
        switch (sub) {
        case 0: { /* PlayFull (vsd, loop) or Load .mov (fn, slot) */
            char fn[128]; pop_s(v, fn, sizeof(fn));
            int arg1 = pop_i(v);
            if (is_mov_filename(fn)) {
                if (arg1 >= 0 && arg1 < 4) {
                    snprintf(rt->area_names[arg1], sizeof(rt->area_names[arg1]), "%.63s", fn);
                }
                load_mov_file(rt, fn);
            } else if (fn[0]) {
                ai6_audio_se_stop(rt->audio, 2);
                if (ai6_movie_play_vsd_direct(&rt->movie, rt->game_dir, fn, 0, 0, arg1 ? 1 : 0) == 0) {
                    rt_present_movie_frame(rt);
                }
            }
            break;
        }
        case 1:
            ai6_movie_stop(&rt->movie);
            ai6_audio_se_stop(rt->audio, 2);
            rt->movie_wait_push = 0;
            break;
        case 2: /* Wait for active movie playback to finish (0 pushes; click/ESC skips) */
            if (rt->movie.active && !rt->skip_mode) {
                rt->movie_wait_push = 0;
                rt->mode = AI6_MODE_MOVIE_WAIT;
            }
            break;
        case 3: { /* Play movie (AI6WIN.exe 0x44c4d0, 5 args): video_name, audio_name, start, end, loop */
            Ai6Value v0, v1;
            char fn[128] = "";
            char aud_fn[128] = "";
            int idx = -1;
            if (ai6_vm_pop(v, &v0) == 0) {
                if (v0.str && v0.str[0]) snprintf(fn, sizeof(fn), "%.127s", v0.str);
                else idx = v0.number;
                ai6_val_free(&v0);
            }
            if (ai6_vm_pop(v, &v1) == 0) {
                if (v1.str && v1.str[0]) snprintf(aud_fn, sizeof(aud_fn), "%.127s", v1.str);
                ai6_val_free(&v1);
            }
            int start_f = pop_i(v), end_f = pop_i(v), loop_f = pop_i(v);
            ai6_audio_se_stop(rt->audio, 2);
            if (fn[0]) {
                if (is_mov_filename(fn)) {
                    load_mov_file(rt, fn);
                    idx = 0;
                } else {
                    if (ai6_movie_play_vsd_direct(&rt->movie, rt->game_dir, fn,
                                                  start_f, end_f, loop_f ? 1 : 0) == 0) {
                        if (aud_fn[0]) {
                            snprintf(rt->movie.cur_wav, sizeof(rt->movie.cur_wav), "%.127s", aud_fn);
                            ai6_audio_se_play(rt->audio, 2, aud_fn, 0);
                        }
                        rt_present_movie_frame(rt);
                    }
                }
            }
            if (idx >= 0 && ai6_movie_play_entry(&rt->movie, rt->game_dir, idx) == 0) {
                const char *wav = aud_fn[0] ? aud_fn : rt->movie.cur_wav;
                if (aud_fn[0]) {
                    snprintf(rt->movie.cur_wav, sizeof(rt->movie.cur_wav), "%.127s", aud_fn);
                }
                if (wav && wav[0]) ai6_audio_se_play(rt->audio, 2, wav, 0);
                rt_present_movie_frame(rt);
            }
            break;
        }
        case 4: { /* SetNextRange(start, end) (AI6WIN.exe 0x44c8e0) */
            int sf = pop_i(v), ef = pop_i(v);
            ai6_movie_set_next_range(&rt->movie, NULL, sf, ef, -1);
            break;
        }
        case 5: { /* SetNextRangeWithWav(wav, start, end) (AI6WIN.exe 0x44c950) */
            char wav[128]; pop_s(v, wav, sizeof(wav));
            int sf = pop_i(v), ef = pop_i(v);
            ai6_movie_set_next_range(&rt->movie, wav, sf, ef, -1);
            break;
        }
        case 6: { /* SetLoop(loop) (AI6WIN.exe 0x44ca60) */
            int lf = pop_i(v);
            ai6_movie_set_loop(&rt->movie, lf);
            break;
        }
        case 7:
            rt->movie.paused = 1;
            ai6_audio_se_stop(rt->audio, 2);
            break;
        case 8:
            rt->movie.paused = 0;
            break;
        case 9: { /* PlayMovEntry(entry, slot) (AI6WIN.exe 0x44cb20) */
            int entry = pop_i(v), slot = pop_i(v);
            ai6_audio_se_stop(rt->audio, 2);
            if (ai6_movie_play_entry(&rt->movie, rt->game_dir, entry) == 0) {
                const Ai6MovEntry *e = &rt->movie.table.entries[entry];
                if (rt->movie.cur_wav[0]) ai6_audio_se_play(rt->audio, 2, rt->movie.cur_wav, 0);
                rt_present_movie_frame(rt);
                if (e->wait_end && !rt->skip_mode) {
                    rt->movie_wait_push = 0;
                    rt->mode = AI6_MODE_MOVIE_WAIT;
                }
            } else {
                /* Defensive VSD fallback (e.g. biniku_gaiden 1巻..4巻 when external .vsd files are absent):
                 * load matching <stem>.rmt or g1[1].str (.rmt) onto layers[0] and play entry audio if available. */
                int loaded_cg = 0;
                if (entry >= 0 && entry < rt->movie.table.count) {
                    const Ai6MovEntry *e = &rt->movie.table.entries[entry];
                    if (e->vsd_name[0]) {
                        char stem[128], rmt_fn[140];
                        snprintf(stem, sizeof(stem), "%.127s", e->vsd_name);
                        char *dot = strrchr(stem, '.');
                        if (dot) *dot = 0;
                        snprintf(rmt_fn, sizeof(rmt_fn), "%.120s.rmt", stem);
                        if (ai6_runtime_load_rmt_to_layer(rt, 0, rmt_fn) == 0) {
                            loaded_cg = 1;
                        }
                    }
                    if (e->wav_name[0]) ai6_audio_se_play(rt->audio, 2, e->wav_name, e->loop);
                }
                if (!loaded_cg && slot >= 0 && slot < 4 && rt->area_names[slot][0]) {
                    char stem[128], rmt_fn[140];
                    snprintf(stem, sizeof(stem), "%.127s", rt->area_names[slot]);
                    char *dot = strrchr(stem, '.');
                    if (dot) *dot = 0;
                    snprintf(rmt_fn, sizeof(rmt_fn), "%.120s.rmt", stem);
                    if (ai6_runtime_load_rmt_to_layer(rt, 0, rmt_fn) == 0) loaded_cg = 1;
                }
                if (!loaded_cg && v->globals[1][1].str && v->globals[1][1].str[0]) {
                    const char *g1s = v->globals[1][1].str;
                    size_t gl = strlen(g1s);
                    if (gl > 4 && strcasecmp(g1s + gl - 4, ".rmt") == 0) {
                        ai6_runtime_load_rmt_to_layer(rt, 0, g1s);
                    }
                }
            }
            break;
        }
        case 10: { /* ChangeMovEntry(entry, slot) (AI6WIN.exe 0x44cf20: seamless at EC_COMPLETE) */
            int entry = pop_i(v), slot = pop_i(v); (void)slot;
            if (ai6_movie_change_entry(&rt->movie, entry) == 0) {
                const Ai6MovEntry *e = &rt->movie.table.entries[entry];
                if (e->wait_end && !rt->skip_mode) {
                    rt->movie_wait_push = 0;
                    rt->mode = AI6_MODE_MOVIE_WAIT;
                }
            } else if (rt->movie.table.count > 0 &&
                       ai6_movie_play_entry(&rt->movie, rt->game_dir, entry) == 0) {
                const Ai6MovEntry *e = &rt->movie.table.entries[entry];
                ai6_audio_se_stop(rt->audio, 2);
                if (rt->movie.cur_wav[0]) ai6_audio_se_play(rt->audio, 2, rt->movie.cur_wav, 0);
                rt_present_movie_frame(rt);
                if (e->wait_end && !rt->skip_mode) {
                    rt->movie_wait_push = 0;
                    rt->mode = AI6_MODE_MOVIE_WAIT;
                }
            }
            break;
        }
        default: break;
        }
        break;
    }
    case 25: { /* CFuncOneMes */
        if (sub == 0) { (void)pop_i(v); }
        else if (sub == 1) { memset(rt->onemes, 0, sizeof(rt->onemes)); }
        else if (sub == 2) { ai6_onemes_load(rt->save_dir, rt->onemes, sizeof(rt->onemes)); }
        else if (sub == 3) { ai6_onemes_save(rt->save_dir, rt->onemes, sizeof(rt->onemes)); }
        else if (sub == 4) {
            int bit = pop_i(v);
            if (bit >= 0 && bit < AI6_ONEMES_BITS) rt->onemes[bit >> 3] |= (uint8_t)(1u << (bit & 7));
        } else if (sub == 5) {
            int bit = pop_i(v);
            int r = (bit >= 0 && bit < AI6_ONEMES_BITS) ? ((rt->onemes[bit >> 3] >> (bit & 7)) & 1) : 0;
            ai6_vm_push_int(v, r);
        }
        break;
    }
    case 26: { /* CFuncIni (AI6WIN.exe 0x44a580 — persistent store in save_dir/ai6_user.ini) */
        if (sub == 0 || sub == 2) {
            char sec[64], key[64];
            pop_s(v, sec, sizeof(sec));
            pop_s(v, key, sizeof(key));
            Ai6Value def_val;
            if (ai6_vm_pop(v, &def_val) != 0) def_val = ai6_val_int(0);
            const Ai6IniKv *kv = ini_store_find(rt, sec, key);
            if (kv) {
                if (def_val.str || sub == 2) {
                    ai6_val_free(&def_val);
                    ai6_vm_push_str(v, kv->value);
                } else {
                    ai6_val_free(&def_val);
                    ai6_vm_push_int(v, kv->is_int ? kv->int_val : (int32_t)atoi(kv->value));
                }
            } else {
                ai6_vm_push(v, def_val);
            }
        } else if (sub == 1 || sub == 3) {
            char sec[64], key[64];
            pop_s(v, sec, sizeof(sec));
            pop_s(v, key, sizeof(key));
            Ai6Value val;
            if (ai6_vm_pop(v, &val) == 0) {
                if (val.str) ini_store_set(rt, sec, key, val.str, 0, 0);
                else ini_store_set(rt, sec, key, NULL, 1, val.number);
                ai6_val_free(&val);
                ini_store_save(rt);
            }
        }
        break;
    }
    case 27: { /* CFuncUI (wait / input poll) */
        if (sub == 0) {
            int ms = pop_i(v);
            if (ms > 0 && !rt->skip_mode) {
                rt->wait_timer_sec = (float)ms / 1000.0f;
                rt->mode = AI6_MODE_WAIT_TIMER;
            }
        } else if (sub == 1) {
            int code = pop_i(v);
            int pressed = 0;
            if (code == 256) pressed = (rt->mouse_clicked || rt->key_enter || rt->skip_mode) ? 1 : 0;
            else if (code == 257 || code == 258 || code == 259) pressed = (rt->mouse_rclicked || rt->key_cancel || rt->key_ctrl || rt->skip_mode) ? 1 : 0;
            ai6_vm_push_int(v, pressed);
        }
        break;
    }
    case 28: { /* CFuncSave / PC SaveData%03u.dat (AI6WIN.exe 0x4d06e0, sub 0..11) */
        switch (sub) {
        case 0: { /* Write SaveData%03u.dat (skip overwriting populated slots from flagini.mes) */
            int slot = pop_i(v);
            if (slot >= 0 && slot <= 101) {
                if (v->module >= 0 && (unsigned)v->module < v->module_count &&
                    strcasecmp(v->modules[v->module].name, "flagini.mes") == 0 &&
                    ai6_save_slot_exists(rt->save_dir, slot)) {
                    break;
                }
                ai6_savedata_write(rt->save_dir, slot, &rt->savedata);
            }
            break;
        }
        case 1: { /* Read SaveData%03u.dat */
            int slot = pop_i(v);
            if (slot >= 0 && slot <= 101) {
                ai6_savedata_clear(&rt->savedata);
                ai6_savedata_clear(&rt->ckpt_savedata);
                if (ai6_savedata_read(rt->save_dir, slot, &rt->savedata) == 0) {
                    ai6_savedata_copy(&rt->ckpt_savedata, &rt->savedata);
                }
            }
            break;
        }
        case 2: { /* Get(id, cat, g1_dst) -> pop g1_dst, cat, id; push 1 if found else 0 */
            int g1_dst = pop_i(v);
            uint16_t cat = (uint16_t)pop_i(v);
            uint16_t id  = (uint16_t)pop_i(v);
            const Ai6SaveDataEntry *e = ai6_savedata_get(&rt->savedata, cat, id);
            if (e) {
                for (uint32_t i = 0; i < e->val_count; i++) {
                    if (g1_dst >= 0 && (unsigned)g1_dst + i < AI6_VM_GLOBALS_CAP) {
                        unsigned idx = (unsigned)g1_dst + i;
                        ai6_val_free(&v->globals[1][idx]);
                        v->globals[1][idx] = ai6_val_dup(&e->vals[i]);
                        if (idx + 1u > v->global_count[1]) v->global_count[1] = idx + 1u;
                    }
                }
                ai6_vm_push_int(v, 1);
            } else {
                ai6_vm_push_int(v, 0);
            }
            break;
        }
        case 3: { /* ListIds(cat, g1_dst) -> pop g1_dst, cat; write ids into g1[g1_dst..], push count */
            int g1_dst = pop_i(v);
            uint16_t cat = (uint16_t)pop_i(v);
            uint16_t ids[256];
            uint32_t cnt = ai6_savedata_list_ids(&rt->savedata, cat, ids, 256u);
            uint32_t wcnt = cnt < 256u ? cnt : 256u;
            for (uint32_t i = 0; i < wcnt; i++) {
                if (g1_dst >= 0 && (unsigned)g1_dst + i < AI6_VM_GLOBALS_CAP) {
                    unsigned idx = (unsigned)g1_dst + i;
                    ai6_val_free(&v->globals[1][idx]);
                    v->globals[1][idx] = ai6_val_int((int32_t)ids[i]);
                    if (idx + 1u > v->global_count[1]) v->global_count[1] = idx + 1u;
                }
            }
            ai6_vm_push_int(v, (int32_t)wcnt);
            break;
        }
        case 4: { /* Set(id, cat, count, g1_src) -> pop g1_src, count, cat, id */
            int g1_src = pop_i(v);
            int cnt    = pop_i(v);
            uint16_t cat = (uint16_t)pop_i(v);
            uint16_t id  = (uint16_t)pop_i(v);
            if (cnt >= 0 && cnt <= 256 && g1_src >= 0 && (unsigned)(g1_src + cnt) <= AI6_VM_GLOBALS_CAP) {
                ai6_savedata_set(&rt->savedata, cat, id, &v->globals[1][g1_src], (uint32_t)cnt);
            }
            break;
        }
        case 5: { /* Delete(id, cat) -> pop cat, id */
            uint16_t cat = (uint16_t)pop_i(v);
            uint16_t id  = (uint16_t)pop_i(v);
            ai6_savedata_delete(&rt->savedata, cat, id);
            break;
        }
        case 6: { /* DeleteCat(cat) -> pop cat */
            uint16_t cat = (uint16_t)pop_i(v);
            ai6_savedata_delete_cat(&rt->savedata, cat);
            break;
        }
        case 7: /* ClearAll */
            ai6_savedata_clear(&rt->savedata);
            ai6_savedata_clear(&rt->ckpt_savedata);
            break;
        case 8: { /* Save script call stack to cat=0xFFFF */
            uint32_t ckpt = (uint32_t)v->globals[0][48].number;
            const char *sname = (v->module >= 0 && (unsigned)v->module < v->module_count)
                                ? v->modules[v->module].name : "";
            savedata_write_script_stack(rt, &rt->savedata, sname, ckpt);
            break;
        }
        case 9: /* Restore caller script call stack from cat=0xFFFF */
            savedata_restore_caller_stack(rt, &rt->savedata);
            break;
        case 10: { /* Resume current script IP to checkpoint saved in cat=0xFFFF (or g0[48]) */
            uint32_t ckpt = (uint32_t)v->globals[0][48].number;
            for (uint32_t i = 0; i < rt->savedata.count; i++) {
                const Ai6SaveDataEntry *e = &rt->savedata.entries[i];
                if ((uint16_t)(e->key >> 16) == 0xFFFFu && e->val_count >= 3u &&
                    !e->vals[2].str && e->vals[2].number != 0) {
                    ckpt = (uint32_t)e->vals[1].number;
                    break;
                }
            }
            size_t target_ip = 0;
            if (v->module >= 0 && ai6_vm_checkpoint_offset(v, v->module, ckpt, &target_ip) == 0) {
                v->ip = target_ip;
                rt->last_ckpt_id = ckpt;
                rt->last_ckpt_valid = 1;
            }
            break;
        }
        case 11: /* Opcode 0x19 checkpoint: update checkpoint metadata & snapshot working savedata */
            rt->last_ckpt_id = (uint32_t)v->globals[0][48].number;
            if (v->module >= 0 && (unsigned)v->module < v->module_count &&
                v->modules[v->module].checkpoint_count > 0 &&
                ai6_save_is_valid_script_name(v->modules[v->module].name)) {
                rt->last_ckpt_valid = 1;
                snprintf(rt->last_ckpt_script, sizeof(rt->last_ckpt_script), "%.127s",
                         v->modules[v->module].name);
                ai6_savedata_copy(&rt->ckpt_savedata, &rt->savedata);
            }
            break;
        default: break;
        }
        break;
    }
    case 29: { /* CFuncWait (AI6WIN.exe 0x451f10: sub 0/1 pop 2) */
        if (sub == 0 || sub == 1) {
            int a = pop_i(v), b = pop_i(v);
            int ms = (a > 0) ? a : (b > 0 ? b : 0);
            if (ms > 0 && ms <= 10000 && !rt->skip_mode) {
                rt->wait_timer_sec = (float)ms / 1000.0f;
                rt->mode = AI6_MODE_WAIT_TIMER;
            }
        }
        break;
    }
    case 30: { /* CFuncTrans: crossfade layers[1] -> layers[0] */
        if (sub == 0) {
            int speed = pop_i(v);
            float dur = (speed > 0) ? (float)speed / 60.0f : 0.2f;
            if (dur > 1.5f) dur = 1.5f;
            rt->fade_visible = 0;
            rt->fade_alpha = 0.0f;
            start_transition(rt, 0, dur);
        } else if (sub == 1) {
            int x = pop_i(v), y = pop_i(v), w = pop_i(v), h = pop_i(v);
            int mode = pop_i(v), speed = pop_i(v);
            (void)x; (void)y; (void)w; (void)h; (void)mode;
            float dur = (speed > 0) ? (float)speed / 60.0f : 0.3f;
            if (dur > 1.5f) dur = 1.5f;
            rt->fade_visible = 0;
            rt->fade_alpha = 0.0f;
            start_transition(rt, rt->trans_mask ? 3 : 0, dur);
        } else if (sub == 3) { /* AI6WIN.exe 0x451070: pop 1 */
            (void)pop_i(v);
        }
        break;
    }
    case 31:
        handle_exec_syscall(rt, sub);
        break;
    case 32: { /* CFunc3D overlay fade */
        if (rt->profile == AI6_PROFILE_WORDS_WORTH) {
            if (sub == 1) { rt->frame_dirty = 1; }
            else if (sub == 2) { pop_discard(v, 1); rt->frame_dirty = 1; }
            break;
        }
        if (sub == 0) {
            rt->map3d_visible = 0;
            if (!rt->fade_visible) rt->fade_alpha = 0.0f;
            rt->frame_dirty = 1;
        } else if (sub == 1) {
            rt->frame_dirty = 1;
        } else if (sub == 2 || sub == 3) {
            int steps = pop_i(v);
            float dur = (steps > 0) ? (float)steps / 60.0f : 0.25f;
            if (dur > 1.5f) dur = 1.5f;
            int rendered_3d = 0;
            if (sub == 3) {
                if (rt->map3d.loaded) {
                    ai6_3dmap_set_tod_and_alt(&rt->map3d, get_3d_tod_mode(rt), rt->map3d.alt_tex,
                                              &rt->layer_arc, rt_zip(rt));
                    ai6_3dmap_render(&rt->map3d, &rt->layers[1], rt->font, rt->encoding);
                    rendered_3d = 1;
                } else if (rt->layers[2].bgra) {
                    ai6_image_blit(&rt->layers[1], 0, 0, &rt->layers[2], 0, 0, rt->screen_w, rt->screen_h, 0, 255);
                }
            }
            rt->fade_visible = 0;
            rt->fade_alpha = 0.0f;
            start_transition(rt, 0, dur);
            if (rendered_3d) {
                rt->map3d_visible = 1;
                rt->last_bg_rmt[0] = 0;
            }
        }
        break;
    }
    default:
        if (rt->unhandled_sc_count < 32) {
            rt->unhandled_sc_count++;
            log_msg("[ai6] Unhandled syscall %d sub=%d (ignored)", sc, sub);
        }
        break;
    }
}

static int vm_next_is_text(const Ai6Vm *v) {
    if (!v || v->module < 0 || (unsigned)v->module >= v->module_count) return 0;
    const Ai6Module *m = &v->modules[v->module];
    size_t p = v->ip;
    for (int guard = 0; guard < 8 && p < m->code_size; guard++) {
        uint8_t op = m->code[p];
        if (op == 0x0a || op == 0x0b) return 1;
        if (op == 0x1b) {
            if (m->code_size - p < 2u) return 0;
            p += 2u;
            continue;
        }
        if (op == 0x1c || op == 0x1d || (op >= 0xfa && op <= 0xfd)) {
            p += 1u;
            continue;
        }
        return 0;
    }
    return 0;
}

static void handle_vm_text(Ai6Runtime *rt) {
    const char *raw_txt = rt->vm->text_ptr;
    if (!raw_txt || !raw_txt[0]) return;

    Ai6Encoding tenc = rt->encoding;
    const char *txt = rt_translate_text(rt, raw_txt, (uint32_t)(rt->vm->instruction_ip + 1u), 1, &tenc);
    if (!txt || !txt[0]) return;
    size_t tlen = strlen(txt);

    /* Parse optional 【...】, 〈...〉, or ［...］ speaker prefix cleanly without eating following text */
    int standalone_speaker = 0;
    {
        size_t p = 0;
        uint32_t first_cp = ai6_decode_next(txt, tlen, &p, tenc);
        if (first_cp == 0x3010u || first_cp == 0x3008u || first_cp == 0xFF3Bu) { /* '【', '〈', or '［' */
            uint32_t close_cp = (first_cp == 0x3010u) ? 0x3011u
                              : (first_cp == 0x3008u) ? 0x3009u : 0xFF3Du;
            size_t inner_start = p;
            size_t inner_end = 0;
            size_t close_end = 0;
            int found_close = 0;
            int chars = 0;
            while (p < tlen && chars < 32) {
                size_t before = p;
                uint32_t cp = ai6_decode_next(txt, tlen, &p, tenc);
                if (cp == 0) break;
                if (cp == close_cp) { /* '】', '〉', or '］' */
                    inner_end = before;
                    close_end = p;
                    found_close = 1;
                    break;
                }
                chars++;
            }
            if (found_close && inner_end > inner_start) {
                size_t slen = inner_end - inner_start;
                if (slen >= sizeof(rt->cur_speaker)) slen = sizeof(rt->cur_speaker) - 1u;
                memcpy(rt->cur_speaker, txt + inner_start, slen);
                rt->cur_speaker[slen] = 0;

                /* Check if anything non-whitespace follows closing bracket */
                size_t rest = close_end;
                int has_trailing = 0;
                while (rest < tlen) {
                    uint32_t cp = ai6_decode_next(txt, tlen, &rest, tenc);
                    if (cp == 0) break;
                    if (cp != ' ' && cp != '\t' && cp != '\r' && cp != '\n' && cp != 0x3000u) {
                        has_trailing = 1;
                        break;
                    }
                }
                if (!has_trailing && rt->cur_text_len == 0 && vm_next_is_text(rt->vm)) {
                    standalone_speaker = 1;
                }
            }
        }
    }

    /* Handle encoding consistency when appending multiple lines (e.g. gatenkei SF-Express mixed lines) */
    char utf8_in[2048];
    const char *append_ptr = txt;
    size_t append_len = tlen;
    if (rt->cur_text_len == 0) {
        rt->cur_text_enc = tenc;
    } else if (rt->cur_text_enc != tenc) {
        if (rt->cur_text_enc != AI6_ENC_UTF8) {
            char tmp_u8[2048];
            size_t n0 = ai6_to_utf8(rt->cur_text, rt->cur_text_len, rt->cur_text_enc, tmp_u8, sizeof(tmp_u8));
            memcpy(rt->cur_text, tmp_u8, n0 + 1u);
            rt->cur_text_len = n0;
            rt->cur_text_enc = AI6_ENC_UTF8;
        }
        if (tenc != AI6_ENC_UTF8) {
            append_len = ai6_to_utf8(txt, tlen, tenc, utf8_in, sizeof(utf8_in));
            append_ptr = utf8_in;
        }
    }

    /* Append to current message buffer (never eating speaker or dialogue text) */
    if (rt->cur_text_len > 0 && !rt->inline_value_appended && rt->cur_text_len + 2 < sizeof(rt->cur_text)) {
        rt->cur_text[rt->cur_text_len++] = '\n';
        rt->cur_text[rt->cur_text_len] = 0;
    }
    rt->inline_value_appended = 0;
    size_t avail = sizeof(rt->cur_text) - 1 - rt->cur_text_len;
    size_t cp_len = append_len < avail ? append_len : avail;
    memcpy(rt->cur_text + rt->cur_text_len, append_ptr, cp_len);
    rt->cur_text_len += cp_len;
    rt->cur_text[rt->cur_text_len] = 0;

    if (standalone_speaker) {
        /* Immediately continue into the following dialogue text without pausing for an extra click */
        rt->msg_visible = 1;
        rt->frame_dirty = 1;
        return;
    }

    if ((ai6_ai_capture_is_enabled() || ai6_ai_inject_is_enabled()) && rt->cur_text_len > 0) {
        Ai6Encoding eff_enc = (rt->cur_text_enc == AI6_ENC_AUTO)
            ? ai6_detect_text_encoding(rt->cur_text, rt->cur_text_len, rt->encoding)
            : rt->cur_text_enc;
        char utf8_buf[2048];
        size_t ulen = ai6_to_utf8(rt->cur_text, rt->cur_text_len, eff_enc, utf8_buf, sizeof(utf8_buf));
        if (ulen > 0) {
            if (ai6_ai_capture_is_enabled()) {
                ai6_ai_capture_push('F', utf8_buf);
            }
            if (ai6_ai_inject_is_enabled()) {
                int cache_only = (rt->skip_mode || rt->key_ctrl) ? 1 : 0;
                if (!cache_only) {
                    ai6_ai_prefetch_upcoming(rt);
                }
                char translated[sizeof(rt->cur_text)];
                int waited_ms = 0;
                if (ai6_ai_translate_utf8(utf8_buf, cache_only, ai6_translate_abort_cb, rt,
                                          translated, sizeof(translated), &waited_ms) &&
                    translated[0]) {
                    size_t tr_len = strlen(translated);
                    if (tr_len >= sizeof(rt->cur_text)) tr_len = sizeof(rt->cur_text) - 1u;
                    memcpy(rt->cur_text, translated, tr_len);
                    rt->cur_text[tr_len] = '\0';
                    rt->cur_text_len = tr_len;
                    rt->cur_text_enc = AI6_ENC_UTF8;
                    rt->cur_text_cache_len = 0;

                    char spk_u8[sizeof(rt->cur_speaker)];
                    if (ai6_ai_parse_speaker_prefix(rt->cur_text, rt->cur_text_len, AI6_ENC_UTF8,
                                                    spk_u8, sizeof(spk_u8), NULL)) {
                        snprintf(rt->cur_speaker, sizeof(rt->cur_speaker), "%s", spk_u8);
                    } else if (rt->cur_speaker[0] && eff_enc != AI6_ENC_UTF8) {
                        ai6_to_utf8(rt->cur_speaker, strlen(rt->cur_speaker), eff_enc,
                                    spk_u8, sizeof(spk_u8));
                        snprintf(rt->cur_speaker, sizeof(rt->cur_speaker), "%s", spk_u8);
                    }
                }
                if (waited_ms >= 20) {
                    ai6_translate_flush_stale_input(rt);
                }
            }
        }
    }

    push_backlog(rt, rt->cur_speaker, rt->cur_text, rt->cur_voice, rt->cur_text_enc);
    rt->cur_voice[0] = 0;
    rt->msg_visible = 1;
    rt->text_reveal_chars = (rt->skip_mode || rt->msg_speed >= 95) ? 99999.0f : 0.0f;
    rt->auto_timer = 0.0f;
    rt->mode = AI6_MODE_WAIT_CLICK;
    rt->frame_dirty = 1;
}

static void step_vm(Ai6Runtime *rt) {
    if (!rt || !rt->vm) return;
    for (int iter = 0; iter < 512 && rt->mode == AI6_MODE_RUNNING; iter++) {
        unsigned prev_sd = rt->vm->script_depth;
        Ai6VmStatus st = ai6_vm_run(rt->vm, 256);
        if (rt->vm->script_depth < prev_sd) {
            rt->last_ckpt_valid = 0;
            rt->last_ckpt_id = 0;
        }
        if (st == AI6_VM_SYSCALL) {
            ai6_vm_resume(rt->vm);
            dispatch_syscall(rt);
            if (rt->mode == AI6_MODE_TITLE || rt->mode == AI6_MODE_CHOICE ||
                rt->mode == AI6_MODE_AREA_SELECT || rt->mode == AI6_MODE_3DMAP) {
                rt->vm_err_streak = 0;
            }
        } else if (st == AI6_VM_TEXT) {
            rt->vm_err_streak = 0;
            handle_vm_text(rt);
            ai6_vm_resume(rt->vm);
        } else if (st == AI6_VM_YIELD) {
            ai6_vm_resume(rt->vm);
            /* If we have active text or need a frame break, stop for this frame */
            break;
        } else if (st == AI6_VM_BUDGET) {
            ai6_vm_resume(rt->vm);
        } else if (st == AI6_VM_DONE) {
            /* Persist global flags before restarting main/startup script (prevents non-Biniku endings
             * that terminate via OP_END from losing flags when startup clears game variables). */
            ai6_save_merge_global(rt->save_dir, rt->vm);
            ai6_onemes_save(rt->save_dir, rt->onemes, sizeof(rt->onemes));
            ai6_savedata_clear(&rt->savedata);
            ai6_savedata_clear(&rt->ckpt_savedata);
            rt->last_ckpt_valid = 0;
            rt->last_ckpt_id = 0;
            rt->last_ckpt_script[0] = 0;
            /* Script ended -> return to open.mes (kawa2), main.mes, or startup script */
            int m = -1;
            if (rt->profile == AI6_PROFILE_KAWA2 && ai6_vm_find_module(rt->vm, "liblary.lib") >= 0) {
                m = ai6_runtime_load_script(rt, "open.mes");
            }
            if (m < 0) m = ai6_runtime_load_script(rt, "main.mes");
            if (m < 0 && rt->startup_script[0]) m = ai6_runtime_load_script(rt, rt->startup_script);
            if (m >= 0) ai6_vm_start(rt->vm, m);
            else rt->mode = AI6_MODE_QUIT;
            break;
        } else if (st == AI6_VM_ERROR) {
            rt->vm_err_streak++;
            log_crash_diag_rt("VM ERROR (#%d): %s [sp=%u last_sc=%d]",
                              rt->vm_err_streak, rt->vm->error, rt->vm->sp, rt->vm->syscall_id);
            snprintf(rt->status_msg, sizeof(rt->status_msg), "VM Error: %.240s", rt->vm->error);
            if (rt->vm_err_streak >= 3) {
                log_crash_diag_rt("Consecutive VM error limit (%d) reached; halting script loop", rt->vm_err_streak);
                rt->fatal_error = 1;
                rt->mode = AI6_MODE_QUIT;
                break;
            }
            /* Recover to startup_script if lib funcs are not initialized yet, else main.mes first */
            int has_funcs = 0;
            for (unsigned fi = 0; fi < AI6_VM_MAX_FUNCS; fi++) {
                if (rt->vm->functions[fi].valid) { has_funcs = 1; break; }
            }
            int m = -1;
            if (has_funcs) {
                m = ai6_runtime_load_script(rt, "main.mes");
                if (m < 0 && rt->startup_script[0]) m = ai6_runtime_load_script(rt, rt->startup_script);
            } else {
                if (rt->startup_script[0]) m = ai6_runtime_load_script(rt, rt->startup_script);
                if (m < 0) m = ai6_runtime_load_script(rt, "main.mes");
            }
            if (m >= 0) ai6_vm_start(rt->vm, m);
            else { rt->fatal_error = 1; rt->mode = AI6_MODE_QUIT; }
            break;
        }
    }
}

static void blit_scaled_letterbox(Ai6Image *dst, const Ai6Image *src) {
    if (!dst || !dst->bgra || !src || !src->bgra ||
        dst->w <= 0 || dst->h <= 0 || src->w <= 0 || src->h <= 0) return;
    if (src->w == dst->w && src->h == dst->h) {
        ai6_image_blit(dst, 0, 0, src, 0, 0, src->w, src->h, 0, 255);
        return;
    }
    double sx = (double)dst->w / (double)src->w;
    double sy = (double)dst->h / (double)src->h;
    double sc = (sx < sy) ? sx : sy;
    int out_w = (int)((double)src->w * sc + 0.5);
    int out_h = (int)((double)src->h * sc + 0.5);
    if (out_w < 1) out_w = 1; else if (out_w > dst->w) out_w = dst->w;
    if (out_h < 1) out_h = 1; else if (out_h > dst->h) out_h = dst->h;
    int ox = (dst->w - out_w) / 2;
    int oy = (dst->h - out_h) / 2;

    if (out_w < dst->w || out_h < dst->h) {
        ai6_image_fill(dst, 0, 0, 0, 255);
    }
    uint32_t step_x = (uint32_t)(((uint64_t)src->w << 16) / (uint64_t)out_w);
    uint32_t step_y = (uint32_t)(((uint64_t)src->h << 16) / (uint64_t)out_h);
    uint32_t max_sx = (uint32_t)(src->w - 1);
    uint32_t max_sy = (uint32_t)(src->h - 1);
    uint32_t ay = 0;
    for (int y = 0; y < out_h; y++, ay += step_y) {
        uint32_t src_y = ay >> 16;
        if (src_y > max_sy) src_y = max_sy;
        const uint8_t *sr = src->bgra + (size_t)src_y * (size_t)src->w * 4u;
        uint8_t *dr = dst->bgra + ((size_t)(oy + y) * (size_t)dst->w + (size_t)ox) * 4u;
        uint32_t ax = 0;
        for (int x = 0; x < out_w; x++, ax += step_x, dr += 4) {
            uint32_t src_x = ax >> 16;
            if (src_x > max_sx) src_x = max_sx;
            const uint8_t *sp = sr + (size_t)src_x * 4u;
            dr[0] = sp[0]; dr[1] = sp[1]; dr[2] = sp[2]; dr[3] = 255;
        }
    }
}

static void rt_present_movie_frame(Ai6Runtime *rt) {
    if (!rt || !rt->movie.bgra || !rt->layers[0].bgra) return;
    if (rt->movie.width == rt->layers[0].w && rt->movie.height == rt->layers[0].h) {
        memcpy(rt->layers[0].bgra, rt->movie.bgra,
               (size_t)rt->layers[0].w * (size_t)rt->layers[0].h * 4u);
    } else {
        Ai6Image mf = { 0, 0, rt->movie.width, rt->movie.height, rt->movie.bgra };
        blit_scaled_letterbox(&rt->layers[0], &mf);
    }
    rt->map3d_visible = 0;
    rt->frame_dirty = 1;
}

void ai6_runtime_step_vm(Ai6Runtime *rt) {
    step_vm(rt);
}

int ai6_runtime_tick(Ai6Runtime *rt, uint32_t dt_ms) {
    if (!rt) return -1;
    if (dt_ms > 100) dt_ms = 100;
    rt->tick_ms += dt_ms;
    float dt_sec = (float)dt_ms / 1000.0f;

    /* Update movie player & .ax animation */
    if (rt->movie.active) {
        int mrc = ai6_movie_update(&rt->movie, (double)dt_sec);
        int debris_inline_movie = (rt->profile == AI6_PROFILE_DEBRIS &&
            (rt->mode == AI6_MODE_MOVIE_VIEW ||
             (rt->mode == AI6_MODE_CG_GALLERY && rt->debris_cg_end_playing)));
        char trig_wav[128];
        if (!debris_inline_movie &&
            ai6_movie_take_wav_trigger(&rt->movie, trig_wav, sizeof(trig_wav))) {
            ai6_audio_se_play(rt->audio, 2, trig_wav, 0);
        }
        if (debris_inline_movie) {
            (void)ai6_movie_take_wav_trigger(&rt->movie, NULL, 0);
            if (mrc == 1) {
                rt->frame_dirty = 1;
            } else if (mrc == 2) {
                ai6_movie_stop(&rt->movie);
                if (rt->mode == AI6_MODE_CG_GALLERY && rt->debris_cg_end_playing) {
                    rt->debris_cg_end_playing = 0;
                    rt->debris_cg_view_stage = 1;
                    ai6_audio_se_play(rt->audio, 0, "se_fuurin.wav", 1);
                    rt->frame_dirty = 1;
                }
            }
        } else if (mrc == 1 && rt->movie.bgra && rt->layers[0].bgra) {
            rt_present_movie_frame(rt);
        } else if (mrc == 2) {
            ai6_movie_stop(&rt->movie);
            ai6_audio_se_stop(rt->audio, 2);
            rt->frame_dirty = 1;
        }
    }
    if (rt->audio && (rt->tick_ms / 500u) != ((rt->tick_ms - dt_ms) / 500u)) {
        ai6_audio_reap_stopped(rt->audio);
    }
    /* Exact AI6WIN.exe CMsgTaskList::Update (0x464364 Biniku / 0x4d669d Debris):
     * 15 ms threshold (>=16 ms per tick, single step per update without catch-up burst). */
    if (rt->ax.data && (rt->ax_is_char || (rt->mode != AI6_MODE_TRANSITION && !rt->fade_visible))) {
        rt->ax.accum_ms += dt_ms;
        if (rt->ax.accum_ms >= 16) {
            rt->ax.accum_ms = 0;
            ai6_ax_tick(&rt->ax, ax_draw_callback, rt);
        }
    }
    if (rt->shake_frames > 0) {
        rt->shake_frames--;
        if (rt->shake_frames == 0) rt->shake_x = rt->shake_y = 0;
        rt->frame_dirty = 1;
    }

    /* Update modal state / VM */
    if (rt->mode == AI6_MODE_RUNNING) {
        step_vm(rt);
    } else if (rt->mode == AI6_MODE_WAIT_TIMER) {
        rt->wait_timer_sec -= dt_sec * (float)(rt->speed_mult > 0 ? rt->speed_mult : 1);
        if (rt->wait_timer_sec <= 0.0f || rt->mouse_clicked || rt->key_enter || rt->key_ctrl || rt->skip_mode) {
            rt->wait_timer_sec = 0.0f;
            /* P1-5: consume click/enter so it doesn't skip the next modal dialogue/title */
            rt->mouse_clicked = 0;
            rt->key_enter = 0;
            rt->mode = AI6_MODE_RUNNING;
            step_vm(rt);
        }
    } else if (rt->mode == AI6_MODE_MOVIE_WAIT) {
        int skipped = (rt->mouse_clicked || rt->mouse_rclicked ||
                       rt->key_enter || rt->key_cancel || rt->skip_mode);
        if (!rt->movie.active || skipped) {
            if (rt->movie.active) {
                ai6_movie_stop(&rt->movie);
                ai6_audio_se_stop(rt->audio, 2);
            }
            if (rt->movie_wait_push) {
                ai6_vm_push_int(rt->vm, skipped ? 1 : 0);
                rt->movie_wait_push = 0;
            }
            rt->mouse_clicked = 0;
            rt->mouse_rclicked = 0;
            rt->key_enter = 0;
            rt->key_cancel = 0;
            rt->mode = AI6_MODE_RUNNING;
            step_vm(rt);
        }
    } else if (rt->mode == AI6_MODE_TRANSITION) {
        rt->trans_prog += dt_sec / (rt->trans_dur > 0.01f ? rt->trans_dur : 0.01f);
        rt->frame_dirty = 1;
        if (rt->trans_prog >= 1.0f || rt->mouse_clicked || rt->key_enter || rt->skip_mode) {
            rt->trans_prog = 1.0f;
            ai6_image_blit(&rt->screen, 0, 0, &rt->trans_to, 0, 0, rt->screen_w, rt->screen_h, 0, 255);
            rt->screen_dirty = 1;
            /* P1-5: consume click/enter so it doesn't leak into the next dialogue/title */
            rt->mouse_clicked = 0;
            rt->key_enter = 0;
            rt->mode = AI6_MODE_RUNNING;
            step_vm(rt);
        }
    }

    /* Render & handle interactive UI modes */
    ai6_ui_update_and_draw(rt, dt_sec);

    /* Clear single-frame edge triggers */
    rt->mouse_moved = 0;
    rt->mouse_clicked = 0;
    rt->mouse_rclicked = 0;
    rt->wheel_delta = 0;
    rt->key_enter = 0;
    rt->key_cancel = 0;
    rt->key_up = rt->key_down = rt->key_left = rt->key_right = 0;

    return (rt->mode == AI6_MODE_QUIT) ? 1 : 0;
}

/* ---- Input & External Controls ---- */

void ai6_runtime_mouse_move(Ai6Runtime *rt, int x, int y) {
    if (!rt) return;
    if (x != rt->mouse_x || y != rt->mouse_y) {
        rt->mouse_moved = 1;
    }
    rt->mouse_x = x;
    rt->mouse_y = y;
}

void ai6_runtime_mouse_button(Ai6Runtime *rt, int button, int down, int x, int y) {
    if (!rt) return;
    if (x != rt->mouse_x || y != rt->mouse_y) {
        rt->mouse_moved = 1;
    }
    rt->mouse_x = x;
    rt->mouse_y = y;
    if (button == 1) {
        if (down && !rt->mouse_down) rt->mouse_clicked = 1;
        if (down != rt->mouse_down) rt->frame_dirty = 1;
        rt->mouse_down = down;
    } else if (button == 3 && down) {
        rt->mouse_rclicked = 1;
    }
}

void ai6_runtime_mouse_wheel(Ai6Runtime *rt, int delta_y) {
    if (rt) rt->wheel_delta += delta_y;
}

void ai6_runtime_key(Ai6Runtime *rt, int sdl_keycode, int down) {
    if (!rt) return;
    if (sdl_keycode == SDLK_LCTRL || sdl_keycode == SDLK_RCTRL) {
        rt->key_ctrl = down;
        return;
    }
    if (!down) return;
    switch (sdl_keycode) {
    case SDLK_RETURN: case SDLK_SPACE: case SDLK_z: rt->key_enter = 1; break;
    case SDLK_ESCAPE: case SDLK_x: case SDLK_BACKSPACE: rt->key_cancel = 1; break;
    case SDLK_UP:    case SDLK_w: rt->key_up = 1; break;
    case SDLK_DOWN:  case SDLK_s: rt->key_down = 1; break;
    case SDLK_LEFT:  case SDLK_a: rt->key_left = 1; break;
    case SDLK_RIGHT: case SDLK_d: rt->key_right = 1; break;
    case SDLK_PAGEUP:   rt->wheel_delta += 2; break;
    case SDLK_PAGEDOWN: rt->wheel_delta -= 2; break;
    case SDLK_F5: ai6_runtime_quick_save(rt); break;
    case SDLK_F9: ai6_runtime_quick_load(rt); break;
    case SDLK_TAB: ai6_runtime_toggle_skip(rt); break;
    default: break;
    }
}

void ai6_runtime_toggle_skip(Ai6Runtime *rt) { if (rt) { rt->skip_mode = !rt->skip_mode; if (rt->skip_mode) rt->auto_mode = 0; rt->frame_dirty = 1; } }
void ai6_runtime_toggle_auto(Ai6Runtime *rt) { if (rt) { rt->auto_mode = !rt->auto_mode; if (rt->auto_mode) rt->skip_mode = 0; rt->frame_dirty = 1; } }
void ai6_runtime_set_skip(Ai6Runtime *rt, int enable) { if (rt) { rt->skip_mode = enable ? 1 : 0; if (rt->skip_mode) rt->auto_mode = 0; rt->frame_dirty = 1; } }
void ai6_runtime_set_auto(Ai6Runtime *rt, int enable) { if (rt) { rt->auto_mode = enable ? 1 : 0; if (rt->auto_mode) rt->skip_mode = 0; rt->frame_dirty = 1; } }
void ai6_runtime_set_speed(Ai6Runtime *rt, int mult) { if (rt) rt->speed_mult = (mult < 1 ? 1 : mult > 4 ? 4 : mult); }

static int is_script_modal_overlay(const Ai6Runtime *rt) {
    if (!rt) return 1;
    if (rt->mode == AI6_MODE_QUIT) return 1;
    if (rt->mode == AI6_MODE_CONFIG && rt->config_from_script) return 1;
    if (rt->mode == AI6_MODE_SAVE_LOAD && rt->sl_from_title != 0) return 1;
    return 0;
}

void ai6_runtime_open_backlog(Ai6Runtime *rt) {
    if (!rt || rt->mode == AI6_MODE_BACKLOG || is_script_modal_overlay(rt)) return;
    if (!is_overlay_mode(rt->mode)) rt->prev_mode = rt->mode;
    rt->backlog_scroll = 0;
    rt->mode = AI6_MODE_BACKLOG;
    rt->frame_dirty = 1;
}

void ai6_runtime_open_save(Ai6Runtime *rt, int is_save) {
    if (!rt || is_script_modal_overlay(rt)) return;
    if (!is_overlay_mode(rt->mode)) rt->prev_mode = rt->mode;
    rt->sl_is_save = is_save ? 1 : 0;
    rt->sl_from_title = 0;
    rt->sl_hover = 0;
    rt->sl_cache_valid = 0;
    ai6_ui_invalidate_sl_thumbs(rt);
    rt->mode = AI6_MODE_SAVE_LOAD;
    rt->frame_dirty = 1;
}

void ai6_runtime_open_config(Ai6Runtime *rt) {
    if (!rt || rt->mode == AI6_MODE_CONFIG || is_script_modal_overlay(rt)) return;
    if (!is_overlay_mode(rt->mode)) rt->prev_mode = rt->mode;
    rt->config_from_script = 0;
    rt->mode = AI6_MODE_CONFIG;
    rt->frame_dirty = 1;
}

void ai6_runtime_quick_save(Ai6Runtime *rt) {
    if (!rt) return;
    if (ai6_runtime_save_slot(rt, AI6_SAVE_QUICKSAVE_SLOT) == 0) {
        set_status_toast(rt, "快速存档已保存");
    }
}

void ai6_runtime_quick_load(Ai6Runtime *rt) {
    if (!rt) return;
    if (ai6_runtime_load_slot(rt, AI6_SAVE_QUICKSAVE_SLOT) == 0) {
        set_status_toast(rt, "快速读档完成");
    } else {
        set_status_toast(rt, "尚无快速存档");
    }
}

void ai6_runtime_return_title(Ai6Runtime *rt) {
    if (!rt || !rt->vm) return;
    ai6_save_merge_global(rt->save_dir, rt->vm);
    ai6_movie_stop(&rt->movie);
    rt->movie_wait_push = 0;
    rt->frame_dirty = 1;
    rt->screen_dirty = 1;
    rt->ui_last_mode = -1;
    ai6_audio_bgm_stop(rt->audio);
    for (int ch = 0; ch < AI6_SE_CHANNELS; ch++) {
        ai6_audio_se_stop(rt->audio, ch);
    }
    ai6_audio_voice_stop(rt->audio);
    ai6_3dmap_unload(&rt->map3d);
    rt->map3d_visible = 0;
    char_clear_all(rt);
    sprites_clear_all(rt);
    for (int i = 0; i < AI6_MAX_LAYERS; i++) {
        if (i < 2) {
            if (rt->layers[i].bgra) ai6_image_fill(&rt->layers[i], 0, 0, 0, 255);
        } else if (i < 6) {
            if (rt->layers[i].bgra) {
                memset(rt->layers[i].bgra, 0, (size_t)rt->layers[i].w * (size_t)rt->layers[i].h * 4u);
            }
        } else {
            ai6_image_free(&rt->layers[i]);
        }
    }
    memset(rt->layer_loaded, 0, sizeof(rt->layer_loaded));
    for (int i = 0; i < 4; i++) {
        ai6_area_free(&rt->areas[i]);
        rt->area_names[i][0] = 0;
    }
    rt_free_gallery_and_dresser_textures(rt);
    ai6_ui_free_native_skin(rt);
    rt->last_bg_rmt[0] = 0;
    rt->last_bgm[0] = 0;
    rt->fade_visible = 0;
    rt->fade_alpha = 0.0f;
    rt->shake_frames = 0;
    rt->shake_x = 0;
    rt->shake_y = 0;
    rt->wait_timer_sec = 0.0f;
    rt->trans_prog = 0.0f;
    rt->title_is_omake = 0;
    rt->title_subpage = 0;
    rt->kawa2_title_mode = 0;
    rt->choice_count = 0;
    rt->choice_pushes_str = 0;
    rt->extra_ret_mode = 0;
    rt->extra_ret_val = 0;
    rt->sl_from_title = 0;
    rt->config_from_script = 0;
    rt->ui_confirm_kind = 0;
    rt->otto_prefix[0] = 0;
    if (rt->profile == AI6_PROFILE_OTTO) {
        rt->vm->bytes[4095] = 0;
    }
    rt->prev_mode = AI6_MODE_RUNNING;
    rt->cur_speaker[0] = 0;
    rt->cur_text[0] = 0;
    rt->cur_text_len = 0;
    rt->inline_value_appended = 0;
    rt->msg_visible = 0;
    rt->msg_hide_ui = 0;
    rt->skip_mode = 0;
    rt->auto_mode = 0;
    rt->auto_timer = 0.0f;
    rt->vm_err_streak = 0;
    ai6_savedata_clear(&rt->savedata);
    ai6_savedata_clear(&rt->ckpt_savedata);
    rt->last_ckpt_valid = 0;
    rt->last_ckpt_id = 0;
    rt->last_ckpt_script[0] = 0;
    rt->frame_dirty = 1;
    int m = -1;
    if (rt->profile == AI6_PROFILE_KAWA2 && ai6_vm_find_module(rt->vm, "liblary.lib") >= 0) {
        m = ai6_runtime_load_script(rt, "open.mes");
    }
    if (m < 0) m = ai6_runtime_load_script(rt, "main.mes");
    if (m < 0 && rt->startup_script[0]) m = ai6_runtime_load_script(rt, rt->startup_script);
    if (m >= 0) {
        ai6_vm_start(rt->vm, m);
        rt->mode = AI6_MODE_RUNNING;
    }
}

int ai6_runtime_save_bmp(const Ai6Runtime *rt, const char *path) {
    if (!rt || !rt->screen.bgra || !path || !path[0] || rt->screen.w <= 0 || rt->screen.h <= 0) return -1;
    int w = rt->screen.w, h = rt->screen.h;
    size_t stride = ((size_t)w * 3u + 3u) & ~3u;
    size_t plen = strlen(path);
    char *tmp_path = (char *)malloc(plen + 5u);
    if (!tmp_path) return -1;
    memcpy(tmp_path, path, plen);
    memcpy(tmp_path + plen, ".tmp", 5u);

    const char *slash = strrchr(path, '/');
    if (slash && slash > path) {
        size_t dlen = (size_t)(slash - path);
        if (dlen < 768u) {
            char dir[768];
            memcpy(dir, path, dlen);
            dir[dlen] = '\0';
            ensure_dir_rt(dir);
        }
    }

    uint8_t *row = (uint8_t *)calloc(1, stride);
    if (!row) { free(tmp_path); return -1; }
    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) { free(row); free(tmp_path); return -1; }

    uint32_t img_sz = (uint32_t)(stride * (size_t)h);
    uint32_t file_sz = 54u + img_sz;
    uint8_t hdr[54];
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 'B'; hdr[1] = 'M';
    hdr[2]  = (uint8_t)file_sz;         hdr[3]  = (uint8_t)(file_sz >> 8);
    hdr[4]  = (uint8_t)(file_sz >> 16); hdr[5]  = (uint8_t)(file_sz >> 24);
    hdr[10] = 54;
    hdr[14] = 40;
    hdr[18] = (uint8_t)w;               hdr[19] = (uint8_t)((uint32_t)w >> 8);
    hdr[20] = (uint8_t)((uint32_t)w >> 16); hdr[21] = (uint8_t)((uint32_t)w >> 24);
    hdr[22] = (uint8_t)h;               hdr[23] = (uint8_t)((uint32_t)h >> 8);
    hdr[24] = (uint8_t)((uint32_t)h >> 16); hdr[25] = (uint8_t)((uint32_t)h >> 24);
    hdr[26] = 1;
    hdr[28] = 24;
    hdr[34] = (uint8_t)img_sz;          hdr[35] = (uint8_t)(img_sz >> 8);
    hdr[36] = (uint8_t)(img_sz >> 16);  hdr[37] = (uint8_t)(img_sz >> 24);

    int ok = (fwrite(hdr, 1, 54, fp) == 54);
    for (int y = h - 1; ok && y >= 0; y--) {
        const uint8_t *sp = rt->screen.bgra + (size_t)y * (size_t)w * 4u;
        for (int x = 0; x < w; x++) {
            row[x * 3 + 0] = sp[x * 4 + 0];
            row[x * 3 + 1] = sp[x * 4 + 1];
            row[x * 3 + 2] = sp[x * 4 + 2];
        }
        if (fwrite(row, 1, stride, fp) != stride) ok = 0;
    }
    free(row);
    if (ok && (fflush(fp) != 0 || ferror(fp))) ok = 0;
    if (fclose(fp) != 0) ok = 0;
    if (!ok || ai6_replace_file(tmp_path, path) != 0) {
        remove(tmp_path);
        free(tmp_path);
        return -1;
    }
    free(tmp_path);
    return 0;
}
