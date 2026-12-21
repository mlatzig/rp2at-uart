/* test/unit/test_cpu_irq.c - interrupt acceptance (NMI/INTR), MOV SS/POP SS/STI inhibit, the TF
 * single-step trap, HLT wait and interrupting a REP string instruction between iterations.
 *
 * None of this is covered by the SingleStepTests corpus (it never sets TF, int_inhibit or intr/nmi_pending
 * - see cpu_exec.c/cpu.c), so these hand-written cases ARE the specification for this behaviour. Every
 * interrupt-ish event (NMI/INTR/TF trap) is only ever dispatched at the very top of a cpu_step() call, one
 * call ahead of when the condition became true - that is why most cases below need one extra cpu_step()
 * call beyond the one that runs the triggering instruction.
 */
#include <string.h>

#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"
#include "test_suites.h"
#include "unity.h"

static uint8_t mem[1u << 20];
static uint8_t g_inta_vector;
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
static uint8_t inta(void *ctx) { (void)ctx; return g_inta_vector; }
static const cpu_bus_t BUS = {NULL, rd8, wr8, rd16, wr16, in8, out8, in16, out16, inta, NULL, NULL};
static cpu_t c;

/* IVT entry at linear vector*4: IP word, then CS word (real-mode layout). */
static void set_ivt(uint8_t vector, uint16_t seg, uint16_t off)
{
    uint32_t base = (uint32_t)vector * 4u;
    mem[base + 0] = (uint8_t)off;
    mem[base + 1] = (uint8_t)(off >> 8);
    mem[base + 2] = (uint8_t)seg;
    mem[base + 3] = (uint8_t)(seg >> 8);
}

/* Resets the CPU with CS:IP = 0000:0600 - clear of the IVT (0000:0000-0000:03FF, every vector 0..255) and of
 * any set_ivt() write - and loads the code there. SS:SP is set well away from code and IVT so cpu_interrupt's
 * three pushes can't collide with either. g_inta_vector defaults to 0x40 (an arbitrary PIC-delivered vector,
 * distinct from the fixed 1/2/3). */
static void load(const uint8_t *code, size_t n)
{
    memset(mem, 0, sizeof mem);
    g_inta_vector = 0x40;
    cpu_init(&c, &BUS);
    cpu_reset(&c);
    cpu_set_sreg(&c, SEG_CS, 0x0000);
    c.ip = 0x0600;
    cpu_set_sreg(&c, SEG_SS, 0x2000);
    c.r[REG_SP] = 0x8000;
    memcpy(&mem[0x0600], code, n);
}

/* Peeks the words cpu_interrupt pushed (IP on top, then CS, then FLAGS - see cpu_interrupt()) without
 * disturbing SP. */
static uint16_t pushed_ip(void) { return cpu_rd16(&c, SEG_SS, c.r[REG_SP]); }
static uint16_t pushed_cs(void) { return cpu_rd16(&c, SEG_SS, (uint16_t)(c.r[REG_SP] + 2u)); }
static uint16_t pushed_flags(void) { return cpu_rd16(&c, SEG_SS, (uint16_t)(c.r[REG_SP] + 4u)); }

/* (a) STI defers an already-pending INTR by exactly one instruction (int_inhibit, set by STI itself). */
static void test_sti_defers_pending_intr_by_one_instruction(void)
{
    static const uint8_t code[] = {0xFB, 0x90};   /* STI; NOP */
    load(code, sizeof code);
    set_ivt(g_inta_vector, 0x9000, 0x4000);
    c.intr = true;

    cpu_step(&c);   /* STI: sets IF and int_inhibit = 1; not an interrupt check point itself */
    TEST_ASSERT_EQUAL_HEX16(0x0601, c.ip);
    TEST_ASSERT_TRUE((c.flags & FLAG_IF) != 0u);

    cpu_step(&c);   /* int_inhibit counts down to 0, no acceptance yet; NOP runs */
    TEST_ASSERT_EQUAL_HEX16(0x0602, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0000, c.sreg[SEG_CS]);

    cpu_step(&c);   /* now accepted: pushed return IP is right after the NOP */
    TEST_ASSERT_EQUAL_HEX16(0x9000, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x4000, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0602, pushed_ip());
    TEST_ASSERT_EQUAL_HEX16(0x0000, pushed_cs());
    TEST_ASSERT_TRUE((pushed_flags() & FLAG_IF) != 0u);   /* IF was 1 (set by STI) at acceptance time */
    TEST_ASSERT_FALSE((c.flags & FLAG_IF) != 0u);          /* but cpu_interrupt clears it for the handler */
}

/* (b) MOV SS,AX defers a pending INTR (with IF already set beforehand) by one instruction, same as STI.
 * IF is set and CX/AX prepared before MOV SS runs, but INTR itself only gets asserted right afterwards (while
 * int_inhibit is still counting down) - asserting it any earlier would let the first cpu_step call take the
 * interrupt before MOV SS even executes, since nothing has set int_inhibit yet at that point. */
static void test_mov_ss_defers_pending_intr_by_one_instruction(void)
{
    static const uint8_t code[] = {0x8E, 0xD0, 0x90};   /* MOV SS,AX; NOP */
    load(code, sizeof code);
    set_ivt(g_inta_vector, 0x9000, 0x4000);
    c.flags = (uint16_t)(c.flags | FLAG_IF);
    c.r[REG_AX] = 0x3000;

    cpu_step(&c);   /* MOV SS,AX: int_inhibit = 1 */
    TEST_ASSERT_EQUAL_HEX16(0x0602, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x3000, c.sreg[SEG_SS]);
    TEST_ASSERT_EQUAL_HEX16(0x0000, c.sreg[SEG_CS]);

    c.intr = true;   /* INTR becomes pending now, with int_inhibit still counting down from MOV SS */
    cpu_step(&c);   /* int_inhibit counts down to 0, no acceptance yet; NOP runs */
    TEST_ASSERT_EQUAL_HEX16(0x0603, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0000, c.sreg[SEG_CS]);

    cpu_step(&c);   /* now accepted: pushed return IP is right after the NOP */
    TEST_ASSERT_EQUAL_HEX16(0x9000, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x4000, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0603, pushed_ip());
}

/* (c) HLT: halted, repeated cpu_step calls make no progress, then an accepted INTR leaves halted and
 * resumes at the address right after the HLT opcode. */
static void test_hlt_waits_then_wakes_on_intr(void)
{
    static const uint8_t code[] = {0xF4};   /* HLT */
    load(code, sizeof code);
    set_ivt(g_inta_vector, 0x9000, 0x4000);
    c.flags = (uint16_t)(c.flags | FLAG_IF);

    cpu_step(&c);   /* HLT: ip already past the opcode byte */
    TEST_ASSERT_TRUE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0601, c.ip);

    for (int i = 0; i < 3; i++) {
        uint32_t cycles = cpu_step(&c);
        TEST_ASSERT_TRUE(c.halted);
        TEST_ASSERT_EQUAL_HEX16(0x0601, c.ip);
        TEST_ASSERT_TRUE(cycles > 0u);
    }

    cpu_set_intr(&c, true);
    cpu_step(&c);   /* wakes up and accepts: pushed return IP = right after HLT */
    TEST_ASSERT_FALSE(c.halted);
    TEST_ASSERT_EQUAL_HEX16(0x9000, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x4000, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0601, pushed_ip());
}

/* (d) TF trap: TF was set before a NOP; the trap dispatches on the next cpu_step call (the first interrupt
 * check after the NOP completed), with the pushed IP pointing right after that NOP. */
static void test_tf_trap_after_nop(void)
{
    static const uint8_t code[] = {0x90};   /* NOP */
    load(code, sizeof code);
    set_ivt(1u, 0x9100, 0x5000);
    c.flags = (uint16_t)(c.flags | FLAG_TF);

    cpu_step(&c);   /* runs the NOP; TF trap only queued here (tf_before was true) */
    TEST_ASSERT_EQUAL_HEX16(0x0601, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0000, c.sreg[SEG_CS]);

    cpu_step(&c);   /* dispatches the queued trap: INT 1 */
    TEST_ASSERT_EQUAL_HEX16(0x9100, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x5000, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0601, pushed_ip());
    TEST_ASSERT_TRUE((pushed_flags() & FLAG_TF) != 0u);   /* TF was 1 at acceptance time (pushed as-is) */
    TEST_ASSERT_FALSE((c.flags & FLAG_TF) != 0u);          /* but cpu_interrupt clears TF for the handler */
}

/* (e) REP MOVSB interrupted between iterations: the pushed return IP is the prefix address (insn_ip), not
 * wherever IP would be mid-instruction, and CX reflects exactly the iterations already done. After IRET
 * the same REP MOVSB resumes and keeps consuming CX. */
static void test_intr_between_rep_movsb_iterations(void)
{
    static const uint8_t code[] = {0xF3, 0xA4};   /* REP MOVSB */
    load(code, sizeof code);
    c.r[REG_CX] = 10;
    c.r[REG_SI] = 0x7000;
    c.r[REG_DI] = 0x8000;
    c.flags = (uint16_t)(c.flags | FLAG_IF);
    set_ivt(g_inta_vector, 0x9000, 0x0000);
    mem[cpu_lin(0x9000, 0x0000)] = 0xCF;   /* IRET right at the handler entry */

    cpu_step(&c);   /* iteration 1: CX 10 -> 9 */
    cpu_step(&c);   /* iteration 2: CX 9 -> 8 */
    cpu_step(&c);   /* iteration 3: CX 8 -> 7 */
    TEST_ASSERT_EQUAL_UINT16(7, c.r[REG_CX]);
    TEST_ASSERT_EQUAL_HEX16(0x0600, c.ip);   /* rewound to the prefix byte between iterations */
    TEST_ASSERT_TRUE(cpu_in_rep(&c));

    c.intr = true;
    cpu_step(&c);   /* accepted between iterations: pushed IP = insn_ip (the F3 prefix), not mid-instruction */
    TEST_ASSERT_EQUAL_HEX16(0x0600, pushed_ip());
    TEST_ASSERT_EQUAL_HEX16(0x9000, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0000, c.ip);
    TEST_ASSERT_FALSE(cpu_in_rep(&c));   /* the next cpu_step runs the handler, not another REP iteration */
    c.intr = false;   /* simulates the PIC line being lowered once serviced, so IRET doesn't re-trigger it */

    cpu_step(&c);   /* IRET: back to CS:IP = 0000:0600 with the original flags (IF set, TF clear) */
    TEST_ASSERT_EQUAL_HEX16(0x0000, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0600, c.ip);
    TEST_ASSERT_EQUAL_UINT16(7, c.r[REG_CX]);

    cpu_step(&c);   /* REP MOVSB resumes: iteration 4, CX 7 -> 6 */
    TEST_ASSERT_EQUAL_UINT16(6, c.r[REG_CX]);
    TEST_ASSERT_TRUE(cpu_in_rep(&c));
}

/* (f) NMI is accepted even with IF = 0, via the fixed vector 2. */
static void test_nmi_accepted_with_if_clear(void)
{
    static const uint8_t code[] = {0x90};   /* NOP, never reached */
    load(code, sizeof code);
    set_ivt(2u, 0x9200, 0x6000);
    TEST_ASSERT_FALSE((c.flags & FLAG_IF) != 0u);

    cpu_nmi(&c);
    cpu_step(&c);
    TEST_ASSERT_EQUAL_HEX16(0x9200, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x6000, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0600, pushed_ip());   /* nothing executed yet - original IP */
}

/* Single-step has the *lowest* priority of the three: a queued TF trap that is
 * pre-empted by an accepted INTR is dropped (not deferred) - the INTR handler runs untraced, and the
 * instruction after NOP does NOT land on the vector-1 handler. INTR is only asserted after the NOP has
 * already run (same reasoning as test (b) above): asserting it earlier would let the very first cpu_step
 * call take the interrupt before the NOP executes and before any trap could even be queued. */
static void test_intr_preempts_pending_tf_trap(void)
{
    static const uint8_t code[] = {0x90};   /* NOP */
    load(code, sizeof code);
    set_ivt(g_inta_vector, 0x9300, 0x7000);
    mem[cpu_lin(0x9300, 0x7000)] = 0x90;     /* handler's first instruction: NOP, to check it isn't pre-empted */
    set_ivt(1u, 0x9400, 0x1000);             /* trap vector, must NOT be entered */
    c.flags = (uint16_t)(c.flags | FLAG_TF | FLAG_IF);

    cpu_step(&c);   /* runs the NOP; TF trap queued (tf_before was true) */
    TEST_ASSERT_EQUAL_HEX16(0x0601, c.ip);

    c.intr = true;   /* INTR becomes pending now, with the TF trap already queued from the NOP */
    cpu_step(&c);   /* INTR outranks the queued trap: accepted instead, trap dropped */
    TEST_ASSERT_EQUAL_HEX16(0x9300, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x7000, c.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0601, pushed_ip());
    TEST_ASSERT_TRUE((pushed_flags() & FLAG_TF) != 0u);   /* TF was 1 at acceptance time (pushed as-is) */
    TEST_ASSERT_FALSE(c.pending_tf_trap);                  /* dropped, not deferred */

    c.intr = false;   /* PIC line lowered once serviced, so the handler itself doesn't re-trigger INTR */
    cpu_step(&c);   /* handler's first instruction (NOP) runs untraced: no detour through vector 1 */
    TEST_ASSERT_EQUAL_HEX16(0x9300, c.sreg[SEG_CS]);   /* still in the INTR handler, not the vector-1 one */
    TEST_ASSERT_EQUAL_HEX16(0x7001, c.ip);
}

/* An automatic exception (divide error) suppresses the TF trap exactly like
 * INT3/INT n/INTO: cpu_interrupt() itself sets tf_trap_suppressed, so a TF set before the faulting DIV does
 * not also fire INT 1 - the vector-0 handler's own first instruction runs untraced. */
static void test_tf_trap_suppressed_after_divide_error(void)
{
    static const uint8_t code[] = {0xF6, 0xF3};   /* DIV BL (F6 /6, ModRM 11 110 011) */
    load(code, sizeof code);
    c.r[REG_AX] = 0x0010;   /* AH = 0 */
    c.r[REG_BX] = 0x0000;   /* BL = 0 -> AH >= BL -> divide error */
    c.flags = (uint16_t)(c.flags | FLAG_TF);
    set_ivt(0u, 0x9500, 0x2000);
    mem[cpu_lin(0x9500, 0x2000)] = 0x90;     /* handler's first instruction: NOP */
    set_ivt(1u, 0x9600, 0x3000);             /* trap vector, must NOT be entered */

    cpu_step(&c);   /* DIV BL: divide error dispatches INT 0 within this very call */
    TEST_ASSERT_EQUAL_HEX16(0x9500, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x2000, c.ip);
    TEST_ASSERT_FALSE(c.pending_tf_trap);   /* suppressed - not merely dropped at the next check */

    cpu_step(&c);   /* handler's first instruction (NOP) runs untraced: no detour through vector 1 */
    TEST_ASSERT_EQUAL_HEX16(0x9500, c.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x2001, c.ip);
}

/* (g) cpu_step always returns a positive (approximate) cycle count. */
static void test_cpu_step_returns_positive_cycles(void)
{
    static const uint8_t code[] = {0x90};   /* NOP */
    load(code, sizeof code);
    uint32_t cycles = cpu_step(&c);
    TEST_ASSERT_TRUE(cycles > 0u);
}

void run_cpu_irq_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_sti_defers_pending_intr_by_one_instruction);
    RUN_TEST(test_mov_ss_defers_pending_intr_by_one_instruction);
    RUN_TEST(test_hlt_waits_then_wakes_on_intr);
    RUN_TEST(test_tf_trap_after_nop);
    RUN_TEST(test_intr_between_rep_movsb_iterations);
    RUN_TEST(test_nmi_accepted_with_if_clear);
    RUN_TEST(test_intr_preempts_pending_tf_trap);
    RUN_TEST(test_tf_trap_suppressed_after_divide_error);
    RUN_TEST(test_cpu_step_returns_positive_cycles);
}
