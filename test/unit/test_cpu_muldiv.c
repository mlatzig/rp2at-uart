/* test/unit/test_cpu_muldiv.c - REP-prefixed MUL/IMUL/IDIV on the 80286 and opcode 60 (PUSHA).
 *
 * The 8088 microcode negates the product/quotient when an F2/F3 prefix is present; the 80286 ignores the prefix
 * on MUL/IMUL/DIV/IDIV. The SingleStepTests corpus contains no REP-prefixed MUL/IMUL cases, so these cases are
 * hand-written: they pin down that the 8088 quirk is gone. */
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

/* Resets the CPU (CS:IP = FFFF:0000 -> linear FFFF0) and places the code bytes there. */
static void load(const uint8_t *code, size_t n)
{
    memset(mem, 0, sizeof mem);
    cpu_init(&c, &BUS);
    cpu_reset(&c);
    memcpy(&mem[0xFFFF0], code, n);
}

static uint16_t cf_of(void)
{
    return (uint16_t)(c.flags & (FLAG_CF | FLAG_OF));
}

static void test_rep_mul8_not_negated(void)
{
    static const uint8_t code[] = {0xF3, 0xF6, 0xE3};   /* REP MUL BL */
    load(code, sizeof code);
    c.r[REG_AX] = 0x0003;
    c.r[REG_BX] = 0x0005;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x000F, c.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(0, cf_of());
    TEST_ASSERT_EQUAL_HEX16(0x0003, c.ip);
}

static void test_rep_mul16_not_negated(void)
{
    static const uint8_t code[] = {0xF3, 0xF7, 0xE3};   /* REP MUL BX */
    load(code, sizeof code);
    c.r[REG_AX] = 0x0002;
    c.r[REG_BX] = 0x0003;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x0000, c.r[REG_DX]);
    TEST_ASSERT_EQUAL_HEX16(0x0006, c.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(0, cf_of());
}

static void test_rep_imul8_not_negated(void)
{
    static const uint8_t code[] = {0xF2, 0xF6, 0xEB};   /* REPNE IMUL BL */
    load(code, sizeof code);
    c.r[REG_AX] = 0x00FE;   /* AL = -2 */
    c.r[REG_BX] = 0x0003;
    c.flags = (uint16_t)(c.flags | FLAG_CF | FLAG_OF);
    cpu_step(&c);
    /* -2 * 3 = -6 = FFFA: AH is the sign extension of AL -> CF = OF = 0 */
    TEST_ASSERT_EQUAL_HEX16(0xFFFA, c.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(0, cf_of());
}

static void test_rep_imul16_not_negated(void)
{
    static const uint8_t code[] = {0xF3, 0xF7, 0xEB};   /* REP IMUL BX */
    load(code, sizeof code);
    c.r[REG_AX] = 0x0100;
    c.r[REG_BX] = 0x0100;
    cpu_step(&c);
    /* 256 * 256 = 0x00010000: DX = 0001 is not the sign extension of AX = 0000 -> CF = OF = 1 */
    TEST_ASSERT_EQUAL_HEX16(0x0001, c.r[REG_DX]);
    TEST_ASSERT_EQUAL_HEX16(0x0000, c.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(FLAG_CF | FLAG_OF, cf_of());
}

static void test_rep_idiv8_not_negated(void)
{
    static const uint8_t code[] = {0xF3, 0xF6, 0xFB};   /* REP IDIV BL */
    load(code, sizeof code);
    c.r[REG_AX] = 0x0007;
    c.r[REG_BX] = 0x0002;
    cpu_step(&c);
    /* 7 / 2 = 3 rem 1 */
    TEST_ASSERT_EQUAL_HEX16(0x0103, c.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(0x0003, c.ip);
}

static void test_rep_idiv16_negative_dividend(void)
{
    static const uint8_t code[] = {0xF2, 0xF7, 0xFB};   /* REPNE IDIV BX */
    load(code, sizeof code);
    c.r[REG_DX] = 0xFFFF;   /* DX:AX = -7 */
    c.r[REG_AX] = 0xFFF9;
    c.r[REG_BX] = 0x0002;
    cpu_step(&c);
    /* -7 / 2 = -3 rem -1 (truncated toward zero, the remainder keeps the dividend's sign) */
    TEST_ASSERT_EQUAL_HEX16(0xFFFD, c.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(0xFFFF, c.r[REG_DX]);
}

static void test_prefix_does_not_leak_into_next_mul(void)
{
    static const uint8_t code[] = {0xF3, 0xF6, 0xE3, 0xF6, 0xE3};   /* REP MUL BL; MUL BL */
    load(code, sizeof code);
    c.r[REG_AX] = 0x0003;
    c.r[REG_BX] = 0x0005;
    cpu_step(&c);
    c.r[REG_AX] = 0x0003;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x000F, c.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(0, cf_of());
}

/* Opcode 60 is PUSHA (186+), not the 8088 JO alias. */
static void test_opcode_60_is_pusha(void)
{
    static const uint8_t code[] = {0x60, 0x10};
    load(code, sizeof code);
    c.r[REG_SP] = 0x0100;
    c.r[REG_AX] = 0x1234;
    c.r[REG_DI] = 0xABCD;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x0001, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x00F0, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX8(0x34, mem[0x00FE]);   /* AX pushed first (SS = 0) */
    TEST_ASSERT_EQUAL_HEX8(0x12, mem[0x00FF]);
    TEST_ASSERT_EQUAL_HEX8(0x00, mem[0x00F6]);   /* original SP = 0100 */
    TEST_ASSERT_EQUAL_HEX8(0x01, mem[0x00F7]);
    TEST_ASSERT_EQUAL_HEX8(0xCD, mem[0x00F0]);   /* DI pushed last */
    TEST_ASSERT_EQUAL_HEX8(0xAB, mem[0x00F1]);
}

void run_cpu_muldiv_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_rep_mul8_not_negated);
    RUN_TEST(test_rep_mul16_not_negated);
    RUN_TEST(test_rep_imul8_not_negated);
    RUN_TEST(test_rep_imul16_not_negated);
    RUN_TEST(test_rep_idiv8_not_negated);
    RUN_TEST(test_rep_idiv16_negative_dividend);
    RUN_TEST(test_prefix_does_not_leak_into_next_mul);
    RUN_TEST(test_opcode_60_is_pusha);
}
