/* Single-producer / single-consumer byte ring (spsc.h): init rules, empty/full, wrap-around of index and buffer,
 * bulk read/write, peek/consume, counter overflow. (Memory order is not testable on the host: the barrier is a
 * compiler barrier there.) */
#include <string.h>

#include "rp2atu/spsc.h"
#include "test_suites.h"
#include "unity.h"

static void test_init_rules(void)
{
    uint8_t buf[16];
    ru_spsc_t r;
    TEST_ASSERT_TRUE(ru_spsc_init(&r, buf, 16));
    TEST_ASSERT_EQUAL_UINT32(16, ru_spsc_size(&r));
    TEST_ASSERT_FALSE(ru_spsc_init(&r, buf, 12)); /* not a power of two */
    TEST_ASSERT_FALSE(ru_spsc_init(&r, buf, 1));
    TEST_ASSERT_FALSE(ru_spsc_init(&r, buf, 0));
    TEST_ASSERT_FALSE(ru_spsc_init(&r, NULL, 16));
    TEST_ASSERT_TRUE(ru_spsc_init(&r, buf, 2));
}

static void test_empty_full(void)
{
    uint8_t buf[8];
    ru_spsc_t r;
    uint8_t b = 0xAA;
    TEST_ASSERT_TRUE(ru_spsc_init(&r, buf, sizeof buf));
    TEST_ASSERT_EQUAL_UINT32(0, ru_spsc_count(&r));
    TEST_ASSERT_EQUAL_UINT32(8, ru_spsc_free(&r));
    TEST_ASSERT_FALSE(ru_spsc_pop(&r, &b));
    TEST_ASSERT_EQUAL_HEX8(0xAA, b); /* untouched */
    for (unsigned i = 0; i < 8; i++)
        TEST_ASSERT_TRUE(ru_spsc_push(&r, (uint8_t)(i + 1u)));
    TEST_ASSERT_EQUAL_UINT32(8, ru_spsc_count(&r));
    TEST_ASSERT_EQUAL_UINT32(0, ru_spsc_free(&r));
    TEST_ASSERT_FALSE(ru_spsc_push(&r, 99)); /* full: nothing written */
    for (unsigned i = 0; i < 8; i++) {
        TEST_ASSERT_TRUE(ru_spsc_pop(&r, &b));
        TEST_ASSERT_EQUAL_UINT8(i + 1u, b);
    }
    TEST_ASSERT_FALSE(ru_spsc_pop(&r, &b));
}

static void test_wraparound_fifo_order(void)
{
    uint8_t buf[4];
    ru_spsc_t r;
    TEST_ASSERT_TRUE(ru_spsc_init(&r, buf, sizeof buf));
    uint8_t next_in = 0, next_out = 0, b;
    /* many rounds with a fill level of 0..3: the slots wrap many times */
    for (unsigned round = 0; round < 1000; round++) {
        unsigned k = round % 4u;
        for (unsigned i = 0; i < k; i++)
            TEST_ASSERT_TRUE(ru_spsc_push(&r, next_in++));
        for (unsigned i = 0; i < k; i++) {
            TEST_ASSERT_TRUE(ru_spsc_pop(&r, &b));
            TEST_ASSERT_EQUAL_UINT8(next_out++, b);
        }
        TEST_ASSERT_EQUAL_UINT32(0, ru_spsc_count(&r));
    }
}

static void test_counter_overflow(void)
{
    uint8_t buf[8];
    ru_spsc_t r;
    TEST_ASSERT_TRUE(ru_spsc_init(&r, buf, sizeof buf));
    r.head = r.tail = 0xFFFFFFFCu; /* indices about to wrap the uint32 range */
    for (unsigned i = 0; i < 8; i++)
        TEST_ASSERT_TRUE(ru_spsc_push(&r, (uint8_t)(0x10u + i)));
    TEST_ASSERT_FALSE(ru_spsc_push(&r, 0));
    TEST_ASSERT_EQUAL_UINT32(8, ru_spsc_count(&r));
    uint8_t out[8];
    TEST_ASSERT_EQUAL_UINT32(8, ru_spsc_read(&r, out, sizeof out));
    for (unsigned i = 0; i < 8; i++)
        TEST_ASSERT_EQUAL_UINT8(0x10u + i, out[i]);
    TEST_ASSERT_EQUAL_UINT32(0, ru_spsc_count(&r));
    TEST_ASSERT_EQUAL_UINT32(4, r.head); /* wrapped */
}

static void test_bulk_write_read(void)
{
    uint8_t buf[16];
    ru_spsc_t r;
    TEST_ASSERT_TRUE(ru_spsc_init(&r, buf, sizeof buf));
    uint8_t src[30], dst[20];
    for (unsigned i = 0; i < sizeof src; i++)
        src[i] = (uint8_t)(100u + i);
    TEST_ASSERT_EQUAL_UINT32(10, ru_spsc_write(&r, src, 10));
    TEST_ASSERT_EQUAL_UINT32(7, ru_spsc_read(&r, dst, 7));
    TEST_ASSERT_EQUAL_MEMORY(src, dst, 7);
    /* 3 left; 13 free; write 20 -> 13 taken, across the buffer end */
    TEST_ASSERT_EQUAL_UINT32(13, ru_spsc_write(&r, src + 10, 20));
    TEST_ASSERT_EQUAL_UINT32(16, ru_spsc_count(&r));
    memset(dst, 0, sizeof dst);
    TEST_ASSERT_EQUAL_UINT32(16, ru_spsc_read(&r, dst, sizeof dst));
    TEST_ASSERT_EQUAL_MEMORY(src + 7, dst, 16);
    TEST_ASSERT_EQUAL_UINT32(0, ru_spsc_read(&r, dst, sizeof dst));
}

static void test_peek_consume(void)
{
    uint8_t buf[8];
    ru_spsc_t r;
    const uint8_t *p = NULL;
    TEST_ASSERT_TRUE(ru_spsc_init(&r, buf, sizeof buf));
    TEST_ASSERT_EQUAL_UINT32(0, ru_spsc_peek(&r, &p));
    const uint8_t a[6] = {1, 2, 3, 4, 5, 6};
    TEST_ASSERT_EQUAL_UINT32(6, ru_spsc_write(&r, a, 6));
    ru_spsc_consume(&r, 5);                      /* tail at slot 5 */
    const uint8_t b[5] = {7, 8, 9, 10, 11};
    TEST_ASSERT_EQUAL_UINT32(5, ru_spsc_write(&r, b, 5)); /* slots 6, 7, 0, 1, 2 */
    uint32_t n = ru_spsc_peek(&r, &p);
    TEST_ASSERT_EQUAL_UINT32(3, n); /* up to the buffer end: 6, 7, 8 */
    TEST_ASSERT_EQUAL_UINT8(6, p[0]);
    TEST_ASSERT_EQUAL_UINT8(8, p[2]);
    ru_spsc_consume(&r, n);
    n = ru_spsc_peek(&r, &p);
    TEST_ASSERT_EQUAL_UINT32(3, n); /* the rest from the buffer start */
    TEST_ASSERT_EQUAL_UINT8(9, p[0]);
    TEST_ASSERT_EQUAL_UINT8(11, p[2]);
    ru_spsc_clear(&r);
    TEST_ASSERT_EQUAL_UINT32(0, ru_spsc_count(&r));
    TEST_ASSERT_EQUAL_UINT32(8, ru_spsc_free(&r));
}

void run_spsc_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_init_rules);
    RUN_TEST(test_empty_full);
    RUN_TEST(test_wraparound_fifo_order);
    RUN_TEST(test_counter_overflow);
    RUN_TEST(test_bulk_write_read);
    RUN_TEST(test_peek_consume);
}
