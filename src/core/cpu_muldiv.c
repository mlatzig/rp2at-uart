/* cpu_muldiv.c - MUL/IMUL/DIV/IDIV (opcodes F6/F7 reg 4..7 in cpu_exec.c). See cpu_internal.h for the shared
 * contract: DIV/IDIV raise the divide error themselves (cpu_divide_error), the caller must not write anything
 * back afterwards. Register index 4 (used via cpu_reg8/cpu_set_reg8) is AH, see cpu.h. */
#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"

static void set_mul_cf_of(cpu_t *c, bool overflow)
{
    uint16_t flags = (uint16_t)(c->flags & (uint16_t)~(FLAG_CF | FLAG_OF));
    if (overflow)
        flags |= (FLAG_CF | FLAG_OF);
    cpu_set_flags(c, flags);
}

/* true if the 16-bit value is not the sign extension of its low byte (IMUL 8-bit CF/OF) */
static bool not_sext8(uint16_t v)
{
    uint16_t hi = (uint16_t)(v >> 8);
    return (v & 0x0080u) != 0u ? hi != 0x00FFu : hi != 0u;
}

void cpu_mul8(cpu_t *c, uint8_t v)
{
    uint16_t prod = (uint16_t)((uint16_t)cpu_reg8(c, 0) * (uint16_t)v);
    c->r[REG_AX] = prod;
    set_mul_cf_of(c, (prod >> 8) != 0u);
}

void cpu_imul8(cpu_t *c, uint8_t v)
{
    int32_t sa = (int32_t)(int16_t)(int8_t)cpu_reg8(c, 0);
    int32_t sb = (int32_t)(int16_t)(int8_t)v;
    int32_t prod = sa * sb;   /* max magnitude 128*128 = 16384, far below INT32_MAX: no overflow */
    uint16_t u = (uint16_t)(uint32_t)prod;   /* signed -> unsigned conversion is well-defined (mod 2^32) */
    c->r[REG_AX] = u;
    set_mul_cf_of(c, not_sext8(u));
}

void cpu_mul16(cpu_t *c, uint16_t v)
{
    uint32_t prod = (uint32_t)c->r[REG_AX] * (uint32_t)v;
    c->r[REG_AX] = (uint16_t)prod;
    c->r[REG_DX] = (uint16_t)(prod >> 16);
    set_mul_cf_of(c, c->r[REG_DX] != 0u);
}

void cpu_imul16(cpu_t *c, uint16_t v)
{
    int32_t sa = (int32_t)(int16_t)c->r[REG_AX];
    int32_t sb = (int32_t)(int16_t)v;
    int32_t prod = sa * sb;   /* max magnitude 32768*32768 = 2^30, within INT32_MAX: no overflow */
    uint32_t uprod = (uint32_t)prod;   /* signed -> unsigned conversion is well-defined (mod 2^32) */
    uint16_t lo = (uint16_t)uprod;
    uint16_t hi = (uint16_t)(uprod >> 16);
    c->r[REG_AX] = lo;
    c->r[REG_DX] = hi;
    /* CF = OF = DX is not the sign extension of AX */
    set_mul_cf_of(c, (lo & 0x8000u) != 0u ? hi != 0xFFFFu : hi != 0u);
}

void cpu_div8(cpu_t *c, uint8_t v)
{
    uint8_t ah = cpu_reg8(c, 4);
    /* AX/v overflows the 8-bit quotient (and v == 0 is the same condition, since AH >= 0 always) exactly
     * when AH >= v: AX = AH*256+AL, so AX/v < 256 iff AH < v (and AX/v >= 256 iff AH >= v) - a clean,
     * divisor-independent proof, no need to actually divide to find out. Real hardware detects the error the
     * same way, via a CMP of AH against v, and that CMP's flags are what end up pushed by the INT0 below
     * (cpu_alu8(ALU_CMP, ...) has the side effect of writing them into c->flags) - confirmed against the
     * SingleStepTests divide-error RAM dumps. */
    if (ah >= v) {
        cpu_alu8(c, ALU_CMP, ah, v);
        cpu_divide_error(c);
        return;
    }
    uint16_t dividend = c->r[REG_AX];
    uint8_t q = (uint8_t)(dividend / v);
    uint8_t r = (uint8_t)(dividend % v);
    cpu_set_reg8(c, 0, q);
    cpu_set_reg8(c, 4, r);
}

void cpu_idiv8(cpu_t *c, uint8_t v)
{
    cpu_286_idiv8(c, v);
}

void cpu_div16(cpu_t *c, uint16_t v)
{
    uint16_t dx = c->r[REG_DX];
    /* Same proof as cpu_div8, scaled up: DX:AX/v < 65536 iff DX < v. */
    if (dx >= v) {
        cpu_alu16(c, ALU_CMP, dx, v);
        cpu_divide_error(c);
        return;
    }
    uint32_t dividend = ((uint32_t)dx << 16) | (uint32_t)c->r[REG_AX];
    uint16_t q = (uint16_t)(dividend / v);
    uint16_t r = (uint16_t)(dividend % v);
    c->r[REG_AX] = q;
    c->r[REG_DX] = r;
}

void cpu_idiv16(cpu_t *c, uint16_t v)
{
    cpu_286_idiv16(c, v);
}

/* 80286 IDIV: a plain signed division (truncating, remainder with the dividend's sign). Unlike the 8088 the quotients
 * -128 / -32768 fit; a zero divisor or a quotient outside the signed range is a divide error (fault, no register
 * changed). The 286 leaves every flag undefined here (SST metadata), so the flags are not touched. */
void cpu_286_idiv8(cpu_t *c, uint8_t v)
{
    int32_t dividend = (int32_t)(int16_t)c->r[REG_AX];
    int32_t divisor = (int32_t)(int8_t)v;
    if (divisor == 0) {
        cpu_divide_error(c);
        return;
    }
    int32_t q = dividend / divisor;   /* |dividend| <= 32768, no overflow in 32 bit */
    int32_t r = dividend % divisor;
    if (q < -128 || q > 127) {
        cpu_divide_error(c);
        return;
    }
    cpu_set_reg8(c, 0, (uint8_t)(uint32_t)q);
    cpu_set_reg8(c, 4, (uint8_t)(uint32_t)r);
}

void cpu_286_idiv16(cpu_t *c, uint16_t v)
{
    int64_t dividend = (int64_t)(int32_t)(((uint32_t)c->r[REG_DX] << 16) | c->r[REG_AX]);
    int64_t divisor = (int64_t)(int16_t)v;
    if (divisor == 0) {
        cpu_divide_error(c);
        return;
    }
    int64_t q = dividend / divisor;   /* 64 bit: INT32_MIN / -1 cannot overflow */
    int64_t r = dividend % divisor;
    if (q < -32768 || q > 32767) {
        cpu_divide_error(c);
        return;
    }
    c->r[REG_AX] = (uint16_t)(uint64_t)q;
    c->r[REG_DX] = (uint16_t)(uint64_t)r;
}
