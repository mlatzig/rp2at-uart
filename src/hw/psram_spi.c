/* psram_spi.c - the PSRAM on the shared 1-bit SPI bus: bit-banged reset and ID, the transactions, diagnosis; see
 * psram_port.h. Built with -O2 (CMakeLists.txt): ru_pp_read/ru_pp_write run once per cache miss. */
#include "rp2atu/port/psram_port.h"

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/structs/padsbank0.h"
#include "hardware/structs/sio.h"
#include "pico/stdlib.h"
#include "rp2atu/port/spi_bus.h"
#include "rp2atu/psram/psram_cmd.h"

/* ---- bit-banged reset and ID ---- */

void ru_pp_bb_reset(void)
{
    static const uint8_t rst_en = RU_PSRAM_CMD_RESET_EN, rst = RU_PSRAM_CMD_RESET;
    ru_bus_bb_xfer(RU_BUS_PIN_CS1, &rst_en, 1u, NULL, 0u, NULL, 0u, false);
    ru_bus_bb_xfer(RU_BUS_PIN_CS1, &rst, 1u, NULL, 0u, NULL, 0u, false);
    busy_wait_us(100); /* tRST 50 us */
}

bool ru_pp_read_id(uint8_t id[8])
{
    static const uint8_t rdid[4] = {RU_PSRAM_CMD_READ_ID, 0u, 0u, 0u};
    ru_pp_bb_reset();
    ru_bus_bb_xfer(RU_BUS_PIN_CS1, rdid, sizeof rdid, NULL, 0u, id, 8u, false);
    return ru_psram_id_ok(id[0], id[1]);
}

/* ---- transactions ---- */

bool ru_pp_begin(const ru_bus_cfg_t *cfg, ru_pp_info_t *info)
{
    const bool id_ok = ru_pp_read_id(info->id);
    info->sck_hz = 0u;
    info->burst = 0u;
    info->prog_len = 0u;
    if (!id_ok || !ru_bus_begin(cfg))
        return false;
    ru_bus_cfg_t c;
    ru_bus_get(&c, &info->prog_len);
    info->sck_hz = ru_bus_sck_hz();
    info->burst = ru_pp_burst();
    return ru_psram_burst_ok(info->burst);
}

uint32_t ru_pp_burst(void)
{
    const unsigned n = ru_bus_period();
    return n ? ru_psram_spi_burst(clock_get_hz(clk_sys), n) : 0u;
}

static inline bool range_ok(uint32_t addr, uint32_t n)
{
    return n > 0u && n <= RU_PSRAM_MAX_XFER && addr < RU_PSRAM_SIZE && n <= RU_PSRAM_SIZE - addr &&
           addr / RU_PSRAM_PAGE == (addr + n - 1u) / RU_PSRAM_PAGE;
}

bool __not_in_flash_func(ru_pp_read)(uint32_t addr, uint8_t *dst, uint32_t n)
{
    if (!range_ok(addr, n))
        return false;
    const uint8_t hdr[RU_PSRAM_READ_HDR_LEN] = {RU_PSRAM_CMD_FAST_READ, (uint8_t)(addr >> 16), (uint8_t)(addr >> 8),
                                                (uint8_t)addr, 0u};
    return ru_bus_xfer(RU_BUS_PIN_CS1, hdr, sizeof hdr, NULL, 0u, dst, n);
}

bool __not_in_flash_func(ru_pp_write)(uint32_t addr, const uint8_t *src, uint32_t n)
{
    if (!range_ok(addr, n))
        return false;
    const uint8_t hdr[RU_PSRAM_WRITE_HDR_LEN] = {RU_PSRAM_CMD_WRITE, (uint8_t)(addr >> 16), (uint8_t)(addr >> 8),
                                                 (uint8_t)addr};
    return ru_bus_xfer(RU_BUS_PIN_CS1, hdr, sizeof hdr, src, n, NULL, 0u);
}

/* ---- diagnosis ---- */

/* Who drives the pin? The RP2040 output is overridden off, then the level is read with pull-up and with pull-down:
 * bit 0 = level with pull-up, bit 1 = level with pull-down (1 = nobody drives, 0 = driven low, 3 = driven high). */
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
    ru_bus_gpio();
    /* CS1 and CS2 stay driven high while SCK, MOSI and MISO are probed; GP5/GP6 are never released */
    for (unsigned pin = RU_BUS_PIN_SCK; pin <= RU_BUS_PIN_MISO; pin++)
        res[pin - 1u] = probe_pin(pin);
    res[RU_BUS_PIN_WP - 1u] = 3u;
    res[RU_BUS_PIN_HOLD - 1u] = 3u;
    res[RU_BUS_PIN_CS1 - 1u] = probe_pin(RU_BUS_PIN_CS1); /* released for the moment: the board's pull-up */
    res[RU_BUS_PIN_CS2 - 1u] = probe_pin(RU_BUS_PIN_CS2);
    ru_bus_gpio(); /* pulls and pads back */
}

void ru_pp_raw_spi(const uint8_t *out, unsigned n_out, uint8_t *in, unsigned n_in, bool so_pulldown)
{
    ru_bus_bb_xfer(RU_BUS_PIN_CS1, out, n_out, NULL, 0u, in, n_in, so_pulldown);
}

void ru_pp_raw_cs_pulse(uint32_t low_us)
{
    ru_bus_gpio();
    gpio_put(RU_BUS_PIN_CS1, 0);
    busy_wait_us(low_us);
    gpio_put(RU_BUS_PIN_CS1, 1);
}

/* Pin self-check without the chip (no SCK edge while CS1 is high): for GP1..GP6 the function select and the pad
 * register as found, then the pin as SIO output driven 0 and 1 and read back from the pad. CS1, GP5 and GP6 are only
 * driven high (CS1 low would select the chip; GP5/GP6 stay high, spi_bus.h). Pins as ru_bus_gpio afterwards. */
void ru_pp_pin_check(ru_pp_pin_check_t r[6])
{
    for (unsigned k = 0; k < 6u; k++) {
        const unsigned pin = 1u + k;
        r[k].func = (uint8_t)gpio_get_function(pin);
        r[k].pad = pads_bank0_hw->io[pin];
        r[k].oe = (uint8_t)((sio_hw->gpio_oe >> pin) & 1u);
    }
    ru_bus_gpio();
    for (unsigned k = 0; k < 6u; k++) {
        const unsigned pin = 1u + k;
        r[k].read0_ds = 0u;
        if (pin == RU_BUS_PIN_CS1 || pin == RU_BUS_PIN_WP || pin == RU_BUS_PIN_HOLD) {
            r[k].read0 = 2u;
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
        for (unsigned d = 0; d < 4u; d++) {
            gpio_set_drive_strength(pin, (enum gpio_drive_strength)d);
            gpio_put(pin, 0);
            busy_wait_us(2);
            r[k].read0_ds |= (uint8_t)(gpio_get(pin) << d);
            gpio_put(pin, 1);
            busy_wait_us(2);
        }
    }
    ru_bus_gpio(); /* directions, pulls and pads back */
}
