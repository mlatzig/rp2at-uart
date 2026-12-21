#ifndef RP2ATU_PORT_QSPI_BUS_H
#define RP2ATU_PORT_QSPI_BUS_H

/* The shared QSPI bus of the author's RP2040-Zero board: SCK GP2 and
 * SIO0-3 GP3-6 go to the PSRAM (U$1, CS1 GP1) and the NOR (U$2, CS2 GP7). One PIO state machine serves both: the
 * owner's program is loaded, the other device is parked (its program removed, its CS high as a SIO output). The
 * hand-over happens only between transactions (each driver leaves the state machine idle with CS high after every
 * transaction), so CS1 and CS2 are never low together; the PSRAM stays in QPI mode while the NOR owns the bus (CS1
 * high: it ignores the NOR's clocks).
 * Owners: GPIO (nobody: the pins belong to SIO - bit-banged commands, PSRAM SPI path, recovery), PSRAM (QPI program,
 * psram_qpi.c), NOR (1-bit side-set program with software CS2, nor_spi.c).
 *
 * CONTRACT: ONE execution context - every PSRAM and NOR call (and so every hand-over) runs on core 0 in thread
 * mode. The hand-over has no lock: a PSRAM/NOR call from an interrupt handler or from core 1 could interrupt the other
 * device in the middle of a transaction (e.g. the NOR's page program with CS2 low and interrupts on), park it and pull
 * CS1 low beside CS2 - silent data corruption in both chips. ru_bus_take therefore panics on any call from core 1 or
 * from an exception handler (counted in ru_bus_violations first). A second core on the bus would need a bus lock
 * (spin lock with interrupts off around take + transaction, or one owner core with a request queue).
 *
 * pio0 belongs to the bus: each hand-over loads up to 32 instructions (RU_PSRAM_PROG_MAX = the whole instruction memory)
 * with pio_add_program - any other program on pio0 could make a later hand-over fail. Other PIO users (WS2812) go
 * to pio1. */

#include <stdint.h>

#include "hardware/pio.h"

typedef enum { RU_BUS_GPIO = 0, RU_BUS_PSRAM, RU_BUS_NOR } ru_bus_dev_t;

/* current owner; read on every PSRAM transfer (a load and a compare before the interrupt-off window) */
extern volatile uint8_t ru_bus_owner;
/* hand-overs so far (diagnosis) */
extern uint32_t ru_bus_handovers;
/* calls of ru_bus_take outside core 0 thread mode (each one ends in a panic; visible over SWD) */
extern volatile uint32_t ru_bus_violations;

#define RU_BUS_PIO pio0
/* the state machine of the bus (claimed on first use) */
uint ru_bus_sm(void);
/* Parks the current owner and loads dev's program (GPIO: nobody). A PSRAM that is not in QPI mode cannot take the
 * bus: the owner stays GPIO. Panics outside core 0 thread mode (contract above). */
void ru_bus_take(ru_bus_dev_t dev);

#endif
