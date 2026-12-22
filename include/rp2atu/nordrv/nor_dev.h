#ifndef RP2ATU_NORDRV_NOR_DEV_H
#define RP2ATU_NORDRV_NOR_DEV_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/nordrv/nor_cmd.h"

/* NOR driver logic over an abstract transaction bus: reset/recovery, ID, status, read, page program, erase, BUSY poll
 * with timeouts. Everything runs in 1-bit SPI (1-1-1): 0Bh reads, 02h page programs of up to 256 bytes in one
 * transaction. Pure core; the board port supplies the bus (src/hw/nor_spi.c), the host tests a chip model. */

typedef struct {
    void *ctx;
    /* one transaction (CS low .. CS high); false = refused (not valid / bus not available) */
    bool (*xfer)(void *ctx, const ru_nd_xfer_t *x);
    /* microseconds, free running (wraps) */
    uint32_t (*now_us)(void *ctx);
    /* waits at least us microseconds (the bus is free meanwhile) */
    void (*wait_us)(void *ctx, uint32_t us);
} ru_nd_bus_t;

#define RU_ND_OK 0
#define RU_ND_ERR_BUS (-1)     /* transaction refused */
#define RU_ND_ERR_TIMEOUT (-2) /* BUSY did not clear in time */
#define RU_ND_ERR_WEL (-3)     /* write enable did not latch */
#define RU_ND_ERR_RANGE (-4)   /* address/length outside the chip or unaligned erase */
#define RU_ND_ERR_ID (-5)      /* no chip / implausible ID */
#define RU_ND_ERR_NONE (-7)    /* not initialised */
#define RU_ND_ERR_BUSY (-8)    /* write enable ignored because the chip is still busy (after a timeout) */

const char *ru_nd_err_name(int rc);

#define RU_ND_FAST_DUMMY 1u /* 0Bh / 5Ah: one dummy byte */

typedef struct {
    ru_nd_bus_t bus;
    bool ready;           /* ru_nd_init succeeded */
    uint8_t id[3];        /* JEDEC ID */
    ru_nd_chip_t chip;
    uint32_t size;
    /* statistics */
    uint32_t polls;       /* status reads while waiting */
    uint32_t last_wait_us;/* duration of the last BUSY wait */
    uint32_t max_prog_us; /* longest page program wait */
    /* SCK clocks (header and data) per read transaction, 0 = as many as one transaction can carry (RU_ND_MAX_IN).
     * The port bounds it by its interrupt-off budget (a read transaction runs with interrupts off). */
    uint16_t read_clocks_max;
} ru_nd_dev_t;

/* Binds the bus; not ready. */
void ru_nd_attach(ru_nd_dev_t *d, const ru_nd_bus_t *bus);
/* Recovery (a power-down, a half sent command): reset 66h/99h, tRST, release power-down ABh. */
int ru_nd_recover(ru_nd_dev_t *d);
/* JEDEC ID (9Fh). */
int ru_nd_read_id(ru_nd_dev_t *d, uint8_t id[3]);
/* Status register 1..3. */
int ru_nd_read_sr(ru_nd_dev_t *d, unsigned which, uint8_t *v);
/* Recovery, ID (plausible, else RU_ND_ERR_ID - nothing is written to the chip), size. */
int ru_nd_init(ru_nd_dev_t *d);
/* Polls SR1 until BUSY is clear; RU_ND_ERR_TIMEOUT after timeout_us. */
int ru_nd_wait_ready(ru_nd_dev_t *d, uint32_t timeout_us);
/* The read transaction (0Bh, 3 address bytes, 1 dummy byte) without address and data. */
void ru_nd_read_xfer(const ru_nd_dev_t *d, ru_nd_xfer_t *x);
/* Data bytes per transaction of read template t: as many as one transaction carries (RU_ND_MAX_IN), at most what
 * fits into clocks_max SCK clocks with t's header (0 = no limit); 0 if not even one data byte fits (the reads then
 * fail with RU_ND_ERR_BUS - never a transaction beyond the budget). */
uint32_t ru_nd_read_chunk(const ru_nd_xfer_t *t, uint32_t clocks_max);

/* Read any range (chunked transactions of ru_nd_read_chunk(read_clocks_max); wraps past the end are refused;
 * RU_ND_ERR_BUS without sending anything if read_clocks_max leaves no room for a data byte). */
int ru_nd_read(ru_nd_dev_t *d, uint32_t addr, uint8_t *buf, uint32_t len);
/* Program any range: split at page ends (never wraps inside a page), each part WREN + one 02h transaction (a whole
 * page at most) + BUSY wait.
 * Re-programming: a page (or part of it) that was programmed before may be programmed again; the chip ANDs the new
 * data into the cell contents, so only 1 -> 0 transitions take effect (a "done" byte FFh -> 00h in a written page).
 * Callers that need exact contents erase first. */
int ru_nd_program(ru_nd_dev_t *d, uint32_t addr, const uint8_t *buf, uint32_t len);
/* Reads the SFDP area (5Ah with a 3-byte address and 1 dummy byte; offsets 0..RU_ND_SFDP_SIZE-1, the signature
 * "SFDP" = 53 46 44 50 sits at 0). Works before ru_nd_init completes (the ID need not be known); the caller treats a
 * chip without SFDP (all FFh/00h) as such. */
int ru_nd_read_sfdp(ru_nd_dev_t *d, uint32_t addr, uint8_t *buf, uint32_t len);
/* Asynchronous erase: WREN + 20h (block64 false, 4 KB) or D8h (64 KB) at the aligned addr, returns without waiting.
 * The chip is busy until ru_nd_busy reports false (typ. 45 ms / 150 ms, max 400 ms / 2 s); only status reads (and
 * the PSRAM, which shares the pins but not CS) may be used meanwhile. RU_ND_ERR_BUSY: the chip was still busy. */
int ru_nd_erase_start(ru_nd_dev_t *d, uint32_t addr, bool block64);
/* One SR1 read: *busy = BUSY bit set. Counts one poll. */
int ru_nd_busy(ru_nd_dev_t *d, bool *busy);
/* Erase the 4 KB sector / 64 KB block at addr (aligned), or the whole chip; WREN + command + BUSY wait. */
int ru_nd_erase_sector(ru_nd_dev_t *d, uint32_t addr);
int ru_nd_erase_block64(ru_nd_dev_t *d, uint32_t addr);
int ru_nd_erase_chip(ru_nd_dev_t *d);

#endif
