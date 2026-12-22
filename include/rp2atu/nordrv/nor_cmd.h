#ifndef RP2ATU_NORDRV_NOR_CMD_H
#define RP2ATU_NORDRV_NOR_CMD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rp2atu/psram/spi_prog.h"

/* Serial NOR flash (W25Q128 class, 3-byte addresses) on the shared 1-bit SPI bus of the board: command bytes, status
 * bits, the JEDEC ID table and the byte transaction. Pure core: no SDK.
 *
 * Transaction: CS low, the header bytes (command, 0 or 3 address bytes, dummy bytes), then either the out data bytes
 * or the in data bytes, CS high. On the bus (rp2atu/psram/spi_prog.h) the header and the out data are the write bytes,
 * the in data are the read bytes - one transaction carries a whole 256-byte page program (RU_ND_MAX_OUT) or up to
 * RU_ND_MAX_IN read bytes. */

#define RU_ND_PAGE 256u
#define RU_ND_SECTOR 4096u
#define RU_ND_BLOCK64 65536u
#define RU_ND_SFDP_SIZE 256u       /* the SFDP area we read: signature, header and the basic parameter table start */
#define RU_ND_MAX_SIZE (16u << 20) /* 3-byte addresses */

/* Commands (1-bit SPI) */
#define RU_ND_CMD_WREN 0x06u
#define RU_ND_CMD_RDSR1 0x05u
#define RU_ND_CMD_RDSR2 0x35u
#define RU_ND_CMD_RDSR3 0x15u
#define RU_ND_CMD_RDID 0x9Fu
#define RU_ND_CMD_FAST_READ 0x0Bu /* 3-byte address, 1 dummy byte */
#define RU_ND_CMD_SFDP 0x5Au      /* 3-byte address, 1 dummy byte */
#define RU_ND_CMD_PP 0x02u        /* page program, up to 256 bytes */
#define RU_ND_CMD_SE 0x20u        /* 4 KB */
#define RU_ND_CMD_BE64 0xD8u
#define RU_ND_CMD_CE 0xC7u
#define RU_ND_CMD_RESET_EN 0x66u
#define RU_ND_CMD_RESET 0x99u
#define RU_ND_CMD_RELEASE_PD 0xABu

/* Status bits */
#define RU_ND_SR1_BUSY 0x01u
#define RU_ND_SR1_WEL 0x02u
#define RU_ND_SR1_PROTECT 0x7Cu /* BP0-2, TB, SEC */
#define RU_ND_SR1_SRP0 0x80u
#define RU_ND_SR2_SRP1 0x01u
#define RU_ND_SR2_CMP 0x40u
#define RU_ND_SR2_SUS 0x80u
#define RU_ND_SR3_WPS 0x04u

/* Timeouts (us), datasheet maximum (W25Q128FV/JV) with margin */
#define RU_ND_TMO_PP_US 10000u        /* tPP 3 ms */
#define RU_ND_TMO_SE_US 1000000u      /* tSE 400 ms */
#define RU_ND_TMO_BE64_US 4000000u    /* tBE2 2 s */
#define RU_ND_TMO_CE_US 400000000u    /* tCE 200 s */
#define RU_ND_RESET_US 50u            /* tRST 30 us */
#define RU_ND_POLL_US 20u             /* pause between two BUSY polls (the bus is free meanwhile) */

/* Status decoding: one line "SR1 xxh SR2 xxh SR3 xxh (BUSY b WEL b ...)"; returns the length (snprintf). */
int ru_nd_status_describe(uint8_t sr1, uint8_t sr2, uint8_t sr3, char *buf, size_t n);

/* JEDEC ID table */
typedef struct {
    bool valid;        /* a plausible ID (not 00/FF, capacity code 10h..20h) */
    bool known;        /* in the table */
    const char *name;  /* "W25Qxx" ..., "unknown" */
    uint32_t size;     /* bytes, at most RU_ND_MAX_SIZE (3-byte addresses) */
    uint32_t full_size;/* bytes of the part (> size for parts that need 4-byte addresses) */
} ru_nd_chip_t;
ru_nd_chip_t ru_nd_id_lookup(const uint8_t id[3]);

/* One transaction (CS low ... CS high): command, address of addr_bytes bytes (MSB first), dummy bytes, then either
 * out data or in data (n_out and n_in are not both non-zero). */
typedef struct {
    uint8_t cmd;
    uint8_t addr_bytes; /* 0 or 3 */
    uint8_t dummy;      /* dummy bytes (8 clocks each, sent as FFh), 0 or 1 */
    uint32_t addr;
    const uint8_t *out;
    uint16_t n_out;
    uint8_t *in;
    uint16_t n_in;
} ru_nd_xfer_t;

#define RU_ND_HDR_MAX 5u                                   /* command + 3 address bytes + 1 dummy byte */
#define RU_ND_MAX_WRITE RU_SPI_PROG_MAX_WRITE              /* header + out bytes per transaction */
#define RU_ND_MAX_OUT (RU_ND_MAX_WRITE - 4u)               /* out bytes behind command + address: a whole page */
#define RU_ND_MAX_IN RU_SPI_PROG_MAX_READ                  /* in bytes per transaction */

/* The header bytes of x (command, address, dummy bytes) into hdr; returns their number (1..RU_ND_HDR_MAX). */
uint32_t ru_nd_hdr(const ru_nd_xfer_t *x, uint8_t hdr[RU_ND_HDR_MAX]);
/* true if x is a valid transaction: addr_bytes 0 or 3, dummy 0 or 1, not both out and in data, buffers present for
 * non-zero lengths, header + out bytes <= RU_ND_MAX_WRITE, in bytes <= RU_ND_MAX_IN. */
bool ru_nd_xfer_ok(const ru_nd_xfer_t *x);
/* SCK clocks of a transaction: write clocks (header and out data) and read clocks (in data). */
void ru_nd_clocks(const ru_nd_xfer_t *x, uint32_t *wr, uint32_t *rd);

#endif
