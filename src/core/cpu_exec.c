/* cpu_exec.c - instruction decode/execute loop: cpu_run (budgeted run loop with the attn flag) and
 * cpu_step (one step, a thin wrapper around cpu_run's slow path), with interrupt acceptance, the TF trap and
 * per-instruction cycle counts. */
#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"

#include <setjmp.h>

/* Safety limit for the prefix loop in cpu_step: real 8088 hardware has no limit on
 * how many segment/LOCK/REP prefixes can precede an opcode (each is just another byte the prefetch queue
 * feeds through), so there is nothing to "match" here - a genuine 64 KB code segment filled entirely with
 * prefix bytes (e.g. 0xF3) would never reach a real opcode and cpu_step would never return, hanging the
 * host/Pico. After this many prefixes in one instruction, the next byte is treated as the opcode even if it
 * decodes as a prefix value, so a pathological chain always terminates within CPU_MAX_PREFIXES + 1 fetched
 * bytes; no real program comes remotely close to this count. */
#define CPU_MAX_PREFIXES 16u

/* MOV r/m16,sreg (8C) and MOV sreg,r/m16 (8E) encode the segment in the ModRM reg field; on the 8088 only
 * bits 1..0 are decoded, so reg 4..7 alias reg 0..3 (ES CS SS DS). The 286 raises #6 for reg 4..7 instead (and for
 * MOV CS,r/m), checked in the opcode cases. */
static int sreg_of(uint8_t reg)
{
    return reg & 3u;
}

/* ADD/OR/ADC/SBB/AND/SUB/XOR/CMP across all six r/m forms of 00-3D: op = opcode bits 5..3 (ADD..CMP, same
 * order as cpu_alu_op_t), form = opcode bits 2..0 selects the operand pair. Forms 6/7 (segment PUSH/POP,
 * e.g. 06/07/0E/16/17/1E/1F) are handled as their own cases elsewhere in the switch, never reaching here.
 * CMP never writes its result back (cpu_alu8/16 return the untouched first operand for it anyway).
 * Forms 0-3 fetch the ModRM byte themselves: mod == 3 works on c->r[] / cpu_reg8 directly
 * (same as cpu_decode_modrm's mod == 3 branch + cpu_rm_*, which only touch registers then and leave mem_operand
 * clear), otherwise cpu_decode_modrm_mem and plain cpu_rd* / cpu_wr* (is_reg is false there). */
CPU_HOT static void alu_rm(cpu_t *c, uint8_t opcode)
{
    cpu_alu_op_t op = (cpu_alu_op_t)(opcode >> 3);
    switch (opcode & 7u) {
    case 0: {   /* Eb, Gb */
        uint8_t mb = cpu_fetch8(c);
        if (mb >= 0xC0u) {   /* register operand: no cpu_modrm_t, no decode/rm calls */
            uint8_t r = cpu_alu8(c, op, cpu_reg8(c, mb & 7u), cpu_reg8(c, (mb >> 3) & 7u));
            if (op != ALU_CMP)
                cpu_set_reg8(c, mb & 7u, r);
            break;
        }
        cpu_modrm_t m;
        cpu_decode_modrm_mem(c, &m, mb);
        uint8_t r = cpu_alu8(c, op, cpu_rd8(c, m.seg, m.off), cpu_reg8(c, m.reg));
        if (op != ALU_CMP)
            cpu_wr8(c, m.seg, m.off, r);
        break;
    }
    case 1: {   /* Ev, Gv */
        uint8_t mb = cpu_fetch8(c);
        if (mb >= 0xC0u) {
            uint16_t r = cpu_alu16(c, op, c->r[mb & 7u], c->r[(mb >> 3) & 7u]);
            if (op != ALU_CMP)
                c->r[mb & 7u] = r;
            break;
        }
        cpu_modrm_t m;
        cpu_decode_modrm_mem(c, &m, mb);
        uint16_t r = cpu_alu16(c, op, cpu_rd16(c, m.seg, m.off), c->r[m.reg]);
        if (op != ALU_CMP)
            cpu_wr16(c, m.seg, m.off, r);
        break;
    }
    case 2: {   /* Gb, Eb */
        uint8_t mb = cpu_fetch8(c);
        if (mb >= 0xC0u) {
            uint8_t r = cpu_alu8(c, op, cpu_reg8(c, (mb >> 3) & 7u), cpu_reg8(c, mb & 7u));
            if (op != ALU_CMP)
                cpu_set_reg8(c, (mb >> 3) & 7u, r);
            break;
        }
        cpu_modrm_t m;
        cpu_decode_modrm_mem(c, &m, mb);
        uint8_t r = cpu_alu8(c, op, cpu_reg8(c, m.reg), cpu_rd8(c, m.seg, m.off));
        if (op != ALU_CMP)
            cpu_set_reg8(c, m.reg, r);
        break;
    }
    case 3: {   /* Gv, Ev */
        uint8_t mb = cpu_fetch8(c);
        if (mb >= 0xC0u) {
            uint16_t r = cpu_alu16(c, op, c->r[(mb >> 3) & 7u], c->r[mb & 7u]);
            if (op != ALU_CMP)
                c->r[(mb >> 3) & 7u] = r;
            break;
        }
        cpu_modrm_t m;
        cpu_decode_modrm_mem(c, &m, mb);
        uint16_t r = cpu_alu16(c, op, c->r[m.reg], cpu_rd16(c, m.seg, m.off));
        if (op != ALU_CMP)
            c->r[m.reg] = r;
        break;
    }
    case 4: {   /* AL, Ib */
        uint8_t imm = cpu_fetch8(c);
        uint8_t r = cpu_alu8(c, op, cpu_reg8(c, 0), imm);
        if (op != ALU_CMP)
            cpu_set_reg8(c, 0, r);
        break;
    }
    case 5: {   /* AX, Iv */
        uint16_t imm = cpu_fetch16(c);
        uint16_t r = cpu_alu16(c, op, c->r[REG_AX], imm);
        if (op != ALU_CMP)
            c->r[REG_AX] = r;
        break;
    }
    default:
        break;   /* unreachable: forms 6/7 never dispatch here */
    }
}

/* PUSH r16 (50+r): the 286 pushes the original value of SP for PUSH SP (unlike the 8088). */
static void push_reg16(cpu_t *c, int reg)
{
    cpu_push(c, c->r[reg]);
}

/* XLAT: AL = [DS:BX+AL] (default segment DS, overridable); D7. */
CPU_HOT static void xlat(cpu_t *c)
{
    uint16_t off = (uint16_t)(c->r[REG_BX] + cpu_reg8(c, 0));
    cpu_set_reg8(c, 0, cpu_rd8(c, cpu_eff_seg(c, SEG_DS), off));
}

/* Shift group op for D0-D3: the ModRM reg field, reg 6 is plain SHL on the 286. */
static int shift_op(const cpu_t *c, uint8_t reg)
{
    (void)c;
    return (reg == 6u) ? 4 : (int)reg;
}

/* Shift count of D2/D3: CL, masked to 5 bits. */
static uint8_t shift_count_cl(const cpu_t *c)
{
    return (uint8_t)(cpu_reg8(c, 1) & 0x1Fu);
}

/* D0-D3 body: one_or_cl = 1 shifts by the literal 1 (D0/D1), 0 by CL (D2/D3, shift_count_cl); wide = r/m16. The
 * ModRM byte is fetched here: mod == 3 reads/writes the register directly, otherwise
 * cpu_decode_modrm_mem and cpu_rd* / cpu_wr*. The count is taken after the decode, as before. */
CPU_HOT static inline void shift_group(cpu_t *c, bool wide, uint8_t one_or_cl)
{
    uint8_t mb = cpu_fetch8(c);
    int op = shift_op(c, (uint8_t)((mb >> 3) & 7u));
    if (mb >= 0xC0u) {
        uint8_t n = one_or_cl ? 1u : shift_count_cl(c);
        if (wide) {
            c->r[mb & 7u] = cpu_shift16(c, op, c->r[mb & 7u], n);
        } else {
            cpu_set_reg8(c, mb & 7u, cpu_shift8(c, op, cpu_reg8(c, mb & 7u), n));
        }
        return;
    }
    cpu_modrm_t m;
    cpu_decode_modrm_mem(c, &m, mb);
    uint8_t n = one_or_cl ? 1u : shift_count_cl(c);
    if (wide) {
        cpu_wr16(c, m.seg, m.off, cpu_shift16(c, op, cpu_rd16(c, m.seg, m.off), n));
    } else {
        cpu_wr8(c, m.seg, m.off, cpu_shift8(c, op, cpu_rd8(c, m.seg, m.off), n));
    }
}

/* Condition for the 16 Jcc test codes, shared by 70-7F and their 8088 aliases 60-6F (opcode & 0x0F). */
static bool cond_true(const cpu_t *c, uint8_t cond)
{
    bool cf = (c->flags & FLAG_CF) != 0;
    bool zf = (c->flags & FLAG_ZF) != 0;
    bool sf = (c->flags & FLAG_SF) != 0;
    bool of = (c->flags & FLAG_OF) != 0;
    bool pf = (c->flags & FLAG_PF) != 0;
    switch (cond & 0x0Fu) {
    case 0x0: return of;                  /* JO */
    case 0x1: return !of;                 /* JNO */
    case 0x2: return cf;                  /* JB/JC/JNAE */
    case 0x3: return !cf;                 /* JAE/JNB/JNC */
    case 0x4: return zf;                  /* JE/JZ */
    case 0x5: return !zf;                 /* JNE/JNZ */
    case 0x6: return cf || zf;            /* JBE/JNA */
    case 0x7: return !cf && !zf;          /* JA/JNBE */
    case 0x8: return sf;                  /* JS */
    case 0x9: return !sf;                 /* JNS */
    case 0xA: return pf;                  /* JP/JPE */
    case 0xB: return !pf;                 /* JNP/JPO */
    case 0xC: return sf != of;            /* JL/JNGE */
    case 0xD: return sf == of;            /* JGE/JNL */
    case 0xE: return (sf != of) || zf;    /* JLE/JNG */
    default:  return (sf == of) && !zf;   /* JG/JNLE (0xF) */
    }
}

/* Between-instruction work, run whenever attn is set (always by cpu_step). Returns the cycles if this step was
 * consumed by an accepted NMI/INTR/TF trap or a HLT wait, 0 if an instruction is to be executed now. */
static inline uint32_t cpu_check_events(cpu_t *c)
{
    /* Pending interrupts/traps are resolved before fetching the next instruction, in real 8088 priority
     * order (Intel's documented interrupt priority table; confirmed by Shirriff's die analysis of the trap
     * latch/NOR gate and by MartyPC's step_finish(): NMI and INTR both outrank the single-step trap, which
     * is the *lowest* priority of the three, not the highest):
     * int_inhibit (set by MOV SS/POP SS/STI) blocks everything for exactly one instruction - including a
     * trap, NMI or INTR that became pending while it was counting down; otherwise NMI (ignores IF), then
     * INTR (gated by IF; the bus answers with the vector via inta()), then - only if neither of those two
     * fired - the TF single-step trap queued by the previous instruction. A trap pre-empted by an accepted
     * NMI/INTR this way is dropped, not deferred: the trap latch is reloaded (from the then-current TF,
     * already cleared by cpu_interrupt) at the next instruction boundary rather than staying queued, so the
     * handler itself runs untraced (matches real hardware/MartyPC; observable only under a tracing
     * debugger). Any of the three also wakes the CPU from HLT and ends a REP that was mid-way (rep_active);
     * with none of this pending, a halted CPU just burns a few cycles without fetching anything. */
    if (c->int_inhibit > 0u) {
        c->int_inhibit--;
    } else if (c->nmi_pending) {
        c->nmi_pending = false;
        c->pending_tf_trap = false;
        c->halted = false;
        c->shutdown = false;   /* NMI ends a 286 shutdown */
        c->rep_active = false;
        cpu_interrupt(c, CPU_EXC_NMI);
        return CPU_CYCLES_INTERRUPT_ACK;
    } else if (c->intr && (c->flags & FLAG_IF) != 0u && !c->shutdown) {
        uint8_t vector = c->bus.inta(c->bus.ctx);
        c->pending_tf_trap = false;
        c->halted = false;
        c->rep_active = false;
        cpu_interrupt(c, vector);
        return CPU_CYCLES_INTERRUPT_ACK;
    } else if (c->pending_tf_trap) {
        c->pending_tf_trap = false;
        c->halted = false;
        c->rep_active = false;
        cpu_interrupt(c, CPU_EXC_DB);
        return CPU_CYCLES_INTERRUPT_ACK;
    }

    if (c->halted)
        return CPU_CYCLES_HALT_WAIT;
    return 0u;
}

/* attn as it has to be after a step (see cpu_t.attn): the conditions cpu_check_events or the TF-trap queueing in
 * cpu_run look at, and an exit requested during the step (cpu_request_exit from a bus callback). */
static inline bool cpu_attn_needed(const cpu_t *c)
{
    return (c->flags & FLAG_TF) != 0u || c->int_inhibit != 0u || c->nmi_pending || c->pending_tf_trap ||
           c->halted || (c->intr && (c->flags & FLAG_IF) != 0u && !c->shutdown) || c->exit_req;
}

/* Halted and nothing cpu_check_events could act on: cpu_run returns, cpu_step burns CPU_CYCLES_HALT_WAIT. */
static inline bool cpu_halted_idle(const cpu_t *c)
{
    return c->halted && c->int_inhibit == 0u && !c->nmi_pending && !c->pending_tf_trap &&
           !(c->intr && (c->flags & FLAG_IF) != 0u && !c->shutdown);
}

typedef uint32_t (*cpu_str_fn_t)(cpu_t *c, uint32_t max_iter);

/* String op dispatch: runs fn for up to cpu_batch_max_iter iterations (CX bounds a REP), returns their cycles (k
 * per iteration, no memory operand surcharge - string ops never decode a ModRM). fn is a constant at every call
 * site, so this inlines to a direct call. The prefixes/opcode are decoded once per batch: a REP that overwrites
 * its own instruction bytes (self-modifying code) sees the change only after the batch ends or is interrupted -
 * like the real CPU, whose microcode loop does not refetch the instruction; cpu_step re-decodes per iteration.
 * 286 REP: through rep_batch_286 (one model check per REP dispatch, nothing per iteration). */
static CPU_COLD uint32_t rep_batch_286(cpu_t *c, uint32_t max_iter, uint32_t k, cpu_str_fn_t fn);

static inline uint32_t string_op(cpu_t *c, uint32_t limit, uint8_t opcode, cpu_str_fn_t fn)
{
    uint32_t k = cpu_cycles(c, opcode, false);
    if (c->rep_prefix == 0u)
        return k * fn(c, 1u);
    uint32_t max_iter = cpu_batch_max_iter(limit, k, c->r[REG_CX]);
    return k * rep_batch_286(c, max_iter, k, fn);
}

#ifdef RP2AT_STRING_STATS
/* A REP batch to the statistics (cpu_string_stats_t): the kind from the string function, "video" from the
 * addresses at the batch's start (dst = ES:DI; src = DS:SI or the override, not for STOS). */
static inline bool str_video(uint32_t lin) { return lin - 0xA0000u < 0x20000u; }

static CPU_COLD void string_stats_count(cpu_t *c, cpu_str_fn_t fn, uint32_t dst, uint32_t src, uint32_t n)
{
    unsigned kind = (fn == cpu_movs8 || fn == cpu_movs16)   ? (unsigned)CPU_STR_MOVS
                    : (fn == cpu_stos8 || fn == cpu_stos16) ? (unsigned)CPU_STR_STOS
                                                            : (unsigned)CPU_STR_OTHER;
    cpu_string_stats_t *s = &c->str_stats;
    s->batches[kind]++;
    s->iters[kind] += n;
    if (str_video(dst) || (kind != CPU_STR_STOS && str_video(src))) {
        s->video_batches[kind]++;
        s->video_iters[kind] += n;
    }
}
#endif

/* A 286 REP batch can end in a fault (cpu_fault longjmps out of fn, its iteration count is lost): rep_cx0/rep_k
 * let the fault handler in cpu_run_286 count the iterations done so far. */
static CPU_COLD uint32_t rep_batch_286(cpu_t *c, uint32_t max_iter, uint32_t k, cpu_str_fn_t fn)
{
    c->rep_cx0 = c->r[REG_CX];
    c->rep_k = (uint8_t)k;   /* cycle table entries are bytes */
#ifdef RP2AT_STRING_STATS
    uint32_t dst = c->seg_base[SEG_ES] + c->r[REG_DI];
    uint32_t src = c->seg_base[cpu_eff_seg(c, SEG_DS)] + c->r[REG_SI];
#endif
    uint32_t n = fn(c, max_iter);
    c->rep_k = 0u;
#ifdef RP2AT_STRING_STATS
    if (c->rep_cx0 != 0u) /* CX = 0: the REP does nothing (fn returned 1 for its cycles) */
        string_stats_count(c, fn, dst, src, n);
#endif
    return n;
}


/* The run loop. Normal case (attn clear): one byte test, then the instruction. attn set: the full
 * between-instruction path - halted-idle exit, the interrupt priority chain (cpu_check_events), the TF trap
 * queued after the instruction - and attn recomputed from the state afterwards. While attn is clear TF is clear
 * too, so the fast path never needs the trap queueing; anything an instruction does that needs attention later
 * sets attn itself (see cpu_t.attn). REP string ops run their iterations in one go
 * while attn stays clear and budget remains (the remaining budget budget_cycles - cycles is their
 * limit, see cpu_batch_max_iter); an event raised by a bus callback during an iteration sets attn and ends the
 * batch there, so it is checked before the next iteration exactly as between two steps.
 * The instruction body (prefixes, opcode, operands - formerly the separate function cpu_exec_insn,
 * which gcc kept out of line) is written out inside the loop, so no call, prologue and epilogue per instruction;
 * every case either breaks to the cycle-table lookup at the end or sets k itself and jumps to insn_done. */
static uint32_t cpu_run_286(cpu_t *c, uint32_t budget_cycles);

CPU_HOT uint32_t cpu_run(cpu_t *c, uint32_t budget_cycles)
{
    /* run_reenter is only set by cpu_run_286 for its own call of this loop (see there): every call enters
     * cpu_run_286 once, which comes back here with its fault handler armed - and with the count so far (run_resume:
     * 0, or the cycles up to the last fault and its delivery). */
    uint32_t cycles = 0u;
    if (!c->run_reenter) {
        c->exit_req = false;   /* only a request made while this call runs counts (cpu_request_exit) */
        return cpu_run_286(c, budget_cycles);
    } else {
        c->run_reenter = false;
        cycles = c->run_resume;
    }
    while (cycles < budget_cycles) {
        bool slow = c->attn;
        if (slow) {
            if (c->exit_req) {   /* cpu_request_exit: attn stays set, the next step recomputes it */
                c->exit_req = false;
                break;
            }
            if (cpu_halted_idle(c))
                break;
            uint32_t ev = cpu_check_events(c);
            if (ev != 0u) {
                cycles += ev;
                c->attn = cpu_attn_needed(c);
                continue;
            }
            c->tf_before = (c->flags & FLAG_TF) != 0u;   /* sampled before this instruction runs, see below */
            c->tf_trap_suppressed = false;
        }
        /* A REP may batch up to the budget. On the attn path it runs exactly one iteration all the same: attn
         * stays set during the step, and the batch loops stop after any iteration that finds attn set. */
        uint32_t k;
        c->run_cycles = cycles;   /* for I/O device sync and the 286 fault handler, see cpu_t.run_cycles */
        c->insn_ip = c->ip;
        c->seg_override = -1;
        c->rep_prefix = 0;
        c->mem_operand = false;
        cpu_fetch_begin(c);   /* fp/fp_end into the persistent code window */

        /* Prefix loop + opcode fetch, merged into one cpu_fetch8 per byte (the
         * first byte used to be read twice - once by cpu_rd8 here to classify it, once more by cpu_fetch8 below
         * once a non-prefix byte was found). Whatever byte ends the loop (prefix or not) is already in `opcode`
         * and c->ip already points past it, exactly as cpu_fetch8 would have left it. CPU_MAX_PREFIXES bounds
         * the loop itself (see above). */
        uint8_t opcode;
        unsigned prefix_count = 0u;
        for (;;) {
            opcode = cpu_fetch8(c);
            if (prefix_count >= CPU_MAX_PREFIXES)
                break;
            /* One table load per byte, no model check: c->prefix_class (chosen by cpu_init) already knows
             * which bytes are prefixes. */
            uint8_t pfx = c->prefix_class[opcode];
            if (pfx == CPU_PFX_NONE)
                break;
            prefix_count++;
            /* 286: from the 5th prefix on the instruction may exceed 10 bytes (#13) - only prefixed instructions
             * pay for this check */
            if (prefix_count == CPU_286_LENGTH_CHECK_PREFIXES)
                cpu_286_check_length(c);
            if (pfx <= CPU_PFX_SEG_DS)
                c->seg_override = (int8_t)(pfx - CPU_PFX_SEG_ES);   /* SEG_ES..SEG_DS */
            else if (pfx == CPU_PFX_REP)
                c->rep_prefix = opcode;   /* F2/F3 */
            else if (pfx == CPU_PFX_LOCK)
                cpu_check_iopl(c);   /* 286 protected mode: LOCK is IOPL-sensitive; else no effect (single core) */
        }

        switch (opcode) {

        /* MOV r/m8/16, reg8/16 and MOV reg8/16, r/m8/16 */
        case 0x88: { cpu_modrm_t m; cpu_decode_modrm(c, &m); cpu_rm_write8(c, &m, cpu_reg8(c, m.reg)); break; }
        case 0x89: { cpu_modrm_t m; cpu_decode_modrm(c, &m); cpu_rm_write16(c, &m, c->r[m.reg]); break; }
        case 0x8A: { cpu_modrm_t m; cpu_decode_modrm(c, &m); cpu_set_reg8(c, m.reg, cpu_rm_read8(c, &m)); break; }
        case 0x8B: { cpu_modrm_t m; cpu_decode_modrm(c, &m); c->r[m.reg] = cpu_rm_read16(c, &m); break; }

        /* MOV r/m16, sreg and MOV sreg, r/m16 (reg field aliases 4..7 -> 0..3, see sreg_of()) */
        case 0x8C: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            if (m.reg > 3u)
                cpu_invalid_286(c);   /* 286: no segment register 4..7 (#6) */
            cpu_rm_write16(c, &m, c->sreg[sreg_of(m.reg)]);
            break;
        }
        case 0x8E: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            int sr = sreg_of(m.reg);
            if (sr != (int)m.reg || sr == SEG_CS)
                cpu_invalid_286(c);   /* 286: MOV CS,r/m and segment register 4..7 are invalid (#6) */
            cpu_load_sreg(c, sr, cpu_rm_read16(c, &m));
            if (sr == SEG_SS) {
                c->int_inhibit = 1;   /* MOV SS,r/m: no INTR/NMI/TF before the next instruction */
                c->attn = true;
            }
            break;
        }

        /* MOV AL/AX, [moffs] and MOV [moffs], AL/AX - direct disp16 address, default segment DS */
        case 0xA0: {
            uint16_t off = cpu_fetch16(c);
            cpu_set_reg8(c, 0, cpu_rd8(c, cpu_eff_seg(c, SEG_DS), off));
            break;
        }
        case 0xA1: { uint16_t off = cpu_fetch16(c); c->r[REG_AX] = cpu_rd16(c, cpu_eff_seg(c, SEG_DS), off); break; }
        case 0xA2: { uint16_t off = cpu_fetch16(c); cpu_wr8(c, cpu_eff_seg(c, SEG_DS), off, cpu_reg8(c, 0)); break; }
        case 0xA3: { uint16_t off = cpu_fetch16(c); cpu_wr16(c, cpu_eff_seg(c, SEG_DS), off, c->r[REG_AX]); break; }

        /* MOV reg8, imm8 / MOV reg16, imm16 */
        case 0xB0: case 0xB1: case 0xB2: case 0xB3:
        case 0xB4: case 0xB5: case 0xB6: case 0xB7:
            cpu_set_reg8(c, opcode - 0xB0, cpu_fetch8(c));
            break;
        case 0xB8: case 0xB9: case 0xBA: case 0xBB:
        case 0xBC: case 0xBD: case 0xBE: case 0xBF:
            c->r[opcode - 0xB8] = cpu_fetch16(c);
            break;

        /* MOV r/m8, imm8 and MOV r/m16, imm16 (C6/C7 reg != 0 is undefined on the 8088; treated as reg == 0;
         * #6 on the 286) */
        case 0xC6: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            if (m.reg != 0u)
                cpu_invalid_286(c);
            uint8_t v = cpu_fetch8(c);
            cpu_rm_write8(c, &m, v);
            break;
        }
        case 0xC7: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            if (m.reg != 0u)
                cpu_invalid_286(c);
            uint16_t v = cpu_fetch16(c);
            cpu_rm_write16(c, &m, v);
            break;
        }

        /* LEA reg16, m (register-operand form is excluded from the 8088 tests; cpu_decode_modrm leaves off == 0 then;
         * #6 on the 286) */
        case 0x8D: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            if (m.is_reg)
                cpu_invalid_286(c);
            c->r[m.reg] = m.off;
            break;
        }

        /* LES/LDS reg16, m16:16 (register-operand form excluded from the 8088 tests, see cpu_decode_modrm; #6 on
         * the 286) */
        case 0xC4: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            if (m.is_reg)
                cpu_invalid_286(c);
            uint16_t lo = cpu_rd16(c, m.seg, m.off);
            uint16_t hi = cpu_rd16(c, m.seg, (uint16_t)(m.off + 2u));
            cpu_load_sreg(c, SEG_ES, hi);   /* first: a protected-mode fault leaves the register alone */
            c->r[m.reg] = lo;
            break;
        }
        case 0xC5: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            if (m.is_reg)
                cpu_invalid_286(c);
            uint16_t lo = cpu_rd16(c, m.seg, m.off);
            uint16_t hi = cpu_rd16(c, m.seg, (uint16_t)(m.off + 2u));
            cpu_load_sreg(c, SEG_DS, hi);   /* first: a protected-mode fault leaves the register alone */
            c->r[m.reg] = lo;
            break;
        }

        /* XCHG r/m8, reg8 and XCHG r/m16, reg16 */
        case 0x86: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            uint8_t tmp = cpu_rm_read8(c, &m);
            cpu_rm_write8(c, &m, cpu_reg8(c, m.reg));
            cpu_set_reg8(c, m.reg, tmp);
            break;
        }
        case 0x87: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            uint16_t tmp = cpu_rm_read16(c, &m);
            cpu_rm_write16(c, &m, c->r[m.reg]);
            c->r[m.reg] = tmp;
            break;
        }

        /* XCHG AX, reg16 (90 is XCHG AX,AX, i.e. NOP) */
        case 0x90: case 0x91: case 0x92: case 0x93:
        case 0x94: case 0x95: case 0x96: case 0x97: {
            int reg = opcode - 0x90;
            uint16_t tmp = c->r[REG_AX];
            c->r[REG_AX] = c->r[reg];
            c->r[reg] = tmp;
            break;
        }

        /* XLAT: AL = [DS:BX+AL] (default segment DS, overridable) */
        case 0xD7: xlat(c); break;

        /* String instructions (MOVS/CMPS/STOS/LODS/SCAS): one cpu_step call = one iteration, a cpu_run dispatch up
         * to cpu_batch_max_iter iterations; REP/REPE/REPNE (c->rep_prefix, decoded by the prefix loop
         * above) and the continuation/stop decision are entirely cpu_string.c's job, see cpu_internal.h. */
        case 0xA4: k = string_op(c, budget_cycles - cycles, 0xA4, cpu_movs8); goto insn_done;
        case 0xA5: k = string_op(c, budget_cycles - cycles, 0xA5, cpu_movs16); goto insn_done;
        case 0xA6: k = string_op(c, budget_cycles - cycles, 0xA6, cpu_cmps8); goto insn_done;
        case 0xA7: k = string_op(c, budget_cycles - cycles, 0xA7, cpu_cmps16); goto insn_done;
        case 0xAA: k = string_op(c, budget_cycles - cycles, 0xAA, cpu_stos8); goto insn_done;
        case 0xAB: k = string_op(c, budget_cycles - cycles, 0xAB, cpu_stos16); goto insn_done;
        case 0xAC: k = string_op(c, budget_cycles - cycles, 0xAC, cpu_lods8); goto insn_done;
        case 0xAD: k = string_op(c, budget_cycles - cycles, 0xAD, cpu_lods16); goto insn_done;
        case 0xAE: k = string_op(c, budget_cycles - cycles, 0xAE, cpu_scas8); goto insn_done;
        case 0xAF: k = string_op(c, budget_cycles - cycles, 0xAF, cpu_scas16); goto insn_done;

        /* IN/OUT: fixed port (imm8, E4-E7) or variable port (DX, EC-EF). The bus callbacks fully own the
         * device side (cpu_bus_t in cpu.h) - e.g. the "no device present" default of FF/FFFF for IN, and OUT
         * never touching memory, are the bus implementation's job, not the core's. */
        /* I/O: c->run_cycles (cycles so far in this call, stored at the top of the loop) is what the bus's device
         * sync reads, see cpu_t.run_cycles */
        case 0xE4: {
            cpu_check_iopl(c);   /* 286 protected mode: CPL <= IOPL (all IN/OUT, cpu_286_pm.c step 5a) */
            uint8_t port = cpu_fetch8(c);
            cpu_set_reg8(c, 0, c->bus.in8(c->bus.ctx, port));
            break;
        }
        case 0xE5: {
            cpu_check_iopl(c);
            uint8_t port = cpu_fetch8(c);
            c->r[REG_AX] = c->bus.in16(c->bus.ctx, port);
            break;
        }
        case 0xE6: {
            cpu_check_iopl(c);
            uint8_t port = cpu_fetch8(c);
            c->bus.out8(c->bus.ctx, port, cpu_reg8(c, 0));
            break;
        }
        case 0xE7: {
            cpu_check_iopl(c);
            uint8_t port = cpu_fetch8(c);
            c->bus.out16(c->bus.ctx, port, c->r[REG_AX]);
            break;
        }
        case 0xEC: cpu_check_iopl(c); cpu_set_reg8(c, 0, c->bus.in8(c->bus.ctx, c->r[REG_DX])); break;
        case 0xED: cpu_check_iopl(c); c->r[REG_AX] = c->bus.in16(c->bus.ctx, c->r[REG_DX]); break;
        case 0xEE: cpu_check_iopl(c); c->bus.out8(c->bus.ctx, c->r[REG_DX], cpu_reg8(c, 0)); break;
        case 0xEF: cpu_check_iopl(c); c->bus.out16(c->bus.ctx, c->r[REG_DX], c->r[REG_AX]); break;

        /* ESC D8-DF (8087 opcode space): no coprocessor is present, so the 8088 itself only decodes the ModRM
         * byte (including any displacement) and, for a memory operand, runs one dummy read cycle; a register
         * operand is a pure NOP beyond the ModRM byte. The actual FPU op (opcode bits 2..0 plus the ModRM reg
         * field) is meaningless here - there is nothing to execute, nothing is written back. */
        case 0xD8: case 0xD9: case 0xDA: case 0xDB:
        case 0xDC: case 0xDD: case 0xDE: case 0xDF: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            cpu_286_esc(c, &m);   /* #7 with MSW.EM/TS, word read of a memory operand (#13 at FFFF) */
            break;
        }

        /* SAHF/LAHF: flags low byte <-> AH */
        case 0x9E: cpu_set_flags(c, (uint16_t)((c->flags & 0xFF00u) | cpu_reg8(c, 4))); break;
        case 0x9F: cpu_set_reg8(c, 4, (uint8_t)c->flags); break;

        /* CBW/CWD: sign-extend AL into AX, or AX into DX:AX */
        case 0x98: c->r[REG_AX] = (uint16_t)(int16_t)(int8_t)cpu_reg8(c, 0); break;
        case 0x99: c->r[REG_DX] = (c->r[REG_AX] & 0x8000u) ? 0xFFFFu : 0x0000u; break;

        /* PUSHF/POPF */
        case 0x9C: cpu_push(c, c->flags); break;
        case 0x9D: cpu_load_flags(c, cpu_pop(c)); break;   /* may set IF/TF: attn, see cpu_load_flags */

        /* PUSH/POP general register (50+r/58+r) */
        case 0x50: case 0x51: case 0x52: case 0x53:
        case 0x54: case 0x55: case 0x56: case 0x57:
            push_reg16(c, opcode - 0x50);
            break;
        case 0x58: case 0x59: case 0x5A: case 0x5B:
        case 0x5C: case 0x5D: case 0x5E: case 0x5F:
            c->r[opcode - 0x58] = cpu_pop(c);
            break;

        /* PUSH/POP segment register */
        case 0x06: cpu_push(c, c->sreg[SEG_ES]); break;
        case 0x07: cpu_pop_sreg(c, SEG_ES); break;
        case 0x0E: cpu_push(c, c->sreg[SEG_CS]); break;
        case 0x16: cpu_push(c, c->sreg[SEG_SS]); break;
        case 0x17:
            cpu_pop_sreg(c, SEG_SS);
            c->int_inhibit = 1;   /* POP SS: no INTR/NMI/TF before the next instruction */
            c->attn = true;
            break;
        case 0x1E: cpu_push(c, c->sreg[SEG_DS]); break;
        case 0x1F: cpu_pop_sreg(c, SEG_DS); break;
        /* 0F: the 286 system instructions (cpu_286.c) */
        case 0x0F:
            cpu_286_exec0f(c);
            break;

        /* POP r/m16 (8F reg != 0: #6) */
        case 0x8F: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            if (m.reg != 0u)
                cpu_invalid_286(c);
            cpu_rm_write16(c, &m, cpu_pop(c));
            break;
        }

        /* ADD OR ADC SBB AND SUB XOR CMP, r/m<->reg and AL/AX,imm forms - see alu_rm() */
        case 0x00: case 0x01: case 0x02: case 0x03: case 0x04: case 0x05:
        case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D:
        case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15:
        case 0x18: case 0x19: case 0x1A: case 0x1B: case 0x1C: case 0x1D:
        case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25:
        case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x2D:
        case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35:
        case 0x38: case 0x39: case 0x3A: case 0x3B: case 0x3C: case 0x3D:
            alu_rm(c, opcode);
            break;

        /* ALU reg/m, immediate: 80 Eb,Ib / 81 Ev,Iv / 82 Eb,Ib (alias of 80) / 83 Ev,Ib (sign-extended to 16
         * bit). The ModRM reg field selects the op, same ADD..CMP order as cpu_alu_op_t / alu_rm(). */
        case 0x80: case 0x82: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            cpu_alu_op_t op = (cpu_alu_op_t)m.reg;
            uint8_t imm = cpu_fetch8(c);
            uint8_t r = cpu_alu8(c, op, cpu_rm_read8(c, &m), imm);
            if (op != ALU_CMP)
                cpu_rm_write8(c, &m, r);
            break;
        }
        case 0x81: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            cpu_alu_op_t op = (cpu_alu_op_t)m.reg;
            uint16_t imm = cpu_fetch16(c);
            uint16_t r = cpu_alu16(c, op, cpu_rm_read16(c, &m), imm);
            if (op != ALU_CMP)
                cpu_rm_write16(c, &m, r);
            break;
        }
        case 0x83: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            cpu_alu_op_t op = (cpu_alu_op_t)m.reg;
            uint16_t imm = (uint16_t)(int16_t)(int8_t)cpu_fetch8(c);
            uint16_t r = cpu_alu16(c, op, cpu_rm_read16(c, &m), imm);
            if (op != ALU_CMP)
                cpu_rm_write16(c, &m, r);
            break;
        }

        /* TEST r/m, reg and TEST AL/AX, imm: AND without writing the result back */
        case 0x84: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            cpu_alu8(c, ALU_AND, cpu_rm_read8(c, &m), cpu_reg8(c, m.reg));
            break;
        }
        case 0x85: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            cpu_alu16(c, ALU_AND, cpu_rm_read16(c, &m), c->r[m.reg]);
            break;
        }
        case 0xA8: { uint8_t imm = cpu_fetch8(c); cpu_alu8(c, ALU_AND, cpu_reg8(c, 0), imm); break; }
        case 0xA9: { uint16_t imm = cpu_fetch16(c); cpu_alu16(c, ALU_AND, c->r[REG_AX], imm); break; }

        /* INC/DEC reg16 (40+r/48+r): CF unchanged, see cpu_inc16/cpu_dec16 */
        case 0x40: case 0x41: case 0x42: case 0x43:
        case 0x44: case 0x45: case 0x46: case 0x47:
            c->r[opcode - 0x40] = cpu_inc16(c, c->r[opcode - 0x40]);
            break;
        case 0x48: case 0x49: case 0x4A: case 0x4B:
        case 0x4C: case 0x4D: case 0x4E: case 0x4F:
            c->r[opcode - 0x48] = cpu_dec16(c, c->r[opcode - 0x48]);
            break;

        /* Group F6 (r/m8): /0 and /1 are both TEST r/m8,imm8 (alias), /2 NOT, /3 NEG, /4 MUL, /5 IMUL, /6 DIV,
         * /7 IDIV. DIV/IDIV raise the divide error themselves (cpu_interrupt) and must not have anything written
         * back here - see cpu_internal.h/cpu_muldiv.c. */
        case 0xF6: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            switch (m.reg) {
            case 0: case 1: { uint8_t imm = cpu_fetch8(c); cpu_alu8(c, ALU_AND, cpu_rm_read8(c, &m), imm); break; }
            case 2: cpu_rm_write8(c, &m, (uint8_t)~cpu_rm_read8(c, &m)); break;
            case 3: cpu_rm_write8(c, &m, cpu_neg8(c, cpu_rm_read8(c, &m))); break;
            case 4: cpu_mul8(c, cpu_rm_read8(c, &m)); break;
            case 5: cpu_imul8(c, cpu_rm_read8(c, &m)); break;
            case 6: cpu_div8(c, cpu_rm_read8(c, &m)); break;
            default: cpu_idiv8(c, cpu_rm_read8(c, &m)); break;   /* case 7 */
            }
            break;
        }
        /* Group F7 (r/m16): same layout as F6, 16-bit. */
        case 0xF7: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            switch (m.reg) {
            case 0: case 1: { uint16_t imm = cpu_fetch16(c); cpu_alu16(c, ALU_AND, cpu_rm_read16(c, &m), imm); break; }
            case 2: cpu_rm_write16(c, &m, (uint16_t)~cpu_rm_read16(c, &m)); break;
            case 3: cpu_rm_write16(c, &m, cpu_neg16(c, cpu_rm_read16(c, &m))); break;
            case 4: cpu_mul16(c, cpu_rm_read16(c, &m)); break;
            case 5: cpu_imul16(c, cpu_rm_read16(c, &m)); break;
            case 6: cpu_div16(c, cpu_rm_read16(c, &m)); break;
            default: cpu_idiv16(c, cpu_rm_read16(c, &m)); break;   /* case 7 */
            }
            break;
        }

        /* DAA/DAS/AAA/AAS: BCD/ASCII adjust on AL (AAA/AAS also touch AH), see cpu_bcd.c. */
        case 0x27: cpu_daa(c); break;
        case 0x2F: cpu_das(c); break;
        case 0x37: cpu_aaa(c); break;
        case 0x3F: cpu_aas(c); break;

        /* AAM/AAD: ASCII adjust after multiply/before divide, base = imm8 (not hardwired to 10). AAM divides by
         * base, so base == 0 raises a divide error (handled inside cpu_aam). */
        case 0xD4: {
            cpu_aam(c, cpu_fetch8(c));
            break;
        }
        case 0xD5: {
            cpu_aad(c, cpu_fetch8(c));
            break;
        }

        /* SALC (undocumented): AL = CF ? 0xFF : 0x00, no flags affected. */
        case 0xD6:
            cpu_salc(c);
            break;

        /* Group FE (r/m8): /0 INC, /1 DEC. No other reg value is documented or present in the SST data; /1's
         * DEC path is used as the fallback so an undocumented reg can't do nothing silently (286: #6). */
        case 0xFE: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            if (m.reg > 1u)
                cpu_invalid_286(c);
            if (m.reg == 0)
                cpu_rm_write8(c, &m, cpu_inc8(c, cpu_rm_read8(c, &m)));
            else
                cpu_rm_write8(c, &m, cpu_dec8(c, cpu_rm_read8(c, &m)));
            break;
        }
        /* Group FF (r/m16): /0 INC, /1 DEC, /2 CALL near indirect, /3 CALL far indirect (reads offset:segment
         * from memory, wrapping at the segment end exactly like cpu_rd16 already does), /4 JMP near indirect,
         * /5 JMP far indirect, /6 and /7 (alias on the 8088) PUSH r/m16. A register operand for /3 or /5 is
         * excluded from the tests (undefined on real hardware, like 8D LEA's register form above) - m.seg/m.off
         * then sit at the harmless cpu_decode_modrm defaults, so this can't crash. PUSH r/m16 reuses
         * push_reg16() for a register operand so PUSH SP keeps its 8088 quirk (see push_reg16() above);
         * a memory operand never aliases SP (SP is never a base/index register in 16-bit addressing). */
        case 0xFF: {
            cpu_modrm_t m;
            cpu_decode_modrm(c, &m);
            switch (m.reg) {
            case 0: cpu_rm_write16(c, &m, cpu_inc16(c, cpu_rm_read16(c, &m))); break;
            case 1: cpu_rm_write16(c, &m, cpu_dec16(c, cpu_rm_read16(c, &m))); break;
            case 2: {
                uint16_t target = cpu_rm_read16(c, &m);
                cpu_push(c, c->ip);
                c->ip = target;
                break;
            }
            case 3: {
                if (m.is_reg)
                    cpu_invalid_286(c);   /* 286: CALL FAR needs a memory operand (#6) */
                uint16_t off = cpu_rd16(c, m.seg, m.off);
                uint16_t seg = cpu_rd16(c, m.seg, (uint16_t)(m.off + 2u));
                cpu_far_call(c, seg, off);
                break;
            }
            case 4:
                c->ip = cpu_rm_read16(c, &m);
                break;
            case 5: {
                if (m.is_reg)
                    cpu_invalid_286(c);   /* 286: JMP FAR needs a memory operand (#6) */
                uint16_t off = cpu_rd16(c, m.seg, m.off);
                uint16_t seg = cpu_rd16(c, m.seg, (uint16_t)(m.off + 2u));
                cpu_far_jump(c, seg, off);
                break;
            }
            default:   /* 6 and 7 (alias; 286: #6) */
                if (m.reg == 7u)
                    cpu_invalid_286(c);
                if (m.is_reg)
                    push_reg16(c, m.rm);
                else
                    cpu_push(c, cpu_rm_read16(c, &m));
                break;
            }
            break;
        }

        /* Group D0-D3 (shift/rotate r/m8/16 by 1 or by CL): the ModRM reg field selects the op (ROL ROR RCL RCR
         * SHL SHR SETMO SAR, see cpu_shift8/16); D0/D2 operate on r/m8, D1/D3 on r/m16; D0/D1 shift by the
         * literal 1, D2/D3 by CL (masked to 5 bits, shift_count_cl). */
        case 0xD0: shift_group(c, false, 1u); break;
        case 0xD1: shift_group(c, true, 1u); break;
        case 0xD2: shift_group(c, false, 0u); break;
        case 0xD3: shift_group(c, true, 0u); break;

        /* 60-6F: the 186 instructions (cpu_186.c) */
        case 0x60: case 0x61: case 0x62: case 0x63: case 0x64: case 0x65: case 0x66: case 0x67:
        case 0x68: case 0x69: case 0x6A: case 0x6B: case 0x6C: case 0x6D: case 0x6E: case 0x6F:
            cpu_exec186(c, opcode);
            break;
        /* Jcc rel8 (70-7F). Jump distance is signed, IP arithmetic wraps at 16 bit. */
        case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
        case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F: {
            int8_t rel = (int8_t)cpu_fetch8(c);
            if (cond_true(c, opcode))
                c->ip = (uint16_t)(c->ip + (uint16_t)(int16_t)rel);
            break;
        }

        /* LOOPNE/LOOPNZ, LOOPE/LOOPZ, LOOP, JCXZ: CX decrements (LOOP*) always happen before the rel8 is
         * evaluated; JCXZ does not touch CX. CX is always 16 bit on the 8088 (no address-size override). */
        case 0xE0: {
            int8_t rel = (int8_t)cpu_fetch8(c);
            c->r[REG_CX] = (uint16_t)(c->r[REG_CX] - 1u);
            if (c->r[REG_CX] != 0 && (c->flags & FLAG_ZF) == 0)
                c->ip = (uint16_t)(c->ip + (uint16_t)(int16_t)rel);
            break;
        }
        case 0xE1: {
            int8_t rel = (int8_t)cpu_fetch8(c);
            c->r[REG_CX] = (uint16_t)(c->r[REG_CX] - 1u);
            if (c->r[REG_CX] != 0 && (c->flags & FLAG_ZF) != 0)
                c->ip = (uint16_t)(c->ip + (uint16_t)(int16_t)rel);
            break;
        }
        case 0xE2: {
            int8_t rel = (int8_t)cpu_fetch8(c);
            c->r[REG_CX] = (uint16_t)(c->r[REG_CX] - 1u);
            if (c->r[REG_CX] != 0)
                c->ip = (uint16_t)(c->ip + (uint16_t)(int16_t)rel);
            break;
        }
        case 0xE3: {
            int8_t rel = (int8_t)cpu_fetch8(c);
            if (c->r[REG_CX] == 0)
                c->ip = (uint16_t)(c->ip + (uint16_t)(int16_t)rel);
            break;
        }

        /* JMP short rel8 / JMP near rel16 / CALL near rel16: signed displacement, 16-bit IP arithmetic. CALL
         * pushes the address of the following instruction (c->ip is already past the rel16 at this point). */
        case 0xEB: { int8_t rel = (int8_t)cpu_fetch8(c); c->ip = (uint16_t)(c->ip + (uint16_t)(int16_t)rel); break; }
        case 0xE9: { int16_t rel = (int16_t)cpu_fetch16(c); c->ip = (uint16_t)(c->ip + (uint16_t)rel); break; }
        case 0xE8: {
            int16_t rel = (int16_t)cpu_fetch16(c);
            cpu_push(c, c->ip);
            c->ip = (uint16_t)(c->ip + (uint16_t)rel);
            break;
        }

        /* JMP far ptr16:16 (EA) / CALL far ptr16:16 (9A): direct far target, offset fetched before segment. */
        case 0xEA: {
            uint16_t off = cpu_fetch16(c);
            uint16_t seg = cpu_fetch16(c);
            cpu_far_jump(c, seg, off);
            break;
        }
        case 0x9A: {
            uint16_t off = cpu_fetch16(c);
            uint16_t seg = cpu_fetch16(c);
            cpu_far_call(c, seg, off);
            break;
        }

        /* C0/C1 shift/rotate by imm8, C8 ENTER, C9 LEAVE (cpu_186.c) */
        case 0xC0: case 0xC1: case 0xC8: case 0xC9:
            cpu_exec186(c, opcode);
            break;
        /* RET [imm16] near (C2, C3) and far (CA, CB). The pop imm16 bytes are part of the encoding right after the
         * opcode, fetched before the actual pop(s). */
        case 0xC2: {
            uint16_t imm = cpu_fetch16(c);
            c->ip = cpu_pop(c);
            c->r[REG_SP] = (uint16_t)(c->r[REG_SP] + imm);
            break;
        }
        case 0xC3:
            c->ip = cpu_pop(c);
            break;
        case 0xCA: {
            uint16_t imm = cpu_fetch16(c);
            cpu_far_return(c, imm);
            break;
        }
        case 0xCB:
            cpu_far_return(c, 0u);
            break;

        /* INT3 (CC, fixed vector 3) / INT imm8 (CD) / INTO (CE, only if OF) / IRET (CF, restores flags via
         * cpu_set_flags so the fixed/reserved bits stay correct). cpu_interrupt() itself sets
         * tf_trap_suppressed: the TF single-step trap must not also fire right after an INT
         * instruction - or an automatic exception such as divide error - that already redirected control flow
         * itself. INTO only counts when it actually triggers (OF set); otherwise it is a plain no-op and a
         * pending TF-before-INTO trap still fires normally. */
        case 0xCC: cpu_soft_interrupt(c, CPU_EXC_BP); break;
        case 0xCD: { uint8_t vec = cpu_fetch8(c); cpu_soft_interrupt(c, vec); break; }
        case 0xCE: if (c->flags & FLAG_OF) cpu_soft_interrupt(c, CPU_EXC_OF); break;
        case 0xCF: cpu_iret(c); break;   /* FLAGS may set IF/TF: attn, see cpu_load_flags */

        /* Flag instructions: CMC/CLC/STC/CLI/STI/CLD/STD. STI defers the actual interrupt enable to after the
         * next instruction (int_inhibit); CLI/CLC/CLD/STC/STD/CMC take effect
         * immediately. Direct bit manipulation is safe here because none of CF/IF/DF lie outside
         * FLAGS_WRITABLE.
         * Known simplification: this always sets int_inhibit on STI, even when IF was
         * already 1 beforehand; real 8088 hardware (per Shirriff/MartyPC) only inhibits in that case because
         * nothing changed, so a traced "STI;STI" sequence delays acceptance by two instructions here instead of
         * one, and a single-step trap right after STI never fires (instead of firing normally when IF was
         * already set). Left as-is: harmless for correct software, the inhibit window is at most one extra
         * instruction. */
        case 0xF5: c->flags = (uint16_t)(c->flags ^ FLAG_CF); break;
        case 0xF8: c->flags &= (uint16_t)~FLAG_CF; break;
        case 0xF9: c->flags = (uint16_t)(c->flags | FLAG_CF); break;
        case 0xFA: cpu_check_iopl(c); c->flags &= (uint16_t)~FLAG_IF; break;
        case 0xFB:
            cpu_check_iopl(c);
            c->flags = (uint16_t)(c->flags | FLAG_IF);
            c->int_inhibit = 1;
            c->attn = true;
            break;
        case 0xFC: c->flags &= (uint16_t)~FLAG_DF; break;
        case 0xFD: c->flags = (uint16_t)(c->flags | FLAG_DF); break;

        /* HLT (F4): stops fetching until an interrupt arrives; c->ip is already past the opcode byte, so a
         * resuming interrupt returns here correctly. The actual wait-for-interrupt behaviour is in
         * cpu_run/cpu_step - this only raises the flag.
         * WAIT (9B): no coprocessor/bus-lock state in this emulation, so it is an explicit no-op. */
        case 0xF4: cpu_check_cpl0(c); c->halted = true; c->attn = true; break;
        case 0x9B:
            if ((c->msw & 0x000Au) == 0x000Au)
                cpu_fault(c, CPU_EXC_NM);   /* 286 WAIT with MSW.MP and TS set: #7 processor extension not available */
            break;

        default:
            /* Unknown/not-yet-implemented opcode: behave as a 1-byte NOP (later tasks add real decoding). */
            break;
        }

        k = cpu_cycles(c, opcode, c->mem_operand);
    insn_done:
        cycles += k;
        if (slow) {
            /* Queue the TF single-step trap for the very next interrupt check: only if TF was already set
             * before this instruction ran, this instruction did not itself set int_inhibit (MOV SS/POP SS/STI
             * defer everything for one instruction, TF trap included), and it was not an INT3/INT n/INTO or an
             * exception that already redirected control flow (tf_trap_suppressed, set by cpu_interrupt). */
            if (c->tf_before && c->int_inhibit == 0u && !c->tf_trap_suppressed)
                c->pending_tf_trap = true;
            c->attn = cpu_attn_needed(c);
        }
    }
    return cycles;
}

/* 286 run: cpu_run's loop inside a setjmp frame for cpu_fault. A fault longjmps back here from wherever the
 * instruction stood; the loop's own locals are gone then, so its cycles up to the faulting instruction come from
 * c->run_cycles (stored at the top of every loop step). The instruction is abandoned (IP back to its first prefix,
 * a REP ended - the iterations a batched REP had done are counted, see rep_batch_286), the exception delivered - like
 * an accepted interrupt, so no TF trap for it - and the loop resumes with the same budget, counting on from
 * c->run_resume (so run_cycles stays the count of the whole call for the I/O sync). Kept out
 * of cpu_run. */
static uint32_t cpu_run_286(cpu_t *c, uint32_t budget_cycles)
{
    jmp_buf jb;
    c->run_resume = 0u;
    c->rep_k = 0u;
    c->fault_jmp = &jb;
    if (setjmp(jb) != 0) {
        uint32_t done = c->run_cycles + CPU_CYCLES_INTERRUPT_ACK;
        if (c->rep_k != 0u) {
            /* a batched REP faulted: its iterations so far (the faulting one included if it had already taken CX
             * down - at most one iteration too many; before the fixup's own extra decrement) */
            done += (uint32_t)(uint16_t)(c->rep_cx0 - c->r[REG_CX]) * c->rep_k;
            c->rep_k = 0u;
        }
        cpu_286_fault_fixup(c);
        c->rep_active = false;
        c->ip = c->insn_ip;
        cpu_deliver_exception(c, c->fault_vector, c->fault_has_code, c->fault_code);
        c->attn = true;   /* conservative: the next step recomputes it */
        if (done >= budget_cycles) {
            c->fault_jmp = NULL;
            return done;
        }
        c->run_resume = done;
    }
    c->run_reenter = true;   /* straight into the loop, counting from run_resume */
    uint32_t n = cpu_run(c, budget_cycles);
    c->fault_jmp = NULL;
    return n;
}

/* One step with the full interrupt check: forcing attn makes cpu_run take its slow path for exactly one step
 * (every step costs >= 1 cycle, so a budget of 1 ends after it). Only the halted-idle case differs - cpu_run
 * would return 0 there, a step burns CPU_CYCLES_HALT_WAIT without changing any state. */
uint32_t cpu_step(cpu_t *c)
{
    c->attn = true;
    if (cpu_halted_idle(c))
        return CPU_CYCLES_HALT_WAIT;
    return cpu_run(c, 1u);
}
