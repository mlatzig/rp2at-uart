/* wdog.h - the watchdog decision and the breadcrumb record of rp2at-uart (U5 task 6). Pure
 * core C, no SDK, host-tested (test/unit/test_wdog.c); the board part is src/hw/board_wdog.c
 * (include/rp2atu/port/board_wdog.h).
 *
 * Watchdog rule: core 0 feeds the hardware watchdog only while BOTH cores make progress - core 0 by reaching a feed
 * point at all (main loop, long legitimate loops through the store clocks / the flash port), core 1 by its heartbeat
 * counter (every pass of its loop and every wait inside an MSC callback). ru_wd_check(beat, now): true = feed now;
 * false once the beat has not changed for limit_us (a stuck core 1: a crash, a dead lock-out, an endless loop) - the watchdog
 * then resets the chip after its own timeout. ru_wd_check / ru_wd_alive are inline: the board calls them from RAM code.
 *
 * Breadcrumbs: a small record in RAM that survives a reset by the watchdog (board: .uninitialized_data). Both cores
 * write "where am I" codes (one byte each, plain stores - one writer per field), core 0 the export state, core 1 the
 * USB flags and both their counters. A crash (SDK panic, HardFault on either core) fills the crash fields and
 * resets the chip at once through the watchdog. After such a reset the start reads the record (ru_crumbs_valid) and
 * prints ru_crumbs_format. */
#ifndef RP2ATU_WDOG_H
#define RP2ATU_WDOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t last_beat;
    uint32_t last_progress_us; /* when the beat last changed (or ru_wd_alive) */
    uint32_t limit_us;
} ru_wd_t;

static inline void ru_wd_init(ru_wd_t *w, uint32_t limit_us, uint32_t beat, uint32_t now_us)
{
    w->last_beat = beat;
    w->last_progress_us = now_us;
    w->limit_us = limit_us;
}

/* true = both cores progress (feed the watchdog); 32-bit microsecond clock, wraps handled */
static inline bool ru_wd_check(ru_wd_t *w, uint32_t beat, uint32_t now_us)
{
    if (beat != w->last_beat) {
        w->last_beat = beat;
        w->last_progress_us = now_us;
        return true;
    }
    return (uint32_t)(now_us - w->last_progress_us) < w->limit_us;
}

/* other proof that core 1 lives (board: it just answered a flash_safe_execute lock-out - its interrupts run; a long
 * row of B: erases keeps it parked most of the time, so its loop - and the beat - barely moves meanwhile) */
static inline void ru_wd_alive(ru_wd_t *w, uint32_t now_us)
{
    w->last_progress_us = now_us;
}

#define RU_CRUMBS_MAGIC 0x52574443u /* "RWDC" */

/* core-0 places */
#define RU_C0_START 1u
#define RU_C0_QSPI 2u
#define RU_C0_HDD_OPEN 3u
#define RU_C0_B_OPEN 4u
#define RU_C0_CON_WAIT 5u
#define RU_C0_RT 6u
#define RU_C0_KEYS 7u
#define RU_C0_C_TICK 8u
#define RU_C0_MSC 9u
#define RU_C0_USBX 10u
#define RU_C0_B_TICK 11u
#define RU_C0_RESET 12u
#define RU_C0_FLUSH_C 13u
#define RU_C0_FLUSH_B 14u
#define RU_C0_F10 15u
#define RU_C0_LED 16u
#define RU_C0_HALT 17u
#define RU_C0_CON_FULL 18u
#define RU_C0_STALL_TEST 19u
#define RU_C0_RTC 20u /* U6a: DS3231 on I2C1 (rtclock_poll, the POST window's re-read, the CDC "rtc") */
#define RU_C0_N 21u

/* core-1 places */
#define RU_C1_START 1u
#define RU_C1_TUD 2u
#define RU_C1_GLUE 3u
#define RU_C1_CON 4u
#define RU_C1_INPUT 5u
#define RU_C1_SCREEN 6u
#define RU_C1_IDLE 7u
#define RU_C1_MSC_WAIT 8u
#define RU_C1_STALL_TEST 9u
#define RU_C1_N 10u

/* core-1 USB flags */
#define RU_CRUMB_USB_OFFLINE 0x01u   /* inside the re-enumeration pause (pull-up off) */
#define RU_CRUMB_USB_MOUNTED 0x02u
#define RU_CRUMB_USB_SUSPENDED 0x04u

/* crash kinds */
#define RU_CRASH_NONE 0u
#define RU_CRASH_PANIC 1u      /* crash_a = format string address, crash_b = first argument */
#define RU_CRASH_HARDFAULT 2u  /* crash_a = stacked PC, crash_b = stacked LR */
#define RU_CRASH_N 3u

typedef struct {
    uint32_t magic;
    volatile uint32_t t_us;      /* core 0: clock at its last feed point */
    volatile uint32_t c0_loops;  /* core 0: main-loop rounds */
    volatile uint32_t c1_beat;   /* core 1: heartbeat */
    volatile uint32_t usb_irqs;  /* core 1: USB interrupts */
    volatile uint8_t c0_at, c1_at; /* RU_C0_* / RU_C1_* */
    volatile uint8_t usbx_state; /* core 0: usb_export state (RU_USBX_*) */
    volatile uint8_t usb_flags;  /* core 1: RU_CRUMB_USB_* */
    volatile uint8_t crash_kind; /* RU_CRASH_* (the first crash wins) */
    volatile uint8_t crash_core; /* 0 / 1 */
    volatile uint8_t crash_ipsr; /* HardFault: the interrupted exception number (0 = thread mode) */
    volatile uint8_t pad;
    volatile uint32_t crash_a, crash_b;
    uint32_t magic2;             /* ~magic */
} ru_crumbs_t;

/* a fresh record (all zero, magic set) */
void ru_crumbs_init(ru_crumbs_t *c);
/* the record survived (both magics, codes in range) */
bool ru_crumbs_valid(const ru_crumbs_t *c);
const char *ru_crumb_c0_name(uint8_t at);
const char *ru_crumb_c1_name(uint8_t at);
/* Text of a panic's format string for the record, or NULL (board: only an address inside its own flash image;
 * host tests: anything). The formatter copies at most 48 printable characters. */
typedef const char *(*ru_crumbs_text_fn)(uint32_t addr);
/* "[panic on core N: "<fmt>" (0x...) arg 0x... | hardfault on core N: pc 0x... lr 0x... (exception N); ]last core 0:
 * <place>, core 1: <place>, USB: export <state>, flags <...>, usb irqs N, core-0 loops N, core-1 beats N, at N ms" into
 * buf (always terminated); text may be NULL; returns the length */
size_t ru_crumbs_format(const ru_crumbs_t *c, char *buf, size_t size, ru_crumbs_text_fn text);

#endif
