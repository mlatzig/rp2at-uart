/* psram_scan.c - see rp2atu/psram/psram_scan.h. */
#include "rp2atu/psram/psram_scan.h"

#include <stdio.h>
#include <string.h>

#include "rp2atu/psram/psram_cmd.h"

void ru_psram_scan_init(ru_psram_scan_t *s, uint32_t seed)
{
    memset(s, 0, sizeof *s);
    s->seed = seed;
}

void ru_psram_scan_fill(const ru_psram_scan_t *s, uint8_t *buf, uint32_t addr, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        buf[i] = ru_psram_pattern(addr + i, s->seed);
}

void ru_psram_scan_check(ru_psram_scan_t *s, uint32_t addr, const uint8_t *got, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        uint32_t a = addr + i;
        uint8_t want = ru_psram_pattern(a, s->seed);
        uint8_t x = (uint8_t)(want ^ got[i]);
        if (x == 0u)
            continue;
        s->errors++;
        for (unsigned b = 0; b < 8u; b++)
            s->bit_err[b] += (x >> b) & 1u;
        for (unsigned k = 0; k < RU_PSRAM_SCAN_ADDR_BITS; k++)
            s->addr_one[k] += (a >> k) & 1u;
        if (s->kept < RU_PSRAM_SCAN_KEEP) {
            s->first[s->kept].addr = a;
            s->first[s->kept].want = want;
            s->first[s->kept].got = got[i];
            s->kept++;
        }
    }
    s->bytes += n;
}

void ru_psram_scan_describe(const ru_psram_scan_t *s, char *buf, size_t n)
{
    if (n == 0u)
        return;
    if (s->errors == 0u || s->kept == 0u) {
        snprintf(buf, n, "%lu errors in %lu bytes", (unsigned long)s->errors, (unsigned long)s->bytes);
        return;
    }
    snprintf(buf, n, "%lu errors in %lu bytes, first at %06lXh (want %02Xh, got %02Xh)", (unsigned long)s->errors,
             (unsigned long)s->bytes, (unsigned long)s->first[0].addr, s->first[0].want, s->first[0].got);
}
