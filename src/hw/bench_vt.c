/* Command group `v`: terminal view test on UART0 (GP12/GP13 = CH340 -> PuTTY).
 *   v demo      80x25 test picture (colour table, all 256 CP437 glyphs, frames, blink), UTF-8 on the wire
 *   v clear     ESC[0m ESC[2J ESC[H
 *   v keys <s>  logs what the terminal sends (hex per packet, gap > 50 ms = new packet) for s seconds
 * Sequences used: ESC[2J, ESC[H, SGR (0,1,4,5,7,30-37,90-97,40-47,100-107), ESC[?25l/h, CR LF. */
#include <stdio.h>
#include <string.h>

#include "rp2atu/port/bench.h"
#include "hardware/uart.h"
#include "pico/stdlib.h"
#include "rp2atu/args.h"
#include "rp2atu/cp437.h"

#define LINE_CAP 1536u
#define GAP_US 50000u
#define ESC "\x1b"

/* CP437 codes of the frame characters */
#define C_DV 0xBAu /* double vertical */
#define C_DH 0xCDu
#define C_DTL 0xC9u
#define C_DTR 0xBBu
#define C_DBL 0xC8u
#define C_DBR 0xBCu
#define C_DLT 0xCCu
#define C_DRT 0xB9u
#define C_DTT 0xCBu
#define C_DBT 0xCAu
#define C_DX 0xCEu
#define C_SH 0xC4u
#define C_SV 0xB3u
#define C_STL 0xDAu
#define C_STR 0xBFu
#define C_SBL 0xC0u
#define C_SBR 0xD9u

typedef struct {
    char buf[LINE_CAP];
    unsigned len;
    unsigned col; /* visible cells emitted so far */
    bool over;
} line_t;

static void ln_raw(line_t *l, const char *s) /* escape sequence: no cell */
{
    unsigned n = (unsigned)strlen(s);
    if (l->len + n >= LINE_CAP) {
        l->over = true;
        return;
    }
    memcpy(l->buf + l->len, s, n);
    l->len += n;
}

static void ln_cp(line_t *l, uint8_t c)
{
    char u[3];
    unsigned n = ru_cp437_utf8(c, u);
    if (l->len + n >= LINE_CAP) {
        l->over = true;
        return;
    }
    memcpy(l->buf + l->len, u, n);
    l->len += n;
    l->col++;
}

static void ln_txt(line_t *l, const char *s) /* printable ASCII */
{
    while (*s)
        ln_cp(l, (uint8_t)*s++);
}

static void ln_rep(line_t *l, uint8_t c, unsigned n)
{
    while (n--)
        ln_cp(l, c);
}

static void ln_pad(line_t *l, unsigned col)
{
    if (l->col > col)
        l->over = true;
    while (l->col < col)
        ln_cp(l, ' ');
}

static void ln_sgr(line_t *l, unsigned a, unsigned b)
{
    char s[24];
    if (b)
        snprintf(s, sizeof s, ESC "[%u;%um", a, b);
    else
        snprintf(s, sizeof s, ESC "[%um", a);
    ln_raw(l, s);
}

static unsigned fg_code(unsigned i) { return i < 8u ? 30u + i : 90u + i - 8u; }
static unsigned bg_code(unsigned i) { return i < 8u ? 40u + i : 100u + i - 8u; }

static void send_raw(const char *s, unsigned n)
{
    uart_write_blocking(uart0, (const uint8_t *)s, n);
}

/* ends the row; rows 1..24 must be exactly 80 cells wide */
static bool send_row(line_t *l, unsigned row_no)
{
    bool good = !l->over && (row_no == 25u || l->col == 80u);
    if (row_no < 25u)
        ln_raw(l, "\r\n");
    send_raw(l->buf, l->len);
    if (!good)
        bench_fail("demo row %u is %u cells wide%s", row_no, l->col, l->over ? " (overflow)" : "");
    l->len = 0;
    l->col = 0;
    l->over = false;
    return good;
}

static const char hexd[] = "0123456789ABCDEF";

static void cmd_demo(void)
{
    bench_uart_ensure_init();
    static line_t l;
    memset(&l, 0, sizeof l);
    bool ok = true;
    ln_raw(&l, ESC "[0m" ESC "[2J" ESC "[H" ESC "[?25l");

    /* 1: title */
    ln_raw(&l, ESC "[1;37;44m");
    ln_txt(&l, " rp2at-uart VT demo   80x25   UTF-8 on the wire, CP437 glyph set");
    ln_pad(&l, 80);
    ln_raw(&l, ESC "[0m");
    ok &= send_row(&l, 1);

    /* 2: top frame */
    ln_cp(&l, C_DTL); ln_rep(&l, C_DH, 32); ln_cp(&l, C_DTT); ln_rep(&l, C_DH, 45); ln_cp(&l, C_DTR);
    ok &= send_row(&l, 2);

    /* 3..18: colour table (row = background 0..15, cell = fg digit + bg digit) beside the right panel */
    for (unsigned r = 0; r < 16u; r++) {
        unsigned row = 3u + r;
        ln_cp(&l, C_DV);
        for (unsigned f = 0; f < 16u; f++) {
            ln_sgr(&l, fg_code(f), bg_code(r));
            ln_cp(&l, (uint8_t)hexd[f]);
            ln_cp(&l, (uint8_t)hexd[r]);
        }
        ln_raw(&l, ESC "[0m");
        ln_pad(&l, 33);
        ln_cp(&l, C_DV);
        if (r >= 1u && r <= 8u) { /* rows 4..11: 32 glyphs each */
            ln_cp(&l, ' ');
            for (unsigned c = 0; c < 32u; c++)
                ln_cp(&l, (uint8_t)((r - 1u) * 32u + c));
        } else if (row == 3u) {
            ln_txt(&l, " CP437 character set, codes 00-FF");
        } else if (row == 13u) {
            ln_txt(&l, " SGR 30-37/90-97 fg, 40-47/100-107 bg");
        } else if (row == 14u) {
            ln_txt(&l, " Left table: cell = fg digit, bg digit");
        } else if (row == 15u) {
            ln_txt(&l, " Frames: ");
            const uint8_t fr[] = {C_DTL, C_DH, C_DTR, C_DLT, C_DX, C_DRT, C_DBL, C_DBT, C_DBR, ' ',
                                  C_STL, C_SH, C_STR, C_SV, C_SBL, C_SBR, ' ', 0xB0, 0xB1, 0xB2, 0xDB};
            for (unsigned i = 0; i < sizeof fr; i++)
                ln_cp(&l, fr[i]);
        } else if (row == 16u) {
            ln_txt(&l, " German: ");
            const uint8_t de[] = {0x8E, 0x99, 0x9A, ' ', 0x84, 0x94, 0x81, ' ', 0xE1};
            for (unsigned i = 0; i < sizeof de; i++)
                ln_cp(&l, de[i]);
        } else if (row == 17u) {
            ln_txt(&l, " Blink (SGR 5): ");
            ln_raw(&l, ESC "[5;93;41m");
            ln_txt(&l, " BLINK ");
            ln_raw(&l, ESC "[0m");
        }
        ln_pad(&l, 79);
        ln_cp(&l, C_DV);
        ok &= send_row(&l, row);
    }

    /* 19: divider with the crossing */
    ln_cp(&l, C_DLT); ln_rep(&l, C_DH, 32); ln_cp(&l, C_DX); ln_rep(&l, C_DH, 45); ln_cp(&l, C_DRT);
    ok &= send_row(&l, 19);

    /* 20..23: attributes (left), single-line box (right) */
    for (unsigned r = 0; r < 4u; r++) {
        ln_cp(&l, C_DV);
        switch (r) {
        case 0:
            ln_txt(&l, " ");
            ln_raw(&l, ESC "[1m"); ln_txt(&l, "bold"); ln_raw(&l, ESC "[0m"); ln_txt(&l, " ");
            ln_raw(&l, ESC "[4m"); ln_txt(&l, "underline"); ln_raw(&l, ESC "[0m"); ln_txt(&l, " ");
            ln_raw(&l, ESC "[7m"); ln_txt(&l, "reverse"); ln_raw(&l, ESC "[0m");
            break;
        case 1:
            ln_txt(&l, " ");
            ln_raw(&l, ESC "[5m"); ln_txt(&l, "blinking text"); ln_raw(&l, ESC "[0m");
            ln_txt(&l, " (SGR 5)");
            break;
        case 2:
            ln_txt(&l, " cursor hidden while drawing");
            break;
        default:
            ln_txt(&l, " cursor shown at the end");
            break;
        }
        ln_pad(&l, 33);
        ln_cp(&l, C_DV);
        ln_txt(&l, " ");
        if (r == 0) {
            ln_cp(&l, C_STL); ln_rep(&l, C_SH, 41); ln_cp(&l, C_STR);
        } else if (r == 3) {
            ln_cp(&l, C_SBL); ln_rep(&l, C_SH, 41); ln_cp(&l, C_SBR);
        } else {
            ln_cp(&l, C_SV);
            ln_txt(&l, r == 1 ? " single-line box in the double frame" : " 0x00 blank, 0x01-0x1F glyphs");
            ln_pad(&l, 77);
            ln_cp(&l, C_SV);
        }
        ln_txt(&l, " ");
        ln_cp(&l, C_DV);
        ok &= send_row(&l, 20u + r);
    }

    /* 24: bottom frame */
    ln_cp(&l, C_DBL); ln_rep(&l, C_DH, 32); ln_cp(&l, C_DBT); ln_rep(&l, C_DH, 45); ln_cp(&l, C_DBR);
    ok &= send_row(&l, 24);

    /* 25: status line without line feed (no scrolling); the cursor stays here and is shown again */
    ln_raw(&l, ESC "[0m");
    ln_txt(&l, " demo done, cursor on row 25 ");
    ln_raw(&l, ESC "[?25h");
    ok &= send_row(&l, 25);
    uart_tx_wait_blocking(uart0);
    if (ok)
        bench_ok("demo sent");
}

static void cmd_clear(void)
{
    bench_uart_ensure_init();
    static const char s[] = ESC "[0m" ESC "[2J" ESC "[H";
    send_raw(s, sizeof s - 1u);
    uart_tx_wait_blocking(uart0);
    bench_ok("clear sent");
}

static void flush_group(const uint8_t *g, unsigned n)
{
    char line[160];
    unsigned p = 0;
    p += (unsigned)snprintf(line + p, sizeof line - p, "key");
    for (unsigned i = 0; i < n; i++)
        p += (unsigned)snprintf(line + p, sizeof line - p, " %02X", g[i]);
    p += (unsigned)snprintf(line + p, sizeof line - p, "  |");
    for (unsigned i = 0; i < n && p + 2u < sizeof line; i++)
        line[p++] = (g[i] >= 0x20u && g[i] < 0x7Fu) ? (char)g[i] : '.';
    line[p++] = '|';
    line[p] = 0;
    printf("%s\n", line);
    fflush(stdout);
}

static void cmd_keys(int argc, char **argv)
{
    uint32_t s;
    if (argc != 3 || !ru_args_u32(argv[2], &s) || s == 0 || s > 3600u) {
        bench_fail("usage: v keys <seconds 1..3600>");
        return;
    }
    bench_uart_ensure_init();
    while (uart_is_readable(uart0))
        (void)uart_get_hw(uart0)->dr;
    uart_get_hw(uart0)->rsr = 0;
    uint8_t g[32];
    unsigned n = 0, total = 0;
    uint64_t end = time_us_64() + (uint64_t)s * 1000000u, last = 0;
    while (time_us_64() < end) {
        bench_led_poll();
        if (uart_is_readable(uart0)) {
            g[n++] = (uint8_t)uart_get_hw(uart0)->dr;
            total++;
            last = time_us_64();
            if (n == sizeof g) {
                flush_group(g, n);
                n = 0;
            }
        } else if (n && time_us_64() - last > GAP_US) {
            flush_group(g, n);
            n = 0;
        }
    }
    if (n)
        flush_group(g, n);
    bench_ok("keys %u bytes", total);
}

static void cmd_v(int argc, char **argv)
{
    if (argc >= 2) {
        if (strcmp(argv[1], "demo") == 0 && argc == 2)
            return cmd_demo();
        if (strcmp(argv[1], "clear") == 0 && argc == 2)
            return cmd_clear();
        if (strcmp(argv[1], "keys") == 0)
            return cmd_keys(argc, argv);
    }
    bench_fail("usage: v demo | v clear | v keys <seconds>");
}

static const bench_cmd_t cmds[] = {
    {"v", cmd_v, "terminal test on UART0: demo | clear | keys <s>"},
};

void bench_vt_register(void)
{
    bench_register(cmds, sizeof cmds / sizeof cmds[0]);
}
