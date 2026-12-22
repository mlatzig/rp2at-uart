#ifndef RP2ATU_PORT_PSRAM_PORT_H
#define RP2ATU_PORT_PSRAM_PORT_H

/* PSRAM (APS6404L) of the board on the shared 1-bit SPI bus (spi_bus.h): CS1 GP1, SCK GP2, SI GP3 (MOSI), SO GP4
 * (MISO). Start: a bit-banged SPI reset (66h, 99h) and the ID (9Fh), then the bus program; transactions are 0Bh reads
 * and 02h writes (rp2atu/psram/psram_cmd.h). Nothing else is ever sent to the chip. A chip that does not answer with a
 * good ID (also one left in another mode by an older firmware - a power cycle brings it back) is not used. */

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/port/spi_bus.h"

/* Bit-banged SPI reset (66h, 99h, tRST 100 us) on the bus pins (ru_bus_gpio). */
void ru_pp_bb_reset(void);
/* Reset (ru_pp_bb_reset), then the ID (9Fh, 3 address bytes, then 8 bytes: MF, KGD, EID...), bit-banged at about
 * 1 MHz. true = MF 0Dh and KGD 5Dh. */
bool ru_pp_read_id(uint8_t id[8]);

typedef struct {
    uint32_t sck_hz;   /* bus SCK */
    uint32_t burst;    /* ru_psram_spi_burst of the timing: the longest transaction within the CS budget */
    unsigned prog_len; /* instructions of the bus program */
    uint8_t id[8];     /* the ID read at the start */
} ru_pp_info_t;

/* ID (ru_pp_read_id), then the bus with cfg (ru_bus_begin). false: bad ID (info->id says which; the bus is not
 * touched), not buildable or no usable burst (ru_psram_burst_ok) at this timing. */
bool ru_pp_begin(const ru_bus_cfg_t *cfg, ru_pp_info_t *info);
/* The burst at the bus timing now loaded (0 = no bus program / none fits). */
uint32_t ru_pp_burst(void);
/* Transactions (0Bh read, 02h write) of 1..RU_PSRAM_MAX_XFER bytes within one 1 KB page; the caller keeps n within
 * ru_pp_burst (tCEM). false = refused (bus not loaded, range). From RAM; interrupts off inside ru_bus_xfer only. */
bool ru_pp_read(uint32_t addr, uint8_t *dst, uint32_t n);
bool ru_pp_write(uint32_t addr, const uint8_t *src, uint32_t n);

/* Diagnosis: per pin GP1..GP7 (index pin - 1) bit 0 = level with pull-up, bit 1 = level with pull-down while the
 * RP2040 does not drive it (1 = floating, 0 = driven low, 3 = driven high). CS1/CS2 are released for a moment; GP5/GP6
 * are not probed (they stay driven high; reported as 3). */
void ru_pp_probe(uint8_t res[7]);
/* Diagnosis: pin self-check of GP1..GP6 (index pin - 1) without the chip: function select, pad register and SIO
 * output enable as found, then driven 0/1 as SIO outputs and read back. CS1, GP5 and GP6 are never driven low
 * (read0 = 2). */
typedef struct {
    uint8_t func, oe, read0, read1;
    uint8_t read0_ds; /* driven 0 at 2/4/8/12 mA: bit n = read back 1 at strength n */
    uint32_t pad;
} ru_pp_pin_check_t;
void ru_pp_pin_check(ru_pp_pin_check_t r[6]);
/* Diagnosis: a raw bit-banged transaction on CS1 without a reset in front (out on MOSI, then n_in bytes from MISO;
 * so_pulldown: MISO with a pull-down), and a CS1 low pulse. */
void ru_pp_raw_spi(const uint8_t *out, unsigned n_out, uint8_t *in, unsigned n_in, bool so_pulldown);
void ru_pp_raw_cs_pulse(uint32_t low_us);

#endif
