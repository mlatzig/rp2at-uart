/* rtc_i2c.h - I2C1 of the RP2040 on GP10 (SDA) / GP11 (SCL) (JP8 of the author's RP2040-Zero board, pull-ups R5/R4 4.7
 * kOhm on the board and on the module) at 100 kHz as the DS3231's bus (ds3231_bus_t, U6a). The pads' own pull-ups are
 * ON (design decision: without a module the lines do not float, a missing chip is a clean NACK also on a board without
 * R4/R5). Every transfer has a time limit (RTC_I2C_TIMEOUT_US + RTC_I2C_BYTE_US per byte), so a missing module or a
 * bus held low costs a few ms and counts as "no answer". Bus recovery (the DS3231 is not reset with the RP2040): at
 * init and after a timeout, if SDA is held low, up to 9 SCL clocks and a STOP by hand (GPIO), then I2C1 from reset
 * (i2c_init). rtc_i2c_init sets the divider again when clk_peri changed since the set-up (bench `c 200|252`). Core 0
 * only, thread mode (start, main loop, the POST window hook), never from an interrupt or core 1. */
#ifndef RP2ATU_PORT_RTC_I2C_H
#define RP2ATU_PORT_RTC_I2C_H

#include <stdint.h>

#include "rp2atu/ds3231.h"

#define RU_RTC_SDA_PIN 10u
#define RU_RTC_SCL_PIN 11u
#define RTC_I2C_HZ 100000u
#define RTC_I2C_TIMEOUT_US 2000u
#define RTC_I2C_BYTE_US 200u

/* counters of the port (since the start) */
typedef struct {
    uint32_t transfers;   /* register reads/writes started (bus_read / bus_write) */
    uint32_t nacks;       /* failed with an abort (no ACK: no chip, or a wrong address) */
    uint32_t timeouts;    /* failed with the time limit (followed by a bus set-up with recovery) */
    uint32_t other;       /* other failures (bad length, short transfer) */
    uint32_t recoveries;  /* bus recoveries that found SDA held low (start or after a timeout) */
    uint32_t max_us;      /* longest transfer (read: address write + data read) */
    uint32_t last_us;     /* the last transfer */
    uint32_t baud_hz;     /* the baud rate the SDK set (i2c_init / i2c_set_baudrate) */
} rtc_i2c_stats_t;

/* Sets up I2C1 and its two pins (once); later calls only follow a changed clk_peri (new divider). */
void rtc_i2c_init(void);
/* The DS3231's bus on I2C1 (address DS3231_ADDR). */
const ds3231_bus_t *rtc_i2c_bus(void);
/* Failed transfers so far (no ACK, timeout, other). */
uint32_t rtc_i2c_errors(void);
const rtc_i2c_stats_t *rtc_i2c_stats(void);

#endif
