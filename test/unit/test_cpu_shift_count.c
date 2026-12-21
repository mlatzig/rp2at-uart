/* test/unit/test_cpu_shift_count.c - cpu_shift8/cpu_shift16 vs. a naive one-bit-at-a-time reference.
 *
 * cpu_shift8/16 (cpu_alu.c) reduce a count of 0..255 to an equivalent small value (count % width for
 * ROL/ROR, count % (width+1) for RCL/RCR, min(count, width+1) for SHL/SHR/SAR) before looping, instead of
 * running the loop up to 255 times. This test cross-checks that reduction against a reference that always
 * performs exactly `count` raw single-bit steps, for every shift/rotate op, every count 0..255, every 8-bit
 * value (all 256), a sampled set of 16-bit values (every 257th plus the usual edge values), both CF states
 * and a couple of other-flag-bit patterns - comparing the full flags word, not just CF/OF. Added when this check
 * turned out to be missing.
 *
 * Runtime: naively re-running the full `count`-step loop for every (value, op, flags, count) combination
 * would be O(256) work per count, i.e. ~sum(0..255) per combination - too slow at -O0. Instead, for each
 * (value, op, flags) combination the raw single-bit steps are computed once into a 256-entry array (index k
 * = state after exactly k steps), and every count 0..255 just looks up that array and re-applies the final
 * flags merge - O(256) total per combination instead of O(256*255/2).
 *
 * cpu_shift8/16 compute the result in closed form now; the former single-bit loop lives on as
 * shift_ref.h (ref_shift8/16). The three *_vs_ref tests at the end compare the closed form against it (result and
 * the whole flags word) for counts 0..35 - every 5-bit count plus the reduction limits 8/9/16/17/32/34; the ctest
 * shift_exhaustive does the same for all 65536 16-bit values. */
#include <stdio.h>
#include <string.h>

#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"
#include "shift_ref.h"
#include "test_suites.h"
#include "unity.h"

/* Matches the ModRM-reg-field order documented in cpu_internal.h (shared with cpu_alu.c's own, file-local
 * enum of the same values - not reused directly since that one is private to cpu_alu.c). */
enum { OP_ROL = 0, OP_ROR = 1, OP_RCL = 2, OP_RCR = 3, OP_SHL = 4, OP_SHR = 5, OP_SETMO = 6, OP_SAR = 7 };

/* A couple of other-flag-bit patterns, each tried with CF both clear and set (FLAGS_286_FIXED is ORed in
 * when used, so these literals only carry the writable bits that matter here). */
static const uint16_t FLAG_VARIANTS[] = {
    0x0000u,
    (uint16_t)(FLAG_PF | FLAG_ZF | FLAG_SF | FLAG_AF | FLAG_TF | FLAG_IF | FLAG_DF),
    FLAG_CF,
    (uint16_t)(FLAG_CF | FLAG_PF | FLAG_ZF | FLAG_SF | FLAG_AF | FLAG_TF | FLAG_IF | FLAG_DF),
};
#define NUM_FLAG_VARIANTS (sizeof FLAG_VARIANTS / sizeof FLAG_VARIANTS[0])

static void fail_mismatch8(int op, uint8_t v0, unsigned count, uint8_t ract, uint8_t rnaive,
                            uint16_t fact, uint16_t fnaive)
{
    char msg[160];
    snprintf(msg, sizeof msg, "op=%d v0=0x%02X count=%u: v 0x%02X (actual) != 0x%02X (naive), "
             "flags 0x%04X (actual) != 0x%04X (naive)", op, v0, count, ract, rnaive, fact, fnaive);
    TEST_FAIL_MESSAGE(msg);
}

static void fail_mismatch16(int op, uint16_t v0, unsigned count, uint16_t ract, uint16_t rnaive,
                             uint16_t fact, uint16_t fnaive)
{
    char msg[160];
    snprintf(msg, sizeof msg, "op=%d v0=0x%04X count=%u: v 0x%04X (actual) != 0x%04X (naive), "
             "flags 0x%04X (actual) != 0x%04X (naive)", op, v0, count, ract, rnaive, fact, fnaive);
    TEST_FAIL_MESSAGE(msg);
}

/* One raw single-bit step, independent of cpu_shift8's periodicity reduction - literally the hardware rule
 * for each op, applied exactly once. */
static void naive_step8(int op, uint8_t *v, bool *cf, bool *of)
{
    uint8_t old = *v;
    switch (op) {
    case OP_ROL:
        *cf = (old & 0x80u) != 0u;
        *v = (uint8_t)((old << 1) | (*cf ? 1u : 0u));
        *of = *cf != ((*v & 0x80u) != 0u);
        break;
    case OP_ROR:
        *cf = (old & 0x01u) != 0u;
        *v = (uint8_t)((old >> 1) | (*cf ? 0x80u : 0u));
        *of = ((*v & 0x80u) != 0u) != ((*v & 0x40u) != 0u);
        break;
    case OP_RCL: {
        bool outbit = (old & 0x80u) != 0u;
        *v = (uint8_t)((old << 1) | (*cf ? 1u : 0u));
        *cf = outbit;
        *of = *cf != ((*v & 0x80u) != 0u);
        break;
    }
    case OP_RCR: {
        bool outbit = (old & 0x01u) != 0u;
        *v = (uint8_t)((old >> 1) | (*cf ? 0x80u : 0u));
        *cf = outbit;
        *of = ((*v & 0x80u) != 0u) != ((*v & 0x40u) != 0u);
        break;
    }
    case OP_SHL:
        *cf = (old & 0x80u) != 0u;
        *v = (uint8_t)(old << 1);
        *of = *cf != ((*v & 0x80u) != 0u);
        break;
    case OP_SHR:
        *cf = (old & 0x01u) != 0u;
        *v = (uint8_t)(old >> 1);
        *of = ((*v & 0x80u) != 0u) != ((*v & 0x40u) != 0u);
        break;
    default:   /* OP_SAR: fill with the sign bit instead of 0 */
        *cf = (old & 0x01u) != 0u;
        *v = (uint8_t)((old >> 1) | (old & 0x80u));
        *of = ((*v & 0x80u) != 0u) != ((*v & 0x40u) != 0u);
        break;
    }
}

typedef struct { uint8_t v; bool cf; bool of; } raw8_t;

/* Fills out[0..255] with the state after exactly k raw steps (out[0] = the initial state). */
static void raw_steps8(int op, uint8_t v0, bool cf0, bool of0, raw8_t *out)
{
    out[0].v = v0;
    out[0].cf = cf0;
    out[0].of = of0;
    for (unsigned k = 1; k < 256u; k++) {
        out[k] = out[k - 1];
        naive_step8(op, &out[k].v, &out[k].cf, &out[k].of);
    }
}

/* Same post-loop flags merge as cpu_shift8's tail, applied to an arbitrary (v, cf, of) triple. */
static uint16_t merge_flags8(int op, uint16_t flags0, uint8_t v, bool cf, bool of)
{
    cpu_t tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.flags = flags0;   /* cpu_set_flags keeps the fixed bits of the current flags */
    uint16_t flags = (uint16_t)(flags0 & (uint16_t)~(FLAG_CF | FLAG_OF));
    if (cf) flags |= FLAG_CF;
    if (of) flags |= FLAG_OF;
    if (op == OP_SHL || op == OP_SHR || op == OP_SAR) {
        flags &= (uint16_t)~(FLAG_PF | FLAG_ZF | FLAG_SF);
        if (v == 0u) flags |= FLAG_ZF;
        if (v & 0x80u) flags |= FLAG_SF;
        if (cpu_parity8(v)) flags |= FLAG_PF;
    }
    cpu_set_flags(&tmp, flags);
    return tmp.flags;
}

/* Checks one (op, v0, flags-variant) combination across every count 0..255. */
static void check_shift8(int op, uint8_t v0, uint16_t flags0)
{
    bool cf0 = (flags0 & FLAG_CF) != 0u;
    bool of0 = (flags0 & FLAG_OF) != 0u;
    raw8_t steps[256];
    raw_steps8(op, v0, cf0, of0, steps);

    for (unsigned count = 0; count <= 255u; count++) {
        cpu_t actual;
        memset(&actual, 0, sizeof actual);
        actual.flags = flags0;
        uint8_t ract = cpu_shift8(&actual, op, v0, (uint8_t)count);

        uint8_t rnaive;
        uint16_t fnaive;
        if (count == 0u) {
            rnaive = v0;
            fnaive = flags0;
        } else {
            rnaive = steps[count].v;
            fnaive = merge_flags8(op, flags0, steps[count].v, steps[count].cf, steps[count].of);
        }

        if (ract != rnaive || actual.flags != fnaive)
            fail_mismatch8(op, v0, count, ract, rnaive, actual.flags, fnaive);
    }
}

/* SETMO (undocumented D0-D3 /6): not a "shift one bit at a time" op - any non-zero count forces the result
 * to all-ones in a single step, per cpu_shift8's own special case. Checked directly against that rule
 * instead of through raw_steps8, at a handful of representative counts. */
static void check_setmo8(uint8_t v0, uint16_t flags0)
{
    static const uint8_t counts[] = {0, 1, 2, 7, 255};
    for (size_t i = 0; i < sizeof counts / sizeof counts[0]; i++) {
        uint8_t count = counts[i];
        cpu_t actual;
        memset(&actual, 0, sizeof actual);
        actual.flags = flags0;
        uint8_t ract = cpu_shift8(&actual, OP_SETMO, v0, count);

        uint8_t rnaive;
        uint16_t fnaive;
        if (count == 0u) {
            rnaive = v0;
            fnaive = flags0;
        } else {
            cpu_t tmp;
            memset(&tmp, 0, sizeof tmp);
            tmp.flags = flags0;   /* cpu_set_flags keeps the fixed bits of the current flags */
    tmp.flags = flags0;   /* cpu_set_flags keeps the fixed bits of the current flags */
            uint16_t flags = (uint16_t)(flags0 & (uint16_t)~(FLAG_CF | FLAG_PF | FLAG_ZF | FLAG_SF | FLAG_OF));
            flags |= FLAG_SF;
            if (cpu_parity8(0xFFu))
                flags |= FLAG_PF;
            cpu_set_flags(&tmp, flags);
            rnaive = 0xFFu;
            fnaive = tmp.flags;
        }

        if (ract != rnaive || actual.flags != fnaive)
            fail_mismatch8(OP_SETMO, v0, count, ract, rnaive, actual.flags, fnaive);
    }
}

static void test_shift8_matches_naive_reference(void)
{
    static const int ops[] = {OP_ROL, OP_ROR, OP_RCL, OP_RCR, OP_SHL, OP_SHR, OP_SAR};

    for (unsigned v0 = 0; v0 <= 255u; v0++) {
        for (size_t fv = 0; fv < NUM_FLAG_VARIANTS; fv++) {
            uint16_t flags0 = (uint16_t)(FLAG_VARIANTS[fv] | FLAGS_286_FIXED);
            for (size_t oi = 0; oi < sizeof ops / sizeof ops[0]; oi++)
                check_shift8(ops[oi], (uint8_t)v0, flags0);
            check_setmo8((uint8_t)v0, flags0);
        }
    }
}

/* --- 16-bit: same idea, but values are a fixed sample (every 257th value, 257*255 = 65535 so that covers
 * 0 and 0xFFFF too) plus the usual edge values, instead of all 65536. --- */

static void naive_step16(int op, uint16_t *v, bool *cf, bool *of)
{
    uint16_t old = *v;
    switch (op) {
    case OP_ROL:
        *cf = (old & 0x8000u) != 0u;
        *v = (uint16_t)((old << 1) | (*cf ? 1u : 0u));
        *of = *cf != ((*v & 0x8000u) != 0u);
        break;
    case OP_ROR:
        *cf = (old & 0x0001u) != 0u;
        *v = (uint16_t)((old >> 1) | (*cf ? 0x8000u : 0u));
        *of = ((*v & 0x8000u) != 0u) != ((*v & 0x4000u) != 0u);
        break;
    case OP_RCL: {
        bool outbit = (old & 0x8000u) != 0u;
        *v = (uint16_t)((old << 1) | (*cf ? 1u : 0u));
        *cf = outbit;
        *of = *cf != ((*v & 0x8000u) != 0u);
        break;
    }
    case OP_RCR: {
        bool outbit = (old & 0x0001u) != 0u;
        *v = (uint16_t)((old >> 1) | (*cf ? 0x8000u : 0u));
        *cf = outbit;
        *of = ((*v & 0x8000u) != 0u) != ((*v & 0x4000u) != 0u);
        break;
    }
    case OP_SHL:
        *cf = (old & 0x8000u) != 0u;
        *v = (uint16_t)(old << 1);
        *of = *cf != ((*v & 0x8000u) != 0u);
        break;
    case OP_SHR:
        *cf = (old & 0x0001u) != 0u;
        *v = (uint16_t)(old >> 1);
        *of = ((*v & 0x8000u) != 0u) != ((*v & 0x4000u) != 0u);
        break;
    default:   /* OP_SAR */
        *cf = (old & 0x0001u) != 0u;
        *v = (uint16_t)((old >> 1) | (old & 0x8000u));
        *of = ((*v & 0x8000u) != 0u) != ((*v & 0x4000u) != 0u);
        break;
    }
}

typedef struct { uint16_t v; bool cf; bool of; } raw16_t;

static void raw_steps16(int op, uint16_t v0, bool cf0, bool of0, raw16_t *out)
{
    out[0].v = v0;
    out[0].cf = cf0;
    out[0].of = of0;
    for (unsigned k = 1; k < 256u; k++) {
        out[k] = out[k - 1];
        naive_step16(op, &out[k].v, &out[k].cf, &out[k].of);
    }
}

static uint16_t merge_flags16(int op, uint16_t flags0, uint16_t v, bool cf, bool of)
{
    cpu_t tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.flags = flags0;   /* cpu_set_flags keeps the fixed bits of the current flags */
    uint16_t flags = (uint16_t)(flags0 & (uint16_t)~(FLAG_CF | FLAG_OF));
    if (cf) flags |= FLAG_CF;
    if (of) flags |= FLAG_OF;
    if (op == OP_SHL || op == OP_SHR || op == OP_SAR) {
        flags &= (uint16_t)~(FLAG_PF | FLAG_ZF | FLAG_SF);
        if (v == 0u) flags |= FLAG_ZF;
        if (v & 0x8000u) flags |= FLAG_SF;
        if (cpu_parity8((uint8_t)v)) flags |= FLAG_PF;
    }
    cpu_set_flags(&tmp, flags);
    return tmp.flags;
}

static void check_shift16(int op, uint16_t v0, uint16_t flags0)
{
    bool cf0 = (flags0 & FLAG_CF) != 0u;
    bool of0 = (flags0 & FLAG_OF) != 0u;
    raw16_t steps[256];
    raw_steps16(op, v0, cf0, of0, steps);

    for (unsigned count = 0; count <= 255u; count++) {
        cpu_t actual;
        memset(&actual, 0, sizeof actual);
        actual.flags = flags0;
        uint16_t ract = cpu_shift16(&actual, op, v0, (uint8_t)count);

        uint16_t rnaive;
        uint16_t fnaive;
        if (count == 0u) {
            rnaive = v0;
            fnaive = flags0;
        } else {
            rnaive = steps[count].v;
            fnaive = merge_flags16(op, flags0, steps[count].v, steps[count].cf, steps[count].of);
        }

        if (ract != rnaive || actual.flags != fnaive)
            fail_mismatch16(op, v0, count, ract, rnaive, actual.flags, fnaive);
    }
}

static void check_setmo16(uint16_t v0, uint16_t flags0)
{
    static const uint8_t counts[] = {0, 1, 2, 7, 255};
    for (size_t i = 0; i < sizeof counts / sizeof counts[0]; i++) {
        uint8_t count = counts[i];
        cpu_t actual;
        memset(&actual, 0, sizeof actual);
        actual.flags = flags0;
        uint16_t ract = cpu_shift16(&actual, OP_SETMO, v0, count);

        uint16_t rnaive;
        uint16_t fnaive;
        if (count == 0u) {
            rnaive = v0;
            fnaive = flags0;
        } else {
            cpu_t tmp;
            memset(&tmp, 0, sizeof tmp);
            tmp.flags = flags0;   /* cpu_set_flags keeps the fixed bits of the current flags */
    tmp.flags = flags0;   /* cpu_set_flags keeps the fixed bits of the current flags */
            uint16_t flags = (uint16_t)(flags0 & (uint16_t)~(FLAG_CF | FLAG_PF | FLAG_ZF | FLAG_SF | FLAG_OF));
            flags |= FLAG_SF;
            if (cpu_parity8((uint8_t)0xFFu))
                flags |= FLAG_PF;
            cpu_set_flags(&tmp, flags);
            rnaive = 0xFFFFu;
            fnaive = tmp.flags;
        }

        if (ract != rnaive || actual.flags != fnaive)
            fail_mismatch16(OP_SETMO, v0, count, ract, rnaive, actual.flags, fnaive);
    }
}

/* Every 257th value (257*255 = 65535, so this already lands exactly on 0 and 0xFFFF) plus the usual
 * sign/boundary edge values, deduplicated. */
static size_t collect_sample16_values(uint16_t *out)
{
    size_t n = 0;
    for (uint32_t v = 0; v <= 0xFFFFu; v += 257u)
        out[n++] = (uint16_t)v;

    static const uint16_t edges[] = {0x0000u, 0x0001u, 0x7FFEu, 0x7FFFu, 0x8000u, 0x8001u, 0xFFFEu, 0xFFFFu};
    for (size_t i = 0; i < sizeof edges / sizeof edges[0]; i++) {
        bool dup = false;
        for (size_t j = 0; j < n; j++) {
            if (out[j] == edges[i]) {
                dup = true;
                break;
            }
        }
        if (!dup)
            out[n++] = edges[i];
    }
    return n;
}

static void test_shift16_matches_naive_reference(void)
{
    static const int ops[] = {OP_ROL, OP_ROR, OP_RCL, OP_RCR, OP_SHL, OP_SHR, OP_SAR};
    static uint16_t values[256 + 8];
    size_t n_values = collect_sample16_values(values);

    for (size_t vi = 0; vi < n_values; vi++) {
        uint16_t v0 = values[vi];
        for (size_t fv = 0; fv < NUM_FLAG_VARIANTS; fv++) {
            uint16_t flags0 = (uint16_t)(FLAG_VARIANTS[fv] | FLAGS_286_FIXED);
            for (size_t oi = 0; oi < sizeof ops / sizeof ops[0]; oi++)
                check_shift16(ops[oi], v0, flags0);
            check_setmo16(v0, flags0);
        }
    }
}

/* --- closed form vs. the former loop (shift_ref.h) --- */

/* The four flag patterns: none, CF|OF, the result flags + AF, and everything writable that matters. */
static const uint16_t REF_FLAG_PATTERNS[] = {
    0x0000u,
    (uint16_t)(FLAG_CF | FLAG_OF),
    (uint16_t)(FLAG_PF | FLAG_ZF | FLAG_SF | FLAG_AF),
    (uint16_t)(FLAG_CF | FLAG_OF | FLAG_PF | FLAG_ZF | FLAG_SF | FLAG_AF | FLAG_TF | FLAG_IF | FLAG_DF),
};
#define NUM_REF_FLAG_PATTERNS (sizeof REF_FLAG_PATTERNS / sizeof REF_FLAG_PATTERNS[0])
#define REF_MAX_COUNT 35u

static void check_vs_ref8(uint8_t v0)
{
    for (int op = 0; op < 8; op++) {
        for (size_t fp = 0; fp < NUM_REF_FLAG_PATTERNS; fp++) {
            uint16_t flags0 = (uint16_t)(REF_FLAG_PATTERNS[fp] | FLAGS_286_FIXED);
            for (unsigned count = 0; count <= REF_MAX_COUNT; count++) {
                cpu_t actual;
                memset(&actual, 0, sizeof actual);
                actual.flags = flags0;
                uint8_t ract = cpu_shift8(&actual, op, v0, (uint8_t)count);
                uint16_t fref = flags0;
                uint8_t rref = ref_shift8(op, v0, count, &fref);
                if (ract != rref || actual.flags != fref)
                    fail_mismatch8(op, v0, count, ract, rref, actual.flags, fref);
            }
        }
    }
}

static void check_vs_ref16(uint16_t v0)
{
    for (int op = 0; op < 8; op++) {
        for (size_t fp = 0; fp < NUM_REF_FLAG_PATTERNS; fp++) {
            uint16_t flags0 = (uint16_t)(REF_FLAG_PATTERNS[fp] | FLAGS_286_FIXED);
            for (unsigned count = 0; count <= REF_MAX_COUNT; count++) {
                cpu_t actual;
                memset(&actual, 0, sizeof actual);
                actual.flags = flags0;
                uint16_t ract = cpu_shift16(&actual, op, v0, (uint8_t)count);
                uint16_t fref = flags0;
                uint16_t rref = ref_shift16(op, v0, count, &fref);
                if (ract != rref || actual.flags != fref)
                    fail_mismatch16(op, v0, count, ract, rref, actual.flags, fref);
            }
        }
    }
}

/* All 256 values x 8 ops (SETMO included) x counts 0..35 x 4 flag patterns. */
static void test_shift8_all_values_counts_0_35_vs_ref(void)
{
    for (unsigned v0 = 0; v0 <= 255u; v0++)
        check_vs_ref8((uint8_t)v0);
}

/* Every third 16-bit value plus the sign/boundary edges, otherwise as above (all values: ctest shift_exhaustive). */
static void test_shift16_dense_counts_0_35_vs_ref(void)
{
    for (uint32_t v0 = 0; v0 <= 0xFFFFu; v0 += 3u)
        check_vs_ref16((uint16_t)v0);
    static const uint16_t edges[] = {0x0001u, 0x7FFFu, 0x8000u, 0x8001u, 0xC000u, 0x4000u, 0xFFFEu, 0xFFFFu};
    for (size_t i = 0; i < sizeof edges / sizeof edges[0]; i++)
        check_vs_ref16(edges[i]);
}

/* Flags outside the set an op may write stay untouched: count 0 leaves value and every flag bit (also IOPL/NT, the
 * protected-mode pattern 7000h); rotates change CF/OF only; shifts leave AF/TF/IF/DF/IOPL/NT; SETMO as before. */
static void test_shift_flags_outside_set_untouched(void)
{
    static const uint16_t patterns[] = {
        (uint16_t)(0x7000u | FLAGS_286_FIXED),
        (uint16_t)(0x7000u | FLAGS_286_FIXED | FLAG_AF | FLAG_TF | FLAG_IF | FLAG_DF | FLAG_PF | FLAG_ZF | FLAG_SF),
        (uint16_t)(0x7000u | FLAGS_286_FIXED | FLAG_CF | FLAG_OF | FLAG_AF | FLAG_TF | FLAG_IF | FLAG_DF),
    };
    const uint16_t rot_keep = (uint16_t)~(FLAG_CF | FLAG_OF);
    const uint16_t shift_keep = (uint16_t)(0x7000u | FLAGS_286_FIXED | FLAG_AF | FLAG_TF | FLAG_IF | FLAG_DF);
    static const uint16_t values[] = {0x0000u, 0x0001u, 0x5A5Au, 0x8000u, 0xA5C3u, 0xFFFFu};
    for (size_t pi = 0; pi < sizeof patterns / sizeof patterns[0]; pi++) {
        uint16_t f0 = patterns[pi];
        for (size_t vi = 0; vi < sizeof values / sizeof values[0]; vi++) {
            uint16_t v = values[vi];
            for (int op = 0; op < 8; op++) {
                cpu_t c;
                memset(&c, 0, sizeof c);
                c.flags = f0;
                TEST_ASSERT_EQUAL_HEX16(v, cpu_shift16(&c, op, v, 0u));
                TEST_ASSERT_EQUAL_HEX16(f0, c.flags);
                c.flags = f0;
                TEST_ASSERT_EQUAL_HEX8((uint8_t)v, cpu_shift8(&c, op, (uint8_t)v, 0u));
                TEST_ASSERT_EQUAL_HEX16(f0, c.flags);
                for (unsigned count = 1; count <= REF_MAX_COUNT; count++) {
                    c.flags = f0;
                    (void)cpu_shift16(&c, op, v, (uint8_t)count);
                    uint16_t f16 = c.flags;
                    c.flags = f0;
                    (void)cpu_shift8(&c, op, (uint8_t)v, (uint8_t)count);
                    uint16_t f8 = c.flags;
                    if (op <= 3) {   /* ROL/ROR/RCL/RCR */
                        TEST_ASSERT_EQUAL_HEX16(f0 & rot_keep, f16 & rot_keep);
                        TEST_ASSERT_EQUAL_HEX16(f0 & rot_keep, f8 & rot_keep);
                    } else if (op == 6) {   /* SETMO: fixed result flags, CF = OF = ZF = 0, SF = 1, PF = 1 */
                        uint16_t want = (uint16_t)((f0 & (uint16_t)~(FLAG_CF | FLAG_PF | FLAG_ZF | FLAG_SF | FLAG_OF)) |
                                                   FLAG_SF | FLAG_PF);
                        TEST_ASSERT_EQUAL_HEX16(want, f16);
                        TEST_ASSERT_EQUAL_HEX16(want, f8);
                    } else {   /* SHL/SHR/SAR */
                        TEST_ASSERT_EQUAL_HEX16(f0 & shift_keep, f16 & shift_keep);
                        TEST_ASSERT_EQUAL_HEX16(f0 & shift_keep, f8 & shift_keep);
                    }
                }
            }
        }
    }
}

void run_cpu_shift_count_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_shift8_matches_naive_reference);
    RUN_TEST(test_shift16_matches_naive_reference);
    RUN_TEST(test_shift8_all_values_counts_0_35_vs_ref);
    RUN_TEST(test_shift16_dense_counts_0_35_vs_ref);
    RUN_TEST(test_shift_flags_outside_set_untouched);
}
