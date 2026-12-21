#ifndef RP2ATU_PSRAM_TEST_H
#define RP2ATU_PSRAM_TEST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The PSRAM's memory test: patterns, address-line walk, exact failure description.
 * Pure core: the chip is reached through ru_psram_test_io_t byte-range callbacks (SPI or QPI backend of the port, or a
 * simulated memory in the unit tests).
 *
 * One block of RU_PSRAM_TEST_BLOCK bytes at the start of every 1 MB region (8 MB chip: 8 x 32 KB = 256 KB), four
 * passes; each pass first writes all blocks, then reads all back (so aliased address lines show up in pass 3):
 *   pass 0: 00h at even, FFh at odd addresses     pass 1: FFh at even, 00h at odd addresses
 *   pass 2: 0Fh at even, F0h at odd addresses (every nibble 0 -> F -> 0)
 *   pass 3: ru_psram_pattern(addr, RU_PSRAM_TEST_SEED) (address-dependent; stays in place for ru_psram_test_check)
 * Between pass 2 and pass 3 the address walk (reported as pass RU_PSRAM_TEST_PASS_WALK = 4): one burst at 0 and one at
 * 1 << b for b = log2(io->burst) .. log2(io->size) - 1, all written, then all read, with ru_psram_pattern(addr,
 * RU_PSRAM_TEST_SEED ^ RU_PSRAM_TEST_WALK_XOR). It sees every address bit above the burst, also bits 15..19 that are 0
 * in every block. Some walk bursts lie outside the blocks - run it while the PSRAM is free.
 * Transfers of io->burst bytes, never across a page. The first wrong byte ends the test. */

#define RU_PSRAM_TEST_REGION (1u << 20)
#define RU_PSRAM_TEST_BLOCK (32u * 1024u)
#define RU_PSRAM_TEST_PASSES 4u
#define RU_PSRAM_TEST_PASS_WALK 4u
#define RU_PSRAM_TEST_SEED 0x4D4C5030u /* "MLP0": seed of pass 3 */
#define RU_PSRAM_TEST_WALK_XOR 0xA5A5A5A5u
#define RU_PSRAM_TEST_BURST_MAX 64u

typedef struct {
    bool (*read)(void *ctx, uint32_t addr, uint8_t *dst, uint32_t n);        /* false = transfer refused */
    bool (*write)(void *ctx, uint32_t addr, const uint8_t *src, uint32_t n); /* false = transfer refused */
    void *ctx;
    uint32_t size;  /* bytes of the chip: a non-zero multiple of RU_PSRAM_TEST_REGION */
    uint32_t burst; /* bytes per call: a power of two, 1..RU_PSRAM_TEST_BURST_MAX */
} ru_psram_test_io_t;

typedef struct {
    bool ok;
    bool io_error;  /* a transfer was refused, or io/regions invalid (then addr = 0) */
    uint8_t pass;   /* pass of the failure (ru_psram_test_check: 3) */
    uint8_t want, got;
    uint32_t addr;  /* first wrong byte, or the refused transfer's address */
    uint32_t bytes; /* bytes compared */
    bool has_alias; /* passes 3/4: the burst read at addr holds the data written for alias_addr */
    uint32_t alias_addr;
} ru_psram_test_result_t;

/* The byte pass 0..3 or the address walk writes at addr. */
uint8_t ru_psram_test_byte(unsigned pass, uint32_t addr);
/* All four passes over all io->size / RU_PSRAM_TEST_REGION blocks plus the address walk; true = no wrong byte.
 * *r is always filled (bytes includes the walk). */
bool ru_psram_test_run(const ru_psram_test_io_t *io, ru_psram_test_result_t *r);
/* Reads pass 3's pattern back from the first `regions` regions (1..size / REGION; else io_error) - after
 * ru_psram_test_run, to see whether something in between disturbed the PSRAM. */
bool ru_psram_test_check(const ru_psram_test_io_t *io, uint32_t regions, ru_psram_test_result_t *r);
/* "ok", "FAILED at 301234h (pass 0: want 00h, got 10h; data bit 4)", "FAILED at 000040h (pass 4: want .., got ..;
 * reads data of 000080h)" or "FAILED at 200040h (transfer refused)"; truncated to n. Suffix: the alias if found, else
 * "SIO<n> wrong in both nibbles" (the same bit of both nibbles differs = one SIO line), else for one wrong bit
 * "data bit <n>". */
void ru_psram_test_describe(const ru_psram_test_result_t *r, char *buf, size_t n);

#endif
