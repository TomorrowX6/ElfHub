#include "online_manifest.h"
#include "hub_json.h"
#include "install_transaction.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char k_hex[] = "0123456789abcdef";

static bool valid_sha(const char *value, char result[ONLINE_SHA_SIZE])
{
    if (!value || strlen(value) != ONLINE_SHA_SIZE - 1)
        return false;
    for (size_t i = 0; i < ONLINE_SHA_SIZE - 1; ++i) {
        char c = value[i];
        if (c >= 'A' && c <= 'F')
            c = (char)(c + ('a' - 'A'));
        if (!strchr(k_hex, c))
            return false;
        result[i] = c;
    }
    result[ONLINE_SHA_SIZE - 1] = '\0';
    return true;
}

static int compare_entry(const void *a, const void *b)
{
    const OnlineEntry *x = a, *y = b;
    return strcasecmp(x->path, y->path);
}

static bool has_collisions(const OnlineManifest *manifest)
{
    for (size_t i = 0; i < manifest->count; ++i) {
        char name[HUB_PATH_SIZE];
        const OnlineEntry *entry = &manifest->files[i];
        if (i > 0 && !strcasecmp(manifest->files[i - 1].path, entry->path))
            return true;
        snprintf(name, sizeof(name), "%s", entry->path);
        for (char *p = strchr(name, '/'); p; p = strchr(p + 1, '/')) {
            *p = '\0';
            OnlineEntry parent = {.path = name};
            if (bsearch(&parent, manifest->files, manifest->count, sizeof(*entry), compare_entry))
                return true;
            *p = '/';
        }
    }
    return false;
}

bool online_is_cn_patch_entry(const OnlineEntry *entry)
{
    if (!entry || !entry->extract || !entry->path)
        return false;
    const char *leaf = strrchr(entry->path, '/');
    leaf = leaf ? leaf + 1 : entry->path;
    if (!strcasecmp(leaf, "patch_cn.zip") || !strcasecmp(leaf, "cn_patch.zip"))
        return true;
    /* Check case-insensitive substring "cn_patch" */
    for (const char *p = leaf; *p; ++p) {
        if (!strncasecmp(p, "cn_patch", 8))
            return true;
    }
    return false;
}

bool online_manifest_parse(const char *json, OnlineManifest *out)
{
    if (!json || !out)
        return false;
    OnlineManifest manifest = {0};
    HubJson *doc = hub_json_parse(json, ONLINE_MANIFEST_LIMIT);
    if (!doc || !hub_json_is_object(doc))
        goto fail;

    const char *base_name = hub_json_get_string(doc, "baseName");
    const char *game_name = hub_json_get_string(doc, "gameName");
    const HubJson *files = hub_json_get(doc, "files");
    if (!hub_json_is_array(files))
        goto fail;
    size_t count = hub_json_len(files);
    if (count < 1 || count > 8192)
        goto fail;

    if (base_name && *base_name) {
        HubGame checked;
        if (strchr(base_name, '/') || !hub_install_relative_path(base_name) ||
            !hub_game_init(&checked, HUB_AI5WIN, base_name))
            goto fail;
        snprintf(manifest.folder, sizeof(manifest.folder), "%s", base_name);
    }
    if (game_name && *game_name)
        snprintf(manifest.game_name, sizeof(manifest.game_name), "%s", game_name);

    manifest.files = calloc(count, sizeof(*manifest.files));
    if (!manifest.files)
        goto fail;
    manifest.count = count;

    for (size_t i = 0; i < count; ++i) {
        const HubJson *item = hub_json_at(files, i);
        OnlineEntry *entry = &manifest.files[i];
        entry->order = i;
        if (!hub_json_is_object(item))
            goto fail;
        const char *path = hub_json_get_string(item, "path");
        const char *key = hub_json_get_string(item, "key");
        const char *sha = hub_json_get_string(item, "sha256");
        const HubJson *sz_node = hub_json_get(item, "size");
        const HubJson *ex_node = hub_json_get(item, "extract");
        uint64_t sz = 0;
        char url[ONLINE_URL_SIZE];
        if (!path || strlen(path) >= HUB_PATH_SIZE || !key ||
            !online_payload_url("game", key, url) ||
            !valid_sha(sha, entry->sha256) ||
            !hub_json_uint64(sz_node, &sz) || sz > ONLINE_FILE_LIMIT ||
            (ex_node && !hub_json_is_bool(ex_node)))
            goto fail;
        entry->path = strdup(path);
        entry->key = strdup(key);
        if (!entry->path || !entry->key)
            goto fail;
        for (char *p = entry->path; *p; ++p)
            if (*p == '\\')
                *p = '/';
        if (!hub_install_relative_path(entry->path) ||
            !strncasecmp(entry->path, ONLINE_MARKER, sizeof(ONLINE_MARKER) - 1))
            goto fail;
        entry->size = sz;
        entry->extract = ex_node ? hub_json_bool(ex_node, false) : false;
        manifest.total += entry->size;
        if (!entry->extract)
            manifest.direct_bytes += entry->size;
    }

    qsort(manifest.files, manifest.count, sizeof(*manifest.files), compare_entry);
    if (has_collisions(&manifest))
        goto fail;

    hub_json_free(doc);
    *out = manifest;
    return true;
fail:
    hub_json_free(doc);
    online_manifest_free(&manifest);
    return false;
}

void online_manifest_free(OnlineManifest *manifest)
{
    if (!manifest)
        return;
    for (size_t i = 0; i < manifest->count; ++i) {
        free(manifest->files[i].path);
        free(manifest->files[i].key);
    }
    free(manifest->files);
    memset(manifest, 0, sizeof(*manifest));
}

bool online_payload_url(const char *id, const char *key, char url[ONLINE_URL_SIZE])
{
    if (!id || !*id || strspn(id, "abcdefghijklmnopqrstuvwxyz0123456789_-") != strlen(id) ||
        (key && !hub_install_relative_path(key)))
        return false;
    int n = snprintf(url, ONLINE_URL_SIZE, "%s/%s/%s", ONLINE_CDN_ROOT, id,
                     key ? "files/" : "manifest.json");
    if (n <= 0 || n >= ONLINE_URL_SIZE)
        return false;
    if (!key)
        return true;
    char *out = url + n;
    for (const unsigned char *p = (const unsigned char *)key; *p; ++p) {
        unsigned char c = *p;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || strchr("-_.~/", c)) {
            if (out >= url + ONLINE_URL_SIZE - 1)
                return false;
            *out++ = (char)c;
        } else {
            if (out >= url + ONLINE_URL_SIZE - 3)
                return false;
            *out++ = '%';
            *out++ = k_hex[c >> 4];
            *out++ = k_hex[c & 15];
        }
    }
    *out = '\0';
    return true;
}

bool online_strong_etag(const char *value)
{
    if (!value)
        return false;
    size_t n = strlen(value);
    if (n < 3 || n >= ONLINE_ETAG_SIZE || value[0] != '"' || value[n - 1] != '"')
        return false;
    for (size_t i = 1; i < n - 1; ++i)
        if ((unsigned char)value[i] <= 32 || value[i] == '"' || value[i] == 127)
            return false;
    return true;
}

static bool parse_u64(const char **in, uint64_t *value)
{
    const char *p = *in;
    *value = 0;
    if (*p < '0' || *p > '9')
        return false;
    for (; *p >= '0' && *p <= '9'; ++p) {
        unsigned d = (unsigned)(*p - '0');
        if (*value > (UINT64_MAX - d) / 10u)
            return false;
        *value = *value * 10u + d;
    }
    *in = p;
    return true;
}

bool online_content_range(const char *value, uint64_t start, uint64_t size)
{
    if (!value || !size || strncasecmp(value, "bytes ", 6) != 0)
        return false;
    uint64_t first = 0, last = 0, total = 0;
    value += 6;
    return parse_u64(&value, &first) && *value++ == '-' &&
           parse_u64(&value, &last) && *value++ == '/' &&
           parse_u64(&value, &total) && *value == '\0' &&
           first == start && last >= first && last == size - 1 && total == size;
}

bool online_resume_matches(const char *range, const char *tag, const char *previous_tag,
                           uint64_t start, uint64_t size)
{
    return start > 0 && online_content_range(range, start, size) &&
           online_strong_etag(tag) && previous_tag && strcmp(tag, previous_tag) == 0;
}
