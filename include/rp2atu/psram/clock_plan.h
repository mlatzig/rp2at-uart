#ifndef RP2ATU_PSRAM_CLOCK_PLAN_H
#define RP2ATU_PSRAM_CLOCK_PLAN_H

#include <stdbool.h>
#include <stdint.h>

/* System clock of the RP2040-Zero board and the PSRAM timing derived from it (the two operating
 * points 200 MHz and 252 MHz). Pure core (no SDK).
 * Operating points measured on the board (U0 task 5, both at 1.15 V): 200 MHz PSRAM N 7 d 4 / NOR N 6 d 5;
 * 252 MHz PSRAM N 8 d 5 / NOR N 8 d 5; sample slot and synchronisers on (clock_plan.c). */

#define RU_CLOCK_PLAN_XOSC_KHZ 12000u
#define RU_CLOCK_PLAN_VCO_MIN_KHZ 750000u
#define RU_CLOCK_PLAN_VCO_MAX_KHZ 1600000u

typedef struct {
    uint32_t sys_hz;
    uint32_t vco_khz;
    unsigned postdiv1, postdiv2;
    /* psram_prog.h parameters: sys clocks per SCK while the header and write data go out (psram_wr_period) and while
     * the nibbles come in (psram_period); the read's `in` runs psram_sample sys clocks after the rising edge; the SIO
     * input synchronisers on (false) or bypassed (true; port business). */
    unsigned psram_period, psram_wr_period, psram_sample;
    bool psram_sync_bypass;
    uint32_t psram_sck_hz; /* read SCK = sys / psram_period */
    uint32_t psram_burst;  /* longest burst within the CS budget (<= RU_PSRAM_MAX_XFER, >= 32) */
    uint32_t psram_test_burst; /* largest power of two <= psram_burst (<= 64): the burst of the memory test (psram_test.h) */
    unsigned psram_cs_high; /* sys clocks CS stays high between transactions (tCPH), ru_psram_cs_high_clocks */
    /* NOR on the same bus: the same program in its 1-bit side-set layout (psram_prog.h, cs_in_program false)
     * with period nor_period (write = read) and sample nor_sample; synchronisers on (false) or bypassed. Working
     * point measured on the board: N 6, d 5, on at both clocks (clock_plan.c). */
    unsigned nor_period, nor_sample;
    bool nor_sync_bypass;
    uint32_t nor_sck_hz;
} ru_clock_plan_t;

/* QSPI timing level (rp2at-uart U2): normal = the measured operating timing above; safe = about half the SCK for
 * PSRAM and NOR (plugged-together set-ups, long wires) - PSRAM measured (U2 Task 2, bench `p margin`), NOR = twice the
 * normal period with the sample slot scaled (clock_plan.c). The firmware picks the level from the build option
 * RP2ATU_QSPI_SPEED (rp2atu/qspi_level.h). */
typedef enum {
    RU_QSPI_NORMAL = 0,
    RU_QSPI_SAFE = 1,
} ru_qspi_level_t;

#define RU_CLOCK_PLAN_POINTS 2u
/* Operating points: index 0 = 200 MHz, 1 = 252 MHz. */
uint32_t ru_clock_plan_point_khz(unsigned i);    /* 0 for i >= RU_CLOCK_PLAN_POINTS */
int ru_clock_plan_point_index(uint32_t sys_khz); /* -1 = not an operating point */

/* The first PLL setting (highest VCO, then postdiv1 from 7 down, postdiv2 from postdiv1 down) that gives sys_khz
 * exactly - the SDK's check_sys_clock_khz search (refdiv 1). */
bool ru_clock_plan_pll(uint32_t sys_khz, uint32_t *vco_khz, unsigned *postdiv1, unsigned *postdiv2);
/* The plan for an operating point: PLL exact, PSRAM start timing, 32-byte bursts within the CS budget. false (out
 * unchanged) for any other clock or if the burst is below 32 bytes. */
bool ru_clock_plan_make(uint32_t sys_khz, ru_clock_plan_t *out);
/* The same with the PSRAM and NOR timing of `level` (RU_QSPI_NORMAL = ru_clock_plan_make). false (out unchanged) as
 * above or for an unknown level. */
bool ru_clock_plan_make_level(uint32_t sys_khz, ru_qspi_level_t level, ru_clock_plan_t *out);

#endif
