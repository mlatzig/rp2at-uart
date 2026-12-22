/* clock_plan.c - see rp2atu/psram/clock_plan.h. */
#include "rp2atu/psram/clock_plan.h"

#include <string.h>

#include "rp2atu/psram/psram_cmd.h"

/* Bus timing per operating point (index = ru_clock_plan_point_index), measured on the board with the 1-bit program
 * (sample sweep over d, 8-MB pattern and soak on the PSRAM, CRC against a reference read on the NOR):
 * 252 MHz: N 5 = 50.4 MHz, sample d 5, synchronisers on; PSRAM 4.40 / 4.33 MB/s, NOR read 5.23 MB/s.
 * 200 MHz: N 4 = 50 MHz, sample d 5, synchronisers on.
 * The SCK stays at about 50 MHz: a 32-byte cache line then fits one PSRAM transaction within the CS budget. */
typedef struct {
    uint32_t sys_khz;
    uint8_t period, sample;
    bool bypass;
} point_t;
static const point_t points[RU_CLOCK_PLAN_POINTS] = {
    {200000u, 4u, 5u, false},
    {252000u, 5u, 5u, false},
};

uint32_t ru_clock_plan_point_khz(unsigned i)
{
    return i < RU_CLOCK_PLAN_POINTS ? points[i].sys_khz : 0u;
}

int ru_clock_plan_point_index(uint32_t sys_khz)
{
    for (unsigned i = 0; i < RU_CLOCK_PLAN_POINTS; i++)
        if (points[i].sys_khz == sys_khz)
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
    int pt = ru_clock_plan_point_index(sys_khz);
    if (pt < 0)
        return false;
    ru_clock_plan_t p;
    memset(&p, 0, sizeof p);
    if (!ru_clock_plan_pll(sys_khz, &p.vco_khz, &p.postdiv1, &p.postdiv2))
        return false;
    p.sys_hz = sys_khz * 1000u;
    p.bus_period = points[pt].period;
    p.bus_sample = points[pt].sample;
    p.bus_sync_bypass = points[pt].bypass;
    p.bus_sck_hz = p.sys_hz / p.bus_period;
    p.psram_burst = ru_psram_spi_burst(p.sys_hz, p.bus_period);
    p.psram_cs_high = ru_psram_cs_high_clocks(p.sys_hz);
    if (!ru_psram_burst_ok(p.psram_burst))
        return false;
    *out = p;
    return true;
}
