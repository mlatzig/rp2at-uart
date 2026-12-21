/* clock_plan.c - see rp2atu/psram/clock_plan.h. */
#include "rp2atu/psram/clock_plan.h"

#include <string.h>

#include "rp2atu/psram/psram_cmd.h"
#include "rp2atu/psram/psram_prog.h"

/* The operating points are 200 MHz (index 0) and 252 MHz (index 1); the 125 MHz values below are earlier
 * measurements, kept for comparison. */
/* Operating timing (index = ru_clock_plan_point_index), from a board measurement (bench p margin). Rule: the fastest read period without RX FIFO stalls (the CPU loop
 * keeps up; a faster SCK only stalls and gains nothing), the widest window there, the sample in its middle, and the
 * next faster step still passing. 200 MHz: N 7 = 28.6 MHz, synchronisers on, window d 1..7 -> d 4 (N 6: d 2..6,
 * limit N 5 = 40 MHz: d 2..3, N 4 fails); 125 MHz: N 7 = 17.9 MHz, on, window d 1..7 -> d 4 (N 6: d 2..6, N 5: d 2..3,
 * N 4 only bypassed d 1). Writes pass up to N 4 at both clocks; the write period stays = the read period. */
/* NOR (board measurement, bench n margin, QPI 4-4-4 EBh), same rule:
 * 200 MHz: N 6 = 33.3 MHz, synchronisers on, window d 3..7 -> d 5 (N 7: d 2..7, N 5 = 40 MHz: d 2..4 with RX FIFO
 * stalls, N 4 fails); 125 MHz: N 6 = 20.8 MHz, on, window d 2..7 -> d 5 (the lower edge is the timing edge that moves
 * with the clock, d 7 the last slot at both clocks; N 5: d 2..4 with stalls). Programs pass up to N 4 at both clocks;
 * write period = read period. The read loop needs about 11 sys clocks per byte: N 5 (10 per byte) stalls. */
typedef struct {
    uint32_t sys_khz;
    uint8_t period, sample;
    bool bypass;
    uint8_t nor_period, nor_sample;
    bool nor_bypass;
} point_t;
static const point_t normal_points[RU_CLOCK_PLAN_POINTS] = {
    {200000u, 7u, 4u, false, 6u, 5u, false},
    /* 252 MHz, 1.15 V: measured U0 Task 5 (`p margin`, sync on): read N 7 window d 2..8, N 8 d 2..9, N 9 d 1..9, RX
     * stalls only at N 6; writes 0 errors N 4..9. Working point N 8 = 31.5 MHz, sample 5 (middle of d 2..9), write
     * period = read period; `p test 8` 0 errors, 12.44 / 11.26 MB/s. NOR N 8 = 31.5 MHz, sample 5 (`n bus 100` 0
     * errors, 10.47 MB/s). */
    {252000u, 8u, 5u, false, 8u, 5u, false},
};
/* Safe level (U2 Task 2), same index. PSRAM measured on the board (bench `p margin 64`, `p margin write`):
 * 252 MHz N 16 = 15.75 MHz, sync on, read window d 0..13 -> d 7, writes
 * 0 errors; 200 MHz N 14 = 14.29 MHz, sync on, window d 0..11 -> d 6, writes 0 errors (N 16 is the 2-bit layout's
 * longest period, RU_PSRAM_PROG_PERIOD_MAX_2). NOR: twice the normal period (252 MHz N 16 = 15.75 MHz, 200 MHz N 12 =
 * 16.67 MHz), sync on, sample in the middle of the window measured on the board (bench `n use N d` + `n bus`, CRC
 * against a reference read at normal timing): 252 MHz N 16 window d 7..13
 * (d 14/15 read wrong data) -> d 11 (a slot late of the centre 10: slow edges and long wires delay the data); 200 MHz
 * N 12 window d 5..10 (d 11 fails) -> d 8 (centre 7.5, rounded late). `n bus 100` 0 errors, `n speed` 5.83 / 5.91 MB/s
 * at safe. */
static const point_t safe_points[RU_CLOCK_PLAN_POINTS] = {
    {200000u, 14u, 6u, false, 12u, 8u, false},
    {252000u, 16u, 7u, false, 16u, 11u, false},
};

uint32_t ru_clock_plan_point_khz(unsigned i)
{
    return i < RU_CLOCK_PLAN_POINTS ? normal_points[i].sys_khz : 0u;
}

int ru_clock_plan_point_index(uint32_t sys_khz)
{
    for (unsigned i = 0; i < RU_CLOCK_PLAN_POINTS; i++)
        if (normal_points[i].sys_khz == sys_khz)
            return (int)i;
    return -1;
}

bool ru_clock_plan_pll(uint32_t sys_khz, uint32_t *vco_khz, unsigned *postdiv1, unsigned *postdiv2)
{
    for (unsigned fbdiv = 320u; fbdiv >= 16u; fbdiv--) {
        uint32_t vco = fbdiv * RU_CLOCK_PLAN_XOSC_KHZ;
        if (vco < RU_CLOCK_PLAN_VCO_MIN_KHZ || vco > RU_CLOCK_PLAN_VCO_MAX_KHZ)
            continue;
        for (unsigned pd1 = 7u; pd1 >= 1u; pd1--) {
            for (unsigned pd2 = pd1; pd2 >= 1u; pd2--) {
                if (vco % (pd1 * pd2) == 0u && vco / (pd1 * pd2) == sys_khz) {
                    *vco_khz = vco;
                    *postdiv1 = pd1;
                    *postdiv2 = pd2;
                    return true;
                }
            }
        }
    }
    return false;
}

bool ru_clock_plan_make(uint32_t sys_khz, ru_clock_plan_t *out)
{
    return ru_clock_plan_make_level(sys_khz, RU_QSPI_NORMAL, out);
}

bool ru_clock_plan_make_level(uint32_t sys_khz, ru_qspi_level_t level, ru_clock_plan_t *out)
{
    int pt = ru_clock_plan_point_index(sys_khz);
    if (pt < 0 || (level != RU_QSPI_NORMAL && level != RU_QSPI_SAFE))
        return false;
    const point_t *points = level == RU_QSPI_SAFE ? safe_points : normal_points;
    ru_clock_plan_t p;
    memset(&p, 0, sizeof p);
    if (!ru_clock_plan_pll(sys_khz, &p.vco_khz, &p.postdiv1, &p.postdiv2))
        return false;
    p.sys_hz = sys_khz * 1000u;
    p.psram_period = points[pt].period;
    p.psram_wr_period = points[pt].period;
    p.psram_sample = points[pt].sample;
    p.psram_sync_bypass = points[pt].bypass;
    p.psram_sck_hz = p.sys_hz / p.psram_period;
    p.psram_burst = ru_psram_max_burst_periods(p.sys_hz, p.psram_wr_period, p.psram_period);
    p.psram_test_burst = ru_psram_pow2_burst(p.psram_burst);
    p.psram_cs_high = ru_psram_cs_high_clocks(p.sys_hz);
    p.nor_period = points[pt].nor_period;
    p.nor_sample = points[pt].nor_sample;
    p.nor_sync_bypass = points[pt].nor_bypass;
    p.nor_sck_hz = p.sys_hz / p.nor_period;
    if (p.psram_burst < 32u)
        return false; /* the cache lines need 32-byte bursts */
    *out = p;
    return true;
}
