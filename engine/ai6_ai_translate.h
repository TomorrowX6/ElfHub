#ifndef AI6_AI_TRANSLATE_H
#define AI6_AI_TRANSLATE_H

#include "ai6_encoding.h"
#include "ai6_vm.h"
#include <stddef.h>
#include <stdint.h>

#define AI6_AI_CAPTURE_RING_CAP  64
#define AI6_AI_CAPTURE_ENTRY_MAX 4096
#define AI6_AI_PREFETCH_MAX      32
#define AI6_AI_PREFETCH_ITEM_MAX 1500

typedef int (*ai6_ai_abort_fn)(void *userdata);
typedef const char *(*ai6_ai_text_map_fn)(void *userdata, const char *raw, uint32_t text_off, Ai6Encoding *out_enc);

int  ai6_ai_capture_is_enabled(void);
int  ai6_ai_inject_is_enabled(void);

void ai6_ai_set_capture_enabled(int enabled);
void ai6_ai_set_inject_enabled(int enabled);

void ai6_ai_set_app_paused(int paused);
void ai6_ai_set_quit_requested(int quit);
int  ai6_ai_is_app_paused(void);
int  ai6_ai_is_quit_requested(void);

/* Push a UTF-8 utterance into the capture ring buffer (kind: 'F' or 'L'). */
void ai6_ai_capture_push(char kind, const char *utf8);

/* Encode ring buffer entries with seq > after_seq into "<latestSeq>\n<kind>\t<utf8>[\x1E...]".
 * Caller must free(*out_buf). Returns 1 if payload produced, 0 if nothing new. */
int  ai6_ai_capture_poll_payload(int64_t after_seq, uint8_t **out_buf, size_t *out_len);
void ai6_ai_capture_reset(void);

/* Batch prefetch (blocking=0 for async lookahead, blocking=1 for choice menus). */
void ai6_ai_prefetch_batch(const char *const *utf8_items, size_t count, int blocking);

/* Deduplicate identical lookahead windows (same module + start_ip within 3000ms).
 * Returns 1 if prefetch should proceed, 0 if suppressed by dedup. */
int  ai6_ai_prefetch_should_run(const void *module_key, size_t start_ip, uint32_t now_ms);
void ai6_ai_prefetch_reset_dedup(void);

/* Translate a UTF-8 string via JNI (Android) or test hook (host).
 * Returns 1 on non-empty translation written to out_buf, 0 otherwise. */
int  ai6_ai_translate_utf8(const char *utf8, int cache_only,
                           ai6_ai_abort_fn abort_fn, void *abort_ud,
                           char *out_buf, size_t out_cap, int *out_waited_ms);

/* Parse optional 【...】, 〈...〉, or ［...］ speaker prefix.
 * Returns 1 if a bracketed speaker prefix was found, 0 otherwise. */
int  ai6_ai_parse_speaker_prefix(const char *txt, size_t tlen, Ai6Encoding enc,
                                 char *speaker_out, size_t speaker_cap,
                                 int *out_has_trailing);

/* Scan forward from start_ip in an AI6WIN module and extract up to max_items upcoming
 * dialogue utterances as heap-allocated UTF-8 strings (joining standalone speaker + next line).
 * Returns number of strings stored in out_items; caller must free() each out_items[i]. */
size_t ai6_ai_scan_upcoming_texts(const Ai6Module *m, size_t start_ip,
                                  Ai6Encoding default_enc,
                                  ai6_ai_text_map_fn map_fn, void *map_ud,
                                  char **out_items, size_t max_items);

#ifndef __ANDROID__
typedef int  (*ai6_ai_test_translate_fn)(const char *utf8, int cache_only,
                                         char *out_buf, size_t out_cap,
                                         int *waited_ms, void *ud);
typedef void (*ai6_ai_test_prefetch_fn)(const char *payload_utf8, size_t payload_len,
                                        int blocking, void *ud);
void ai6_ai_set_test_hooks(ai6_ai_test_translate_fn tr_fn,
                           ai6_ai_test_prefetch_fn pf_fn, void *ud);
#endif

#endif /* AI6_AI_TRANSLATE_H */
