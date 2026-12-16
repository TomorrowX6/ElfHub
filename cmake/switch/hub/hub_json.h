#ifndef ELFHUB_HUB_JSON_H
#define ELFHUB_HUB_JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HUB_JSON_NULL = 0,
    HUB_JSON_BOOL,
    HUB_JSON_NUMBER,
    HUB_JSON_STRING,
    HUB_JSON_ARRAY,
    HUB_JSON_OBJECT,
} HubJsonType;

typedef struct HubJson HubJson;

/* Parse strict UTF-8 JSON document up to max_bytes (0 = default 4 MiB limit). */
HubJson *hub_json_parse(const char *text, size_t max_bytes);
void hub_json_free(HubJson *node);

HubJsonType hub_json_type(const HubJson *node);
bool hub_json_is_object(const HubJson *node);
bool hub_json_is_array(const HubJson *node);
bool hub_json_is_string(const HubJson *node);
bool hub_json_is_number(const HubJson *node);
bool hub_json_is_bool(const HubJson *node);

const char *hub_json_string(const HubJson *node);
bool hub_json_bool(const HubJson *node, bool fallback);
bool hub_json_number(const HubJson *node, double *out);
bool hub_json_uint64(const HubJson *node, uint64_t *out);
bool hub_json_int64(const HubJson *node, int64_t *out);

size_t hub_json_len(const HubJson *node);
const HubJson *hub_json_at(const HubJson *node, size_t index);
const char *hub_json_key_at(const HubJson *object, size_t index);
const HubJson *hub_json_get(const HubJson *object, const char *key);
const char *hub_json_get_string(const HubJson *object, const char *key);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_HUB_JSON_H */
