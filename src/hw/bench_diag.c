/* bench_diag.c - diagnosis commands of bench: p pins, p pincheck, p raw ..., p qpitest, p qpidiag; see
 * bench_psram.h. They found a board fault during bring-up (pull-ups R2/R3/R6/R7 100 ohm instead of 10k: SIO2/SIO3 not pulled low
 * by a 2 mA pad, so no QPI command with SIO2/SIO3 = 0 arrived). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rp2atu/port/bench_psram.h"
#include "rp2atu/psram/psram_cmd.h"
#include "pico/stdlib.h"
#include "rp2atu/port/psram_port.h"

static void cmd_pins(void)
{
    static const char *const name[7] = {"CS1", "SCK", "SIO0", "SIO1", "SIO2", "SIO3", "CS2"};
    static const char *const what[4] = {"driven low", "floating", "?", "driven high"};
    uint8_t r[7];
    ru_pp_probe(r);
    for (unsigned i = 0; i < 7u; i++)
        printf("GP%u %-4s %s\n", i + 1u, name[i], what[r[i] & 3u]);
    printf("ok: p pins\n");
}

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* p raw spi <hex bytes> [n in] | p raw qpi <hex nibbles> | p raw cs <us>: bit-banged, without exit/reset in front */
static void cmd_raw(const char *arg)
{
    uint8_t out[32], in[32];
    unsigned n = 0;
    while (*arg == ' ')
        arg++;
    bool spi = strncmp(arg, "spi ", 4) == 0, qpi = strncmp(arg, "qpi ", 4) == 0;
    if (strncmp(arg, "stagger ", 8) == 0) {
        ru_pp_bb_stagger = arg[8] == '1';
        printf("ok: p raw stagger %d\n", ru_pp_bb_stagger ? 1 : 0);
        return;
    }
    if (strncmp(arg, "cs ", 3) == 0) {
        uint32_t us = (uint32_t)strtoul(arg + 3, NULL, 10);
        ru_pp_raw_cs_pulse(us);
        printf("ok: p raw cs %lu us\n", (unsigned long)us);
        return;
    }
    if (!spi && !qpi) {
        printf("FAIL: p raw spi <hex bytes> [n] | qpi <hex nibbles> | cs <us>\n");
        return;
    }
    const char *q = arg + 4;
    while (*q == ' ')
        q++;
    for (; hexval(*q) >= 0 && n < sizeof out; q++) {
        if (qpi) {
            out[n++] = (uint8_t)hexval(*q);
        } else if (hexval(q[1]) >= 0) {
            out[n++] = (uint8_t)(hexval(q[0]) << 4 | hexval(q[1]));
            q++;
        }
    }
    if (qpi) {
        char *eq;
        unsigned nq = (unsigned)strtoul(q, &eq, 10);
        if (nq > sizeof in)
            nq = sizeof in;
        ru_pp_raw_so_pulldown = strstr(eq, "pd") != NULL;
        ru_pp_raw_qpi(out, n, in, nq);
        ru_pp_raw_so_pulldown = false;
        if (nq > 0u) {
            printf("in nibbles:");
            for (unsigned i = 0; i < nq; i++)
                printf(" %X", in[i]);
            printf("\n");
        }
        printf("ok: p raw qpi %u nibbles out %u in\n", n, nq);
        return;
    }
    char *e;
    unsigned n_in = (unsigned)strtoul(q, &e, 10);
    if (n_in > sizeof in)
        n_in = sizeof in;
    ru_pp_raw_so_pulldown = strstr(e, "pd") != NULL;
    ru_pp_raw_spi(out, n, in, n_in);
    ru_pp_raw_so_pulldown = false;
    printf("in:");
    for (unsigned i = 0; i < n_in; i++)
        printf(" %02X", in[i]);
    printf("\nok: p raw spi %u out %u in\n", n, n_in);
}

/* p qpitest: proves the recovery without a power cycle - 35h (bit-banged, software CS), SPI 9Fh must fail now, then
 * the recovery + ID (ru_pp_read_id) must give the good ID again */
static void cmd_qpitest(void)
{
    static const uint8_t enter = RU_PSRAM_CMD_QPI_ENTER, rdid[4] = {RU_PSRAM_CMD_READ_ID, 0u, 0u, 0u};
    uint8_t id[8], in[8];
    uint32_t hz;
    bool before = ru_pp_read_id(0u, id, &hz);
    bench_print_id(id);
    ru_pp_raw_spi(&enter, 1u, NULL, 0u);
    ru_pp_raw_spi(rdid, 4u, in, 8u);
    bool in_qpi = !ru_psram_id_ok(in[0], in[1]);
    printf("after 35h, SPI 9Fh: ");
    bench_print_id(in);
    bool after = ru_pp_read_id(0u, id, &hz);
    printf("after recovery: ");
    bench_print_id(id);
    printf("%s: p qpitest ID before %s, SPI ID in QPI mode %s, ID after recovery %s\n",
           before && in_qpi && after ? "ok" : "FAIL", before ? "ok" : "bad",
           in_qpi ? "fails (expected)" : "answers (QPI entry not taken)", after ? "ok" : "bad");
}

/* p pincheck: GP1..GP6 function select / pad / OE as found, then driven 0 and 1 and read back (no chip involved) */
static void cmd_pincheck(void)
{
    static const char *const name[6] = {"CS1", "SCK", "SIO0", "SIO1", "SIO2", "SIO3"};
    ru_pp_pin_check_t r[6];
    bool ok = true;
    ru_pp_pin_check(r);
    for (unsigned k = 0; k < 6u; k++) {
        bool good = r[k].read1 == 1u && (r[k].read0 == 0u || r[k].read0 == 2u);
        char ds[8] = "-";
        if (r[k].read0 != 2u)
            for (unsigned d = 0; d < 4u; d++)
                ds[d] = (r[k].read0_ds >> d) & 1u ? '1' : '0', ds[d + 1u] = 0;
        ok = ok && good;
        printf("GP%u %-4s func %u, pad %02lXh (IE %lu OD %lu), SIO OE %u; drive 0 -> %s, drive 1 -> %u, drive 0 at 2/4/8/12 mA -> %s %s\n",
               k + 1u, name[k], r[k].func, (unsigned long)r[k].pad, (unsigned long)((r[k].pad >> 6) & 1u),
               (unsigned long)((r[k].pad >> 7) & 1u), r[k].oe, r[k].read0 == 2u ? "-" : r[k].read0 ? "1" : "0",
               r[k].read1, ds, good ? "" : "WRONG");
    }
    printf("%s: p pincheck (func 1 = SPI, 5 = SIO, 6 = PIO0)\n", ok ? "ok" : "FAIL");
}

static void print_nibbles(const char *what, const uint8_t *in, unsigned n)
{
    printf("  %s:", what);
    for (unsigned i = 0; i < n; i++)
        printf(" %X", in[i]);
    printf("\n");
}

/* QPI read of 8 data nibbles at address 0 (EBh, 6 wait clocks), once with pull-ups and once with pull-downs on SIO0-3:
 * equal results = the chip drives; F.../C... = nobody drives (C: SIO2/SIO3 have the board's pull-ups R6/R2) */
static bool qpi_read0(const char *what, uint8_t data[8])
{
    static const uint8_t rd[8] = {0xEu, 0xBu, 0u, 0u, 0u, 0u, 0u, 0u};
    uint8_t pu[14], pd[14];
    char t[48];
    ru_pp_raw_qpi(rd, 8u, pu, 14u);
    ru_pp_raw_so_pulldown = true;
    ru_pp_raw_qpi(rd, 8u, pd, 14u);
    ru_pp_raw_so_pulldown = false;
    snprintf(t, sizeof t, "%s, pull-up  (6 wait + 8)", what);
    print_nibbles(t, pu, 14u);
    snprintf(t, sizeof t, "%s, pull-down (6 wait + 8)", what);
    print_nibbles(t, pd, 14u);
    memcpy(data, pu + 6, 8u);
    return memcmp(pu + 6, pd + 6, 8u) == 0;
}

/* p qpidiag: the QPI path step by step, bit-banged with software CS (no PIO): ID, 35h, QPI read, QPI write 02h of
 * 1 2 4 8 E D B 7 at 0, read back, F5h, SPI ID. Leaves the chip in QPI mode if F5h does not take (power cycle). */
static void cmd_qpidiag(void)
{
    static const uint8_t enter = RU_PSRAM_CMD_QPI_ENTER, rdid[4] = {RU_PSRAM_CMD_READ_ID, 0u, 0u, 0u};
    static const uint8_t wr[16] = {0x0u, 0x2u, 0u, 0u, 0u, 0u, 0u, 0u, 1u, 2u, 4u, 8u, 0xEu, 0xDu, 0xBu, 7u};
    static const uint8_t f5[2] = {0xFu, 0x5u};
    uint8_t id[8], d[8];
    uint32_t hz;
    if (!ru_pp_read_id(0u, id, &hz)) {
        bench_print_id(id);
        printf("FAIL: p qpidiag ID bad before the test\n");
        return;
    }
    printf("1 ID ok\n");
    ru_pp_raw_spi(&enter, 1u, NULL, 0u);
    ru_pp_raw_spi(rdid, 4u, id, 8u);
    printf("2 35h sent; SPI 9Fh now: %02X %02X\n", id[0], id[1]);
    bool drv1 = qpi_read0("3 QPI read 0", d);
    ru_pp_raw_qpi(wr, 16u, NULL, 0u);
    bool drv2 = qpi_read0("4 after QPI write 1 2 4 8 E D B 7", d);
    static const uint8_t want[8] = {1u, 2u, 4u, 8u, 0xEu, 0xDu, 0xBu, 7u};
    bool same = memcmp(d, want, 8u) == 0;
    ru_pp_raw_qpi(f5, 2u, NULL, 0u);
    ru_pp_raw_spi(rdid, 4u, id, 8u);
    bool back = ru_psram_id_ok(id[0], id[1]);
    printf("5 F5h sent; SPI 9Fh now: %02X %02X\n", id[0], id[1]);
    if (!back) {
        back = ru_pp_read_id(0u, id, &hz);
        printf("6 full recovery; ID %02X %02X\n", id[0], id[1]);
    }
    printf("%s: p qpidiag read driven %s/%s, write read back %s, exit %s\n", back && same ? "ok" : "FAIL",
           drv1 ? "yes" : "no", drv2 ? "yes" : "no", same ? "ok" : "wrong", back ? "ok" : "FAILED (power cycle needed)");
}

bool bench_diag_line(const char *line)
{
    if (strncmp(line, "p raw ", 6) == 0)
        cmd_raw(line + 6);
    else if (strcmp(line, "p pincheck") == 0)
        cmd_pincheck();
    else if (strcmp(line, "p qpidiag") == 0)
        cmd_qpidiag();
    else if (strcmp(line, "p qpitest") == 0)
        cmd_qpitest();
    else if (strcmp(line, "p pins") == 0)
        cmd_pins();
    else
        return false;
    return true;
}
