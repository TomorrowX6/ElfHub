#include "webdav_sync.h"
#include "fs_util.h"
#include "platform.h"

#include <curl/curl.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static atomic_bool g_webdav_busy;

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

static size_t discard_write(void *ptr, size_t size, size_t nmemb, void *ud)
{
    (void)ptr; (void)ud;
    return size * nmemb;
}

static void configure_curl_auth(CURL *curl, const HubWebDavConfig *cfg)
{
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "ElfHub/" ELFHUB_APP_VERSION " (Switch)");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 12L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    hub_curl_apply_ca(curl);
    if (cfg->username[0]) {
        curl_easy_setopt(curl, CURLOPT_HTTPAUTH, CURLAUTH_BASIC);
        curl_easy_setopt(curl, CURLOPT_USERNAME, cfg->username);
        curl_easy_setopt(curl, CURLOPT_PASSWORD, cfg->password);
    }
}

static bool build_remote_base(const HubWebDavConfig *cfg, const HubGame *game, char out[768])
{
    if (!cfg || !cfg->url[0])
        return false;
    size_t ulen = strlen(cfg->url);
    while (ulen > 0 && cfg->url[ulen - 1] == '/')
        --ulen;
    if (game) {
        int n = snprintf(out, 768, "%.*s/%s/%s/%s", (int)ulen, cfg->url,
                         cfg->remote_dir, hub_engines[game->engine].id, game->name);
        return n > 0 && (size_t)n < 768;
    }
    int n = snprintf(out, 768, "%.*s/%s", (int)ulen, cfg->url, cfg->remote_dir);
    return n > 0 && (size_t)n < 768;
}

static void webdav_mkcol(CURL *curl, const char *url)
{
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "MKCOL");
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 0L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discard_write);
    (void)curl_easy_perform(curl);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, NULL);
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
    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);
    hub_socket_release();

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
    struct stat st;
    if (stat(local_path, &st) != 0 || !S_ISREG(st.st_mode))
        return false;
    FILE *fp = fopen(local_path, "rb");
    if (!fp)
        return false;
    curl_easy_setopt(curl, CURLOPT_URL, remote_url);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, NULL);
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L);
    curl_easy_setopt(curl, CURLOPT_READDATA, fp);
    curl_easy_setopt(curl, CURLOPT_INFILESIZE_LARGE, (curl_off_t)st.st_size);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discard_write);
    CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    fclose(fp);
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 0L);
    return res == CURLE_OK && code >= 200 && code < 300;
}

bool hub_webdav_sync_game(const char *root, const HubGame *game, bool upload_only, char status[160])
{
    (void)upload_only;
    HubWebDavConfig cfg;
    if (!hub_webdav_config_load(root, &cfg) || !cfg.enabled || !cfg.url[0]) {
        if (status) snprintf(status, 160, "WebDAV not configured");
        return false;
    }
    char save_dir[HUB_PATH_SIZE], base_url[768], root_url[768], eng_url[800];
    if (!hub_game_save_path(root, game, save_dir) ||
        !build_remote_base(&cfg, NULL, root_url) ||
        !build_remote_base(&cfg, game, base_url))
        return false;
    int en = snprintf(eng_url, sizeof(eng_url), "%s/%s", root_url, hub_engines[game->engine].id);
    if (en <= 0 || (size_t)en >= sizeof(eng_url))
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
    webdav_mkcol(curl, root_url);
    webdav_mkcol(curl, eng_url);
    webdav_mkcol(curl, base_url);

    DIR *dir = opendir(save_dir);
    size_t uploaded = 0, failed = 0;
    if (dir) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            if (ent->d_name[0] == '.')
                continue;
            char full[HUB_PATH_SIZE], rurl[1024];
            if ((size_t)snprintf(full, sizeof(full), "%s/%s", save_dir, ent->d_name) >= sizeof(full))
                continue;
            char *esc = curl_easy_escape(curl, ent->d_name, 0);
            if (!esc)
                continue;
            int rn = snprintf(rurl, sizeof(rurl), "%s/%s", base_url, esc);
            curl_free(esc);
            if (rn <= 0 || (size_t)rn >= sizeof(rurl))
                continue;
            if (upload_file(curl, full, rurl))
                ++uploaded;
            else
                ++failed;
        }
        closedir(dir);
    }

    curl_easy_cleanup(curl);
    hub_socket_release();
    if (status)
        snprintf(status, 160, "Synced %zu save file(s)%s", uploaded, failed ? " (some failed)" : "");
    return failed == 0;
}

void hub_webdav_sync_before_launch(const char *root, const HubGame *game)
{
    HubWebDavConfig cfg;
    if (!hub_webdav_config_load(root, &cfg) || !cfg.enabled || !cfg.auto_sync)
        return;
    char st[160];
    (void)hub_webdav_sync_game(root, game, false, st);
}

typedef struct {
    char root[HUB_PATH_SIZE];
    HubGame game;
} ExitUploadJob;

static void *exit_upload_worker(void *arg)
{
    ExitUploadJob *job = arg;
    char st[160];
    (void)hub_webdav_sync_game(job->root, &job->game, true, st);
    free(job);
    atomic_store(&g_webdav_busy, false);
    return NULL;
}

void hub_webdav_start_exit_upload(const char *root, const HubGame *game)
{
    HubWebDavConfig cfg;
    if (!root || !game || !hub_webdav_config_load(root, &cfg) || !cfg.enabled || !cfg.auto_sync)
        return;
    if (atomic_exchange(&g_webdav_busy, true))
        return;
    ExitUploadJob *job = calloc(1, sizeof(*job));
    if (!job) {
        atomic_store(&g_webdav_busy, false);
        return;
    }
    snprintf(job->root, sizeof(job->root), "%s", root);
    job->game = *game;
    pthread_t th;
    if (pthread_create(&th, NULL, exit_upload_worker, job) == 0) {
        pthread_detach(th);
    } else {
        free(job);
        atomic_store(&g_webdav_busy, false);
    }
}
