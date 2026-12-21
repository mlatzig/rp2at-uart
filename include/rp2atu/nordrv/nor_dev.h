#ifndef RP2ATU_NORDRV_NOR_DEV_H
#define RP2ATU_NORDRV_NOR_DEV_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/nordrv/nor_cmd.h"

/* NOR driver logic over an abstract transaction bus: reset/recovery, ID, status, QE, QPI
 * detection, read, page program, erase, BUSY poll with timeouts. Pure core; the board port supplies the bus
 * (PIO or bit-banged, src/hw/nor_spi.c), the host tests a chip model. */

typedef struct {
    void *ctx;
    /* one transaction (CS low .. CS high); false = refused (not encodable / bus not available) */
    bool (*xfer)(void *ctx, const ru_nd_xfer_t *x);
    /* microseconds, free running (wraps) */
    uint32_t (*now_us)(void *ctx);
    /* waits at least us microseconds (the bus is free meanwhile) */
    void (*wait_us)(void *ctx, uint32_t us);
} ru_nd_bus_t;

typedef enum {
    RU_ND_MODE_SPI = 0, /* QE not set: 0Bh 1-1-1 reads, 02h 1-1-1 programs */
    RU_ND_MODE_QUAD,    /* QE set, commands 1-bit: EBh 1-4-4 reads, 32h 1-1-4 programs */
    RU_ND_MODE_QPI,     /* QE set, everything 4-bit (FV/FW): EBh 4-4-4, 02h 4-4-4 */
} ru_nd_mode_t;

#define RU_ND_OK 0
#define RU_ND_ERR_BUS (-1)     /* transaction refused */
#define RU_ND_ERR_TIMEOUT (-2) /* BUSY did not clear in time */
#define RU_ND_ERR_WEL (-3)     /* write enable did not latch */
#define RU_ND_ERR_RANGE (-4)   /* address/length outside the chip or unaligned erase */
#define RU_ND_ERR_ID (-5)      /* no chip / implausible ID */
#define RU_ND_ERR_QE (-6)      /* QE bit could not be set */
#define RU_ND_ERR_NONE (-7)    /* not initialised */
#define RU_ND_ERR_BUSY (-8)    /* write enable ignored because the chip is still busy (after a timeout) */

const char *ru_nd_err_name(int rc);
const char *ru_nd_mode_name(ru_nd_mode_t m); /* "1-1-1", "1-4-4", "4-4-4 QPI" */

/* QPI EBh: Set Read Parameters P5-4 = 10b = 6 dummy clocks. As in the W25Q128FV datasheet (QPI mode: the M7-0
 * clocks count as dummy clocks), confirmed on the board: the data follows 4 clocks after M7-0; with
 * P5-4 = 01b it follows 2 clocks after M7-0 - so C0h takes effect. The driver sends C0h after every QPI entry. */
#define RU_ND_QPI_READ_PARAMS 0x20u
#define RU_ND_QPI_DUMMY 4u
#define RU_ND_QUAD_DUMMY 4u  /* EBh 1-4-4 after M7-0 */
#define RU_ND_FAST_DUMMY 8u  /* 0Bh 1-1-1 */

typedef struct {
    ru_nd_bus_t bus;
    ru_nd_mode_t mode;
    bool ready;           /* ru_nd_init succeeded */
    uint8_t id[3];        /* SPI-mode JEDEC ID */
    uint8_t qpi_idv[3];   /* ID read in QPI mode by the detection (zero if not tried) */
    ru_nd_chip_t chip;
    uint32_t size;
    uint8_t qpi_dummy;    /* read dummy clocks in QPI mode */
    /* statistics */
    uint32_t polls;       /* status reads while waiting */
    uint32_t last_wait_us;/* duration of the last BUSY wait */
    uint32_t max_prog_us; /* longest page program wait */
    bool qe_written;      /* the last init wrote the non-volatile QE bit */
    /* QPI detection: the 4-4-4 read was compared against a usable 1-4-4 reference (ru_nd_ref_usable) at
     * qpi_ref_addr; false with QPI active = only the ID check passed (blank chip: nothing to compare, "QPI unverified") */
    bool qpi_verified;
    uint32_t qpi_ref_addr;
    /* SCK clocks (command, address, mode, dummy and data) per read transaction, 0 = as many as one transaction can
     * encode. The port bounds it by its interrupt-off budget (a read transaction runs with interrupts off). */
    uint16_t read_clocks_max;
} ru_nd_dev_t;

/* Options of ru_nd_init */
typedef struct {
    bool set_qe;   /* set QE (non-volatile, written only if not set yet) */
    bool try_qpi;  /* enter QPI if the part has it (38h + QPI ID check + read compare); else stays 1-4-4 */
} ru_nd_init_opts_t;

/* Binds the bus; mode SPI, not ready. */
void ru_nd_attach(ru_nd_dev_t *d, const ru_nd_bus_t *bus);
/* Recovery from any mode (QPI, continuous read, power-down, a half sent command): 16 clocks with all IO high, QPI
 * exit (FFh, 4-bit), reset 66h/99h 4-bit, QPI exit again, reset 66h/99h 1-bit, tRST, release power-down ABh. Leaves
 * the chip in SPI mode; d->mode = SPI (QE stays as stored in the chip). */
int ru_nd_recover(ru_nd_dev_t *d);
/* JEDEC ID (9Fh) in the current mode. */
int ru_nd_read_id(ru_nd_dev_t *d, uint8_t id[3]);
/* Status register 1..3 in the current mode. */
int ru_nd_read_sr(ru_nd_dev_t *d, unsigned which, uint8_t *v);
/* Recovery, ID (plausible, else RU_ND_ERR_ID), size, then (opts) QE and QPI. The QPI check compares against the
 * first usable 256-byte area (ru_nd_ref_usable) of a few addresses spread over the chip, read in 1-4-4; none usable
 * (blank chip): QPI on the ID check alone, qpi_verified false. */
int ru_nd_init(ru_nd_dev_t *d, const ru_nd_init_opts_t *opts);
/* Polls SR1 until BUSY is clear; RU_ND_ERR_TIMEOUT after timeout_us. */
int ru_nd_wait_ready(ru_nd_dev_t *d, uint32_t timeout_us);
/* 06h and check WEL in SR1 (RU_ND_ERR_WEL; RU_ND_ERR_BUSY if BUSY is set instead). */
int ru_nd_write_enable(ru_nd_dev_t *d);
/* Sets QE (non-volatile) unless set; *written = it was written. In SPI or QUAD mode only. */
int ru_nd_set_qe(ru_nd_dev_t *d, bool *written);
/* QPI detection (needs QE): 38h, ID in QPI must be the chip's (EF 40 18 or EF 60 18 for the same capacity), then
 * the first ref_len bytes (<= 256) at ref_addr read in QPI must equal ref (read before in 1-4-4); else FFh back to
 * 1-4-4. true = QPI active. */
bool ru_nd_try_qpi(ru_nd_dev_t *d, uint32_t ref_addr, const uint8_t *ref, uint32_t ref_len);
/* After ru_nd_init without try_qpi: the same attempt as try_qpi makes (needs mode QUAD and a QPI-capable part; reference
 * area chosen as described at ru_nd_init). true = QPI active. */
bool ru_nd_try_qpi_auto(ru_nd_dev_t *d);
/* Leaves QPI (FFh) if active; mode QUAD afterwards (or SPI without QE). */
int ru_nd_exit_qpi(ru_nd_dev_t *d);

/* A reference for the QPI read check is usable if no shift by 1..RU_ND_REF_SHIFT_MAX nibbles maps it onto itself
 * (a blank or periodic area would also match a read with the wrong number of dummy clocks) and len >= 16. */
#define RU_ND_REF_SHIFT_MAX 8u
bool ru_nd_ref_usable(const uint8_t *ref, uint32_t len);
/* The read transaction of the current mode (0Bh 1-1-1, EBh 1-4-4 or EBh 4-4-4) without address and data. */
void ru_nd_read_xfer(const ru_nd_dev_t *d, ru_nd_xfer_t *x);
/* Data bytes per transaction of read template t: as many as one transaction encodes (ru_nd_max_in), at most what
 * fits into clocks_max SCK clocks with t's command, address, mode and dummy clocks (0 = no limit); at least 1. */
uint32_t ru_nd_read_chunk(const ru_nd_xfer_t *t, uint32_t clocks_max);

/* Read any range (chunked transactions of ru_nd_read_chunk(read_clocks_max); wraps past the end are refused). */
int ru_nd_read(ru_nd_dev_t *d, uint32_t addr, uint8_t *buf, uint32_t len);
/* Program any range: split at page ends (never wraps inside a page), each part WREN + program + BUSY wait.
 * Re-programming: a page (or part of it) that was programmed before may be programmed again; the chip ANDs the new
 * data into the cell contents, so only 1 -> 0 transitions take effect (a "done" byte FFh -> 00h in a written page).
 * Callers that need exact contents erase first. */
int ru_nd_program(ru_nd_dev_t *d, uint32_t addr, const uint8_t *buf, uint32_t len);
/* Reads the SFDP area (5Ah, 1-bit framing with 8 dummy clocks and a 3-byte address; offsets 0..RU_ND_SFDP_SIZE-1,
 * the signature "SFDP" = 53 46 44 50 sits at 0). Works before ru_nd_init completes (the ID need not be known) but
 * not in QPI mode (RU_ND_ERR_BUS: leave QPI first); the caller treats a chip without SFDP (all FFh/00h) as such. */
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
