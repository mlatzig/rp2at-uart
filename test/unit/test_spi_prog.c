/* test_spi_prog.c - the 1-bit SPI PIO program generator (rp2atu/psram/spi_prog.h), checked on a small cycle model of
 * the RP2040 PIO (the instructions the generator emits) with an SPI mode-0 slave that shifts its data out on the
 * falling SCK edges. */
#include <string.h>

#include "rp2atu/psram/spi_prog.h"
#include "test_suites.h"
#include "unity.h"

#define MAX_CLK 40000u
#define MAX_RISE 4096u
#define MAX_RX 64u

typedef struct {
    const ru_spi_prog_t *p;
    /* state machine */
    unsigned pc;
    uint32_t x, y, osr, isr;
    unsigned osr_cnt, isr_cnt;
    /* TX FIFO contents of the whole run */
    const uint32_t *tx;
    unsigned ntx, txi;
    /* pins and slave */
    unsigned sck, mosi;
    unsigned wr_bits;      /* the slave starts its data after this many rising edges */
    const uint8_t *sl;     /* slave data */
    unsigned sl_bits;
    unsigned falls_after;  /* falling edges after rise wr_bits */
    /* trace */
    unsigned clk;
    unsigned rises, rise_clk[MAX_RISE], rise_mosi[MAX_RISE], high_len[MAX_RISE];
    unsigned nin, in_clk[MAX_RISE], in_rise[MAX_RISE];
    uint8_t rx[MAX_RX];
    unsigned nrx;
    bool idle; /* ended stalled at instruction 0 with the FIFO empty */
} sim_t;

static unsigned miso(const sim_t *s)
{
    if (s->falls_after == 0u || s->falls_after > s->sl_bits)
        return 1u;
    unsigned b = s->falls_after - 1u;
    return (s->sl[b / 8u] >> (7u - b % 8u)) & 1u;
}

/* one sys clock with SCK level lvl */
static void tick(sim_t *s, unsigned lvl)
{
    if (s->sck == 1u && lvl == 0u) {
        if (s->rises >= s->wr_bits)
            s->falls_after++;
    } else if (s->sck == 0u && lvl == 1u) {
        TEST_ASSERT_LESS_THAN_UINT32(MAX_RISE, s->rises);
        s->rise_clk[s->rises] = s->clk;
        s->rise_mosi[s->rises] = s->mosi;
        s->high_len[s->rises] = 0u;
        s->rises++;
    }
    if (lvl == 1u)
        s->high_len[s->rises - 1u]++;
    s->sck = lvl;
    s->clk++;
}

static void run(sim_t *s)
{
    while (s->clk < MAX_CLK) {
        const uint16_t w = s->p->ins[s->pc];
        const unsigned lvl = (w >> 12) & 1u, dly = (w >> 8) & 15u, op = w >> 13;
        unsigned next = s->pc + 1u >= s->p->len ? 0u : s->pc + 1u;
        if (op == 4u) { /* pull */
            const bool ifempty = (w & 0x40u) != 0u;
            if (!ifempty || s->osr_cnt >= 8u) {
                if (s->txi >= s->ntx) { /* stall */
                    tick(s, lvl);
                    if (s->pc == 0u) {
                        s->idle = true;
                        return;
                    }
                    TEST_FAIL_MESSAGE("stall outside instruction 0");
                }
                s->osr = s->tx[s->txi++];
                s->osr_cnt = 0u;
            }
        } else if (op == 3u) { /* out */
            const unsigned dst = (w >> 5) & 7u, n = w & 31u;
            const uint32_t v = s->osr >> (32u - n);
            s->osr = n == 32u ? 0u : s->osr << n;
            s->osr_cnt += n;
            if (dst == 0u)
                s->mosi = v & 1u;
            else if (dst == 1u)
                s->x = v;
            else if (dst == 2u)
                s->y = v;
            else
                TEST_FAIL_MESSAGE("unexpected out destination");
        } else if (op == 2u) { /* in pins */
            TEST_ASSERT_EQUAL_HEX16(0x4001u, w & 0xE0FFu);
            tick(s, lvl); /* the pin level of this clock */
            s->in_clk[s->nin] = s->clk - 1u;
            s->in_rise[s->nin] = s->rises;
            s->nin++;
            s->isr = s->isr << 1 | miso(s);
            if (++s->isr_cnt == 8u) {
                TEST_ASSERT_LESS_THAN_UINT32(MAX_RX, s->nrx);
                s->rx[s->nrx++] = (uint8_t)s->isr;
                s->isr = 0u;
                s->isr_cnt = 0u;
            }
            for (unsigned k = 0; k < dly; k++)
                tick(s, lvl);
            s->pc = next;
            continue;
        } else if (op == 0u) { /* jmp */
            const unsigned cond = (w >> 5) & 7u, target = w & 31u;
            bool take;
            if (cond == 2u) {
                take = s->x != 0u;
                s->x--;
            } else if (cond == 3u) {
                take = s->y == 0u;
            } else if (cond == 4u) {
                take = s->y != 0u;
                s->y--;
            } else {
                TEST_FAIL_MESSAGE("unexpected jmp condition");
                return;
            }
            if (take)
                next = target;
        } else if (w != (0xA042u | (w & 0x1F00u))) {
            TEST_FAIL_MESSAGE("unexpected instruction");
        }
        for (unsigned k = 0; k <= dly; k++)
            tick(s, lvl);
        s->pc = next;
    }
    TEST_FAIL_MESSAGE("no idle state within MAX_CLK");
}

static void sim_init(sim_t *s, const ru_spi_prog_t *p, const uint32_t *tx, unsigned ntx)
{
    memset(s, 0, sizeof *s);
    s->p = p;
    s->tx = tx;
    s->ntx = ntx;
    s->osr_cnt = 32u; /* empty */
}

/* FIFO words of one transaction: header, then each write byte replicated over the word (8-bit FIFO writes) */
static unsigned fifo_words(uint32_t *words, const uint8_t *wr, unsigned nw, unsigned nr)
{
    TEST_ASSERT_TRUE(ru_spi_prog_header(nw, nr, &words[0]));
    for (unsigned i = 0; i < nw; i++)
        words[1u + i] = wr[i] * 0x01010101u;
    return 1u + nw;
}

static unsigned bit_of(const uint8_t *b, unsigned k)
{
    return (b[k / 8u] >> (7u - k % 8u)) & 1u;
}

static void check_transaction(unsigned n, unsigned d)
{
    ru_spi_prog_params_t pp = {n, d};
    ru_spi_prog_t p;
    TEST_ASSERT_TRUE(ru_spi_prog_build(&pp, &p));
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(RU_SPI_PROG_MAX, p.len);
    static const uint8_t wr[5] = {0x0Bu, 0x12u, 0x34u, 0x56u, 0x00u};
    static const uint8_t sl[4] = {0xA5u, 0x3Cu, 0x81u, 0x7Eu};
    uint32_t words[8];
    const unsigned nw = fifo_words(words, wr, 5u, 4u);
    static sim_t s;
    sim_init(&s, &p, words, nw);
    s.wr_bits = 40u;
    s.sl = sl;
    s.sl_bits = 32u;
    run(&s);
    TEST_ASSERT_TRUE(s.idle);
    TEST_ASSERT_EQUAL_UINT32(0u, s.sck); /* idle with SCK low */
    /* 72 clocks; the last loop pass runs up to d - 1 sys clocks past the last bit's period: one more pulse for
     * d >= 1, two for d > n, the last one min(d - k * n, n / 2) clocks high */
    const unsigned extra = (d >= 1u ? 1u : 0u) + (d > n ? 1u : 0u);
    TEST_ASSERT_EQUAL_UINT32(72u + extra, s.rises);
    if (extra > 0u) {
        const unsigned rest = d - (extra - 1u) * n;
        TEST_ASSERT_EQUAL_UINT32(rest < n / 2u ? rest : n / 2u, s.high_len[72u + extra - 1u]);
    }
    /* every SCK period exactly n sys clocks with the high phase n / 2, write and read, across the turn-around */
    for (unsigned k = 0; k < 72u; k++) {
        TEST_ASSERT_EQUAL_UINT32(n / 2u, s.high_len[k]);
        if (k > 0u)
            TEST_ASSERT_EQUAL_UINT32(n, s.rise_clk[k] - s.rise_clk[k - 1u]);
    }
    /* MOSI carries the write bits MSB first, stable at each rising edge */
    for (unsigned k = 0; k < 40u; k++)
        TEST_ASSERT_EQUAL_UINT32(bit_of(wr, k), s.rise_mosi[k]);
    /* bit j is sampled d sys clocks after the rising edge of read clock j */
    TEST_ASSERT_EQUAL_UINT32(32u, s.nin);
    for (unsigned j = 0; j < 32u; j++)
        TEST_ASSERT_EQUAL_UINT32(s.rise_clk[40u + j] + d, s.in_clk[j]);
    TEST_ASSERT_EQUAL_UINT32(4u, s.nrx);
    if (d < n / 2u) /* sampled in the high phase: the bit the slave put out on the falling edge before */
        TEST_ASSERT_EQUAL_HEX8_ARRAY(sl, s.rx, 4u);
}

static void test_spi_prog_waveform_every_period_and_slot(void)
{
    for (unsigned n = RU_SPI_PROG_PERIOD_MIN; n <= RU_SPI_PROG_PERIOD_MAX; n++)
        for (unsigned d = 0u; d < 2u * n; d++)
            check_transaction(n, d);
}

static void test_spi_prog_fits_instruction_memory(void)
{
    unsigned longest = 0u;
    for (unsigned n = RU_SPI_PROG_PERIOD_MIN; n <= RU_SPI_PROG_PERIOD_MAX; n++)
        for (unsigned d = 0u; d < 2u * n; d++) {
            ru_spi_prog_params_t pp = {n, d};
            ru_spi_prog_t p;
            TEST_ASSERT_TRUE(ru_spi_prog_build(&pp, &p));
            if (p.len > longest)
                longest = p.len;
        }
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(RU_SPI_PROG_MAX, longest);
}

static void test_spi_prog_fixed_part(void)
{
    ru_spi_prog_params_t pp = {5u, 3u};
    ru_spi_prog_t p;
    TEST_ASSERT_TRUE(ru_spi_prog_build(&pp, &p));
    TEST_ASSERT_EQUAL_HEX16(0x80A0u, p.ins[0]);           /* pull block, side 0 */
    TEST_ASSERT_EQUAL_HEX16(0x6030u, p.ins[1]);           /* out x, 16 */
    TEST_ASSERT_EQUAL_HEX16(0x6050u, p.ins[2]);           /* out y, 16 */
    TEST_ASSERT_EQUAL_HEX16(0x80E0u, p.ins[3]);           /* pull ifempty block */
    TEST_ASSERT_EQUAL_HEX16(0x6001u | 1u << 8, p.ins[4]); /* out pins, 1 [l - 2 = 1] */
    TEST_ASSERT_EQUAL_HEX16(0x1043u | 1u << 8, p.ins[5]); /* jmp x-- 3 side 1 [h - 1 = 1] */
    TEST_ASSERT_EQUAL_HEX16(0x0060u, p.ins[6]);           /* jmp !y 0 */
    TEST_ASSERT_EQUAL_HEX16(0x0088u | 1u << 8, p.ins[7]); /* jmp y-- 8 [l - 2] */
    for (unsigned i = 0; i < p.len; i++) /* no set, no side-set CS, MOSI/MISO by out/in only */
        TEST_ASSERT_NOT_EQUAL_UINT32(7u, p.ins[i] >> 13);
}

/* a page program: 4 + 256 bytes in one transaction, write only; then a 1-byte command */
static void test_spi_prog_write_only(void)
{
    ru_spi_prog_params_t pp = {4u, 0u};
    ru_spi_prog_t p;
    TEST_ASSERT_TRUE(ru_spi_prog_build(&pp, &p));
    static uint8_t wr[RU_SPI_PROG_MAX_WRITE + 1u];
    static uint32_t words[RU_SPI_PROG_MAX_WRITE + 4u];
    for (unsigned i = 0; i < RU_SPI_PROG_MAX_WRITE; i++)
        wr[i] = (uint8_t)(i * 37u + 5u);
    unsigned nw = fifo_words(words, wr, RU_SPI_PROG_MAX_WRITE, 0u);
    static const uint8_t wren = 0x06u;
    nw += fifo_words(words + nw, &wren, 1u, 0u);
    static sim_t s;
    sim_init(&s, &p, words, nw);
    s.wr_bits = 0xFFFFFFFFu;
    run(&s);
    TEST_ASSERT_TRUE(s.idle);
    TEST_ASSERT_EQUAL_UINT32(8u * (RU_SPI_PROG_MAX_WRITE + 1u), s.rises);
    TEST_ASSERT_EQUAL_UINT32(0u, s.nin);
    for (unsigned k = 0; k < 8u * RU_SPI_PROG_MAX_WRITE; k++)
        TEST_ASSERT_EQUAL_UINT32(bit_of(wr, k), s.rise_mosi[k]);
    for (unsigned k = 0; k < 8u; k++)
        TEST_ASSERT_EQUAL_UINT32(bit_of(&wren, k), s.rise_mosi[8u * RU_SPI_PROG_MAX_WRITE + k]);
}

/* two read transactions back to back: the second starts cleanly at instruction 0 */
static void test_spi_prog_back_to_back(void)
{
    ru_spi_prog_params_t pp = {6u, 2u};
    ru_spi_prog_t p;
    TEST_ASSERT_TRUE(ru_spi_prog_build(&pp, &p));
    static const uint8_t a[1] = {0x05u}, b[4] = {0x03u, 0x00u, 0x10u, 0x00u};
    uint32_t words[8];
    unsigned nw = fifo_words(words, a, 1u, 1u);
    nw += fifo_words(words + nw, b, 4u, 2u);
    static sim_t s;
    sim_init(&s, &p, words, nw);
    s.wr_bits = 0xFFFFFFFFu; /* slave silent (MISO high) */
    run(&s);
    TEST_ASSERT_TRUE(s.idle);
    /* each read ends with one partial pulse (d = 2): 8 + 8 + 1, then 32 + 16 + 1 */
    TEST_ASSERT_EQUAL_UINT32(8u + 8u + 1u + 32u + 16u + 1u, s.rises);
    TEST_ASSERT_EQUAL_UINT32(3u, s.nrx);
    for (unsigned k = 0; k < 8u; k++)
        TEST_ASSERT_EQUAL_UINT32(bit_of(a, k), s.rise_mosi[k]);
    for (unsigned k = 0; k < 32u; k++)
        TEST_ASSERT_EQUAL_UINT32(bit_of(b, k), s.rise_mosi[17u + k]);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, s.rx[0]);
}

static void test_spi_prog_parameter_limits(void)
{
    ru_spi_prog_params_t pp = {4u, 7u};
    ru_spi_prog_t p, keep;
    TEST_ASSERT_TRUE(ru_spi_prog_build(&pp, &p));
    keep = p;
    pp.sample = 8u; /* >= 2N */
    TEST_ASSERT_FALSE(ru_spi_prog_build(&pp, &p));
    pp.period = 3u;
    pp.sample = 0u;
    TEST_ASSERT_FALSE(ru_spi_prog_build(&pp, &p));
    pp.period = 17u;
    TEST_ASSERT_FALSE(ru_spi_prog_build(&pp, &p));
    pp.period = 16u;
    pp.sample = 31u;
    ru_spi_prog_t q;
    TEST_ASSERT_TRUE(ru_spi_prog_build(&pp, &q));
    TEST_ASSERT_EQUAL_MEMORY(&keep, &p, sizeof p); /* failed builds leave out unchanged */
}

static void test_spi_prog_header_limits(void)
{
    uint32_t w = 0x12345678u;
    TEST_ASSERT_FALSE(ru_spi_prog_header(0u, 4u, &w));
    TEST_ASSERT_FALSE(ru_spi_prog_header(RU_SPI_PROG_MAX_WRITE + 1u, 0u, &w));
    TEST_ASSERT_FALSE(ru_spi_prog_header(5u, RU_SPI_PROG_MAX_READ + 1u, &w));
    TEST_ASSERT_EQUAL_HEX32(0x12345678u, w);
    TEST_ASSERT_TRUE(ru_spi_prog_header(1u, 0u, &w));
    TEST_ASSERT_EQUAL_HEX32(7u << 16, w);
    TEST_ASSERT_TRUE(ru_spi_prog_header(RU_SPI_PROG_MAX_WRITE, RU_SPI_PROG_MAX_READ, &w));
    TEST_ASSERT_EQUAL_HEX32((2079u << 16) | 8192u, w);
}

static void test_spi_max_payload(void)
{
    /* 252 MHz, N 5 (40 sys clocks per byte), 7 us: 1764 - 100 clocks = 41 bytes, minus 5 header bytes */
    TEST_ASSERT_EQUAL_UINT32(36u, ru_spi_max_payload(252000000u, 40u, 5u, 7000u));
    /* NOR read window 16 us - 1.5 us at 252 MHz, N 5 */
    TEST_ASSERT_EQUAL_UINT32(83u, ru_spi_max_payload(252000000u, 40u, 5u, 14500u));
    TEST_ASSERT_EQUAL_UINT32(0u, ru_spi_max_payload(252000000u, 40u, 5u, 300u));
    TEST_ASSERT_EQUAL_UINT32(0u, ru_spi_max_payload(252000000u, 0u, 5u, 7000u));
    TEST_ASSERT_EQUAL_UINT32(0u, ru_spi_max_payload(252000000u, 400u, 5u, 7000u));
}

static void test_spi_bytes_uniform(void)
{
    uint8_t b[16];
    memset(b, 0xFF, sizeof b);
    TEST_ASSERT_TRUE(ru_spi_bytes_uniform(b, sizeof b));
    memset(b, 0x00, sizeof b);
    TEST_ASSERT_TRUE(ru_spi_bytes_uniform(b, sizeof b));
    memset(b, 0xA5, sizeof b); /* uniform, but data: a shifted read differs */
    TEST_ASSERT_FALSE(ru_spi_bytes_uniform(b, sizeof b));
    memset(b, 0xFF, sizeof b);
    b[15] = 0xFEu;
    TEST_ASSERT_FALSE(ru_spi_bytes_uniform(b, sizeof b));
    b[15] = 0xFFu;
    b[0] = 0x00u;
    TEST_ASSERT_FALSE(ru_spi_bytes_uniform(b, sizeof b));
    TEST_ASSERT_TRUE(ru_spi_bytes_uniform(b, 0u));
}

static void test_spi_prog_window(void)
{
    const uint32_t err[] = {5u, 0u, 0u, 3u, 0u, 0u, 0u, 1u, 0u, 0u, 0u};
    unsigned first, len;
    ru_spi_prog_window(err, 11u, &first, &len);
    TEST_ASSERT_EQUAL_UINT32(4u, first); /* 4..6 and 8..10 are both 3 long: the earlier one */
    TEST_ASSERT_EQUAL_UINT32(3u, len);
    const uint32_t bad[] = {1u, 2u};
    ru_spi_prog_window(bad, 2u, &first, &len);
    TEST_ASSERT_EQUAL_UINT32(0u, len);
    const uint32_t good[] = {0u, 0u, 0u};
    ru_spi_prog_window(good, 3u, &first, &len);
    TEST_ASSERT_EQUAL_UINT32(0u, first);
    TEST_ASSERT_EQUAL_UINT32(3u, len);
}

void run_spi_prog_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_spi_prog_waveform_every_period_and_slot);
    RUN_TEST(test_spi_prog_fits_instruction_memory);
    RUN_TEST(test_spi_prog_fixed_part);
    RUN_TEST(test_spi_prog_write_only);
    RUN_TEST(test_spi_prog_back_to_back);
    RUN_TEST(test_spi_prog_parameter_limits);
    RUN_TEST(test_spi_prog_header_limits);
    RUN_TEST(test_spi_max_payload);
    RUN_TEST(test_spi_bytes_uniform);
    RUN_TEST(test_spi_prog_window);
}
