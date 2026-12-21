/* test/unit/test_cmos.c - MC146818 CMOS/RTC (cmos.h).
 * Device time in nominal cycles, 1 s = 105000000/22 cycles. */
#include <string.h>

#include "rp2atu/cmos.h"
#include "test_suites.h"
#include "unity.h"

#define P70 0u
#define P71 1u
#define SEC_EXACT(k) ((uint64_t)(k) * 105000000u / 22u)   /* device time of the k-th update */

static cmos_t c;
static uint64_t now;

static uint8_t rd(uint8_t r)
{
    cmos_write(&c, P70, r, now);
    return cmos_read(&c, P71, now);
}

static void wr(uint8_t r, uint8_t v)
{
    cmos_write(&c, P70, r, now);
    cmos_write(&c, P71, v, now);
}

static void at(uint64_t t)
{
    now = t;
    cmos_advance(&c, now);
}

static void init_time(uint16_t y, uint8_t mo, uint8_t d, uint8_t h, uint8_t mi, uint8_t s)
{
    cmos_time_t t = {y, mo, d, h, mi, s};
    now = 0u;
    cmos_init(&c, &t, 640u, 3072u, 0x40u);
}

static void assert_time(uint16_t y, uint8_t mo, uint8_t d, uint8_t h, uint8_t mi, uint8_t s)
{
    cmos_time_t t;
    cmos_get_time(&c, &t);
    TEST_ASSERT_EQUAL_UINT16(y, t.year);
    TEST_ASSERT_EQUAL_UINT8(mo, t.month);
    TEST_ASSERT_EQUAL_UINT8(d, t.day);
    TEST_ASSERT_EQUAL_UINT8(h, t.hour);
    TEST_ASSERT_EQUAL_UINT8(mi, t.min);
    TEST_ASSERT_EQUAL_UINT8(s, t.sec);
}

static void test_init_contents(void)
{
    cmos_time_t t = {1990, 1, 1, 0, 0, 0};
    cmos_init(&c, &t, 640u, 3072u, 0x40u);
    now = 0u;
    TEST_ASSERT_EQUAL_HEX8(0x26u, rd(0x0Au));
    TEST_ASSERT_EQUAL_HEX8(0x02u, rd(0x0Bu));
    TEST_ASSERT_EQUAL_HEX8(0x80u, rd(0x0Du));
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x0Eu));
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x0Fu));
    TEST_ASSERT_EQUAL_HEX8(0x40u, rd(0x10u));
    TEST_ASSERT_EQUAL_HEX8(0x21u, rd(0x14u));   /* CGA 80x25 colour (video bits 10), one floppy drive */
    TEST_ASSERT_EQUAL_HEX8(0x80u, rd(0x15u));   /* 640 = 0280h */
    TEST_ASSERT_EQUAL_HEX8(0x02u, rd(0x16u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x17u));   /* 3072 = 0C00h */
    TEST_ASSERT_EQUAL_HEX8(0x0Cu, rd(0x18u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x30u));
    TEST_ASSERT_EQUAL_HEX8(0x0Cu, rd(0x31u));
    TEST_ASSERT_EQUAL_HEX8(0x19u, rd(0x32u));   /* century, BCD */
    /* clock: 1990-01-01 (a Monday) 00:00:00, BCD */
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x00u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x02u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x04u));
    TEST_ASSERT_EQUAL_HEX8(0x02u, rd(0x06u));
    TEST_ASSERT_EQUAL_HEX8(0x01u, rd(0x07u));
    TEST_ASSERT_EQUAL_HEX8(0x01u, rd(0x08u));
    TEST_ASSERT_EQUAL_HEX8(0x90u, rd(0x09u));
    /* checksum over 10h-2Dh */
    unsigned sum = 0u;
    for (uint8_t r = 0x10u; r <= 0x2Du; r++)
        sum += rd(r);
    TEST_ASSERT_EQUAL_HEX8((uint8_t)(sum >> 8), rd(0x2Eu));
    TEST_ASSERT_EQUAL_HEX8((uint8_t)sum, rd(0x2Fu));
    TEST_ASSERT_EQUAL_UINT16(0x40u + 0x21u + 0x80u + 0x02u + 0x00u + 0x0Cu, sum);
    TEST_ASSERT_FALSE(c.irq8);
}

static void test_equipment_and_ports(void)
{
    cmos_time_t t = {2026, 10, 27, 12, 34, 56};
    cmos_init(&c, &t, 640u, 15360u, 0x44u);
    now = 0u;
    TEST_ASSERT_EQUAL_HEX8(0x61u, rd(0x14u));   /* two floppy drives */
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x17u));   /* 15360 = 3C00h */
    TEST_ASSERT_EQUAL_HEX8(0x3Cu, rd(0x18u));
    TEST_ASSERT_EQUAL_HEX8(0x20u, rd(0x32u));
    TEST_ASSERT_EQUAL_HEX8(0x26u, rd(0x09u));
    TEST_ASSERT_EQUAL_HEX8(0x56u, rd(0x00u));
    TEST_ASSERT_EQUAL_HEX8(0x03u, rd(0x06u));   /* 2026-10-27 is a Tuesday */
    cmos_init(&c, &t, 640u, 0u, 0x00u);
    TEST_ASSERT_EQUAL_HEX8(0x20u, rd(0x14u));   /* no floppy (CGA 80x25: video bits 10) */
    /* 70h reads FFh; the index keeps the NMI bit; registers are selected by bits 0-5 */
    cmos_write(&c, P70, 0x8Fu, now);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, cmos_read(&c, P70, now));
    TEST_ASSERT_EQUAL_HEX8(0x8Fu, c.index);
    cmos_write(&c, P71, 0x05u, now);
    TEST_ASSERT_EQUAL_HEX8(0x05u, c.reg[0x0Fu]);
    TEST_ASSERT_EQUAL_HEX8(0x05u, cmos_read(&c, P71, now));
    wr(0x3Fu, 0xA5u);
    TEST_ASSERT_EQUAL_HEX8(0xA5u, rd(0x3Fu));
    /* C and D are read-only */
    wr(0x0Du, 0x00u);
    TEST_ASSERT_EQUAL_HEX8(0x80u, rd(0x0Du));
    wr(0x0Cu, 0xF0u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x0Cu));
    /* UIP in A is read-only */
    wr(0x0Au, 0xA6u);
    TEST_ASSERT_EQUAL_HEX8(0x26u, c.reg[0x0Au]);
}

/* One second of device time = one update, exact over 105/22 (no drift over an hour). */
static void test_clock_runs(void)
{
    init_time(1990, 1, 1, 0, 0, 0);
    TEST_ASSERT_EQUAL_UINT64(CMOS_SECOND_CYCLES, c.next_second);
    at(CMOS_SECOND_CYCLES - 1u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x00u));
    at(CMOS_SECOND_CYCLES);
    TEST_ASSERT_EQUAL_HEX8(0x01u, rd(0x00u));
    at(SEC_EXACT(11) - 1u);
    TEST_ASSERT_EQUAL_HEX8(0x10u, rd(0x00u));
    at(SEC_EXACT(11));   /* 52500000 exactly */
    TEST_ASSERT_EQUAL_HEX8(0x11u, rd(0x00u));
    at(SEC_EXACT(3600) - 1u);
    assert_time(1990, 1, 1, 0, 59, 59);
    at(SEC_EXACT(3600));
    assert_time(1990, 1, 1, 1, 0, 0);
    TEST_ASSERT_EQUAL_UINT64(SEC_EXACT(3601), c.next_second);
}

static void test_carry_day_month_year(void)
{
    init_time(1990, 12, 31, 23, 59, 59);
    TEST_ASSERT_EQUAL_HEX8(0x02u, rd(0x06u));   /* Monday */
    at(SEC_EXACT(1));
    assert_time(1991, 1, 1, 0, 0, 0);
    TEST_ASSERT_EQUAL_HEX8(0x91u, rd(0x09u));
    TEST_ASSERT_EQUAL_HEX8(0x03u, rd(0x06u));   /* Tuesday */
    /* month end of a 30-day month */
    init_time(1991, 4, 30, 23, 59, 59);
    at(SEC_EXACT(1));
    assert_time(1991, 5, 1, 0, 0, 0);
    /* February in a leap year, and not */
    init_time(1992, 2, 28, 23, 59, 59);
    at(SEC_EXACT(1));
    assert_time(1992, 2, 29, 0, 0, 0);
    at(SEC_EXACT(86401));
    assert_time(1992, 3, 1, 0, 0, 0);
    init_time(1991, 2, 28, 23, 59, 59);
    at(SEC_EXACT(1));
    assert_time(1991, 3, 1, 0, 0, 0);
    /* Saturday -> Sunday wraps the day of week 7 -> 1 */
    init_time(1990, 1, 6, 23, 59, 59);
    TEST_ASSERT_EQUAL_HEX8(0x07u, rd(0x06u));
    at(SEC_EXACT(1));
    TEST_ASSERT_EQUAL_HEX8(0x01u, rd(0x06u));
    /* year 99 -> 00; the century register is not touched (the chip's behaviour) */
    init_time(1999, 12, 31, 23, 59, 59);
    at(SEC_EXACT(1));
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x09u));
    TEST_ASSERT_EQUAL_HEX8(0x19u, rd(0x32u));
}

/* Binary mode (B bit 2) and 12 h mode (B bit 1 = 0): the clock counts in the format the registers hold. */
static void test_binary_and_12h(void)
{
    init_time(1990, 1, 1, 0, 0, 0);
    wr(0x0Bu, 0x86u);   /* SET, binary, 24 h */
    wr(0x00u, 59u);
    wr(0x02u, 59u);
    wr(0x04u, 23u);
    wr(0x07u, 31u);
    wr(0x08u, 12u);
    wr(0x09u, 99u);
    wr(0x0Bu, 0x06u);
    at(SEC_EXACT(1));
    TEST_ASSERT_EQUAL_HEX8(0u, rd(0x00u));
    TEST_ASSERT_EQUAL_HEX8(0u, rd(0x02u));
    TEST_ASSERT_EQUAL_HEX8(0u, rd(0x04u));
    TEST_ASSERT_EQUAL_HEX8(1u, rd(0x07u));
    TEST_ASSERT_EQUAL_HEX8(1u, rd(0x08u));
    TEST_ASSERT_EQUAL_HEX8(0u, rd(0x09u));
    wr(0x00u, 9u);
    at(SEC_EXACT(2));
    TEST_ASSERT_EQUAL_HEX8(10u, rd(0x00u));   /* binary 0Ah, not BCD 10h */

    /* 12 h, BCD: 11:59:59 AM -> 12:00:00 PM -> ... 12:59:59 PM -> 01:00:00 PM; 11:59:59 PM -> 12:00:00 AM */
    init_time(1990, 1, 1, 0, 0, 0);
    wr(0x0Bu, 0x80u);   /* SET, BCD, 12 h */
    wr(0x00u, 0x59u);
    wr(0x02u, 0x59u);
    wr(0x04u, 0x11u);
    wr(0x0Bu, 0x00u);
    at(SEC_EXACT(1));
    TEST_ASSERT_EQUAL_HEX8(0x92u, rd(0x04u));   /* 12 PM */
    assert_time(1990, 1, 1, 12, 0, 0);
    wr(0x02u, 0x59u);
    wr(0x00u, 0x59u);
    at(SEC_EXACT(2));
    TEST_ASSERT_EQUAL_HEX8(0x81u, rd(0x04u));   /* 1 PM */
    wr(0x04u, 0x91u);   /* 11 PM */
    wr(0x02u, 0x59u);
    wr(0x00u, 0x59u);
    at(SEC_EXACT(3));
    TEST_ASSERT_EQUAL_HEX8(0x12u, rd(0x04u));   /* 12 AM */
    assert_time(1990, 1, 2, 0, 0, 0);
}

static void test_set_time(void)
{
    init_time(1990, 1, 1, 0, 0, 0);
    at(SEC_EXACT(5) + 100u);
    cmos_time_t t = {2024, 2, 29, 13, 45, 30};
    cmos_set_time(&c, &t);
    assert_time(2024, 2, 29, 13, 45, 30);
    TEST_ASSERT_EQUAL_HEX8(0x13u, rd(0x04u));
    TEST_ASSERT_EQUAL_HEX8(0x24u, rd(0x09u));
    TEST_ASSERT_EQUAL_HEX8(0x20u, rd(0x32u));
    TEST_ASSERT_EQUAL_HEX8(0x05u, rd(0x06u));   /* Thursday */
    TEST_ASSERT_EQUAL_UINT64(SEC_EXACT(6), c.next_second);   /* phase kept */
    at(SEC_EXACT(6));
    assert_time(2024, 2, 29, 13, 45, 31);
    /* the format follows register B */
    wr(0x0Bu, 0x04u);   /* binary, 12 h */
    cmos_set_time(&c, &t);
    TEST_ASSERT_EQUAL_HEX8(0x81u, rd(0x04u));   /* 1 PM, binary */
    TEST_ASSERT_EQUAL_HEX8(45u, rd(0x02u));
    TEST_ASSERT_EQUAL_HEX8(0x20u, rd(0x32u));   /* century always BCD */
    assert_time(2024, 2, 29, 13, 45, 30);
}

/* SET halts the clock (and clears UIE); the divider keeps its phase. */
static void test_set_halts_clock(void)
{
    init_time(1990, 1, 1, 0, 0, 0);
    wr(0x0Bu, 0x12u);   /* UIE */
    wr(0x0Bu, 0x92u);   /* SET */
    TEST_ASSERT_EQUAL_HEX8(0x82u, rd(0x0Bu));   /* UIE cleared */
    at(SEC_EXACT(3));
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x00u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x0Cu) & CMOS_C_UF);   /* no update cycle while SET */
    wr(0x0Bu, 0x02u);
    at(SEC_EXACT(4) - 1u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x00u));
    at(SEC_EXACT(4));
    TEST_ASSERT_EQUAL_HEX8(0x01u, rd(0x00u));
}

/* Divider stopped (A bits 4-6 != 010b): nothing runs; restarting puts the first update 0.5 s later. */
static void test_divider(void)
{
    init_time(1990, 1, 1, 0, 0, 0);
    wr(0x0Au, 0x76u);   /* divider reset */
    TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, c.next_second);
    TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, c.next_periodic);
    at(SEC_EXACT(10));
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x00u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x0Au) & CMOS_A_UIP);
    wr(0x0Au, 0x26u);
    TEST_ASSERT_EQUAL_UINT64(SEC_EXACT(10) + 2386363u, c.next_second);
    at(SEC_EXACT(10) + 2386363u);
    TEST_ASSERT_EQUAL_HEX8(0x01u, rd(0x00u));
    TEST_ASSERT_EQUAL_UINT64(SEC_EXACT(10) + 2386363u + CMOS_SECOND_CYCLES, c.next_second);   /* 7/11 + 3/11 < 1 */
}

/* UIP = 1 in the 244 us before an update, 0 otherwise; never with SET. */
static void test_uip_window(void)
{
    init_time(1990, 1, 1, 0, 0, 0);
    at(CMOS_SECOND_CYCLES - CMOS_UIP_CYCLES - 1u);
    TEST_ASSERT_EQUAL_HEX8(0x26u, rd(0x0Au));
    at(CMOS_SECOND_CYCLES - CMOS_UIP_CYCLES);
    TEST_ASSERT_EQUAL_HEX8(0xA6u, rd(0x0Au));
    at(CMOS_SECOND_CYCLES - 1u);
    TEST_ASSERT_EQUAL_HEX8(0xA6u, rd(0x0Au));
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x00u));
    at(CMOS_SECOND_CYCLES);
    TEST_ASSERT_EQUAL_HEX8(0x26u, rd(0x0Au));
    TEST_ASSERT_EQUAL_HEX8(0x01u, rd(0x00u));
    wr(0x0Bu, 0x82u);
    at(SEC_EXACT(2) - 10u);
    TEST_ASSERT_EQUAL_HEX8(0x26u, rd(0x0Au));
    /* cmos_read advances itself: a read at a later time sees the update */
    wr(0x0Bu, 0x02u);
    now = SEC_EXACT(3);
    TEST_ASSERT_EQUAL_HEX8(0x03u, rd(0x00u));
}

/* Rate 6 = 1024 Hz: PF is set at the rate; with PIE also IRQF and irq8; reading C clears all. */
static void test_periodic_interrupt(void)
{
    init_time(1990, 1, 1, 0, 0, 0);
    uint64_t period1 = 105000000u / 22u / 1024u;   /* 4660 (4660.86) */
    TEST_ASSERT_EQUAL_UINT64(period1, c.next_periodic);
    TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, cmos_next_event(&c));   /* no interrupt enabled */
    at(period1);
    TEST_ASSERT_FALSE(c.irq8);
    TEST_ASSERT_EQUAL_HEX8(CMOS_C_PF, rd(0x0Cu));   /* PF without PIE, no IRQF */
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x0Cu));
    wr(0x0Bu, 0x42u);   /* PIE */
    uint64_t next = c.next_periodic;
    TEST_ASSERT_EQUAL_UINT64(2u * 105000000u / 22u / 1024u, next);   /* 9321 */
    TEST_ASSERT_EQUAL_UINT64(next, cmos_next_event(&c));
    at(next - 1u);
    TEST_ASSERT_FALSE(c.irq8);
    at(next);
    TEST_ASSERT_TRUE(c.irq8);
    TEST_ASSERT_EQUAL_HEX8(CMOS_C_IRQF | CMOS_C_PF, rd(0x0Cu));
    TEST_ASSERT_FALSE(c.irq8);
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd(0x0Cu));
    /* exact over a second: 1024 interrupts in 105000000/22 cycles */
    unsigned n = 0u;
    for (uint64_t k = 3u; k <= 1024u; k++) {
        uint64_t t = k * 105000000u / 22u / 1024u;
        TEST_ASSERT_EQUAL_UINT64(t, cmos_next_event(&c));
        at(t);
        TEST_ASSERT_TRUE(c.irq8);
        rd(0x0Cu);
        n++;
    }
    TEST_ASSERT_EQUAL_UINT(1022u, n);
    TEST_ASSERT_EQUAL_UINT64(1025u * 105000000ull / 22u / 1024u, c.next_periodic);
    /* PF already pending when PIE is switched on raises irq8 at once; PIE off drops it */
    wr(0x0Bu, 0x02u);
    at(c.next_periodic);
    TEST_ASSERT_FALSE(c.irq8);
    wr(0x0Bu, 0x42u);
    TEST_ASSERT_TRUE(c.irq8);
    wr(0x0Bu, 0x02u);
    TEST_ASSERT_FALSE(c.irq8);
    /* rate 0 stops it */
    wr(0x0Au, 0x20u);
    TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, c.next_periodic);
    /* rate 15 = 2 Hz, restarted at the write */
    uint64_t t0 = now;
    wr(0x0Au, 0x2Fu);
    TEST_ASSERT_EQUAL_UINT64(t0 + 105000000u / 22u / 2u, c.next_periodic);
    /* rates 1 and 2 are 256 Hz and 128 Hz */
    wr(0x0Au, 0x21u);
    TEST_ASSERT_EQUAL_UINT64(t0 + 105000000u / 22u / 256u, c.next_periodic);
    wr(0x0Au, 0x22u);
    TEST_ASSERT_EQUAL_UINT64(t0 + 105000000u / 22u / 128u, c.next_periodic);
}

/* Update-ended interrupt (UIE) and alarm (AIE, C0h = don't care). */
static void test_update_and_alarm_interrupt(void)
{
    init_time(1990, 1, 1, 0, 0, 0);
    wr(0x0Bu, 0x12u);   /* UIE */
    TEST_ASSERT_EQUAL_UINT64(CMOS_SECOND_CYCLES, cmos_next_event(&c));
    at(CMOS_SECOND_CYCLES);
    TEST_ASSERT_TRUE(c.irq8);
    TEST_ASSERT_EQUAL_HEX8(CMOS_C_IRQF | CMOS_C_UF, rd(0x0Cu) & 0xB0u);
    TEST_ASSERT_FALSE(c.irq8);
    /* alarm at 00:00:03 */
    wr(0x0Bu, 0x22u);
    wr(0x01u, 0x03u);
    wr(0x03u, 0x00u);
    wr(0x05u, 0x00u);
    at(SEC_EXACT(2));
    TEST_ASSERT_FALSE(c.irq8);
    TEST_ASSERT_EQUAL_HEX8(CMOS_C_UF, rd(0x0Cu) & 0xB0u);
    at(SEC_EXACT(3));
    TEST_ASSERT_TRUE(c.irq8);
    TEST_ASSERT_EQUAL_HEX8(CMOS_C_IRQF | CMOS_C_AF | CMOS_C_UF, rd(0x0Cu) & 0xB0u);
    /* don't care in all three: every second */
    wr(0x01u, 0xC0u);
    wr(0x03u, 0xFFu);
    wr(0x05u, 0xC5u);
    at(SEC_EXACT(4));
    TEST_ASSERT_TRUE(c.irq8);
    TEST_ASSERT_EQUAL_HEX8(CMOS_C_AF, rd(0x0Cu) & CMOS_C_AF);
}

/* Without PIE a long jump skips the periodic interrupts in one go - same phase as stepping one by one. */
static void test_periodic_skip_without_pie(void)
{
    init_time(1990, 1, 1, 0, 0, 0);
    wr(0x0Au, 0x23u);   /* rate 3 = 8192 Hz, restarted at 0 */
    uint64_t t = 3600u * 105000000ull / 22u + 12345u;   /* about an hour later */
    at(t);
    /* k-th interrupt at floor(k * 105000000 / (22 * 8192)) */
    uint64_t k = t * 22u * 8192u / 105000000u + 1u;
    while (k * 105000000u / (22u * 8192u) <= t)
        k++;
    TEST_ASSERT_EQUAL_UINT64(k * 105000000u / (22u * 8192u), c.next_periodic);
    TEST_ASSERT_EQUAL_HEX8(CMOS_C_PF, rd(0x0Cu) & CMOS_C_PF);
    TEST_ASSERT_FALSE(c.irq8);
    assert_time(1990, 1, 1, 1, 0, 0);
    /* PIE on afterwards: the next one is an event and raises irq8 on time */
    wr(0x0Bu, 0x42u);
    TEST_ASSERT_EQUAL_UINT64(k * 105000000u / (22u * 8192u), cmos_next_event(&c));
    at(cmos_next_event(&c));
    TEST_ASSERT_TRUE(c.irq8);
}

/* While SET no update happens, so UIE/AIE report no event. */
static void test_no_update_event_while_set(void)
{
    init_time(1990, 1, 1, 0, 0, 0);
    wr(0x0Bu, 0x22u);   /* AIE */
    TEST_ASSERT_EQUAL_UINT64(CMOS_SECOND_CYCLES, cmos_next_event(&c));
    wr(0x0Bu, 0xA2u);   /* SET + AIE */
    TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, cmos_next_event(&c));
    wr(0x0Bu, 0xE2u);   /* SET + PIE + AIE: only the periodic one */
    TEST_ASSERT_EQUAL_UINT64(c.next_periodic, cmos_next_event(&c));
}

void run_cmos_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_init_contents);
    RUN_TEST(test_equipment_and_ports);
    RUN_TEST(test_clock_runs);
    RUN_TEST(test_carry_day_month_year);
    RUN_TEST(test_binary_and_12h);
    RUN_TEST(test_set_time);
    RUN_TEST(test_set_halts_clock);
    RUN_TEST(test_divider);
    RUN_TEST(test_uip_window);
    RUN_TEST(test_periodic_interrupt);
    RUN_TEST(test_update_and_alarm_interrupt);
    RUN_TEST(test_periodic_skip_without_pie);
    RUN_TEST(test_no_update_event_while_set);
}
