#include "platform.h"
#include "fs_util.h"
#include "hub.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#ifndef ELFHUB_GIT_COMMIT
#define ELFHUB_GIT_COMMIT "unknown"
#endif

static bool file_nonempty(const char *path)
{
    struct stat st;
    return path && stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

static bool stamp_matches(const char *stamp_path, const char *commit)
{
    if (!stamp_path || !commit || !*commit)
        return false;
    FILE *fp = fopen(stamp_path, "rb");
    if (!fp)
        return false;
    char buf[128];
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    bool ok = !ferror(fp);
    fclose(fp);
    if (!ok)
        return false;
    buf[n] = '\0';
    buf[strcspn(buf, "\r\n")] = '\0';
    return strcmp(buf, commit) == 0;
}

static bool stage_gunzip_file(const char *src_gz, const char *dst_path)
{
    char tmp_path[HUB_PATH_SIZE];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", dst_path);
    if (n < 0 || (size_t)n >= sizeof(tmp_path))
        return false;
    gzFile in = gzopen(src_gz, "rb");
    if (!in)
        return false;
    FILE *out = fopen(tmp_path, "wb");
    unsigned char *buf = out ? malloc(64 * 1024) : NULL;
    bool ok = out && buf;
    size_t total = 0;
    while (ok) {
        int got = gzread(in, buf, 64 * 1024);
        if (got < 0) {
            ok = false;
            break;
        }
        if (got == 0)
            break;
        if (fwrite(buf, 1, (size_t)got, out) != (size_t)got) {
            ok = false;
            break;
        }
        total += (size_t)got;
    }
    free(buf);
    if (gzclose(in) != Z_OK)
        ok = false;
    if (out && fclose(out) != 0)
        ok = false;
    if (!ok || total == 0) {
        unlink(tmp_path);
        return false;
    }
    return hub_atomic_replace_file(tmp_path, dst_path);
}

static void export_switch_shared_font(PlSharedFontType type, const char *dst_path)
{
    if (file_nonempty(dst_path))
        return;
    PlFontData font;
    if (R_SUCCEEDED(plGetSharedFontByType(&font, type)) && font.address && font.size > 256)
        (void)hub_atomic_write_file(dst_path, font.address, font.size);
}

bool hub_sync_shared_switch_assets(void)
{
    const char *dest_dir = "sdmc:/switch/elfhub/assets/fonts";
    char stamp_path[HUB_PATH_SIZE];
    char dst_kosugi[HUB_PATH_SIZE], dst_dotgothic[HUB_PATH_SIZE];
    char dst_cn[HUB_PATH_SIZE], dst_std[HUB_PATH_SIZE];
    if ((size_t)snprintf(stamp_path, sizeof(stamp_path), "%s/.stamp", dest_dir) >= sizeof(stamp_path) ||
        (size_t)snprintf(dst_kosugi, sizeof(dst_kosugi), "%s/Kosugi-Regular.ttf", dest_dir) >= sizeof(dst_kosugi) ||
        (size_t)snprintf(dst_dotgothic, sizeof(dst_dotgothic), "%s/DotGothic16-Regular.ttf", dest_dir) >= sizeof(dst_dotgothic) ||
        (size_t)snprintf(dst_cn, sizeof(dst_cn), "%s/SwitchCJK.ttf", dest_dir) >= sizeof(dst_cn) ||
        (size_t)snprintf(dst_std, sizeof(dst_std), "%s/SwitchStandard.ttf", dest_dir) >= sizeof(dst_std))
        return false;

    if (stamp_matches(stamp_path, ELFHUB_GIT_COMMIT) &&
        file_nonempty(dst_kosugi) && file_nonempty(dst_dotgothic) &&
        file_nonempty(dst_cn) && file_nonempty(dst_std))
        return true;

    if (!hub_mkdir_p(dest_dir))
        return false;

    bool ok1 = stage_gunzip_file("romfs:/fonts/Kosugi-Regular.ttf.gz", dst_kosugi);
    bool ok2 = stage_gunzip_file("romfs:/fonts/DotGothic16-Regular.ttf.gz", dst_dotgothic);

    /* Export Horizon OS shared fonts so AI5WIN/AI6WIN have full Simplified Chinese + Japanese glyphs
     * without bloating ElfHub.nro with a 19 MB external font file. */
    if (R_SUCCEEDED(plInitialize(PlServiceType_User))) {
        export_switch_shared_font(PlSharedFontType_ChineseSimplified, dst_cn);
        export_switch_shared_font(PlSharedFontType_Standard, dst_std);
        plExit();
    }

    if (!ok1 && !ok2)
        return false;

    char stamp_buf[96];
    int sn = snprintf(stamp_buf, sizeof(stamp_buf), "%s\n", ELFHUB_GIT_COMMIT);
    if (sn > 0 && (size_t)sn < sizeof(stamp_buf))
        (void)hub_atomic_write_file(stamp_path, stamp_buf, (size_t)sn);
    return true;
}

const char *hub_root(void)
{
    return "sdmc:/switch/elfhub";
}

bool hub_asset_path(char out[HUB_PATH_SIZE], const char *rel)
{
    if (!out || !rel)
        return false;
    if (!strncmp(rel, "romfs:/", 7))
        rel += 7;
    while (*rel == '/')
        ++rel;
    int n = snprintf(out, HUB_PATH_SIZE, "romfs:/%s", rel);
    return n >= 0 && (size_t)n < HUB_PATH_SIZE;
}

uint64_t hub_monotonic_ns(void)
{
    return armTicksToNs(armGetSystemTick());
}

const char *hub_browse_root(void) { return "sdmc:/"; }

bool hub_is_absolute_browse_path(const char *path)
{
    return path && strncmp(path, "sdmc:/", 6) == 0;
}

bool hub_engine_path(char out[HUB_PATH_SIZE], HubEngine engine)
{
    if (!out || (unsigned)engine >= HUB_ENGINE_COUNT)
        return false;
    char fname[64];
    snprintf(fname, sizeof(fname), "%s.nro", hub_engines[engine].id);
    if (hub_nro_path(out, fname) && access(out, R_OK) == 0)
        return true;
    if (access(hub_engines[engine].nro, R_OK) == 0) {
        int n = snprintf(out, HUB_PATH_SIZE, "%s", hub_engines[engine].nro);
        return n >= 0 && (size_t)n < HUB_PATH_SIZE;
    }
    return hub_nro_path(out, fname);
}

const char *hub_platform_badge(void) { return "SWITCH HUB"; }
const char *hub_platform_name(void)  { return "Nintendo Switch"; }
const char *hub_storage_label(void)  { return hub_tr("SD 卡", "SD カード", "SD card"); }

static pthread_mutex_t g_socket_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned g_socket_users;

bool hub_socket_acquire(void)
{
    pthread_mutex_lock(&g_socket_lock);
    bool ready = g_socket_users || R_SUCCEEDED(socketInitializeDefault());
    if (ready)
        g_socket_users++;
    pthread_mutex_unlock(&g_socket_lock);
    return ready;
}

void hub_socket_release(void)
{
    pthread_mutex_lock(&g_socket_lock);
    if (g_socket_users && !--g_socket_users)
        socketExit();
    pthread_mutex_unlock(&g_socket_lock);
}

void hub_sha256_init(HubSha256 *ctx) { sha256ContextCreate(ctx); }
void hub_sha256_update(HubSha256 *ctx, const void *data, size_t len) { sha256ContextUpdate(ctx, data, len); }
void hub_sha256_final(HubSha256 *ctx, uint8_t hash[32]) { sha256ContextGetHash(ctx, hash); }

bool hub_open_url(const char *url)
{
    if (!url || !*url)
        return false;
    WebCommonConfig config;
    WebCommonReply reply;
    WebExitReason reason = WebExitReason_BackButton;
    Result rc = webPageCreate(&config, url);
    if (R_SUCCEEDED(rc))
        rc = webConfigShow(&config, &reply);
    return R_SUCCEEDED(rc) && R_SUCCEEDED(webReplyGetExitReason(&reply, &reason)) &&
           reason != WebExitReason_ErrorDialog;
}

int hub_system_language(void)
{
    int lang = 0;
    if (R_SUCCEEDED(setInitialize())) {
        u64 code;
        SetLanguage system;
        if (R_SUCCEEDED(setGetSystemLanguage(&code)) && R_SUCCEEDED(setMakeLanguage(code, &system))) {
            if (system == SetLanguage_JA)
                lang = 1;
            else if (system == SetLanguage_ZHCN || system == SetLanguage_ZHTW ||
                     system == SetLanguage_ZHHANS || system == SetLanguage_ZHHANT)
                lang = 2;
        }
        setExit();
    }
    return lang;
}

static pthread_mutex_t g_exit_lock_mutex = PTHREAD_MUTEX_INITIALIZER;
static unsigned g_exit_lock_depth;

void hub_exit_lock(void)
{
    pthread_mutex_lock(&g_exit_lock_mutex);
    if (R_SUCCEEDED(appletLockExit()))
        ++g_exit_lock_depth;
    pthread_mutex_unlock(&g_exit_lock_mutex);
}

void hub_exit_unlock(void)
{
    pthread_mutex_lock(&g_exit_lock_mutex);
    if (g_exit_lock_depth) {
        --g_exit_lock_depth;
        appletUnlockExit();
    }
    pthread_mutex_unlock(&g_exit_lock_mutex);
}

bool hub_thread_create(pthread_t *tid, void *(*fn)(void *), void *arg)
{
    if (!tid || !fn)
        return false;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0)
        return false;
    (void)pthread_attr_setstacksize(&attr, 512u * 1024u);
    int rc = pthread_create(tid, &attr, fn, arg);
    pthread_attr_destroy(&attr);
    return rc == 0;
}

static bool g_romfs_mounted;

bool hub_romfs_mount(void)
{
    if (g_romfs_mounted)
        return true;
    if (R_SUCCEEDED(romfsInit())) {
        g_romfs_mounted = true;
        return true;
    }
    return false;
}

void hub_romfs_unmount(void)
{
    if (g_romfs_mounted) {
        g_romfs_mounted = false;
        romfsExit();
    }
}

bool hub_romfs_is_mounted(void)
{
    return g_romfs_mounted;
}

static pthread_mutex_t g_lifecycle_mutex = PTHREAD_MUTEX_INITIALIZER;
static HubLifecycleNode *g_lifecycle_head = NULL;
static AppletHookCookie g_lifecycle_cookie;
static bool g_lifecycle_hooked = false;

static void switch_applet_dispatch(AppletHookType type, void *userdata)
{
    (void)userdata;
    bool exiting = false;
    if (type == AppletHookType_OnExitRequest) {
        exiting = true;
    } else if (type == AppletHookType_OnFocusState || type == AppletHookType_OnResume) {
        /* Pause/abort only when truly backgrounded (never on Tesla/Quick Menu/swkbd). */
        if (appletGetFocusState() != AppletFocusState_Background)
            return;
        exiting = false;
    } else {
        return;
    }

    struct {
        HubLifecycleCallback cb;
        void *ud;
    } snap[32];
    size_t count = 0;

    pthread_mutex_lock(&g_lifecycle_mutex);
    for (HubLifecycleNode *n = g_lifecycle_head; n && count < 32; n = n->next) {
        if (n->callback) {
            snap[count].cb = n->callback;
            snap[count].ud = n->userdata;
            ++count;
        }
    }
    pthread_mutex_unlock(&g_lifecycle_mutex);

    for (size_t i = 0; i < count; ++i)
        snap[i].cb(exiting, snap[i].ud);
}

void hub_lifecycle_init(void)
{
    pthread_mutex_lock(&g_lifecycle_mutex);
    if (!g_lifecycle_hooked) {
        appletHook(&g_lifecycle_cookie, switch_applet_dispatch, NULL);
        g_lifecycle_hooked = true;
    }
    pthread_mutex_unlock(&g_lifecycle_mutex);
}

void hub_lifecycle_fini(void)
{
    pthread_mutex_lock(&g_lifecycle_mutex);
    if (g_lifecycle_hooked) {
        appletUnhook(&g_lifecycle_cookie);
        g_lifecycle_hooked = false;
    }
    pthread_mutex_unlock(&g_lifecycle_mutex);
}

void hub_lifecycle_register(HubLifecycleNode *node, HubLifecycleCallback cb, void *userdata)
{
    if (!node || !cb)
        return;
    pthread_mutex_lock(&g_lifecycle_mutex);
    if (node->registered) {
        pthread_mutex_unlock(&g_lifecycle_mutex);
        return;
    }
    node->callback = cb;
    node->userdata = userdata;
    node->next = g_lifecycle_head;
    g_lifecycle_head = node;
    node->registered = true;
    pthread_mutex_unlock(&g_lifecycle_mutex);
}

void hub_lifecycle_unregister(HubLifecycleNode *node)
{
    if (!node)
        return;
    pthread_mutex_lock(&g_lifecycle_mutex);
    if (!node->registered) {
        pthread_mutex_unlock(&g_lifecycle_mutex);
        return;
    }
    for (HubLifecycleNode **cur = &g_lifecycle_head; *cur; cur = &(*cur)->next) {
        if (*cur == node) {
            *cur = node->next;
            break;
        }
    }
    node->next = NULL;
    node->registered = false;
    pthread_mutex_unlock(&g_lifecycle_mutex);
}

void hub_lifecycle_notify_exit(void)
{
    for (;;) {
        HubLifecycleCallback cb = NULL;
        void *userdata = NULL;
        pthread_mutex_lock(&g_lifecycle_mutex);
        HubLifecycleNode *node = g_lifecycle_head;
        if (node) {
            g_lifecycle_head = node->next;
            node->next = NULL;
            node->registered = false;
            cb = node->callback;
            userdata = node->userdata;
        }
        pthread_mutex_unlock(&g_lifecycle_mutex);
        if (!node)
            break;
        if (cb)
            cb(true, userdata);
    }
}

void hub_curl_apply_ca(void *curl_handle)
{
    (void)curl_handle;
}

bool hub_text_prompt(HubApp *app, const char *header, const char *guide,
                     const char *initial, bool numeric, char *out, size_t cap)
{
    if (!out || cap < 2)
        return false;
    SwkbdConfig keyboard;
    Result rc = swkbdCreate(&keyboard, 0);
    if (R_SUCCEEDED(rc)) {
        swkbdConfigMakePresetDefault(&keyboard);
        swkbdConfigSetType(&keyboard, numeric ? SwkbdType_NumPad : SwkbdType_Normal);
        if (header && *header)
            swkbdConfigSetHeaderText(&keyboard, header);
        if (guide && *guide)
            swkbdConfigSetGuideText(&keyboard, guide);
        if (initial && *initial)
            swkbdConfigSetInitialText(&keyboard, initial);
        u32 max_len = (cap - 1 > 500u) ? 500u : (u32)(cap - 1);
        swkbdConfigSetStringLenMax(&keyboard, max_len);
        rc = swkbdShow(&keyboard, out, cap);
        swkbdClose(&keyboard);
    }
    if (app)
        hub_wait_for_release(app);
    return R_SUCCEEDED(rc);
}

bool hub_launch_game(HubApp *app, const HubGame *game, char error[160])
{
    if (!game || (unsigned)game->engine >= HUB_ENGINE_COUNT) {
        snprintf(error, 160, "Invalid game or engine selection.");
        return false;
    }
    if (!envHasNextLoad()) {
        snprintf(error, 160, "This loader does not support launching another NRO.");
        return false;
    }
    char nro[HUB_PATH_SIZE] = {0};
    if (!hub_engine_path(nro, game->engine) || access(nro, R_OK) != 0) {
        snprintf(error, 160, "Engine NRO not found: %.120s",
                 nro[0] ? nro : hub_engines[game->engine].id);
        return false;
    }
    HubHandoff request = {.game = *game};
    hub_handoff_clear(hub_root(), true);
    if (!hub_handoff_write(hub_root(), false, &request)) {
        snprintf(error, 160, "Could not write the launch request to the SD card.");
        return false;
    }
    char args[HUB_PATH_SIZE + 32];
    snprintf(args, sizeof(args), "%s %s", nro, HUB_REQUEST_ARG);
    (void)hub_sync_shared_switch_assets();
    if (R_FAILED(envSetNextLoad(nro, args))) {
        hub_handoff_clear(hub_root(), false);
        snprintf(error, 160, "The loader rejected the engine launch.");
        return false;
    }
    hub_request_quit(app);
    return true;
}
