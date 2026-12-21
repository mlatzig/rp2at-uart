/* test/unit/test_cpu_string_stats.c - the REP string statistics (cpu_t.str_stats, counted in rep_batch_286 when
 * the core is built with RP2AT_STRING_STATS - always for the host cores) and cpu_string_stats_describe. */
#include <string.h>

#include "rp2atu/cpu.h"
#include "test_suites.h"
#include "unity.h"

static uint8_t mem[1u << 20];
static cpu_t c;

static uint8_t rd8(void *ctx, uint32_t a) { (void)ctx; return mem[a & 0xFFFFFu]; }
static void wr8(void *ctx, uint32_t a, uint8_t v) { (void)ctx; mem[a & 0xFFFFFu] = v; }
static uint16_t rd16(void *ctx, uint32_t a)
{
    (void)ctx;
    return (uint16_t)(mem[a & 0xFFFFFu] | mem[(a + 1u) & 0xFFFFFu] << 8);
}
static void wr16(void *ctx, uint32_t a, uint16_t v)
{
    (void)ctx;
    mem[a & 0xFFFFFu] = (uint8_t)v;
    mem[(a + 1u) & 0xFFFFFu] = (uint8_t)(v >> 8);
}
static uint8_t in8(void *ctx, uint16_t p) { (void)ctx; (void)p; return 0xFFu; }
static void out8(void *ctx, uint16_t p, uint8_t v) { (void)ctx; (void)p; (void)v; }
static uint16_t in16(void *ctx, uint16_t p) { (void)ctx; (void)p; return 0xFFFFu; }
static void out16(void *ctx, uint16_t p, uint16_t v) { (void)ctx; (void)p; (void)v; }
static uint8_t inta(void *ctx) { (void)ctx; return 0x40u; }
static const cpu_bus_t BUS = {NULL, rd8, wr8, rd16, wr16, in8, out8, in16, out16, inta, NULL, NULL};

/* Runs code at 0000:0600 (ending with HLT, IF = 0) with DS = ds, ES = es, SI = DI = 0, CX = cx, AL = 0. The programs
 * start with a NOP: the first instruction after cpu_init runs on cpu_run's attn path, where a REP stops after one
 * iteration (a second batch); after it attn is clear and the REP runs as one batch. */
static void run(const uint8_t *code, size_t n, uint16_t ds, uint16_t es, uint16_t cx)
{
    memset(mem, 0, sizeof mem);
    memcpy(&mem[0x0600], code, n);
    cpu_init(&c, &BUS);
    cpu_set_sreg(&c, SEG_CS, 0x0000u);
    c.ip = 0x0600u;
    cpu_set_sreg(&c, SEG_SS, 0x2000u);
    c.r[REG_SP] = 0x8000u;
    cpu_set_sreg(&c, SEG_DS, ds);
    cpu_set_sreg(&c, SEG_ES, es);
    c.r[REG_SI] = 0u;
    c.r[REG_DI] = 0u;
    c.r[REG_CX] = cx;
    (void)cpu_run(&c, 1000000u);
    TEST_ASSERT_TRUE(c.halted);
}

#ifdef RP2AT_STRING_STATS
/* kind has these counts, the other kinds none. */
static void expect_only(unsigned kind, uint32_t b, uint32_t i, uint32_t vb, uint32_t vi)
{
    for (unsigned k = 0; k < CPU_STR_KINDS; k++) {
        bool me = k == kind;
        TEST_ASSERT_EQUAL_UINT32(me ? b : 0u, c.str_stats.batches[k]);
        TEST_ASSERT_EQUAL_UINT32(me ? i : 0u, c.str_stats.iters[k]);
        TEST_ASSERT_EQUAL_UINT32(me ? vb : 0u, c.str_stats.video_batches[k]);
        TEST_ASSERT_EQUAL_UINT32(me ? vi : 0u, c.str_stats.video_iters[k]);
    }
}

static void test_rep_stosb_to_video(void)
{
    static const uint8_t code[] = {0x90, 0xF3, 0xAA, 0xF4}; /* NOP; REP STOSB; HLT */
    run(code, sizeof code, 0x1000u, 0xA000u, 100u);
    expect_only(CPU_STR_STOS, 1u, 100u, 1u, 100u);
}

static void test_rep_movsb_in_ram(void)
{
    static const uint8_t code[] = {0x90, 0xF3, 0xA4, 0xF4}; /* NOP; REP MOVSB; HLT */
    run(code, sizeof code, 0x1000u, 0x2000u, 50u);
    expect_only(CPU_STR_MOVS, 1u, 50u, 0u, 0u);
}

static void test_rep_movsb_from_video(void)
{
    static const uint8_t code[] = {0x90, 0xF3, 0xA4, 0xF4};
    run(code, sizeof code, 0xA000u, 0x2000u, 50u); /* source in the window: a latch copy reads there */
    expect_only(CPU_STR_MOVS, 1u, 50u, 1u, 50u);
}

static void test_rep_stosb_source_ignored(void)
{
    static const uint8_t code[] = {0x90, 0xF3, 0xAA, 0xF4};
    run(code, sizeof code, 0xA000u, 0x2000u, 20u); /* STOS has no source: DS in the window does not count */
    expect_only(CPU_STR_STOS, 1u, 20u, 0u, 0u);
}

static void test_rep_lodsb_text_window(void)
{
    static const uint8_t code[] = {0x90, 0xF3, 0xAC, 0xF4}; /* NOP; REP LODSB; HLT */
    run(code, sizeof code, 0xB800u, 0x2000u, 10u);
    expect_only(CPU_STR_OTHER, 1u, 10u, 1u, 10u);
}

static void test_plain_and_cx0_not_counted(void)
{
    static const uint8_t code[] = {0xAA, 0xF3, 0xAA, 0xF4}; /* STOSB (no REP); REP STOSB with CX = 0; HLT */
    run(code, sizeof code, 0x1000u, 0xA000u, 0u);
    expect_only(CPU_STR_STOS, 0u, 0u, 0u, 0u);
}
#endif

static void test_cpu_init_clears(void)
{
    static const uint8_t code[] = {0xF3, 0xAA, 0xF4};
    run(code, sizeof code, 0x1000u, 0xA000u, 5u);
    cpu_init(&c, &BUS);
    static const cpu_string_stats_t zero;
    TEST_ASSERT_EQUAL_MEMORY(&zero, &c.str_stats, sizeof zero);
}

static void test_describe(void)
{
    cpu_string_stats_t s = {{1u, 2u, 3u}, {10u, 20u, 30u}, {0u, 1u, 2u}, {0u, 5u, 6u}};
    char buf[256];
    cpu_string_stats_describe(&s, buf, sizeof buf);
    TEST_ASSERT_EQUAL_STRING("string ops: movs 1/10 video 0/0, stos 2/20 video 1/5, other 3/30 video 2/6", buf);
    cpu_string_stats_describe(&s, buf, 8u);
    TEST_ASSERT_EQUAL_STRING("string ", buf);
}

void run_cpu_string_stats_tests(void)
{
    UnitySetTestFile(__FILE__);
#ifdef RP2AT_STRING_STATS
    RUN_TEST(test_rep_stosb_to_video);
    RUN_TEST(test_rep_movsb_in_ram);
    RUN_TEST(test_rep_movsb_from_video);
    RUN_TEST(test_rep_stosb_source_ignored);
    RUN_TEST(test_rep_lodsb_text_window);
    RUN_TEST(test_plain_and_cx0_not_counted);
#endif
    RUN_TEST(test_cpu_init_clears);
    RUN_TEST(test_describe);
}
