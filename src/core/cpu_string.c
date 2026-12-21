/* cpu_string.c - string instructions (MOVS/CMPS/STOS/LODS/SCAS, opcodes A4-A7/AA-AF) with REP/REPE/REPNE.
 * See the function-group comment in cpu_internal.h for the full contract; summary: each function here runs
 * up to max_iter iterations (cpu_run batches a REP, cpu_step passes 1) and returns how many it ran;
 * after every iteration but the last it stops early when c->attn is set (an interrupt may be acceptable - the
 * between-instruction check then runs before the next iteration, exactly as if each iteration were its own
 * cpu_step). The destination is always ES:DI (never
 * overridable); the source is DS:SI or the active segment override (cpu_eff_seg). DF picks the direction
 * (+size when clear, -size when set); SI/DI wrap at 16 bit through plain uint16_t arithmetic, so no
 * explicit masking is needed anywhere below.
 */
#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"

/* step_off/dec_cx/rep_continue/rep_done_at_entry: shared with INS/OUTS, see cpu_internal.h (cpu_str_*). */

/* CMPS/SCAS continuation after the compare and CX's decrement: 0xF3 is REPE (continue while ZF == 1,
 * i.e. equal so far), 0xF2 is REPNE (continue while ZF == 0). Only called with rep_prefix already known to be one
 * of these (rep_done_at_entry has already gated rep_prefix == 0). */
static inline bool rep_flag_more(const cpu_t *c, uint16_t cx_after)
{
    if (cx_after == 0u)
        return false;
    if (c->rep_prefix == 0xF3u)
        return (c->flags & FLAG_ZF) != 0u;
    return (c->flags & FLAG_ZF) == 0u;   /* 0xF2 */
}

/* Loop control shared by every function below, called after each iteration with more = "the REP goes on"
 * (a REP prefix is active, CX after its decrement is not 0 and - CMPS/SCAS - the flag condition holds) and n =
 * iterations run so far in this call. Returns true to run the next iteration right here: more remain, fewer
 * than max_iter ran, and attn is clear. Otherwise the instruction ends (more == false) or pauses with IP
 * rewound to the first prefix byte and rep_active set (cpu_str_rep_continue), so the next instruction dispatch
 * continues it - after the between-instruction check if attn was the reason. */
static inline bool str_go_on(cpu_t *c, bool more, uint32_t n, uint32_t max_iter)
{
    if (more && n < max_iter && !c->attn)
        return true;
    cpu_str_rep_continue(c, more);
    return false;
}

#define MORE_COUNT (c->rep_prefix != 0u && cpu_str_dec_cx(c) != 0u)
#define MORE_FLAG  (c->rep_prefix != 0u && rep_flag_more(c, cpu_str_dec_cx(c)))

/* Word forms: on the 286 a word access at offset FFFF faults (#13) in the middle of the instruction, and the
 * SST 286 corpus shows which register updates have already happened then: the microcode decrements CX (REP) and
 * steps the pointer of an access before the access itself, one access after the other - MOVS/LODS/STOS/SCAS/INS/OUTS:
 * CX, then per operand pointer + access (MOVS: SI/read, then DI/write); CMPS reads ES:DI first and decrements CX
 * between its two reads. (One more detail, only visible when a REP MOVSW/STOSW/INSW faults on its write: the 286 has
 * already decremented CX for the next iteration then - modelled in the fault handler, cpu_286_fault_fixup.) The word
 * forms below follow that order on every model - without a fault the order of these register updates is invisible,
 * so the results are the same (the byte forms cannot fault and keep the plain order). */

CPU_HOT uint32_t cpu_movs8(cpu_t *c, uint32_t max_iter)
{
    if (cpu_str_rep_done_at_entry(c))
        return 1u;
    int seg = cpu_eff_seg(c, SEG_DS);
    uint32_t n = 0u;
    do {
        cpu_wr8(c, SEG_ES, c->r[REG_DI], cpu_rd8(c, seg, c->r[REG_SI]));
        c->r[REG_SI] = cpu_str_step_off(c, c->r[REG_SI], 1u);
        c->r[REG_DI] = cpu_str_step_off(c, c->r[REG_DI], 1u);
        n++;
    } while (str_go_on(c, MORE_COUNT, n, max_iter));
    return n;
}

CPU_HOT uint32_t cpu_movs16(cpu_t *c, uint32_t max_iter)
{
    if (cpu_str_rep_done_at_entry(c))
        return 1u;
    int seg = cpu_eff_seg(c, SEG_DS);
    uint32_t n = 0u;
    bool more;   /* declared outside the body: the loop condition uses it */
    do {
        more = MORE_COUNT;
        uint16_t si = c->r[REG_SI];
        c->r[REG_SI] = cpu_str_step_off(c, si, 2u);
        uint16_t v = cpu_rd16(c, seg, si);
        uint16_t di = c->r[REG_DI];
        c->r[REG_DI] = cpu_str_step_off(c, di, 2u);
        cpu_wr16(c, SEG_ES, di, v);
        n++;
    } while (str_go_on(c, more, n, max_iter));
    return n;
}

CPU_HOT uint32_t cpu_stos8(cpu_t *c, uint32_t max_iter)
{
    if (cpu_str_rep_done_at_entry(c))
        return 1u;
    uint32_t n = 0u;
    do {
        cpu_wr8(c, SEG_ES, c->r[REG_DI], cpu_reg8(c, 0));
        c->r[REG_DI] = cpu_str_step_off(c, c->r[REG_DI], 1u);
        n++;
    } while (str_go_on(c, MORE_COUNT, n, max_iter));
    return n;
}

CPU_HOT uint32_t cpu_stos16(cpu_t *c, uint32_t max_iter)
{
    if (cpu_str_rep_done_at_entry(c))
        return 1u;
    uint32_t n = 0u;
    bool more;   /* declared outside the body: the loop condition uses it */
    do {
        more = MORE_COUNT;
        uint16_t di = c->r[REG_DI];
        c->r[REG_DI] = cpu_str_step_off(c, di, 2u);
        cpu_wr16(c, SEG_ES, di, c->r[REG_AX]);
        n++;
    } while (str_go_on(c, more, n, max_iter));
    return n;
}

CPU_HOT uint32_t cpu_lods8(cpu_t *c, uint32_t max_iter)
{
    if (cpu_str_rep_done_at_entry(c))
        return 1u;
    int seg = cpu_eff_seg(c, SEG_DS);
    uint32_t n = 0u;
    do {
        cpu_set_reg8(c, 0, cpu_rd8(c, seg, c->r[REG_SI]));
        c->r[REG_SI] = cpu_str_step_off(c, c->r[REG_SI], 1u);
        n++;
    } while (str_go_on(c, MORE_COUNT, n, max_iter));
    return n;
}

CPU_HOT uint32_t cpu_lods16(cpu_t *c, uint32_t max_iter)
{
    if (cpu_str_rep_done_at_entry(c))
        return 1u;
    int seg = cpu_eff_seg(c, SEG_DS);
    uint32_t n = 0u;
    bool more;   /* declared outside the body: the loop condition uses it */
    do {
        more = MORE_COUNT;
        uint16_t si = c->r[REG_SI];
        c->r[REG_SI] = cpu_str_step_off(c, si, 2u);
        c->r[REG_AX] = cpu_rd16(c, seg, si);
        n++;
    } while (str_go_on(c, more, n, max_iter));
    return n;
}

/* CMPS: flags = CMP(source, destination), i.e. source - destination, neither operand is written back. */
CPU_HOT uint32_t cpu_cmps8(cpu_t *c, uint32_t max_iter)
{
    if (cpu_str_rep_done_at_entry(c))
        return 1u;
    int seg = cpu_eff_seg(c, SEG_DS);
    uint32_t n = 0u;
    do {
        uint8_t src = cpu_rd8(c, seg, c->r[REG_SI]);
        uint8_t dst = cpu_rd8(c, SEG_ES, c->r[REG_DI]);
        cpu_alu8(c, ALU_CMP, src, dst);
        c->r[REG_SI] = cpu_str_step_off(c, c->r[REG_SI], 1u);
        c->r[REG_DI] = cpu_str_step_off(c, c->r[REG_DI], 1u);
        n++;
    } while (str_go_on(c, MORE_FLAG, n, max_iter));
    return n;
}

CPU_HOT uint32_t cpu_cmps16(cpu_t *c, uint32_t max_iter)
{
    if (cpu_str_rep_done_at_entry(c))
        return 1u;
    int seg = cpu_eff_seg(c, SEG_DS);
    uint32_t n = 0u;
    uint16_t cx;   /* declared outside the body: the loop condition uses it */
    do {
        uint16_t di = c->r[REG_DI];
        c->r[REG_DI] = cpu_str_step_off(c, di, 2u);
        uint16_t dst = cpu_rd16(c, SEG_ES, di);
        cx = (c->rep_prefix != 0u) ? cpu_str_dec_cx(c) : 0u;
        uint16_t si = c->r[REG_SI];
        c->r[REG_SI] = cpu_str_step_off(c, si, 2u);
        uint16_t src = cpu_rd16(c, seg, si);
        cpu_alu16(c, ALU_CMP, src, dst);
        n++;
    } while (str_go_on(c, c->rep_prefix != 0u && rep_flag_more(c, cx), n, max_iter));
    return n;
}

/* SCAS: flags = CMP(AL/AX, destination), destination is not written back. */
CPU_HOT uint32_t cpu_scas8(cpu_t *c, uint32_t max_iter)
{
    if (cpu_str_rep_done_at_entry(c))
        return 1u;
    uint32_t n = 0u;
    do {
        uint8_t dst = cpu_rd8(c, SEG_ES, c->r[REG_DI]);
        cpu_alu8(c, ALU_CMP, cpu_reg8(c, 0), dst);
        c->r[REG_DI] = cpu_str_step_off(c, c->r[REG_DI], 1u);
        n++;
    } while (str_go_on(c, MORE_FLAG, n, max_iter));
    return n;
}

CPU_HOT uint32_t cpu_scas16(cpu_t *c, uint32_t max_iter)
{
    if (cpu_str_rep_done_at_entry(c))
        return 1u;
    uint32_t n = 0u;
    uint16_t cx;   /* declared outside the body: the loop condition uses it */
    do {
        cx = (c->rep_prefix != 0u) ? cpu_str_dec_cx(c) : 0u;
        uint16_t di = c->r[REG_DI];
        c->r[REG_DI] = cpu_str_step_off(c, di, 2u);
        uint16_t dst = cpu_rd16(c, SEG_ES, di);
        cpu_alu16(c, ALU_CMP, c->r[REG_AX], dst);
        n++;
    } while (str_go_on(c, c->rep_prefix != 0u && rep_flag_more(c, cx), n, max_iter));
    return n;
}
