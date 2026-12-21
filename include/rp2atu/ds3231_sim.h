/* ds3231_sim.h - a simulated DS3231 behind ds3231_bus_t: the host runner's --rtc and the unit tests.
 * Only the register file 00h-12h - the clock stands (no oscillator: what was written is read back, so a test can
 * compare exactly). Status 0Fh: OSF (bit 7) and the alarm flags A2F/A1F (bits 1-0) can only be cleared by a write
 * (writing 1 keeps the old value), BSY (bit 2) is read-only; 11h/12h (temperature) ignore writes. A transfer of 0
 * bytes or beyond 12h fails, as does every transfer while present is false (no ACK).
 *
 * Text form (the --rtc file): the 19 registers 00h-12h as two-digit hex numbers separated by blanks, then a newline,
 * e.g. "05 03 14 06 20 11 26 00 00 00 00 00 00 00 1C 08 00 19 00\n" = 2026-11-20 14:03:05, Friday, OSF clear, 25 C. */
#ifndef RP2ATU_DS3231_SIM_H
#define RP2ATU_DS3231_SIM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rp2atu/ds3231.h"

#define DS3231_SIM_TEXT_MAX (DS3231_REGS * 3u + 1u) /* 19 x "XX " (the last blank is the newline) + NUL */

typedef struct {
    uint8_t reg[DS3231_REGS];
    bool present;           /* false: every transfer fails */
    bool dirty;             /* a write transfer succeeded since init (the caller clears it after saving) */
    uint32_t reads, writes; /* successful transfers */
    uint32_t fails;         /* refused transfers */
} ds3231_sim_t;

/* Power-on state of a new chip: 2000-01-01 00:00:00, day of week 1, control 1Ch, status 88h (OSF, EN32kHz), 25 C;
 * present, counters 0, not dirty. */
void ds3231_sim_init(ds3231_sim_t *s);
/* The bus of s. */
void ds3231_sim_bus(ds3231_sim_t *s, ds3231_bus_t *bus);
/* Registers from the text form (blanks, tabs, CR, LF between the numbers; exactly 19 numbers of two hex digits, any
 * case). false (registers untouched) for anything else. Counters and dirty stay. */
bool ds3231_sim_load_text(ds3231_sim_t *s, const char *text);
/* The text form into buf (n >= DS3231_SIM_TEXT_MAX; shorter: truncated). */
void ds3231_sim_save_text(const ds3231_sim_t *s, char *buf, size_t n);

#endif
