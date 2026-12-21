/* cpu_286.c - 80286 real-mode specifics: the 0F system instructions and the 10-byte instruction length limit.
 * Everything else the 286 does differently is a model check in the opcode handler concerned (cpu_exec.c,
 * cpu_186.c, cpu_muldiv.c) or the fault mechanism (cpu_fault in cpu.c, its handler in cpu_exec.c). Behaviour after
 * the Intel 80286 Programmer's Reference Manual (1987) and the SingleStepTests 80286 real-mode corpus; the corpus has
 * no 0F tests, so the 0F instructions below are checked by unit tests only (test_cpu_286.c). */
#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"

/* Length decode table: per opcode the immediate bytes (bits 2..0) and whether a ModRM byte (with its displacement)
 * follows (LEN_M). F6/F7 take an imm8/imm16 only for reg 0/1 (TEST), marked separately; 0F is decoded on its own.
 * Prefix bytes never get here (cpu_t.prefix_class). Invalid opcodes are decoded as one byte - they raise #6 anyway
 * (with at most 10 bytes before them). */
#define LEN_M 0x08u
#define LEN_F6 0x10u
#define LEN_F7 0x20u
static const uint8_t LENGTH[256] = {
    /* 00-3F: ALU forms 0-3 ModRM, 4 imm8, 5 imm16 */
    [0x00] = LEN_M, [0x01] = LEN_M, [0x02] = LEN_M, [0x03] = LEN_M, [0x04] = 1, [0x05] = 2,
    [0x08] = LEN_M, [0x09] = LEN_M, [0x0A] = LEN_M, [0x0B] = LEN_M, [0x0C] = 1, [0x0D] = 2,
    [0x10] = LEN_M, [0x11] = LEN_M, [0x12] = LEN_M, [0x13] = LEN_M, [0x14] = 1, [0x15] = 2,
    [0x18] = LEN_M, [0x19] = LEN_M, [0x1A] = LEN_M, [0x1B] = LEN_M, [0x1C] = 1, [0x1D] = 2,
    [0x20] = LEN_M, [0x21] = LEN_M, [0x22] = LEN_M, [0x23] = LEN_M, [0x24] = 1, [0x25] = 2,
    [0x28] = LEN_M, [0x29] = LEN_M, [0x2A] = LEN_M, [0x2B] = LEN_M, [0x2C] = 1, [0x2D] = 2,
    [0x30] = LEN_M, [0x31] = LEN_M, [0x32] = LEN_M, [0x33] = LEN_M, [0x34] = 1, [0x35] = 2,
    [0x38] = LEN_M, [0x39] = LEN_M, [0x3A] = LEN_M, [0x3B] = LEN_M, [0x3C] = 1, [0x3D] = 2,
    /* 60-6F: BOUND, ARPL ModRM; PUSH imm16/imm8; IMUL ModRM + imm16/imm8 */
    [0x62] = LEN_M, [0x63] = LEN_M, [0x68] = 2, [0x69] = LEN_M | 2, [0x6A] = 1, [0x6B] = LEN_M | 1,
    /* 70-7F: Jcc rel8 */
    [0x70] = 1, [0x71] = 1, [0x72] = 1, [0x73] = 1, [0x74] = 1, [0x75] = 1, [0x76] = 1, [0x77] = 1,
    [0x78] = 1, [0x79] = 1, [0x7A] = 1, [0x7B] = 1, [0x7C] = 1, [0x7D] = 1, [0x7E] = 1, [0x7F] = 1,
    /* 80-8F: group 1 with imm8/imm16/imm8/imm8, TEST/XCHG/MOV/LEA/POP ModRM */
    [0x80] = LEN_M | 1, [0x81] = LEN_M | 2, [0x82] = LEN_M | 1, [0x83] = LEN_M | 1,
    [0x84] = LEN_M, [0x85] = LEN_M, [0x86] = LEN_M, [0x87] = LEN_M, [0x88] = LEN_M, [0x89] = LEN_M,
    [0x8A] = LEN_M, [0x8B] = LEN_M, [0x8C] = LEN_M, [0x8D] = LEN_M, [0x8E] = LEN_M, [0x8F] = LEN_M,
    /* 9A: CALL ptr16:16; A0-A3: moffs16; A8/A9: TEST imm */
    [0x9A] = 4, [0xA0] = 2, [0xA1] = 2, [0xA2] = 2, [0xA3] = 2, [0xA8] = 1, [0xA9] = 2,
    /* B0-BF: MOV reg, imm */
    [0xB0] = 1, [0xB1] = 1, [0xB2] = 1, [0xB3] = 1, [0xB4] = 1, [0xB5] = 1, [0xB6] = 1, [0xB7] = 1,
    [0xB8] = 2, [0xB9] = 2, [0xBA] = 2, [0xBB] = 2, [0xBC] = 2, [0xBD] = 2, [0xBE] = 2, [0xBF] = 2,
    /* C0-CF: shifts imm8, RET imm16, LES/LDS, MOV r/m imm, ENTER imm16+imm8, RETF imm16, INT imm8 */
    [0xC0] = LEN_M | 1, [0xC1] = LEN_M | 1, [0xC2] = 2, [0xC4] = LEN_M, [0xC5] = LEN_M, [0xC6] = LEN_M | 1,
    [0xC7] = LEN_M | 2, [0xC8] = 3, [0xCA] = 2, [0xCD] = 1,
    /* D0-DF: shifts, AAM/AAD imm8, ESC */
    [0xD0] = LEN_M, [0xD1] = LEN_M, [0xD2] = LEN_M, [0xD3] = LEN_M, [0xD4] = 1, [0xD5] = 1,
    [0xD8] = LEN_M, [0xD9] = LEN_M, [0xDA] = LEN_M, [0xDB] = LEN_M, [0xDC] = LEN_M, [0xDD] = LEN_M,
    [0xDE] = LEN_M, [0xDF] = LEN_M,
    /* E0-EF: LOOP/JCXZ rel8, IN/OUT imm8, CALL/JMP rel16, JMP ptr16:16, JMP rel8 */
    [0xE0] = 1, [0xE1] = 1, [0xE2] = 1, [0xE3] = 1, [0xE4] = 1, [0xE5] = 1, [0xE6] = 1, [0xE7] = 1,
    [0xE8] = 2, [0xE9] = 2, [0xEA] = 4, [0xEB] = 1,
    /* F6/F7: group 3 (TEST imm only for reg 0/1), FE/FF: groups 4/5 */
    [0xF6] = LEN_M | LEN_F6, [0xF7] = LEN_M | LEN_F7, [0xFE] = LEN_M, [0xFF] = LEN_M,
};

static uint8_t peek(const cpu_t *c, uint16_t ip)
{
    return c->bus.read8(c->bus.ctx, cpu_linear(c, SEG_CS, ip));
}

#define MAX_LENGTH 10u

void cpu_286_check_length(cpu_t *c)
{
    uint16_t ip = c->insn_ip;
    unsigned len = 0u;
    uint8_t op;
    do {
        if (len >= MAX_LENGTH)
            cpu_fault(c, CPU_EXC_GP);   /* already 10 prefixes: the opcode would be the 11th byte */
        op = peek(c, (uint16_t)(ip + len));
        len++;
    } while (c->prefix_class[op] != CPU_PFX_NONE);

    unsigned info = LENGTH[op];
    bool modrm = (info & LEN_M) != 0u;
    if (op == 0x0Fu) {
        uint8_t op2 = peek(c, (uint16_t)(ip + len));
        len++;
        modrm = op2 <= 0x03u;   /* 0F00-0F03 take a ModRM byte (0F04 STOREALL, 0F05 LOADALL, 0F06 CLTS do not) */
    }
    if (modrm) {
        uint8_t m = peek(c, (uint16_t)(ip + len));
        len++;
        unsigned mod = m >> 6u;
        if (mod == 0u && (m & 7u) == 6u)
            len += 2u;
        else if (mod == 1u)
            len += 1u;
        else if (mod == 2u)
            len += 2u;
        if (((m >> 3) & 7u) < 2u)   /* TEST r/m, imm */
            len += (info & LEN_F6) ? 1u : (info & LEN_F7) ? 2u : 0u;
    }
    len += info & 7u;
    if (len > MAX_LENGTH)
        cpu_fault(c, CPU_EXC_GP);

    /* the peeks went through read8, which may have invalidated the code window (cpu_bus_t.fetch_window): take a new
     * one at the current IP for the rest of the instruction */
    c->win_len = 0u;
    cpu_fetch_begin(c);
}

/* 0F01 /0../3 operand: 16-bit limit, 24-bit base, and a 6th byte the 286 stores as FF (ignores on load). */
static void store_table_reg(cpu_t *c, const cpu_modrm_t *m, uint16_t limit, uint32_t base)
{
    cpu_wr16(c, m->seg, m->off, limit);
    cpu_wr16(c, m->seg, (uint16_t)(m->off + 2u), (uint16_t)base);
    cpu_wr16(c, m->seg, (uint16_t)(m->off + 4u), (uint16_t)(0xFF00u | ((base >> 16) & 0xFFu)));
}

static void load_table_reg(cpu_t *c, const cpu_modrm_t *m, uint16_t *limit, uint32_t *base)
{
    uint16_t lim = cpu_rd16(c, m->seg, m->off);
    uint16_t lo = cpu_rd16(c, m->seg, (uint16_t)(m->off + 2u));
    uint8_t hi = cpu_rd8(c, m->seg, (uint16_t)(m->off + 4u));
    *limit = lim;
    *base = (uint32_t)lo | ((uint32_t)hi << 16);
}

/* 0F01: the descriptor-table and MSW group. Real mode allows all of them except /5 and /7 (undefined, #6); the
 * table forms need a memory operand (#6 otherwise). LMSW loads PE/MP/EM/TS; PE cannot be cleared again once set -
 * with PE = 1 the CPU runs in protected mode from the next access on (cpu_286_pm.c; the way back is a CPU
 * reset). */
static void group_0f01(cpu_t *c)
{
    cpu_modrm_t m;
    cpu_decode_modrm(c, &m);
    switch (m.reg) {
    case 0: case 1: case 2: case 3:
        if (m.is_reg)
            cpu_fault(c, CPU_EXC_UD);
        if (m.reg >= 2u)
            cpu_check_cpl0(c);   /* LGDT/LIDT privileged, SGDT/SIDT not (cpu_286_pm.c step 5a) */
        if (m.reg == 0u)
            store_table_reg(c, &m, c->gdtr_limit, c->gdtr_base);
        else if (m.reg == 1u)
            store_table_reg(c, &m, c->idtr_limit, c->idtr_base);
        else if (m.reg == 2u) {
            load_table_reg(c, &m, &c->gdtr_limit, &c->gdtr_base);
            cpu_desc_cache_flush(c);   /* a new GDT */
        } else {
            load_table_reg(c, &m, &c->idtr_limit, &c->idtr_base);
        }
        break;
    case 4:
        cpu_rm_write16(c, &m, c->msw);
        break;
    case 6: {
        cpu_check_cpl0(c);   /* LMSW */
        uint16_t v = cpu_rm_read16(c, &m);
        c->msw = (uint16_t)(0xFFF0u | (v & 0x000Fu) | (c->msw & 0x0001u));
        cpu_seg_access_update_all(c);   /* PE may have been set: the rights count from now on */
        break;
    }
    default:
        cpu_fault(c, CPU_EXC_UD);
        break;
    }
}

/* LOADALL (0F05, undocumented): loads the whole CPU state - including the hidden descriptor caches - from
 * the 102 bytes at physical 000800h (layout after the 80286 LOADALL documentation, e.g. Intel's "80286 LOADALL"
 * note and Robert Collins' description):
 *   800 6 unused | 806 MSW | 808 14 unused | 816 TR | 818 FLAGS | 81A IP | 81C LDTR | 81E DS | 820 SS | 822 CS |
 *   824 ES | 826 DI | 828 SI | 82A BP | 82C SP | 82E BX | 830 DX | 832 CX | 834 AX |
 *   836 ES cache | 83C CS cache | 842 SS cache | 848 DS cache | 84E GDTR | 854 LDT cache | 85A IDTR | 860 TSS cache
 * A descriptor cache entry is base (3 bytes) | access rights (1 byte) | limit (2 bytes); GDTR/IDTR are base (3) |
 * unused (1) | limit (2). The segment registers and their caches are independent: a base other than value * 16 is the
 * "unreal mode" (HIMEM.SYS on a 286 copies to extended memory this way). MSW as with LMSW (PE can be set, not cleared;
 * the CPL follows from the CS cache, see the end of loadall). Real mode needs no privilege check (CPL 0 only,
 * cpu_286_pm.c step 5a). */
#define LOADALL_BASE 0x000800u
#define LOADALL_SIZE 102u

static uint16_t la_word(const uint8_t *b, unsigned off)
{
    return (uint16_t)(b[off] | (uint16_t)(b[off + 1u] << 8));
}

static uint32_t la_base(const uint8_t *b, unsigned off)
{
    return (uint32_t)b[off] | ((uint32_t)b[off + 1u] << 8) | ((uint32_t)b[off + 2u] << 16);
}

static void la_seg(cpu_t *c, int seg, uint16_t value, const uint8_t *b, unsigned off)
{
    c->sreg[seg] = value;
    c->seg_base[seg] = la_base(b, off);
    c->seg_rights[seg] = b[off + 3u];
    c->seg_limit[seg] = la_word(b, off + 4u);
}

static void loadall(cpu_t *c)
{
    uint8_t b[LOADALL_SIZE];
    for (unsigned i = 0u; i < LOADALL_SIZE; i++)
        b[i] = c->bus.read8(c->bus.ctx, (LOADALL_BASE + i) & c->addr_mask);
    c->msw = (uint16_t)(0xFFF0u | (la_word(b, 0x06u) & 0x000Fu) | (c->msw & 0x0001u));
    c->tr = la_word(b, 0x16u);
    cpu_load_flags(c, la_word(b, 0x18u));   /* protected mode: IOPL/NT too (LOADALL runs at CPL 0 only) */
    c->ip = la_word(b, 0x1Au);
    c->ldtr = la_word(b, 0x1Cu);
    static const uint8_t GPR_ORDER[8] = {REG_DI, REG_SI, REG_BP, REG_SP, REG_BX, REG_DX, REG_CX, REG_AX};
    for (unsigned i = 0u; i < 8u; i++)
        c->r[GPR_ORDER[i]] = la_word(b, 0x26u + 2u * i);
    la_seg(c, SEG_ES, la_word(b, 0x24u), b, 0x36u);
    la_seg(c, SEG_CS, la_word(b, 0x22u), b, 0x3Cu);
    la_seg(c, SEG_SS, la_word(b, 0x20u), b, 0x42u);
    la_seg(c, SEG_DS, la_word(b, 0x1Eu), b, 0x48u);
    c->gdtr_base = la_base(b, 0x4Eu);
    c->gdtr_limit = la_word(b, 0x52u);
    c->ldt_base = la_base(b, 0x54u);
    c->ldt_rights = b[0x57u];
    c->ldt_limit = la_word(b, 0x58u);
    c->idtr_base = la_base(b, 0x5Au);
    c->idtr_limit = la_word(b, 0x5Eu);
    c->tss_base = la_base(b, 0x60u);
    c->tss_rights = b[0x63u];
    c->tss_limit = la_word(b, 0x64u);
    cpu_desc_cache_flush(c);   /* new GDTR/LDTR */
    /* CPL from the DPL in the CS cache (assumption, cpu_286_pm.c step 3b; real mode: 0) */
    c->cpl = cpu_286_pm(c) ? (uint8_t)((c->seg_rights[SEG_CS] >> 5) & 3u) : 0u;
    cpu_seg_access_update_all(c);
}

void cpu_286_exec0f(cpu_t *c)
{
    uint8_t op2 = cpu_fetch8(c);
    switch (op2) {
    case 0x00:
        if (!cpu_286_pm(c))
            cpu_fault(c, CPU_EXC_UD);   /* SLDT/STR/LLDT/LTR/VERR/VERW: protected mode only */
        cpu_286_group_0f00(c);
        break;
    case 0x01:
        group_0f01(c);
        break;
    case 0x02: case 0x03:
        if (!cpu_286_pm(c))
            cpu_fault(c, CPU_EXC_UD);   /* LAR/LSL: protected mode only */
        cpu_286_lar_lsl(c, op2 == 0x03u);
        break;
    case 0x05:
        cpu_check_cpl0(c);
        loadall(c);
        break;
    case 0x06:
        cpu_check_cpl0(c);
        c->msw = (uint16_t)(c->msw & (uint16_t)~0x0008u);   /* CLTS: clear TS */
        break;
    default:
        /* 0F04 STOREALL (ICE, with F1 prefix) is not emulated; any other second byte is undefined. */
        cpu_fault(c, CPU_EXC_UD);
        break;
    }
}

void cpu_286_esc(cpu_t *c, const cpu_modrm_t *m)
{
    if ((c->msw & 0x000Cu) != 0u)
        cpu_fault(c, CPU_EXC_NM);   /* EM or TS: processor extension not available */
    if (!m->is_reg)
        (void)cpu_rd16(c, m->seg, m->off);
}

/* REP MOVSW (A5), STOSW (AB), INSW (6D) faulting on the word write: the 286 has already taken CX down for the next
 * iteration - even in the last one, where CX goes from 0 to FFFF (SST 286 corpus). The core's string loops decrement
 * CX once per iteration before the accesses (cpu_string.c), so one more decrement here. The instruction is decoded
 * again from insn_ip (prefixes, opcode) - cold path, faults are rare. */
void cpu_286_fault_fixup(cpu_t *c)
{
    bool write = c->fault_write;
    c->fault_write = false;
    if (c->fault_vector != CPU_EXC_GP || !write)
        return;
    uint16_t ip = c->insn_ip;
    bool rep = false;
    uint8_t op;
    for (unsigned i = 0u; i <= MAX_LENGTH; i++) {
        op = peek(c, (uint16_t)(ip + i));
        uint8_t pfx = c->prefix_class[op];
        if (pfx == CPU_PFX_NONE)
            break;
        if (pfx == CPU_PFX_REP)
            rep = true;
    }
    if (rep && (op == 0xA5u || op == 0xABu || op == 0x6Du))
        c->r[REG_CX] = (uint16_t)(c->r[REG_CX] - 1u);   /* also in the last iteration (CX 0 -> FFFF) */
}
