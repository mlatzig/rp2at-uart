/* Backpressure gate of the terminal's key input (key_gate.h): room opens it, a short ring holds bytes back while the
 * tail moves, and a short ring with a stalled tail opens it after the stall time (Ctrl+] b must stay reachable). */
#include "rp2atu/key_gate.h"
#include "test_suites.h"
#include "unity.h"

#define ROOM 12u
#define STALL 1000000u

static void test_room_opens(void)
{
    ru_key_gate_t g;
    ru_key_gate_init(&g, 0, 0);
    TEST_ASSERT_TRUE(ru_key_gate_open(&g, 256, 0, 10, ROOM, STALL));
    TEST_ASSERT_TRUE(ru_key_gate_open(&g, 12, 0, 20, ROOM, STALL));
    TEST_ASSERT_FALSE(g.stalled);
}

static void test_short_ring_holds_back(void)
{
    ru_key_gate_t g;
    ru_key_gate_init(&g, 0, 0);
    TEST_ASSERT_TRUE(ru_key_gate_open(&g, 20, 0, 100, ROOM, STALL)); /* had room at 100 */
    TEST_ASSERT_FALSE(ru_key_gate_open(&g, 11, 0, 200, ROOM, STALL));
    TEST_ASSERT_FALSE(ru_key_gate_open(&g, 11, 0, 100 + STALL, ROOM, STALL)); /* exactly the stall time: still shut */
    TEST_ASSERT_FALSE(g.stalled);
}

static void test_stalled_tail_opens_after_stall_time(void)
{
    ru_key_gate_t g;
    ru_key_gate_init(&g, 5, 0);
    TEST_ASSERT_FALSE(ru_key_gate_open(&g, 0, 5, 1000, ROOM, STALL));
    TEST_ASSERT_TRUE(ru_key_gate_open(&g, 0, 5, STALL + 1u, ROOM, STALL));
    TEST_ASSERT_TRUE(g.stalled);
    TEST_ASSERT_TRUE(ru_key_gate_open(&g, 0, 5, 5u * STALL, ROOM, STALL)); /* stays open while stalled */
}

static void test_tail_progress_restarts_clock(void)
{
    ru_key_gate_t g;
    ru_key_gate_init(&g, 0, 0);
    TEST_ASSERT_FALSE(ru_key_gate_open(&g, 4, 0, 900000u, ROOM, STALL));
    TEST_ASSERT_FALSE(ru_key_gate_open(&g, 5, 1, 950000u, ROOM, STALL)); /* core 0 took a code */
    TEST_ASSERT_FALSE(ru_key_gate_open(&g, 5, 1, 1900000u, ROOM, STALL)); /* 0.95 s since the move */
    TEST_ASSERT_TRUE(ru_key_gate_open(&g, 5, 1, 1950001u, ROOM, STALL));
    TEST_ASSERT_TRUE(g.stalled);
    /* progress again: the gate closes at once (backpressure back) */
    TEST_ASSERT_FALSE(ru_key_gate_open(&g, 6, 2, 1960000u, ROOM, STALL));
    TEST_ASSERT_FALSE(g.stalled);
}

static void test_counter_wrap(void)
{
    ru_key_gate_t g;
    ru_key_gate_init(&g, 0xFFFFFFFFu, 0);
    TEST_ASSERT_FALSE(ru_key_gate_open(&g, 0, 0u, 10, ROOM, STALL)); /* tail wrapped = moved */
    TEST_ASSERT_EQUAL_UINT32(0u, g.tail);
    TEST_ASSERT_TRUE(ru_key_gate_open(&g, 0, 0u, 10u + STALL + 1u, ROOM, STALL));
}

void run_key_gate_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_room_opens);
    RUN_TEST(test_short_ring_holds_back);
    RUN_TEST(test_stalled_tail_opens_after_stall_time);
    RUN_TEST(test_tail_progress_restarts_clock);
    RUN_TEST(test_counter_wrap);
}
