/* bench_margin.c - QPI timing sweeps and throughput of the bench (p margin, p margin write, p mtest,
 * p speed); see bench_psram.h.
 * All of them run on an active QPI path and swap only the PIO program (ru_pp_qpi_reload): the chip stays in QPI mode
 * and keeps its contents, so the read sweep compares against data written once with the base timing. */
#include <stdio.h>
#include <string.h>

#include "rp2atu/port/bench_psram.h"
#include "hardware/clocks.h"
#include "hardware/structs/systick.h"
#include "rp2atu/psram/psram_cmd.h"
#include "rp2atu/psram/psram_prog.h"
#include "rp2atu/psram/psram_scan.h"
#include "pico/stdlib.h"
#include "rp2atu/port/psram_port.h"

static uint32_t seed_next = 0x4D300000u;

static bool load(const ru_pp_qpi_cfg_t *c, uint32_t *burst)
{
    ru_pp_qpi_info_t info;
    if (!ru_pp_qpi_reload(c, &info))
        return false;
    *burst = ru_psram_pow2_burst(info.burst);
    return true;
}

static bool fill(uint32_t bytes, uint32_t burst, ru_psram_scan_t *s)
{
    uint8_t buf[RU_PSRAM_MAX_XFER];
    for (uint32_t a = 0; a < bytes; a += burst) {
        ru_psram_scan_fill(s, buf, a, burst);
        if (!ru_pp_qpi_write(a, buf, burst))
            return false;
    }
    ru_pp_qpi_sync();
    return true;
}

/* reads bytes from 0 and counts wrong bytes into s (s->errors); *stalled = RX FIFO stalls seen */
static bool check(uint32_t bytes, uint32_t burst, ru_psram_scan_t *s, bool *stalled)
{
    uint8_t buf[RU_PSRAM_MAX_XFER];
    (void)ru_pp_qpi_rx_stalled();
    for (uint32_t a = 0; a < bytes; a += burst) {
        if (!ru_pp_qpi_read(a, buf, burst))
            return false;
        ru_psram_scan_check(s, a, buf, burst);
    }
    *stalled = ru_pp_qpi_rx_stalled();
    return true;
}

static void mhz(uint32_t hz, char *b, size_t n)
{
    snprintf(b, n, "%lu.%02lu", (unsigned long)(hz / 1000000u), (unsigned long)(hz / 10000u % 100u));
}

/* read sweep: data written with base; per N and synchroniser setting every sample slot d = 0 .. 2N-1 */
bool bench_margin_read(const ru_pp_qpi_cfg_t *base, uint32_t kb, unsigned reps, const unsigned *ns, unsigned nn)
{
    const uint32_t bytes = kb * 1024u, sys = clock_get_hz(clk_sys);
    uint32_t burst;
    ru_psram_scan_t s;
    bool all = true;
    if (!load(base, &burst))
        return false;
    ru_psram_scan_init(&s, seed_next++);
    if (!fill(bytes, burst, &s))
        return false;
    printf("read margin: %lu KB x %u reads, written at write N %u; per slot d: wrong bytes ('s' = RX FIFO stalls)\n",
           (unsigned long)kb, reps, base->wr_period);
    for (unsigned i = 0; i < nn; i++) {
        const unsigned n = ns[i];
        for (unsigned sy = 0; sy < 2u; sy++) {
            uint32_t err[2u * RU_PSRAM_PROG_PERIOD_MAX_1];
            char f[16];
            mhz(sys / n, f, sizeof f);
            printf("N %2u (%s MHz) sync %-6s:", n, f, sy ? "bypass" : "on");
            unsigned nd = 2u * n;
            for (unsigned d = 0; d < nd; d++) {
                ru_pp_qpi_cfg_t c = *base;
                c.rd_period = n;
                c.sample = d;
                c.sync_bypass = sy != 0u;
                ru_psram_scan_t r;
                bool st = false;
                ru_psram_scan_init(&r, s.seed);
                if (!load(&c, &burst)) {
                    err[d] = 0xFFFFFFFFu;
                    printf(" -");
                    continue;
                }
                for (unsigned k = 0; k < reps; k++) {
                    bool st1 = false;
                    if (!check(bytes, burst, &r, &st1))
                        return false;
                    st = st || st1;
                }
                err[d] = r.errors;
                printf(" %lu%s", (unsigned long)r.errors, st ? "s" : "");
            }
            unsigned first, len;
            ru_psram_prog_window(err, nd, &first, &len);
            if (len == 0u) {
                printf("  -> no window\n");
                all = false;
            } else {
                printf("  -> window d %u..%u (%u)\n", first, first + len - 1u, len);
            }
        }
    }
    (void)load(base, &burst);
    return all;
}

/* write sweep: per N the data written with write period N (read period/slot of base), read back with base */
bool bench_margin_write(const ru_pp_qpi_cfg_t *base, uint32_t kb, const unsigned *ns, unsigned nn)
{
    const uint32_t bytes = kb * 1024u, sys = clock_get_hz(clk_sys);
    uint32_t burst;
    bool all = true;
    printf("write margin: %lu KB written at write N, read back with read N %u sample %u\n", (unsigned long)kb,
           base->rd_period, base->sample);
    for (unsigned i = 0; i < nn; i++) {
        ru_pp_qpi_cfg_t c = *base;
        c.wr_period = ns[i];
        ru_psram_scan_t s;
        bool st = false;
        char f[16];
        mhz(sys / ns[i], f, sizeof f);
        ru_psram_scan_init(&s, seed_next++);
        if (!load(&c, &burst)) {
            printf("write N %2u (%s MHz): not loadable\n", ns[i], f);
            continue;
        }
        if (!fill(bytes, burst, &s) || !load(base, &burst) || !check(bytes, burst, &s, &st))
            return false;
        printf("write N %2u (%s MHz): %lu wrong bytes\n", ns[i], f, (unsigned long)s.errors);
        all = all && s.errors == 0u;
    }
    (void)load(base, &burst);
    return all;
}

/* write + read kb with cfg (both periods of cfg), or read-only: written with base, read with cfg */
bool bench_mtest(const ru_pp_qpi_cfg_t *cfg, const ru_pp_qpi_cfg_t *base, uint32_t kb, bool read_only,
                 ru_psram_scan_t *s, bool *stalled)
{
    const uint32_t bytes = kb * 1024u;
    uint32_t burst;
    ru_psram_scan_init(s, seed_next++);
    if (!load(read_only ? base : cfg, &burst) || !fill(bytes, burst, s))
        return false;
    if (!load(cfg, &burst) || !check(bytes, burst, s, stalled))
        return false;
    return true;
}

/* SysTick as a 24-bit down counter at the system clock (transaction times in sys clocks) */
static void tick_start(void)
{
    systick_hw->csr = 0u;
    systick_hw->rvr = 0x00FFFFFFu;
    systick_hw->cvr = 0u;
    systick_hw->csr = 5u; /* processor clock, enabled, no interrupt */
}

bool bench_cs_low(uint32_t burst, uint32_t *ns_r, uint32_t *ns_w)
{
    static uint8_t buf[RU_PSRAM_MAX_XFER];
    const uint32_t sys = clock_get_hz(clk_sys);
    uint32_t max_r = 0, max_w = 0;
    bool ok = true;
    memset(buf, 0x5A, sizeof buf);
    tick_start();
    ru_pp_qpi_measure = true;
    for (uint32_t i = 0; i < 1024u && ok; i++) {
        uint32_t a = i * 4096u; /* page aligned: any burst <= RU_PSRAM_MAX_XFER fits */
        ok = ru_pp_qpi_read(a, buf, burst);
        max_r = ru_pp_qpi_cycles > max_r ? ru_pp_qpi_cycles : max_r;
        ok = ok && ru_pp_qpi_write(a, buf, burst);
        max_w = ru_pp_qpi_cycles > max_w ? ru_pp_qpi_cycles : max_w;
    }
    ru_pp_qpi_measure = false;
    systick_hw->csr = 0u;
    *ns_r = (uint32_t)((uint64_t)max_r * 1000000000u / sys);
    *ns_w = (uint32_t)((uint64_t)max_w * 1000000000u / sys);
    return ok;
}

static void print_cs_low(uint32_t burst, uint32_t ns_r, uint32_t ns_w)
{
    printf("longest of 1024 transactions at burst %lu B (first header byte to end = upper bound of CS low): read "
           "%lu.%03lu us, write %lu.%03lu us (budget %lu.%03lu us, tCEM %lu us)\n",
           (unsigned long)burst, (unsigned long)(ns_r / 1000u), (unsigned long)(ns_r % 1000u),
           (unsigned long)(ns_w / 1000u), (unsigned long)(ns_w % 1000u), (unsigned long)(RU_PSRAM_TCEM_BUDGET_NS / 1000u),
           (unsigned long)(RU_PSRAM_TCEM_BUDGET_NS % 1000u), (unsigned long)(RU_PSRAM_TCEM_NS / 1000u));
}

bool bench_tcem_guard(uint32_t burst)
{
    uint32_t r, w;
    if (!bench_cs_low(burst, &r, &w))
        return false;
    print_cs_low(burst, r, w);
    return r <= RU_PSRAM_TCEM_BUDGET_NS && w <= RU_PSRAM_TCEM_BUDGET_NS;
}

/* p speed: 1 MB read and written in power-of-two bursts of the loaded timing (CPU <-> PIO FIFO, no DMA, interrupts off
 * per transaction), MB/s; then the CS low guard at that burst and at the driver's full burst. */
bool bench_speed(const ru_pp_qpi_cfg_t *cfg)
{
    static uint8_t buf[RU_PSRAM_MAX_XFER];
    const uint32_t bytes = 1024u * 1024u;
    uint32_t burst;
    if (!load(cfg, &burst))
        return false;
    memset(buf, 0xA5, sizeof buf);
    uint32_t t0 = time_us_32();
    for (uint32_t a = 0; a < bytes; a += burst)
        if (!ru_pp_qpi_write(a, buf, burst))
            return false;
    ru_pp_qpi_sync();
    uint32_t tw = time_us_32() - t0;
    t0 = time_us_32();
    for (uint32_t a = 0; a < bytes; a += burst)
        if (!ru_pp_qpi_read(a, buf, burst))
            return false;
    uint32_t tr = time_us_32() - t0;
    printf("speed: burst %lu B, write %lu.%02lu MB/s, read %lu.%02lu MB/s (1 MB each)\n", (unsigned long)burst,
           (unsigned long)(bytes / tw), (unsigned long)(bytes * 100u / tw % 100u), (unsigned long)(bytes / tr),
           (unsigned long)(bytes * 100u / tr % 100u));
    const uint32_t full = ru_psram_max_burst_periods(clock_get_hz(clk_sys), cfg->wr_period, cfg->rd_period);
    bool ok = bench_tcem_guard(burst);
    if (full != burst)
        ok = bench_tcem_guard(full) && ok;
    return ok;
}
