#include <string.h>
#include "rp2atu/args.h"
#include "test_suites.h"
#include "unity.h"

static void test_split_basic(void)
{
    char line[] = "  p  test\t8m ";
    char *argv[4];
    TEST_ASSERT_EQUAL_INT(3, ru_args_split(line, argv, 4));
    TEST_ASSERT_EQUAL_STRING("p", argv[0]);
    TEST_ASSERT_EQUAL_STRING("test", argv[1]);
    TEST_ASSERT_EQUAL_STRING("8m", argv[2]);
}

static void test_split_max(void)
{
    char line[] = "a b c d e";
    char *argv[2];
    TEST_ASSERT_EQUAL_INT(2, ru_args_split(line, argv, 2));
    TEST_ASSERT_EQUAL_STRING("b", argv[1]);
}

static void test_u32(void)
{
    uint32_t v;
    TEST_ASSERT_TRUE(ru_args_u32("921600", &v));
    TEST_ASSERT_EQUAL_UINT32(921600u, v);
    TEST_ASSERT_TRUE(ru_args_u32("0x1F", &v));
    TEST_ASSERT_EQUAL_UINT32(31u, v);
    TEST_ASSERT_TRUE(ru_args_u32("64k", &v));
    TEST_ASSERT_EQUAL_UINT32(65536u, v);
    TEST_ASSERT_TRUE(ru_args_u32("8M", &v));
    TEST_ASSERT_EQUAL_UINT32(8388608u, v);
    TEST_ASSERT_FALSE(ru_args_u32("12x", &v));
    TEST_ASSERT_FALSE(ru_args_u32("", &v));
    TEST_ASSERT_FALSE(ru_args_u32("4294967296", &v));
    TEST_ASSERT_FALSE(ru_args_u32("8192M", &v));
    TEST_ASSERT_TRUE(ru_args_u32("0xFFFFFFFF", &v));
    TEST_ASSERT_EQUAL_UINT32(4294967295u, v);
    TEST_ASSERT_FALSE(ru_args_u32("4096m", &v));
}

void run_args_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_split_basic);
    RUN_TEST(test_split_max);
    RUN_TEST(test_u32);
}
