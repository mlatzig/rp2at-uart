#ifndef RP2ATU_PORT_NOR_SPI_H
#define RP2ATU_PORT_NOR_SPI_H

/* NOR (W25Q128 on U$2) on the shared QSPI bus: CS2 GP7 by
 * software, SCK GP2 + SIO0-3 GP3-6 shared with the PSRAM (qspi_bus.h). Two transaction buses for the core driver
 * (rp2atu/nordrv/nor_dev.h):
 *   PIO: the PSRAM's program generator (rp2atu/psram/psram_prog.h) in its 1-bit side-set layout (SCK only) at period N
 *        and sample slot d, transactions encoded by ru_nd_encode; read transactions run from RAM with interrupts off
 *        (an RX FIFO left full would stretch a clock with the sample possibly after the chip's next edge).
 *   bit-banged: the same encoded transactions clocked by GPIO at about 1 MHz (ID check, diagnosis). */

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/nordrv/nor_dev.h"

#define RU_NS_PIN_CS2 7u

/* PIO timing (sys clocks): write period (command, address, write data), read period N, sample slot d (psram_prog.h),
 * synchronisers bypassed. The working point has write = read period; the margin sweep reads at other periods with the
 * header at the working write period. false = not buildable (old timing kept). Takes effect at once (reloaded if the
 * NOR owns the bus). */
bool ru_ns_set_timing(unsigned wr_period, unsigned period, unsigned sample, bool sync_bypass);
void ru_ns_get_timing(unsigned *period, unsigned *sample, bool *sync_bypass, unsigned *prog_len);
unsigned ru_ns_get_wr_period(void);

/* Interrupt-off budget of one read transaction: a read runs with interrupts off from CS low to
 * CS high. ru_ns_read_clocks_max = the SCK clocks (header + dummy + data) per read transaction that keep it within
 * RU_NS_IRQ_BUDGET_US at the current clock and timing, after RU_NS_IRQ_OVERHEAD_NS for entry, FIFO latency and exit;
 * the driver's read_clocks_max (nor_dev.h). */
#define RU_NS_IRQ_BUDGET_US 16u
#define RU_NS_IRQ_OVERHEAD_NS 1500u
uint32_t ru_ns_read_clocks_max(void);
/* the longest interrupt-off window of a read since the last reset of the value (us, timer; 0..1 us resolution) */
extern uint32_t ru_ns_irq_us_max;

/* The two buses for ru_nd_attach. */
ru_nd_bus_t ru_ns_bus_pio(void);
ru_nd_bus_t ru_ns_bus_bb(void);

/* Shared bus: called by ru_bus_take only. */
void ru_ns_park(void);
void ru_ns_unpark(void);

/* statistics of the PIO bus: transactions, read transactions whose state machine stalled on a full RX FIFO */
extern uint32_t ru_ns_xfers, ru_ns_rx_stalls;

#endif
