/* rp2at-uart bench: console over USB-CDC (UART0 GP12/GP13 is the CH340 measurement line, no stdio there). */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "rp2atu/port/bench.h"
#include "rp2atu/port/bench_nor.h"
#include "rp2atu/port/bench_psram.h"
#include "rp2atu/port/board_clock.h"
#include "hardware/clocks.h"
#include "hardware/watchdog.h"
#include "pico/bootrom.h"
#include "pico/stdlib.h"
#include "pico/unique_id.h"
#include "rp2atu/args.h"
#include "rp2atu/led.h"
#include "rp2atu/port/ws2812.h"
#include "rp2atu/version.h"
#include "build_id.h"

#define MAX_GROUPS 16
#define LINE_MAX_LEN 120
#define MAX_ARGS 20

static const bench_cmd_t *groups[MAX_GROUPS];
static unsigned group_counts[MAX_GROUPS];
static unsigned group_n;

void bench_register(const bench_cmd_t *cmds, unsigned n)
{
    if (group_n < MAX_GROUPS) {
        groups[group_n] = cmds;
        group_counts[group_n] = n;
        group_n++;
    }
}

void bench_ok(const char *fmt, ...)
{
    va_list ap;
    printf("ok: ");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}

void bench_fail(const char *fmt, ...)
{
    va_list ap;
    printf("FAIL: ");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}

static void cmd_help(void)
{
    printf("  h               this help\n");
    printf("  i               system clock, board, flash size, unique id\n");
    printf("  reset           watchdog reset (the USB console reconnects)\n");
    printf("  boot            reboot into the BOOTSEL loader\n");
    for (unsigned g = 0; g < group_n; g++)
        for (unsigned k = 0; k < group_counts[g]; k++)
            printf("  %-15s %s\n", groups[g][k].name, groups[g][k].help);
    bench_ok("help");
}

static void cmd_info(void)
{
    char id[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
    pico_get_unique_board_id_string(id, sizeof id);
    bench_ok("clk_sys %lu board %s flash %u id %s", (unsigned long)clock_get_hz(clk_sys), RU_BOARD_NAME,
             (unsigned)PICO_FLASH_SIZE_BYTES, id);
}

static void dispatch(char *line)
{
    char *argv[MAX_ARGS];
    int argc = ru_args_split(line, argv, MAX_ARGS);
    if (argc == 0)
        return;
    if (strcmp(argv[0], "h") == 0) {
        cmd_help();
    } else if (strcmp(argv[0], "i") == 0) {
        cmd_info();
    } else if (strcmp(argv[0], "reset") == 0) {
        bench_ok("reset (watchdog; the console comes back after the start-up)");
        fflush(stdout);
        sleep_ms(100); /* let USB-CDC send the line */
        watchdog_reboot(0, 0, 100);
        for (;;)
            tight_loop_contents();
    } else if (strcmp(argv[0], "boot") == 0) {
        bench_ok("boot (BOOTSEL)");
        fflush(stdout);
        sleep_ms(100);
        reset_usb_boot(0, 0);
    } else {
        for (unsigned g = 0; g < group_n; g++)
            for (unsigned k = 0; k < group_counts[g]; k++)
                if (strcmp(argv[0], groups[g][k].name) == 0) {
                    groups[g][k].fn(argc, argv);
                    return;
                }
        bench_fail("unknown command %s", argv[0]);
    }
}

int main(void)
{
    /* the watchdog block survives a watchdog reset: an enable left from `reset` must not fire again */
    watchdog_disable();
    bench_led_start(); /* yellow until USB is mounted */
    bench_led_register();
    bench_uart_register();
    bench_clock_register();
    bench_vt_register();
    bench_flash_register();
    bench_rtc_register();
    /* System clock (RP2ATU_SYS_KHZ, default 200000) with voltage, clk_peri = clk_sys; before stdio_init_all (USB runs
     * from pll_usb, clk_usb is not touched). Only the UART hook (no-op before `u baud`); the PSRAM hook
     * comes with bench_psram_init. */
    if (!board_clock_set(RP2ATU_SYS_KHZ))
        board_clock_set(200000);
    stdio_init_all();
    bench_psram_init();
    bench_nor_init();
    for (int i = 0; i < 2000 && !stdio_usb_connected(); i++) {
        bench_led_poll();
        sleep_ms(1);
    }
    /* version + build ID (build date) like rp2atu - no __TIME__: a rebuild on the same day is byte-identical */
    printf("\nrp2at-uart bench %s (build %s)\n", RP2ATU_VERSION, RP2ATU_BUILD_ID);
    /* PSRAM check once after USB is up (<= 2 s wait above): ID + short memory test, red code 1 on failure */
    if (!bench_psram_start_check())
        ru_led_fatal(RU_LED_FATAL_PSRAM, to_ms_since_boot(get_absolute_time()));
    /* NOR like the firmware: ID + read check (read only); a PSRAM fatal code already running keeps the LED */
    if (!bench_nor_start_check() && ru_led_fatal_kind() == RU_LED_FATAL_NONE)
        ru_led_fatal(RU_LED_FATAL_NOR, to_ms_since_boot(get_absolute_time()));

    char line[LINE_MAX_LEN];
    unsigned len = 0;
    for (;;) {
        bench_led_poll();
        int ch = getchar_timeout_us(1000);
        if (ch == PICO_ERROR_TIMEOUT)
            continue;
        if (ch == '\r' || ch == '\n') {
            printf("\n");
            line[len] = '\0';
            len = 0;
            dispatch(line);
        } else if (ch == 0x08 || ch == 0x7F) {
            if (len > 0) {
                len--;
                printf("\b \b");
            }
        } else if (ch >= 0x20 && ch < 0x7F && len < LINE_MAX_LEN - 1) {
            line[len++] = (char)ch;
            putchar(ch);
        }
        fflush(stdout);
    }
}
