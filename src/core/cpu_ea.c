/* cpu_ea.c - ModRM decode, effective-address computation, r/m access and 8-bit register helpers.
 * Shared by every opcode handler in cpu_exec.c that takes a ModRM byte. */
#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"

/* 16-bit addressing-mode table (mod 0/1/2, rm 0..7): base register(s) and whether BP participates (which
 * makes SS the default segment instead of DS). rm == 6 with mod == 0 is the exception - a direct disp16
 * address with no base register and DS as default (handled separately below). */
static uint16_t ea_base(const cpu_t *c, uint8_t rm, bool *bp_based)
{
    switch (rm) {
    case 0: *bp_based = false; return (uint16_t)(c->r[REG_BX] + c->r[REG_SI]);
    case 1: *bp_based = false; return (uint16_t)(c->r[REG_BX] + c->r[REG_DI]);
    case 2: *bp_based = true;  return (uint16_t)(c->r[REG_BP] + c->r[REG_SI]);
    case 3: *bp_based = true;  return (uint16_t)(c->r[REG_BP] + c->r[REG_DI]);
    case 4: *bp_based = false; return c->r[REG_SI];
    case 5: *bp_based = false; return c->r[REG_DI];
    case 6: *bp_based = true;  return c->r[REG_BP];
    default: *bp_based = false; return c->r[REG_BX];   /* rm == 7 */
    }
}

CPU_HOT int cpu_eff_seg(const cpu_t *c, int dflt)
{
    return (c->seg_override >= 0) ? c->seg_override : dflt;
}

/* Memory half of cpu_decode_modrm: byte = the ModRM byte already fetched, mod != 3. Also
 * called directly by the register fast paths (alu_rm, D0-D3, C0/C1) once they have seen mod != 3. */
CPU_HOT void cpu_decode_modrm_mem(cpu_t *c, cpu_modrm_t *m, uint8_t byte)
{
    m->mod = (uint8_t)(byte >> 6);
    m->reg = (uint8_t)((byte >> 3) & 7u);
    m->rm = (uint8_t)(byte & 7u);
    m->is_reg = false;
    c->mem_operand = true;   /* drives the flat memory-operand cycle surcharge, see cpu_cycles_lookup() */

    bool direct = (m->mod == 0u && m->rm == 6u);
    bool bp_based = false;
    uint16_t base = direct ? 0u : ea_base(c, m->rm, &bp_based);

    uint16_t disp = 0u;
    if (direct) {
        disp = cpu_fetch16(c);
    } else if (m->mod == 1u) {
        int8_t d8 = (int8_t)cpu_fetch8(c);
        disp = (uint16_t)(int16_t)d8;
    } else if (m->mod == 2u) {
        disp = cpu_fetch16(c);
    }

    int default_seg = (direct ? SEG_DS : (bp_based ? SEG_SS : SEG_DS));
    m->off = (uint16_t)(base + disp);
    m->seg = cpu_eff_seg(c, default_seg);
}

CPU_HOT void cpu_decode_modrm(cpu_t *c, cpu_modrm_t *m)
{
    uint8_t byte = cpu_fetch8(c);
    if (byte >= 0xC0u) {   /* mod == 3 */
        m->mod = 3u;
        m->reg = (uint8_t)((byte >> 3) & 7u);
        m->rm = (uint8_t)(byte & 7u);
        m->is_reg = true;
        m->seg = SEG_DS;   /* unused by the register operand path, kept harmless */
        m->off = 0u;
        return;
    }
    cpu_decode_modrm_mem(c, m, byte);
}

CPU_HOT uint8_t cpu_reg8(const cpu_t *c, int idx)
{
    int r = idx & 3;
    if ((idx & 4) == 0)
        return (uint8_t)c->r[r];
    return (uint8_t)(c->r[r] >> 8);
}

CPU_HOT void cpu_set_reg8(cpu_t *c, int idx, uint8_t v)
{
    int r = idx & 3;
    if ((idx & 4) == 0)
        c->r[r] = (uint16_t)((c->r[r] & 0xFF00u) | v);
    else
        c->r[r] = (uint16_t)((c->r[r] & 0x00FFu) | (uint16_t)((uint16_t)v << 8));
}

CPU_HOT uint8_t cpu_rm_read8(cpu_t *c, const cpu_modrm_t *m)
{
    if (m->is_reg)
        return cpu_reg8(c, m->rm);
    return cpu_rd8(c, m->seg, m->off);
}

CPU_HOT uint16_t cpu_rm_read16(cpu_t *c, const cpu_modrm_t *m)
{
    if (m->is_reg)
        return c->r[m->rm];
    return cpu_rd16(c, m->seg, m->off);
}

CPU_HOT void cpu_rm_write8(cpu_t *c, const cpu_modrm_t *m, uint8_t v)
{
    if (m->is_reg)
        cpu_set_reg8(c, m->rm, v);
    else
        cpu_wr8(c, m->seg, m->off, v);
}

CPU_HOT void cpu_rm_write16(cpu_t *c, const cpu_modrm_t *m, uint16_t v)
{
    if (m->is_reg)
        c->r[m->rm] = v;
    else
        cpu_wr16(c, m->seg, m->off, v);
}
