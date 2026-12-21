/* psram_spi.c - pins, pads, bit-banged commands and the SPI-mode path of the PSRAM; see psram_port.h.
 * The SPI-mode path uses the RP2040's hardware
 * SPI0, whose function pins happen to be the PSRAM's: GP2 = SCK, GP3 = TX (SIO0 = SI), GP4 = RX (SIO1 = SO). */
#include "rp2atu/port/psram_port.h"

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/spi.h"
#include "hardware/sync.h"
#include "hardware/structs/padsbank0.h"
#include "hardware/structs/sio.h"
#include "rp2atu/psram/psram_cmd.h"
#include "rp2atu/psram/psram_scan.h"
#include "pico/stdlib.h"
#include "rp2atu/port/qspi_bus.h"

#define PIN_SO (RU_PP_PIN_SIO0 + 1u)

static ru_pp_pads_t pads = {4u, false, 2u, false, true};
static bool spi_on;
static uint32_t spi_hz, spi_burst;
static uint8_t spi_read_cmd, spi_read_hdr;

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

void ru_pp_pads_default(ru_pp_pads_t *p)
{
    p->sck_ma = 4u;
    p->sck_fast = false;
    p->sio_ma = 2u;
    p->sio_fast = false;
    p->schmitt = true;
}

void ru_pp_pads_get(ru_pp_pads_t *p)
{
    *p = pads;
}

void ru_pp_pads_set(const ru_pp_pads_t *p)
{
    pads = *p;
    pads.sck_ma = norm_ma(p->sck_ma);
    pads.sio_ma = norm_ma(p->sio_ma);
    ru_pp_pads_apply();
}

void ru_pp_pads_apply(void)
{
    gpio_set_drive_strength(RU_PP_PIN_SCK, drive(pads.sck_ma));
    gpio_set_slew_rate(RU_PP_PIN_SCK, pads.sck_fast ? GPIO_SLEW_RATE_FAST : GPIO_SLEW_RATE_SLOW);
    for (unsigned i = 0; i < 4u; i++) {
        gpio_set_drive_strength(RU_PP_PIN_SIO0 + i, drive(pads.sio_ma));
        gpio_set_slew_rate(RU_PP_PIN_SIO0 + i, pads.sio_fast ? GPIO_SLEW_RATE_FAST : GPIO_SLEW_RATE_SLOW);
        gpio_set_input_hysteresis_enabled(RU_PP_PIN_SIO0 + i, pads.schmitt);
    }
}

/* ---- bit-banged phase ---- */

static uint32_t bb_cycles = 100u;

static void bb_delay(void)
{
    busy_wait_at_least_cycles(bb_cycles);
}

static void out_high(unsigned pin)
{
    gpio_put(pin, 1);
    gpio_set_dir(pin, GPIO_OUT);
    gpio_set_function(pin, GPIO_FUNC_SIO);
}

static void bb_clock(void)
{
    bb_delay();
    gpio_put(RU_PP_PIN_SCK, 1);
    bb_delay();
    gpio_put(RU_PP_PIN_SCK, 0);
}

bool ru_pp_bb_stagger;

/* the 4 SIO outputs of a nibble; ru_pp_bb_stagger: one line at a time with a delay between (diagnosis: crosstalk of
 * simultaneously switching SIO lines into SCK) */
static void put_nibble(uint8_t v)
{
    for (unsigned i = 0; i < 4u; i++) {
        gpio_put(RU_PP_PIN_SIO0 + i, (v >> i) & 1u);
        if (ru_pp_bb_stagger)
            bb_delay();
    }
}

/* One QPI-framed command byte (2 clocks, high nibble first), bit-banged with software CS. */
static void bb_qpi_byte(uint8_t b)
{
    for (unsigned i = 0; i < 4u; i++)
        gpio_set_dir(RU_PP_PIN_SIO0 + i, GPIO_OUT);
    gpio_put(RU_PP_PIN_CS, 0);
    const uint8_t nib[2] = {(uint8_t)(b >> 4), (uint8_t)(b & 0xFu)};
    for (unsigned k = 0; k < 2u; k++) {
        put_nibble(nib[k]);
        bb_clock();
    }
    bb_delay();
    gpio_put(RU_PP_PIN_CS, 1);
    gpio_set_dir(PIN_SO, GPIO_IN);
    for (unsigned i = 0; i < 4u; i++)
        gpio_put(RU_PP_PIN_SIO0 + i, 1);
    bb_delay();
}

static void bb_spi(const uint8_t *out, unsigned n_out, uint8_t *in, unsigned n_in);

/* Recovery from any mode (a reset of the RP2040 does not power-cycle the PSRAM): QPI exit F5h and reset 66h/99h in QPI
 * framing, then reset 66h/99h in SPI framing, then tRST. In SPI mode the QPI-framed bytes are incomplete commands that
 * CS high discards; in QPI mode the SPI-framed bytes come after the chip is back in SPI mode. */
static void bb_recover(void)
{
    static const uint8_t rst_en = RU_PSRAM_CMD_RESET_EN, rst = RU_PSRAM_CMD_RESET;
    bb_qpi_byte(RU_PSRAM_CMD_QPI_EXIT);
    bb_qpi_byte(RU_PSRAM_CMD_RESET_EN);
    bb_qpi_byte(RU_PSRAM_CMD_RESET);
    bb_spi(&rst_en, 1u, NULL, 0u);
    bb_spi(&rst, 1u, NULL, 0u);
    busy_wait_us(100); /* tRST 50 us */
}

static void take_gpio(void)
{
    ru_bus_take(RU_BUS_GPIO); /* parks whoever has the state machine */
    if (spi_on) {
        spi_deinit(spi0);
        spi_on = false;
    }
    /* about 1 MHz bit-banged SCK at any system clock */
    bb_cycles = clock_get_hz(clk_sys) / 2000000u;
    if (bb_cycles < 10u)
        bb_cycles = 10u;
    /* level and direction first, then the function: CS1/CS2 are driven high from the moment SIO owns them */
    out_high(RU_PP_PIN_CS2);
    gpio_disable_pulls(RU_PP_PIN_CS2);
    out_high(RU_PP_PIN_CS);
    gpio_disable_pulls(RU_PP_PIN_CS); /* R3 pulls up; p pins may have left a pull-down */
    gpio_put(RU_PP_PIN_SCK, 0);
    gpio_set_dir(RU_PP_PIN_SCK, GPIO_OUT);
    gpio_set_function(RU_PP_PIN_SCK, GPIO_FUNC_SIO);
    gpio_disable_pulls(RU_PP_PIN_SCK);
    for (unsigned i = 0; i < 4u; i++) {
        unsigned pin = RU_PP_PIN_SIO0 + i;
        gpio_put(pin, 1);
        gpio_set_dir(pin, pin == PIN_SO ? GPIO_IN : GPIO_OUT);
        gpio_set_function(pin, GPIO_FUNC_SIO);
        gpio_pull_up(pin);
    }
    ru_pp_pads_apply();
}

void ru_pp_pins_gpio(void)
{
    if (ru_pp_qpi_active()) {
        ru_pp_qpi_end(); /* comes back here */
        return;
    }
    take_gpio();
    bb_recover();
}

/* SPI mode 0: out[] on SIO0 MSB first, then n_in bytes from SIO1. */
static void bb_spi(const uint8_t *out, unsigned n_out, uint8_t *in, unsigned n_in)
{
    gpio_put(RU_PP_PIN_CS, 0);
    bb_delay();
    for (unsigned k = 0; k < n_out; k++)
        for (int b = 7; b >= 0; b--) {
            gpio_put(RU_PP_PIN_SIO0, (out[k] >> b) & 1u);
            bb_clock();
        }
    for (unsigned k = 0; k < n_in; k++) {
        uint8_t v = 0;
        for (int b = 7; b >= 0; b--) {
            bb_delay();
            gpio_put(RU_PP_PIN_SCK, 1);
            bb_delay();
            v = (uint8_t)(v << 1 | (gpio_get(PIN_SO) ? 1u : 0u));
            gpio_put(RU_PP_PIN_SCK, 0);
        }
        in[k] = v;
    }
    bb_delay();
    gpio_put(RU_PP_PIN_CS, 1);
    bb_delay();
}

void ru_pp_bb_reset(void)
{
    static const uint8_t rst_en = RU_PSRAM_CMD_RESET_EN, rst = RU_PSRAM_CMD_RESET;
    bb_spi(&rst_en, 1u, NULL, 0u);
    bb_spi(&rst, 1u, NULL, 0u);
    busy_wait_us(100); /* tRST 50 us */
}

void ru_pp_bb_enter_qpi(void)
{
    static const uint8_t enter = RU_PSRAM_CMD_QPI_ENTER;
    bb_spi(&enter, 1u, NULL, 0u);
}

/* ---- SPI0 ---- */

static void spi_pins(void)
{
    gpio_set_function(RU_PP_PIN_SCK, GPIO_FUNC_SPI);
    gpio_set_function(RU_PP_PIN_SIO0, GPIO_FUNC_SPI);
    gpio_set_function(PIN_SO, GPIO_FUNC_SPI);
    ru_pp_pads_apply();
}

static uint32_t spi_start(uint32_t hz)
{
    uint32_t got = spi_init(spi0, hz);
    spi_set_format(spi0, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
    spi_pins();
    spi_on = true;
    return got;
}

bool ru_pp_read_id(uint32_t hz, uint8_t id[8], uint32_t *actual_hz)
{
    ru_pp_pins_gpio(); /* includes the recovery sequence */
    const uint8_t rdid[4] = {RU_PSRAM_CMD_READ_ID, 0u, 0u, 0u};
    if (hz == 0u) {
        *actual_hz = clock_get_hz(clk_sys) / (2u * bb_cycles); /* upper bound: the loop adds to every phase */
        bb_spi(rdid, 4u, id, 8u);
    } else {
        *actual_hz = spi_start(hz);
        uint32_t irq = save_and_disable_interrupts();
        gpio_put(RU_PP_PIN_CS, 0);
        spi_write_blocking(spi0, rdid, 4u);
        spi_read_blocking(spi0, 0u, id, 8u);
        gpio_put(RU_PP_PIN_CS, 1);
        restore_interrupts(irq);
        ru_pp_pins_gpio(); /* back to GPIO, SPI mode */
    }
    return ru_psram_id_ok(id[0], id[1]);
}

uint32_t ru_pp_spi_begin(uint32_t hz)
{
    ru_pp_pins_gpio(); /* includes the recovery sequence */
    spi_hz = spi_start(hz);
    /* 03h (no wait clocks) is specified up to 33 MHz, above that fast read 0Bh with one dummy byte */
    spi_read_cmd = spi_hz <= 33000000u ? RU_PSRAM_CMD_READ_SPI : RU_PSRAM_CMD_FAST_READ;
    spi_read_hdr = spi_read_cmd == RU_PSRAM_CMD_FAST_READ ? 5u : 4u;
    uint32_t rd = ru_psram_spi_burst(spi_hz, spi_read_hdr), wr = ru_psram_spi_burst(spi_hz, 4u);
    spi_burst = rd < wr ? rd : wr;
    return spi_hz;
}

uint32_t ru_pp_spi_burst(void)
{
    return spi_on ? spi_burst : 0u;
}

bool ru_pp_spi_active(void)
{
    return spi_on;
}

static bool spi_range_ok(uint32_t addr, uint32_t n)
{
    return spi_on && n > 0u && n <= spi_burst && addr < RU_PSRAM_SIZE && n <= RU_PSRAM_SIZE - addr &&
           addr / RU_PSRAM_PAGE == (addr + n - 1u) / RU_PSRAM_PAGE;
}

bool __not_in_flash_func(ru_pp_spi_read)(uint32_t addr, uint8_t *dst, uint32_t n)
{
    uint8_t hdr[5] = {0u, 0u, 0u, 0u, 0u};
    if (!spi_range_ok(addr, n) || !ru_psram_spi_hdr(hdr, spi_read_cmd, addr))
        return false;
    uint32_t irq = save_and_disable_interrupts();
    gpio_put(RU_PP_PIN_CS, 0);
    spi_write_blocking(spi0, hdr, spi_read_hdr);
    spi_read_blocking(spi0, 0u, dst, n);
    gpio_put(RU_PP_PIN_CS, 1);
    restore_interrupts(irq);
    return true;
}

bool __not_in_flash_func(ru_pp_spi_write)(uint32_t addr, const uint8_t *src, uint32_t n)
{
    uint8_t buf[4u + RU_PSRAM_MAX_XFER];
    if (!spi_range_ok(addr, n) || !ru_psram_spi_hdr(buf, RU_PSRAM_CMD_WRITE, addr))
        return false;
    for (uint32_t i = 0; i < n; i++)
        buf[4u + i] = src[i];
    uint32_t irq = save_and_disable_interrupts();
    gpio_put(RU_PP_PIN_CS, 0);
    spi_write_blocking(spi0, buf, 4u + n);
    gpio_put(RU_PP_PIN_CS, 1);
    restore_interrupts(irq);
    return true;
}

void ru_pp_spi_end(void)
{
    ru_pp_pins_gpio();
}

/* ---- diagnosis ---- */

/* Who drives the pin? The RP2040 output is overridden off, then the level is read with pull-up and with pull-down:
 * bit 0 = level with pull-up, bit 1 = level with pull-down (1 = nobody drives, 0 = driven low, 3 = driven high).
 * Pins as GPIO afterwards (ru_pp_pins_gpio). */
static uint8_t probe_pin(unsigned pin)
{
    uint8_t r = 0;
    gpio_set_oeover(pin, GPIO_OVERRIDE_LOW);
    gpio_set_pulls(pin, true, false);
    busy_wait_us(5);
    r |= gpio_get(pin) ? 1u : 0u;
    gpio_set_pulls(pin, false, true);
    busy_wait_us(5);
    r |= gpio_get(pin) ? 2u : 0u;
    gpio_set_oeover(pin, GPIO_OVERRIDE_NORMAL);
    return r;
}

void ru_pp_probe(uint8_t res[7])
{
    ru_pp_pins_gpio();
    /* CS1 and CS2 stay driven high; SCK and SIO0-3 probed */
    for (unsigned pin = RU_PP_PIN_SCK; pin <= RU_PP_PIN_SIO0 + 3u; pin++)
        res[pin - 1u] = probe_pin(pin);
    res[0] = probe_pin(RU_PP_PIN_CS); /* CS1 released for the moment: pull-up R3 */
    res[6] = probe_pin(RU_PP_PIN_CS2);
    ru_pp_pins_gpio();
}

/* Raw bit-banged transactions for the diagnosis (no QPI exit, no reset in front). */
bool ru_pp_raw_so_pulldown;

void ru_pp_raw_spi(const uint8_t *out, unsigned n_out, uint8_t *in, unsigned n_in)
{
    if (ru_pp_qpi_active())
        ru_pp_qpi_end();
    take_gpio();
    if (ru_pp_raw_so_pulldown)
        gpio_pull_down(PIN_SO);
    bb_spi(out, n_out, in, n_in);
    gpio_pull_up(PIN_SO);
}

void ru_pp_raw_qpi(const uint8_t *nib, unsigned n, uint8_t *in, unsigned n_in)
{
    if (ru_pp_qpi_active())
        ru_pp_qpi_end();
    take_gpio();
    for (unsigned i = 0; i < 4u; i++)
        gpio_set_dir(RU_PP_PIN_SIO0 + i, GPIO_OUT);
    gpio_put(RU_PP_PIN_CS, 0);
    for (unsigned k = 0; k < n; k++) {
        put_nibble(nib[k]);
        bb_clock();
    }
    /* read phase: SIO released, one nibble per clock, sampled in the high phase */
    for (unsigned i = 0; i < 4u && n_in > 0u; i++) {
        gpio_set_dir(RU_PP_PIN_SIO0 + i, GPIO_IN);
        if (ru_pp_raw_so_pulldown)
            gpio_pull_down(RU_PP_PIN_SIO0 + i);
    }
    for (unsigned k = 0; k < n_in; k++) {
        bb_delay();
        gpio_put(RU_PP_PIN_SCK, 1);
        bb_delay();
        in[k] = (uint8_t)((gpio_get_all() >> RU_PP_PIN_SIO0) & 0xFu);
        gpio_put(RU_PP_PIN_SCK, 0);
    }
    bb_delay();
    gpio_put(RU_PP_PIN_CS, 1);
    gpio_set_dir(PIN_SO, GPIO_IN);
    for (unsigned i = 0; i < 4u; i++)
        gpio_put(RU_PP_PIN_SIO0 + i, 1);
    bb_delay();
}

void ru_pp_raw_cs_pulse(uint32_t low_us)
{
    take_gpio();
    gpio_put(RU_PP_PIN_CS, 0);
    busy_wait_us(low_us);
    gpio_put(RU_PP_PIN_CS, 1);
}

/* Diagnosis: pin self-check without the chip (CS1 stays high, no SCK edge): for GP1..GP6 the function select and the
 * pad register as found, then the pin as SIO output driven 0 and 1 and read back from the pad. Pins as GPIO again
 * afterwards (no recovery commands). */
void ru_pp_pin_check(ru_pp_pin_check_t r[6])
{
    for (unsigned k = 0; k < 6u; k++) {
        unsigned pin = 1u + k;
        r[k].func = (uint8_t)gpio_get_function(pin);
        r[k].pad = pads_bank0_hw->io[pin];
        r[k].oe = (uint8_t)((sio_hw->gpio_oe >> pin) & 1u);
    }
    take_gpio();
    for (unsigned k = 0; k < 6u; k++) {
        unsigned pin = 1u + k;
        if (pin == RU_PP_PIN_CS) {
            r[k].read0 = 2u; /* not driven low: CS1 low would select the chip */
            gpio_put(pin, 1);
            busy_wait_us(2);
            r[k].read1 = (uint8_t)gpio_get(pin);
            continue;
        }
        gpio_set_dir(pin, GPIO_OUT);
        gpio_put(pin, 0);
        busy_wait_us(2);
        r[k].read0 = (uint8_t)gpio_get(pin);
        gpio_put(pin, 1);
        busy_wait_us(2);
        r[k].read1 = (uint8_t)gpio_get(pin);
        /* the low level at 2/4/8/12 mA (bit n = read 1 at strength n): shows how hard a foreign driver or pull-up holds
         * the line */
        r[k].read0_ds = 0u;
        for (unsigned d = 0; d < 4u; d++) {
            gpio_set_drive_strength(pin, (enum gpio_drive_strength)d);
            gpio_put(pin, 0);
            busy_wait_us(2);
            r[k].read0_ds |= (uint8_t)(gpio_get(pin) << d);
            gpio_put(pin, 1);
            busy_wait_us(2);
        }
    }
    take_gpio();
}
