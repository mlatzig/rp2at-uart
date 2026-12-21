/* test/unit/test_wdog.c - U5 task 6: the watchdog decision and the breadcrumb record (wdog.h). */
#include <string.h>

#include "rp2atu/wdog.h"
#include "test_suites.h"
#include "unity.h"

/* core 1 beating: feed; beat stuck: feed until the limit, then never again until it beats */
static void test_feed_rule(void)
{
    ru_wd_t w;
    ru_wd_init(&w, 3000000u, 7u, 1000u);
    TEST_ASSERT_TRUE(ru_wd_check(&w, 7u, 1000u));
    TEST_ASSERT_TRUE(ru_wd_check(&w, 8u, 500000u));
    TEST_ASSERT_TRUE(ru_wd_check(&w, 8u, 500000u + 2999999u));
    TEST_ASSERT_FALSE(ru_wd_check(&w, 8u, 500000u + 3000000u));
    TEST_ASSERT_FALSE(ru_wd_check(&w, 8u, 500000u + 9000000u));
    TEST_ASSERT_TRUE(ru_wd_check(&w, 9u, 500000u + 9000001u)); /* core 1 came back */
}

/* a lock-out answered by core 1 counts as progress (no beat during a row of flash erases) */
static void test_alive(void)
{
    ru_wd_t w;
    ru_wd_init(&w, 3000000u, 5u, 0u);
    ru_wd_alive(&w, 2900000u);
    TEST_ASSERT_TRUE(ru_wd_check(&w, 5u, 5800000u));
    TEST_ASSERT_FALSE(ru_wd_check(&w, 5u, 5900000u));
}

/* the 32-bit microsecond clock wraps (71 min) */
static void test_feed_wrap(void)
{
    ru_wd_t w;
    ru_wd_init(&w, 3000000u, 1u, 0xFFFF0000u);
    TEST_ASSERT_TRUE(ru_wd_check(&w, 1u, 0xFFFF0000u + 2000000u)); /* wrapped, 2 s */
    TEST_ASSERT_FALSE(ru_wd_check(&w, 1u, 0xFFFF0000u + 3000000u));
}

static void test_crumbs_valid(void)
{
    ru_crumbs_t c;
    memset(&c, 0xA5, sizeof c); /* RAM after power-on: garbage */
    TEST_ASSERT_FALSE(ru_crumbs_valid(&c));
    ru_crumbs_init(&c);
    TEST_ASSERT_TRUE(ru_crumbs_valid(&c));
    TEST_ASSERT_EQUAL_UINT8(0u, c.c0_at);
    c.c1_at = RU_C1_N; /* out of range = not trusted */
    TEST_ASSERT_FALSE(ru_crumbs_valid(&c));
    c.c1_at = RU_C1_IDLE;
    c.magic2 = 0u;
    TEST_ASSERT_FALSE(ru_crumbs_valid(&c));
}

static void test_crumbs_format(void)
{
    ru_crumbs_t c;
    ru_crumbs_init(&c);
    c.c0_at = RU_C0_CON_FULL;
    c.c1_at = RU_C1_TUD;
    c.usbx_state = 2u; /* reenum */
    c.usb_flags = RU_CRUMB_USB_OFFLINE;
    c.usb_irqs = 123456u;
    c.c0_loops = 42u;
    c.c1_beat = 9u;
    c.t_us = 61234567u;
    char b[200];
    size_t n = ru_crumbs_format(&c, b, sizeof b, NULL);
    TEST_ASSERT_EQUAL_STRING("last core 0: console ring full, core 1: tud_task, USB: export reenum, offline "
                             "(re-enumeration), usb irqs 123456, core-0 loops 42, core-1 beats 9, at 61234 ms",
                             b);
    TEST_ASSERT_EQUAL_size_t(strlen(b), n);
    char s[16];
    n = ru_crumbs_format(&c, s, sizeof s, NULL); /* truncated, terminated */
    TEST_ASSERT_EQUAL_size_t(15u, n);
    TEST_ASSERT_EQUAL_UINT8('\0', (uint8_t)s[15]);
    for (uint8_t i = 0; i < RU_C0_N; i++)
        TEST_ASSERT_NOT_EQUAL(0, strcmp("?", ru_crumb_c0_name(i)));
    for (uint8_t i = 0; i < RU_C1_N; i++)
        TEST_ASSERT_NOT_EQUAL(0, strcmp("?", ru_crumb_c1_name(i)));
}

static const char *fake_text(uint32_t addr)
{
    return addr == 0x10001234u ? "Can't continue xfer on inactive ep %02X\n" : NULL;
}

/* a panic / HardFault is named in the record */
static void test_crumbs_crash(void)
{
    ru_crumbs_t c;
    ru_crumbs_init(&c);
    c.c1_at = RU_C1_TUD;
    c.crash_kind = RU_CRASH_PANIC;
    c.crash_core = 1u;
    c.crash_a = 0x10001234u;
    c.crash_b = 0x84u;
    TEST_ASSERT_TRUE(ru_crumbs_valid(&c));
    char b[300];
    (void)ru_crumbs_format(&c, b, sizeof b, fake_text);
    TEST_ASSERT_EQUAL_STRING("panic on core 1: \"Can't continue xfer on inactive ep %02X.\" (fmt 0x10001234) arg "
                             "0x00000084; last core 0: -, core 1: tud_task, USB: export off, usb irqs 0, core-0 loops "
                             "0, core-1 beats 0, at 0 ms",
                             b);
    (void)ru_crumbs_format(&c, b, sizeof b, NULL); /* no text: the address only */
    TEST_ASSERT_EQUAL_STRING("panic on core 1: (fmt 0x10001234) arg 0x00000084; last core 0: -, core 1: tud_task, "
                             "USB: export off, usb irqs 0, core-0 loops 0, core-1 beats 0, at 0 ms",
                             b);
    c.crash_kind = RU_CRASH_HARDFAULT;
    c.crash_core = 0u;
    c.crash_a = 0x20001000u;
    c.crash_b = 0x10002001u;
    c.crash_ipsr = 31u;
    (void)ru_crumbs_format(&c, b, sizeof b, fake_text);
    TEST_ASSERT_EQUAL_STRING("hardfault on core 0: pc 0x20001000 lr 0x10002001 (exception 31); last core 0: -, core 1: "
                             "tud_task, USB: export off, usb irqs 0, core-0 loops 0, core-1 beats 0, at 0 ms",
                             b);
    c.crash_kind = RU_CRASH_N; /* garbage: not trusted */
    TEST_ASSERT_FALSE(ru_crumbs_valid(&c));
    c.crash_kind = RU_CRASH_PANIC;
    c.crash_core = 2u;
    TEST_ASSERT_FALSE(ru_crumbs_valid(&c));
}

void run_wdog_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_feed_rule);
    RUN_TEST(test_feed_wrap);
    RUN_TEST(test_alive);
    RUN_TEST(test_crumbs_valid);
    RUN_TEST(test_crumbs_format);
    RUN_TEST(test_crumbs_crash);
}
