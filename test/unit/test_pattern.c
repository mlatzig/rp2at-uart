#include "rp2atu/pattern.h"
#include "test_suites.h"
#include "unity.h"

static void test_pat_known_values(void)
{
    ru_pat_t p;
    ru_pat_init(&p, 1u);
    /* x = 1: 1^(1<<13)=0x2001; ^>>17 = 0x2001; ^<<5 = 0x2001 ^ 0x40020 = 0x42021 -> 0x21 */
    TEST_ASSERT_EQUAL_HEX8(0x21, ru_pat_next(&p));
}

static void test_pat_check_counts(void)
{
    ru_pat_t a, b;
    uint8_t buf[300];
    ru_pat_init(&a, 7u);
    ru_pat_fill(&a, buf, sizeof buf);
    buf[10] ^= 1u;
    buf[299] ^= 0x80u;
    ru_pat_init(&b, 7u);
    TEST_ASSERT_EQUAL_UINT32(2u, ru_pat_check(&b, buf, sizeof buf));
}

static void test_pat_seed_zero(void)
{
    ru_pat_t a, b;
    ru_pat_init(&a, 0u);
    ru_pat_init(&b, 1u);
    TEST_ASSERT_EQUAL_HEX8(ru_pat_next(&b), ru_pat_next(&a));
}

void run_pattern_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_pat_known_values);
    RUN_TEST(test_pat_check_counts);
    RUN_TEST(test_pat_seed_zero);
}
