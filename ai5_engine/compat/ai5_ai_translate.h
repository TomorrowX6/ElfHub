#ifndef AI5_COMPAT_AI_TRANSLATE_H
#define AI5_COMPAT_AI_TRANSLATE_H

#include "ai5_encoding.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AI5_AI_CAPTURE_RING_CAP  64
#define AI5_AI_CAPTURE_ENTRY_MAX 4096

bool ai5_ai_capture_is_enabled(void);
bool ai5_ai_inject_is_enabled(void);

void ai5_ai_set_capture_enabled(bool enabled);
void ai5_ai_set_inject_enabled(bool enabled);

/* Push a UTF-8 utterance into the capture ring buffer (kind: 'F' or 'L'). */
void ai5_ai_capture_push(char kind, const char *utf8);

/* Encode ring buffer entries with seq > after_seq into "<latestSeq>\n<kind>\t<utf8>[\x1E...]".
 * Caller must free(*out_buf). Returns true if payload produced, false if nothing new. */
bool ai5_ai_capture_poll_payload(int64_t after_seq, uint8_t **out_buf, size_t *out_len);
void ai5_ai_capture_reset(void);

/* Translate UTF-8 text via JNI (Android) or test hook (host). */
bool ai5_ai_translate_utf8(const char *utf8, bool cache_only,
                           char *out_buf, size_t out_cap, int *out_waited_ms);

/* Convert raw_text (encoded in src_enc, or ai5_encoding_effective() if AI5_ENC_AUTO)
 * to UTF-8 and translate for in-place injection.
 * Returns true if a non-empty UTF-8 translation was written to out_utf8. */
bool ai5_ai_translate_for_inject(const char *raw_text, enum ai5_encoding src_enc,
                                 char *out_utf8, size_t out_cap);

#ifndef __ANDROID__
typedef bool (*ai5_ai_test_translate_fn)(const char *utf8, bool cache_only,
                                         char *out_buf, size_t out_cap,
                                         int *waited_ms, void *ud);
void ai5_ai_set_test_hook(ai5_ai_test_translate_fn fn, void *ud);
#endif

#endif /* AI5_COMPAT_AI_TRANSLATE_H */
