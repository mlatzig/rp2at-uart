#ifndef RP2ATU_PSRAM_CMD_H
#define RP2ATU_PSRAM_CMD_H

#include <stdbool.h>
#include <stdint.h>

/* Commands, transaction headers and burst limits of the APS6404L (8 MB, 3.3 V) on the PIO program of psram_prog.h.
 * A QPI transaction is: CS low, header bytes [write nibbles - 1, read nibbles, command,
 * address 23..16, 15..8, 7..0], for a write the data bytes; for a read the nibbles come back - the first
 * RU_PSRAM_WAIT_BYTES of them are the 6 wait clocks of command EBh and are dropped by the driver - then CS high.
 * Pure core: no SDK. */

#define RU_PSRAM_SIZE (8u << 20)
#define RU_PSRAM_PAGE 1024u           /* a burst must not cross a page */
#define RU_PSRAM_MAX_XFER 64u         /* bytes per transaction (also bounded by ru_psram_max_burst*) */
#define RU_PSRAM_HDR_LEN 6u
#define RU_PSRAM_WAIT_BYTES 3u        /* EBh: 6 wait clocks = 3 discarded bytes */
#define RU_PSRAM_TCEM_NS 8000u        /* CS low at most 8 us (self refresh) */
#define RU_PSRAM_TCEM_BUDGET_NS (RU_PSRAM_TCEM_NS - 1000u) /* bursts are sized for 7 us: 1 us margin for stalls that stretch CS */
/* APS6404L datasheet: CS high between two transactions at least tCPH = 18 ns */
#define RU_PSRAM_TCPH_NS 18u

/* Commands (SPI unless noted) */
#define RU_PSRAM_CMD_RESET_EN 0x66u
#define RU_PSRAM_CMD_RESET 0x99u
#define RU_PSRAM_CMD_READ_ID 0x9Fu   /* SPI only: 3 address bytes (0), then MF, KGD, EID... */
#define RU_PSRAM_CMD_QPI_ENTER 0x35u
#define RU_PSRAM_CMD_QPI_EXIT 0xF5u  /* in QPI mode */
#define RU_PSRAM_CMD_READ_SPI 0x03u  /* SPI: read without wait clocks, up to 33 MHz */
#define RU_PSRAM_CMD_FAST_READ 0x0Bu /* SPI: 8 dummy clocks */
#define RU_PSRAM_CMD_READ 0xEBu      /* QPI quad fast read, 6 wait clocks */
#define RU_PSRAM_CMD_WRITE 0x02u     /* write (SPI and QPI); 38h does nothing in QPI mode */
#define RU_PSRAM_ID_MF 0x0Du         /* manufacturer: AP Memory */
#define RU_PSRAM_ID_KGD_GOOD 0x5Du   /* known good die */

/* Sys clocks CS must stay high between transactions at sys_hz: ceil(tCPH / T_sys), at least 1. */
uint32_t ru_psram_cs_high_clocks(uint32_t sys_hz);
/* true if the 9Fh answer is an APS6404L with a good die. */
bool ru_psram_id_ok(uint8_t mf, uint8_t kgd);
/* SPI header [cmd, addr 23..16, 15..8, 7..0] (0Bh needs a dummy byte after it); false: addr past the end. */
bool ru_psram_spi_hdr(uint8_t hdr[4], uint8_t cmd, uint32_t addr);

/* QPI headers; false: len 0 or > RU_PSRAM_MAX_XFER, past the end, or crossing a page. */
bool ru_psram_read_hdr(uint8_t hdr[RU_PSRAM_HDR_LEN], uint32_t addr, uint32_t len);
bool ru_psram_write_hdr(uint8_t hdr[RU_PSRAM_HDR_LEN], uint32_t addr, uint32_t len);

/* Reference only (SCK-based model without CPU overhead; the drivers use ru_psram_max_burst_periods): longest read burst
 * (bytes, <= RU_PSRAM_MAX_XFER) that keeps CS low for at most RU_PSRAM_TCEM_BUDGET_NS at SCK sck_hz (8 command/address
 * clocks + 2 * RU_PSRAM_WAIT_BYTES wait clocks + 2 per byte); 0 if not even 1 byte fits. */
uint32_t ru_psram_max_burst(uint32_t sck_hz);
/* Fixed CPU overhead of one QPI transaction inside its interrupt-off window (header push, FIFO latency, end), measured
 * on the board (bench p speed: 88..96 sys clocks at 125/200 MHz), rounded up. */
#define RU_PSRAM_XFER_OVERHEAD_CLOCKS 100u
/* Longest burst with sys-clock resolution (psram_prog.h): the header at wr_period and the reads at rd_period sys clocks
 * per SCK - reads 8 * wr + (6 + 2n) * rd, writes (8 + 2n) * wr sys clocks, each plus RU_PSRAM_XFER_OVERHEAD_CLOCKS,
 * within RU_PSRAM_TCEM_BUDGET_NS; the smaller of both limits, at most RU_PSRAM_MAX_XFER; 0 if 1 byte does not fit. */
uint32_t ru_psram_max_burst_periods(uint32_t sys_hz, unsigned wr_period, unsigned rd_period);
/* Largest power of two <= burst and <= RU_PSRAM_MAX_XFER (0 for 0): bursts that never cross a 1-KB page. */
uint32_t ru_psram_pow2_burst(uint32_t burst);
/* Test pattern byte for address addr in pass seed (address and seed mixed, so stuck/aliased address lines show). */
uint8_t ru_psram_pattern(uint32_t addr, uint32_t seed);

#endif
