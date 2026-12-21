/* cmos.c - MC146818 CMOS RAM and real-time clock of the AT. See cmos.h. */
#include "rp2atu/cmos.h"

#include <string.h>

#include "rp2atu/hot.h"

#define SEC_FRAC_STEP 3u     /* 105000000/22 = 4772727 + 3/11 */
#define SEC_FRAC_DEN 11u
#define HALF_SEC_WHOLE 2386363u
#define HALF_SEC_FRAC 7u     /* 0.5 s = 2386363 + 7/11 */
#define PER_DEN 720896u      /* 22 * 32768: one 32.768 kHz tap = 105000000 / PER_DEN cycles */
#define TAP_NUM 105000000u

static bool running(const cmos_t *c) { return (c->reg[CMOS_REG_A] & 0x70u) == 0x20u; }
static bool binary(const cmos_t *c) { return (c->reg[CMOS_REG_B] & CMOS_B_BINARY) != 0u; }
static bool h24(const cmos_t *c) { return (c->reg[CMOS_REG_B] & CMOS_B_24H) != 0u; }

static uint8_t bcd2bin(uint8_t v) { return (uint8_t)((v >> 4) * 10u + (v & 0x0Fu)); }
static uint8_t bin2bcd(uint8_t v) { return (uint8_t)(((v / 10u) << 4) | (v % 10u)); }
static uint8_t dec(const cmos_t *c, uint8_t v) { return binary(c) ? v : bcd2bin(v); }
static uint8_t enc(const cmos_t *c, uint8_t v) { return binary(c) ? v : bin2bcd(v); }

static uint8_t dec_hour(const cmos_t *c, uint8_t raw)
{
    if (h24(c))
        return dec(c, raw);
    uint8_t h = (uint8_t)(dec(c, (uint8_t)(raw & 0x7Fu)) % 12u);
    return (raw & 0x80u) != 0u ? (uint8_t)(h + 12u) : h;
}

static uint8_t enc_hour(const cmos_t *c, uint8_t h)
{
    if (h24(c))
        return enc(c, h);
    uint8_t h12 = (uint8_t)(h % 12u == 0u ? 12u : h % 12u);
    return (uint8_t)(enc(c, h12) | (h >= 12u ? 0x80u : 0x00u));
}

static uint8_t days_in_month(uint8_t month, uint8_t year)
{
    static const uint8_t dim[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month == 2u && year % 4u == 0u)
        return 29u;
    return month >= 1u && month <= 12u ? dim[month - 1u] : 31u;
}

/* Day of week, 1 = Sunday (Sakamoto). */
static uint8_t day_of_week(unsigned y, unsigned m, unsigned d)
{
    static const uint8_t off[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3u)
        y--;
    return (uint8_t)((y + y / 4u - y / 100u + y / 400u + off[(m - 1u) % 12u] + d) % 7u + 1u);
}

/* IRQF and the IRQ 8 line from the flags and enables. */
DEV_HOT static void update_irq(cmos_t *c)
{
    bool irq = (c->reg[CMOS_REG_C] & c->reg[CMOS_REG_B] & (CMOS_C_PF | CMOS_C_AF | CMOS_C_UF)) != 0u;
    c->reg[CMOS_REG_C] = (uint8_t)((c->reg[CMOS_REG_C] & 0x70u) | (irq ? CMOS_C_IRQF : 0u));
    c->irq8 = irq;
}

/* Periodic period from the rate in register A (0 = off). */
static void set_period(cmos_t *c, uint64_t from)
{
    unsigned rate = c->reg[CMOS_REG_A] & 0x0Fu;
    if (rate == 0u || !running(c)) {
        c->next_periodic = UINT64_MAX;
        return;
    }
    uint32_t taps = rate <= 2u ? (1u << (rate + 6u)) : (1u << (rate - 1u));
    uint64_t num = (uint64_t)taps * TAP_NUM;
    c->per_whole = (uint32_t)(num / PER_DEN);
    c->per_rem = (uint32_t)(num % PER_DEN);
    c->per_frac = c->per_rem;
    c->next_periodic = from + c->per_whole;
}

DEV_HOT static void step_periodic(cmos_t *c)
{
    c->next_periodic += c->per_whole;
    c->per_frac += c->per_rem;
    if (c->per_frac >= PER_DEN) {
        c->per_frac -= PER_DEN;
        c->next_periodic++;
    }
}

DEV_HOT static void step_second(cmos_t *c)
{
    c->next_second += CMOS_SECOND_CYCLES;
    c->sec_frac = (uint8_t)(c->sec_frac + SEC_FRAC_STEP);
    if (c->sec_frac >= SEC_FRAC_DEN) {
        c->sec_frac = (uint8_t)(c->sec_frac - SEC_FRAC_DEN);
        c->next_second++;
    }
}

static bool alarm_match(const cmos_t *c, unsigned alarm, unsigned clock)
{
    return c->reg[alarm] >= 0xC0u || c->reg[alarm] == c->reg[clock];
}

/* One update cycle: the clock + 1 s (unless SET), UF, AF. */
DEV_COLD static void update_cycle(cmos_t *c)
{
    if ((c->reg[CMOS_REG_B] & CMOS_B_SET) != 0u)
        return;
    uint8_t *r = c->reg;
    uint8_t sec = dec(c, r[0]), min = dec(c, r[2]), hour = dec_hour(c, r[4]);
    uint8_t dow = dec(c, r[6]), day = dec(c, r[7]), month = dec(c, r[8]), year = dec(c, r[9]);
    if (++sec > 59u) {
        sec = 0u;
        if (++min > 59u) {
            min = 0u;
            if (++hour > 23u) {
                hour = 0u;
                dow = (uint8_t)(dow % 7u + 1u);
                if (++day > days_in_month(month, year)) {
                    day = 1u;
                    if (++month > 12u) {
                        month = 1u;
                        year = (uint8_t)((year + 1u) % 100u);
                    }
                }
                r[6] = enc(c, dow);
                r[7] = enc(c, day);
                r[8] = enc(c, month);
                r[9] = enc(c, year);
            }
            r[4] = enc_hour(c, hour);
        }
        r[2] = enc(c, min);
    }
    r[0] = enc(c, sec);
    r[CMOS_REG_C] |= CMOS_C_UF;
    if (alarm_match(c, 1u, 0u) && alarm_match(c, 3u, 2u) && alarm_match(c, 5u, 4u))
        r[CMOS_REG_C] |= CMOS_C_AF;
}

/* Without PIE the periodic interrupts only set PF: skip all that are due in one go (exact, the remainder carried). */
static void skip_periodic(cmos_t *c, uint64_t dev_time)
{
    c->reg[CMOS_REG_C] |= CMOS_C_PF;
    /* each period is per_whole or per_whole + 1 cycles: k periods surely end at or before dev_time */
    uint64_t k = (dev_time - c->next_periodic) / ((uint64_t)c->per_whole + 1u);
    if (k != 0u) {
        uint64_t frac = c->per_frac + k * c->per_rem;
        c->next_periodic += k * c->per_whole + frac / PER_DEN;
        c->per_frac = (uint32_t)(frac % PER_DEN);
    }
    while (c->next_periodic <= dev_time)
        step_periodic(c);
}

DEV_HOT void cmos_advance(cmos_t *c, uint64_t dev_time)
{
    if (dev_time < c->next_second && dev_time < c->next_periodic)
        return;
    if (c->next_periodic <= dev_time && (c->reg[CMOS_REG_B] & CMOS_B_PIE) == 0u)
        skip_periodic(c, dev_time);
    for (;;) {
        if (c->next_periodic <= dev_time && c->next_periodic <= c->next_second) {
            c->reg[CMOS_REG_C] |= CMOS_C_PF;
            step_periodic(c);
        } else if (c->next_second <= dev_time) {
            update_cycle(c);
            step_second(c);
        } else {
            break;
        }
    }
    update_irq(c);
}

uint64_t cmos_next_event(const cmos_t *c)
{
    uint64_t t = UINT64_MAX;
    uint8_t b = c->reg[CMOS_REG_B];
    if ((b & CMOS_B_PIE) != 0u)
        t = c->next_periodic;
    if ((b & (CMOS_B_UIE | CMOS_B_AIE)) != 0u && (b & CMOS_B_SET) == 0u && c->next_second < t)
        t = c->next_second;
    return t;
}

void cmos_set_time(cmos_t *c, const cmos_time_t *t)
{
    uint8_t *r = c->reg;
    r[0] = enc(c, t->sec);
    r[2] = enc(c, t->min);
    r[4] = enc_hour(c, t->hour);
    r[6] = enc(c, day_of_week(t->year, t->month, t->day));
    r[7] = enc(c, t->day);
    r[8] = enc(c, t->month);
    r[9] = enc(c, (uint8_t)(t->year % 100u));
    r[CMOS_CENTURY] = bin2bcd((uint8_t)((t->year / 100u) % 100u));
}

void cmos_get_time(const cmos_t *c, cmos_time_t *t)
{
    const uint8_t *r = c->reg;
    t->sec = dec(c, r[0]);
    t->min = dec(c, r[2]);
    t->hour = dec_hour(c, r[4]);
    t->day = dec(c, r[7]);
    t->month = dec(c, r[8]);
    t->year = (uint16_t)(bcd2bin(r[CMOS_CENTURY]) * 100u + dec(c, r[9]));
}

static void update_checksum(cmos_t *c)
{
    unsigned sum = 0u;
    for (unsigned i = 0x10u; i <= 0x2Du; i++)
        sum += c->reg[i];
    c->reg[CMOS_CHECKSUM_HI] = (uint8_t)(sum >> 8);
    c->reg[CMOS_CHECKSUM_LO] = (uint8_t)sum;
}

void cmos_set_floppy(cmos_t *c, uint8_t floppy_types)
{
    uint8_t *r = c->reg;
    r[CMOS_FLOPPY] = floppy_types;
    unsigned drives = ((floppy_types & 0xF0u) != 0u) + ((floppy_types & 0x0Fu) != 0u);
    r[CMOS_EQUIPMENT] = (uint8_t)((r[CMOS_EQUIPMENT] & 0x3Eu) | (drives != 0u ? 0x01u | ((drives - 1u) << 6) : 0u));
    update_checksum(c);
}

void cmos_set_hdd(cmos_t *c, uint16_t cyl, uint8_t heads, uint8_t spt)
{
    uint8_t *r = c->reg;
    uint8_t *p = &r[CMOS_HDD_C_PARAMS];
    memset(p, 0, 9u);
    r[CMOS_HDD_TYPES] &= 0x0Fu;
    r[CMOS_HDD_C_TYPE] = 0u;
    if (cyl != 0u) {
        r[CMOS_HDD_TYPES] |= 0xF0u;
        r[CMOS_HDD_C_TYPE] = CMOS_HDD_USER_TYPE;
        p[0] = (uint8_t)cyl;
        p[1] = (uint8_t)(cyl >> 8);
        p[2] = heads;
        p[3] = 0xFFu; /* write precompensation: none */
        p[4] = 0xFFu;
        p[5] = heads > 8u ? 0x08u : 0x00u;
        p[6] = (uint8_t)cyl; /* landing zone */
        p[7] = (uint8_t)(cyl >> 8);
        p[8] = spt;
    }
    update_checksum(c);
}

void cmos_init(cmos_t *c, const cmos_time_t *t, uint32_t base_kb, uint32_t ext_kb, uint8_t floppy_types)
{
    memset(c, 0, sizeof *c);
    uint8_t *r = c->reg;
    r[CMOS_REG_A] = 0x26u;
    r[CMOS_REG_B] = 0x02u;
    r[CMOS_REG_D] = 0x80u;
    cmos_set_time(c, t);
    r[CMOS_EQUIPMENT] = 0x20u; /* CGA 80x25 colour (video bits 10); the floppy bits follow from floppy_types */
    r[0x15] = (uint8_t)base_kb;
    r[0x16] = (uint8_t)(base_kb >> 8);
    r[0x17] = r[0x30] = (uint8_t)ext_kb;
    r[0x18] = r[0x31] = (uint8_t)(ext_kb >> 8);
    cmos_set_floppy(c, floppy_types); /* 10h, 14h floppy bits, checksum */
    c->next_second = CMOS_SECOND_CYCLES;
    c->sec_frac = SEC_FRAC_STEP;
    set_period(c, 0u);
}

DEV_HOT uint8_t cmos_read(cmos_t *c, uint8_t port_lsb, uint64_t dev_time)
{
    if ((port_lsb & 1u) == 0u)
        return 0xFFu; /* 70h is write-only */
    cmos_advance(c, dev_time);
    unsigned i = c->index & 0x3Fu;
    switch (i) {
    case CMOS_REG_A: {
        bool uip = running(c) && (c->reg[CMOS_REG_B] & CMOS_B_SET) == 0u &&
                   dev_time + CMOS_UIP_CYCLES >= c->next_second;
        return (uint8_t)((c->reg[CMOS_REG_A] & 0x7Fu) | (uip ? CMOS_A_UIP : 0u));
    }
    case CMOS_REG_C: {
        uint8_t v = c->reg[CMOS_REG_C];
        c->reg[CMOS_REG_C] = 0u;
        c->irq8 = false;
        return v;
    }
    default:
        return c->reg[i];
    }
}

DEV_HOT void cmos_write(cmos_t *c, uint8_t port_lsb, uint8_t v, uint64_t dev_time)
{
    cmos_advance(c, dev_time);
    if ((port_lsb & 1u) == 0u) {
        c->index = v;
        return;
    }
    unsigned i = c->index & 0x3Fu;
    switch (i) {
    case CMOS_REG_A: {
        bool was_running = running(c);
        uint8_t old = c->reg[CMOS_REG_A];
        c->reg[CMOS_REG_A] = (uint8_t)(v & 0x7Fu);
        if (!running(c)) {
            c->next_second = UINT64_MAX;
            c->next_periodic = UINT64_MAX;
        } else {
            if (!was_running) {
                c->next_second = dev_time + HALF_SEC_WHOLE;
                c->sec_frac = HALF_SEC_FRAC;
            }
            if (!was_running || ((old ^ v) & 0x0Fu) != 0u)
                set_period(c, dev_time);
        }
        break;
    }
    case CMOS_REG_B:
        if ((v & CMOS_B_SET) != 0u)
            v &= (uint8_t)~CMOS_B_UIE;
        else if ((c->reg[CMOS_REG_B] & CMOS_B_SET) != 0u && c->clock_staged) {
            c->clock_staged = false;
            c->clock_written = true; /* SET went off after clock writes: publish the new time once */
        }
        c->reg[CMOS_REG_B] = v;
        update_irq(c);
        break;
    case CMOS_REG_C:
    case CMOS_REG_D:
        break; /* read-only */
    default:
        c->reg[i] = v;
        if (i == 0u || i == 2u || i == 4u || (i >= 6u && i <= 9u) || i == CMOS_CENTURY) {
            if ((c->reg[CMOS_REG_B] & CMOS_B_SET) != 0u)
                c->clock_staged = true;
            else
                c->clock_written = true;
        }
        break;
    }
}
