/* test/unit/test_cpu_reset.c */
#include <string.h>

#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"
#include "test_suites.h"
#include "unity.h"

static uint8_t mem[1u << 20];
static uint8_t rd8(void *ctx, uint32_t a) { (void)ctx; return mem[a]; }
static void wr8(void *ctx, uint32_t a, uint8_t v) { (void)ctx; mem[a] = v; }
static uint16_t rd16(void *ctx, uint32_t a) { (void)ctx; return (uint16_t)(mem[a] | mem[(a + 1) & 0xFFFFF] << 8); }
static void wr16(void *ctx, uint32_t a, uint16_t v)
{
    (void)ctx;
    mem[a] = (uint8_t)v;
    mem[(a + 1) & 0xFFFFF] = (uint8_t)(v >> 8);
}
static uint8_t in8(void *ctx, uint16_t p) { (void)ctx; (void)p; return 0xFF; }
static void out8(void *ctx, uint16_t p, uint8_t v) { (void)ctx; (void)p; (void)v; }
static uint16_t in16(void *ctx, uint16_t p) { (void)ctx; (void)p; return 0xFFFF; }
static void out16(void *ctx, uint16_t p, uint16_t v) { (void)ctx; (void)p; (void)v; }
static uint8_t inta(void *ctx) { (void)ctx; return 0x08; }
static const cpu_bus_t BUS = {NULL, rd8, wr8, rd16, wr16, in8, out8, in16, out16, inta, NULL, NULL};
static cpu_t c;

static void test_reset_state(void)
{
    cpu_init(&c, &BUS);
    c.r[REG_AX] = 0x1234;
    cpu_reset(&c);
    TEST_ASSERT_EQUAL_HEX16(0xFFFF, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0000, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0000, c.sreg[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX16(FLAGS_286_FIXED, c.flags);
    TEST_ASSERT_FALSE(c.halted);
    TEST_ASSERT_FALSE(cpu_in_rep(&c));
}

static void test_word_read_wraps_at_segment_end(void)
{
    cpu_init(&c, &BUS);
    cpu_reset(&c);
    cpu_set_sreg(&c, SEG_DS, 0x1000);
    mem[0x1FFFF] = 0x34;   /* DS:FFFF */
    mem[0x10000] = 0x12;   /* DS:0000, not 0x20000 */
    mem[0x20000] = 0xEE;
    TEST_ASSERT_EQUAL_HEX16(0x1234, cpu_rd16(&c, SEG_DS, 0xFFFF));
}

static void test_linear_address_wraps_at_1mb(void)
{
    TEST_ASSERT_EQUAL_HEX32(0x0FFEF, cpu_lin(0xFFFF, 0xFFFF));
}

void run_cpu_reset_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_reset_state);
    RUN_TEST(test_word_read_wraps_at_segment_end);
    RUN_TEST(test_linear_address_wraps_at_1mb);
}
