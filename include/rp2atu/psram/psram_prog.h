#ifndef RP2ATU_PSRAM_PROG_H
#define RP2ATU_PSRAM_PROG_H

#include <stdbool.h>
#include <stdint.h>

/* The QPI PSRAM's PIO program with sys-clock resolution (RP2040 PIO). The state machine
 * runs at clkdiv 1 and every SCK phase is a run of instructions with delays, so the SCK period may be any number of
 * sys clocks and the read sample (`in pins, 4`) may sit at any sys clock of it. Same transaction protocol as
 * psram_cmd.h. Pure core: the instruction words are encoded here; the port loads them with pio_add_program (relocation
 * adds the load offset to the JMP targets, which are relative to the program start here).
 *
 * Side-set layout (explicit, not optional; the port configures the side-set pins accordingly):
 *   cs_in_program = false: 1 side-set bit  = SCK (instruction bit 12), 4 delay bits (0..15), CS is driven by software.
 *   cs_in_program = true : 2 side-set bits = SCK (bit 12 = side value bit 1, pin base + 1 = GP2) and CS (bit 11 = side
 *                          value bit 0, pin base = GP1), 3 delay bits (0..7). CS is high on the instruction that waits
 *                          for the next transaction (`out x, 8`; the side-set of a stalled instruction is applied at
 *                          once, so CS is high while idle) and low on all others - the next one (`out y, 8`) pulls it
 *                          down once the header is in the OSR. */

#define RU_PSRAM_PROG_MAX 32u          /* a whole RP2040 PIO instruction memory */
#define RU_PSRAM_PROG_PERIOD_MIN 4u
#define RU_PSRAM_PROG_PERIOD_MAX_1 32u /* one phase is at most 16 sys clocks (delay 15) */
#define RU_PSRAM_PROG_PERIOD_MAX_2 16u /* one phase is at most 8 sys clocks (delay 7) */

typedef struct {
    unsigned wr_period; /* sys clocks per SCK while command, address and write data go out */
    unsigned rd_period; /* sys clocks per SCK while the nibbles come in */
    unsigned sample;    /* the read's `in` runs `sample` sys clocks after the rising SCK edge of its clock,
                         * 0 .. 2 * rd_period - 1; from rd_period on one extra clock without a sample comes first */
    bool cs_in_program; /* side-set layout, see above */
    unsigned cs_high;   /* cs_in_program only: sys clocks CS stays high between transactions (1..8, 0 = 1); instruction 0 gets
                         * delay cs_high - 1 (the delay runs after the stall, CS stays high); see ru_psram_cs_high_clocks */
} ru_psram_prog_params_t;

typedef struct {
    uint16_t ins[RU_PSRAM_PROG_MAX];
    uint8_t len;
} ru_psram_prog_t;

/* The high phase of an SCK period (the low phase is the rest, so low >= high). */
static inline unsigned ru_psram_prog_high(unsigned period)
{
    return period / 2u;
}
/* Largest period of a side-set layout (32 or 16). */
unsigned ru_psram_prog_period_max(bool cs_in_program);
/* Builds the program; false (out unchanged) for a period outside 4..max, sample >= 2 * rd_period or more than
 * RU_PSRAM_PROG_MAX instructions. */
bool ru_psram_prog_build(const ru_psram_prog_params_t *p, ru_psram_prog_t *out);
/* The longest run of zero entries in err[0..n-1]: its first index in *first, its length in *len (0 = none); of equally
 * long runs the earliest. (Evaluation of a margin sweep.) */
void ru_psram_prog_window(const uint32_t *err, unsigned n, unsigned *first, unsigned *len);

#endif
