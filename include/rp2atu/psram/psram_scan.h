#ifndef RP2ATU_PSRAM_SCAN_H
#define RP2ATU_PSRAM_SCAN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Whole-chip pattern scan of the bench (`p spi`, `p qpi`): the port writes ru_psram_pattern(addr, seed) to every byte,
 * reads it back and feeds the read bytes to ru_psram_scan_check, which keeps the error statistics that point at a
 * hardware fault - wrong bytes per data bit (bit b of a QPI byte travels on SIO b & 3; bits 4..7 = first nibble),
 * errors per address bit, the first few wrong bytes. Pure core: no SDK. */

#define RU_PSRAM_SCAN_KEEP 8u
#define RU_PSRAM_SCAN_ADDR_BITS 23u /* 8 MB */

typedef struct {
    uint32_t addr;
    uint8_t want, got;
} ru_psram_scan_err_t;

typedef struct {
    uint32_t seed;
    uint32_t bytes;   /* bytes compared */
    uint32_t errors;  /* wrong bytes */
    uint32_t bit_err[8];                         /* wrong bytes in which data bit b differs */
    uint32_t addr_one[RU_PSRAM_SCAN_ADDR_BITS];  /* wrong bytes whose address has bit k set */
    ru_psram_scan_err_t first[RU_PSRAM_SCAN_KEEP];
    unsigned kept;
} ru_psram_scan_t;

void ru_psram_scan_init(ru_psram_scan_t *s, uint32_t seed);
/* The pattern bytes of addr .. addr + n - 1 into buf. */
void ru_psram_scan_fill(const ru_psram_scan_t *s, uint8_t *buf, uint32_t addr, uint32_t n);
/* Compares got[0..n-1] (read from addr on) with the pattern and counts. */
void ru_psram_scan_check(ru_psram_scan_t *s, uint32_t addr, const uint8_t *got, uint32_t n);
/* The SIO line all wrong bits are on (0..3), or -1 (no errors, or bits of more than one line). */
int ru_psram_scan_sio_line(const ru_psram_scan_t *s);
/* One summary line: "0 errors in 8388608 bytes" or "<n> errors in <bytes> bytes, first at 012345h (want 5Ah, got 4Ah)
 * [, all on SIO<n>]"; truncated to n. */
void ru_psram_scan_describe(const ru_psram_scan_t *s, char *buf, size_t n);

/* SPI mode (1 bit): the longest transaction payload at sck_hz with hdr_bytes command/address/dummy bytes in front that
 * keeps CS low for at most RU_PSRAM_TCEM_BUDGET_NS, rounded down to a power of two (so bursts never cross a page) and
 * at most RU_PSRAM_MAX_XFER; 0 if not even one byte fits. */
uint32_t ru_psram_spi_burst(uint32_t sck_hz, unsigned hdr_bytes);

#endif
