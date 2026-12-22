#ifndef RP2ATU_PSRAM_SPI_PROG_H
#define RP2ATU_PSRAM_SPI_PROG_H

#include <stdbool.h>
#include <stdint.h>

/* A 1-bit SPI (mode 0) PIO program with sys-clock resolution (RP2040 PIO) for the PSRAM and the NOR on the shared
 * bus: SCK by side-set (1 bit, 4 delay bits), MOSI by `out pins, 1`, MISO by `in pins, 1`; CS by software. The state
 * machine runs at clkdiv 1; every SCK period is N sys clocks (high phase N / 2 first, then the low phase), and the
 * read sample (`in`) sits at any sys clock d = 0 .. 2N - 1 after the rising SCK edge of its bit. Pure core: the
 * instruction words are encoded here; the port loads them with pio_add_program (relocation adds the load offset to
 * the JMP targets, which are relative to the program start here).
 *
 * Port configuration: out shift left (MSB first), autopull OFF, pull threshold 8; in shift left, autopush ON at 8.
 * Transaction: one 32-bit header word (ru_spi_prog_header: write bits - 1 in bits 31..16, read bits in 15..0), then
 * the write bytes as 8-bit FIFO writes (the bus replicates a byte over the word, the program takes bits 31..24); the
 * program clocks all write bits out, then (read bits > 0) clocks the read bits in, one byte per RX FIFO entry, and
 * waits at instruction 0 for the next header with SCK low (TX stall = idle: CS may rise). A read ends its last loop
 * pass d - 1 sys clocks after the period of its last bit: one more SCK pulse for d >= 1 (two for d > N), the last one
 * possibly short, still inside the transaction (CS low) - the chip only shifts out bits nobody reads. */

#define RU_SPI_PROG_MAX 32u        /* a whole RP2040 PIO instruction memory */
#define RU_SPI_PROG_PERIOD_MIN 4u
#define RU_SPI_PROG_PERIOD_MAX 16u
#define RU_SPI_PROG_MAX_WRITE 260u /* bytes per transaction: command + 3 address bytes + a 256-byte page */
#define RU_SPI_PROG_MAX_READ 1024u /* bytes per transaction */
#define RU_SPI_PROG_LOOP 8u        /* first instruction after the fixed part (pre-roll, then the read loop) */
/* Fixed CPU overhead of one transaction inside its interrupt-off window (header push, FIFO latency, end), sys clocks */
#define RU_SPI_XFER_OVERHEAD_CLOCKS 100u

typedef struct {
    unsigned period; /* sys clocks per SCK, write and read */
    unsigned sample; /* the read's `in` runs `sample` sys clocks after the rising SCK edge of its bit, 0 .. 2 * period - 1 */
} ru_spi_prog_params_t;

typedef struct {
    uint16_t ins[RU_SPI_PROG_MAX];
    uint8_t len;
} ru_spi_prog_t;

/* Builds the program; false (out unchanged) for a period outside RU_SPI_PROG_PERIOD_MIN..MAX or sample >= 2 * period. */
bool ru_spi_prog_build(const ru_spi_prog_params_t *p, ru_spi_prog_t *out);
/* The header word of a transaction with nw write bytes and nr read bytes; false for nw 0 or above
 * RU_SPI_PROG_MAX_WRITE, nr above RU_SPI_PROG_MAX_READ. (Inline: once per transaction, kept out of flash calls.) */
static inline bool ru_spi_prog_header(uint32_t nw, uint32_t nr, uint32_t *word)
{
    if (nw == 0u || nw > RU_SPI_PROG_MAX_WRITE || nr > RU_SPI_PROG_MAX_READ)
        return false;
    *word = (8u * nw - 1u) << 16 | 8u * nr;
    return true;
}
/* Largest payload (bytes after hdr_bytes command/address/dummy bytes) of one transaction that stays within budget_ns
 * at sys_hz, with clocks_per_byte sys clocks per byte on the wire and RU_SPI_XFER_OVERHEAD_CLOCKS; 0 if none fits.
 * (Inline: the ports use it without linking this module.) */
static inline uint32_t ru_spi_max_payload(uint32_t sys_hz, uint32_t clocks_per_byte, unsigned hdr_bytes,
                                          uint32_t budget_ns)
{
    const uint64_t clocks = (uint64_t)sys_hz * budget_ns / 1000000000u;
    if (clocks_per_byte == 0u || clocks <= RU_SPI_XFER_OVERHEAD_CLOCKS)
        return 0u;
    const uint64_t bytes = (clocks - RU_SPI_XFER_OVERHEAD_CLOCKS) / clocks_per_byte;
    return bytes > hdr_bytes ? (uint32_t)(bytes - hdr_bytes) : 0u;
}

/* The longest run of zero entries in err[0..n-1]: its first index in *first, its length in *len (0 = none); of equally
 * long runs the earliest. (Evaluation of a sample-slot sweep.) */
void ru_spi_prog_window(const uint32_t *err, unsigned n, unsigned *first, unsigned *len);

/* true if all n bytes are FFh or all are 00h (an erased or zeroed block: reads the same under a one-bit shift, so it
 * proves nothing about a read path) */
static inline bool ru_spi_bytes_uniform(const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 1u; i < n; i++)
        if (p[i] != p[0])
            return false;
    return n == 0u || p[0] == 0xFFu || p[0] == 0x00u;
}

#endif
