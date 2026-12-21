/* test/unit/test_ds3231.c - the DS3231 driver (rp2atu/ds3231.h) against the simulated
 * chip (rp2atu/ds3231_sim.h), and the simulation itself (register semantics, text form). */
#include <stdint.h>
#include <string.h>

#include "rp2atu/ds3231.h"
#include "rp2atu/ds3231_sim.h"
#include "test_suites.h"
#include "unity.h"

static ds3231_sim_t sim;
static ds3231_bus_t bus;

/* a chip with OSF clear (status 08h: EN32kHz only), control 1Ch */
static void setup_bus(void)
{
    ds3231_sim_init(&sim);
    sim.reg[DS3231_REG_STATUS] = 0x08u;
    ds3231_sim_bus(&sim, &bus);
}

static void set_regs(uint8_t sec, uint8_t min, uint8_t hr, uint8_t wd, uint8_t day, uint8_t mon, uint8_t yr)
{
    const uint8_t r[DS3231_TIME_REGS] = {sec, min, hr, wd, day, mon, yr};
    memcpy(sim.reg, r, sizeof r);
}

static void assert_time(const cmos_time_t *t, unsigned y, unsigned mo, unsigned d, unsigned h, unsigned mi,
                        unsigned s)
{
    TEST_ASSERT_EQUAL_UINT16(y, t->year);
    TEST_ASSERT_EQUAL_UINT8(mo, t->month);
    TEST_ASSERT_EQUAL_UINT8(d, t->day);
    TEST_ASSERT_EQUAL_UINT8(h, t->hour);
    TEST_ASSERT_EQUAL_UINT8(mi, t->min);
    TEST_ASSERT_EQUAL_UINT8(s, t->sec);
}

/* a bus in front of the simulation that lets `pass` transfers through, then fails */
static unsigned pass;
static bool w_read(void *ctx, uint8_t reg, uint8_t *buf, unsigned n)
{
    (void)ctx;
    if (pass == 0u)
        return false;
    pass--;
    return bus.read(bus.ctx, reg, buf, n);
}
static bool w_write(void *ctx, uint8_t reg, const uint8_t *buf, unsigned n)
{
    (void)ctx;
    if (pass == 0u)
        return false;
    pass--;
    return bus.write(bus.ctx, reg, buf, n);
}
static const ds3231_bus_t failing = {w_read, w_write, NULL};

static void test_ds3231_weekday(void)
{
    TEST_ASSERT_EQUAL_UINT8(6u, ds3231_weekday(2026u, 11u, 20u)); /* Friday (1 = Sunday) */
    TEST_ASSERT_EQUAL_UINT8(3u, ds3231_weekday(2030u, 12u, 24u));
    TEST_ASSERT_EQUAL_UINT8(5u, ds3231_weekday(2031u, 1u, 2u));
    TEST_ASSERT_EQUAL_UINT8(7u, ds3231_weekday(2000u, 1u, 1u));
    TEST_ASSERT_EQUAL_UINT8(3u, ds3231_weekday(2000u, 2u, 29u));
    TEST_ASSERT_EQUAL_UINT8(5u, ds3231_weekday(2024u, 2u, 29u));
    TEST_ASSERT_EQUAL_UINT8(5u, ds3231_weekday(2105u, 1u, 1u));
    TEST_ASSERT_EQUAL_UINT8(1u, ds3231_weekday(2147u, 12u, 31u));
}

static void test_ds3231_probe_present_and_absent(void)
{
    setup_bus();
    TEST_ASSERT_TRUE(ds3231_probe(&bus));
    sim.present = false;
    TEST_ASSERT_FALSE(ds3231_probe(&bus));
    cmos_time_t t = {1234u, 5u, 6u, 7u, 8u, 9u};
    TEST_ASSERT_EQUAL_INT(DS3231_NO_DEVICE, ds3231_read_time(&bus, &t));
    assert_time(&t, 1234u, 5u, 6u, 7u, 8u, 9u); /* untouched */
    int16_t q = 0;
    TEST_ASSERT_FALSE(ds3231_temperature(&bus, &q));
    const cmos_time_t n = {2026u, 10u, 30u, 12u, 0u, 0u};
    TEST_ASSERT_FALSE(ds3231_write_time(&bus, &n));
    TEST_ASSERT_EQUAL_UINT32(0u, sim.writes);
}

static void test_ds3231_read_24h(void)
{
    setup_bus();
    set_regs(0x56u, 0x34u, 0x23u, 0x06u, 0x30u, 0x10u, 0x26u);
    cmos_time_t t;
    TEST_ASSERT_EQUAL_INT(DS3231_OK, ds3231_read_time(&bus, &t));
    assert_time(&t, 2026u, 10u, 30u, 23u, 34u, 56u);
}

static void test_ds3231_read_12h_registers(void)
{
    static const struct { uint8_t reg; uint8_t hour; } cases[] = {
        {0x52u, 0u},  /* 12 AM */
        {0x41u, 1u},  /* 1 AM */
        {0x51u, 11u}, /* 11 AM */
        {0x72u, 12u}, /* 12 PM */
        {0x61u, 13u}, /* 1 PM */
        {0x71u, 23u}, /* 11 PM */
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        setup_bus();
        set_regs(0x00u, 0x00u, cases[i].reg, 0x01u, 0x01u, 0x01u, 0x20u);
        cmos_time_t t;
        TEST_ASSERT_EQUAL_INT(DS3231_OK, ds3231_read_time(&bus, &t));
        TEST_ASSERT_EQUAL_UINT8(cases[i].hour, t.hour);
    }
    setup_bus();
    set_regs(0x00u, 0x00u, 0x53u, 0x01u, 0x01u, 0x01u, 0x20u); /* 13 in 12-hour mode */
    cmos_time_t t;
    TEST_ASSERT_EQUAL_INT(DS3231_INVALID, ds3231_read_time(&bus, &t));
}

static void test_ds3231_century_bit(void)
{
    cmos_time_t t;
    setup_bus();
    set_regs(0x00u, 0x00u, 0x00u, 0x01u, 0x01u, 0x81u, 0x05u); /* month 1 + century */
    TEST_ASSERT_EQUAL_INT(DS3231_OK, ds3231_read_time(&bus, &t));
    assert_time(&t, 2105u, 1u, 1u, 0u, 0u, 0u);
    setup_bus();
    set_regs(0x00u, 0x00u, 0x00u, 0x01u, 0x01u, 0x12u, 0x99u);
    TEST_ASSERT_EQUAL_INT(DS3231_OK, ds3231_read_time(&bus, &t));
    assert_time(&t, 2099u, 12u, 1u, 0u, 0u, 0u);
}

static void test_ds3231_write_registers(void)
{
    setup_bus();
    const cmos_time_t t = {2147u, 12u, 31u, 23u, 59u, 58u};
    TEST_ASSERT_TRUE(ds3231_write_time(&bus, &t));
    static const uint8_t want[DS3231_TIME_REGS] = {0x58u, 0x59u, 0x23u, 0x01u, 0x31u, 0x92u, 0x47u};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, sim.reg, DS3231_TIME_REGS); /* 24 h, Sunday = 1, century + month 12 */
    cmos_time_t u;
    TEST_ASSERT_EQUAL_INT(DS3231_OK, ds3231_read_time(&bus, &u));
    assert_time(&u, 2147u, 12u, 31u, 23u, 59u, 58u);
    uint8_t r[DS3231_TIME_REGS];
    const cmos_time_t f = {2026u, 11u, 20u, 14u, 3u, 5u};
    TEST_ASSERT_TRUE(ds3231_encode(&f, r));
    static const uint8_t want_f[DS3231_TIME_REGS] = {0x05u, 0x03u, 0x14u, 0x06u, 0x20u, 0x11u, 0x26u};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want_f, r, DS3231_TIME_REGS);
    cmos_time_t g;
    TEST_ASSERT_TRUE(ds3231_decode(want_f, &g));
    assert_time(&g, 2026u, 11u, 20u, 14u, 3u, 5u);
}

static void test_ds3231_write_forces_24h_mode(void)
{
    setup_bus();
    sim.reg[2] = 0x40u; /* the chip was in 12-hour mode */
    const cmos_time_t t = {2026u, 10u, 30u, 0u, 0u, 0u};
    TEST_ASSERT_TRUE(ds3231_write_time(&bus, &t));
    TEST_ASSERT_EQUAL_HEX8(0x00u, sim.reg[2]);
    cmos_time_t u;
    TEST_ASSERT_EQUAL_INT(DS3231_OK, ds3231_read_time(&bus, &u));
    TEST_ASSERT_EQUAL_UINT8(0u, u.hour);
}

static void test_ds3231_leap_day_roundtrip(void)
{
    setup_bus();
    const cmos_time_t t = {2024u, 2u, 29u, 12u, 0u, 0u};
    TEST_ASSERT_TRUE(ds3231_write_time(&bus, &t));
    TEST_ASSERT_EQUAL_HEX8(0x05u, sim.reg[3]); /* Thursday */
    TEST_ASSERT_EQUAL_HEX8(0x29u, sim.reg[4]);
    TEST_ASSERT_EQUAL_HEX8(0x02u, sim.reg[5]);
    TEST_ASSERT_EQUAL_HEX8(0x24u, sim.reg[6]);
    cmos_time_t u;
    TEST_ASSERT_EQUAL_INT(DS3231_OK, ds3231_read_time(&bus, &u));
    assert_time(&u, 2024u, 2u, 29u, 12u, 0u, 0u);
}

static void test_ds3231_osf_and_write_clears_it(void)
{
    setup_bus();
    set_regs(0x10u, 0x20u, 0x08u, 0x03u, 0x04u, 0x05u, 0x26u);
    sim.reg[DS3231_REG_STATUS] = 0x88u; /* OSF + EN32kHz */
    cmos_time_t t;
    TEST_ASSERT_EQUAL_INT(DS3231_OSF, ds3231_read_time(&bus, &t));
    assert_time(&t, 2026u, 5u, 4u, 8u, 20u, 10u); /* still decoded */
    const cmos_time_t n = {2026u, 10u, 30u, 12u, 0u, 0u};
    TEST_ASSERT_TRUE(ds3231_write_time(&bus, &n));
    TEST_ASSERT_EQUAL_HEX8(0x08u, sim.reg[DS3231_REG_STATUS]); /* OSF cleared, EN32kHz kept */
    TEST_ASSERT_EQUAL_INT(DS3231_OK, ds3231_read_time(&bus, &t));
    set_regs(0x7Au, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u); /* garbage and OSF: OSF wins */
    sim.reg[DS3231_REG_STATUS] = 0x80u;
    TEST_ASSERT_EQUAL_INT(DS3231_OSF, ds3231_read_time(&bus, &t));
}

static void test_ds3231_write_clears_eosc_only_when_set(void)
{
    setup_bus();
    const cmos_time_t n = {2026u, 11u, 20u, 14u, 3u, 5u};
    TEST_ASSERT_TRUE(ds3231_write_time(&bus, &n));
    TEST_ASSERT_EQUAL_UINT32(1u, sim.writes); /* only 00h-06h: EOSC and OSF were clear */
    TEST_ASSERT_EQUAL_HEX8(0x1Cu, sim.reg[DS3231_REG_CONTROL]);
    sim.reg[DS3231_REG_CONTROL] = 0x9Cu; /* EOSC: the oscillator would stop on battery */
    sim.writes = 0u;
    TEST_ASSERT_TRUE(ds3231_write_time(&bus, &n));
    TEST_ASSERT_EQUAL_UINT32(2u, sim.writes);
    TEST_ASSERT_EQUAL_HEX8(0x1Cu, sim.reg[DS3231_REG_CONTROL]);
}

static void test_ds3231_garbage_registers_invalid(void)
{
    cmos_time_t t;
    setup_bus();
    set_regs(0x7Au, 0x00u, 0x00u, 0x01u, 0x01u, 0x01u, 0x26u); /* seconds digit > 9 */
    TEST_ASSERT_EQUAL_INT(DS3231_INVALID, ds3231_read_time(&bus, &t));
    set_regs(0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u); /* month 0, day 0, day of week 0 */
    TEST_ASSERT_EQUAL_INT(DS3231_INVALID, ds3231_read_time(&bus, &t));
    set_regs(0x00u, 0x00u, 0x00u, 0x00u, 0x01u, 0x01u, 0x26u); /* only the day of week 0 */
    TEST_ASSERT_EQUAL_INT(DS3231_INVALID, ds3231_read_time(&bus, &t));
    set_regs(0x00u, 0x60u, 0x00u, 0x01u, 0x01u, 0x01u, 0x26u); /* minute 60 */
    TEST_ASSERT_EQUAL_INT(DS3231_INVALID, ds3231_read_time(&bus, &t));
}

static void test_ds3231_write_rejects_bad_fields(void)
{
    static const cmos_time_t bad[] = {
        {1999u, 10u, 30u, 12u, 0u, 0u}, {2200u, 10u, 30u, 12u, 0u, 0u}, {2026u, 13u, 30u, 12u, 0u, 0u},
        {2026u, 0u, 30u, 12u, 0u, 0u},  {2026u, 10u, 0u, 12u, 0u, 0u},  {2026u, 10u, 30u, 24u, 0u, 0u},
        {2026u, 10u, 30u, 12u, 60u, 0u}, {2026u, 10u, 30u, 12u, 0u, 60u},
    };
    setup_bus();
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        uint8_t r[DS3231_TIME_REGS] = {0xEEu};
        TEST_ASSERT_FALSE(ds3231_write_time(&bus, &bad[i]));
        TEST_ASSERT_FALSE(ds3231_encode(&bad[i], r));
        TEST_ASSERT_EQUAL_HEX8(0xEEu, r[0]); /* untouched */
    }
    TEST_ASSERT_EQUAL_UINT32(0u, sim.reads + sim.writes + sim.fails); /* nothing on the bus */
}

static void test_ds3231_invalid_dates(void)
{
    cmos_time_t t = {2026u, 2u, 29u, 0u, 0u, 0u};
    setup_bus();
    TEST_ASSERT_FALSE(ds3231_write_time(&bus, &t)); /* 2026 is no leap year */
    t.year = 2100u;
    TEST_ASSERT_FALSE(ds3231_write_time(&bus, &t)); /* 2100 is none either */
    t.year = 2000u;
    TEST_ASSERT_TRUE(ds3231_write_time(&bus, &t));  /* 2000 is one */
    t.year = 2026u;
    t.month = 4u;
    t.day = 31u;
    TEST_ASSERT_FALSE(ds3231_write_time(&bus, &t));
    setup_bus();
    set_regs(0x00u, 0x00u, 0x00u, 0x01u, 0x31u, 0x04u, 0x26u); /* 31 April in the registers */
    TEST_ASSERT_EQUAL_INT(DS3231_INVALID, ds3231_read_time(&bus, &t));
    set_regs(0x00u, 0x00u, 0x00u, 0x01u, 0x29u, 0x02u, 0x25u); /* 29.02.2025 */
    TEST_ASSERT_EQUAL_INT(DS3231_INVALID, ds3231_read_time(&bus, &t));
}

static void test_ds3231_temperature(void)
{
    int16_t q = 0;
    setup_bus();
    sim.reg[0x11] = 25u;
    sim.reg[0x12] = 0x40u; /* +.25 */
    TEST_ASSERT_TRUE(ds3231_temperature(&bus, &q));
    TEST_ASSERT_EQUAL_INT16(101, q);
    sim.reg[0x11] = 0xFBu; /* -5 */
    sim.reg[0x12] = 0xC0u; /* +.75 -> -4.25 */
    TEST_ASSERT_TRUE(ds3231_temperature(&bus, &q));
    TEST_ASSERT_EQUAL_INT16(-17, q);
}

static void test_ds3231_transfer_fails_midway(void)
{
    setup_bus();
    sim.reg[DS3231_REG_STATUS] = 0x88u;
    const cmos_time_t n = {2026u, 11u, 20u, 14u, 3u, 5u};
    pass = 1u; /* the time registers go out, reading 0Eh fails */
    TEST_ASSERT_FALSE(ds3231_write_time(&failing, &n));
    TEST_ASSERT_EQUAL_HEX8(0x05u, sim.reg[0]);
    TEST_ASSERT_EQUAL_HEX8(0x88u, sim.reg[DS3231_REG_STATUS]); /* OSF still set */
    pass = 1u; /* 00h-06h read, 0Fh fails */
    cmos_time_t t;
    TEST_ASSERT_EQUAL_INT(DS3231_NO_DEVICE, ds3231_read_time(&failing, &t));
    pass = 0u;
    TEST_ASSERT_FALSE(ds3231_probe(&failing));
}

static void test_ds3231_sim_registers(void)
{
    ds3231_sim_init(&sim);
    ds3231_sim_bus(&sim, &bus);
    static const uint8_t power_on[DS3231_REGS] = {0x00u, 0x00u, 0x00u, 0x01u, 0x01u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u,
                                                  0x00u, 0x00u, 0x00u, 0x00u, 0x1Cu, 0x88u, 0x00u, 0x19u, 0x00u};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(power_on, sim.reg, DS3231_REGS);
    TEST_ASSERT_TRUE(sim.present);
    TEST_ASSERT_FALSE(sim.dirty);
    sim.reg[DS3231_REG_STATUS] = 0x08u;
    uint8_t v = 0x80u; /* writing 1 to OSF does not set it; EN32kHz written 0 */
    TEST_ASSERT_TRUE(bus.write(bus.ctx, DS3231_REG_STATUS, &v, 1u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, sim.reg[DS3231_REG_STATUS]);
    sim.reg[DS3231_REG_STATUS] = 0x8Fu; /* OSF, EN32kHz, BSY, A2F, A1F */
    v = 0x08u;
    TEST_ASSERT_TRUE(bus.write(bus.ctx, DS3231_REG_STATUS, &v, 1u));
    TEST_ASSERT_EQUAL_HEX8(0x0Cu, sim.reg[DS3231_REG_STATUS]); /* flags cleared, EN32kHz written, BSY kept */
    const uint8_t temp[2] = {0x55u, 0x40u};
    TEST_ASSERT_TRUE(bus.write(bus.ctx, DS3231_REG_TEMP, temp, 2u)); /* accepted, ignored */
    TEST_ASSERT_EQUAL_HEX8(0x19u, sim.reg[DS3231_REG_TEMP]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, sim.reg[DS3231_REG_TEMP + 1u]);
    TEST_ASSERT_TRUE(sim.dirty);
    TEST_ASSERT_EQUAL_UINT32(3u, sim.writes);
    uint8_t b[2];
    TEST_ASSERT_FALSE(bus.read(bus.ctx, 0x12u, b, 2u)); /* beyond 12h */
    TEST_ASSERT_FALSE(bus.read(bus.ctx, 0x00u, b, 0u));
    TEST_ASSERT_TRUE(bus.read(bus.ctx, 0x12u, b, 1u));
    TEST_ASSERT_EQUAL_UINT32(2u, sim.fails);
    TEST_ASSERT_EQUAL_UINT32(1u, sim.reads);
}

static void test_ds3231_sim_text(void)
{
    ds3231_sim_init(&sim);
    ds3231_sim_bus(&sim, &bus);
    char text[DS3231_SIM_TEXT_MAX];
    ds3231_sim_save_text(&sim, text, sizeof text);
    TEST_ASSERT_EQUAL_STRING("00 00 00 01 01 01 00 00 00 00 00 00 00 00 1C 88 00 19 00\n", text);
    TEST_ASSERT_TRUE(ds3231_sim_load_text(&sim, "05 03 14 06 20 11 26 00 00 00 00 00 00 00 1c 08 00 19 00\r\n"));
    cmos_time_t t;
    TEST_ASSERT_EQUAL_INT(DS3231_OK, ds3231_read_time(&bus, &t));
    assert_time(&t, 2026u, 11u, 20u, 14u, 3u, 5u);
    ds3231_sim_save_text(&sim, text, sizeof text);
    TEST_ASSERT_EQUAL_STRING("05 03 14 06 20 11 26 00 00 00 00 00 00 00 1C 08 00 19 00\n", text);
    static const char *const bad[] = {
        "05 03 14 06 20 11 26 00 00 00 00 00 00 00 1C 08 00 19",        /* 18 numbers */
        "05 03 14 06 20 11 26 00 00 00 00 00 00 00 1C 08 00 19 00 00",  /* 20 */
        "05 03 14 06 20 11 26 00 00 00 00 00 00 00 1C 08 00 19 0G",     /* not hex */
        "05 03 14 06 20 11 26 00 00 00 00 00 00 00 1C 08 00 19 000",    /* three digits */
        "5 03 14 06 20 11 26 00 00 00 00 00 00 00 1C 08 00 19 00 00",   /* one digit */
        "",
    };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++)
        TEST_ASSERT_FALSE(ds3231_sim_load_text(&sim, bad[i]));
    TEST_ASSERT_EQUAL_HEX8(0x05u, sim.reg[0]); /* untouched */
}
/* the OSF survives the text form (save -> load) and a sim state without OSF stays so */
static void test_ds3231_sim_text_keeps_osf(void)
{
    ds3231_sim_t a, b;
    char text[DS3231_SIM_TEXT_MAX];
    ds3231_sim_init(&a); /* OSF set */
    ds3231_sim_init(&b);
    ds3231_sim_save_text(&a, text, sizeof text);
    TEST_ASSERT_TRUE(ds3231_sim_load_text(&b, text));
    TEST_ASSERT_EQUAL_HEX8(0x88u, b.reg[DS3231_REG_STATUS]);
    ds3231_bus_t bb;
    ds3231_sim_bus(&b, &bb);
    cmos_time_t t;
    TEST_ASSERT_EQUAL_INT(DS3231_OSF, ds3231_read_time(&bb, &t));
    a.reg[DS3231_REG_STATUS] = 0x08u; /* OSF clear */
    ds3231_sim_save_text(&a, text, sizeof text);
    TEST_ASSERT_TRUE(ds3231_sim_load_text(&b, text));
    TEST_ASSERT_EQUAL_HEX8(0x08u, b.reg[DS3231_REG_STATUS]);
}

void run_ds3231_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_ds3231_weekday);
    RUN_TEST(test_ds3231_probe_present_and_absent);
    RUN_TEST(test_ds3231_read_24h);
    RUN_TEST(test_ds3231_read_12h_registers);
    RUN_TEST(test_ds3231_century_bit);
    RUN_TEST(test_ds3231_write_registers);
    RUN_TEST(test_ds3231_write_forces_24h_mode);
    RUN_TEST(test_ds3231_leap_day_roundtrip);
    RUN_TEST(test_ds3231_osf_and_write_clears_it);
    RUN_TEST(test_ds3231_write_clears_eosc_only_when_set);
    RUN_TEST(test_ds3231_garbage_registers_invalid);
    RUN_TEST(test_ds3231_write_rejects_bad_fields);
    RUN_TEST(test_ds3231_invalid_dates);
    RUN_TEST(test_ds3231_temperature);
    RUN_TEST(test_ds3231_transfer_fails_midway);
    RUN_TEST(test_ds3231_sim_registers);
    RUN_TEST(test_ds3231_sim_text);
    RUN_TEST(test_ds3231_sim_text_keeps_osf);
}
