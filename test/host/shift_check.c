/* shift_check.c - ctest shift_exhaustive: the closed-form cpu_shift8/cpu_shift16 (cpu_alu.c, linked from
 * rp2atu_core_opt at -O2) against the former single-bit loop (test/unit/shift_ref.h) for every 8-bit and every 16-bit
 * value x all 8 ops (SETMO included) x counts 0..35 (every 5-bit count the 286 callers pass, plus the reduction limits
 * 8/9/16/17/32/34) x 4 flag patterns. Compares the result and the whole flags word; prints the first 10 mismatches
 * and "shift_check: N cases, M mismatches"; exit code 0 only without a mismatch. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"
#include "shift_ref.h"

#define MAX_COUNT 35u
#define MAX_PRINT 10u

static uint8_t rd8(void *ctx, uint32_t a) { (void)ctx; (void)a; return 0xFFu; }
static uint16_t rd16(void *ctx, uint32_t a) { (void)ctx; (void)a; return 0xFFFFu; }
static void wr8(void *ctx, uint32_t a, uint8_t v) { (void)ctx; (void)a; (void)v; }
static void wr16(void *ctx, uint32_t a, uint16_t v) { (void)ctx; (void)a; (void)v; }
static uint8_t in8(void *ctx, uint16_t p) { (void)ctx; (void)p; return 0xFFu; }
static void out8(void *ctx, uint16_t p, uint8_t v) { (void)ctx; (void)p; (void)v; }
static uint16_t in16(void *ctx, uint16_t p) { (void)ctx; (void)p; return 0xFFFFu; }
static void out16(void *ctx, uint16_t p, uint16_t v) { (void)ctx; (void)p; (void)v; }
static uint8_t inta(void *ctx) { (void)ctx; return 0u; }

static const cpu_bus_t BUS = {NULL, rd8, wr8, rd16, wr16, in8, out8, in16, out16, inta, NULL, NULL};

static const uint16_t FLAG_PATTERNS[] = {
    0x0000u,
    (uint16_t)(FLAG_CF | FLAG_OF),
    (uint16_t)(FLAG_PF | FLAG_ZF | FLAG_SF | FLAG_AF),
    (uint16_t)(FLAG_CF | FLAG_OF | FLAG_PF | FLAG_ZF | FLAG_SF | FLAG_AF | FLAG_TF | FLAG_IF | FLAG_DF),
};
#define NUM_PATTERNS (sizeof FLAG_PATTERNS / sizeof FLAG_PATTERNS[0])

static cpu_t cpu;
static unsigned long cases, mismatches;

static void report(unsigned w, int op, unsigned v, unsigned count, uint16_t f0, unsigned r_act, unsigned r_ref,
                   uint16_t f_act, uint16_t f_ref)
{
    mismatches++;
    if (mismatches <= MAX_PRINT)
        printf("mismatch w=%u op=%d v=0x%04X count=%u flags_in=0x%04X: result 0x%04X (closed) != 0x%04X (ref), "
               "flags 0x%04X (closed) != 0x%04X (ref)\n",
               w, op, v, count, f0, r_act, r_ref, f_act, f_ref);
}

int main(void)
{
    cpu_init(&cpu, &BUS);

    for (size_t p = 0; p < NUM_PATTERNS; p++) {
        const uint16_t f0 = (uint16_t)(FLAG_PATTERNS[p] | FLAGS_286_FIXED);
        for (int op = 0; op < 8; op++) {
            for (unsigned count = 0; count <= MAX_COUNT; count++) {
                for (unsigned v = 0; v <= 0xFFu; v++) {
                    cpu.flags = f0;
                    uint8_t r_act = cpu_shift8(&cpu, op, (uint8_t)v, (uint8_t)count);
                    uint16_t f_ref = f0;
                    uint8_t r_ref = ref_shift8(op, (uint8_t)v, count, &f_ref);
                    cases++;
                    if (r_act != r_ref || cpu.flags != f_ref)
                        report(8u, op, v, count, f0, r_act, r_ref, cpu.flags, f_ref);
                }
                for (unsigned v = 0; v <= 0xFFFFu; v++) {
                    cpu.flags = f0;
                    uint16_t r_act = cpu_shift16(&cpu, op, (uint16_t)v, (uint8_t)count);
                    uint16_t f_ref = f0;
                    uint16_t r_ref = ref_shift16(op, (uint16_t)v, count, &f_ref);
                    cases++;
                    if (r_act != r_ref || cpu.flags != f_ref)
                        report(16u, op, v, count, f0, r_act, r_ref, cpu.flags, f_ref);
                }
            }
        }
    }

    printf("shift_check: %lu cases, %lu mismatches\n", cases, mismatches);
    return mismatches == 0u ? 0 : 1;
}
