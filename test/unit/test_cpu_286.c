/* test/unit/test_cpu_286.c - the 80286 real-mode model: one small test per documented 286
 * peculiarity, independent of the SingleStepTests data. (The 8088 halves that
 * showed the difference were dropped with the 8088/V20 models.)
 *
 * Layout: code at 1000:0100 (linear 10100), stack 3000:1000, every interrupt vector points to 2000:0000 (linear 20000,
 * a HLT), so an exception shows up as CS = 2000, IP = 0001 after the step that delivered it plus one more step. The
 * memory is 2 MB so the A20 test can tell 100000 from 00000. */
#include <string.h>

#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"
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
static const cpu_bus_t BUS = {NULL, rd8, wr8, rd16, wr16, in8, out8, in16, out16, inta, NULL, NULL};
static cpu_t c;

#define CODE_CS 0x1000u
#define CODE_IP 0x0100u
#define HANDLER_CS 0x2000u
#define STACK_SS 0x3000u
#define STACK_SP 0x1000u

static void load(const uint8_t *code, size_t n)
{
    memset(mem, 0, sizeof mem);
    for (unsigned v = 0; v < 256u; v++) {   /* every vector -> 2000:0000 */
        mem[v * 4u + 2u] = (uint8_t)HANDLER_CS;
        mem[v * 4u + 3u] = (uint8_t)(HANDLER_CS >> 8);
    }
    mem[HANDLER_CS * 16u] = 0xF4;   /* HLT */
    cpu_init(&c, &BUS);
    cpu_set_sreg(&c, SEG_CS, CODE_CS);
    c.ip = CODE_IP;
    cpu_set_sreg(&c, SEG_SS, STACK_SS);
    c.r[REG_SP] = STACK_SP;
    cpu_set_sreg(&c, SEG_DS, 0x4000u);
    cpu_set_sreg(&c, SEG_ES, 0x5000u);
    memcpy(&mem[CODE_CS * 16u + CODE_IP], code, n);
}

static uint16_t stack_word(unsigned i)   /* i-th word from the top of the stack */
{
    uint32_t a = STACK_SS * 16u + (uint16_t)(c.r[REG_SP] + 2u * i);
    return (uint16_t)(mem[a] | mem[a + 1u] << 8);
}

/* After the step that delivered an exception: handler entered, the frame holds IP, CS, FLAGS. */
static void assert_exception(uint16_t pushed_ip)
{
    TEST_ASSERT_EQUAL_HEX16(HANDLER_CS, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0000, c.ip);
    TEST_ASSERT_EQUAL_HEX16(STACK_SP - 6u, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX16(pushed_ip, stack_word(0));
    TEST_ASSERT_EQUAL_HEX16(CODE_CS, stack_word(1));
}

/* Flags bits 15..12: 0 on the 286 and not settable by POPF (the classic 286 detection). */
static void test_flags_high_bits(void)
{
    static const uint8_t code[] = {0x68, 0xFF, 0xFF, 0x9D, 0x9C};   /* PUSH FFFF; POPF; PUSHF */
    load(code, sizeof code);
    TEST_ASSERT_EQUAL_HEX16(FLAGS_286_FIXED, c.flags);
    for (int i = 0; i < 3; i++)
        cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, stack_word(0) & 0xF000u);
    TEST_ASSERT_EQUAL_HEX16(0x0FD7u & ~(unsigned)FLAG_TF, stack_word(0) & ~(unsigned)FLAG_TF);
}

/* PUSH SP: the 286 pushes the value from before the decrement. */
static void test_push_sp(void)
{
    static const uint8_t code[] = {0x54};
    load(code, sizeof code);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(STACK_SP, stack_word(0));
}

/* Shift counts mod 32: SHL AX,CL with CL = 33 is a shift by 1 on the 286. */
static void test_shift_count_masked(void)
{
    static const uint8_t code[] = {0xD3, 0xE0, 0xC1, 0xE3, 0x21};   /* SHL AX,CL; SHL BX,33 */
    load(code, sizeof code);
    c.r[REG_AX] = 0x0001u;
    c.r[REG_BX] = 0x0001u;
    c.r[REG_CX] = 33u;
    cpu_step(&c);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x0002u, c.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(0x0002u, c.r[REG_BX]);
}

/* Invalid opcodes raise #6 with the address of the first prefix pushed. */
static void test_invalid_opcode(void)
{
    static const uint8_t code[] = {0x2E, 0x63, 0xC0};   /* CS: ARPL AX,AX (invalid in real mode) */
    load(code, sizeof code);
    cpu_step(&c);
    assert_exception(CODE_IP);
    static const uint8_t codes[][3] = {
        {0x8E, 0xC8, 0x90},   /* MOV CS,AX */
        {0x8D, 0xC0, 0x90},   /* LEA AX,AX */
        {0x8F, 0xC8, 0x90},   /* POP r/m16 with reg 1 */
        {0x0F, 0x04, 0x90},   /* STOREALL - not emulated */
        {0xFF, 0xF8, 0x90},   /* FF /7 */
    };
    for (size_t i = 0; i < sizeof codes / sizeof codes[0]; i++) {
        load(codes[i], 3);
        cpu_step(&c);
        assert_exception(CODE_IP);
    }
}

/* Divide error: the pushed IP is the DIV's own (with its prefix). */
static void test_divide_error_is_fault(void)
{
    static const uint8_t code[] = {0x2E, 0xF6, 0xF3};   /* CS: DIV BL */
    load(code, sizeof code);
    c.r[REG_AX] = 0x1234u;
    c.r[REG_BX] = 0u;
    cpu_step(&c);
    assert_exception(CODE_IP);
    TEST_ASSERT_EQUAL_HEX16(0x1234u, c.r[REG_AX]);
}

/* AAM 0: #0 at the AAM itself. */
static void test_aam0_fault(void)
{
    static const uint8_t code[] = {0xD4, 0x00};
    load(code, sizeof code);
    c.r[REG_AX] = 0x0055u;
    cpu_step(&c);
    assert_exception(CODE_IP);
}

/* IDIV: the quotient -128 fits on the 286. */
static void test_idiv_minus_128(void)
{
    static const uint8_t code[] = {0xF6, 0xFB};   /* IDIV BL */
    load(code, sizeof code);
    c.r[REG_AX] = 0xFF00u;   /* -256 */
    c.r[REG_BX] = 0x0002u;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(CODE_CS, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0080u, c.r[REG_AX]);   /* AL = -128, AH = 0 */
}

/* A word at offset FFFF: #13 on the 286 (nothing written). */
static void test_word_at_ffff(void)
{
    static const uint8_t code[] = {0xA3, 0xFF, 0xFF};   /* MOV [FFFF],AX */
    load(code, sizeof code);
    c.r[REG_AX] = 0xBEEFu;
    cpu_step(&c);
    assert_exception(CODE_IP);
    TEST_ASSERT_EQUAL_HEX8(0x00, mem[0x40000u + 0xFFFFu]);
    TEST_ASSERT_EQUAL_HEX8(0x00, mem[0x40000u]);
}

/* More than 10 bytes (here 6 prefixes + a 5-byte MOV): #13 before anything is executed. */
static void test_instruction_too_long(void)
{
    static const uint8_t code[] = {0x26, 0x26, 0x26, 0x26, 0x26, 0x26, 0xC7, 0x06, 0x00, 0x00, 0x34, 0x12};
    load(code, sizeof code);
    cpu_step(&c);
    assert_exception(CODE_IP);
    TEST_ASSERT_EQUAL_HEX8(0x00, mem[0x50000u]);
    /* 10 bytes are fine */
    load(code + 2, sizeof code - 2);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(CODE_CS, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX8(0x34, mem[0x50000u]);
}

/* BOUND out of range: #5 with the BOUND's address. */
static void test_bound_fault(void)
{
    static const uint8_t code[] = {0x62, 0x06, 0x00, 0x00};   /* BOUND AX,[0000] */
    load(code, sizeof code);
    mem[0x40000u] = 0x10;   /* lower 0010, upper 0020 */
    mem[0x40002u] = 0x20;
    c.r[REG_AX] = 0x0030u;
    cpu_step(&c);
    assert_exception(CODE_IP);
}

/* REP MOVSW faulting on its write: SI, DI and CX already updated - CX twice (SST 286 corpus). */
static void test_rep_movsw_fault_state(void)
{
    static const uint8_t code[] = {0xF3, 0xA5};
    load(code, sizeof code);
    c.r[REG_SI] = 0x0010u;
    c.r[REG_DI] = 0xFFFFu;
    c.r[REG_CX] = 5u;
    cpu_step(&c);
    assert_exception(CODE_IP);
    TEST_ASSERT_EQUAL_HEX16(0x0012u, c.r[REG_SI]);
    TEST_ASSERT_EQUAL_HEX16(0x0001u, c.r[REG_DI]);
    TEST_ASSERT_EQUAL_HEX16(3u, c.r[REG_CX]);
}

/* AAA adjusts the whole AX (00FF -> 0205). */
static void test_aaa_ax(void)
{
    static const uint8_t code[] = {0x37};
    load(code, sizeof code);
    c.r[REG_AX] = 0x00FFu;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x0205u, c.r[REG_AX]);
}

/* ENTER takes the nesting level mod 32: level 32 behaves like level 0. */
static void test_enter_level_mod32(void)
{
    static const uint8_t code[] = {0xC8, 0x04, 0x00, 0x20};   /* ENTER 4,32 */
    load(code, sizeof code);
    c.r[REG_BP] = 0x1234u;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(STACK_SP - 2u, c.r[REG_BP]);
    TEST_ASSERT_EQUAL_HEX16(STACK_SP - 6u, c.r[REG_SP]);
}

/* 0F system instructions: SMSW, LMSW (PE sticky), CLTS, SIDT/LIDT - LIDT relocates the real-mode vector table. */
static void test_0f_system(void)
{
    static const uint8_t code[] = {
        0x0F, 0x01, 0xE0,         /* SMSW AX */
        0x0F, 0x01, 0xF3,         /* LMSW BX */
        0x0F, 0x01, 0xE1,         /* SMSW CX */
        0x0F, 0x06,               /* CLTS */
        0x0F, 0x01, 0xE2,         /* SMSW DX */
        0x0F, 0x01, 0x0E, 0x00, 0x00,   /* SIDT [0000] */
        0x0F, 0x01, 0x1E, 0x10, 0x00,   /* LIDT [0010] */
        0xCD, 0x00,               /* INT 0 */
    };
    load(code, sizeof code);
    c.r[REG_BX] = 0x000Eu;   /* MP, EM, TS - not PE: INT 0 below goes through the real-mode table */
    for (int i = 0; i < 4; i++)
        cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(CPU_286_MSW_RESET, c.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(0xFFFEu, c.r[REG_CX]);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0xFFF6u, c.r[REG_DX]);   /* TS cleared */
    cpu_step(&c);
    static const uint8_t idtr[] = {0xFF, 0x03, 0x00, 0x00, 0x00, 0xFF};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(idtr, &mem[0x40000u], sizeof idtr);
    /* new table at 060000: vector 0 -> 7000:0000 */
    static const uint8_t newidtr[] = {0xFF, 0x03, 0x00, 0x00, 0x06, 0x00};
    memcpy(&mem[0x40010u], newidtr, sizeof newidtr);
    mem[0x60002u] = 0x00;
    mem[0x60003u] = 0x70;
    cpu_step(&c);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x7000u, c.sreg[SEG_CS]);
}

/* ESC with MSW.EM set: #7; without: a word read of the memory operand (offset FFFF -> #13). */
static void test_esc(void)
{
    static const uint8_t code[] = {0x0F, 0x01, 0xF0, 0xD8, 0x06, 0x00, 0x00};   /* LMSW AX; ESC [0000] */
    load(code, sizeof code);
    c.r[REG_AX] = 0x0004u;   /* EM */
    cpu_step(&c);
    cpu_step(&c);
    assert_exception(CODE_IP + 3u);
    static const uint8_t code2[] = {0xD8, 0x06, 0xFF, 0xFF};   /* ESC [FFFF] */
    load(code2, sizeof code2);
    cpu_step(&c);
    assert_exception(CODE_IP);
}

/* A20: off (the default) wraps FFFF:0010 to 00000; on it reaches 100000. */
static void test_a20(void)
{
    static const uint8_t code[] = {0x26, 0xA2, 0x10, 0x00};   /* MOV ES:[0010],AL */
    load(code, sizeof code);
    cpu_set_sreg(&c, SEG_ES, 0xFFFFu);
    c.r[REG_AX] = 0x00AAu;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX8(0xAA, mem[0x00000u]);
    TEST_ASSERT_EQUAL_HEX8(0x00, mem[0x100000u]);
    load(code, sizeof code);
    cpu_set_a20(&c, true);
    cpu_set_sreg(&c, SEG_ES, 0xFFFFu);
    c.r[REG_AX] = 0x00AAu;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX8(0xAA, mem[0x100000u]);
    TEST_ASSERT_EQUAL_HEX8(0x00, mem[0x00000u]);
}

/* cpu_run goes on after a fault in the middle of a budget: the handler (HLT) is reached in the same call, the
 * cycles before the fault are counted. */
static void test_run_continues_after_fault(void)
{
    static const uint8_t code[] = {0x90, 0x90, 0x63, 0xC0};   /* NOP; NOP; invalid */
    load(code, sizeof code);
    uint32_t cycles = cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(CODE_IP + 2u, stack_word(0));
    TEST_ASSERT_TRUE(cycles >= 2u * cpu_cycles(&c, 0x90, false) + CPU_CYCLES_INTERRUPT_ACK);
    TEST_ASSERT_TRUE(c.fault_jmp == NULL);
}

/* Exception delivery with an error code (protected-mode #8/#10-#13 - nothing raises one in real mode yet): the
 * code is pushed after the return frame; without a code the frame is the plain interrupt frame. */
static void test_deliver_exception_error_code(void)
{
    static const uint8_t code[] = {0x90};
    load(code, sizeof code);
    c.ip = 0x1234u;
    cpu_deliver_exception(&c, CPU_EXC_GP, true, 0xABCDu);
    TEST_ASSERT_EQUAL_HEX16(HANDLER_CS, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(STACK_SP - 8u, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX16(0xABCDu, stack_word(0));
    TEST_ASSERT_EQUAL_HEX16(0x1234u, stack_word(1));
    TEST_ASSERT_EQUAL_HEX16(CODE_CS, stack_word(2));
    TEST_ASSERT_EQUAL_HEX16(FLAGS_286_FIXED, stack_word(3));
    load(code, sizeof code);
    c.ip = 0x1234u;
    cpu_deliver_exception(&c, CPU_EXC_UD, false, 0xABCDu);
    TEST_ASSERT_EQUAL_HEX16(STACK_SP - 6u, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX16(0x1234u, stack_word(0));
}

/* Segment registers set from outside the core go through cpu_set_sreg (real-mode meaning). */
static void test_set_sreg(void)
{
    static const uint8_t code[] = {0x26, 0xA2, 0x00, 0x00};   /* MOV ES:[0000],AL */
    load(code, sizeof code);
    cpu_set_sreg(&c, SEG_ES, 0x6000u);
    c.r[REG_AX] = 0x0055u;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x6000u, c.sreg[SEG_ES]);
    TEST_ASSERT_EQUAL_HEX8(0x55, mem[0x60000u]);
}

/* The segment cache follows every segment register load in real mode - reset, MOV/POP sreg, LES/LDS, far
 * transfers, interrupts - with base = value * 16, limit FFFF and the real-mode access rights. */
static void assert_seg_cache(int seg, uint16_t value)
{
    TEST_ASSERT_EQUAL_HEX16(value, c.sreg[seg]);
    TEST_ASSERT_EQUAL_HEX32((uint32_t)value << 4, c.seg_base[seg]);
    TEST_ASSERT_EQUAL_HEX32((uint32_t)value << 4, cpu_seg_base(&c, seg));
    TEST_ASSERT_EQUAL_HEX16(0xFFFFu, c.seg_limit[seg]);
    TEST_ASSERT_EQUAL_HEX8(seg == SEG_CS ? CPU_SEG_RIGHTS_CODE : CPU_SEG_RIGHTS_DATA, c.seg_rights[seg]);
}

static void test_segment_cache_real_mode(void)
{
    {
        static const uint8_t code[] = {
            0x8E, 0xD8,               /* MOV DS,AX */
            0x07,                     /* POP ES */
            0xC4, 0x36, 0x00, 0x00,   /* LES SI,[0000] */
            0x9A, 0x00, 0x00, 0x00, 0x70,   /* CALL 7000:0000 */
        };
        load(code, sizeof code);
        cpu_reset(&c);
        assert_seg_cache(SEG_CS, 0xFFFFu);
        assert_seg_cache(SEG_DS, 0x0000u);
        load(code, sizeof code);
        c.r[REG_AX] = 0x1234u;
        mem[STACK_SS * 16u + STACK_SP] = 0x78;       /* word popped into ES */
        mem[STACK_SS * 16u + STACK_SP + 1u] = 0x56;
        cpu_step(&c);
        assert_seg_cache(SEG_DS, 0x1234u);
        cpu_step(&c);
        assert_seg_cache(SEG_ES, 0x5678u);
        mem[0x12340u + 2u] = 0xCD;                   /* LES: ES = ABCD from DS:0002 */
        mem[0x12340u + 3u] = 0xAB;
        cpu_step(&c);
        assert_seg_cache(SEG_ES, 0xABCDu);
        cpu_step(&c);
        assert_seg_cache(SEG_CS, 0x7000u);
        /* the address really comes from the cache: what the next fetch reads is at 70000 */
        TEST_ASSERT_EQUAL_HEX32(0x70000u, cpu_linear(&c, SEG_CS, c.ip));
    }
}

/* LOADALL (0F05) - the 102-byte image at physical 000800h. */
static void la_put16(unsigned off, uint16_t v)
{
    mem[0x800u + off] = (uint8_t)v;
    mem[0x800u + off + 1u] = (uint8_t)(v >> 8);
}

static void la_put_cache(unsigned off, uint32_t base, uint8_t rights, uint16_t limit)
{
    mem[0x800u + off] = (uint8_t)base;
    mem[0x800u + off + 1u] = (uint8_t)(base >> 8);
    mem[0x800u + off + 2u] = (uint8_t)(base >> 16);
    mem[0x800u + off + 3u] = rights;
    la_put16(off + 4u, limit);
}

/* A LOADALL image: registers 1111..8888, segment values that do not match their cache bases (unreal mode), CS cache at
 * 30000 with IP 0010; returns after the LOADALL step. */
static void run_loadall(uint32_t ds_base)
{
    static const uint8_t code[] = {0x0F, 0x05};
    load(code, sizeof code);
    la_put16(0x06u, 0x000Eu);              /* MSW: MP, EM, TS (PE stays 0) */
    la_put16(0x16u, 0x0028u);              /* TR */
    la_put16(0x18u, 0x0ED7u);              /* FLAGS (no TF: the trap would fire after the next step) */
    la_put16(0x1Au, 0x0010u);              /* IP */
    la_put16(0x1Cu, 0x0030u);              /* LDTR */
    la_put16(0x1Eu, 0x1234u);              /* DS */
    la_put16(0x20u, 0x2345u);              /* SS */
    la_put16(0x22u, 0x3456u);              /* CS */
    la_put16(0x24u, 0x4567u);              /* ES */
    for (unsigned i = 0; i < 8u; i++)       /* DI SI BP SP BX DX CX AX */
        la_put16(0x26u + 2u * i, (uint16_t)(0x1111u * (i + 1u)));
    la_put_cache(0x36u, 0x050000u, 0x93u, 0xFFFFu);   /* ES */
    la_put_cache(0x3Cu, 0x030000u, 0x9Bu, 0xFFFFu);   /* CS */
    la_put_cache(0x42u, 0x060000u, 0x93u, 0xFFFFu);   /* SS */
    la_put_cache(0x48u, ds_base, 0x93u, 0x0FFFu);     /* DS: limit 0FFF */
    la_put_cache(0x4Eu, 0x0A0000u, 0x00u, 0x0017u);   /* GDTR */
    la_put_cache(0x54u, 0x0B0000u, 0x82u, 0x0027u);   /* LDT cache */
    la_put_cache(0x5Au, 0x0C0000u, 0x00u, 0x07FFu);   /* IDTR */
    la_put_cache(0x60u, 0x0D0000u, 0x83u, 0x002Bu);   /* TSS cache */
    cpu_step(&c);
}

static void test_loadall(void)
{
    run_loadall(0x070000u);
    TEST_ASSERT_EQUAL_HEX16(0xFFFEu, c.msw);
    TEST_ASSERT_EQUAL_HEX16(0x0028u, c.tr);
    TEST_ASSERT_EQUAL_HEX16(0x0030u, c.ldtr);
    TEST_ASSERT_EQUAL_HEX16(0x0ED7u, c.flags);
    TEST_ASSERT_EQUAL_HEX16(0x0010u, c.ip);
    static const int order[8] = {REG_DI, REG_SI, REG_BP, REG_SP, REG_BX, REG_DX, REG_CX, REG_AX};
    for (unsigned i = 0; i < 8u; i++)
        TEST_ASSERT_EQUAL_HEX16(0x1111u * (i + 1u), c.r[order[i]]);
    TEST_ASSERT_EQUAL_HEX16(0x1234u, c.sreg[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX16(0x3456u, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX32(0x070000u, c.seg_base[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX16(0x0FFFu, c.seg_limit[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX32(0x030000u, c.seg_base[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX8(0x9Bu, c.seg_rights[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX32(0x050000u, c.seg_base[SEG_ES]);
    TEST_ASSERT_EQUAL_HEX32(0x060000u, c.seg_base[SEG_SS]);
    TEST_ASSERT_EQUAL_HEX32(0x0A0000u, c.gdtr_base);
    TEST_ASSERT_EQUAL_HEX16(0x0017u, c.gdtr_limit);
    TEST_ASSERT_EQUAL_HEX32(0x0B0000u, c.ldt_base);
    TEST_ASSERT_EQUAL_HEX8(0x82u, c.ldt_rights);
    TEST_ASSERT_EQUAL_HEX16(0x0027u, c.ldt_limit);
    TEST_ASSERT_EQUAL_HEX32(0x0C0000u, c.idtr_base);
    TEST_ASSERT_EQUAL_HEX16(0x07FFu, c.idtr_limit);
    TEST_ASSERT_EQUAL_HEX32(0x0D0000u, c.tss_base);
    TEST_ASSERT_EQUAL_HEX8(0x83u, c.tss_rights);
    TEST_ASSERT_EQUAL_HEX16(0x002Bu, c.tss_limit);
}

/* Unreal mode: the next instruction is fetched from the CS cache base, data come from the DS cache base - not from
 * value * 16; a later MOV DS in real mode only changes the base, the LOADALL limit stays. */
static void test_loadall_unreal_mode(void)
{
    run_loadall(0x070000u);
    static const uint8_t next[] = {0xA0, 0x05, 0x00, 0x8E, 0xD9};   /* MOV AL,[0005]; MOV DS,CX */
    memcpy(&mem[0x030010u], next, sizeof next);
    mem[0x070005u] = 0x5Au;
    mem[0x12340u + 5u] = 0xEEu;   /* where value * 16 would point */
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX8(0x5Au, (uint8_t)c.r[REG_AX]);
    cpu_step(&c);   /* CX = 7777 from the image */
    TEST_ASSERT_EQUAL_HEX16(0x7777u, c.sreg[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX32(0x077770u, c.seg_base[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX16(0x0FFFu, c.seg_limit[SEG_DS]);
}

/* Above 1 MB: with A20 enabled a LOADALL base of 150000 is reached (HIMEM's use); with A20 off (the default policy) the
 * address wraps at 1 MB. */
static void test_loadall_above_1mb(void)
{
    run_loadall(0x150000u);
    cpu_set_a20(&c, true);
    static const uint8_t next[] = {0xA0, 0x05, 0x00};
    memcpy(&mem[0x030010u], next, sizeof next);
    mem[0x150005u] = 0xA5u;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX8(0xA5u, (uint8_t)c.r[REG_AX]);
}

/* The register fast path of alu_rm (00-3B), D0-D3 and C0/C1 against the memory form of the
 * same operations. Five instructions run once with a register r/m operand and once with r/m = [bx] (mod 00,
 * rm 111, DS:BX = 4000:0290); before each memory step the test stores the register the register form uses as r/m
 * into [bx], afterwards it loads [bx] back into that register, so both runs must reach the same state. Each step
 * also checks the cycle count: register form = cycles[0][op] (the fast path must not set mem_operand), memory
 * form = cycles[1][op]. */
static void test_alu_shift_reg_forms_cycles_and_flags(void)
{
    static const uint8_t code_reg[] = {
        0x03, 0xC2,         /* add ax,dx      (mod 3, reg AX, rm DX) */
        0x12, 0xE3,         /* adc ah,bl      (mod 3, reg AH, rm BL) */
        0xD3, 0xD2,         /* rcl dx,cl      (mod 3, reg 2 = RCL, rm DX) */
        0xC1, 0xCA, 0x07,   /* ror dx,7       (mod 3, reg 1 = ROR, rm DX) */
        0xD0, 0xE4,         /* shl ah,1       (mod 3, reg 4 = SHL, rm AH) */
    };
    static const uint8_t code_mem[] = {
        0x03, 0x07,         /* add ax,[bx]           (mod 0, reg AX, rm 7 = [bx]) */
        0x12, 0x27,         /* adc ah,[bx]           (mod 0, reg AH, rm 7) */
        0xD3, 0x17,         /* rcl word [bx],cl      (mod 0, reg 2, rm 7) */
        0xC1, 0x0F, 0x07,   /* ror word [bx],7       (mod 0, reg 1, rm 7) */
        0xD0, 0x27,         /* shl byte [bx],1       (mod 0, reg 4, rm 7) */
    };
    /* r/m register of each step: 8-bit index (cpu_reg8 order) or -1 - 16-bit DX */
    static const int rm8[5] = {-1, 3 /* BL */, -1, -1, 4 /* AH */};
    static const uint8_t opc[5] = {0x03, 0x12, 0xD3, 0xC1, 0xD0};
    static const uint16_t exp_ax[5] = {0x7235, 0x0235, 0x0235, 0x0235, 0x0435};
    static const uint16_t exp_dx[5] = {0x6001, 0x6001, 0x000D, 0x1A00, 0x1A00};
    static const uint16_t exp_fl[5] = {0x0004, 0x0001, 0x0801, 0x0000, 0x0000};   /* & (CF PF AF ZF SF OF) */
    const uint16_t arith = 0x08D5u;
    const uint32_t bx_lin = 0x40000u + 0x0290u;

    for (int form = 0; form < 2; form++) {
        if (form == 0)
            load(code_reg, sizeof code_reg);
        else
            load(code_mem, sizeof code_mem);
        c.r[REG_AX] = 0x1234u;
        c.r[REG_BX] = 0x0290u;
        c.r[REG_CX] = 0x0003u;
        c.r[REG_DX] = 0x6001u;
        for (int i = 0; i < 5; i++) {
            if (form == 1) {
                if (rm8[i] < 0)
                    wr16(NULL, bx_lin, c.r[REG_DX]);
                else
                    mem[bx_lin] = cpu_reg8(&c, rm8[i]);
            }
            uint32_t k = cpu_step(&c);
            if (form == 1) {
                if (rm8[i] < 0)
                    c.r[REG_DX] = rd16(NULL, bx_lin);
                else
                    cpu_set_reg8(&c, rm8[i], mem[bx_lin]);
            }
            TEST_ASSERT_EQUAL_UINT32(c.cycles[form][opc[i]], k);
            TEST_ASSERT_EQUAL_HEX16(exp_ax[i], c.r[REG_AX]);
            TEST_ASSERT_EQUAL_HEX16(exp_dx[i], c.r[REG_DX]);
            TEST_ASSERT_EQUAL_HEX16(0x0290u, c.r[REG_BX]);
            TEST_ASSERT_EQUAL_HEX16(0x0003u, c.r[REG_CX]);
            TEST_ASSERT_EQUAL_HEX16(exp_fl[i], c.flags & arith);
        }
        TEST_ASSERT_EQUAL_HEX16(CODE_IP + sizeof code_reg, c.ip);
    }
}

void run_cpu_286_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_flags_high_bits);
    RUN_TEST(test_push_sp);
    RUN_TEST(test_shift_count_masked);
    RUN_TEST(test_invalid_opcode);
    RUN_TEST(test_divide_error_is_fault);
    RUN_TEST(test_aam0_fault);
    RUN_TEST(test_idiv_minus_128);
    RUN_TEST(test_word_at_ffff);
    RUN_TEST(test_instruction_too_long);
    RUN_TEST(test_bound_fault);
    RUN_TEST(test_rep_movsw_fault_state);
    RUN_TEST(test_aaa_ax);
    RUN_TEST(test_enter_level_mod32);
    RUN_TEST(test_0f_system);
    RUN_TEST(test_esc);
    RUN_TEST(test_a20);
    RUN_TEST(test_run_continues_after_fault);
    RUN_TEST(test_deliver_exception_error_code);
    RUN_TEST(test_set_sreg);
    RUN_TEST(test_segment_cache_real_mode);
    RUN_TEST(test_loadall);
    RUN_TEST(test_loadall_unreal_mode);
    RUN_TEST(test_loadall_above_1mb);
    RUN_TEST(test_alu_shift_reg_forms_cycles_and_flags);
}
