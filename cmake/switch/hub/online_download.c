#include "online_download.h"
#include "fs_util.h"
#include "platform.h"

#include <curl/curl.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool optin_path(char out[HUB_PATH_SIZE])
{
    int n = snprintf(out, HUB_PATH_SIZE, "%s/online-access-enabled", hub_root());
    return n > 0 && (size_t)n < HUB_PATH_SIZE;
}

bool hub_online_access_enabled(void)
{
    char path[HUB_PATH_SIZE];
    return optin_path(path) && access(path, F_OK) == 0;
}

bool hub_online_set_access_enabled(bool enabled)
{
    char path[HUB_PATH_SIZE];
    if (!optin_path(path))
        return false;
    if (!enabled)
        return unlink(path) == 0 || errno == ENOENT;
    if (!hub_mkdir_p(hub_root()))
        return false;
    return hub_atomic_write_file(path, "1\n", 2);
}

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    size_t max_bytes;
    OnlineTransfer *tx;
} MemWriter;

static size_t mem_write_cb(void *ptr, size_t size, size_t nmemb, void *ud)
{
    MemWriter *w = ud;
    size_t n = size * nmemb;
    if (w->tx && w->tx->stopping && w->tx->stopping(w->tx->context))
        return 0;
    if (w->len + n > w->max_bytes)
        return 0;
    if (w->len + n + 1 > w->cap) {
        size_t next = w->cap ? w->cap * 2 : 16384;
        while (next < w->len + n + 1)
            next *= 2;
        if (next > w->max_bytes + 1)
            next = w->max_bytes + 1;
        char *grown = realloc(w->buf, next);
        if (!grown)
            return 0;
        w->buf = grown;
        w->cap = next;
    }
    memcpy(w->buf + w->len, ptr, n);
    w->len += n;
    w->buf[w->len] = '\0';
    return n;
}

bool online_fetch_url_text(const char *url, size_t max_bytes, char **out_text, OnlineTransfer *tx)
{
    if (!url || !out_text)
        return false;
    *out_text = NULL;
    if (!hub_socket_acquire()) {
        if (tx) snprintf(tx->error, sizeof(tx->error), "Network unavailable");
        return false;
    }
    CURL *curl = curl_easy_init();
    if (!curl) {
        hub_socket_release();
        if (tx) snprintf(tx->error, sizeof(tx->error), "Failed to initialize HTTP client");
        return false;
    }
    MemWriter w = {.max_bytes = max_bytes ? max_bytes : ONLINE_MANIFEST_LIMIT, .tx = tx};
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "ElfHub/" ELFHUB_APP_VERSION " (Switch)");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 6L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 15L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, mem_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &w);
    hub_curl_apply_ca(curl);

    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);
    hub_socket_release();

    if (res != CURLE_OK || code != 200 || !w.buf) {
        if (tx) {
            if (res != CURLE_OK)
                snprintf(tx->error, sizeof(tx->error), "HTTP error: %s", curl_easy_strerror(res));
            else
                snprintf(tx->error, sizeof(tx->error), "Server returned HTTP %ld", code);
        }
        free(w.buf);
        return false;
    }
    *out_text = w.buf;
    return true;
}

bool online_fetch_manifest(const char *id, OnlineManifest *manifest, OnlineTransfer *tx)
{
    char url[ONLINE_URL_SIZE];
    if (!online_payload_url(id, NULL, url)) {
        if (tx) snprintf(tx->error, sizeof(tx->error), "Invalid catalog ID");
        return false;
    }
    char *json = NULL;
    if (!online_fetch_url_text(url, ONLINE_MANIFEST_LIMIT, &json, tx))
        return false;
    bool ok = online_manifest_parse(json, manifest);
    free(json);
    if (!ok && tx && !tx->error[0])
        snprintf(tx->error, sizeof(tx->error), "Invalid manifest JSON");
    return ok;
}

bool online_verify_sha256(const char *path, const char expected_hex[ONLINE_SHA_SIZE], OnlineTransfer *tx)
{
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return false;
    unsigned char *buf = malloc(65536);
    if (!buf) {
        fclose(fp);
        return false;
    }
    HubSha256 sha;
    hub_sha256_init(&sha);
    bool ok = true;
    for (;;) {
        if (tx && tx->stopping && tx->stopping(tx->context)) {
            ok = false;
            break;
        }
        size_t n = fread(buf, 1, 65536, fp);
        if (n > 0)
            hub_sha256_update(&sha, buf, n);
        if (n < 65536) {
            if (ferror(fp)) ok = false;
            break;
        }
    }
    free(buf);
    fclose(fp);
    if (!ok)
        return false;

    uint8_t digest[32];
    hub_sha256_final(&sha, digest);
    static const char hex[] = "0123456789abcdef";
    char got[ONLINE_SHA_SIZE];
    for (int i = 0; i < 32; ++i) {
        got[i * 2]     = hex[digest[i] >> 4];
        got[i * 2 + 1] = hex[digest[i] & 15];
    }
    got[64] = '\0';
    return strcmp(got, expected_hex) == 0;
}

typedef struct {
    FILE *fp;
    uint64_t written;
    uint64_t start_offset;
    OnlineTransfer *tx;
} FileWriter;

static size_t file_write_cb(void *ptr, size_t size, size_t nmemb, void *ud)
{
    FileWriter *fw = ud;
    size_t n = size * nmemb;
    if (fw->tx && fw->tx->stopping && fw->tx->stopping(fw->tx->context))
        return 0;
    size_t w = fwrite(ptr, 1, n, fw->fp);
    fw->written += w;
    if (fw->tx && fw->tx->report)
        fw->tx->report(fw->tx->context, fw->start_offset + fw->written, w);
    return w;
}

bool online_fetch_verified_to(const char *id, const OnlineEntry *entry,
                              const char *dest_path, OnlineTransfer *tx)
{
    if (!id || !entry || !dest_path)
        return false;
    char url[ONLINE_URL_SIZE];
    if (!online_payload_url(id, entry->key, url)) {
        if (tx) snprintf(tx->error, sizeof(tx->error), "Invalid download URL");
        return false;
    }

    /* Check if destination already exists and matches SHA-256 */
    struct stat st;
    if (stat(dest_path, &st) == 0 && S_ISREG(st.st_mode) &&
        (uint64_t)st.st_size == entry->size &&
        online_verify_sha256(dest_path, entry->sha256, tx)) {
        if (tx && tx->report)
            tx->report(tx->context, entry->size, 0);
        return true;
    }

    char part_path[HUB_PATH_SIZE];
    int pn = snprintf(part_path, sizeof(part_path), "%s.part", dest_path);
    if (pn <= 0 || (size_t)pn >= sizeof(part_path))
        return false;

    /* Ensure parent directory exists */
    char dir[HUB_PATH_SIZE];
    snprintf(dir, sizeof(dir), "%s", dest_path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        if (!hub_mkdir_p(dir))
            return false;
    }

    if (!hub_socket_acquire()) {
        if (tx) snprintf(tx->error, sizeof(tx->error), "Network unavailable");
        return false;
    }

    bool ok = false;
    for (int attempt = 0; attempt < 6; ++attempt) {
        if (tx && tx->stopping && tx->stopping(tx->context)) {
            if (tx) snprintf(tx->error, sizeof(tx->error), "Paused or cancelled");
            break;
        }
        uint64_t existing = 0;
        if (stat(part_path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
            existing = (uint64_t)st.st_size;
            if (existing > entry->size) {
                unlink(part_path);
                existing = 0;
            }
        }
        if (existing == entry->size && entry->size > 0) {
            if (online_verify_sha256(part_path, entry->sha256, tx)) {
                ok = hub_atomic_replace_file(part_path, dest_path);
                break;
            }
            unlink(part_path);
            existing = 0;
        }

        FILE *fp = fopen(part_path, existing > 0 ? "ab" : "wb");
        if (!fp) {
            if (tx) snprintf(tx->error, sizeof(tx->error), "Cannot open temp file");
            break;
        }
        CURL *curl = curl_easy_init();
        if (!curl) {
            fclose(fp);
            break;
        }
        FileWriter fw = {.fp = fp, .written = 0, .start_offset = existing, .tx = tx};
        curl_easy_setopt(curl, CURLOPT_URL, url);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "ElfHub/" ELFHUB_APP_VERSION " (Switch)");
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 6L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 8192L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 18L);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, file_write_cb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &fw);
        if (existing > 0)
            curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE, (curl_off_t)existing);
        hub_curl_apply_ca(curl);

        CURLcode res = curl_easy_perform(curl);
        long code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
        curl_easy_cleanup(curl);
        fclose(fp);

        if (existing > 0 && code == 200) {
            /* Server ignored Range header; restart cleanly */
            unlink(part_path);
            continue;
        }
        if (res == CURLE_OK && (code == 200 || code == 206)) {
            if (online_verify_sha256(part_path, entry->sha256, tx)) {
                ok = hub_atomic_replace_file(part_path, dest_path);
                break;
            }
            unlink(part_path);
            if (tx) snprintf(tx->error, sizeof(tx->error), "SHA-256 verification failed");
        } else {
            if (tx) {
                if (res != CURLE_OK)
                    snprintf(tx->error, sizeof(tx->error), "Download interrupted: %s", curl_easy_strerror(res));
                else
                    snprintf(tx->error, sizeof(tx->error), "HTTP %ld", code);
            }
            if (code == 404 || code == 403 || code == 410)
                break;
        }
    }

    hub_socket_release();
    return ok;
}
