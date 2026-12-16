#ifndef ELFHUB_SWITCH_CRASH_H
#define ELFHUB_SWITCH_CRASH_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Set a short ASCII component label included in crash.log (e.g., "ElfHub", "ai5win", "ai6win"). */
void elfhub_switch_crash_set_tag(const char *tag);

/* Write a diagnostic string directly to sdmc:/switch/elfhub/crash.log without stdio/malloc. */
void elfhub_switch_write_crash_log_direct(const char *data, size_t len);

/* True only when launched via Title Takeover (Full Application / SystemApplication mode). */
bool elfhub_switch_is_full_application(void);

/* Applet-mode safe fatal error display: uses errorApplicationShow ONLY in full application mode,
 * and falls back to libnx ASCII consoleInit(NULL) accepting A/B/+/- in Applet mode. */
void elfhub_switch_show_fatal_error(const char *title, const char *detail);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_SWITCH_CRASH_H */
