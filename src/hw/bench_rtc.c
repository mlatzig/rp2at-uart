/* Bench group r (U6a): the DS3231 on I2C1 GP10 SDA / GP11 SCL (rtc_i2c, 100 kHz) through the core's ds3231: probe,
 * raw registers and setting the time.
 *   r                          pin levels, bus scan, probe, time + status, control/status, temperature, the time of
 *                              each transfer and the port's counters (read only)
 *   r regs                     the 19 registers 00h-12h in hex (the host runner's --rtc text form), control/status decoded
 *   r set yes YYYY-MM-DD HH:MM:SS   writes the time (24 h, day of week, clears EOSC/OSF), then reads it back
 * Without a chip every command ends with "FAIL: ... no answer" (and the probe's time). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/i2c.h"
#include "pico/stdlib.h"
#include "rp2atu/ds3231.h"
#include "rp2atu/port/bench.h"
#include "rp2atu/port/rtc_i2c.h"

static const char *status_name(ds3231_status_t s)
{
    static const char *const n[] = {"ok", "no answer", "OSF - time invalid", "invalid registers"};
    return (unsigned)s < 4u ? n[s] : "?";
}

static void print_counters(void)
{
    const rtc_i2c_stats_t *s = rtc_i2c_stats();
    printf("I2C %lu Hz (clk_peri %lu kHz): %lu transfers, %lu NACK, %lu timeouts, %lu other, %lu recoveries, "
           "longest %lu us\n",
           (unsigned long)s->baud_hz, (unsigned long)(clock_get_hz(clk_peri) / 1000u), (unsigned long)s->transfers,
           (unsigned long)s->nacks, (unsigned long)s->timeouts, (unsigned long)s->other, (unsigned long)s->recoveries,
           (unsigned long)s->max_us);
}

/* the probe with its time; false (and the FAIL line) without an answer */
static bool need_chip(const char *cmd)
{
    const ds3231_bus_t *bus = rtc_i2c_bus();
    const uint32_t t0 = time_us_32();
    const bool ok = ds3231_probe(bus);
    const uint32_t us = time_us_32() - t0;
    printf("probe 68h: %s (%lu us)\n", ok ? "answer" : "no answer", (unsigned long)us);
    if (!ok) {
        print_counters();
        bench_fail("%s: DS3231 at 68h: no answer", cmd);
    }
    return ok;
}

/* time + status (one read of 00h-06h and one of 0Fh), with its time */
static ds3231_status_t print_time(cmos_time_t *t)
{
    const uint32_t t0 = time_us_32();
    const ds3231_status_t s = ds3231_read_time(rtc_i2c_bus(), t);
    const uint32_t us = time_us_32() - t0;
    if (s == DS3231_NO_DEVICE)
        printf("time: read failed (%lu us)\n", (unsigned long)us);
    else
        printf("time: %04u-%02u-%02u %02u:%02u:%02u, %s (%lu us)\n", (unsigned)t->year, (unsigned)t->month,
               (unsigned)t->day, (unsigned)t->hour, (unsigned)t->min, (unsigned)t->sec, status_name(s),
               (unsigned long)us);
    return s;
}

static void print_temperature(void)
{
    int16_t q;
    const uint32_t t0 = time_us_32();
    const bool ok = ds3231_temperature(rtc_i2c_bus(), &q);
    const uint32_t us = time_us_32() - t0;
    if (!ok) {
        printf("temperature: read failed (%lu us)\n", (unsigned long)us);
        return;
    }
    const int c100 = q * 25;
    printf("temperature: %s%d.%02d C (%lu us)\n", c100 < 0 ? "-" : "", abs(c100) / 100, abs(c100) % 100,
           (unsigned long)us);
}

/* control 0Eh / status 0Fh decoded */
static void print_ctl_status(uint8_t ctl, uint8_t st)
{
    printf("control 0Eh = %02Xh (EOSC %u, BBSQW %u, INTCN %u, A2IE %u, A1IE %u), status 0Fh = %02Xh (OSF %u, EN32kHz %u, "
           "BSY %u, A2F %u, A1F %u)\n",
           ctl, (unsigned)(ctl >> 7) & 1u, (unsigned)(ctl >> 6) & 1u, (unsigned)(ctl >> 2) & 1u, (unsigned)(ctl >> 1) & 1u,
           (unsigned)ctl & 1u, st, (unsigned)(st >> 7) & 1u, (unsigned)(st >> 3) & 1u, (unsigned)(st >> 2) & 1u,
           (unsigned)(st >> 1) & 1u, (unsigned)st & 1u);
}

/* r: levels, scan, probe, time, control/status, temperature (read only) */
static void rtc_overview(void)
{
    printf("I2C1 SDA GP%u = %d, SCL GP%u = %d (idle should be 1 1)\n", RU_RTC_SDA_PIN, (int)gpio_get(RU_RTC_SDA_PIN),
           RU_RTC_SCL_PIN, (int)gpio_get(RU_RTC_SCL_PIN));
    unsigned found = 0;
    const uint32_t t0 = time_us_32();
    printf("scan:");
    for (unsigned a = 0x08u; a < 0x78u; a++) {
        uint8_t b;
        if (i2c_read_timeout_us(i2c1, (uint8_t)a, &b, 1, false, RTC_I2C_TIMEOUT_US) >= 0) {
            printf(" %02Xh", a);
            found++;
        }
    }
    printf("%s (%lu us for 112 addresses)\n", found ? "" : " none", (unsigned long)(time_us_32() - t0));
    if (!need_chip("r"))
        return;
    cmos_time_t t;
    const ds3231_status_t s = print_time(&t);
    uint8_t cs[2];
    const uint32_t t1 = time_us_32();
    if (rtc_i2c_bus()->read(rtc_i2c_bus()->ctx, DS3231_REG_CONTROL, cs, 2u)) {
        print_ctl_status(cs[0], cs[1]);
    } else {
        printf("control/status: read failed (%lu us)\n", (unsigned long)(time_us_32() - t1));
    }
    print_temperature();
    print_counters();
    if (s == DS3231_NO_DEVICE)
        bench_fail("r: time read failed");
    else
        bench_ok("r %s", status_name(s));
}

/* r regs: 00h-12h in one read */
static void rtc_regs(void)
{
    if (!need_chip("r regs"))
        return;
    uint8_t r[DS3231_REGS];
    const uint32_t t0 = time_us_32();
    const bool ok = rtc_i2c_bus()->read(rtc_i2c_bus()->ctx, 0x00u, r, DS3231_REGS);
    const uint32_t us = time_us_32() - t0;
    if (!ok) {
        print_counters();
        bench_fail("r regs: read of 00h-12h failed (%lu us)", (unsigned long)us);
        return;
    }
    printf("regs 00h-12h:");
    for (unsigned i = 0; i < DS3231_REGS; i++)
        printf(" %02X", r[i]);
    printf(" (%lu us)\n", (unsigned long)us);
    printf("time regs: sec %02X min %02X hour %02X (%s) dow %02X date %02X month %02X (century %u) year %02X\n", r[0],
           r[1], r[2], (r[2] & 0x40u) ? "12 h" : "24 h", r[3], r[4], r[5], (unsigned)(r[5] >> 7), r[6]);
    print_ctl_status(r[DS3231_REG_CONTROL], r[DS3231_REG_STATUS]);
    printf("aging offset 10h = %02Xh, temperature 11h/12h = %02X %02X\n", r[0x10], r[0x11], r[0x12]);
    bench_ok("r regs");
}

/* "YYYY-MM-DD" "HH:MM:SS" -> *t (ranges are checked by ds3231_encode) */
static bool parse_date_time(const char *d, const char *tm, cmos_time_t *t)
{
    unsigned y, mo, da, h, mi, s;
    char tail;
    if (sscanf(d, "%4u-%2u-%2u%c", &y, &mo, &da, &tail) != 3 || sscanf(tm, "%2u:%2u:%2u%c", &h, &mi, &s, &tail) != 3)
        return false;
    if (strlen(d) != 10u || strlen(tm) != 8u)
        return false;
    t->year = (uint16_t)y;
    t->month = (uint8_t)mo;
    t->day = (uint8_t)da;
    t->hour = (uint8_t)h;
    t->min = (uint8_t)mi;
    t->sec = (uint8_t)s;
    uint8_t r[DS3231_TIME_REGS];
    return ds3231_encode(t, r);
}

/* r set yes YYYY-MM-DD HH:MM:SS */
static void rtc_set(int argc, char **argv)
{
    cmos_time_t t;
    if (argc != 5 || strcmp(argv[2], "yes") != 0 || !parse_date_time(argv[3], argv[4], &t)) {
        bench_fail("usage: r set yes YYYY-MM-DD HH:MM:SS (24 h, years %u-%u; writes the DS3231)", DS3231_YEAR_MIN,
                   DS3231_YEAR_MAX);
        return;
    }
    if (!need_chip("r set"))
        return;
    const uint32_t t0 = time_us_32();
    const bool ok = ds3231_write_time(rtc_i2c_bus(), &t);
    const uint32_t us = time_us_32() - t0;
    if (!ok) {
        print_counters();
        bench_fail("r set: write failed (%lu us)", (unsigned long)us);
        return;
    }
    printf("written %04u-%02u-%02u %02u:%02u:%02u (%lu us)\n", (unsigned)t.year, (unsigned)t.month, (unsigned)t.day,
           (unsigned)t.hour, (unsigned)t.min, (unsigned)t.sec, (unsigned long)us);
    cmos_time_t b;
    const ds3231_status_t s = print_time(&b);
    if (s != DS3231_OK)
        bench_fail("r set: read back %s", status_name(s));
    else
        bench_ok("r set");
}

static void cmd_r(int argc, char **argv)
{
    rtc_i2c_init(); /* once; later: follows a changed clk_peri */
    if (argc == 1) {
        rtc_overview();
    } else if (argc == 2 && strcmp(argv[1], "regs") == 0) {
        rtc_regs();
    } else if (strcmp(argv[1], "set") == 0) {
        rtc_set(argc, argv);
    } else {
        bench_fail("usage: r | r regs | r set yes YYYY-MM-DD HH:MM:SS");
    }
}

void bench_rtc_register(void)
{
    static const bench_cmd_t cmds[] = {
        {"r", cmd_r, "DS3231 on I2C1 GP10/GP11: (scan, time, status, temperature) | regs | set yes YYYY-MM-DD HH:MM:SS"},
    };
    bench_register(cmds, 1);
}
