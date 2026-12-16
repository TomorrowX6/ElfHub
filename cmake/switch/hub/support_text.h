#ifndef ELFHUB_SUPPORT_TEXT_H
#define ELFHUB_SUPPORT_TEXT_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char **lines;
    size_t count;
} HubTextDoc;

bool hub_text_doc_load_file(const char *path, size_t max_bytes, HubTextDoc *doc);
bool hub_text_doc_from_string(const char *text, HubTextDoc *doc);
void hub_text_doc_free(HubTextDoc *doc);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_SUPPORT_TEXT_H */
