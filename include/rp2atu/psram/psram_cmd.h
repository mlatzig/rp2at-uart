#ifndef RP2ATU_PSRAM_CMD_H
#define RP2ATU_PSRAM_CMD_H

#include <stdbool.h>
#include <stdint.h>

/* Commands, transaction headers and burst limits of the APS6404L (8 MB, 3.3 V) on the 1-bit SPI bus
 * (rp2atu/psram/spi_prog.h). A transaction is: CS low, the header bytes, then for a write the data bytes, for a read
 * the data bytes coming back, CS high. Read = 0Bh (fast read: command, 3 address bytes, 1 dummy byte = 8 dummy clocks,
 * valid at every SCK), write = 02h (command, 3 address bytes). Pure core: no SDK. */

#define RU_PSRAM_SIZE (8u << 20)
#define RU_PSRAM_PAGE 1024u           /* a burst must not cross a page */
#define RU_PSRAM_MAX_XFER 64u         /* data bytes per transaction (also bounded by ru_psram_spi_burst) */
#define RU_PSRAM_READ_HDR_LEN 5u      /* 0Bh, address 23..16, 15..8, 7..0, dummy */
#define RU_PSRAM_WRITE_HDR_LEN 4u     /* 02h, address 23..16, 15..8, 7..0 */
#define RU_PSRAM_TCEM_NS 8000u        /* CS low at most 8 us (self refresh) */
#define RU_PSRAM_TCEM_BUDGET_NS (RU_PSRAM_TCEM_NS - 1000u) /* bursts are sized for 7 us: 1 us margin for stalls that stretch CS */
/* APS6404L datasheet: CS high between two transactions at least tCPH = 18 ns */
#define RU_PSRAM_TCPH_NS 18u
/* The smallest burst the cache backend accepts: a 32-byte line is split into at most 4 transactions. */
#define RU_PSRAM_MIN_BURST 8u

/* Commands (SPI) */
#define RU_PSRAM_CMD_RESET_EN 0x66u
#define RU_PSRAM_CMD_RESET 0x99u
#define RU_PSRAM_CMD_READ_ID 0x9Fu   /* 3 address bytes (0), then MF, KGD, EID... */
#define RU_PSRAM_CMD_FAST_READ 0x0Bu /* 8 dummy clocks */
#define RU_PSRAM_CMD_WRITE 0x02u
#define RU_PSRAM_ID_MF 0x0Du         /* manufacturer: AP Memory */
#define RU_PSRAM_ID_KGD_GOOD 0x5Du   /* known good die */

/* Sys clocks CS must stay high between transactions at sys_hz: ceil(tCPH / T_sys), at least 1. */
uint32_t ru_psram_cs_high_clocks(uint32_t sys_hz);
/* true if the 9Fh answer is an APS6404L with a good die. */
bool ru_psram_id_ok(uint8_t mf, uint8_t kgd);
/* Header [cmd, addr 23..16, 15..8, 7..0] of any command; false: addr past the end. */
bool ru_psram_spi_hdr(uint8_t hdr[4], uint8_t cmd, uint32_t addr);

/* Read header [0Bh, address, dummy 00h] and write header [02h, address] of a burst; false: len 0 or above
 * RU_PSRAM_MAX_XFER, past the end, or crossing a page. */
bool ru_psram_read_hdr(uint8_t hdr[RU_PSRAM_READ_HDR_LEN], uint32_t addr, uint32_t len);
bool ru_psram_write_hdr(uint8_t hdr[RU_PSRAM_WRITE_HDR_LEN], uint32_t addr, uint32_t len);

/* The burst of the bus: the largest power of two <= RU_PSRAM_MAX_XFER whose read transaction (5 header bytes + data)
 * and write transaction (4 header bytes + data) both stay within RU_PSRAM_TCEM_BUDGET_NS at sys_hz with period sys
 * clocks per SCK and RU_SPI_XFER_OVERHEAD_CLOCKS per transaction (8 * period sys clocks per byte); 0 if not even one
 * byte fits. */
uint32_t ru_psram_spi_burst(uint32_t sys_hz, unsigned period);
/* Largest power of two <= burst and <= RU_PSRAM_MAX_XFER (0 for 0): bursts that never cross a 1-KB page. */
uint32_t ru_psram_pow2_burst(uint32_t burst);
/* true if burst can serve the cache: a power of two from RU_PSRAM_MIN_BURST to RU_PSRAM_MAX_XFER (it divides a 1-KB
 * page and a line of any power-of-two size). */
bool ru_psram_burst_ok(uint32_t burst);
/* Transactions for one cache line of line bytes at burst bytes each (line / burst, at least 1); 0 if burst is not
 * ru_psram_burst_ok. */
uint32_t ru_psram_line_xfers(uint32_t line, uint32_t burst);
/* Test pattern byte for address addr in pass seed (address and seed mixed, so stuck/aliased address lines show). */
uint8_t ru_psram_pattern(uint32_t addr, uint32_t seed);

#endif
