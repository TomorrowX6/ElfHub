#include "switch_crash.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#ifdef __SWITCH__
#include <switch.h>

/* Override libnx's weak 1 KiB exception stack with a full 64 KiB stack so faults
 * inside deep C/FreeType/SDL call frames never double-fault into a hard console freeze. */
__attribute__((aligned(16))) u8 __nx_exception_stack[0x10000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

static atomic_int g_exception_in_progress;
static char g_crash_buf[512];
static char g_crash_tag[32] = "ElfHub";

void elfhub_switch_crash_set_tag(const char *tag)
{
    if (!tag || !*tag)
        return;
    size_t i = 0;
    while (tag[i] && i + 1 < sizeof(g_crash_tag)) {
        g_crash_tag[i] = tag[i];
        ++i;
    }
    g_crash_tag[i] = '\0';
}

static char *crash_append_str(char *p, char *end, const char *s)
{
    if (!s)
        return p;
    while (*s && p < end)
        *p++ = *s++;
    return p;
}

static char *crash_append_hex(char *p, char *end, u64 v)
{
    static const char hex[] = "0123456789abcdef";
    p = crash_append_str(p, end, "0x");
    for (int shift = 60; shift >= 0 && p < end; shift -= 4)
        *p++ = hex[(v >> shift) & 0xfu];
    return p;
}

void elfhub_switch_write_crash_log_direct(const char *data, size_t len)
{
    if (!data || !len)
        return;
    svcOutputDebugString(data, len);
    FsFileSystem *sdmc = fsdevGetDeviceFileSystem("sdmc");
    if (!sdmc)
        return;
    (void)fsFsCreateDirectory(sdmc, "/switch");
    (void)fsFsCreateDirectory(sdmc, "/switch/elfhub");
    static const char log_path[] = "/switch/elfhub/crash.log";
    (void)fsFsCreateFile(sdmc, log_path, 0, 0);
    FsFile file;
    if (R_SUCCEEDED(fsFsOpenFile(sdmc, log_path, FsOpenMode_Write | FsOpenMode_Append, &file))) {
        if (R_SUCCEEDED(fsFileSetSize(&file, 0)))
            (void)fsFileWrite(&file, 0, data, len, FsWriteOption_Flush);
        fsFileClose(&file);
    }
}

void __libnx_exception_handler(ThreadExceptionDump *ctx)
{
    if (atomic_exchange_explicit(&g_exception_in_progress, 1, memory_order_acq_rel) != 0)
        return;
    char *p = g_crash_buf;
    char *end = g_crash_buf + sizeof(g_crash_buf) - 1;
    p = crash_append_str(p, end, "ElfHub Switch Crash (");
    p = crash_append_str(p, end, g_crash_tag);
    p = crash_append_str(p, end, ")\nerror_desc=");
    p = crash_append_hex(p, end, ctx ? ctx->error_desc : 0);
    p = crash_append_str(p, end, "\npc=");
    p = crash_append_hex(p, end, ctx ? ctx->pc.x : 0);
    p = crash_append_str(p, end, "\nlr=");
    p = crash_append_hex(p, end, ctx ? ctx->lr.x : 0);
    p = crash_append_str(p, end, "\nsp=");
    p = crash_append_hex(p, end, ctx ? ctx->sp.x : 0);
    p = crash_append_str(p, end, "\nfar=");
    p = crash_append_hex(p, end, ctx ? ctx->far.x : 0);
    p = crash_append_str(p, end, "\n");
    *p = '\0';
    elfhub_switch_write_crash_log_direct(g_crash_buf, (size_t)(p - g_crash_buf));
}

bool elfhub_switch_is_full_application(void)
{
    AppletType type = appletGetAppletType();
    return type == AppletType_Application || type == AppletType_SystemApplication;
}

void elfhub_switch_show_fatal_error(const char *title, const char *detail)
{
    const char *safe_title = (title && *title) ? title : "ElfHub Error";
    const char *safe_detail = (detail && *detail) ? detail : safe_title;

    /* ErrorType_Application crashes or hangs when invoked in Applet mode (Album). */
    if (elfhub_switch_is_full_application()) {
        ErrorApplicationConfig err = {0};
        if (R_SUCCEEDED(errorApplicationCreate(&err, safe_title, safe_detail)) &&
            R_SUCCEEDED(errorApplicationShow(&err)))
            return;
    }

    PrintConsole *console = consoleInit(NULL);
    if (!console || !console->consoleInitialised)
        return;

    /* libnx built-in bitmap console only supports ASCII/CP437. */
    puts("ElfHub");
    puts("----------------------------------------");
    puts(safe_title);
    if (detail && *detail)
        puts(detail);
    puts("\nPress A, B, +, or - to continue.");
    consoleUpdate(console);

    PadState pad;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    padUpdate(&pad);
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) &
            (HidNpadButton_A | HidNpadButton_B | HidNpadButton_Plus | HidNpadButton_Minus))
            break;
        consoleUpdate(console);
        svcSleepThread(16000000);
    }
    consoleExit(console);
}

#else

static char g_crash_tag[32] = "ElfHub";

void elfhub_switch_crash_set_tag(const char *tag)
{
    if (!tag || !*tag)
        return;
    snprintf(g_crash_tag, sizeof(g_crash_tag), "%s", tag);
}

void elfhub_switch_write_crash_log_direct(const char *data, size_t len)
{
    if (!data || !len)
        return;
    fprintf(stderr, "[%s crash] %.*s\n", g_crash_tag, (int)len, data);
}

bool elfhub_switch_is_full_application(void)
{
    return true;
}

void elfhub_switch_show_fatal_error(const char *title, const char *detail)
{
    fprintf(stderr, "[%s FATAL] %s: %s\n", g_crash_tag,
            title ? title : "Error", detail ? detail : "");
}

#endif
