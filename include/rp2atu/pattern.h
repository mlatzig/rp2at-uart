#ifndef RP2ATU_PATTERN_H
#define RP2ATU_PATTERN_H

#include <stdint.h>

/* xorshift32 byte stream: state = seed (0 -> 1); per byte: x ^= x << 13; x ^= x >> 17; x ^= x << 5; byte = x & 0xFF.
 * tools/uartctl.py implements the same stream. */
typedef struct {
    uint32_t x;
} ru_pat_t;

void ru_pat_init(ru_pat_t *p, uint32_t seed);
uint8_t ru_pat_next(ru_pat_t *p);
void ru_pat_fill(ru_pat_t *p, uint8_t *dst, uint32_t n);
/* Compares n received bytes against the stream and returns the number of mismatches; the stream advances by n. */
uint32_t ru_pat_check(ru_pat_t *p, const uint8_t *src, uint32_t n);

#endif
