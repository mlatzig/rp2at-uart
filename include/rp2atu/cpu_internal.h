/* cpu_internal.h - helpers shared by src/core/cpu*.c (and unit tests); not part of the public API */
#ifndef RP2ATU_CPU_INTERNAL_H
#define RP2ATU_CPU_INTERNAL_H

#include <string.h>

#include "rp2atu/cpu.h"
#include "rp2atu/hot.h"

/* CPU_HOT: see rp2atu/hot.h */

static inline uint32_t cpu_lin(uint16_t seg, uint16_t off) { return (((uint32_t)seg << 4) + off) & 0xFFFFFu; }
/* The core's own address computation (from the segment cache): base of segment register seg (SEG_ES..
 * SEG_DS) + offset, with the CPU's address mask (1 MB wrap, or none for a 286 with A20 enabled, see cpu_set_a20). */
static inline uint32_t cpu_linear(const cpu_t *c, int seg, uint16_t off)
{
    return (c->seg_base[seg] + off) & c->addr_mask;
}

/* Recomputes seg_rd_end / seg_wr_end of one / all segments - after every change of a segment's limit or
 * rights and of MSW.PE (cpu.c). Real mode checks only the limit (the 286 ignores the rights there, CS: overrides
 * write); protected mode also the rights. */
void cpu_seg_access_update(cpu_t *c, int seg);
void cpu_seg_access_update_all(cpu_t *c);
/* Exact check of an access of size bytes at seg:off that missed the fast path (cold). 286: raises the
 * fault if the access lies outside the segment or the rights forbid it - real mode #13 (no error code), protected
 * mode #SS(0) for SS, else #GP(0); returns if it is allowed (expand-down segments) or no 286 run is active. */
void cpu_seg_check(cpu_t *c, int seg, uint16_t off, unsigned size, bool write);
/* Code fetch beyond the CS limit (cpu_fetch8_bus): #GP(0) in protected mode, #13 in real mode. */
void cpu_fetch_limit_fault(cpu_t *c);

/* Segment register + cache set to plain real-mode values: base = value * 16, limit FFFF, standard rights.
 * cpu_set_sreg (reset, harnesses). */
static inline void cpu_seg_load_real(cpu_t *c, int seg, uint16_t value)
{
    c->sreg[seg] = value;
    c->seg_base[seg] = (uint32_t)value << 4;
    c->seg_limit[seg] = 0xFFFFu;
    c->seg_rights[seg] = (uint8_t)(seg == SEG_CS ? CPU_SEG_RIGHTS_CODE : CPU_SEG_RIGHTS_DATA);
    cpu_seg_access_update(c, seg);
}

/* A segment register load by an instruction in real mode: like the 286, only the base follows the value -
 * limit and rights stay what they were (FFFF and the standard rights after reset, anything LOADALL put there: the
 * "unreal mode" survives reloading the register). */
static inline void cpu_seg_load_real_base(cpu_t *c, int seg, uint16_t value)
{
    c->sreg[seg] = value;
    c->seg_base[seg] = (uint32_t)value << 4;
}

/* Prefix classes in cpu_t.prefix_class[byte] (tables in cpu.c, one per model): 0 = not a prefix;
 * CPU_PFX_SEG_ES..CPU_PFX_SEG_DS = segment override (SEG_xx + 1); CPU_PFX_LOCK; CPU_PFX_REP = a repeat prefix,
 * the byte itself goes to rep_prefix (F2/F3). */
enum { CPU_PFX_NONE = 0, CPU_PFX_SEG_ES = 1, CPU_PFX_SEG_DS = 4, CPU_PFX_LOCK = 5, CPU_PFX_REP = 6 };

/* called before every guest memory write of the core (n <= 2 bytes at lin, the masked linear address): one bit
 * test of the descriptor cache's write watch; only a write into a 16-KB page that holds a cached descriptor goes on to
 * cpu_dc_write_hit. A word starting one byte before a descriptor is caught too: an entry also marks the page of its
 * addr - 1. */
void cpu_dc_write_hit(cpu_t *c, uint32_t lin, uint32_t n);
static inline void cpu_dc_note_write(cpu_t *c, uint32_t lin)
{
    uint32_t p = (lin >> CPU_DC_PAGE_SHIFT) & (CPU_DC_MAP_WORDS * 32u - 1u);
    if (__builtin_expect(((c->dc.map[p >> 5] >> (p & 31u)) & 1u) != 0u, 0))   /* rare: keep it off the write path */
        cpu_dc_write_hit(c, lin, 2u);
}

/* one guest memory access of the given kind at lin (already masked) to cpu_t.mem_stats - only in cores
 * built with RP2AT_STRING_STATS; otherwise nothing (the board's standard build keeps its code). */
#if defined(RP2AT_STRING_STATS)
static inline void cpu_mem_count(cpu_t *c, unsigned kind, uint32_t lin)
{
    unsigned r = lin < 0xA0000u ? CPU_MEM_LOW : lin < 0x100000u ? CPU_MEM_VIDEO_ROM : CPU_MEM_EXT;
    c->mem_stats.n[kind][r]++;
}
#else
#define cpu_mem_count(c, kind, lin) ((void)0)
#endif

uint8_t cpu_rd8(cpu_t *c, int seg, uint16_t off);
uint16_t cpu_rd16(cpu_t *c, int seg, uint16_t off);           /* wraps at offset FFFF within the segment (286: #13) */
void cpu_wr8(cpu_t *c, int seg, uint16_t off, uint8_t v);
void cpu_wr16(cpu_t *c, int seg, uint16_t off, uint16_t v);

/* Instruction fetch (persistent window). cpu_fetch_begin (start of each instruction)
 * points c->fp at CS:IP inside the code window kept in cpu_t (win_*), asking the bus for a new one
 * (cpu_window_refill) only when CS:IP lies outside it or bus.window_gen changed; c->fp_end limits it to the
 * window end and to the CS limit (FFFF in real mode: the IP wrap FFFF -> 0000, the bytes after that are at CS:0000,
 * not physically next).
 * cpu_fetch8/16 then take CS:IP from fp while fp != fp_end, else via read8 (cpu_fetch8_bus, 16-bit IP wrap); IP
 * advances either way. Without a window (no fetch_window, or NULL / avail 0 from it) fp = fp_end = NULL and every
 * byte goes through read8. */
uint8_t cpu_fetch8_bus(cpu_t *c);                            /* CS:IP via read8, IP++ */
bool cpu_window_refill(cpu_t *c, uint32_t lin);              /* new window at lin; false = none (win_len 0) */

CPU_HOT static inline void cpu_fetch_begin(cpu_t *c)
{
    uint32_t ip = c->ip;
    uint32_t lin = cpu_linear(c, SEG_CS, (uint16_t)ip);
    uint32_t off = lin - c->win_lin;
    if (off >= c->win_len || (c->bus.window_gen != NULL && *c->bus.window_gen != c->win_gen)) {
        /* no fetch_window at all: skip the out-of-line call (win_len stays 0) */
        if (c->bus.fetch_window == NULL || !cpu_window_refill(c, lin)) {
            c->fp = NULL;
            c->fp_end = NULL;
            return;
        }
        off = 0u;
    }
    uint32_t n = c->win_len - off;
    /* up to the CS limit (FFFF: the IP wrap); IP beyond it: no window bytes, the bus path raises the fault */
    uint32_t to_end = c->cs_fetch_end - ip;
    if (to_end > 0x10000u)
        to_end = 0u;
    if (n > to_end)
        n = to_end;
    const uint8_t *p = c->win_ptr + off;
    c->fp = p;
    c->fp_end = p + n;
}

CPU_HOT static inline uint8_t cpu_fetch8(cpu_t *c)                 /* CS:IP, IP++ */
{
    const uint8_t *p = c->fp;
    if (p != c->fp_end) {
        c->fp = p + 1;
        c->ip = (uint16_t)(c->ip + 1u);
        return *p;
    }
    return cpu_fetch8_bus(c);
}

CPU_HOT static inline uint16_t cpu_fetch16(cpu_t *c)
{
    const uint8_t *p = c->fp;
    if (p != c->fp_end && p + 1 != c->fp_end) {
        c->fp = p + 2;
        c->ip = (uint16_t)(c->ip + 2u);
        return (uint16_t)(p[0] | (uint16_t)((uint16_t)p[1] << 8));
    }
    uint16_t lo = cpu_fetch8(c);
    uint16_t hi = cpu_fetch8(c);
    return (uint16_t)(lo | (uint16_t)(hi << 8));
}

void cpu_push(cpu_t *c, uint16_t v);
uint16_t cpu_pop(cpu_t *c);
void cpu_interrupt(cpu_t *c, uint8_t vector);                /* push flags, CS, IP; clear IF, TF; jump via IVT */
/* INT n, INT3, INTO: cpu_interrupt, but in protected mode a software interrupt - the gate's DPL is checked and a
 * fault while entering it is a fault of the INT instruction. */
void cpu_soft_interrupt(cpu_t *c, uint8_t vector);
void cpu_set_flags(cpu_t *c, uint16_t v);                    /* FLAGS_WRITABLE bits from v, fixed bits kept */

/* 80286 protection enabled (MSW.PE). */
static inline bool cpu_286_pm(const cpu_t *c)
{
    return (c->msw & CPU_MSW_PE) != 0u;
}

/* Protected-mode segment register load (cpu_286_pm.c): selector and descriptor checks, faults with the
 * selector as error code (#GP/#NP/#SS), accessed bit, segment cache. CS with the rules of a direct far JMP/CALL to the
 * same privilege level (gates: cpu_286_far_jump_pm). */
void cpu_286_load_sreg_pm(cpu_t *c, int seg, uint16_t sel);
/* Protected-mode far transfers: code segments directly, call gates (CALL to an inner level with
 * the stack from the TSS), RETF/IRET to the same or an outer level; task gates / TSS. Every check before SP
 * or CS:IP change, so a fault leaves the state as it was (like the 286). */
void cpu_286_far_jump_pm(cpu_t *c, uint16_t sel, uint16_t off);
/* Protected-mode interrupts and exceptions through the IDT: cpu_286_soft_int_pm for INT n/INT3/INTO
 * (gate DPL >= CPL, faults are the instruction's), cpu_286_exception_pm for exceptions (error code pushed on the
 * handler's stack if has_code), cpu_286_external_int_pm for NMI, INTR and the TF trap. A fault while delivering: #8
 * if both are contributory (#DE, #TS, #NP, #SS, #GP), else the second exception is delivered; a fault while
 * delivering #8 is a shutdown (cpu_t.shutdown). */
void cpu_286_soft_int_pm(cpu_t *c, uint8_t vector);
void cpu_286_exception_pm(cpu_t *c, uint8_t vector, bool has_code, uint16_t code);
void cpu_286_external_int_pm(cpu_t *c, uint8_t vector);
void cpu_286_far_call_pm(cpu_t *c, uint16_t sel, uint16_t off);
void cpu_286_far_return_pm(cpu_t *c, uint16_t pop, bool iret);
void cpu_286_pop_sreg_pm(cpu_t *c, int seg);

/* Segment register load by an instruction (MOV/POP sreg, LES/LDS, far transfers, interrupt vector) -
 * the one place for the protected-mode checks. Real mode: the base follows the value (cpu_seg_load_real_base);
 * protected mode: cpu_286_load_sreg_pm, may fault. Loads from outside the core go through cpu_set_sreg
 * (cpu.h, always real-mode semantics). */
static inline void cpu_load_sreg(cpu_t *c, int seg, uint16_t value)
{
    if (cpu_286_pm(c))
        cpu_286_load_sreg_pm(c, seg, value);
    else
        cpu_seg_load_real_base(c, seg, value);
}

/* POP ES/SS/DS: protected mode reads the word, loads it and only then moves SP (a faulting POP leaves SP
 * alone); real mode as before - indistinguishable there, the load cannot fault. */
static inline void cpu_pop_sreg(cpu_t *c, int seg)
{
    if (cpu_286_pm(c))
        cpu_286_pop_sreg_pm(c, seg);
    else
        cpu_seg_load_real_base(c, seg, cpu_pop(c));
}

/* 80286 faults. cpu_fault abandons the current instruction: it records the vector and longjmps to the fault
 * handler of the running cpu_run (cpu_t.fault_jmp), which sets IP back to the instruction's first byte (insn_ip,
 * prefixes included), ends a REP and delivers the exception through cpu_interrupt. Whatever the instruction changed
 * before the call (registers, memory) stays - callers order their work like the 286 microcode where that is visible
 * (string instructions: pointer and CX updates before the access, see cpu_string.c). Returns only when no 286 run is
 * active (fault_jmp NULL: outside cpu_run, or while cpu_interrupt pushes an exception frame) - the caller then
 * carries on with the 8088 behaviour (e.g. the word wrap at offset FFFF); the 286 would shut down there (double
 * fault), which is not modelled. */
void cpu_fault(cpu_t *c, uint8_t vector);
/* the same with an error code, pushed after the return address when the fault is delivered (protected-mode
 * #8/#10-#13; the 286 never pushes one in real mode). */
void cpu_fault_code(cpu_t *c, uint8_t vector, uint16_t code);
/* Delivery of an exception (used by the fault handler of cpu_run): cpu_interrupt, then the error code if has_code.
 * Separate so it can be tested without a fault. */
void cpu_deliver_exception(cpu_t *c, uint8_t vector, bool has_code, uint16_t code);
/* Divide error (DIV/IDIV/AAM): cpu_fault(c, 0) - and cpu_interrupt(c, 0) if that returns (outside cpu_run, no fault
 * handler armed), so the exception is never dropped. The caller must not change anything afterwards. */
void cpu_divide_error(cpu_t *c);
/* #6 invalid opcode (cpu_fault(c, 6)); returns only outside cpu_run (no fault handler armed) - the caller then goes on
 * as an 8088 would with those bytes. */
static inline void cpu_invalid_286(cpu_t *c)
{
    cpu_fault(c, CPU_EXC_UD);
}

/* 80286 protected mode, POPF/IRET: NT always writable, IOPL only at CPL 0, IF only at CPL <= IOPL
 * (silently kept otherwise - no fault). */
void cpu_286_load_flags_pm(cpu_t *c, uint16_t v);

/* Current I/O privilege level (0 outside the 286's protected mode: the bits stay 0 there). */
static inline unsigned cpu_iopl(const cpu_t *c)
{
    return (c->flags >> 12) & 3u;
}

/* Protected-mode privilege checks, #GP(0) on failure; real mode: nothing.
 * cpu_check_iopl: CLI, STI, IN, OUT, INS, OUTS, LOCK need CPL <= IOPL. cpu_check_cpl0: LGDT, LIDT, LMSW, CLTS, HLT,
 * LOADALL (LLDT/LTR check themselves). */
static inline void cpu_check_iopl(cpu_t *c)
{
    if (cpu_286_pm(c) && c->cpl > cpu_iopl(c))
        cpu_fault_code(c, CPU_EXC_GP, 0u);
}

static inline void cpu_check_cpl0(cpu_t *c)
{
    if (cpu_286_pm(c) && c->cpl != 0u)
        cpu_fault_code(c, CPU_EXC_GP, 0u);
}

/* Full FLAGS load that may change IF/TF (POPF, IRET): cpu_set_flags (protected mode: cpu_286_load_flags_pm) plus the
 * attn update - TF set (trap after the next instruction) or IF set while INTR is asserted needs the
 * between-instruction check. The ALU/BCD/MUL/DIV paths keep using plain cpu_set_flags: they always pass IF/TF
 * through unchanged (and IOPL/NT, bits it keeps). */
static inline void cpu_load_flags(cpu_t *c, uint16_t v)
{
    if (cpu_286_pm(c))
        cpu_286_load_flags_pm(c, v);
    else
        cpu_set_flags(c, v);
    if ((c->flags & FLAG_TF) != 0u || (c->intr && (c->flags & FLAG_IF) != 0u))
        c->attn = true;
}

/* Far control transfers: every JMP/CALL FAR, RETF and IRET goes through these, so a protected mode can add
 * gates, privilege changes and task switches in one place. Real mode: plain CS:IP loads; the order of the stack
 * accesses is that of the plain opcode handlers (it decides the 286 fault state). */
static inline void cpu_far_jump(cpu_t *c, uint16_t sel, uint16_t off)
{
    if (cpu_286_pm(c)) {
        cpu_286_far_jump_pm(c, sel, off);
        return;
    }
    c->ip = off;
    cpu_load_sreg(c, SEG_CS, sel);
}

static inline void cpu_far_call(cpu_t *c, uint16_t sel, uint16_t off)
{
    if (cpu_286_pm(c)) {
        cpu_286_far_call_pm(c, sel, off);
        return;
    }
    cpu_push(c, c->sreg[SEG_CS]);
    cpu_push(c, c->ip);
    cpu_far_jump(c, sel, off);
}

/* RETF [imm16]: IP, CS from the stack, then SP += pop (the immediate). */
static inline void cpu_far_return(cpu_t *c, uint16_t pop)
{
    if (cpu_286_pm(c)) {
        cpu_286_far_return_pm(c, pop, false);
        return;
    }
    uint16_t ip = cpu_pop(c);
    uint16_t cs = cpu_pop(c);
    cpu_far_jump(c, cs, ip);
    c->r[REG_SP] = (uint16_t)(c->r[REG_SP] + pop);
}

/* IRET: IP, CS, FLAGS from the stack; the flags may set IF/TF (cpu_load_flags). */
static inline void cpu_iret(cpu_t *c)
{
    if (cpu_286_pm(c)) {
        cpu_286_far_return_pm(c, 0u, true);
        return;
    }
    uint16_t ip = cpu_pop(c);
    uint16_t cs = cpu_pop(c);
    uint16_t fl = cpu_pop(c);
    cpu_far_jump(c, cs, ip);
    cpu_load_flags(c, fl);
}

/* ModRM / effective address (cpu_ea.c). cpu_decode_modrm fetches the ModRM byte and any displacement and
 * resolves the effective segment (default for the addressing mode, or the active override) and offset; for a
 * register operand (mod == 3) seg/off are left at harmless defaults (SEG_DS / 0). Every handler that goes
 * through cpu_rm_read8/16 or cpu_rm_write8/16 checks is_reg first and never looks at seg/off then - except
 * LES/LDS (cpu_exec.c, opcodes C4/C5), which read seg:off unconditionally, even for mod == 3: that register
 * form is undefined on real hardware and excluded from the SingleStepTests corpus, so reading the harmless
 * default there is harmless too, just not meaningful. */
typedef struct {
    uint8_t mod, reg, rm;
    bool is_reg;          /* mod == 3 */
    int seg;              /* effective segment (default or override) */
    uint16_t off;         /* effective offset (16-bit, wraps) */
} cpu_modrm_t;

/* Effective segment for an operand that has a default: the active override (set by a 26/2E/36/3E prefix
 * this instruction) if any, else dflt. Shared by cpu_decode_modrm (cpu_ea.c), the moffs/XLAT opcodes
 * (A0-A3, D7 in cpu_exec.c) and the string instructions' source operand (cpu_string.c; their ES:DI
 * destination is never overridable, so it always passes SEG_ES literally instead of going through here). */
int cpu_eff_seg(const cpu_t *c, int dflt);

void cpu_decode_modrm(cpu_t *c, cpu_modrm_t *m);        /* fetches ModRM + displacement, computes seg:off */
/* byte = the ModRM byte already fetched, mod != 3; sets mod/reg/rm, fetches the displacement, sets mem_operand,
 * seg/off (the memory half of cpu_decode_modrm for the register fast paths in alu_rm, D0-D3, C0/C1). */
void cpu_decode_modrm_mem(cpu_t *c, cpu_modrm_t *m, uint8_t byte);
uint8_t cpu_rm_read8(cpu_t *c, const cpu_modrm_t *m);
uint16_t cpu_rm_read16(cpu_t *c, const cpu_modrm_t *m);
void cpu_rm_write8(cpu_t *c, const cpu_modrm_t *m, uint8_t v);
void cpu_rm_write16(cpu_t *c, const cpu_modrm_t *m, uint16_t v);
uint8_t cpu_reg8(const cpu_t *c, int idx);              /* AL CL DL BL AH CH DH BH */
void cpu_set_reg8(cpu_t *c, int idx, uint8_t v);

/* ALU core (cpu_alu.c): flags are written straight into cpu_t (eager, branch-free). PF comes
 * from the low byte of the result only; AF is the carry/borrow out of bit 3; CF/OF are cleared and AF is left at a
 * fixed value (0) for the logic ops (OR/AND/XOR), where the 8088 leaves CF/OF defined as 0 but AF undefined -
 * the SST runner masks AF there via flags_mask. ModRM reg field order (0..7) matches cpu_alu_op_t, so group
 * opcodes can cast m.reg directly. */
typedef enum { ALU_ADD, ALU_OR, ALU_ADC, ALU_SBB, ALU_AND, ALU_SUB, ALU_XOR, ALU_CMP } cpu_alu_op_t;
uint8_t cpu_alu8(cpu_t *c, cpu_alu_op_t op, uint8_t a, uint8_t b);     /* sets flags; CMP returns a unchanged */
uint16_t cpu_alu16(cpu_t *c, cpu_alu_op_t op, uint16_t a, uint16_t b);
uint8_t cpu_inc8(cpu_t *c, uint8_t v);      /* CF unchanged */
uint16_t cpu_inc16(cpu_t *c, uint16_t v);
uint8_t cpu_dec8(cpu_t *c, uint8_t v);      /* CF unchanged */
uint16_t cpu_dec16(cpu_t *c, uint16_t v);
uint8_t cpu_neg8(cpu_t *c, uint8_t v);      /* CF = (operand != 0) */
uint16_t cpu_neg16(cpu_t *c, uint16_t v);
bool cpu_parity8(uint8_t v);                /* true = even number of set bits (PF set); shared by shifts/BCD too */

/* Shift/rotate group (cpu_alu.c, opcodes D0-D3 in cpu_exec.c): op is the ModRM reg field directly - 0 ROL,
 * 1 ROR, 2 RCL, 3 RCR, 4 SHL, 5 SHR, 6 SETMO/SETMOC (undocumented: forces the result to all-ones), 7 SAR.
 * reg 6 is SHL on the 286 - the callers map it (cpu_exec.c shift_op(), cpu_186.c) before calling.
 * count is CL masked to 5 bits (D2/D3, the callers mask it) or the literal 1 (D0/D1); the function itself handles
 * any count 0..255.
 * count == 0 leaves the operand and every flag unchanged. ROL/ROR/RCL/RCR touch only CF/OF, leaving
 * PF/ZF/SF/AF exactly as they were; SHL/SHR/SAR additionally set PF/ZF/SF from the final result (AF is left
 * undefined, masked by the SST runner); SETMO's flags are entirely undefined on real hardware (masked). */
uint8_t cpu_shift8(cpu_t *c, int op, uint8_t v, uint8_t count);
uint16_t cpu_shift16(cpu_t *c, int op, uint16_t v, uint8_t count);

/* MUL/IMUL/DIV/IDIV (cpu_muldiv.c, opcodes F6/F7 reg 4..7 in cpu_exec.c): operate on AL/AX (8-bit r/m) or
 * AX/DX:AX (16-bit r/m). DIV/IDIV raise the divide error themselves (cpu_divide_error: a fault, IP of the DIV/IDIV
 * pushed) on a zero divisor or a quotient that does not fit; no register is written then. IDIV is a plain signed
 * division (cpu_286_idiv8/16) that accepts the quotients -128 and -32768. A REP prefix has no effect. MUL/IMUL
 * leave SF/ZF/AF/PF undefined, DIV/IDIV every flag (masked by the SST runner, also in the pushed copy). */
void cpu_mul8(cpu_t *c, uint8_t v);     /* AX = AL * v (unsigned); CF = OF = (AH != 0) */
void cpu_imul8(cpu_t *c, uint8_t v);    /* AX = AL * v (signed); CF = OF = (AX is not the sign-extension of AL) */
void cpu_div8(cpu_t *c, uint8_t v);     /* AL = AX / v, AH = AX % v (unsigned) */
void cpu_idiv8(cpu_t *c, uint8_t v);    /* AL = AX / v, AH = AX % v (signed, truncated) */
void cpu_mul16(cpu_t *c, uint16_t v);   /* DX:AX = AX * v (unsigned); CF = OF = (DX != 0) */
void cpu_imul16(cpu_t *c, uint16_t v);  /* DX:AX = AX * v (signed); CF = OF = (DX:AX is not the sign-extension of AX) */
void cpu_div16(cpu_t *c, uint16_t v);   /* AX = DX:AX / v, DX = DX:AX % v (unsigned) */
void cpu_idiv16(cpu_t *c, uint16_t v);  /* AX = DX:AX / v, DX = DX:AX % v (signed, truncated) */
void cpu_286_idiv8(cpu_t *c, uint8_t v);   /* 286 IDIV: quotient -128/-32768 allowed, divide error = fault */
void cpu_286_idiv16(cpu_t *c, uint16_t v);

/* BCD/ASCII adjust (cpu_bcd.c, opcodes 27/2F/37/3F/D4/D5/D6 in cpu_exec.c). DAA/DAS/AAA/AAS work on AL (and,
 * for AAA/AAS, AH); AAM/AAD take their base as an explicit imm8 operand (D4/D5 fetch it, it is not hardwired
 * to 10 as the mnemonic suggests). AAM divides AL by base, so base == 0 raises a divide error exactly like DIV;
 * AAD only multiplies/adds, so base == 0 there
 * is not an error. DAA/DAS/AAM/AAD set SF/ZF/PF from the final AL, OF/AF/CF (AAM/AAD) resp. OF (DAA/DAS) are
 * undefined and masked by the SST runner; AAA/AAS only ever touch AF/CF, leaving SF/ZF/PF/OF undefined
 * (also masked) and hence untouched here. SALC (D6, undocumented) sets AL = CF ? 0xFF : 0x00 and leaves every
 * flag untouched. */
void cpu_daa(cpu_t *c);
void cpu_das(cpu_t *c);
void cpu_aaa(cpu_t *c);
void cpu_aas(cpu_t *c);
void cpu_aam(cpu_t *c, uint8_t base);   /* divide error on base == 0 */
void cpu_aad(cpu_t *c, uint8_t base);
void cpu_salc(cpu_t *c);

/* String instructions (cpu_string.c, opcodes A4-A7/AA-AF in cpu_exec.c). Each function runs up to max_iter
 * (>= 1) iterations and returns how many it ran (>= 1; the cycles are that many times the opcode's per-iteration
 * cost). cpu_run passes as many as fit into the remaining budget (1 in its attn path, hence always 1
 * from cpu_step - one iteration per cpu_step, see cpu.h: cpu_step/cpu_in_rep); after every iteration
 * the loop stops early when c->attn is set, so an event raised by a bus callback during the iteration (INTR,
 * NMI) is checked before the next one exactly as between two cpu_step calls. The destination is
 * always ES:DI (never overridable); the source is DS:SI or the active segment override (cpu_eff_seg). DF
 * selects the per-iteration direction: +size when clear, -size when set (size is 1 for the 8-bit forms, 2
 * for the 16-bit forms); SI/DI wrap at 16 bit through plain uint16_t arithmetic.
 * c->rep_prefix (0, 0xF2 or 0xF3, decoded by cpu_step's prefix loop) drives the repeat: for MOVS/LODS/STOS either
 * prefix value repeats unconditionally while CX != 0 after the decrement. For CMPS/SCAS, 0xF3 is REPE (continue
 * while CX != 0 and the compare's ZF == 1) and 0xF2 is REPNE (continue while CX != 0 and ZF == 0). If a REP-prefixed instruction starts with CX == 0,
 * nothing happens at all - no memory access, no flag change, done in this one call (counts as 1 iteration).
 * When the call returns with iterations remaining, c->ip is left at c->insn_ip (the first prefix byte) and
 * c->rep_active is set, so the next instruction dispatch re-decodes the same prefixes/opcode and continues
 * (see cpu_in_rep()). Without a REP
 * prefix, each function always runs exactly once, regardless of CX.
 * Deliberately NOT modelled: the real 8088's documented bug where an interrupt accepted mid-REP backs IP up
 * by only 2 bytes (the REP + opcode pair), so resuming after IRET drops every segment-override prefix
 * before them (REP ES: MOVSB -> ES: MOVSB after the first interrupt, then plain REP MOVSB after a second
 * one). This core deliberately resumes with every prefix intact (c->insn_ip
 * points at the *first* prefix byte, segment override included) - better behaviour for correct DOS software
 * than reproducing the hardware bug, at the cost of not bit-matching real silicon in this one corner case. */
/* REP mechanics shared by cpu_string.c and INS/OUTS (cpu_186.c); see the contract above.
 * cpu_str_step_off: off + size when DF is clear, off - size when set (size 1 = byte, 2 = word forms).
 * cpu_str_dec_cx: CX after this iteration's decrement (only called while a REP variant is active).
 * cpu_str_rep_continue: if another iteration is due, rewind IP to the first prefix byte and mark rep_active so
 * the next instruction dispatch continues it; otherwise the instruction is finished (IP stays after the opcode).
 * (INS/OUTS still run one iteration per dispatch - port I/O, not worth batching.)
 * cpu_str_rep_done_at_entry: true (and rep_active cleared) when a REP-prefixed instruction starts with CX == 0 -
 * nothing happens at all then (no memory/I/O access, no register/flag change). */
static inline uint16_t cpu_str_step_off(const cpu_t *c, uint16_t off, uint16_t size)
{
    return (c->flags & FLAG_DF) ? (uint16_t)(off - size) : (uint16_t)(off + size);
}
static inline uint16_t cpu_str_dec_cx(cpu_t *c)
{
    c->r[REG_CX] = (uint16_t)(c->r[REG_CX] - 1u);
    return c->r[REG_CX];
}
static inline void cpu_str_rep_continue(cpu_t *c, bool more)
{
    if (more) {
        c->rep_active = true;
        c->ip = c->insn_ip;
    } else {
        c->rep_active = false;
    }
}
static inline bool cpu_str_rep_done_at_entry(cpu_t *c)
{
    if (c->rep_prefix != 0u && c->r[REG_CX] == 0u) {
        c->rep_active = false;
        return true;
    }
    return false;
}

/* Iterations of a REP string op allowed in one dispatch: as many as cpu_run would
 * start stepwise within `limit` cycles (limit > 0) - each starts while consumed < limit, so ceil(limit / k), at
 * least 1. limit is 1 from cpu_step; on cpu_run's attn path attn stays set, so the loops stop after one
 * iteration regardless of limit (cpu_run passes the remaining budget there, not 1 - see cpu_exec.c's cpu_run).
 * remaining = iterations the instruction still has at most (CX of the string op).
 * The usual case - all of them fit into the budget - is decided with one multiply (remaining <= 65536, k < 300:
 * no overflow) and returns UINT32_MAX ("no limit"; the loop ends on its own count); only a batch the budget cuts
 * short pays for the division (Cortex-M0+: __aeabi_uidiv, on the RP2040 the SDK's SIO-divider wrapper). */
static inline uint32_t cpu_batch_max_iter(uint32_t limit, uint32_t k, uint32_t remaining)
{
    if (remaining * k < limit)
        return UINT32_MAX;
    return (limit <= k) ? 1u : (limit - 1u) / k + 1u;
}

uint32_t cpu_movs8(cpu_t *c, uint32_t max_iter);
uint32_t cpu_movs16(cpu_t *c, uint32_t max_iter);
uint32_t cpu_cmps8(cpu_t *c, uint32_t max_iter);
uint32_t cpu_cmps16(cpu_t *c, uint32_t max_iter);
uint32_t cpu_stos8(cpu_t *c, uint32_t max_iter);
uint32_t cpu_stos16(cpu_t *c, uint32_t max_iter);
uint32_t cpu_lods8(cpu_t *c, uint32_t max_iter);
uint32_t cpu_lods16(cpu_t *c, uint32_t max_iter);
uint32_t cpu_scas8(cpu_t *c, uint32_t max_iter);
uint32_t cpu_scas16(cpu_t *c, uint32_t max_iter);

/* The 80186 instructions of the 286 (cpu_186.c), dispatched from cpu_exec.c. opcode is the already fetched opcode
 * byte, c->ip points past it. 60 PUSHA, 61 POPA, 62 BOUND (#5 when out of range, #6 for a register operand),
 * 68/6A PUSH imm16/imm8, 69/6B IMUL r16,r/m16,imm, 6C-6F INS/OUTS (one iteration per cpu_step, REP mechanics as in
 * cpu_string.c), C0/C1 shift/rotate by imm8 (count mod 32), C8 ENTER (level mod 32), C9 LEAVE; 63-67 are invalid (#6;
 * 63 is ARPL in protected mode, cpu_286_pm.c); PUSHA faults before writing anything. */
void cpu_exec186(cpu_t *c, uint8_t opcode);

/* 80286 only (cpu_286.c). cpu_286_exec0f: the 0F system instructions reachable in real mode (c->ip past the 0F byte):
 * 0F01 /0 SGDT, /1 SIDT, /2 LGDT, /3 LIDT, /4 SMSW, /6 LMSW, 0F05 LOADALL, 0F06 CLTS; the 0F00 group, LAR
 * and LSL only in protected mode (cpu_286_pm.c), else #6; undefined second bytes #6 - see the file.
 * cpu_286_check_length: called by the prefix loop when an instruction has collected its 5th prefix (only then can it
 * exceed the 286's 10-byte limit): decodes the length of the whole instruction at insn_ip and raises #13 if it is
 * longer than 10 bytes; then resynchronises the code window (the decode reads through read8). */
void cpu_286_exec0f(cpu_t *c);

/* 80286 protected mode (cpu_286_pm.c); cpu_286_pm and the segment load / far transfer entries are further up,
 * next to cpu_load_sreg. */
/* A descriptor as read from the GDT/LDT (8 bytes; 286 layout: limit 0-1, base 2-4, access rights 5, reserved 6-7;
 * gates: offset 0-1, selector 2-3, word count 4, access rights 5) and the linear address it came from. */
typedef struct {
    uint8_t b[8];
    uint32_t addr;
} cpu_desc_t;

#define CPU_DESC_P 0x80u      /* access rights: present */
#define CPU_DESC_S 0x10u      /* access rights: code/data segment (else system descriptor or gate) */
#define CPU_DESC_CODE 0x08u   /* segment: executable */
#define CPU_DESC_CONF 0x04u   /* code: conforming (data: expand-down) */
#define CPU_DESC_RW 0x02u     /* code: readable, data: writable */
#define CPU_DESC_A 0x01u      /* segment: accessed */
/* system descriptor types (access rights bits 3..0 with S = 0) */
enum { CPU_SYS_TSS = 1, CPU_SYS_LDT = 2, CPU_SYS_TSS_BUSY = 3, CPU_SYS_CALL_GATE = 4, CPU_SYS_TASK_GATE = 5,
       CPU_SYS_INT_GATE = 6, CPU_SYS_TRAP_GATE = 7 };

static inline uint8_t cpu_desc_rights(const cpu_desc_t *d) { return d->b[5]; }
static inline uint8_t cpu_desc_dpl(const cpu_desc_t *d) { return (uint8_t)((d->b[5] >> 5) & 3u); }
static inline uint16_t cpu_desc_limit(const cpu_desc_t *d) { return (uint16_t)(d->b[0] | (d->b[1] << 8)); }
static inline uint32_t cpu_desc_base(const cpu_desc_t *d)
{
    return (uint32_t)d->b[2] | ((uint32_t)d->b[3] << 8) | ((uint32_t)d->b[4] << 16);
}

/* Reads the descriptor selector sel points to (GDT for TI = 0, LDT for TI = 1); false if it lies outside the table or
 * TI = 1 without a valid LDT - the caller raises the fault that fits (#GP(sel), #TS(sel), ...). The null selector is
 * the caller's business too. */
bool cpu_286_fetch_desc(cpu_t *c, uint16_t sel, cpu_desc_t *d);
/* Sets the accessed bit of a segment descriptor in memory (and in d) - done when a segment register is loaded. */
void cpu_286_mark_accessed(cpu_t *c, cpu_desc_t *d);
/* Protected-mode instructions, valid only with protection enabled (real mode: #6 as before): 0F00 group (SLDT, STR,
 * LLDT, LTR, VERR, VERW; c->ip past 0F 00), 0F02 LAR, 0F03 LSL (c->ip past the second byte), 63 ARPL (past 63). */
void cpu_286_group_0f00(cpu_t *c);
void cpu_286_lar_lsl(cpu_t *c, bool lsl);
void cpu_286_arpl(cpu_t *c);
void cpu_286_check_length(cpu_t *c);
/* cpu_286_esc: ESC D8-DF (ModRM already decoded): #7 when MSW.EM or MSW.TS is set, else - no 80287 present - a word
 * read of a memory operand (so offset FFFF raises #13, SST 286 corpus) and nothing else. cpu_286_fault_fixup: called
 * by the fault handler before delivering a fault, adds what the 286 microcode has done by then and the core has not
 * (a REP MOVSW/STOSW/INSW faulting on its write has already decremented CX for the next iteration). */
void cpu_286_esc(cpu_t *c, const cpu_modrm_t *m);
void cpu_286_fault_fixup(cpu_t *c);
#define CPU_286_LENGTH_CHECK_PREFIXES 5u   /* longest instruction without prefixes: 6 bytes, limit 10 */

/* Approximate 80286 clock cycles per opcode byte (cpu_cycles.c): register form, or the memory-operand form when
 * mem_operand (c->mem_operand, set by cpu_decode_modrm). One representative value for opcode groups selected by
 * ModRM.reg. cpu_cycles_init copies the table into cpu_t.cycles (cpu_init); cpu_cycles is what the run loop uses. */
uint32_t cpu_cycles_lookup(uint8_t opcode, bool mem_operand);
void cpu_cycles_init(cpu_t *c);
static inline uint32_t cpu_cycles(const cpu_t *c, uint8_t opcode, bool mem_operand)
{
    return c->cycles[mem_operand ? 1 : 0][opcode];
}
#define CPU_CYCLES_HALT_WAIT 4u        /* cpu_step called while halted with nothing to accept: no bus activity */
/* NMI/INTR/TF-trap acceptance: push flags/CS/IP + vector fetch (same ballpark as INT n). */
#define CPU_CYCLES_INTERRUPT_ACK 51u

#endif
