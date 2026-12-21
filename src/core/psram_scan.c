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

int ru_psram_scan_sio_line(const ru_psram_scan_t *s)
{
    int line = -1;
    for (unsigned b = 0; b < 8u; b++) {
        if (s->bit_err[b] == 0u)
            continue;
        if (line >= 0 && line != (int)(b & 3u))
            return -1;
        line = (int)(b & 3u);
    }
    return line;
}

void ru_psram_scan_describe(const ru_psram_scan_t *s, char *buf, size_t n)
{
    if (n == 0u)
        return;
    if (s->errors == 0u || s->kept == 0u) {
        snprintf(buf, n, "%lu errors in %lu bytes", (unsigned long)s->errors, (unsigned long)s->bytes);
        return;
    }
    int line = ru_psram_scan_sio_line(s);
    char tail[24] = "";
    if (line >= 0)
        snprintf(tail, sizeof tail, ", all on SIO%d", line);
    snprintf(buf, n, "%lu errors in %lu bytes, first at %06lXh (want %02Xh, got %02Xh)%s", (unsigned long)s->errors,
             (unsigned long)s->bytes, (unsigned long)s->first[0].addr, s->first[0].want, s->first[0].got, tail);
}

uint32_t ru_psram_spi_burst(uint32_t sck_hz, unsigned hdr_bytes)
{
    uint64_t bytes = (uint64_t)sck_hz * RU_PSRAM_TCEM_BUDGET_NS / 1000000000u / 8u;
    if (bytes <= hdr_bytes)
        return 0u;
    uint64_t room = bytes - hdr_bytes;
    uint32_t b = 1u;
    while (b * 2u <= room && b * 2u <= RU_PSRAM_MAX_XFER)
        b *= 2u;
    return b;
}
