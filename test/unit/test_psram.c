#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rp2atu/psram/clock_plan.h"
#include "rp2atu/psram/psram_cmd.h"
#include "rp2atu/psram/psram_test.h"
#include "rp2atu/psram/spi_prog.h"
#include "test_suites.h"
#include "unity.h"

/* ---- commands, headers, burst limits ---- */

static void test_cmd_read_header(void)
{
    uint8_t h[RU_PSRAM_READ_HDR_LEN];
    TEST_ASSERT_TRUE(ru_psram_read_hdr(h, 0x123456u, 32u));
    const uint8_t want[] = {0x0Bu, 0x12u, 0x34u, 0x56u, 0x00u}; /* fast read: one dummy byte */
    TEST_ASSERT_EQUAL_UINT8_ARRAY(want, h, 5);
}

static void test_cmd_write_header(void)
{
    uint8_t h[RU_PSRAM_WRITE_HDR_LEN];
    TEST_ASSERT_TRUE(ru_psram_write_hdr(h, 0x7FFC00u, 64u));
    const uint8_t want[] = {0x02u, 0x7Fu, 0xFCu, 0x00u};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(want, h, 4);
}

static void test_cmd_range_limits(void)
{
    uint8_t h[RU_PSRAM_READ_HDR_LEN];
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
    TEST_ASSERT_TRUE(ru_psram_spi_hdr(h, RU_PSRAM_CMD_READ_ID, 0u));
    TEST_ASSERT_EQUAL_HEX8(0x9Fu, h[0]);
    TEST_ASSERT_TRUE(ru_psram_id_ok(0x0Du, 0x5Du));
    TEST_ASSERT_FALSE(ru_psram_id_ok(0x0Du, 0x55u));
    TEST_ASSERT_FALSE(ru_psram_id_ok(0x00u, 0x5Du));
    TEST_ASSERT_FALSE(ru_psram_id_ok(0xFFu, 0xFFu));
}

static void test_spi_burst_by_periods(void)
{
    /* 7 us budget in sys clocks minus RU_SPI_XFER_OVERHEAD_CLOCKS (100), 8 * N sys clocks per byte; reads carry 5
     * header bytes (0Bh + address + dummy), writes 4; the smaller payload rounded down to a power of two, <= 64 */
    TEST_ASSERT_EQUAL_UINT32(100u, RU_SPI_XFER_OVERHEAD_CLOCKS);
    TEST_ASSERT_EQUAL_UINT32(32u, ru_psram_spi_burst(252000000u, 5u));  /* (1764 - 100) / 40 = 41 - 5 = 36 */
    TEST_ASSERT_EQUAL_UINT32(32u, ru_psram_spi_burst(200000000u, 4u));  /* (1400 - 100) / 32 = 40 - 5 = 35 */
    TEST_ASSERT_EQUAL_UINT32(8u, ru_psram_spi_burst(200000000u, 8u));   /* 20 - 5 = 15 */
    TEST_ASSERT_EQUAL_UINT32(8u, ru_psram_spi_burst(252000000u, 10u));  /* 20 - 5 = 15 */
    TEST_ASSERT_EQUAL_UINT32(4u, ru_psram_spi_burst(200000000u, 16u));  /* 10 - 5 = 5 */
    TEST_ASSERT_EQUAL_UINT32(16u, ru_psram_spi_burst(125000000u, 4u));  /* 24 - 5 = 19 */
    TEST_ASSERT_EQUAL_UINT32(64u, ru_psram_spi_burst(1000000000u, 4u)); /* capped */
    TEST_ASSERT_EQUAL_UINT32(0u, ru_psram_spi_burst(100000000u, 16u));  /* 4 bytes: not even the header */
    /* boundary: one read byte needs (5 + 1) * 32 + 100 = 292 clocks, 7 us at 41.72 MHz = 292.04, at 41.7 MHz 291.9 */
    TEST_ASSERT_EQUAL_UINT32(1u, ru_psram_spi_burst(41720000u, 4u));
    TEST_ASSERT_EQUAL_UINT32(0u, ru_psram_spi_burst(41700000u, 4u));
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

/* the cache backend splits a line into line / burst transactions; bursts below 8 bytes are not accepted */
static void test_burst_ok_and_line_split(void)
{
    TEST_ASSERT_TRUE(ru_psram_burst_ok(8u));
    TEST_ASSERT_TRUE(ru_psram_burst_ok(16u));
    TEST_ASSERT_TRUE(ru_psram_burst_ok(32u));
    TEST_ASSERT_TRUE(ru_psram_burst_ok(64u));
    TEST_ASSERT_FALSE(ru_psram_burst_ok(0u));
    TEST_ASSERT_FALSE(ru_psram_burst_ok(4u));
    TEST_ASSERT_FALSE(ru_psram_burst_ok(48u));
    TEST_ASSERT_FALSE(ru_psram_burst_ok(128u));
    TEST_ASSERT_EQUAL_UINT32(1u, ru_psram_line_xfers(32u, 32u));
    TEST_ASSERT_EQUAL_UINT32(1u, ru_psram_line_xfers(32u, 64u));
    TEST_ASSERT_EQUAL_UINT32(2u, ru_psram_line_xfers(32u, 16u));
    TEST_ASSERT_EQUAL_UINT32(4u, ru_psram_line_xfers(32u, 8u));
    TEST_ASSERT_EQUAL_UINT32(8u, ru_psram_line_xfers(64u, 8u));
    TEST_ASSERT_EQUAL_UINT32(0u, ru_psram_line_xfers(32u, 4u));
    TEST_ASSERT_EQUAL_UINT32(0u, ru_psram_line_xfers(32u, 48u));
    /* a 1-KB page divides into whole bursts: no burst crosses a page */
    for (uint32_t b = 8u; b <= RU_PSRAM_MAX_XFER; b *= 2u)
        TEST_ASSERT_EQUAL_UINT32(0u, RU_PSRAM_PAGE % b);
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

static void test_cs_high_clocks(void)
{
    TEST_ASSERT_EQUAL_UINT32(4u, ru_psram_cs_high_clocks(200000000u)); /* 3.6 */
    TEST_ASSERT_EQUAL_UINT32(5u, ru_psram_cs_high_clocks(252000000u)); /* 4.54 */
    TEST_ASSERT_EQUAL_UINT32(3u, ru_psram_cs_high_clocks(125000000u)); /* 2.25 */
    TEST_ASSERT_EQUAL_UINT32(1u, ru_psram_cs_high_clocks(55555555u));  /* 17.99 ns per clock >= 18 ns? 0.99999 -> 1 */
    TEST_ASSERT_EQUAL_UINT32(2u, ru_psram_cs_high_clocks(55555556u));  /* just above 1.0 clock */
    TEST_ASSERT_EQUAL_UINT32(18u, ru_psram_cs_high_clocks(1000000000u));
    TEST_ASSERT_EQUAL_UINT32(1u, ru_psram_cs_high_clocks(0u));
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

/* the sample point one slot off: every byte arrives shifted by one bit */
static void test_mem_shifted_by_one_bit(void)
{
    ru_psram_test_result_t r;
    memset(&r, 0, sizeof r);
    r.addr = 0x000040u;
    r.pass = 3u;
    r.want = 0xA6u;
    r.got = 0x53u; /* one bit late, a 0 shifted in */
    char buf[96];
    ru_psram_test_describe(&r, buf, sizeof buf);
    TEST_ASSERT_EQUAL_STRING("FAILED at 000040h (pass 3: want A6h, got 53h; shifted by one bit (sample point))", buf);
    r.got = 0xD3u; /* one bit late, a 1 shifted in */
    ru_psram_test_describe(&r, buf, sizeof buf);
    TEST_ASSERT_NOT_NULL(strstr(buf, "; shifted by one bit"));
    r.got = 0x4Du; /* one bit early */
    ru_psram_test_describe(&r, buf, sizeof buf);
    TEST_ASSERT_NOT_NULL(strstr(buf, "; shifted by one bit"));
    r.got = 0x5Au; /* something else: no hint */
    ru_psram_test_describe(&r, buf, sizeof buf);
    TEST_ASSERT_EQUAL_STRING("FAILED at 000040h (pass 3: want A6h, got 5Ah)", buf);
}

static void test_mem_dead_miso(void)
{
    /* MISO stuck low: every byte reads 00h - the first odd address of pass 0 fails */
    sim_reset();
    sim.and_mask = 0x00u;
    TEST_ASSERT_EQUAL_STRING("FAILED at 000001h (pass 0: want FFh, got 00h)", run_desc(false));
    /* MISO stuck high (no chip, pull-up): every byte reads FFh */
    sim_reset();
    sim.or_mask = 0xFFu;
    TEST_ASSERT_EQUAL_STRING("FAILED at 000000h (pass 0: want 00h, got FFh)", run_desc(false));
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

/* one bus timing per operating point (board measurement): the 1-bit program builds with it, the PSRAM burst carries a
 * 32-byte cache line in one transaction */
static void check_plan(uint32_t khz, unsigned period, unsigned sample, uint32_t sck_hz)
{
    ru_clock_plan_t p;
    TEST_ASSERT_TRUE(ru_clock_plan_make(khz, &p));
    TEST_ASSERT_EQUAL_UINT32(khz * 1000u, p.sys_hz);
    TEST_ASSERT_EQUAL_UINT32(khz, p.vco_khz / (p.postdiv1 * p.postdiv2));
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(RU_CLOCK_PLAN_VCO_MIN_KHZ, p.vco_khz);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(RU_CLOCK_PLAN_VCO_MAX_KHZ, p.vco_khz);
    TEST_ASSERT_EQUAL_UINT32(period, p.bus_period);
    TEST_ASSERT_EQUAL_UINT32(sample, p.bus_sample);
    TEST_ASSERT_FALSE(p.bus_sync_bypass); /* synchronisers on */
    TEST_ASSERT_EQUAL_UINT32(sck_hz, p.bus_sck_hz);
    TEST_ASSERT_EQUAL_UINT32(32u, p.psram_burst);
    TEST_ASSERT_EQUAL_UINT32(ru_psram_spi_burst(p.sys_hz, p.bus_period), p.psram_burst);
    TEST_ASSERT_EQUAL_UINT32(1u, ru_psram_line_xfers(32u, p.psram_burst));
    TEST_ASSERT_EQUAL_UINT32(ru_psram_cs_high_clocks(p.sys_hz), p.psram_cs_high);
    ru_spi_prog_params_t pp = {p.bus_period, p.bus_sample};
    ru_spi_prog_t prog;
    TEST_ASSERT_TRUE(ru_spi_prog_build(&pp, &prog));
}

static void test_clock_plan_operating_points(void)
{
    check_plan(200000u, 4u, 5u, 50000000u); /* N 4 d 5 */
    check_plan(252000u, 5u, 5u, 50400000u); /* N 5 d 5 */
    TEST_ASSERT_EQUAL_INT(0, ru_clock_plan_point_index(200000u));
    TEST_ASSERT_EQUAL_INT(1, ru_clock_plan_point_index(252000u));
    TEST_ASSERT_EQUAL_INT(-1, ru_clock_plan_point_index(125000u));
    TEST_ASSERT_EQUAL_INT(-1, ru_clock_plan_point_index(133000u));
    TEST_ASSERT_EQUAL_UINT32(200000u, ru_clock_plan_point_khz(0u));
    TEST_ASSERT_EQUAL_UINT32(252000u, ru_clock_plan_point_khz(1u));
    TEST_ASSERT_EQUAL_UINT32(0u, ru_clock_plan_point_khz(2u));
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
    RUN_TEST(test_spi_burst_by_periods);
    RUN_TEST(test_pow2_burst);
    RUN_TEST(test_burst_ok_and_line_split);
    RUN_TEST(test_pattern_depends_on_address_and_seed);
    RUN_TEST(test_cs_high_clocks);
    RUN_TEST(test_mem_good_chip);
    RUN_TEST(test_mem_stuck_bit_set);
    RUN_TEST(test_mem_stuck_bit_clear);
    RUN_TEST(test_mem_dead_miso);
    RUN_TEST(test_mem_shifted_by_one_bit);
    RUN_TEST(test_mem_swapped_address_lines);
    RUN_TEST(test_mem_shorted_address_bits);
    RUN_TEST(test_mem_stuck_address_line_above_blocks);
    RUN_TEST(test_mem_check_sees_later_corruption);
    RUN_TEST(test_mem_transfer_refused);
    RUN_TEST(test_mem_invalid_arguments);
    RUN_TEST(test_describe_truncates);
    RUN_TEST(test_clock_plan_operating_points);
    RUN_TEST(test_clock_plan_rejects_other_clocks);
    RUN_TEST(test_clock_plan_pll_search);
    sim_free();
}
