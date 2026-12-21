#ifndef RP2ATU_PORT_BENCH_H
#define RP2ATU_PORT_BENCH_H

/* Bench command registry. Every answer ends with exactly one "ok: ..." or "FAIL: ..." line (tools/uartctl.py waits
 * for it). */

typedef void (*bench_fn)(int argc, char **argv);
typedef struct {
    const char *name;
    bench_fn fn;
    const char *help;
} bench_cmd_t;

void bench_register(const bench_cmd_t *cmds, unsigned n); /* up to 16 groups */
void bench_ok(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   /* prints "ok: ..." + "\n" */
void bench_fail(const char *fmt, ...) __attribute__((format(printf, 1, 2))); /* prints "FAIL: ..." + "\n" */

/* status LED (bench_led.c): start = yellow from the first statement of main; poll never blocks */
void bench_led_start(void);
void bench_led_poll(void);
void bench_led_register(void);

/* bench_uart.c: group u (UART0 on GP12/GP13 = CH340 measurement line) */
void bench_uart_register(void);

/* UART0 initialised at the current baud (default 921600) if `u baud` has not done it yet */
void bench_uart_ensure_init(void);

/* bench_vt.c: group v (terminal demo / key log on UART0) */
void bench_vt_register(void);

/* bench_clock.c: group c (system clock 200/252 MHz, core voltage, chip temperature) */
void bench_clock_register(void);

/* bench_flash.c: group f (program-flash erase/program/re-program timing and core-1 lockout cost, U5; writes only the
 * test area 1C0000h-1FEFFFh, needs `yes`) */
void bench_flash_register(void);

/* bench_rtc.c: group r (U6a: DS3231 on I2C1 GP10/GP11 - read, raw registers, set with `yes`) */
void bench_rtc_register(void);

#endif
