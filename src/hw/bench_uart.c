/* Command group `u`: UART0 (GP12 TX / GP13 RX = board CH340C (the schematic says CH340G)), 8N1, no flow control. Pattern = xorshift32
 * (rp2atu/pattern.h), tools/uartctl.py is the counterpart on the PC side.
 *
 * Receive path: one DMA channel reads 16-bit UARTDR values (data + OE/BE/PE/FE flags per byte) into a 4 KB ring
 * (2048 entries, ring mode on the write side); the main program drains it. The ring is armed before "armed" is
 * printed, so a PC that waits for that line cannot overrun the 32-byte UART FIFO. */
#include <stdio.h>
#include <string.h>

#include "rp2atu/port/bench.h"
#include "rp2atu/port/board_clock.h"
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/uart.h"
#include "pico/stdlib.h"
#include "rp2atu/args.h"
#include "rp2atu/pattern.h"

#define PIN_TX 12
#define PIN_RX 13
#define RING_BYTES 4096u
#define RING_ENTRIES (RING_BYTES / 2u)
/* RP2040 only: the DMA has no endless mode, 2^32 - 1 transfers are "endless" for a bench (RP2350 differs) */
#define DMA_ENDLESS 0xFFFFFFFFu
#define TX_CHUNK 2048u
#define DR_FE (1u << 8)
#define DR_PE (1u << 9)
#define DR_BE (1u << 10)
#define DR_OE (1u << 11)

static uint32_t cur_baud = 921600;
static uint32_t cur_actual;
static bool inited;
static uint16_t ring[RING_ENTRIES] __attribute__((aligned(RING_BYTES)));
static uint8_t txbuf[2][TX_CHUNK];

typedef struct {
    int ch;
    uint32_t consumed; /* entries taken from the ring */
    uint32_t lost;     /* entries overwritten before they were read (ring lapped) */
    uint32_t oe, fe;   /* UART overrun / framing + parity + break flags */
    uint32_t oe_idx;   /* entry index (stream position) of the first OE flag */
    uint16_t oe_raw;   /* raw 16-bit DR value of that entry */
} rxctx_t;

static void uart_setup(uint32_t baud)
{
    if (!inited) {
        uart_init(uart0, baud);
        gpio_set_function(PIN_TX, GPIO_FUNC_UART);
        gpio_set_function(PIN_RX, GPIO_FUNC_UART);
        inited = true;
    }
    cur_baud = baud;
    cur_actual = uart_set_baudrate(uart0, baud);
    uart_set_format(uart0, 8, 1, UART_PARITY_NONE);
    uart_set_hw_flow(uart0, false, false);
    uart_set_fifo_enabled(uart0, true);
}

static void ensure_init(void)
{
    if (!inited)
        uart_setup(cur_baud);
}

/* clk_peri changed (board_clock hook): the baud divider of an initialised UART0 is computed again */
static void clock_changed(void)
{
    if (inited)
        cur_actual = uart_set_baudrate(uart0, cur_baud);
}

/* The ring holds 2048 entries of 16 bit (data + flags), i.e. 2048 received bytes, not 4096.
 * Clears the receiver (FIFO + sticky error flags), arms the DMA ring */
static void rx_arm(rxctx_t *r)
{
    memset(r, 0, sizeof *r);
    memset(ring, 0, sizeof ring);
    while (uart_is_readable(uart0))
        (void)uart_get_hw(uart0)->dr;
    uart_get_hw(uart0)->rsr = 0; /* any write clears OE/BE/PE/FE */
    r->ch = dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config((uint)r->ch);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_16);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, true);
    channel_config_set_dreq(&c, uart_get_dreq(uart0, false));
    channel_config_set_ring(&c, true, 12); /* write side wraps at 4096 bytes */
    dma_channel_configure((uint)r->ch, &c, ring, &uart_get_hw(uart0)->dr, DMA_ENDLESS, true);
}

static void rx_stop(rxctx_t *r)
{
    dma_channel_abort((uint)r->ch);
    dma_channel_unclaim((uint)r->ch);
}

/* entries the DMA has written so far */
static uint32_t rx_written(const rxctx_t *r)
{
    return DMA_ENDLESS - dma_channel_hw_addr((uint)r->ch)->transfer_count;
}

/* Takes up to max entries (data byte -> out[], flags counted). Returns the number of bytes delivered. */
static uint32_t rx_take(rxctx_t *r, uint8_t *out, uint32_t max)
{
    uint32_t w = rx_written(r);
    uint32_t avail = w - r->consumed;
    if (avail > RING_ENTRIES) { /* lapped: the oldest entries are gone */
        r->lost += avail - RING_ENTRIES;
        r->consumed = w - RING_ENTRIES;
        avail = RING_ENTRIES;
    }
    if (avail > max)
        avail = max;
    for (uint32_t i = 0; i < avail; i++) {
        uint16_t e = ring[r->consumed & (RING_ENTRIES - 1u)];
        r->consumed++;
        out[i] = (uint8_t)e;
        if (e & DR_OE) {
            if (!r->oe) {
                r->oe_idx = r->consumed - 1u;
                r->oe_raw = e;
            }
            r->oe++;
        }
        if (e & (DR_FE | DR_PE | DR_BE))
            r->fe++;
    }
    return avail;
}

void bench_uart_ensure_init(void)
{
    ensure_init();
}

static void cmd_baud(int argc, char **argv)
{
    uint32_t n;
    if (argc != 3 || !ru_args_u32(argv[2], &n) || n < 300u || n > 12000000u) {
        bench_fail("usage: u baud <300..12000000>");
        return;
    }
    uart_setup(n); /* its uart_set_baudrate result is what the line really runs at */
    uint32_t act = cur_actual;
    int64_t d10 = ((int64_t)act - (int64_t)n) * 10000 / (int64_t)n; /* tenths of a permille */
    unsigned ad = (unsigned)(d10 < 0 ? -d10 : d10);
    bench_ok("baud %lu actual %lu deviation %s%u.%u permille", (unsigned long)n, (unsigned long)act,
             d10 < 0 ? "-" : "+", ad / 10u, ad % 10u);
}

static void cmd_tx(int argc, char **argv)
{
    uint32_t bytes, seed;
    if (argc != 4 || !ru_args_u32(argv[2], &bytes) || !ru_args_u32(argv[3], &seed) || bytes == 0) {
        bench_fail("usage: u tx <bytes> <seed>");
        return;
    }
    ensure_init();
    ru_pat_t p;
    ru_pat_init(&p, seed);
    int ch = dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config((uint)ch);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_8);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_dreq(&c, uart_get_dreq(uart0, true));
    uint32_t left = bytes;
    unsigned cur = 0;
    uint32_t n = left < TX_CHUNK ? left : TX_CHUNK;
    ru_pat_fill(&p, txbuf[0], n);
    uint64_t t0 = time_us_64();
    dma_channel_configure((uint)ch, &c, &uart_get_hw(uart0)->dr, txbuf[0], n, true);
    left -= n;
    while (left) {
        unsigned nx = cur ^ 1u;
        uint32_t m = left < TX_CHUNK ? left : TX_CHUNK;
        ru_pat_fill(&p, txbuf[nx], m); /* while the previous chunk is on the wire */
        dma_channel_wait_for_finish_blocking((uint)ch);
        dma_channel_configure((uint)ch, &c, &uart_get_hw(uart0)->dr, txbuf[nx], m, true);
        left -= m;
        cur = nx;
    }
    dma_channel_wait_for_finish_blocking((uint)ch);
    uart_tx_wait_blocking(uart0); /* FIFO empty and shift register done */
    uint64_t us = time_us_64() - t0;
    dma_channel_unclaim((uint)ch);
    bench_ok("tx %lu in %lu us", (unsigned long)bytes, (unsigned long)us);
}

static void cmd_rx(int argc, char **argv)
{
    uint32_t bytes, seed, tmo;
    if (argc != 5 || !ru_args_u32(argv[2], &bytes) || !ru_args_u32(argv[3], &seed) || !ru_args_u32(argv[4], &tmo) ||
        bytes == 0) {
        bench_fail("usage: u rx <bytes> <seed> <timeout_ms>");
        return;
    }
    ensure_init();
    ru_pat_t p;
    ru_pat_init(&p, seed);
    rxctx_t r;
    rx_arm(&r);
    printf("armed\n"); /* the ring is live: the PC may send now */
    fflush(stdout);
    uint64_t t_arm = time_us_64(), t_first = 0;
    uint32_t got = 0, bad = 0;
    uint8_t tmp[128];
    while (got < bytes) {
        uint32_t want = bytes - got;
        uint32_t k = rx_take(&r, tmp, want < sizeof tmp ? want : (uint32_t)sizeof tmp);
        if (k) {
            if (!t_first)
                t_first = time_us_64();
            bad += ru_pat_check(&p, tmp, k);
            got += k;
            continue;
        }
        if (time_us_64() - t_arm > (uint64_t)tmo * 1000u) {
            rx_stop(&r);
            bench_fail("rx timeout after %lu (errors %lu overrun %lu framing %lu lost %lu)", (unsigned long)got,
                       (unsigned long)bad, (unsigned long)r.oe, (unsigned long)r.fe, (unsigned long)r.lost);
            return;
        }
    }
    uint64_t us = time_us_64() - t_first;
    rx_stop(&r);
    uint32_t rsr = uart_get_hw(uart0)->rsr & 0xFu;
    uint32_t oeris = (uart_get_hw(uart0)->ris >> 10) & 1u; /* UARTRIS.OERIS */
    bench_ok("rx %lu errors %lu overrun %lu framing %lu lost %lu in %lu us rsr 0x%lx oeris %lu first_oe idx %ld raw 0x%x",
             (unsigned long)bytes, (unsigned long)bad, (unsigned long)r.oe, (unsigned long)r.fe,
             (unsigned long)r.lost, (unsigned long)us, (unsigned long)rsr, (unsigned long)oeris,
             r.oe ? (long)r.oe_idx : -1L, (unsigned)r.oe_raw);
}

static void cmd_echo(int argc, char **argv)
{
    uint32_t sec;
    if (argc != 3 || !ru_args_u32(argv[2], &sec) || sec == 0 || sec > 3600u) {
        bench_fail("usage: u echo <seconds 1..3600>");
        return;
    }
    ensure_init();
    rxctx_t r;
    rx_arm(&r);
    printf("armed\n");
    fflush(stdout);
    uint64_t end = time_us_64() + (uint64_t)sec * 1000000u;
    uint32_t total = 0;
    uint64_t t_last = 0;
    uint8_t tmp[64];
    /* ends at <seconds> at the latest, or 500 ms after the last byte once any byte arrived */
    while ((int64_t)(end - time_us_64()) > 0 && !(total && time_us_64() - t_last > 500000u)) {
        uint32_t k = rx_take(&r, tmp, sizeof tmp);
        for (uint32_t i = 0; i < k; i++) {
            while (!uart_is_writable(uart0)) /* the TX rate equals the RX rate: the wait is short */
                tight_loop_contents();
            uart_get_hw(uart0)->dr = tmp[i];
        }
        if (k) {
            total += k;
            t_last = time_us_64();
        }
    }
    uart_tx_wait_blocking(uart0);
    rx_stop(&r);
    bench_ok("echo %lu bytes, overrun %lu lost %lu", (unsigned long)total, (unsigned long)r.oe,
             (unsigned long)r.lost);
}

static void cmd_u(int argc, char **argv)
{
    if (argc >= 2) {
        if (strcmp(argv[1], "baud") == 0)
            return cmd_baud(argc, argv);
        if (strcmp(argv[1], "tx") == 0)
            return cmd_tx(argc, argv);
        if (strcmp(argv[1], "rx") == 0)
            return cmd_rx(argc, argv);
        if (strcmp(argv[1], "echo") == 0)
            return cmd_echo(argc, argv);
    }
    bench_fail("usage: u baud <N> | u tx <bytes> <seed> | u rx <bytes> <seed> <timeout_ms> | u echo <seconds>");
}

static const bench_cmd_t cmds[] = {
    {"u", cmd_u, "UART0 (CH340): baud <N> | tx <bytes> <seed> | rx <bytes> <seed> <ms> | echo <s>"},
};

void bench_uart_register(void)
{
    board_clock_add_hook(clock_changed);
    bench_register(cmds, sizeof cmds / sizeof cmds[0]);
}
