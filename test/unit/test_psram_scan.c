#include <stdio.h>
#include <string.h>

#include "rp2atu/psram/psram_cmd.h"
#include "rp2atu/psram/psram_scan.h"
#include "test_suites.h"
#include "unity.h"

static void test_scan_good(void)
{
    ru_psram_scan_t s;
    uint8_t buf[64];
    ru_psram_scan_init(&s, 7u);
    for (uint32_t a = 0; a < 4096u; a += sizeof buf) {
        ru_psram_scan_fill(&s, buf, a, sizeof buf);
        TEST_ASSERT_EQUAL_UINT8(ru_psram_pattern(a + 5u, 7u), buf[5]);
        ru_psram_scan_check(&s, a, buf, sizeof buf);
    }
    TEST_ASSERT_EQUAL_UINT32(4096u, s.bytes);
    TEST_ASSERT_EQUAL_UINT32(0u, s.errors);
    TEST_ASSERT_EQUAL_INT(-1, ru_psram_scan_sio_line(&s));
    char d[128];
    ru_psram_scan_describe(&s, d, sizeof d);
    TEST_ASSERT_EQUAL_STRING("0 errors in 4096 bytes", d);
}

/* SIO2 dead high: bits 2 and 6 always set */
static void test_scan_sio_line(void)
{
    ru_psram_scan_t s;
    uint8_t buf[32];
    ru_psram_scan_init(&s, 1u);
    uint32_t want_err = 0;
    uint32_t a1 = 0;
    for (uint32_t a = 0; a < 1024u; a += sizeof buf) {
        ru_psram_scan_fill(&s, buf, a, sizeof buf);
        for (unsigned i = 0; i < sizeof buf; i++) {
            uint8_t g = (uint8_t)(buf[i] | 0x44u);
            if (g != buf[i]) {
                want_err++;
                a1 += (a + i) & 1u;
            }
            buf[i] = g;
        }
        ru_psram_scan_check(&s, a, buf, sizeof buf);
    }
    TEST_ASSERT_EQUAL_UINT32(want_err, s.errors);
    TEST_ASSERT_TRUE(s.errors > 0u);
    TEST_ASSERT_EQUAL_UINT32(0u, s.bit_err[0] + s.bit_err[1] + s.bit_err[3] + s.bit_err[4] + s.bit_err[5] + s.bit_err[7]);
    TEST_ASSERT_TRUE(s.bit_err[2] > 0u && s.bit_err[6] > 0u);
    TEST_ASSERT_EQUAL_UINT32(a1, s.addr_one[0]);
    TEST_ASSERT_EQUAL_INT(2, ru_psram_scan_sio_line(&s));
    TEST_ASSERT_EQUAL_UINT(RU_PSRAM_SCAN_KEEP, s.kept);
    char d[160];
    ru_psram_scan_describe(&s, d, sizeof d);
    TEST_ASSERT_NOT_NULL(strstr(d, "errors in 1024 bytes, first at "));
    TEST_ASSERT_NOT_NULL(strstr(d, ", all on SIO2"));
}

static void test_scan_address_bits_and_first(void)
{
    ru_psram_scan_t s;
    uint8_t b;
    ru_psram_scan_init(&s, 3u);
    /* one wrong byte at 400005h, data bits 0 and 5 (SIO0 + SIO1: no single line) */
    ru_psram_scan_fill(&s, &b, 0x400005u, 1u);
    uint8_t want = b;
    b ^= 0x21u;
    ru_psram_scan_check(&s, 0x400005u, &b, 1u);
    TEST_ASSERT_EQUAL_UINT32(1u, s.errors);
    TEST_ASSERT_EQUAL_UINT32(1u, s.addr_one[22]);
    TEST_ASSERT_EQUAL_UINT32(1u, s.addr_one[0]);
    TEST_ASSERT_EQUAL_UINT32(1u, s.addr_one[2]);
    TEST_ASSERT_EQUAL_UINT32(0u, s.addr_one[1]);
    TEST_ASSERT_EQUAL_UINT32(1u, s.bit_err[0]);
    TEST_ASSERT_EQUAL_UINT32(1u, s.bit_err[5]);
    TEST_ASSERT_EQUAL_INT(-1, ru_psram_scan_sio_line(&s));
    TEST_ASSERT_EQUAL_UINT(1u, s.kept);
    TEST_ASSERT_EQUAL_UINT32(0x400005u, s.first[0].addr);
    TEST_ASSERT_EQUAL_UINT8(want, s.first[0].want);
    TEST_ASSERT_EQUAL_UINT8(b, s.first[0].got);
    char d[160], e[160];
    ru_psram_scan_describe(&s, d, sizeof d);
    snprintf(e, sizeof e, "1 errors in 1 bytes, first at 400005h (want %02Xh, got %02Xh)", want, b);
    TEST_ASSERT_EQUAL_STRING(e, d);
    ru_psram_scan_describe(&s, d, 8u);
    TEST_ASSERT_EQUAL_UINT(7u, strlen(d));
}

static void test_spi_burst(void)
{
    /* 7 us budget: bits = sck * 7e-6, bytes = bits / 8 */
    TEST_ASSERT_EQUAL_UINT32(4u, ru_psram_spi_burst(10000000u, 4u)); /* 8 bytes - 4 */
    TEST_ASSERT_EQUAL_UINT32(2u, ru_psram_spi_burst(10000000u, 5u)); /* 3 -> 2 */
    TEST_ASSERT_EQUAL_UINT32(8u, ru_psram_spi_burst(20000000u, 4u)); /* 17 - 4 = 13 -> 8 */
    TEST_ASSERT_EQUAL_UINT32(64u, ru_psram_spi_burst(100000000u, 5u));
    TEST_ASSERT_EQUAL_UINT32(0u, ru_psram_spi_burst(1000000u, 4u));
    TEST_ASSERT_EQUAL_UINT32(0u, ru_psram_spi_burst(4000000u, 4u)); /* 28 bits = 3 bytes < header */
    TEST_ASSERT_EQUAL_UINT32(1u, ru_psram_spi_burst(6000000u, 4u)); /* 42 bits = 5 bytes */
}

void run_psram_scan_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_scan_good);
    RUN_TEST(test_scan_sio_line);
    RUN_TEST(test_scan_address_bits_and_first);
    RUN_TEST(test_spi_burst);
}
