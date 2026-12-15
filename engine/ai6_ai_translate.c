#include "ai6_ai_translate.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __ANDROID__
#include <jni.h>
#include <SDL.h>
#endif

typedef struct {
    int64_t seq;
    char    kind;
    char   *text;
    size_t  len;
} Ai6CaptureEntry;

static _Atomic int g_capture_enabled = 0;
static _Atomic int g_inject_enabled = 0;
static _Atomic int g_app_paused = 0;
static _Atomic int g_quit_requested = 0;

static pthread_mutex_t g_capture_lock = PTHREAD_MUTEX_INITIALIZER;
static Ai6CaptureEntry g_capture_ring[AI6_AI_CAPTURE_RING_CAP];
static int             g_capture_head = 0;
static int             g_capture_count = 0;
static int64_t         g_capture_seq = 0;

static pthread_mutex_t g_dedup_lock = PTHREAD_MUTEX_INITIALIZER;
static const void     *g_last_prefetch_mod = NULL;
static size_t          g_last_prefetch_ip = (size_t)-1;
static uint32_t        g_last_prefetch_ms = 0;

#ifdef __ANDROID__
static pthread_mutex_t g_jni_lock = PTHREAD_MUTEX_INITIALIZER;
static JavaVM         *g_jvm = NULL;
static jclass          g_bridge_cls = NULL;
static jmethodID       g_mid_translate = NULL;
static jmethodID       g_mid_begin = NULL;
static jmethodID       g_mid_poll = NULL;
static jmethodID       g_mid_prefetch = NULL;
#else
static pthread_mutex_t          g_test_lock = PTHREAD_MUTEX_INITIALIZER;
static ai6_ai_test_translate_fn g_test_tr_fn = NULL;
static ai6_ai_test_prefetch_fn  g_test_pf_fn = NULL;
static void                    *g_test_ud = NULL;
#endif

int ai6_ai_capture_is_enabled(void) {
    return atomic_load_explicit(&g_capture_enabled, memory_order_acquire) != 0;
}

int ai6_ai_inject_is_enabled(void) {
    return atomic_load_explicit(&g_inject_enabled, memory_order_acquire) != 0;
}

void ai6_ai_set_capture_enabled(int enabled) {
    atomic_store_explicit(&g_capture_enabled, enabled ? 1 : 0, memory_order_release);
}

void ai6_ai_set_inject_enabled(int enabled) {
    ai6_ai_prefetch_reset_dedup();
    atomic_store_explicit(&g_inject_enabled, enabled ? 1 : 0, memory_order_release);
}

void ai6_ai_set_app_paused(int paused) {
    atomic_store_explicit(&g_app_paused, paused ? 1 : 0, memory_order_release);
}

void ai6_ai_set_quit_requested(int quit) {
    atomic_store_explicit(&g_quit_requested, quit ? 1 : 0, memory_order_release);
}

int ai6_ai_is_app_paused(void) {
    return atomic_load_explicit(&g_app_paused, memory_order_acquire) != 0;
}

int ai6_ai_is_quit_requested(void) {
    return atomic_load_explicit(&g_quit_requested, memory_order_acquire) != 0;
}

void ai6_ai_prefetch_reset_dedup(void) {
    pthread_mutex_lock(&g_dedup_lock);
    g_last_prefetch_mod = NULL;
    g_last_prefetch_ip = (size_t)-1;
    g_last_prefetch_ms = 0;
    pthread_mutex_unlock(&g_dedup_lock);
}

int ai6_ai_prefetch_should_run(const void *module_key, size_t start_ip, uint32_t now_ms) {
    int run = 1;
    pthread_mutex_lock(&g_dedup_lock);
    if (module_key && module_key == g_last_prefetch_mod &&
        start_ip == g_last_prefetch_ip &&
        (uint32_t)(now_ms - g_last_prefetch_ms) < 3000u) {
        run = 0;
    } else {
        g_last_prefetch_mod = module_key;
        g_last_prefetch_ip = start_ip;
        g_last_prefetch_ms = now_ms;
    }
    pthread_mutex_unlock(&g_dedup_lock);
    return run;
}

void ai6_ai_capture_push(char kind, const char *utf8) {
    if (!utf8 || !ai6_ai_capture_is_enabled()) return;
    size_t utf_len = strlen(utf8);
    while (utf_len > 0 && ((unsigned char)utf8[0] <= 0x20u)) {
        utf8++;
        utf_len--;
    }
    while (utf_len > 0 && ((unsigned char)utf8[utf_len - 1u] <= 0x20u)) {
        utf_len--;
    }
    if (utf_len == 0) return;

    if (utf_len > AI6_AI_CAPTURE_ENTRY_MAX) {
        utf_len = AI6_AI_CAPTURE_ENTRY_MAX;
        while (utf_len > 0 && (((unsigned char)utf8[utf_len] & 0xC0u) == 0x80u)) {
            utf_len--;
        }
    }
    if (utf_len == 0) return;

    char *copy = (char *)malloc(utf_len + 1u);
    if (!copy) return;
    for (size_t i = 0; i < utf_len; i++) {
        unsigned char ch = (unsigned char)utf8[i];
        copy[i] = (ch == 0x1Eu || ch == 0x00u) ? ' ' : (char)ch;
    }
    copy[utf_len] = '\0';

    pthread_mutex_lock(&g_capture_lock);
    int slot = (g_capture_head + g_capture_count) % AI6_AI_CAPTURE_RING_CAP;
    if (g_capture_count == AI6_AI_CAPTURE_RING_CAP) {
        free(g_capture_ring[g_capture_head].text);
        g_capture_ring[g_capture_head].text = NULL;
        g_capture_head = (g_capture_head + 1) % AI6_AI_CAPTURE_RING_CAP;
    } else {
        g_capture_count++;
    }
    g_capture_seq++;
    g_capture_ring[slot].seq = g_capture_seq;
    g_capture_ring[slot].kind = (kind == 'L') ? 'L' : 'F';
    g_capture_ring[slot].text = copy;
    g_capture_ring[slot].len = utf_len;
    pthread_mutex_unlock(&g_capture_lock);
}

int ai6_ai_capture_poll_payload(int64_t after_seq, uint8_t **out_buf, size_t *out_len) {
    if (!out_buf || !out_len) return 0;
    *out_buf = NULL;
    *out_len = 0;

    pthread_mutex_lock(&g_capture_lock);
    if (g_capture_count == 0 || g_capture_seq <= after_seq) {
        pthread_mutex_unlock(&g_capture_lock);
        return 0;
    }

    char header[32];
    int hlen = snprintf(header, sizeof(header), "%lld\n", (long long)g_capture_seq);
    if (hlen <= 0 || (size_t)hlen >= sizeof(header)) {
        pthread_mutex_unlock(&g_capture_lock);
        return 0;
    }

    size_t total = (size_t)hlen;
    int matched = 0;
    for (int i = 0; i < g_capture_count; i++) {
        int idx = (g_capture_head + i) % AI6_AI_CAPTURE_RING_CAP;
        if (g_capture_ring[idx].seq > after_seq && g_capture_ring[idx].text) {
            if (matched > 0) total += 1u;
            total += 2u + g_capture_ring[idx].len;
            matched++;
        }
    }
    if (matched == 0) {
        pthread_mutex_unlock(&g_capture_lock);
        return 0;
    }

    uint8_t *buf = (uint8_t *)malloc(total);
    if (!buf) {
        pthread_mutex_unlock(&g_capture_lock);
        return 0;
    }

    size_t pos = 0;
    memcpy(buf + pos, header, (size_t)hlen);
    pos += (size_t)hlen;
    int emitted = 0;
    for (int i = 0; i < g_capture_count; i++) {
        int idx = (g_capture_head + i) % AI6_AI_CAPTURE_RING_CAP;
        if (g_capture_ring[idx].seq > after_seq && g_capture_ring[idx].text) {
            if (emitted > 0) buf[pos++] = 0x1Eu;
            buf[pos++] = (uint8_t)g_capture_ring[idx].kind;
            buf[pos++] = '\t';
            memcpy(buf + pos, g_capture_ring[idx].text, g_capture_ring[idx].len);
            pos += g_capture_ring[idx].len;
            emitted++;
        }
    }
    pthread_mutex_unlock(&g_capture_lock);

    *out_buf = buf;
    *out_len = pos;
    return 1;
}

void ai6_ai_capture_reset(void) {
    pthread_mutex_lock(&g_capture_lock);
    for (int i = 0; i < AI6_AI_CAPTURE_RING_CAP; i++) {
        free(g_capture_ring[i].text);
        g_capture_ring[i].text = NULL;
        g_capture_ring[i].len = 0;
        g_capture_ring[i].seq = 0;
        g_capture_ring[i].kind = 0;
    }
    g_capture_head = 0;
    g_capture_count = 0;
    g_capture_seq = 0;
    pthread_mutex_unlock(&g_capture_lock);
}

static size_t trim_truncated_utf8(const char *buf, size_t len) {
    if (len == 0) return 0;
    size_t i = len;
    while (i > 0 && (((unsigned char)buf[i - 1u] & 0xC0u) == 0x80u)) {
        i--;
    }
    if (i == 0) return 0;
    unsigned char lead = (unsigned char)buf[i - 1u];
    size_t expected = 1u;
    if (lead < 0x80u) expected = 1u;
    else if ((lead & 0xE0u) == 0xC0u) expected = 2u;
    else if ((lead & 0xF0u) == 0xE0u) expected = 3u;
    else if ((lead & 0xF8u) == 0xF0u) expected = 4u;
    else return i - 1u;
    size_t have = len - (i - 1u);
    return (have < expected) ? (i - 1u) : len;
}

static char *build_prefetch_payload(const char *const *utf8_items, size_t count, size_t *out_len) {
    if (!utf8_items || count == 0 || !out_len) return NULL;
    if (count > AI6_AI_PREFETCH_MAX) count = AI6_AI_PREFETCH_MAX;

    const char *kept[AI6_AI_PREFETCH_MAX];
    size_t lens[AI6_AI_PREFETCH_MAX];
    size_t kept_count = 0;
    size_t total = 0;

    for (size_t i = 0; i < count; i++) {
        const char *s = utf8_items[i];
        if (!s || !s[0]) continue;
        size_t slen = strlen(s);
        if (slen == 0 || slen > AI6_AI_PREFETCH_ITEM_MAX) continue;
        kept[kept_count] = s;
        lens[kept_count] = slen;
        total += slen + (kept_count > 0 ? 1u : 0u);
        kept_count++;
    }
    if (kept_count == 0 || total == 0) return NULL;

    char *payload = (char *)malloc(total + 1u);
    if (!payload) return NULL;
    size_t off = 0;
    for (size_t i = 0; i < kept_count; i++) {
        if (i > 0) payload[off++] = (char)0x1Eu;
        for (size_t k = 0; k < lens[i]; k++) {
            unsigned char ch = (unsigned char)kept[i][k];
            payload[off++] = (ch == 0x1Eu || ch == 0x00u) ? ' ' : (char)ch;
        }
    }
    payload[off] = '\0';
    *out_len = off;
    return payload;
}

#ifdef __ANDROID__

static int copy_jbytearray_to_buf(JNIEnv *env, jbyteArray arr, char *out_buf, size_t out_cap) {
    if (!arr || !out_buf || out_cap < 2u) return 0;
    jsize raw_len = (*env)->GetArrayLength(env, arr);
    if (raw_len <= 0) return 0;
    size_t copy_len = (size_t)raw_len;
    int truncated = 0;
    if (copy_len >= out_cap) {
        copy_len = out_cap - 1u;
        truncated = 1;
    }
    (*env)->GetByteArrayRegion(env, arr, 0, (jsize)copy_len, (jbyte *)out_buf);
    if (truncated) {
        copy_len = trim_truncated_utf8(out_buf, copy_len);
    }
    out_buf[copy_len] = '\0';
    return copy_len > 0 ? 1 : 0;
}

void ai6_ai_prefetch_batch(const char *const *utf8_items, size_t count, int blocking) {
    if (!utf8_items || count == 0 || !ai6_ai_inject_is_enabled()) return;
    if (ai6_ai_is_quit_requested() || ai6_ai_is_app_paused()) return;

    JavaVM *jvm = NULL;
    jclass cls = NULL;
    jmethodID mid = NULL;
    pthread_mutex_lock(&g_jni_lock);
    jvm = g_jvm;
    cls = g_bridge_cls;
    mid = g_mid_prefetch;
    pthread_mutex_unlock(&g_jni_lock);
    if (!jvm || !cls || !mid) return;

    size_t payload_len = 0;
    char *payload = build_prefetch_payload(utf8_items, count, &payload_len);
    if (!payload || payload_len == 0) {
        free(payload);
        return;
    }

    JNIEnv *env = NULL;
    int attached = 0;
    jint rc = (*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_6);
    if (rc == JNI_EDETACHED) {
        if ((*jvm)->AttachCurrentThread(jvm, &env, NULL) != JNI_OK || !env) {
            free(payload);
            return;
        }
        attached = 1;
    } else if (rc != JNI_OK || !env) {
        free(payload);
        return;
    }

    jbyteArray in_arr = (*env)->NewByteArray(env, (jsize)payload_len);
    if (in_arr) {
        (*env)->SetByteArrayRegion(env, in_arr, 0, (jsize)payload_len, (const jbyte *)payload);
        (*env)->CallStaticVoidMethod(env, cls, mid, in_arr, blocking ? JNI_TRUE : JNI_FALSE);
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
        }
        (*env)->DeleteLocalRef(env, in_arr);
    }

    if (attached) {
        (*jvm)->DetachCurrentThread(jvm);
    }
    free(payload);
}

int ai6_ai_translate_utf8(const char *utf8, int cache_only,
                          ai6_ai_abort_fn abort_fn, void *abort_ud,
                          char *out_buf, size_t out_cap, int *out_waited_ms) {
    if (out_waited_ms) *out_waited_ms = 0;
    if (!utf8 || !utf8[0] || !out_buf || out_cap < 2u || !ai6_ai_inject_is_enabled()) {
        return 0;
    }
    out_buf[0] = '\0';

    size_t utf_len = strlen(utf8);
    if (utf_len == 0) return 0;

    JavaVM *jvm = NULL;
    jclass cls = NULL;
    jmethodID begin_mid = NULL;
    jmethodID poll_mid = NULL;
    jmethodID sync_mid = NULL;
    pthread_mutex_lock(&g_jni_lock);
    jvm = g_jvm;
    cls = g_bridge_cls;
    begin_mid = g_mid_begin;
    poll_mid = g_mid_poll;
    sync_mid = g_mid_translate;
    pthread_mutex_unlock(&g_jni_lock);
    if (!jvm || !cls || (!begin_mid && !sync_mid)) return 0;

    JNIEnv *env = NULL;
    int attached = 0;
    jint rc = (*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_6);
    if (rc == JNI_EDETACHED) {
        if ((*jvm)->AttachCurrentThread(jvm, &env, NULL) != JNI_OK || !env) {
            return 0;
        }
        attached = 1;
    } else if (rc != JNI_OK || !env) {
        return 0;
    }

    int ok = 0;
    jbyteArray in_arr = (*env)->NewByteArray(env, (jsize)utf_len);
    if (in_arr) {
        (*env)->SetByteArrayRegion(env, in_arr, 0, (jsize)utf_len, (const jbyte *)utf8);
        jboolean j_cache_only = cache_only ? JNI_TRUE : JNI_FALSE;

        if (begin_mid && poll_mid) {
            jbyteArray out_arr = (jbyteArray)(*env)->CallStaticObjectMethod(env, cls, begin_mid, in_arr, j_cache_only);
            int pending = 0;
            if ((*env)->ExceptionCheck(env)) {
                (*env)->ExceptionClear(env);
            } else if (out_arr) {
                if ((*env)->GetArrayLength(env, out_arr) > 0) {
                    ok = copy_jbytearray_to_buf(env, out_arr, out_buf, out_cap);
                } else {
                    pending = 1;
                }
            }
            if (out_arr) (*env)->DeleteLocalRef(env, out_arr);

            if (pending && !cache_only) {
                Uint32 start_ticks = SDL_GetTicks();
                while (ai6_ai_inject_is_enabled() &&
                       !ai6_ai_is_quit_requested() &&
                       !ai6_ai_is_app_paused() &&
                       !(abort_fn && abort_fn(abort_ud)) &&
                       (Uint32)(SDL_GetTicks() - start_ticks) < 65000u) {
                    SDL_PumpEvents();
                    SDL_Delay(6);
                    jbyteArray poll_arr = (jbyteArray)(*env)->CallStaticObjectMethod(env, cls, poll_mid, in_arr);
                    int still_running = 0;
                    if ((*env)->ExceptionCheck(env)) {
                        (*env)->ExceptionClear(env);
                    } else if (poll_arr) {
                        if ((*env)->GetArrayLength(env, poll_arr) > 0) {
                            ok = copy_jbytearray_to_buf(env, poll_arr, out_buf, out_cap);
                        } else {
                            still_running = 1;
                        }
                    }
                    if (poll_arr) (*env)->DeleteLocalRef(env, poll_arr);
                    if (ok || !still_running) break;
                }
                if (out_waited_ms) {
                    *out_waited_ms = (int)(Uint32)(SDL_GetTicks() - start_ticks);
                }
            }
        } else if (sync_mid) {
            Uint32 start_ticks = SDL_GetTicks();
            jbyteArray out_arr = (jbyteArray)(*env)->CallStaticObjectMethod(env, cls, sync_mid, in_arr, j_cache_only);
            if ((*env)->ExceptionCheck(env)) {
                (*env)->ExceptionClear(env);
            } else if (out_arr) {
                ok = copy_jbytearray_to_buf(env, out_arr, out_buf, out_cap);
            }
            if (out_arr) (*env)->DeleteLocalRef(env, out_arr);
            if (out_waited_ms) {
                *out_waited_ms = (int)(Uint32)(SDL_GetTicks() - start_ticks);
            }
        }

        (*env)->DeleteLocalRef(env, in_arr);
    }

    if (attached) {
        (*jvm)->DetachCurrentThread(jvm);
    }
    return ok;
}

JNIEXPORT void JNICALL
Java_io_github_elfhub_AiTranslateBridge_nativeSetTextCaptureEnabled(
        JNIEnv *env, jclass clazz, jboolean enabled) {
    (void)env;
    (void)clazz;
    ai6_ai_set_capture_enabled(enabled ? 1 : 0);
}

JNIEXPORT void JNICALL
Java_io_github_elfhub_AiTranslateBridge_nativeSetInjectEnabled(
        JNIEnv *env, jclass clazz, jboolean enabled) {
    pthread_mutex_lock(&g_jni_lock);
    if (!g_jvm) {
        (*env)->GetJavaVM(env, &g_jvm);
    }
    if (!g_bridge_cls && clazz) {
        g_bridge_cls = (jclass)(*env)->NewGlobalRef(env, clazz);
    }
    if (!g_mid_translate && g_bridge_cls) {
        g_mid_translate = (*env)->GetStaticMethodID(env, g_bridge_cls, "translateForInject", "([BZ)[B");
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
            g_mid_translate = NULL;
        }
    }
    if (!g_mid_begin && g_bridge_cls) {
        g_mid_begin = (*env)->GetStaticMethodID(env, g_bridge_cls, "beginTranslateForInject", "([BZ)[B");
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
            g_mid_begin = NULL;
        }
    }
    if (!g_mid_poll && g_bridge_cls) {
        g_mid_poll = (*env)->GetStaticMethodID(env, g_bridge_cls, "pollTranslateForInject", "([B)[B");
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
            g_mid_poll = NULL;
        }
    }
    if (!g_mid_prefetch && g_bridge_cls) {
        g_mid_prefetch = (*env)->GetStaticMethodID(env, g_bridge_cls, "prefetchBatchForInject", "([BZ)V");
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
            g_mid_prefetch = NULL;
        }
    }
    pthread_mutex_unlock(&g_jni_lock);
    ai6_ai_set_inject_enabled(enabled ? 1 : 0);
}

JNIEXPORT jbyteArray JNICALL
Java_io_github_elfhub_AiTranslateBridge_nativePollCapturedText(
        JNIEnv *env, jclass clazz, jlong afterSeq) {
    (void)clazz;
    uint8_t *buf = NULL;
    size_t len = 0;
    if (!ai6_ai_capture_poll_payload((int64_t)afterSeq, &buf, &len) || !buf || len == 0) {
        free(buf);
        return NULL;
    }
    jbyteArray arr = (*env)->NewByteArray(env, (jsize)len);
    if (arr) {
        (*env)->SetByteArrayRegion(env, arr, 0, (jsize)len, (const jbyte *)buf);
    }
    free(buf);
    return arr;
}

#else /* Non-Android Linux host build */

void ai6_ai_set_test_hooks(ai6_ai_test_translate_fn tr_fn,
                           ai6_ai_test_prefetch_fn pf_fn, void *ud) {
    pthread_mutex_lock(&g_test_lock);
    g_test_tr_fn = tr_fn;
    g_test_pf_fn = pf_fn;
    g_test_ud = ud;
    pthread_mutex_unlock(&g_test_lock);
}

void ai6_ai_prefetch_batch(const char *const *utf8_items, size_t count, int blocking) {
    if (!utf8_items || count == 0 || !ai6_ai_inject_is_enabled()) return;
    if (ai6_ai_is_quit_requested() || ai6_ai_is_app_paused()) return;

    ai6_ai_test_prefetch_fn fn = NULL;
    void *ud = NULL;
    pthread_mutex_lock(&g_test_lock);
    fn = g_test_pf_fn;
    ud = g_test_ud;
    pthread_mutex_unlock(&g_test_lock);
    if (!fn) return;

    size_t payload_len = 0;
    char *payload = build_prefetch_payload(utf8_items, count, &payload_len);
    if (!payload || payload_len == 0) {
        free(payload);
        return;
    }
    fn(payload, payload_len, blocking, ud);
    free(payload);
}

int ai6_ai_translate_utf8(const char *utf8, int cache_only,
                          ai6_ai_abort_fn abort_fn, void *abort_ud,
                          char *out_buf, size_t out_cap, int *out_waited_ms) {
    if (out_waited_ms) *out_waited_ms = 0;
    if (!utf8 || !utf8[0] || !out_buf || out_cap < 2u || !ai6_ai_inject_is_enabled()) {
        return 0;
    }
    out_buf[0] = '\0';
    if (ai6_ai_is_quit_requested() || ai6_ai_is_app_paused()) return 0;
    if (abort_fn && abort_fn(abort_ud)) return 0;

    ai6_ai_test_translate_fn fn = NULL;
    void *ud = NULL;
    pthread_mutex_lock(&g_test_lock);
    fn = g_test_tr_fn;
    ud = g_test_ud;
    pthread_mutex_unlock(&g_test_lock);
    if (!fn) return 0;

    int waited = 0;
    int ok = fn(utf8, cache_only, out_buf, out_cap, &waited, ud);
    if (out_waited_ms) *out_waited_ms = waited;
    if (ok && out_buf[0] != '\0') return 1;
    out_buf[0] = '\0';
    return 0;
}

#endif /* __ANDROID__ */

/* ==================== Speaker Parser & Bytecode Lookahead Scanner ==================== */

int ai6_ai_parse_speaker_prefix(const char *txt, size_t tlen, Ai6Encoding enc,
                                char *speaker_out, size_t speaker_cap,
                                int *out_has_trailing) {
    if (out_has_trailing) *out_has_trailing = 0;
    if (!txt || tlen == 0) return 0;

    size_t p = 0;
    uint32_t first_cp = ai6_decode_next(txt, tlen, &p, enc);
    if (first_cp != 0x3010u && first_cp != 0x3008u && first_cp != 0xFF3Bu) {
        return 0;
    }
    uint32_t close_cp = (first_cp == 0x3010u) ? 0x3011u
                      : (first_cp == 0x3008u) ? 0x3009u : 0xFF3Du;
    size_t inner_start = p;
    size_t inner_end = 0;
    size_t close_end = 0;
    int found_close = 0;
    int chars = 0;
    while (p < tlen && chars < 32) {
        size_t before = p;
        uint32_t cp = ai6_decode_next(txt, tlen, &p, enc);
        if (cp == 0) break;
        if (cp == close_cp) {
            inner_end = before;
            close_end = p;
            found_close = 1;
            break;
        }
        chars++;
    }
    if (!found_close || inner_end <= inner_start) return 0;

    if (speaker_out && speaker_cap > 0) {
        size_t slen = inner_end - inner_start;
        if (slen >= speaker_cap) slen = speaker_cap - 1u;
        memcpy(speaker_out, txt + inner_start, slen);
        if (enc == AI6_ENC_UTF8 && (inner_end - inner_start) >= speaker_cap) {
            slen = trim_truncated_utf8(speaker_out, slen);
        }
        speaker_out[slen] = '\0';
    }

    if (out_has_trailing) {
        size_t rest = close_end;
        int has_trailing = 0;
        while (rest < tlen) {
            uint32_t cp = ai6_decode_next(txt, tlen, &rest, enc);
            if (cp == 0) break;
            if (cp != ' ' && cp != '\t' && cp != '\r' && cp != '\n' && cp != 0x3000u) {
                has_trailing = 1;
                break;
            }
        }
        *out_has_trailing = has_trailing;
    }
    return 1;
}

static uint32_t scan_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

static int scan_valid_op(unsigned op) {
    return op <= 0x1Du || (op >= 0x32u && op <= 0x43u) || op >= 0xFAu;
}

static int scan_next_is_text(const Ai6Module *m, size_t p) {
    for (int guard = 0; guard < 8 && p < m->code_size; guard++) {
        uint8_t op = m->code[p];
        if (op == 0x0Au || op == 0x0Bu) return 1;
        if (op == 0x1Bu) {
            if (m->code_size - p < 2u) return 0;
            p += 2u;
            continue;
        }
        if (op == 0x1Cu || op == 0x1Du || (op >= 0xFAu && op <= 0xFDu)) {
            p += 1u;
            continue;
        }
        return 0;
    }
    return 0;
}

static char *dup_trimmed_str(const char *s, size_t len) {
    char *copy = (char *)malloc(len + 1u);
    if (!copy) return NULL;
    memcpy(copy, s, len);
    copy[len] = '\0';
    return copy;
}

size_t ai6_ai_scan_upcoming_texts(const Ai6Module *m, size_t start_ip,
                                  Ai6Encoding default_enc,
                                  ai6_ai_text_map_fn map_fn, void *map_ud,
                                  char **out_items, size_t max_items) {
    if (!m || !m->code || m->code_size == 0 || !out_items || max_items == 0) {
        return 0;
    }
    if (start_ip >= m->code_size) return 0;
    if (m->boundaries && !m->boundaries[start_ip]) return 0;
    if (max_items > AI6_AI_PREFETCH_MAX) max_items = AI6_AI_PREFETCH_MAX;

    size_t count = 0;
    size_t p = start_ip;
    char pending_speaker[512];
    pending_speaker[0] = '\0';
    size_t pending_speaker_len = 0;

    for (int steps = 0; steps < 4096 && p < m->code_size && count < max_items; steps++) {
        if (m->boundaries && !m->boundaries[p]) break;
        unsigned op = m->code[p++];
        if (!scan_valid_op(op)) break;

        if (op == 0x00u || op == 0x01u) {
            /* END / RET: end of linear script block */
            break;
        }

        if (op == 0x0Au || op == 0x0Bu) {
            const uint8_t *nul = (const uint8_t *)memchr(m->code + p, 0, m->code_size - p);
            if (!nul) break;
            size_t text_off = p;
            const char *raw = (const char *)(m->code + p);
            p = (size_t)(nul - m->code) + 1u;

            if (!raw[0]) continue;
            Ai6Encoding enc = default_enc;
            const char *mapped = raw;
            if (map_fn) {
                const char *tr = map_fn(map_ud, raw, (uint32_t)text_off, &enc);
                if (tr && tr[0]) mapped = tr;
            } else {
                enc = ai6_detect_text_encoding(raw, strlen(raw), default_enc);
            }
            size_t mlen = strlen(mapped);
            if (mlen == 0) continue;

            char utf8_buf[2048];
            size_t ulen = ai6_to_utf8(mapped, mlen, enc, utf8_buf, sizeof(utf8_buf));
            if (ulen == 0) continue;

            int has_trailing = 0;
            if (pending_speaker_len == 0 &&
                ai6_ai_parse_speaker_prefix(utf8_buf, ulen, AI6_ENC_UTF8, NULL, 0, &has_trailing) &&
                !has_trailing && scan_next_is_text(m, p)) {
                size_t copy_n = ulen < sizeof(pending_speaker) - 1u ? ulen : sizeof(pending_speaker) - 1u;
                memcpy(pending_speaker, utf8_buf, copy_n);
                if (ulen >= sizeof(pending_speaker) - 1u) {
                    copy_n = trim_truncated_utf8(pending_speaker, copy_n);
                }
                pending_speaker[copy_n] = '\0';
                pending_speaker_len = copy_n;
                continue;
            }

            if (pending_speaker_len > 0) {
                char joined[2048];
                size_t jlen = 0;
                if (pending_speaker_len + 1u + ulen < sizeof(joined)) {
                    memcpy(joined, pending_speaker, pending_speaker_len);
                    joined[pending_speaker_len] = '\n';
                    memcpy(joined + pending_speaker_len + 1u, utf8_buf, ulen);
                    jlen = pending_speaker_len + 1u + ulen;
                    joined[jlen] = '\0';
                } else {
                    size_t avail = sizeof(joined) - 1u;
                    size_t n1 = pending_speaker_len < avail ? pending_speaker_len : avail;
                    memcpy(joined, pending_speaker, n1);
                    jlen = n1;
                    if (jlen + 1u < avail) {
                        joined[jlen++] = '\n';
                        size_t n2 = ulen < (avail - jlen) ? ulen : (avail - jlen);
                        memcpy(joined + jlen, utf8_buf, n2);
                        jlen += n2;
                        jlen = trim_truncated_utf8(joined, jlen);
                    }
                    joined[jlen] = '\0';
                }
                pending_speaker[0] = '\0';
                pending_speaker_len = 0;
                if (jlen > 0 && jlen <= AI6_AI_PREFETCH_ITEM_MAX) {
                    char *item = dup_trimmed_str(joined, jlen);
                    if (item) out_items[count++] = item;
                }
            } else {
                if (ulen <= AI6_AI_PREFETCH_ITEM_MAX) {
                    char *item = dup_trimmed_str(utf8_buf, ulen);
                    if (item) out_items[count++] = item;
                }
            }
            continue;
        }

        if (op == 0x33u) {
            const uint8_t *nul = (const uint8_t *)memchr(m->code + p, 0, m->code_size - p);
            if (!nul) break;
            p = (size_t)(nul - m->code) + 1u;
            pending_speaker[0] = '\0';
            pending_speaker_len = 0;
            continue;
        }

        if (op == 0x16u || op == 0x1Au) {
            /* DEFLIB / ADDLIST: skip over inline library function or choice body */
            if (m->code_size - p < 4u) break;
            uint32_t target = scan_be32(m->code + p);
            p += 4u;
            pending_speaker[0] = '\0';
            pending_speaker_len = 0;
            if (target > p && target <= m->code_size && (!m->boundaries || m->boundaries[target])) {
                p = target;
            }
            continue;
        }

        if (op == 0x15u) {
            /* Unconditional JMP: follow forward jump only to avoid infinite loops */
            if (m->code_size - p < 4u) break;
            uint32_t target = scan_be32(m->code + p);
            p += 4u;
            pending_speaker[0] = '\0';
            pending_speaker_len = 0;
            if (target > p && target < m->code_size && (!m->boundaries || m->boundaries[target])) {
                p = target;
                continue;
            }
            break;
        }

        if (op == 0x14u || op == 0x19u || op == 0x32u) {
            if (m->code_size - p < 4u) break;
            p += 4u;
            pending_speaker[0] = '\0';
            pending_speaker_len = 0;
            continue;
        }

        if (op == 0x1Bu) {
            if (m->code_size - p < 1u) break;
            p += 1u;
            continue;
        }

        if (op != 0x1Cu && op != 0x1Du && !(op >= 0xFAu && op <= 0xFDu)) {
            pending_speaker[0] = '\0';
            pending_speaker_len = 0;
        }
    }

    return count;
}
