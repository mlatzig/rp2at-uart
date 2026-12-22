#ifndef RP2ATU_PORT_NOR_SPI_H
#define RP2ATU_PORT_NOR_SPI_H

/* NOR (W25Q128 class) on the shared 1-bit SPI bus (spi_bus.h): CS2 GP7 by software, SCK GP2, DI GP3 (MOSI), DO GP4
 * (MISO). Two transaction buses for the core driver (rp2atu/nordrv/nor_dev.h), both 1-bit SPI with the driver's byte
 * transactions (header + out data, or header + in data):
 *   PIO: ru_bus_xfer at the bus timing; every transaction runs with interrupts off (ru_bus_xfer), so each kind has a
 *        budget: a read at most RU_NS_IRQ_BUDGET_US (the driver chunks reads by read_clocks_max = ru_ns_read_clocks_max),
 *        a write (header + at most one 256-byte page) at most RU_NS_WRITE_BUDGET_US. A transaction beyond its budget at
 *        the bus timing now loaded is refused (never sent).
 *   bit-banged: the same transactions clocked by GPIO at about 1 MHz (start-up read check, diagnosis).
 * Nothing in this port writes a status register; the driver never sends such a command. */

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/nor_policy.h"
#include "rp2atu/nordrv/nor_dev.h"
#include "rp2atu/port/spi_bus.h"

/* Interrupt-off budget of one read transaction (header + data, from CS low to CS high) and the part of it taken by
 * entry, FIFO latency and exit besides RU_SPI_XFER_OVERHEAD_CLOCKS: at 252 MHz and N 5 this leaves 83 data bytes per
 * read. */
#define RU_NS_IRQ_BUDGET_US 16u
#define RU_NS_IRQ_OVERHEAD_NS 1500u
/* Interrupt-off budget of one write transaction: command, 3 address bytes and a whole 256-byte page in one transaction
 * (the chip programs the page once) - about 42 us at the bus timing of both operating points (50 MHz). Long enough for
 * core 0's interrupt latency (core 1 runs the terminal and USB and is not affected); the UART receive FIFO is drained
 * by core 1. */
#define RU_NS_WRITE_BUDGET_US 48u
/* SCK clocks (header + dummy + data) of a read transaction within RU_NS_IRQ_BUDGET_US at the current clock and bus
 * timing - the driver's read_clocks_max (0 = no bus program). */
uint32_t ru_ns_read_clocks_max(void);
/* bytes (header + data) of a write transaction within RU_NS_WRITE_BUDGET_US at the current timing (0 = no program) */
uint32_t ru_ns_write_bytes_max(void);
/* the longest interrupt-off window of a read / a write since the last reset of the value (us, 0..1 us resolution) and
 * the same in SysTick clocks (meaningful only while SysTick runs at the system clock, bench) */
extern uint32_t ru_ns_irq_us_max, ru_ns_wirq_us_max;
extern uint32_t ru_ns_rd_cycles_max, ru_ns_wr_cycles_max;
/* transactions over the PIO bus, transactions refused for their budget */
extern uint32_t ru_ns_xfers, ru_ns_over_budget;

/* The two buses for ru_nd_attach. */
ru_nd_bus_t ru_ns_bus_pio(void);
ru_nd_bus_t ru_ns_bus_bb(void);
/* ru_nd_attach with the PIO bus and read_clocks_max set at once (the interrupt-off budget holds from the first read,
 * also for ru_nd_read_sfdp before ru_nd_init). Call ru_ns_budget again after every bus timing change. */
void ru_ns_attach(ru_nd_dev_t *d);
void ru_ns_budget(ru_nd_dev_t *d);

/* The read-path check of the start-up (needs an initialised driver d): (1) the SFDP signature (5Ah) over the PIO bus,
 * (2) the head sector (4 KB) read twice over the PIO bus, both reads equal to a bit-banged read of the same bytes. The
 * result for the NOR policy (rp2atu/nor_policy.h): RU_NOR_READ_SFDP or RU_NOR_READ_COMPARE_OK when (2) passed (and (1)
 * found the signature), else RU_NOR_READ_COMPARE_BAD. Read only; about 35 ms. */
ru_nor_read_t ru_ns_read_check(ru_nd_dev_t *d);

#endif
