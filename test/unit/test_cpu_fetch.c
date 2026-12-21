/* test/unit/test_cpu_fetch.c - instruction fetch through the bus's code window (fetch_window).
 *
 * Every case runs the same code once through a bus without fetch_window (the reference path: one read8 per
 * instruction byte) and once or many times through a bus with a code window of varying size, and requires
 * identical results: registers, flags, IP, cycles and the whole 1 MB of memory. Window sizes 1..9 with every
 * phase make each instruction byte land on a "cache line end" at least once; a full window (up to the end of
 * memory) checks that the core itself stops at an IP wrap (FFFF -> 0000 within CS).
 * The window is kept across instructions (asked for again only when CS:IP leaves it or window_gen
 * changed) and decoded in place - the last tests below check exactly that, plus self-modifying code.
 * Every interrupt vector points to a HLT at 0050:0000, so an instruction that faults (e.g. > 10 bytes: #13) also ends
 * the run - identically on both CPUs.
 */
#include <string.h>

#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"
#include "test_suites.h"
#include "unity.h"

#define MEM_SIZE (1u << 20)

typedef struct {
    uint8_t mem[MEM_SIZE];
    uint32_t line;        /* 0 = window up to the end of memory, else simulated cache line size */
    uint32_t phase;       /* shifts the simulated line boundaries */
    bool null_window;     /* fetch_window returns NULL (allowed: core falls back to read8) */
    unsigned read8_calls;
    unsigned window_calls;
    const uint8_t *alt;   /* non-NULL: fetch_window hands out this buffer (as if a cache line copy) */
} fetch_bus_t;

static fetch_bus_t ref_bus;   /* no fetch_window */
static fetch_bus_t win_bus;   /* with fetch_window */

static uint8_t rd8(void *ctx, uint32_t a)
{
    fetch_bus_t *b = ctx;
    b->read8_calls++;
    return b->mem[a & 0xFFFFFu];
}
static void wr8(void *ctx, uint32_t a, uint8_t v) { ((fetch_bus_t *)ctx)->mem[a & 0xFFFFFu] = v; }
static uint16_t rd16(void *ctx, uint32_t a) { return (uint16_t)(rd8(ctx, a) | (uint16_t)(rd8(ctx, a + 1u) << 8)); }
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
    fetch_bus_t *b = ctx;
    b->window_calls++;
    if (b->alt != NULL) {
        *avail = 16u;
        return b->alt;
    }
    if (b->null_window) {
        *avail = 0u;
        return NULL;
    }
    *avail = MEM_SIZE - lin;   /* contiguous up to the end of guest memory */
    if (b->line != 0u) {
        uint32_t to_line_end = b->line - ((lin + b->phase) % b->line);
        if (to_line_end < *avail)
            *avail = to_line_end;
    }
    return &b->mem[lin];
}

static cpu_t ref_cpu;
static cpu_t win_cpu;

static void init_pair(void)
{
    cpu_bus_t bus = {&ref_bus, rd8, wr8, rd16, wr16, in8, out8, in16, out16, inta, NULL, NULL};
    cpu_init(&ref_cpu, &bus);
    bus.ctx = &win_bus;
    bus.fetch_window = fetch_window;
    cpu_init(&win_cpu, &bus);
}

/* Common start state; the window CPU gets an identical copy of memory and registers. */
static void setup_regs(cpu_t *c, uint16_t cs, uint16_t ip)
{
    cpu_set_sreg(c, SEG_CS, cs);
    c->ip = ip;
    cpu_set_sreg(c, SEG_DS, 0x2000);
    cpu_set_sreg(c, SEG_ES, 0x3000);
    cpu_set_sreg(c, SEG_SS, 0x4000);
    c->r[REG_SP] = 0x8000;
    c->r[REG_BX] = 0x0010;
    c->r[REG_BP] = 0x0020;
    c->r[REG_SI] = 0x0030;
    c->r[REG_DI] = 0x0040;
    c->r[REG_CX] = 3;
}

/* Runs both CPUs until HLT (or max_steps) and requires identical state. Returns the step count. */
static unsigned run_and_compare(unsigned max_steps)
{
    uint32_t ref_cycles = 0u;
    uint32_t win_cycles = 0u;
    unsigned steps = 0u;
    while (steps < max_steps && !ref_cpu.halted) {
        ref_cycles += cpu_step(&ref_cpu);
        win_cycles += cpu_step(&win_cpu);
        steps++;
        TEST_ASSERT_EQUAL_HEX16(ref_cpu.ip, win_cpu.ip);
    }
    TEST_ASSERT_TRUE(ref_cpu.halted);
    TEST_ASSERT_TRUE(win_cpu.halted);
    TEST_ASSERT_EQUAL_HEX16_ARRAY(ref_cpu.r, win_cpu.r, 8);
    TEST_ASSERT_EQUAL_HEX16_ARRAY(ref_cpu.sreg, win_cpu.sreg, 4);
    TEST_ASSERT_EQUAL_HEX16(ref_cpu.ip, win_cpu.ip);
    TEST_ASSERT_EQUAL_HEX16(ref_cpu.flags, win_cpu.flags);
    TEST_ASSERT_EQUAL_UINT32(ref_cycles, win_cycles);
    TEST_ASSERT_TRUE(memcmp(ref_bus.mem, win_bus.mem, MEM_SIZE) == 0);
    return steps;
}

#define HANDLER_LIN 0x00500u   /* 0050:0000: HLT, the target of every interrupt vector */

static void load_both(uint16_t cs, uint16_t ip, const uint8_t *code, size_t n)
{
    memset(ref_bus.mem, 0, MEM_SIZE);
    for (unsigned v = 0; v < 256u; v++)
        ref_bus.mem[v * 4u + 2u] = (uint8_t)(HANDLER_LIN >> 4);
    ref_bus.mem[HANDLER_LIN] = 0xF4;
    for (size_t i = 0; i < n; i++)
        ref_bus.mem[cpu_lin(cs, (uint16_t)(ip + i))] = code[i];
    memcpy(win_bus.mem, ref_bus.mem, MEM_SIZE);
    ref_bus.read8_calls = 0u;
    win_bus.read8_calls = 0u;
    win_bus.window_calls = 0u;
    win_bus.alt = NULL;
    init_pair();
    setup_regs(&ref_cpu, cs, ip);
    setup_regs(&win_cpu, cs, ip);
}

/* Mixed code: long ModRM + disp16 + imm16 forms, prefix chains, one 9-byte instruction (longer than the
 * 8-byte buffer), near call/ret, REP STOSW (re-decoded per iteration), short jump. Ends with HLT. */
static const uint8_t PROG_BASE[] = {
    0x2E, 0x3E, 0xF0, 0xC7, 0x87, 0x34, 0x12, 0x78, 0x56,   /* cs: ds: lock mov word [bx+1234h], 5678h */
    0x81, 0x86, 0x00, 0x02, 0x11, 0x11,                     /* add word [bp+0200h], 1111h */
    0x26, 0x80, 0x06, 0x10, 0x00, 0x7F,                     /* add byte es:[0010h], 7Fh */
    0xB8, 0x34, 0x12,                                       /* mov ax, 1234h */
    0x05, 0x01, 0x01,                                       /* add ax, 0101h */
    0x8B, 0x1E, 0x10, 0x00,                                 /* mov bx, [0010h] */
    0x36, 0x8B, 0x97, 0x00, 0x02,                           /* mov dx, ss:[bx+0200h] */
    0xE8, 0x03, 0x00,                                       /* call +3 */
    0xEB, 0x05,                                             /* jmp +5 (to rep stosw) */
    0x90,                                                   /* (skipped) */
    0x83, 0xC0, 0xFF,                                       /* sub: add ax, -1 */
    0xC3,                                                   /* ret */
    0xF3, 0xAB,                                             /* rep stosw (CX = 3) */
    0x2E, 0x26, 0x36, 0x3E, 0x2E, 0x26, 0x36, 0x26,
    0x8A, 0x07,                                             /* 8 prefixes + mov al, es:[bx] (10 bytes, the 286 max) */
    0xF4,                                                   /* hlt */
};

/* 186/286 extras: ENTER, IMUL r16,r/m16,imm16 with disp16, PUSH imm8, shift by imm8, 0F system instructions with
 * a memory operand. */
static const uint8_t PROG_286[] = {
    0x2E, 0x69, 0x87, 0x00, 0x01, 0x34, 0x12,               /* imul ax, cs:[bx+0100h], 1234h */
    0xC8, 0x08, 0x00, 0x00,                                 /* enter 8, 0 */
    0x26, 0x0F, 0x01, 0x26, 0x00, 0x02,                     /* smsw es:[0200h] */
    0x26, 0x26, 0x0F, 0x01, 0x87, 0x00, 0x02,               /* sgdt es:[bx+0200h] (2 prefixes) */
    0x6A, 0xFE,                                             /* push -2 */
    0x26, 0xC1, 0xA7, 0x00, 0x02, 0x03,                     /* shl word es:[bx+0200h], 3 */
    0x26, 0x26, 0x26, 0x26, 0x2E, 0x69, 0x87, 0x00, 0x01, 0x34, 0x12,
                                                            /* 5 prefixes + imul (11 bytes: #13) */
    0xF4,
};

static void check_all_windows(const uint8_t *code, size_t n, uint16_t cs, uint16_t ip)
{
    /* full window (up to memory end) */
    load_both(cs, ip, code, n);
    win_bus.line = 0u;
    win_bus.null_window = false;
    run_and_compare(200u);
    /* windows ending after 1..9 bytes, every phase */
    for (uint32_t line = 1u; line <= 9u; line++) {
        for (uint32_t phase = 0u; phase < line; phase++) {
            load_both(cs, ip, code, n);
            win_bus.line = line;
            win_bus.phase = phase;
            win_bus.null_window = false;
            run_and_compare(200u);
        }
    }
    /* fetch_window returning NULL / 0 */
    load_both(cs, ip, code, n);
    win_bus.null_window = true;
    run_and_compare(200u);
    win_bus.null_window = false;
}

/* (a) without fetch_window every instruction byte goes through read8, exactly as before. */
static void test_no_window_uses_read8(void)
{
    static const uint8_t code[] = {0xB8, 0x34, 0x12, 0xF4};   /* mov ax, 1234h; hlt */
    load_both(0x1000, 0x0100, code, sizeof code);
    cpu_step(&ref_cpu);
    TEST_ASSERT_EQUAL_HEX16(0x1234, ref_cpu.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(0x0103, ref_cpu.ip);
    TEST_ASSERT_EQUAL_UINT(3u, ref_bus.read8_calls);
}

/* With a full window the instruction bytes come from the window, not from read8. */
static void test_window_bypasses_read8(void)
{
    static const uint8_t code[] = {0xB8, 0x34, 0x12, 0xF4};
    load_both(0x1000, 0x0100, code, sizeof code);
    win_bus.line = 0u;
    win_bus.null_window = false;
    cpu_step(&win_cpu);
    TEST_ASSERT_EQUAL_HEX16(0x1234, win_cpu.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(0x0103, win_cpu.ip);
    TEST_ASSERT_EQUAL_UINT(0u, win_bus.read8_calls);
}

/* (b) windows of 1..9 bytes (line end mid-instruction) give the same results as the reference. */
static void test_short_windows_match_reference(void)
{
    check_all_windows(PROG_BASE, sizeof PROG_BASE, 0x1000, 0x0100);
}

static void test_short_windows_match_reference_286(void)
{
    check_all_windows(PROG_286, sizeof PROG_286, 0x1000, 0x0100);
}

/* (c) an instruction across IP = FFFF continues at CS:0000, not at the physically next byte. */
static void test_insn_across_ip_wrap(void)
{
    static const uint8_t code[] = {
        0xC7, 0x06, 0x00, 0x02, 0x34, 0x12,   /* FFFC: mov word [0200h], 1234h (imm16 at 0000/0001) */
        0xB8, 0x78, 0x56,                     /* 0002: mov ax, 5678h */
        0xF4,
    };
    /* code starts at IP FFFC: bytes FFFC..FFFF, then 0000.. (load_both wraps the 16-bit offset) */
    load_both(0x1000, 0xFFFC, code, sizeof code);
    /* poison the physically following bytes (1000:FFFF + 1 = linear 0x20000) */
    for (uint32_t i = 0; i < 16u; i++) {
        ref_bus.mem[0x20000u + i] = 0xEE;
        win_bus.mem[0x20000u + i] = 0xEE;
    }
    win_bus.line = 0u;
    win_bus.null_window = false;
    run_and_compare(10u);
    TEST_ASSERT_EQUAL_HEX8(0x34, win_bus.mem[0x20200u]);
    TEST_ASSERT_EQUAL_HEX8(0x12, win_bus.mem[0x20201u]);
    TEST_ASSERT_EQUAL_HEX16(0x5678, win_cpu.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(0x0006, win_cpu.ip);   /* past the HLT at 0005 */

    /* every IP start near the wrap, with every window size */
    for (uint16_t start = 0xFFF6; start != 0x0002; start++)
        check_all_windows(PROG_BASE, sizeof PROG_BASE, 0x1000, start);
}

/* The 1 MB wrap of the linear address (CS = FFFF) also stays exact. */
static void test_insn_across_1mb_wrap(void)
{
    for (uint16_t start = 0x000A; start != 0x0012; start++)
        check_all_windows(PROG_BASE, sizeof PROG_BASE, 0xFFFF, start);
}

/* (d) prefix chains longer than the buffer (and beyond CPU_MAX_PREFIXES) decode like the reference. */
static void test_long_prefix_chains(void)
{
    static const size_t COUNTS[] = {0, 1, 6, 7, 8, 9, 15, 16, 17, 20};
    uint8_t code[40];
    for (size_t k = 0; k < sizeof COUNTS / sizeof COUNTS[0]; k++) {
        size_t np = COUNTS[k];
        size_t n = 0;
        for (size_t i = 0; i < np; i++)
            code[n++] = (i & 1u) ? 0x26 : 0x2E;
        code[n++] = 0x8B;   /* mov ax, [bx+1234h] */
        code[n++] = 0x87;
        code[n++] = 0x34;
        code[n++] = 0x12;
        code[n++] = 0xF4;
        check_all_windows(code, n, 0x1000, 0x0100);   /* more than 10 bytes: #13 on both */
    }
}

/* Straight-line code within one window asks the bus only once; a jump out of it (here a far jump to
 * linear 08000h, below the window that starts at 10100h) asks again. */
static void test_window_kept_across_instructions(void)
{
    static const uint8_t code[] = {
        0xB8, 0x34, 0x12,               /* mov ax, 1234h */
        0x05, 0x01, 0x00,               /* add ax, 1 */
        0x40,                           /* inc ax */
        0xEA, 0x00, 0x00, 0x00, 0x08,   /* jmp 0800:0000 */
    };
    load_both(0x1000, 0x0100, code, sizeof code);
    win_bus.mem[0x08000u] = 0xF4;   /* hlt */
    win_bus.line = 0u;
    win_bus.null_window = false;
    for (int i = 0; i < 4; i++)
        cpu_step(&win_cpu);
    TEST_ASSERT_EQUAL_UINT(1u, win_bus.window_calls);
    TEST_ASSERT_EQUAL_HEX16(0x1236, win_cpu.r[REG_AX]);
    cpu_step(&win_cpu);
    TEST_ASSERT_TRUE(win_cpu.halted);
    TEST_ASSERT_EQUAL_UINT(2u, win_bus.window_calls);
    TEST_ASSERT_EQUAL_UINT(0u, win_bus.read8_calls);
}

/* A window that ends (cache line end) is asked for again at the next instruction outside it; backwards jumps
 * below the window start too. Compared against the read8 reference. */
static void test_window_refill_on_leaving(void)
{
    static const uint8_t code[] = {
        0xB9, 0x05, 0x00,   /* mov cx, 5 */
        0x40,               /* l: inc ax */
        0x43,               /* inc bx */
        0xE2, 0xFC,         /* loop l */
        0xF4,               /* hlt */
    };
    load_both(0x1000, 0x0100, code, sizeof code);
    win_bus.line = 4u;   /* lines of 4 bytes: the loop spans two of them */
    win_bus.phase = 0u;
    win_bus.null_window = false;
    run_and_compare(100u);
    TEST_ASSERT_EQUAL_HEX16(5, win_cpu.r[REG_AX]);
    TEST_ASSERT_TRUE(win_bus.window_calls > 2u);
}

/* window_gen: after the bus bumps the generation the core asks again and decodes from the new pointer (here a
 * different buffer, standing in for a refilled cache line); without a bump it keeps using the old one. */
static void test_window_gen_forces_refill(void)
{
    static const uint8_t code[] = {0xB0, 0x11, 0xB0, 0x22, 0xB0, 0x33, 0xF4};   /* mov al,11h/22h/33h; hlt */
    static uint8_t alt[16];
    static uint32_t gen;
    load_both(0x1000, 0x0100, code, sizeof code);
    cpu_bus_t bus = win_cpu.bus;
    bus.window_gen = &gen;
    cpu_init(&win_cpu, &bus);
    setup_regs(&win_cpu, 0x1000, 0x0100);
    win_bus.line = 0u;
    win_bus.null_window = false;
    gen = 7u;
    cpu_step(&win_cpu);
    TEST_ASSERT_EQUAL_HEX8(0x11, (uint8_t)win_cpu.r[REG_AX]);
    TEST_ASSERT_EQUAL_UINT(1u, win_bus.window_calls);
    /* the "cache line" is replaced: same linear address, new pointer with different contents */
    memset(alt, 0x90, sizeof alt);
    alt[0] = 0xB0;
    alt[1] = 0x99;   /* mov al, 99h at 1000:0102 */
    win_bus.alt = alt;
    cpu_step(&win_cpu);   /* no bump yet: still the old window */
    TEST_ASSERT_EQUAL_HEX8(0x22, (uint8_t)win_cpu.r[REG_AX]);
    TEST_ASSERT_EQUAL_UINT(1u, win_bus.window_calls);
    gen++;
    cpu_step(&win_cpu);   /* bumped: asks again (at 1000:0104) and runs from alt */
    TEST_ASSERT_EQUAL_UINT(2u, win_bus.window_calls);
    TEST_ASSERT_EQUAL_HEX8(0x99, (uint8_t)win_cpu.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(0x0106, win_cpu.ip);
}

/* Self-modifying code with the window kept: a write into the next instruction's bytes (immediate and opcode) is
 * seen when it is decoded, also into the window range already in use - same result as the read8 reference. */
static void test_self_modifying_code(void)
{
    static const uint8_t code[] = {
        0x2E, 0xC6, 0x06, 0x0D, 0x01, 0x55,   /* 0100: mov byte cs:[010Dh], 55h (imm of the mov al below) */
        0x2E, 0xC6, 0x06, 0x0E, 0x01, 0x40,   /* 0106: mov byte cs:[010Eh], 40h (nop -> inc ax) */
        0xB0, 0x11,                           /* 010C: mov al, 11h -> mov al, 55h */
        0x90,                                 /* 010E: nop -> inc ax */
        0xF4,                                 /* 010F: hlt */
    };
    load_both(0x1000, 0x0100, code, sizeof code);
    win_bus.line = 0u;
    win_bus.null_window = false;
    run_and_compare(10u);
    TEST_ASSERT_EQUAL_HEX16(0x0056, win_cpu.r[REG_AX]);
    TEST_ASSERT_EQUAL_UINT(1u, win_bus.window_calls);
}

void run_cpu_fetch_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_no_window_uses_read8);
    RUN_TEST(test_window_bypasses_read8);
    RUN_TEST(test_short_windows_match_reference);
    RUN_TEST(test_short_windows_match_reference_286);
    RUN_TEST(test_insn_across_ip_wrap);
    RUN_TEST(test_insn_across_1mb_wrap);
    RUN_TEST(test_long_prefix_chains);
    RUN_TEST(test_window_kept_across_instructions);
    RUN_TEST(test_window_refill_on_leaving);
    RUN_TEST(test_window_gen_forces_refill);
    RUN_TEST(test_self_modifying_code);
}
