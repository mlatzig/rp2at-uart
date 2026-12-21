#include <string.h>

#include "rp2atu/crc32.h"
#include "test_suites.h"
#include "unity.h"

static void test_check_value(void)
{
    const uint8_t s[] = "123456789";
    TEST_ASSERT_EQUAL_HEX32(0xCBF43926u, crc32_update(0, s, 9));
}

static void test_empty_is_zero(void)
{
    TEST_ASSERT_EQUAL_HEX32(0u, crc32_update(0, NULL, 0));
}

static void test_chunked_equals_whole(void)
{
    const uint8_t s[] = "123456789";
    uint32_t c = crc32_update(0, s, 4);
    c = crc32_update(c, s + 4, 5);
    TEST_ASSERT_EQUAL_HEX32(0xCBF43926u, c);
}

void run_crc32_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_check_value);
    RUN_TEST(test_empty_is_zero);
    RUN_TEST(test_chunked_equals_whole);
}
