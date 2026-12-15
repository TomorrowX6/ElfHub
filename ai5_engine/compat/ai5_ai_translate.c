/* AI real-time translation bridge (Overlay capture ring + In-game inject) for ElfHub AI5WIN. */

#include "ai5_ai_translate.h"
#include "ai5_android.h"

#include <SDL.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nulib/string.h"
#include "input.h"

#ifdef __ANDROID__
#include <jni.h>
#endif

typedef struct {
	int64_t seq;
	char    kind;
	char   *text;
	size_t  len;
} Ai5CaptureEntry;

static atomic_int g_ai5_capture_enabled = 0;
static atomic_int g_ai5_inject_enabled = 0;

static pthread_mutex_t g_capture_lock = PTHREAD_MUTEX_INITIALIZER;
static Ai5CaptureEntry g_capture_ring[AI5_AI_CAPTURE_RING_CAP];
static int             g_capture_head = 0;
static int             g_capture_count = 0;
static int64_t         g_capture_seq = 0;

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
static ai5_ai_test_translate_fn g_test_fn = NULL;
static void                    *g_test_ud = NULL;
#endif

bool ai5_ai_capture_is_enabled(void)
{
	return atomic_load_explicit(&g_ai5_capture_enabled, memory_order_acquire) != 0;
}

bool ai5_ai_inject_is_enabled(void)
{
	return atomic_load_explicit(&g_ai5_inject_enabled, memory_order_acquire) != 0;
}

void ai5_ai_set_capture_enabled(bool enabled)
{
	atomic_store_explicit(&g_ai5_capture_enabled, enabled ? 1 : 0, memory_order_release);
}

void ai5_ai_set_inject_enabled(bool enabled)
{
	atomic_store_explicit(&g_ai5_inject_enabled, enabled ? 1 : 0, memory_order_release);
}

static size_t trim_truncated_utf8(const char *buf, size_t len)
{
	if (len == 0)
		return 0;
	size_t i = len;
	while (i > 0 && (((unsigned char)buf[i - 1u] & 0xC0u) == 0x80u)) {
		i--;
	}
	if (i == 0)
		return 0;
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

void ai5_ai_capture_push(char kind, const char *utf8)
{
	if (!utf8 || !ai5_ai_capture_is_enabled())
		return;

	size_t utf_len = strlen(utf8);
	while (utf_len > 0 && ((unsigned char)utf8[0] <= 0x20u)) {
		utf8++;
		utf_len--;
	}
	while (utf_len > 0 && ((unsigned char)utf8[utf_len - 1u] <= 0x20u)) {
		utf_len--;
	}
	if (utf_len == 0)
		return;

	if (utf_len > AI5_AI_CAPTURE_ENTRY_MAX) {
		utf_len = AI5_AI_CAPTURE_ENTRY_MAX;
		while (utf_len > 0 && (((unsigned char)utf8[utf_len] & 0xC0u) == 0x80u)) {
			utf_len--;
		}
	}
	if (utf_len == 0)
		return;

	char *copy = (char *)malloc(utf_len + 1u);
	if (!copy)
		return;
	for (size_t i = 0; i < utf_len; i++) {
		unsigned char ch = (unsigned char)utf8[i];
		copy[i] = (ch == 0x1Eu || ch == 0x00u) ? ' ' : (char)ch;
	}
	copy[utf_len] = '\0';

	pthread_mutex_lock(&g_capture_lock);
	int slot = (g_capture_head + g_capture_count) % AI5_AI_CAPTURE_RING_CAP;
	if (g_capture_count == AI5_AI_CAPTURE_RING_CAP) {
		free(g_capture_ring[g_capture_head].text);
		g_capture_ring[g_capture_head].text = NULL;
		g_capture_head = (g_capture_head + 1) % AI5_AI_CAPTURE_RING_CAP;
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

bool ai5_ai_capture_poll_payload(int64_t after_seq, uint8_t **out_buf, size_t *out_len)
{
	if (!out_buf || !out_len)
		return false;
	*out_buf = NULL;
	*out_len = 0;

	pthread_mutex_lock(&g_capture_lock);
	if (g_capture_count == 0 || g_capture_seq <= after_seq) {
		pthread_mutex_unlock(&g_capture_lock);
		return false;
	}

	char header[32];
	int hlen = snprintf(header, sizeof(header), "%lld\n", (long long)g_capture_seq);
	if (hlen <= 0 || (size_t)hlen >= sizeof(header)) {
		pthread_mutex_unlock(&g_capture_lock);
		return false;
	}

	size_t total = (size_t)hlen;
	int matched = 0;
	for (int i = 0; i < g_capture_count; i++) {
		int idx = (g_capture_head + i) % AI5_AI_CAPTURE_RING_CAP;
		if (g_capture_ring[idx].seq > after_seq && g_capture_ring[idx].text) {
			if (matched > 0)
				total += 1u;
			total += 2u + g_capture_ring[idx].len;
			matched++;
		}
	}
	if (matched == 0) {
		pthread_mutex_unlock(&g_capture_lock);
		return false;
	}

	uint8_t *buf = (uint8_t *)malloc(total);
	if (!buf) {
		pthread_mutex_unlock(&g_capture_lock);
		return false;
	}

	size_t pos = 0;
	memcpy(buf + pos, header, (size_t)hlen);
	pos += (size_t)hlen;
	int emitted = 0;
	for (int i = 0; i < g_capture_count; i++) {
		int idx = (g_capture_head + i) % AI5_AI_CAPTURE_RING_CAP;
		if (g_capture_ring[idx].seq > after_seq && g_capture_ring[idx].text) {
			if (emitted > 0)
				buf[pos++] = 0x1Eu;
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
	return true;
}

void ai5_ai_capture_reset(void)
{
	pthread_mutex_lock(&g_capture_lock);
	for (int i = 0; i < AI5_AI_CAPTURE_RING_CAP; i++) {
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

static bool ai5_ai_is_skip_or_ctrl(void)
{
	if (atomic_load_explicit(&g_ai5_skip_active, memory_order_relaxed))
		return true;
	if (input_down(INPUT_CTRL))
		return true;
	const Uint8 *ks = SDL_GetKeyboardState(NULL);
	if (ks && (ks[SDL_SCANCODE_LCTRL] || ks[SDL_SCANCODE_RCTRL]))
		return true;
	return false;
}

static bool ai5_ai_should_abort(void)
{
	if (!ai5_ai_inject_is_enabled())
		return true;
	if (atomic_load_explicit(&g_ai5_quit_requested, memory_order_relaxed))
		return true;
	if (atomic_load_explicit(&g_app_backgrounded, memory_order_relaxed))
		return true;
	if (ai5_ai_is_skip_or_ctrl())
		return true;
	return false;
}

#ifdef __ANDROID__

static bool copy_jbytearray_to_buf(JNIEnv *env, jbyteArray arr, char *out_buf, size_t out_cap)
{
	if (!arr || !out_buf || out_cap < 2u)
		return false;
	jsize raw_len = (*env)->GetArrayLength(env, arr);
	if (raw_len <= 0)
		return false;
	size_t copy_len = (size_t)raw_len;
	bool truncated = false;
	if (copy_len >= out_cap) {
		copy_len = out_cap - 1u;
		truncated = true;
	}
	(*env)->GetByteArrayRegion(env, arr, 0, (jsize)copy_len, (jbyte *)out_buf);
	if (truncated) {
		copy_len = trim_truncated_utf8(out_buf, copy_len);
	}
	out_buf[copy_len] = '\0';
	return copy_len > 0;
}

bool ai5_ai_translate_utf8(const char *utf8, bool cache_only,
                           char *out_buf, size_t out_cap, int *out_waited_ms)
{
	if (out_waited_ms)
		*out_waited_ms = 0;
	if (!utf8 || !utf8[0] || !out_buf || out_cap < 2u || !ai5_ai_inject_is_enabled())
		return false;
	out_buf[0] = '\0';

	size_t utf_len = strlen(utf8);
	if (utf_len == 0)
		return false;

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
	if (!jvm || !cls || (!begin_mid && !sync_mid))
		return false;

	JNIEnv *env = NULL;
	bool attached = false;
	jint rc = (*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_6);
	if (rc == JNI_EDETACHED) {
		if ((*jvm)->AttachCurrentThread(jvm, &env, NULL) != JNI_OK || !env)
			return false;
		attached = true;
	} else if (rc != JNI_OK || !env) {
		return false;
	}

	bool ok = false;
	jbyteArray in_arr = (*env)->NewByteArray(env, (jsize)utf_len);
	if (in_arr) {
		(*env)->SetByteArrayRegion(env, in_arr, 0, (jsize)utf_len, (const jbyte *)utf8);
		jboolean j_cache_only = cache_only ? JNI_TRUE : JNI_FALSE;

		if (begin_mid && poll_mid) {
			jbyteArray out_arr = (jbyteArray)(*env)->CallStaticObjectMethod(
					env, cls, begin_mid, in_arr, j_cache_only);
			bool pending = false;
			if ((*env)->ExceptionCheck(env)) {
				(*env)->ExceptionClear(env);
			} else if (out_arr) {
				if ((*env)->GetArrayLength(env, out_arr) > 0) {
					ok = copy_jbytearray_to_buf(env, out_arr, out_buf, out_cap);
				} else {
					pending = true;
				}
			}
			if (out_arr)
				(*env)->DeleteLocalRef(env, out_arr);

			if (pending && !cache_only) {
				Uint32 start_ticks = SDL_GetTicks();
				while (!ai5_ai_should_abort() &&
				       (Uint32)(SDL_GetTicks() - start_ticks) < 65000u) {
					SDL_PumpEvents();
					SDL_Delay(6);
					jbyteArray poll_arr = (jbyteArray)(*env)->CallStaticObjectMethod(
							env, cls, poll_mid, in_arr);
					bool still_running = false;
					if ((*env)->ExceptionCheck(env)) {
						(*env)->ExceptionClear(env);
					} else if (poll_arr) {
						if ((*env)->GetArrayLength(env, poll_arr) > 0) {
							ok = copy_jbytearray_to_buf(env, poll_arr, out_buf, out_cap);
						} else {
							still_running = true;
						}
					}
					if (poll_arr)
						(*env)->DeleteLocalRef(env, poll_arr);
					if (ok || !still_running)
						break;
				}
				if (out_waited_ms)
					*out_waited_ms = (int)(Uint32)(SDL_GetTicks() - start_ticks);
			}
		} else if (sync_mid) {
			Uint32 start_ticks = SDL_GetTicks();
			jbyteArray out_arr = (jbyteArray)(*env)->CallStaticObjectMethod(
					env, cls, sync_mid, in_arr, j_cache_only);
			if ((*env)->ExceptionCheck(env)) {
				(*env)->ExceptionClear(env);
			} else if (out_arr) {
				ok = copy_jbytearray_to_buf(env, out_arr, out_buf, out_cap);
			}
			if (out_arr)
				(*env)->DeleteLocalRef(env, out_arr);
			if (out_waited_ms)
				*out_waited_ms = (int)(Uint32)(SDL_GetTicks() - start_ticks);
		}
		(*env)->DeleteLocalRef(env, in_arr);
	}

	if (attached)
		(*jvm)->DetachCurrentThread(jvm);
	return ok;
}

JNIEXPORT void JNICALL
Java_io_github_elfhub_AiTranslateBridge_nativeSetTextCaptureEnabled(
		JNIEnv *env, jclass clazz, jboolean enabled)
{
	(void)env;
	(void)clazz;
	ai5_ai_set_capture_enabled(enabled ? true : false);
}

JNIEXPORT void JNICALL
Java_io_github_elfhub_AiTranslateBridge_nativeSetInjectEnabled(
		JNIEnv *env, jclass clazz, jboolean enabled)
{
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
	ai5_ai_set_inject_enabled(enabled ? true : false);
}

JNIEXPORT jbyteArray JNICALL
Java_io_github_elfhub_AiTranslateBridge_nativePollCapturedText(
		JNIEnv *env, jclass clazz, jlong afterSeq)
{
	(void)clazz;
	uint8_t *buf = NULL;
	size_t len = 0;
	if (!ai5_ai_capture_poll_payload((int64_t)afterSeq, &buf, &len) || !buf || len == 0) {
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

void ai5_ai_set_test_hook(ai5_ai_test_translate_fn fn, void *ud)
{
	pthread_mutex_lock(&g_test_lock);
	g_test_fn = fn;
	g_test_ud = ud;
	pthread_mutex_unlock(&g_test_lock);
}

bool ai5_ai_translate_utf8(const char *utf8, bool cache_only,
                           char *out_buf, size_t out_cap, int *out_waited_ms)
{
	if (out_waited_ms)
		*out_waited_ms = 0;
	if (!utf8 || !utf8[0] || !out_buf || out_cap < 2u || !ai5_ai_inject_is_enabled())
		return false;
	out_buf[0] = '\0';
	if (atomic_load_explicit(&g_ai5_quit_requested, memory_order_relaxed) ||
	    atomic_load_explicit(&g_app_backgrounded, memory_order_relaxed))
		return false;

	ai5_ai_test_translate_fn fn = NULL;
	void *ud = NULL;
	pthread_mutex_lock(&g_test_lock);
	fn = g_test_fn;
	ud = g_test_ud;
	pthread_mutex_unlock(&g_test_lock);
	if (!fn)
		return false;

	int waited = 0;
	bool ok = fn(utf8, cache_only, out_buf, out_cap, &waited, ud);
	if (out_waited_ms)
		*out_waited_ms = waited;
	if (ok && out_buf[0] != '\0')
		return true;
	out_buf[0] = '\0';
	return false;
}

#endif /* __ANDROID__ */

bool ai5_ai_translate_for_inject(const char *raw_text, enum ai5_encoding src_enc,
                                 char *out_utf8, size_t out_cap)
{
	if (!raw_text || !raw_text[0] || !out_utf8 || out_cap < 2u || !ai5_ai_inject_is_enabled())
		return false;

	enum ai5_encoding eff = (src_enc == AI5_ENC_AUTO) ? ai5_encoding_effective() : src_enc;
	string utf8 = ai5_cstring_to_utf8_enc(raw_text, strlen(raw_text), eff);
	if (!utf8 || !utf8[0]) {
		if (utf8)
			string_free(utf8);
		return false;
	}

	bool cache_only = ai5_ai_is_skip_or_ctrl();
	int waited_ms = 0;
	bool ok = ai5_ai_translate_utf8(utf8, cache_only, out_utf8, out_cap, &waited_ms);
	string_free(utf8);

	if (waited_ms >= 20) {
		SDL_FlushEvents(SDL_MOUSEBUTTONDOWN, SDL_MOUSEBUTTONUP);
		SDL_FlushEvents(SDL_FINGERDOWN, SDL_FINGERUP);
	}
	return ok && out_utf8[0] != '\0';
}
