#include "local_import.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define SECTOR 2048
#define ISO_FILE_BUF_BYTES (32 * SECTOR)

typedef struct {
    unsigned char sector[SECTOR];
    char name[HUB_NAME_SIZE];
    char path[HUB_PATH_SIZE];
} IsoDirFrame;

typedef struct {
    FILE *file;
    uint64_t size;
    unsigned stride;
    unsigned offset;
    bool joliet;
    unsigned char *file_buf;
    IsoDirFrame *dir_frames;
} IsoImage;

typedef struct {
    uint32_t block;
    uint32_t size;
} IsoExtent;

static uint32_t iso_be32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static bool is_valid_utf8_bytes(const unsigned char *s, size_t len)
{
    size_t i = 0;
    while (i < len) {
        unsigned char b0 = s[i];
        if (b0 < 0x80) {
            ++i;
        } else if ((b0 & 0xE0) == 0xC0) {
            if (i + 1 >= len || (s[i + 1] & 0xC0) != 0x80) return false;
            unsigned cp = ((unsigned)(b0 & 0x1F) << 6) | (unsigned)(s[i + 1] & 0x3F);
            if (cp < 0x80) return false;
            i += 2;
        } else if ((b0 & 0xF0) == 0xE0) {
            if (i + 2 >= len || (s[i + 1] & 0xC0) != 0x80 || (s[i + 2] & 0xC0) != 0x80) return false;
            unsigned cp = ((unsigned)(b0 & 0x0F) << 12) | ((unsigned)(s[i + 1] & 0x3F) << 6) |
                          (unsigned)(s[i + 2] & 0x3F);
            if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
            i += 3;
        } else if ((b0 & 0xF8) == 0xF0) {
            if (i + 3 >= len || (s[i + 1] & 0xC0) != 0x80 ||
                (s[i + 2] & 0xC0) != 0x80 || (s[i + 3] & 0xC0) != 0x80) return false;
            unsigned cp = ((unsigned)(b0 & 0x07) << 18) | ((unsigned)(s[i + 1] & 0x3F) << 12) |
                          ((unsigned)(s[i + 2] & 0x3F) << 6) | (unsigned)(s[i + 3] & 0x3F);
            if (cp < 0x10000 || cp > 0x10FFFF) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

static bool is_fat32_illegal(char c)
{
    return c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|';
}

static bool block_read(const IsoImage *image, uint64_t lba, void *buffer, size_t n)
{
    uint64_t position = lba * image->stride + image->offset;
    return position <= image->size && n <= image->size - position &&
           import_seek(image->file, position) && fread(buffer, 1, n, image->file) == n;
}

static bool parse_extent(const unsigned char *record, IsoExtent *e)
{
    uint32_t lba = import_le32(record + 2);
    e->block = lba + record[1];
    e->size = import_le32(record + 10);
    return e->block >= lba && lba == iso_be32(record + 6) && e->size == iso_be32(record + 14) &&
           !record[26] && !record[27] && !(record[25] & 128);
}

static bool find_descriptor(IsoImage *image, IsoExtent *root)
{
    static const unsigned formats[][2] = {
        {2048, 0}, {2352, 16}, {2352, 24}, {2448, 16}, {2448, 24}
    };
    unsigned char *data = image->dir_frames[0].sector;
    for (size_t f = 0; f < sizeof(formats) / sizeof(*formats); ++f) {
        image->stride = formats[f][0];
        image->offset = formats[f][1];
        image->joliet = false;
        bool primary = false;
        IsoExtent pvd = {0}, svd = {0};
        for (uint64_t lba = 16; lba < 256; ++lba) {
            if (!block_read(image, lba, data, SECTOR) || memcmp(data + 1, "CD001", 5) != 0 ||
                data[6] != 1)
                break;
            if (data[0] == 255) {
                if (!primary)
                    break;
                *root = image->joliet ? svd : pvd;
                return true;
            }
            bool joliet = (data[0] == 2 && data[88] == '%' && data[89] == '/' &&
                           (data[90] == '@' || data[90] == 'C' || data[90] == 'E'));
            if (data[0] != 1 && !joliet)
                continue;
            const unsigned char *record = data + 156;
            IsoExtent e;
            if (import_le16(data + 128) != SECTOR || data[130] != 8 || data[131] ||
                record[0] < 34 || !(record[25] & 2) || !parse_extent(record, &e) || !e.size)
                break;
            if (joliet) {
                image->joliet = true;
                svd = e;
            } else {
                primary = true;
                pvd = e;
            }
        }
    }
    return false;
}

static bool decode_name(const IsoImage *image, const unsigned char *data, size_t len,
                        char name[HUB_NAME_SIZE])
{
    size_t n = 0;
    if (image->joliet) {
        if (len % 2)
            return false;
        for (size_t i = 0; i < len; i += 2) {
            unsigned c = ((unsigned)data[i] << 8) | data[i + 1];
            if (!c || (c >= 0xd800 && c <= 0xdfff))
                return false;
            if (n + 3 >= HUB_NAME_SIZE)
                return false;
            if (c < 0x80) {
                name[n++] = (char)c;
            } else if (c < 0x800) {
                name[n++] = (char)(0xc0 | (c >> 6));
                name[n++] = (char)(0x80 | (c & 63));
            } else {
                name[n++] = (char)(0xe0 | (c >> 12));
                name[n++] = (char)(0x80 | ((c >> 6) & 63));
                name[n++] = (char)(0x80 | (c & 63));
            }
        }
    } else {
        if (len == 0 || memchr(data, 0, len))
            return false;
        if (is_valid_utf8_bytes(data, len)) {
            if (len >= HUB_NAME_SIZE)
                return false;
            memcpy(name, data, len);
            n = len;
        } else {
            /* Hex-escape non-UTF-8 bytes (e.g. Shift-JIS/GBK in non-Joliet ISO) so FAT32 never fails. */
            static const char hex[] = "0123456789ABCDEF";
            for (size_t i = 0; i < len; ++i) {
                unsigned char b = data[i];
                if (b < 0x80) {
                    if (n + 1 >= HUB_NAME_SIZE)
                        return false;
                    name[n++] = (char)b;
                } else {
                    if (n + 3 >= HUB_NAME_SIZE)
                        return false;
                    name[n++] = '_';
                    name[n++] = hex[b >> 4];
                    name[n++] = hex[b & 0xF];
                }
            }
        }
    }
    name[n] = '\0';
    char *version = strrchr(name, ';');
    if (version && version[1] && version[1 + strspn(version + 1, "0123456789")] == '\0')
        *version = '\0';
    for (char *p = name; *p; ++p)
        if (is_fat32_illegal(*p))
            *p = '_';
    n = strlen(name);
    while (n > 0 && (name[n - 1] == '.' || name[n - 1] == ' '))
        name[--n] = '\0';
    return import_leaf(name);
}

static bool extract_file(const IsoImage *image, IsoExtent file, const char *path,
                         const char *name, const ImportCallbacks *cb)
{
    FILE *out = fopen(path, "wbx");
    if (!out)
        return false;
    uint64_t written = 0;
    bool ok = true;
    unsigned char *buffer = image->file_buf;
    while (ok && written < file.size) {
        size_t capacity = (image->stride == SECTOR) ? ISO_FILE_BUF_BYTES : SECTOR;
        size_t n = (file.size - written < capacity) ? (size_t)(file.size - written) : capacity;
        ok = block_read(image, (uint64_t)file.block + written / SECTOR, buffer, n) &&
             fwrite(buffer, 1, n, out) == n &&
             import_update(cb, name, written + n, file.size);
        written += n;
    }
    return fclose(out) == 0 && ok;
}

static bool extract_dir(const IsoImage *image, IsoExtent dir, const char *dest, unsigned depth,
                        uint32_t parents[IMPORT_DEPTH + 1], const ImportCallbacks *cb)
{
    if (depth > IMPORT_DEPTH || !dir.size)
        return false;
    for (unsigned i = 0; i < depth; ++i)
        if (dir.block == parents[i])
            return false;
    parents[depth] = dir.block;

    IsoDirFrame *frame = &image->dir_frames[depth];
    unsigned char *sector = frame->sector;
    for (uint64_t pos = 0; pos < dir.size; pos += SECTOR) {
        size_t n = (dir.size - pos < SECTOR) ? (size_t)(dir.size - pos) : SECTOR;
        if (!import_update(cb, "Reading disc directory", pos, dir.size) ||
            !block_read(image, (uint64_t)dir.block + pos / SECTOR, sector, n))
            return false;
        for (size_t p = 0; p < n && sector[p]; ) {
            const unsigned char *rec = sector + p;
            size_t len = rec[0];
            if (len < 34 || len > n - p || !rec[32] || rec[32] > len - 33)
                return false;
            p += len;
            if (rec[32] == 1 && rec[33] < 2)
                continue;
            if (!decode_name(image, rec + 33, rec[32], frame->name))
                return false;
            bool is_dir = (rec[25] & 2) != 0;
            if (import_skip(frame->name, is_dir))
                continue;
            IsoExtent e;
            if (!parse_extent(rec, &e) || !import_path(frame->path, dest, frame->name))
                return false;
            if (is_dir) {
                if (!import_mkdir(frame->path) || !extract_dir(image, e, frame->path, depth + 1, parents, cb))
                    return false;
            } else {
                if (!extract_file(image, e, frame->path, frame->name, cb))
                    return false;
            }
        }
    }
    return true;
}

bool import_iso(const char *source, const char *dest, const ImportCallbacks *cb)
{
    IsoImage image = {.file = fopen(source, "rb")};
    if (!image.file)
        return false;
    image.file_buf = malloc(ISO_FILE_BUF_BYTES);
    image.dir_frames = calloc(IMPORT_DEPTH + 1, sizeof(*image.dir_frames));
    if (!image.file_buf || !image.dir_frames) {
        free(image.file_buf);
        free(image.dir_frames);
        fclose(image.file);
        return false;
    }

    struct stat st;
    IsoExtent root;
    uint32_t parents[IMPORT_DEPTH + 1];
    bool ok = fstat(fileno(image.file), &st) == 0 && st.st_size >= 0;
    if (ok) {
        image.size = (uint64_t)st.st_size;
        ok = find_descriptor(&image, &root) && extract_dir(&image, root, dest, 0, parents, cb);
    }
    free(image.file_buf);
    free(image.dir_frames);
    fclose(image.file);
    return ok;
}
