/* board_wdog.h - hardware watchdog + breadcrumbs of rp2atu / rp2atu_test (U5 task 6; rule
 * and record: rp2atu/wdog.h).
 *
 * - board_wdog_boot() (core 0, first thing in main): if the last reset was a watchdog time-out
 *   (watchdog_enable_caused_reboot) and the record in .uninitialized_data is valid, it is kept for board_wdog_last();
 *   then the record starts fresh.
 * - board_wdog_start() (core 0, after core 1 runs): the watchdog with BOARD_WDOG_TIMEOUT_MS (paused while a debugger
 *   halts the chip). From then on core 0 must reach rp2atu_wd_poll() at least every few seconds: the main loop, the
 *   store clocks (hdd_nor / hdd_cache call clock_us32 inside every long flush / erase-all / recovery, which polls) and
 *   the program-flash port (after every operation). rp2atu_wd_poll feeds only while core 1's heartbeat moved within
 *   BOARD_WDOG_CORE1_LIMIT_US (ru_wd_check).
 * - Core 1 calls board_wdog_beat() every loop pass and in every MSC wait; board_wdog_usb_irq_count_install() (core 1,
 *   after tusb_init) counts USB interrupts into the record.
 * - Crashes: panic() is wrapped (-Wl,--wrap=panic) and isr_hardfault is overridden for both cores - the
 *   record gets the core, the format string address + first argument (panic) or the stacked PC/LR (HardFault), and the
 *   chip is reset at once through the watchdog (scratch[4] as watchdog_enable, so the record is kept); the start prints
 *   "panic on core N: "<format>" ..." / "hardfault on core N: pc ...". Nothing is printed at the crash itself.
 * - Core-1 stack: board_wdog_core1_stack_fill() before the launch, board_wdog_core1_stack_max() later.
 * - BOOTSEL: rom_reset_usb_boot_extra (picotool -f, 1200 baud) is wrapped (-Wl,--wrap) to disable the watchdog first,
 *   so a watchdog left running can never reset the chip out of BOOTSEL.
 * Total worst case: core 0 stuck -> reset after BOARD_WDOG_TIMEOUT_MS; core 1 stuck -> after LIMIT + TIMEOUT. */
#ifndef RP2ATU_PORT_BOARD_WDOG_H
#define RP2ATU_PORT_BOARD_WDOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rp2atu/wdog.h"

#define BOARD_WDOG_TIMEOUT_MS 8000u          /* RP2040 maximum is about 8.3 s */
#define BOARD_WDOG_CORE1_LIMIT_US 3000000u   /* core 1 without a heartbeat this long: stop feeding */

extern ru_crumbs_t rp2atu_crumbs;

#define RP2ATU_C0_AT(p) (rp2atu_crumbs.c0_at = (uint8_t)(p))
#define RP2ATU_C1_AT(p) (rp2atu_crumbs.c1_at = (uint8_t)(p))

void board_wdog_boot(void);
/* the record of the watchdog reset before this start: true + the line (ru_crumbs_format) */
bool board_wdog_last(char *buf, size_t size);
/* the same record (NULL: none) */
const ru_crumbs_t *board_wdog_last_rec(void);
void board_wdog_start(void);
/* core 0 feed point (cheap; no-op before board_wdog_start) */
void rp2atu_wd_poll(void);
/* core 0 after a successful flash_safe_execute: core 1 answered the lock-out (alive), then a feed point */
void rp2atu_wd_core1_alive(void);
/* core 1 heartbeat */
static inline void board_wdog_beat(void)
{
    rp2atu_crumbs.c1_beat = rp2atu_crumbs.c1_beat + 1u;
}
/* intentional reboot through the watchdog after delay_ms: stops the feeding first (use instead of watchdog_reboot) */
void board_wdog_reboot(uint32_t delay_ms);
void board_wdog_usb_irq_count_install(void);
/* core 0 before multicore_launch_core1: fill core 1's stack (SCRATCH_X) with a pattern; then its high-water mark */
void board_wdog_core1_stack_fill(void);
uint32_t board_wdog_core1_stack_max(void);
uint32_t board_wdog_core1_stack_size(void);

#endif
