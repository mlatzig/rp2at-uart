/* ds3231.h - the DS3231 battery clock. Pure core: the chip is reached through ds3231_bus_t (board: I2C1, rtc_i2c.c;
 * host and tests: ds3231_sim.h). Host-testable C11, no globals.
 *
 * Registers 00h-06h: seconds, minutes, hours, day of week, date, month (bit 7 = century: years 2100-2199), year 00-99,
 * all BCD. ds3231_write_time writes 24-hour mode (hours bit 6 = 0) and the day of week 1-7 with 1 = Sunday (as the
 * CMOS, ds3231_weekday); reading also understands 12-hour mode (bit 6 = 1, bit 5 = PM, hours 1-12) and accepts any day
 * of week 1-7. 0Eh control: bit 7 EOSC (1 = the oscillator stops on battery). 0Fh status: bit 7 OSF (the oscillator
 * stopped since it was last cleared: the time is invalid). ds3231_write_time clears both where set. 11h/12h:
 * temperature (signed degrees, bits 7-6 of 12h = quarters). Range: years DS3231_YEAR_MIN-DS3231_YEAR_MAX. */
#ifndef RP2ATU_DS3231_H
#define RP2ATU_DS3231_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/cmos.h"

#define DS3231_ADDR 0x68u          /* 7-bit I2C address */
#define DS3231_REG_TIME 0x00u      /* 00h-06h */
#define DS3231_TIME_REGS 7u
#define DS3231_REG_CONTROL 0x0Eu
#define DS3231_REG_STATUS 0x0Fu
#define DS3231_REG_TEMP 0x11u      /* 11h/12h */
#define DS3231_REGS 0x13u          /* 00h-12h */
#define DS3231_CONTROL_EOSC 0x80u
#define DS3231_STATUS_OSF 0x80u
#define DS3231_YEAR_MIN 2000u
#define DS3231_YEAR_MAX 2199u

/* Register transfers of n (1..DS3231_REGS) bytes from/to reg, reg + 1, ...; false = no ACK, bus error or timeout. */
typedef struct {
    bool (*read)(void *ctx, uint8_t reg, uint8_t *buf, unsigned n);
    bool (*write)(void *ctx, uint8_t reg, const uint8_t *buf, unsigned n);
    void *ctx;
} ds3231_bus_t;

typedef enum {
    DS3231_OK = 0,
    DS3231_NO_DEVICE, /* a transfer failed; *t untouched */
    DS3231_OSF,       /* the oscillator stopped (status bit 7): the time is invalid; *t holds the decoded registers */
    DS3231_INVALID    /* OSF clear, but the registers are no valid date/time; *t holds the decoded registers */
} ds3231_status_t;

/* Day of week 1-7, 1 = Sunday (Sakamoto), for a valid Gregorian date. */
uint8_t ds3231_weekday(unsigned year, unsigned month, unsigned day);
/* Registers 00h-06h -> *t (always filled); true if they hold a valid date/time (BCD digits, ranges, day of week 1-7,
 * day within the month, Gregorian leap years). */
bool ds3231_decode(const uint8_t r[DS3231_TIME_REGS], cmos_time_t *t);
/* *t -> registers 00h-06h (24-hour mode, day of week ds3231_weekday, century bit); false (r untouched) for a year
 * outside DS3231_YEAR_MIN-MAX or no valid date/time. */
bool ds3231_encode(const cmos_time_t *t, uint8_t r[DS3231_TIME_REGS]);
/* true if the status register can be read (the chip answers). */
bool ds3231_probe(const ds3231_bus_t *bus);
/* One read of 00h-06h, one of 0Fh. OSF wins over invalid registers. */
ds3231_status_t ds3231_read_time(const ds3231_bus_t *bus, cmos_time_t *t);
/* Writes 00h-06h, then clears EOSC (0Eh) and OSF (0Fh) where set (read-modify-write, other bits kept; no write if
 * already clear). false for a time ds3231_encode refuses (nothing sent) or a failed transfer. */
bool ds3231_write_time(const ds3231_bus_t *bus, const cmos_time_t *t);
/* Temperature in quarter degrees Celsius (signed). false on a failed transfer. */
bool ds3231_temperature(const ds3231_bus_t *bus, int16_t *quarter_c);

#endif
