/* test/unit/test_cpu_286_pm_prog.c - 80286 protected-mode round trip as one program: pm_roundtrip.S
 * (bytes in pm_roundtrip.h) loaded at 0000:7C00, started in real mode and run through cpu_run with a code window,
 * like the machine does. The program goes through LGDT/LIDT/LMSW, ring 0 -> ring 3, a call gate, INT 30h, a #GP
 * handled in ring 0, a task switch and back, and writes "PM OK" into the CGA buffer; the test checks the marks it
 * leaves and the screen. */
#include <string.h>

#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"
#include "pm_roundtrip.h"
#include "test_suites.h"
#include "unity.h"

#define MEM_SIZE (1u << 21)
static uint8_t mem[MEM_SIZE];
static uint8_t rd8(void *ctx, uint32_t a) { (void)ctx; return mem[a & (MEM_SIZE - 1u)]; }
static void wr8(void *ctx, uint32_t a, uint8_t v) { (void)ctx; mem[a & (MEM_SIZE - 1u)] = v; }
static uint16_t rd16(void *ctx, uint32_t a) { return (uint16_t)(rd8(ctx, a) | rd8(ctx, a + 1u) << 8); }
static void wr16(void *ctx, uint32_t a, uint16_t v)
{
    wr8(ctx, a, (uint8_t)v);
    wr8(ctx, a + 1u, (uint8_t)(v >> 8));
}
static uint8_t in8(void *ctx, uint16_t p) { (void)ctx; (void)p; return 0xFF; }
static void out8(void *ctx, uint16_t p, uint8_t v) { (void)ctx; (void)p; (void)v; }
static uint16_t in16(void *ctx, uint16_t p) { (void)ctx; (void)p; return 0xFFFF; }
static void out16(void *ctx, uint16_t p, uint16_t v) { (void)ctx; (void)p; (void)v; }
static uint8_t inta(void *ctx) { (void)ctx; return 0x08; }
static const uint8_t *fetch_window(void *ctx, uint32_t lin, uint32_t *avail)
{
    (void)ctx;
    *avail = MEM_SIZE - lin;
    return &mem[lin];
}
static const cpu_bus_t BUS = {NULL, rd8, wr8, rd16, wr16, in8, out8, in16, out16, inta, fetch_window, NULL};
static cpu_t c;

static uint16_t word_at(uint32_t a) { return (uint16_t)(mem[a] | mem[a + 1u] << 8); }

static void test_pm_roundtrip(void)
{
    memset(mem, 0, sizeof mem);
    memcpy(&mem[PM_ROUNDTRIP_ORG], pm_roundtrip, sizeof pm_roundtrip);
    cpu_init(&c, &BUS);
    cpu_set_a20(&c, true);
    cpu_set_sreg(&c, SEG_CS, 0x0000u);
    c.ip = PM_ROUNDTRIP_ORG;
    for (int i = 0; i < 100 && word_at(PM_ROUNDTRIP_DONE) == 0u && !c.halted; i++)
        cpu_run(&c, 1000u);
    TEST_ASSERT_FALSE_MESSAGE(c.shutdown, "shutdown");
    TEST_ASSERT_EQUAL_HEX16(0x1234u, word_at(PM_ROUNDTRIP_RES_HI));     /* read back from 100000 */
    TEST_ASSERT_EQUAL_HEX8(0x34u, mem[0x100000u]);
    TEST_ASSERT_EQUAL_HEX16(1u, word_at(PM_ROUNDTRIP_MARK_CG));         /* call gate */
    TEST_ASSERT_EQUAL_HEX16(1u, word_at(PM_ROUNDTRIP_MARK_INT));        /* INT 30h */
    TEST_ASSERT_EQUAL_HEX16(0x0010u, word_at(PM_ROUNDTRIP_MARK_GP));    /* #GP error code */
    TEST_ASSERT_EQUAL_HEX16(1u, word_at(PM_ROUNDTRIP_MARK_TASK));       /* task 2 ran */
    TEST_ASSERT_EQUAL_HEX16(1u, word_at(PM_ROUNDTRIP_DONE));
    static const uint8_t screen[] = {'P', 0x1F, 'M', 0x1F, ' ', 0x1F, 'O', 0x1F, 'K', 0x1F};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(screen, &mem[0xB8000u], sizeof screen);
    TEST_ASSERT_EQUAL_UINT8(3, c.cpl);                                  /* ends in ring 3, task 1 */
    TEST_ASSERT_EQUAL_HEX16(0x0030u, c.tr);
}

void run_cpu_286_pm_prog_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_pm_roundtrip);
}
