/* cpu_186.c - the 80186 instructions of the 80286 (opcodes 60-6F, C0/C1, C8/C9), dispatched from cpu_exec.c (see
 * cpu_internal.h: cpu_exec186). The behaviour follows the SingleStepTests 80286 real-mode corpus (Harris 80C286); in
 * an earlier version this file also served the NEC V20 (SingleStepTests V20 corpus), and where details were unclear
 * MartyPC's V20 core
 * (https://github.com/dbalsom/martypc, crates/lib/marty_core/src/cpu_vx0/execute.rs, "MartyPC Copyright
 * 2022-2026 Daniel Balsom", MIT License - see THIRD_PARTY_NOTICES.md) was consulted and rewritten in C. */
#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"

/* Protected mode: PUSHA/POPA check their whole 16-byte stack area before changing anything
 * (PRM: #SS(0) if the starting or ending address is outside the limit) - SS limit, expand-down and rights in one go,
 * split in two where the area wraps at 64 K. Real mode keeps the plain word-at-FFFF check below. */
CPU_HOT static void check_stack_area_pm(cpu_t *c, uint16_t first, bool write)
{
    uint32_t end = (uint32_t)first + 16u;
    if (end <= 0x10000u) {
        cpu_seg_check(c, SEG_SS, first, 16u, write);
    } else {
        cpu_seg_check(c, SEG_SS, first, (unsigned)(0x10000u - first), write);
        cpu_seg_check(c, SEG_SS, 0u, (unsigned)(end - 0x10000u), write);
    }
}

/* PUSHA: AX CX DX BX, the SP value from before the first push, BP SI DI. The 286 checks the whole 16-byte area
 * first: if one of the eight words would sit at offset FFFF it faults (#13) before writing anything; in protected
 * mode also against the SS limit/rights. */
CPU_HOT static void pusha(cpu_t *c)
{
    uint16_t sp = c->r[REG_SP];
    if ((sp & 1u) != 0u && sp < 16u)
        cpu_fault(c, CPU_EXC_GP);
    if (cpu_286_pm(c))
        check_stack_area_pm(c, (uint16_t)(sp - 16u), true);
    cpu_push(c, c->r[REG_AX]);
    cpu_push(c, c->r[REG_CX]);
    cpu_push(c, c->r[REG_DX]);
    cpu_push(c, c->r[REG_BX]);
    cpu_push(c, sp);
    cpu_push(c, c->r[REG_BP]);
    cpu_push(c, c->r[REG_SI]);
    cpu_push(c, c->r[REG_DI]);
}

/* POPA: reverse order of PUSHA; the stored SP word is skipped. The 286 checks the area first like PUSHA (a word at
 * offset FFFF: #13 before any register changes; protected mode: the SS limit/rights, #SS(0)). */
CPU_HOT static void popa(cpu_t *c)
{
    if ((c->r[REG_SP] & 1u) != 0u && c->r[REG_SP] >= 0xFFF1u)
        cpu_fault(c, CPU_EXC_GP);
    if (cpu_286_pm(c))
        check_stack_area_pm(c, c->r[REG_SP], false);
    c->r[REG_DI] = cpu_pop(c);
    c->r[REG_SI] = cpu_pop(c);
    c->r[REG_BP] = cpu_pop(c);
    c->r[REG_SP] = (uint16_t)(c->r[REG_SP] + 2u);
    c->r[REG_BX] = cpu_pop(c);
    c->r[REG_DX] = cpu_pop(c);
    c->r[REG_CX] = cpu_pop(c);
    c->r[REG_AX] = cpu_pop(c);
}

/* BOUND r16, m16&16: signed check lower <= r16 <= upper (lower at [m], upper at [m+2]); #5 (a fault: IP of the
 * BOUND pushed) otherwise. The register form is invalid (#6). */
static CPU_COLD void bound(cpu_t *c)
{
    cpu_modrm_t m;
    cpu_decode_modrm(c, &m);
    if (m.is_reg)
        cpu_invalid_286(c);
    int16_t idx = (int16_t)c->r[m.reg];
    int16_t lo = (int16_t)cpu_rd16(c, m.seg, m.off);
    int16_t hi = (int16_t)cpu_rd16(c, m.seg, (uint16_t)(m.off + 2u));
    if (idx < lo || idx > hi) {
        cpu_fault(c, CPU_EXC_BR);
        cpu_interrupt(c, CPU_EXC_BR);   /* only reached outside cpu_run (no fault handler armed) */
    }
}

/* IMUL r16, r/m16, imm (69: imm16, 6B: imm8 sign-extended): truncated 16-bit product into the reg operand;
 * CF = OF = product does not fit a signed 16-bit value. SF/ZF/AF/PF are undefined (masked) and left alone. */
CPU_HOT static void imul_imm(cpu_t *c, bool imm8)
{
    cpu_modrm_t m;
    cpu_decode_modrm(c, &m);
    uint16_t imm = imm8 ? (uint16_t)(int16_t)(int8_t)cpu_fetch8(c) : cpu_fetch16(c);
    int32_t prod = (int32_t)(int16_t)cpu_rm_read16(c, &m) * (int32_t)(int16_t)imm;   /* |prod| <= 2^30 */
    uint16_t lo = (uint16_t)(uint32_t)prod;
    c->r[m.reg] = lo;
    uint16_t flags = (uint16_t)(c->flags & (uint16_t)~(FLAG_CF | FLAG_OF));
    if (prod < -32768 || prod > 32767)
        flags |= (FLAG_CF | FLAG_OF);
    cpu_set_flags(c, flags);
}

/* INS/OUTS: one iteration per cpu_step, REP handling exactly like MOVS (any non-zero rep_prefix repeats while
 * CX != 0). INS writes ES:DI (never overridable); OUTS reads DS:SI or the segment override. */
static void ins(cpu_t *c, bool wide)
{
    cpu_check_iopl(c);   /* 286 protected mode (cpu_286_pm.c step 5a) */
    if (cpu_str_rep_done_at_entry(c))
        return;
    /* order as in the 286 microcode (CX, DI, then the access - see cpu_string.c), visible only when the word write
     * faults at offset FFFF */
    bool more = c->rep_prefix != 0u && cpu_str_dec_cx(c) != 0u;
    uint16_t di = c->r[REG_DI];
    c->r[REG_DI] = cpu_str_step_off(c, di, wide ? 2u : 1u);
    if (wide)
        cpu_wr16(c, SEG_ES, di, c->bus.in16(c->bus.ctx, c->r[REG_DX]));
    else
        cpu_wr8(c, SEG_ES, di, c->bus.in8(c->bus.ctx, c->r[REG_DX]));
    if (c->rep_prefix != 0u)
        cpu_str_rep_continue(c, more);
    else
        c->rep_active = false;
}

static void outs(cpu_t *c, bool wide)
{
    cpu_check_iopl(c);
    if (cpu_str_rep_done_at_entry(c))
        return;
    int seg = cpu_eff_seg(c, SEG_DS);
    bool more = c->rep_prefix != 0u && cpu_str_dec_cx(c) != 0u;   /* CX, SI, read: see ins() */
    uint16_t si = c->r[REG_SI];
    c->r[REG_SI] = cpu_str_step_off(c, si, wide ? 2u : 1u);
    if (wide)
        c->bus.out16(c->bus.ctx, c->r[REG_DX], cpu_rd16(c, seg, si));
    else
        c->bus.out8(c->bus.ctx, c->r[REG_DX], cpu_rd8(c, seg, si));
    if (c->rep_prefix != 0u)
        cpu_str_rep_continue(c, more);
    else
        c->rep_active = false;
}

/* C0/C1: shift/rotate r/m by imm8, count mod 32; ModRM reg 6 is SHL. */
CPU_HOT static void shift_imm(cpu_t *c, bool wide)
{
    uint8_t mb = cpu_fetch8(c);
    int op = (((mb >> 3) & 7u) == 6u) ? 4 : (int)((mb >> 3) & 7u);
    if (mb >= 0xC0u) {   /* register operand: no cpu_modrm_t, no decode/rm calls */
        uint8_t n = (uint8_t)(cpu_fetch8(c) & 0x1Fu);
        if (wide)
            c->r[mb & 7u] = cpu_shift16(c, op, c->r[mb & 7u], n);
        else
            cpu_set_reg8(c, mb & 7u, cpu_shift8(c, op, cpu_reg8(c, mb & 7u), n));
        return;
    }
    cpu_modrm_t m;
    cpu_decode_modrm_mem(c, &m, mb);
    /* imm8 count fetched before the operand is read: the core fetches all instruction bytes before the first
     * data access (code window contract, cpu_bus_t.fetch_window) - a read has no visible side effect here */
    uint8_t n = (uint8_t)(cpu_fetch8(c) & 0x1Fu);
    if (wide) {
        uint16_t v = cpu_rd16(c, m.seg, m.off);
        cpu_wr16(c, m.seg, m.off, cpu_shift16(c, op, v, n));
    } else {
        uint8_t v = cpu_rd8(c, m.seg, m.off);
        cpu_wr8(c, m.seg, m.off, cpu_shift8(c, op, v, n));
    }
}

/* ENTER imm16, imm8: push BP, copy level-1 outer frame pointers from [SS:BP-2], [SS:BP-4], ... and push the
 * new frame pointer (level >= 1), then BP = frame pointer, SP -= imm16. The level is taken modulo 32. SP and BP are worked on in
 * locals and written at the end: a 286 #13 in the middle (a word at offset FFFF) leaves both unchanged while the
 * words pushed so far stay in memory (SST 286 corpus). */
CPU_HOT static void enter(cpu_t *c)
{
    uint16_t size = cpu_fetch16(c);
    uint8_t level = (uint8_t)(cpu_fetch8(c) & 0x1Fu);
    uint16_t sp = (uint16_t)(c->r[REG_SP] - 2u);
    uint16_t bp = c->r[REG_BP];
    cpu_wr16(c, SEG_SS, sp, bp);
    uint16_t frame = sp;
    if (level > 0u) {
        for (unsigned i = 1u; i < level; i++) {
            bp = (uint16_t)(bp - 2u);
            uint16_t v = cpu_rd16(c, SEG_SS, bp);
            sp = (uint16_t)(sp - 2u);
            cpu_wr16(c, SEG_SS, sp, v);
        }
        sp = (uint16_t)(sp - 2u);
        cpu_wr16(c, SEG_SS, sp, frame);
    }
    c->r[REG_BP] = frame;
    c->r[REG_SP] = (uint16_t)(sp - size);
}

/* LEAVE: SP = BP, pop BP - the word is read before SP changes, so a 286 #13 (BP = FFFF) leaves SP as it was. */
CPU_HOT static void leave(cpu_t *c)
{
    uint16_t bp = c->r[REG_BP];
    uint16_t v = cpu_rd16(c, SEG_SS, bp);
    c->r[REG_SP] = (uint16_t)(bp + 2u);
    c->r[REG_BP] = v;
}

CPU_HOT void cpu_exec186(cpu_t *c, uint8_t opcode)
{
    switch (opcode) {
    case 0x60: pusha(c); break;
    case 0x61: popa(c); break;
    case 0x62: bound(c); break;
    case 0x68: cpu_push(c, cpu_fetch16(c)); break;
    case 0x6A: cpu_push(c, (uint16_t)(int16_t)(int8_t)cpu_fetch8(c)); break;
    case 0x69: imul_imm(c, false); break;
    case 0x6B: imul_imm(c, true); break;
    case 0x6C: ins(c, false); break;
    case 0x6D: ins(c, true); break;
    case 0x6E: outs(c, false); break;
    case 0x6F: outs(c, true); break;
    case 0xC0: shift_imm(c, false); break;
    case 0xC1: shift_imm(c, true); break;
    case 0xC8: enter(c); break;
    case 0xC9: leave(c); break;
    case 0x63: case 0x64: case 0x65: case 0x66: case 0x67:
        if (opcode == 0x63u && cpu_286_pm(c)) {
            cpu_286_arpl(c);   /* ARPL: protected mode only (cpu_286_pm.c step 3a) */
            break;
        }
        cpu_fault(c, CPU_EXC_UD);   /* real mode: ARPL (63) is invalid, 64-67 do not exist */
        break;
    default:
        break;   /* unreachable: every opcode cpu_exec.c dispatches here has its case */
    }
}
