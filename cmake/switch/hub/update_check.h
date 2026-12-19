#ifndef ELFHUB_UPDATE_CHECK_H
#define ELFHUB_UPDATE_CHECK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef ELFHUB_APP_VERSION
#define ELFHUB_APP_VERSION "1.1.27"
#endif

#define ELFHUB_UPDATE_GITHUB_API   "https://api.github.com/repos/TomorrowX6/ElfHub/releases/latest"
/* Expected JSON fields from https://elf.000.moe/store/files/switch/latest.json:
 *   {
 *     "tag": "v1.1.28",          (also accepts GitHub-style "tag_name")
 *     "version": "1.1.28",       (optional; extracted from tag if omitted)
 *     "download_url": "https://elf.000.moe/store/files/switch/ElfHub-v1.1.28-switch.zip",
 *     "sha256": "<64-hex>",      (optional; falls back to SHA256SUMS.txt)
 *     "size": 12345678,          (optional uint64 byte count)
 *     "notes": "Release notes"   (optional; also accepts "body")
 *   }
 */
#define ELFHUB_UPDATE_MIRROR_URL   "https://elf.000.moe/store/files/switch/latest.json"
#define ELFHUB_UPDATE_RELEASES_URL "https://github.com/TomorrowX6/ElfHub/releases"

typedef struct {
    char tag[64];
    char version[32];
    char commit[64];
    char asset_name[128];
    char download_url[512];
    char checksums_url[512];
    char html_url[256];
    char sha256[65];
    char notes[512];
    uint64_t size;
    bool has_asset;
} HubUpdateRelease;

bool hub_update_enabled(const char *root);
bool hub_update_set_enabled(const char *root, bool enabled);

bool hub_update_valid_commit(const char *commit);
int  hub_update_compare_semver(const char *a, const char *b);
bool hub_update_version_is_newer(const char *current_ver, const char *candidate_ver);

bool hub_update_parse_github_release(const char *json, HubUpdateRelease *out);
bool hub_update_parse_switch_mirror(const char *json, HubUpdateRelease *out);
bool hub_update_parse_sha256sums(const char *text, const char *asset_name, char out[65]);

bool hub_update_valid_nro_header(const uint8_t *buf, size_t len);
bool hub_update_verify_nro_file(const char *path);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_UPDATE_CHECK_H */
