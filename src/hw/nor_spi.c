/* nor_spi.c - the NOR's transaction buses on the shared 1-bit SPI bus; see nor_spi.h. Built with -O2 (CMakeLists.txt). */
#include "rp2atu/port/nor_spi.h"

#include <string.h>

#include "hardware/clocks.h"
#include "pico/stdlib.h"
#include "rp2atu/nordrv/nor_cmd.h"
#include "rp2atu/psram/spi_prog.h"

uint32_t ru_ns_irq_us_max, ru_ns_wirq_us_max, ru_ns_rd_cycles_max, ru_ns_wr_cycles_max;
uint32_t ru_ns_xfers, ru_ns_over_budget;

/* sys clocks of a budget minus the fixed transaction overhead, in SCK clocks at the loaded timing (0 = no program) */
static uint32_t budget_sck(uint32_t ns)
{
    const unsigned n = ru_bus_period();
    if (n == 0u)
        return 0u;
    const uint64_t clk = (uint64_t)ns * clock_get_hz(clk_sys) / 1000000000u;
    if (clk <= RU_SPI_XFER_OVERHEAD_CLOCKS)
        return 0u;
    const uint64_t sck = (clk - RU_SPI_XFER_OVERHEAD_CLOCKS) / n;
    return sck > 0xFFFFu ? 0xFFFFu : (uint32_t)sck;
}

uint32_t ru_ns_read_clocks_max(void)
{
    return budget_sck(RU_NS_IRQ_BUDGET_US * 1000u - RU_NS_IRQ_OVERHEAD_NS);
}

uint32_t ru_ns_write_bytes_max(void)
{
    return budget_sck(RU_NS_WRITE_BUDGET_US * 1000u) / 8u;
}

/* The budgets of the timing now loaded, recomputed only when the timing or the clock changed (a few compares per
 * transaction otherwise). */
static unsigned lim_period;
static uint32_t lim_hz, lim_rd_clocks, lim_wr_bytes;

static void limits(void)
{
    const unsigned n = ru_bus_period();
    const uint32_t hz = clock_get_hz(clk_sys);
    if (n == lim_period && hz == lim_hz)
        return;
    lim_period = n;
    lim_hz = hz;
    lim_rd_clocks = ru_ns_read_clocks_max();
    lim_wr_bytes = ru_ns_write_bytes_max();
}

static bool xfer_pio(void *ctx, const ru_nd_xfer_t *x)
{
    (void)ctx;
    uint8_t hdr[RU_ND_HDR_MAX];
    if (!ru_nd_xfer_ok(x))
        return false;
    const uint32_t nh = ru_nd_hdr(x, hdr);
    uint32_t wr, rd;
    ru_nd_clocks(x, &wr, &rd);
    limits();
    const bool reading = x->n_in != 0u;
    if (reading ? wr + rd > lim_rd_clocks : nh + x->n_out > lim_wr_bytes) {
        ru_ns_over_budget++;
        return false;
    }
    if (!ru_bus_xfer(RU_BUS_PIN_CS2, hdr, nh, x->out, x->n_out, x->in, x->n_in))
        return false;
    ru_ns_xfers++;
    if (reading) {
        if (ru_bus_us > ru_ns_irq_us_max)
            ru_ns_irq_us_max = ru_bus_us;
        if (ru_bus_cycles > ru_ns_rd_cycles_max)
            ru_ns_rd_cycles_max = ru_bus_cycles;
    } else {
        if (ru_bus_us > ru_ns_wirq_us_max)
            ru_ns_wirq_us_max = ru_bus_us;
        if (ru_bus_cycles > ru_ns_wr_cycles_max)
            ru_ns_wr_cycles_max = ru_bus_cycles;
    }
    return true;
}

static bool xfer_bb(void *ctx, const ru_nd_xfer_t *x)
{
    (void)ctx;
    uint8_t hdr[RU_ND_HDR_MAX];
    if (!ru_nd_xfer_ok(x))
        return false;
    const uint32_t nh = ru_nd_hdr(x, hdr);
    ru_bus_bb_xfer(RU_BUS_PIN_CS2, hdr, nh, x->out, x->n_out, x->in, x->n_in, false);
    return true;
}

static uint32_t now_us(void *ctx)
{
    (void)ctx;
    return time_us_32();
}

static void wait_us(void *ctx, uint32_t us)
{
    (void)ctx;
    busy_wait_us_32(us);
}

ru_nd_bus_t ru_ns_bus_pio(void)
{
    ru_nd_bus_t b = {NULL, xfer_pio, now_us, wait_us};
    return b;
}

ru_nd_bus_t ru_ns_bus_bb(void)
{
    ru_nd_bus_t b = {NULL, xfer_bb, now_us, wait_us};
    return b;
}

void ru_ns_budget(ru_nd_dev_t *d)
{
    d->read_clocks_max = (uint16_t)ru_ns_read_clocks_max();
}

void ru_ns_attach(ru_nd_dev_t *d)
{
    const ru_nd_bus_t b = ru_ns_bus_pio();
    ru_nd_attach(d, &b);
    ru_ns_budget(d);
}

ru_nor_read_t ru_ns_read_check(ru_nd_dev_t *d)
{
    static uint8_t a[256], b[256], c[256];
    uint8_t sig[4] = {0u, 0u, 0u, 0u};
    const bool sfdp = ru_nd_read_sfdp(d, 0u, sig, sizeof sig) == RU_ND_OK && memcmp(sig, "SFDP", 4u) == 0;
    ru_nd_dev_t slow = *d;
    slow.bus = ru_ns_bus_bb();
    slow.read_clocks_max = 0u; /* bit-banged with interrupts on: no budget */
    /* the SFDP probe reads 4 bytes only; the compare covers the read path with real data. A blank head sector (all
     * FFh) makes it weak. */
    for (uint32_t off = 0; off < 4096u; off += sizeof a) {
        if (ru_nd_read(d, off, a, sizeof a) != RU_ND_OK || ru_nd_read(d, off, b, sizeof b) != RU_ND_OK ||
            ru_nd_read(&slow, off, c, sizeof c) != RU_ND_OK)
            return RU_NOR_READ_COMPARE_BAD;
        if (memcmp(a, b, sizeof a) != 0 || memcmp(a, c, sizeof a) != 0)
            return RU_NOR_READ_COMPARE_BAD;
    }
    return sfdp ? RU_NOR_READ_SFDP : RU_NOR_READ_COMPARE_OK;
}
