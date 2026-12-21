/* test/unit/test_cpu_286_pm.c - 80286 protected mode.
 * Step 3a: entering protected mode, descriptor tables, SLDT/STR/LLDT/LTR/VERR/VERW, LAR/LSL, ARPL. Step 3b: segment
 * register loads with protection checks, far transfers at the same privilege level. Step 4: limit and rights on every
 * access (data, stack, code fetch). Step 5a: IOPL/NT in FLAGS, IOPL-sensitive and privileged instructions. Step 5b:
 * call gates, calls to an inner and returns to an outer level. Step 5c: interrupts and exceptions through the IDT.
 * Step 6: task switches. Step 7: exception classes, double fault, shutdown.
 * Every test builds its own GDT/LDT/IDT by hand (no SingleStepTests exist for the protected mode).
 *
 * Layout: code at 1000:0100, stack 3000:1000, DS = 4000 (GDTR image at DS:0000), GDT at 80000, LDT at 81000, TSS at
 * 82000, IDT at 83000. Every IDT entry v is an interrupt gate (DPL 0) to SEL_HANDLER:v*16 - a conforming code
 * segment at 20000, so a fault is handled at the current privilege level, on the current stack - with a HLT there:
 * CS:IP tells which exception was raised, the error code is on top of the stack. The real-mode tests use the vector
 * table: vector v -> (2000+v):0000, the same HLTs. */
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
static uint8_t inta_vector = 0x08;   /* what the interrupt acknowledge returns */
static uint8_t inta(void *ctx) { (void)ctx; return inta_vector; }
static const cpu_bus_t BUS = {NULL, rd8, wr8, rd16, wr16, in8, out8, in16, out16, inta, NULL, NULL};
/* the same with a code window over the whole memory (cpu_fetch_begin's fast path) */
static const uint8_t *fetch_window(void *ctx, uint32_t lin, uint32_t *avail)
{
    (void)ctx;
    *avail = MEM_SIZE - lin;
    return &mem[lin];
}
static const cpu_bus_t BUS_WIN = {NULL, rd8, wr8, rd16, wr16, in8, out8, in16, out16, inta, fetch_window, NULL};
static cpu_t c;

#define CODE_CS 0x1000u
#define CODE_IP 0x0100u
#define STACK_SS 0x3000u
#define STACK_SP 0x1000u
#define GDT 0x80000u
#define LDT 0x81000u
#define TSS 0x82000u
#define IDT 0x83000u
#define TSS2 0x82100u

/* GDT selectors of the test table */
enum {
    SEL_DATA = 0x08,      /* data, base 60000, limit FFFF, writable, DPL 0 */
    SEL_CODE = 0x10,      /* code, readable, DPL 0 */
    SEL_LDT = 0x18,       /* LDT at 81000, limit 000F */
    SEL_TSS = 0x20,       /* available 286 TSS at 82000, limit 002B */
    SEL_DATA3 = 0x28,     /* data, DPL 3 */
    SEL_LDT_NP = 0x30,    /* LDT, not present */
    SEL_GATE = 0x38,      /* call gate, DPL 0 -> SEL_CODE:0300, no parameters */
    SEL_RO = 0x40,        /* data, read-only */
    SEL_XO = 0x48,        /* code, execute-only */
    SEL_CONF = 0x50,      /* conforming code, readable, DPL 0 */
    SEL_DATA_NP = 0x58,   /* data, writable, not present */
    SEL_CODE3 = 0x60,     /* code, readable, DPL 3 */
    SEL_STACK = 0x68,     /* data, writable, base 30000 (the real-mode stack) */
    SEL_CODE_NP = 0x70,   /* code, not present */
    SEL_CONF3 = 0x78,     /* conforming code, DPL 3 */
    SEL_SMALL = 0x80,     /* data, writable, base 60000, limit 00FF */
    SEL_STACK_SMALL = 0x88,   /* data, writable, base 30000, limit 0FFF */
    SEL_EXPDOWN = 0x90,   /* data, writable, expand-down, base 60000, limit 0FFF (valid: 1000-FFFF) */
    SEL_CODE_SMALL = 0x98,    /* code, readable, base 10000, limit 0205 */
    SEL_GATE3_IN = 0xA0,  /* call gate, DPL 3 -> SEL_CODE:0300 (ring 0), 2 parameter words */
    SEL_GATE3_SAME = 0xA8,    /* call gate, DPL 3 -> SEL_CODE3:0300 */
    SEL_GATE_NP = 0xB0,   /* call gate, DPL 3, not present */
    SEL_GATE3_CONF = 0xB8,    /* call gate, DPL 3 -> SEL_CONF:0300 (conforming: no level change) */
    SEL_TASKGATE = 0xC0,  /* task gate, DPL 0 -> SEL_TSS2 */
    SEL_GATE_FAR = 0xC8,  /* call gate, DPL 0 -> SEL_CODE_SMALL:0300 (beyond its limit) */
    SEL_HANDLER = 0xD0,   /* conforming code, DPL 0, base 20000: the exception handlers (see the header) */
    SEL_TSS2 = 0xD8,      /* available 286 TSS at 82100, limit 002B, DPL 0 (task 2, see tss2_init) */
    SEL_TASKGATE3 = 0xE0, /* task gate, DPL 3 -> SEL_TSS2 */
    GDT_LIMIT = 0xE7,
    SEL_LDT_DATA = 0x0C,  /* LDT entry 1 (TI = 1): data, base 70000 */
};

static void put_desc(uint32_t table, unsigned index, uint32_t base, uint16_t limit, uint8_t rights)
{
    uint8_t *d = &mem[table + index * 8u];
    d[0] = (uint8_t)limit;
    d[1] = (uint8_t)(limit >> 8);
    d[2] = (uint8_t)base;
    d[3] = (uint8_t)(base >> 8);
    d[4] = (uint8_t)(base >> 16);
    d[5] = rights;
    d[6] = 0;
    d[7] = 0;
}

static void put_gate(unsigned index, uint16_t sel, uint16_t off, uint8_t words, uint8_t rights)
{
    uint8_t *d = &mem[GDT + index * 8u];
    d[0] = (uint8_t)off;
    d[1] = (uint8_t)(off >> 8);
    d[2] = (uint8_t)sel;
    d[3] = (uint8_t)(sel >> 8);
    d[4] = words;
    d[5] = rights;
    d[6] = 0;
    d[7] = 0;
}

static void put_idt(unsigned v, uint16_t sel, uint16_t off, uint8_t rights)
{
    uint8_t *d = &mem[IDT + v * 8u];
    d[0] = (uint8_t)off;
    d[1] = (uint8_t)(off >> 8);
    d[2] = (uint8_t)sel;
    d[3] = (uint8_t)(sel >> 8);
    d[4] = 0;
    d[5] = rights;
    d[6] = 0;
    d[7] = 0;
}

static void build_tables(void)
{
    put_desc(GDT, 1, 0x060000u, 0xFFFFu, 0x92u);
    put_desc(GDT, 2, 0x010000u, 0xFFFFu, 0x9Au);
    put_desc(GDT, 3, LDT, 0x000Fu, 0x82u);
    put_desc(GDT, 4, TSS, 0x002Bu, 0x81u);
    put_desc(GDT, 5, 0x060000u, 0xFFFFu, 0xF2u);
    put_desc(GDT, 6, LDT, 0x000Fu, 0x02u);
    put_gate(7, SEL_CODE, 0x0300u, 0u, 0x84u);
    put_desc(GDT, 8, 0x060000u, 0xFFFFu, 0x90u);
    put_desc(GDT, 9, 0x010000u, 0xFFFFu, 0x98u);
    put_desc(GDT, 10, 0x010000u, 0xFFFFu, 0x9Eu);
    put_desc(GDT, 11, 0x060000u, 0xFFFFu, 0x12u);
    put_desc(GDT, 12, 0x010000u, 0xFFFFu, 0xFAu);
    put_desc(GDT, 13, 0x030000u, 0xFFFFu, 0x92u);
    put_desc(GDT, 14, 0x010000u, 0xFFFFu, 0x1Au);
    put_desc(GDT, 15, 0x010000u, 0xFFFFu, 0xFEu);
    put_desc(GDT, 16, 0x060000u, 0x00FFu, 0x92u);
    put_desc(GDT, 17, 0x030000u, 0x0FFFu, 0x92u);
    put_desc(GDT, 18, 0x060000u, 0x0FFFu, 0x96u);
    put_desc(GDT, 19, 0x010000u, 0x0205u, 0x9Au);
    put_gate(20, SEL_CODE, 0x0300u, 2u, 0xE4u);
    put_gate(21, SEL_CODE3, 0x0300u, 0u, 0xE4u);
    put_gate(22, SEL_CODE, 0x0300u, 0u, 0x64u);
    put_gate(23, SEL_CONF, 0x0300u, 0u, 0xE4u);
    put_gate(24, SEL_TSS2, 0x0000u, 0u, 0x85u);
    put_gate(25, SEL_CODE_SMALL, 0x0300u, 0u, 0x84u);
    put_desc(GDT, 26, 0x020000u, 0xFFFFu, 0x9Eu);
    put_desc(GDT, 27, TSS2, 0x002Bu, 0x81u);
    put_gate(28, SEL_TSS2, 0x0000u, 0u, 0xE5u);
    for (unsigned v = 0; v < 256u; v++)   /* IDT: interrupt gates SEL_HANDLER:v*16, DPL 0 */
        put_idt(v, SEL_HANDLER, (uint16_t)(v * 16u), 0x86u);
    mem[TSS + 2u] = 0x00;   /* SP0 = 0800, SS0 = SEL_STACK (ring-0 stack for the inner calls) */
    mem[TSS + 3u] = 0x08;
    mem[TSS + 4u] = SEL_STACK;
    put_desc(LDT, 1, 0x070000u, 0xFFFFu, 0x92u);
}

/* Loads `code` behind a protected-mode entry prologue and runs the prologue:
 *   LGDT [0000] (image at 40000: limit GDT_LIMIT, base 80000) ; MOV AX,1 ; LMSW AX */
static void pm_load(const uint8_t *code, size_t n)
{
    static const uint8_t prologue[] = {0x0F, 0x01, 0x16, 0x00, 0x00, 0xB8, 0x01, 0x00, 0x0F, 0x01, 0xF0};
    memset(mem, 0, sizeof mem);
    for (unsigned v = 0; v < 256u; v++) {   /* vector v -> (2000+v):0000 */
        mem[v * 4u + 2u] = (uint8_t)(0x2000u + v);
        mem[v * 4u + 3u] = (uint8_t)((0x2000u + v) >> 8);
        mem[(0x2000u + v) * 16u] = 0xF4;
    }
    build_tables();
    mem[0x40000u] = GDT_LIMIT;                      /* GDTR image: limit, base 24 bit (little endian) */
    mem[0x40002u] = (uint8_t)GDT;
    mem[0x40003u] = (uint8_t)(GDT >> 8);
    mem[0x40004u] = (uint8_t)(GDT >> 16);
    cpu_init(&c, &BUS);
    cpu_set_a20(&c, true);
    cpu_set_sreg(&c, SEG_CS, CODE_CS);
    c.ip = CODE_IP;
    cpu_set_sreg(&c, SEG_SS, STACK_SS);
    c.r[REG_SP] = STACK_SP;
    cpu_set_sreg(&c, SEG_DS, 0x4000u);
    uint32_t at = CODE_CS * 16u + CODE_IP;
    memcpy(&mem[at], prologue, sizeof prologue);
    memcpy(&mem[at + sizeof prologue], code, n);
    for (int i = 0; i < 3; i++)
        cpu_step(&c);
    TEST_ASSERT_TRUE(cpu_286_pm(&c));
    c.tr = SEL_TSS;   /* as after LTR (the tests of LTR itself do not depend on it) */
    c.tss_base = TSS;
    c.tss_limit = 0x002Bu;
    c.tss_rights = 0x83u;
    c.idtr_base = IDT;   /* as after LIDT */
    c.idtr_limit = 0x07FFu;
}

static uint16_t stack_word(unsigned i)
{
    uint32_t a = c.seg_base[SEG_SS] + (uint16_t)(c.r[REG_SP] + 2u * i);
    return (uint16_t)(mem[a] | mem[a + 1u] << 8);
}

/* the instruction behind the prologue starts at this IP */
#define BODY_IP (CODE_IP + 11u)

/* Fault delivered through the IDT (see the header): vector, error code, IP of the instruction. */
static void assert_fault(uint8_t vector, uint16_t code, uint16_t ip)
{
    TEST_ASSERT_EQUAL_HEX16(SEL_HANDLER, c.sreg[SEG_CS] & 0xFFFCu);
    TEST_ASSERT_EQUAL_HEX16_MESSAGE(vector * 16u, c.ip, "vector");
    TEST_ASSERT_EQUAL_HEX16(code, stack_word(0));
    TEST_ASSERT_EQUAL_HEX16(ip, stack_word(1));
}

static bool zf(void) { return (c.flags & FLAG_ZF) != 0u; }

/* Real mode: the protected-mode instructions are invalid (#6). */
static void test_pm_instructions_invalid_in_real_mode(void)
{
    static const uint8_t codes[][3] = {{0x0F, 0x00, 0xC3}, {0x0F, 0x02, 0xD8}, {0x0F, 0x03, 0xD8}, {0x63, 0xD8, 0x90}};
    for (size_t i = 0; i < sizeof codes / sizeof codes[0]; i++) {
        memset(mem, 0, sizeof mem);
        for (unsigned v = 0; v < 256u; v++) {
            mem[v * 4u + 2u] = (uint8_t)(0x2000u + v);
            mem[v * 4u + 3u] = (uint8_t)((0x2000u + v) >> 8);
        }
        cpu_init(&c, &BUS);
        cpu_set_sreg(&c, SEG_CS, CODE_CS);
        c.ip = CODE_IP;
        cpu_set_sreg(&c, SEG_SS, STACK_SS);
        c.r[REG_SP] = STACK_SP;
        memcpy(&mem[CODE_CS * 16u + CODE_IP], codes[i], 3);
        cpu_step(&c);
        TEST_ASSERT_EQUAL_HEX16(0x2000u + CPU_EXC_UD, c.sreg[SEG_CS]);
        TEST_ASSERT_EQUAL_HEX16(CODE_IP, stack_word(0));
    }
}

/* LMSW sets PE; it cannot clear it again (only a reset does). */
static void test_enter_protected_mode(void)
{
    static const uint8_t code[] = {0x31, 0xC0, 0x0F, 0x01, 0xF0, 0x0F, 0x01, 0xE3};   /* XOR AX,AX; LMSW AX; SMSW BX */
    pm_load(code, sizeof code);
    TEST_ASSERT_EQUAL_HEX32(GDT, c.gdtr_base);
    TEST_ASSERT_EQUAL_HEX16(GDT_LIMIT, c.gdtr_limit);
    for (int i = 0; i < 3; i++)
        cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0xFFF1u, c.r[REG_BX]);
    TEST_ASSERT_TRUE(cpu_286_pm(&c));
    TEST_ASSERT_EQUAL_UINT8(0, c.cpl);
    cpu_reset(&c);
    TEST_ASSERT_FALSE(cpu_286_pm(&c));
}

/* LLDT/SLDT and LTR/STR; LTR marks the TSS descriptor busy in memory. */
static void test_lldt_ltr(void)
{
    static const uint8_t code[] = {
        0x0F, 0x00, 0xD0,   /* LLDT AX */
        0x0F, 0x00, 0xC3,   /* SLDT BX */
        0x0F, 0x00, 0xD9,   /* LTR CX */
        0x0F, 0x00, 0xCA,   /* STR DX */
    };
    pm_load(code, sizeof code);
    c.r[REG_AX] = SEL_LDT;
    c.r[REG_CX] = SEL_TSS;
    for (int i = 0; i < 4; i++)
        cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(SEL_LDT, c.ldtr);
    TEST_ASSERT_EQUAL_HEX32(LDT, c.ldt_base);
    TEST_ASSERT_EQUAL_HEX16(0x000Fu, c.ldt_limit);
    TEST_ASSERT_EQUAL_HEX16(SEL_LDT, c.r[REG_BX]);
    TEST_ASSERT_EQUAL_HEX16(SEL_TSS, c.tr);
    TEST_ASSERT_EQUAL_HEX32(TSS, c.tss_base);
    TEST_ASSERT_EQUAL_HEX16(0x002Bu, c.tss_limit);
    TEST_ASSERT_EQUAL_HEX8(0x83u, c.tss_rights);
    TEST_ASSERT_EQUAL_HEX8(0x83u, mem[GDT + 4u * 8u + 5u]);   /* busy written back */
    TEST_ASSERT_EQUAL_HEX16(SEL_TSS, c.r[REG_DX]);
}

/* LLDT/LTR faults: wrong descriptor type or TI = 1 -> #GP(sel), not present -> #NP(sel), beyond the GDT -> #GP(sel),
 * CPL > 0 -> #GP(0); LLDT with a null selector invalidates the LDT. */
static void test_lldt_ltr_faults(void)
{
    static const uint8_t lldt[] = {0x0F, 0x00, 0xD0};
    static const uint8_t ltr[] = {0x0F, 0x00, 0xD8};
    struct { const uint8_t *code; uint16_t sel; uint8_t vec; uint16_t err; } cases[] = {
        {lldt, SEL_DATA, CPU_EXC_GP, SEL_DATA}, {lldt, SEL_LDT_NP, CPU_EXC_NP, SEL_LDT_NP},
        {lldt, SEL_LDT | 4u, CPU_EXC_GP, SEL_LDT | 4u}, {lldt, 0x0100u, CPU_EXC_GP, 0x0100u},
        {ltr, SEL_LDT, CPU_EXC_GP, SEL_LDT}, {ltr, 0x0000u, CPU_EXC_GP, 0x0000u},
        {lldt, (uint16_t)(SEL_DATA | 3u), CPU_EXC_GP, SEL_DATA},   /* the RPL is not part of the error code */
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        pm_load(cases[i].code, 3);
        c.r[REG_AX] = cases[i].sel;
        cpu_step(&c);
        assert_fault(cases[i].vec, cases[i].err, BODY_IP);
    }
    pm_load(lldt, 3);
    c.cpl = 3u;   /* privilege rules proper follow in plan step 5a; the CPL check is already here */
    c.r[REG_AX] = SEL_LDT;
    cpu_step(&c);
    assert_fault(CPU_EXC_GP, 0x0000u, BODY_IP);
    pm_load(lldt, 3);
    c.r[REG_AX] = 0x0000u;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX8(0u, c.ldt_rights);
    TEST_ASSERT_EQUAL_HEX16(BODY_IP + 3u, c.ip);
}

/* LAR/LSL: ZF and the result for valid selectors, ZF = 0 (destination unchanged) otherwise. */
static void test_lar_lsl(void)
{
    static const uint8_t lar[] = {0x0F, 0x02, 0xD8};   /* LAR BX,AX */
    static const uint8_t lsl[] = {0x0F, 0x03, 0xD8};   /* LSL BX,AX */
    struct { const uint8_t *code; uint16_t sel; bool ok; uint16_t result; } cases[] = {
        {lar, SEL_DATA, true, 0x9200u}, {lsl, SEL_DATA, true, 0xFFFFu},
        {lar, SEL_GATE, true, 0x8400u}, {lsl, SEL_GATE, false, 0x5555u},   /* gates: LAR yes, LSL no */
        {lar, SEL_TSS, true, 0x8100u}, {lsl, SEL_TSS, true, 0x002Bu},
        {lar, 0x0000u, false, 0x5555u}, {lar, 0x0100u, false, 0x5555u},     /* null, beyond the GDT */
        {lar, SEL_LDT_DATA, false, 0x5555u},                               /* TI = 1 without an LDT */
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        pm_load(cases[i].code, 3);
        c.r[REG_AX] = cases[i].sel;
        c.r[REG_BX] = 0x5555u;
        cpu_step(&c);
        TEST_ASSERT_EQUAL_MESSAGE(cases[i].ok, zf(), "ZF");
        TEST_ASSERT_EQUAL_HEX16(cases[i].result, c.r[REG_BX]);
    }
    /* privilege: a DPL 0 data segment is not visible at CPL 3, a DPL 3 one is, a conforming code segment always */
    struct { uint16_t sel; bool ok; } priv[] = {{SEL_DATA, false}, {SEL_DATA3, true}, {SEL_CONF, true}};
    for (size_t i = 0; i < sizeof priv / sizeof priv[0]; i++) {
        pm_load(lar, sizeof lar);
        c.cpl = 3u;
        c.r[REG_AX] = (uint16_t)(priv[i].sel | 3u);
        cpu_step(&c);
        TEST_ASSERT_EQUAL(priv[i].ok, zf());
    }
}

/* LAR through the LDT after LLDT. */
static void test_lar_ldt_entry(void)
{
    static const uint8_t code[] = {0x0F, 0x00, 0xD0, 0x0F, 0x02, 0xD9};   /* LLDT AX; LAR BX,CX */
    pm_load(code, sizeof code);
    c.r[REG_AX] = SEL_LDT;
    c.r[REG_CX] = SEL_LDT_DATA;
    cpu_step(&c);
    cpu_step(&c);
    TEST_ASSERT_TRUE(zf());
    TEST_ASSERT_EQUAL_HEX16(0x9200u, c.r[REG_BX]);
}

/* VERR/VERW for data, read-only data, execute-only and readable code; privilege at CPL 3. */
static void test_verr_verw(void)
{
    static const uint8_t verr[] = {0x0F, 0x00, 0xE0};
    static const uint8_t verw[] = {0x0F, 0x00, 0xE8};
    struct { const uint8_t *code; uint16_t sel; uint8_t cpl; bool ok; } cases[] = {
        {verr, SEL_DATA, 0, true}, {verw, SEL_DATA, 0, true},
        {verr, SEL_RO, 0, true}, {verw, SEL_RO, 0, false},
        {verr, SEL_XO, 0, false}, {verw, SEL_XO, 0, false},
        {verr, SEL_CODE, 0, true}, {verw, SEL_CODE, 0, false},
        {verr, SEL_LDT, 0, false},                              /* system descriptor */
        {verr, SEL_DATA | 3u, 3, false}, {verr, SEL_DATA3 | 3u, 3, true}, {verr, SEL_CONF | 3u, 3, true},
        {verr, SEL_DATA3, 0, true}, {verw, 0x0000u, 0, false},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        pm_load(cases[i].code, 3);
        c.cpl = cases[i].cpl;
        c.r[REG_AX] = cases[i].sel;
        cpu_step(&c);
        TEST_ASSERT_EQUAL_MESSAGE(cases[i].ok, zf(), "ZF");
        TEST_ASSERT_EQUAL_HEX16(BODY_IP + 3u, c.ip);
    }
}

/* ARPL raises the destination RPL to the source RPL. */
static void test_arpl(void)
{
    static const uint8_t code[] = {0x63, 0xD8, 0x63, 0xD8};   /* ARPL AX,BX twice */
    pm_load(code, sizeof code);
    c.r[REG_AX] = 0x0008u;
    c.r[REG_BX] = 0x0013u;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x000Bu, c.r[REG_AX]);
    TEST_ASSERT_TRUE(zf());
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x000Bu, c.r[REG_AX]);
    TEST_ASSERT_FALSE(zf());
}

/* The accessed bit helper writes the descriptor back. */
static void test_mark_accessed(void)
{
    static const uint8_t code[] = {0x90};
    pm_load(code, sizeof code);
    cpu_desc_t d;
    TEST_ASSERT_TRUE(cpu_286_fetch_desc(&c, SEL_DATA, &d));
    TEST_ASSERT_EQUAL_HEX32(0x060000u, cpu_desc_base(&d));
    cpu_286_mark_accessed(&c, &d);
    TEST_ASSERT_EQUAL_HEX8(0x93u, mem[GDT + 8u + 5u]);
    TEST_ASSERT_FALSE(cpu_286_fetch_desc(&c, 0x00E8u, &d));   /* just past the GDT limit */
}

/* ---- Step 3b: segment register loads and far transfers at the same privilege level ---- */

/* pm_load, then JMP FAR SEL_CODE:next - CS holds a protected-mode selector afterwards; `code` starts at BODY2_IP. */
#define BODY2_IP (BODY_IP + 5u)
static void pm_load_cs(const uint8_t *code, size_t n)
{
    uint8_t buf[64] = {0xEA, (uint8_t)BODY2_IP, (uint8_t)(BODY2_IP >> 8), SEL_CODE, 0x00};
    TEST_ASSERT_TRUE(n + 5u <= sizeof buf);
    memcpy(&buf[5], code, n);
    pm_load(buf, n + 5u);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(BODY2_IP, c.ip);
}

/* MOV DS: descriptor into the cache, accessed bit written back, data read through the new base. */
static void test_load_ds(void)
{
    static const uint8_t code[] = {0x8E, 0xD8, 0xA0, 0x34, 0x12};   /* MOV DS,AX; MOV AL,[1234] */
    pm_load(code, sizeof code);
    mem[0x061234u] = 0x5Au;
    c.r[REG_AX] = SEL_DATA;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(SEL_DATA, c.sreg[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX32(0x060000u, c.seg_base[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX16(0xFFFFu, c.seg_limit[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX8(0x93u, c.seg_rights[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX8(0x93u, mem[GDT + 8u + 5u]);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX8(0x5Au, c.r[REG_AX] & 0xFFu);
}

/* DS/ES: allowed (readable code, conforming code at any RPL, null) and refused selectors. */
static void test_load_ds_rules(void)
{
    static const uint8_t mov_es[] = {0x8E, 0xC0};   /* MOV ES,AX */
    struct { uint16_t sel; uint8_t vec; uint16_t err; } cases[] = {
        {SEL_CODE, 0, 0}, {SEL_CONF | 3u, 0, 0}, {SEL_DATA3 | 3u, 0, 0}, {0x0003u, 0, 0},
        {SEL_GATE, CPU_EXC_GP, SEL_GATE}, {SEL_LDT, CPU_EXC_GP, SEL_LDT},              /* system descriptors */
        {SEL_XO, CPU_EXC_GP, SEL_XO},                                                   /* execute-only code */
        {SEL_DATA | 3u, CPU_EXC_GP, SEL_DATA}, {SEL_CODE | 1u, CPU_EXC_GP, SEL_CODE},   /* RPL > DPL */
        {SEL_DATA_NP, CPU_EXC_NP, SEL_DATA_NP}, {0x0100u, CPU_EXC_GP, 0x0100u},
        {SEL_LDT_DATA, CPU_EXC_GP, SEL_LDT_DATA},                                       /* no LDT loaded */
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        pm_load(mov_es, sizeof mov_es);
        c.r[REG_AX] = cases[i].sel;
        cpu_step(&c);
        if (cases[i].vec == 0u) {
            TEST_ASSERT_EQUAL_HEX16(cases[i].sel, c.sreg[SEG_ES]);
            TEST_ASSERT_EQUAL_HEX16(BODY_IP + 2u, c.ip);
        } else {
            assert_fault(cases[i].vec, cases[i].err, BODY_IP);
            TEST_ASSERT_EQUAL_HEX16(0x0000u, c.sreg[SEG_ES]);   /* unchanged */
        }
    }
    pm_load(mov_es, sizeof mov_es);   /* null: loaded, but the segment is unusable */
    c.r[REG_AX] = 0x0000u;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX8(0u, c.seg_rights[SEG_ES]);
    TEST_ASSERT_EQUAL_HEX16(0u, c.seg_limit[SEG_ES]);
}

/* SS: writable data with RPL = DPL = CPL; not present is #SS; null #GP(0); MOV SS keeps its interrupt shadow. */
static void test_load_ss_rules(void)
{
    static const uint8_t mov_ss[] = {0x8E, 0xD0};   /* MOV SS,AX */
    struct { uint16_t sel; uint8_t vec; uint16_t err; } cases[] = {
        {SEL_STACK, 0, 0}, {0x0000u, CPU_EXC_GP, 0x0000u}, {SEL_RO, CPU_EXC_GP, SEL_RO},
        {SEL_CODE, CPU_EXC_GP, SEL_CODE}, {SEL_DATA3, CPU_EXC_GP, SEL_DATA3}, {SEL_DATA | 1u, CPU_EXC_GP, SEL_DATA},
        {SEL_DATA_NP, CPU_EXC_SS, SEL_DATA_NP}, {SEL_LDT, CPU_EXC_GP, SEL_LDT},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        pm_load(mov_ss, sizeof mov_ss);
        c.r[REG_AX] = cases[i].sel;
        cpu_step(&c);
        if (cases[i].vec == 0u) {
            TEST_ASSERT_EQUAL_HEX16(cases[i].sel, c.sreg[SEG_SS]);
            TEST_ASSERT_EQUAL_HEX32(0x030000u, c.seg_base[SEG_SS]);
            TEST_ASSERT_EQUAL_UINT8(1, c.int_inhibit);
        } else {
            assert_fault(cases[i].vec, cases[i].err, BODY_IP);
        }
    }
}

/* POP DS: a fault leaves SP where it was (only the exception frame is pushed); a good one adds 2. */
static void test_pop_sreg(void)
{
    static const uint8_t code[] = {0x1F};   /* POP DS */
    pm_load(code, sizeof code);
    c.r[REG_SP] = (uint16_t)(STACK_SP - 2u);
    mem[STACK_SS * 16u + STACK_SP - 2u] = SEL_GATE;
    cpu_step(&c);
    assert_fault(CPU_EXC_GP, SEL_GATE, BODY_IP);
    TEST_ASSERT_EQUAL_HEX16(STACK_SP - 2u - 8u, c.r[REG_SP]);   /* flags, CS, IP, error code */
    pm_load(code, sizeof code);
    c.r[REG_SP] = (uint16_t)(STACK_SP - 2u);
    mem[STACK_SS * 16u + STACK_SP - 2u] = SEL_DATA;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(SEL_DATA, c.sreg[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX16(STACK_SP, c.r[REG_SP]);
}

/* LES with a refused selector leaves the destination register alone (the instruction can be restarted). */
static void test_les_fault_keeps_register(void)
{
    static const uint8_t code[] = {0xC4, 0x1E, 0x10, 0x00};   /* LES BX,[0010] */
    pm_load(code, sizeof code);
    mem[0x40010u] = 0x34;
    mem[0x40011u] = 0x12;
    mem[0x40012u] = SEL_GATE;
    c.r[REG_BX] = 0xBEEFu;
    cpu_step(&c);
    assert_fault(CPU_EXC_GP, SEL_GATE, BODY_IP);
    TEST_ASSERT_EQUAL_HEX16(0xBEEFu, c.r[REG_BX]);
}

/* JMP FAR: code segments at the same privilege level; RPL of the new CS = CPL. */
static void test_far_jump(void)
{
    static const uint8_t code[] = {0xEA, 0x00, 0x02, 0x00, 0x00};   /* JMP FAR sel:0200 */
    struct { uint16_t sel; uint8_t vec; uint16_t err; uint16_t cs; } cases[] = {
        {SEL_CODE, 0, 0, SEL_CODE}, {SEL_XO, 0, 0, SEL_XO}, {SEL_CONF, 0, 0, SEL_CONF},
        {0x0000u, CPU_EXC_GP, 0x0000u, 0}, {SEL_DATA, CPU_EXC_GP, SEL_DATA, 0},
        {SEL_CODE3, CPU_EXC_GP, SEL_CODE3, 0}, {SEL_CONF3, CPU_EXC_GP, SEL_CONF3, 0},   /* DPL 3 at CPL 0 */
        {SEL_CODE | 3u, CPU_EXC_GP, SEL_CODE, 0},                                      /* RPL > CPL */
        {SEL_CODE_NP, CPU_EXC_NP, SEL_CODE_NP, 0},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        uint8_t buf[sizeof code];
        memcpy(buf, code, sizeof code);
        buf[3] = (uint8_t)cases[i].sel;
        pm_load(buf, sizeof buf);
        cpu_step(&c);
        if (cases[i].vec == 0u) {
            TEST_ASSERT_EQUAL_HEX16(cases[i].cs, c.sreg[SEG_CS]);
            TEST_ASSERT_EQUAL_HEX32(0x010000u, c.seg_base[SEG_CS]);
            TEST_ASSERT_EQUAL_HEX16(0x0200u, c.ip);
        } else {
            assert_fault(cases[i].vec, cases[i].err, BODY_IP);
        }
    }
    /* conforming code at CPL 3: allowed, CS keeps RPL 3 */
    uint8_t buf[sizeof code];
    memcpy(buf, code, sizeof code);
    buf[3] = SEL_CONF;
    pm_load(buf, sizeof buf);
    c.cpl = 3u;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(SEL_CONF | 3u, c.sreg[SEG_CS]);
}

/* CALL FAR / RETF round trip through a protected-mode CS, and code fetched through the new base. */
static void test_far_call_return(void)
{
    static const uint8_t code[] = {0x9A, 0x00, 0x02, SEL_CODE, 0x00};   /* CALL FAR 0010:0200 */
    pm_load_cs(code, sizeof code);
    mem[0x010200u] = 0xB8;   /* MOV AX,1234 ; RETF */
    mem[0x010201u] = 0x34;
    mem[0x010202u] = 0x12;
    mem[0x010203u] = 0xCB;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x0200u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(STACK_SP - 4u, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX16(BODY2_IP + 5u, stack_word(0));
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE, stack_word(1));
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x1234u, c.r[REG_AX]);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(BODY2_IP + 5u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(STACK_SP, c.r[REG_SP]);
}

/* CALL FAR to a refused target pushes nothing; RETF to a refused CS leaves SP alone. */
static void test_far_call_return_faults(void)
{
    static const uint8_t call[] = {0x9A, 0x00, 0x02, SEL_DATA, 0x00};   /* CALL FAR 0008:0200 */
    pm_load_cs(call, sizeof call);
    cpu_step(&c);
    assert_fault(CPU_EXC_GP, SEL_DATA, BODY2_IP);
    TEST_ASSERT_EQUAL_HEX16(STACK_SP - 8u, c.r[REG_SP]);
    static const uint8_t retf[] = {0xCA, 0x04, 0x00};   /* RETF 4 */
    /* RPL 3 > CPL: return to an outer level (step 5b), until then #GP; RPL 0 to a DPL 3 segment: #GP */
    const uint16_t bad[] = {SEL_CODE | 3u, SEL_CODE3, SEL_CODE_NP};
    const uint8_t vec[] = {CPU_EXC_GP, CPU_EXC_GP, CPU_EXC_NP};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        pm_load_cs(retf, sizeof retf);
        c.r[REG_SP] = (uint16_t)(STACK_SP - 4u);
        mem[STACK_SS * 16u + STACK_SP - 4u] = 0x00;
        mem[STACK_SS * 16u + STACK_SP - 3u] = 0x02;
        mem[STACK_SS * 16u + STACK_SP - 2u] = (uint8_t)bad[i];
        cpu_step(&c);
        assert_fault(vec[i], bad[i] & 0xFFFCu, BODY2_IP);
        TEST_ASSERT_EQUAL_HEX16(STACK_SP - 4u - 8u, c.r[REG_SP]);
    }
    pm_load_cs(retf, sizeof retf);   /* CPL 3, RPL 0 < CPL: #GP even to conforming code */
    c.cpl = 3u;
    c.r[REG_SP] = (uint16_t)(STACK_SP - 4u);
    mem[STACK_SS * 16u + STACK_SP - 2u] = SEL_CONF;
    cpu_step(&c);
    assert_fault(CPU_EXC_GP, SEL_CONF, BODY2_IP);
    pm_load_cs(retf, sizeof retf);   /* good: SP += 4 + 4 */
    c.r[REG_SP] = (uint16_t)(STACK_SP - 8u);
    mem[STACK_SS * 16u + STACK_SP - 8u] = 0x00;
    mem[STACK_SS * 16u + STACK_SP - 7u] = 0x03;
    mem[STACK_SS * 16u + STACK_SP - 6u] = SEL_CONF;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(SEL_CONF, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0300u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(STACK_SP, c.r[REG_SP]);
}

/* IRET at the same privilege level: IP, CS, FLAGS. */
static void test_iret(void)
{
    static const uint8_t code[] = {0xCF};
    pm_load_cs(code, sizeof code);
    c.r[REG_SP] = (uint16_t)(STACK_SP - 6u);
    uint32_t a = STACK_SS * 16u + STACK_SP - 6u;
    mem[a + 0u] = 0x00;
    mem[a + 1u] = 0x04;
    mem[a + 2u] = SEL_CODE;
    mem[a + 4u] = 0xC3;   /* flags: CF, ZF, SF... low byte C3, high byte 00 */
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0400u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(STACK_SP, c.r[REG_SP]);
    TEST_ASSERT_TRUE((c.flags & FLAG_ZF) != 0u);
}

/* ---- Step 4: protection on every access ---- */

/* MOV DS,AX (AX = sel) followed by one access instruction; returns after both steps. */
static void run_with_ds(uint16_t sel, const uint8_t *insn, size_t n)
{
    uint8_t buf[16] = {0x8E, 0xD8};
    memcpy(&buf[2], insn, n);
    pm_load(buf, n + 2u);
    c.r[REG_AX] = sel;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(sel, c.sreg[SEG_DS]);
    cpu_step(&c);
}

/* Limit and rights of data segments: allowed accesses run, the others raise #GP(0) at the instruction. */
static void test_data_access_checks(void)
{
    static const uint8_t rd_00ff[] = {0xA0, 0xFF, 0x00};          /* MOV AL,[00FF] */
    static const uint8_t rd_0100[] = {0xA0, 0x00, 0x01};          /* MOV AL,[0100] */
    static const uint8_t rdw_00fe[] = {0xA1, 0xFE, 0x00};         /* MOV AX,[00FE] */
    static const uint8_t rdw_00ff[] = {0xA1, 0xFF, 0x00};         /* MOV AX,[00FF]: second byte beyond the limit */
    static const uint8_t wr_0000[] = {0xA2, 0x00, 0x00};          /* MOV [0000],AL */
    static const uint8_t wrw_00ff[] = {0xA3, 0xFF, 0x00};         /* MOV [00FF],AX */
    static const uint8_t rd_0fff[] = {0xA0, 0xFF, 0x0F};          /* MOV AL,[0FFF] */
    static const uint8_t rd_1000[] = {0xA0, 0x00, 0x10};          /* MOV AL,[1000] */
    static const uint8_t rdw_fffe[] = {0xA1, 0xFE, 0xFF};         /* MOV AX,[FFFE] */
    static const uint8_t rdw_ffff[] = {0xA1, 0xFF, 0xFF};         /* MOV AX,[FFFF] */
    static const uint8_t wr_1000[] = {0xA2, 0x00, 0x10};          /* MOV [1000],AL */
    struct { uint16_t sel; const uint8_t *insn; bool ok; } cases[] = {
        {SEL_SMALL, rd_00ff, true}, {SEL_SMALL, rd_0100, false}, {SEL_SMALL, rdw_00fe, true},
        {SEL_SMALL, rdw_00ff, false}, {SEL_SMALL, wrw_00ff, false}, {SEL_SMALL, wr_0000, true},
        {SEL_RO, rd_0100, true}, {SEL_RO, wr_0000, false},                           /* read-only data */
        {SEL_CODE, rd_0100, true}, {SEL_CODE, wr_0000, false},                       /* readable code */
        {0x0000u, rd_00ff, false}, {0x0000u, wr_0000, false},                       /* null selector */
        {SEL_EXPDOWN, rd_0fff, false}, {SEL_EXPDOWN, rd_1000, true}, {SEL_EXPDOWN, rdw_fffe, true},
        {SEL_EXPDOWN, rdw_ffff, false}, {SEL_EXPDOWN, wr_1000, true}, {SEL_EXPDOWN, wr_0000, false},
        {SEL_DATA, rdw_ffff, false},                                                 /* word at FFFF, limit FFFF */
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        run_with_ds(cases[i].sel, cases[i].insn, 3);
        if (cases[i].ok)
            TEST_ASSERT_EQUAL_HEX16_MESSAGE(BODY_IP + 5u, c.ip, "allowed access");
        else
            assert_fault(CPU_EXC_GP, 0x0000u, BODY_IP + 2u);
    }
}

/* Through CS: readable code may be read, never written; execute-only code is not readable. */
static void test_cs_access_checks(void)
{
    static const uint8_t rd_cs[] = {0x2E, 0xA0, 0x00, 0x00};   /* MOV AL,CS:[0000] */
    static const uint8_t wr_cs[] = {0x2E, 0xA2, 0x00, 0x00};   /* MOV CS:[0000],AL */
    pm_load_cs(rd_cs, sizeof rd_cs);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(BODY2_IP + 4u, c.ip);
    pm_load_cs(wr_cs, sizeof wr_cs);
    cpu_step(&c);
    assert_fault(CPU_EXC_GP, 0x0000u, BODY2_IP);   /* IP of the prefix */
    /* execute-only: JMP FAR SEL_XO:next runs, the CS read faults */
    uint8_t buf[] = {0xEA, (uint8_t)BODY2_IP, (uint8_t)(BODY2_IP >> 8), SEL_XO, 0x00, 0x2E, 0xA0, 0x00, 0x00};
    pm_load(buf, sizeof buf);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(SEL_XO, c.sreg[SEG_CS]);
    cpu_step(&c);
    assert_fault(CPU_EXC_GP, 0x0000u, BODY2_IP);
}

/* Stack beyond the SS limit: #SS(0). */
static void test_stack_limit(void)
{
    static const uint8_t code[] = {0x8E, 0xD0, 0x53, 0x53};   /* MOV SS,AX; PUSH BX; PUSH BX */
    pm_load(code, sizeof code);
    c.r[REG_AX] = SEL_STACK_SMALL;
    cpu_step(&c);   /* MOV SS */
    c.r[REG_SP] = 0x1002u;   /* first PUSH: 1000-1001, beyond the limit 0FFF */
    cpu_step(&c);
    assert_fault(CPU_EXC_SS, 0x0000u, BODY_IP + 2u);
    pm_load(code, sizeof code);
    c.r[REG_AX] = SEL_STACK_SMALL;
    cpu_step(&c);
    c.r[REG_SP] = 0x1000u;   /* 0FFE-0FFF: inside */
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x0FFEu, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX16(BODY_IP + 3u, c.ip);
}

/* POPA checks its whole 16-byte area first (PRM: #SS(0) if the starting or ending address is
 * outside the limit): SS limit 0FFF, SP = 0FF8 - the area 0FF8-1007 crosses the limit, #SS(0) before any register
 * changes (it used to load DI/SI/BP and fault on BX with SP = 1000). */
static void test_popa_at_stack_limit(void)
{
    static const uint8_t code[] = {0x8E, 0xD0, 0x61};   /* MOV SS,AX; POPA */
    pm_load(code, sizeof code);
    c.r[REG_AX] = SEL_STACK_SMALL;
    cpu_step(&c);   /* MOV SS */
    c.r[REG_SP] = 0x0FF8u;
    c.r[REG_DI] = 0x1111u;
    c.r[REG_SI] = 0x2222u;
    c.r[REG_BP] = 0x3333u;
    memset(&mem[0x030FF8u], 0xAA, 8);
    cpu_step(&c);
    assert_fault(CPU_EXC_SS, 0x0000u, BODY_IP + 2u);
    TEST_ASSERT_EQUAL_HEX16(0x0FF8u - 8u, c.r[REG_SP]);   /* the frame below the unchanged SP */
    TEST_ASSERT_EQUAL_HEX16(0x1111u, c.r[REG_DI]);
    TEST_ASSERT_EQUAL_HEX16(0x2222u, c.r[REG_SI]);
    TEST_ASSERT_EQUAL_HEX16(0x3333u, c.r[REG_BP]);
}

/* PUSHA on an expand-down stack (valid 1000-FFFF), SP = 1008: the area 0FF8-1007 reaches below the valid range -
 * #SS(0) before anything is written (it used to push AX..BX and fault on the SP word with SP = 0FFE, after which the
 * frame did not fit any more: double fault). */
static void test_pusha_expand_down_stack(void)
{
    static const uint8_t code[] = {0x8E, 0xD0, 0x60};   /* MOV SS,AX; PUSHA */
    pm_load(code, sizeof code);
    c.r[REG_AX] = SEL_EXPDOWN;
    cpu_step(&c);   /* MOV SS */
    c.r[REG_SP] = 0x1008u;
    cpu_step(&c);
    TEST_ASSERT_FALSE(c.halted);
    assert_fault(CPU_EXC_SS, 0x0000u, BODY_IP + 2u);
    TEST_ASSERT_EQUAL_HEX16(0x1008u - 8u, c.r[REG_SP]);
}

/* PUSHA / POPA whose area wraps at 64 K on a stack with limit FFFF: both halves lie inside, the instructions run
 * (the area check is split at the wrap). */
static void test_pusha_popa_wrap_full_stack(void)
{
    static const uint8_t code[] = {0x8E, 0xD0, 0x60, 0x61};   /* MOV SS,AX; PUSHA; POPA */
    pm_load(code, sizeof code);
    c.r[REG_AX] = SEL_STACK;
    cpu_step(&c);   /* MOV SS */
    c.r[REG_SP] = 0x0004u;
    c.r[REG_AX] = 0xA0A0u;
    c.r[REG_DI] = 0xD1D1u;
    cpu_step(&c);   /* PUSHA: AX at 0002, ..., DI at FFF4 */
    TEST_ASSERT_EQUAL_HEX16(BODY_IP + 3u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0xFFF4u, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX8(0xA0, mem[0x030002u]);
    TEST_ASSERT_EQUAL_HEX8(0xD1, mem[0x03FFF4u]);
    c.r[REG_AX] = 0u;
    c.r[REG_DI] = 0u;
    cpu_step(&c);   /* POPA */
    TEST_ASSERT_EQUAL_HEX16(BODY_IP + 4u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0004u, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX16(0xA0A0u, c.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(0xD1D1u, c.r[REG_DI]);
}

/* LLDT/LTR called outside cpu_run (no fault handler: cpu_fault_code returns) must stop at a
 * refused selector instead of committing it - LLDT with a call gate, LTR with a data segment leave LDTR/TR and the
 * descriptor unchanged. */
static void test_lldt_ltr_refused_outside_run(void)
{
    static const uint8_t code[] = {0xD0, 0xD8};   /* ModRM bytes: LLDT AX (0F 00 /2), LTR AX (0F 00 /3) */
    pm_load(code, sizeof code);
    c.r[REG_AX] = SEL_GATE;
    cpu_286_group_0f00(&c);   /* LLDT AX */
    TEST_ASSERT_EQUAL_HEX16(0x0000u, c.ldtr);
    TEST_ASSERT_EQUAL_HEX8(0u, c.ldt_rights);
    c.r[REG_AX] = SEL_DATA;
    cpu_286_group_0f00(&c);   /* LTR AX */
    TEST_ASSERT_EQUAL_HEX16(SEL_TSS, c.tr);
    TEST_ASSERT_EQUAL_HEX8(0x92u, mem[GDT + SEL_DATA + 5u]);   /* no busy bit written */
}

/* Code fetch stops at the CS limit (0205): with and without a fetch window, also inside an instruction. */
static void test_fetch_limit(void)
{
    for (int win = 0; win < 2; win++) {
        for (int straddle = 0; straddle < 2; straddle++) {
            static const uint8_t jmp[] = {0xEA, 0x00, 0x02, SEL_CODE_SMALL, 0x00};   /* JMP FAR 0098:0200 */
            pm_load(jmp, sizeof jmp);
            if (win) {
                c.bus = BUS_WIN;
                c.win_len = 0u;
            }
            memset(&mem[0x010200u], 0x90, 8);   /* NOPs at 0200-0207 */
            if (straddle) {
                mem[0x010204u] = 0xB8;   /* MOV AX,1234 at 0204-0206: last byte beyond the limit */
                mem[0x010205u] = 0x34;
                mem[0x010206u] = 0x12;
            }
            cpu_step(&c);
            TEST_ASSERT_EQUAL_HEX16(SEL_CODE_SMALL, c.sreg[SEG_CS]);
            int n = straddle ? 4 : 6;
            for (int i = 0; i < n; i++)
                cpu_step(&c);
            TEST_ASSERT_EQUAL_HEX16(0x0200u + (unsigned)n, c.ip);
            cpu_step(&c);
            assert_fault(CPU_EXC_GP, 0x0000u, (uint16_t)(0x0200u + (unsigned)n));
        }
    }
}

/* LMSW into protected mode: the cached real-mode CS (rights 9B) is code from then on - CS: writes fault. Real mode
 * ignores the rights (CS: writes are fine) but checks the limit (#13 without error code, e.g. after LOADALL). */
static void test_mode_switch_and_real_mode_limits(void)
{
    static const uint8_t wr_cs[] = {0x2E, 0xA2, 0x00, 0x00};   /* MOV CS:[0000],AL */
    pm_load(wr_cs, sizeof wr_cs);
    cpu_step(&c);
    assert_fault(CPU_EXC_GP, 0x0000u, BODY_IP);
    /* real mode */
    static const uint8_t code[] = {0x2E, 0xA2, 0x00, 0x00, 0xA0, 0x00, 0x01};   /* MOV CS:[0000],AL; MOV AL,[0100] */
    memset(mem, 0, sizeof mem);
    for (unsigned v = 0; v < 256u; v++) {
        mem[v * 4u + 2u] = (uint8_t)(0x2000u + v);
        mem[v * 4u + 3u] = (uint8_t)((0x2000u + v) >> 8);
    }
    cpu_init(&c, &BUS);
    cpu_set_sreg(&c, SEG_CS, CODE_CS);
    c.ip = CODE_IP;
    cpu_set_sreg(&c, SEG_SS, STACK_SS);
    c.r[REG_SP] = STACK_SP;
    cpu_set_sreg(&c, SEG_DS, 0x4000u);
    c.seg_limit[SEG_DS] = 0x00FFu;   /* as LOADALL would leave it ("unreal" limit) */
    cpu_seg_access_update(&c, SEG_DS);
    memcpy(&mem[CODE_CS * 16u + CODE_IP], code, sizeof code);
    c.r[REG_AX] = 0x00A5u;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX8(0xA5u, mem[CODE_CS * 16u]);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x2000u + CPU_EXC_GP, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(CODE_IP + 4u, stack_word(0));   /* no error code in real mode */
}

/* ---- Step 5a: IOPL/NT, IOPL-sensitive and privileged instructions ---- */

/* POPF: IOPL only at CPL 0, IF only at CPL <= IOPL, NT always; bit 15 stays 0. Real mode: bits 15..12 stay 0. */
static void test_popf_rules(void)
{
    static const uint8_t popf[] = {0x9D};
    struct { uint8_t cpl; uint16_t before; uint16_t value; uint16_t after; } cases[] = {
        {0, 0x0002u, 0xFFFFu, 0x7FD7u},   /* CPL 0: everything but bit 15 */
        {3, 0x0002u, 0xFFFFu, 0x4DD7u},   /* CPL 3 > IOPL 0: neither IOPL nor IF */
        {3, 0x0202u, 0x0000u, 0x0202u},   /* ... IF cannot be cleared either */
        {3, 0x3002u, 0x0000u, 0x3002u},   /* CPL 3 = IOPL 3: IF yes, IOPL no */
        {3, 0x3002u, 0x0200u, 0x3202u},
        {1, 0x2202u, 0x4000u, 0x6002u},   /* CPL 1 <= IOPL 2: IF cleared, NT set */
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        pm_load(popf, sizeof popf);
        c.cpl = cases[i].cpl;
        c.flags = cases[i].before;
        c.r[REG_SP] = (uint16_t)(STACK_SP - 2u);
        mem[STACK_SS * 16u + STACK_SP - 2u] = (uint8_t)cases[i].value;
        mem[STACK_SS * 16u + STACK_SP - 1u] = (uint8_t)(cases[i].value >> 8);
        cpu_step(&c);
        TEST_ASSERT_EQUAL_HEX16(cases[i].after, c.flags);
    }
    memset(mem, 0, sizeof mem);   /* real mode */
    cpu_init(&c, &BUS);
    cpu_set_sreg(&c, SEG_CS, CODE_CS);
    c.ip = CODE_IP;
    cpu_set_sreg(&c, SEG_SS, STACK_SS);
    c.r[REG_SP] = (uint16_t)(STACK_SP - 2u);
    mem[CODE_CS * 16u + CODE_IP] = 0x9D;
    mem[STACK_SS * 16u + STACK_SP - 2u] = 0xFF;
    mem[STACK_SS * 16u + STACK_SP - 1u] = 0xFF;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x0FD7u, c.flags);
}

/* IRET at CPL 0 may set IOPL and NT. */
static void test_iret_sets_iopl(void)
{
    static const uint8_t code[] = {0xCF};
    pm_load_cs(code, sizeof code);
    c.r[REG_SP] = (uint16_t)(STACK_SP - 6u);
    uint32_t a = STACK_SS * 16u + STACK_SP - 6u;
    mem[a + 2u] = SEL_CODE;
    mem[a + 5u] = 0x72;   /* flags 7200: NT, IOPL 3, IF */
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x7202u, c.flags);
}

/* CLI, STI, IN, OUT, INS, OUTS and LOCK: #GP(0) at CPL > IOPL, run at CPL <= IOPL. */
static void test_iopl_sensitive(void)
{
    static const struct { uint8_t b[3]; uint8_t n; } insns[] = {
        {{0xFA}, 1}, {{0xFB}, 1}, {{0xE4, 0x60}, 2}, {{0xE5, 0x60}, 2}, {{0xE6, 0x60}, 2}, {{0xE7, 0x60}, 2},
        {{0xEC}, 1}, {{0xED}, 1}, {{0xEE}, 1}, {{0xEF}, 1}, {{0x6C}, 1}, {{0x6D}, 1}, {{0x6E}, 1}, {{0x6F}, 1},
        {{0xF3, 0x6E}, 2}, {{0xF0, 0x90}, 2},
    };
    struct { uint8_t cpl; uint16_t iopl; bool ok; } privs[] = {{3, 0x0000u, false}, {3, 0x3000u, true},
                                                               {1, 0x0000u, false}, {0, 0x0000u, true}};
    for (size_t i = 0; i < sizeof insns / sizeof insns[0]; i++) {
        for (size_t k = 0; k < sizeof privs / sizeof privs[0]; k++) {
            pm_load(insns[i].b, insns[i].n);
            c.cpl = privs[k].cpl;
            c.flags = (uint16_t)(c.flags | privs[k].iopl);
            c.r[REG_DI] = 0x9000u;
            c.r[REG_CX] = 1u;
            cpu_step(&c);
            if (privs[k].ok) {
                TEST_ASSERT_EQUAL_HEX16_MESSAGE(CODE_CS, c.sreg[SEG_CS], "allowed");
            } else {
                assert_fault(CPU_EXC_GP, 0x0000u, BODY_IP);
            }
        }
    }
}

/* LGDT, LIDT, LMSW, CLTS, HLT, LOADALL only at CPL 0 (IOPL does not matter); SGDT, SIDT, SMSW at any CPL. */
static void test_privileged_instructions(void)
{
    static const struct { uint8_t b[5]; uint8_t n; bool priv; } insns[] = {
        {{0x0F, 0x01, 0x16, 0x00, 0x00}, 5, true}, {{0x0F, 0x01, 0x1E, 0x00, 0x00}, 5, true},
        {{0x0F, 0x01, 0xF0}, 3, true}, {{0x0F, 0x06}, 2, true}, {{0xF4}, 1, true}, {{0x0F, 0x05}, 2, true},
        {{0x0F, 0x01, 0x06, 0x10, 0x00}, 5, false}, {{0x0F, 0x01, 0x0E, 0x10, 0x00}, 5, false},
        {{0x0F, 0x01, 0xE0}, 3, false},
    };
    for (size_t i = 0; i < sizeof insns / sizeof insns[0]; i++) {
        pm_load(insns[i].b, insns[i].n);
        c.cpl = 3u;
        c.flags = (uint16_t)(c.flags | FLAG_IOPL);
        c.r[REG_AX] = 0x0001u;
        cpu_step(&c);
        if (insns[i].priv) {
            assert_fault(CPU_EXC_GP, 0x0000u, BODY_IP);
        } else {
            TEST_ASSERT_EQUAL_HEX16(CODE_CS, c.sreg[SEG_CS]);
            TEST_ASSERT_EQUAL_HEX16(BODY_IP + insns[i].n, c.ip);
        }
    }
    pm_load(insns[4].b, 1);   /* HLT at CPL 0 */
    cpu_step(&c);
    TEST_ASSERT_TRUE(c.halted);
}

/* LOADALL in protected mode loads IOPL and NT as given. */
static void test_loadall_flags_pm(void)
{
    static const uint8_t code[] = {0x0F, 0x05};
    pm_load(code, sizeof code);
    mem[0x806u] = 0x01;   /* MSW: PE */
    mem[0x818u] = 0x02;   /* FLAGS 7002 */
    mem[0x819u] = 0x70;
    mem[0x83Fu] = 0x9B;   /* CS cache rights: DPL 0 */
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x7002u, c.flags);
    TEST_ASSERT_EQUAL_UINT8(0, c.cpl);
}

/* ---- Step 5b: call gates, inner calls, returns to an outer level ---- */

static void put16(uint32_t a, uint16_t v)
{
    mem[a] = (uint8_t)v;
    mem[a + 1u] = (uint8_t)(v >> 8);
}

/* pm_load_cs, then RETF to ring 3 (an outer-level return): CS = SEL_CODE3|3 at BODY3_IP, SS:SP = SEL_DATA3|3:R3_SP
 * (base 60000); `code` runs there at CPL 3. */
#define BODY3_IP (BODY2_IP + 1u)
#define R3_SP 0x2000u
static void ring3_load(const uint8_t *code, size_t n)
{
    uint8_t buf[64] = {0xCB};
    TEST_ASSERT_TRUE(n + 1u <= sizeof buf);
    memcpy(&buf[1], code, n);
    pm_load_cs(buf, n + 1u);
    c.r[REG_SP] = (uint16_t)(STACK_SP - 8u);
    uint32_t a = STACK_SS * 16u + STACK_SP - 8u;
    put16(a, BODY3_IP);
    put16(a + 2u, SEL_CODE3 | 3u);
    put16(a + 4u, R3_SP);
    put16(a + 6u, SEL_DATA3 | 3u);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_UINT8(3, c.cpl);
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE3 | 3u, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(BODY3_IP, c.ip);
    TEST_ASSERT_EQUAL_HEX16(SEL_DATA3 | 3u, c.sreg[SEG_SS]);
    TEST_ASSERT_EQUAL_HEX16(R3_SP, c.r[REG_SP]);
}

/* RETF to an outer level: new SS:SP from the stack, RETF n skips n bytes on both stacks, DS/ES set to null unless
 * still accessible. */
static void test_retf_outer_level(void)
{
    static const uint8_t nop[] = {0x90};
    ring3_load(nop, sizeof nop);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, c.sreg[SEG_DS]);   /* real-mode DS (DPL 0 cache) dropped */
    TEST_ASSERT_EQUAL_HEX8(0u, c.seg_rights[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX8(0u, c.seg_rights[SEG_ES]);
    /* MOV DS,AX (DPL 3 data, kept); RETF 4 */
    static const uint8_t code[] = {0x8E, 0xD8, 0xCA, 0x04, 0x00};
    pm_load_cs(code, sizeof code);
    c.r[REG_AX] = SEL_DATA3;
    cpu_step(&c);
    c.r[REG_SP] = (uint16_t)(STACK_SP - 12u);
    uint32_t a = STACK_SS * 16u + STACK_SP - 12u;
    put16(a, 0x0400u);
    put16(a + 2u, SEL_CODE3 | 3u);
    put16(a + 8u, R3_SP);   /* behind the 4 parameter bytes */
    put16(a + 10u, SEL_DATA3 | 3u);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_UINT8(3, c.cpl);
    TEST_ASSERT_EQUAL_HEX16(0x0400u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(R3_SP + 4u, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX16(SEL_DATA3, c.sreg[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX8(0u, c.seg_rights[SEG_ES]);
}

/* RETF to an outer level with a bad CS or SS: #GP(sel) (null SS: #GP(0)), nothing changed. */
static void test_retf_outer_faults(void)
{
    static const uint8_t retf[] = {0xCB};
    struct { uint16_t cs; uint16_t ss; uint16_t err; } cases[] = {
        {SEL_CODE3 | 3u, SEL_DATA3 | 2u, SEL_DATA3},   /* SS RPL != new CPL */
        {SEL_CODE3 | 3u, SEL_STACK | 3u, SEL_STACK},   /* SS DPL 0 */
        {SEL_CODE3 | 3u, SEL_CODE3 | 3u, SEL_CODE3},   /* SS not writable data */
        {SEL_CODE3 | 3u, 0x0003u, 0x0000u},            /* null SS */
        {SEL_CODE | 3u, SEL_DATA3 | 3u, SEL_CODE},     /* CS DPL 0 != RPL 3 */
        {SEL_CODE3 | 1u, SEL_DATA3 | 1u, SEL_CODE3},   /* CS DPL 3 != RPL 1 */
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        pm_load_cs(retf, sizeof retf);
        c.r[REG_SP] = (uint16_t)(STACK_SP - 8u);
        uint32_t a = STACK_SS * 16u + STACK_SP - 8u;
        put16(a, 0x0400u);
        put16(a + 2u, cases[i].cs);
        put16(a + 4u, R3_SP);
        put16(a + 6u, cases[i].ss);
        cpu_step(&c);
        assert_fault(CPU_EXC_GP, cases[i].err, BODY2_IP);
        TEST_ASSERT_EQUAL_UINT8(0, c.cpl);
        TEST_ASSERT_EQUAL_HEX16(STACK_SP - 8u - 8u, c.r[REG_SP]);
    }
}

/* Ring 3 -> call gate -> ring 0 (stack from the TSS, 2 parameters copied) -> RETF 4 -> ring 3. */
static void test_call_gate_inner_round_trip(void)
{
    static const uint8_t code[] = {
        0x68, 0x11, 0x11,                     /* PUSH 1111 */
        0x68, 0x22, 0x22,                     /* PUSH 2222 */
        0x9A, 0x00, 0x00, SEL_GATE3_IN | 3u, 0x00,   /* CALL FAR gate (offset ignored) */
    };
    ring3_load(code, sizeof code);
    mem[0x010300u] = 0xCA;   /* RETF 4 */
    mem[0x010301u] = 0x04;
    cpu_step(&c);
    cpu_step(&c);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_UINT8(0, c.cpl);
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0300u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(SEL_STACK, c.sreg[SEG_SS]);
    TEST_ASSERT_EQUAL_HEX16(0x0800u - 12u, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX16(BODY3_IP + 11u, stack_word(0));
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE3 | 3u, stack_word(1));
    TEST_ASSERT_EQUAL_HEX16(0x2222u, stack_word(2));
    TEST_ASSERT_EQUAL_HEX16(0x1111u, stack_word(3));
    TEST_ASSERT_EQUAL_HEX16(R3_SP - 4u, stack_word(4));
    TEST_ASSERT_EQUAL_HEX16(SEL_DATA3 | 3u, stack_word(5));
    TEST_ASSERT_EQUAL_HEX8(0x93u, mem[GDT + SEL_STACK + 5u]);   /* accessed */
    cpu_step(&c);
    TEST_ASSERT_EQUAL_UINT8(3, c.cpl);
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE3 | 3u, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(BODY3_IP + 11u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(SEL_DATA3 | 3u, c.sreg[SEG_SS]);
    TEST_ASSERT_EQUAL_HEX16(R3_SP, c.r[REG_SP]);
}

/* Gates without a level change: JMP/CALL through a gate at ring 0, at ring 3 to ring-3 code and to conforming code. */
static void test_call_gate_same_level(void)
{
    static const uint8_t call0[] = {0x9A, 0x34, 0x12, SEL_GATE, 0x00};
    pm_load_cs(call0, sizeof call0);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0300u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(STACK_SP - 4u, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX16(BODY2_IP + 5u, stack_word(0));
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE, stack_word(1));
    static const uint8_t jmp0[] = {0xEA, 0x34, 0x12, SEL_GATE, 0x00};
    pm_load_cs(jmp0, sizeof jmp0);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x0300u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(STACK_SP, c.r[REG_SP]);
    struct { uint8_t gate; uint16_t cs; } r3[] = {{SEL_GATE3_SAME, SEL_CODE3 | 3u}, {SEL_GATE3_CONF, SEL_CONF | 3u}};
    for (size_t i = 0; i < sizeof r3 / sizeof r3[0]; i++) {
        uint8_t call3[] = {0x9A, 0x00, 0x00, (uint8_t)(r3[i].gate | 3u), 0x00};
        ring3_load(call3, sizeof call3);
        cpu_step(&c);
        TEST_ASSERT_EQUAL_UINT8(3, c.cpl);
        TEST_ASSERT_EQUAL_HEX16(r3[i].cs, c.sreg[SEG_CS]);
        TEST_ASSERT_EQUAL_HEX16(0x0300u, c.ip);
        TEST_ASSERT_EQUAL_HEX16(SEL_DATA3 | 3u, c.sreg[SEG_SS]);
        TEST_ASSERT_EQUAL_HEX16(R3_SP - 4u, c.r[REG_SP]);
    }
}

/* Gate faults: privilege of the gate, not present, JMP to an inner level, task gate, target IP beyond the limit. */
static void test_call_gate_faults(void)
{
    struct { uint8_t op; uint8_t sel; uint8_t vec; uint16_t err; } r3[] = {
        {0x9A, SEL_GATE | 3u, CPU_EXC_GP, SEL_GATE},           /* gate DPL 0 < CPL 3 */
        {0x9A, SEL_GATE_NP | 3u, CPU_EXC_NP, SEL_GATE_NP},
        {0xEA, SEL_GATE3_IN | 3u, CPU_EXC_GP, SEL_CODE},       /* JMP cannot go inward */
        {0x9A, SEL_TASKGATE | 3u, CPU_EXC_GP, SEL_TASKGATE},   /* step 6 */
    };
    for (size_t i = 0; i < sizeof r3 / sizeof r3[0]; i++) {
        uint8_t code[] = {r3[i].op, 0x00, 0x00, r3[i].sel, 0x00};
        ring3_load(code, sizeof code);
        cpu_step(&c);
        assert_fault(r3[i].vec, r3[i].err, BODY3_IP);
        TEST_ASSERT_EQUAL_UINT8(3, c.cpl);
        TEST_ASSERT_EQUAL_HEX16(R3_SP - 8u, c.r[REG_SP]);   /* only the exception frame */
    }
    struct { uint8_t op; uint8_t sel; uint16_t off; uint16_t err; } r0[] = {
        {0x9A, SEL_GATE_FAR, 0x0000u, 0x0000u},               /* gate target IP beyond the limit: #GP(0) */
        {0xEA, SEL_CODE_SMALL, 0x0300u, 0x0000u},             /* direct, too */
        {0xEA, SEL_GATE | 3u, 0x0000u, SEL_GATE},             /* gate DPL 0 < RPL 3 */
    };
    for (size_t i = 0; i < sizeof r0 / sizeof r0[0]; i++) {
        uint8_t code[] = {r0[i].op, (uint8_t)r0[i].off, (uint8_t)(r0[i].off >> 8), r0[i].sel, 0x00};
        pm_load_cs(code, sizeof code);
        cpu_step(&c);
        assert_fault(CPU_EXC_GP, r0[i].err, BODY2_IP);
    }
}

/* CALL FAR where only the first of the two pushes fits (expand-down stack, valid 1000-FFFF): #SS(0) before either
 * push. Its frame does not fit either (same stack): double fault, which does not fit either - shutdown (the CPU
 * halts), with SP and CS:IP still those of the CALL. */
static void test_far_call_stack_room(void)
{
    static const uint8_t code[] = {0x8E, 0xD0, 0x9A, 0x00, 0x02, SEL_CODE, 0x00};   /* MOV SS,AX; CALL FAR */
    pm_load_cs(code, sizeof code);
    c.r[REG_AX] = SEL_EXPDOWN;
    cpu_step(&c);
    c.r[REG_SP] = 0x1002u;
    cpu_step(&c);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x1002u, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(BODY2_IP + 2u, c.ip);
}

/* Inner call with a bad ring-0 stack in the TSS: #TS(SS) / #TS(TR) / #SS(SS); nothing changed. */
static void test_call_inner_stack_faults(void)
{
    static const uint8_t code[] = {0x9A, 0x00, 0x00, SEL_GATE3_IN | 3u, 0x00};
    struct { uint16_t ss0; uint16_t sp0; uint16_t tss_limit; uint8_t vec; uint16_t err; } cases[] = {
        {SEL_DATA3, 0x0800u, 0x2Bu, CPU_EXC_TS, SEL_DATA3},       /* DPL 3 */
        {SEL_DATA3 | 3u, 0x0800u, 0x2Bu, CPU_EXC_TS, SEL_DATA3},  /* RPL 3 */
        {SEL_RO, 0x0800u, 0x2Bu, CPU_EXC_TS, SEL_RO},             /* read-only */
        {0x0000u, 0x0800u, 0x2Bu, CPU_EXC_TS, 0x0000u},
        {SEL_DATA_NP, 0x0800u, 0x2Bu, CPU_EXC_SS, SEL_DATA_NP},
        {SEL_STACK, 0x0006u, 0x2Bu, CPU_EXC_SS, SEL_STACK},       /* no room for 12 bytes */
        {SEL_STACK, 0x0800u, 0x0004u, CPU_EXC_TS, SEL_TSS},       /* SS0 beyond the TSS limit */
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        ring3_load(code, sizeof code);
        put16(TSS + 2u, cases[i].sp0);
        put16(TSS + 4u, cases[i].ss0);
        c.tss_limit = cases[i].tss_limit;
        cpu_step(&c);
        assert_fault(cases[i].vec, cases[i].err, BODY3_IP);
        TEST_ASSERT_EQUAL_UINT8(3, c.cpl);
        TEST_ASSERT_EQUAL_HEX16(SEL_DATA3 | 3u, c.sreg[SEG_SS]);
        TEST_ASSERT_EQUAL_HEX16(R3_SP - 8u, c.r[REG_SP]);
    }
}

/* IRET to an outer level: FLAGS with the rules of the old CPL (IOPL set at CPL 0), then CPL 3 and its stack. */
static void test_iret_outer_level(void)
{
    static const uint8_t iret[] = {0xCF};
    pm_load_cs(iret, sizeof iret);
    c.r[REG_SP] = (uint16_t)(STACK_SP - 10u);
    uint32_t a = STACK_SS * 16u + STACK_SP - 10u;
    put16(a, 0x0400u);
    put16(a + 2u, SEL_CODE3 | 3u);
    put16(a + 4u, 0x3202u);
    put16(a + 6u, R3_SP);
    put16(a + 8u, SEL_DATA3 | 3u);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_UINT8(3, c.cpl);
    TEST_ASSERT_EQUAL_HEX16(0x3202u, c.flags);
    TEST_ASSERT_EQUAL_HEX16(0x0400u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(SEL_DATA3 | 3u, c.sreg[SEG_SS]);
    TEST_ASSERT_EQUAL_HEX16(R3_SP, c.r[REG_SP]);
}

/* ---- Step 5c: interrupts and exceptions through the IDT ---- */

/* INT n at the same level (handler conforming): FLAGS, CS, IP pushed; an interrupt gate clears IF and TF, a trap
 * gate only TF. */
static void test_int_same_level(void)
{
    for (int trap = 0; trap < 2; trap++) {
        static const uint8_t code[] = {0xCD, 0x41};   /* INT 41 */
        pm_load_cs(code, sizeof code);
        if (trap)
            put_idt(0x41, SEL_HANDLER, 0x0410u, 0x87u);
        c.flags = (uint16_t)(c.flags | FLAG_IF | FLAG_NT);
        uint16_t before = c.flags;
        cpu_step(&c);
        TEST_ASSERT_EQUAL_HEX16(SEL_HANDLER, c.sreg[SEG_CS]);
        TEST_ASSERT_EQUAL_HEX16(0x0410u, c.ip);
        TEST_ASSERT_EQUAL_HEX16(STACK_SP - 6u, c.r[REG_SP]);
        TEST_ASSERT_EQUAL_HEX16(BODY2_IP + 2u, stack_word(0));
        TEST_ASSERT_EQUAL_HEX16(SEL_CODE, stack_word(1));
        TEST_ASSERT_EQUAL_HEX16(before, stack_word(2));
        TEST_ASSERT_EQUAL(trap != 0, (c.flags & FLAG_IF) != 0u);
        TEST_ASSERT_EQUAL_HEX16(0u, c.flags & FLAG_NT);
    }
}

/* Ring 3 -> INT 50 (gate DPL 3) -> ring-0 handler (stack from the TSS) -> IRET -> ring 3. */
static void test_int_inner_level_round_trip(void)
{
    static const uint8_t code[] = {0xCD, 0x50};
    ring3_load(code, sizeof code);
    put_idt(0x50, SEL_CODE, 0x0300u, 0xE6u);
    mem[0x010300u] = 0xCF;   /* IRET */
    c.flags = (uint16_t)(c.flags | FLAG_IF);
    uint16_t before = c.flags;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_UINT8(0, c.cpl);
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0300u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(SEL_STACK, c.sreg[SEG_SS]);
    TEST_ASSERT_EQUAL_HEX16(0x0800u - 10u, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX16(BODY3_IP + 2u, stack_word(0));
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE3 | 3u, stack_word(1));
    TEST_ASSERT_EQUAL_HEX16(before, stack_word(2));
    TEST_ASSERT_EQUAL_HEX16(R3_SP, stack_word(3));
    TEST_ASSERT_EQUAL_HEX16(SEL_DATA3 | 3u, stack_word(4));
    TEST_ASSERT_EQUAL_HEX16(0u, c.flags & FLAG_IF);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_UINT8(3, c.cpl);
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE3 | 3u, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(BODY3_IP + 2u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(R3_SP, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX16(before, c.flags);
}

/* INT n faults (from ring 3, the fault itself handled at ring 3 by the conforming handler): gate DPL, not present,
 * beyond the IDT limit, task gate, target not code / not present / IP beyond its limit. Error codes: vector * 8 + 2
 * for the gate, the target selector else. */
static void test_int_faults(void)
{
    struct { uint8_t rights; uint16_t sel; uint16_t off; uint16_t limit; uint8_t vec; uint16_t err; } cases[] = {
        {0x86u, SEL_HANDLER, 0x0000u, 0x07FFu, CPU_EXC_GP, 0x0282u},   /* gate DPL 0 < CPL 3 */
        {0x66u, SEL_HANDLER, 0x0000u, 0x07FFu, CPU_EXC_NP, 0x0282u},   /* not present */
        {0xE6u, SEL_HANDLER, 0x0000u, 0x027Fu, CPU_EXC_GP, 0x0282u},   /* entry 50 beyond the IDT limit */
        {0xE4u, SEL_HANDLER, 0x0000u, 0x07FFu, CPU_EXC_GP, 0x0282u},   /* call gate in the IDT */
        {0xE6u, SEL_DATA, 0x0000u, 0x07FFu, CPU_EXC_GP, SEL_DATA},
        {0xE6u, SEL_CODE_NP, 0x0000u, 0x07FFu, CPU_EXC_NP, SEL_CODE_NP},
        {0xE6u, SEL_CODE_SMALL, 0x0300u, 0x07FFu, CPU_EXC_GP, 0x0000u},
        {0xE6u, 0x0000u, 0x0000u, 0x07FFu, CPU_EXC_GP, 0x0000u},       /* null selector */
    };
    static const uint8_t code[] = {0xCD, 0x50};
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        ring3_load(code, sizeof code);
        put_idt(0x50, cases[i].sel, cases[i].off, cases[i].rights);
        c.idtr_limit = cases[i].limit;
        cpu_step(&c);
        assert_fault(cases[i].vec, cases[i].err, BODY3_IP);
        TEST_ASSERT_EQUAL_UINT8(3, c.cpl);
        TEST_ASSERT_EQUAL_HEX16(R3_SP - 8u, c.r[REG_SP]);   /* only the exception frame */
    }
}

/* A fault in ring 3 handled in ring 0: the error code goes onto the ring-0 stack after the full frame. */
static void test_exception_to_inner_level(void)
{
    static const uint8_t code[] = {0xA0, 0x00, 0x00};   /* MOV AL,[0000] - DS is null in ring 3 */
    ring3_load(code, sizeof code);
    put_idt(CPU_EXC_GP, SEL_CODE, 0x0300u, 0x86u);   /* DPL 0 is fine for an exception */
    cpu_step(&c);
    TEST_ASSERT_EQUAL_UINT8(0, c.cpl);
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0300u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0800u - 12u, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, stack_word(0));   /* error code */
    TEST_ASSERT_EQUAL_HEX16(BODY3_IP, stack_word(1));
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE3 | 3u, stack_word(2));
    TEST_ASSERT_EQUAL_HEX16(R3_SP, stack_word(4));
    TEST_ASSERT_EQUAL_HEX16(SEL_DATA3 | 3u, stack_word(5));
}

/* External interrupt (INTR): no DPL check (gate DPL 0 taken from ring 3). A broken entry: the #NP is delivered
 * itself (an interrupt is benign; error code with EXT = 1); #NP broken too: double fault; #8 broken too: shutdown -
 * INTR does not end it, NMI does. */
static void test_external_interrupt(void)
{
    static const uint8_t nop[] = {0x90, 0x90};
    inta_vector = 0x20;
    ring3_load(nop, sizeof nop);
    c.flags = (uint16_t)(c.flags | FLAG_IF);
    cpu_set_intr(&c, true);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(SEL_HANDLER, c.sreg[SEG_CS] & 0xFFFCu);
    TEST_ASSERT_EQUAL_HEX16(0x0200u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(BODY3_IP, stack_word(0));   /* the interrupted instruction */
    for (int broken = 1; broken <= 3; broken++) {
        ring3_load(nop, sizeof nop);
        put_idt(0x20, SEL_HANDLER, 0x0200u, 0x06u);   /* not present */
        if (broken >= 2)
            put_idt(CPU_EXC_NP, SEL_HANDLER, 0x00B0u, 0x06u);
        if (broken >= 3)
            put_idt(CPU_EXC_DF, SEL_HANDLER, 0x0080u, 0x06u);
        c.flags = (uint16_t)(c.flags | FLAG_IF);
        cpu_set_intr(&c, true);
        cpu_step(&c);
        if (broken == 1) {
            assert_fault(CPU_EXC_NP, 0x20u * 8u + 2u + 1u, BODY3_IP);
        } else if (broken == 2) {
            assert_fault(CPU_EXC_DF, 0x0000u, BODY3_IP);
        } else {
            TEST_ASSERT_TRUE(c.halted);
            TEST_ASSERT_TRUE(c.shutdown);
            TEST_ASSERT_EQUAL_HEX16(SEL_CODE3 | 3u, c.sreg[SEG_CS]);
            TEST_ASSERT_EQUAL_HEX16(R3_SP, c.r[REG_SP]);
            put_idt(0x20, SEL_HANDLER, 0x0200u, 0x86u);   /* even with a working entry now */
            cpu_step(&c);   /* INTR still asserted: no effect */
            TEST_ASSERT_TRUE(c.shutdown);
            TEST_ASSERT_EQUAL_HEX16(SEL_CODE3 | 3u, c.sreg[SEG_CS]);
            TEST_ASSERT_EQUAL_UINT32(0u, cpu_run(&c, 100u));   /* nothing to do */
            cpu_nmi(&c);
            cpu_step(&c);
            TEST_ASSERT_FALSE(c.shutdown);
            TEST_ASSERT_FALSE(c.halted);
            TEST_ASSERT_EQUAL_HEX16(SEL_HANDLER, c.sreg[SEG_CS] & 0xFFFCu);
            TEST_ASSERT_EQUAL_HEX16(CPU_EXC_NMI * 16u, c.ip);
        }
    }
    /* an external interrupt is benign whatever its vector: INTR 0D with a broken entry gives #NP, not #8 */
    inta_vector = CPU_EXC_GP;
    ring3_load(nop, sizeof nop);
    put_idt(CPU_EXC_GP, SEL_HANDLER, 0x00D0u, 0x06u);
    c.flags = (uint16_t)(c.flags | FLAG_IF);
    cpu_set_intr(&c, true);
    cpu_step(&c);
    assert_fault(CPU_EXC_NP, CPU_EXC_GP * 8u + 2u + 1u, BODY3_IP);
    inta_vector = 0x08;
}

/* Room for the frame is checked including the error code: 6 bytes fit (expand-down stack, valid 1000-FFFF), 8 do
 * not - nothing is pushed, the double fault does not fit either: shutdown with SP unchanged. */
static void test_exception_frame_room(void)
{
    static const uint8_t code[] = {0x8E, 0xD0, 0x8E, 0xDB};   /* MOV SS,AX; MOV DS,BX */
    pm_load_cs(code, sizeof code);
    c.r[REG_AX] = SEL_EXPDOWN;
    c.r[REG_BX] = SEL_GATE;   /* #GP(sel): error code */
    cpu_step(&c);
    c.r[REG_SP] = 0x1006u;
    cpu_step(&c);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x1006u, c.r[REG_SP]);
}

/* A fault whose delivery faults (#GP with entry 13 not present): double fault with error code 0, the IP of the
 * faulting instruction. */
static void test_double_fault(void)
{
    static const uint8_t code[] = {0x8E, 0xD8};   /* MOV DS,AX */
    pm_load_cs(code, sizeof code);
    put_idt(CPU_EXC_GP, SEL_HANDLER, 0x00D0u, 0x06u);
    c.r[REG_AX] = SEL_GATE;
    cpu_step(&c);
    assert_fault(CPU_EXC_DF, 0x0000u, BODY2_IP);
}

/* ---- Step 6: tasks ---- */

static uint16_t get16(uint32_t a) { return (uint16_t)(mem[a] | mem[a + 1u] << 8); }

/* Task 2 (TSS2): CS:IP = SEL_CODE:0500, SS:SP = SEL_STACK:0700, DS = SEL_DATA, ES = null, AX..DI = 1111..8888 (SP
 * aside), FLAGS 0002, no LDT. */
static void tss2_init(void)
{
    static const uint16_t regs[8] = {0x1111u, 0x2222u, 0x3333u, 0x4444u, 0x0700u, 0x6666u, 0x7777u, 0x8888u};
    put16(TSS2 + 0x0Eu, 0x0500u);
    put16(TSS2 + 0x10u, 0x0002u);
    for (unsigned i = 0; i < 8u; i++)
        put16(TSS2 + 0x12u + 2u * i, regs[i]);
    put16(TSS2 + 0x22u, 0x0000u);
    put16(TSS2 + 0x24u, SEL_CODE);
    put16(TSS2 + 0x26u, SEL_STACK);
    put16(TSS2 + 0x28u, SEL_DATA);
    put16(TSS2 + 0x2Au, 0x0000u);
}

/* Task 1 with protected-mode selectors everywhere (CS = SEL_CODE, SS = SEL_STACK, DS = SEL_DATA, ES = null) and a
 * busy TSS descriptor; `code` runs at BODYT_IP. */
#define BODYT_IP (BODY2_IP + 15u)
static void task_setup(const uint8_t *code, size_t n)
{
    uint8_t buf[64] = {0xB8, SEL_STACK, 0x00, 0x8E, 0xD0, 0xB8, SEL_DATA, 0x00, 0x8E, 0xD8, 0xB8, 0x00, 0x00,
                       0x8E, 0xC0};
    TEST_ASSERT_TRUE(n + 15u <= sizeof buf);
    memcpy(&buf[15], code, n);
    pm_load_cs(buf, n + 15u);
    for (int i = 0; i < 6; i++)
        cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(BODYT_IP, c.ip);
    mem[GDT + SEL_TSS + 5u] = 0x83u;   /* the running task's TSS is busy */
    tss2_init();
    c.r[REG_AX] = 0xAAAAu;
}

/* JMP to a TSS: state saved into the old TSS, old TSS not busy, new one busy, no back link, NT clear, MSW.TS set. */
static void test_task_jump(void)
{
    static const uint8_t code[] = {0xEA, 0x00, 0x00, SEL_TSS2, 0x00};
    task_setup(code, sizeof code);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(SEL_TSS2, c.tr);
    TEST_ASSERT_EQUAL_HEX32(TSS2, c.tss_base);
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0500u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(SEL_STACK, c.sreg[SEG_SS]);
    TEST_ASSERT_EQUAL_HEX16(0x0700u, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX16(SEL_DATA, c.sreg[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX32(0x060000u, c.seg_base[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX8(0u, c.seg_rights[SEG_ES]);
    TEST_ASSERT_EQUAL_HEX16(0x1111u, c.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(0x8888u, c.r[REG_DI]);
    TEST_ASSERT_EQUAL_HEX16(0u, c.flags & FLAG_NT);
    TEST_ASSERT_TRUE((c.msw & CPU_MSW_TS) != 0u);
    TEST_ASSERT_EQUAL_UINT8(0, c.cpl);
    /* the old task's state */
    TEST_ASSERT_EQUAL_HEX16(BODYT_IP + 5u, get16(TSS + 0x0Eu));
    TEST_ASSERT_EQUAL_HEX16(0xAAAAu, get16(TSS + 0x12u));
    TEST_ASSERT_EQUAL_HEX16(STACK_SP, get16(TSS + 0x1Au));
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE, get16(TSS + 0x24u));
    TEST_ASSERT_EQUAL_HEX16(SEL_STACK, get16(TSS + 0x26u));
    TEST_ASSERT_EQUAL_HEX16(SEL_DATA, get16(TSS + 0x28u));
    TEST_ASSERT_EQUAL_HEX8(0x81u, mem[GDT + SEL_TSS + 5u]);
    TEST_ASSERT_EQUAL_HEX8(0x83u, mem[GDT + SEL_TSS2 + 5u]);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, get16(TSS2));   /* no back link */
}

/* CALL through a task gate (back link, NT, the caller stays busy), then IRET in task 2 returns to task 1. */
static void test_task_call_iret(void)
{
    static const uint8_t code[] = {0x9A, 0x00, 0x00, SEL_TASKGATE, 0x00};
    task_setup(code, sizeof code);
    mem[0x010500u] = 0xCF;   /* task 2: IRET */
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(SEL_TSS2, c.tr);
    TEST_ASSERT_EQUAL_HEX16(SEL_TSS, get16(TSS2));
    TEST_ASSERT_TRUE((c.flags & FLAG_NT) != 0u);
    TEST_ASSERT_EQUAL_HEX8(0x83u, mem[GDT + SEL_TSS + 5u]);
    TEST_ASSERT_EQUAL_HEX8(0x83u, mem[GDT + SEL_TSS2 + 5u]);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(SEL_TSS, c.tr);
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(BODYT_IP + 5u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0xAAAAu, c.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(STACK_SP, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX16(SEL_STACK, c.sreg[SEG_SS]);
    TEST_ASSERT_EQUAL_HEX16(0u, c.flags & FLAG_NT);
    TEST_ASSERT_EQUAL_HEX8(0x81u, mem[GDT + SEL_TSS2 + 5u]);   /* task 2 no longer busy */
    TEST_ASSERT_EQUAL_HEX16(0x0501u, get16(TSS2 + 0x0Eu));     /* its IP behind the IRET */
    TEST_ASSERT_EQUAL_HEX16(0u, get16(TSS2 + 0x10u) & FLAG_NT); /* saved with NT = 0 */
}

/* INT through a task gate; an exception through a task gate pushes its error code onto the new task's stack, the old
 * task keeps the faulting instruction's IP (restartable). */
static void test_task_gate_interrupts(void)
{
    static const uint8_t intn[] = {0xCD, 0x60};
    task_setup(intn, sizeof intn);
    put_idt(0x60, SEL_TSS2, 0x0000u, 0x85u);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(SEL_TSS2, c.tr);
    TEST_ASSERT_EQUAL_HEX16(0x0500u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(SEL_TSS, get16(TSS2));
    TEST_ASSERT_TRUE((c.flags & FLAG_NT) != 0u);
    TEST_ASSERT_EQUAL_HEX16(BODYT_IP + 2u, get16(TSS + 0x0Eu));
    static const uint8_t fault[] = {0x8E, 0xDB};   /* MOV DS,BX -> #GP(SEL_GATE) */
    task_setup(fault, sizeof fault);
    put_idt(CPU_EXC_GP, SEL_TSS2, 0x0000u, 0x85u);
    c.r[REG_BX] = SEL_GATE;
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(SEL_TSS2, c.tr);
    TEST_ASSERT_EQUAL_HEX16(0x0500u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0700u - 2u, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX16(SEL_GATE, stack_word(0));
    TEST_ASSERT_EQUAL_HEX16(BODYT_IP, get16(TSS + 0x0Eu));
}

/* Faults before the switch leave everything as it was: busy / not present / too small TSS, bad task gates, privilege,
 * IRET to a back link that is not busy. */
static void test_task_switch_faults(void)
{
    struct { uint8_t op; uint8_t sel; uint8_t tss2_rights; uint16_t tss2_limit; uint8_t gate_rights;
             uint16_t gate_target; uint8_t vec; uint16_t err; } cases[] = {
        {0xEA, SEL_TSS2, 0x83u, 0x2Bu, 0x85u, SEL_TSS2, CPU_EXC_GP, SEL_TSS2},       /* busy */
        {0x9A, SEL_TSS2, 0x01u, 0x2Bu, 0x85u, SEL_TSS2, CPU_EXC_NP, SEL_TSS2},       /* not present */
        {0xEA, SEL_TSS2, 0x81u, 0x20u, 0x85u, SEL_TSS2, CPU_EXC_TS, SEL_TSS2},       /* limit < 2B */
        {0x9A, SEL_TASKGATE, 0x81u, 0x2Bu, 0x05u, SEL_TSS2, CPU_EXC_NP, SEL_TASKGATE}, /* gate not present */
        {0x9A, SEL_TASKGATE, 0x81u, 0x2Bu, 0x85u, SEL_LDT, CPU_EXC_GP, SEL_LDT},     /* gate -> not a TSS */
        {0x9A, SEL_TASKGATE, 0x81u, 0x2Bu, 0x85u, SEL_TSS2 | 4u, CPU_EXC_GP, SEL_TSS2 | 4u},   /* TSS in the LDT */
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        uint8_t code[] = {cases[i].op, 0x00, 0x00, cases[i].sel, 0x00};
        task_setup(code, sizeof code);
        mem[GDT + SEL_TSS2 + 5u] = cases[i].tss2_rights;
        put16(GDT + SEL_TSS2, cases[i].tss2_limit);
        put_gate(SEL_TASKGATE / 8u, cases[i].gate_target, 0x0000u, 0u, cases[i].gate_rights);
        cpu_step(&c);
        assert_fault(cases[i].vec, cases[i].err, BODYT_IP);
        TEST_ASSERT_EQUAL_HEX16(SEL_TSS, c.tr);
        TEST_ASSERT_EQUAL_HEX16(0xAAAAu, c.r[REG_AX]);
        TEST_ASSERT_EQUAL_HEX8(0x83u, mem[GDT + SEL_TSS + 5u]);
    }
    /* a TSS descriptor in the LDT is not accepted (#GP(sel)), even when the LDT holds one */
    static const uint8_t via_ldt[] = {0x9A, 0x00, 0x00, SEL_TASKGATE, 0x00};
    task_setup(via_ldt, sizeof via_ldt);
    put_desc(LDT, 1, TSS2, 0x002Bu, 0x81u);
    c.ldt_base = LDT;   /* as after LLDT SEL_LDT */
    c.ldt_limit = 0x000Fu;
    c.ldt_rights = 0x82u;
    put_gate(SEL_TASKGATE / 8u, SEL_LDT_DATA, 0x0000u, 0u, 0x85u);
    cpu_step(&c);
    assert_fault(CPU_EXC_GP, SEL_LDT_DATA, BODYT_IP);
    TEST_ASSERT_EQUAL_HEX16(SEL_TSS, c.tr);
    /* ring 3: TSS and task gate with DPL 0 -> #GP; the DPL 3 task gate switches */
    struct { uint8_t sel; bool ok; } r3[] = {{SEL_TSS2, false}, {SEL_TASKGATE, false}, {SEL_TASKGATE3, true}};
    for (size_t i = 0; i < sizeof r3 / sizeof r3[0]; i++) {
        uint8_t code[] = {0xEA, 0x00, 0x00, (uint8_t)(r3[i].sel | 3u), 0x00};
        ring3_load(code, sizeof code);
        mem[GDT + SEL_TSS + 5u] = 0x83u;
        tss2_init();
        cpu_step(&c);
        if (r3[i].ok) {
            TEST_ASSERT_EQUAL_HEX16(SEL_TSS2, c.tr);
            TEST_ASSERT_EQUAL_UINT8(0, c.cpl);   /* task 2 runs at ring 0 */
        } else {
            assert_fault(CPU_EXC_GP, r3[i].sel, BODY3_IP);
        }
    }
    /* IRET with NT to a back link whose TSS is not busy: #TS(link) */
    static const uint8_t iret[] = {0xCF};
    task_setup(iret, sizeof iret);
    put16(TSS, SEL_TSS2);   /* back link of task 1 -> task 2 (available) */
    c.flags = (uint16_t)(c.flags | FLAG_NT);
    cpu_step(&c);
    assert_fault(CPU_EXC_TS, SEL_TSS2, BODYT_IP);
    TEST_ASSERT_EQUAL_HEX16(SEL_TSS, c.tr);
}

/* A bad segment in the new TSS faults in the new task: #TS(DS) with task 2's CS:IP on its stack. */
static void test_task_new_task_fault(void)
{
    static const uint8_t code[] = {0xEA, 0x00, 0x00, SEL_TSS2, 0x00};
    task_setup(code, sizeof code);
    put16(TSS2 + 0x28u, SEL_GATE);   /* DS of task 2: a system descriptor */
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(SEL_TSS2, c.tr);
    assert_fault(CPU_EXC_TS, SEL_GATE, 0x0500u);
    TEST_ASSERT_EQUAL_HEX16(SEL_CODE, stack_word(2));
    TEST_ASSERT_EQUAL_HEX16(0x0700u - 8u, c.r[REG_SP]);
    TEST_ASSERT_EQUAL_HEX16(SEL_GATE, c.sreg[SEG_DS]);   /* the selector is loaded, the segment unusable */
    TEST_ASSERT_EQUAL_HEX8(0u, c.seg_rights[SEG_DS]);
}

/* the new task's LDT selector is invalid (#TS in the new task) - the previous task's LDT cache
 * must not survive under the new LDTR: no valid LDT (ldt_rights 0), so a TI = 1 selector cannot resolve through it. */
static void test_task_invalid_ldt_drops_old_ldt(void)
{
    static const uint8_t code[] = {0xEA, 0x00, 0x00, SEL_TSS2, 0x00};
    task_setup(code, sizeof code);
    c.ldtr = SEL_LDT;   /* task 1 runs with a valid LDT (as after LLDT) */
    c.ldt_base = LDT;
    c.ldt_limit = 0x000Fu;
    c.ldt_rights = 0x82u;
    put16(TSS2 + 0x2Au, SEL_GATE);   /* LDT of task 2: not an LDT descriptor */
    cpu_step(&c);   /* #TS(SEL_GATE) in task 2 - whose SS is not loaded yet, so the delivery itself fails further */
    TEST_ASSERT_EQUAL_HEX16(SEL_TSS2, c.tr);
    TEST_ASSERT_EQUAL_HEX16(SEL_GATE, c.ldtr);
    TEST_ASSERT_EQUAL_HEX8(0u, c.ldt_rights);
    cpu_desc_t d;
    TEST_ASSERT_FALSE(cpu_286_fetch_desc(&c, SEL_LDT_DATA, &d));
}

/* ---- Step 7: exception classes, double fault, shutdown ---- */

/* A benign exception (#UD) whose entry is broken: the #NP is delivered, no double fault. */
static void test_benign_then_fault(void)
{
    static const uint8_t code[] = {0x0F, 0xFF};   /* invalid: #UD */
    pm_load_cs(code, sizeof code);
    put_idt(CPU_EXC_UD, SEL_HANDLER, 0x0060u, 0x06u);
    cpu_step(&c);
    assert_fault(CPU_EXC_NP, CPU_EXC_UD * 8u + 2u + 1u, BODY2_IP);
}

/* #DE is contributory: a divide error whose entry is broken (#NP) gives a double fault. */
static void test_divide_error_double_fault(void)
{
    static const uint8_t code[] = {0xF7, 0xF1};   /* DIV CX with CX = 0 */
    pm_load_cs(code, sizeof code);
    put_idt(CPU_EXC_DE, SEL_HANDLER, 0x0000u, 0x06u);
    c.r[REG_CX] = 0u;
    cpu_step(&c);
    assert_fault(CPU_EXC_DF, 0x0000u, BODY2_IP);
}

/* A ring-3 #GP whose ring-0 handler stack (TSS) has no room: #SS while delivering -> double fault (handled at ring 3
 * by the conforming handler); with #8 also going to ring 0: shutdown, ended by a reset. */
static void test_stack_overflow_double_fault(void)
{
    static const uint8_t code[] = {0xA0, 0x00, 0x00};   /* MOV AL,[0000] with DS null: #GP(0) */
    for (int df_inner = 0; df_inner < 2; df_inner++) {
        ring3_load(code, sizeof code);
        put_idt(CPU_EXC_GP, SEL_CODE, 0x0300u, 0x86u);
        if (df_inner)
            put_idt(CPU_EXC_DF, SEL_CODE, 0x0300u, 0x86u);
        put16(TSS + 2u, 0x0004u);   /* SP0: no room for a frame */
        cpu_step(&c);
        if (!df_inner) {
            assert_fault(CPU_EXC_DF, 0x0000u, BODY3_IP);
            TEST_ASSERT_EQUAL_UINT8(3, c.cpl);
        } else {
            TEST_ASSERT_TRUE(c.shutdown);
            TEST_ASSERT_EQUAL_HEX16(R3_SP, c.r[REG_SP]);
            TEST_ASSERT_EQUAL_HEX16(BODY3_IP, c.ip);
            cpu_reset(&c);
            TEST_ASSERT_FALSE(c.shutdown);
            TEST_ASSERT_FALSE(c.halted);
            TEST_ASSERT_FALSE(cpu_286_pm(&c));
        }
    }
}

void run_cpu_286_pm_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_pm_instructions_invalid_in_real_mode);
    RUN_TEST(test_enter_protected_mode);
    RUN_TEST(test_lldt_ltr);
    RUN_TEST(test_lldt_ltr_faults);
    RUN_TEST(test_lar_lsl);
    RUN_TEST(test_lar_ldt_entry);
    RUN_TEST(test_verr_verw);
    RUN_TEST(test_arpl);
    RUN_TEST(test_mark_accessed);
    RUN_TEST(test_load_ds);
    RUN_TEST(test_load_ds_rules);
    RUN_TEST(test_load_ss_rules);
    RUN_TEST(test_pop_sreg);
    RUN_TEST(test_les_fault_keeps_register);
    RUN_TEST(test_far_jump);
    RUN_TEST(test_far_call_return);
    RUN_TEST(test_far_call_return_faults);
    RUN_TEST(test_iret);
    RUN_TEST(test_data_access_checks);
    RUN_TEST(test_cs_access_checks);
    RUN_TEST(test_stack_limit);
    RUN_TEST(test_popa_at_stack_limit);
    RUN_TEST(test_pusha_expand_down_stack);
    RUN_TEST(test_pusha_popa_wrap_full_stack);
    RUN_TEST(test_lldt_ltr_refused_outside_run);
    RUN_TEST(test_fetch_limit);
    RUN_TEST(test_mode_switch_and_real_mode_limits);
    RUN_TEST(test_popf_rules);
    RUN_TEST(test_iret_sets_iopl);
    RUN_TEST(test_iopl_sensitive);
    RUN_TEST(test_privileged_instructions);
    RUN_TEST(test_loadall_flags_pm);
    RUN_TEST(test_retf_outer_level);
    RUN_TEST(test_retf_outer_faults);
    RUN_TEST(test_call_gate_inner_round_trip);
    RUN_TEST(test_call_gate_same_level);
    RUN_TEST(test_call_gate_faults);
    RUN_TEST(test_call_inner_stack_faults);
    RUN_TEST(test_far_call_stack_room);
    RUN_TEST(test_iret_outer_level);
    RUN_TEST(test_int_same_level);
    RUN_TEST(test_int_inner_level_round_trip);
    RUN_TEST(test_int_faults);
    RUN_TEST(test_exception_to_inner_level);
    RUN_TEST(test_external_interrupt);
    RUN_TEST(test_double_fault);
    RUN_TEST(test_exception_frame_room);
    RUN_TEST(test_task_jump);
    RUN_TEST(test_task_call_iret);
    RUN_TEST(test_task_gate_interrupts);
    RUN_TEST(test_task_switch_faults);
    RUN_TEST(test_task_new_task_fault);
    RUN_TEST(test_task_invalid_ldt_drops_old_ldt);
    RUN_TEST(test_benign_then_fault);
    RUN_TEST(test_stack_overflow_double_fault);
    RUN_TEST(test_divide_error_double_fault);
}
