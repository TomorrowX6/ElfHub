#include "platform.h"

#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static char g_root_path[HUB_PATH_SIZE] = "/tmp/elfhub-switch-host";
static char g_assets_path[HUB_PATH_SIZE] = ".";
static atomic_bool g_quit_flag;

void hub_platform_set_root_for_test(const char *root, const char *assets_dir)
{
    if (root && *root)
        snprintf(g_root_path, sizeof(g_root_path), "%s", root);
    if (assets_dir && *assets_dir)
        snprintf(g_assets_path, sizeof(g_assets_path), "%s", assets_dir);
}

const char *hub_root(void)
{
    const char *env = getenv("ELFHUB_ROOT");
    return (env && *env) ? env : g_root_path;
}

bool hub_asset_path(char out[HUB_PATH_SIZE], const char *rel)
{
    if (!out || !rel)
        return false;
    if (!strncmp(rel, "romfs:/", 7))
        rel += 7;
    while (*rel == '/')
        ++rel;
    int n = snprintf(out, HUB_PATH_SIZE, "%s/%s", g_assets_path, rel);
    return n >= 0 && (size_t)n < HUB_PATH_SIZE;
}

uint64_t hub_monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

const char *hub_browse_root(void) { return "/"; }
bool hub_is_absolute_browse_path(const char *path) { return path && path[0] == '/'; }

bool hub_engine_path(char out[HUB_PATH_SIZE], HubEngine engine)
{
    if (!out || (unsigned)engine >= HUB_ENGINE_COUNT)
        return false;
    int n = snprintf(out, HUB_PATH_SIZE, "%s/%s.nro", hub_root(), hub_engines[engine].id);
    return n >= 0 && (size_t)n < HUB_PATH_SIZE;
}

const char *hub_platform_badge(void) { return "HOST TEST"; }
const char *hub_platform_name(void)  { return "Linux Host"; }
const char *hub_storage_label(void)  { return hub_tr("本地存储", "ローカルストレージ", "Local storage"); }

bool hub_socket_acquire(void) { return true; }
void hub_socket_release(void) {}

/* Standard FIPS 180-4 SHA-256 for host tests & non-Switch targets */
static const uint32_t k_sha256[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static inline uint32_t rotr32(uint32_t x, unsigned n) { return (x >> n) | (x << (32u - n)); }

static void sha256_block(HubSha256 *ctx, const uint8_t blk[64])
{
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = ((uint32_t)blk[i * 4] << 24) | ((uint32_t)blk[i * 4 + 1] << 16) |
               ((uint32_t)blk[i * 4 + 2] << 8) | (uint32_t)blk[i * 4 + 3];
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + k_sha256[i] + w[i];
        uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

void hub_sha256_init(HubSha256 *ctx)
{
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
    ctx->count = 0;
}

void hub_sha256_update(HubSha256 *ctx, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    size_t idx = (size_t)(ctx->count & 63u);
    ctx->count += len;
    while (len > 0) {
        size_t take = 64u - idx;
        if (take > len) take = len;
        memcpy(ctx->buf + idx, p, take);
        idx += take;
        p += take;
        len -= take;
        if (idx == 64u) {
            sha256_block(ctx, ctx->buf);
            idx = 0;
        }
    }
}

void hub_sha256_final(HubSha256 *ctx, uint8_t hash[32])
{
    uint64_t bit_len = ctx->count * 8u;
    size_t idx = (size_t)(ctx->count & 63u);
    ctx->buf[idx++] = 0x80u;
    if (idx > 56u) {
        memset(ctx->buf + idx, 0, 64u - idx);
        sha256_block(ctx, ctx->buf);
        idx = 0;
    }
    memset(ctx->buf + idx, 0, 56u - idx);
    for (int i = 0; i < 8; ++i)
        ctx->buf[56 + i] = (uint8_t)(bit_len >> (56 - i * 8));
    sha256_block(ctx, ctx->buf);
    for (int i = 0; i < 8; ++i) {
        hash[i * 4 + 0] = (uint8_t)(ctx->state[i] >> 24);
        hash[i * 4 + 1] = (uint8_t)(ctx->state[i] >> 16);
        hash[i * 4 + 2] = (uint8_t)(ctx->state[i] >> 8);
        hash[i * 4 + 3] = (uint8_t)(ctx->state[i]);
    }
}

bool hub_open_url(const char *url) { (void)url; return false; }

int hub_system_language(void)
{
    const char *lang = getenv("LANG");
    if (!lang) return 0;
    if (!strncmp(lang, "zh", 2)) return 2;
    if (!strncmp(lang, "ja", 2)) return 1;
    return 0;
}

void hub_exit_lock(void) {}
void hub_exit_unlock(void) {}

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
bool hub_romfs_mount(void) { g_romfs_mounted = true; return true; }
void hub_romfs_unmount(void) { g_romfs_mounted = false; }
bool hub_romfs_is_mounted(void) { return g_romfs_mounted; }

void hub_lifecycle_init(void) {}
void hub_lifecycle_fini(void) {}

static pthread_mutex_t g_life_mtx = PTHREAD_MUTEX_INITIALIZER;
static HubLifecycleNode *g_life_head = NULL;

void hub_lifecycle_register(HubLifecycleNode *node, HubLifecycleCallback cb, void *userdata)
{
    if (!node || !cb) return;
    pthread_mutex_lock(&g_life_mtx);
    if (!node->registered) {
        node->callback = cb;
        node->userdata = userdata;
        node->next = g_life_head;
        g_life_head = node;
        node->registered = true;
    }
    pthread_mutex_unlock(&g_life_mtx);
}

void hub_lifecycle_unregister(HubLifecycleNode *node)
{
    if (!node) return;
    pthread_mutex_lock(&g_life_mtx);
    if (node->registered) {
        for (HubLifecycleNode **cur = &g_life_head; *cur; cur = &(*cur)->next) {
            if (*cur == node) { *cur = node->next; break; }
        }
        node->next = NULL;
        node->registered = false;
    }
    pthread_mutex_unlock(&g_life_mtx);
}

void hub_lifecycle_notify_exit(void)
{
    for (;;) {
        HubLifecycleCallback cb = NULL;
        void *ud = NULL;
        pthread_mutex_lock(&g_life_mtx);
        HubLifecycleNode *n = g_life_head;
        if (n) {
            g_life_head = n->next;
            n->next = NULL;
            n->registered = false;
            cb = n->callback;
            ud = n->userdata;
        }
        pthread_mutex_unlock(&g_life_mtx);
        if (!n) break;
        if (cb) cb(true, ud);
    }
}

void hub_curl_apply_ca(void *curl_handle) { (void)curl_handle; }

bool hub_text_prompt(HubApp *app, const char *header, const char *guide,
                     const char *initial, bool numeric, char *out, size_t cap)
{
    (void)app; (void)header; (void)guide; (void)numeric;
    if (!out || cap < 2) return false;
    snprintf(out, cap, "%s", initial ? initial : "");
    return true;
}

bool hub_launch_game(HubApp *app, const HubGame *game, char error[160])
{
    (void)app; (void)game;
    snprintf(error, 160, "Host test build cannot exec NRO");
    return false;
}

static void on_sig(int s) { (void)s; atomic_store(&g_quit_flag, true); }

void hub_platform_install_signals(void)
{
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
}

bool hub_platform_quit_requested(void)
{
    return atomic_load(&g_quit_flag);
}
