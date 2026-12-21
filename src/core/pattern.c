#include "rp2atu/pattern.h"

void ru_pat_init(ru_pat_t *p, uint32_t seed) { p->x = seed ? seed : 1u; }

uint8_t ru_pat_next(ru_pat_t *p)
{
    uint32_t x = p->x;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    p->x = x;
    return (uint8_t)(x & 0xFFu);
}

void ru_pat_fill(ru_pat_t *p, uint8_t *dst, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        dst[i] = ru_pat_next(p);
}

uint32_t ru_pat_check(ru_pat_t *p, const uint8_t *src, uint32_t n)
{
    uint32_t bad = 0;
    for (uint32_t i = 0; i < n; i++)
        if (src[i] != ru_pat_next(p))
            bad++;
    return bad;
}
