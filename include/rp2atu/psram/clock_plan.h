#ifndef RP2ATU_PSRAM_CLOCK_PLAN_H
#define RP2ATU_PSRAM_CLOCK_PLAN_H

#include <stdbool.h>
#include <stdint.h>

/* System clock of the RP2040-Zero board and the SPI bus timing derived from it (the two operating points 200 MHz and
 * 252 MHz). One bus timing per operating point serves both chips (PSRAM and NOR share SCK, MOSI and MISO; the same
 * 1-bit program of rp2atu/psram/spi_prog.h). Pure core (no SDK). Working points measured on the board (both at
 * 1.15 V, clock_plan.c): 200 MHz N 4 d 5, 252 MHz N 5 d 5; input synchronisers on. */

#define RU_CLOCK_PLAN_XOSC_KHZ 12000u
#define RU_CLOCK_PLAN_VCO_MIN_KHZ 750000u
#define RU_CLOCK_PLAN_VCO_MAX_KHZ 1600000u

typedef struct {
    uint32_t sys_hz;
    uint32_t vco_khz;
    unsigned postdiv1, postdiv2;
    /* spi_prog.h parameters: sys clocks per SCK (bus_period, write = read) and the read's `in` bus_sample sys clocks
     * after the rising edge; the MISO input synchroniser on (false) or bypassed (true; port business). */
    unsigned bus_period, bus_sample;
    bool bus_sync_bypass;
    uint32_t bus_sck_hz;    /* SCK = sys / bus_period */
    uint32_t psram_burst;   /* PSRAM burst within the CS budget (ru_psram_spi_burst: a power of two, >= 8, <= 64) */
    unsigned psram_cs_high; /* sys clocks CS stays high between transactions (tCPH), ru_psram_cs_high_clocks */
} ru_clock_plan_t;

#define RU_CLOCK_PLAN_POINTS 2u
/* Operating points: index 0 = 200 MHz, 1 = 252 MHz. */
uint32_t ru_clock_plan_point_khz(unsigned i);    /* 0 for i >= RU_CLOCK_PLAN_POINTS */
int ru_clock_plan_point_index(uint32_t sys_khz); /* -1 = not an operating point */

/* The first PLL setting (highest VCO, then postdiv1 from 7 down, postdiv2 from postdiv1 down) that gives sys_khz
 * exactly - the SDK's check_sys_clock_khz search (refdiv 1). */
bool ru_clock_plan_pll(uint32_t sys_khz, uint32_t *vco_khz, unsigned *postdiv1, unsigned *postdiv2);
/* The plan for an operating point: PLL exact, the bus timing, the PSRAM burst. false (out unchanged) for any other
 * clock or if the burst is not usable by the cache (ru_psram_burst_ok). */
bool ru_clock_plan_make(uint32_t sys_khz, ru_clock_plan_t *out);

#endif
