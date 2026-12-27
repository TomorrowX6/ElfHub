#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif

#include "ai6_arc.h"
#include "ai6_lzss.h"
#include <dirent.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define AI6_MAX_ENTRY_SIZE (256u * 1024u * 1024u)

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static int fold_ascii(int c) { return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c; }

static int eq_ci(const char *a, const char *b) {
    while (*a && *b) {
        if (fold_ascii((unsigned char)*a++) != fold_ascii((unsigned char)*b++)) return 0;
    }
    return *a == *b;
}

static uint32_t hash_ci(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) {
        h ^= (uint32_t)(unsigned char)fold_ascii((unsigned char)*s);
        h *= 16777619u;
    }
    return h;
}

static uint32_t hash_exact(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) {
        h ^= (uint32_t)(unsigned char)*s;
        h *= 16777619u;
    }
    return h;
}

static uint32_t next_pow2_u32(uint32_t v) {
    if (v < 16u) return 16u;
    v--;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
    return v + 1u;
}

static const char *base_name(const char *p) {
    const char *s = p;
    for (const char *c = p; *c; c++) {
        if (*c == '/' || *c == '\\') s = c + 1;
    }
    return s;
}

static int is_reg_file(const char *path) {
    struct stat st;
    return (stat(path, &st) == 0 && S_ISREG(st.st_mode));
}

static int is_dir_path(const char *path) {
    struct stat st;
    return (stat(path, &st) == 0 && S_ISDIR(st.st_mode));
}

/* ---- Startup / lazy per-directory snapshot cache (eliminates repeated opendir/readdir/stat) ---- */
#define AI6_DIR_SNAP_MAX 64

typedef struct {
    uint32_t name_off;
    uint8_t  is_reg;
    uint8_t  is_dir;
} DirSnapEnt;

typedef struct {
    int         used;
    int         exists;
    uint32_t    path_hash;
    uint64_t    last_use;
    char        dir[1024];
    DirSnapEnt *ents;
    uint32_t    count;
    char       *name_buf;
    uint32_t   *ht;       /* open-addressed CI hash table -> ents index (UINT32_MAX = empty) */
    uint32_t    ht_mask;
} DirSnap;

static DirSnap  g_dir_snaps[AI6_DIR_SNAP_MAX];
static uint64_t g_dir_snap_clock = 0;
static char     g_nocache_dir[512] = "";

static size_t norm_dir_key(const char *src, char *dst, size_t cap) {
    if (!src || !dst || cap == 0) return 0;
    size_t len = strlen(src);
    while (len > 1 && src[len - 1] == '/') len--;
    if (len >= cap) len = cap - 1;
    memcpy(dst, src, len);
    dst[len] = 0;
    return len;
}

void ai6_arc_set_nocache_dir(const char *dir) {
    if (!dir || !dir[0]) {
        g_nocache_dir[0] = 0;
        return;
    }
    norm_dir_key(dir, g_nocache_dir, sizeof(g_nocache_dir));
}

static void dir_snap_free(DirSnap *s) {
    if (!s) return;
    free(s->ents);
    free(s->name_buf);
    free(s->ht);
    memset(s, 0, sizeof(*s));
}

void ai6_arc_clear_dir_cache(void) {
    for (int i = 0; i < AI6_DIR_SNAP_MAX; i++) {
        if (g_dir_snaps[i].used) dir_snap_free(&g_dir_snaps[i]);
    }
    g_dir_snap_clock = 0;
}

static int is_nocache_path(const char *dir_norm) {
    if (!g_nocache_dir[0]) return 0;
    size_t nlen = strlen(g_nocache_dir);
    if (strncmp(dir_norm, g_nocache_dir, nlen) == 0 &&
        (dir_norm[nlen] == '\0' || dir_norm[nlen] == '/')) {
        return 1;
    }
    return 0;
}

static DirSnap *dir_snap_get(const char *dir_raw) {
    char key[1024];
    size_t klen = norm_dir_key(dir_raw, key, sizeof(key));
    if (klen == 0) return NULL;
    if (is_nocache_path(key)) return NULL;

    uint32_t ph = hash_exact(key);
    int free_idx = -1;
    int lru_idx = 0;
    uint64_t lru_clock = UINT64_MAX;
    for (int i = 0; i < AI6_DIR_SNAP_MAX; i++) {
        if (g_dir_snaps[i].used) {
            if (g_dir_snaps[i].path_hash == ph && strcmp(g_dir_snaps[i].dir, key) == 0) {
                g_dir_snaps[i].last_use = ++g_dir_snap_clock;
                return &g_dir_snaps[i];
            }
            if (g_dir_snaps[i].last_use < lru_clock) {
                lru_clock = g_dir_snaps[i].last_use;
                lru_idx = i;
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }

    int slot = (free_idx >= 0) ? free_idx : lru_idx;
    if (g_dir_snaps[slot].used) dir_snap_free(&g_dir_snaps[slot]);

    DirSnap *s = &g_dir_snaps[slot];
    s->used = 1;
    s->path_hash = ph;
    s->last_use = ++g_dir_snap_clock;
    memcpy(s->dir, key, klen + 1);

    DIR *d = opendir(key);
    if (!d) {
        s->exists = 0;
        return s;
    }
    s->exists = 1;

    uint32_t cap = 32, cnt = 0;
    size_t buf_cap = 1024, buf_len = 0;
    DirSnapEnt *ents = (DirSnapEnt *)malloc(cap * sizeof(DirSnapEnt));
    char *nbuf = (char *)malloc(buf_cap);
    if (!ents || !nbuf) {
        free(ents);
        free(nbuf);
        closedir(d);
        dir_snap_free(s);
        return NULL;
    }

    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *dn = de->d_name;
        if (dn[0] == '.' && (dn[1] == '\0' || (dn[1] == '.' && dn[2] == '\0'))) continue;
        size_t dnl = strlen(dn);
        uint8_t is_reg = 0, is_dir = 0;
#ifdef _DIRENT_HAVE_D_TYPE
        if (de->d_type == DT_REG) {
            is_reg = 1;
        } else if (de->d_type == DT_DIR) {
            is_dir = 1;
        } else
#endif
        {
            char full[1536];
            if ((size_t)snprintf(full, sizeof(full), "%s/%s", key, dn) < sizeof(full)) {
                struct stat st;
                if (stat(full, &st) == 0) {
                    is_reg = S_ISREG(st.st_mode) ? 1 : 0;
                    is_dir = S_ISDIR(st.st_mode) ? 1 : 0;
                }
            }
        }
        if (!is_reg && !is_dir) continue;

        if (cnt == cap) {
            uint32_t ncap = cap * 2u;
            DirSnapEnt *ne = (DirSnapEnt *)realloc(ents, ncap * sizeof(DirSnapEnt));
            if (!ne) { free(ents); free(nbuf); closedir(d); dir_snap_free(s); return NULL; }
            ents = ne;
            cap = ncap;
        }
        if (buf_len + dnl + 1u > buf_cap) {
            size_t nbcap = buf_cap * 2u;
            while (nbcap < buf_len + dnl + 1u) nbcap *= 2u;
            char *nb = (char *)realloc(nbuf, nbcap);
            if (!nb) { free(ents); free(nbuf); closedir(d); dir_snap_free(s); return NULL; }
            nbuf = nb;
            buf_cap = nbcap;
        }
        ents[cnt].name_off = (uint32_t)buf_len;
        ents[cnt].is_reg = is_reg;
        ents[cnt].is_dir = is_dir;
        memcpy(nbuf + buf_len, dn, dnl + 1u);
        buf_len += dnl + 1u;
        cnt++;
    }
    closedir(d);

    if (cnt == 0) {
        free(ents);
        free(nbuf);
        s->count = 0;
        return s;
    }

    uint32_t htsz = next_pow2_u32(cnt * 2u);
    uint32_t *ht = (uint32_t *)malloc(htsz * sizeof(uint32_t));
    if (!ht) {
        free(ents);
        free(nbuf);
        dir_snap_free(s);
        return NULL;
    }
    memset(ht, 0xFF, htsz * sizeof(uint32_t));
    uint32_t mask = htsz - 1u;
    for (uint32_t i = 0; i < cnt; i++) {
        uint32_t h = hash_ci(nbuf + ents[i].name_off) & mask;
        while (ht[h] != UINT32_MAX) h = (h + 1u) & mask;
        ht[h] = i;
    }
    s->ents = ents;
    s->count = cnt;
    s->name_buf = nbuf;
    s->ht = ht;
    s->ht_mask = mask;
    return s;
}

static const char *dir_snap_find(const DirSnap *s, const char *seg, int want_reg) {
    if (!s || !s->exists || s->count == 0 || !s->ht) return NULL;
    uint32_t mask = s->ht_mask;
    uint32_t h = hash_ci(seg) & mask;
    const char *ci_hit = NULL;
    while (s->ht[h] != UINT32_MAX) {
        const DirSnapEnt *e = &s->ents[s->ht[h]];
        const char *en = s->name_buf + e->name_off;
        if ((want_reg ? e->is_reg : e->is_dir)) {
            if (strcmp(en, seg) == 0) return en;
            if (!ci_hit && eq_ci(en, seg)) ci_hit = en;
        }
        h = (h + 1u) & mask;
    }
    return ci_hit;
}

int ai6_find_file_ci(const char *dir, const char *name, char *out_path, size_t out_cap) {
    if (!dir || !dir[0] || !name || !name[0] || !out_path || out_cap == 0) return -1;

    /* Normalize backslashes to forward slashes and strip leading separators */
    char norm[512];
    size_t nl = 0;
    const char *p = name;
    while (*p == '/' || *p == '\\') p++;
    for (; *p && nl + 1 < sizeof(norm); p++) {
        norm[nl++] = (*p == '\\') ? '/' : *p;
    }
    norm[nl] = 0;
    if (nl == 0 || *p != '\0') return -1;

    /* Security P1-1: reject any ".." path segment BEFORE direct stat shortcut */
    for (const char *s = norm; *s; ) {
        const char *sl = strchr(s, '/');
        size_t seg_len = sl ? (size_t)(sl - s) : strlen(s);
        if (seg_len == 2 && s[0] == '.' && s[1] == '.') return -1;
        if (!sl) break;
        s = sl + 1;
    }

    /* Fast path: walk each path component using the per-directory snapshot cache (0 syscalls on hit/miss) */
    char cur[1024];
    norm_dir_key(dir, cur, sizeof(cur));
    if (!cur[0]) return -1;

    /* For non-cached (e.g. writable save) dirs, keep original direct stat shortcut */
    int use_cache = !is_nocache_path(cur);
    if (!use_cache) {
        if ((size_t)snprintf(out_path, out_cap, "%s/%s", dir, norm) < out_cap && is_reg_file(out_path)) {
            return 0;
        }
    }

    char *seg = norm;
    while (*seg) {
        char *slash = strchr(seg, '/');
        int is_last = (slash == NULL);
        if (slash) *slash = 0;

        if (!seg[0] || strcmp(seg, ".") == 0) {
            if (is_last) return -1;
            seg = slash + 1;
            continue;
        }
        if (strcmp(seg, "..") == 0) return -1;

        char cand[1024];
        DirSnap *snap = use_cache ? dir_snap_get(cur) : NULL;
        if (snap) {
            const char *matched_name = dir_snap_find(snap, seg, is_last);
            if (!matched_name) return -1;
            if ((size_t)snprintf(cand, sizeof(cand), "%s/%s", cur, matched_name) >= sizeof(cand)) return -1;
            memcpy(cur, cand, sizeof(cur));
        } else {
            if ((size_t)snprintf(cand, sizeof(cand), "%s/%s", cur, seg) < sizeof(cand) &&
                (is_last ? is_reg_file(cand) : is_dir_path(cand))) {
                memcpy(cur, cand, sizeof(cur));
            } else {
                DIR *d = opendir(cur);
                if (!d) return -1;
                struct dirent *de;
                int matched = 0;
                while ((de = readdir(d)) != NULL) {
                    if (!eq_ci(de->d_name, seg)) continue;
                    if ((size_t)snprintf(cand, sizeof(cand), "%s/%s", cur, de->d_name) >= sizeof(cand)) continue;
                    if (is_last ? is_reg_file(cand) : is_dir_path(cand)) {
                        memcpy(cur, cand, sizeof(cur));
                        matched = 1;
                        break;
                    }
                }
                closedir(d);
                if (!matched) return -1;
            }
        }

        if (is_last) {
            if (strlen(cur) + 1 > out_cap) return -1;
            snprintf(out_path, out_cap, "%s", cur);
            return 0;
        }
        seg = slash + 1;
    }
    return -1;
}

static int read_whole_file(const char *path, uint8_t **out_data, size_t *out_size) {
    if (!is_reg_file(path)) return -1;
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    if (fseeko(fp, 0, SEEK_END) != 0) { fclose(fp); return -1; }
    off_t len = ftello(fp);
    if (len < 0 || (uint64_t)len > (uint64_t)AI6_MAX_ENTRY_SIZE || fseeko(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return -1;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)len + 1u);
    if (!buf) { fclose(fp); return -1; }
    if (len > 0 && fread(buf, 1, (size_t)len, fp) != (size_t)len) {
        free(buf);
        fclose(fp);
        return -1;
    }
    buf[len] = 0;
    fclose(fp);
    *out_data = buf;
    *out_size = (size_t)len;
    return 0;
}

void ai6_arc_close(Ai6Archive *arc) {
    if (!arc) return;
    if (arc->fp) fclose(arc->fp);
    free(arc->entries);
    free(arc->rel_ht);
    free(arc->base_ht);
    free(arc->norm_buf);
    free(arc->norm_off);
    memset(arc, 0, sizeof(*arc));
    arc->encode_mode = -1;
}

void ai6_arc_set_encode_mode(Ai6Archive *arc, int encode_mode) {
    if (!arc) return;
    arc->encode_mode = (encode_mode == 0 || encode_mode == 1) ? encode_mode : -1;
}

static int is_valid_arc_ascii_char(unsigned char c, int strict_win_chars) {
    if (c < 0x20 || c == 0x7F) return 0;
    if (strict_win_chars && (c == '<' || c == '>' || c == ':' || c == '"' || c == '|' || c == '?' || c == '*')) {
        return 0;
    }
    return 1;
}

static int is_valid_arc_name_utf8(const char *s, size_t n, int strict_win_chars) {
    int has_nonspace = 0;
    for (size_t i = 0; i < n; ) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) {
            if (!is_valid_arc_ascii_char(c, strict_win_chars)) return 0;
            if (c != ' ') has_nonspace = 1;
            i++;
        } else if ((c & 0xE0u) == 0xC0u) {
            if (i + 1 >= n) return 0;
            unsigned char c1 = (unsigned char)s[i + 1];
            if ((c1 & 0xC0u) != 0x80u || c < 0xC2u) return 0;
            has_nonspace = 1;
            i += 2;
        } else if ((c & 0xF0u) == 0xE0u) {
            if (i + 2 >= n) return 0;
            unsigned char c1 = (unsigned char)s[i + 1];
            unsigned char c2 = (unsigned char)s[i + 2];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) return 0;
            if (c == 0xE0u && c1 < 0xA0u) return 0;
            if (c == 0xEDu && c1 >= 0xA0u) return 0; /* surrogate */
            has_nonspace = 1;
            i += 3;
        } else if ((c & 0xF8u) == 0xF0u) {
            if (i + 3 >= n || c > 0xF4u) return 0;
            unsigned char c1 = (unsigned char)s[i + 1];
            unsigned char c2 = (unsigned char)s[i + 2];
            unsigned char c3 = (unsigned char)s[i + 3];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u) return 0;
            if (c == 0xF0u && c1 < 0x90u) return 0;
            if (c == 0xF4u && c1 >= 0x90u) return 0;
            has_nonspace = 1;
            i += 4;
        } else {
            return 0;
        }
    }
    return has_nonspace;
}

static int is_valid_arc_name_sjis(const char *s, size_t n, int strict_win_chars) {
    int has_nonspace = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c >= 0x81 && c <= 0x9F) || (c >= 0xE0 && c <= 0xFC)) {
            if (i + 1 >= n) return 0;
            unsigned char t = (unsigned char)s[i + 1];
            if (t < 0x40 || t > 0xFC || t == 0x7F) return 0;
            has_nonspace = 1;
            i++;
            continue;
        }
        if (c >= 0xA1 && c <= 0xDF) {
            has_nonspace = 1;
            continue;
        }
        if (!is_valid_arc_ascii_char(c, strict_win_chars)) return 0;
        if (c != ' ') has_nonspace = 1;
    }
    return has_nonspace;
}

static int is_valid_arc_name_gbk(const char *s, size_t n, int strict_win_chars) {
    int has_nonspace = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 0x81 && c <= 0xFE) {
            if (i + 1 >= n) return 0;
            unsigned char t = (unsigned char)s[i + 1];
            if (t < 0x40 || t > 0xFE || t == 0x7F) return 0;
            has_nonspace = 1;
            i++;
            continue;
        }
        if (!is_valid_arc_ascii_char(c, strict_win_chars)) return 0;
        if (c != ' ') has_nonspace = 1;
    }
    return has_nonspace;
}

static int is_valid_arc_name(const char *s, size_t n, int strict_win_chars) {
    if (n == 0 || n > 260) return 0;
    return is_valid_arc_name_utf8(s, n, strict_win_chars) ||
           is_valid_arc_name_sjis(s, n, strict_win_chars) ||
           is_valid_arc_name_gbk(s, n, strict_win_chars);
}

/* Variant 1 & 2: 272-byte fixed-entry AI6WIN table (u32 le count + N * [name[260], packed, size, offset])
 * obf_mode: 1 = AI6WIN sub (n - k + 1), 2 = Silky sub (n - k), 0 = unobfuscated,
 *           3 = Azurite/Silky add (n - k), 4 = AI6 add (n - k + 1) */
static int try_open_fixed_272(Ai6Archive *arc, uint64_t file_len, int obf_mode, int little_endian, int require_dot) {
    if (fseeko(arc->fp, 0, SEEK_SET) != 0) return -1;
    uint8_t b[272];
    if (fread(b, 1, 4, arc->fp) != 4) return -1;
    uint32_t count = le32(b);
    if (count == 0 || count > 1000000u) return -1;
    uint64_t hdr_end = 4ULL + (uint64_t)count * 272ULL;
    if (hdr_end > file_len) return -1;

    Ai6ArcEntry *entries = (Ai6ArcEntry *)calloc(count, sizeof(Ai6ArcEntry));
    if (!entries) return -1;

    uint32_t dot_count = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (fread(b, 1, 272, arc->fp) != 272) { free(entries); return -1; }
        Ai6ArcEntry *e = &entries[i];
        /* Match AI6WIN.exe (CArcFile::Open): stop at FIRST NUL byte so residual
         * buffer garbage after '\0' in repacked archives does not corrupt the key. */
        size_t n = 0;
        while (n < 260 && b[n] != 0) n++;
        if (n == 0) { free(entries); return -1; }
        if (obf_mode == 1) {
            for (size_t k = 0; k < n; k++) {
                e->name[k] = (char)(uint8_t)(b[k] - (uint8_t)(n - k + 1));
            }
        } else if (obf_mode == 2) {
            for (size_t k = 0; k < n; k++) {
                e->name[k] = (char)(uint8_t)(b[k] - (uint8_t)(n - k));
            }
        } else if (obf_mode == 3) {
            for (size_t k = 0; k < n; k++) {
                e->name[k] = (char)(uint8_t)(b[k] + (uint8_t)(n - k));
            }
        } else if (obf_mode == 4) {
            for (size_t k = 0; k < n; k++) {
                e->name[k] = (char)(uint8_t)(b[k] + (uint8_t)(n - k + 1));
            }
        } else {
            memcpy(e->name, b, n);
        }
        e->name[n] = 0;
        if (!is_valid_arc_name(e->name, n, require_dot)) { free(entries); return -1; }
        if (memchr(e->name, '.', n) != NULL) dot_count++;

        e->packed = little_endian ? le32(b + 260) : be32(b + 260);
        e->size   = little_endian ? le32(b + 264) : be32(b + 264);
        e->offset = little_endian ? (uint64_t)le32(b + 268) : (uint64_t)be32(b + 268);
        if (e->packed > 0) {
            if (e->offset < hdr_end || e->offset > file_len || (uint64_t)e->packed > file_len - e->offset) {
                free(entries);
                return -1;
            }
        } else if (e->offset > file_len) {
            free(entries);
            return -1;
        }
    }
    if (require_dot && dot_count * 2u < count) {
        free(entries);
        return -1;
    }

    arc->count = count;
    arc->entries = entries;
    return 0;
}

/* Variant 3: Silky / older AI6WIN variable-length index table (u32 le index_size + [u8 nlen, name[nlen], packed, size, offset]*) */
static int try_open_silky_varlen(Ai6Archive *arc, uint64_t file_len, int obf_mode, int little_endian, int require_dot) {
    if (fseeko(arc->fp, 0, SEEK_SET) != 0) return -1;
    uint8_t hdr[4];
    if (fread(hdr, 1, 4, arc->fp) != 4) return -1;
    uint32_t idx_size = le32(hdr);
    if (idx_size < 14u || idx_size > 32u * 1024u * 1024u) return -1;
    uint64_t hdr_end = 4ULL + (uint64_t)idx_size;
    if (hdr_end > file_len) return -1;

    uint8_t *buf = (uint8_t *)malloc(idx_size);
    if (!buf) return -1;
    if (fread(buf, 1, idx_size, arc->fp) != idx_size) { free(buf); return -1; }

    /* First pass: validate structure and count entries */
    size_t pos = 0;
    uint32_t count = 0;
    while (pos < idx_size) {
        uint8_t n = buf[pos++];
        if (n == 0 || (size_t)n + 12u > idx_size - pos) { free(buf); return -1; }
        pos += (size_t)n + 12u;
        count++;
        if (count > 1000000u) { free(buf); return -1; }
    }
    if (count == 0 || pos != idx_size) { free(buf); return -1; }

    Ai6ArcEntry *entries = (Ai6ArcEntry *)calloc(count, sizeof(Ai6ArcEntry));
    if (!entries) { free(buf); return -1; }

    pos = 0;
    uint32_t dot_count = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint8_t n = buf[pos++];
        const uint8_t *nb = buf + pos;
        pos += n;
        const uint8_t *mb = buf + pos;
        pos += 12u;

        Ai6ArcEntry *e = &entries[i];
        size_t an = 0;
        while (an < n && nb[an] != 0) an++;
        if (an == 0) { free(entries); free(buf); return -1; }
        if (obf_mode == 0) {
            /* Classic Silky: sub (n - k) */
            for (size_t k = 0; k < an; k++) e->name[k] = (char)(uint8_t)(nb[k] - (uint8_t)(an - k));
        } else if (obf_mode == 1) {
            /* AI6 shift: sub (n - k + 1) */
            for (size_t k = 0; k < an; k++) e->name[k] = (char)(uint8_t)(nb[k] - (uint8_t)(an - k + 1));
        } else if (obf_mode == 3) {
            /* GARbro ArcAzurite: add (n - k) */
            for (size_t k = 0; k < an; k++) e->name[k] = (char)(uint8_t)(nb[k] + (uint8_t)(an - k));
        } else if (obf_mode == 4) {
            /* Azurite/AI6 variant: add (n - k + 1) */
            for (size_t k = 0; k < an; k++) e->name[k] = (char)(uint8_t)(nb[k] + (uint8_t)(an - k + 1));
        } else {
            memcpy(e->name, nb, an);
        }
        e->name[an] = 0;
        if (!is_valid_arc_name(e->name, an, require_dot)) { free(entries); free(buf); return -1; }
        if (memchr(e->name, '.', an) != NULL) dot_count++;

        e->packed = little_endian ? le32(mb + 0) : be32(mb + 0);
        e->size   = little_endian ? le32(mb + 4) : be32(mb + 4);
        e->offset = little_endian ? (uint64_t)le32(mb + 8) : (uint64_t)be32(mb + 8);
        if (e->packed > 0) {
            if (e->offset < hdr_end || e->offset > file_len || (uint64_t)e->packed > file_len - e->offset) {
                free(entries);
                free(buf);
                return -1;
            }
        } else if (e->offset > file_len) {
            free(entries);
            free(buf);
            return -1;
        }
    }
    if (require_dot && dot_count * 2u < count) {
        free(entries);
        free(buf);
        return -1;
    }

    free(buf);
    arc->count = count;
    arc->entries = entries;
    return 0;
}

/* Variant 4: XOR-obfuscated 272-byte fixed-entry AI6WIN table
 * xor_mode: 0 = auto key from b[259] (whole field XORed), 1 = const 0xFF (NUL-term),
 *           2 = pos XOR (n - k + 1), 3 = pos XOR (n - k) */
static int try_open_fixed_272_xor(Ai6Archive *arc, uint64_t file_len, int xor_mode,
                                  int little_endian, int require_dot) {
    if (fseeko(arc->fp, 0, SEEK_SET) != 0) return -1;
    uint8_t b[272];
    if (fread(b, 1, 4, arc->fp) != 4) return -1;
    uint32_t count = le32(b);
    if (count == 0 || count > 1000000u) return -1;
    uint64_t hdr_end = 4ULL + (uint64_t)count * 272ULL;
    if (hdr_end > file_len) return -1;

    Ai6ArcEntry *entries = (Ai6ArcEntry *)calloc(count, sizeof(Ai6ArcEntry));
    if (!entries) return -1;

    uint32_t dot_count = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (fread(b, 1, 272, arc->fp) != 272) { free(entries); return -1; }
        Ai6ArcEntry *e = &entries[i];
        size_t n = 0;
        if (xor_mode == 0) {
            uint8_t key = b[259];
            if (key == 0) { free(entries); return -1; }
            while (n < 260 && b[n] != key) n++;
            if (n == 0) { free(entries); return -1; }
            for (size_t k = 0; k < n; k++) e->name[k] = (char)(uint8_t)(b[k] ^ key);
        } else {
            while (n < 260 && b[n] != 0) n++;
            if (n == 0) { free(entries); return -1; }
            if (xor_mode == 1) {
                for (size_t k = 0; k < n; k++) e->name[k] = (char)(uint8_t)(b[k] ^ 0xFFu);
            } else if (xor_mode == 2) {
                for (size_t k = 0; k < n; k++) e->name[k] = (char)(uint8_t)(b[k] ^ (uint8_t)(n - k + 1));
            } else {
                for (size_t k = 0; k < n; k++) e->name[k] = (char)(uint8_t)(b[k] ^ (uint8_t)(n - k));
            }
        }
        e->name[n] = 0;
        if (!is_valid_arc_name(e->name, n, require_dot)) { free(entries); return -1; }
        if (memchr(e->name, '.', n) != NULL) dot_count++;

        e->packed = little_endian ? le32(b + 260) : be32(b + 260);
        e->size   = little_endian ? le32(b + 264) : be32(b + 264);
        e->offset = little_endian ? (uint64_t)le32(b + 268) : (uint64_t)be32(b + 268);
        if (e->packed > 0) {
            if (e->offset < hdr_end || e->offset > file_len || (uint64_t)e->packed > file_len - e->offset) {
                free(entries);
                return -1;
            }
        } else if (e->offset > file_len) {
            free(entries);
            return -1;
        }
    }
    if (require_dot && dot_count * 2u < count) {
        free(entries);
        return -1;
    }

    arc->count = count;
    arc->entries = entries;
    return 0;
}

/* Variant 5: UTF-16LE Silky/AI6WIN variable-length index table
 * (u32 le idx_size + [u8 byte_len (even), utf16le[byte_len], packed, size, offset]*)
 * obf_mode: 0 = plain UTF-16LE, 1 = u16 sub (chars - k), 2 = u16 sub (chars - k + 1),
 *           3 = byte sub (byte_len - j) */
static int try_open_silky_varlen_utf16(Ai6Archive *arc, uint64_t file_len, int obf_mode,
                                       int little_endian, int require_dot) {
    if (fseeko(arc->fp, 0, SEEK_SET) != 0) return -1;
    uint8_t hdr[4];
    if (fread(hdr, 1, 4, arc->fp) != 4) return -1;
    uint32_t idx_size = le32(hdr);
    if (idx_size < 14u || idx_size > 32u * 1024u * 1024u) return -1;
    uint64_t hdr_end = 4ULL + (uint64_t)idx_size;
    if (hdr_end > file_len) return -1;

    uint8_t *buf = (uint8_t *)malloc(idx_size);
    if (!buf) return -1;
    if (fread(buf, 1, idx_size, arc->fp) != idx_size) { free(buf); return -1; }

    size_t pos = 0;
    uint32_t count = 0;
    while (pos < idx_size) {
        uint8_t n = buf[pos++];
        if (n < 2u || (n & 1u) != 0 || (size_t)n + 12u > idx_size - pos) { free(buf); return -1; }
        pos += (size_t)n + 12u;
        count++;
        if (count > 1000000u) { free(buf); return -1; }
    }
    if (count == 0 || pos != idx_size) { free(buf); return -1; }

    Ai6ArcEntry *entries = (Ai6ArcEntry *)calloc(count, sizeof(Ai6ArcEntry));
    if (!entries) { free(buf); return -1; }

    pos = 0;
    uint32_t dot_count = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint8_t n = buf[pos++];
        const uint8_t *nb = buf + pos;
        pos += n;
        const uint8_t *mb = buf + pos;
        pos += 12u;

        Ai6ArcEntry *e = &entries[i];
        size_t chars = (size_t)n / 2u;
        size_t out_len = 0;
        int has_nonspace = 0;
        int has_dot = 0;
        for (size_t k = 0; k < chars; k++) {
            uint16_t ch;
            if (obf_mode == 3) {
                uint8_t lo = (uint8_t)(nb[k * 2u] - (uint8_t)(n - k * 2u));
                uint8_t hi = (uint8_t)(nb[k * 2u + 1u] - (uint8_t)(n - (k * 2u + 1u)));
                ch = (uint16_t)lo | ((uint16_t)hi << 8);
            } else {
                ch = le16(nb + k * 2u);
                if (obf_mode == 1) ch = (uint16_t)(ch - (uint16_t)(chars - k));
                else if (obf_mode == 2) ch = (uint16_t)(ch - (uint16_t)(chars - k + 1u));
                else if (obf_mode == 4) ch = (uint16_t)(ch + (uint16_t)(chars - k));
                else if (obf_mode == 5) ch = (uint16_t)(ch + (uint16_t)(chars - k + 1u));
            }
            if (ch == 0) break;
            if (ch < 0x20u || ch == 0x7Fu || (ch >= 0xD800u && ch <= 0xDFFFu)) {
                free(entries); free(buf); return -1;
            }
            if (require_dot && (ch == '<' || ch == '>' || ch == ':' || ch == '"' ||
                                ch == '|' || ch == '?' || ch == '*')) {
                free(entries); free(buf); return -1;
            }
            if (ch != ' ') has_nonspace = 1;
            if (ch == '.') has_dot = 1;
            if (ch < 0x80u) {
                if (out_len + 1u >= sizeof(e->name)) { free(entries); free(buf); return -1; }
                e->name[out_len++] = (char)ch;
            } else if (ch < 0x800u) {
                if (out_len + 2u >= sizeof(e->name)) { free(entries); free(buf); return -1; }
                e->name[out_len++] = (char)(0xC0u | (ch >> 6));
                e->name[out_len++] = (char)(0x80u | (ch & 0x3Fu));
            } else {
                if (out_len + 3u >= sizeof(e->name)) { free(entries); free(buf); return -1; }
                e->name[out_len++] = (char)(0xE0u | (ch >> 12));
                e->name[out_len++] = (char)(0x80u | ((ch >> 6) & 0x3Fu));
                e->name[out_len++] = (char)(0x80u | (ch & 0x3Fu));
            }
        }
        e->name[out_len] = 0;
        if (out_len == 0 || !has_nonspace) { free(entries); free(buf); return -1; }
        if (has_dot) dot_count++;

        e->packed = little_endian ? le32(mb + 0) : be32(mb + 0);
        e->size   = little_endian ? le32(mb + 4) : be32(mb + 4);
        e->offset = little_endian ? (uint64_t)le32(mb + 8) : (uint64_t)be32(mb + 8);
        if (e->packed > 0) {
            if (e->offset < hdr_end || e->offset > file_len || (uint64_t)e->packed > file_len - e->offset) {
                free(entries);
                free(buf);
                return -1;
            }
        } else if (e->offset > file_len) {
            free(entries);
            free(buf);
            return -1;
        }
    }
    if (require_dot && dot_count * 2u < count) {
        free(entries);
        free(buf);
        return -1;
    }

    free(buf);
    arc->count = count;
    arc->entries = entries;
    return 0;
}

/* Variant 6: Silky's 40-byte fixed-entry archive (GARbro ArcARC.cs: u32 le count + N * [name[32], u32 offset, u32 size])
 * obf_mode: 0 = plain, 1 = sub (n - k), 2 = add (n - k), 3 = Lime Mahjong XOR */
static int try_open_silky_fixed_40(Ai6Archive *arc, uint64_t file_len, int obf_mode, int require_dot) {
    if (fseeko(arc->fp, 0, SEEK_SET) != 0) return -1;
    uint8_t b[40];
    if (fread(b, 1, 4, arc->fp) != 4) return -1;
    uint32_t count = le32(b);
    if (count == 0 || count > 200000u) return -1;
    uint64_t hdr_end = 4ULL + (uint64_t)count * 40ULL;
    if (hdr_end > file_len) return -1;

    Ai6ArcEntry *entries = (Ai6ArcEntry *)calloc(count, sizeof(Ai6ArcEntry));
    if (!entries) return -1;

    uint32_t dot_count = 0;
    uint64_t next_offset = hdr_end;
    for (uint32_t i = 0; i < count; i++) {
        if (fread(b, 1, 40, arc->fp) != 40) { free(entries); return -1; }
        if (obf_mode == 3) {
            for (size_t k = 0; k < sizeof(b); k++) b[k] ^= 0x80u >> (k % 8);
        }
        Ai6ArcEntry *e = &entries[i];
        size_t n = 0;
        while (n < 32 && b[n] != 0) n++;
        if (n == 0) { free(entries); return -1; }
        if (obf_mode == 3) {
            for (size_t k = n; k < 32; k++) {
                if (b[k] != 0) { free(entries); return -1; }
            }
        }
        if (obf_mode == 1) {
            for (size_t k = 0; k < n; k++) e->name[k] = (char)(uint8_t)(b[k] - (uint8_t)(n - k));
        } else if (obf_mode == 2) {
            for (size_t k = 0; k < n; k++) e->name[k] = (char)(uint8_t)(b[k] + (uint8_t)(n - k));
        } else {
            memcpy(e->name, b, n);
        }
        e->name[n] = 0;
        if (!is_valid_arc_name(e->name, n, require_dot)) { free(entries); return -1; }
        if (memchr(e->name, '.', n) != NULL) dot_count++;

        uint64_t off = (uint64_t)le32(b + 32);
        uint32_t sz  = le32(b + 36);
        if (obf_mode == 3 && off != next_offset) { free(entries); return -1; }
        next_offset = off + sz;
        if (sz > 0) {
            if (off < hdr_end || off > file_len || (uint64_t)sz > file_len - off) {
                free(entries);
                return -1;
            }
        } else if (off > file_len) {
            free(entries);
            return -1;
        }
        e->offset = off;
        e->packed = sz;
        e->size   = sz;
    }
    if ((require_dot && dot_count * 2u < count) || (obf_mode == 3 && next_offset != file_len)) {
        free(entries);
        return -1;
    }

    arc->count = count;
    arc->entries = entries;
    return 0;
}

static size_t normalize_arc_relpath(const char *src, char *dst, size_t dst_cap) {
    if (!dst || dst_cap == 0) return 0;
    dst[0] = 0;
    if (!src) return 0;
    const char *p = src;
    while (*p == '/' || *p == '\\' || (p[0] == '.' && (p[1] == '/' || p[1] == '\\'))) {
        if (p[0] == '.') p += 2;
        else p += 1;
    }
    size_t n = 0;
    for (; *p && n + 1 < dst_cap; p++) {
        char c = (*p == '\\') ? '/' : *p;
        if (c == '/' && n > 0 && dst[n - 1] == '/') continue;
        dst[n++] = c;
    }
    dst[n] = 0;
    return n;
}

static void ai6_arc_build_index(Ai6Archive *arc) {
    if (!arc || arc->count == 0 || !arc->entries || arc->count > 0x3FFFFFFFu) return;
    uint32_t count = arc->count;
    uint32_t htsz = next_pow2_u32(count * 2u);
    uint32_t mask = htsz - 1u;

    size_t total_norm = 0;
    char tmp[264];
    for (uint32_t i = 0; i < count; i++) {
        total_norm += normalize_arc_relpath(arc->entries[i].name, tmp, sizeof(tmp)) + 1u;
    }

    uint32_t *rel_ht = (uint32_t *)malloc(htsz * sizeof(uint32_t));
    uint32_t *base_ht = (uint32_t *)malloc(htsz * sizeof(uint32_t));
    char *norm_buf = (char *)malloc(total_norm ? total_norm : 1u);
    uint32_t *norm_off = (uint32_t *)malloc(count * sizeof(uint32_t));
    if (!rel_ht || !base_ht || !norm_buf || !norm_off) {
        free(rel_ht);
        free(base_ht);
        free(norm_buf);
        free(norm_off);
        return;
    }
    memset(rel_ht, 0xFF, htsz * sizeof(uint32_t));
    memset(base_ht, 0xFF, htsz * sizeof(uint32_t));

    size_t off = 0;
    for (uint32_t i = 0; i < count; i++) {
        size_t nl = normalize_arc_relpath(arc->entries[i].name, tmp, sizeof(tmp));
        norm_off[i] = (uint32_t)off;
        memcpy(norm_buf + off, tmp, nl + 1u);
        off += nl + 1u;

        /* Pass 1 table: normalized relative path (first-entry-wins) */
        if (nl > 0) {
            uint32_t h = hash_ci(tmp) & mask;
            while (rel_ht[h] != UINT32_MAX) {
                uint32_t existing = rel_ht[h];
                if (eq_ci(norm_buf + norm_off[existing], tmp)) goto skip_rel;
                h = (h + 1u) & mask;
            }
            rel_ht[h] = i;
        }
    skip_rel:;

        /* Pass 2 table: basename (first-entry-wins) */
        const char *bn = base_name(arc->entries[i].name);
        if (bn[0]) {
            uint32_t h = hash_ci(bn) & mask;
            while (base_ht[h] != UINT32_MAX) {
                uint32_t existing = base_ht[h];
                if (eq_ci(base_name(arc->entries[existing].name), bn)) goto skip_base;
                h = (h + 1u) & mask;
            }
            base_ht[h] = i;
        }
    skip_base:;
    }

    arc->rel_ht = rel_ht;
    arc->base_ht = base_ht;
    arc->ht_mask = mask;
    arc->norm_buf = norm_buf;
    arc->norm_off = norm_off;
}

int ai6_arc_open(Ai6Archive *arc, const char *path) {
    memset(arc, 0, sizeof(*arc));
    arc->encode_mode = -1;
    if (!path) return -1;
    const char *slash = strrchr(path, '/');
    const char *bslash = strrchr(path, '\\');
    if (bslash && (!slash || bslash > slash)) slash = bslash;
    const char *base = slash ? slash + 1 : path;
    size_t dl = slash ? (size_t)(slash - path) : 0;
    if (dl >= sizeof(arc->dir)) dl = sizeof(arc->dir) - 1;
    memcpy(arc->dir, path, dl);
    arc->dir[dl] = 0;
    size_t sl = strcspn(base, ".");
    if (sl >= sizeof(arc->stem)) sl = sizeof(arc->stem) - 1;
    memcpy(arc->stem, base, sl);
    arc->stem[sl] = 0;

    arc->fp = fopen(path, "rb");
    if (!arc->fp) return -1;
    if (fseeko(arc->fp, 0, SEEK_END) != 0) goto fail;
    off_t flen_off = ftello(arc->fp);
    if (flen_off < 4) goto fail;
    uint64_t file_len = (uint64_t)flen_off;

    /* Probe primary standard 272-byte AI6WIN table first, then fallback variants.
     * Pass 1 requires extension dots & valid Windows filename chars to disambiguate
     * AI6WIN (n-k+1) vs Silky (n-k) vs plain vs XOR vs UTF-16LE; Pass 2 relaxes dots. */
    for (int require_dot = 1; require_dot >= 0; require_dot--) {
        if (try_open_fixed_272(arc, file_len, 1, 0, require_dot) == 0) goto opened;
        if (try_open_fixed_272(arc, file_len, 1, 1, require_dot) == 0) goto opened;
        if (try_open_fixed_272(arc, file_len, 2, 0, require_dot) == 0) goto opened;
        if (try_open_fixed_272(arc, file_len, 2, 1, require_dot) == 0) goto opened;
        if (try_open_fixed_272(arc, file_len, 0, 0, require_dot) == 0) goto opened;
        if (try_open_fixed_272(arc, file_len, 0, 1, require_dot) == 0) goto opened;
        if (try_open_fixed_272(arc, file_len, 3, 0, require_dot) == 0) goto opened;
        if (try_open_fixed_272(arc, file_len, 3, 1, require_dot) == 0) goto opened;
        if (try_open_fixed_272(arc, file_len, 4, 0, require_dot) == 0) goto opened;
        if (try_open_fixed_272(arc, file_len, 4, 1, require_dot) == 0) goto opened;
        for (int xm = 0; xm < 4; xm++) {
            if (try_open_fixed_272_xor(arc, file_len, xm, 0, require_dot) == 0) goto opened;
            if (try_open_fixed_272_xor(arc, file_len, xm, 1, require_dot) == 0) goto opened;
        }
        static const int k_sv_modes[5] = { 0, 1, 2, 3, 4 };
        for (int mi = 0; mi < 5; mi++) {
            if (try_open_silky_varlen(arc, file_len, k_sv_modes[mi], 0, require_dot) == 0) goto opened;
            if (try_open_silky_varlen(arc, file_len, k_sv_modes[mi], 1, require_dot) == 0) goto opened;
        }
        for (int um = 0; um < 6; um++) {
            if (try_open_silky_varlen_utf16(arc, file_len, um, 0, require_dot) == 0) goto opened;
            if (try_open_silky_varlen_utf16(arc, file_len, um, 1, require_dot) == 0) goto opened;
        }
        for (int fm = 0; fm < 3; fm++) {
            if (try_open_silky_fixed_40(arc, file_len, fm, require_dot) == 0) goto opened;
        }
        if (require_dot && try_open_silky_fixed_40(arc, file_len, 3, 1) == 0) goto opened;
    }

fail:
    ai6_arc_close(arc);
    return -1;

opened:
    ai6_arc_build_index(arc);
    return 0;
}

int ai6_arc_find(const Ai6Archive *arc, const char *name) {
    if (!arc || !name || !name[0] || arc->count == 0) return -1;
    char norm_q[264];
    normalize_arc_relpath(name, norm_q, sizeof(norm_q));
    if (!norm_q[0]) return -1;

    if (arc->rel_ht && arc->base_ht && arc->norm_buf && arc->norm_off) {
        uint32_t mask = arc->ht_mask;
        /* Pass 1: exact normalized relative path match (preserves subdirs like waka/ vs otto/) */
        uint32_t h = hash_ci(norm_q) & mask;
        while (arc->rel_ht[h] != UINT32_MAX) {
            uint32_t idx = arc->rel_ht[h];
            if (eq_ci(arc->norm_buf + arc->norm_off[idx], norm_q)) {
                return (int)idx;
            }
            h = (h + 1u) & mask;
        }

        /* Pass 2: fallback to basename match ONLY when query has no path separator */
        if (!strchr(name, '/') && !strchr(name, '\\')) {
            const char *bn = base_name(norm_q);
            h = hash_ci(bn) & mask;
            while (arc->base_ht[h] != UINT32_MAX) {
                uint32_t idx = arc->base_ht[h];
                if (eq_ci(base_name(arc->entries[idx].name), bn)) {
                    return (int)idx;
                }
                h = (h + 1u) & mask;
            }
        }
        return -1;
    }

    /* Defensive fallback if index allocation failed */
    for (uint32_t i = 0; i < arc->count; i++) {
        char norm_e[264];
        normalize_arc_relpath(arc->entries[i].name, norm_e, sizeof(norm_e));
        if (eq_ci(norm_e, norm_q)) {
            return (int)i;
        }
    }
    if (!strchr(name, '/') && !strchr(name, '\\')) {
        const char *bn = base_name(norm_q);
        for (uint32_t i = 0; i < arc->count; i++) {
            if (eq_ci(base_name(arc->entries[i].name), bn)) {
                return (int)i;
            }
        }
    }
    return -1;
}

int ai6_arc_read_index_raw(Ai6Archive *arc, uint32_t index, uint8_t **out_data, size_t *out_size) {
    *out_data = NULL;
    *out_size = 0;
    if (!arc || !arc->fp || index >= arc->count) return -1;
    const Ai6ArcEntry *e = &arc->entries[index];
    if (e->packed > AI6_MAX_ENTRY_SIZE) return -1;

    uint8_t *in = (uint8_t *)malloc((size_t)e->packed + 1u);
    if (!in) return -1;
    if (fseeko(arc->fp, (off_t)e->offset, SEEK_SET) != 0 ||
        (e->packed > 0 && fread(in, 1, (size_t)e->packed, arc->fp) != (size_t)e->packed)) {
        free(in);
        return -1;
    }
    in[e->packed] = 0;
    *out_data = in;
    *out_size = (size_t)e->packed;
    return 0;
}

int ai6_arc_read_index(Ai6Archive *arc, uint32_t index, uint8_t **out_data, size_t *out_size) {
    *out_data = NULL;
    *out_size = 0;
    if (!arc || !arc->fp || index >= arc->count) return -1;
    const Ai6ArcEntry *e = &arc->entries[index];
    if (e->packed > AI6_MAX_ENTRY_SIZE || e->size > AI6_MAX_ENTRY_SIZE) return -1;

    uint8_t *in = NULL;
    size_t in_size = 0;
    if (ai6_arc_read_index_raw(arc, index, &in, &in_size) != 0) return -1;

    /* P0-5: Encode=0 or uncompressed entry (packed == size): return raw stored bytes directly
     * so uncompressed data.arc/mes.arc entries in Encode=1 archives are never corrupted by LZSS. */
    if (arc->encode_mode == 0 || e->packed == 0 || e->size == 0 || e->packed == e->size) {
        *out_data = in;
        *out_size = in_size;
        return 0;
    }

    uint8_t *out = (uint8_t *)malloc((size_t)e->size + 1u);
    if (!out) { free(in); return -1; }
    size_t written = 0;
    int rc = ai6_lzss_decompress_ex(in, in_size, out, (size_t)e->size, &written);
    if (rc == 0 && written > 0) {
        out[written] = 0;
        free(in);
        *out_data = out;
        *out_size = written;
        return 0;
    }
    free(out);
    free(in);
    return -1;
}

int ai6_arc_read_loose(const char *dir, const char *stem, const char *name,
                       uint8_t **out_data, size_t *out_size) {
    *out_data = NULL;
    *out_size = 0;
    if (!dir || !dir[0] || !name || !name[0]) return -1;
    const char *bn = base_name(name);
    char sub[640], found[768];
    if (stem && stem[0]) {
        if ((size_t)snprintf(sub, sizeof(sub), "%s/%s", dir, stem) < sizeof(sub)) {
            if (ai6_find_file_ci(sub, name, found, sizeof(found)) == 0 &&
                read_whole_file(found, out_data, out_size) == 0) {
                return 0;
            }
            if (bn != name && ai6_find_file_ci(sub, bn, found, sizeof(found)) == 0 &&
                read_whole_file(found, out_data, out_size) == 0) {
                return 0;
            }
        }
    }
    if (ai6_find_file_ci(dir, name, found, sizeof(found)) == 0 &&
        read_whole_file(found, out_data, out_size) == 0) {
        return 0;
    }
    if (bn != name && ai6_find_file_ci(dir, bn, found, sizeof(found)) == 0 &&
        read_whole_file(found, out_data, out_size) == 0) {
        return 0;
    }
    return -1;
}

int ai6_arc_read_name(Ai6Archive *arc, Ai6ZipOverlay *zip_overlay, const char *name,
                      uint8_t **out_data, size_t *out_size) {
    *out_data = NULL;
    *out_size = 0;
    if (!name || !name[0]) return -1;
    const char *bn = base_name(name);

    /* 1. Check loose-file overrides FIRST (ahead of ZIP overlay and base archive) */
    if (arc && arc->dir[0]) {
        if (ai6_arc_read_loose(arc->dir, arc->stem, name, out_data, out_size) == 0) {
            return 0;
        }
    }

    /* 2. Check ZIP overlay (e.g. xermaoarchive.bin) second */
    if (zip_overlay && zip_overlay->fp) {
        if (ai6_zip_read_name(zip_overlay, bn, out_data, out_size) == 0) return 0;
    }

    /* 3. Fallback to archive entry */
    if (!arc || !arc->fp) return -1;
    int idx = ai6_arc_find(arc, bn);
    if (idx < 0) return -1;
    return ai6_arc_read_index(arc, (uint32_t)idx, out_data, out_size);
}

/* ---- Minimal ZIP overlay reader (for xermaoarchive.bin) ---- */

void ai6_zip_close(Ai6ZipOverlay *zip) {
    if (!zip) return;
    if (zip->fp) fclose(zip->fp);
    free(zip->entries);
    free(zip->rel_ht);
    free(zip->base_ht);
    free(zip->norm_buf);
    free(zip->norm_off);
    memset(zip, 0, sizeof(*zip));
}

static void ai6_zip_build_index(Ai6ZipOverlay *zip) {
    if (!zip || zip->count == 0 || !zip->entries || zip->count > 0x3FFFFFFFu) return;
    uint32_t count = zip->count;
    uint32_t htsz = next_pow2_u32(count * 2u);
    uint32_t mask = htsz - 1u;

    size_t total_norm = 0;
    char tmp[264];
    for (uint32_t i = 0; i < count; i++) {
        total_norm += normalize_arc_relpath(zip->entries[i].name, tmp, sizeof(tmp)) + 1u;
    }

    uint32_t *rel_ht = (uint32_t *)malloc(htsz * sizeof(uint32_t));
    uint32_t *base_ht = (uint32_t *)malloc(htsz * sizeof(uint32_t));
    char *norm_buf = (char *)malloc(total_norm ? total_norm : 1u);
    uint32_t *norm_off = (uint32_t *)malloc(count * sizeof(uint32_t));
    if (!rel_ht || !base_ht || !norm_buf || !norm_off) {
        free(rel_ht);
        free(base_ht);
        free(norm_buf);
        free(norm_off);
        return;
    }
    memset(rel_ht, 0xFF, htsz * sizeof(uint32_t));
    memset(base_ht, 0xFF, htsz * sizeof(uint32_t));

    size_t off = 0;
    for (uint32_t i = 0; i < count; i++) {
        size_t nl = normalize_arc_relpath(zip->entries[i].name, tmp, sizeof(tmp));
        norm_off[i] = (uint32_t)off;
        memcpy(norm_buf + off, tmp, nl + 1u);
        off += nl + 1u;

        if (nl > 0) {
            uint32_t h = hash_ci(tmp) & mask;
            while (rel_ht[h] != UINT32_MAX) {
                uint32_t existing = rel_ht[h];
                if (eq_ci(norm_buf + norm_off[existing], tmp)) goto zskip_rel;
                h = (h + 1u) & mask;
            }
            rel_ht[h] = i;
        }
    zskip_rel:;

        const char *bn = base_name(zip->entries[i].name);
        if (bn[0]) {
            uint32_t h = hash_ci(bn) & mask;
            while (base_ht[h] != UINT32_MAX) {
                uint32_t existing = base_ht[h];
                if (eq_ci(base_name(zip->entries[existing].name), bn)) goto zskip_base;
                h = (h + 1u) & mask;
            }
            base_ht[h] = i;
        }
    zskip_base:;
    }

    zip->rel_ht = rel_ht;
    zip->base_ht = base_ht;
    zip->ht_mask = mask;
    zip->norm_buf = norm_buf;
    zip->norm_off = norm_off;
}

int ai6_zip_open(Ai6ZipOverlay *zip, const char *path) {
    memset(zip, 0, sizeof(*zip));
    if (!path) return -1;
    zip->fp = fopen(path, "rb");
    if (!zip->fp) return -1;
    if (fseeko(zip->fp, 0, SEEK_END) != 0) goto fail;
    off_t flen_off = ftello(zip->fp);
    if (flen_off < 22) goto fail;
    uint64_t flen = (uint64_t)flen_off;
    zip->file_len = flen;

    /* Scan tail up to 65KB for EOCD signature 0x06054b50 */
    size_t tail_len = (flen < 65558ULL) ? (size_t)flen : 65558u;
    uint8_t *tail = (uint8_t *)malloc(tail_len);
    if (!tail) goto fail;
    if (fseeko(zip->fp, (off_t)(flen - (uint64_t)tail_len), SEEK_SET) != 0 ||
        fread(tail, 1, tail_len, zip->fp) != tail_len) {
        free(tail);
        goto fail;
    }
    int64_t eocd = -1;
    for (int64_t i = (int64_t)tail_len - 22; i >= 0; i--) {
        if (tail[i] == 0x50 && tail[i+1] == 0x4b && tail[i+2] == 0x05 && tail[i+3] == 0x06) {
            eocd = i;
            break;
        }
    }
    if (eocd < 0) { free(tail); goto fail; }
    uint16_t count   = le16(tail + eocd + 10);
    uint32_t cd_size = le32(tail + eocd + 12);
    uint32_t cd_off  = le32(tail + eocd + 16);
    free(tail);
    if (cd_size > 64u * 1024u * 1024u || (uint64_t)cd_off > flen || (uint64_t)cd_size > flen - (uint64_t)cd_off) {
        goto fail;
    }

    uint8_t *cd = (uint8_t *)malloc(cd_size ? (size_t)cd_size : 1u);
    if (!cd) goto fail;
    if (fseeko(zip->fp, (off_t)cd_off, SEEK_SET) != 0 ||
        (cd_size > 0 && fread(cd, 1, (size_t)cd_size, zip->fp) != (size_t)cd_size)) {
        free(cd);
        goto fail;
    }

    zip->entries = (Ai6ZipEntry *)calloc(count ? count : 1u, sizeof(Ai6ZipEntry));
    if (!zip->entries) { free(cd); goto fail; }

    size_t pos = 0;
    uint32_t out_n = 0;
    for (uint32_t i = 0; i < count && pos <= (size_t)cd_size && (size_t)cd_size - pos >= 46u; i++) {
        if (le32(cd + pos) != 0x02014b50u) break;
        uint16_t method = le16(cd + pos + 10);
        uint32_t csize  = le32(cd + pos + 20);
        uint32_t usize  = le32(cd + pos + 24);
        uint16_t nlen   = le16(cd + pos + 28);
        uint16_t elen   = le16(cd + pos + 30);
        uint16_t clen   = le16(cd + pos + 32);
        uint32_t lhoff  = le32(cd + pos + 42);
        size_t extra_total = (size_t)nlen + (size_t)elen + (size_t)clen;
        if (extra_total > (size_t)cd_size - pos - 46u) break;
        Ai6ZipEntry *e = &zip->entries[out_n];
        size_t cp = nlen < 260 ? nlen : 260;
        memcpy(e->name, cd + pos + 46, cp);
        e->name[cp] = 0;
        e->method = method;
        e->comp_size = csize;
        e->uncomp_size = usize;
        e->local_header_off = (uint64_t)lhoff;
        out_n++;
        pos += 46u + extra_total;
    }
    zip->count = out_n;
    free(cd);
    ai6_zip_build_index(zip);
    return 0;

fail:
    ai6_zip_close(zip);
    return -1;
}

static const Ai6ZipEntry *ai6_zip_find_entry(const Ai6ZipOverlay *zip, const char *name) {
    if (!zip || !zip->fp || !name || !name[0] || zip->count == 0) return NULL;
    char norm_q[264];
    normalize_arc_relpath(name, norm_q, sizeof(norm_q));
    if (!norm_q[0]) return NULL;

    if (zip->rel_ht && zip->base_ht && zip->norm_buf && zip->norm_off) {
        uint32_t mask = zip->ht_mask;
        /* Pass 1: normalized relative path match (preserves subdirs like waka/ vs otto/) */
        uint32_t h = hash_ci(norm_q) & mask;
        while (zip->rel_ht[h] != UINT32_MAX) {
            uint32_t idx = zip->rel_ht[h];
            if (eq_ci(zip->norm_buf + zip->norm_off[idx], norm_q)) {
                return &zip->entries[idx];
            }
            h = (h + 1u) & mask;
        }
        /* Pass 2: basename fallback ONLY when query has no path separator */
        if (!strchr(name, '/') && !strchr(name, '\\')) {
            const char *bn = base_name(norm_q);
            h = hash_ci(bn) & mask;
            while (zip->base_ht[h] != UINT32_MAX) {
                uint32_t idx = zip->base_ht[h];
                if (eq_ci(base_name(zip->entries[idx].name), bn)) {
                    return &zip->entries[idx];
                }
                h = (h + 1u) & mask;
            }
        }
        return NULL;
    }

    for (uint32_t i = 0; i < zip->count; i++) {
        char norm_e[264];
        normalize_arc_relpath(zip->entries[i].name, norm_e, sizeof(norm_e));
        if (eq_ci(norm_e, norm_q)) return &zip->entries[i];
    }
    if (!strchr(name, '/') && !strchr(name, '\\')) {
        const char *bn = base_name(norm_q);
        for (uint32_t i = 0; i < zip->count; i++) {
            if (eq_ci(base_name(zip->entries[i].name), bn)) return &zip->entries[i];
        }
    }
    return NULL;
}

int ai6_zip_has_name(const Ai6ZipOverlay *zip, const char *name) {
    return ai6_zip_find_entry(zip, name) != NULL ? 1 : 0;
}

int ai6_zip_read_name(Ai6ZipOverlay *zip, const char *name, uint8_t **out_data, size_t *out_size) {
    *out_data = NULL;
    *out_size = 0;
    const Ai6ZipEntry *found = ai6_zip_find_entry(zip, name);
    if (!found) return -1;
    if (found->comp_size > AI6_MAX_ENTRY_SIZE || found->uncomp_size > AI6_MAX_ENTRY_SIZE) return -1;
    if (found->local_header_off > zip->file_len || zip->file_len - found->local_header_off < 30ULL) return -1;

    uint8_t lh[30];
    if (fseeko(zip->fp, (off_t)found->local_header_off, SEEK_SET) != 0 || fread(lh, 1, 30, zip->fp) != 30) {
        return -1;
    }
    if (le32(lh) != 0x04034b50u) return -1;
    uint16_t nlen = le16(lh + 26);
    uint16_t elen = le16(lh + 28);
    uint64_t data_off = found->local_header_off + 30ULL + (uint64_t)nlen + (uint64_t)elen;
    if (data_off > zip->file_len || (uint64_t)found->comp_size > zip->file_len - data_off) return -1;
    if (fseeko(zip->fp, (off_t)data_off, SEEK_SET) != 0) return -1;

    uint8_t *comp = (uint8_t *)malloc((size_t)found->comp_size + 1u);
    if (!comp) return -1;
    if (found->comp_size > 0 && fread(comp, 1, (size_t)found->comp_size, zip->fp) != (size_t)found->comp_size) {
        free(comp);
        return -1;
    }
    comp[found->comp_size] = 0;

    if (found->method == 0) {
        *out_data = comp;
        *out_size = (size_t)found->comp_size;
        return 0;
    }
    if (found->method != 8) { free(comp); return -1; }

    uint8_t *out = (uint8_t *)malloc((size_t)found->uncomp_size + 1u);
    if (!out) { free(comp); return -1; }
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    zs.next_in = comp;
    zs.avail_in = (uInt)found->comp_size;
    zs.next_out = out;
    zs.avail_out = (uInt)found->uncomp_size;
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) { free(comp); free(out); return -1; }
    int rc = inflate(&zs, Z_FINISH);
    size_t produced = (size_t)zs.total_out;
    inflateEnd(&zs);
    free(comp);
    if (rc != Z_STREAM_END || produced > (size_t)found->uncomp_size) {
        free(out);
        return -1;
    }
    out[produced] = 0;
    *out_data = out;
    *out_size = produced;
    return 0;
}

static int ends_with_ci(const char *s, const char *suffix) {
    size_t sl = strlen(s), sufl = strlen(suffix);
    if (sl < sufl) return 0;
    return eq_ci(s + (sl - sufl), suffix);
}

int ai6_zip_has_game_assets(const Ai6ZipOverlay *zip) {
    if (!zip || !zip->entries || zip->count == 0) return 0;
    static const char *k_exts[] = {
        ".mes", ".rmt", ".akb", ".area", ".ax",
        ".g16", ".g24", ".g32", ".mov", ".3dm"
    };
    for (uint32_t i = 0; i < zip->count; i++) {
        const char *en = zip->entries[i].name;
        for (size_t k = 0; k < sizeof(k_exts) / sizeof(k_exts[0]); k++) {
            if (ends_with_ci(en, k_exts[k])) return 1;
        }
    }
    return 0;
}
