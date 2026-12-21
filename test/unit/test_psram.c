#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rp2atu/psram/clock_plan.h"
#include "rp2atu/psram/psram_cmd.h"
#include "rp2atu/psram/psram_prog.h"
#include "rp2atu/psram/psram_test.h"
#include "test_suites.h"
#include "unity.h"

/* ---- commands, headers, burst limits ---- */

static void test_cmd_read_header(void)
{
    uint8_t h[RU_PSRAM_HDR_LEN];
    TEST_ASSERT_TRUE(ru_psram_read_hdr(h, 0x123456u, 32u));
    const uint8_t want[] = {7u, 6u + 64u, 0xEBu, 0x12u, 0x34u, 0x56u};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(want, h, 6);
}

static void test_cmd_write_header(void)
{
    uint8_t h[RU_PSRAM_HDR_LEN];
    TEST_ASSERT_TRUE(ru_psram_write_hdr(h, 0x7FFC00u, 64u));
    const uint8_t want[] = {8u + 128u - 1u, 0u, 0x02u, 0x7Fu, 0xFCu, 0x00u};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(want, h, 6);
}

static void test_cmd_range_limits(void)
{
    uint8_t h[RU_PSRAM_HDR_LEN];
    TEST_ASSERT_FALSE(ru_psram_read_hdr(h, 0u, 0u));
    TEST_ASSERT_FALSE(ru_psram_read_hdr(h, 0u, RU_PSRAM_MAX_XFER + 1u));
    TEST_ASSERT_TRUE(ru_psram_read_hdr(h, 0u, RU_PSRAM_MAX_XFER));
    TEST_ASSERT_TRUE(ru_psram_read_hdr(h, RU_PSRAM_PAGE - 1u, 1u));          /* last byte of page 0 */
    TEST_ASSERT_FALSE(ru_psram_read_hdr(h, RU_PSRAM_PAGE - 1u, 2u));         /* crosses the page */
    TEST_ASSERT_TRUE(ru_psram_write_hdr(h, RU_PSRAM_PAGE - 64u, 64u));       /* ends exactly at the page end */
    TEST_ASSERT_FALSE(ru_psram_write_hdr(h, RU_PSRAM_PAGE - 63u, 64u));
    TEST_ASSERT_TRUE(ru_psram_write_hdr(h, RU_PSRAM_SIZE - 1u, 1u));         /* last byte of the chip */
    TEST_ASSERT_FALSE(ru_psram_write_hdr(h, RU_PSRAM_SIZE, 1u));
    TEST_ASSERT_FALSE(ru_psram_read_hdr(h, RU_PSRAM_SIZE - 1u, 2u));
}

static void test_cmd_spi_header_and_id(void)
{
    uint8_t h[4];
    TEST_ASSERT_TRUE(ru_psram_spi_hdr(h, RU_PSRAM_CMD_WRITE, 0x7FFFFFu));
    const uint8_t want[] = {0x02u, 0x7Fu, 0xFFu, 0xFFu};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(want, h, 4);
    TEST_ASSERT_FALSE(ru_psram_spi_hdr(h, RU_PSRAM_CMD_WRITE, RU_PSRAM_SIZE));
    TEST_ASSERT_TRUE(ru_psram_id_ok(0x0Du, 0x5Du));
    TEST_ASSERT_FALSE(ru_psram_id_ok(0x0Du, 0x55u));
    TEST_ASSERT_FALSE(ru_psram_id_ok(0x00u, 0x5Du));
    TEST_ASSERT_FALSE(ru_psram_id_ok(0xFFu, 0xFFu));
}

static void test_burst_limit_by_sck(void)
{
    /* 7 us budget: clocks = sck * 7e-6; 14 fixed clocks (8 header + 6 wait), 2 per byte */
    TEST_ASSERT_EQUAL_UINT32(63u, ru_psram_max_burst(20000000u));
    TEST_ASSERT_EQUAL_UINT32(64u, ru_psram_max_burst(21000000u)); /* 66 -> capped */
    TEST_ASSERT_EQUAL_UINT32(0u, ru_psram_max_burst(2285714u));   /* 15 clocks: nothing fits */
    TEST_ASSERT_EQUAL_UINT32(1u, ru_psram_max_burst(2285715u));   /* 16 clocks: 1 byte */
    TEST_ASSERT_EQUAL_UINT32(0u, ru_psram_max_burst(0u));
}

static void test_burst_limit_by_periods(void)
{
    /* 7 us budget in sys clocks; reads: 8 wr + 6 rd + RU_PSRAM_XFER_OVERHEAD_CLOCKS (100) + 2 rd per byte, writes:
     * 8 wr + 100 + 2 wr per byte */
    TEST_ASSERT_EQUAL_UINT32(100u, RU_PSRAM_XFER_OVERHEAD_CLOCKS);
    TEST_ASSERT_EQUAL_UINT32(58u, ru_psram_max_burst_periods(200000000u, 10u, 10u)); /* (1400 - 240) / 20 */
    TEST_ASSERT_EQUAL_UINT32(57u, ru_psram_max_burst_periods(125000000u, 6u, 6u));   /* (875 - 184) / 12 */
    TEST_ASSERT_EQUAL_UINT32(23u, ru_psram_max_burst_periods(100000000u, 10u, 10u));
    /* the operating points: 200 MHz N 7 still capped at 64; 125 MHz is only the burst formula (no operating point) */
    TEST_ASSERT_EQUAL_UINT32(64u, ru_psram_max_burst_periods(200000000u, 7u, 7u));
    TEST_ASSERT_EQUAL_UINT32(48u, ru_psram_max_burst_periods(125000000u, 7u, 7u));
    /* a slow write phase limits: reads would allow 143, writes (1400 - 128 - 100) / 32 = 36 */
    TEST_ASSERT_EQUAL_UINT32(36u, ru_psram_max_burst_periods(200000000u, 16u, 4u));
    TEST_ASSERT_EQUAL_UINT32(0u, ru_psram_max_burst_periods(10000000u, 10u, 10u));
    /* boundary: reads need 8 * 4 + 6 * 4 + 100 + 2 * 4 = 164 clocks for one byte, 7 us at 23.5 MHz = 164.5 */
    TEST_ASSERT_EQUAL_UINT32(1u, ru_psram_max_burst_periods(23500000u, 4u, 4u));
    TEST_ASSERT_EQUAL_UINT32(0u, ru_psram_max_burst_periods(23400000u, 4u, 4u)); /* 163.8 -> 163 clocks */
}

static void test_pow2_burst(void)
{
    TEST_ASSERT_EQUAL_UINT32(0u, ru_psram_pow2_burst(0u));
    TEST_ASSERT_EQUAL_UINT32(1u, ru_psram_pow2_burst(1u));
    TEST_ASSERT_EQUAL_UINT32(32u, ru_psram_pow2_burst(48u));
    TEST_ASSERT_EQUAL_UINT32(32u, ru_psram_pow2_burst(63u));
    TEST_ASSERT_EQUAL_UINT32(64u, ru_psram_pow2_burst(64u));
    TEST_ASSERT_EQUAL_UINT32(64u, ru_psram_pow2_burst(200u)); /* <= RU_PSRAM_MAX_XFER */
}

static void test_pattern_depends_on_address_and_seed(void)
{
    int diff_addr = 0, diff_seed = 0;
    for (uint32_t a = 0; a < 256u; a++) {
        if (ru_psram_pattern(a, 1u) != ru_psram_pattern(a + 1u, 1u))
            diff_addr++;
        if (ru_psram_pattern(a, 1u) != ru_psram_pattern(a, 2u))
            diff_seed++;
    }
    TEST_ASSERT_GREATER_THAN(200, diff_addr);
    TEST_ASSERT_GREATER_THAN(200, diff_seed);
    TEST_ASSERT_EQUAL_UINT8(ru_psram_pattern(0x1234u, 7u), ru_psram_pattern(0x1234u, 7u));
}

/* ---- PIO program ---- */

#define DELAY_OF(w, cs) (((w) >> 8) & ((cs) ? 7u : 15u))
#define SCK_OF(w) (((w) >> 12) & 1u)
#define CS_OF(w) (((w) >> 11) & 1u)

/* Simulates one pass over the read part from instruction 8: the SCK level of each sys clock and the clock of `in`. */
static void read_waveform(const ru_psram_prog_t *p, bool cs, unsigned *levels, unsigned *nclk, int *in_clock,
                          unsigned *loop_clocks)
{
    unsigned c = 0u;
    *in_clock = -1;
    for (unsigned i = 8u; i < p->len; i++) {
        uint16_t w = p->ins[i];
        unsigned len = 1u + DELAY_OF(w, cs);
        if ((w & 0xE000u) == 0x4000u) {
            *in_clock = (int)c; /* the first (only) in */
            *loop_clocks = 0u;
        }
        for (unsigned k = 0; k < len; k++)
            levels[c++] = SCK_OF(w);
    }
    *nclk = c;
    if (*in_clock >= 0)
        *loop_clocks = c - (unsigned)*in_clock;
}

static void check_read_program(unsigned n, unsigned d, bool cs)
{
    ru_psram_prog_params_t pp = {8u, n, d, cs, 0u};
    ru_psram_prog_t p;
    TEST_ASSERT_TRUE(ru_psram_prog_build(&pp, &p));
    TEST_ASSERT_LESS_OR_EQUAL_UINT8(RU_PSRAM_PROG_MAX, p.len);
    unsigned lv[256], nclk, loop;
    int inc;
    read_waveform(&p, cs, lv, &nclk, &inc, &loop);
    /* pre-roll clocks 0..d-1, then the loop body d..d+n-1 with `in` first: SCK level of sys clock c is high iff
     * c % n < n / 2; the sample sits at clock d; one loop iteration is exactly n clocks */
    TEST_ASSERT_EQUAL_INT((int)d, inc);
    TEST_ASSERT_EQUAL_UINT32(n, loop);
    TEST_ASSERT_EQUAL_UINT32(d + n, nclk);
    for (unsigned c = 0; c < nclk; c++)
        TEST_ASSERT_EQUAL_UINT32(c % n < n / 2u ? 1u : 0u, lv[c]);
}

static void test_prog_read_waveform_one_bit_layout(void)
{
    for (unsigned n = 4u; n <= 32u; n += 3u)
        for (unsigned d = 0u; d < 2u * n; d += 5u)
            check_read_program(n, d, false);
    check_read_program(10u, 3u, false);
    check_read_program(11u, 0u, false);  /* odd period, sample at the first clock */
    check_read_program(12u, 23u, false); /* latest sample slot */
}

static void test_prog_read_waveform_two_bit_layout(void)
{
    for (unsigned n = 4u; n <= 16u; n++)
        for (unsigned d = 0u; d < 2u * n; d += 3u)
            check_read_program(n, d, true);
}

static void test_prog_fixed_part(void)
{
    ru_psram_prog_params_t pp = {10u, 10u, 3u, false, 0u};
    ru_psram_prog_t p;
    TEST_ASSERT_TRUE(ru_psram_prog_build(&pp, &p));
    TEST_ASSERT_EQUAL_HEX16(0x6028u, p.ins[0]);  /* out x, 8 */
    TEST_ASSERT_EQUAL_HEX16(0x6048u, p.ins[1]);  /* out y, 8 */
    TEST_ASSERT_EQUAL_HEX16(0xE08Fu, p.ins[2]);  /* set pindirs, 0xF */
    TEST_ASSERT_EQUAL_HEX16(0x6404u, p.ins[3]);  /* out pins, 4 side 0 delay 4 (wl 5) */
    TEST_ASSERT_EQUAL_HEX16(0x1443u, p.ins[4]);  /* jmp x-- 3 side 1 delay 4 (wh 5) */
    TEST_ASSERT_EQUAL_HEX16(0x0060u, p.ins[5]);  /* jmp !y 0 */
    TEST_ASSERT_EQUAL_HEX16(0xE080u | (2u << 8), p.ins[6]); /* set pindirs 0, delay rl - 3 = 2 */
    TEST_ASSERT_EQUAL_HEX16(0x0088u, p.ins[7]);  /* jmp y-- to the next instruction, 8 */
}

static void test_prog_two_bit_side_set_layout(void)
{
    ru_psram_prog_params_t pp = {10u, 10u, 3u, true, 0u};
    ru_psram_prog_t p;
    TEST_ASSERT_TRUE(ru_psram_prog_build(&pp, &p));
    TEST_ASSERT_EQUAL_HEX16(0x6028u | 0x0800u, p.ins[0]); /* idle instruction: CS (bit 11) high, SCK low */
    for (unsigned i = 1u; i < p.len; i++)
        TEST_ASSERT_EQUAL_UINT32(0u, CS_OF(p.ins[i]));    /* CS low on every other instruction */
    TEST_ASSERT_EQUAL_UINT32(0u, SCK_OF(p.ins[0]));
    TEST_ASSERT_EQUAL_UINT32(1u, SCK_OF(p.ins[4]));       /* write high phase: SCK high */
    TEST_ASSERT_EQUAL_UINT32(4u, DELAY_OF(p.ins[4], true));
    TEST_ASSERT_EQUAL_UINT32(4u, DELAY_OF(p.ins[3], true));
    for (unsigned i = 0u; i < p.len; i++)
        TEST_ASSERT_LESS_OR_EQUAL_UINT32(7u, DELAY_OF(p.ins[i], true));
    /* the same program in the 1-bit layout has no CS bit anywhere */
    pp.cs_in_program = false;
    ru_psram_prog_t q;
    TEST_ASSERT_TRUE(ru_psram_prog_build(&pp, &q));
    TEST_ASSERT_EQUAL_HEX16(0x6028u, q.ins[0]);
}

static void test_prog_parameter_limits(void)
{
    ru_psram_prog_t p;
    memset(&p, 0, sizeof p);
    ru_psram_prog_params_t pp = {10u, 10u, 3u, false, 0u};
    TEST_ASSERT_TRUE(ru_psram_prog_build(&pp, &p));
    unsigned len = p.len;
    TEST_ASSERT_GREATER_THAN(8u, len);
    ru_psram_prog_t keep = p;
    pp.rd_period = 3u;
    TEST_ASSERT_FALSE(ru_psram_prog_build(&pp, &p));
    pp.rd_period = 33u;
    TEST_ASSERT_FALSE(ru_psram_prog_build(&pp, &p));
    pp.rd_period = 32u;
    pp.sample = 64u;
    TEST_ASSERT_FALSE(ru_psram_prog_build(&pp, &p));
    pp.sample = 63u;
    TEST_ASSERT_TRUE(ru_psram_prog_build(&pp, &p));
    pp.rd_period = 10u;
    pp.sample = 20u; /* 2 * rd_period */
    TEST_ASSERT_FALSE(ru_psram_prog_build(&pp, &p));
    pp.sample = 3u;
    pp.wr_period = 3u;
    TEST_ASSERT_FALSE(ru_psram_prog_build(&pp, &p));
    pp.wr_period = 33u;
    TEST_ASSERT_FALSE(ru_psram_prog_build(&pp, &p));
    /* the 2-bit layout allows 16 at most */
    pp.wr_period = 16u;
    pp.rd_period = 16u;
    pp.cs_in_program = true;
    TEST_ASSERT_TRUE(ru_psram_prog_build(&pp, &p));
    pp.rd_period = 17u;
    TEST_ASSERT_FALSE(ru_psram_prog_build(&pp, &p));
    pp.rd_period = 16u;
    pp.wr_period = 17u;
    TEST_ASSERT_FALSE(ru_psram_prog_build(&pp, &p));
    TEST_ASSERT_EQUAL_UINT32(32u, ru_psram_prog_period_max(false));
    TEST_ASSERT_EQUAL_UINT32(16u, ru_psram_prog_period_max(true));
    /* a failed build leaves the output unchanged */
    ru_psram_prog_t out = keep;
    pp.wr_period = 2u;
    TEST_ASSERT_FALSE(ru_psram_prog_build(&pp, &out));
    TEST_ASSERT_EQUAL_MEMORY(&keep, &out, sizeof out);
}

static void test_prog_fits_instruction_memory(void)
{
    /* every legal 1-bit combination with a plausible sample fits into 32 instructions or is refused cleanly */
    for (unsigned n = 4u; n <= 32u; n++)
        for (unsigned d = 0u; d < 2u * n; d++) {
            ru_psram_prog_params_t pp = {n, n, d, false, 0u};
            ru_psram_prog_t p;
            if (ru_psram_prog_build(&pp, &p))
                TEST_ASSERT_LESS_OR_EQUAL_UINT8(RU_PSRAM_PROG_MAX, p.len);
        }
}

static void test_prog_window(void)
{
    const uint32_t err[] = {5u, 0u, 0u, 3u, 0u, 0u, 0u, 1u, 0u, 0u, 0u};
    unsigned first, len;
    ru_psram_prog_window(err, 11u, &first, &len);
    TEST_ASSERT_EQUAL_UINT32(4u, first); /* 4..6 and 8..10 are both 3 long: the earlier one */
    TEST_ASSERT_EQUAL_UINT32(3u, len);
    const uint32_t bad[] = {1u, 2u};
    ru_psram_prog_window(bad, 2u, &first, &len);
    TEST_ASSERT_EQUAL_UINT32(0u, len);
    const uint32_t good[] = {0u, 0u, 0u};
    ru_psram_prog_window(good, 3u, &first, &len);
    TEST_ASSERT_EQUAL_UINT32(0u, first);
    TEST_ASSERT_EQUAL_UINT32(3u, len);
}

static void test_cs_high_clocks(void)
{
    TEST_ASSERT_EQUAL_UINT32(4u, ru_psram_cs_high_clocks(200000000u)); /* 3.6 */
    TEST_ASSERT_EQUAL_UINT32(3u, ru_psram_cs_high_clocks(125000000u)); /* 2.25 */
    TEST_ASSERT_EQUAL_UINT32(1u, ru_psram_cs_high_clocks(55555555u));  /* 17.99 ns per clock >= 18 ns? 0.99999 -> 1 */
    TEST_ASSERT_EQUAL_UINT32(2u, ru_psram_cs_high_clocks(55555556u));  /* just above 1.0 clock */
    TEST_ASSERT_EQUAL_UINT32(18u, ru_psram_cs_high_clocks(1000000000u));
    TEST_ASSERT_EQUAL_UINT32(1u, ru_psram_cs_high_clocks(0u));
}

/* CS-high clocks between two back-to-back transactions: instruction 0 is the only one with CS high; its side-set applies
 * when it starts (also while stalled), the delay runs after the stall, the next instruction drops CS. */
static void check_cs_high(uint32_t khz)
{
    ru_clock_plan_t pl;
    TEST_ASSERT_TRUE(ru_clock_plan_make(khz, &pl));
    ru_psram_prog_params_t pp = {pl.psram_wr_period, pl.psram_period, pl.psram_sample, true, pl.psram_cs_high};
    ru_psram_prog_t p;
    TEST_ASSERT_TRUE(ru_psram_prog_build(&pp, &p));
    unsigned high_clocks = 1u + DELAY_OF(p.ins[0], true);
    TEST_ASSERT_EQUAL_UINT32(pl.psram_cs_high, high_clocks);
    TEST_ASSERT_EQUAL_UINT32(0u, CS_OF(p.ins[1]));
    /* ns: clocks * 1e9 / sys_hz >= tCPH */
    TEST_ASSERT_TRUE((uint64_t)high_clocks * 1000000000ull >= (uint64_t)RU_PSRAM_TCPH_NS * pl.sys_hz);
    /* and without the delay it would be too short */
    TEST_ASSERT_TRUE((uint64_t)1 * 1000000000ull < (uint64_t)RU_PSRAM_TCPH_NS * pl.sys_hz);
}

static void test_prog_cs_high_between_transactions(void)
{
    check_cs_high(200000u);
    check_cs_high(252000u);
    ru_psram_prog_params_t pp = {10u, 10u, 3u, true, 9u};
    ru_psram_prog_t p;
    TEST_ASSERT_FALSE(ru_psram_prog_build(&pp, &p)); /* more than 8 clocks do not fit the delay field */
    pp.cs_high = 8u;
    TEST_ASSERT_TRUE(ru_psram_prog_build(&pp, &p));
    TEST_ASSERT_EQUAL_UINT32(8u, 1u + DELAY_OF(p.ins[0], true));
    pp.cs_in_program = false; /* software CS: no delay on instruction 0 */
    TEST_ASSERT_TRUE(ru_psram_prog_build(&pp, &p));
    TEST_ASSERT_EQUAL_HEX16(0x6028u, p.ins[0]);
}

/* the header/wait part (instructions 0..7) for every write period and both layouts */
static void test_prog_header_part(void)
{
    for (int cs = 0; cs <= 1; cs++) {
        unsigned pmax = cs ? 16u : 32u;
        for (unsigned wr = 4u; wr <= pmax; wr++) {
            for (unsigned rd = 4u; rd <= pmax; rd += 4u) {
                ru_psram_prog_params_t pp = {wr, rd, 1u, cs != 0, 1u};
                ru_psram_prog_t p;
                TEST_ASSERT_TRUE(ru_psram_prog_build(&pp, &p));
                unsigned wh = wr / 2u, wl = wr - wh, rl = rd - rd / 2u;
                TEST_ASSERT_EQUAL_HEX16(0x6028u | (cs ? 0x0800u : 0u), p.ins[0]); /* out x, 8 (CS high: bit 11) */
                TEST_ASSERT_EQUAL_HEX16(0x6048u, p.ins[1]);            /* out y, 8 */
                TEST_ASSERT_EQUAL_HEX16(0xE08Fu, p.ins[2]);            /* set pindirs, 0xF */
                TEST_ASSERT_EQUAL_HEX16(0x6004u | ((wl - 1u) << 8), p.ins[3]);                /* out pins, 4: SCK low */
                TEST_ASSERT_EQUAL_HEX16(0x1043u | ((wh - 1u) << 8), p.ins[4]);                /* jmp x--, 3: SCK high */
                TEST_ASSERT_EQUAL_HEX16(0x0060u, p.ins[5]);            /* jmp !y, 0 */
                TEST_ASSERT_EQUAL_HEX16(0xE080u | ((rl > 3u ? rl - 3u : 0u) << 8), p.ins[6]); /* set pindirs, 0 */
                TEST_ASSERT_EQUAL_HEX16(0x0088u, p.ins[7]);            /* jmp y--, 8 */
            }
        }
    }
}

/* ---- memory test with a simulated, faulty PSRAM ---- */

typedef struct {
    uint8_t *mem;
    uint8_t or_mask, and_mask;        /* read data fault: (v | or) & and */
    int swap_a, swap_b;               /* address bits swapped (-1 = none) */
    bool swap_read_only;              /* the swap acts on reads only (a swap on both paths is a bijection) */
    int short_a, short_b;             /* address bits shorted (wired AND; -1 = none) */
    int stuck0_bit;                   /* address bit stuck at 0 (-1 = none) */
    unsigned writes_left, reads_left; /* refuse after this many transfers */
} sim_t;

static uint32_t sim_map(const sim_t *s, uint32_t a, bool is_read)
{
    if (s->swap_a >= 0 && (is_read || !s->swap_read_only)) {
        uint32_t ba = (a >> s->swap_a) & 1u, bb = (a >> s->swap_b) & 1u;
        a &= ~((1u << s->swap_a) | (1u << s->swap_b));
        a |= (bb << s->swap_a) | (ba << s->swap_b);
    }
    if (s->short_a >= 0) {
        uint32_t v = ((a >> s->short_a) & (a >> s->short_b)) & 1u;
        a &= ~((1u << s->short_a) | (1u << s->short_b));
        a |= (v << s->short_a) | (v << s->short_b);
    }
    if (s->stuck0_bit >= 0)
        a &= ~(1u << s->stuck0_bit);
    return a;
}

static bool sim_read(void *ctx, uint32_t addr, uint8_t *dst, uint32_t n)
{
    sim_t *s = ctx;
    if (s->reads_left-- == 0u)
        return false;
    for (uint32_t i = 0; i < n; i++)
        dst[i] = (uint8_t)((s->mem[sim_map(s, addr + i, true)] | s->or_mask) & s->and_mask);
    return true;
}

static bool sim_write(void *ctx, uint32_t addr, const uint8_t *src, uint32_t n)
{
    sim_t *s = ctx;
    if (s->writes_left-- == 0u)
        return false;
    for (uint32_t i = 0; i < n; i++)
        s->mem[sim_map(s, addr + i, false)] = src[i];
    return true;
}

static sim_t sim;
static ru_psram_test_io_t io;

static void sim_reset(void)
{
    if (sim.mem == NULL)
        sim.mem = malloc(RU_PSRAM_SIZE);
    TEST_ASSERT_NOT_NULL(sim.mem);
    memset(sim.mem, 0x5A, RU_PSRAM_SIZE);
    sim.or_mask = 0x00u;
    sim.and_mask = 0xFFu;
    sim.swap_read_only = false;
    sim.swap_a = sim.swap_b = sim.short_a = sim.short_b = sim.stuck0_bit = -1;
    sim.writes_left = sim.reads_left = 0xFFFFFFFFu;
    io.read = sim_read;
    io.write = sim_write;
    io.ctx = &sim;
    io.size = RU_PSRAM_SIZE;
    io.burst = 32u;
}

/* runs the test and returns the description */
static const char *run_desc(bool expect_ok)
{
    static char buf[128];
    ru_psram_test_result_t r;
    TEST_ASSERT_EQUAL(expect_ok, ru_psram_test_run(&io, &r));
    TEST_ASSERT_EQUAL(expect_ok, r.ok);
    ru_psram_test_describe(&r, buf, sizeof buf);
    return buf;
}

static void test_mem_good_chip(void)
{
    sim_reset();
    ru_psram_test_result_t r;
    TEST_ASSERT_TRUE(ru_psram_test_run(&io, &r));
    TEST_ASSERT_FALSE(r.io_error);
    /* 4 passes x 8 blocks x 32 KB + walk: 0 and bits 5..22 = 19 bursts of 32 bytes */
    TEST_ASSERT_EQUAL_UINT32(4u * 8u * 32u * 1024u + 19u * 32u, r.bytes);
    char buf[32];
    ru_psram_test_describe(&r, buf, sizeof buf);
    TEST_ASSERT_EQUAL_STRING("ok", buf);
    TEST_ASSERT_TRUE(ru_psram_test_check(&io, 8u, &r)); /* pass 3's blocks are still in place */
    TEST_ASSERT_EQUAL_UINT32(8u * 32u * 1024u, r.bytes);
    /* other bursts */
    io.burst = 64u;
    TEST_ASSERT_TRUE(ru_psram_test_run(&io, &r));
    io.burst = 1u;
    io.size = 2u * RU_PSRAM_TEST_REGION; /* small chip, bytewise */
    TEST_ASSERT_TRUE(ru_psram_test_run(&io, &r));
}

static void test_mem_stuck_bit_set(void)
{
    sim_reset();
    sim.or_mask = 0x01u;
    TEST_ASSERT_EQUAL_STRING("FAILED at 000000h (pass 0: want 00h, got 01h; data bit 0)", run_desc(false));
}

static void test_mem_stuck_bit_clear(void)
{
    sim_reset();
    sim.and_mask = (uint8_t)~0x08u;
    TEST_ASSERT_EQUAL_STRING("FAILED at 000001h (pass 0: want FFh, got F7h; data bit 3)", run_desc(false));
}

static void test_mem_dead_sio_line(void)
{
    /* SIO0 reads 0: bit 0 of every nibble wrong */
    sim_reset();
    sim.and_mask = (uint8_t)~0x11u;
    TEST_ASSERT_EQUAL_STRING("FAILED at 000001h (pass 0: want FFh, got EEh; SIO0 wrong in both nibbles)", run_desc(false));
    /* SIO3 reads 1 */
    sim_reset();
    sim.or_mask = 0x88u;
    TEST_ASSERT_EQUAL_STRING("FAILED at 000000h (pass 0: want 00h, got 88h; SIO3 wrong in both nibbles)", run_desc(false));
    /* SIO2 reads 0 */
    sim_reset();
    sim.and_mask = (uint8_t)~0x44u;
    TEST_ASSERT_EQUAL_STRING("FAILED at 000001h (pass 0: want FFh, got BBh; SIO2 wrong in both nibbles)", run_desc(false));
}

static void expect_walk_alias(uint32_t addr, uint32_t alias, const char *label)
{
    char want[128];
    ru_psram_test_result_t r;
    TEST_ASSERT_FALSE(ru_psram_test_run(&io, &r));
    TEST_ASSERT_EQUAL_UINT8(RU_PSRAM_TEST_PASS_WALK, r.pass);
    TEST_ASSERT_TRUE_MESSAGE(r.has_alias, label);
    TEST_ASSERT_EQUAL_UINT32(alias, r.alias_addr);
    /* first wrong byte: the first position where the two address patterns differ */
    uint32_t i = 0;
    const uint32_t seed = RU_PSRAM_TEST_SEED ^ RU_PSRAM_TEST_WALK_XOR;
    while (ru_psram_pattern(addr + i, seed) == ru_psram_pattern(alias + i, seed))
        i++;
    snprintf(want, sizeof want, "FAILED at %06lXh (pass 4: want %02Xh, got %02Xh; reads data of %06lXh)",
             (unsigned long)(addr + i), ru_psram_pattern(addr + i, seed), ru_psram_pattern(alias + i, seed),
             (unsigned long)alias);
    char got[128];
    ru_psram_test_describe(&r, got, sizeof got);
    TEST_ASSERT_EQUAL_STRING(want, got);
}

static void test_mem_swapped_address_lines(void)
{
    /* A swap that acts on reads and writes alike is only a permutation of the cells and cannot be seen by any memory
     * test (documented here on purpose). A swap that differs between the read and the write path (here: reads only) is
     * invisible to passes 0-2 (parity patterns) but the walk catches it: the read of 1 << 7 holds the data of 1 << 9. */
    sim_reset();
    sim.swap_a = 7;
    sim.swap_b = 9;
    ru_psram_test_result_t r;
    TEST_ASSERT_TRUE(ru_psram_test_run(&io, &r));
    sim_reset();
    sim.swap_a = 7;
    sim.swap_b = 9;
    sim.swap_read_only = true;
    expect_walk_alias(0x80u, 0x200u, "swap 7/9");
    /* two lines above the blocks' bursts: 20 and 21 */
    sim_reset();
    sim.swap_a = 20;
    sim.swap_read_only = true;
    sim.swap_b = 21;
    expect_walk_alias(0x100000u, 0x200000u, "swap 20/21");
}

static void test_mem_shorted_address_bits(void)
{
    /* 21 and 22 wired together (AND): 1 << 21 and 1 << 22 both land on address 0 */
    sim_reset();
    sim.short_a = 21;
    sim.short_b = 22;
    ru_psram_test_result_t r;
    TEST_ASSERT_FALSE(ru_psram_test_run(&io, &r));
    TEST_ASSERT_EQUAL_UINT8(RU_PSRAM_TEST_PASS_WALK, r.pass);
    TEST_ASSERT_EQUAL_UINT32(0u, r.addr & ~0x1Fu); /* in the burst at 0 */
    TEST_ASSERT_TRUE(r.has_alias);
    TEST_ASSERT_EQUAL_UINT32(0x400000u, r.alias_addr); /* the last write to the shared cell */
}

static void test_mem_stuck_address_line_above_blocks(void)
{
    /* bit 17 never set in any block (32 KB blocks at 1 MB steps): only the walk sees it */
    sim_reset();
    sim.stuck0_bit = 17;
    expect_walk_alias(0u, 0x20000u, "stuck 17");
    sim_reset();
    sim.stuck0_bit = 19;
    expect_walk_alias(0u, 0x80000u, "stuck 19");
}

static void test_mem_check_sees_later_corruption(void)
{
    sim_reset();
    ru_psram_test_result_t r;
    TEST_ASSERT_TRUE(ru_psram_test_run(&io, &r));
    memcpy(sim.mem + 0x200000u, sim.mem + 0x300000u, 64u); /* region 2 now holds region 3's data */
    TEST_ASSERT_FALSE(ru_psram_test_check(&io, 8u, &r));
    char buf[128];
    ru_psram_test_describe(&r, buf, sizeof buf);
    TEST_ASSERT_EQUAL_UINT8(3u, r.pass);
    TEST_ASSERT_TRUE(r.has_alias);
    TEST_ASSERT_EQUAL_UINT32(0x300000u, r.alias_addr);
    TEST_ASSERT_NOT_NULL(strstr(buf, "reads data of 300000h)"));
    TEST_ASSERT_EQUAL_MEMORY("FAILED at 2000", buf, 14); /* first wrong byte inside the 32 byte burst at 200000h */
    /* only the first 2 regions are checked: fine */
    TEST_ASSERT_TRUE(ru_psram_test_check(&io, 2u, &r));
}

static void test_mem_transfer_refused(void)
{
    sim_reset();
    sim.writes_left = 0u;
    TEST_ASSERT_EQUAL_STRING("FAILED at 000000h (transfer refused)", run_desc(false));
    sim_reset();
    sim.writes_left = 4u; /* the 5th write: block address 4 * 32 */
    TEST_ASSERT_EQUAL_STRING("FAILED at 000080h (transfer refused)", run_desc(false));
    sim_reset();
    sim.reads_left = 3u;  /* the 4th read of pass 0: 3 * 32 */
    TEST_ASSERT_EQUAL_STRING("FAILED at 000060h (transfer refused)", run_desc(false));
}

static void test_mem_invalid_arguments(void)
{
    sim_reset();
    ru_psram_test_result_t r;
    io.burst = 3u;
    TEST_ASSERT_FALSE(ru_psram_test_run(&io, &r));
    TEST_ASSERT_TRUE(r.io_error);
    io.burst = 128u;
    TEST_ASSERT_FALSE(ru_psram_test_run(&io, &r));
    io.burst = 32u;
    io.size = RU_PSRAM_TEST_REGION + 1u;
    TEST_ASSERT_FALSE(ru_psram_test_run(&io, &r));
    io.size = RU_PSRAM_SIZE;
    io.read = NULL;
    TEST_ASSERT_FALSE(ru_psram_test_run(&io, &r));
    io.read = sim_read;
    TEST_ASSERT_FALSE(ru_psram_test_check(&io, 0u, &r));
    TEST_ASSERT_TRUE(r.io_error);
    TEST_ASSERT_FALSE(ru_psram_test_check(&io, 9u, &r));
    char buf[64];
    ru_psram_test_describe(&r, buf, sizeof buf);
    TEST_ASSERT_EQUAL_STRING("FAILED at 000000h (transfer refused)", buf);
}

static void test_describe_truncates(void)
{
    ru_psram_test_result_t r;
    memset(&r, 0, sizeof r);
    r.pass = 2u;
    r.addr = 0x301234u;
    r.want = 0x0Fu;
    r.got = 0x1Fu;
    char buf[16];
    ru_psram_test_describe(&r, buf, sizeof buf);
    TEST_ASSERT_EQUAL_STRING("FAILED at 30123", buf);
    char big[96];
    ru_psram_test_describe(&r, big, sizeof big);
    TEST_ASSERT_EQUAL_STRING("FAILED at 301234h (pass 2: want 0Fh, got 1Fh; data bit 4)", big);
    ru_psram_test_describe(&r, buf, 0u); /* n = 0: nothing written, no crash */
}

/* ---- clock plan ---- */

static void check_plan(uint32_t khz, unsigned period, unsigned sample, uint32_t sck_hz, uint32_t burst,
                       uint32_t test_burst, unsigned nor_period, unsigned nor_sample)
{
    ru_clock_plan_t p;
    TEST_ASSERT_TRUE(ru_clock_plan_make(khz, &p));
    TEST_ASSERT_EQUAL_UINT32(khz * 1000u, p.sys_hz);
    TEST_ASSERT_EQUAL_UINT32(khz, p.vco_khz / (p.postdiv1 * p.postdiv2));
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(RU_CLOCK_PLAN_VCO_MIN_KHZ, p.vco_khz);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(RU_CLOCK_PLAN_VCO_MAX_KHZ, p.vco_khz);
    TEST_ASSERT_EQUAL_UINT32(period, p.psram_period);
    TEST_ASSERT_EQUAL_UINT32(period, p.psram_wr_period);
    TEST_ASSERT_EQUAL_UINT32(sample, p.psram_sample);
    TEST_ASSERT_EQUAL_UINT32(sck_hz, p.psram_sck_hz);
    TEST_ASSERT_EQUAL_UINT32(burst, p.psram_burst);
    TEST_ASSERT_EQUAL_UINT32(burst, ru_psram_max_burst_periods(p.sys_hz, p.psram_wr_period, p.psram_period));
    /* the plan's timing builds in both side-set layouts */
    TEST_ASSERT_EQUAL_UINT32(test_burst, p.psram_test_burst);
    TEST_ASSERT_EQUAL_UINT32(ru_psram_cs_high_clocks(p.sys_hz), p.psram_cs_high);
    ru_psram_prog_params_t pp = {p.psram_wr_period, p.psram_period, p.psram_sample, false, 0u};
    ru_psram_prog_t prog;
    TEST_ASSERT_TRUE(ru_psram_prog_build(&pp, &prog));
    pp.cs_in_program = true;
    pp.cs_high = p.psram_cs_high;
    TEST_ASSERT_TRUE(ru_psram_prog_build(&pp, &prog));
    /* the NOR working point builds in the 1-bit layout (200 MHz: N 6 d 5, board measurement; 252 MHz:
     * N 8 d 5, measured U0 Task 5) */
    TEST_ASSERT_EQUAL_UINT32(nor_period, p.nor_period);
    TEST_ASSERT_EQUAL_UINT32(nor_sample, p.nor_sample);
    TEST_ASSERT_FALSE(p.nor_sync_bypass);
    TEST_ASSERT_EQUAL_UINT32(p.sys_hz / nor_period, p.nor_sck_hz);
    ru_psram_prog_params_t np = {p.nor_period, p.nor_period, p.nor_sample, false, 0u};
    TEST_ASSERT_TRUE(ru_psram_prog_build(&np, &prog));
}

static void test_clock_plan_operating_points(void)
{
    check_plan(200000u, 7u, 4u, 28571428u, 64u, 64u, 6u, 5u); /* board measurement: N 7 d 4, sync on */
    check_plan(252000u, 8u, 5u, 31500000u, 64u, 64u, 8u, 5u); /* measured U0 Task 5 */
    {
        ru_clock_plan_t q;
        TEST_ASSERT_TRUE(ru_clock_plan_make(200000u, &q));
        TEST_ASSERT_FALSE(q.psram_sync_bypass);
        TEST_ASSERT_TRUE(ru_clock_plan_make(252000u, &q));
        TEST_ASSERT_FALSE(q.psram_sync_bypass);
    }
    TEST_ASSERT_EQUAL_INT(0, ru_clock_plan_point_index(200000u));
    TEST_ASSERT_EQUAL_INT(1, ru_clock_plan_point_index(252000u));
    TEST_ASSERT_EQUAL_INT(-1, ru_clock_plan_point_index(125000u));
    TEST_ASSERT_EQUAL_INT(-1, ru_clock_plan_point_index(133000u));
    TEST_ASSERT_EQUAL_UINT32(200000u, ru_clock_plan_point_khz(0u));
    TEST_ASSERT_EQUAL_UINT32(252000u, ru_clock_plan_point_khz(1u));
    TEST_ASSERT_EQUAL_UINT32(0u, ru_clock_plan_point_khz(2u));
}

/* the safe level (U2 Task 2): PSRAM measured (252 MHz N 16 d 7, 200 MHz N 14 d 6, sync on), NOR twice the normal
 * period, sample measured (252 MHz N 16 d 11, 200 MHz N 12 d 8); PLL and everything else as normal */
static void check_safe(uint32_t khz, unsigned period, unsigned sample, unsigned nor_period, unsigned nor_sample)
{
    ru_clock_plan_t n, p;
    TEST_ASSERT_TRUE(ru_clock_plan_make(khz, &n));
    TEST_ASSERT_TRUE(ru_clock_plan_make_level(khz, RU_QSPI_SAFE, &p));
    TEST_ASSERT_EQUAL_UINT32(n.sys_hz, p.sys_hz);
    TEST_ASSERT_EQUAL_UINT32(n.vco_khz, p.vco_khz);
    TEST_ASSERT_EQUAL_UINT32(n.postdiv1, p.postdiv1);
    TEST_ASSERT_EQUAL_UINT32(n.postdiv2, p.postdiv2);
    TEST_ASSERT_EQUAL_UINT32(period, p.psram_period);
    TEST_ASSERT_EQUAL_UINT32(period, p.psram_wr_period);
    TEST_ASSERT_EQUAL_UINT32(sample, p.psram_sample);
    TEST_ASSERT_FALSE(p.psram_sync_bypass);
    TEST_ASSERT_EQUAL_UINT32(p.sys_hz / period, p.psram_sck_hz);
    /* about half the normal SCK */
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(n.psram_sck_hz * 6u / 10u, p.psram_sck_hz);
    TEST_ASSERT_EQUAL_UINT32(ru_psram_max_burst_periods(p.sys_hz, period, period), p.psram_burst);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(32u, p.psram_burst); /* the cache line */
    TEST_ASSERT_EQUAL_UINT32(ru_psram_pow2_burst(p.psram_burst), p.psram_test_burst);
    TEST_ASSERT_EQUAL_UINT32(n.psram_cs_high, p.psram_cs_high);
    ru_psram_prog_params_t pp = {period, period, sample, true, p.psram_cs_high};
    ru_psram_prog_t prog;
    TEST_ASSERT_TRUE(ru_psram_prog_build(&pp, &prog)); /* the 2-bit layout of the firmware (N <= 16) */
    TEST_ASSERT_EQUAL_UINT32(nor_period, p.nor_period);
    TEST_ASSERT_EQUAL_UINT32(2u * n.nor_period, p.nor_period);
    TEST_ASSERT_EQUAL_UINT32(nor_sample, p.nor_sample);
    TEST_ASSERT_FALSE(p.nor_sync_bypass);
    TEST_ASSERT_EQUAL_UINT32(p.sys_hz / nor_period, p.nor_sck_hz);
    ru_psram_prog_params_t np = {nor_period, nor_period, nor_sample, false, 0u};
    TEST_ASSERT_TRUE(ru_psram_prog_build(&np, &prog));
    /* the normal level through the level API = ru_clock_plan_make */
    ru_clock_plan_t q;
    TEST_ASSERT_TRUE(ru_clock_plan_make_level(khz, RU_QSPI_NORMAL, &q));
    TEST_ASSERT_EQUAL_MEMORY(&n, &q, sizeof n);
}

static void test_clock_plan_safe_level(void)
{
    check_safe(252000u, 16u, 7u, 16u, 11u);
    check_safe(200000u, 14u, 6u, 12u, 8u);
    ru_clock_plan_t p;
    memset(&p, 0xAB, sizeof p);
    TEST_ASSERT_FALSE(ru_clock_plan_make_level(125000u, RU_QSPI_SAFE, &p));
    TEST_ASSERT_FALSE(ru_clock_plan_make_level(252000u, (ru_qspi_level_t)7, &p));
    TEST_ASSERT_EQUAL_UINT8(0xABu, ((uint8_t *)&p)[0]); /* unchanged */
}

static void test_clock_plan_rejects_other_clocks(void)
{
    ru_clock_plan_t p;
    memset(&p, 0xAB, sizeof p);
    TEST_ASSERT_FALSE(ru_clock_plan_make(125000u, &p));
    TEST_ASSERT_FALSE(ru_clock_plan_make(0u, &p));
    TEST_ASSERT_EQUAL_UINT8(0xABu, ((uint8_t *)&p)[0]); /* unchanged */
}

static void test_clock_plan_pll_search(void)
{
    uint32_t vco;
    unsigned pd1, pd2;
    TEST_ASSERT_TRUE(ru_clock_plan_pll(200000u, &vco, &pd1, &pd2));
    TEST_ASSERT_EQUAL_UINT32(200000u, vco / (pd1 * pd2));
    TEST_ASSERT_TRUE(pd1 >= pd2 && pd2 >= 1u && pd1 <= 7u);
    TEST_ASSERT_TRUE(ru_clock_plan_pll(252000u, &vco, &pd1, &pd2));
    TEST_ASSERT_EQUAL_UINT32(252000u, vco / (pd1 * pd2));
    /* 252 x 6 = 1512: VCO 1 512 000 kHz, postdiv 6/1 (the only VCO in range, first divider pair found) */
    TEST_ASSERT_EQUAL_UINT32(1512000u, vco);
    TEST_ASSERT_EQUAL_UINT32(6u, pd1);
    TEST_ASSERT_EQUAL_UINT32(1u, pd2);
    TEST_ASSERT_FALSE(ru_clock_plan_pll(199999u, &vco, &pd1, &pd2)); /* not reachable from 12 MHz */
    TEST_ASSERT_FALSE(ru_clock_plan_pll(1u, &vco, &pd1, &pd2));
}

static void sim_free(void)
{
    free(sim.mem);
    sim.mem = NULL;
}

void run_psram_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_cmd_read_header);
    RUN_TEST(test_cmd_write_header);
    RUN_TEST(test_cmd_range_limits);
    RUN_TEST(test_cmd_spi_header_and_id);
    RUN_TEST(test_burst_limit_by_sck);
    RUN_TEST(test_burst_limit_by_periods);
    RUN_TEST(test_pow2_burst);
    RUN_TEST(test_pattern_depends_on_address_and_seed);
    RUN_TEST(test_prog_read_waveform_one_bit_layout);
    RUN_TEST(test_prog_read_waveform_two_bit_layout);
    RUN_TEST(test_prog_fixed_part);
    RUN_TEST(test_prog_two_bit_side_set_layout);
    RUN_TEST(test_prog_parameter_limits);
    RUN_TEST(test_prog_fits_instruction_memory);
    RUN_TEST(test_prog_window);
    RUN_TEST(test_cs_high_clocks);
    RUN_TEST(test_prog_cs_high_between_transactions);
    RUN_TEST(test_prog_header_part);
    RUN_TEST(test_mem_good_chip);
    RUN_TEST(test_mem_stuck_bit_set);
    RUN_TEST(test_mem_stuck_bit_clear);
    RUN_TEST(test_mem_dead_sio_line);
    RUN_TEST(test_mem_swapped_address_lines);
    RUN_TEST(test_mem_shorted_address_bits);
    RUN_TEST(test_mem_stuck_address_line_above_blocks);
    RUN_TEST(test_mem_check_sees_later_corruption);
    RUN_TEST(test_mem_transfer_refused);
    RUN_TEST(test_mem_invalid_arguments);
    RUN_TEST(test_describe_truncates);
    RUN_TEST(test_clock_plan_operating_points);
    RUN_TEST(test_clock_plan_safe_level);
    RUN_TEST(test_clock_plan_rejects_other_clocks);
    RUN_TEST(test_clock_plan_pll_search);
    sim_free();
}
