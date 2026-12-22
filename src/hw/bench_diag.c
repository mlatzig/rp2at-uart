/* bench_diag.c - pin diagnosis of the bench: p pins, p pincheck, p raw spi, p raw cs; see bench_psram.h. They find
 * wiring faults without trusting the bus program: who drives a pin, whether a pin follows its own output (a pull-up that
 * is far too strong, a short), and raw bit-banged transactions on the PSRAM's chip select. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rp2atu/port/bench_psram.h"
#include "rp2atu/port/psram_port.h"
#include "rp2atu/port/spi_bus.h"

static const char *const pin_name[7] = {"CS1", "SCK", "MOSI", "MISO", "GP5", "GP6", "CS2"};

static void cmd_pins(void)
{
    static const char *const what[4] = {"driven low", "floating", "?", "driven high"};
    uint8_t r[7];
    ru_pp_probe(r);
    for (unsigned i = 0; i < 7u; i++)
        printf("GP%u %-4s %s%s\n", i + 1u, pin_name[i], what[r[i] & 3u],
               i + 1u == RU_BUS_PIN_WP || i + 1u == RU_BUS_PIN_HOLD ? " (reserved, not probed)" : "");
    printf("ok: p pins\n");
}

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* p raw spi <hex bytes> [n in] [pd] | p raw cs <us>: bit-banged on CS1, without a reset in front */
static void cmd_raw(const char *arg)
{
    uint8_t out[32], in[32];
    unsigned n = 0;
    while (*arg == ' ')
        arg++;
    if (strncmp(arg, "cs ", 3) == 0) {
        const uint32_t us = (uint32_t)strtoul(arg + 3, NULL, 10);
        ru_pp_raw_cs_pulse(us);
        printf("ok: p raw cs %lu us\n", (unsigned long)us);
        return;
    }
    if (strncmp(arg, "spi ", 4) != 0) {
        printf("FAIL: p raw spi <hex bytes> [n] [pd] | p raw cs <us>\n");
        return;
    }
    const char *q = arg + 4;
    while (*q == ' ')
        q++;
    for (; hexval(*q) >= 0 && n < sizeof out; q++) {
        if (hexval(q[1]) >= 0) {
            out[n++] = (uint8_t)(hexval(q[0]) << 4 | hexval(q[1]));
            q++;
        }
    }
    char *e;
    unsigned n_in = (unsigned)strtoul(q, &e, 10);
    if (n_in > sizeof in)
        n_in = sizeof in;
    ru_pp_raw_spi(out, n, in, n_in, strstr(e, "pd") != NULL);
    printf("in:");
    for (unsigned i = 0; i < n_in; i++)
        printf(" %02X", in[i]);
    printf("\nok: p raw spi %u out %u in\n", n, n_in);
}

/* p pincheck: GP1..GP6 function select / pad / OE as found, then driven 0 and 1 and read back (no chip involved) */
static void cmd_pincheck(void)
{
    ru_pp_pin_check_t r[6];
    bool ok = true;
    ru_pp_pin_check(r);
    for (unsigned k = 0; k < 6u; k++) {
        const bool good = r[k].read1 == 1u && (r[k].read0 == 0u || r[k].read0 == 2u);
        char ds[8] = "-";
        if (r[k].read0 != 2u)
            for (unsigned d = 0; d < 4u; d++)
                ds[d] = (r[k].read0_ds >> d) & 1u ? '1' : '0', ds[d + 1u] = 0;
        ok = ok && good;
        printf("GP%u %-4s func %u, pad %02lXh (IE %lu OD %lu), SIO OE %u; drive 0 -> %s, drive 1 -> %u, drive 0 at "
               "2/4/8/12 mA -> %s %s\n",
               k + 1u, pin_name[k], r[k].func, (unsigned long)r[k].pad, (unsigned long)((r[k].pad >> 6) & 1u),
               (unsigned long)((r[k].pad >> 7) & 1u), r[k].oe, r[k].read0 == 2u ? "-" : r[k].read0 ? "1" : "0",
               r[k].read1, ds, good ? "" : "WRONG");
    }
    printf("%s: p pincheck (func 5 = SIO, 6 = PIO0; CS1, GP5 and GP6 are only driven high)\n", ok ? "ok" : "FAIL");
}

bool bench_diag_line(const char *line)
{
    if (strncmp(line, "p raw ", 6) == 0)
        cmd_raw(line + 6);
    else if (strcmp(line, "p pincheck") == 0)
        cmd_pincheck();
    else if (strcmp(line, "p pins") == 0)
        cmd_pins();
    else
        return false;
    return true;
}
