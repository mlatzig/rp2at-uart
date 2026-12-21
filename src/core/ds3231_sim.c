/* ds3231_sim.c - see rp2atu/ds3231_sim.h. */
#include "rp2atu/ds3231_sim.h"

#include <stdio.h>
#include <string.h>

#define STATUS_CLEAR_ONLY 0x83u /* OSF, A2F, A1F: a write can only clear them */
#define STATUS_BSY 0x04u        /* read-only */

static bool sim_ok(ds3231_sim_t *s, uint8_t reg, unsigned n)
{
    if (!s->present || n == 0u || reg >= DS3231_REGS || n > DS3231_REGS - reg) {
        s->fails++;
        return false;
    }
    return true;
}

static bool sim_read(void *ctx, uint8_t reg, uint8_t *buf, unsigned n)
{
    ds3231_sim_t *s = ctx;
    if (!sim_ok(s, reg, n))
        return false;
    memcpy(buf, &s->reg[reg], n);
    s->reads++;
    return true;
}

static bool sim_write(void *ctx, uint8_t reg, const uint8_t *buf, unsigned n)
{
    ds3231_sim_t *s = ctx;
    if (!sim_ok(s, reg, n))
        return false;
    for (unsigned i = 0; i < n; i++) {
        unsigned a = reg + i;
        uint8_t v = buf[i];
        if (a >= DS3231_REG_TEMP)
            continue; /* temperature: read-only */
        if (a == DS3231_REG_STATUS) {
            uint8_t old = s->reg[a];
            v = (uint8_t)((old & STATUS_CLEAR_ONLY & v) | (v & ~(STATUS_CLEAR_ONLY | STATUS_BSY)) | (old & STATUS_BSY));
        }
        s->reg[a] = v;
    }
    s->writes++;
    s->dirty = true;
    return true;
}

void ds3231_sim_init(ds3231_sim_t *s)
{
    static const uint8_t time[DS3231_TIME_REGS] = {0x00u, 0x00u, 0x00u, 0x01u, 0x01u, 0x01u, 0x00u};
    memset(s, 0, sizeof *s);
    memcpy(s->reg, time, sizeof time);
    s->reg[DS3231_REG_CONTROL] = 0x1Cu;
    s->reg[DS3231_REG_STATUS] = 0x88u;
    s->reg[DS3231_REG_TEMP] = 25u;
    s->present = true;
}

void ds3231_sim_bus(ds3231_sim_t *s, ds3231_bus_t *bus)
{
    bus->read = sim_read;
    bus->write = sim_write;
    bus->ctx = s;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static bool blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

bool ds3231_sim_load_text(ds3231_sim_t *s, const char *text)
{
    uint8_t r[DS3231_REGS];
    unsigned n = 0;
    const char *p = text;
    for (;;) {
        while (blank(*p))
            p++;
        if (*p == '\0')
            break;
        int hi = hex_digit(p[0]);
        int lo = hi < 0 ? -1 : hex_digit(p[1]);
        if (lo < 0 || n == DS3231_REGS || (p[2] != '\0' && !blank(p[2])))
            return false;
        r[n++] = (uint8_t)(hi << 4 | lo);
        p += 2;
    }
    if (n != DS3231_REGS)
        return false;
    memcpy(s->reg, r, sizeof r);
    return true;
}

void ds3231_sim_save_text(const ds3231_sim_t *s, char *buf, size_t n)
{
    char t[DS3231_SIM_TEXT_MAX];
    size_t len = 0;
    for (unsigned i = 0; i < DS3231_REGS; i++)
        len += (size_t)snprintf(t + len, sizeof t - len, "%02X%c", (unsigned)s->reg[i],
                                i + 1u < DS3231_REGS ? ' ' : '\n');
    snprintf(buf, n, "%s", t);
}
