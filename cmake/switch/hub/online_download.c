#include "online_download.h"
#include "fs_util.h"
#include "platform.h"

#include <ctype.h>
#include <curl/curl.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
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

static int tx_xfer_cb(void *ud, curl_off_t dltotal, curl_off_t dlnow,
                      curl_off_t ultotal, curl_off_t ulnow)
{
    (void)dltotal;
    (void)dlnow;
    (void)ultotal;
    (void)ulnow;
    OnlineTransfer *tx = ud;
    if (tx && tx->stopping && tx->stopping(tx->context))
        return 1;
    return 0;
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
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 6L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 15L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, mem_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &w);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, tx_xfer_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, tx);
    hub_curl_apply_ca(curl);

    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);
    hub_socket_release();

    bool stopped = tx && tx->stopping && tx->stopping(tx->context);
    if (stopped || res != CURLE_OK || code != 200 || !w.buf) {
        if (tx) {
            if (stopped)
                snprintf(tx->error, sizeof(tx->error), "Cancelled");
            else if (res != CURLE_OK)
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
            if (tx) snprintf(tx->error, sizeof(tx->error), "Cancelled");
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
    CURL *curl;
    FILE *fp;
    const char *part_path;
    const char *etag_path;
    uint64_t existing;
    uint64_t expected_size;
    uint64_t start_offset;
    uint64_t written;
    char prev_etag[ONLINE_ETAG_SIZE];
    char resp_etag[ONLINE_ETAG_SIZE];
    char resp_range[128];
    long http_code;
    bool headers_validated;
    bool resume_mismatch;
    bool bad_http;
    bool io_error;
    OnlineTransfer *tx;
} FileWriter;

static void copy_trimmed_header(const char *val, size_t vlen, char *out, size_t cap)
{
    while (vlen > 0 && (*val == ' ' || *val == '\t')) {
        ++val;
        --vlen;
    }
    while (vlen > 0 && (val[vlen - 1] == ' ' || val[vlen - 1] == '\t' ||
                        val[vlen - 1] == '\r' || val[vlen - 1] == '\n')) {
        --vlen;
    }
    if (vlen >= cap)
        vlen = cap - 1;
    memcpy(out, val, vlen);
    out[vlen] = '\0';
}

static size_t file_header_cb(char *buffer, size_t size, size_t nitems, void *ud)
{
    FileWriter *fw = ud;
    size_t n = size * nitems;
    if (n >= 5 && !strncasecmp(buffer, "HTTP/", 5)) {
        /* New response (e.g., after a redirect): discard prior headers */
        fw->resp_etag[0] = '\0';
        fw->resp_range[0] = '\0';
        return n;
    }
    if (n > 5 && !strncasecmp(buffer, "ETag:", 5)) {
        copy_trimmed_header(buffer + 5, n - 5, fw->resp_etag, sizeof(fw->resp_etag));
    } else if (n > 14 && !strncasecmp(buffer, "Content-Range:", 14)) {
        copy_trimmed_header(buffer + 14, n - 14, fw->resp_range, sizeof(fw->resp_range));
    }
    return n;
}

static bool open_part_after_headers(FileWriter *fw)
{
    if (fw->headers_validated)
        return fw->fp != NULL;
    fw->headers_validated = true;

    long code = 0;
    curl_easy_getinfo(fw->curl, CURLINFO_RESPONSE_CODE, &code);
    fw->http_code = code;

    if (code >= 400 || (code != 200 && code != 206)) {
        fw->bad_http = true;
        return false;
    }

    if (fw->existing > 0 && code == 206) {
        if (!online_resume_matches(fw->resp_range, fw->resp_etag, fw->prev_etag,
                                   fw->existing, fw->expected_size)) {
            fw->resume_mismatch = true;
            return false;
        }
        fw->fp = fopen(fw->part_path, "ab");
        if (!fw->fp) {
            fw->io_error = true;
            return false;
        }
        fw->start_offset = fw->existing;
        fw->written = 0;
        return true;
    }

    if (code == 200) {
        /* Full response (either fresh download or server ignored Range): truncate cleanly. */
        fw->fp = fopen(fw->part_path, "wb");
        if (!fw->fp) {
            fw->io_error = true;
            return false;
        }
        fw->start_offset = 0;
        fw->written = 0;
        if (fw->etag_path && fw->etag_path[0]) {
            if (online_strong_etag(fw->resp_etag))
                (void)hub_atomic_write_file(fw->etag_path, fw->resp_etag, strlen(fw->resp_etag));
            else
                (void)unlink(fw->etag_path);
        }
        return true;
    }

    /* Unexpected 206 when no Range was requested */
    fw->bad_http = true;
    return false;
}

static size_t file_write_cb(void *ptr, size_t size, size_t nmemb, void *ud)
{
    FileWriter *fw = ud;
    size_t n = size * nmemb;
    if (fw->tx && fw->tx->stopping && fw->tx->stopping(fw->tx->context))
        return 0;
    if (!fw->headers_validated && !open_part_after_headers(fw))
        return 0;
    if (!fw->fp)
        return 0;
    size_t w = fwrite(ptr, 1, n, fw->fp);
    if (w != n)
        fw->io_error = true;
    fw->written += w;
    if (fw->tx && fw->tx->report)
        fw->tx->report(fw->tx->context, fw->start_offset + fw->written, w);
    return w;
}

static bool load_saved_etag(const char *etag_path, char out[ONLINE_ETAG_SIZE])
{
    out[0] = '\0';
    FILE *f = fopen(etag_path, "rb");
    if (!f)
        return false;
    size_t n = fread(out, 1, ONLINE_ETAG_SIZE - 1, f);
    fclose(f);
    out[n] = '\0';
    out[strcspn(out, "\r\n")] = '\0';
    return online_strong_etag(out);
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

    char part_path[HUB_PATH_SIZE], etag_path[HUB_PATH_SIZE];
    int pn = snprintf(part_path, sizeof(part_path), "%s.part", dest_path);
    int en = snprintf(etag_path, sizeof(etag_path), "%s.part.etag", dest_path);
    if (pn <= 0 || (size_t)pn >= sizeof(part_path) || en <= 0 || (size_t)en >= sizeof(etag_path))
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
        char prev_etag[ONLINE_ETAG_SIZE] = {0};
        if (stat(part_path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
            existing = (uint64_t)st.st_size;
            if (existing > entry->size) {
                (void)unlink(part_path);
                (void)unlink(etag_path);
                existing = 0;
            }
        }
        if (existing == entry->size && entry->size > 0) {
            if (online_verify_sha256(part_path, entry->sha256, tx)) {
                (void)unlink(etag_path);
                ok = hub_atomic_replace_file(part_path, dest_path);
                break;
            }
            (void)unlink(part_path);
            (void)unlink(etag_path);
            existing = 0;
        }
        if (existing > 0 && !load_saved_etag(etag_path, prev_etag)) {
            /* Without a verified strong ETag we cannot safely resume with Range 206. */
            (void)unlink(part_path);
            (void)unlink(etag_path);
            existing = 0;
        }

        CURL *curl = curl_easy_init();
        if (!curl) {
            if (tx) snprintf(tx->error, sizeof(tx->error), "Failed to initialize HTTP client");
            break;
        }
        FileWriter fw = {
            .curl = curl,
            .fp = NULL,
            .part_path = part_path,
            .etag_path = etag_path,
            .existing = existing,
            .expected_size = entry->size,
            .start_offset = 0,
            .written = 0,
            .tx = tx,
        };
        snprintf(fw.prev_etag, sizeof(fw.prev_etag), "%s", prev_etag);

        curl_easy_setopt(curl, CURLOPT_URL, url);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "ElfHub/" ELFHUB_APP_VERSION " (Switch)");
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 6L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 8192L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 18L);
        curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, file_header_cb);
        curl_easy_setopt(curl, CURLOPT_HEADERDATA, &fw);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, file_write_cb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &fw);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, tx_xfer_cb);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, tx);
        if (existing > 0)
            curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE, (curl_off_t)existing);
        hub_curl_apply_ca(curl);

        CURLcode res = curl_easy_perform(curl);
        long code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
        curl_easy_cleanup(curl);

        bool close_ok = true;
        if (fw.fp) {
            if (fclose(fw.fp) != 0)
                close_ok = false;
            fw.fp = NULL;
        } else if (res == CURLE_OK && code == 200 && entry->size == 0) {
            /* Empty 0-byte payload succeeded without invoking write callback */
            FILE *ef = fopen(part_path, "wb");
            if (!ef || fclose(ef) != 0)
                close_ok = false;
        }

        if (tx && tx->stopping && tx->stopping(tx->context)) {
            if (tx) snprintf(tx->error, sizeof(tx->error), "Paused or cancelled");
            break;
        }
        if (fw.resume_mismatch || code == 416) {
            /* Server ETag/Range did not match our .part; discard and restart from byte 0. */
            (void)unlink(part_path);
            (void)unlink(etag_path);
            continue;
        }
        if (!close_ok || fw.io_error) {
            if (tx) snprintf(tx->error, sizeof(tx->error), "SD card write error (check free space)");
            break;
        }
        if (fw.bad_http || code >= 400) {
            if (tx) snprintf(tx->error, sizeof(tx->error), "HTTP %ld", code ? code : fw.http_code);
            if (code == 401 || code == 403 || code == 404 || code == 410)
                break;
            continue;
        }
        if (res == CURLE_OK && (code == 200 || code == 206)) {
            if (online_verify_sha256(part_path, entry->sha256, tx)) {
                (void)unlink(etag_path);
                ok = hub_atomic_replace_file(part_path, dest_path);
                if (!ok && tx)
                    snprintf(tx->error, sizeof(tx->error), "Failed to finalize downloaded file");
                break;
            }
            if (tx && tx->stopping && tx->stopping(tx->context)) {
                snprintf(tx->error, sizeof(tx->error), "Paused or cancelled");
                break;
            }
            (void)unlink(part_path);
            (void)unlink(etag_path);
            if (tx) snprintf(tx->error, sizeof(tx->error), "SHA-256 verification failed");
        } else {
            if (tx) {
                if (res != CURLE_OK)
                    snprintf(tx->error, sizeof(tx->error), "Download interrupted: %s", curl_easy_strerror(res));
                else
                    snprintf(tx->error, sizeof(tx->error), "HTTP %ld", code);
            }
        }
    }

    hub_socket_release();
    return ok;
}
