#include "ai6_arc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void write_le32(uint8_t *dst, uint32_t val) {
    for (int i = 0; i < 4; i++) dst[i] = (uint8_t)(val >> (8 * i));
}

static int test_archive(const char *path, int xor_names, int invalid) {
    const char *names[] = { "sample.mes", "1234567890123456789012345678.wav" };
    const char payload[] = "abcxyz";
    uint8_t bytes[84 + sizeof(payload) - 1] = {0};
    write_le32(bytes, 2);
    for (int i = 0; i < 2; i++) {
        uint8_t *entry = bytes + 4 + 40 * i;
        memcpy(entry, names[i], strlen(names[i]));
        write_le32(entry + 32, 84 + 3 * i + (invalid && i == 0));
        write_le32(entry + 36, 3);
        if (xor_names) {
            const uint8_t mask[] = {0x80, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01};
            for (int j = 0; j < 40; j++) entry[j] ^= mask[j % 8];
        }
    }
    memcpy(bytes + 84, payload, sizeof(payload) - 1);
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;
    size_t written = fwrite(bytes, 1, sizeof(bytes), fp);
    if (fclose(fp) != 0 || written != sizeof(bytes)) return -1;

    Ai6Archive arc;
    if (ai6_arc_open(&arc, path) != 0) return invalid ? 0 : -1;
    int ok = !invalid && arc.count == 2;
    for (int i = 0; ok && i < 2; i++) {
        uint8_t *data = NULL;
        size_t size = 0;
        ok = ai6_arc_find(&arc, names[i]) == i &&
             ai6_arc_read_index(&arc, (uint32_t)i, &data, &size) == 0 &&
             size == 3 && memcmp(data, payload + 3 * i, size) == 0;
        free(data);
    }
    ai6_arc_close(&arc);
    return ok ? 0 : -1;
}

int main(void) {
    char path[] = "/tmp/ai6-arc-test-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) return 1;
    close(fd);
    int failed = test_archive(path, 0, 0) || test_archive(path, 1, 0) ||
                 test_archive(path, 1, 1);
    unlink(path);
    if (failed) fprintf(stderr, "40-byte ARC parser test failed\n");
    return failed;
}
