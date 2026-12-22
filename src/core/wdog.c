/* wdog.c - breadcrumb record; see wdog.h (the watchdog decision is inline there). */
#include "rp2atu/wdog.h"

#include <stdio.h>
#include <string.h>

void ru_crumbs_init(ru_crumbs_t *c)
{
    memset((void *)c, 0, sizeof *c);
    c->magic = RU_CRUMBS_MAGIC;
    c->magic2 = ~RU_CRUMBS_MAGIC;
}

bool ru_crumbs_valid(const ru_crumbs_t *c)
{
    return c->magic == RU_CRUMBS_MAGIC && c->magic2 == ~RU_CRUMBS_MAGIC && c->c0_at < RU_C0_N && c->c1_at < RU_C1_N &&
           c->crash_kind < RU_CRASH_N && c->crash_core < 2u;
}

const char *ru_crumb_c0_name(uint8_t at)
{
    static const char *const n[RU_C0_N] = {"-",         "start",      "memory start", "C: open",  "B: open",
                                           "cdc wait",  "cpu (rt_step)", "keys",    "C: tick",  "msc service",
                                           "usb export", "B: tick",   "reset path", "flush C:", "flush B:",
                                           "F10 restart", "led",      "halt",       "console ring full",
                                           "stall test", "rtc"};
    return at < RU_C0_N ? n[at] : "?";
}

const char *ru_crumb_c1_name(uint8_t at)
{
    static const char *const n[RU_C1_N] = {"-",      "start", "tud_task",  "usb glue",    "console", "input",
                                           "screen", "idle",  "msc wait", "stall test"};
    return at < RU_C1_N ? n[at] : "?";
}

/* the crash part ("" without a crash) */
static void crash_text(const ru_crumbs_t *c, char *out, size_t size, ru_crumbs_text_fn text)
{
    out[0] = '\0';
    if (c->crash_kind == RU_CRASH_PANIC) {
        char fmt[52];
        fmt[0] = '\0';
        const char *t = text != NULL ? text(c->crash_a) : NULL;
        if (t != NULL) {
            size_t n = 0;
            fmt[n++] = '"';
            for (size_t i = 0; t[i] != '\0' && i < 48u && n < sizeof fmt - 2u; i++)
                fmt[n++] = t[i] >= 0x20 && t[i] < 0x7F ? t[i] : '.';
            fmt[n++] = '"';
            fmt[n++] = ' ';
            fmt[n] = '\0';
        }
        snprintf(out, size, "panic on core %u: %s(fmt 0x%08lX) arg 0x%08lX; ", (unsigned)c->crash_core, fmt,
                 (unsigned long)c->crash_a, (unsigned long)c->crash_b);
    } else if (c->crash_kind == RU_CRASH_HARDFAULT) {
        snprintf(out, size, "hardfault on core %u: pc 0x%08lX lr 0x%08lX (exception %u); ", (unsigned)c->crash_core,
                 (unsigned long)c->crash_a, (unsigned long)c->crash_b, (unsigned)c->crash_ipsr);
    }
}

size_t ru_crumbs_format(const ru_crumbs_t *c, char *buf, size_t size, ru_crumbs_text_fn text)
{
    if (size == 0u)
        return 0u;
    static const char *const xs[] = {"off",    "prepare", "reenum", "wait host", "exported",
                                     "confirm", "saving", "failed", "restart"};
    char crash[128];
    crash_text(c, crash, sizeof crash, text);
    const uint8_t s = c->usbx_state;
    int n = snprintf(buf, size,
                     "%slast core 0: %s, core 1: %s, USB: export %s%s%s%s, usb irqs %lu, core-0 loops %lu, "
                     "core-1 beats %lu, at %lu ms",
                     crash, ru_crumb_c0_name(c->c0_at), ru_crumb_c1_name(c->c1_at), s < 9u ? xs[s] : "?",
                     (c->usb_flags & RU_CRUMB_USB_OFFLINE) ? ", offline (re-enumeration)" : "",
                     (c->usb_flags & RU_CRUMB_USB_MOUNTED) ? ", mounted" : "",
                     (c->usb_flags & RU_CRUMB_USB_SUSPENDED) ? ", suspended" : "", (unsigned long)c->usb_irqs,
                     (unsigned long)c->c0_loops, (unsigned long)c->c1_beat, (unsigned long)(c->t_us / 1000u));
    if (n < 0) {
        buf[0] = '\0';
        return 0u;
    }
    return (size_t)n < size ? (size_t)n : size - 1u;
}
