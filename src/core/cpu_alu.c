/* cpu_alu.c - 8/16-bit ALU core (ADD/OR/ADC/SBB/AND/SUB/XOR/CMP) plus INC/DEC/NEG and the D0-D3 shift/rotate
 * group (ROL/ROR/RCL/RCR/SHL/SHR/SETMO/SAR), shared by the opcode handlers in cpu_exec.c (00-3D, 80-83,
 * 84/85, A8/A9, 40-4F, F6/F7 /0-3, FE/FF /0-1, D0-D3). Flags are written straight into cpu_t (eager, but
 * branch-free - see cpu_alu8 below; lazy flags did not pay off). */
#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"

/* Parity of a byte: FLAG_PF (4) when the byte has an even number of set bits, 0 otherwise - stored as the flag
 * bit itself so the ALU can OR it in without a branch. Generated once (not hand-copied from
 * anywhere) and kept as a plain literal table. */
static const uint8_t PARITY_TABLE[256] = {
    4, 0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4, 0, 0, 4,
    0, 4, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0, 4, 4, 0,
    0, 4, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0, 4, 4, 0,
    4, 0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4, 0, 0, 4,
    0, 4, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0, 4, 4, 0,
    4, 0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4, 0, 0, 4,
    4, 0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4, 0, 0, 4,
    0, 4, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0, 4, 4, 0,
    0, 4, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0, 4, 4, 0,
    4, 0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4, 0, 0, 4,
    4, 0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4, 0, 0, 4,
    0, 4, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0, 4, 4, 0,
    4, 0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4, 0, 0, 4,
    0, 4, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0, 4, 4, 0,
    0, 4, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0, 4, 4, 0,
    4, 0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4, 0, 0, 4,
};
_Static_assert(FLAG_PF == 4u, "PARITY_TABLE holds FLAG_PF directly");

bool cpu_parity8(uint8_t v)
{
    return PARITY_TABLE[v] != 0;
}

#define ARITH_FLAGS (FLAG_CF | FLAG_PF | FLAG_AF | FLAG_ZF | FLAG_SF | FLAG_OF)

/* ZF/SF/PF of an 8-/16-bit result (r already truncated to the width). */
CPU_HOT static inline uint32_t szp8(uint32_t r)
{
    return (uint32_t)PARITY_TABLE[r] | (r & FLAG_SF) | (r == 0u ? FLAG_ZF : 0u);
}
CPU_HOT static inline uint32_t szp16(uint32_t r)
{
    return (uint32_t)PARITY_TABLE[r & 0xFFu] | ((r >> 8) & FLAG_SF) | (r == 0u ? FLAG_ZF : 0u);
}

/* ALU core, branch-free flags (instead of a per-flag compare chain). With a, b < 2^w and r the
 * untruncated sum/difference including the carry/borrow in: CF = bit w of r (a borrow makes r negative, so bit w
 * is set as well), AF = bit 4 of a ^ b ^ r (the carry into bit 4), OF = sign bit of (a ^ r) & (b ^ r) for
 * addition (both operands' sign differs from the result's) resp. (a ^ b) & (a ^ r) for subtraction, moved to
 * bit 11. The logic ops clear CF/OF and leave AF at 0 (undefined on the 8088, masked by the SST runner). */
CPU_HOT uint8_t cpu_alu8(cpu_t *c, cpu_alu_op_t op, uint8_t a8, uint8_t b8)
{
    uint32_t a = a8, b = b8, r, f;
    uint32_t keep = c->flags & (uint32_t)~ARITH_FLAGS;
    switch (op) {
    case ALU_ADD:
        r = a + b;
        f = ((r >> 8) & FLAG_CF) | ((a ^ b ^ r) & FLAG_AF) | ((((a ^ r) & (b ^ r)) << 4) & FLAG_OF);
        break;
    case ALU_ADC:
        r = a + b + (c->flags & FLAG_CF);
        f = ((r >> 8) & FLAG_CF) | ((a ^ b ^ r) & FLAG_AF) | ((((a ^ r) & (b ^ r)) << 4) & FLAG_OF);
        break;
    case ALU_SBB:
        r = a - b - (c->flags & FLAG_CF);
        f = ((r >> 8) & FLAG_CF) | ((a ^ b ^ r) & FLAG_AF) | ((((a ^ b) & (a ^ r)) << 4) & FLAG_OF);
        break;
    case ALU_SUB:
    case ALU_CMP:
        r = a - b;
        f = ((r >> 8) & FLAG_CF) | ((a ^ b ^ r) & FLAG_AF) | ((((a ^ b) & (a ^ r)) << 4) & FLAG_OF);
        break;
    case ALU_OR:  r = a | b; f = 0u; break;
    case ALU_AND: r = a & b; f = 0u; break;
    default:      r = a ^ b; f = 0u; break;   /* ALU_XOR */
    }
    r &= 0xFFu;
    c->flags = (uint16_t)(keep | f | szp8(r));
    return (op == ALU_CMP) ? a8 : (uint8_t)r;
}

CPU_HOT uint16_t cpu_alu16(cpu_t *c, cpu_alu_op_t op, uint16_t a16, uint16_t b16)
{
    uint32_t a = a16, b = b16, r, f;
    uint32_t keep = c->flags & (uint32_t)~ARITH_FLAGS;
    switch (op) {
    case ALU_ADD:
        r = a + b;
        f = ((r >> 16) & FLAG_CF) | ((a ^ b ^ r) & FLAG_AF) | ((((a ^ r) & (b ^ r)) >> 4) & FLAG_OF);
        break;
    case ALU_ADC:
        r = a + b + (c->flags & FLAG_CF);
        f = ((r >> 16) & FLAG_CF) | ((a ^ b ^ r) & FLAG_AF) | ((((a ^ r) & (b ^ r)) >> 4) & FLAG_OF);
        break;
    case ALU_SBB:
        r = a - b - (c->flags & FLAG_CF);
        f = ((r >> 16) & FLAG_CF) | ((a ^ b ^ r) & FLAG_AF) | ((((a ^ b) & (a ^ r)) >> 4) & FLAG_OF);
        break;
    case ALU_SUB:
    case ALU_CMP:
        r = a - b;
        f = ((r >> 16) & FLAG_CF) | ((a ^ b ^ r) & FLAG_AF) | ((((a ^ b) & (a ^ r)) >> 4) & FLAG_OF);
        break;
    case ALU_OR:  r = a | b; f = 0u; break;
    case ALU_AND: r = a & b; f = 0u; break;
    default:      r = a ^ b; f = 0u; break;   /* ALU_XOR */
    }
    r &= 0xFFFFu;
    c->flags = (uint16_t)(keep | f | szp16(r));
    return (op == ALU_CMP) ? a16 : (uint16_t)r;
}

/* INC/DEC: like ADD/SUB by 1, but CF is left alone (the 8088 does not touch it here). AF = carry/borrow into
 * bit 4 = bit 4 of v ^ r (b = 1 only differs in bit 0); OF only on the step 7F->80 / 7FFF->8000 (INC) resp.
 * 80->7F / 8000->7FFF (DEC). */
#define INC_DEC_FLAGS (FLAG_PF | FLAG_AF | FLAG_ZF | FLAG_SF | FLAG_OF)

CPU_HOT uint8_t cpu_inc8(cpu_t *c, uint8_t v)
{
    uint32_t r = (uint32_t)(uint8_t)(v + 1u);
    uint32_t f = ((v ^ r) & FLAG_AF) | (r == 0x80u ? FLAG_OF : 0u) | szp8(r);
    c->flags = (uint16_t)((c->flags & (uint32_t)~INC_DEC_FLAGS) | f);
    return (uint8_t)r;
}

CPU_HOT uint16_t cpu_inc16(cpu_t *c, uint16_t v)
{
    uint32_t r = (uint32_t)(uint16_t)(v + 1u);
    uint32_t f = ((v ^ r) & FLAG_AF) | (r == 0x8000u ? FLAG_OF : 0u) | szp16(r);
    c->flags = (uint16_t)((c->flags & (uint32_t)~INC_DEC_FLAGS) | f);
    return (uint16_t)r;
}

CPU_HOT uint8_t cpu_dec8(cpu_t *c, uint8_t v)
{
    uint32_t r = (uint32_t)(uint8_t)(v - 1u);
    uint32_t f = ((v ^ r) & FLAG_AF) | (v == 0x80u ? FLAG_OF : 0u) | szp8(r);
    c->flags = (uint16_t)((c->flags & (uint32_t)~INC_DEC_FLAGS) | f);
    return (uint8_t)r;
}

CPU_HOT uint16_t cpu_dec16(cpu_t *c, uint16_t v)
{
    uint32_t r = (uint32_t)(uint16_t)(v - 1u);
    uint32_t f = ((v ^ r) & FLAG_AF) | (v == 0x8000u ? FLAG_OF : 0u) | szp16(r);
    c->flags = (uint16_t)((c->flags & (uint32_t)~INC_DEC_FLAGS) | f);
    return (uint16_t)r;
}

/* NEG v = 0 - v: the plain SUB flag logic already yields the documented NEG quirks (CF = (v != 0), OF = 1
 * for v == 0x80/0x8000), so this needs no special-casing beyond calling cpu_alu8/16 with a == 0. */
uint8_t cpu_neg8(cpu_t *c, uint8_t v)
{
    return cpu_alu8(c, ALU_SUB, 0u, v);
}

uint16_t cpu_neg16(cpu_t *c, uint16_t v)
{
    return cpu_alu16(c, ALU_SUB, 0u, v);
}

/* Shift/rotate group (D0-D3, C0/C1): op = the ModRM reg field (see cpu_internal.h). Closed form instead of
 * the former single-bit loop (kept as test/unit/shift_ref.h; test_cpu_shift_count.c and the ctest shift_exhaustive
 * compare both). Same semantics as the loop, which the SST corpus verified: count 0 changes nothing (no flag write);
 * ROL/ROR rotate by count mod w (0 = a full turn: value unchanged, CF/OF as after w steps), RCL/RCR by count mod (w + 1)
 * through CF, SHL/SHR/SAR saturate at w + 1 steps. CF = the last bit moved out, OF = what the last single-bit step
 * produced: CF ^ msb(result) for the left ops, msb(result) ^ bit w-2 for the right ops (SAR: always 0). Shifts set
 * PF/ZF/SF from the result and leave AF (undefined, masked by the SST runner); rotates change CF/OF only. The callers
 * mask the count to 5 bits (286); any count 0..255 is handled. */
enum { SH_ROL = 0, SH_ROR = 1, SH_RCL = 2, SH_RCR = 3, SH_SHL = 4, SH_SHR = 5, SH_SETMO = 6, SH_SAR = 7 };

_Static_assert(FLAG_OF == 1u << 11 && FLAG_CF == 1u, "shift_closed places CF at bit 0 and OF at bit 11");

/* count >= 1, op != SH_SETMO; w = 8 or 16 (a constant after inlining). Every shift amount stays below 32 (at most
 * w + 1 = 17), so all shifts are defined in uint32_t. */
CPU_HOT static inline uint32_t shift_closed(cpu_t *c, int op, uint32_t v, unsigned count, unsigned w)
{
    const uint32_t mask = (1u << w) - 1u;
    const uint32_t mask1 = (mask << 1) | 1u;   /* w + 1 bits: CF on top of the operand (RCL/RCR) */
    uint32_t r, cf, of, x;
    unsigned n;
    switch (op) {
    case SH_ROL:
        n = count & (w - 1u);
        r = ((v << n) | (v >> (w - n))) & mask;
        cf = r & 1u;
        of = cf ^ (r >> (w - 1u));
        break;
    case SH_ROR:
        n = count & (w - 1u);
        r = ((v >> n) | (v << (w - n))) & mask;
        cf = r >> (w - 1u);
        of = cf ^ ((r >> (w - 2u)) & 1u);
        break;
    case SH_RCL:
        n = count % (w + 1u);
        x = ((uint32_t)(c->flags & FLAG_CF) << w) | v;
        x = ((x << n) | (x >> (w + 1u - n))) & mask1;
        r = x & mask;
        cf = x >> w;
        of = cf ^ (r >> (w - 1u));
        break;
    case SH_RCR:
        n = count % (w + 1u);
        x = ((uint32_t)(c->flags & FLAG_CF) << w) | v;
        x = ((x >> n) | (x << (w + 1u - n))) & mask1;
        r = x & mask;
        cf = x >> w;
        of = (r >> (w - 1u)) ^ ((r >> (w - 2u)) & 1u);
        break;
    case SH_SHL:
        n = count > w ? w + 1u : count;
        r = (v << n) & mask;                       /* n = w + 1: the bits above 31 drop, r = 0 */
        cf = n <= w ? (v >> (w - n)) & 1u : 0u;
        of = cf ^ (r >> (w - 1u));
        break;
    case SH_SHR:
        n = count > w ? w + 1u : count;
        r = v >> n;
        cf = (v >> (n - 1u)) & 1u;                 /* n = w + 1: bit w of v = 0 */
        of = (r >> (w - 1u)) ^ ((r >> (w - 2u)) & 1u);
        break;
    default: {   /* SH_SAR: v sign-extended as unsigned (no right shift of a negative int) */
        n = count > w ? w + 1u : count;
        x = v | ((v >> (w - 1u)) != 0u ? ~mask : 0u);
        r = (x >> (n > w ? w : n)) & mask;
        cf = (x >> (n - 1u)) & 1u;
        of = (r >> (w - 1u)) ^ ((r >> (w - 2u)) & 1u);   /* top two bits are sign copies: 0 */
        break;
    }
    }
    uint32_t f = (uint32_t)c->flags & (FLAGS_WRITABLE | FLAGS_KEPT) & ~(uint32_t)(FLAG_CF | FLAG_OF);
    f |= cf | (of << 11);
    if (op >= SH_SHL) {   /* SHL, SHR, SAR (SETMO returned earlier) */
        f &= ~(uint32_t)(FLAG_PF | FLAG_ZF | FLAG_SF);
        f |= w == 8u ? szp8(r) : szp16(r);
    }
    c->flags = (uint16_t)f;
    return r;
}

CPU_HOT uint8_t cpu_shift8(cpu_t *c, int op, uint8_t v, uint8_t count)
{
    if (count == 0)
        return v;

    if (op == SH_SETMO) {
        /* Undocumented D0-D3 /6: any non-zero count forces the result to all-ones. Every flag is undefined
         * on real hardware here (see the metadata flags-mask), so the exact values set below are never
         * compared by the SST runner - kept deterministic anyway rather than arbitrary. */
        v = 0xFFu;
        uint16_t flags = (uint16_t)(c->flags & (uint16_t)~(FLAG_CF | FLAG_PF | FLAG_ZF | FLAG_SF | FLAG_OF));
        flags |= FLAG_SF;
        if (cpu_parity8(v))
            flags |= FLAG_PF;
        cpu_set_flags(c, flags);
        return v;
    }

    return (uint8_t)shift_closed(c, op, v, count, 8u);
}

CPU_HOT uint16_t cpu_shift16(cpu_t *c, int op, uint16_t v, uint8_t count)
{
    if (count == 0)
        return v;

    if (op == SH_SETMO) {
        v = 0xFFFFu;
        uint16_t flags = (uint16_t)(c->flags & (uint16_t)~(FLAG_CF | FLAG_PF | FLAG_ZF | FLAG_SF | FLAG_OF));
        flags |= FLAG_SF;
        if (cpu_parity8((uint8_t)v))
            flags |= FLAG_PF;
        cpu_set_flags(c, flags);
        return v;
    }

    return (uint16_t)shift_closed(c, op, v, count, 16u);
}
