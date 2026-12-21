/* shift_ref.h - test-local reference for cpu_shift8/cpu_shift16 (cpu_alu.c).
 *
 * The single-bit loop cpu_alu.c used before the closed form - the
 * reference for the closed form; do not "fix" it. Copied word for word, only as a pure function: c->flags became
 * *flags_io (FLAGS before -> after) and cpu_set_flags(c, flags) became the same merge written out
 * ((flags & FLAGS_WRITABLE) | (old flags & FLAGS_KEPT)). The SST corpus verified this loop; test_cpu_shift_count.c and
 * the ctest shift_exhaustive (test/host/shift_check.c) compare the closed form against it. Header-only, static inline. */
#ifndef RP2ATU_TEST_SHIFT_REF_H
#define RP2ATU_TEST_SHIFT_REF_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"

enum { SH_ROL = 0, SH_ROR = 1, SH_RCL = 2, SH_RCR = 3, SH_SHL = 4, SH_SHR = 5, SH_SETMO = 6, SH_SAR = 7 };

static inline uint8_t ref_shift8(int op, uint8_t v, unsigned count, uint16_t *flags_io)
{
    const unsigned width = 8u;

    if (count == 0)
        return v;

    if (op == SH_SETMO) {
        /* Undocumented D0-D3 /6: any non-zero count forces the result to all-ones. Every flag is undefined
         * on real hardware here (see the metadata flags-mask), so the exact values set below are never
         * compared by the SST runner - kept deterministic anyway rather than arbitrary. */
        v = 0xFFu;
        uint16_t flags = (uint16_t)(*flags_io & (uint16_t)~(FLAG_CF | FLAG_PF | FLAG_ZF | FLAG_SF | FLAG_OF));
        flags |= FLAG_SF;
        if (cpu_parity8(v))
            flags |= FLAG_PF;
        *flags_io = (uint16_t)((flags & FLAGS_WRITABLE) | (*flags_io & FLAGS_KEPT));
        return v;
    }

    unsigned n = count;
    if (op == SH_ROL || op == SH_ROR) {
        unsigned r = n % width;
        n = (r == 0u) ? width : r;
    } else if (op == SH_RCL || op == SH_RCR) {
        unsigned r = n % (width + 1u);
        n = (r == 0u) ? (width + 1u) : r;
    } else if (n > width) {
        n = width + 1u;
    }

    bool cf = (*flags_io & FLAG_CF) != 0u;
    bool of = (*flags_io & FLAG_OF) != 0u;

    for (unsigned i = 0; i < n; i++) {
        uint8_t old = v;
        switch (op) {
        case SH_ROL:
            cf = (old & 0x80u) != 0u;
            v = (uint8_t)((old << 1) | (cf ? 1u : 0u));
            of = cf != ((v & 0x80u) != 0u);
            break;
        case SH_ROR:
            cf = (old & 0x01u) != 0u;
            v = (uint8_t)((old >> 1) | (cf ? 0x80u : 0u));
            of = ((v & 0x80u) != 0u) != ((v & 0x40u) != 0u);
            break;
        case SH_RCL: {
            bool outbit = (old & 0x80u) != 0u;
            v = (uint8_t)((old << 1) | (cf ? 1u : 0u));
            cf = outbit;
            of = cf != ((v & 0x80u) != 0u);
            break;
        }
        case SH_RCR: {
            bool outbit = (old & 0x01u) != 0u;
            v = (uint8_t)((old >> 1) | (cf ? 0x80u : 0u));
            cf = outbit;
            of = ((v & 0x80u) != 0u) != ((v & 0x40u) != 0u);
            break;
        }
        case SH_SHL:
            cf = (old & 0x80u) != 0u;
            v = (uint8_t)(old << 1);
            of = cf != ((v & 0x80u) != 0u);
            break;
        case SH_SHR:
            cf = (old & 0x01u) != 0u;
            v = (uint8_t)(old >> 1);
            of = ((v & 0x80u) != 0u) != ((v & 0x40u) != 0u);
            break;
        default:   /* SH_SAR: fill with the sign bit instead of 0, no left-shift involved -> no UB */
            cf = (old & 0x01u) != 0u;
            v = (uint8_t)((old >> 1) | (old & 0x80u));
            of = ((v & 0x80u) != 0u) != ((v & 0x40u) != 0u);
            break;
        }
    }

    uint16_t flags = (uint16_t)(*flags_io & (uint16_t)~(FLAG_CF | FLAG_OF));
    if (cf) flags |= FLAG_CF;
    if (of) flags |= FLAG_OF;

    if (op == SH_SHL || op == SH_SHR || op == SH_SAR) {
        /* Rotates leave PF/ZF/SF (and the undefined AF) exactly as they were; shifts recompute PF/ZF/SF
         * from the final result and leave AF undefined (masked by the SST runner, so left untouched here). */
        flags &= (uint16_t)~(FLAG_PF | FLAG_ZF | FLAG_SF);
        if (v == 0u) flags |= FLAG_ZF;
        if (v & 0x80u) flags |= FLAG_SF;
        if (cpu_parity8(v)) flags |= FLAG_PF;
    }

    *flags_io = (uint16_t)((flags & FLAGS_WRITABLE) | (*flags_io & FLAGS_KEPT));
    return v;
}

static inline uint16_t ref_shift16(int op, uint16_t v, unsigned count, uint16_t *flags_io)
{
    const unsigned width = 16u;

    if (count == 0)
        return v;

    if (op == SH_SETMO) {
        v = 0xFFFFu;
        uint16_t flags = (uint16_t)(*flags_io & (uint16_t)~(FLAG_CF | FLAG_PF | FLAG_ZF | FLAG_SF | FLAG_OF));
        flags |= FLAG_SF;
        if (cpu_parity8((uint8_t)v))
            flags |= FLAG_PF;
        *flags_io = (uint16_t)((flags & FLAGS_WRITABLE) | (*flags_io & FLAGS_KEPT));
        return v;
    }

    unsigned n = count;
    if (op == SH_ROL || op == SH_ROR) {
        unsigned r = n % width;
        n = (r == 0u) ? width : r;
    } else if (op == SH_RCL || op == SH_RCR) {
        unsigned r = n % (width + 1u);
        n = (r == 0u) ? (width + 1u) : r;
    } else if (n > width) {
        n = width + 1u;
    }

    bool cf = (*flags_io & FLAG_CF) != 0u;
    bool of = (*flags_io & FLAG_OF) != 0u;

    for (unsigned i = 0; i < n; i++) {
        uint16_t old = v;
        switch (op) {
        case SH_ROL:
            cf = (old & 0x8000u) != 0u;
            v = (uint16_t)((old << 1) | (cf ? 1u : 0u));
            of = cf != ((v & 0x8000u) != 0u);
            break;
        case SH_ROR:
            cf = (old & 0x0001u) != 0u;
            v = (uint16_t)((old >> 1) | (cf ? 0x8000u : 0u));
            of = ((v & 0x8000u) != 0u) != ((v & 0x4000u) != 0u);
            break;
        case SH_RCL: {
            bool outbit = (old & 0x8000u) != 0u;
            v = (uint16_t)((old << 1) | (cf ? 1u : 0u));
            cf = outbit;
            of = cf != ((v & 0x8000u) != 0u);
            break;
        }
        case SH_RCR: {
            bool outbit = (old & 0x0001u) != 0u;
            v = (uint16_t)((old >> 1) | (cf ? 0x8000u : 0u));
            cf = outbit;
            of = ((v & 0x8000u) != 0u) != ((v & 0x4000u) != 0u);
            break;
        }
        case SH_SHL:
            cf = (old & 0x8000u) != 0u;
            v = (uint16_t)(old << 1);
            of = cf != ((v & 0x8000u) != 0u);
            break;
        case SH_SHR:
            cf = (old & 0x0001u) != 0u;
            v = (uint16_t)(old >> 1);
            of = ((v & 0x8000u) != 0u) != ((v & 0x4000u) != 0u);
            break;
        default:   /* SH_SAR: fill with the sign bit instead of 0, no left-shift involved -> no UB */
            cf = (old & 0x0001u) != 0u;
            v = (uint16_t)((old >> 1) | (old & 0x8000u));
            of = ((v & 0x8000u) != 0u) != ((v & 0x4000u) != 0u);
            break;
        }
    }

    uint16_t flags = (uint16_t)(*flags_io & (uint16_t)~(FLAG_CF | FLAG_OF));
    if (cf) flags |= FLAG_CF;
    if (of) flags |= FLAG_OF;

    if (op == SH_SHL || op == SH_SHR || op == SH_SAR) {
        flags &= (uint16_t)~(FLAG_PF | FLAG_ZF | FLAG_SF);
        if (v == 0u) flags |= FLAG_ZF;
        if (v & 0x8000u) flags |= FLAG_SF;
        if (cpu_parity8((uint8_t)v)) flags |= FLAG_PF;
    }

    *flags_io = (uint16_t)((flags & FLAGS_WRITABLE) | (*flags_io & FLAGS_KEPT));
    return v;
}

#endif
