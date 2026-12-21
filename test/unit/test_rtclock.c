/* test/unit/test_rtclock.c - the machine's clock hook (machine_set_clock_hook, ports 70h/71h) and the
 * battery clock glue (rp2atu/rtclock.h) on a simulated DS3231: start with a valid / stopped (OSF) / invalid / missing
 * chip, the guest's clock sets as one snapshot per notice, written only by rtclock_poll. */
#include <string.h>

#include "rp2atu/bios.h"
#include "rp2atu/ds3231_sim.h"
#include "rp2atu/machine.h"
#include "rp2atu/rtclock.h"
#include "test_cga_card_helper.h"
#include "test_suites.h"
#include "unity.h"

static uint8_t ram[MACHINE_RAM_SIZE];
static uint8_t rom[MACHINE_ROM_SIZE];
static machine_t m;
static ds3231_sim_t sim;
static ds3231_bus_t bus;
static rtclock_t rc;

/* the chip of the host ctests: 2026-11-20 14:03:05 (Friday), OSF clear, 25 C */
static const char preset[] = "05 03 14 06 20 11 26 00 00 00 00 00 00 00 1C 08 00 19 00\n";

/* A machine (never run: only its ports are used) and a new simulated chip (OSF set). */
static void setup(void)
{
    memset(ram, 0, sizeof ram);
    memset(rom, 0, sizeof rom);
    machine_config_t cfg = {0u, test_cga_card()};
    machine_mem_t mem = {ram, rom, NULL};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    ds3231_sim_init(&sim);
    ds3231_sim_bus(&sim, &bus);
    rtclock_init(&rc, &bus);
}

static void setup_preset(void)
{
    setup();
    TEST_ASSERT_TRUE(ds3231_sim_load_text(&sim, preset));
    TEST_ASSERT_EQUAL_INT(DS3231_OK, rtclock_start(&rc, &m));
}

static void io_out(uint16_t p, uint8_t v) { m.cpu.bus.out8(m.cpu.bus.ctx, p, v); }
static void cmos_wr(uint8_t reg, uint8_t v)
{
    io_out(0x70u, reg);
    io_out(0x71u, v);
}

static void assert_cmos(unsigned y, unsigned mo, unsigned d, unsigned h, unsigned mi, unsigned s)
{
    cmos_time_t t;
    cmos_get_time(&m.cmos, &t);
    TEST_ASSERT_EQUAL_UINT16(y, t.year);
    TEST_ASSERT_EQUAL_UINT8(mo, t.month);
    TEST_ASSERT_EQUAL_UINT8(d, t.day);
    TEST_ASSERT_EQUAL_UINT8(h, t.hour);
    TEST_ASSERT_EQUAL_UINT8(mi, t.min);
    TEST_ASSERT_EQUAL_UINT8(s, t.sec);
}

static void assert_describe(const char *want)
{
    char buf[64];
    rtclock_describe(&rc, buf, sizeof buf);
    TEST_ASSERT_EQUAL_STRING(want, buf);
}

static void test_rtclock_start_valid(void)
{
    setup_preset();
    TEST_ASSERT_TRUE(rtclock_present(&rc));
    assert_cmos(2026u, 11u, 20u, 14u, 3u, 5u);
    TEST_ASSERT_TRUE(m.clock_fn == rtclock_clock_written);
    TEST_ASSERT_TRUE(m.clock_ctx == &rc);
    assert_describe("DS3231 2026-11-20 14:03:05 (25 C)");
    TEST_ASSERT_EQUAL_STRING("DS3231", rtclock_box_name(&rc));
    TEST_ASSERT_EQUAL_UINT32(0u, sim.writes);
    TEST_ASSERT_FALSE(rtclock_pending(&rc));
}

static void test_rtclock_start_osf(void)
{
    setup(); /* a new chip: 2000-01-01, OSF */
    TEST_ASSERT_EQUAL_INT(DS3231_OSF, rtclock_start(&rc, &m));
    assert_cmos(1990u, 1u, 1u, 0u, 0u, 0u); /* MACHINE_AT_RTC_DEFAULT kept */
    TEST_ASSERT_TRUE(m.clock_fn == rtclock_clock_written); /* DOS may set it */
    assert_describe("DS3231 time invalid (OSF)");
    TEST_ASSERT_EQUAL_STRING("DS3231 invalid", rtclock_box_name(&rc));
}

static void test_rtclock_start_invalid(void)
{
    setup();
    TEST_ASSERT_TRUE(ds3231_sim_load_text(&sim, "05 03 14 06 31 04 26 00 00 00 00 00 00 00 1C 08 00 19 00"));
    TEST_ASSERT_EQUAL_INT(DS3231_INVALID, rtclock_start(&rc, &m)); /* 31 April */
    assert_cmos(1990u, 1u, 1u, 0u, 0u, 0u);
    assert_describe("DS3231 time invalid");
    TEST_ASSERT_EQUAL_STRING("DS3231 invalid", rtclock_box_name(&rc));
}

static void test_rtclock_start_absent(void)
{
    setup();
    sim.present = false;
    TEST_ASSERT_EQUAL_INT(DS3231_NO_DEVICE, rtclock_start(&rc, &m));
    TEST_ASSERT_FALSE(rtclock_present(&rc));
    TEST_ASSERT_NULL(m.clock_fn);
    assert_cmos(1990u, 1u, 1u, 0u, 0u, 0u);
    assert_describe("none");
    TEST_ASSERT_NULL(rtclock_box_name(&rc));
    uint32_t fails = sim.fails;
    TEST_ASSERT_EQUAL_INT(DS3231_NO_DEVICE, rtclock_read(&rc));
    TEST_ASSERT_EQUAL_UINT32(fails, sim.fails); /* no bus access without a chip */
    cmos_wr(0x00u, 0x30u);
    TEST_ASSERT_FALSE(rtclock_pending(&rc));
    TEST_ASSERT_FALSE(rtclock_poll(&rc));
}

static void test_rtclock_no_bus(void)
{
    setup();
    rtclock_init(&rc, NULL);
    TEST_ASSERT_EQUAL_INT(DS3231_NO_DEVICE, rtclock_start(&rc, &m));
    TEST_ASSERT_EQUAL_UINT32(0u, sim.reads + sim.fails); /* the bus was never used */
    TEST_ASSERT_NULL(m.clock_fn);
    assert_describe("none");
}

static void test_rtclock_direct_write(void)
{
    setup_preset();
    cmos_wr(0x00u, 0x30u); /* seconds, SET clear (register B 02h: BCD, 24 h) */
    TEST_ASSERT_EQUAL_UINT32(1u, rc.notices);
    TEST_ASSERT_FALSE(m.cmos.clock_written); /* taken by the machine */
    TEST_ASSERT_TRUE(rtclock_pending(&rc));
    TEST_ASSERT_EQUAL_UINT32(0u, sim.writes); /* the hook does not touch the bus */
    TEST_ASSERT_TRUE(rtclock_poll(&rc));
    static const uint8_t want[DS3231_TIME_REGS] = {0x30u, 0x03u, 0x14u, 0x06u, 0x20u, 0x11u, 0x26u};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, sim.reg, DS3231_TIME_REGS);
    TEST_ASSERT_EQUAL_UINT32(1u, sim.writes);
    TEST_ASSERT_EQUAL_UINT32(1u, rc.writes);
    TEST_ASSERT_FALSE(rtclock_pending(&rc));
    TEST_ASSERT_FALSE(rtclock_poll(&rc)); /* nothing left */
    TEST_ASSERT_EQUAL_UINT32(1u, sim.writes);
}

/* as the BIOS's INT 1Ah AH=03h/05h: SET held while the registers change - one notice at the end */
static void test_rtclock_set_cycle(void)
{
    setup(); /* a new chip: OSF */
    rtclock_start(&rc, &m);
    cmos_wr(0x0Bu, 0x82u); /* SET */
    cmos_wr(0x04u, 0x08u);
    cmos_wr(0x02u, 0x15u);
    cmos_wr(0x00u, 0x00u);
    cmos_wr(0x32u, 0x20u);
    cmos_wr(0x09u, 0x30u);
    cmos_wr(0x08u, 0x12u);
    cmos_wr(0x07u, 0x24u);
    TEST_ASSERT_EQUAL_UINT32(0u, rc.notices);
    cmos_wr(0x0Bu, 0x02u); /* SET off */
    TEST_ASSERT_EQUAL_UINT32(1u, rc.notices);
    TEST_ASSERT_TRUE(rtclock_poll(&rc));
    static const uint8_t want[DS3231_TIME_REGS] = {0x00u, 0x15u, 0x08u, 0x03u, 0x24u, 0x12u, 0x30u};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, sim.reg, DS3231_TIME_REGS);
    TEST_ASSERT_EQUAL_HEX8(0x08u, sim.reg[DS3231_REG_STATUS]); /* OSF cleared */
    TEST_ASSERT_EQUAL_INT(DS3231_OK, rtclock_read(&rc));
    assert_describe("DS3231 2030-12-24 08:15:00 (25 C)");
    TEST_ASSERT_EQUAL_STRING("DS3231", rtclock_box_name(&rc));
}

/* alarm registers, A/B without a staged clock write (PCTEST PIC.8, INT 15h waits), shutdown byte, plain RAM */
static void test_rtclock_other_writes_no_notice(void)
{
    setup_preset();
    cmos_wr(0x01u, 0x10u);
    cmos_wr(0x03u, 0x10u);
    cmos_wr(0x05u, 0x10u);
    cmos_wr(0x0Au, 0x26u);
    cmos_wr(0x0Bu, 0x42u);
    cmos_wr(0x0Bu, 0x02u);
    cmos_wr(0x0Fu, 0x00u);
    cmos_wr(0x3Fu, 0xA5u);
    TEST_ASSERT_EQUAL_UINT32(0u, rc.notices);
    TEST_ASSERT_FALSE(rtclock_pending(&rc));
}

static void test_rtclock_latest_snapshot(void)
{
    setup_preset();
    cmos_wr(0x00u, 0x10u);
    cmos_wr(0x00u, 0x20u);
    TEST_ASSERT_EQUAL_UINT32(2u, rc.notices);
    TEST_ASSERT_TRUE(rtclock_poll(&rc));
    TEST_ASSERT_EQUAL_HEX8(0x20u, sim.reg[0]);
    TEST_ASSERT_EQUAL_UINT32(1u, sim.writes);
}

static void test_rtclock_rejects_out_of_range(void)
{
    setup_preset();
    cmos_wr(0x32u, 0x19u); /* century 19: 1926 */
    TEST_ASSERT_EQUAL_UINT32(1u, rc.notices);
    TEST_ASSERT_FALSE(rtclock_poll(&rc));
    TEST_ASSERT_EQUAL_UINT32(1u, rc.rejected);
    TEST_ASSERT_EQUAL_UINT32(0u, sim.writes);
    TEST_ASSERT_FALSE(rtclock_pending(&rc));
}

static void test_rtclock_write_error(void)
{
    setup_preset();
    sim.present = false; /* the module was pulled */
    cmos_wr(0x00u, 0x30u);
    TEST_ASSERT_FALSE(rtclock_poll(&rc));
    TEST_ASSERT_EQUAL_UINT32(1u, rc.errors);
    TEST_ASSERT_EQUAL_UINT32(0u, rc.writes);
}

/* a failed write keeps the snapshot for the next poll; dropped after RTCLOCK_WRITE_TRIES failures */
static void test_rtclock_write_retry(void)
{
    setup_preset();
    sim.present = false; /* a bus error */
    cmos_wr(0x00u, 0x30u);
    TEST_ASSERT_FALSE(rtclock_poll(&rc));
    TEST_ASSERT_TRUE(rtclock_pending(&rc)); /* kept for another try */
    sim.present = true;
    TEST_ASSERT_TRUE(rtclock_poll(&rc));
    TEST_ASSERT_EQUAL_HEX8(0x30u, sim.reg[0]);
    TEST_ASSERT_EQUAL_UINT32(1u, rc.errors);
    TEST_ASSERT_EQUAL_UINT32(1u, rc.writes);
    TEST_ASSERT_FALSE(rtclock_pending(&rc));
}

static void test_rtclock_write_retry_gives_up(void)
{
    setup_preset();
    sim.present = false;
    cmos_wr(0x00u, 0x30u);
    for (unsigned i = 1u; i < RTCLOCK_WRITE_TRIES; i++) {
        TEST_ASSERT_FALSE(rtclock_poll(&rc));
        TEST_ASSERT_TRUE(rtclock_pending(&rc));
    }
    TEST_ASSERT_FALSE(rtclock_poll(&rc)); /* the last try */
    TEST_ASSERT_FALSE(rtclock_pending(&rc));
    TEST_ASSERT_EQUAL_UINT32(RTCLOCK_WRITE_TRIES, rc.errors);
    TEST_ASSERT_EQUAL_UINT32(1u, rc.dropped);
    TEST_ASSERT_FALSE(rtclock_poll(&rc)); /* nothing left: no bus access */
    TEST_ASSERT_EQUAL_UINT32(RTCLOCK_WRITE_TRIES, rc.errors);
    /* a new notice starts with a full set of tries */
    cmos_wr(0x00u, 0x31u);
    TEST_ASSERT_FALSE(rtclock_poll(&rc));
    TEST_ASSERT_TRUE(rtclock_pending(&rc));
    sim.present = true;
    TEST_ASSERT_TRUE(rtclock_poll(&rc));
    TEST_ASSERT_EQUAL_HEX8(0x31u, sim.reg[0]);
}

/* a written time is the state shown (box after a warm start, start line) without another read */
static void test_rtclock_write_updates_state(void)
{
    setup(); /* a new chip: OSF */
    rtclock_start(&rc, &m);
    TEST_ASSERT_EQUAL_STRING("DS3231 invalid", rtclock_box_name(&rc));
    cmos_wr(0x0Bu, 0x82u);
    cmos_wr(0x09u, 0x27u);
    cmos_wr(0x08u, 0x03u);
    cmos_wr(0x07u, 0x15u);
    cmos_wr(0x04u, 0x09u);
    cmos_wr(0x02u, 0x45u);
    cmos_wr(0x00u, 0x10u);
    cmos_wr(0x32u, 0x20u);
    cmos_wr(0x0Bu, 0x02u);
    TEST_ASSERT_TRUE(rtclock_poll(&rc));
    TEST_ASSERT_EQUAL_INT(DS3231_OK, rc.status);
    TEST_ASSERT_EQUAL_STRING("DS3231", rtclock_box_name(&rc));
    assert_describe("DS3231 2027-03-15 09:45:10 (25 C)"); /* no rtclock_read in between */
}

/* SET on and off without a clock register write in between gives no notice - neither before nor after
 * a complete SET cycle (cmos.c: clock_staged and its reset) */
static void test_rtclock_set_cycle_without_clock_write(void)
{
    setup_preset();
    cmos_wr(0x0Bu, 0x82u);
    cmos_wr(0x0Bu, 0x02u);
    TEST_ASSERT_EQUAL_UINT32(0u, rc.notices);
    cmos_wr(0x0Bu, 0x82u);
    cmos_wr(0x00u, 0x30u);
    cmos_wr(0x0Bu, 0x02u);
    TEST_ASSERT_EQUAL_UINT32(1u, rc.notices);
    TEST_ASSERT_TRUE(rtclock_poll(&rc));
    cmos_wr(0x0Bu, 0x82u);
    cmos_wr(0x0Bu, 0x02u);
    cmos_wr(0x0Bu, 0x82u);
    cmos_wr(0x01u, 0x10u); /* an alarm register */
    cmos_wr(0x0Bu, 0x02u);
    TEST_ASSERT_EQUAL_UINT32(1u, rc.notices);
    TEST_ASSERT_FALSE(rtclock_pending(&rc));
    TEST_ASSERT_EQUAL_UINT32(1u, sim.writes);
}

static void test_rtclock_read_error(void)
{
    setup_preset();
    sim.present = false;
    TEST_ASSERT_EQUAL_INT(DS3231_NO_DEVICE, rtclock_read(&rc));
    TEST_ASSERT_EQUAL_UINT32(1u, rc.errors);
    TEST_ASSERT_TRUE(rtclock_present(&rc)); /* present since the start */
    assert_describe("DS3231 read error");
    TEST_ASSERT_EQUAL_STRING("DS3231 invalid", rtclock_box_name(&rc));
}

static void test_machine_clock_hook_kept_and_removed(void)
{
    setup_preset();
    machine_reset(&m);
    cmos_wr(0x00u, 0x40u);
    TEST_ASSERT_EQUAL_UINT32(1u, rc.notices); /* kept by machine_reset */
    machine_set_clock_hook(&m, NULL, NULL);
    cmos_wr(0x00u, 0x41u);
    TEST_ASSERT_EQUAL_UINT32(1u, rc.notices);
    TEST_ASSERT_FALSE(m.cmos.clock_written); /* cleared also without a hook */
}

/* the guest's clock through a SET cycle (as INT 1Ah AH=03h/05h): one notice */
static void set_cmos(unsigned y, unsigned mo, unsigned d, unsigned h, unsigned mi, unsigned s)
{
#define BCD(v) ((uint8_t)((((v) / 10u) << 4) | ((v) % 10u)))
    cmos_wr(0x0Bu, 0x82u);
    cmos_wr(0x32u, BCD(y / 100u));
    cmos_wr(0x09u, BCD(y % 100u));
    cmos_wr(0x08u, BCD(mo));
    cmos_wr(0x07u, BCD(d));
    cmos_wr(0x04u, BCD(h));
    cmos_wr(0x02u, BCD(mi));
    cmos_wr(0x00u, BCD(s));
    cmos_wr(0x0Bu, 0x02u);
#undef BCD
}

/* the FreeDOS kernel sets the clock at every boot with the time it just read (up to about
 * 1 s behind the DS3231) - a set less than RTCLOCK_KEEP_SECONDS away from the chip's valid time is not written */
static void test_rtclock_close_set_not_written(void)
{
    setup_preset(); /* 2026-11-20 14:03:05 */
    set_cmos(2026u, 11u, 20u, 14u, 3u, 4u); /* 1 s behind */
    TEST_ASSERT_TRUE(rtclock_pending(&rc));
    TEST_ASSERT_FALSE(rtclock_poll(&rc)); /* nothing written ... */
    TEST_ASSERT_FALSE(rtclock_pending(&rc)); /* ... but done */
    TEST_ASSERT_EQUAL_UINT32(0u, sim.writes);
    TEST_ASSERT_EQUAL_UINT32(0u, rc.writes);
    TEST_ASSERT_EQUAL_UINT32(1u, rc.unchanged);
    TEST_ASSERT_EQUAL_UINT32(0u, rc.errors);
    TEST_ASSERT_EQUAL_HEX8(0x05u, sim.reg[0]);
    TEST_ASSERT_EQUAL_INT(DS3231_OK, rc.status);
    assert_describe("DS3231 2026-11-20 14:03:05 (25 C)"); /* the chip's time */
    set_cmos(2026u, 11u, 20u, 14u, 3u, 6u); /* 1 s ahead */
    TEST_ASSERT_FALSE(rtclock_poll(&rc));
    set_cmos(2026u, 11u, 20u, 14u, 3u, 5u); /* the same */
    TEST_ASSERT_FALSE(rtclock_poll(&rc));
    TEST_ASSERT_EQUAL_UINT32(3u, rc.unchanged);
    TEST_ASSERT_EQUAL_UINT32(0u, sim.writes);
}

static void test_rtclock_two_seconds_written(void)
{
    setup_preset();
    set_cmos(2026u, 11u, 20u, 14u, 3u, 3u); /* 2 s behind */
    TEST_ASSERT_TRUE(rtclock_poll(&rc));
    TEST_ASSERT_EQUAL_HEX8(0x03u, sim.reg[0]);
    set_cmos(2026u, 11u, 20u, 14u, 3u, 5u); /* 2 s ahead of the chip's new time */
    TEST_ASSERT_TRUE(rtclock_poll(&rc));
    TEST_ASSERT_EQUAL_HEX8(0x05u, sim.reg[0]);
    TEST_ASSERT_EQUAL_UINT32(2u, rc.writes);
    TEST_ASSERT_EQUAL_UINT32(0u, rc.unchanged);
}

/* the distance over the whole date/time: across midnight and the year 1 s apart, same time of day 1 day apart */
static void test_rtclock_close_set_across_midnight(void)
{
    setup();
    TEST_ASSERT_TRUE(ds3231_sim_load_text(&sim, "59 59 23 05 31 12 26 00 00 00 00 00 00 00 1C 08 00 19 00"));
    TEST_ASSERT_EQUAL_INT(DS3231_OK, rtclock_start(&rc, &m)); /* 2026-12-31 23:59:59 */
    set_cmos(2027u, 1u, 1u, 0u, 0u, 0u);
    TEST_ASSERT_FALSE(rtclock_poll(&rc));
    TEST_ASSERT_EQUAL_UINT32(1u, rc.unchanged);
    TEST_ASSERT_EQUAL_UINT32(0u, sim.writes);
    set_cmos(2026u, 12u, 30u, 23u, 59u, 59u); /* a day earlier */
    TEST_ASSERT_TRUE(rtclock_poll(&rc));
    static const uint8_t want[DS3231_TIME_REGS] = {0x59u, 0x59u, 0x23u, 0x04u, 0x30u, 0x12u, 0x26u};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, sim.reg, DS3231_TIME_REGS);
    set_cmos(2026u, 12u, 31u, 0u, 0u, 0u); /* the next day, 1 s later */
    TEST_ASSERT_FALSE(rtclock_poll(&rc));
    TEST_ASSERT_EQUAL_UINT32(2u, rc.unchanged);
}

/* a stopped oscillator (OSF) or EOSC set: written even with the same time (clears OSF/EOSC) */
static void test_rtclock_close_set_written_with_osf(void)
{
    setup(); /* a new chip: 2000-01-01 00:00:00, OSF */
    rtclock_start(&rc, &m);
    set_cmos(2000u, 1u, 1u, 0u, 0u, 0u);
    TEST_ASSERT_TRUE(rtclock_poll(&rc));
    TEST_ASSERT_EQUAL_HEX8(0x08u, sim.reg[DS3231_REG_STATUS]);
    TEST_ASSERT_EQUAL_UINT32(0u, rc.unchanged);
}

static void test_rtclock_close_set_written_with_eosc(void)
{
    setup();
    TEST_ASSERT_TRUE(ds3231_sim_load_text(&sim, "05 03 14 06 20 11 26 00 00 00 00 00 00 00 9C 08 00 19 00"));
    TEST_ASSERT_EQUAL_INT(DS3231_OK, rtclock_start(&rc, &m));
    set_cmos(2026u, 11u, 20u, 14u, 3u, 5u);
    TEST_ASSERT_TRUE(rtclock_poll(&rc));
    TEST_ASSERT_EQUAL_HEX8(0x1Cu, sim.reg[DS3231_REG_CONTROL]);
    TEST_ASSERT_EQUAL_UINT32(0u, rc.unchanged);
}

/* the chip cannot be read before the write: written as before */
static void test_rtclock_close_set_read_fails(void)
{
    setup_preset();
    set_cmos(2026u, 11u, 20u, 14u, 3u, 5u);
    sim.present = false;
    TEST_ASSERT_FALSE(rtclock_poll(&rc));
    TEST_ASSERT_EQUAL_UINT32(1u, rc.errors); /* the failed write, not the read before it */
    TEST_ASSERT_TRUE(rtclock_pending(&rc));
    sim.present = true;
    TEST_ASSERT_FALSE(rtclock_poll(&rc)); /* now readable and the same: done without a write */
    TEST_ASSERT_FALSE(rtclock_pending(&rc));
    TEST_ASSERT_EQUAL_UINT32(1u, rc.unchanged);
}

/* leap years in the distance: 2000 and 2024 are, 2100 is not */
static void test_rtclock_close_set_leap_years(void)
{
    static const char *const chip[] = {"59 59 23 03 29 02 00 00 00 00 00 00 00 00 1C 08 00 19 00",
                                       "59 59 23 03 31 12 24 00 00 00 00 00 00 00 1C 08 00 19 00",
                                       "59 59 23 01 28 82 00 00 00 00 00 00 00 00 1C 08 00 19 00"};
    static const uint16_t year[] = {2000u, 2025u, 2100u};
    static const uint8_t month[] = {3u, 1u, 3u};
    for (unsigned i = 0u; i < 3u; i++) {
        setup();
        TEST_ASSERT_TRUE(ds3231_sim_load_text(&sim, chip[i]));
        TEST_ASSERT_EQUAL_INT(DS3231_OK, rtclock_start(&rc, &m));
        set_cmos(year[i], month[i], 1u, 0u, 0u, 0u); /* 1 s after the chip */
        TEST_ASSERT_FALSE(rtclock_poll(&rc));
        TEST_ASSERT_EQUAL_UINT32(1u, rc.unchanged);
        TEST_ASSERT_EQUAL_UINT32(0u, sim.writes);
    }
}

/* At every POST the CMOS clock takes the chip's time again - a warm restart keeps the CMOS, which
 * drifts on the emulator's time base; FreeDOS's write-back at the next boot then finds the chip's time (unchanged) */
static void test_rtclock_resync_after_drift(void)
{
    setup_preset(); /* 2026-11-20 14:03:05 */
    cmos_time_t drift = {2026u, 11u, 20u, 14u, 3u, 15u}; /* the CMOS 10 s ahead (rt time base) */
    machine_set_rtc(&m, &drift);
    TEST_ASSERT_EQUAL_UINT32(0u, rc.notices); /* no notice from the firmware's own set */
    TEST_ASSERT_EQUAL_INT(DS3231_OK, rtclock_resync(&rc, &m));
    assert_cmos(2026u, 11u, 20u, 14u, 3u, 5u);
    set_cmos(2026u, 11u, 20u, 14u, 3u, 5u); /* the kernel's write-back */
    TEST_ASSERT_FALSE(rtclock_poll(&rc));
    TEST_ASSERT_EQUAL_UINT32(1u, rc.unchanged);
    TEST_ASSERT_EQUAL_UINT32(0u, sim.writes);
}

/* a set made before the restart is written first; a set that cannot be written keeps the CMOS (it holds that time) */
static void test_rtclock_resync_pending_set(void)
{
    setup_preset();
    set_cmos(2026u, 11u, 21u, 9u, 30u, 0u);
    TEST_ASSERT_EQUAL_INT(DS3231_OK, rtclock_resync(&rc, &m)); /* written, then read back */
    TEST_ASSERT_EQUAL_UINT32(1u, sim.writes);
    assert_cmos(2026u, 11u, 21u, 9u, 30u, 0u);
    TEST_ASSERT_FALSE(rtclock_pending(&rc));

    setup_preset();
    set_cmos(2026u, 11u, 21u, 9u, 30u, 0u);
    sim.present = false; /* a bus error */
    TEST_ASSERT_EQUAL_INT(DS3231_NO_DEVICE, rtclock_resync(&rc, &m));
    TEST_ASSERT_TRUE(rtclock_pending(&rc)); /* still waiting */
    assert_cmos(2026u, 11u, 21u, 9u, 30u, 0u); /* not taken from the chip */
}

/* an invalid chip or none: the CMOS is left alone */
static void test_rtclock_resync_invalid_or_absent(void)
{
    setup(); /* OSF */
    TEST_ASSERT_EQUAL_INT(DS3231_OSF, rtclock_start(&rc, &m));
    cmos_time_t t = {2026u, 11u, 21u, 9u, 30u, 0u};
    machine_set_rtc(&m, &t);
    TEST_ASSERT_EQUAL_INT(DS3231_OSF, rtclock_resync(&rc, &m));
    assert_cmos(2026u, 11u, 21u, 9u, 30u, 0u);

    setup();
    sim.present = false;
    TEST_ASSERT_EQUAL_INT(DS3231_NO_DEVICE, rtclock_start(&rc, &m));
    TEST_ASSERT_EQUAL_INT(DS3231_NO_DEVICE, rtclock_resync(&rc, &m));
    TEST_ASSERT_EQUAL_UINT32(0u, rc.errors);
}

/* rp2atu_test: read-only mode drops every snapshot, no write transfer; start, re-read and resync work as usual */
static void test_rtclock_read_only_suppresses(void)
{
    setup_preset(); /* 2026-11-20 14:03:05 */
    rtclock_set_read_only(&rc, true);
    TEST_ASSERT_TRUE(rc.read_only);
    set_cmos(2030u, 1u, 2u, 3u, 4u, 5u); /* far from the chip: would be written */
    TEST_ASSERT_TRUE(rtclock_pending(&rc));
    uint32_t reads = sim.reads;
    TEST_ASSERT_FALSE(rtclock_poll(&rc));
    TEST_ASSERT_FALSE(rtclock_pending(&rc));
    TEST_ASSERT_EQUAL_UINT32(1u, rc.suppressed);
    TEST_ASSERT_EQUAL_UINT32(0u, rc.writes);
    TEST_ASSERT_EQUAL_UINT32(0u, sim.writes);
    TEST_ASSERT_FALSE(sim.dirty);
    TEST_ASSERT_EQUAL_UINT32(reads, sim.reads); /* not even a read */
    TEST_ASSERT_EQUAL_UINT32(0u, rc.rejected);
    TEST_ASSERT_EQUAL_UINT32(0u, rc.unchanged);
    set_cmos(1990u, 1u, 1u, 0u, 0u, 0u); /* out of range: suppressed as well, not rejected */
    TEST_ASSERT_FALSE(rtclock_poll(&rc));
    TEST_ASSERT_EQUAL_UINT32(2u, rc.suppressed);
    TEST_ASSERT_EQUAL_UINT32(0u, rc.rejected);
    TEST_ASSERT_EQUAL_UINT32(0u, sim.writes);
    /* the chip's state shown is still the one read */
    TEST_ASSERT_EQUAL_INT(DS3231_OK, rtclock_read(&rc));
    assert_describe("DS3231 2026-11-20 14:03:05 (25 C)");
    TEST_ASSERT_EQUAL_STRING("DS3231", rtclock_box_name(&rc));
}

static void test_rtclock_read_only_resync_sets_cmos(void)
{
    setup_preset();
    rtclock_set_read_only(&rc, true);
    set_cmos(2030u, 1u, 2u, 3u, 4u, 5u);
    TEST_ASSERT_EQUAL_INT(DS3231_OK, rtclock_resync(&rc, &m)); /* poll drops the snapshot, then the chip's time wins */
    TEST_ASSERT_EQUAL_UINT32(1u, rc.suppressed);
    TEST_ASSERT_EQUAL_UINT32(0u, sim.writes);
    cmos_time_t t;
    cmos_get_time(&m.cmos, &t);
    TEST_ASSERT_EQUAL_UINT(2026u, t.year);
    TEST_ASSERT_EQUAL_UINT(14u, t.hour);
}

static void test_rtclock_read_only_start_osf(void)
{
    setup(); /* new chip: OSF */
    rtclock_set_read_only(&rc, true);
    TEST_ASSERT_EQUAL_INT(DS3231_OSF, rtclock_start(&rc, &m));
    assert_describe("DS3231 time invalid (OSF)");
    TEST_ASSERT_EQUAL_STRING("DS3231 invalid", rtclock_box_name(&rc));
    set_cmos(2026u, 12u, 21u, 10u, 0u, 0u);
    TEST_ASSERT_FALSE(rtclock_poll(&rc));
    TEST_ASSERT_EQUAL_UINT32(0u, sim.writes);
    TEST_ASSERT_EQUAL_HEX8(0x88u, sim.reg[DS3231_REG_STATUS]); /* OSF stays */
}

static void test_rtclock_read_only_default_off(void)
{
    setup_preset();
    TEST_ASSERT_FALSE(rc.read_only);
    TEST_ASSERT_EQUAL_UINT32(0u, rc.suppressed);
    rtclock_set_read_only(&rc, true);
    rtclock_set_read_only(&rc, false); /* RP2ATU_TEST_RTC_WRITE */
    set_cmos(2030u, 1u, 2u, 3u, 4u, 5u);
    TEST_ASSERT_TRUE(rtclock_poll(&rc));
    TEST_ASSERT_EQUAL_UINT32(1u, sim.writes);
    TEST_ASSERT_EQUAL_UINT32(0u, rc.suppressed);
}

/* U6a task 2: the POST window hook body - the day tick count 40:6Ch follows the chip's time (bios_ticks_from_rtc), a
 * pending set is written first, no chip = no bus access, a closing window does nothing */
static bios_t bios;

static uint32_t ticks_of(void)
{
    return (uint32_t)machine_peek16(&m, BIOS_BDA + BDA_TICKS) | (uint32_t)machine_peek16(&m, BIOS_BDA + BDA_TICKS + 2u) << 16;
}

static void test_rtclock_post_window_ticks(void)
{
    setup_preset(); /* 14:03:05 = 50585 s -> 50585 * 1573040 / 86400 = 920 972 ticks (truncated) */
    bios_init(&bios, &m);
    cmos_time_t drift = {2026u, 11u, 20u, 8u, 0u, 0u};
    machine_set_rtc(&m, &drift); /* the CMOS drifted away from the chip */
    bios_ticks_from_rtc(&bios);
    const uint32_t old = ticks_of();
    uint32_t reads = sim.reads;
    rtclock_post_window(&rc, &m, &bios, false); /* closing: nothing */
    TEST_ASSERT_EQUAL_UINT32(reads, sim.reads);
    TEST_ASSERT_EQUAL_UINT32(old, ticks_of());
    rtclock_post_window(&rc, &m, &bios, true);
    assert_cmos(2026u, 11u, 20u, 14u, 3u, 5u);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)((uint64_t)50585u * 1573040u / 86400u), ticks_of());
    TEST_ASSERT_TRUE(ticks_of() != old);
}

static void test_rtclock_post_window_pending_first(void)
{
    setup_preset();
    bios_init(&bios, &m);
    set_cmos(2026u, 11u, 21u, 9u, 30u, 0u); /* DOS set the clock; the POST that follows must not lose it */
    rtclock_post_window(&rc, &m, &bios, true);
    TEST_ASSERT_EQUAL_UINT32(1u, sim.writes);       /* written before the read */
    assert_cmos(2026u, 11u, 21u, 9u, 30u, 0u);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)((uint64_t)34200u * 1573040u / 86400u), ticks_of());
    /* a set that cannot be written stays pending: the ticks are not touched */
    setup_preset();
    bios_init(&bios, &m);
    set_cmos(2026u, 11u, 21u, 9u, 30u, 0u);
    sim.present = false;
    rtclock_post_window(&rc, &m, &bios, true);
    TEST_ASSERT_TRUE(rtclock_pending(&rc));
    TEST_ASSERT_EQUAL_UINT32(0u, ticks_of());
}

static void test_rtclock_post_window_no_chip(void)
{
    setup();
    sim.present = false;
    TEST_ASSERT_EQUAL_INT(DS3231_NO_DEVICE, rtclock_start(&rc, &m));
    bios_init(&bios, &m);
    uint32_t reads = sim.reads, writes = sim.writes;
    rtclock_post_window(&rc, &m, &bios, true);
    TEST_ASSERT_EQUAL_UINT32(reads, sim.reads);
    TEST_ASSERT_EQUAL_UINT32(writes, sim.writes);
    assert_cmos(1990u, 1u, 1u, 0u, 0u, 0u);
    TEST_ASSERT_EQUAL_UINT8(BIOS_RTC_NONE, rtclock_bios_state(&rc));
    TEST_ASSERT_EQUAL_UINT8(BIOS_RTC_NONE, rtclock_bios_state(NULL));
    rtclock_post_window(NULL, &m, &bios, true); /* no rtclock at all */
}

static void test_rtclock_bios_state(void)
{
    setup_preset();
    TEST_ASSERT_EQUAL_UINT8(BIOS_RTC_OK, rtclock_bios_state(&rc));
    setup(); /* a new chip: OSF */
    (void)rtclock_start(&rc, &m);
    TEST_ASSERT_EQUAL_UINT8(BIOS_RTC_INVALID, rtclock_bios_state(&rc));
    setup_preset();
    sim.present = false; /* the chip vanishes: the next read fails */
    (void)rtclock_read(&rc);
    TEST_ASSERT_EQUAL_UINT8(BIOS_RTC_INVALID, rtclock_bios_state(&rc));
}

/* Documented, not changed: a negative temperature is shown with integer division towards
 * zero, quarter degrees -5 (-1.25 C) -> "-1 C", -1 (-0.25 C) -> "0 C" */
static void test_rtclock_describe_negative_temperature(void)
{
    setup_preset();
    rtclock_start(&rc, &m);
    rc.temp_q = -5;
    assert_describe("DS3231 2026-11-20 14:03:05 (-1 C)");
    rc.temp_q = -1;
    assert_describe("DS3231 2026-11-20 14:03:05 (0 C)");
    rc.temp_ok = false;
    assert_describe("DS3231 2026-11-20 14:03:05");
}

void run_rtclock_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_rtclock_start_valid);
    RUN_TEST(test_rtclock_start_osf);
    RUN_TEST(test_rtclock_start_invalid);
    RUN_TEST(test_rtclock_start_absent);
    RUN_TEST(test_rtclock_no_bus);
    RUN_TEST(test_rtclock_direct_write);
    RUN_TEST(test_rtclock_set_cycle);
    RUN_TEST(test_rtclock_other_writes_no_notice);
    RUN_TEST(test_rtclock_latest_snapshot);
    RUN_TEST(test_rtclock_rejects_out_of_range);
    RUN_TEST(test_rtclock_write_error);
    RUN_TEST(test_rtclock_write_retry);
    RUN_TEST(test_rtclock_write_retry_gives_up);
    RUN_TEST(test_rtclock_write_updates_state);
    RUN_TEST(test_rtclock_set_cycle_without_clock_write);
    RUN_TEST(test_rtclock_read_error);
    RUN_TEST(test_machine_clock_hook_kept_and_removed);
    RUN_TEST(test_rtclock_close_set_not_written);
    RUN_TEST(test_rtclock_two_seconds_written);
    RUN_TEST(test_rtclock_close_set_across_midnight);
    RUN_TEST(test_rtclock_close_set_leap_years);
    RUN_TEST(test_rtclock_close_set_written_with_osf);
    RUN_TEST(test_rtclock_resync_after_drift);
    RUN_TEST(test_rtclock_resync_pending_set);
    RUN_TEST(test_rtclock_resync_invalid_or_absent);
    RUN_TEST(test_rtclock_close_set_written_with_eosc);
    RUN_TEST(test_rtclock_close_set_read_fails);
    RUN_TEST(test_rtclock_read_only_suppresses);
    RUN_TEST(test_rtclock_read_only_resync_sets_cmos);
    RUN_TEST(test_rtclock_read_only_start_osf);
    RUN_TEST(test_rtclock_read_only_default_off);
    RUN_TEST(test_rtclock_describe_negative_temperature);
    RUN_TEST(test_rtclock_post_window_ticks);
    RUN_TEST(test_rtclock_post_window_pending_first);
    RUN_TEST(test_rtclock_post_window_no_chip);
    RUN_TEST(test_rtclock_bios_state);
}
