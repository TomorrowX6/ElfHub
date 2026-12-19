#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include "update_check.h"
#include "fs_util.h"
#include "hub_json.h"
#include "model.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static bool update_disabled_path(char out[HUB_PATH_SIZE], const char *root)
{
    return hub_join(out, HUB_PATH_SIZE, root, "update-check-disabled-v1");
}

bool hub_update_enabled(const char *root)
{
    char path[HUB_PATH_SIZE];
    if (!root || !update_disabled_path(path, root))
        return false;
    return access(path, F_OK) != 0 && errno == ENOENT;
}

bool hub_update_set_enabled(const char *root, bool enabled)
{
    char path[HUB_PATH_SIZE];
    if (!root || !update_disabled_path(path, root))
        return false;
    if (enabled)
        return unlink(path) == 0 || errno == ENOENT;
    return hub_mkdir_p(root) && hub_atomic_write_file(path, "1\n", 2);
}

bool hub_update_valid_commit(const char *commit)
{
    if (!commit)
        return false;
    size_t len = strlen(commit);
    if (len < 7 || len > 40)
        return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)commit[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    }
    return true;
}

static bool parse_semver_triplet(const char *s, int out[3])
{
    out[0] = out[1] = out[2] = 0;
    if (!s)
        return false;
    while (*s && !isdigit((unsigned char)*s))
        ++s;
    if (!isdigit((unsigned char)*s))
        return false;
    int idx = 0;
    while (*s && idx < 3) {
        char *end = NULL;
        long val = strtol(s, &end, 10);
        if (end == s || val < 0)
            break;
        out[idx++] = (int)val;
        s = end;
        if (*s == '.')
            ++s;
        else
            break;
    }
    return idx > 0;
}

int hub_update_compare_semver(const char *a, const char *b)
{
    int va[3] = {0, 0, 0}, vb[3] = {0, 0, 0};
    bool ok_a = parse_semver_triplet(a, va);
    bool ok_b = parse_semver_triplet(b, vb);
    if (!ok_a && !ok_b)
        return 0;
    if (!ok_a)
        return -1;
    if (!ok_b)
        return 1;
    for (int i = 0; i < 3; ++i) {
        if (va[i] < vb[i]) return -1;
        if (va[i] > vb[i]) return 1;
    }
    return 0;
}

bool hub_update_version_is_newer(const char *current_ver, const char *candidate_ver)
{
    return hub_update_compare_semver(current_ver, candidate_ver) < 0;
}

static bool strcasestr_present(const char *hay, const char *needle)
{
    if (!hay || !needle || !*needle)
        return false;
    size_t nlen = strlen(needle);
    for (; *hay; ++hay) {
        if (strncasecmp(hay, needle, nlen) == 0)
            return true;
    }
    return false;
}

static void extract_version_from_tag(const char *tag, char out[32])
{
    out[0] = '\0';
    if (!tag)
        return;
    const char *p = tag;
    while (*p && !isdigit((unsigned char)*p))
        ++p;
    size_t w = 0;
    while (*p && w + 1 < 32 && (isdigit((unsigned char)*p) || *p == '.'))
        out[w++] = *p++;
    out[w] = '\0';
}

static void extract_sha256_field(const char *s, char out[65])
{
    out[0] = '\0';
    if (!s)
        return;
    while (*s == ' ' || *s == '\t')
        ++s;
    if (strncasecmp(s, "sha256:", 7) == 0)
        s += 7;
    while (*s == ' ' || *s == '\t')
        ++s;
    if (strlen(s) < 64)
        return;
    for (size_t i = 0; i < 64; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!isxdigit(c))
            return;
        out[i] = (char)tolower(c);
    }
    if (s[64] != '\0' && !isspace((unsigned char)s[64])) {
        out[0] = '\0';
        return;
    }
    out[64] = '\0';
}

static void copy_notes_summary(const char *src, char out[512])
{
    out[0] = '\0';
    if (!src)
        return;
    while (*src && (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n'))
        ++src;
    size_t w = 0;
    while (*src && w + 1 < 512) {
        if (*src == '\r') {
            ++src;
            continue;
        }
        out[w++] = *src++;
    }
    while (w > 0 && (out[w - 1] == ' ' || out[w - 1] == '\t' || out[w - 1] == '\n'))
        --w;
    out[w] = '\0';
}

static const char *path_basename(const char *p)
{
    if (!p)
        return "";
    const char *slash = strrchr(p, '/');
    const char *bslash = strrchr(p, '\\');
    const char *sep = slash > bslash ? slash : bslash;
    return sep ? sep + 1 : p;
}

bool hub_update_parse_sha256sums(const char *text, const char *asset_name, char out[65])
{
    if (out)
        out[0] = '\0';
    if (!text || !asset_name || !*asset_name || !out)
        return false;

    const char *target_base = path_basename(asset_name);
    const char *p = text;
    while (*p) {
        while (*p == '\r' || *p == '\n')
            ++p;
        const char *line = p;
        while (*p && *p != '\r' && *p != '\n')
            ++p;
        size_t len = (size_t)(p - line);
        while (len > 0 && (line[0] == ' ' || line[0] == '\t')) {
            ++line;
            --len;
        }
        while (len > 0 && (line[len - 1] == ' ' || line[len - 1] == '\t'))
            --len;
        if (len < 66 || line[0] == '#')
            continue;

        bool hex_ok = true;
        char digest[65];
        for (size_t i = 0; i < 64; ++i) {
            unsigned char c = (unsigned char)line[i];
            if (!isxdigit(c)) {
                hex_ok = false;
                break;
            }
            digest[i] = (char)tolower(c);
        }
        digest[64] = '\0';
        if (!hex_ok || (line[64] != ' ' && line[64] != '\t'))
            continue;

        size_t pos = 64;
        while (pos < len && (line[pos] == ' ' || line[pos] == '\t'))
            ++pos;
        if (pos < len && line[pos] == '*')
            ++pos;
        if (pos >= len)
            continue;

        char cand[256];
        size_t clen = len - pos;
        if (clen >= sizeof(cand))
            clen = sizeof(cand) - 1;
        memcpy(cand, line + pos, clen);
        cand[clen] = '\0';

        const char *cand_base = path_basename(cand);
        if (strcasecmp(cand, asset_name) == 0 || strcasecmp(cand_base, target_base) == 0) {
            memcpy(out, digest, 65);
            return true;
        }
    }
    return false;
}

bool hub_update_parse_github_release(const char *json, HubUpdateRelease *out)
{
    if (!json || !out)
        return false;
    memset(out, 0, sizeof(*out));
    HubJson *root = hub_json_parse(json, 0);
    if (!hub_json_is_object(root)) {
        hub_json_free(root);
        return false;
    }

    const char *tag = hub_json_get_string(root, "tag_name");
    const char *html = hub_json_get_string(root, "html_url");
    const char *commit = hub_json_get_string(root, "target_commitish");
    const char *body = hub_json_get_string(root, "body");
    if (!tag || !*tag) {
        hub_json_free(root);
        return false;
    }
    snprintf(out->tag, sizeof(out->tag), "%s", tag);
    extract_version_from_tag(tag, out->version);
    if (html && strncmp(html, "https://", 8) == 0)
        snprintf(out->html_url, sizeof(out->html_url), "%s", html);
    else
        snprintf(out->html_url, sizeof(out->html_url), "%s", ELFHUB_UPDATE_RELEASES_URL);
    if (commit && hub_update_valid_commit(commit))
        snprintf(out->commit, sizeof(out->commit), "%s", commit);
    copy_notes_summary(body, out->notes);

    const HubJson *assets = hub_json_get(root, "assets");
    if (hub_json_is_array(assets)) {
        size_t n = hub_json_len(assets);
        for (size_t i = 0; i < n; ++i) {
            const HubJson *a = hub_json_at(assets, i);
            const char *name = hub_json_get_string(a, "name");
            const char *url = hub_json_get_string(a, "browser_download_url");
            if (!name || !url || strncmp(url, "https://", 8) != 0)
                continue;
            if (!out->checksums_url[0] &&
                (strcasecmp(name, "SHA256SUMS.txt") == 0 || strcasecmp(name, "SHA256SUMS") == 0)) {
                snprintf(out->checksums_url, sizeof(out->checksums_url), "%s", url);
                continue;
            }
            if (out->has_asset)
                continue;
            if (!strcasestr_present(name, "switch") || !strcasestr_present(name, ".zip"))
                continue;
            snprintf(out->asset_name, sizeof(out->asset_name), "%s", name);
            snprintf(out->download_url, sizeof(out->download_url), "%s", url);
            uint64_t sz = 0;
            if (hub_json_uint64(hub_json_get(a, "size"), &sz))
                out->size = sz;
            extract_sha256_field(hub_json_get_string(a, "digest"), out->sha256);
            out->has_asset = true;
        }
    }

    hub_json_free(root);
    return out->version[0] != '\0' || out->tag[0] != '\0';
}

bool hub_update_parse_switch_mirror(const char *json, HubUpdateRelease *out)
{
    if (!json || !out)
        return false;
    memset(out, 0, sizeof(*out));
    HubJson *root = hub_json_parse(json, 0);
    if (!hub_json_is_object(root)) {
        hub_json_free(root);
        return false;
    }

    const char *ver = hub_json_get_string(root, "version");
    const char *tag = hub_json_get_string(root, "tag");
    if (!tag || !*tag)
        tag = hub_json_get_string(root, "tag_name");
    const char *commit = hub_json_get_string(root, "commit");
    const char *url = hub_json_get_string(root, "download_url");
    if (!url || !*url)
        url = hub_json_get_string(root, "downloadUrl");
    if (!url || !*url)
        url = hub_json_get_string(root, "url");
    const char *asset = hub_json_get_string(root, "asset_name");
    if (!asset || !*asset)
        asset = hub_json_get_string(root, "filename");
    const char *sha = hub_json_get_string(root, "sha256");
    const char *notes = hub_json_get_string(root, "notes");
    if (!notes || !*notes)
        notes = hub_json_get_string(root, "body");
    const char *html = hub_json_get_string(root, "html_url");

    if (ver && *ver)
        snprintf(out->version, sizeof(out->version), "%s", ver);
    if (tag && *tag)
        snprintf(out->tag, sizeof(out->tag), "%s", tag);
    else if (ver && *ver)
        snprintf(out->tag, sizeof(out->tag), "v%s", ver);
    if (!out->version[0] && out->tag[0])
        extract_version_from_tag(out->tag, out->version);
    if (commit && hub_update_valid_commit(commit))
        snprintf(out->commit, sizeof(out->commit), "%s", commit);
    if (html && strncmp(html, "https://", 8) == 0)
        snprintf(out->html_url, sizeof(out->html_url), "%s", html);
    else
        snprintf(out->html_url, sizeof(out->html_url), "%s", ELFHUB_UPDATE_RELEASES_URL);
    copy_notes_summary(notes, out->notes);

    if (url && strncmp(url, "https://", 8) == 0) {
        snprintf(out->download_url, sizeof(out->download_url), "%s", url);
        if (asset && *asset) {
            snprintf(out->asset_name, sizeof(out->asset_name), "%s", asset);
        } else {
            const char *base = path_basename(url);
            if (base && *base && strcasestr_present(base, ".zip"))
                snprintf(out->asset_name, sizeof(out->asset_name), "%s", base);
            else
                snprintf(out->asset_name, sizeof(out->asset_name), "ElfHub-Switch.zip");
        }
        out->has_asset = true;
    }
    uint64_t sz = 0;
    if (hub_json_uint64(hub_json_get(root, "size"), &sz))
        out->size = sz;
    extract_sha256_field(sha, out->sha256);

    hub_json_free(root);
    return out->version[0] != '\0';
}

bool hub_update_valid_nro_header(const uint8_t *buf, size_t len)
{
    return buf && len >= 0x14u && memcmp(buf + 0x10, "NRO0", 4) == 0;
}

bool hub_update_verify_nro_file(const char *path)
{
    if (!path || !*path)
        return false;
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    uint8_t hdr[64];
    size_t n = fread(hdr, 1, sizeof(hdr), f);
    fclose(f);
    return hub_update_valid_nro_header(hdr, n);
}
