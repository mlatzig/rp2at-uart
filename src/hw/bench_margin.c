/* bench_margin.c - the PSRAM read sweep of the 1-bit bus program and the throughput / CS-low checks of the bench
 * (p margin, p speed, the tCEM guard); see bench_psram.h. The sweep only reloads the bus program between the passes:
 * the chip keeps its contents, so every pass compares against data written once at a slow timing. Useful for boards
 * with long or breadboard wiring: the table shows how wide the error-free window of sample slots is at each SCK. */
#include <stdio.h>
#include <string.h>

#include "rp2atu/port/bench_psram.h"
#include "rp2atu/port/psram_port.h"
#include "rp2atu/port/spi_bus.h"
#include "hardware/clocks.h"
#include "pico/stdlib.h"
#include "rp2atu/psram/psram_cmd.h"
#include "rp2atu/psram/psram_scan.h"
#include "rp2atu/psram/spi_prog.h"

#define WRITE_PERIOD 12u /* the slow timing the sweep writes with (a write does not sample) */

static uint32_t seed_next = 0x4D300000u;

static void mhz(uint32_t hz, char *b, size_t n)
{
    snprintf(b, n, "%lu.%02lu", (unsigned long)(hz / 1000000u), (unsigned long)(hz / 10000u % 100u));
}

bool bench_margin_psram(uint32_t kb, const unsigned *ns, unsigned nn)
{
    ru_bus_cfg_t keep, c = {WRITE_PERIOD, 0u, false};
    bench_bus_cfg(&keep);
    const uint32_t bytes = kb * 1024u, sys = clock_get_hz(clk_sys);
    uint8_t buf[RU_PSRAM_MAX_XFER];
    ru_psram_scan_t s;
    bool ok = bench_bus_use(&c), all = true;
    uint32_t burst = bench_psram_burst();
    ru_psram_scan_init(&s, seed_next++);
    for (uint32_t a = 0; a < bytes && ok; a += burst) {
        ru_psram_scan_fill(&s, buf, a, burst);
        ok = ru_pp_write(a, buf, burst);
    }
    bench_tick_start();
    bench_win_reset();
    printf("read margin: %lu KB written at N %u; per slot d: wrong bytes ('s' = RX FIFO stalls)\n", (unsigned long)kb,
           WRITE_PERIOD);
    for (unsigned k = 0; k < nn && ok; k++) {
        for (unsigned sy = 0; sy < 2u && ok; sy++) {
            uint32_t err[2u * RU_SPI_PROG_PERIOD_MAX];
            char f[16];
            mhz(sys / ns[k], f, sizeof f);
            printf("N %2u (%s MHz) sync %-6s:", ns[k], f, sy ? "bypass" : "on");
            for (unsigned d = 0; d < 2u * ns[k] && ok; d++) {
                c.period = ns[k];
                c.sample = d;
                c.sync_bypass = sy != 0u;
                burst = bench_bus_use(&c) ? bench_psram_burst() : 0u;
                if (burst == 0u) {
                    err[d] = 0xFFFFFFFFu;
                    printf(" -");
                    continue;
                }
                ru_psram_scan_t r;
                ru_psram_scan_init(&r, s.seed);
                const uint32_t st0 = ru_bus_rx_stalls;
                for (uint32_t a = 0; a < bytes && ok; a += burst) {
                    ok = bench_ps_read(a, buf, burst);
                    ru_psram_scan_check(&r, a, buf, burst);
                }
                err[d] = r.errors;
                printf(" %lu%s", (unsigned long)r.errors, ru_bus_rx_stalls != st0 ? "s" : "");
            }
            unsigned first, len;
            ru_spi_prog_window(err, 2u * ns[k], &first, &len);
            if (len == 0u) {
                printf("  -> no window\n");
                all = false;
            } else {
                printf("  -> window d %u..%u (%u)\n", first, first + len - 1u, len);
            }
        }
    }
    bench_tick_stop();
    (void)bench_bus_use(&keep);
    if (!ok)
        printf("transfer refused\n");
    return ok && all;
}

static bool cs_low(uint32_t burst, uint32_t *ns_r, uint32_t *ns_w)
{
    static uint8_t buf[RU_PSRAM_MAX_XFER];
    const uint32_t sys = clock_get_hz(clk_sys);
    uint32_t max_r = 0, max_w = 0;
    bool ok = true;
    memset(buf, 0x5A, sizeof buf);
    bench_tick_start();
    for (uint32_t i = 0; i < 1024u && ok; i++) {
        const uint32_t a = i * 4096u; /* page aligned: any burst <= RU_PSRAM_MAX_XFER fits */
        ok = ru_pp_read(a, buf, burst);
        max_r = ru_bus_cycles > max_r ? ru_bus_cycles : max_r;
        ok = ok && ru_pp_write(a, buf, burst);
        max_w = ru_bus_cycles > max_w ? ru_bus_cycles : max_w;
    }
    bench_tick_stop();
    *ns_r = (uint32_t)((uint64_t)max_r * 1000000000u / sys);
    *ns_w = (uint32_t)((uint64_t)max_w * 1000000000u / sys);
    return ok;
}

bool bench_tcem_guard(uint32_t burst)
{
    uint32_t r, w;
    if (!cs_low(burst, &r, &w))
        return false;
    printf("longest of 1024 transactions at burst %lu B (CS low to CS high, interrupts off): read %lu.%03lu us, write "
           "%lu.%03lu us (budget %lu.%03lu us, tCEM %lu us)\n",
           (unsigned long)burst, (unsigned long)(r / 1000u), (unsigned long)(r % 1000u), (unsigned long)(w / 1000u),
           (unsigned long)(w % 1000u), (unsigned long)(RU_PSRAM_TCEM_BUDGET_NS / 1000u),
           (unsigned long)(RU_PSRAM_TCEM_BUDGET_NS % 1000u), (unsigned long)(RU_PSRAM_TCEM_NS / 1000u));
    return r <= RU_PSRAM_TCEM_BUDGET_NS && w <= RU_PSRAM_TCEM_BUDGET_NS;
}

/* 1 MB read and written in bursts of the bench timing (CPU <-> PIO FIFO, interrupts off per transaction), MB/s; then
 * the CS low guard at that burst. */
bool bench_speed(void)
{
    static uint8_t buf[RU_PSRAM_MAX_XFER];
    const uint32_t bytes = 1024u * 1024u, burst = bench_psram_burst();
    if (burst == 0u)
        return false;
    memset(buf, 0xA5, sizeof buf);
    uint32_t t0 = time_us_32();
    for (uint32_t a = 0; a < bytes; a += burst)
        if (!ru_pp_write(a, buf, burst))
            return false;
    const uint32_t tw = time_us_32() - t0;
    t0 = time_us_32();
    for (uint32_t a = 0; a < bytes; a += burst)
        if (!ru_pp_read(a, buf, burst))
            return false;
    const uint32_t tr = time_us_32() - t0;
    printf("speed: burst %lu B, write %lu.%02lu MB/s, read %lu.%02lu MB/s (1 MB each)\n", (unsigned long)burst,
           (unsigned long)(bytes / tw), (unsigned long)(bytes * 100u / tw % 100u), (unsigned long)(bytes / tr),
           (unsigned long)(bytes * 100u / tr % 100u));
    return bench_tcem_guard(burst);
}
