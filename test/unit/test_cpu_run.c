/* test/unit/test_cpu_run.c - cpu_run(c, budget_cycles) and the attention flag (cpu_t.attn).
 *
 * cpu_run only looks at interrupts/NMI/inhibit/TF/HLT while attn is set, so every event that needs a
 * between-instruction check must set attn - a missed case silently loses an interrupt. The tests here therefore
 * drive every event source through cpu_run without ever touching attn themselves:
 *  - the budget contract (stop at consumed >= budget, at most one step over; budget 0; same cycles and state as
 *    cpu_step), with and without a code window,
 *  - HLT ending cpu_run early (and what counts as an acceptable interrupt then),
 *  - INTR/NMI raised from a bus callback in the middle of an instruction (the real PIC path: OUT -> 8259),
 *  - MOV SS / POP SS / STI inhibit, TF set via POPF and IRET, TF cleared on interrupt entry,
 *  - REP interrupted inside cpu_run and resumed,
 *  - all interrupt scenarios of test_cpu_irq.c, with cpu_run(c, 1) as the step (unlike cpu_step, cpu_run(c, 1)
 *    does not force attn, so these check that attn carries over correctly from one call to the next).
 * Most tests run twice: without and with a code window (fetch_window).
 */
#include <setjmp.h>
#include <string.h>

#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"
#include "test_suites.h"
#include "unity.h"

static uint8_t mem[1u << 20];
static cpu_t c;
static bool g_window;              /* bus offers fetch_window */
static uint8_t g_inta_vector;
static uint32_t g_trigger_addr;    /* reading this linear address (read8 or read16) fires g_trigger */
static uint16_t g_trigger_port;    /* OUT to this port fires g_trigger; OUT 21h lowers INTR */
static enum { TRIG_NONE, TRIG_INTR, TRIG_NMI, TRIG_EXIT, TRIG_RESET, TRIG_ESCAPE } g_trigger;
static jmp_buf g_escape;           /* TRIG_ESCAPE: longjmp out of cpu_run from a bus callback */
static uint32_t g_io_cycles[8];    /* c.run_cycles as seen by each I/O callback */
static unsigned g_io_count;

static void log_io(void)
{
    if (g_io_count < sizeof g_io_cycles / sizeof g_io_cycles[0])
        g_io_cycles[g_io_count] = c.run_cycles;
    g_io_count++;
}

static void fire(void)
{
    if (g_trigger == TRIG_ESCAPE) {
        g_trigger = TRIG_NONE;
        longjmp(g_escape, 1);
    }
    if (g_trigger == TRIG_RESET)
        cpu_reset(&c);
    else if (g_trigger == TRIG_INTR)
        cpu_set_intr(&c, true);
    else if (g_trigger == TRIG_NMI)
        cpu_nmi(&c);
    else if (g_trigger == TRIG_EXIT)
        cpu_request_exit(&c);
    g_trigger = TRIG_NONE;   /* one-shot */
}

static uint8_t rd8(void *ctx, uint32_t a)
{
    (void)ctx;
    if (a == g_trigger_addr)
        fire();
    return mem[a];
}
static void wr8(void *ctx, uint32_t a, uint8_t v) { (void)ctx; mem[a] = v; }
static uint16_t rd16(void *ctx, uint32_t a)
{
    (void)ctx;
    if (a == g_trigger_addr)
        fire();
    return (uint16_t)(mem[a] | mem[(a + 1) & 0xFFFFF] << 8);
}
static void wr16(void *ctx, uint32_t a, uint16_t v)
{
    (void)ctx;
    mem[a] = (uint8_t)v;
    mem[(a + 1) & 0xFFFFF] = (uint8_t)(v >> 8);
}
static uint8_t in8(void *ctx, uint16_t p) { (void)ctx; (void)p; log_io(); return 0xFF; }
static void out8(void *ctx, uint16_t p, uint8_t v)
{
    (void)ctx;
    (void)v;
    log_io();
    if (p == g_trigger_port)
        fire();
    else if (p == 0x21u)
        cpu_set_intr(&c, false);   /* "EOI": the handlers below lower the PIC line this way */
}
static uint16_t in16(void *ctx, uint16_t p) { (void)ctx; (void)p; log_io(); return 0xFFFF; }
static void out16(void *ctx, uint16_t p, uint16_t v) { (void)ctx; (void)p; (void)v; log_io(); }
static uint8_t inta(void *ctx) { (void)ctx; return g_inta_vector; }
static const uint8_t *fetch_window(void *ctx, uint32_t lin, uint32_t *avail)
{
    (void)ctx;
    *avail = (uint32_t)sizeof mem - lin;
    return &mem[lin];
}
static const cpu_bus_t BUS_PLAIN = {NULL, rd8, wr8, rd16, wr16, in8, out8, in16, out16, inta, NULL, NULL};
static const cpu_bus_t BUS_WINDOW = {NULL, rd8, wr8, rd16, wr16, in8, out8, in16, out16, inta, fetch_window, NULL};

static void set_ivt(uint8_t vector, uint16_t seg, uint16_t off)
{
    uint32_t base = (uint32_t)vector * 4u;
    mem[base + 0] = (uint8_t)off;
    mem[base + 1] = (uint8_t)(off >> 8);
    mem[base + 2] = (uint8_t)seg;
    mem[base + 3] = (uint8_t)(seg >> 8);
}

/* Same layout as test_cpu_irq.c: code at 0000:0600, SS:SP = 2000:8000, INTR vector 0x40. */
static void load(const uint8_t *code, size_t n)
{
    memset(mem, 0, sizeof mem);
    g_inta_vector = 0x40;
    g_trigger = TRIG_NONE;
    g_trigger_addr = 0xFFFFFFFFu;
    g_trigger_port = 0xFFFFu;
    g_io_count = 0u;
    cpu_init(&c, g_window ? &BUS_WINDOW : &BUS_PLAIN);
    cpu_set_sreg(&c, SEG_CS, 0x0000);
    c.ip = 0x0600;
    cpu_set_sreg(&c, SEG_SS, 0x2000);
    c.r[REG_SP] = 0x8000;
    memcpy(&mem[0x0600], code, n);
}

static uint16_t pushed_ip(void) { return cpu_rd16(&c, SEG_SS, c.r[REG_SP]); }
static uint16_t pushed_cs(void) { return cpu_rd16(&c, SEG_SS, (uint16_t)(c.r[REG_SP] + 2u)); }
static uint16_t pushed_flags(void) { return cpu_rd16(&c, SEG_SS, (uint16_t)(c.r[REG_SP] + 4u)); }

/* "One step" through cpu_run (no forced attn, unlike cpu_step). */
static uint32_t step(void) { return cpu_run(&c, 1u); }

/* ---------------------------------------------------------------------------------------------------------
 * Budget contract
 * --------------------------------------------------------------------------------------------------------- */

/* Mixed cycle counts (4, 3, 15, 12, 2 + 8 memory, REP STOSB iterations of 11, ...), endless loop. */
static const uint8_t MIX[] = {
    0xB8, 0x34, 0x12,         /* 0600 mov ax, 1234h      4 */
    0x90,                     /* 0603 nop                3 */
    0x50,                     /* 0604 push ax           15 */
    0x5B,                     /* 0605 pop bx            12 */
    0x89, 0x07,               /* 0606 mov [bx], ax      10 */
    0xB9, 0x03, 0x00,         /* 0608 mov cx, 3          4 */
    0xF3, 0xAA,               /* 060B rep stosb   3 x   11 */
    0x26, 0x8B, 0x47, 0x02,   /* 060D mov ax, es:[bx+2] 10 */
    0xEB, 0xED,               /* 0611 jmp 0600          15 */
};

/* For every budget 0..400: cpu_run(budget) returns exactly what cpu_step returns summed up until the sum reaches
 * the budget, and leaves the very same CPU state (registers, flags, IP, REP progress) - i.e. it stops as soon as
 * consumed >= budget, at most one step over. */
static void test_budget_matches_cpu_step_reference(void)
{
    static cpu_t ref;
    for (uint32_t budget = 0u; budget <= 400u; budget++) {
        load(MIX, sizeof MIX);
        cpu_set_sreg(&c, SEG_DS, 0x3000);
        cpu_set_sreg(&c, SEG_ES, 0x4000);
        ref = c;
        uint32_t want = 0u, last = 0u;
        while (want < budget) {
            last = cpu_step(&ref);
            want += last;
        }
        uint32_t got = cpu_run(&c, budget);
        TEST_ASSERT_EQUAL_UINT32(want, got);
        TEST_ASSERT_TRUE(got >= budget);
        TEST_ASSERT_TRUE(budget == 0u || got - last < budget);   /* the last step started below the budget */
        TEST_ASSERT_EQUAL_MEMORY(ref.r, c.r, sizeof c.r);
        TEST_ASSERT_EQUAL_MEMORY(ref.sreg, c.sreg, sizeof c.sreg);
        TEST_ASSERT_EQUAL_HEX16(ref.ip, c.ip);
        TEST_ASSERT_EQUAL_HEX16(ref.flags, c.flags);
        TEST_ASSERT_EQUAL(ref.rep_active, c.rep_active);
    }
}

/* Budget 0 executes nothing; consecutive calls continue seamlessly. */
static void test_budget_zero_and_continuation(void)
{
    static const uint8_t code[] = {0x90, 0x90, 0x90, 0x90, 0x90, 0x90};   /* NOP x 6, 3 cycles each */
    load(code, sizeof code);
    TEST_ASSERT_EQUAL_UINT32(0, cpu_run(&c, 0u));
    TEST_ASSERT_EQUAL_HEX16(0x0600, c.ip);
    TEST_ASSERT_EQUAL_UINT32(12, cpu_run(&c, 10u));   /* 4 NOPs: 9 < 10, 12 >= 10 */
    TEST_ASSERT_EQUAL_HEX16(0x0604, c.ip);
    TEST_ASSERT_EQUAL_UINT32(3, cpu_run(&c, 1u));
    TEST_ASSERT_EQUAL_HEX16(0x0605, c.ip);
}

/* ---------------------------------------------------------------------------------------------------------
 * HLT
 * --------------------------------------------------------------------------------------------------------- */

/* HLT ends cpu_run early (no acceptable interrupt: IF = 0); further calls return 0 at once, also with INTR
 * asserted while IF = 0. An NMI is acceptable regardless of IF and wakes it. */
static void test_hlt_ends_run_early(void)
{
    static const uint8_t code[] = {0x90, 0xF4};   /* NOP; HLT */
    load(code, sizeof code);
    set_ivt(2u, 0x9200, 0x0000);
    mem[cpu_lin(0x9200, 0x0000)] = 0xF4;          /* NMI handler: HLT */

    TEST_ASSERT_EQUAL_UINT32(3u + 2u, cpu_run(&c, 100000u));
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0602, c.ip);
    TEST_ASSERT_EQUAL_UINT32(0, cpu_run(&c, 100000u));

    cpu_set_intr(&c, true);   /* IF = 0: not acceptable */
    TEST_ASSERT_EQUAL_UINT32(0, cpu_run(&c, 100000u));
    TEST_ASSERT_TRUE(c.halted);

    cpu_nmi(&c);
    TEST_ASSERT_EQUAL_UINT32(CPU_CYCLES_INTERRUPT_ACK + 2u, cpu_run(&c, 100000u));   /* NMI, handler's HLT */
    TEST_ASSERT_EQUAL_HEX16(0x9200, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0001, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0602, pushed_ip());
    TEST_ASSERT_TRUE(c.halted);
}

/* Halted with IF = 1: INTR asserted between two cpu_run calls wakes it inside the next call. */
static void test_hlt_woken_by_intr_in_run(void)
{
    static const uint8_t code[] = {0xFB, 0x90, 0xF4, 0x90};   /* STI; NOP; HLT; NOP */
    load(code, sizeof code);
    set_ivt(g_inta_vector, 0x9000, 0x0000);
    static const uint8_t isr[] = {0x90, 0xCF};                 /* NOP; IRET */
    memcpy(&mem[cpu_lin(0x9000, 0x0000)], isr, sizeof isr);

    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0603, c.ip);

    cpu_set_intr(&c, true);
    cpu_run(&c, CPU_CYCLES_INTERRUPT_ACK);   /* exactly the acceptance */
    cpu_set_intr(&c, false);
    TEST_ASSERT_FALSE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x9000, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0603, pushed_ip());

    cpu_run(&c, 2u * cpu_cycles_lookup(0x90, false) + cpu_cycles_lookup(0xCF, false));   /* NOP, IRET, NOP after the HLT */
    TEST_ASSERT_EQUAL_HEX16(0x0000, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0604, c.ip);
    TEST_ASSERT_FALSE(c.halted);
}

/* ---------------------------------------------------------------------------------------------------------
 * Events raised during an instruction (bus callbacks) and by instructions themselves
 * --------------------------------------------------------------------------------------------------------- */

/* Handler at 9000:0000 that just halts (IF = 0 inside, so cpu_run returns there). */
static void halting_handler(uint8_t vector)
{
    set_ivt(vector, 0x9000, 0x0000);
    mem[cpu_lin(0x9000, 0x0000)] = 0xF4;
}

/* OUT to the "PIC" raises INTR from inside the instruction (fast path, IF = 1): accepted right after the OUT,
 * within the same cpu_run call. */
static void test_intr_from_out_callback_accepted_next(void)
{
    static const uint8_t code[] = {0x90, 0x90, 0xE6, 0x20, 0x90, 0x90, 0x90};   /* NOP; NOP; OUT 20h,AL; NOP.. */
    load(code, sizeof code);
    c.flags |= FLAG_IF;
    halting_handler(g_inta_vector);
    g_trigger_port = 0x20;
    g_trigger = TRIG_INTR;

    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x9000, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0604, pushed_ip());     /* right after the OUT */
    TEST_ASSERT_EQUAL_HEX16(0x7FFA, c.r[REG_SP]);     /* exactly one frame */
}

/* Same with an NMI from a memory read (IF = 0): accepted right after the reading instruction. */
static void test_nmi_from_read_callback_accepted_next(void)
{
    static const uint8_t code[] = {0x90, 0xA0, 0x00, 0x05, 0x90, 0x90};   /* NOP; MOV AL,[0500]; NOP; NOP */
    load(code, sizeof code);
    halting_handler(2u);
    g_trigger_addr = 0x00500;
    g_trigger = TRIG_NMI;

    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x9000, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0604, pushed_ip());
}

/* NMI from a memory read of the very first instruction (attn path, from cpu_init): the recomputed attn after that
 * instruction has to keep the pending NMI. */
static void test_nmi_during_attn_path_instruction(void)
{
    static const uint8_t code[] = {0xA0, 0x00, 0x05, 0x90, 0x90};   /* MOV AL,[0500]; NOP; NOP */
    load(code, sizeof code);
    halting_handler(2u);
    g_trigger_addr = 0x00500;
    g_trigger = TRIG_NMI;

    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x9000, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0603, pushed_ip());
}

/* INTR raised while IF = 0 is held until STI (+ one instruction): attn must come back with STI. */
static void test_sti_enables_held_intr(void)
{
    static const uint8_t code[] = {0x90, 0xE6, 0x20, 0x90, 0x90, 0xFB, 0x90, 0x90, 0x90};
    /* 0600 NOP; 0601 OUT 20h,AL (raises INTR, IF = 0); 0603 NOP; 0604 NOP; 0605 STI; 0606 NOP; 0607 NOP */
    load(code, sizeof code);
    halting_handler(g_inta_vector);
    g_trigger_port = 0x20;
    g_trigger = TRIG_INTR;

    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x9000, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0607, pushed_ip());   /* STI, then one more instruction, then accepted */
}

/* INTR held while IF = 0, enabled by POPF (no inhibit: accepted right after the POPF). */
static void test_popf_enables_held_intr(void)
{
    static const uint8_t code[] = {0x90, 0x90, 0x9D, 0x90, 0x90};   /* NOP; NOP; POPF; NOP; NOP */
    load(code, sizeof code);
    halting_handler(g_inta_vector);
    mem[cpu_lin(0x2000, 0x8000)] = 0x02;   /* FLAGS image with IF */
    mem[cpu_lin(0x2000, 0x8001)] = 0x02;
    cpu_set_intr(&c, true);

    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0603, pushed_ip());
}

/* INTR held while IF = 0, enabled by IRET returning to code with IF set. */
static void test_iret_enables_held_intr(void)
{
    static const uint8_t code[] = {0x90, 0xCF};   /* NOP; IRET -> 0000:0700 with IF */
    load(code, sizeof code);
    halting_handler(g_inta_vector);
    mem[0x0700] = 0x90;
    mem[0x0701] = 0x90;
    static const uint8_t frame[] = {0x00, 0x07, 0x00, 0x00, 0x02, 0x02};   /* IP 0700, CS 0000, FLAGS IF */
    memcpy(&mem[cpu_lin(0x2000, 0x8000)], frame, sizeof frame);
    cpu_set_intr(&c, true);

    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0700, pushed_ip());   /* accepted right after the IRET */
}

/* MOV SS,[mem]: the INTR raised by its own operand read lands while int_inhibit is being set - acceptance after
 * MOV SS + one instruction, not right after MOV SS. */
static void test_mov_ss_inhibit_in_run(void)
{
    static const uint8_t code[] = {0x90, 0x8E, 0x16, 0x00, 0x05, 0x90, 0x90, 0x90};
    /* 0600 NOP; 0601 MOV SS,[0500]; 0605 NOP; 0606 NOP */
    load(code, sizeof code);
    c.flags |= FLAG_IF;
    halting_handler(g_inta_vector);
    mem[0x0500] = 0x00;
    mem[0x0501] = 0x20;   /* SS stays 2000 */
    g_trigger_addr = 0x00500;
    g_trigger = TRIG_INTR;

    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0606, pushed_ip());
}

/* POP SS: same, the INTR comes from the stack read of POP SS itself. */
static void test_pop_ss_inhibit_in_run(void)
{
    static const uint8_t code[] = {0x90, 0x17, 0x90, 0x90, 0x90};   /* NOP; POP SS; NOP; NOP */
    load(code, sizeof code);
    c.flags |= FLAG_IF;
    halting_handler(g_inta_vector);
    mem[cpu_lin(0x2000, 0x8000)] = 0x00;
    mem[cpu_lin(0x2000, 0x8001)] = 0x20;   /* SS stays 2000 */
    g_trigger_addr = cpu_lin(0x2000, 0x8000);
    g_trigger = TRIG_INTR;

    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0603, pushed_ip());
    TEST_ASSERT_EQUAL_HEX16(0x7FFC, c.r[REG_SP]);   /* POP SS +2, frame -6 */
}

/* int_inhibit must be consumed by the very next instruction even when nothing else is pending: if MOV SS / POP SS
 * / STI did not set attn, the inhibit would linger (fast path never counts it down) and delay a later INTR by one
 * instruction. Here the INTR comes from an OUT two instructions later and must be accepted right after it. */
static void inhibit_does_not_linger(const uint8_t *first, size_t first_len)
{
    uint8_t code[16];
    static const uint8_t tail[] = {0x90, 0x90, 0xE6, 0x20, 0x90, 0x90, 0x90};   /* NOP; NOP; OUT 20h,AL; NOP.. */
    memcpy(code, first, first_len);
    memcpy(code + first_len, tail, sizeof tail);
    load(code, first_len + sizeof tail);
    c.flags |= FLAG_IF;
    c.r[REG_AX] = 0x2000;                    /* MOV SS,AX keeps SS = 2000 */
    mem[cpu_lin(0x2000, 0x8000)] = 0x00;     /* POP SS image: 2000 */
    mem[cpu_lin(0x2000, 0x8001)] = 0x20;
    halting_handler(g_inta_vector);
    g_trigger_port = 0x20;
    g_trigger = TRIG_INTR;
    cpu_run(&c, 10u);   /* first instruction(s) in one call ... */
    cpu_run(&c, 100000u);   /* ... the rest in the next (attn has to survive across calls, too) */
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16((uint16_t)(0x0600u + first_len + 4u), pushed_ip());   /* right after the OUT */
}
static void test_mov_ss_inhibit_does_not_linger(void)
{
    static const uint8_t first[] = {0x90, 0x8E, 0xD0};   /* NOP; MOV SS,AX */
    inhibit_does_not_linger(first, sizeof first);
}
static void test_pop_ss_inhibit_does_not_linger(void)
{
    static const uint8_t first[] = {0x90, 0x17};   /* NOP; POP SS */
    inhibit_does_not_linger(first, sizeof first);
}
static void test_sti_inhibit_does_not_linger(void)
{
    static const uint8_t first[] = {0x90, 0xFB};   /* NOP; STI */
    inhibit_does_not_linger(first, sizeof first);
}
/* Same with the inhibiting instruction as the very first one after cpu_init: it runs on the attn path, so here
 * the recomputed attn (not the instruction's own attn = true) has to keep the inhibit in view. */
static void test_inhibit_on_attn_path_does_not_linger(void)
{
    static const uint8_t sti[] = {0xFB};
    static const uint8_t mov_ss[] = {0x8E, 0xD0};
    inhibit_does_not_linger(sti, sizeof sti);
    inhibit_does_not_linger(mov_ss, sizeof mov_ss);
}

/* TF set by a POPF that itself runs on the attn path (right after STI, inhibit): the recomputed attn must keep TF
 * in view, otherwise the next instruction runs on the fast path and its trap is lost. */
static void test_tf_set_by_popf_on_attn_path(void)
{
    static const uint8_t code[] = {0x90, 0xFB, 0x9D, 0x90, 0x90, 0x90};   /* NOP; STI; POPF; NOP; NOP; NOP */
    load(code, sizeof code);
    set_ivt(1u, 0x9100, 0x0000);
    mem[cpu_lin(0x9100, 0x0000)] = 0xF4;
    mem[cpu_lin(0x2000, 0x8000)] = 0x00;
    mem[cpu_lin(0x2000, 0x8001)] = 0x01;   /* FLAGS image: TF, IF clear */

    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x9100, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0604, pushed_ip());   /* after the first NOP following POPF */
}

/* TF set by POPF: no trap after the POPF itself (TF was clear before it), trap after the next instruction. The
 * trap handler runs untraced (TF cleared on entry): it executes NOP; NOP; HLT without further traps. */
static void test_tf_set_by_popf_traps_after_next(void)
{
    static const uint8_t code[] = {0x90, 0x9D, 0x90, 0x90, 0x90};   /* NOP; POPF; NOP; NOP; NOP */
    load(code, sizeof code);
    set_ivt(1u, 0x9100, 0x0000);
    static const uint8_t isr[] = {0x90, 0x90, 0xF4};
    memcpy(&mem[cpu_lin(0x9100, 0x0000)], isr, sizeof isr);
    mem[cpu_lin(0x2000, 0x8000)] = 0x00;
    mem[cpu_lin(0x2000, 0x8001)] = 0x01;   /* FLAGS image with TF */

    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x9100, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0003, c.ip);           /* handler ran to its HLT, no detours */
    TEST_ASSERT_EQUAL_HEX16(0x0603, pushed_ip());    /* after the first NOP following POPF */
    TEST_ASSERT_TRUE((pushed_flags() & FLAG_TF) != 0u);
    TEST_ASSERT_EQUAL_HEX16(0x7FFC, c.r[REG_SP]);    /* POPF +2, exactly one frame -6 */
}

/* TF set by IRET: trap after the first instruction at the return address. */
static void test_tf_set_by_iret_traps_after_next(void)
{
    static const uint8_t code[] = {0x90, 0xCF};   /* NOP; IRET -> 0000:0700 with TF */
    load(code, sizeof code);
    set_ivt(1u, 0x9100, 0x0000);
    mem[cpu_lin(0x9100, 0x0000)] = 0xF4;
    mem[0x0700] = 0x90;
    mem[0x0701] = 0x90;
    static const uint8_t frame[] = {0x00, 0x07, 0x00, 0x00, 0x00, 0x01};   /* IP 0700, CS 0000, FLAGS TF */
    memcpy(&mem[cpu_lin(0x2000, 0x8000)], frame, sizeof frame);

    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x9100, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0701, pushed_ip());
}

/* Tracing with TF set: every instruction traps (the trap handler IRETs back with TF still set in the image), so
 * N traced instructions take N trap entries (counted by the handler in memory). The last traced instruction, a
 * POPF, clears TF: its own trap still fires (TF was set before it), the handler then returns with TF clear and
 * the HLT after it ends cpu_run. */
static void test_tf_traces_every_instruction(void)
{
    static const uint8_t code[] = {0x90, 0x40, 0x90, 0x43, 0x9D, 0xF4};   /* NOP; INC AX; NOP; INC BX; POPF; HLT */
    load(code, sizeof code);
    c.flags |= FLAG_TF;
    set_ivt(1u, 0x9100, 0x0000);
    static const uint8_t isr[] = {0x2E, 0xFE, 0x06, 0x00, 0x01, 0xCF};   /* INC BYTE CS:[0100]; IRET */
    memcpy(&mem[cpu_lin(0x9100, 0x0000)], isr, sizeof isr);
    /* POPF image at 2000:8000 = 0000 (TF clear) */

    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0606, c.ip);
    TEST_ASSERT_EQUAL_UINT8(5, mem[cpu_lin(0x9100, 0x0100)]);   /* traps after NOP, INC, NOP, INC, POPF */
    TEST_ASSERT_EQUAL_UINT16(1, c.r[REG_AX]);
    TEST_ASSERT_EQUAL_UINT16(1, c.r[REG_BX]);
    TEST_ASSERT_EQUAL_HEX16(0x8002, c.r[REG_SP]);
    TEST_ASSERT_FALSE((c.flags & FLAG_TF) != 0u);
}

/* REP STOSB interrupted between iterations inside cpu_run: an OUT raises INTR while IF = 0, STI right before the
 * REP lets it in after the first iteration (inhibit); the handler lowers INTR (OUT 21h) and IRETs, the REP
 * resumes with every remaining iteration. */
static void test_rep_interrupted_and_resumed_in_run(void)
{
    static const uint8_t code[] = {0xE6, 0x20, 0xFB, 0xF3, 0xAA, 0xF4};
    /* 0600 OUT 20h,AL (INTR, IF = 0); 0602 STI; 0603 REP STOSB; 0605 HLT */
    load(code, sizeof code);
    cpu_set_sreg(&c, SEG_ES, 0x5000);
    c.r[REG_CX] = 10;
    c.r[REG_DI] = 0x0000;
    c.r[REG_AX] = 0x00AB;
    set_ivt(g_inta_vector, 0x9000, 0x0000);
    static const uint8_t isr[] = {0xE6, 0x21, 0xCF};   /* OUT 21h,AL (lowers INTR); IRET */
    memcpy(&mem[cpu_lin(0x9000, 0x0000)], isr, sizeof isr);
    g_trigger_port = 0x20;
    g_trigger = TRIG_INTR;

    /* OUT, STI, REP iteration 1 (inhibit), accepted -> handler OUT 21h */
    cpu_run(&c, cpu_cycles_lookup(0xE6, false) + cpu_cycles_lookup(0xFB, false) + cpu_cycles_lookup(0xAA, false) +
                    CPU_CYCLES_INTERRUPT_ACK);
    TEST_ASSERT_EQUAL_HEX16(0x9000, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0603, pushed_ip());   /* the REP prefix */
    TEST_ASSERT_EQUAL_UINT16(9, c.r[REG_CX]);
    TEST_ASSERT_FALSE(cpu_in_rep(&c));

    cpu_run(&c, 100000u);      /* handler, IRET, REP resumes for the 9 remaining iterations, HLT */
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0606, c.ip);
    TEST_ASSERT_EQUAL_UINT16(0, c.r[REG_CX]);
    TEST_ASSERT_EQUAL_HEX16(0x000A, c.r[REG_DI]);
    for (uint32_t i = 0; i < 10u; i++)
        TEST_ASSERT_EQUAL_HEX8(0xAB, mem[cpu_lin(0x5000, (uint16_t)i)]);
    TEST_ASSERT_EQUAL_HEX8(0x00, mem[cpu_lin(0x5000, 10u)]);
}

/* ---------------------------------------------------------------------------------------------------------
 * Interrupt scenarios (test_cpu_irq.c) with cpu_run(c, 1) as the step
 * --------------------------------------------------------------------------------------------------------- */

static void test_p1_sti_defers_pending_intr(void)
{
    static const uint8_t code[] = {0xFB, 0x90};
    load(code, sizeof code);
    set_ivt(g_inta_vector, 0x9000, 0x4000);
    cpu_set_intr(&c, true);

    step();
    TEST_ASSERT_EQUAL_HEX16(0x0601, c.ip);
    TEST_ASSERT_TRUE((c.flags & FLAG_IF) != 0u);
    step();
    TEST_ASSERT_EQUAL_HEX16(0x0602, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0000, c.sreg[SEG_CS]);
    step();
    TEST_ASSERT_EQUAL_HEX16(0x9000, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x4000, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0602, pushed_ip());
    TEST_ASSERT_EQUAL_HEX16(0x0000, pushed_cs());
    TEST_ASSERT_TRUE((pushed_flags() & FLAG_IF) != 0u);
    TEST_ASSERT_FALSE((c.flags & FLAG_IF) != 0u);
}

static void test_p1_mov_ss_defers_pending_intr(void)
{
    static const uint8_t code[] = {0x8E, 0xD0, 0x90};
    load(code, sizeof code);
    set_ivt(g_inta_vector, 0x9000, 0x4000);
    c.flags = (uint16_t)(c.flags | FLAG_IF);
    c.r[REG_AX] = 0x3000;

    step();
    TEST_ASSERT_EQUAL_HEX16(0x0602, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x3000, c.sreg[SEG_SS]);
    cpu_set_intr(&c, true);
    step();
    TEST_ASSERT_EQUAL_HEX16(0x0603, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0000, c.sreg[SEG_CS]);
    step();
    TEST_ASSERT_EQUAL_HEX16(0x9000, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x4000, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0603, pushed_ip());
}

static void test_p1_hlt_waits_then_wakes(void)
{
    static const uint8_t code[] = {0xF4};
    load(code, sizeof code);
    set_ivt(g_inta_vector, 0x9000, 0x4000);
    c.flags = (uint16_t)(c.flags | FLAG_IF);

    step();
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0601, c.ip);
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL_UINT32(0, step());   /* cpu_run: halted and idle -> returns at once */
        TEST_ASSERT_TRUE(c.halted);
        TEST_ASSERT_EQUAL_HEX16(0x0601, c.ip);
    }
    cpu_set_intr(&c, true);
    TEST_ASSERT_EQUAL_UINT32(CPU_CYCLES_INTERRUPT_ACK, step());
    TEST_ASSERT_FALSE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x9000, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x4000, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0601, pushed_ip());
}

static void test_p1_tf_trap_after_nop(void)
{
    static const uint8_t code[] = {0x90};
    load(code, sizeof code);
    set_ivt(1u, 0x9100, 0x5000);
    c.flags = (uint16_t)(c.flags | FLAG_TF);

    step();
    TEST_ASSERT_EQUAL_HEX16(0x0601, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0000, c.sreg[SEG_CS]);
    step();
    TEST_ASSERT_EQUAL_HEX16(0x9100, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x5000, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0601, pushed_ip());
    TEST_ASSERT_TRUE((pushed_flags() & FLAG_TF) != 0u);
    TEST_ASSERT_FALSE((c.flags & FLAG_TF) != 0u);
}

static void test_p1_intr_between_rep_movsb_iterations(void)
{
    static const uint8_t code[] = {0xF3, 0xA4};
    load(code, sizeof code);
    c.r[REG_CX] = 10;
    c.r[REG_SI] = 0x7000;
    c.r[REG_DI] = 0x8000;
    c.flags = (uint16_t)(c.flags | FLAG_IF);
    set_ivt(g_inta_vector, 0x9000, 0x0000);
    mem[cpu_lin(0x9000, 0x0000)] = 0xCF;

    step();
    step();
    step();
    TEST_ASSERT_EQUAL_UINT16(7, c.r[REG_CX]);
    TEST_ASSERT_EQUAL_HEX16(0x0600, c.ip);
    TEST_ASSERT_TRUE(cpu_in_rep(&c));
    cpu_set_intr(&c, true);
    step();
    TEST_ASSERT_EQUAL_HEX16(0x0600, pushed_ip());
    TEST_ASSERT_EQUAL_HEX16(0x9000, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0000, c.ip);
    TEST_ASSERT_FALSE(cpu_in_rep(&c));
    cpu_set_intr(&c, false);
    step();
    TEST_ASSERT_EQUAL_HEX16(0x0000, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0600, c.ip);
    TEST_ASSERT_EQUAL_UINT16(7, c.r[REG_CX]);
    step();
    TEST_ASSERT_EQUAL_UINT16(6, c.r[REG_CX]);
    TEST_ASSERT_TRUE(cpu_in_rep(&c));
}

static void test_p1_nmi_accepted_with_if_clear(void)
{
    static const uint8_t code[] = {0x90};
    load(code, sizeof code);
    set_ivt(2u, 0x9200, 0x6000);
    step();   /* NOP: afterwards attn is clear (fast path) - the NMI must set it again */
    cpu_nmi(&c);
    step();
    TEST_ASSERT_EQUAL_HEX16(0x9200, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x6000, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0601, pushed_ip());
}

static void test_p1_intr_preempts_pending_tf_trap(void)
{
    static const uint8_t code[] = {0x90};
    load(code, sizeof code);
    set_ivt(g_inta_vector, 0x9300, 0x7000);
    mem[cpu_lin(0x9300, 0x7000)] = 0x90;
    set_ivt(1u, 0x9400, 0x1000);
    c.flags = (uint16_t)(c.flags | FLAG_TF | FLAG_IF);

    step();
    TEST_ASSERT_EQUAL_HEX16(0x0601, c.ip);
    cpu_set_intr(&c, true);
    step();
    TEST_ASSERT_EQUAL_HEX16(0x9300, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x7000, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0601, pushed_ip());
    TEST_ASSERT_TRUE((pushed_flags() & FLAG_TF) != 0u);
    TEST_ASSERT_FALSE(c.pending_tf_trap);
    cpu_set_intr(&c, false);
    step();
    TEST_ASSERT_EQUAL_HEX16(0x9300, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x7001, c.ip);
}

static void test_p1_tf_trap_suppressed_after_divide_error(void)
{
    static const uint8_t code[] = {0xF6, 0xF3};
    load(code, sizeof code);
    c.r[REG_AX] = 0x0010;
    c.r[REG_BX] = 0x0000;
    c.flags = (uint16_t)(c.flags | FLAG_TF);
    set_ivt(0u, 0x9500, 0x2000);
    mem[cpu_lin(0x9500, 0x2000)] = 0x90;
    set_ivt(1u, 0x9600, 0x3000);

    step();
    TEST_ASSERT_EQUAL_HEX16(0x9500, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x2000, c.ip);
    TEST_ASSERT_FALSE(c.pending_tf_trap);
    step();
    TEST_ASSERT_EQUAL_HEX16(0x9500, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x2001, c.ip);
}

static void test_p1_step_returns_positive_cycles(void)
{
    static const uint8_t code[] = {0x90};
    load(code, sizeof code);
    TEST_ASSERT_TRUE(step() > 0u);
}

/* cpu_step and cpu_run interleaved: cpu_step leaves attn consistent for cpu_run (e.g. after a cpu_step that ran
 * STI, a following cpu_run must still honour the inhibit and then take the pending INTR). */
static void test_cpu_step_then_run(void)
{
    static const uint8_t code[] = {0xFB, 0x90, 0x90, 0x90};   /* STI; NOP; NOP; NOP */
    load(code, sizeof code);
    halting_handler(g_inta_vector);
    cpu_set_intr(&c, true);
    cpu_step(&c);          /* STI */
    cpu_run(&c, 100000u);  /* NOP (inhibit), accepted, handler HLT */
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0602, pushed_ip());
}

/* c.run_cycles = cycles consumed by the current cpu_run call before the instruction doing the I/O
 * (the machine syncs PIT/CGA to it inside its I/O callbacks). Every I/O instruction form: IN/OUT imm8 and DX, byte
 * and word, plus INS/OUTS (test_run_cycles_visible_in_ins_outs). A new cpu_run call starts again at 0. */
static void test_run_cycles_visible_in_io_callbacks(void)
{
    static const uint8_t code[] = {
        0x90, 0x90,       /* NOP; NOP */
        0xB8, 0x34, 0x12, /* MOV AX,1234h */
        0xE6, 0x10,       /* OUT 10h,AL */
        0xE5, 0x10,       /* IN AX,10h */
        0xEC,             /* IN AL,DX */
        0xEF,             /* OUT DX,AX */
        0xF4,             /* HLT */
    };
    load(code, sizeof code);
    uint32_t nop = cpu_cycles(&c, 0x90, false);
    uint32_t mov = cpu_cycles(&c, 0xB8, false);
    uint32_t out_imm = cpu_cycles(&c, 0xE6, false);
    uint32_t in_imm = cpu_cycles(&c, 0xE5, false);
    uint32_t in_dx = cpu_cycles(&c, 0xEC, false);
    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_UINT(4u, g_io_count);
    uint32_t t = 2u * nop + mov;
    TEST_ASSERT_EQUAL_UINT32(t, g_io_cycles[0]);
    t += out_imm;
    TEST_ASSERT_EQUAL_UINT32(t, g_io_cycles[1]);
    t += in_imm;
    TEST_ASSERT_EQUAL_UINT32(t, g_io_cycles[2]);
    t += in_dx;
    TEST_ASSERT_EQUAL_UINT32(t, g_io_cycles[3]);

    /* The next cpu_run call counts from 0 again. */
    static const uint8_t code2[] = {0x90, 0xE6, 0x10, 0xF4}; /* NOP; OUT 10h,AL; HLT */
    load(code2, sizeof code2);
    cpu_run(&c, nop + 1u); /* NOP, then OUT (the budget is not reached after the NOP alone) */
    TEST_ASSERT_EQUAL_UINT(1u, g_io_count);
    TEST_ASSERT_EQUAL_UINT32(nop, g_io_cycles[0]);
    load(code2, sizeof code2);
    cpu_run(&c, nop); /* NOP only */
    TEST_ASSERT_EQUAL_UINT(0u, g_io_count);
    cpu_run(&c, 1u); /* OUT as the first instruction of a new call */
    TEST_ASSERT_EQUAL_UINT(1u, g_io_count);
    TEST_ASSERT_EQUAL_UINT32(0u, g_io_cycles[0]);
}


/* after a 286 fault the same cpu_run call goes on counting - run_cycles in the handler's I/O
 * callback includes the cycles before the fault and the delivery (it used to restart at 0, so the machine's device
 * sync stood still until the inner count caught up). NOP; NOP; invalid opcode (#6) -> handler: OUT 10h,AL; HLT. */
static void test_run_cycles_continue_after_286_fault(void)
{
    static const uint8_t code[] = {0x90, 0x90, 0x63, 0xC0};   /* NOP; NOP; ARPL (#6 in real mode) */
    load(code, sizeof code);
    static const uint8_t handler[] = {0xE6, 0x10, 0xF4};      /* OUT 10h,AL; HLT */
    memcpy(&mem[0x0700], handler, sizeof handler);
    set_ivt(CPU_EXC_UD, 0x0000, 0x0700);
    uint32_t nop = cpu_cycles(&c, 0x90, false);
    uint32_t out = cpu_cycles(&c, 0xE6, false);
    uint32_t ran = cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_UINT(1u, g_io_count);
    TEST_ASSERT_EQUAL_UINT32(2u * nop + CPU_CYCLES_INTERRUPT_ACK, g_io_cycles[0]);
    TEST_ASSERT_EQUAL_UINT32(2u * nop + CPU_CYCLES_INTERRUPT_ACK + out + cpu_cycles(&c, 0xF4, false), ran);
}

/* a batched REP that faults in the middle (286: REP STOSW reaching a word at offset FFFF)
 * still counts the iterations done before the fault - they used to be lost with the batch's local count, so up to
 * 64 K iterations went missing from the machine's time base. 1000 iterations complete, the 1001st faults (#13). */
static void test_rep_cycles_counted_before_286_fault(void)
{
    static const uint8_t code[] = {0xF3, 0xAB};               /* REP STOSW */
    load(code, sizeof code);
    static const uint8_t handler[] = {0xF4};                  /* HLT */
    memcpy(&mem[0x0700], handler, sizeof handler);
    set_ivt(CPU_EXC_GP, 0x0000, 0x0700);
    cpu_set_sreg(&c, SEG_ES, 0x3000);
    c.r[REG_DI] = (uint16_t)(0xFFFFu - 2u * 1000u);
    c.r[REG_CX] = 5000u;
    uint32_t k = cpu_cycles(&c, 0xAB, false);
    uint32_t hlt = cpu_cycles(&c, 0xF4, false);
    uint32_t ran = cpu_run(&c, 1000000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0700u + 1u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0600u, pushed_ip());
    /* the faulting iteration had already taken CX down: it is counted as well (at most one iteration more) */
    TEST_ASSERT_TRUE(ran >= 1000u * k + CPU_CYCLES_INTERRUPT_ACK + hlt);
    TEST_ASSERT_TRUE(ran <= 1001u * k + CPU_CYCLES_INTERRUPT_ACK + hlt);
}

/* a cpu_reset from a bus callback inside a running 286 cpu_run (machine reset from the BIOS
 * hook) must not disarm the fault handler - a divide error right after the reset is still delivered as INT 0 (it
 * used to be dropped: cpu_reset cleared fault_jmp, cpu_fault returned). OUT 10h resets, the reset vector FFFF:0000
 * holds DIV AL with AL = 0, the INT 0 handler halts. */
static void test_reset_inside_286_run_keeps_faults(void)
{
    static const uint8_t code[] = {0xE6, 0x10};              /* OUT 10h,AL (-> cpu_reset) */
    load(code, sizeof code);
    static const uint8_t reset_code[] = {0x30, 0xC0, 0xF6, 0xF0};   /* XOR AL,AL; DIV AL */
    memcpy(&mem[0xFFFF0], reset_code, sizeof reset_code);
    mem[0x0700] = 0xF4;                                      /* HLT */
    set_ivt(CPU_EXC_DE, 0x0000, 0x0700);
    g_trigger = TRIG_RESET;
    g_trigger_port = 0x10u;
    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0701u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0002u, pushed_ip());   /* the 286 pushes the address of the DIV */
    TEST_ASSERT_EQUAL_HEX16(0xFFFFu, pushed_cs());
}

/* something else longjmps out of a 286 cpu_run from a bus callback (e.g. a failing
 * assertion in a test callback). The next cpu_run must arm its own fault handler again instead of trusting the one
 * left behind in the dead frame: a fault there is delivered normally. */
static void test_286_run_after_foreign_longjmp(void)
{
    static const uint8_t code[] = {0xE6, 0x10, 0x63, 0xC0};  /* OUT 10h,AL (-> longjmp out); ARPL (#6) */
    load(code, sizeof code);
    mem[0x0700] = 0xF4;                                      /* HLT */
    set_ivt(CPU_EXC_UD, 0x0000, 0x0700);
    g_trigger = TRIG_ESCAPE;
    g_trigger_port = 0x10u;
    if (setjmp(g_escape) == 0) {
        cpu_run(&c, 100000u);
        TEST_FAIL_MESSAGE("the OUT callback should have left cpu_run");
    }
    c.ip = 0x0602u;   /* behind the OUT: the next instruction faults */
    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0701u, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0602u, pushed_ip());
    TEST_ASSERT_TRUE(c.fault_jmp == NULL);
}

/* INS/OUTS (186+) see run_cycles like IN/OUT. */
static void test_run_cycles_visible_in_ins_outs(void)
{
    static const uint8_t code[] = {
        0x90,             /* NOP */
        0x6C,             /* INSB */
        0x6F,             /* OUTSW */
        0xF4,             /* HLT */
    };
    load(code, sizeof code);
    uint32_t nop = cpu_cycles_lookup(0x90, false);
    uint32_t insb = cpu_cycles_lookup(0x6C, false);
    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_UINT(2u, g_io_count);
    TEST_ASSERT_EQUAL_UINT32(nop, g_io_cycles[0]);
    TEST_ASSERT_EQUAL_UINT32(nop + insb, g_io_cycles[1]);
}

/* cpu_request_exit from an I/O callback ends cpu_run after that instruction, with budget left; the next
 * call goes on normally. Also on the attn path (STI inhibit pending: attn is recomputed after the OUT and must stay
 * set for the exit). A request made outside cpu_run is dropped by the next call. */
static void test_exit_request_from_out_callback(void)
{
    static const uint8_t code[] = {0x90, 0xE6, 0x10, 0x90, 0x90, 0xF4}; /* NOP; OUT 10h,AL; NOP; NOP; HLT */
    load(code, sizeof code);
    g_trigger = TRIG_EXIT;
    g_trigger_port = 0x10u;
    uint32_t ran = cpu_run(&c, 100000u);
    TEST_ASSERT_EQUAL_UINT32(cpu_cycles_lookup(0x90, false) + cpu_cycles_lookup(0xE6, false), ran);
    TEST_ASSERT_EQUAL_HEX16(0x0603, c.ip);
    TEST_ASSERT_FALSE(c.halted);
    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0606, c.ip);
}

static void test_exit_request_on_attn_path(void)
{
    static const uint8_t code[] = {0xFB, 0xE6, 0x10, 0x90, 0xF4}; /* STI; OUT 10h,AL (inhibit: attn path); NOP; HLT */
    load(code, sizeof code);
    g_trigger = TRIG_EXIT;
    g_trigger_port = 0x10u;
    cpu_run(&c, 100000u);
    TEST_ASSERT_EQUAL_HEX16(0x0603, c.ip);
    TEST_ASSERT_FALSE(c.halted);
}

static void test_exit_request_outside_run_dropped(void)
{
    static const uint8_t code[] = {0x90, 0x90, 0xF4}; /* NOP; NOP; HLT */
    load(code, sizeof code);
    cpu_request_exit(&c);
    cpu_run(&c, 100000u);
    TEST_ASSERT_TRUE(c.halted);
}

#define RUN_BOTH(fn)            \
    do {                        \
        g_window = false;       \
        RUN_TEST(fn);           \
        g_window = true;        \
        RUN_TEST(fn);           \
    } while (0)

void run_cpu_run_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_BOTH(test_budget_matches_cpu_step_reference);
    RUN_BOTH(test_budget_zero_and_continuation);
    RUN_BOTH(test_hlt_ends_run_early);
    RUN_BOTH(test_hlt_woken_by_intr_in_run);
    RUN_BOTH(test_intr_from_out_callback_accepted_next);
    RUN_BOTH(test_nmi_from_read_callback_accepted_next);
    RUN_BOTH(test_nmi_during_attn_path_instruction);
    RUN_BOTH(test_sti_enables_held_intr);
    RUN_BOTH(test_popf_enables_held_intr);
    RUN_BOTH(test_iret_enables_held_intr);
    RUN_BOTH(test_mov_ss_inhibit_in_run);
    RUN_BOTH(test_pop_ss_inhibit_in_run);
    RUN_BOTH(test_mov_ss_inhibit_does_not_linger);
    RUN_BOTH(test_pop_ss_inhibit_does_not_linger);
    RUN_BOTH(test_sti_inhibit_does_not_linger);
    RUN_BOTH(test_inhibit_on_attn_path_does_not_linger);
    RUN_BOTH(test_tf_set_by_popf_on_attn_path);
    RUN_BOTH(test_tf_set_by_popf_traps_after_next);
    RUN_BOTH(test_tf_set_by_iret_traps_after_next);
    RUN_BOTH(test_tf_traces_every_instruction);
    RUN_BOTH(test_rep_interrupted_and_resumed_in_run);
    RUN_BOTH(test_p1_sti_defers_pending_intr);
    RUN_BOTH(test_p1_mov_ss_defers_pending_intr);
    RUN_BOTH(test_p1_hlt_waits_then_wakes);
    RUN_BOTH(test_p1_tf_trap_after_nop);
    RUN_BOTH(test_p1_intr_between_rep_movsb_iterations);
    RUN_BOTH(test_p1_nmi_accepted_with_if_clear);
    RUN_BOTH(test_p1_intr_preempts_pending_tf_trap);
    RUN_BOTH(test_p1_tf_trap_suppressed_after_divide_error);
    RUN_BOTH(test_p1_step_returns_positive_cycles);
    RUN_BOTH(test_cpu_step_then_run);
    RUN_BOTH(test_run_cycles_visible_in_io_callbacks);
    RUN_BOTH(test_run_cycles_continue_after_286_fault);
    RUN_BOTH(test_rep_cycles_counted_before_286_fault);
    RUN_BOTH(test_reset_inside_286_run_keeps_faults);
    RUN_BOTH(test_286_run_after_foreign_longjmp);
    RUN_BOTH(test_run_cycles_visible_in_ins_outs);
    RUN_BOTH(test_exit_request_from_out_callback);
    RUN_BOTH(test_exit_request_on_attn_path);
    RUN_BOTH(test_exit_request_outside_run_dropped);
    g_window = false;
}
