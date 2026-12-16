#ifndef ELFHUB_SWITCH_RUNTIME_CAPTURE_H
#define ELFHUB_SWITCH_RUNTIME_CAPTURE_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

bool switch_capture_write(const char *directory, const char *extension, time_t now,
                          bool (*capture)(void *, const char *), void *context,
                          char *filename, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_SWITCH_RUNTIME_CAPTURE_H */
