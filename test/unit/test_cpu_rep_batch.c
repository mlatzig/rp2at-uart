/* test/unit/test_cpu_rep_batch.c - REP string iterations run in one go inside cpu_run (no return to the instruction dispatch between iterations), while cpu_step keeps
 * running exactly one iteration.
 *
 * Batching is visible from outside only through the instruction fetch: a stepwise REP re-decodes the prefixes
 * and the opcode for every iteration, a batched one decodes them once per batch. The tests count the fetches of
 * the instruction's first byte (read8 without a code window, fetch_window calls with one) to prove the batch,
 * and compare everything else (registers, flags, memory, cycles, interrupt points) with a cpu_step reference
 * run. With the persistent code window the core asks for a window only when CS:IP leaves it or the
 * bus's window generation changed: this bus bumps g_gen on every data access (every string iteration makes at
 * least one) and never hands out a window that runs across g_first_lin from below, so each decode at
 * g_first_lin after an iteration still shows up as exactly one fetch_window call there.
 * The interruption and resumption semantics must be exactly those of cpu_step:
 *  - REP MOVSB/MOVSW/STOSB/STOSW/LODSB/LODSW/CMPSB/CMPSW/SCASB/SCASW (REP, REPE, REPNE, DF set, segment
 *    override) with large counts in one cpu_run,
 *  - the budget contract mid-REP (cpu_run(budget) = cpu_step sum, same state), continuation over calls,
 *  - INTR raised by a bus write hook after N writes: accepted after exactly iteration N, pushed IP = the first
 *    prefix byte, resumed after IRET; NMI from a read hook; INTR with IF = 0 does not interrupt,
 *  - cpu_step and cpu_run(c, 1) still run exactly one iteration; TF still traps after every iteration,
 *  - STI / MOV SS directly before a REP with INTR pending (exactly one iteration, then the interrupt),
 *    budget sweeps for REPE CMPSB and REPNE SCASW.
 * Every test runs without and with a code window. (The V20 ADD4S/SUB4S/CMP4S and REPC/REPNC cases went with the
 * V20 model.) */
#include <string.h>

#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"
#include "test_suites.h"
#include "unity.h"

static uint8_t mem[1u << 20];
static uint8_t ref_mem[1u << 20];
static uint8_t *g_mem = mem;       /* memory the bus callbacks work on (mem, or ref_mem for the reference) */
static cpu_t c, ref;
static cpu_t *g_cpu = &c;          /* CPU the hooks raise INTR/NMI on */
static bool g_window;
static uint8_t g_inta_vector;
static uint32_t g_first_lin;       /* linear address of the instruction's first byte (fetch counter) */
static uint32_t g_first_fetches;   /* read8 or fetch_window calls at g_first_lin */
static uint32_t g_gen;             /* window generation (bus.window_gen), bumped on every data access */
static uint32_t g_writes;          /* memory writes (byte or word) at or above g_count_from */
static uint32_t g_count_from;
static uint32_t g_fire_at_write;   /* raise g_trigger on this write (1-based, 0 = never) */
static uint32_t g_fire_at_read_lin;
static enum { TRIG_NONE, TRIG_INTR, TRIG_NMI } g_trigger;
static uint16_t g_isr_cx;          /* CX when the handler's OUT 21h ran */
static uint16_t g_isr_pushed_ip;
static uint32_t g_isr_count;

static void fire(void)
{
    if (g_trigger == TRIG_INTR)
        cpu_set_intr(g_cpu, true);
    else if (g_trigger == TRIG_NMI)
        cpu_nmi(g_cpu);
    g_trigger = TRIG_NONE;   /* one-shot */
}

static void count_write(uint32_t a)
{
    if (a >= g_count_from) {
        g_writes++;
        if (g_writes == g_fire_at_write)
            fire();
    }
}

static uint8_t rd8(void *ctx, uint32_t a)
{
    (void)ctx;
    g_gen++;
    if (a == g_first_lin)
        g_first_fetches++;
    if (a == g_fire_at_read_lin)
        fire();
    return g_mem[a];
}
static void wr8(void *ctx, uint32_t a, uint8_t v)
{
    (void)ctx;
    g_gen++;
    g_mem[a] = v;
    count_write(a);
}
static uint16_t rd16(void *ctx, uint32_t a)
{
    (void)ctx;
    g_gen++;
    if (a == g_fire_at_read_lin)
        fire();
    return (uint16_t)(g_mem[a] | g_mem[(a + 1) & 0xFFFFF] << 8);
}
static void wr16(void *ctx, uint32_t a, uint16_t v)
{
    (void)ctx;
    g_gen++;
    g_mem[a] = (uint8_t)v;
    g_mem[(a + 1) & 0xFFFFF] = (uint8_t)(v >> 8);
    count_write(a);
}
static uint8_t in8(void *ctx, uint16_t p) { (void)ctx; (void)p; return 0xFF; }
static void out8(void *ctx, uint16_t p, uint8_t v)
{
    (void)ctx;
    (void)v;
    if (p == 0x21u) {   /* handler: record the interrupted state, lower INTR ("EOI") */
        g_isr_cx = g_cpu->r[REG_CX];
        g_isr_pushed_ip = cpu_rd16(g_cpu, SEG_SS, g_cpu->r[REG_SP]);
        g_isr_count++;
        cpu_set_intr(g_cpu, false);
    }
}
static uint16_t in16(void *ctx, uint16_t p) { (void)ctx; (void)p; return 0xFFFF; }
static void out16(void *ctx, uint16_t p, uint16_t v) { (void)ctx; (void)p; (void)v; }
static uint8_t inta(void *ctx) { (void)ctx; return g_inta_vector; }
static const uint8_t *fetch_window(void *ctx, uint32_t lin, uint32_t *avail)
{
    (void)ctx;
    if (lin == g_first_lin)
        g_first_fetches++;
    *avail = (uint32_t)sizeof mem - lin;
    if (lin < g_first_lin && g_first_lin - lin < *avail)
        *avail = g_first_lin - lin;   /* never across g_first_lin from below (see the header comment) */
    return &g_mem[lin];
}
static const cpu_bus_t BUS_PLAIN = {NULL, rd8, wr8, rd16, wr16, in8, out8, in16, out16, inta, NULL, NULL};
static const cpu_bus_t BUS_WINDOW = {NULL, rd8, wr8, rd16, wr16, in8, out8, in16, out16, inta, fetch_window, &g_gen};

static void set_ivt(uint8_t vector, uint16_t seg, uint16_t off)
{
    uint32_t base = (uint32_t)vector * 4u;
    mem[base + 0] = (uint8_t)off;
    mem[base + 1] = (uint8_t)(off >> 8);
    mem[base + 2] = (uint8_t)seg;
    mem[base + 3] = (uint8_t)(seg >> 8);
}

/* A NOP at 0000:05FF where execution starts, then the code at 0000:0600: cpu_init leaves attn set (conservative
 * reset), so the very first instruction always takes cpu_run's one-step attn path; the NOP absorbs that and the
 * code under test starts with attn clear like in a running machine. SS:SP = 2000:8000, DS = 1000, ES = 5000,
 * INTR vector 0x40 -> 9000:0000 = OUT 21h; IRET. The source area DS:0000.. is filled with a pattern; writes are
 * counted from ES:0000 = 50000h upwards. */
static void load(const uint8_t *code, size_t n)
{
    memset(mem, 0, sizeof mem);
    for (uint32_t i = 0; i < 0x20000u; i++)
        mem[0x10000u + i] = (uint8_t)(i * 7u + (i >> 8));
    g_mem = mem;
    g_cpu = &c;
    g_inta_vector = 0x40;
    g_trigger = TRIG_NONE;
    g_fire_at_write = 0u;
    g_fire_at_read_lin = 0xFFFFFFFFu;
    g_writes = 0u;
    g_count_from = 0x50000u;
    g_first_lin = 0x0600u;
    g_first_fetches = 0u;
    g_isr_cx = 0u;
    g_isr_pushed_ip = 0u;
    g_isr_count = 0u;
    cpu_init(&c, g_window ? &BUS_WINDOW : &BUS_PLAIN);
    cpu_set_sreg(&c, SEG_CS, 0x0000);
    cpu_set_sreg(&c, SEG_SS, 0x2000);
    c.r[REG_SP] = 0x8000;
    cpu_set_sreg(&c, SEG_DS, 0x1000);
    cpu_set_sreg(&c, SEG_ES, 0x5000);
    mem[0x05FF] = 0x90;   /* NOP */
    c.ip = 0x05FF;
    memcpy(&mem[0x0600], code, n);
    set_ivt(g_inta_vector, 0x9000, 0x0000);
    static const uint8_t isr[] = {0xE6, 0x21, 0xCF};   /* OUT 21h,AL; IRET */
    memcpy(&mem[cpu_lin(0x9000, 0x0000)], isr, sizeof isr);
}

#define NOP_CYCLES cpu_cycles_lookup(0x90, false)   /* the lead-in NOP */

/* Snapshot the loaded state as the cpu_step reference (own memory copy; the hooks then act on the reference). */
static void make_ref(void)
{
    memcpy(ref_mem, mem, sizeof mem);
    ref = c;
}

/* Run the reference with cpu_step until it is halted; returns the summed cycles. The hooks (write counter,
 * trigger) are re-armed with the given values, so both runs see the same events. */
static uint32_t run_ref_to_halt(uint32_t fire_at_write, int trigger)
{
    uint8_t *save_mem = g_mem;
    cpu_t *save_cpu = g_cpu;
    g_mem = ref_mem;
    g_cpu = &ref;
    g_writes = 0u;
    g_fire_at_write = fire_at_write;
    g_trigger = (trigger == 1) ? TRIG_INTR : (trigger == 2) ? TRIG_NMI : TRIG_NONE;
    uint32_t cycles = 0u;
    for (uint32_t guard = 0u; !ref.halted && guard < 1000000u; guard++)
        cycles += cpu_step(&ref);
    TEST_ASSERT_TRUE(ref.halted);
    g_mem = save_mem;
    g_cpu = save_cpu;
    return cycles;
}

static void assert_same_as_ref(void)
{
    TEST_ASSERT_EQUAL_MEMORY(ref.r, c.r, sizeof c.r);
    TEST_ASSERT_EQUAL_MEMORY(ref.sreg, c.sreg, sizeof c.sreg);
    TEST_ASSERT_EQUAL_HEX16(ref.ip, c.ip);
    TEST_ASSERT_EQUAL_HEX16(ref.flags, c.flags);
    TEST_ASSERT_EQUAL(ref.rep_active, c.rep_active);
    TEST_ASSERT_EQUAL(ref.halted, c.halted);
    TEST_ASSERT_TRUE(memcmp(ref_mem, mem, sizeof mem) == 0);
}

/* Run c with one cpu_run (large budget) until HLT; returns the cycles. */
static uint32_t run_to_halt(void)
{
    uint32_t cycles = cpu_run(&c, 0x7FFFFFFFu);
    TEST_ASSERT_TRUE(c.halted);
    return cycles;
}

/* ---------------------------------------------------------------------------------------------------------
 * Large counts in one cpu_run
 * --------------------------------------------------------------------------------------------------------- */

/* REP MOVSB with CX = 0xC000 in one cpu_run: everything copied, CX = 0, SI/DI advanced, the instruction decoded
 * once (its first byte fetched once, not 0xC000 times), same state and cycles as the cpu_step reference. */
static void test_rep_movsb_large_cx_one_run(void)
{
    static const uint8_t code[] = {0xF3, 0xA4, 0xF4};   /* REP MOVSB; HLT */
    load(code, sizeof code);
    c.r[REG_CX] = 0xC000;
    c.r[REG_SI] = 0x0010;
    c.r[REG_DI] = 0x0020;
    make_ref();

    uint32_t cycles = run_to_halt();
    TEST_ASSERT_EQUAL_UINT32(1, g_first_fetches);
    TEST_ASSERT_EQUAL_UINT16(0, c.r[REG_CX]);
    TEST_ASSERT_EQUAL_HEX16(0xC010, c.r[REG_SI]);
    TEST_ASSERT_EQUAL_HEX16(0xC020, c.r[REG_DI]);
    TEST_ASSERT_EQUAL_HEX16(0x0603, c.ip);
    TEST_ASSERT_EQUAL_UINT32(0xC000, g_writes);
    TEST_ASSERT_EQUAL_MEMORY(&mem[0x10010], &mem[0x50020], 0xC000);
    TEST_ASSERT_EQUAL_UINT32(NOP_CYCLES + 0xC000u * cpu_cycles_lookup(0xA4, false) + cpu_cycles_lookup(0xF4, false),
                             cycles);

    uint32_t ref_cycles = run_ref_to_halt(0u, 0);
    TEST_ASSERT_EQUAL_UINT32(ref_cycles, cycles);
    assert_same_as_ref();
}

/* One string instruction (with its prefixes) per case, run to HLT in one cpu_run and compared with cpu_step;
 * want_batched: the first byte must be fetched exactly once (the whole REP in one batch). */
static void check_string_case(const uint8_t *insn, size_t n, uint16_t cx, bool df,
                              bool want_batched)
{
    uint8_t code[16];
    memcpy(code, insn, n);
    code[n] = 0xF4;   /* HLT */
    load(code, n + 1u);
    c.r[REG_CX] = cx;
    c.r[REG_SI] = df ? 0x8FFE : 0x0100;
    c.r[REG_DI] = df ? 0x7FFE : 0x0200;
    c.r[REG_AX] = 0x1234;
    if (df)
        c.flags |= FLAG_DF;
    make_ref();
    uint32_t cycles = run_to_halt();
    if (want_batched)
        TEST_ASSERT_EQUAL_UINT32(1, g_first_fetches);
    uint32_t ref_cycles = run_ref_to_halt(0u, 0);
    TEST_ASSERT_EQUAL_UINT32(ref_cycles, cycles);
    assert_same_as_ref();
}

static void test_all_string_ops_batched_match_cpu_step(void)
{
    static const uint8_t ops[] = {0xA4, 0xA5, 0xAA, 0xAB, 0xAC, 0xAD};
    for (size_t i = 0; i < sizeof ops; i++) {
        for (int df = 0; df < 2; df++) {
            uint8_t rep[] = {0xF3, ops[i]};
            check_string_case(rep, sizeof rep, 3000, df != 0, true);
            uint8_t repne[] = {0xF2, ops[i]};   /* F2 repeats MOVS/STOS/LODS unconditionally too */
            check_string_case(repne, sizeof repne, 3000, df != 0, true);
            uint8_t ovr[] = {0x26, 0xF3, ops[i]};   /* ES: override (source only) */
            check_string_case(ovr, sizeof ovr, 3000, df != 0, true);
            uint8_t once[] = {ops[i]};   /* no REP: one iteration regardless of CX */
            check_string_case(once, sizeof once, 3000, df != 0, true);
            check_string_case(rep, sizeof rep, 0, df != 0, true);   /* CX = 0: nothing */
        }
    }
}

/* CMPS/SCAS with REPE/REPNE: the compare terminates early at a planted match or
 * mismatch; the termination point, flags and registers must equal the cpu_step reference. */
static void test_cmps_scas_batched_match_cpu_step(void)
{
    static const uint8_t ops[] = {0xA6, 0xA7, 0xAE, 0xAF};
    static const uint8_t pfx[] = {0xF3, 0xF2};
    for (size_t i = 0; i < sizeof ops; i++) {
        for (int df = 0; df < 2; df++) {
            for (size_t p = 0; p < 2; p++) {
                uint8_t insn[] = {pfx[p], ops[i]};
                for (int variant = 0; variant < 3; variant++) {
                    uint8_t code[3] = {insn[0], insn[1], 0xF4};
                    load(code, sizeof code);
                    c.r[REG_CX] = 2000;
                    c.r[REG_SI] = df ? 0x8FFE : 0x0100;
                    c.r[REG_DI] = df ? 0x7FFE : 0x0200;
                    c.r[REG_AX] = 0x0000;
                    if (df)
                        c.flags |= FLAG_DF;
                    /* variant 0: destination equal to the source / to AX up to a mismatch at 700 items; 1: all
                     * different with one match at 900; 2: equal throughout (runs out of CX) */
                    uint32_t step = (ops[i] & 1u) ? 2u : 1u;
                    for (uint32_t k = 0; k < 2000u; k++) {
                        uint16_t so = (uint16_t)(df ? c.r[REG_SI] - k * step : c.r[REG_SI] + k * step);
                        uint16_t d = (uint16_t)(df ? c.r[REG_DI] - k * step : c.r[REG_DI] + k * step);
                        for (uint32_t b = 0; b < step; b++) {
                            uint8_t src = (ops[i] >= 0xAE) ? 0x00 : mem[cpu_lin(0x1000, (uint16_t)(so + b))];
                            bool eq = (variant == 0) ? (k != 700u) : (variant == 1) ? (k == 900u) : true;
                            mem[cpu_lin(0x5000, (uint16_t)(d + b))] = eq ? src : (uint8_t)(src ^ 0x5Au);
                        }
                    }
                    make_ref();
                    uint32_t cycles = run_to_halt();
                    TEST_ASSERT_EQUAL_UINT32(1, g_first_fetches);
                    uint32_t ref_cycles = run_ref_to_halt(0u, 0);
                    TEST_ASSERT_EQUAL_UINT32(ref_cycles, cycles);
                    assert_same_as_ref();
                }
            }
        }
    }
}

/* ---------------------------------------------------------------------------------------------------------
 * Budget mid-REP
 * --------------------------------------------------------------------------------------------------------- */

/* For every budget up to the HLT on a REP MOVSB (CX = 30) preceded by a NOP: cpu_run(budget) returns
 * the cpu_step sum up to the first sum >= budget and leaves the same state (CX, SI, DI, IP on the prefix,
 * rep_active); a second cpu_run then completes it like the reference. */
static void test_budget_mid_rep_matches_cpu_step(void)
{
    static const uint8_t code[] = {0x90, 0x3E, 0xF3, 0xA4, 0xF4};   /* NOP; DS: REP MOVSB; HLT */
    uint32_t last_budget = 2u * NOP_CYCLES + 30u * cpu_cycles_lookup(0xA4, false) + 1u;   /* HLT starts below */
    for (uint32_t budget = 0u; budget <= last_budget; budget++) {
        load(code, sizeof code);
        c.r[REG_CX] = 30;
        make_ref();
        uint32_t want = 0u, last = 0u;
        g_mem = ref_mem;
        while (want < budget) {
            last = cpu_step(&ref);
            want += last;
        }
        g_mem = mem;
        uint32_t got = cpu_run(&c, budget);
        TEST_ASSERT_EQUAL_UINT32(want, got);
        TEST_ASSERT_TRUE(budget == 0u || got - last < budget);
        assert_same_as_ref();
        run_to_halt();
        run_ref_to_halt(0u, 0);
        assert_same_as_ref();
    }
}

/* Budget sweep for a program prepared by `prepare` (load + registers, ending in HLT): for every budget up to the
 * one where the HLT starts below it, cpu_run(budget) = the cpu_step sum up to the first sum >= budget, same state;
 * then both run to the HLT and match again. */
static void budget_sweep(void (*prepare)(void))
{
    prepare();
    make_ref();
    uint32_t total = run_ref_to_halt(0u, 0);
    uint32_t last_budget = total - cpu_cycles_lookup(0xF4, false) + 1u;
    for (uint32_t budget = 0u; budget <= last_budget; budget++) {
        prepare();
        make_ref();
        uint32_t want = 0u, last = 0u;
        g_mem = ref_mem;
        while (want < budget) {
            last = cpu_step(&ref);
            want += last;
        }
        g_mem = mem;
        uint32_t got = cpu_run(&c, budget);
        TEST_ASSERT_EQUAL_UINT32(want, got);
        TEST_ASSERT_TRUE(budget == 0u || got - last < budget);
        assert_same_as_ref();
        run_to_halt();
        run_ref_to_halt(0u, 0);
        assert_same_as_ref();
    }
}

/* NOP; REPE CMPSB (CX = 30) with a mismatch at item 20: the compare ends early, before CX runs out. */
static void prepare_repe_cmpsb(void)
{
    static const uint8_t code[] = {0x90, 0xF3, 0xA6, 0xF4};
    load(code, sizeof code);
    c.r[REG_CX] = 30;
    c.r[REG_SI] = 0x0100;
    c.r[REG_DI] = 0x0200;
    for (uint32_t k = 0; k < 30u; k++) {
        uint8_t src = mem[0x10100u + k];
        mem[0x50200u + k] = (k == 20u) ? (uint8_t)(src ^ 0x5Au) : src;
    }
}

/* NOP; REPNE SCASW (CX = 30) with AX found at item 15. */
static void prepare_repne_scasw(void)
{
    static const uint8_t code[] = {0x90, 0xF2, 0xAF, 0xF4};
    load(code, sizeof code);
    c.r[REG_CX] = 30;
    c.r[REG_DI] = 0x0200;
    c.r[REG_AX] = 0xA55A;
    for (uint32_t k = 0; k < 60u; k++)
        mem[0x50200u + k] = (uint8_t)k;
    mem[0x50200u + 30u] = 0x5A;
    mem[0x50200u + 31u] = 0xA5;
}

/* The same budget contract for the early-terminating REPE/REPNE forms: a batch cut by the budget must
 * run exactly as many iterations as stepping would start. */
static void test_budget_sweep_repe_repne(void)
{
    budget_sweep(prepare_repe_cmpsb);
    budget_sweep(prepare_repne_scasw);
}

/* Budget end mid-REP with a large count: stopped after exactly ceil(budget / k) STOSB iterations with IP on the
 * first prefix byte and rep_active set, continued by further cpu_run calls of the same budget to completion. */
static void test_budget_end_mid_rep_then_continue(void)
{
    static const uint8_t code[] = {0x26, 0xF3, 0xAA, 0xF4};   /* ES: REP STOSB; HLT */
    load(code, sizeof code);
    c.r[REG_CX] = 50000;
    c.r[REG_AX] = 0x00C3;
    uint32_t k = cpu_cycles_lookup(0xAA, false);
    uint32_t got = cpu_run(&c, NOP_CYCLES + 1000u * k + 1u);   /* NOP, 1001 iterations (last starts below) */
    TEST_ASSERT_EQUAL_UINT32(NOP_CYCLES + 1001u * k, got);
    TEST_ASSERT_EQUAL_UINT16(50000u - 1001u, c.r[REG_CX]);
    TEST_ASSERT_EQUAL_HEX16(1001u, c.r[REG_DI]);
    TEST_ASSERT_EQUAL_HEX16(0x0600, c.ip);
    TEST_ASSERT_TRUE(cpu_in_rep(&c));
    TEST_ASSERT_EQUAL_UINT32(1, g_first_fetches);
    uint32_t calls = 1u;
    while (!c.halted) {
        cpu_run(&c, 1000u * k);
        calls++;
        TEST_ASSERT_TRUE(calls < 100u);
    }
    TEST_ASSERT_EQUAL_UINT32(50u, calls);   /* 1001 + 48 * 1000 + (999 + HLT) */
    TEST_ASSERT_EQUAL_UINT32(calls, g_first_fetches);   /* one decode per call (the HLT is not counted) */
    TEST_ASSERT_EQUAL_UINT16(0, c.r[REG_CX]);
    TEST_ASSERT_EQUAL_HEX16(50000u, c.r[REG_DI]);
    TEST_ASSERT_EQUAL_UINT32(50000u, g_writes);
    TEST_ASSERT_EQUAL_HEX8(0xC3, mem[0x50000u + 49999u]);
    TEST_ASSERT_EQUAL_HEX8(0x00, mem[0x50000u + 50000u]);
}

/* ---------------------------------------------------------------------------------------------------------
 * Interrupts mid-REP
 * --------------------------------------------------------------------------------------------------------- */

/* INTR raised by the bus while it performs write N of a REP MOVSW (IF = 1): the batch stops after iteration N,
 * the interrupt is accepted right there (CX = count - N in the handler, pushed IP = the ES: override, i.e. the
 * first prefix byte), and after IRET the REP resumes and completes - every word written exactly once, same final
 * state and same cycles as the cpu_step reference. */
static void test_intr_from_write_hook_interrupts_at_iteration(void)
{
    static const uint32_t n_vals[] = {1u, 2u, 777u, 9999u};
    for (size_t t = 0; t < sizeof n_vals / sizeof n_vals[0]; t++) {
        uint32_t n = n_vals[t];
        static const uint8_t code[] = {0x26, 0xF3, 0xA5, 0xF4};   /* ES: REP MOVSW; HLT (source = ES too) */
        load(code, sizeof code);
        c.flags |= FLAG_IF;
        c.r[REG_CX] = 10000;
        c.r[REG_SI] = 0x8000;
        c.r[REG_DI] = 0x0000;
        for (uint32_t i = 0; i < 0x8000u; i++)
            mem[0x58000u + i] = (uint8_t)(i ^ 0xA5u);
        make_ref();
        g_fire_at_write = n;
        g_trigger = TRIG_INTR;

        uint32_t cycles = run_to_halt();
        TEST_ASSERT_EQUAL_UINT32(1, g_isr_count);
        TEST_ASSERT_EQUAL_UINT16(10000u - n, g_isr_cx);
        TEST_ASSERT_EQUAL_HEX16(0x0600, g_isr_pushed_ip);
        TEST_ASSERT_EQUAL_UINT32(10000u, g_writes);
        TEST_ASSERT_EQUAL_UINT16(0, c.r[REG_CX]);
        TEST_ASSERT_EQUAL_HEX16(0x0604, c.ip);
        TEST_ASSERT_EQUAL_MEMORY(&mem[0x58000], &mem[0x50000], 20000u);
        TEST_ASSERT_EQUAL_UINT32(2, g_first_fetches);   /* before and after the interrupt */

        uint16_t isr_cx = g_isr_cx;
        g_isr_count = 0u;
        uint32_t ref_cycles = run_ref_to_halt(n, 1);
        TEST_ASSERT_EQUAL_UINT32(1, g_isr_count);
        TEST_ASSERT_EQUAL_UINT16(isr_cx, g_isr_cx);
        TEST_ASSERT_EQUAL_UINT32(ref_cycles, cycles);
        assert_same_as_ref();
    }
}

/* NMI raised by the read of a REP LODSB source byte with IF = 0: accepted after that iteration. */
static void test_nmi_from_read_hook_interrupts_at_iteration(void)
{
    static const uint8_t code[] = {0xF3, 0xAC, 0xF4};   /* REP LODSB; HLT */
    load(code, sizeof code);
    c.r[REG_CX] = 5000;
    c.r[REG_SI] = 0x0000;
    set_ivt(2, 0x9000, 0x0000);
    g_fire_at_read_lin = 0x10000u + 1233u;   /* iteration 1234 */
    make_ref();
    g_trigger = TRIG_NMI;
    uint32_t cycles = run_to_halt();
    TEST_ASSERT_EQUAL_UINT32(1, g_isr_count);
    TEST_ASSERT_EQUAL_UINT16(5000u - 1234u, g_isr_cx);
    TEST_ASSERT_EQUAL_HEX16(0x0600, g_isr_pushed_ip);
    TEST_ASSERT_EQUAL_UINT16(0, c.r[REG_CX]);
    TEST_ASSERT_EQUAL_HEX16(5000u, c.r[REG_SI]);
    g_isr_count = 0u;
    uint32_t ref_cycles = run_ref_to_halt(0u, 2);
    TEST_ASSERT_EQUAL_UINT32(1, g_isr_count);
    TEST_ASSERT_EQUAL_UINT32(ref_cycles, cycles);
    assert_same_as_ref();
}

/* INTR raised mid-REP while IF = 0: nothing is accepted, the REP completes (the batch may pause once for the
 * between-instruction check, but no iteration is lost or repeated). */
static void test_intr_with_if_clear_does_not_interrupt(void)
{
    static const uint8_t code[] = {0xF3, 0xAB, 0xF4};   /* REP STOSW; HLT */
    load(code, sizeof code);
    c.r[REG_CX] = 4000;
    c.r[REG_AX] = 0xBEEF;
    make_ref();
    g_fire_at_write = 100u;
    g_trigger = TRIG_INTR;
    uint32_t cycles = run_to_halt();
    TEST_ASSERT_EQUAL_UINT32(0, g_isr_count);
    TEST_ASSERT_TRUE(c.intr);
    TEST_ASSERT_EQUAL_UINT16(0, c.r[REG_CX]);
    TEST_ASSERT_EQUAL_UINT32(4000u, g_writes);
    TEST_ASSERT_TRUE(g_first_fetches <= 3u);   /* batch, the one slow step for the check, batch */
    uint32_t ref_cycles = run_ref_to_halt(100u, 1);
    TEST_ASSERT_EQUAL_UINT32(ref_cycles, cycles);
    assert_same_as_ref();
}

/* INTR asserted between two cpu_run calls (budget ended mid-REP): accepted before the next iteration. */
static void test_intr_between_runs_mid_rep(void)
{
    static const uint8_t code[] = {0xF3, 0xA4, 0xF4};   /* REP MOVSB; HLT */
    load(code, sizeof code);
    c.flags |= FLAG_IF;
    c.r[REG_CX] = 3000;
    uint32_t k = cpu_cycles_lookup(0xA4, false);
    cpu_run(&c, NOP_CYCLES + 500u * k);
    TEST_ASSERT_EQUAL_UINT16(2500, c.r[REG_CX]);
    cpu_set_intr(&c, true);
    run_to_halt();
    TEST_ASSERT_EQUAL_UINT32(1, g_isr_count);
    TEST_ASSERT_EQUAL_UINT16(2500, g_isr_cx);
    TEST_ASSERT_EQUAL_HEX16(0x0600, g_isr_pushed_ip);
    TEST_ASSERT_EQUAL_UINT16(0, c.r[REG_CX]);
    TEST_ASSERT_EQUAL_UINT32(3000u, g_writes);
}

/* STI directly before a REP with INTR already asserted (IF = 0 before): the STI's one-instruction inhibit lets
 * exactly one REP iteration run - inside cpu_run with a large budget too, where only attn (set by STI) keeps that
 * dispatch at one iteration - then the interrupt is accepted with the pushed IP on the REP prefix. */
static void test_sti_before_rep_with_intr_pending(void)
{
    static const uint8_t code[] = {0xFB, 0xF3, 0xAA, 0xF4};   /* STI; REP STOSB; HLT */
    load(code, sizeof code);
    c.r[REG_CX] = 1000;
    c.r[REG_AX] = 0x0077;
    cpu_set_intr(&c, true);   /* IF = 0: held until the STI */
    make_ref();
    uint32_t cycles = run_to_halt();
    TEST_ASSERT_EQUAL_UINT32(1, g_isr_count);
    TEST_ASSERT_EQUAL_UINT16(999, g_isr_cx);
    TEST_ASSERT_EQUAL_HEX16(0x0601, g_isr_pushed_ip);
    TEST_ASSERT_EQUAL_UINT16(0, c.r[REG_CX]);
    TEST_ASSERT_EQUAL_UINT32(1000u, g_writes);
    g_isr_count = 0u;
    uint32_t ref_cycles = run_ref_to_halt(0u, 0);
    TEST_ASSERT_EQUAL_UINT32(1, g_isr_count);
    TEST_ASSERT_EQUAL_UINT16(999, g_isr_cx);
    TEST_ASSERT_EQUAL_UINT32(ref_cycles, cycles);
    assert_same_as_ref();
}

/* MOV SS,[mem] directly before a REP, INTR raised (IF = 1) by the read of its own operand: the MOV SS inhibit lets
 * exactly one REP iteration run, then the interrupt is accepted. */
static void test_mov_ss_before_rep_with_intr_pending(void)
{
    static const uint8_t code[] = {0x8E, 0x16, 0x00, 0x01, 0xF3, 0xA5, 0xF4};   /* MOV SS,[0100]; REP MOVSW; HLT */
    load(code, sizeof code);
    c.flags |= FLAG_IF;
    c.r[REG_CX] = 1000;
    c.r[REG_SI] = 0x0200;
    c.r[REG_DI] = 0x0000;
    mem[0x10100] = 0x00;   /* SS stays 2000h */
    mem[0x10101] = 0x20;
    g_fire_at_read_lin = 0x10100u;
    make_ref();
    g_trigger = TRIG_INTR;
    uint32_t cycles = run_to_halt();
    TEST_ASSERT_EQUAL_UINT32(1, g_isr_count);
    TEST_ASSERT_EQUAL_UINT16(999, g_isr_cx);
    TEST_ASSERT_EQUAL_HEX16(0x0604, g_isr_pushed_ip);
    TEST_ASSERT_EQUAL_UINT16(0, c.r[REG_CX]);
    TEST_ASSERT_EQUAL_UINT32(1000u, g_writes);
    g_isr_count = 0u;
    uint32_t ref_cycles = run_ref_to_halt(0u, 1);   /* the read hook fires on the same operand read */
    TEST_ASSERT_EQUAL_UINT32(1, g_isr_count);
    TEST_ASSERT_EQUAL_UINT16(999, g_isr_cx);
    TEST_ASSERT_EQUAL_UINT32(ref_cycles, cycles);
    assert_same_as_ref();
}

/* cpu_step and cpu_run(c, 1) keep running exactly one iteration. */
static void test_cpu_step_runs_one_iteration(void)
{
    static const uint8_t code[] = {0xF3, 0xA4, 0xF4};
    load(code, sizeof code);
    c.r[REG_CX] = 100;
    TEST_ASSERT_EQUAL_UINT32(NOP_CYCLES, cpu_run(&c, 1u));   /* lead-in NOP; attn now clear */
    TEST_ASSERT_EQUAL_UINT32(cpu_cycles_lookup(0xA4, false), cpu_step(&c));
    TEST_ASSERT_EQUAL_UINT16(99, c.r[REG_CX]);
    TEST_ASSERT_EQUAL_UINT32(cpu_cycles_lookup(0xA4, false), cpu_run(&c, 1u));
    TEST_ASSERT_EQUAL_UINT16(98, c.r[REG_CX]);
    TEST_ASSERT_EQUAL_UINT32(cpu_cycles_lookup(0xA4, false), cpu_step(&c));
    TEST_ASSERT_EQUAL_UINT16(97, c.r[REG_CX]);
    TEST_ASSERT_EQUAL_HEX16(0x0600, c.ip);
}

/* TF set: still a trap after every iteration (attn keeps the REP out of the batch), like cpu_step. The trap handler
 * (vector 1) counts via OUT 21h; IRET returns into the REP. 5 iterations -> 5 traps, then the HLT. */
static void test_tf_traps_every_iteration(void)
{
    static const uint8_t code[] = {0xF3, 0xAA, 0xF4};   /* REP STOSB; HLT */
    load(code, sizeof code);
    set_ivt(1, 0x9000, 0x0000);
    c.ip = 0x0600;   /* no lead-in NOP: it would be traced too */
    c.flags |= FLAG_TF;
    c.r[REG_CX] = 5;
    uint32_t k = cpu_cycles_lookup(0xAA, false);
    cpu_run(&c, 5u * (k + CPU_CYCLES_INTERRUPT_ACK + cpu_cycles_lookup(0xE6, false) + cpu_cycles_lookup(0xCF, false)));
    /* 5 x (iteration, trap, OUT, IRET) */
    TEST_ASSERT_EQUAL_UINT32(5, g_isr_count);
    TEST_ASSERT_EQUAL_UINT16(0, c.r[REG_CX]);
    TEST_ASSERT_EQUAL_HEX16(0x0602, c.ip);
    TEST_ASSERT_EQUAL_UINT32(5, g_first_fetches);
}

#define RUN_BOTH(fn)            \
    do {                        \
        g_window = false;       \
        RUN_TEST(fn);           \
        g_window = true;        \
        RUN_TEST(fn);           \
    } while (0)

void run_cpu_rep_batch_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_BOTH(test_rep_movsb_large_cx_one_run);
    RUN_BOTH(test_all_string_ops_batched_match_cpu_step);
    RUN_BOTH(test_cmps_scas_batched_match_cpu_step);
    RUN_BOTH(test_budget_mid_rep_matches_cpu_step);
    RUN_BOTH(test_budget_sweep_repe_repne);
    RUN_BOTH(test_budget_end_mid_rep_then_continue);
    RUN_BOTH(test_intr_from_write_hook_interrupts_at_iteration);
    RUN_BOTH(test_nmi_from_read_hook_interrupts_at_iteration);
    RUN_BOTH(test_intr_with_if_clear_does_not_interrupt);
    RUN_BOTH(test_intr_between_runs_mid_rep);
    RUN_BOTH(test_sti_before_rep_with_intr_pending);
    RUN_BOTH(test_mov_ss_before_rep_with_intr_pending);
    RUN_BOTH(test_cpu_step_runs_one_iteration);
    RUN_BOTH(test_tf_traps_every_iteration);
    g_window = false;
}
