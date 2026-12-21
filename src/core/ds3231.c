/* ds3231.c - see rp2atu/ds3231.h. */
#include "rp2atu/ds3231.h"

static bool bcd_ok(uint8_t v) { return (v & 0x0Fu) <= 9u && (v >> 4) <= 9u; }
static uint8_t from_bcd(uint8_t v) { return (uint8_t)((v >> 4) * 10u + (v & 0x0Fu)); }
static uint8_t to_bcd(unsigned v) { return (uint8_t)(((v / 10u) << 4) | (v % 10u)); }
static bool leap(unsigned y) { return (y % 4u == 0u && y % 100u != 0u) || y % 400u == 0u; }

static bool date_ok(unsigned year, unsigned month, unsigned day)
{
    static const uint8_t dim[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1u || month > 12u || day < 1u)
        return false;
    unsigned max = dim[month - 1u];
    if (month == 2u && leap(year))
        max = 29u;
    return day <= max;
}

uint8_t ds3231_weekday(unsigned year, unsigned month, unsigned day)
{
    static const uint8_t off[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (month < 3u)
        year--;
    return (uint8_t)((year + year / 4u - year / 100u + year / 400u + off[(month - 1u) % 12u] + day) % 7u + 1u);
}

bool ds3231_decode(const uint8_t r[DS3231_TIME_REGS], cmos_time_t *t)
{
    bool ok;
    uint8_t hr;
    if ((r[2] & 0x40u) != 0u) { /* 12-hour mode: bit 5 = PM, bits 0-4 = 1..12 */
        ok = bcd_ok(r[2] & 0x1Fu);
        hr = from_bcd(r[2] & 0x1Fu);
        if (hr < 1u || hr > 12u)
            ok = false;
        if (hr == 12u)
            hr = 0u;
        if ((r[2] & 0x20u) != 0u)
            hr = (uint8_t)(hr + 12u);
    } else {
        ok = bcd_ok(r[2] & 0x3Fu);
        hr = from_bcd(r[2] & 0x3Fu);
    }
    ok = ok && bcd_ok(r[0] & 0x7Fu) && bcd_ok(r[1] & 0x7Fu) && bcd_ok(r[4] & 0x3Fu) && bcd_ok(r[5] & 0x1Fu) &&
         bcd_ok(r[6]);
    uint8_t wd = r[3] & 0x07u;
    t->sec = from_bcd(r[0] & 0x7Fu);
    t->min = from_bcd(r[1] & 0x7Fu);
    t->hour = hr;
    t->day = from_bcd(r[4] & 0x3Fu);
    t->month = from_bcd(r[5] & 0x1Fu);
    t->year = (uint16_t)(DS3231_YEAR_MIN + ((r[5] & 0x80u) != 0u ? 100u : 0u) + from_bcd(r[6]));
    return ok && t->sec <= 59u && t->min <= 59u && hr <= 23u && wd >= 1u && wd <= 7u &&
           date_ok(t->year, t->month, t->day);
}

bool ds3231_encode(const cmos_time_t *t, uint8_t r[DS3231_TIME_REGS])
{
    if (t->year < DS3231_YEAR_MIN || t->year > DS3231_YEAR_MAX || !date_ok(t->year, t->month, t->day) ||
        t->hour > 23u || t->min > 59u || t->sec > 59u)
        return false;
    unsigned y = t->year - DS3231_YEAR_MIN;
    r[0] = to_bcd(t->sec);
    r[1] = to_bcd(t->min);
    r[2] = to_bcd(t->hour); /* bit 6 = 0: 24-hour mode */
    r[3] = ds3231_weekday(t->year, t->month, t->day);
    r[4] = to_bcd(t->day);
    r[5] = (uint8_t)(to_bcd(t->month) | (y >= 100u ? 0x80u : 0u));
    r[6] = to_bcd(y % 100u);
    return true;
}

bool ds3231_probe(const ds3231_bus_t *bus)
{
    uint8_t st;
    return bus->read(bus->ctx, DS3231_REG_STATUS, &st, 1u);
}

ds3231_status_t ds3231_read_time(const ds3231_bus_t *bus, cmos_time_t *t)
{
    uint8_t r[DS3231_TIME_REGS], st;
    if (!bus->read(bus->ctx, DS3231_REG_TIME, r, DS3231_TIME_REGS) || !bus->read(bus->ctx, DS3231_REG_STATUS, &st, 1u))
        return DS3231_NO_DEVICE;
    bool valid = ds3231_decode(r, t);
    if ((st & DS3231_STATUS_OSF) != 0u)
        return DS3231_OSF;
    return valid ? DS3231_OK : DS3231_INVALID;
}

/* Clears the bits `clear` of register reg where set (read-modify-write; no write if they are clear). */
static bool clear_bits(const ds3231_bus_t *bus, uint8_t reg, uint8_t clear)
{
    uint8_t v;
    if (!bus->read(bus->ctx, reg, &v, 1u))
        return false;
    if ((v & clear) == 0u)
        return true;
    v = (uint8_t)(v & ~clear);
    return bus->write(bus->ctx, reg, &v, 1u);
}

bool ds3231_write_time(const ds3231_bus_t *bus, const cmos_time_t *t)
{
    uint8_t r[DS3231_TIME_REGS];
    if (!ds3231_encode(t, r))
        return false;
    return bus->write(bus->ctx, DS3231_REG_TIME, r, DS3231_TIME_REGS) &&
           clear_bits(bus, DS3231_REG_CONTROL, DS3231_CONTROL_EOSC) &&
           clear_bits(bus, DS3231_REG_STATUS, DS3231_STATUS_OSF);
}

bool ds3231_temperature(const ds3231_bus_t *bus, int16_t *quarter_c)
{
    uint8_t r[2];
    if (!bus->read(bus->ctx, DS3231_REG_TEMP, r, 2u))
        return false;
    *quarter_c = (int16_t)((int8_t)r[0] * 4 + (r[1] >> 6));
    return true;
}
