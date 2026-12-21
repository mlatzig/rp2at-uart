#ifndef RP2ATU_PORT_PSRAM_PORT_H
#define RP2ATU_PORT_PSRAM_PORT_H

/* PSRAM (APS6404L on U$1) of the author's RP2040-Zero board: CS1 GP1, SCK GP2, SIO0-3 GP3-6; CS2 GP7 (NOR,
 * nor_spi.c) is held high whenever the PSRAM paths own the pins.
 *   psram_spi.c: pins as plain GPIOs, pads, bit-banged commands (QPI exit, reset, ID, QPI entry) and the SPI-mode path
 *                through the hardware SPI0 (GP2 = SCK, GP3 = TX = SIO0 = SI, GP4 = RX = SIO1 = SO).
 *   psram_qpi.c: the QPI path, a rp2atu/psram/psram_prog.h program on pio0 at clkdiv 1.
 * At most one of the two paths owns the pins at a time; each begin takes them over from the other. The bus (and
 * the PIO state machine) is shared with the NOR - qspi_bus.h; every GPIO take-over parks the current bus owner. */

#include <stdbool.h>
#include <stdint.h>

#define RU_PP_PIN_CS 1u
#define RU_PP_PIN_SCK 2u
#define RU_PP_PIN_SIO0 3u
#define RU_PP_PIN_CS2 7u

typedef struct {
    uint8_t sck_ma; /* 2, 4, 8, 12 */
    bool sck_fast;  /* slew rate */
    uint8_t sio_ma;
    bool sio_fast;
    bool schmitt;   /* SIO input hysteresis */
} ru_pp_pads_t;

/* Pads that every begin (SPI and QPI) applies; default SCK 4 mA slow, SIO 2 mA slow, Schmitt on. `p pincheck`
 * drives each pin 0/1 at 2..12 mA: a pull-up that is far too strong shows there (100 ohm instead of 10k). */
void ru_pp_pads_get(ru_pp_pads_t *p);
void ru_pp_pads_set(const ru_pp_pads_t *p); /* stored and applied at once */
void ru_pp_pads_default(ru_pp_pads_t *p);
void ru_pp_pads_apply(void);

/* All pins as GPIO (CS1/CS2 high, SCK low, SIO0/2/3 high outputs, SIO1 input), then the recovery sequence, bit-banged
 * with software CS: F5h, 66h, 99h in QPI framing, 66h, 99h in SPI framing, tRST - the chip is in SPI mode after a reset
 * afterwards, whatever mode it was in. Ends whatever path owned the pins. */
void ru_pp_pins_gpio(void);
/* Bit-banged SPI commands (about 1 MHz) on GPIO-owned pins: reset (66h, 99h, 100 us), QPI entry (35h). */
void ru_pp_bb_reset(void);
void ru_pp_bb_enter_qpi(void);
/* Recovery (ru_pp_pins_gpio) + read ID (9Fh, 3 address bytes, then 8 bytes: MF, KGD, EID...) in SPI mode. hz 0 = bit-banged, else the
 * hardware SPI0 at about hz (actual rate in *actual_hz). Leaves the chip in SPI mode, pins as GPIO. true = MF 0Dh and
 * KGD 5Dh. */
bool ru_pp_read_id(uint32_t hz, uint8_t id[8], uint32_t *actual_hz);

/* SPI-mode path through SPI0 - diagnosis only (bench p spi; CS time calculated from the SCK, not measured): begin (pins, QPI exit, reset; returns the actual SCK), transactions of at most
 * ru_pp_spi_burst() bytes within one page (write 02h, read 03h below 33 MHz, else 0Bh with 8 wait clocks), end (pins
 * back to GPIO). Transfers run with interrupts off (tCEM). */
uint32_t ru_pp_spi_begin(uint32_t hz);
uint32_t ru_pp_spi_burst(void);
bool ru_pp_spi_read(uint32_t addr, uint8_t *dst, uint32_t n);
bool ru_pp_spi_write(uint32_t addr, const uint8_t *src, uint32_t n);
void ru_pp_spi_end(void);
bool ru_pp_spi_active(void);

/* QPI path */
typedef struct {
    unsigned rd_period, wr_period, sample; /* psram_prog.h */
    bool sync_bypass;                      /* SIO input synchronisers bypassed */
    bool cs_in_program;                    /* 2-bit side-set layout (CS GP1 + SCK GP2) or software CS */
    unsigned cs_high;                      /* cs_in_program: sys clocks CS high between transactions */
} ru_pp_qpi_cfg_t;

typedef struct {
    uint32_t sck_hz;   /* read SCK */
    uint32_t burst;    /* longest transaction within the CS budget */
    unsigned prog_len; /* instructions */
    uint8_t id[8];     /* the ID read before QPI entry */
} ru_pp_qpi_info_t;

/* Recovery + ID (ru_pp_read_id: pins as GPIO, SPI, bit-banged), QPI entry (35h), then the program. false: program not
 * buildable / burst < 32 (nothing touched), or bad ID (then the chip stays in SPI mode, pins as GPIO). */
bool ru_pp_qpi_begin(const ru_pp_qpi_cfg_t *cfg, ru_pp_qpi_info_t *info);
/* Transactions: at most info.burst bytes within one page; false = refused. In the 2-bit layout ru_pp_qpi_write returns
 * before the state machine has raised CS (the data may still be in the TX FIFO): ru_pp_qpi_sync before the bus is handed
 * to another device or the program changes. */
bool ru_pp_qpi_read(uint32_t addr, uint8_t *dst, uint32_t n);
bool ru_pp_qpi_write(uint32_t addr, const uint8_t *src, uint32_t n);
/* Loads another program on the running QPI path without touching the chip (same layout only); false = not active,
 * other layout, not buildable or burst < 32 (old program keeps running). info: sck_hz, burst, prog_len. */
bool ru_pp_qpi_reload(const ru_pp_qpi_cfg_t *cfg, ru_pp_qpi_info_t *info);
/* Shared bus (qspi_bus.h): park = program out of the state machine (chip stays in QPI, CS1 high); unpark = program
 * back in (false: the chip is not in QPI mode). Called by ru_bus_take only. */
void ru_pp_qpi_park(void);
bool ru_pp_qpi_unpark(void);
/* Waits until every queued transaction has ended (CS high, state machine idle). */
void ru_pp_qpi_sync(void);
/* Sync, stop the state machine, pins back to GPIO and QPI exit. */
void ru_pp_qpi_end(void);
bool ru_pp_qpi_active(void);
/* The state machine stalled on a full RX FIFO since the last call (cleared). */
bool ru_pp_qpi_rx_stalled(void);
/* Measurement (bench p speed): every transfer stores its time from the first header byte to the end (read: last byte
 * taken; write: SM idle again, waited for only with ru_pp_qpi_measure or software CS) in SysTick clocks - an upper bound
 * of the CS low time. SysTick must run as a 24-bit down counter at the system clock (else the value is meaningless). */
extern bool ru_pp_qpi_measure;
extern uint32_t ru_pp_qpi_cycles;

/* Diagnosis: per pin GP1..GP7 (index pin - 1) bit 0 = level with pull-up, bit 1 = level with pull-down while the
 * RP2040 does not drive it (1 = floating, 0 = driven low, 3 = driven high). CS1 is released for a moment. */
void ru_pp_probe(uint8_t res[7]);
/* Diagnosis: pin self-check of GP1..GP6 (index pin - 1) without the chip: function select, pad register and SIO
 * output enable as found, then driven 0/1 as SIO outputs and read back (read0 = 2: CS1, not driven low). */
typedef struct {
    uint8_t func, oe, read0, read1;
    uint8_t read0_ds; /* driven 0 at 2/4/8/12 mA: bit n = read back 1 at strength n */
    uint32_t pad;
} ru_pp_pin_check_t;
void ru_pp_pin_check(ru_pp_pin_check_t r[6]);
/* Diagnosis: raw bit-banged transactions without QPI exit/reset in front: SPI (out on SIO0, then n_in bytes from
 * SIO1), QPI-framed nibbles (written only), a CS low pulse. */
extern bool ru_pp_raw_so_pulldown; /* raw SPI: SO (SIO1) with pull-down instead of pull-up */
void ru_pp_raw_spi(const uint8_t *out, unsigned n_out, uint8_t *in, unsigned n_in);
void ru_pp_raw_qpi(const uint8_t *nib, unsigned n, uint8_t *in, unsigned n_in); /* then n_in nibbles in */
void ru_pp_raw_cs_pulse(uint32_t low_us);
extern bool ru_pp_bb_stagger; /* bit-banged QPI nibbles: SIO lines switched one at a time */

#endif
