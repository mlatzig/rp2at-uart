/* main_rp2atu.c - the rp2at-uart machine firmware (U1): the AT machine
 * of H1 (80286, 640 KB + 6 MB extended, CGA text card, own BIOS) on the author's RP2040-Zero board. Core 0 runs the
 * machine; core 1 (term_core1.c) runs the terminal over UART0 (CH340C -> PuTTY, 921 600 baud) and the USB CDC console.
 *
 * Targets (same source): "rp2atu" (RP2ATU_TEST_MODE 0, interactive; embedded floppy = the 720 KB boot floppy with
 * FreeDOS and GW-BASIC, U2b) and "rp2atu_test" (RP2ATU_TEST_MODE 1: the embedded test floppy's AUTOEXEC runs CPUBENCH
 * and PCTEST and ends with "[exit N]" on port E9h). Both show the screen in PuTTY.
 *
 * Start (core 0): watchdog off -> LED yellow -> system clock RP2ATU_SYS_KHZ (board_clock_set, default 252 MHz / 1.15 V;
 * only here, a later change would reset the PSRAM) -> launch core 1 (stdio/USB CDC, UART0 terminal; the first frame
 * shows the BIOS screen) -> banner -> PSRAM: QPI path with the clock plan's timing (2-bit side-set layout as the bench) + start-up memory test
 * (rp2atu/psram/psram_test.h: 256 KB patterns + address walk) at the QSPI level of the build option RP2ATU_QSPI_SPEED
 * (U2, rp2atu/qspi_level.h: auto = normal, after a failed test once more at safe - passing there = "fallback", LED
 * orange code 3; normal / safe = that level only); no level left: LED red code 1, "[exit 98]" in the test build,
 * halt -> NOR at the same level (U3 task 2, rp2atu/nor_policy.h: ID, SR2, SFDP, policy; QE written once for Winbond/
 * GigaDevice if missing, never in the test build; read check SFDP + head-sector comparison; a failed check at auto/
 * normal restarts PSRAM + NOR at safe; no / unsupported NOR is no error, C: stays off) -> board info (rp2atu/board_info.h:
 * level, fallback, SCKs, NOR) -> cache 64 KB / 32-byte lines / 2-way over the PSRAM backend (psram_backend.c, one QPI transaction per line)
 * -> machine_init_bus (identity mapping: guest 0-9FFFFh and 100000h-6FFFFFh = PSRAM address; A0000h-FFFFFh never reach
 * the bus - card window, ROM, open bus are the machine's) -> CGA card (VRAM in SRAM) -> A: = the floppy in flash
 * (blockdev_mem, write-protected: writes answer 03h) -> BIOS -> rt (devices follow the wall clock, CPU free) ->
 * (test build: wait for the CDC terminal, term_core1.h con_ready) -> main loop: rt_step, keys from core 1 into the
 * machine, Ctrl+] b reset request, the BIOS's beep end (bios_poll), LED tick.
 *
 * Settings and BIOS platform (U2 task 3): the interactive build reads the settings block from the last flash sector
 * (settings_flash.h; start line "RP2ATU: settings: ok|empty|..."), the test build always uses the defaults and never
 * touches the sector. The BIOS gets them (boot order; Hard Disk C: and Speaker LED shown/applied here) plus its platform: the POST window with "Press DEL or F2
 * for Setup" (interactive only: 2 s; the test build has none), the setup page's F10 -> settings_flash_save (inside
 * the CPU callback on core 0; core 1 parked by flash_safe_execute, up to ~0.5 s) -> watchdog reboot after
 * RESTART_DELAY_MS (the page's "Settings saved - restarting" reaches the terminal first); a failed save leaves the page
 * open with "Saving failed". The box "System Configuration" shows rp2atu_board_info (QSPI level, PSRAM clock, NOR) and
 * "A: ... (flash)". The setting "Speaker LED" is applied here (ru_spkled_init) at the start.
 *
 * Console: core 0 never calls stdio after core 1 is launched (stdio and the USB interrupt belong to core 1). All console
 * text - the start lines, port E9h bytes, the statistics - goes through one SPSC ring (term_core1.h `con`) to core 1,
 * which writes it to the CDC. Start lines and the test build block while the ring is full (no test output is lost);
 * port E9h in the interactive build drops a byte when the ring is full (rp2atu_con_drops). Accepted exception: an SDK
 * panic / hard_assert on core 0 would still printf from the wrong core (fatal anyway).
 * Test build: "[exit N]" (parser as the host runner) is held back from the console; the main loop then prints the
 * statistics line "RP2ATU: exit N, ..." and only then "[exit N]" (a reader may stop at the first "[exit N]"), and the
 * board idles with USB alive.
 *
 * Hard disk C: (U3 task 5; wiring as the host runner rp2atu_host.c):
 * the interactive build always, the test build only with the build option RP2ATU_TEST_HDD (otherwise it never opens
 * the store, never writes the NOR, the box says "Off"). With a supported NOR (board info): QPI again if the start
 * verified it (nor_qpi_ok; a failed entry brings the chip back to its base mode by recovery + init, or C: stays off),
 * the NOR port (nordrv/nor_port.h) over the start's driver, hdd_nor_open (recovery of an open journal record - before
 * the machine runs), the cache hdd_cache with its 256 lines in the PSRAM (psram_backend.h ru_psram_hdd_store,
 * 700000h-7FFFFFh) and microsecond clocks for the time-outs and the step/wait maxima; C: is attached as drive 80h when
 * bios_hdd_attachable(state). BIOS platform hooks: state, sync request (every cold POST: Ctrl+Alt+Del, guest resets -
 * not blocking), setup "Erase C:" begin/progress. Main loop: hdd_cache_tick once per round (one NOR operation at
 * most); the LED source "unsaved" (ru_led_dirty_add, blue above the speaker's white) follows hdd_cache_unsynced.
 * Restart paths flush C: with the machine stopped, "Saving C: ..." in the last screen row (core 1 keeps showing
 * the card while core 0 blocks): Ctrl+] b (flush, re-evaluate the attachment, machine reset; Ctrl+] s and the CDC
 * console's reset/setup the same - s/setup add bios_request_setup, the POST opens the setup page) and the setup
 * page's F10
 * (plat_restart only requests; the main loop flushes, waits for an erase in flight, then the watchdog reboot after
 * RESTART_DELAY_MS; no C: work after that). The interactive build prints "RP2ATU: C: ..." with the counters after every
 * completed sync pass and every Ctrl+] b; the test build adds them to its statistics.
 * Drive B: (U5 task 6; same build condition as C:): bdrive on the program flash
 * region 13F000h-1FEFFFh (bflash.h: XIP reads, programs/erases through flash_safe_execute with core 1 parked; the port
 * and bdrive_open both refuse the region if the image reaches into it), its cache's 64 lines in the PSRAM hole
 * A0000h-DFFFFh; a first start (empty or foreign region) prepares it before the machine runs (erase-all + empty 720 KB
 * disk, blocking, about 6-7 s once per board, "Preparing drive B: (first start) ..." in the last screen row). Attached
 * as drive 1 when READY; hooks bdrive_state / bdrive_sync_request; main loop: one hdd_cache_tick of B: per round (at most
 * one 4 KB erase, core 1 parked up to its duration); second LED "unsaved" source; every restart path flushes B: after
 * C: ("Saving B: ..."); console "RP2ATU: B: ..." lines as for C:.
 * USB hand-over (U5 task 6, interactive build only): the LUN usb_msc_glue_msc (TinyUSB callbacks on core
 * 1, usb_msc_glue.c), the state machine usb_export with the setup hooks usb_export_available/begin/status/key; B: is
 * served from a PSRAM copy in guest memory from 100000h (usb_mem_*: PSRAM directly; release_guest = flush + invalidate
 * the guest-memory cache_t); main loop: ru_msc_service every round (also outside a hand-over), ru_usbx_tick, B:'s tick
 * skipped while ru_usbx_b_frozen, one console line per state change; the setup page's restart at the end of a hand-over
 * runs the Ctrl+] b path (flush C:/B:, "hand-over ended" line, ru_usbx_end, machine reset - no watchdog, USB stays);
 * Ctrl+] b itself is refused while a hand-over runs (console line, rp2atu_usb_resets_refused).
 * Battery clock (U6a): an optional DS3231 module on I2C1 (GP10
 * SDA / GP11 SCL, rtc_i2c, 100 kHz, pad pull-ups on). Right before the machine's power-on rtclock_start probes and reads
 * it ("RP2ATU: RTC ..." on the console): a valid time sets the CMOS clock, a chip that answers gets the machine's clock
 * hook (also with an invalid time, so DOS can set it); without an answer: "RTC none", CMOS from 1990-01-01, and no I2C
 * access ever after. Every POST (machine POST window hook, open == true; both builds) re-reads the chip into the CMOS
 * clock and the BIOS day tick count (rtclock_post_window, ~2-3 ms of I2C inside the port callback, then rt catches up).
 * Sets made by DOS (TIME/DATE -> INT 1Ah -> CMOS) are snapshots (clock hook, never I2C there) the main loop writes to the
 * chip (rtclock_poll, ~2 ms; a chip time less than 2 s from the snapshot is kept); every restart path (Ctrl+] b/s, CDC
 * reset/setup, the end of a USB hand-over, setup F10) writes a pending set first. The test build only reads
 * (rtclock_set_read_only: snapshots counted as suppressed) unless the build option RP2ATU_TEST_RTC_WRITE is on. The box
 * row "RTC" (bios_platform_t.rtc_state) shows DS3231 / DS3231 invalid (+ note) / None. CDC "rtc" (interactive): core 1
 * sets rtc_req, the main loop writes a pending set, reads the chip and answers "RP2ATU: rtc <state>" plus the counters.
 * The counters line "RP2ATU: rtc ... notices, ..." also comes before "[exit N]" (test build) and with every Ctrl+] b.
 * I2C only on core 0 in thread mode (start, main loop, the POST window hook) - never on core 1 or in an ISR.
 * Core-0 stack: filled with a pattern at the start (SCRATCH_Y, 4 KB); the high-water mark goes into the statistics
 * (rp2atu_stack_max, SWD).
 *
 * Bus contract (qspi_bus.h): every PSRAM and NOR transfer runs on core 0 in thread mode - the cache backend and the C:
 * store are only called from the CPU (rt_step: INT 13h, setup hooks), the main loop and the start-up. */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rp2atu/port/board_clock.h"
#include "build_id.h"
#include "rp2atu/version.h"
#include "rp2atu/port/bflash.h"
#include "rp2atu/port/board_wdog.h"
#include "hardware/gpio.h"
#include "hardware/structs/timer.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "pico/stdlib.h"
#include "rp2atu/port/nor_spi.h"
#include "rp2atu/port/psram_backend.h"
#include "rp2atu/port/psram_port.h"
#include "rp2atu/bios.h"
#include "rp2atu/bios_rom.h"
#include "rp2atu/bdrive.h"
#include "rp2atu/blockdev_mem.h"
#include "rp2atu/board_info.h"
#include "rp2atu/cache.h"
#include "rp2atu/cga_card.h"
#include "rp2atu/flash_layout.h"
#include "rp2atu/hdd_cache.h"
#include "rp2atu/hdd_nor.h"
#include "rp2atu/led.h"
#include "rp2atu/machine.h"
#include "rp2atu/nor_policy.h"
#include "rp2atu/nordrv/nor_dev.h"
#include "rp2atu/nordrv/nor_port.h"
#include "rp2atu/psram/clock_plan.h"
#include "rp2atu/psram/psram_cmd.h"
#include "rp2atu/psram/psram_test.h"
#include "rp2atu/qspi_level.h"
#include "rp2atu/rt.h"
#include "rp2atu/rtclock.h"
#include "rp2atu/port/rtc_i2c.h"
#include "rp2atu/pit.h"
#include "rp2atu/settings.h"
#include "rp2atu/speaker_led.h"
#include "rp2atu/port/settings_flash.h"
#include "rp2atu/spsc.h"
#include "rp2atu/port/term_core1.h"
#include "rp2atu/port/uart_term.h"
#include "rp2atu/port/usb_msc_glue.h"
#include "rp2atu/usb_export.h"
#include "rp2atu/usb_msc.h"
#if RP2ATU_PCPROF
#include "rp2atu/port/pcprof.h"
#endif
#include "rp2atu/port/ws2812.h"

#ifndef RP2ATU_TEST_MODE
#define RP2ATU_TEST_MODE 0
#endif
#ifndef RP2ATU_SYS_KHZ
#define RP2ATU_SYS_KHZ 252000
#endif
/* build option RP2ATU_QSPI_SPEED (CMakeLists.txt): 0 auto, 1 normal, 2 safe = ru_qspi_speed_t */
#ifndef RP2ATU_QSPI_SPEED_ID
#define RP2ATU_QSPI_SPEED_ID 0
#endif
#define QSPI_SPEED ((ru_qspi_speed_t)RP2ATU_QSPI_SPEED_ID)
/* probe build option RP2ATU_QSPI_FAIL_NORMAL: the self-test at the normal level reports a failure (auto fallback test) */
#ifndef RP2ATU_QSPI_FAIL_NORMAL
#define RP2ATU_QSPI_FAIL_NORMAL 0
#endif

/* probe build option RP2ATU_NOR_PROBE (CMakeLists.txt): falsify the NOR start-up result (test builds only; the default
 * is no falsification) - 1 absent (ID 00 00 00), 2 unsupported (ID EF 40 19), 3 readfail (the read check fails at every
 * level), 4 readfail_normal (it fails at the normal level only: tests "both chips to safe") */
#ifndef RP2ATU_NOR_PROBE_ID
#define RP2ATU_NOR_PROBE_ID 0
#endif
#define NOR_PROBE_ABSENT 1
#define NOR_PROBE_UNSUPPORTED 2
#define NOR_PROBE_READFAIL 3
#define NOR_PROBE_READFAIL_NORMAL 4

/* build option RP2ATU_TEST_HDD (CMakeLists.txt, rp2atu_test only): the test build attaches C: and B: like the
 * interactive one. Without it the test build never opens either store, never writes the NOR or the B: flash area. */
#ifndef RP2ATU_TEST_HDD
#define RP2ATU_TEST_HDD 0
#endif
#define HDD_BUILD (RP2ATU_TEST_MODE == 0 || RP2ATU_TEST_HDD)

/* build option RP2ATU_TEST_RTC_WRITE (CMakeLists.txt, rp2atu_test only): the test build writes the DS3231
 * like the interactive one. Without it the test build only reads the chip (snapshots dropped, counted as suppressed). */
#ifndef RP2ATU_TEST_RTC_WRITE
#define RP2ATU_TEST_RTC_WRITE 0
#endif
#define RTC_READ_ONLY (RP2ATU_TEST_MODE != 0 && !RP2ATU_TEST_RTC_WRITE)
/* a DS3231 call that took longer than this is reported to rt as a block (rt_after_block) */
#define RTC_BLOCK_US 1000u

/* Longest CPU slice per main-loop step (rt_step's max_cycles). */
#define RT_SLICE 4000u
/* Guest memory cache: 64 KB, 32-byte lines, 2-way */
#define CACHE_LINE 32u
#define CACHE_SIZE (64u * 1024u)
#define CACHE_LINES (CACHE_SIZE / CACHE_LINE)
/* main-loop iterations between two LED ticks (also times the drive/speaker minimum visible times, ~30/50 ms) */
#define LED_TICK_EVERY 8u
/* setup page F10: time between the save and the watchdog reboot (the status line reaches the terminal) */
#define RESTART_DELAY_MS 500u
/* "[exit N]" of the test build: PSRAM self-test failed / other init failure */
#define EXIT_PSRAM 98
#define EXIT_INIT 99
/* core-0 stack (SCRATCH_Y, PICO_STACK_SIZE): fill pattern for the high-water mark, margin below the SP at the fill */
#define STACK_PATTERN 0x5AC3A55Cu
#define STACK_FILL_MARGIN 64u
/* F10 restart: longest wait for a NOR erase in flight after the flush (4 KB erase max 400 ms, 64 KB max 2 s) */
#define RESTART_ERASE_WAIT_US 2500000u
/* a failed restart flush: how long "Saving C: failed" stays on the screen before the reset/reboot */
#define RESTART_FAIL_SHOW_MS 2000u
/* U5: B:'s empty disk gets this volume serial number, XORed with the build ID's date digits (YYMMDD) */
#define B_SERIAL_BASE 0x52320000u

/* SWD: time from the machine's reset to "[exit N]" (ms, 0 = not yet) and the exit code */
volatile uint32_t rp2atu_exit_ms;
volatile int32_t rp2atu_exit_code = -1;
/* diagnosis of a stalled run: console bytes core 1 handed to the CDC (term_core1.c) and core-0 main-loop iterations */
volatile uint32_t rp2atu_con_out_bytes;
volatile uint32_t rp2atu_core0_loops;
volatile uint32_t rp2atu_psram_selftest_ms;
/* port E9h bytes dropped because the console ring was full (interactive build only) */
volatile uint32_t rp2atu_con_drops;
/* Ctrl+] b resets */
volatile uint32_t rp2atu_resets;
/* What the start found (QSPI level, fallback, NOR ID; filled on core 0 before the machine starts, SWD-visible); the BIOS
 * shows it in the box "System Configuration" (bios_platform_t.board). */
ru_board_info_t rp2atu_board_info;
/* core-0 stack: bytes used at most so far (pattern scan, updated by every statistics output) and the stack's size */
volatile uint32_t rp2atu_stack_max, rp2atu_stack_size;
/* C: restart flushes (Ctrl+] b, F10) and the longest of them in ms */
volatile uint32_t rp2atu_hdd_flushes, rp2atu_hdd_flush_max_ms;
/* U5: B: restart flushes and the longest in ms; the first start's preparation (erase-all + empty disk) in ms (0: none);
 * USB hand-overs completed; Ctrl+] b refused during a hand-over */
volatile uint32_t rp2atu_b_flushes, rp2atu_b_flush_max_ms, rp2atu_b_prepare_ms;
volatile uint32_t rp2atu_usb_exports, rp2atu_usb_resets_refused;

static machine_t machine;
static settings_t settings; /* the BIOS settings (interactive: from the flash sector; test: defaults) */
static ru_spkled_t spkled; /* PC speaker -> white LED (core 0 only) */
static rtclock_t rtc;       /* U6a: the DS3231 on I2C1 (SWD: rtc.notices/writes/errors) */
static ru_cga_card_t card;
static bios_t bios;
static rt_t rt;
static cache_t cache;
static blockdev_mem_t floppy;
static uint8_t cache_data[CACHE_SIZE] __attribute__((aligned(4)));
static uint32_t cache_tags[CACHE_LINES];
static uint8_t cache_dirty[CACHE_LINES];
static uint8_t cache_lru[CACHE_LINES / 2u];

extern const uint8_t ru_floppy_image[];
extern const uint8_t ru_floppy_image_end[];

static ru_clock_plan_t plan;
static ru_pp_qpi_info_t qinfo;

/* NOR + C: (U3): the start's driver (nor_start), its port binding, the store and its cache */
static ru_nd_dev_t nor_nd;
static ru_nd_nor_t nor_port;
static hdd_nor_t hdd_store;
static hdd_cache_t hdd_cache;
static bool hdd_on;          /* store open + cache set up */
static bool hdd_led_dirty;   /* the LED's "unsaved" source is held (ru_led_dirty_add) */
static uint8_t restart_req;  /* setup F10: 1 requested (plat_restart), 2 flushed + watchdog armed */
static uint32_t hdd_passes_shown __attribute__((unused)); /* interactive: completed passes already looked at ... */
static uint32_t hdd_work_shown __attribute__((unused));   /* ... and their written lines + erases + job errors */

/* drive B: (U5 task 6): the program flash region (bflash.h) behind bdrive (store + cache, cache lines in the PSRAM
 * A0000h-DFFFFh) */
static bdrive_t bdrv;
static bool b_on;            /* bdrive_open ran (whatever it returned - the box shows the state, incl. overlap/failed) */
static bool b_led_dirty;     /* the LED's "unsaved" source for B: (cache or export buffer) is held */
static uint32_t b_passes_shown __attribute__((unused)), b_work_shown __attribute__((unused));

/* USB hand-over (U5 task 6; interactive build): the export state machine on the shared LUN usb_msc_glue_msc */
static ru_usbx_t usbx;
static bool usbx_on;
static volatile uint8_t usb_restart_req; /* the setup page's restart at the end of a hand-over: the Ctrl+] b path */
static uint8_t usb_last_state;           /* the export state last seen by the main loop (console lines, times) */
static uint64_t usb_t_begin, usb_t_conn, usb_t_saving, usb_t_saved;
static uint32_t usb_jobs0, usb_retries0, usb_timeouts0, usb_errors0, usb_reenums0;

/* ---- the link to core 1 (term_core1.h) ---- */

static uint8_t key_buf[TERM_CORE1_KEY_RING];
static uint8_t con_buf[TERM_CORE1_CON_RING];
static ru_spsc_t key_ring; /* core 1 -> core 0: scancodes */
static ru_spsc_t con_ring; /* core 0 -> core 1: console bytes */
static volatile uint8_t reset_req; /* TERM_CORE1_RESET / TERM_CORE1_RESET_SETUP (core 1), 0 = none */
static volatile uint8_t con_ready;
static volatile uint8_t stall_core0; /* RP2ATU_WD_TEST: Ctrl+] W (watchdog test) */
static volatile uint8_t rtc_req;     /* U6a: CDC "rtc" (core 1 sets, core 0 clears) */

/* one byte to the console; waits while the ring is full (core 1 drains it) */
static void con_put_blocking(uint8_t b)
{
    if (!ru_spsc_push(&con_ring, b)) {
        const uint8_t at = rp2atu_crumbs.c0_at;
        RP2ATU_C0_AT(RU_C0_CON_FULL);
        while (!ru_spsc_push(&con_ring, b))
            rp2atu_wd_poll(); /* fed while core 1 lives and drains; a dead core 1 ends in the watchdog reset */
        RP2ATU_C0_AT(at);
    }
    __sev(); /* wake core 1 (WFE idle) */
}

static void con_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void con_printf(const char *fmt, ...)
{
    char line[320];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((unsigned)n >= sizeof line)
        n = (int)sizeof line - 1;
    for (int i = 0; i < n; i++)
        con_put_blocking((uint8_t)line[i]);
}

static uint32_t now_ms(void)
{
    return to_ms_since_boot(get_absolute_time());
}

/* The LED's state machine takes over from the start-up yellow (dark = running; blink codes on failure). */
static void led_bind(void)
{
    static bool bound;
    if (!bound) {
        bound = true;
        ru_led_bind(ws2812_led_hook, NULL);
    }
}

/* The machine's speaker hook (inside the CPU's port callback, core 0): the tone state to the LED (white >= 50 ms). */
static void speaker_hook(void *ctx, machine_t *m)
{
    (void)ctx;
    const uint32_t t = now_ms();
    ru_spkled_update(&spkled, m->port61, pit_mode(&m->pit, 2u), pit_reload(&m->pit, 2u), t);
    ru_led_speaker(ru_spkled_lit(&spkled, t));
}

/* Halt with the LED's blink code (USB and the terminal stay alive on core 1). No sleep_ms: the alarm pool is core 1's. */
static void __attribute__((noreturn)) halt(void)
{
    led_bind();
    RP2ATU_C0_AT(RU_C0_HALT);
    for (;;) {
        rp2atu_wd_poll();
        ru_led_tick(now_ms());
        busy_wait_ms(10);
    }
}

/* Init failure: one line, "[exit 99]" in the test build, LED red code 4 (RU_LED_FATAL_INIT). */
static void __attribute__((noreturn)) fail(const char *what)
{
    con_printf("RP2ATU: %s failed\r\n", what);
#if RP2ATU_TEST_MODE
    con_printf("[exit %d]\r\n", EXIT_INIT);
#endif
    rp2atu_exit_code = EXIT_INIT;
    led_bind();
    ru_led_fatal(RU_LED_FATAL_INIT, now_ms());
    halt();
}

/* The machine's clock (rt): the timer's raw registers, in RAM (read at every guest port access); the high word read
 * again to catch a carry (as timer_time_us_64). */
static uint64_t __not_in_flash_func(now_us)(void *ctx)
{
    (void)ctx;
    uint32_t hi = timer_hw->timerawh;
    for (;;) {
        uint32_t lo = timer_hw->timerawl;
        uint32_t hi2 = timer_hw->timerawh;
        if (hi2 == hi)
            return ((uint64_t)hi << 32) | lo;
        hi = hi2;
    }
}

/* ---- port E9h ---- */

/* inside the CPU's port callback: the test build waits for room (blocks the guest, rt catches up - never drop test
 * output), the interactive build drops and counts */
static void out_byte(uint8_t b)
{
#if RP2ATU_TEST_MODE
    con_put_blocking(b);
#else
    if (ru_spsc_push(&con_ring, b))
        __sev();
    else
        rp2atu_con_drops++;
#endif
}

#if RP2ATU_TEST_MODE
/* "[exit N]" (N 0..255, as the host runner's parser): the bytes are held back while they can still be that text */
static char hold[12];
static unsigned hold_n;

/* whether h[0..n-1] can still become "[exit <1..3 digits>]" (without the closing bracket) */
static bool exit_prefix(const char *h, unsigned n)
{
    static const char pat[] = "[exit ";
    for (unsigned i = 0; i < n; i++) {
        if (i < 6u) {
            if (h[i] != pat[i])
                return false;
        } else if (i >= 9u || h[i] < '0' || h[i] > '9') {
            return false;
        }
    }
    return true;
}

static void hold_flush(void)
{
    for (unsigned i = 0; i < hold_n; i++)
        out_byte((uint8_t)hold[i]);
    hold_n = 0;
}
#endif

/* machine_set_debug_port: called inside the CPU's port callback */
static void debug_char(void *ctx, uint8_t ch)
{
    (void)ctx;
#if RP2ATU_TEST_MODE
    if (rp2atu_exit_code >= 0)
        return; /* after "[exit N]" nothing more */
    if (hold_n == 0u && ch != '[') {
        out_byte(ch);
        return;
    }
    if (ch == ']' && hold_n >= 7u && exit_prefix(hold, hold_n)) {
        int n = 0;
        for (unsigned i = 6; i < hold_n; i++)
            n = n * 10 + (hold[i] - '0');
        if (n <= 255) {
            hold_n = 0;
            rp2atu_exit_code = n;
            cpu_request_exit(&machine.cpu);
            return;
        }
    }
    if (hold_n < sizeof hold) {
        hold[hold_n++] = (char)ch;
        if (exit_prefix(hold, hold_n))
            return;
        hold_n--;
    }
    hold_flush(); /* not "[exit N]": the held text, then this byte (a '[' starts a new hold) */
    if (ch == '[')
        hold[hold_n++] = (char)ch;
    else
        out_byte(ch);
#else
    out_byte(ch);
#endif
}

/* ---- BIOS platform (U2 task 3) ---- */

/* the POST window with the setup hint: interactive build only */
static bool plat_post_wait(void *ctx)
{
    (void)ctx;
    return RP2ATU_TEST_MODE == 0;
}

/* setup page F10 (inside the CPU callback, core 0): the block into the last flash sector; the test build never writes */
static bool plat_save(void *ctx, const settings_t *s)
{
    (void)ctx;
#if RP2ATU_TEST_MODE
    (void)s;
    return false;
#else
    const settings_flash_result_t r = settings_flash_save(s);
    /* only a failure is printed: the console bytes go to the USB CDC only (term_core1.h con), never into the VT stream
     * on UART0, so the setup page in the terminal is not disturbed; the page shows the failure itself. con_printf
     * holds a 320 B line buffer on the core-0 stack, here inside the flash-save path (documented, no change). */
    if (r != SETTINGS_FLASH_OK)
        con_printf("\r\nRP2ATU: settings save: %s\r\n", settings_flash_result_name(r));
    return r == SETTINGS_FLASH_OK;
#endif
}

/* setup page restart (inside the CPU callback): only a request - the main loop flushes C: (machine stopped
 * between rt steps; the page holds the live CF meanwhile), then arms the watchdog reboot after RESTART_DELAY_MS
 * (main's watchdog_disable clears it again) */
static void plat_restart(void *ctx)
{
    (void)ctx;
    if (usbx_on && ru_usbx_active(&usbx)) {
        usb_restart_req = 1u; /* U5: the end of a hand-over - the Ctrl+] b path (no watchdog: USB/CDC stay up) */
        return;
    }
    if (restart_req == 0u)
        restart_req = 1u;
}

/* ---- hard disk C: (U3 task 5; the host runner's wiring, test/host/rp2atu_host.c) ---- */

/* microsecond clock of the store and the cache (time-outs, step/wait maxima): the timer's low word, in RAM */
static uint32_t __not_in_flash_func(clock_us32)(void *ctx)
{
    (void)ctx;
    /* hdd_nor / hdd_cache read this clock inside every long blocking loop (restart flush up to ~13 s,
     * B: erase-all ~7 s, recovery) - the watchdog's feed point there */
    rp2atu_wd_poll();
    return timer_hw->timerawl;
}

static uint8_t plat_hdd_state(void *ctx)
{
    (void)ctx;
#if HDD_BUILD
    return bios_hdd_state_of(hdd_on ? &hdd_store : NULL, rp2atu_board_info.nor_present,
                             settings_hdd_auto(&bios.settings));
#else
    /* the test build without RP2ATU_TEST_HDD never opens the store */
    return rp2atu_board_info.nor_present ? BIOS_HDD_OFF : BIOS_HDD_NONE;
#endif
}

static void plat_hdd_sync_request(void *ctx)
{
    (void)ctx;
    if (hdd_on)
        hdd_cache_sync_request(&hdd_cache);
}

/* setup "Erase C:" (inside the CPU callback): finish the running job (one job: < 1 s), drop the cache (C: is wiped
 * anyway), start the whole-chip erase - the main loop's hdd_cache_tick steps it */
static int plat_hdd_erase_begin(void *ctx)
{
    (void)ctx;
    if (!hdd_on)
        return HDD_NOR_ERR_STATE;
    (void)hdd_nor_flush(&hdd_store);
    hdd_cache_invalidate(&hdd_cache);
    return hdd_nor_erase_all_begin(&hdd_store);
}

static int plat_hdd_erase_progress(void *ctx)
{
    (void)ctx;
    if (hdd_nor_busy(&hdd_store)) {
        int p = hdd_nor_erase_all_progress(&hdd_store);
        return p < 0 ? 0 : p > 99 ? 99 : p;
    }
    return hdd_store.state == HDD_NOR_READY && hdd_store.fully_erased ? 100 : -HDD_NOR_ERR_WRITE;
}

/* C: as drive 80h when the state allows it (start, every Ctrl+] b) */
static void hdd_attach(void)
{
    if (!hdd_on)
        return;
    if (bios_hdd_attachable(plat_hdd_state(NULL))) {
        blockdev_t bd;
        hdd_cache_blockdev(&hdd_cache, &bd);
        machine_attach_hdd(&machine, &bd);
    } else {
        machine_attach_hdd(&machine, NULL);
    }
}

/* the LED source "unsaved" (blue steady, above the speaker's white) follows the cache */
static void hdd_led_update(void)
{
    const bool u = hdd_on && hdd_cache_unsynced(&hdd_cache);
    if (u != hdd_led_dirty) {
        hdd_led_dirty = u;
        ru_led_dirty_add(u ? 1 : -1);
    }
}

static const char *hdd_state_name(uint8_t s)
{
    static const char *const names[] = {"none", "not supported", "off", "empty", "ready", "incomplete upload",
                                        "incompatible format", "erase interrupted"};
    return s < sizeof names / sizeof names[0] ? names[s] : "?";
}

/* ---- battery clock (U6a; the host runner's wiring, test/host/rp2atu_host.c) ---- */

/* After a DS3231 call that started at t0 (core 0): a long one goes to rt as a block - the guest catches up its timer
 * ticks (inside a CPU port callback rt_after_block ends the running slice). */
static void rtc_after(uint64_t t0)
{
    if (time_us_64() - t0 > RTC_BLOCK_US)
        rt_after_block(&rt);
}

/* a pending set made by DOS into the chip (main loop and every restart path; no bus access without one) */
static void rtc_poll_now(void)
{
    if (!rtclock_pending(&rtc))
        return;
    const uint8_t at = rp2atu_crumbs.c0_at;
    RP2ATU_C0_AT(RU_C0_RTC);
    const uint64_t t0 = time_us_64();
    (void)rtclock_poll(&rtc);
    rtc_after(t0);
    RP2ATU_C0_AT(at);
}

/* the box row "RTC" (evaluated when the box is drawn, after this POST's re-read) */
static uint8_t plat_rtc_state(void *ctx)
{
    (void)ctx;
    return rtclock_bios_state(&rtc);
}

/* every POST (the BIOS opens and closes the window in both builds; inside the port-EEh callback): the CMOS clock and
 * the day tick count from the chip again (a pending set first); without a chip nothing */
static void post_window_hook(void *ctx, bool open)
{
    (void)ctx;
    if (!open || !rtclock_present(&rtc))
        return;
    const uint8_t at = rp2atu_crumbs.c0_at;
    RP2ATU_C0_AT(RU_C0_RTC);
    const uint64_t t0 = time_us_64();
    rtclock_post_window(&rtc, &machine, &bios, open);
    rtc_after(t0);
    RP2ATU_C0_AT(at);
}

/* the counters line (before "[exit N]", with every Ctrl+] b, CDC "rtc") */
static void rtc_stats_line(void)
{
    con_printf("RP2ATU: rtc %lu notices, %lu writes, %lu unchanged, %lu suppressed, %lu errors, %lu rejected, "
               "%lu I2C errors\r\n",
               (unsigned long)rtc.notices, (unsigned long)rtc.writes, (unsigned long)rtc.unchanged,
               (unsigned long)rtc.suppressed, (unsigned long)rtc.errors, (unsigned long)rtc.rejected,
               (unsigned long)rtc_i2c_errors());
}

/* CDC "rtc" (main loop): a pending set first, then a fresh read (status, time, temperature), the state line, the
 * counters and the port's figures */
static void rtc_cdc_answer(void)
{
    const uint8_t at = rp2atu_crumbs.c0_at;
    RP2ATU_C0_AT(RU_C0_RTC);
    const uint64_t t0 = time_us_64();
    (void)rtclock_poll(&rtc);
    (void)rtclock_read(&rtc);
    const uint32_t us = (uint32_t)(time_us_64() - t0);
    rtc_after(t0);
    RP2ATU_C0_AT(at);
    char line[64];
    rtclock_describe(&rtc, line, sizeof line);
    con_printf("RP2ATU: rtc %s\r\n", line);
    rtc_stats_line();
    const rtc_i2c_stats_t *is = rtc_i2c_stats();
    con_printf("RP2ATU: rtc I2C %lu transfers, %lu NACK, %lu timeouts, %lu other, %lu recoveries, longest %lu us, "
               "this answer %lu us, %lu dropped, %s\r\n",
               (unsigned long)is->transfers, (unsigned long)is->nacks, (unsigned long)is->timeouts,
               (unsigned long)is->other, (unsigned long)is->recoveries, (unsigned long)is->max_us, (unsigned long)us,
               (unsigned long)rtc.dropped, rtc.read_only ? "read-only" : "read/write");
}

/* ---- core-0 stack high-water mark ---- */

extern char __StackBottom, __StackTop; /* linker script (SCRATCH_Y) */

/* fills the free part of the core-0 stack (below the current SP minus a margin) with STACK_PATTERN */
static void __attribute__((noinline)) stack_fill(void)
{
    uint32_t sp;
    __asm volatile("mov %0, sp" : "=r"(sp));
    uint32_t *p = (uint32_t *)(void *)&__StackBottom;
    uint32_t *end = (uint32_t *)((sp - STACK_FILL_MARGIN) & ~3u);
    while (p < end)
        *p++ = STACK_PATTERN;
    rp2atu_stack_size = (uint32_t)(&__StackTop - &__StackBottom);
}

/* bytes of the core-0 stack used at most so far (the first word from the bottom that lost the pattern) */
static uint32_t stack_max(void)
{
    const uint32_t *p = (const uint32_t *)(const void *)&__StackBottom;
    const uint32_t *top = (const uint32_t *)(const void *)&__StackTop;
    while (p < top && *p == STACK_PATTERN)
        p++;
    rp2atu_stack_max = (uint32_t)((const char *)top - (const char *)p);
    return rp2atu_stack_max;
}

/* one console line with the C: counters and the stack (prefix: what happened) */
static void hdd_stats_line(const char *what)
{
    const uint32_t stk = stack_max();
    if (!hdd_on) {
        con_printf("RP2ATU: C: %s (%s), stack max %lu of %lu B\r\n", what, hdd_state_name(plat_hdd_state(NULL)),
                   (unsigned long)stk, (unsigned long)rp2atu_stack_size);
        return;
    }
    hdd_cache_stats_t s;
    hdd_cache_stats(&hdd_cache, &s);
    con_printf("RP2ATU: C: %s (%s), hits %lu, misses %lu, nor reads %lu, lines written %lu (direct %lu, copy %lu, "
               "unchanged %lu), erases %lu, passes %lu, retries %lu (bios %lu), job errors %lu, dirty %lu, "
               "sync step max %lu us, busy wait max %lu us, flushes %lu (max %lu ms), psram errors %lu, "
               "stack max %lu of %lu B\r\n",
               what, hdd_state_name(plat_hdd_state(NULL)), (unsigned long)s.hits, (unsigned long)s.misses,
               (unsigned long)s.nor_sector_reads, (unsigned long)s.lines_written, (unsigned long)s.direct,
               (unsigned long)s.copy, (unsigned long)s.skipped, (unsigned long)s.erases, (unsigned long)s.passes,
               (unsigned long)s.retries, (unsigned long)bios.hdd_retries, (unsigned long)s.job_errors,
               (unsigned long)s.dirty, (unsigned long)s.step_max_us, (unsigned long)s.wait_max_us,
               (unsigned long)rp2atu_hdd_flushes, (unsigned long)rp2atu_hdd_flush_max_ms,
               (unsigned long)ru_psram_backend_errors, (unsigned long)stk, (unsigned long)rp2atu_stack_size);
}

/* the restart paths: flush C: with the machine stopped (blocking without a bound - at the dirty cap about
 * 6-13 s); "Saving C: ..." in the last screen row meanwhile (core 1 keeps showing the card). A failed flush replaces
 * the note with "Saving C: failed (error XXh)" and holds it RESTART_FAIL_SHOW_MS before the caller resets/reboots. */
static void hdd_flush_for_restart(void)
{
    if (!hdd_on || !hdd_cache_unsynced(&hdd_cache))
        return;
    hdd_cache_stats_t s;
    hdd_cache_stats(&hdd_cache, &s);
    bios_hdd_save_note(&bios, "Saving C: ...");
    const uint64_t t0 = time_us_64();
    const int rc = hdd_cache_flush(&hdd_cache);
    const uint32_t ms = (uint32_t)((time_us_64() - t0) / 1000u);
    rp2atu_hdd_flushes++;
    if (ms > rp2atu_hdd_flush_max_ms)
        rp2atu_hdd_flush_max_ms = ms;
    hdd_led_update();
    con_printf("RP2ATU: C: restart flush of %lu dirty lines in %lu ms%s\r\n", (unsigned long)s.dirty,
               (unsigned long)ms, rc != 0 ? " FAILED" : "");
    if (rc != 0) {
        char note[40];
        snprintf(note, sizeof note, "Saving C: failed (error %02Xh)", (unsigned)rc);
        bios_hdd_save_note(&bios, note);
        con_printf("RP2ATU: C: %s\r\n", note);
        busy_wait_ms(RESTART_FAIL_SHOW_MS); /* the terminal shows the note before the reset clears the screen */
    }
}

/* The start (core 0, before the machine runs): C: from the board info and the setting. Never in the test build
 * without RP2ATU_TEST_HDD. */
static void hdd_open(void)
{
    if (!HDD_BUILD)
        return;
    ru_board_info_t *bi = &rp2atu_board_info;
    if (!bi->nor_supported) {
        con_printf("RP2ATU: C: %s\r\n", bi->nor_present ? "not supported (A: only)" : "none (no NOR)");
        return;
    }
    /* QPI again if the start verified it; a failed entry is hardened: recovery + init (no QE write, no QPI) bring the
     * chip back to its base mode, checked by its ID - else C: stays off */
    if (bi->nor_qpi_ok) {
        if (!(ru_nd_try_qpi_auto(&nor_nd) && nor_nd.mode == RU_ND_MODE_QPI)) {
            const ru_nd_init_opts_t o = {false, false};
            const int rc = ru_nd_init(&nor_nd, &o);
            if (rc != RU_ND_OK || memcmp(nor_nd.id, bi->nor_jedec, 3u) != 0 || nor_nd.mode == RU_ND_MODE_QPI) {
                bi->nor_supported = false;
                bi->nor_reason = RU_NOR_REASON_INIT;
                con_printf("RP2ATU: C: QPI entry failed, NOR not usable (%s), A: only\r\n", ru_nd_err_name(rc));
                return;
            }
            bi->nor_qpi_ok = false;
            con_printf("RP2ATU: C: QPI entry failed, NOR in %s\r\n", ru_nd_mode_name(nor_nd.mode));
        }
        bi->nor_mode = nor_nd.mode;
    }
    ru_nor_t *nor = ru_nd_nor_bind(&nor_port, &nor_nd);
    if (nor == NULL) {
        bi->nor_supported = false;
        bi->nor_reason = RU_NOR_REASON_INIT;
        con_printf("RP2ATU: C: NOR port not ready, A: only\r\n");
        return;
    }
    hdd_nor_set_clock(&hdd_store, clock_us32, NULL); /* kept by hdd_nor_open */
    const uint64_t t0 = time_us_64();
    const int rc = hdd_nor_open(&hdd_store, nor, bi->nor_jedec[2]);
    const uint32_t ms = (uint32_t)((time_us_64() - t0) / 1000u);
    hdd_cache_store_t st;
    ru_psram_hdd_store(&st, qinfo.burst, RU_PSRAM_HDD_CACHE_BASE, HDD_CACHE_LINES_MAX);
    if (rc != HDD_NOR_OK || !hdd_cache_init(&hdd_cache, &hdd_store, &st)) {
        bi->nor_supported = false; /* box and board info as for a failed QPI entry */
        bi->nor_reason = RU_NOR_REASON_INIT;
        con_printf("RP2ATU: C: store open failed (%02Xh), A: only\r\n", (unsigned)rc);
        return;
    }
    hdd_cache_set_clock(&hdd_cache, clock_us32, NULL);
    hdd_on = true;
    con_printf("RP2ATU: C: %s, %u x %u x %u = %lu sectors, NOR %s, open %lu ms (recovered %lu)%s%s\r\n",
               hdd_state_name(plat_hdd_state(NULL)), (unsigned)hdd_store.g.cyl, (unsigned)hdd_store.g.heads,
               (unsigned)hdd_store.g.spt, (unsigned long)hdd_store.g.sectors, ru_nd_mode_name(nor_nd.mode),
               (unsigned long)ms, (unsigned long)hdd_store.st.recovered,
               hdd_store.fully_erased ? ", fully erased" : "", hdd_store.upload_incomplete ? ", upload incomplete" : "");
}

/* ---- drive B: (U5 task 6; the host runner's wiring, test/host/rp2atu_host.c) ---- */

static bool b_ready(void)
{
    return b_on && bdrv.state == BDRIVE_READY;
}

static uint8_t plat_bdrive_state(void *ctx)
{
    (void)ctx;
    return bios_fdb_state_of(b_on ? bdrv.state : BDRIVE_NONE);
}

static void plat_bdrive_sync_request(void *ctx)
{
    (void)ctx;
    if (b_ready())
        hdd_cache_sync_request(&bdrv.hc);
}

/* B: as drive 1 when READY (start, every Ctrl+] b: the change line is set again) */
static void b_attach(void)
{
    if (!b_on)
        return;
    if (b_ready()) {
        blockdev_t bd;
        bdrive_blockdev(&bdrv, &bd);
        machine_attach_drive(&machine, 1, &bd);
    } else {
        machine_attach_drive(&machine, 1, NULL);
    }
}

/* the LED source "unsaved": B:'s cache, or B: data of a hand-over still only in the PSRAM buffer */
static void b_led_update(void)
{
    const bool u = (b_ready() && hdd_cache_unsynced(&bdrv.hc)) || (usbx_on && ru_usbx_unsynced(&usbx));
    if (u != b_led_dirty) {
        b_led_dirty = u;
        ru_led_dirty_add(u ? 1 : -1);
    }
}

/* one console line with the B: counters and the program flash port (longest core-1 stop = longest erase) */
static void b_stats_line(const char *what)
{
    if (!b_on)
        return;
    if (!b_ready()) {
        con_printf("RP2ATU: B: %s (%s)\r\n", what, bdrive_state_name(bdrv.state));
        return;
    }
    hdd_cache_stats_t s;
    hdd_cache_stats(&bdrv.hc, &s);
    con_printf("RP2ATU: B: %s, hits %lu, misses %lu, flash reads %lu, lines written %lu (direct %lu, copy %lu, "
               "unchanged %lu), erases %lu, passes %lu, retries %lu (bios %lu), job errors %lu, dirty %lu, "
               "sync step max %lu us, flushes %lu (max %lu ms), flash erase max %lu us, page max %lu us, "
               "lockout fails %lu, refused %lu, uart overruns %lu\r\n",
               what, (unsigned long)s.hits, (unsigned long)s.misses, (unsigned long)s.nor_sector_reads,
               (unsigned long)s.lines_written, (unsigned long)s.direct, (unsigned long)s.copy,
               (unsigned long)s.skipped, (unsigned long)s.erases, (unsigned long)s.passes, (unsigned long)s.retries,
               (unsigned long)bios.fd_retries, (unsigned long)s.job_errors, (unsigned long)s.dirty,
               (unsigned long)s.step_max_us, (unsigned long)rp2atu_b_flushes, (unsigned long)rp2atu_b_flush_max_ms,
               (unsigned long)bflash_stats.erase_us_max, (unsigned long)bflash_stats.prog_us_max,
               (unsigned long)bflash_stats.lockout_fails, (unsigned long)bflash_stats.refused,
               (unsigned long)rp2atu_uart_rx_overruns);
}

/* the restart paths: flush B: with the machine stopped ("Saving B: ..." in the last screen row; a failed flush holds
 * "Saving B: failed (error XXh)" RESTART_FAIL_SHOW_MS) - as C: */
static void b_flush_for_restart(void)
{
    if (!b_ready() || !hdd_cache_unsynced(&bdrv.hc))
        return;
    hdd_cache_stats_t s;
    hdd_cache_stats(&bdrv.hc, &s);
    bios_hdd_save_note(&bios, "Saving B: ...");
    const uint64_t t0 = time_us_64();
    const int rc = hdd_cache_flush(&bdrv.hc);
    const uint32_t ms = (uint32_t)((time_us_64() - t0) / 1000u);
    rp2atu_b_flushes++;
    if (ms > rp2atu_b_flush_max_ms)
        rp2atu_b_flush_max_ms = ms;
    b_led_update();
    con_printf("RP2ATU: B: restart flush of %lu dirty lines in %lu ms%s\r\n", (unsigned long)s.dirty,
               (unsigned long)ms, rc != 0 ? " FAILED" : "");
    if (rc != 0) {
        char note[40];
        snprintf(note, sizeof note, "Saving B: failed (error %02Xh)", (unsigned)rc);
        bios_hdd_save_note(&bios, note);
        con_printf("RP2ATU: B: %s\r\n", note);
        busy_wait_ms(RESTART_FAIL_SHOW_MS);
    }
}

/* the empty disk's volume serial: B_SERIAL_BASE ^ the build ID's digits (YYMMDD as a decimal number) */
static uint32_t b_serial(void)
{
    uint32_t v = 0;
    for (const char *p = RP2ATU_BUILD_ID; *p >= '0' && *p <= '9'; p++)
        v = v * 10u + (uint32_t)(*p - '0');
    return B_SERIAL_BASE ^ v;
}

/* The start (core 0, before the machine runs): B: on the program flash region (bflash.h - NULL if the image overlaps
 * it; bdrive_open checks the same with settings_flash_image_end()), the cache lines in the PSRAM A0000h-DFFFFh. A
 * first start (empty/foreign region) prepares the drive here, blocking: erase-all (192 x 4 KB, each its own
 * flash_safe_execute - core 1 runs between them) + the empty disk, about 6-7 s once per board; "Preparing drive B:
 * (first start) ..." in the last screen row meanwhile. Keys typed then are dropped afterwards. Never in the test build
 * without RP2ATU_TEST_HDD. */
static void b_open(void)
{
    if (!HDD_BUILD)
        return;
    ru_nor_t *port = bflash_port();
    hdd_cache_store_t st;
    ru_psram_hdd_store(&st, qinfo.burst, RU_PSRAM_B_CACHE_BASE, BDRIVE_CACHE_LINES);
    hdd_nor_set_clock(&bdrv.hn, clock_us32, NULL); /* kept by the open */
    const uint64_t t0 = time_us_64();
    uint8_t s = bdrive_open(&bdrv, port, &st, settings_flash_image_end());
    const uint32_t open_ms = (uint32_t)((time_us_64() - t0) / 1000u);
    b_on = true;
    if (s == BDRIVE_PREPARE) {
        const bool ea = bdrv.erase_all;
        con_printf("RP2ATU: B: preparing the drive (first start%s) ...\r\n", ea ? ", erase-all of 768 KB" : "");
        bios_hdd_save_note(&bios, "Preparing drive B: (first start) ...");
        const uint64_t t1 = time_us_64();
        s = bdrive_prepare(&bdrv, b_serial());
        rp2atu_b_prepare_ms = (uint32_t)((time_us_64() - t1) / 1000u) | 1u;
        bios_hdd_save_note(&bios, "");
        ru_spsc_clear(&key_ring); /* keys typed while core 0 was busy: dropped (the gate let them through) */
        con_printf("RP2ATU: B: formatted in %lu ms (%lu erase-all steps, flash erase max %lu us), %s\r\n",
                   (unsigned long)rp2atu_b_prepare_ms, (unsigned long)bdrv.prep_steps,
                   (unsigned long)bflash_stats.erase_us_max, bdrive_state_name(s));
    }
    if (s == BDRIVE_READY)
        hdd_cache_set_clock(&bdrv.hc, clock_us32, NULL);
    con_printf("RP2ATU: B: %s, flash %06lXh-%06lXh, image end %06lXh, open %lu ms (recovered %lu)\r\n",
               bdrive_state_name(s), (unsigned long)RP2ATU_FLASH_B_BASE,
               (unsigned long)(RP2ATU_FLASH_B_BASE + RP2ATU_FLASH_B_SIZE - 1u),
               (unsigned long)settings_flash_image_end(), (unsigned long)open_ms,
               (unsigned long)(s == BDRIVE_READY ? bdrv.hn.st.recovered : 0u));
}

/* ---- USB hand-over (U5 task 6; usb_export.h / usb_msc.h, setup "USB: B: to PC" / "USB: C: to PC") ---- */

/* the B: buffer = guest memory from RU_USBX_B_BUF_GUEST in the PSRAM (identity mapping), addressed directly */
_Static_assert(RU_USBX_B_BUF_GUEST >= 0x100000u &&
                   RU_USBX_B_BUF_GUEST + RU_USBX_B_SECTORS * 512u <= 0x100000u + MACHINE_AT_EXT_DEFAULT,
               "the B: export buffer must lie in the (paused) guest's extended memory");

static void usb_mem_read(void *ctx, uint32_t off, uint8_t *buf, uint32_t len)
{
    (void)ctx;
    ru_psram_read(RU_USBX_B_BUF_GUEST + off, buf, len);
}

static void usb_mem_write(void *ctx, uint32_t off, const uint8_t *buf, uint32_t len)
{
    (void)ctx;
    ru_psram_write(RU_USBX_B_BUF_GUEST + off, buf, len);
}

/* release_guest (main loop, machine stopped in the setup): every dirty guest line back into the PSRAM, then the whole
 * guest-memory cache dropped (no old line can be written over the buffer later, none survives the restart stale) and
 * the CPU's code window with it. The setup page meanwhile touches only low memory (BDA, stack), never the buffer. */
static void usb_mem_release(void *ctx)
{
    (void)ctx;
    cache_flush(&cache);
    cache_invalidate(&cache);
    machine_invalidate_windows(&machine);
}

static bool plat_usb_available(void *ctx, char drive)
{
    (void)ctx;
    return usbx_on && ru_usbx_available(&usbx, drive);
}

/* inside the CPU's port callback: only the state machine's start (no flash, no console) */
static bool plat_usb_begin(void *ctx, char drive)
{
    (void)ctx;
    if (!usbx_on || !ru_usbx_begin(&usbx, drive, time_us_64()))
        return false;
    usb_t_begin = time_us_64();
    usb_t_conn = usb_t_saving = usb_t_saved = 0u;
    usb_jobs0 = usb_msc_glue_msc.st.jobs;
    usb_retries0 = usb_msc_glue_msc.st.retries;
    usb_timeouts0 = usb_msc_glue_msc.st.timeouts;
    usb_errors0 = usb_msc_glue_msc.st.errors;
    usb_reenums0 = usb_msc_glue_stats.reenums;
    return true;
}

static void plat_usb_status(void *ctx, ru_usbx_status_t *st)
{
    (void)ctx;
    ru_usbx_status(&usbx, st);
}

static void plat_usb_key(void *ctx, unsigned key)
{
    (void)ctx;
    ru_usbx_key(&usbx, key);
}

static const char *usb_state_name(uint8_t s)
{
    static const char *const names[] = {"off", "prepare", "connecting (re-enumeration)", "waiting for the PC",
                                        "connected to the PC", "confirm", "saving", "failed", "restart"};
    return s < sizeof names / sizeof names[0] ? names[s] : "?";
}

static uint32_t ms_between(uint64_t a, uint64_t b)
{
    return a != 0u && b >= a ? (uint32_t)((b - a) / 1000u) : 0u;
}

/* main loop: one console line per state change of the hand-over (with the time since its start) */
static void usb_track(void)
{
    const uint8_t s = usbx.state;
    if (s == usb_last_state)
        return;
    const uint64_t now = time_us_64();
    if (s == RU_USBX_EXPORTED && usb_t_conn == 0u)
        usb_t_conn = now;
    if (s == RU_USBX_SAVING && usb_t_saving == 0u)
        usb_t_saving = now;
    if ((s == RU_USBX_FAILED || s == RU_USBX_RESTART) && usb_t_saved == 0u)
        usb_t_saved = now;
    usb_last_state = s;
    if (s == RU_USBX_OFF)
        return;
    ru_usbx_status_t st;
    ru_usbx_status(&usbx, &st);
    con_printf("RP2ATU: USB: %c: %s (%lu ms) - %s\r\n", st.drive != 0 ? st.drive : '?', usb_state_name(s),
               (unsigned long)ms_between(usb_t_begin, now), st.text);
}

/* the restart path at the end of a hand-over: one console line with its figures, then OFF */
static void usb_end(void)
{
    ru_usbx_status_t st;
    ru_usbx_status(&usbx, &st);
    const volatile ru_msc_stats_t *m = &usb_msc_glue_msc.st;
    const uint64_t now = time_us_64();
    const uint64_t saving = usb_t_saving != 0u ? usb_t_saving : usb_t_saved;
    rp2atu_usb_exports++;
    static const char *const why[] = {"?", "eject", "unmount", "suspend after mount", "Esc"};
    con_printf("RP2ATU: USB: %c: hand-over ended (%s) after %lu ms: PC read %lu KB, wrote %lu KB; connected %lu ms, "
               "saving %lu ms%s; jobs %lu, retries %lu, timeouts %lu, errors %lu, job max %lu us, "
               "re-enumerations %lu\r\n",
               usbx.drive != 0 ? usbx.drive : '?', st.end_reason < 5u ? why[st.end_reason] : "?",
               (unsigned long)ms_between(usb_t_begin, now),
               (unsigned long)st.kb_read, (unsigned long)st.kb_written,
               (unsigned long)ms_between(usb_t_conn, saving), (unsigned long)ms_between(saving, usb_t_saved),
               st.err == 0 ? "" : " (FAILED)", (unsigned long)(m->jobs - usb_jobs0),
               (unsigned long)(m->retries - usb_retries0), (unsigned long)(m->timeouts - usb_timeouts0),
               (unsigned long)(m->errors - usb_errors0), (unsigned long)m->job_us_max,
               (unsigned long)(usb_msc_glue_stats.reenums - usb_reenums0));
    ru_usbx_end(&usbx);
    usb_last_state = RU_USBX_OFF;
}

/* one console line with the LUN's counters (since the start) */
static void usb_stats_line(const char *what)
{
    const volatile ru_msc_stats_t *m = &usb_msc_glue_msc.st;
    const volatile usb_msc_glue_stats_t *g = &usb_msc_glue_stats;
    con_printf("RP2ATU: USB: %s, hand-overs %lu, read %lu / written %lu sectors, jobs %lu, retries %lu, timeouts %lu, "
               "errors %lu (range %lu), superseded %lu, job max %lu us, mounts %lu, unmounts %lu, suspends %lu, "
               "re-enumerations %lu, resets refused %lu, tusb log %lu, core-1 stack max %lu of %lu B\r\n",
               what, (unsigned long)rp2atu_usb_exports, (unsigned long)m->sectors_read,
               (unsigned long)m->sectors_written, (unsigned long)m->jobs, (unsigned long)m->retries,
               (unsigned long)m->timeouts, (unsigned long)m->errors, (unsigned long)m->range_errors,
               (unsigned long)m->superseded, (unsigned long)m->job_us_max, (unsigned long)g->mounts,
               (unsigned long)g->umounts, (unsigned long)g->suspends, (unsigned long)g->reenums,
               (unsigned long)rp2atu_usb_resets_refused, (unsigned long)g->tusb_logs,
               (unsigned long)board_wdog_core1_stack_max(), (unsigned long)board_wdog_core1_stack_size());
}

/* ---- PSRAM ---- */

static bool st_read(void *ctx, uint32_t addr, uint8_t *dst, uint32_t n)
{
    (void)ctx;
    return ru_pp_qpi_read(addr, dst, n);
}

static bool st_write(void *ctx, uint32_t addr, const uint8_t *src, uint32_t n)
{
    (void)ctx;
    return ru_pp_qpi_write(addr, src, n);
}

/* QPI path with the clock plan's timing at `level` (2-bit side-set layout, CS in the program - the bench's default),
 * then the start-up memory test. false: the line is printed; the caller retries at another level or halts. Called again
 * after a failure: ru_pp_pins_gpio ends a running QPI path and puts the chip back into SPI mode first. */
static bool psram_start(ru_qspi_level_t level)
{
    const char *lv = level == RU_QSPI_SAFE ? "safe" : "normal";
    if (!ru_clock_plan_make_level(board_clock_khz(), level, &plan)) {
        con_printf("RP2ATU: PSRAM: clk_sys %lu kHz is no operating point\r\n", (unsigned long)board_clock_khz());
        return false;
    }
    ru_pp_qpi_cfg_t cfg = {plan.psram_period, plan.psram_wr_period, plan.psram_sample, plan.psram_sync_bypass, true,
                           plan.psram_cs_high};
    ru_pp_pins_gpio(); /* CS1/CS2 high (NOR parked), recovery sequence: chip in SPI mode */
    if (!ru_pp_qpi_begin(&cfg, &qinfo)) {
        con_printf("RP2ATU: PSRAM FAILED (%s): no QPI start (ID %02X %02X)\r\n", lv, qinfo.id[0], qinfo.id[1]);
        return false;
    }
    if (!ru_psram_backend_line_ok(CACHE_LINE, qinfo.burst)) {
        con_printf("RP2ATU: PSRAM FAILED (%s): burst %lu below the cache line (%u)\r\n", lv,
                   (unsigned long)qinfo.burst, CACHE_LINE);
        return false;
    }
    ru_psram_test_io_t io = {st_read, st_write, NULL, RU_PSRAM_SIZE, plan.psram_test_burst};
    ru_psram_test_result_t r;
    char d[160];
    uint64_t t0 = time_us_64();
    bool ok = ru_psram_test_run(&io, &r);
    rp2atu_psram_selftest_ms = (uint32_t)((time_us_64() - t0) / 1000u);
    ru_psram_test_describe(&r, d, sizeof d);
    const bool inject = RP2ATU_QSPI_FAIL_NORMAL && level == RU_QSPI_NORMAL;
    con_printf("RP2ATU: PSRAM QPI %s, %lu.%02lu MHz (N %u, d %u), burst %lu, self-test %s (%lu KB, %lu ms)%s\r\n", lv,
               (unsigned long)(qinfo.sck_hz / 1000000u), (unsigned long)(qinfo.sck_hz / 10000u % 100u),
               plan.psram_period, plan.psram_sample, (unsigned long)qinfo.burst, d,
               (unsigned long)(RU_PSRAM_SIZE / RU_PSRAM_TEST_REGION * RU_PSRAM_TEST_BLOCK / 1024u),
               (unsigned long)rp2atu_psram_selftest_ms, inject ? ", FAILED by RP2ATU_QSPI_FAIL_NORMAL" : "");
    return ok && !inject;
}

/* ---- NOR ---- */

/* The read-path check's second half: the head sector (4 KB) read twice at the QSPI level in the current mode
 * (1-1-1 or 1-4-4) must be identical and equal to a slow bit-banged read (about 1 MHz) of the same bytes. */
static bool nor_compare_head(ru_nd_dev_t *nd)
{
    static uint8_t a[256], b[256], c[256];
    ru_nd_dev_t slow = *nd;
    slow.bus = ru_ns_bus_bb();
    slow.read_clocks_max = 0u;
    for (uint32_t off = 0; off < 4096u; off += sizeof a) {
        if (ru_nd_read(nd, off, a, sizeof a) != RU_ND_OK || ru_nd_read(nd, off, b, sizeof b) != RU_ND_OK ||
            ru_nd_read(&slow, off, c, sizeof c) != RU_ND_OK)
            return false;
        if (memcmp(a, b, sizeof a) != 0 || memcmp(a, c, sizeof a) != 0)
            return false;
    }
    return true;
}

/* NOR (U$2, CS2) start-up at `level` (the PSRAM passed its self-test there): recovery (resets, QPI exit), ID + SR2 +
 * SFDP signature, the policy (rp2atu/nor_policy.h), QE (written once for Winbond/GigaDevice if missing - never in the
 * test build), the read check, the QPI attempt. Nothing else is ever written to the NOR here. The chip is left in SPI
 * mode (the C: layer enters QPI itself); the board info gets the outcome. The PSRAM takes the bus back at its next
 * transfer (qspi_bus.h). No NOR / not supported is no error (A: needs none). Returns the final decision; retry_safe
 * asks the caller for the whole start-up again at the safe level. */
static ru_nor_decision_t nor_start(ru_qspi_level_t level)
{
    ru_board_info_t *bi = &rp2atu_board_info;
    uint8_t id[3] = {0u, 0u, 0u};
    uint8_t sr2 = 0u;
    ru_nor_in_t in;
    ru_nor_decision_t dec;
    memset(&in, 0, sizeof in);
    in.speed = QSPI_SPEED;
    in.level = level;
    in.qe_write_allowed = RP2ATU_TEST_MODE == 0; /* the test firmware never writes the NOR */
    bi->nor_qe_blocked = false;
    bi->nor_sck_khz = 0u;
    ru_nd_dev_t *const nd = &nor_nd; /* kept: C: (hdd_open) uses the device after the start */
    if (!ru_ns_set_timing(plan.nor_period, plan.nor_period, plan.nor_sample, plan.nor_sync_bypass)) {
        con_printf("RP2ATU: NOR: timing N %u d %u not buildable, not probed\r\n", plan.nor_period, plan.nor_sample);
        ru_board_info_set_nor(bi, id);
        ru_nor_decide(&in, &dec);
        return dec;
    }
    const ru_nd_bus_t b = ru_ns_bus_pio();
    ru_nd_attach(nd, &b);
    nd->read_clocks_max = (uint16_t)ru_ns_read_clocks_max(); /* interrupt-off budget of a read (nor_spi.h) */
    int rc = ru_nd_recover(nd);
    if (rc == RU_ND_OK)
        rc = ru_nd_read_id(nd, id);
    if (rc != RU_ND_OK)
        memset(id, 0, sizeof id);
    if (RP2ATU_NOR_PROBE_ID == NOR_PROBE_ABSENT) {
        memset(id, 0, sizeof id);
    } else if (RP2ATU_NOR_PROBE_ID == NOR_PROBE_UNSUPPORTED) {
        id[0] = 0xEFu;
        id[1] = 0x40u;
        id[2] = 0x19u;
    }
    ru_board_info_set_nor(bi, id);
    bi->nor_sck_khz = plan.nor_sck_hz / 1000u;
    memcpy(in.jedec, id, sizeof id);
    if (bi->nor_present && ru_nd_read_sr(nd, 2u, &sr2) != RU_ND_OK)
        sr2 = 0u;
    in.sr2 = sr2;
    ru_nor_decide(&in, &dec);
    if (!dec.supported) {
        bi->nor_supported = false;
        bi->nor_reason = dec.reason;
        if (dec.reason == RU_NOR_REASON_ABSENT)
            con_printf("RP2ATU: NOR none (ID %02X %02X %02X%s%s)\r\n", id[0], id[1], id[2], rc ? ", " : "",
                       rc ? ru_nd_err_name(rc) : "");
        else
            con_printf("RP2ATU: NOR ID %02X %02X %02X: not supported (A: only)\r\n", id[0], id[1], id[2]);
        return dec;
    }

    /* read check, part 1: the SFDP signature (5Ah, 1-bit, at the QSPI level's timing) */
    uint8_t sig[4] = {0u, 0u, 0u, 0u};
    bool sfdp = ru_nd_read_sfdp(nd, 0u, sig, sizeof sig) == RU_ND_OK && memcmp(sig, "SFDP", 4u) == 0;
    const bool force_fail = RP2ATU_NOR_PROBE_ID == NOR_PROBE_READFAIL ||
                            (RP2ATU_NOR_PROBE_ID == NOR_PROBE_READFAIL_NORMAL && level == RU_QSPI_NORMAL);
    if (force_fail)
        sfdp = false;

    const ru_nd_init_opts_t opts = {dec.set_qe, false};
    rc = ru_nd_init(nd, &opts);
    if (rc != RU_ND_OK) {
        dec.supported = false;
        dec.reason = RU_NOR_REASON_INIT;
        bi->nor_supported = false;
        bi->nor_reason = RU_NOR_REASON_INIT;
        con_printf("RP2ATU: NOR ID %02X %02X %02X: init failed (%s), A: only\r\n", id[0], id[1], id[2],
                   ru_nd_err_name(rc));
        return dec;
    }
    if (nd->qe_written)
        bi->nor_qe_written = true; /* sticky: a repeat at the safe level finds QE set */
    bi->nor_qe_blocked = dec.qe_blocked;

    /* part 2 (always, also with SFDP): the head sector against a bit-banged read; the SFDP probe is a 1-bit read and
     * cannot show a marginal 1-4-4 read. Passes only if SFDP (when present) AND the compare agree. Limitation: a blank
     * head sector (all FFh) makes the compare weak. Cost about 35 ms (16 x 256 B bit-banged at ~1 MHz). */
    const bool cmp_ok = !force_fail && nor_compare_head(nd);
    in.read = !cmp_ok ? RU_NOR_READ_COMPARE_BAD : (sfdp ? RU_NOR_READ_SFDP : RU_NOR_READ_COMPARE_OK);
    ru_nor_decide(&in, &dec);
    bi->nor_check = dec.check;
    bi->nor_supported = dec.supported;
    bi->nor_reason = dec.reason;
    /* the QPI attempt (verified against 1-4-4), then back to the base mode: the chip is not left in QPI */
    bool qpi_ok = false;
    if (dec.supported && dec.try_qpi)
        qpi_ok = ru_nd_try_qpi_auto(nd) && nd->mode == RU_ND_MODE_QPI;
    if (nd->mode == RU_ND_MODE_QPI) {
        rc = ru_nd_exit_qpi(nd);
        if (rc != RU_ND_OK) {
            dec.supported = false;
            dec.reason = RU_NOR_REASON_INIT;
            bi->nor_supported = false;
            bi->nor_reason = RU_NOR_REASON_INIT;
            bi->nor_qpi_ok = false;
            con_printf("RP2ATU: NOR ID %02X %02X %02X: QPI exit failed (%s), A: only\r\n", id[0], id[1], id[2],
                       ru_nd_err_name(rc));
            return dec;
        }
    }
    bi->nor_qpi_ok = qpi_ok;
    bi->nor_mode = qpi_ok ? RU_ND_MODE_QPI : nd->mode; /* nd->mode: QUAD or SPI (the base mode) after the exit */

    const char *qe = bi->nor_qe_written ? "QE written (one-time)"
                     : dec.qe_blocked   ? "QE missing, not written"
                     : nd->mode == RU_ND_MODE_SPI ? "no QE"
                                                 : "QE set";
    const char *mode_txt = qpi_ok ? "QPI (verified; left in 1-4-4 until C: attaches)"
                           : nd->mode == RU_ND_MODE_QUAD ? "1-4-4 (no QPI)" : "1-1-1 (no QPI)";
    if (dec.supported)
        con_printf("RP2ATU: NOR ID %02X %02X %02X, %lu KB (%lu.%02lu MHz, N %u, d %u), mode %s, %s, read check ok (%s)\r\n",
                   id[0], id[1], id[2], (unsigned long)(bi->nor_size_bytes / 1024u),
                   (unsigned long)(plan.nor_sck_hz / 1000000u), (unsigned long)(plan.nor_sck_hz / 10000u % 100u),
                   plan.nor_period, plan.nor_sample, mode_txt, qe, sfdp ? "SFDP + compare" : "compare");
    else
        con_printf("RP2ATU: NOR ID %02X %02X %02X: read check FAILED at %s speed (%s), %s\r\n", id[0], id[1], id[2],
                   level == RU_QSPI_SAFE ? "safe" : "normal", sfdp ? "SFDP ok, compare" : "no SFDP, compare",
                   dec.retry_safe ? "trying safe speed for PSRAM and NOR" : "C: off, A: only");
    return dec;
}

/* The QSPI level (rp2atu/qspi_level.h) for PSRAM and NOR together: the PSRAM self-test at the start level, at auto once
 * more at safe after a failure; then the NOR start-up at the passing level - a failed NOR read check at auto/normal
 * moves BOTH chips to safe (PSRAM restarted and tested again, then the NOR check again; one common level,
 * design decision). Fills the board info's QSPI part; false = no level passed (the caller halts). */
static bool qspi_start(void)
{
    ru_qspi_level_t lv = ru_qspi_start_level(QSPI_SPEED);
    ru_qspi_step_t st;
    for (;;) {
        rp2atu_wd_poll(); /* each test pass (PSRAM self-test, NOR check) is well below the 8 s */
        st = ru_qspi_after_test(QSPI_SPEED, lv, psram_start(lv));
        rp2atu_wd_poll();
        if (st.retry) {
            con_printf("RP2ATU: PSRAM failed at normal speed, trying safe speed\r\n");
            lv = st.level;
            continue;
        }
        if (st.failed)
            return false;
        rp2atu_board_info.qspi_level = st.level;
        rp2atu_board_info.psram_sck_khz = qinfo.sck_hz / 1000u;
        const ru_nor_decision_t nd = nor_start(st.level);
        if (nd.retry_safe) {
            lv = RU_QSPI_SAFE;
            continue;
        }
        break;
    }
    rp2atu_board_info.qspi_fallback = st.fallback;
    if (st.fallback)
        con_printf("RP2ATU: QSPI safe (fallback)\r\n");
    else
        con_printf("RP2ATU: QSPI %s (RP2ATU_QSPI_SPEED=%s)\r\n", st.level == RU_QSPI_SAFE ? "safe" : "normal",
                   ru_qspi_speed_name(QSPI_SPEED));
    const ru_led_alert_t alert = ru_qspi_alert(&st);
    if (alert != RU_LED_ALERT_NONE)
        ru_led_alert(alert, now_ms()); /* shows once the LED is bound (start of the machine) */
    return true;
}

/* ---- statistics after "[exit N]" ---- */

static void print_stats(uint64_t boot_us, uint64_t dev0, uint64_t cyc0)
{
    uint64_t wall_us = time_us_64() - boot_us;
    /* CPU cycles per wall second over the whole run (boot, CPUBENCH, PCTEST): steadier than rt's "cpu" figure, which
     * is only the run's last complete second (whatever the guest happened to execute then) */
    uint64_t avg = wall_us != 0u ? (machine_cycles(&machine) - cyc0) * 1000000u / wall_us : 0u;
    uint64_t guest_us = (machine_device_time(&machine) - dev0) * RT_CPU_DEN / RT_CPU_NUM;
    rt_stats_t st;
    rt_stats(&rt, &st);
    uint64_t lookups = (uint64_t)cache.hits + cache.misses;
    unsigned permille = lookups != 0u ? (unsigned)((uint64_t)cache.hits * 1000u / lookups) : 0u;
    con_printf("\r\nRP2ATU: exit %ld, %lu.%03lu s guest, %lu.%03lu s wall, cache hits %lu, misses %lu, writebacks %lu "
               "(hit rate %u.%u %%), cpu %lu cycles/s, busy %lu permille, rt %lu drops, %lu forced ticks, "
               "psram errors %lu, run avg %lu cycles/s, uart overruns %lu, uart errors %lu, rx drops %lu, "
               "key drops %lu, con drops %lu\r\n",
               (long)rp2atu_exit_code, (unsigned long)(guest_us / 1000000u), (unsigned long)(guest_us / 1000u % 1000u),
               (unsigned long)(wall_us / 1000000u), (unsigned long)(wall_us / 1000u % 1000u),
               (unsigned long)cache.hits, (unsigned long)cache.misses, (unsigned long)cache.writebacks, permille / 10u,
               permille % 10u, (unsigned long)st.cycles_per_s, (unsigned long)st.busy_permille,
               (unsigned long)st.drops, (unsigned long)st.ticks_forced, (unsigned long)ru_psram_backend_errors,
               (unsigned long)avg, (unsigned long)rp2atu_uart_rx_overruns, (unsigned long)rp2atu_uart_rx_errors,
               (unsigned long)rp2atu_uart_rx_drops, (unsigned long)rp2atu_term_key_drops,
               (unsigned long)rp2atu_con_drops);
    hdd_stats_line("at exit"); /* C: counters and the core-0 stack */
    b_stats_line("at exit");
    usb_stats_line("at exit");
    rtc_stats_line(); /* U6a */
    con_printf("[exit %ld]\r\n", (long)rp2atu_exit_code);
}

int main(void)
{
    stack_fill(); /* first: the high-water mark of the core-0 stack */
    board_wdog_boot(); /* keep the breadcrumbs of a watchdog reset, start a fresh record */
    RP2ATU_C0_AT(RU_C0_START);
    /* the watchdog block survives a watchdog reset: an enable left from an earlier firmware must not fire */
    watchdog_disable();
    ws2812_init();
    ws2812_set(WS2812_LEVEL * 3u / 2u, WS2812_LEVEL * 3u / 2u, 0); /* yellow until the machine starts */
    bool clock_ok = board_clock_set(RP2ATU_SYS_KHZ);
    if (!clock_ok)
        (void)board_clock_set(200000u);

    /* core 1 early (clk_peri is final now): stdio/USB CDC, UART0 terminal; it shows the card from the first frame */
    ru_cga_card_init(&card);
    (void)ru_spsc_init(&key_ring, key_buf, sizeof key_buf);
    (void)ru_spsc_init(&con_ring, con_buf, sizeof con_buf);
    const term_core1_link_t link = {&card,      &key_ring, &con_ring, &reset_req, &con_ready, RP2ATU_TEST_MODE != 0,
                                    &stall_core0, &rtc_req};
    usb_msc_glue_init(); /* U5: the LUN (no medium) before core 1 starts TinyUSB */
    board_wdog_core1_stack_fill(); /* core 1's stack high-water mark (USB line) */
    term_core1_launch(&link);

    /* from here on both cores must show progress (board_wdog.h) */
    board_wdog_start();
    con_printf("\r\nrp2at-uart %s (build %s) core 0\r\n", RP2ATU_VERSION, RP2ATU_BUILD_ID);
    char wd_line[200];
    const bool wd_reset = board_wdog_last(wd_line, sizeof wd_line);
    if (wd_reset)
        con_printf("RP2ATU: watchdog reset - %s\r\n", wd_line);
#if RP2ATU_TEST_MODE
    con_printf("RP2ATU: test mode\r\n");
#endif
    {
        unsigned div;
        uint32_t fl = board_clock_flash_hz(&div);
        con_printf("RP2ATU: clock %lu MHz%s, core %u mV, flash SCK %lu MHz (sys/%u)\r\n",
                   (unsigned long)(board_clock_khz() / 1000u), clock_ok ? "" : " (requested clock refused)",
                   board_clock_vreg_mv(), (unsigned long)(fl / 1000000u), div);
    }
    ru_board_info_clear(&rp2atu_board_info);
    rp2atu_board_info.sys_khz = board_clock_khz();
    RP2ATU_C0_AT(RU_C0_QSPI);
    if (!qspi_start()) {
#if RP2ATU_TEST_MODE
        con_printf("[exit %d]\r\n", EXIT_PSRAM);
#endif
        rp2atu_exit_code = EXIT_PSRAM;
        led_bind();
        ru_led_fatal(RU_LED_FATAL_PSRAM, now_ms());
        halt();
    }

    /* guest memory: the PSRAM behind the cache, guest address = PSRAM address */
    const cache_config_t ccfg = {
        .line_size = CACHE_LINE,
        .line_count = CACHE_LINES,
        .data = cache_data,
        .tags = cache_tags,
        .dirty = cache_dirty,
        .lru = cache_lru,
        .backend = ru_psram_backend(),
    };
    if (!cache_init(&cache, &ccfg))
        fail("cache_init");

    /* the machine: CGA text card (VRAM in SRAM, initialised before core 1's launch), RAM + 6 MB extended memory over
     * the cache bus */
    machine_membus_t bus;
    machine_membus_from_cache(&bus, &cache);
    const machine_config_t cfg = {MACHINE_AT_EXT_DEFAULT, ru_cga_card_video(&card)};
    if (!machine_init_bus(&machine, &cfg, &bus, rp2at_bios_rom))
        fail("machine_init_bus");
    uint32_t floppy_size = (uint32_t)(ru_floppy_image_end - ru_floppy_image);
    if (!blockdev_mem_init(&floppy, ru_floppy_image, floppy_size))
        fail("floppy (blockdev_mem_init)");
    machine_attach_drive(&machine, 0, blockdev_mem_dev(&floppy));
    machine_set_debug_port(&machine, debug_char, NULL);
    bios_init(&bios, &machine);
    machine_set_key_delay(&machine, true);
    /* the settings (interactive build; the test build always uses the defaults and never reads the sector) */
#if RP2ATU_TEST_MODE
    settings_defaults(&settings);
#else
    con_printf("RP2ATU: settings: %s\r\n", settings_load_name(settings_flash_load(&settings)));
#endif
    bios_set_settings(&bios, &settings);
    if (wd_reset) { /* the terminal shows it too (row 25, 3 s before the machine starts; the POST clears it) */
        const ru_crumbs_t *lc = board_wdog_last_rec();
        char note[81];
        snprintf(note, sizeof note, "WATCHDOG RESET - core 0: %s, core 1: %s, USB irqs %lu",
                 ru_crumb_c0_name(lc->c0_at), ru_crumb_c1_name(lc->c1_at), (unsigned long)lc->usb_irqs);
        bios_hdd_save_note(&bios, note);
        const uint32_t t0 = now_ms();
        while (now_ms() - t0 < 3000u)
            rp2atu_wd_poll();
        bios_hdd_save_note(&bios, "");
    }
    /* C: (U3 task 5): store + cache, attached by the state (needs bios.settings for "Hard Disk C:") */
    RP2ATU_C0_AT(RU_C0_HDD_OPEN);
    hdd_open();
    hdd_attach();
    /* B: (U5 task 6): the program flash region, first start = erase-all + empty disk (blocking, once per board) */
    RP2ATU_C0_AT(RU_C0_B_OPEN);
    b_open();
    b_attach();
    if (!RP2ATU_TEST_MODE) { /* the USB hand-over (setup actions; the test build has no setup and no medium): C: only
                              * when its store is open, B: only when READY */
        const ru_usbx_mem_t mem = {usb_mem_read, usb_mem_write, usb_mem_release, NULL};
        ru_usbx_init(&usbx, &usb_msc_glue_msc, hdd_on ? &hdd_cache : NULL, b_ready() ? &bdrv : NULL, &mem);
        usbx_on = true;
    }
    /* U6a: the battery clock's bus (recovery + I2C1); the chip is read right before the power-on (rtclock_start) */
    rtc_i2c_init();
    rtclock_init(&rtc, rtc_i2c_bus());
    rtclock_set_read_only(&rtc, RTC_READ_ONLY); /* the test build only reads (RP2ATU_TEST_RTC_WRITE: it writes) */
    machine_set_post_window_hook(&machine, post_window_hook, NULL);
    {
        const bios_platform_t plat = {.post_wait = plat_post_wait,
                                      .save = plat_save,
                                      .restart = plat_restart,
                                      .board = &rp2atu_board_info,
                                      .floppy_src = "flash",
                                      .hdd_state = plat_hdd_state,
                                      .hdd_sync_request = plat_hdd_sync_request,
                                      .hdd_erase_begin = hdd_on ? plat_hdd_erase_begin : NULL,
                                      .hdd_erase_progress = hdd_on ? plat_hdd_erase_progress : NULL,
                                      .bdrive_state = b_on ? plat_bdrive_state : NULL,
                                      .bdrive_sync_request = b_on ? plat_bdrive_sync_request : NULL,
                                      .usb_export_available = usbx_on ? plat_usb_available : NULL,
                                      .usb_export_begin = usbx_on ? plat_usb_begin : NULL,
                                      .usb_export_status = usbx_on ? plat_usb_status : NULL,
                                      .usb_export_key = usbx_on ? plat_usb_key : NULL,
                                      .rtc_state = plat_rtc_state};
        bios_set_platform(&bios, &plat);
    }
    /* setup field "Speaker LED" */
    ru_spkled_init(&spkled, settings_speaker_led(&settings));
    machine_set_speaker_hook(&machine, speaker_hook, NULL);
    con_printf("RP2ATU: AT 80286, 640 KB + %lu KB, cache %lu KB / %u B lines / 2-way, A: %lu KB in flash "
               "(write-protected)\r\n",
               (unsigned long)(MACHINE_AT_EXT_DEFAULT / 1024u), (unsigned long)(CACHE_SIZE / 1024u), CACHE_LINE,
               (unsigned long)(floppy_size / 1024u));

#if RP2ATU_TEST_MODE
    /* the start lines wait in the ring until the CDC terminal is there (core 1: DTR, at most 2 s); meanwhile the
     * guest's output must not stall in a full ring */
    RP2ATU_C0_AT(RU_C0_CON_WAIT);
    while (!con_ready)
        rp2atu_wd_poll();
#endif

    /* U6a: the battery clock - read as late as possible, so the CMOS clock starts close to the DS3231's second; without
     * an answer no I2C access follows */
    RP2ATU_C0_AT(RU_C0_RTC);
    {
        const uint64_t t0 = time_us_64();
        (void)rtclock_start(&rtc, &machine);
        const uint32_t us = (uint32_t)(time_us_64() - t0);
        char rtc_line[64];
        rtclock_describe(&rtc, rtc_line, sizeof rtc_line);
        con_printf("RP2ATU: RTC %s\r\n", rtc_line);
        con_printf("RP2ATU: rtc start %lu us, I2C %lu Hz, %s%s\r\n", (unsigned long)us,
                   (unsigned long)rtc_i2c_stats()->baud_hz, rtc.read_only ? "read-only" : "read/write",
                   rtc_i2c_stats()->recoveries != 0u ? ", bus recovered" : "");
    }

    /* a fresh time base right before power-on */
    rt_init(&rt, &machine, now_us, NULL);
    machine_reset(&machine);
    uint64_t boot_us = time_us_64();
    uint64_t dev0 = machine_device_time(&machine);
    uint64_t cyc0 = machine_cycles(&machine);
    led_bind(); /* yellow off: the state machine's colour (dark) */
#if RP2ATU_PCPROF
    ru_pcprof_start(board_clock_khz() * 1000u, 5000u);
#endif

    for (;;) {
        rp2atu_core0_loops++;
        rp2atu_crumbs.c0_loops = rp2atu_core0_loops;
        RP2ATU_C0_AT(RU_C0_RT);
        rt_step(&rt, RT_SLICE);
        RP2ATU_C0_AT(RU_C0_KEYS);
        bios_poll(&bios); /* the end of a POST/BEL beep */
        /* keys from core 1: only while the machine's queue has room for a whole key sequence */
        uint8_t code;
        while (machine_key_space(&machine) >= TERM_CORE1_KEY_ROOM && ru_spsc_pop(&key_ring, &code))
            (void)machine_key(&machine, code);
        /* U6a: DOS set the clock - into the DS3231 (~2 ms of I2C), before C:'s tick (a long step would age it) */
        if (rtclock_pending(&rtc))
            rtc_poll_now();
        if (rtc_req) { /* CDC "rtc" (core 1's request) */
            rtc_req = 0u;
            rtc_cdc_answer();
        }
        /* C: one step of the cache (at most one NOR operation); none after the F10 restart's flush */
        RP2ATU_C0_AT(RU_C0_C_TICK);
        if (hdd_on && restart_req == 0u)
            hdd_cache_tick(&hdd_cache, time_us_64());
        RP2ATU_C0_AT(RU_C0_MSC);
        /* U5: the LUN's mailbox (one job at most; also outside a hand-over - it answers aborted jobs), then the
         * hand-over's state machine */
        (void)ru_msc_service(&usb_msc_glue_msc);
        if (usbx_on) {
            RP2ATU_C0_AT(RU_C0_USBX);
            ru_usbx_tick(&usbx, time_us_64());
            rp2atu_crumbs.usbx_state = usbx.state;
            usb_track();
        }
        RP2ATU_C0_AT(RU_C0_B_TICK);
        /* B: one step of its cache (at most one program flash erase, core 1 parked meanwhile) - frozen during a
         * hand-over (its write-back job / pre-erases would stop core 1 while the PC is connected) */
        if (b_ready() && restart_req == 0u && !(usbx_on && ru_usbx_b_frozen(&usbx)))
            hdd_cache_tick(&bdrv.hc, time_us_64());
        if (reset_req && usbx_on && ru_usbx_active(&usbx) && !ru_usbx_restart_due(&usbx)) {
            /* Ctrl+] b during a hand-over: refused - B:'s changes live only in the PSRAM buffer until SAVING, and the
             * export must end through its page (Esc) */
            reset_req = 0u;
            rp2atu_usb_resets_refused++;
            con_printf("RP2ATU: Ctrl+] b/s refused - a USB hand-over runs (Esc on its setup page ends it)\r\n");
        }
        if (reset_req || usb_restart_req) { /* Ctrl+] b/s or the end of a hand-over: as at power-on (new time base;
                                             * keys typed before it are dropped); USB/CDC stay connected */
            const bool to_setup = reset_req == TERM_CORE1_RESET_SETUP;
            reset_req = 0u;
            usb_restart_req = 0u;
            rp2atu_resets++;
            rtc_poll_now(); /* U6a: a set just made is not lost */
            RP2ATU_C0_AT(RU_C0_FLUSH_C);
            hdd_flush_for_restart(); /* blocking, the machine stands */
            RP2ATU_C0_AT(RU_C0_FLUSH_B);
            b_flush_for_restart();   /* U5: B: as well */
            RP2ATU_C0_AT(RU_C0_RESET);
            if (usbx_on && ru_usbx_restart_due(&usbx))
                usb_end(); /* the hand-over ends with this restart (-> OFF) */
            if (!RP2ATU_TEST_MODE) {
                hdd_stats_line("reset");
                b_stats_line("reset");
                usb_stats_line("reset");
                rtc_stats_line();
                if (wd_reset) /* repeated: the CDC may have had no listener at the start */
                    con_printf("RP2ATU: last watchdog reset - %s\r\n", wd_line);
            }
            hdd_attach(); /* an erase in the setup may have changed the state */
            b_attach();
            ru_spsc_clear(&key_ring);
#if RP2ATU_TEST_MODE
            hold_n = 0; /* the "[exit N]" parser starts over (no Ctrl+] in the test build - kept consistent) */
#endif
            if (to_setup) { /* Ctrl+] s / CDC "setup": the POST opens the setup page at once */
                bios_request_setup(&bios);
                con_printf("RP2ATU: restart into the BIOS setup\r\n");
            }
            rt_init(&rt, &machine, now_us, NULL);
            machine_reset(&machine);
        }
        if (restart_req == 1u) { /* setup F10: flush, let an erase in flight end, then the watchdog reboot */
            restart_req = 2u;
            rtc_poll_now(); /* U6a: write a pending clock set */
            RP2ATU_C0_AT(RU_C0_F10);
            hdd_flush_for_restart();
            b_flush_for_restart(); /* U5: B:'s erases are synchronous - nothing in flight afterwards */
            if (hdd_on) {
                const uint32_t t0 = time_us_32();
                while (hdd_nor_erasing(&hdd_store) && time_us_32() - t0 < RESTART_ERASE_WAIT_US)
                    (void)hdd_nor_step(&hdd_store); /* polls the erase in flight (starts nothing new while it runs) */
            }
            board_wdog_reboot(RESTART_DELAY_MS); /* stops the feeding first (a polled watchdog never fires) */
        }
        if (stall_core0) { /* RP2ATU_WD_TEST: Ctrl+] W - the watchdog must reset the board within 8 s */
            RP2ATU_C0_AT(RU_C0_STALL_TEST);
            for (;;)
                tight_loop_contents();
        }
        if ((rp2atu_core0_loops % LED_TICK_EVERY) == 0u)
        {
            RP2ATU_C0_AT(RU_C0_LED);
            rp2atu_wd_poll(); /* the main loop's feed point (both cores progress) */
            hdd_led_update();
            b_led_update();
            const uint32_t t = now_ms();
            ru_led_speaker(ru_spkled_lit(&spkled, t)); /* the minimum time ends without a hook call */
            ru_led_tick(t);
        }
#if RP2ATU_TEST_MODE
        if (rp2atu_exit_code >= 0) {
            rp2atu_exit_ms = (uint32_t)((time_us_64() - boot_us) / 1000u) | 1u;
            rtc_poll_now(); /* RP2ATU_TEST_RTC_WRITE: a set not yet written (read-only: counted as suppressed) */
            hdd_flush_for_restart(); /* RP2ATU_TEST_HDD: nothing unsaved before the board idles */
            b_flush_for_restart();
#if RP2ATU_PCPROF
            ru_pcprof_stop();
            ru_pcprof_dump(con_printf);
#endif
            print_stats(boot_us, dev0, cyc0);
            halt(); /* the machine stops; USB stays */
        }
#else
        (void)boot_us;
        (void)dev0;
        (void)cyc0;
        (void)print_stats;
        /* a completed sync pass that wrote, erased or failed something: one console line with the counters (USB CDC
         * only, never the terminal) - empty passes (the sync request of every POST) print nothing */
        if (hdd_on && hdd_cache.st.passes != hdd_passes_shown && !hdd_cache_unsynced(&hdd_cache)) {
            hdd_passes_shown = hdd_cache.st.passes;
            hdd_cache_stats_t hs;
            hdd_cache_stats(&hdd_cache, &hs);
            const uint32_t work = hs.lines_written + hs.erases + hs.job_errors; /* monotonic counters */
            if (work != hdd_work_shown) {
                hdd_work_shown = work;
                hdd_stats_line("synced");
            }
        }
        /* the same for B: */
        if (b_ready() && bdrv.hc.st.passes != b_passes_shown && !hdd_cache_unsynced(&bdrv.hc)) {
            b_passes_shown = bdrv.hc.st.passes;
            hdd_cache_stats_t bs;
            hdd_cache_stats(&bdrv.hc, &bs);
            const uint32_t work = bs.lines_written + bs.erases + bs.job_errors;
            if (work != b_work_shown) {
                b_work_shown = work;
                b_stats_line("synced");
            }
        }
#endif
    }
}
