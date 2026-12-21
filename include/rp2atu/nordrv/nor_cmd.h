#ifndef RP2ATU_NORDRV_NOR_CMD_H
#define RP2ATU_NORDRV_NOR_CMD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Serial NOR flash (W25Q128 class, 3-byte addresses) on the shared QSPI bus of the board: command bytes, status
 * bits, the JEDEC ID table, and the transaction
 * encoding for the PIO program of rp2atu/psram/psram_prog.h in its 1-bit side-set layout (SCK only, CS2 by software).
 * Pure core: no SDK.
 *
 * Transaction encoding. The program clocks one nibble per SCK: `out pins, 4` drives SIO0-3 (= IO0 DI, IO1 DO,
 * IO2 /WP, IO3 /HOLD) during the write phase, `in pins, 4` samples them during the read phase. A segment is
 * [write nibbles - 1, read nibbles, write nibbles packed two per byte, high nibble first]; the read nibbles come back
 * packed the same way. A 1-bit (SPI) clock is the nibble 1110b | bit - DI carries the bit, /WP and /HOLD stay high
 * (no write protect, no hold, whether QE is set or not), DO is driven high while the chip leaves it high-Z; a 1-bit
 * input clock takes the bit from IO1. A 4-bit clock is the nibble itself (IO0 = bit 0). Dummy clocks are read
 * clocks whose nibbles are dropped.
 * Constraints of the program: per segment 1..256 write nibbles and 0..255 read nibbles, both even (autopull/autopush
 * at 8 bits); a read segment ends with one extra rising SCK edge when the sample slot is above 0 (harmless before CS
 * high, but a read can never continue in a second segment) - so a transaction is any number of write-only segments of
 * 256 nibbles followed by one last segment with the rest of the write nibbles and all read nibbles (at most
 * RU_ND_SEG_MAX_IN). */

#define RU_ND_PAGE 256u
#define RU_ND_SECTOR 4096u
#define RU_ND_BLOCK64 65536u
#define RU_ND_SFDP_SIZE 256u       /* the SFDP area we read: signature, header and the basic parameter table start */
#define RU_ND_MAX_SIZE (16u << 20) /* 3-byte addresses */

/* Commands (SPI framing unless noted; in QPI mode the same bytes in 4-bit framing) */
#define RU_ND_CMD_WREN 0x06u
#define RU_ND_CMD_RDSR1 0x05u
#define RU_ND_CMD_RDSR2 0x35u
#define RU_ND_CMD_RDSR3 0x15u
#define RU_ND_CMD_WRSR1 0x01u /* SR1, optionally SR2 as second byte */
#define RU_ND_CMD_WRSR2 0x31u
#define RU_ND_CMD_WRSR3 0x11u
#define RU_ND_CMD_RDID 0x9Fu
#define RU_ND_CMD_FAST_READ 0x0Bu /* 1-1-1, 8 dummy clocks */
#define RU_ND_CMD_QIO_READ 0xEBu  /* 1-4-4: M 2 clocks + 4 dummy; QPI: M 2 clocks + set-read-parameter dummies */
#define RU_ND_CMD_SFDP 0x5Au      /* 1-1-1 only: 3-byte address, 8 dummy clocks */
#define RU_ND_CMD_QOUT_READ 0x6Bu /* 1-1-4: 8 dummy clocks (bench speed comparison only) */
#define RU_ND_CMD_PP 0x02u        /* 1-1-1 / QPI 4-4-4 */
#define RU_ND_CMD_QPP 0x32u       /* 1-1-4 */
#define RU_ND_CMD_SE 0x20u        /* 4 KB */
#define RU_ND_CMD_BE64 0xD8u
#define RU_ND_CMD_CE 0xC7u
#define RU_ND_CMD_RESET_EN 0x66u
#define RU_ND_CMD_RESET 0x99u
#define RU_ND_CMD_QPI_ENTER 0x38u   /* FV/FW: needs QE */
#define RU_ND_CMD_QPI_EXIT 0xFFu    /* in QPI mode */
#define RU_ND_CMD_READ_PARAMS 0xC0u /* QPI only: P5-4 = dummy clocks (00 2, 01 4, 10 6, 11 8) */
#define RU_ND_CMD_RELEASE_PD 0xABu
#define RU_ND_MODE_BYTE 0xFFu       /* M7-0 of EBh: M5-4 != 10b, no continuous read mode */

/* Status bits */
#define RU_ND_SR1_BUSY 0x01u
#define RU_ND_SR1_WEL 0x02u
#define RU_ND_SR1_PROTECT 0x7Cu /* BP0-2, TB, SEC */
#define RU_ND_SR1_SRP0 0x80u
#define RU_ND_SR2_SRP1 0x01u
#define RU_ND_SR2_QE 0x02u
#define RU_ND_SR2_CMP 0x40u
#define RU_ND_SR2_SUS 0x80u
#define RU_ND_SR3_WPS 0x04u

/* Timeouts (us), datasheet maximum (W25Q128FV/JV) with margin */
#define RU_ND_TMO_WRSR_US 50000u      /* tW 15 ms */
#define RU_ND_TMO_PP_US 10000u        /* tPP 3 ms */
#define RU_ND_TMO_SE_US 1000000u      /* tSE 400 ms */
#define RU_ND_TMO_BE64_US 4000000u    /* tBE2 2 s */
#define RU_ND_TMO_CE_US 400000000u    /* tCE 200 s */
#define RU_ND_RESET_US 50u            /* tRST 30 us */
#define RU_ND_POLL_US 20u             /* pause between two BUSY polls (the bus is free meanwhile) */

/* Status decoding: one line "SR1 xxh SR2 xxh SR3 xxh (BUSY b WEL b QE b ...)"; returns the length (snprintf). */
int ru_nd_status_describe(uint8_t sr1, uint8_t sr2, uint8_t sr3, char *buf, size_t n);

/* JEDEC ID table */
typedef struct {
    bool valid;        /* a plausible ID (not 00/FF, capacity code 10h..20h) */
    bool known;        /* in the table */
    bool qpi_id;       /* this is the ID a chip reports in QPI mode (W25Q128FV: EF 60 18) */
    bool qpi_capable;  /* the part can do QPI (false: none; true: maybe - the FV/JV pair shares EF 40 18, run-time check) */
    const char *name;  /* "W25Q128" ..., "unknown" */
    uint32_t size;     /* bytes, at most RU_ND_MAX_SIZE (3-byte addresses) */
    uint32_t full_size;/* bytes of the part (> size for parts that need 4-byte addresses) */
} ru_nd_chip_t;
ru_nd_chip_t ru_nd_id_lookup(const uint8_t id[3]);

/* One transaction (CS low ... CS high). Phases: command (cmd_lanes), address of addr_bytes bytes and the optional
 * mode byte (addr_lanes), then either out data or dummy clocks + in data (data_lanes). n_out and n_in are not both
 * non-zero; dummy needs n_in. Lanes are 1 or 4. */
typedef struct {
    uint8_t cmd;
    uint8_t cmd_lanes;
    uint8_t addr_bytes; /* 0 or 3 */
    uint8_t addr_lanes;
    bool has_mode;
    uint8_t mode;
    uint8_t dummy;      /* dummy clocks */
    uint8_t data_lanes;
    uint32_t addr;
    const uint8_t *out;
    uint16_t n_out;
    uint8_t *in;
    uint16_t n_in;
} ru_nd_xfer_t;

#define RU_ND_SEG_MAX_OUT 256u /* write nibbles per segment */
#define RU_ND_SEG_MAX_IN 254u  /* read nibbles (even) */
#define RU_ND_TX_MAX 300u      /* encoded bytes of the largest transaction ru_nd_max_out allows */
#define RU_ND_RX_MAX (RU_ND_SEG_MAX_IN / 2u)

/* Largest n_in for dummy clocks and data lanes (0 if even the dummies do not fit or dummy is odd). */
uint32_t ru_nd_max_in(unsigned data_lanes, unsigned dummy);
/* Largest n_out per transaction: a whole page with 4 lanes, 32 bytes with 1 lane (keeps the encoded transaction
 * within RU_ND_TX_MAX; a page program may be split into several programs of the same page). */
uint32_t ru_nd_max_out(unsigned data_lanes);
/* Clock counts of a transaction: write clocks (command, address, mode, out data) and read clocks (dummy + in data). */
void ru_nd_clocks(const ru_nd_xfer_t *x, uint32_t *wr, uint32_t *rd);
/* Encodes x into tx (segments with headers); *tx_len = bytes to send, *rx_len = bytes that come back (the read
 * nibbles packed). false: bad lanes/phases, odd clock counts, n_in above ru_nd_max_in, or more than cap bytes. */
bool ru_nd_encode(const ru_nd_xfer_t *x, uint8_t *tx, uint32_t cap, uint32_t *tx_len, uint32_t *rx_len);
/* Re-encodes only the address of tx, an ru_nd_encode result of a transaction like x (same phases and lengths, any
 * address), for x->addr - the bytes ru_nd_encode would produce (a read loop encodes its header once and patches the
 * address per transaction). false (tx unchanged): no address, or the address does not lie in the first segment. */
bool ru_nd_patch_addr(const ru_nd_xfer_t *x, uint8_t *tx);
/* Extracts the in data of x from the rx bytes of ru_nd_encode's transaction (dummies dropped). */
void ru_nd_decode(const ru_nd_xfer_t *x, const uint8_t *rx);

#endif
