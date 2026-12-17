#ifndef ELFHUB_PICKER_ART_H
#define ELFHUB_PICKER_ART_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

uint16_t *picker_art_load(const char *path, int width, int height);
uint16_t *picker_art_catalog(const char *name, int width, int height);
uint16_t *picker_art_cover(const char *directory, int width, int height);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_PICKER_ART_H */
