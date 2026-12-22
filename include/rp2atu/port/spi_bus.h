#ifndef RP2ATU_PORT_SPI_BUS_H
#define RP2ATU_PORT_SPI_BUS_H

/* The shared 1-bit SPI bus of the board: SCK GP2, MOSI GP3 (PSRAM SI / NOR DI) and MISO GP4 (PSRAM SO / NOR DO) go to
 * the PSRAM (CS1 GP1, psram_port.h) and the NOR (CS2 GP7, nor_spi.h). One PIO state machine on pio0 runs the program of
 * rp2atu/psram/spi_prog.h for both chips (mode 0, MSB first) at clkdiv 1; both chip selects are driven by software. The
 * program is loaded once (ru_bus_begin) and only rebuilt for another timing; a transaction drives exactly one chip
 * select low, both are high between transactions. Bit-banged transactions (about 1 MHz: ID, reset, the NOR read check,
 * diagnosis) take SCK/MOSI/MISO back to SIO (ru_bus_gpio); the next PIO transaction hands them back to the PIO.
 *
 * GP5/GP6 (RU_BUS_PIN_WP / RU_BUS_PIN_HOLD): boards wired for 1.0 have pins 3 and 7 of both chips there (NOR /WP and
 * /HOLD, PSRAM SIO2 and SIO3); on boards wired for 1-bit SPI those chip pins sit at 3V3 and GP5/GP6 are unconnected.
 * ru_bus_pins drives both high (SIO outputs, 2 mA, no pulls) and runs first in every way onto the bus - ru_bus_begin,
 * ru_bus_gpio (so every bit-banged transaction) and ru_bus_stop; nothing ever drives them low. That keeps /WP and
 * /HOLD inactive (datasheet: a low /HOLD pauses the NOR) and it protects the data: a chip left in its 4-bit mode by an
 * older firmware (no power cycle after an update) takes every SCK as a nibble whose two upper lines are these pins, so
 * every byte it receives is CCh or above - none of them enables a write. Such a chip answers an implausible ID; the
 * start-up then leaves it alone (PSRAM: red LED, NOR: "not found", C: off).
 *
 * CONTRACT: ONE execution context - every bus call (PSRAM and NOR, PIO and bit-banged) runs on core 0 in thread mode.
 * There is no lock: a call from an interrupt handler or from core 1 could start a transaction while another one holds
 * its chip select low (both chips selected at once - silent data corruption in both). ru_bus_pins, ru_bus_begin,
 * ru_bus_gpio, ru_bus_stop, ru_bus_pads_set and ru_bus_xfer therefore panic on any call from core 1 or from an
 * exception handler (counted in ru_bus_violations first).
 *
 * pio0 belongs to the bus: the program may take the whole instruction memory (RU_SPI_PROG_MAX). Other PIO users
 * (WS2812) use pio1. */

#include <stdbool.h>
#include <stdint.h>

#include "hardware/pio.h"

#define RU_BUS_PIN_CS1 1u  /* PSRAM chip select (10k pull-up on the board) */
#define RU_BUS_PIN_SCK 2u
#define RU_BUS_PIN_MOSI 3u /* PSRAM SI (SIO0), NOR DI (IO0) */
#define RU_BUS_PIN_MISO 4u /* PSRAM SO (SIO1), NOR DO (IO1) */
#define RU_BUS_PIN_WP 5u   /* reserved: driven high (see above) */
#define RU_BUS_PIN_HOLD 6u /* reserved: driven high (see above) */
#define RU_BUS_PIN_CS2 7u  /* NOR chip select (10k pull-up on the board) */

#define RU_BUS_PIO pio0

typedef struct {
    unsigned period;  /* sys clocks per SCK (spi_prog.h, RU_SPI_PROG_PERIOD_MIN..MAX) */
    unsigned sample;  /* sample slot d, 0 .. 2 * period - 1 */
    bool sync_bypass; /* MISO input synchroniser bypassed */
} ru_bus_cfg_t;

/* Pads of SCK and of MOSI/MISO, applied by ru_bus_begin and ru_bus_gpio; default SCK 4 mA slow, MOSI/MISO 2 mA slow,
 * Schmitt trigger on. `p pincheck` drives each pin 0/1 at 2..12 mA: a pull-up that is far too strong shows there. */
typedef struct {
    uint8_t sck_ma; /* 2, 4, 8, 12 */
    bool sck_fast;  /* slew rate */
    uint8_t data_ma;
    bool data_fast;
    bool schmitt;   /* input hysteresis */
} ru_bus_pads_t;
void ru_bus_pads_get(ru_bus_pads_t *p);
void ru_bus_pads_set(const ru_bus_pads_t *p); /* stored and applied at once */
void ru_bus_pads_default(ru_bus_pads_t *p);

/* GP5/GP6 driven high, CS1/CS2 high SIO outputs (no pulls: the board has its own). Idempotent. */
void ru_bus_pins(void);
/* Builds the program for cfg and loads it (again) on the bus state machine; pins as ru_bus_pins, SCK/MOSI/MISO to the
 * PIO (MISO with a pull-up: a missing chip reads FFh). false = not buildable (nothing changed). Touches no chip. */
bool ru_bus_begin(const ru_bus_cfg_t *cfg);
/* the loaded timing (all 0 before ru_bus_begin) and the program length */
void ru_bus_get(ru_bus_cfg_t *cfg, unsigned *prog_len);
/* sys clocks per SCK of the loaded program (0 = none) and the SCK in Hz */
unsigned ru_bus_period(void);
uint32_t ru_bus_sck_hz(void);
/* SCK/MOSI/MISO as SIO pins for bit-banging (SCK low, MOSI high, MISO input with a pull-up), CS1/CS2 high, GP5/GP6
 * high; the program stays loaded. */
void ru_bus_gpio(void);
/* State machine off, program removed, pins as ru_bus_gpio (before a system clock change; ru_bus_begin again after). */
void ru_bus_stop(void);

/* One PIO transaction: CS (cs_pin: RU_BUS_PIN_CS1 or RU_BUS_PIN_CS2) low, the nh header bytes and then the no out bytes
 * written (together 1..RU_SPI_PROG_MAX_WRITE), then ni bytes read (0..RU_SPI_PROG_MAX_READ), CS high once the last
 * clock is over. Interrupts off from CS low to CS high, the loop runs from RAM and calls nothing inside that window
 * (post-build check cmake/spi_guard.cmake); the caller keeps the window within the chip's budget. false = no program
 * loaded or lengths out of range (nothing sent). The window goes to ru_bus_cycles (SysTick clocks - meaningful only
 * while SysTick runs as a 24-bit down counter at the system clock) and ru_bus_us (microsecond timer). */
bool ru_bus_xfer(unsigned cs_pin, const uint8_t *hdr, uint32_t nh, const uint8_t *out, uint32_t no, uint8_t *in,
                 uint32_t ni);
/* One bit-banged transaction (about 1 MHz, any system clock) with the same framing, interrupts on; takes the pins as
 * ru_bus_gpio. miso_pulldown: MISO with a pull-down instead of the pull-up for this transaction (diagnosis). */
void ru_bus_bb_xfer(unsigned cs_pin, const uint8_t *hdr, uint32_t nh, const uint8_t *out, uint32_t no, uint8_t *in,
                    uint32_t ni, bool miso_pulldown);

extern uint32_t ru_bus_cycles;    /* window of the last PIO transaction, SysTick clocks */
extern uint32_t ru_bus_us;        /* the same, microseconds (0..1 us resolution) */
extern uint32_t ru_bus_xfers;     /* PIO transactions */
extern uint32_t ru_bus_rx_stalls; /* PIO transactions whose state machine stalled on a full RX FIFO */
/* calls outside core 0 thread mode (each one ends in a panic; visible over SWD) */
extern volatile uint32_t ru_bus_violations;

#endif
