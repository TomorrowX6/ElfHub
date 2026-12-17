#include "local_import.h"
#include "fs_util.h"
#include "install_transaction.h"
#include "platform.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

uint16_t import_le16(const unsigned char *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

uint32_t import_le32(const unsigned char *p)
{
    return (uint32_t)import_le16(p) | ((uint32_t)import_le16(p + 2) << 16);
}

bool import_seek(FILE *file, uint64_t offset)
{
    return file && fseeko(file, (off_t)offset, SEEK_SET) == 0;
}

bool import_leaf(const char *name)
{
    if (!name || !*name || !strcmp(name, ".") || !strcmp(name, ".."))
        return false;
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
        if (*p == '/' || *p == '\\' || *p < 0x20 || *p == 0x7f)
            return false;
    }
    return true;
}

bool import_skip(const char *name, bool is_dir)
{
    if (!name || !*name)
        return true;
    if (!strcasecmp(name, "__MACOSX") || !strcasecmp(name, ".DS_Store") ||
        !strcasecmp(name, "Thumbs.db") || !strcasecmp(name, "desktop.ini"))
        return true;
    if (is_dir && (!strcasecmp(name, "DirectX") || !strcasecmp(name, "Redist")))
        return true;
    return false;
}

bool import_path(char out[HUB_PATH_SIZE], const char *base, const char *rel)
{
    if (!out || !base || !rel)
        return false;
    int n = snprintf(out, HUB_PATH_SIZE, "%s/%s", base, rel);
    return n > 0 && (size_t)n < HUB_PATH_SIZE;
}

bool import_mkdir(const char *path)
{
    return hub_mkdir_p(path);
}

bool import_update(const ImportCallbacks *cb, const char *detail, uint64_t done, uint64_t total)
{
    if (!cb)
        return true;
    if (cb->cancelled && cb->cancelled(cb->ctx))
        return false;
    if (cb->progress)
        return cb->progress(cb->ctx, detail ? detail : "", done, total);
    return true;
}

static bool has_ext_ci(const char *path, const char *ext)
{
    size_t pl = strlen(path), el = strlen(ext);
    return pl >= el && strcasecmp(path + pl - el, ext) == 0;
}

ImportSourceKind local_import_classify(const char *path)
{
    if (!path || !*path)
        return IMPORT_KIND_NONE;
    struct stat st;
    if (stat(path, &st) != 0)
        return IMPORT_KIND_NONE;
    if (S_ISDIR(st.st_mode))
        return IMPORT_KIND_FOLDER;
    if (!S_ISREG(st.st_mode))
        return IMPORT_KIND_NONE;
    if (has_ext_ci(path, ".iso") || has_ext_ci(path, ".mdf") || has_ext_ci(path, ".img"))
        return IMPORT_KIND_ISO;
    if (has_ext_ci(path, ".zip") || has_ext_ci(path, ".7z") || has_ext_ci(path, ".rar") ||
        has_ext_ci(path, ".tar") || has_ext_ci(path, ".tar.gz") || has_ext_ci(path, ".tgz") ||
        has_ext_ci(path, ".tar.xz") || has_ext_ci(path, ".tar.bz2"))
        return IMPORT_KIND_ARCHIVE;
    return IMPORT_KIND_NONE;
}

/* Recursively search up to depth 3 inside staging dir for the actual AI5/AI6 game root. */
static bool find_game_root_rec(const char *dir, unsigned depth, char out_dir[HUB_PATH_SIZE],
                               HubEngine *engine_out)
{
    if (hub_detect_elf_engine(dir, engine_out)) {
        snprintf(out_dir, HUB_PATH_SIZE, "%s", dir);
        return true;
    }
    if (depth == 0)
        return false;
    DIR *d = opendir(dir);
    if (!d)
        return false;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.')
            continue;
        char sub[HUB_PATH_SIZE];
        int n = snprintf(sub, sizeof(sub), "%s/%s", dir, ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(sub))
            continue;
        struct stat st;
        if (stat(sub, &st) == 0 && S_ISDIR(st.st_mode)) {
            if (find_game_root_rec(sub, depth - 1, out_dir, engine_out)) {
                closedir(d);
                return true;
            }
        }
    }
    closedir(d);
    return false;
}

enum { FOLDER_COPY_MAX_DEPTH = 32 };

typedef struct {
    char src[HUB_PATH_SIZE];
    char dst[HUB_PATH_SIZE];
} CopyFrame;

typedef struct {
    CopyFrame *frames;
    unsigned char *buf;
    const ImportCallbacks *cb;
    uint64_t total_bytes;
    uint64_t done_bytes;
    uint64_t last_progress_ns;
    unsigned last_permille;
} FolderCopyCtx;

static bool count_folder_bytes(const char *dir, unsigned depth, const ImportCallbacks *cb, uint64_t *total)
{
    if (depth > FOLDER_COPY_MAX_DEPTH)
        return true;
    if (cb && cb->cancelled && cb->cancelled(cb->ctx))
        return false;
    DIR *d = opendir(dir);
    if (!d)
        return false;
    char *child = malloc(HUB_PATH_SIZE);
    if (!child) {
        closedir(d);
        return false;
    }
    bool ok = true;
    struct dirent *ent;
    while (ok && (ent = readdir(d)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, ".."))
            continue;
        if (cb && cb->cancelled && cb->cancelled(cb->ctx)) {
            ok = false;
            break;
        }
        if ((size_t)snprintf(child, HUB_PATH_SIZE, "%s/%s", dir, ent->d_name) >= HUB_PATH_SIZE)
            continue;
        struct stat st;
        if (lstat(child, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode))
            ok = count_folder_bytes(child, depth + 1, cb, total);
        else if (S_ISREG(st.st_mode) && st.st_size > 0)
            *total += (uint64_t)st.st_size;
    }
    free(child);
    closedir(d);
    return ok;
}

static bool copy_folder_rec(FolderCopyCtx *ctx, const char *src_dir, const char *dst_dir, unsigned depth)
{
    if (depth > FOLDER_COPY_MAX_DEPTH)
        return false;
    if (ctx->cb && ctx->cb->cancelled && ctx->cb->cancelled(ctx->cb->ctx))
        return false;
    if (!hub_mkdir_p(dst_dir))
        return false;
    DIR *d = opendir(src_dir);
    if (!d)
        return false;
    CopyFrame *f = &ctx->frames[depth];
    bool ok = true;
    struct dirent *ent;
    while (ok && (ent = readdir(d)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, ".."))
            continue;
        if (ctx->cb && ctx->cb->cancelled && ctx->cb->cancelled(ctx->cb->ctx)) {
            ok = false;
            break;
        }
        if ((size_t)snprintf(f->src, sizeof(f->src), "%s/%s", src_dir, ent->d_name) >= sizeof(f->src) ||
            (size_t)snprintf(f->dst, sizeof(f->dst), "%s/%s", dst_dir, ent->d_name) >= sizeof(f->dst)) {
            ok = false;
            break;
        }
        struct stat st;
        if (lstat(f->src, &st) != 0) {
            ok = false;
            break;
        }
        if (S_ISDIR(st.st_mode)) {
            ok = copy_folder_rec(ctx, f->src, f->dst, depth + 1);
        } else if (S_ISREG(st.st_mode)) {
            FILE *in = fopen(f->src, "rb");
            FILE *out = in ? fopen(f->dst, "wb") : NULL;
            if (!in || !out) {
                if (in) fclose(in);
                if (out) fclose(out);
                ok = false;
                break;
            }
            for (;;) {
                if (ctx->cb && ctx->cb->cancelled && ctx->cb->cancelled(ctx->cb->ctx)) {
                    ok = false;
                    break;
                }
                size_t n = fread(ctx->buf, 1, 65536, in);
                if (n > 0) {
                    if (fwrite(ctx->buf, 1, n, out) != n) {
                        ok = false;
                        break;
                    }
                    ctx->done_bytes += n;
                    unsigned pm = ctx->total_bytes > 0 ? (unsigned)((ctx->done_bytes * 1000u) / ctx->total_bytes) : 0u;
                    uint64_t now = hub_monotonic_ns();
                    if (pm != ctx->last_permille || now - ctx->last_progress_ns >= UINT64_C(66000000)) {
                        ctx->last_permille = pm;
                        ctx->last_progress_ns = now;
                        if (!import_update(ctx->cb, ent->d_name, ctx->done_bytes, ctx->total_bytes)) {
                            ok = false;
                            break;
                        }
                    }
                }
                if (n < 65536) {
                    if (ferror(in))
                        ok = false;
                    break;
                }
            }
            fclose(in);
            if (fclose(out) != 0)
                ok = false;
        }
    }
    closedir(d);
    return ok;
}

static bool copy_folder_with_cb(const char *src_dir, const char *dst_dir, const ImportCallbacks *cb)
{
    /* Guard against copying a directory into itself */
    size_t slen = strlen(src_dir);
    while (slen > 1 && src_dir[slen - 1] == '/')
        --slen;
    if (slen > 0 && !strncmp(src_dir, dst_dir, slen) &&
        (dst_dir[slen] == '/' || dst_dir[slen] == '\0'))
        return false;

    uint64_t total = 0;
    if (!count_folder_bytes(src_dir, 0, cb, &total))
        return false;

    FolderCopyCtx ctx = {
        .frames = calloc(FOLDER_COPY_MAX_DEPTH + 1, sizeof(*ctx.frames)),
        .buf = malloc(65536),
        .cb = cb,
        .total_bytes = total,
        .done_bytes = 0,
        .last_progress_ns = 0,
        .last_permille = (unsigned)-1,
    };
    if (!ctx.frames || !ctx.buf) {
        free(ctx.frames);
        free(ctx.buf);
        return false;
    }
    bool ok = copy_folder_rec(&ctx, src_dir, dst_dir, 0);
    free(ctx.frames);
    free(ctx.buf);
    if (!ok)
        hub_remove_tree(dst_dir);
    return ok;
}

static void derive_clean_name(const char *source_path, char out[HUB_NAME_SIZE])
{
    const char *base = strrchr(source_path, '/');
    base = base ? base + 1 : source_path;
    snprintf(out, HUB_NAME_SIZE, "%s", base);
    /* Strip archive/disc extensions */
    static const char *const exts[] = {
        ".tar.gz", ".tar.xz", ".tar.bz2", ".zip", ".7z", ".rar", ".tar", ".tgz", ".iso", ".mdf", ".img"
    };
    for (size_t i = 0; i < sizeof(exts) / sizeof(*exts); ++i) {
        if (has_ext_ci(out, exts[i])) {
            out[strlen(out) - strlen(exts[i])] = '\0';
            break;
        }
    }
    for (char *p = out; *p; ++p) {
        if (*p == ':' || *p == '*' || *p == '?' || *p == '"' || *p == '<' || *p == '>' || *p == '|')
            *p = '_';
    }
    while (out[0] == '.' || out[0] == ' ')
        memmove(out, out + 1, strlen(out));
    size_t len = strlen(out);
    while (len > 0 && (out[len - 1] == ' ' || out[len - 1] == '.'))
        out[--len] = '\0';
    if (!out[0])
        snprintf(out, HUB_NAME_SIZE, "elf_game");
}

bool local_import_install(const char *root, const char *source_path,
                          const ImportCallbacks *cb, ImportResult *out)
{
    if (out)
        memset(out, 0, sizeof(*out));
    if (!root || !source_path) {
        if (out) snprintf(out->error, sizeof(out->error), "Invalid import arguments");
        return false;
    }

    ImportSourceKind kind = local_import_classify(source_path);
    if (kind == IMPORT_KIND_NONE) {
        if (out) snprintf(out->error, sizeof(out->error), "Unsupported source format");
        return false;
    }

    char tmp_root[HUB_PATH_SIZE];
    int tn = snprintf(tmp_root, sizeof(tmp_root), "%s/.import-work", root);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp_root) || !hub_mkdir_p(root)) {
        if (out) snprintf(out->error, sizeof(out->error), "Cannot prepare staging workspace");
        return false;
    }
    hub_remove_tree(tmp_root);

    bool staged = false;
    if (kind == IMPORT_KIND_FOLDER) {
        if (!import_update(cb, "Copying game folder...", 0, 0)) {
            if (out) snprintf(out->error, sizeof(out->error), "Import cancelled");
            return false;
        }
        staged = copy_folder_with_cb(source_path, tmp_root, cb);
    } else {
        if (!hub_mkdir_p(tmp_root)) {
            if (out) snprintf(out->error, sizeof(out->error), "Cannot create extract directory");
            return false;
        }
        if (kind == IMPORT_KIND_ISO)
            staged = import_iso(source_path, tmp_root, cb);
        else
            staged = import_archive_extract(source_path, tmp_root, cb);
    }

    if (!staged) {
        hub_remove_tree(tmp_root);
        if (out) snprintf(out->error, sizeof(out->error), "Failed to extract or copy source");
        return false;
    }

    char game_root[HUB_PATH_SIZE];
    HubEngine engine = HUB_AI5WIN;
    if (!find_game_root_rec(tmp_root, 3, game_root, &engine)) {
        hub_remove_tree(tmp_root);
        if (out) snprintf(out->error, sizeof(out->error), "No AI5WIN or AI6WIN game files detected");
        return false;
    }

    char folder_name[HUB_NAME_SIZE];
    derive_clean_name(source_path, folder_name);
    const ElfCatalogItem *cat = hub_catalog_match_name(folder_name);
    if (cat) {
        snprintf(folder_name, sizeof(folder_name), "%s", cat->id);
    } else if (strcmp(game_root, tmp_root) != 0) {
        const char *sub_leaf = strrchr(game_root, '/');
        if (sub_leaf && sub_leaf[1]) {
            const ElfCatalogItem *sub_cat = hub_catalog_match_name(sub_leaf + 1);
            if (sub_cat)
                snprintf(folder_name, sizeof(folder_name), "%s", sub_cat->id);
        }
    }

    /* Make unique name if an instance already exists */
    char final_name[HUB_NAME_SIZE];
    snprintf(final_name, sizeof(final_name), "%s", folder_name);
    for (int suffix = 2; suffix < 100; ++suffix) {
        HubGame cand;
        char cand_path[HUB_PATH_SIZE];
        struct stat st;
        if (hub_game_init(&cand, engine, final_name) &&
            hub_game_path(root, &cand, cand_path) &&
            stat(cand_path, &st) != 0)
            break;
        snprintf(final_name, sizeof(final_name), "%s_%d", folder_name, suffix);
    }

    HubInstallTx tx;
    if (!hub_install_begin(&tx, root, engine, final_name)) {
        hub_remove_tree(tmp_root);
        if (out) snprintf(out->error, sizeof(out->error), "Could not start install transaction");
        return false;
    }
    /* Move game_root contents into tx.stage */
    hub_remove_tree(tx.stage);
    if (hub_rename_dir(game_root, tx.stage) != 0) {
        hub_install_abort(&tx);
        hub_remove_tree(tmp_root);
        if (out) snprintf(out->error, sizeof(out->error), "Could not stage game directory");
        return false;
    }
    hub_remove_tree(tmp_root);

    if (!hub_install_commit(&tx)) {
        hub_install_abort(&tx);
        if (out) snprintf(out->error, sizeof(out->error), "Could not finalize installation");
        return false;
    }
    if (out)
        out->game = tx.game;
    return true;
}
