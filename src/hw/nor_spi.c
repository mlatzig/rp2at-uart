/* nor_spi.c - the NOR's transaction buses on the shared QSPI bus; see nor_spi.h. Built with -O2 (CMakeLists.txt): the
 * read loop must keep up with the state machine. */
#include "rp2atu/port/nor_spi.h"

#include <string.h>

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/timer.h"
#include "hardware/sync.h"
#include "rp2atu/nordrv/nor_cmd.h"
#include "rp2atu/psram/psram_prog.h"
#include "pico/stdlib.h"
#include "rp2atu/port/psram_port.h"
#include "rp2atu/port/qspi_bus.h"

#define SIO_MASK (0xFu << RU_PP_PIN_SIO0)
#define CS2_MASK (1u << RU_NS_PIN_CS2)

static PIO const pio = RU_BUS_PIO;
static uint sm, offset;
static bool loaded;
static unsigned t_wr_period = 12u, t_period = 12u, t_sample = 5u;
static bool t_bypass;
static uint16_t prog_ins[RU_PSRAM_PROG_MAX];
static pio_program_t prog = {.instructions = prog_ins, .length = 0, .origin = -1};
uint32_t ru_ns_xfers, ru_ns_rx_stalls, ru_ns_irq_us_max;

static bool build(unsigned wr_period, unsigned period, unsigned sample)
{
    ru_psram_prog_params_t pp = {wr_period, period, sample, false, 0u};
    ru_psram_prog_t t;
    if (!ru_psram_prog_build(&pp, &t))
        return false;
    memcpy(prog_ins, t.ins, t.len * sizeof prog_ins[0]);
    prog.length = t.len;
    return true;
}

/* both chip selects as SIO outputs, high */
static void cs_both_high(void)
{
    const uint32_t m = (1u << RU_PP_PIN_CS) | CS2_MASK;
    sio_hw->gpio_set = m;
    sio_hw->gpio_oe_set = m;
    gpio_set_function(RU_PP_PIN_CS, GPIO_FUNC_SIO);
    gpio_set_function(RU_NS_PIN_CS2, GPIO_FUNC_SIO);
}

void ru_ns_unpark(void)
{
    if (loaded)
        return;
    if (prog.length == 0u)
        (void)build(t_wr_period, t_period, t_sample);
    cs_both_high();
    sm = ru_bus_sm();
    offset = pio_add_program(pio, &prog);
    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, offset, offset + prog.length - 1u);
    sm_config_set_sideset(&c, 1, false, false);
    sm_config_set_sideset_pins(&c, RU_PP_PIN_SCK);
    sm_config_set_out_pins(&c, RU_PP_PIN_SIO0, 4);
    sm_config_set_in_pins(&c, RU_PP_PIN_SIO0);
    sm_config_set_set_pins(&c, RU_PP_PIN_SIO0, 4);
    sm_config_set_out_shift(&c, false, true, 8);
    sm_config_set_in_shift(&c, false, true, 8);
    sm_config_set_clkdiv_int_frac(&c, 1u, 0u);
    pio_sm_init(pio, sm, offset, &c);
    const uint32_t sck = 1u << RU_PP_PIN_SCK;
    pio_sm_set_pins_with_mask(pio, sm, 0u, sck);
    pio_sm_set_pindirs_with_mask(pio, sm, sck, sck | SIO_MASK);
    for (unsigned i = 0; i < 4u; i++)
        pio_gpio_init(pio, RU_PP_PIN_SIO0 + i);
    pio_gpio_init(pio, RU_PP_PIN_SCK);
    if (t_bypass)
        hw_set_bits(&pio->input_sync_bypass, SIO_MASK);
    else
        hw_clear_bits(&pio->input_sync_bypass, SIO_MASK);
    ru_pp_pads_apply();
    pio->fdebug = 1u << (PIO_FDEBUG_RXSTALL_LSB + sm);
    pio_sm_set_enabled(pio, sm, true);
    loaded = true;
}

static void wait_idle(void);

void ru_ns_park(void)
{
    if (!loaded)
        return;
    wait_idle();
    pio_sm_set_enabled(pio, sm, false);
    pio_remove_program(pio, &prog, offset);
    hw_clear_bits(&pio->input_sync_bypass, SIO_MASK);
    loaded = false;
}

bool ru_ns_set_timing(unsigned wr_period, unsigned period, unsigned sample, bool sync_bypass)
{
    ru_psram_prog_params_t pp = {wr_period, period, sample, false, 0u};
    ru_psram_prog_t t;
    if (!ru_psram_prog_build(&pp, &t))
        return false;
    const bool was = loaded;
    if (was)
        ru_ns_park();
    t_wr_period = wr_period;
    t_period = period;
    t_sample = sample;
    t_bypass = sync_bypass;
    (void)build(wr_period, period, sample);
    if (was)
        ru_ns_unpark();
    return true;
}

void ru_ns_get_timing(unsigned *period, unsigned *sample, bool *sync_bypass, unsigned *prog_len)
{
    if (prog.length == 0u)
        (void)build(t_wr_period, t_period, t_sample);
    *period = t_period;
    *sample = t_sample;
    *sync_bypass = t_bypass;
    *prog_len = prog.length;
}

unsigned ru_ns_get_wr_period(void)
{
    return t_wr_period;
}

uint32_t ru_ns_read_clocks_max(void)
{
    const uint32_t ns = RU_NS_IRQ_BUDGET_US * 1000u - RU_NS_IRQ_OVERHEAD_NS;
    const unsigned per = t_wr_period > t_period ? t_wr_period : t_period;
    uint64_t clk = (uint64_t)ns * clock_get_hz(clk_sys) / 1000000000u / per;
    return clk > 0xFFFFu ? 0xFFFFu : (uint32_t)clk;
}

/* ---- PIO transfers ---- */

#define TX_FULL(sm_) (1u << (PIO_FSTAT_TXFULL_LSB + (sm_)))
#define RX_EMPTY(sm_) (1u << (PIO_FSTAT_RXEMPTY_LSB + (sm_)))

static inline __attribute__((always_inline)) void tx8(uint8_t b)
{
    while (pio->fstat & TX_FULL(sm))
        ;
    *(volatile uint8_t *)&pio->txf[sm] = b;
}

static inline __attribute__((always_inline)) uint8_t rx8(void)
{
    while (pio->fstat & RX_EMPTY(sm))
        ;
    return (uint8_t)pio->rxf[sm];
}

/* until the SM stalls on the next header with an empty TX FIFO: the last clock is over, CS may rise */
static inline __attribute__((always_inline)) void wait_idle_inline(void)
{
    const uint32_t stall = 1u << (PIO_FDEBUG_TXSTALL_LSB + sm);
    while ((pio->fstat & (1u << (PIO_FSTAT_TXEMPTY_LSB + sm))) == 0u)
        ;
    pio->fdebug = stall;
    while ((pio->fdebug & stall) == 0u)
        ;
}

static void __not_in_flash_func(wait_idle)(void)
{
    wait_idle_inline();
}

static void __not_in_flash_func(pio_write)(const uint8_t *tx, uint32_t ntx)
{
    sio_hw->gpio_clr = CS2_MASK;
    for (uint32_t i = 0; i < ntx; i++)
        tx8(tx[i]);
    wait_idle();
    sio_hw->gpio_set = CS2_MASK;
}

/* One read transaction with interrupts off (an RX FIFO left full would stretch a clock): the ntx encoded bytes out,
 * the first skip bytes that come back dropped (dummy clocks), the next n into dst. No calls inside the interrupt-off
 * window (post-build check cmake/qpi_guard.cmake); the window is measured with the microsecond timer. Returns true if
 * the state machine stalled on a full RX FIFO. */
bool __not_in_flash_func(ru_ns_pio_read)(const uint8_t *tx, uint32_t ntx, uint32_t skip, uint8_t *dst, uint32_t n)
    __attribute__((noinline));
bool __not_in_flash_func(ru_ns_pio_read)(const uint8_t *tx, uint32_t ntx, uint32_t skip, uint8_t *dst, uint32_t n)
{
    const uint32_t rxstall = 1u << (PIO_FDEBUG_RXSTALL_LSB + sm);
    uint32_t irq = save_and_disable_interrupts();
    const uint32_t t0 = timer_hw->timerawl;
    pio->fdebug = rxstall;
    sio_hw->gpio_clr = CS2_MASK;
    for (uint32_t i = 0; i < ntx; i++)
        tx8(tx[i]);
    for (uint32_t i = 0; i < skip; i++)
        (void)rx8();
    for (uint32_t i = 0; i < n; i++)
        dst[i] = rx8();
    wait_idle_inline();
    sio_hw->gpio_set = CS2_MASK;
    const bool st = (pio->fdebug & rxstall) != 0u;
    const uint32_t us = timer_hw->timerawl - t0;
    restore_interrupts(irq);
    if (us > ru_ns_irq_us_max)
        ru_ns_irq_us_max = us;
    return st;
}

static uint8_t txbuf[RU_ND_TX_MAX], rxbuf[RU_ND_RX_MAX];

/* Read header cache: the encoded read transaction of the last read; the next read that differs only in its address
 * (a long read in chunks) patches the address (ru_nd_patch_addr) instead of encoding again - encoding took about
 * 1200 sys clocks per transaction (6 us at 200 MHz), patching a few dozen. */
#define RD_TX_MAX 32u
static uint8_t rd_tx[RD_TX_MAX];
static ru_nd_xfer_t rd_key; /* addr, in, out of the cached transaction are not compared */
static uint32_t rd_nt, rd_nr;
static bool rd_valid;

static bool rd_same(const ru_nd_xfer_t *a, const ru_nd_xfer_t *b)
{
    return a->cmd == b->cmd && a->cmd_lanes == b->cmd_lanes && a->addr_bytes == b->addr_bytes &&
           a->addr_lanes == b->addr_lanes && a->has_mode == b->has_mode && a->mode == b->mode &&
           a->dummy == b->dummy && a->data_lanes == b->data_lanes && a->n_in == b->n_in && a->n_out == b->n_out;
}

static bool xfer_pio(void *ctx, const ru_nd_xfer_t *x)
{
    (void)ctx;
    uint32_t nt, nr;
    const uint8_t *tx = txbuf;
    if (x->n_in != 0u && x->addr_bytes == 3u && rd_valid && rd_same(x, &rd_key) && ru_nd_patch_addr(x, rd_tx)) {
        tx = rd_tx;
        nt = rd_nt;
        nr = rd_nr;
    } else if (x->n_in != 0u && x->addr_bytes == 3u && ru_nd_encode(x, rd_tx, sizeof rd_tx, &rd_nt, &rd_nr)) {
        rd_key = *x;
        rd_valid = true;
        tx = rd_tx;
        nt = rd_nt;
        nr = rd_nr;
    } else if (!ru_nd_encode(x, txbuf, sizeof txbuf, &nt, &nr)) {
        return false;
    }
    if (ru_bus_owner != RU_BUS_NOR)
        ru_bus_take(RU_BUS_NOR);
    ru_ns_xfers++;
    if (nr == 0u) {
        pio_write(tx, nt);
        return true;
    }
    if (x->data_lanes == 4u && (x->dummy & 1u) == 0u) {
        /* quad data on a byte boundary (every quad read): the bytes go straight into the caller's buffer */
        if (ru_ns_pio_read(tx, nt, x->dummy / 2u, x->in, x->n_in))
            ru_ns_rx_stalls++;
        return true;
    }
    if (ru_ns_pio_read(tx, nt, 0u, rxbuf, nr))
        ru_ns_rx_stalls++;
    ru_nd_decode(x, rxbuf);
    return true;
}

/* ---- bit-banged ---- */

static uint32_t bb_cycles;

static void bb_delay(void)
{
    busy_wait_at_least_cycles(bb_cycles);
}

/* all bus pins to SIO: CS1/CS2 high, SCK low, SIO0-3 high outputs (pull-ups on for the read phases) */
static void bb_take(void)
{
    ru_bus_take(RU_BUS_GPIO);
    bb_cycles = clock_get_hz(clk_sys) / 2000000u;
    if (bb_cycles < 10u)
        bb_cycles = 10u;
    cs_both_high();
    gpio_put(RU_PP_PIN_SCK, 0);
    gpio_set_dir(RU_PP_PIN_SCK, GPIO_OUT);
    gpio_set_function(RU_PP_PIN_SCK, GPIO_FUNC_SIO);
    for (unsigned i = 0; i < 4u; i++) {
        unsigned pin = RU_PP_PIN_SIO0 + i;
        gpio_put(pin, 1);
        gpio_set_dir(pin, GPIO_OUT);
        gpio_set_function(pin, GPIO_FUNC_SIO);
        gpio_pull_up(pin);
    }
    ru_pp_pads_apply();
}

static bool xfer_bb(void *ctx, const ru_nd_xfer_t *x)
{
    (void)ctx;
    uint32_t nt, nr;
    if (!ru_nd_encode(x, txbuf, sizeof txbuf, &nt, &nr))
        return false;
    bb_take();
    memset(rxbuf, 0, nr);
    gpio_put(RU_NS_PIN_CS2, 0);
    bb_delay();
    uint32_t p = 0, k = 0;
    while (p + 2u <= nt) {
        unsigned w = txbuf[p] + 1u, r = txbuf[p + 1u];
        p += 2u;
        sio_hw->gpio_oe_set = SIO_MASK;
        for (unsigned i = 0; i < w; i++) {
            uint32_t nib = (txbuf[p + i / 2u] >> ((i & 1u) ? 0u : 4u)) & 0xFu;
            gpio_put_masked(SIO_MASK, nib << RU_PP_PIN_SIO0);
            bb_delay();
            gpio_put(RU_PP_PIN_SCK, 1);
            bb_delay();
            gpio_put(RU_PP_PIN_SCK, 0);
        }
        p += w / 2u;
        if (r) {
            sio_hw->gpio_oe_clr = SIO_MASK;
            for (unsigned i = 0; i < r; i++, k++) {
                bb_delay();
                gpio_put(RU_PP_PIN_SCK, 1);
                bb_delay();
                uint8_t nib = (uint8_t)((sio_hw->gpio_in >> RU_PP_PIN_SIO0) & 0xFu);
                gpio_put(RU_PP_PIN_SCK, 0);
                rxbuf[k / 2u] |= (uint8_t)((k & 1u) ? nib : nib << 4);
            }
        }
    }
    bb_delay();
    gpio_put(RU_NS_PIN_CS2, 1);
    sio_hw->gpio_set = SIO_MASK;
    sio_hw->gpio_oe_set = SIO_MASK;
    bb_delay();
    if (nr)
        ru_nd_decode(x, rxbuf);
    return true;
}

/* ---- buses ---- */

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
