#include "webdav_sync.h"
#include "fs_util.h"
#include "hub.h"
#include "install_transaction.h"
#include "platform.h"

#include <ctype.h>
#include <curl/curl.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum {
    WEBDAV_MAX_DEPTH = 12,
    WEBDAV_XML_LIMIT = 512 * 1024,
    WEBDAV_URL_CAP = 1024,
};

static pthread_mutex_t g_wd_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_wd_thread;
static bool g_wd_joinable;
static atomic_bool g_webdav_busy;
static atomic_bool g_webdav_cancel;
static HubLifecycleNode g_wd_life;
static HubWebDavResult g_wd_result;
static bool g_wd_result_unread;

void hub_webdav_defaults(HubWebDavConfig *cfg)
{
    if (!cfg)
        return;
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->remote_dir, sizeof(cfg->remote_dir), "ElfHub-Saves");
}

static bool config_path(const char *root, char out[HUB_PATH_SIZE])
{
    int n = snprintf(out, HUB_PATH_SIZE, "%s/webdav.ini", root);
    return n > 0 && (size_t)n < HUB_PATH_SIZE;
}

bool hub_webdav_config_load(const char *root, HubWebDavConfig *cfg)
{
    if (!root || !cfg)
        return false;
    hub_webdav_defaults(cfg);
    char path[HUB_PATH_SIZE];
    if (!config_path(root, path))
        return false;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return errno == ENOENT;
    char line[600];
    while (fgets(line, sizeof(line), fp)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line, *v = eq + 1;
        if (!strcmp(k, "enabled")) cfg->enabled = !strcmp(v, "1");
        else if (!strcmp(k, "auto_sync")) cfg->auto_sync = !strcmp(v, "1");
        else if (!strcmp(k, "url")) snprintf(cfg->url, sizeof(cfg->url), "%s", v);
        else if (!strcmp(k, "username")) snprintf(cfg->username, sizeof(cfg->username), "%s", v);
        else if (!strcmp(k, "password")) snprintf(cfg->password, sizeof(cfg->password), "%s", v);
        else if (!strcmp(k, "remote_dir") && *v) snprintf(cfg->remote_dir, sizeof(cfg->remote_dir), "%s", v);
    }
    fclose(fp);
    return true;
}

bool hub_webdav_config_save(const char *root, const HubWebDavConfig *cfg)
{
    if (!root || !cfg || !hub_mkdir_p(root))
        return false;
    char path[HUB_PATH_SIZE];
    if (!config_path(root, path))
        return false;
    char buf[1024];
    int n = snprintf(buf, sizeof(buf),
                     "enabled=%d\nauto_sync=%d\nurl=%s\nusername=%s\npassword=%s\nremote_dir=%s\n",
                     cfg->enabled ? 1 : 0, cfg->auto_sync ? 1 : 0,
                     cfg->url, cfg->username, cfg->password, cfg->remote_dir);
    return n > 0 && (size_t)n < sizeof(buf) && hub_atomic_write_file(path, buf, (size_t)n);
}

bool hub_webdav_worker_busy(void)
{
    return atomic_load(&g_webdav_busy);
}

static bool wd_cancelled(void)
{
    return atomic_load(&g_webdav_cancel);
}

static int wd_xfer_cb(void *ud, curl_off_t dltotal, curl_off_t dlnow,
                      curl_off_t ultotal, curl_off_t ulnow)
{
    (void)ud; (void)dltotal; (void)dlnow; (void)ultotal; (void)ulnow;
    return wd_cancelled() ? 1 : 0;
}

static size_t discard_write(void *ptr, size_t size, size_t nmemb, void *ud)
{
    (void)ptr; (void)ud;
    if (wd_cancelled())
        return 0;
    return size * nmemb;
}

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    size_t limit;
} XmlBuf;

static size_t xml_write_cb(void *ptr, size_t size, size_t nmemb, void *ud)
{
    XmlBuf *xb = ud;
    size_t n = size * nmemb;
    if (wd_cancelled() || xb->len + n > xb->limit)
        return 0;
    if (xb->len + n + 1 > xb->cap) {
        size_t next = xb->cap ? xb->cap * 2 : 8192;
        while (next < xb->len + n + 1)
            next *= 2;
        if (next > xb->limit + 1)
            next = xb->limit + 1;
        char *grown = realloc(xb->buf, next);
        if (!grown)
            return 0;
        xb->buf = grown;
        xb->cap = next;
    }
    memcpy(xb->buf + xb->len, ptr, n);
    xb->len += n;
    xb->buf[xb->len] = '\0';
    return n;
}

static size_t file_dl_write_cb(void *ptr, size_t size, size_t nmemb, void *ud)
{
    if (wd_cancelled())
        return 0;
    FILE *fp = ud;
    return fwrite(ptr, size, nmemb, fp);
}

static void configure_curl_auth(CURL *curl, const HubWebDavConfig *cfg)
{
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "ElfHub/" ELFHUB_APP_VERSION " (Switch)");
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 25L);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, wd_xfer_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, NULL);
    hub_curl_apply_ca(curl);
    if (cfg->username[0]) {
        curl_easy_setopt(curl, CURLOPT_HTTPAUTH, CURLAUTH_BASIC);
        curl_easy_setopt(curl, CURLOPT_USERNAME, cfg->username);
        curl_easy_setopt(curl, CURLOPT_PASSWORD, cfg->password);
    }
}

static bool append_escaped_segment(CURL *curl, char *url, size_t cap, const char *seg, size_t seg_len)
{
    if (!seg || seg_len == 0)
        return true;
    char *esc = curl_easy_escape(curl, seg, (int)seg_len);
    if (!esc)
        return false;
    size_t cur = strlen(url);
    int n = snprintf(url + cur, cap - cur, "/%s", esc);
    curl_free(esc);
    return n > 0 && cur + (size_t)n < cap;
}

static void webdav_mkcol(CURL *curl, const char *url)
{
    if (wd_cancelled())
        return;
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "MKCOL");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, NULL);
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 0L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discard_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, NULL);
    (void)curl_easy_perform(curl);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, NULL);
}

/* Build percent-encoded remote base URL and optionally MKCOL every intermediate directory. */
static bool build_remote_base(CURL *curl, const HubWebDavConfig *cfg, const HubGame *game,
                              bool create_cols, char out[WEBDAV_URL_CAP])
{
    if (!curl || !cfg || !cfg->url[0])
        return false;
    size_t ulen = strlen(cfg->url);
    while (ulen > 0 && cfg->url[ulen - 1] == '/')
        --ulen;
    if (ulen == 0 || ulen >= WEBDAV_URL_CAP)
        return false;
    memcpy(out, cfg->url, ulen);
    out[ulen] = '\0';

    const char *p = cfg->remote_dir;
    while (*p) {
        while (*p == '/')
            ++p;
        if (!*p)
            break;
        const char *slash = strchr(p, '/');
        size_t slen = slash ? (size_t)(slash - p) : strlen(p);
        if (!append_escaped_segment(curl, out, WEBDAV_URL_CAP, p, slen))
            return false;
        if (create_cols)
            webdav_mkcol(curl, out);
        p += slen;
    }

    if (game) {
        if ((unsigned)game->engine >= HUB_ENGINE_COUNT)
            return false;
        const char *eng = hub_engines[game->engine].id;
        if (!append_escaped_segment(curl, out, WEBDAV_URL_CAP, eng, strlen(eng)))
            return false;
        if (create_cols)
            webdav_mkcol(curl, out);
        if (!append_escaped_segment(curl, out, WEBDAV_URL_CAP, game->name, strlen(game->name)))
            return false;
        if (create_cols)
            webdav_mkcol(curl, out);
    }
    return true;
}

bool hub_webdav_test_connection(const HubWebDavConfig *cfg, char error[160])
{
    if (!cfg || !cfg->url[0]) {
        if (error) snprintf(error, 160, "WebDAV URL is empty");
        return false;
    }
    if (!hub_socket_acquire()) {
        if (error) snprintf(error, 160, "Network not available");
        return false;
    }
    CURL *curl = curl_easy_init();
    if (!curl) {
        hub_socket_release();
        if (error) snprintf(error, 160, "Failed to initialize HTTP client");
        return false;
    }
    configure_curl_auth(curl, cfg);
    curl_easy_setopt(curl, CURLOPT_URL, cfg->url);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PROPFIND");
    struct curl_slist *hdrs = curl_slist_append(NULL, "Depth: 0");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discard_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, NULL);
    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);
    hub_socket_release();

    if (wd_cancelled()) {
        if (error) snprintf(error, 160, "Cancelled");
        return false;
    }
    if (res != CURLE_OK) {
        if (error) snprintf(error, 160, "Connection error: %s", curl_easy_strerror(res));
        return false;
    }
    if (code >= 200 && code < 300) {
        if (error) snprintf(error, 160, "OK (HTTP %ld)", code);
        return true;
    }
    if (error) snprintf(error, 160, "Server returned HTTP %ld", code);
    return false;
}

static bool upload_file(CURL *curl, const char *local_path, const char *remote_url)
{
    if (wd_cancelled())
        return false;
    struct stat st;
    if (stat(local_path, &st) != 0 || !S_ISREG(st.st_mode))
        return false;
    FILE *fp = fopen(local_path, "rb");
    if (!fp)
        return false;
    curl_easy_setopt(curl, CURLOPT_URL, remote_url);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, NULL);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, NULL);
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L);
    curl_easy_setopt(curl, CURLOPT_READDATA, fp);
    curl_easy_setopt(curl, CURLOPT_INFILESIZE_LARGE, (curl_off_t)st.st_size);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discard_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, NULL);
    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    fclose(fp);
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 0L);
    return !wd_cancelled() && res == CURLE_OK && code >= 200 && code < 300;
}

static bool download_file(CURL *curl, const char *remote_url, const char *local_path)
{
    if (wd_cancelled())
        return false;
    char tmp[HUB_PATH_SIZE];
    int tn = snprintf(tmp, sizeof(tmp), "%s.webdav.tmp", local_path);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp))
        return false;
    FILE *fp = fopen(tmp, "wb");
    if (!fp)
        return false;
    curl_easy_setopt(curl, CURLOPT_URL, remote_url);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, NULL);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, NULL);
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 0L);
    curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, file_dl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, fp);
    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    bool close_ok = (fclose(fp) == 0);
    if (wd_cancelled() || res != CURLE_OK || !close_ok || code < 200 || code >= 300) {
        (void)unlink(tmp);
        return false;
    }
    return hub_atomic_replace_file(tmp, local_path);
}

/* Case-insensitive XML tag extractor (ignores namespace prefix like d:, D:, lp1:). */
static const char *find_xml_tag_open(const char *xml, const char *end, const char *local_name, const char **after_open)
{
    size_t nlen = strlen(local_name);
    for (const char *p = xml; p < end; ++p) {
        if (*p != '<' || p + 1 >= end || p[1] == '/' || p[1] == '?' || p[1] == '!')
            continue;
        const char *name_start = p + 1;
        const char *q = name_start;
        while (q < end && *q != '>' && *q != ' ' && *q != '\t' && *q != '\r' && *q != '\n' && *q != '/')
            ++q;
        const char *colon = memchr(name_start, ':', (size_t)(q - name_start));
        const char *loc = colon ? colon + 1 : name_start;
        size_t loc_len = (size_t)(q - loc);
        if (loc_len == nlen && strncasecmp(loc, local_name, nlen) == 0) {
            const char *gt = memchr(q, '>', (size_t)(end - q));
            if (!gt)
                return NULL;
            if (after_open)
                *after_open = gt + 1;
            return p;
        }
    }
    return NULL;
}

static const char *find_xml_tag_close(const char *xml, const char *end, const char *local_name, const char **after_close)
{
    size_t nlen = strlen(local_name);
    for (const char *p = xml; p + 2 < end; ++p) {
        if (p[0] != '<' || p[1] != '/')
            continue;
        const char *name_start = p + 2;
        const char *q = name_start;
        while (q < end && *q != '>' && *q != ' ' && *q != '\t' && *q != '\r' && *q != '\n')
            ++q;
        const char *colon = memchr(name_start, ':', (size_t)(q - name_start));
        const char *loc = colon ? colon + 1 : name_start;
        size_t loc_len = (size_t)(q - loc);
        if (loc_len == nlen && strncasecmp(loc, local_name, nlen) == 0) {
            const char *gt = memchr(q, '>', (size_t)(end - q));
            if (!gt)
                return NULL;
            if (after_close)
                *after_close = gt + 1;
            return p;
        }
    }
    return NULL;
}

static bool extract_xml_text(const char *start, const char *end, const char *local_name, char *out, size_t cap)
{
    if (!out || cap == 0)
        return false;
    out[0] = '\0';
    const char *inner = NULL;
    if (!find_xml_tag_open(start, end, local_name, &inner))
        return false;
    const char *close = find_xml_tag_close(inner, end, local_name, NULL);
    if (!close || close < inner)
        return false;
    while (inner < close && (*inner == ' ' || *inner == '\t' || *inner == '\r' || *inner == '\n'))
        ++inner;
    while (close > inner && (close[-1] == ' ' || close[-1] == '\t' || close[-1] == '\r' || close[-1] == '\n'))
        --close;

    size_t len = 0;
    const char *p = inner;
    while (p < close && len + 1 < cap) {
        if (*p == '&') {
            size_t rem = (size_t)(close - p);
            if (rem >= 5 && memcmp(p, "&amp;", 5) == 0) {
                out[len++] = '&';
                p += 5;
                continue;
            }
            if (rem >= 6 && memcmp(p, "&apos;", 6) == 0) {
                out[len++] = '\'';
                p += 6;
                continue;
            }
            if (rem >= 6 && memcmp(p, "&quot;", 6) == 0) {
                out[len++] = '"';
                p += 6;
                continue;
            }
            if (rem >= 4 && memcmp(p, "&lt;", 4) == 0) {
                out[len++] = '<';
                p += 4;
                continue;
            }
            if (rem >= 4 && memcmp(p, "&gt;", 4) == 0) {
                out[len++] = '>';
                p += 4;
                continue;
            }
            if (rem >= 4 && p[1] == '#') {
                const char *semi = memchr(p + 2, ';', rem - 2 > 10 ? 10 : rem - 2);
                if (semi && semi > p + 2) {
                    bool is_hex = (p[2] == 'x' || p[2] == 'X');
                    const char *d = is_hex ? p + 3 : p + 2;
                    unsigned long cp = 0;
                    bool valid_num = (d < semi);
                    for (; d < semi; ++d) {
                        unsigned digit = 0;
                        if (*d >= '0' && *d <= '9')
                            digit = (unsigned)(*d - '0');
                        else if (is_hex && *d >= 'a' && *d <= 'f')
                            digit = (unsigned)(*d - 'a' + 10);
                        else if (is_hex && *d >= 'A' && *d <= 'F')
                            digit = (unsigned)(*d - 'A' + 10);
                        else {
                            valid_num = false;
                            break;
                        }
                        cp = cp * (is_hex ? 16u : 10u) + digit;
                        if (cp > 0x7Fu) {
                            valid_num = false;
                            break;
                        }
                    }
                    if (valid_num && cp >= 1u && cp <= 0x7Fu) {
                        out[len++] = (char)cp;
                        p = semi + 1;
                        continue;
                    }
                }
            }
        }
        out[len++] = *p++;
    }
    out[len] = '\0';
    return len > 0;
}

bool hub_webdav_extract_xml_text(const char *start, const char *end,
                                 const char *local_name, char *out, size_t cap)
{
    return extract_xml_text(start, end, local_name, out, cap);
}

static void url_path_tail(const char *url, char *out, size_t cap)
{
    if (!out || cap == 0)
        return;
    /* Strip scheme+host if present, and strip trailing '/' */
    const char *p = strstr(url, "://");
    if (p) {
        p = strchr(p + 3, '/');
        if (!p) p = "";
    } else {
        p = url;
    }
    size_t len = strlen(p);
    while (len > 0 && p[len - 1] == '/')
        --len;
    if (len >= cap)
        len = cap - 1;
    memcpy(out, p, len);
    out[len] = '\0';
}

static bool normalize_dav_path(CURL *curl, const char *url, char *out, size_t cap)
{
    if (!url || !out || cap == 0)
        return false;
    char raw[WEBDAV_URL_CAP];
    url_path_tail(url, raw, sizeof(raw));
    int dec_len = 0;
    char *decoded = curl_easy_unescape(curl, raw, 0, &dec_len);
    if (!decoded)
        return false;
    if (dec_len < 0 || memchr(decoded, '\0', (size_t)dec_len) != NULL) {
        curl_free(decoded);
        return false;
    }
    size_t len = (size_t)dec_len;
    while (len > 0 && decoded[len - 1] == '/')
        --len;
    if (len >= cap) {
        curl_free(decoded);
        return false;
    }
    memcpy(out, decoded, len);
    out[len] = '\0';
    curl_free(decoded);
    return true;
}

bool hub_webdav_href_is_self(const char *remote_url, const char *href)
{
    if (!remote_url || !href)
        return false;
    CURL *curl = curl_easy_init();
    char self_norm[WEBDAV_URL_CAP], href_norm[WEBDAV_URL_CAP];
    bool ok = normalize_dav_path(curl, remote_url, self_norm, sizeof(self_norm)) &&
              normalize_dav_path(curl, href, href_norm, sizeof(href_norm));
    if (curl)
        curl_easy_cleanup(curl);
    return ok && strcasecmp(href_norm, self_norm) == 0;
}

typedef struct {
    char local_path[HUB_PATH_SIZE];
    time_t remote_mtime;
    bool has_mtime;
    bool downloaded;
    bool download_failed;
} RemoteFileInfo;

typedef struct {
    RemoteFileInfo *items;
    size_t count;
    size_t cap;
} RemoteFileList;

static void remote_file_list_free(RemoteFileList *list)
{
    if (!list)
        return;
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

static bool remote_file_list_add(RemoteFileList *list, const char *local_path,
                                 bool has_mtime, time_t remote_mtime,
                                 bool downloaded, bool download_failed)
{
    if (!list || !local_path)
        return false;
    if (list->count == list->cap) {
        size_t next = list->cap ? list->cap * 2 : 32;
        RemoteFileInfo *grown = realloc(list->items, next * sizeof(*grown));
        if (!grown)
            return false;
        list->items = grown;
        list->cap = next;
    }
    RemoteFileInfo *info = &list->items[list->count++];
    snprintf(info->local_path, sizeof(info->local_path), "%s", local_path);
    info->has_mtime = has_mtime;
    info->remote_mtime = remote_mtime;
    info->downloaded = downloaded;
    info->download_failed = download_failed;
    return true;
}

static const RemoteFileInfo *remote_file_list_find(const RemoteFileList *list, const char *local_path)
{
    if (!list || !local_path)
        return NULL;
    for (size_t i = 0; i < list->count; ++i) {
        if (strcasecmp(list->items[i].local_path, local_path) == 0)
            return &list->items[i];
    }
    return NULL;
}

static void download_dir_rec(CURL *curl, const char *remote_url, const char *local_dir,
                             unsigned depth, RemoteFileList *remote_files,
                             size_t *downloaded, size_t *failed)
{
    if (depth > WEBDAV_MAX_DEPTH || wd_cancelled())
        return;

    XmlBuf xb = {.limit = WEBDAV_XML_LIMIT};
    curl_easy_setopt(curl, CURLOPT_URL, remote_url);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PROPFIND");
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 0L);
    struct curl_slist *hdrs = curl_slist_append(NULL, "Depth: 1");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, xml_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &xb);
    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_slist_free_all(hdrs);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, NULL);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, NULL);

    if (res != CURLE_OK || (code != 207 && code != 200) || !xb.buf) {
        free(xb.buf);
        ++(*failed);
        return;
    }

    char self_norm[WEBDAV_URL_CAP];
    if (!normalize_dav_path(curl, remote_url, self_norm, sizeof(self_norm))) {
        free(xb.buf);
        ++(*failed);
        return;
    }
    (void)hub_mkdir_p(local_dir);

    const char *cur = xb.buf;
    const char *xml_end = xb.buf + xb.len;
    while (!wd_cancelled() && cur < xml_end) {
        const char *resp_inner = NULL;
        if (!find_xml_tag_open(cur, xml_end, "response", &resp_inner))
            break;
        const char *resp_after = NULL;
        const char *resp_close = find_xml_tag_close(resp_inner, xml_end, "response", &resp_after);
        if (!resp_close)
            break;
        cur = resp_after;

        char href[WEBDAV_URL_CAP], lastmod[96];
        if (!extract_xml_text(resp_inner, resp_close, "href", href, sizeof(href)))
            continue;
        char href_norm[WEBDAV_URL_CAP];
        if (!normalize_dav_path(curl, href, href_norm, sizeof(href_norm)))
            continue;
        if (strcasecmp(href_norm, self_norm) == 0)
            continue; /* Skip directory itself */

        char href_path[WEBDAV_URL_CAP];
        url_path_tail(href, href_path, sizeof(href_path));
        const char *slash = strrchr(href_path, '/');
        const char *raw_leaf = slash ? slash + 1 : href_path;
        if (!raw_leaf[0])
            continue;

        int dec_len = 0;
        char *decoded = curl_easy_unescape(curl, raw_leaf, 0, &dec_len);
        if (!decoded)
            continue;
        char leaf[256];
        if (dec_len <= 0 || (size_t)dec_len >= sizeof(leaf) || memchr(decoded, '\0', (size_t)dec_len) != NULL) {
            curl_free(decoded);
            continue;
        }
        memcpy(leaf, decoded, (size_t)dec_len);
        leaf[dec_len] = '\0';
        curl_free(decoded);

        if (leaf[0] == '.' || strchr(leaf, '/') || !hub_install_relative_path(leaf))
            continue;

        bool is_col = false;
        const char *rt_inner = NULL;
        if (find_xml_tag_open(resp_inner, resp_close, "resourcetype", &rt_inner)) {
            const char *rt_close = find_xml_tag_close(rt_inner, resp_close, "resourcetype", NULL);
            if (rt_close && find_xml_tag_open(rt_inner, rt_close, "collection", NULL))
                is_col = true;
        }
        if (!is_col && href[strlen(href) - 1] == '/')
            is_col = true;

        char child_local[HUB_PATH_SIZE];
        char child_url[WEBDAV_URL_CAP];
        if (!hub_join(child_local, sizeof(child_local), local_dir, leaf))
            continue;
        snprintf(child_url, sizeof(child_url), "%s", remote_url);
        if (!append_escaped_segment(curl, child_url, sizeof(child_url), leaf, strlen(leaf)))
            continue;

        if (is_col) {
            (void)hub_mkdir_p(child_local);
            download_dir_rec(curl, child_url, child_local, depth + 1, remote_files, downloaded, failed);
        } else {
            bool has_remote_mt = false;
            time_t remote_mt = (time_t)-1;
            if (extract_xml_text(resp_inner, resp_close, "getlastmodified", lastmod, sizeof(lastmod))) {
                remote_mt = curl_getdate(lastmod, NULL);
                has_remote_mt = (remote_mt != (time_t)-1);
            }
            bool should_dl = true;
            struct stat st;
            if (stat(child_local, &st) == 0 && S_ISREG(st.st_mode)) {
                if (has_remote_mt) {
                    if (remote_mt <= st.st_mtime + 2)
                        should_dl = false;
                } else {
                    should_dl = false;
                }
            }
            bool dl_ok = false;
            bool dl_failed = false;
            if (should_dl) {
                if (download_file(curl, child_url, child_local)) {
                    ++(*downloaded);
                    dl_ok = true;
                } else {
                    ++(*failed);
                    dl_failed = true;
                }
            }
            if (remote_files &&
                !remote_file_list_add(remote_files, child_local, has_remote_mt, remote_mt, dl_ok, dl_failed)) {
                ++(*failed);
            }
        }
    }

    free(xb.buf);
}

static void upload_dir_rec(CURL *curl, const char *local_dir, const char *remote_url,
                           unsigned depth, const RemoteFileList *remote_files,
                           size_t *uploaded, size_t *failed)
{
    if (depth > WEBDAV_MAX_DEPTH || wd_cancelled())
        return;
    DIR *dir = opendir(local_dir);
    if (!dir)
        return;
    struct dirent *ent;
    while (!wd_cancelled() && (ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.')
            continue;
        char full[HUB_PATH_SIZE], child_url[WEBDAV_URL_CAP];
        if (!hub_join(full, sizeof(full), local_dir, ent->d_name))
            continue;
        snprintf(child_url, sizeof(child_url), "%s", remote_url);
        if (!append_escaped_segment(curl, child_url, sizeof(child_url), ent->d_name, strlen(ent->d_name)))
            continue;
        struct stat st;
        if (lstat(full, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            webdav_mkcol(curl, child_url);
            upload_dir_rec(curl, full, child_url, depth + 1, remote_files, uploaded, failed);
        } else if (S_ISREG(st.st_mode)) {
            const RemoteFileInfo *rf = remote_file_list_find(remote_files, full);
            if (rf) {
                if (rf->downloaded || rf->download_failed)
                    continue;
                if (rf->has_mtime && st.st_mtime <= rf->remote_mtime + 2)
                    continue;
            }
            if (upload_file(curl, full, child_url))
                ++(*uploaded);
            else
                ++(*failed);
        }
    }
    closedir(dir);
}

bool hub_webdav_sync_game(const char *root, const HubGame *game, bool upload_only, char status[160])
{
    HubWebDavConfig cfg;
    if (!hub_webdav_config_load(root, &cfg) || !cfg.enabled || !cfg.url[0]) {
        if (status) snprintf(status, 160, "WebDAV not configured");
        return false;
    }
    char save_dir[HUB_PATH_SIZE];
    if (!hub_game_save_path(root, game, save_dir))
        return false;

    if (!hub_socket_acquire()) {
        if (status) snprintf(status, 160, "Network unavailable");
        return false;
    }
    CURL *curl = curl_easy_init();
    if (!curl) {
        hub_socket_release();
        return false;
    }
    configure_curl_auth(curl, &cfg);

    char base_url[WEBDAV_URL_CAP];
    if (!build_remote_base(curl, &cfg, game, true, base_url)) {
        curl_easy_cleanup(curl);
        hub_socket_release();
        if (status) snprintf(status, 160, "Invalid WebDAV URL or path too long");
        return false;
    }

    RemoteFileList remote_files = {0};
    size_t downloaded = 0, uploaded = 0, failed = 0;
    if (!upload_only && !wd_cancelled())
        download_dir_rec(curl, base_url, save_dir, 0, &remote_files, &downloaded, &failed);
    if (!wd_cancelled() && (upload_only || failed == 0))
        upload_dir_rec(curl, save_dir, base_url, 0, upload_only ? NULL : &remote_files, &uploaded, &failed);
    remote_file_list_free(&remote_files);

    curl_easy_cleanup(curl);
    hub_socket_release();

    if (wd_cancelled()) {
        if (status) snprintf(status, 160, "Sync cancelled");
        return false;
    }
    if (status) {
        if (downloaded > 0)
            snprintf(status, 160, "Downloaded %zu, uploaded %zu file(s)%s",
                     downloaded, uploaded, failed ? " (some failed)" : "");
        else if (failed > 0 && uploaded == 0)
            snprintf(status, 160, "Sync failed (%zu error(s))", failed);
        else
            snprintf(status, 160, "Synced %zu save file(s)%s",
                     uploaded, failed ? " (some failed)" : "");
    }
    return failed == 0;
}

void hub_webdav_sync_before_launch(const char *root, const HubGame *game)
{
    HubWebDavConfig cfg;
    if (!hub_webdav_config_load(root, &cfg) || !cfg.enabled || !cfg.auto_sync)
        return;
    atomic_store(&g_webdav_cancel, false);
    char st[160];
    (void)hub_webdav_sync_game(root, game, false, st);
}

/* ---------- Joinable 512 KiB Background Worker ---------- */

typedef struct {
    HubWebDavOp op;
    HubWebDavConfig cfg;
    char root[HUB_PATH_SIZE];
    HubGame game;
    bool upload_only;
} WebDavJob;

static void on_wd_lifecycle(bool exiting, void *unused)
{
    (void)unused;
    if (exiting)
        atomic_store(&g_webdav_cancel, true);
}

static void reap_finished_wd_thread(void)
{
    pthread_t th;
    bool need_join = false;
    pthread_mutex_lock(&g_wd_mtx);
    if (!atomic_load(&g_webdav_busy) && g_wd_joinable) {
        th = g_wd_thread;
        g_wd_joinable = false;
        need_join = true;
    }
    pthread_mutex_unlock(&g_wd_mtx);
    if (need_join)
        (void)pthread_join(th, NULL);
}

static void *webdav_worker_main(void *arg)
{
    WebDavJob *job = arg;
    hub_lifecycle_register(&g_wd_life, on_wd_lifecycle, NULL);
    bool lock_exit = (job->op == WEBDAV_OP_SYNC || job->op == WEBDAV_OP_EXIT_UPLOAD);
    if (lock_exit)
        hub_exit_lock();

    char msg[160] = {0};
    bool ok = false;
    if (job->op == WEBDAV_OP_TEST) {
        ok = hub_webdav_test_connection(&job->cfg, msg);
    } else if (job->op == WEBDAV_OP_SYNC || job->op == WEBDAV_OP_EXIT_UPLOAD) {
        ok = hub_webdav_sync_game(job->root, &job->game, job->upload_only, msg);
    }

    if (lock_exit)
        hub_exit_unlock();
    hub_lifecycle_unregister(&g_wd_life);

    if (job->op != WEBDAV_OP_EXIT_UPLOAD) {
        pthread_mutex_lock(&g_wd_mtx);
        g_wd_result.op = job->op;
        g_wd_result.ok = ok;
        snprintf(g_wd_result.message, sizeof(g_wd_result.message), "%s", msg);
        g_wd_result_unread = true;
        pthread_mutex_unlock(&g_wd_mtx);
    }

    free(job);
    atomic_store(&g_webdav_busy, false);
    hub_notify_redraw();
    return NULL;
}

static bool start_wd_job(WebDavJob *job)
{
    reap_finished_wd_thread();
    if (atomic_exchange(&g_webdav_busy, true)) {
        free(job);
        return false;
    }
    atomic_store(&g_webdav_cancel, false);
    pthread_mutex_lock(&g_wd_mtx);
    if (g_wd_joinable) {
        pthread_t old_th = g_wd_thread;
        g_wd_joinable = false;
        pthread_mutex_unlock(&g_wd_mtx);
        (void)pthread_join(old_th, NULL);
        pthread_mutex_lock(&g_wd_mtx);
    }
    if (!hub_thread_create(&g_wd_thread, webdav_worker_main, job)) {
        pthread_mutex_unlock(&g_wd_mtx);
        free(job);
        atomic_store(&g_webdav_busy, false);
        return false;
    }
    g_wd_joinable = true;
    pthread_mutex_unlock(&g_wd_mtx);
    hub_notify_redraw();
    return true;
}

bool hub_webdav_start_test(const HubWebDavConfig *cfg)
{
    if (!cfg)
        return false;
    WebDavJob *job = calloc(1, sizeof(*job));
    if (!job)
        return false;
    job->op = WEBDAV_OP_TEST;
    job->cfg = *cfg;
    return start_wd_job(job);
}

bool hub_webdav_start_sync(const char *root, const HubGame *game, bool upload_only)
{
    if (!root || !game)
        return false;
    WebDavJob *job = calloc(1, sizeof(*job));
    if (!job)
        return false;
    job->op = WEBDAV_OP_SYNC;
    snprintf(job->root, sizeof(job->root), "%s", root);
    job->game = *game;
    job->upload_only = upload_only;
    return start_wd_job(job);
}

void hub_webdav_start_exit_upload(const char *root, const HubGame *game)
{
    HubWebDavConfig cfg;
    if (!root || !game || !hub_webdav_config_load(root, &cfg) || !cfg.enabled || !cfg.auto_sync)
        return;
    WebDavJob *job = calloc(1, sizeof(*job));
    if (!job)
        return;
    job->op = WEBDAV_OP_EXIT_UPLOAD;
    snprintf(job->root, sizeof(job->root), "%s", root);
    job->game = *game;
    job->upload_only = true;
    (void)start_wd_job(job);
}

bool hub_webdav_consume_result(HubWebDavResult *out)
{
    reap_finished_wd_thread();
    bool got = false;
    pthread_mutex_lock(&g_wd_mtx);
    if (g_wd_result_unread && !atomic_load(&g_webdav_busy)) {
        if (out)
            *out = g_wd_result;
        g_wd_result_unread = false;
        got = true;
    }
    pthread_mutex_unlock(&g_wd_mtx);
    return got;
}

void hub_webdav_cancel(void)
{
    atomic_store(&g_webdav_cancel, true);
}

void hub_webdav_cancel_and_join(void)
{
    atomic_store(&g_webdav_cancel, true);
    pthread_t th;
    bool need_join = false;
    pthread_mutex_lock(&g_wd_mtx);
    if (g_wd_joinable) {
        th = g_wd_thread;
        g_wd_joinable = false;
        need_join = true;
    }
    pthread_mutex_unlock(&g_wd_mtx);
    if (need_join)
        (void)pthread_join(th, NULL);
}
