/* cpu_bcd.c - BCD/ASCII adjust (opcodes 27/2F/37/3F/D4/D5/D6 in cpu_exec.c). See cpu_internal.h for the
 * per-opcode flag contract. Register index 4 (used via cpu_reg8/cpu_set_reg8) is AH, see cpu.h. */
#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"

/* Sets SF/ZF/PF from the final AL value, leaving every other flag bit - including the ones this opcode
 * leaves undefined - exactly as it was before the call. */
static void set_szp(cpu_t *c, uint8_t al)
{
    uint16_t flags = (uint16_t)(c->flags & (uint16_t)~(FLAG_SF | FLAG_ZF | FLAG_PF));
    if (al == 0u)
        flags |= FLAG_ZF;
    if (al & 0x80u)
        flags |= FLAG_SF;
    if (cpu_parity8(al))
        flags |= FLAG_PF;
    cpu_set_flags(c, flags);
}

/* DAA/DAS pseudocode (per Intel's documented algorithm, same for the 8088): the low-nibble adjustment uses
 * the flags/AL at entry; the high-nibble adjustment is driven by the *original* AL and CF (captured before
 * the low-nibble step touches either) - not by the already-adjusted AL/CF. Real silicon has one more wrinkle
 * on top of the documented "old_al > 0x99 || old_cf" condition: with old_cf clear, old_af *already* set
 * (i.e. set on entry, before this instruction's own low-nibble step below looks at it) and old_al in the
 * narrow 0x9A..0x9F band (high nibble already 9, low nibble already > 9), the high-nibble adjustment is
 * suppressed even though old_al > 0x99. This is not in any documentation we could find; it was reverse
 * engineered from (and holds for all 10000 cases of) the SingleStepTests full corpus for both opcodes. */
/* 80286 (from the SST 286 corpus): DAA/DAS follow Intel's documented algorithm exactly - no suppression
 * corner case as on the 8088, and the carry/borrow of the low-nibble step also sets CF. AAA/AAS adjust the whole AX
 * by 0106h (AL +/- 6 carries/borrows into AH, which then moves by one more), not AL and AH separately. */
static void bcd_adjust_286(cpu_t *c, bool sub)
{
    uint8_t old_al = cpu_reg8(c, 0);
    bool old_cf = (c->flags & FLAG_CF) != 0u;
    uint8_t al = old_al;
    bool af = false;
    bool cf = false;
    if ((old_al & 0x0Fu) > 9u || (c->flags & FLAG_AF) != 0u) {
        cf = old_cf || (sub ? old_al < 6u : old_al > 0xF9u);
        al = (uint8_t)(sub ? al - 6u : al + 6u);
        af = true;
    }
    if (old_al > 0x99u || old_cf) {
        al = (uint8_t)(sub ? al - 0x60u : al + 0x60u);
        cf = true;
    }
    cpu_set_reg8(c, 0, al);
    uint16_t flags = (uint16_t)(c->flags & (uint16_t)~(FLAG_CF | FLAG_AF));
    if (cf) flags |= FLAG_CF;
    if (af) flags |= FLAG_AF;
    cpu_set_flags(c, flags);
    set_szp(c, al);
}

static void ascii_adjust_286(cpu_t *c, bool sub)
{
    bool adjust = (cpu_reg8(c, 0) & 0x0Fu) > 9u || (c->flags & FLAG_AF) != 0u;
    if (adjust) {
        uint16_t ax = c->r[REG_AX];
        ax = (uint16_t)(sub ? ax - 6u : ax + 6u);
        ax = (uint16_t)(sub ? ax - 0x100u : ax + 0x100u);
        c->r[REG_AX] = ax;
    }
    cpu_set_reg8(c, 0, (uint8_t)(cpu_reg8(c, 0) & 0x0Fu));
    uint16_t flags = (uint16_t)(c->flags & (uint16_t)~(FLAG_CF | FLAG_AF));
    if (adjust)
        flags |= (uint16_t)(FLAG_CF | FLAG_AF);
    cpu_set_flags(c, flags);
}

void cpu_daa(cpu_t *c)
{
    bcd_adjust_286(c, false);
}

void cpu_das(cpu_t *c)
{
    bcd_adjust_286(c, true);
}

void cpu_aaa(cpu_t *c)
{
    ascii_adjust_286(c, false);
}

void cpu_aas(cpu_t *c)
{
    ascii_adjust_286(c, true);
}

void cpu_aam(cpu_t *c, uint8_t base)
{
    if (base == 0u) {
        /* AAM divides AL by base the same way DIV divides AX by its operand (AL is simply the dividend with
         * an implicit zero upper half) - real hardware's divide-by-zero precheck is a CMP of that zero upper
         * half against base, i.e. always CMP(0, 0) here, and those are the flags the INT0 below pushes/
         * leaves behind. 286: SF/ZF/PF of AL >> 1 (what its divide microcode leaves, SST 286 corpus: all 11 cases),
         * then the fault - the pushed IP is the AAM's own. */
        uint16_t flags = (uint16_t)(c->flags & (uint16_t)~(FLAG_SF | FLAG_ZF | FLAG_PF));
        uint8_t v = (uint8_t)(cpu_reg8(c, 0) >> 1);
        if (v == 0u)
            flags |= FLAG_ZF;
        if (cpu_parity8(v))
            flags |= FLAG_PF;
        cpu_set_flags(c, flags);
        cpu_divide_error(c);
        return;
    }
    uint8_t al = cpu_reg8(c, 0);
    uint8_t q = (uint8_t)(al / base);
    uint8_t r = (uint8_t)(al % base);
    cpu_set_reg8(c, 4, q);
    cpu_set_reg8(c, 0, r);
    set_szp(c, r);
}

void cpu_aad(cpu_t *c, uint8_t base)
{
    uint8_t al = cpu_reg8(c, 0);
    uint8_t ah = cpu_reg8(c, 4);
    uint16_t sum = (uint16_t)((uint16_t)((uint16_t)ah * (uint16_t)base) + al);
    uint8_t res = (uint8_t)sum;
    cpu_set_reg8(c, 0, res);
    cpu_set_reg8(c, 4, 0u);
    set_szp(c, res);
}

void cpu_salc(cpu_t *c)
{
    cpu_set_reg8(c, 0, (c->flags & FLAG_CF) ? 0xFFu : 0x00u);
}
