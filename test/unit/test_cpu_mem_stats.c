/* test/unit/test_cpu_mem_stats.c - the memory access counters (cpu_t.mem_stats, counted right before
 * the bus calls of cpu_rd8/16, cpu_wr8/16, cpu_fetch8_bus and cpu_window_refill when the core is built with
 * RP2AT_STRING_STATS - always for the host cores). */
#include <string.h>

#include "rp2atu/cpu.h"
#include "test_suites.h"
#include "unity.h"

#define MEM_SIZE (2u << 20) /* flat 2 MB: A20 on reaches 100000h-10FFEFh */
#define MEM_MASK (MEM_SIZE - 1u)
#define WIN_BYTES 16u

static uint8_t mem[MEM_SIZE];
static cpu_t c;

static uint8_t rd8(void *ctx, uint32_t a) { (void)ctx; return mem[a & MEM_MASK]; }
static void wr8(void *ctx, uint32_t a, uint8_t v) { (void)ctx; mem[a & MEM_MASK] = v; }
static uint16_t rd16(void *ctx, uint32_t a)
{
    (void)ctx;
    return (uint16_t)(mem[a & MEM_MASK] | mem[(a + 1u) & MEM_MASK] << 8);
}
static void wr16(void *ctx, uint32_t a, uint16_t v)
{
    (void)ctx;
    mem[a & MEM_MASK] = (uint8_t)v;
    mem[(a + 1u) & MEM_MASK] = (uint8_t)(v >> 8);
}
static uint8_t in8(void *ctx, uint16_t p) { (void)ctx; (void)p; return 0xFFu; }
static void out8(void *ctx, uint16_t p, uint8_t v) { (void)ctx; (void)p; (void)v; }
static uint16_t in16(void *ctx, uint16_t p) { (void)ctx; (void)p; return 0xFFFFu; }
static void out16(void *ctx, uint16_t p, uint16_t v) { (void)ctx; (void)p; (void)v; }
static uint8_t inta(void *ctx) { (void)ctx; return 0x40u; }
/* short windows (16 bytes) so a longer program asks more than once */
static const uint8_t *fetch_window(void *ctx, uint32_t lin, uint32_t *avail)
{
    (void)ctx;
    *avail = WIN_BYTES;
    return &mem[lin & MEM_MASK];
}
static const cpu_bus_t BUS = {NULL, rd8, wr8, rd16, wr16, in8, out8, in16, out16, inta, fetch_window, NULL};

/* mov al,[bx] (DS = 1000h); mov [es:bx],ax (ES = B800h); mov ax,[si] (DS = FFFFh, set before the step); push ax; hlt */
static const uint8_t PROG[] = {0x8A, 0x07, 0x26, 0x89, 0x07, 0x8B, 0x04, 0x50, 0xF4};

static void setup_prog(void)
{
    memset(mem, 0, sizeof mem);
    memcpy(&mem[0x0600], PROG, sizeof PROG);
    cpu_init(&c, &BUS);
    cpu_set_a20(&c, true);
    cpu_set_sreg(&c, SEG_CS, 0x0000u);
    c.ip = 0x0600u;
    cpu_set_sreg(&c, SEG_SS, 0x2000u);
    c.r[REG_SP] = 0x8000u;
    cpu_set_sreg(&c, SEG_DS, 0x1000u);
    cpu_set_sreg(&c, SEG_ES, 0xB800u);
    c.r[REG_BX] = 0x0010u;
    c.r[REG_SI] = 0x0020u;
}

/* the data counters (RD8 .. WR16) are exactly exp[][], everything else as noted by the caller */
static void expect_data(const uint32_t exp[4][CPU_MEM_REGIONS])
{
    for (unsigned k = CPU_MEM_RD8; k <= CPU_MEM_WR16; k++)
        for (unsigned r = 0; r < CPU_MEM_REGIONS; r++)
            TEST_ASSERT_EQUAL_UINT32_MESSAGE(exp[k][r], c.mem_stats.n[k][r], "data counter");
}

/* code fetches (window requests and single-byte fetches) only in the low region (code at 0000:0600) */
static void expect_code_low_only(void)
{
    TEST_ASSERT_TRUE(c.mem_stats.n[CPU_MEM_WINDOW][CPU_MEM_LOW] > 0u);
    for (unsigned r = CPU_MEM_VIDEO_ROM; r < CPU_MEM_REGIONS; r++) {
        TEST_ASSERT_EQUAL_UINT32(0u, c.mem_stats.n[CPU_MEM_WINDOW][r]);
        TEST_ASSERT_EQUAL_UINT32(0u, c.mem_stats.n[CPU_MEM_FETCH8][r]);
    }
}

static void test_mem_stats_kinds_and_regions(void)
{
#if defined(RP2AT_STRING_STATS)
    uint32_t exp[4][CPU_MEM_REGIONS] = {{0u}};
    setup_prog();
    expect_data(exp);

    (void)cpu_step(&c); /* mov al,[bx]: 10010h */
    exp[CPU_MEM_RD8][CPU_MEM_LOW] = 1u;
    expect_data(exp);
    expect_code_low_only();

    (void)cpu_step(&c); /* mov [es:bx],ax: B8010h */
    exp[CPU_MEM_WR16][CPU_MEM_VIDEO_ROM] = 1u;
    expect_data(exp);

    cpu_set_sreg(&c, SEG_DS, 0xFFFFu);
    (void)cpu_step(&c); /* mov ax,[si]: FFFF0h + 20h = 100010h (A20 on) */
    exp[CPU_MEM_RD16][CPU_MEM_EXT] = 1u;
    expect_data(exp);

    (void)cpu_step(&c); /* push ax: 2000:7FFE = 27FFEh */
    exp[CPU_MEM_WR16][CPU_MEM_LOW] = 1u;
    expect_data(exp);

    (void)cpu_step(&c); /* hlt: no data access */
    TEST_ASSERT_TRUE(c.halted);
    expect_data(exp);
    expect_code_low_only();

    /* A20 off: the same linear address wraps to 00010h - the region follows the masked address */
    cpu_set_a20(&c, false);
    c.halted = false;
    c.ip = 0x0605u; /* mov ax,[si] again */
    (void)cpu_step(&c);
    exp[CPU_MEM_RD16][CPU_MEM_LOW] = 1u;
    expect_data(exp);
#else
    TEST_IGNORE_MESSAGE("core built without RP2AT_STRING_STATS");
#endif
}

static void test_mem_stats_cleared_by_init_kept_by_reset(void)
{
    setup_prog();
    for (int i = 0; i < 5; i++)
        (void)cpu_step(&c);
#if defined(RP2AT_STRING_STATS)
    cpu_mem_stats_t before = c.mem_stats;
    TEST_ASSERT_TRUE(before.n[CPU_MEM_RD8][CPU_MEM_LOW] != 0u);
    cpu_reset(&c);
    TEST_ASSERT_EQUAL_MEMORY(&before, &c.mem_stats, sizeof before);
#endif
    cpu_init(&c, &BUS);
    static const cpu_mem_stats_t zero;
    TEST_ASSERT_EQUAL_MEMORY(&zero, &c.mem_stats, sizeof zero);
}

void run_cpu_mem_stats_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_mem_stats_kinds_and_regions);
    RUN_TEST(test_mem_stats_cleared_by_init_kept_by_reset);
}
