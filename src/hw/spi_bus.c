/* spi_bus.c - the shared 1-bit SPI bus of PSRAM and NOR; see spi_bus.h. Built with -O2 (CMakeLists.txt): the transfer
 * loop must keep up with the state machine. */
#include "rp2atu/port/spi_bus.h"

#include <string.h>

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/systick.h"
#include "hardware/structs/timer.h"
#include "hardware/sync.h"
#include "pico/platform.h"
#include "pico/stdlib.h"
#include "rp2atu/psram/spi_prog.h"

#define MISO_MASK (1u << RU_BUS_PIN_MISO)
#define CS_MASK ((1u << RU_BUS_PIN_CS1) | (1u << RU_BUS_PIN_CS2))
#define RES_MASK ((1u << RU_BUS_PIN_WP) | (1u << RU_BUS_PIN_HOLD))

static PIO const pio = RU_BUS_PIO;
static int bus_sm = -1;
static uint sm, offset;
static bool loaded;  /* the program is in the instruction memory, the state machine runs */
static bool pins_pio; /* SCK/MOSI/MISO belong to the PIO (else SIO) */
static ru_bus_cfg_t cur;
static uint16_t prog_ins[RU_SPI_PROG_MAX];
static pio_program_t prog = {.instructions = prog_ins, .length = 0, .origin = -1};
static ru_bus_pads_t pads = {4u, false, 2u, false, true};

uint32_t ru_bus_cycles, ru_bus_us, ru_bus_xfers, ru_bus_rx_stalls;
volatile uint32_t ru_bus_violations;

/* single-context contract (spi_bus.h): fail loudly instead of corrupting both chips */
static void __attribute__((noinline)) violation(void)
{
    ru_bus_violations++;
    panic("spi bus: called from core %u / exception %u (core 0 thread mode only)", get_core_num(),
          __get_current_exception());
}

static inline __attribute__((always_inline)) void check_context(void)
{
    if (get_core_num() != 0u || __get_current_exception() != 0u)
        violation();
}

/* ---- pads ---- */

static enum gpio_drive_strength drive(unsigned ma)
{
    return ma >= 12u ? GPIO_DRIVE_STRENGTH_12MA
           : ma >= 8u ? GPIO_DRIVE_STRENGTH_8MA
           : ma >= 4u ? GPIO_DRIVE_STRENGTH_4MA
                      : GPIO_DRIVE_STRENGTH_2MA;
}

static uint8_t norm_ma(unsigned ma)
{
    return (uint8_t)(ma >= 12u ? 12u : ma >= 8u ? 8u : ma >= 4u ? 4u : 2u);
}

static void pads_apply(void)
{
    gpio_set_drive_strength(RU_BUS_PIN_SCK, drive(pads.sck_ma));
    gpio_set_slew_rate(RU_BUS_PIN_SCK, pads.sck_fast ? GPIO_SLEW_RATE_FAST : GPIO_SLEW_RATE_SLOW);
    for (unsigned pin = RU_BUS_PIN_MOSI; pin <= RU_BUS_PIN_MISO; pin++) {
        gpio_set_drive_strength(pin, drive(pads.data_ma));
        gpio_set_slew_rate(pin, pads.data_fast ? GPIO_SLEW_RATE_FAST : GPIO_SLEW_RATE_SLOW);
        gpio_set_input_hysteresis_enabled(pin, pads.schmitt);
    }
}

void ru_bus_pads_default(ru_bus_pads_t *p)
{
    p->sck_ma = 4u;
    p->sck_fast = false;
    p->data_ma = 2u;
    p->data_fast = false;
    p->schmitt = true;
}

void ru_bus_pads_get(ru_bus_pads_t *p)
{
    *p = pads;
}

void ru_bus_pads_set(const ru_bus_pads_t *p)
{
    check_context();
    pads = *p;
    pads.sck_ma = norm_ma(p->sck_ma);
    pads.data_ma = norm_ma(p->data_ma);
    pads_apply();
}

/* ---- pins ---- */

void ru_bus_pins(void)
{
    check_context();
    /* level and direction first, then the function: driven high from the moment SIO owns the pin */
    sio_hw->gpio_set = RES_MASK | CS_MASK;
    sio_hw->gpio_oe_set = RES_MASK | CS_MASK;
    for (unsigned pin = RU_BUS_PIN_WP; pin <= RU_BUS_PIN_HOLD; pin++) {
        gpio_disable_pulls(pin);
        gpio_set_drive_strength(pin, GPIO_DRIVE_STRENGTH_2MA);
        gpio_set_function(pin, GPIO_FUNC_SIO);
    }
    gpio_disable_pulls(RU_BUS_PIN_CS1); /* the board's pull-ups; `p pins` may have left a pull-down */
    gpio_disable_pulls(RU_BUS_PIN_CS2);
    gpio_set_function(RU_BUS_PIN_CS1, GPIO_FUNC_SIO);
    gpio_set_function(RU_BUS_PIN_CS2, GPIO_FUNC_SIO);
}

void ru_bus_gpio(void)
{
    ru_bus_pins();
    sio_hw->gpio_clr = 1u << RU_BUS_PIN_SCK;
    sio_hw->gpio_set = 1u << RU_BUS_PIN_MOSI;
    sio_hw->gpio_oe_set = (1u << RU_BUS_PIN_SCK) | (1u << RU_BUS_PIN_MOSI);
    sio_hw->gpio_oe_clr = MISO_MASK;
    gpio_set_function(RU_BUS_PIN_SCK, GPIO_FUNC_SIO);
    gpio_set_function(RU_BUS_PIN_MOSI, GPIO_FUNC_SIO);
    gpio_set_function(RU_BUS_PIN_MISO, GPIO_FUNC_SIO);
    gpio_disable_pulls(RU_BUS_PIN_SCK);
    gpio_disable_pulls(RU_BUS_PIN_MOSI);
    gpio_pull_up(RU_BUS_PIN_MISO);
    pads_apply();
    pins_pio = false;
}

/* SCK/MOSI/MISO back to the PIO (its pin directions and levels were kept: SCK low while the program waits) */
static void pins_to_pio(void)
{
    pio_gpio_init(pio, RU_BUS_PIN_SCK);
    pio_gpio_init(pio, RU_BUS_PIN_MOSI);
    pio_gpio_init(pio, RU_BUS_PIN_MISO);
    gpio_pull_up(RU_BUS_PIN_MISO); /* a missing chip reads FFh, as with the bit-banged ID */
    pads_apply();
    pins_pio = true;
}

/* ---- program ---- */

static void unload(void)
{
    if (!loaded)
        return;
    pio_sm_set_enabled(pio, sm, false);
    pio_remove_program(pio, &prog, offset);
    hw_clear_bits(&pio->input_sync_bypass, MISO_MASK);
    loaded = false;
}

bool ru_bus_begin(const ru_bus_cfg_t *cfg)
{
    check_context();
    ru_spi_prog_params_t pp = {cfg->period, cfg->sample};
    ru_spi_prog_t t;
    if (!ru_spi_prog_build(&pp, &t))
        return false;
    ru_bus_gpio(); /* GP5/GP6 and both chip selects high first */
    unload();
    memcpy(prog_ins, t.ins, t.len * sizeof prog_ins[0]);
    prog.length = t.len;
    cur = *cfg;
    if (bus_sm < 0)
        bus_sm = pio_claim_unused_sm(pio, true);
    sm = (uint)bus_sm;
    offset = pio_add_program(pio, &prog);
    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, offset, offset + prog.length - 1u);
    sm_config_set_sideset(&c, 1, false, false);
    sm_config_set_sideset_pins(&c, RU_BUS_PIN_SCK);
    sm_config_set_out_pins(&c, RU_BUS_PIN_MOSI, 1);
    sm_config_set_in_pins(&c, RU_BUS_PIN_MISO);
    sm_config_set_out_shift(&c, false, false, 8); /* MSB first, autopull off (the program pulls), threshold 8 */
    sm_config_set_in_shift(&c, false, true, 8);   /* autopush per byte */
    sm_config_set_clkdiv_int_frac(&c, 1u, 0u);
    pio_sm_init(pio, sm, offset, &c);
    const uint32_t outs = (1u << RU_BUS_PIN_SCK) | (1u << RU_BUS_PIN_MOSI);
    pio_sm_set_pins_with_mask(pio, sm, 1u << RU_BUS_PIN_MOSI, outs);
    pio_sm_set_pindirs_with_mask(pio, sm, outs, outs | MISO_MASK);
    if (cur.sync_bypass)
        hw_set_bits(&pio->input_sync_bypass, MISO_MASK);
    else
        hw_clear_bits(&pio->input_sync_bypass, MISO_MASK);
    pio->fdebug = 1u << (PIO_FDEBUG_RXSTALL_LSB + sm);
    pio_sm_set_enabled(pio, sm, true);
    loaded = true;
    pins_to_pio();
    return true;
}

void ru_bus_get(ru_bus_cfg_t *cfg, unsigned *prog_len)
{
    *cfg = cur;
    if (prog_len)
        *prog_len = loaded ? prog.length : 0u;
}

unsigned ru_bus_period(void)
{
    return loaded ? cur.period : 0u;
}

uint32_t ru_bus_sck_hz(void)
{
    return loaded && cur.period ? clock_get_hz(clk_sys) / cur.period : 0u;
}

void ru_bus_stop(void)
{
    check_context();
    ru_bus_gpio();
    unload();
}

/* ---- PIO transaction ---- */

#define TX_FULL(sm_) (1u << (PIO_FSTAT_TXFULL_LSB + (sm_)))
#define RX_EMPTY(sm_) (1u << (PIO_FSTAT_RXEMPTY_LSB + (sm_)))

bool __not_in_flash_func(ru_bus_xfer)(unsigned cs_pin, const uint8_t *hdr, uint32_t nh, const uint8_t *out,
                                      uint32_t no, uint8_t *in, uint32_t ni) __attribute__((noinline));
bool __not_in_flash_func(ru_bus_xfer)(unsigned cs_pin, const uint8_t *hdr, uint32_t nh, const uint8_t *out,
                                      uint32_t no, uint8_t *in, uint32_t ni)
{
    check_context(); /* first: a wrong context panics even with a refused transaction */
    uint32_t word;
    if (!loaded || !ru_spi_prog_header(nh + no, ni, &word))
        return false;
    if (!pins_pio)
        pins_to_pio(); /* after a bit-banged transaction; outside the interrupt-off window */
    const uint32_t cs = 1u << cs_pin;
    io_rw_32 *const txf = &pio->txf[sm];
    const io_ro_32 *const rxf = &pio->rxf[sm];
    const uint32_t tx_full = TX_FULL(sm), rx_empty = RX_EMPTY(sm);
    const uint32_t rxstall = 1u << (PIO_FDEBUG_RXSTALL_LSB + sm), txstall = 1u << (PIO_FDEBUG_TXSTALL_LSB + sm);
    const uint32_t tx_empty = 1u << (PIO_FSTAT_TXEMPTY_LSB + sm);
    uint32_t irq = save_and_disable_interrupts();
    const uint32_t c0 = systick_hw->cvr, t0 = timer_hw->timerawl;
    pio->fdebug = rxstall;
    sio_hw->gpio_clr = cs;
    *txf = word;
    for (uint32_t i = 0; i < nh; i++) {
        while (pio->fstat & tx_full)
            ;
        *(volatile uint8_t *)txf = hdr[i];
    }
    for (uint32_t i = 0; i < no; i++) {
        while (pio->fstat & tx_full)
            ;
        *(volatile uint8_t *)txf = out[i];
    }
    for (uint32_t i = 0; i < ni; i++) {
        while (pio->fstat & rx_empty)
            ;
        in[i] = (uint8_t)*rxf;
    }
    /* until the program waits for the next header with an empty TX FIFO: the last clock is over, CS may rise */
    while ((pio->fstat & tx_empty) == 0u)
        ;
    pio->fdebug = txstall;
    while ((pio->fdebug & txstall) == 0u)
        ;
    sio_hw->gpio_set = cs;
    const uint32_t c1 = systick_hw->cvr, t1 = timer_hw->timerawl;
    const bool stalled = (pio->fdebug & rxstall) != 0u;
    restore_interrupts(irq);
    ru_bus_cycles = (c0 - c1) & 0x00FFFFFFu;
    ru_bus_us = t1 - t0;
    ru_bus_xfers++;
    if (stalled)
        ru_bus_rx_stalls++;
    return true;
}

/* ---- bit-banged transaction ---- */

static uint32_t bb_cycles = 100u;

static void bb_delay(void)
{
    busy_wait_at_least_cycles(bb_cycles);
}

static void bb_out(const uint8_t *p, uint32_t n)
{
    for (uint32_t k = 0; k < n; k++)
        for (int b = 7; b >= 0; b--) {
            gpio_put(RU_BUS_PIN_MOSI, (p[k] >> b) & 1u);
            bb_delay();
            gpio_put(RU_BUS_PIN_SCK, 1);
            bb_delay();
            gpio_put(RU_BUS_PIN_SCK, 0);
        }
}

void ru_bus_bb_xfer(unsigned cs_pin, const uint8_t *hdr, uint32_t nh, const uint8_t *out, uint32_t no, uint8_t *in,
                    uint32_t ni, bool miso_pulldown)
{
    ru_bus_gpio();
    /* about 1 MHz at any system clock */
    bb_cycles = clock_get_hz(clk_sys) / 2000000u;
    if (bb_cycles < 10u)
        bb_cycles = 10u;
    if (miso_pulldown)
        gpio_pull_down(RU_BUS_PIN_MISO);
    gpio_put(cs_pin, 0);
    bb_delay();
    bb_out(hdr, nh);
    bb_out(out, no);
    gpio_put(RU_BUS_PIN_MOSI, 1);
    for (uint32_t k = 0; k < ni; k++) {
        uint8_t v = 0;
        for (int b = 7; b >= 0; b--) {
            bb_delay();
            gpio_put(RU_BUS_PIN_SCK, 1);
            bb_delay();
            v = (uint8_t)(v << 1 | (gpio_get(RU_BUS_PIN_MISO) ? 1u : 0u));
            gpio_put(RU_BUS_PIN_SCK, 0);
        }
        in[k] = v;
    }
    bb_delay();
    gpio_put(cs_pin, 1);
    gpio_pull_up(RU_BUS_PIN_MISO);
    bb_delay();
}
