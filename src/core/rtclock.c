/* rtclock.c - see rp2atu/rtclock.h. */
#include "rp2atu/rtclock.h"

#include "rp2atu/bios.h"

#include <stdio.h>
#include <string.h>

void rtclock_init(rtclock_t *r, const ds3231_bus_t *bus)
{
    memset(r, 0, sizeof *r);
    r->status = DS3231_NO_DEVICE;
    if (bus != NULL) {
        r->bus = *bus;
        r->has_bus = true;
    }
}

/* status, time and temperature from the chip */
static ds3231_status_t read_chip(rtclock_t *r)
{
    r->status = ds3231_read_time(&r->bus, &r->time);
    r->temp_ok = r->status != DS3231_NO_DEVICE && ds3231_temperature(&r->bus, &r->temp_q);
    return r->status;
}

ds3231_status_t rtclock_start(rtclock_t *r, machine_t *m)
{
    r->present = r->has_bus && ds3231_probe(&r->bus);
    if (!r->present) {
        r->status = DS3231_NO_DEVICE;
        return r->status;
    }
    if (read_chip(r) == DS3231_OK)
        machine_set_rtc(m, &r->time);
    machine_set_clock_hook(m, rtclock_clock_written, r);
    return r->status;
}

void rtclock_clock_written(void *ctx, machine_t *m)
{
    rtclock_t *r = ctx;
    r->notices++;
    cmos_get_time(&m->cmos, &r->pending_time);
    r->pending = true;
    r->tries = 0u; /* a new snapshot gets all its tries */
}

bool rtclock_present(const rtclock_t *r) { return r->present; }
bool rtclock_pending(const rtclock_t *r) { return r->pending; }

/* seconds since 2000-01-01 00:00:00 of a valid date/time (2000-2199) */
static int64_t seconds_of(const cmos_time_t *t)
{
    static const uint16_t before[12] = {0u, 31u, 59u, 90u, 120u, 151u, 181u, 212u, 243u, 273u, 304u, 334u};
    unsigned y = t->year;
    unsigned p = y - 1u; /* leap years 2000..y-1: those up to y-1 minus those up to 1999 (484) */
    int64_t days = (int64_t)(y - 2000u) * 365 + (int64_t)(p / 4u - p / 100u + p / 400u) - 484;
    days += before[t->month - 1u] + (t->day - 1u);
    if (t->month > 2u && y % 4u == 0u && (y % 100u != 0u || y % 400u == 0u))
        days++;
    return ((days * 24 + t->hour) * 60 + t->min) * 60 + t->sec;
}

/* true if the chip holds a valid time (OSF and EOSC clear) less than RTCLOCK_KEEP_SECONDS away from *t; then that time
 * is the state shown. Any failed read: false (the caller writes). */
static bool chip_close_to(rtclock_t *r, const cmos_time_t *t)
{
    cmos_time_t chip;
    uint8_t control;
    if (ds3231_read_time(&r->bus, &chip) != DS3231_OK ||
        !r->bus.read(r->bus.ctx, DS3231_REG_CONTROL, &control, 1u) || (control & DS3231_CONTROL_EOSC) != 0u)
        return false;
    int64_t d = seconds_of(t) - seconds_of(&chip);
    if (d <= -(int64_t)RTCLOCK_KEEP_SECONDS || d >= (int64_t)RTCLOCK_KEEP_SECONDS)
        return false;
    r->status = DS3231_OK;
    r->time = chip;
    return true;
}

bool rtclock_poll(rtclock_t *r)
{
    if (!r->pending)
        return false;
    if (r->read_only) { /* the test firmware never writes the chip */
        r->pending = false;
        r->suppressed++;
        return false;
    }
    uint8_t regs[DS3231_TIME_REGS];
    if (!ds3231_encode(&r->pending_time, regs)) {
        r->pending = false;
        r->rejected++;
        return false;
    }
    if (r->present && chip_close_to(r, &r->pending_time)) { /* e.g. FreeDOS's set at boot: keep the chip's time */
        r->pending = false;
        r->unchanged++;
        return false;
    }
    if (!r->present || !ds3231_write_time(&r->bus, &r->pending_time)) {
        r->errors++;
        if (!r->present || ++r->tries >= RTCLOCK_WRITE_TRIES) { /* give up on this snapshot */
            r->pending = false;
            r->dropped++;
        }
        return false;
    }
    r->pending = false;
    r->writes++;
    r->status = DS3231_OK; /* the chip now holds this time (OSF cleared) */
    r->time = r->pending_time;
    return true;
}

void rtclock_set_read_only(rtclock_t *r, bool read_only) { r->read_only = read_only; }

ds3231_status_t rtclock_read(rtclock_t *r)
{
    if (!r->present)
        return DS3231_NO_DEVICE;
    if (read_chip(r) == DS3231_NO_DEVICE)
        r->errors++;
    return r->status;
}

ds3231_status_t rtclock_resync(rtclock_t *r, machine_t *m)
{
    if (!r->present)
        return DS3231_NO_DEVICE;
    (void)rtclock_poll(r); /* a set made before the restart goes to the chip first */
    ds3231_status_t st = rtclock_read(r);
    if (st == DS3231_OK && !r->pending)
        machine_set_rtc(m, &r->time);
    return st;
}

void rtclock_describe(const rtclock_t *r, char *buf, size_t n)
{
    if (!r->present) {
        snprintf(buf, n, "none");
        return;
    }
    switch (r->status) {
    case DS3231_OK: {
        const cmos_time_t *t = &r->time;
        char temp[24] = "";
        if (r->temp_ok)
            snprintf(temp, sizeof temp, " (%d C)", r->temp_q / 4);
        snprintf(buf, n, "DS3231 %04u-%02u-%02u %02u:%02u:%02u%s", (unsigned)t->year, (unsigned)t->month,
                 (unsigned)t->day, (unsigned)t->hour, (unsigned)t->min, (unsigned)t->sec, temp);
        break;
    }
    case DS3231_OSF:
        snprintf(buf, n, "DS3231 time invalid (OSF)");
        break;
    case DS3231_INVALID:
        snprintf(buf, n, "DS3231 time invalid");
        break;
    default:
        snprintf(buf, n, "DS3231 read error");
        break;
    }
}

const char *rtclock_box_name(const rtclock_t *r)
{
    if (!r->present)
        return NULL;
    return r->status == DS3231_OK ? "DS3231" : "DS3231 invalid";
}

/* ---- U6a task 2: BIOS state, POST and setter helpers ---- */

uint8_t rtclock_bios_state(const rtclock_t *r)
{
    if (r == NULL || !r->present)
        return BIOS_RTC_NONE;
    return r->status == DS3231_OK ? BIOS_RTC_OK : BIOS_RTC_INVALID;
}

void rtclock_post_window(rtclock_t *r, machine_t *m, bios_t *b, bool open)
{
    if (!open || r == NULL || !r->present) /* no chip: never a bus access */
        return;
    if (rtclock_resync(r, m) == DS3231_OK && !rtclock_pending(r))
        bios_ticks_from_rtc(b); /* the POST set the day tick count from the old CMOS time before the window */
}
