#ifndef RP2ATU_LED_H
#define RP2ATU_LED_H

#include <stdint.h>

/* Status LED of rp2at-uart: a state machine in the core, shown by the port (one LED, global state, not thread-safe).
 *
 * States, priority from high to low (colour on the board):
 *   RU_LED_FATAL  red, only while a fatal blink code runs (its pulses)
 *   RU_LED_WRITE  blue   flash/NOR erase/program/sync running
 *   RU_LED_READ   blue   flash/NOR read running (read and write look alike)
 *   RU_LED_DRIVE  blue   a drive access (A:, from U3 C:) runs or ended less than RU_LED_DRIVE_MIN_MS ago
 *   RU_LED_DIRTY  blue   data not yet in the flash (on = unsaved data)
 *   RU_LED_SPEAKER white the PC speaker sounds (ru_led_speaker; the caller keeps it lit >= 50 ms)
 *   RU_LED_ALERT  orange, only while a warning blink code runs (its pulses); the system runs on
 *   RU_LED_OFF    dark = safe to power off
 *
 * Fatal hardware error: ru_led_fatal(kind) blinks `kind` red pulses (RU_LED_PULSE_MS on / off), then RU_LED_PAUSE_MS
 * dark, again and again, replacing all other states until ru_led_fatal(RU_LED_FATAL_NONE). Codes: 1 PSRAM, 2 NOR,
 * 3 Pico flash/XIP, 4 other start-up failure. Warning: ru_led_alert(kind) does the same in orange, below the file
 * states: 1 USB not enumerated, 2 UART error, 3 QSPI fallback (safe speed). The port calls ru_led_tick(now_ms) from
 * its main loop (never blocking).
 *
 * The port hook (ws2812_led_hook, installed with ru_led_bind) is called only when the shown state changes. Without a
 * hook (the host) the state is only kept and counted (ru_led_stats). */

typedef enum {
    RU_LED_OFF = 0,
    RU_LED_READ,
    RU_LED_WRITE,
    RU_LED_DIRTY,
    RU_LED_FATAL,     /* red, only while a fatal blink code runs (its pulses; between them RU_LED_OFF) */
    RU_LED_ALERT,     /* the pulses of an alert blink code (below the file states; between them OFF) */
    RU_LED_DRIVE,     /* drive access incl. its minimum visible time (below WRITE/READ, above DIRTY) */
    RU_LED_SPEAKER,   /* PC speaker tone (below the blue states, above ALERT) */
    RU_LED_STATES
} ru_led_state_t;

/* Fatal error kinds = number of red pulses: PSRAM and NOR. */
typedef enum {
    RU_LED_FATAL_NONE = 0,
    RU_LED_FATAL_PSRAM = 1,   /* PSRAM self test at start-up failed */
    RU_LED_FATAL_NOR = 2,     /* NOR not found (ID) at start-up */
    RU_LED_FATAL_FLASH = 3,   /* Pico flash / XIP (reserved for later) */
    RU_LED_FATAL_INIT = 4,    /* any other start-up failure (rp2at-uart U1: cache, machine, floppy set-up) */
    RU_LED_FATAL_MAX = 9
} ru_led_fatal_t;

/* Alert kinds = number of orange pulses of the alert blink code. An alert is no fatal error - the system runs on: it
 * shows only while no file state does (READ/WRITE/DIRTY win); its pulses use the state RU_LED_ALERT, the same timing as
 * the fatal code. A fatal code wins over it. RU_LED_ALERT_NONE ends it. */
typedef enum {
    RU_LED_ALERT_NONE = 0,
    RU_LED_ALERT_USB = 1,    /* USB not enumerated 5 s after the start */
    RU_LED_ALERT_UART = 2,   /* UART error (reserved, from U1) */
    RU_LED_ALERT_QSPI = 3,   /* QSPI fallback: the PSRAM failed its start-up test at normal speed and runs at safe
                              * speed (U2, rp2atu/qspi_level.h) */
    RU_LED_ALERT_MAX = 9
} ru_led_alert_t;

#define RU_LED_PULSE_MS 250u
#define RU_LED_DRIVE_MIN_MS 30u   /* a drive access stays visible this long (counted from the first tick after its end) */
#define RU_LED_PAUSE_MS 1500u

typedef void (*ru_port_led_fn)(void *ctx, ru_led_state_t state);

typedef struct {
    uint32_t changes;                  /* calls of the hook (= changes of the shown state) */
    uint32_t entered[RU_LED_STATES];   /* how often each state was entered */
} ru_led_stats_t;

/* Clears all state and the hook (host tests: other suites leave a drive access lingering). */
void ru_led_reset(void);
/* Installs the port's hook (NULL: none) and resets the statistics; the state (accesses, dirty sources, a blink code)
 * stays - a port may bind after a dirty source was added. The hook is called once at once with the current state. */
void ru_led_bind(ru_port_led_fn fn, void *ctx);
/* A NOR access begins / ends (write != 0: erase/program/sync, else a read; begin and end with the same kind). Nesting
 * is counted. */
void ru_led_access_begin(int write);
void ru_led_access_end(int write);
/* A drive access (INT 13h transfer on A:/C:) begins / ends; nesting is counted. After the last end the state stays
 * RU_LED_DRIVE for RU_LED_DRIVE_MIN_MS, measured from the next ru_led_tick (so a single sector read is seen). */
void ru_led_drive_begin(void);
void ru_led_drive_end(void);
/* The PC speaker sounds (1) or not (0): state RU_LED_SPEAKER. The caller applies the 50 ms minimum (speaker_led.h). */
void ru_led_speaker(int on);
/* Dirty sources: +1 / -1 (one per storage driver that has unsaved data or a mutating call running). */
void ru_led_dirty_add(int delta);
/* Starts (kind 1..RU_LED_FATAL_MAX) or ends (RU_LED_FATAL_NONE) the red blink code; now_ms = the pattern's start. */
void ru_led_fatal(ru_led_fatal_t kind, uint32_t now_ms);
ru_led_fatal_t ru_led_fatal_kind(void);
/* Starts (kind 1..RU_LED_ALERT_MAX) or ends (RU_LED_ALERT_NONE) the alert blink code (above). */
void ru_led_alert(ru_led_alert_t kind, uint32_t now_ms);
ru_led_alert_t ru_led_alert_kind(void);
/* Advances the blink codes (fatal and alert; no effect without one). */
void ru_led_tick(uint32_t now_ms);
/* 1 if the blink code shows red `t_ms` after its start (pure; one cycle = 2 * kind * PULSE + PAUSE). */
int ru_led_blink_on(unsigned kind, uint32_t t_ms);
/* The state the hook last got. */
ru_led_state_t ru_led_state(void);
const ru_led_stats_t *ru_led_stats(void);
const char *ru_led_state_name(ru_led_state_t s);

#endif
