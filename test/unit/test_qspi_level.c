/* test/unit/test_qspi_level.c - QSPI level selection at start-up (qspi_level.h) and the board info (board_info.h);
 * rp2at-uart U2 task 2. */
#include <string.h>

#include "rp2atu/board_info.h"
#include "rp2atu/qspi_level.h"
#include "test_suites.h"
#include "unity.h"

static void test_start_level(void)
{
    TEST_ASSERT_EQUAL_INT(RU_QSPI_NORMAL, ru_qspi_start_level(RU_QSPI_SPEED_AUTO));
    TEST_ASSERT_EQUAL_INT(RU_QSPI_NORMAL, ru_qspi_start_level(RU_QSPI_SPEED_NORMAL));
    TEST_ASSERT_EQUAL_INT(RU_QSPI_SAFE, ru_qspi_start_level(RU_QSPI_SPEED_SAFE));
}

static void check_step(ru_qspi_step_t st, ru_qspi_level_t level, bool fallback, bool retry, bool failed,
                       ru_led_alert_t alert)
{
    TEST_ASSERT_EQUAL_INT(level, st.level);
    TEST_ASSERT_EQUAL(fallback, st.fallback);
    TEST_ASSERT_EQUAL(retry, st.retry);
    TEST_ASSERT_EQUAL(failed, st.failed);
    TEST_ASSERT_EQUAL_INT(alert, ru_qspi_alert(&st));
}

static void test_auto(void)
{
    /* normal passes: run normal, no alert */
    check_step(ru_qspi_after_test(RU_QSPI_SPEED_AUTO, RU_QSPI_NORMAL, true), RU_QSPI_NORMAL, false, false, false,
               RU_LED_ALERT_NONE);
    /* normal fails: test safe next */
    check_step(ru_qspi_after_test(RU_QSPI_SPEED_AUTO, RU_QSPI_NORMAL, false), RU_QSPI_SAFE, false, true, false,
               RU_LED_ALERT_NONE);
    /* safe passes after that: fallback, alert 3 */
    check_step(ru_qspi_after_test(RU_QSPI_SPEED_AUTO, RU_QSPI_SAFE, true), RU_QSPI_SAFE, true, false, false,
               RU_LED_ALERT_QSPI);
    TEST_ASSERT_EQUAL_INT(3, RU_LED_ALERT_QSPI);
    /* safe fails too: fatal */
    ru_qspi_step_t st = ru_qspi_after_test(RU_QSPI_SPEED_AUTO, RU_QSPI_SAFE, false);
    TEST_ASSERT_TRUE(st.failed);
    TEST_ASSERT_FALSE(st.retry);
    TEST_ASSERT_EQUAL_INT(RU_LED_ALERT_NONE, ru_qspi_alert(&st));
}

static void test_fixed_levels(void)
{
    check_step(ru_qspi_after_test(RU_QSPI_SPEED_NORMAL, RU_QSPI_NORMAL, true), RU_QSPI_NORMAL, false, false, false,
               RU_LED_ALERT_NONE);
    ru_qspi_step_t st = ru_qspi_after_test(RU_QSPI_SPEED_NORMAL, RU_QSPI_NORMAL, false);
    TEST_ASSERT_TRUE(st.failed); /* no fallback */
    TEST_ASSERT_FALSE(st.retry);
    /* forced safe: no fallback flag, no alert */
    check_step(ru_qspi_after_test(RU_QSPI_SPEED_SAFE, RU_QSPI_SAFE, true), RU_QSPI_SAFE, false, false, false,
               RU_LED_ALERT_NONE);
    st = ru_qspi_after_test(RU_QSPI_SPEED_SAFE, RU_QSPI_SAFE, false);
    TEST_ASSERT_TRUE(st.failed);
    TEST_ASSERT_FALSE(st.retry);
}

/* the start loop as main_rp2atu.c runs it, with the self-test results at normal / safe given */
static ru_qspi_step_t run_start(ru_qspi_speed_t speed, bool normal_ok, bool safe_ok, unsigned *tests)
{
    ru_qspi_level_t lv = ru_qspi_start_level(speed);
    ru_qspi_step_t st;
    *tests = 0;
    for (;;) {
        (*tests)++;
        st = ru_qspi_after_test(speed, lv, lv == RU_QSPI_NORMAL ? normal_ok : safe_ok);
        if (!st.retry)
            return st;
        lv = st.level;
        TEST_ASSERT_TRUE(*tests < 3u);
    }
}

static void test_start_loop(void)
{
    unsigned n;
    ru_qspi_step_t st = run_start(RU_QSPI_SPEED_AUTO, true, false, &n);
    TEST_ASSERT_EQUAL_UINT(1u, n);
    TEST_ASSERT_EQUAL_INT(RU_QSPI_NORMAL, st.level);
    st = run_start(RU_QSPI_SPEED_AUTO, false, true, &n);
    TEST_ASSERT_EQUAL_UINT(2u, n);
    TEST_ASSERT_TRUE(st.fallback && !st.failed && st.level == RU_QSPI_SAFE);
    st = run_start(RU_QSPI_SPEED_AUTO, false, false, &n);
    TEST_ASSERT_EQUAL_UINT(2u, n);
    TEST_ASSERT_TRUE(st.failed);
    st = run_start(RU_QSPI_SPEED_SAFE, false, true, &n);
    TEST_ASSERT_EQUAL_UINT(1u, n);
    TEST_ASSERT_TRUE(!st.fallback && !st.failed && st.level == RU_QSPI_SAFE);
    st = run_start(RU_QSPI_SPEED_NORMAL, false, true, &n);
    TEST_ASSERT_EQUAL_UINT(1u, n);
    TEST_ASSERT_TRUE(st.failed);
}

static void test_names(void)
{
    ru_qspi_speed_t s = RU_QSPI_SPEED_NORMAL;
    TEST_ASSERT_TRUE(ru_qspi_speed_parse("auto", &s));
    TEST_ASSERT_EQUAL_INT(RU_QSPI_SPEED_AUTO, s);
    TEST_ASSERT_TRUE(ru_qspi_speed_parse("safe", &s));
    TEST_ASSERT_EQUAL_INT(RU_QSPI_SPEED_SAFE, s);
    TEST_ASSERT_TRUE(ru_qspi_speed_parse("normal", &s));
    TEST_ASSERT_EQUAL_INT(RU_QSPI_SPEED_NORMAL, s);
    TEST_ASSERT_FALSE(ru_qspi_speed_parse("fast", &s));
    TEST_ASSERT_FALSE(ru_qspi_speed_parse("", &s));
    TEST_ASSERT_EQUAL_INT(RU_QSPI_SPEED_NORMAL, s); /* unchanged */
    TEST_ASSERT_EQUAL_STRING("auto", ru_qspi_speed_name(RU_QSPI_SPEED_AUTO));
    TEST_ASSERT_EQUAL_STRING("Normal", ru_qspi_level_name(RU_QSPI_NORMAL, false));
    TEST_ASSERT_EQUAL_STRING("Safe", ru_qspi_level_name(RU_QSPI_SAFE, false));
    TEST_ASSERT_EQUAL_STRING("Safe (auto)", ru_qspi_level_name(RU_QSPI_SAFE, true));
}

static void test_board_info_nor(void)
{
    ru_board_info_t bi;
    memset(&bi, 0x5A, sizeof bi);
    ru_board_info_clear(&bi);
    TEST_ASSERT_FALSE(bi.nor_present);
    TEST_ASSERT_FALSE(bi.qspi_fallback);
    TEST_ASSERT_EQUAL_INT(RU_QSPI_NORMAL, bi.qspi_level);
    TEST_ASSERT_EQUAL_UINT32(0u, bi.sys_khz);

    static const uint8_t w25q128[3] = {0xEF, 0x40, 0x18};
    ru_board_info_set_nor(&bi, w25q128);
    TEST_ASSERT_TRUE(bi.nor_present);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(w25q128, bi.nor_jedec, 3);
    TEST_ASSERT_EQUAL_UINT32(16u << 20, bi.nor_size_bytes);

    static const uint8_t ff[3] = {0xFF, 0xFF, 0xFF}, zero[3] = {0, 0, 0};
    ru_board_info_set_nor(&bi, ff);
    TEST_ASSERT_FALSE(bi.nor_present);
    TEST_ASSERT_EQUAL_UINT32(0u, bi.nor_size_bytes);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(ff, bi.nor_jedec, 3);
    ru_board_info_set_nor(&bi, zero);
    TEST_ASSERT_FALSE(bi.nor_present);

    /* an answer with an odd capacity code: present, size unknown */
    static const uint8_t odd[3] = {0xC2, 0x20, 0x05};
    ru_board_info_set_nor(&bi, odd);
    TEST_ASSERT_TRUE(bi.nor_present);
    TEST_ASSERT_EQUAL_UINT32(0u, bi.nor_size_bytes);
    static const uint8_t w25q16[3] = {0xEF, 0x40, 0x15};
    ru_board_info_set_nor(&bi, w25q16);
    TEST_ASSERT_EQUAL_UINT32(2u << 20, bi.nor_size_bytes);
}

static void test_nor_size(void)
{
    uint8_t id[3] = {0xEF, 0x40, 0x10};
    TEST_ASSERT_EQUAL_UINT32(64u * 1024u, ru_board_nor_size(id));
    id[2] = 0x1F;
    TEST_ASSERT_EQUAL_UINT32(0x80000000u, ru_board_nor_size(id));
    id[2] = 0x20;
    TEST_ASSERT_EQUAL_UINT32(0u, ru_board_nor_size(id));
    id[2] = 0x0F;
    TEST_ASSERT_EQUAL_UINT32(0u, ru_board_nor_size(id));
}

void run_qspi_level_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_start_level);
    RUN_TEST(test_auto);
    RUN_TEST(test_fixed_levels);
    RUN_TEST(test_start_loop);
    RUN_TEST(test_names);
    RUN_TEST(test_board_info_nor);
    RUN_TEST(test_nor_size);
}
