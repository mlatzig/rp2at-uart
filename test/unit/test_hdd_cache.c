/* U3 Task 3b: the C: sector cache (rp2atu/hdd_cache.h) over the NOR store (hdd_nor.h) on the simulated NOR (sim_nor.h):
 * hits/misses, partial lines assembled at the sync, the victim path (RETRY, exactly one line written back per urgent
 * set), the pinned line in work, the policy 1 s / 5 s / 128 lines, a guest write into the line in work, reads waiting
 * for an erase, flush, errors that do not stop a pass, refused writes never cached, the DIRECT-before-COPY order,
 * the blockdev_t, and at most one NOR operation per tick. */
#include <stdlib.h>
#include <string.h>

#include "rp2atu/crc32.h"
#include "rp2atu/hdd_cache.h"
#include "rp2atu/hdd_nor.h"
#include "rp2atu/sim_nor.h"
#include "test_suites.h"
#include "unity.h"

#define CHIP (4u << 20)
#define CODE 0x16u
#define SEC 512u

static uint8_t *mem, *store_mem;
static sim_nor_t s;
static hdd_nor_t hn;
static hdd_cache_t hc;
static uint64_t now;          /* the main loop's time for hdd_cache_tick */
static uint32_t fake_us;      /* the clock of hdd_cache_set_clock: advanced by busy polls */

/* NOR wrapper: a busy poll costs 1000 us of the fake clock */
static ru_nor_t wrap, *in;
static int w_read(ru_nor_t *n, uint32_t a, void *b, uint32_t l) { (void)n; return ru_nor_read(in, a, b, l); }
static int w_prog(ru_nor_t *n, uint32_t a, const void *b, uint32_t l) { (void)n; return ru_nor_prog(in, a, b, l); }
static int w_erase(ru_nor_t *n, uint32_t a) { (void)n; return ru_nor_erase(in, a); }
static int w_sync(ru_nor_t *n) { (void)n; return ru_nor_sync(in); }
static int w_erase_start(ru_nor_t *n, uint32_t a, uint32_t sz) { (void)n; return ru_nor_erase_start(in, a, sz); }
static int w_busy(ru_nor_t *n)
{
    (void)n;
    fake_us += 1000u;
    return ru_nor_busy(in);
}
static uint32_t fake_clock(void *ctx)
{
    (void)ctx;
    return fake_us;
}

static void pattern(uint8_t *b, uint32_t n, uint32_t seed)
{
    uint32_t x = seed * 0x9E3779B1u + 0x1234567u;
    for (uint32_t i = 0; i < n; i += 4) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        memcpy(b + i, &x, 4);
    }
}

static uint8_t *home_mem(uint32_t h)
{
    return mem + HDD_NOR_DATA_BASE + h * HDD_NOR_SECTOR;
}

/* a 4 MB chip (blank FFh), the store opened (BLANK) or formatted (READY), the cache with `lines` lines */
static void setup(uint32_t lines, bool formatted)
{
    if (!mem) {
        mem = malloc(CHIP);
        store_mem = malloc(HDD_CACHE_LINES_MAX * HDD_CACHE_LINE);
    }
    TEST_ASSERT_NOT_NULL(mem);
    TEST_ASSERT_NOT_NULL(store_mem);
    TEST_ASSERT_TRUE(sim_nor_init(&s, mem, CHIP, true));
    static uint8_t weak_map[SIM_NOR_WEAK_MAP_BYTES(CHIP)];
    sim_nor_set_weak_map(&s, weak_map);
    in = sim_nor_port(&s);
    wrap = (ru_nor_t){CHIP, w_read, w_prog, w_erase, w_sync, w_erase_start, w_busy};
    fake_us = 0;
    now = 0;
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, &wrap, CODE));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_BLANK, hn.state);
    if (formatted) {
        static uint8_t ff[HDD_NOR_SECTOR];
        memset(ff, 0xFF, sizeof ff);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 0u, ff)); /* formats; home 0 stays erased */
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, &wrap, CODE));
        TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    }
    hdd_cache_store_t st;
    hdd_cache_store_ram(&st, store_mem, lines);
    TEST_ASSERT_TRUE(hdd_cache_init(&hc, &hn, &st));
    hdd_cache_set_clock(&hc, fake_clock, NULL);
}

/* the one-operation-per-tick rule: one tick = at most one NOR operation (one kind: <= 16 reads of a 4 KB sector, <= 4 page programs, one
 * erase start or one poll), never a blocking erase, never an access while busy */
static void tick_checked(void)
{
    sim_nor_stats_t a = s.stats;
    hdd_cache_tick(&hc, now);
    sim_nor_stats_t b = s.stats;
    unsigned kinds = (b.erase_starts - a.erase_starts) + (b.polls - a.polls) + (b.progs != a.progs) +
                     (b.reads != a.reads);
    TEST_ASSERT_TRUE_MESSAGE(kinds <= 1u, "more than one NOR operation in a tick");
    TEST_ASSERT_TRUE(b.progs - a.progs <= HDD_NOR_STEP_PAGES);
    TEST_ASSERT_TRUE(b.reads - a.reads <= 16u);
    TEST_ASSERT_EQUAL_UINT32(a.erases, b.erases);
    TEST_ASSERT_EQUAL_UINT32(0u, b.busy_violations);
}

/* ticks every 10 ms of main-loop time until the cache is synchronised (bounded) */
static unsigned tick_until_synced(void)
{
    unsigned n = 0;
    while (hdd_cache_unsynced(&hc) || hc.syncing) {
        now += 10000u;
        tick_checked();
        TEST_ASSERT_TRUE(++n < 200000u);
    }
    return n;
}

static void clean_checks(void)
{
    TEST_ASSERT_EQUAL_UINT32(0u, s.stats.dirty_progs);
    TEST_ASSERT_EQUAL_UINT32(0u, s.stats.violations);
    TEST_ASSERT_EQUAL_UINT32(0u, s.stats.busy_violations);
    TEST_ASSERT_EQUAL_UINT32(0u, s.stats.weak_progs);
}

/* the main loop's time moves to t (one tick) */
static void at(uint64_t t)
{
    now = t;
    tick_checked();
}

static void wr(uint32_t lba, uint32_t n, const uint8_t *b)
{
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, hdd_cache_write(&hc, lba, n, b));
}

/* a write call repeated after a tick while it gets HDD_CACHE_RETRY (as the BIOS loop does) */
static void wr_retry(uint32_t lba, uint32_t n, const uint8_t *b)
{
    int rc;
    unsigned t = 0;
    while ((rc = hdd_cache_write(&hc, lba, n, b)) == HDD_CACHE_RETRY) {
        now += 1000u;
        tick_checked();
        TEST_ASSERT_TRUE(++t < 200000u);
    }
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, rc);
}

static void rd(uint32_t lba, uint32_t n, uint8_t *b)
{
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, hdd_cache_read(&hc, lba, n, b));
}

/* ---- tests ---- */

static void test_init_rules(void)
{
    setup(16u, true);
    hdd_cache_store_t st;
    hdd_cache_t x;
    hdd_cache_store_ram(&st, store_mem, 12u);
    TEST_ASSERT_FALSE(hdd_cache_init(&x, &hn, &st));
    hdd_cache_store_ram(&st, store_mem, 512u);
    TEST_ASSERT_FALSE(hdd_cache_init(&x, &hn, &st));
    hdd_cache_store_ram(&st, store_mem, 2u);
    TEST_ASSERT_FALSE(hdd_cache_init(&x, &hn, &st));
    hdd_cache_store_ram(&st, store_mem, 4u);
    TEST_ASSERT_TRUE(hdd_cache_init(&x, &hn, &st));
    TEST_ASSERT_FALSE(hdd_cache_unsynced(&hc));
}

static void test_hit_miss(void)
{
    setup(16u, true);
    static uint8_t d[4 * SEC], b[4 * SEC], home[HDD_NOR_SECTOR];
    pattern(home, sizeof home, 7u);
    memcpy(home_mem(9u), home, sizeof home); /* home 9 holds data on the NOR */
    uint32_t reads = s.stats.reads;
    pattern(d, SEC, 1u);
    wr(5u * 8u + 3u, 1u, d); /* write miss: no NOR access */
    TEST_ASSERT_EQUAL_UINT32(reads, s.stats.reads);
    TEST_ASSERT_EQUAL_UINT32(1u, hc.st.misses);
    rd(5u * 8u + 3u, 1u, b); /* read hit */
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, SEC);
    TEST_ASSERT_EQUAL_UINT32(1u, hc.st.hits);
    TEST_ASSERT_EQUAL_UINT32(reads, s.stats.reads);
    rd(9u * 8u + 2u, 2u, b); /* read miss: the whole home comes in once */
    TEST_ASSERT_EQUAL_UINT8_ARRAY(home + 2u * SEC, b, 2u * SEC);
    TEST_ASSERT_EQUAL_UINT32(8u, hc.st.nor_sector_reads);
    TEST_ASSERT_EQUAL_UINT32(2u, hc.st.misses);
    rd(9u * 8u + 4u, 4u, b); /* neighbours: hits, no NOR */
    TEST_ASSERT_EQUAL_UINT8_ARRAY(home + 4u * SEC, b, 4u * SEC);
    TEST_ASSERT_EQUAL_UINT32(8u, hc.st.nor_sector_reads);
    TEST_ASSERT_EQUAL_UINT32(6u, hc.st.hits); /* 1 + 1 (second sector of the miss line) + 4 */
    rd(5u * 8u + 2u, 2u, b); /* the written line: sector 2 missing -> filled from the NOR (FFh), 3 hit */
    TEST_ASSERT_EQUAL_HEX8(0xFFu, b[0]);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b + SEC, SEC);
    TEST_ASSERT_TRUE(hdd_cache_unsynced(&hc));
    TEST_ASSERT_EQUAL_UINT32(1u, hc.n_dirty);
    clean_checks();
}

/* sectors of a partly written line are completed from the NOR when the line is assembled */
static void test_partial_line_assembled_at_sync(void)
{
    setup(16u, true);
    static uint8_t home[HDD_NOR_SECTOR], x[SEC], y[SEC], b[HDD_NOR_SECTOR];
    pattern(home, sizeof home, 3u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 20u, home));
    pattern(x, SEC, 11u);
    pattern(y, SEC, 12u);
    wr(20u * 8u + 2u, 1u, x);
    wr(20u * 8u + 5u, 1u, y);
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_flush(&hc));
    memcpy(home + 2u * SEC, x, SEC);
    memcpy(home + 5u * SEC, y, SEC);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(home, home_mem(20u), HDD_NOR_SECTOR);
    TEST_ASSERT_FALSE(hdd_cache_unsynced(&hc));
    TEST_ASSERT_EQUAL_UINT32(1u, hc.st.lines_written);
    TEST_ASSERT_EQUAL_UINT32(2u, hc.st.sectors_written);
    hdd_cache_stats_t st;
    hdd_cache_stats(&hc, &st);
    TEST_ASSERT_EQUAL_UINT32(1u, st.copy);
    TEST_ASSERT_EQUAL_UINT32(0u, st.dirty);
    rd(20u * 8u, 8u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(home, b, HDD_NOR_SECTOR);
    clean_checks();
}

/* a write into a set full of dirty lines: RETRY without any NOR access; the ticks write back exactly the LRU line of
 * that set; the repeated call succeeds */
static void test_victim_writes_back_exactly_one_line(void)
{
    setup(16u, true); /* 4 sets: homes 0, 4, 8, 12 share set 0 */
    static uint8_t d[5][SEC], b[SEC];
    for (uint32_t i = 0; i < 5u; i++)
        pattern(d[i], SEC, 100u + i);
    for (uint32_t i = 0; i < 4u; i++) {
        wr((4u + 4u * i) * 8u, 1u, d[i]); /* homes 4, 8, 12, 16: home 4 is the LRU */
        now += 1000u;
    }
    wr(5u * 8u, 1u, d[0]); /* another set: unaffected */
    uint32_t ops = s.stats.ops, reads = s.stats.reads;
    TEST_ASSERT_EQUAL_INT(HDD_CACHE_RETRY, hdd_cache_write(&hc, 20u * 8u, 1u, d[4]));
    TEST_ASSERT_EQUAL_UINT32(ops, s.stats.ops);
    TEST_ASSERT_EQUAL_UINT32(reads, s.stats.reads);
    TEST_ASSERT_EQUAL_UINT32(1u, hc.st.retries);
    TEST_ASSERT_EQUAL_UINT32(5u, hc.n_dirty);
    unsigned ticks = 0;
    int rc;
    while ((rc = hdd_cache_write(&hc, 20u * 8u, 1u, d[4])) == HDD_CACHE_RETRY) {
        now += 1000u; /* busy guest: no idle second, no 5 s */
        tick_checked();
        TEST_ASSERT_TRUE(++ticks < 5000u);
    }
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, rc);
    TEST_ASSERT_TRUE(ticks > 2u); /* the call was repeated while the victim ran (its urgent bit set again) */
    for (int i = 0; i < 300; i++) { /* the stale urgent bit gives no second write-back */
        now += 1000u;
        tick_checked();
    }
    TEST_ASSERT_EQUAL_UINT32(1u, hc.st.victims);
    TEST_ASSERT_EQUAL_UINT32(1u, hc.st.lines_written);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d[0], home_mem(4u), SEC); /* the LRU line (home 4) is on the NOR */
    TEST_ASSERT_EQUAL_HEX8(0xFFu, home_mem(8u)[0]);       /* the others are not */
    TEST_ASSERT_EQUAL_HEX8(0xFFu, home_mem(5u)[0]);
    TEST_ASSERT_EQUAL_UINT32(5u, hc.n_dirty);              /* 8, 12, 16, 5 and the new 20 */
    rd(4u * 8u, 1u, b);                                    /* home 4 now comes from the NOR (its line was reused) */
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d[0], b, SEC);
    rd(20u * 8u, 1u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d[4], b, SEC);
    /* a read miss into the full set is served from the NOR without caching */
    uint32_t unc = hc.st.uncached_reads;
    rd(24u * 8u, 1u, b);
    TEST_ASSERT_EQUAL_UINT32(unc + 1u, hc.st.uncached_reads);
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_flush(&hc));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d[4], home_mem(20u), SEC);
    clean_checks();
}

/* the line in work is pinned (never a victim), and a guest write into it keeps it dirty */
static void test_line_in_work_pinned_and_rewritten(void)
{
    setup(16u, true);
    static uint8_t d[5][SEC], z[SEC], b[SEC];
    for (uint32_t i = 0; i < 5u; i++)
        pattern(d[i], SEC, 200u + i);
    pattern(z, SEC, 299u);
    for (uint32_t i = 0; i < 4u; i++)
        wr((4u + 4u * i) * 8u, 1u, d[i]);
    hdd_cache_sync_request(&hc);
    while (hc.work < 0) {
        now += 1000u;
        tick_checked();
    }
    int w = hc.work;
    uint16_t home = hc.tag[w];
    TEST_ASSERT_EQUAL_UINT8(0u, hc.dirty[w]); /* its dirty bits went to the job */
    /* the set: 3 dirty + the pinned line -> a new home needs a way: refused, the pinned line untouched */
    TEST_ASSERT_EQUAL_INT(HDD_CACHE_RETRY, hdd_cache_write(&hc, 20u * 8u, 1u, d[4]));
    TEST_ASSERT_EQUAL_UINT16(home, hc.tag[w]);
    /* a guest write into the line in work */
    wr((uint32_t)home * 8u, 1u, z);
    TEST_ASSERT_EQUAL_HEX8(0x01u, hc.dirty[w]);
    while (hc.work >= 0) {
        now += 1000u;
        tick_checked();
    }
    TEST_ASSERT_EQUAL_HEX8(0x01u, hc.dirty[w]); /* stays dirty for the next pass */
    TEST_ASSERT_FALSE(memcmp(z, home_mem(home), SEC) == 0);
    rd((uint32_t)home * 8u, 1u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(z, b, SEC);
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_flush(&hc));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(z, home_mem(home), SEC);
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, hdd_cache_write(&hc, 20u * 8u, 1u, d[4]));
    clean_checks();
}

static bool pass_running(void)
{
    return hc.syncing || hdd_nor_busy(&hn);
}

/* policy: 1 s idle, 5 s after the first unsynced write, HDD_CACHE_DIRTY_CAP / 2 dirty lines, sync request */
static void test_policy(void)
{
    static uint8_t d[SEC], r[SEC];
    pattern(d, SEC, 5u);
    /* idle second */
    setup(256u, true);
    at(1000000u);
    wr(8u, 1u, d);
    for (now = 1010000u; now < 1990000u; now += 10000u) {
        tick_checked();
        TEST_ASSERT_FALSE(pass_running());
    }
    now = 2000000u;
    tick_checked();
    TEST_ASSERT_TRUE(pass_running());
    tick_until_synced();
    /* 5 s with continuous access */
    setup(256u, true);
    at(1000000u);
    wr(8u, 1u, d);
    uint64_t t;
    for (t = 1000000u; t < 5990000u; t += 10000u) {
        now = t;
        if (t % 100000u == 0u)
            rd(100u, 1u, r); /* keeps the disk busy */
        tick_checked();
        TEST_ASSERT_FALSE(pass_running());
    }
    now = 6000000u;
    rd(100u, 1u, r);
    tick_checked();
    TEST_ASSERT_TRUE(pass_running());
    /* cap / 2 dirty lines: at once */
    setup(256u, true);
    at(1000000u);
    for (uint32_t h = 0; h < HDD_CACHE_DIRTY_CAP / 2u - 1u; h++)
        wr(h * 8u, 1u, d);
    tick_checked();
    TEST_ASSERT_FALSE(pass_running());
    wr((HDD_CACHE_DIRTY_CAP / 2u - 1u) * 8u, 1u, d);
    tick_checked();
    TEST_ASSERT_TRUE(pass_running());
    /* sync request: at once */
    setup(256u, true);
    at(1000000u);
    wr(8u, 1u, d);
    tick_checked();
    TEST_ASSERT_FALSE(pass_running());
    hdd_cache_sync_request(&hc);
    tick_checked();
    TEST_ASSERT_TRUE(pass_running());
    unsigned n = tick_until_synced();
    TEST_ASSERT_TRUE(n > 3u);
    TEST_ASSERT_EQUAL_UINT32(1u, hc.st.passes);
    TEST_ASSERT_EQUAL_UINT32(1u, hc.st.lines_written);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, home_mem(1u), SEC);
    clean_checks();
}

/* a guest read miss while an erase is in flight waits for it (polls) and gets the right data */
static void test_read_waits_for_erase(void)
{
    setup(16u, true);
    static uint8_t home[HDD_NOR_SECTOR], x[SEC], b[SEC];
    pattern(home, sizeof home, 21u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 30u, home)); /* not erased: the job is a COPY */
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 31u, home));
    s.erase_polls = 20u;
    pattern(x, SEC, 22u);
    wr(30u * 8u, 1u, x);
    hdd_cache_sync_request(&hc);
    while (!(hdd_nor_busy(&hn) && hdd_nor_erasing(&hn) && hn.phase == HDD_NOR_PH_HOME_ERASE)) {
        now += 1000u;
        tick_checked();
        TEST_ASSERT_TRUE(now < 10000000u);
    }
    uint32_t polls = s.stats.polls;
    rd(31u * 8u + 1u, 1u, b); /* a miss of another home */
    TEST_ASSERT_EQUAL_UINT8_ARRAY(home + SEC, b, SEC);
    TEST_ASSERT_TRUE(s.stats.polls > polls);
    TEST_ASSERT_FALSE(hdd_nor_erasing(&hn));
    TEST_ASSERT_TRUE(hc.st.wait_max_us >= 1000u);
    rd(30u * 8u + 1u, 1u, b); /* the home of the job: its new content (old sector 1) */
    TEST_ASSERT_EQUAL_UINT8_ARRAY(home + SEC, b, SEC);
    tick_until_synced();
    TEST_ASSERT_EQUAL_UINT8_ARRAY(x, home_mem(30u), SEC);
    TEST_ASSERT_TRUE(hc.st.step_max_us < 2000u); /* a tick never waits: at most one poll */
    clean_checks();
}

static void test_flush_empties_everything(void)
{
    setup(64u, true);
    static uint8_t d[8 * SEC], b[8 * SEC];
    for (uint32_t h = 1; h < 60u; h++) {
        pattern(d, sizeof d, h);
        wr_retry(h * 8u + (h % 3u), 8u - (h % 3u), d); /* the cap (32) makes the ticks write lines back */
    }
    TEST_ASSERT_TRUE(hc.n_dirty >= 16u);
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_flush(&hc));
    TEST_ASSERT_FALSE(hdd_cache_unsynced(&hc));
    TEST_ASSERT_EQUAL_UINT32(0u, hc.n_dirty);
    for (uint32_t h = 1; h < 60u; h++) {
        pattern(d, sizeof d, h);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(d, home_mem(h) + (h % 3u) * SEC, (8u - (h % 3u)) * SEC);
        rd(h * 8u + (h % 3u), 8u - (h % 3u), b);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, (8u - (h % 3u)) * SEC);
    }
    clean_checks();
}

/* a failing job does not stop the pass: the other lines are written, the failed one stays dirty and goes in a later
 * pass */
static void test_errors_do_not_block_pass(void)
{
    setup(16u, true);
    static uint8_t d[3][SEC];
    for (uint32_t i = 0; i < 3u; i++) {
        pattern(d[i], SEC, 300u + i);
        wr((40u + i) * 8u, 1u, d[i]);
    }
    sim_nor_set_fail(&s, 1u); /* the first program/erase of the pass fails */
    hdd_cache_sync_request(&hc);
    unsigned n = 0;
    while (hc.syncing || hdd_nor_busy(&hn) || n == 0u) {
        now += 1000u;
        hdd_cache_tick(&hc, now); /* the recovery after the error may read more than one sector */
        TEST_ASSERT_TRUE(++n < 100000u);
    }
    TEST_ASSERT_EQUAL_UINT32(1u, hc.st.job_errors);
    TEST_ASSERT_EQUAL_UINT32(2u, hc.st.lines_written);
    TEST_ASSERT_EQUAL_UINT32(1u, hc.n_dirty);
    TEST_ASSERT_TRUE(hdd_cache_unsynced(&hc));
    /* the next pass waits for another idle second, then writes it */
    now += 2000000u;
    tick_until_synced();
    for (uint32_t i = 0; i < 3u; i++)
        TEST_ASSERT_EQUAL_UINT8_ARRAY(d[i], home_mem(40u + i), SEC);
    TEST_ASSERT_EQUAL_UINT32(3u, hc.st.lines_written);
    clean_checks();
}

/* a failing victim write-back turns the next refused write into a write fault (no endless RETRY) */
static void test_victim_failure_reports_write_fault(void)
{
    setup(16u, true);
    static uint8_t d[SEC];
    pattern(d, SEC, 400u);
    for (uint32_t i = 0; i < 4u; i++)
        wr((4u + 4u * i) * 8u, 1u, d);
    TEST_ASSERT_EQUAL_INT(HDD_CACHE_RETRY, hdd_cache_write(&hc, 20u * 8u, 1u, d));
    sim_nor_set_fail(&s, 1u);
    int rc = HDD_CACHE_RETRY;
    for (unsigned n = 0; n < 1000u && rc == HDD_CACHE_RETRY; n++) {
        now += 1000u;
        hdd_cache_tick(&hc, now);
        rc = hdd_cache_write(&hc, 20u * 8u, 1u, d);
    }
    TEST_ASSERT_EQUAL_INT(HDD_CACHE_ERR_WRITE, rc);
    /* the disk works again: the retry goes through */
    for (unsigned n = 0; n < 5000u && rc != BLOCKDEV_OK; n++) {
        now += 1000u;
        hdd_cache_tick(&hc, now);
        rc = hdd_cache_write(&hc, 20u * 8u, 1u, d);
    }
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, rc);
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_flush(&hc));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, home_mem(20u), SEC);
}

/* writes the store refuses (EA_PENDING, incomplete upload) are never cached */
static void test_refused_writes_not_cached(void)
{
    static uint8_t d[SEC], b[SEC], z[SEC];
    pattern(d, SEC, 500u);
    setup(16u, true);
    /* an erase-all cut after its marker: EA_PENDING */
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_erase_all_begin(&hn));
    while (hn.state != HDD_NOR_EA_PENDING)
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_step(&hn));
    while (hdd_nor_erasing(&hn))
        hdd_nor_step(&hn);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, &wrap, CODE));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_EA_PENDING, hn.state);
    hdd_cache_store_t st;
    hdd_cache_store_ram(&st, store_mem, 16u);
    TEST_ASSERT_TRUE(hdd_cache_init(&hc, &hn, &st));
    uint32_t ops = s.stats.ops;
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_WRITE_PROTECTED, hdd_cache_write(&hc, 80u, 1u, d));
    TEST_ASSERT_EQUAL_UINT32(0u, hc.n_dirty);
    for (uint32_t l = 0; l < 16u; l++)
        TEST_ASSERT_EQUAL_UINT8(0u, hc.dirty[l]);
    TEST_ASSERT_FALSE(hdd_cache_unsynced(&hc));
    rd(80u, 1u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(z, b, SEC);
    for (int i = 0; i < 100; i++) {
        now += 1000000u;
        tick_checked();
    }
    TEST_ASSERT_EQUAL_UINT32(ops, s.stats.ops);
    TEST_ASSERT_EQUAL_UINT32(1u, hc.st.refused);
    blockdev_t bd;
    hdd_cache_blockdev(&hc, &bd);
    uint16_t cyl;
    uint8_t heads, spt;
    bool wp = false;
    TEST_ASSERT_TRUE(bd.geometry(bd.ctx, &cyl, &heads, &spt, &wp));
    TEST_ASSERT_TRUE(wp);
    /* incomplete upload */
    setup(16u, true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_upload_begin(&hn));
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_WRITE_PROTECTED, hdd_cache_write(&hc, 80u, 1u, d));
    TEST_ASSERT_EQUAL_UINT32(0u, hc.n_dirty);
}

/* a BLANK store: reads 00h, writes are cached, the first pass formats in steps, then writes */
static void test_blank_store_formats_in_steps(void)
{
    setup(16u, false);
    static uint8_t d[SEC], b[SEC], z[SEC];
    rd(40u * 8u, 1u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(z, b, SEC);
    pattern(d, SEC, 600u);
    wr(40u * 8u + 1u, 1u, d);
    TEST_ASSERT_EQUAL_UINT32(0u, s.stats.ops);
    now = 5000000u;
    unsigned n = tick_until_synced();
    TEST_ASSERT_TRUE(n > 33u); /* 33 erases, each its own step (plus polls) */
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    TEST_ASSERT_EQUAL_UINT32(1u, hn.st.formats);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(z, home_mem(40u), SEC); /* the 00h read before the format */
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, home_mem(40u) + SEC, SEC);
    clean_checks();
}

/* DIRECT-before-COPY order: in a pass the lines whose home is erased (DIRECT) go before the rest */
static void test_direct_before_copy(void)
{
    setup(16u, true);
    static uint8_t home[HDD_NOR_SECTOR], d[SEC];
    pattern(home, sizeof home, 700u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 32u, home)); /* set 0, not erased */
    hdd_cache_store_t st;
    hdd_cache_store_ram(&st, store_mem, 16u);
    TEST_ASSERT_TRUE(hdd_cache_init(&hc, &hn, &st));
    pattern(d, SEC, 701u);
    wr(32u * 8u, 1u, d); /* line 0 (set 0): COPY */
    wr(33u * 8u, 1u, d); /* line 4 (set 1): DIRECT */
    hdd_cache_sync_request(&hc);
    uint32_t direct0 = hn.st.direct, copy0 = hn.st.copy;
    while (hn.st.direct == direct0 && hn.st.copy == copy0) {
        now += 1000u;
        tick_checked();
    }
    TEST_ASSERT_EQUAL_UINT32(direct0 + 1u, hn.st.direct);
    TEST_ASSERT_EQUAL_UINT32(copy0, hn.st.copy);
    tick_until_synced();
    TEST_ASSERT_EQUAL_UINT32(copy0 + 1u, hn.st.copy);
    TEST_ASSERT_EQUAL_UINT32(1u, hc.st.classify_reads);
    clean_checks();
}

/* idle pre-erases only after the idle second and without dirty lines */
/* pre-erases run whenever no pass runs - also right after disk access and while a dirty line waits - and the
 * next COPY then needs only its home erase; background erases are not "unsaved" */
static void test_pre_erase_while_no_pass(void)
{
    setup(16u, true);
    static uint8_t home[HDD_NOR_SECTOR], d[SEC];
    pattern(home, sizeof home, 800u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 50u, home));
    pattern(d, SEC, 801u);
    at(1000000u);
    wr(50u * 8u, 1u, d); /* a COPY: uses a slot; the open re-erases nothing until a write wish */
    hdd_cache_sync_request(&hc);
    tick_until_synced();
    TEST_ASSERT_TRUE(hdd_nor_idle_work(&hn));
    TEST_ASSERT_FALSE(hdd_cache_unsynced(&hc)); /* background erases are not "unsaved" */
    pattern(d, SEC, 802u);
    wr(50u * 8u + 1u, 1u, d); /* disk access now, and a dirty line that waits for the idle second */
    uint32_t erases = s.stats.erase_starts;
    for (unsigned i = 0; i < 500u && hdd_nor_idle_work(&hn); i++) {
        now += 1000u; /* 0.5 s at most: no pass yet */
        tick_checked();
        TEST_ASSERT_FALSE(pass_running());
    }
    TEST_ASSERT_FALSE(hdd_nor_idle_work(&hn));
    TEST_ASSERT_TRUE(s.stats.erase_starts > erases);
    TEST_ASSERT_EQUAL_UINT32(1u, hc.n_dirty);
    erases = s.stats.erase_starts;
    hdd_cache_sync_request(&hc);
    tick_until_synced();
    TEST_ASSERT_EQUAL_UINT32(erases + 1u, s.stats.erase_starts); /* the COPY: only its home erase */
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, home_mem(50u) + SEC, SEC);
    clean_checks();
}

/* the dirty cap: a call that would make a line newly dirty at the cap gets RETRY (and forces a pass), writes into
 * dirty lines go through, an admitted call may go past the cap */
static void test_dirty_cap(void)
{
    setup(256u, true);
    static uint8_t d[3 * 8 * SEC];
    pattern(d, sizeof d, 970u);
    at(1000000u);
    for (uint32_t h = 0; h < HDD_CACHE_DIRTY_CAP; h++)
        wr(h * 8u, 1u, d);
    TEST_ASSERT_EQUAL_UINT32(HDD_CACHE_DIRTY_CAP, hc.n_dirty);
    uint32_t ops = s.stats.ops;
    TEST_ASSERT_EQUAL_INT(HDD_CACHE_RETRY, hdd_cache_write(&hc, 100u * 8u, 1u, d));
    TEST_ASSERT_EQUAL_UINT32(1u, hc.st.cap_waits);
    TEST_ASSERT_EQUAL_UINT32(ops, s.stats.ops);
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, hdd_cache_write(&hc, 5u * 8u + 3u, 1u, d)); /* a dirty line: no new one */
    TEST_ASSERT_TRUE(hc.forced);
    wr_retry(100u * 8u, 1u, d);
    TEST_ASSERT_TRUE(hc.n_dirty <= HDD_CACHE_DIRTY_CAP); /* admitted only below the cap */
    TEST_ASSERT_TRUE(hdd_nor_busy(&hn) || hc.st.lines_written >= 1u); /* the forced pass took a line */
    /* an admitted call of 3 homes at cap - 1 */
    setup(256u, true);
    at(1000000u);
    for (uint32_t h = 0; h < HDD_CACHE_DIRTY_CAP - 1u; h++)
        wr(h * 8u, 1u, d);
    wr(200u * 8u, 24u, d);
    TEST_ASSERT_EQUAL_UINT32(HDD_CACHE_DIRTY_CAP + 2u, hc.n_dirty);
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_flush(&hc));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, home_mem(200u), sizeof d);
    clean_checks();
}

/* a header misread at open (BLANK), then the first format's re-check finds the store: the 00h sectors read
 * meanwhile are dropped, the guest's write lands in the real home; INCOMPATIBLE: the cache is dropped */
static void test_rescue_drops_blank_reads(void)
{
    static uint8_t home[HDD_NOR_SECTOR], x[SEC], b[HDD_NOR_SECTOR];
    for (int variant = 0; variant < 2; variant++) {
        setup(16u, true);
        pattern(home, sizeof home, 980u);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 20u, home));
        hdd_nor_hdr_t good;
        memcpy(&good, mem, sizeof good);
        mem[8] ^= 1u; /* the misread at open */
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, &wrap, CODE));
        TEST_ASSERT_EQUAL_UINT8(HDD_NOR_BLANK, hn.state);
        hdd_cache_store_t st;
        hdd_cache_store_ram(&st, store_mem, 16u);
        TEST_ASSERT_TRUE(hdd_cache_init(&hc, &hn, &st));
        rd(20u * 8u, 8u, b); /* 00h, cached clean */
        TEST_ASSERT_EQUAL_HEX8(0x00u, b[0]);
        pattern(x, SEC, 981u);
        wr(20u * 8u + 3u, 1u, x);
        mem[8] ^= 1u;
        if (variant == 1) {
            hdd_nor_hdr_t y = good;
            y.sectors = 7000u;
            y.crc = crc32_update(0, (const uint8_t *)&y, sizeof y - 4u);
            memcpy(mem, &y, sizeof y);
        }
        hdd_cache_sync_request(&hc);
        for (unsigned i = 0; i < 10u && hn.st.hdr_rescued == 0u; i++) {
            now += 1000u;
            tick_checked();
        }
        TEST_ASSERT_EQUAL_UINT32(1u, hn.st.hdr_rescued);
        if (variant == 1) {
            TEST_ASSERT_EQUAL_UINT8(HDD_NOR_INCOMPATIBLE, hn.state);
            TEST_ASSERT_FALSE(hdd_cache_unsynced(&hc)); /* nothing can be written: dropped */
            TEST_ASSERT_EQUAL_UINT8_ARRAY(home, home_mem(20u), HDD_NOR_SECTOR);
            break;
        }
        TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
        rd(20u * 8u, 1u, b); /* the real content now, not the 00h of the blank view */
        TEST_ASSERT_EQUAL_UINT8_ARRAY(home, b, SEC);
        for (unsigned i = 0; i < 100000u && (hdd_cache_unsynced(&hc) || hc.syncing); i++) {
            now += 1000u;
            hdd_cache_tick(&hc, now); /* the first job after the rescue runs the store's recovery (several reads) */
        }
        memcpy(home + 3u * SEC, x, SEC);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(home, home_mem(20u), HDD_NOR_SECTOR);
        TEST_ASSERT_EQUAL_UINT32(0u, hn.st.formats);
    }
    clean_checks();
}

static void test_blockdev(void)
{
    setup(16u, true);
    blockdev_t bd;
    hdd_cache_blockdev(&hc, &bd);
    uint16_t cyl;
    uint8_t heads, spt;
    bool wp = true;
    TEST_ASSERT_TRUE(bd.geometry(bd.ctx, &cyl, &heads, &spt, &wp));
    TEST_ASSERT_EQUAL_UINT16(15u, cyl);
    TEST_ASSERT_EQUAL_UINT8(16u, heads);
    TEST_ASSERT_EQUAL_UINT8(32u, spt);
    TEST_ASSERT_FALSE(wp);
    TEST_ASSERT_FALSE(bd.take_changed(bd.ctx));
    static uint8_t d[2 * SEC], b[2 * SEC];
    pattern(d, sizeof d, 900u);
    uint32_t last = 7680u - 1u;
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_SECTOR_NOT_FOUND, bd.write(bd.ctx, last, 2u, d));
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_SECTOR_NOT_FOUND, bd.read(bd.ctx, last, 2u, b));
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, bd.write(bd.ctx, last - 1u, 2u, d)); /* the last two sectors */
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, bd.read(bd.ctx, last - 1u, 2u, b));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof d);
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, bd.read(bd.ctx, 0u, 0u, b));
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_flush(&hc));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, home_mem(last / 8u) + (last % 8u - 1u) * SEC, sizeof d);
    /* a store without C: (incompatible): no geometry, no media */
    hdd_nor_t other = hn;
    other.state = HDD_NOR_INCOMPATIBLE;
    hdd_cache_t c2;
    hdd_cache_store_t st;
    hdd_cache_store_ram(&st, store_mem, 4u);
    TEST_ASSERT_TRUE(hdd_cache_init(&c2, &other, &st));
    hdd_cache_blockdev(&c2, &bd);
    TEST_ASSERT_FALSE(bd.geometry(bd.ctx, &cyl, &heads, &spt, &wp));
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_NO_MEDIA, bd.read(bd.ctx, 0u, 1u, b));
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_NO_MEDIA, bd.write(bd.ctx, 0u, 1u, d));
}

/* an erase that never ends: flush gives up with 20h instead of hanging; ticks only poll; reads fail fast */
static void test_stuck_erase(void)
{
    setup(16u, true);
    hdd_nor_set_clock(&hn, fake_clock, NULL); /* the 3 s time-out of hdd_nor in fake time (1 ms per poll) */
    static uint8_t home[HDD_NOR_SECTOR], d[SEC], b[SEC];
    pattern(home, sizeof home, 960u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 50u, home));
    pattern(d, SEC, 961u);
    wr(50u * 8u, 1u, d); /* COPY: erases */
    s.erase_polls = 0x7FFFFFFFu;
    TEST_ASSERT_EQUAL_INT(HDD_CACHE_ERR_CTRL, hdd_cache_flush(&hc));
    TEST_ASSERT_TRUE(hdd_nor_erasing(&hn));
    TEST_ASSERT_TRUE(hdd_cache_unsynced(&hc)); /* the line stays dirty */
    for (int i = 0; i < 10; i++) {
        now += 1000u;
        tick_checked();
    }
    TEST_ASSERT_EQUAL_INT(HDD_CACHE_ERR_CTRL, hdd_cache_read(&hc, 60u * 8u, 1u, b));
    TEST_ASSERT_EQUAL_INT(HDD_CACHE_ERR_CTRL, hdd_cache_flush(&hc));
    /* a write that needs a way in a full set gets 20h, not an endless RETRY */
    for (uint32_t h = 54u; h <= 62u; h += 4u) /* set 2 (homes 50, 54, 58, 62) */
        wr(h * 8u, 1u, d);
    TEST_ASSERT_EQUAL_INT(HDD_CACHE_ERR_CTRL, hdd_cache_write(&hc, 66u * 8u, 1u, d));
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, hdd_cache_write(&hc, 54u * 8u + 1u, 1u, d)); /* its own lines: fine */
}

/* invalidate drops everything (after an upload / erase-all) */
static void test_invalidate(void)
{
    setup(16u, true);
    static uint8_t d[SEC], b[SEC];
    pattern(d, SEC, 950u);
    wr(8u, 1u, d);
    TEST_ASSERT_TRUE(hdd_cache_unsynced(&hc));
    hdd_cache_invalidate(&hc);
    TEST_ASSERT_FALSE(hdd_cache_unsynced(&hc));
    rd(8u, 1u, b);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, b[0]);
}

void run_hdd_cache_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_init_rules);
    RUN_TEST(test_hit_miss);
    RUN_TEST(test_partial_line_assembled_at_sync);
    RUN_TEST(test_victim_writes_back_exactly_one_line);
    RUN_TEST(test_line_in_work_pinned_and_rewritten);
    RUN_TEST(test_policy);
    RUN_TEST(test_read_waits_for_erase);
    RUN_TEST(test_flush_empties_everything);
    RUN_TEST(test_errors_do_not_block_pass);
    RUN_TEST(test_victim_failure_reports_write_fault);
    RUN_TEST(test_refused_writes_not_cached);
    RUN_TEST(test_blank_store_formats_in_steps);
    RUN_TEST(test_direct_before_copy);
    RUN_TEST(test_pre_erase_while_no_pass);
    RUN_TEST(test_dirty_cap);
    RUN_TEST(test_rescue_drops_blank_reads);
    RUN_TEST(test_blockdev);
    RUN_TEST(test_invalidate);
    RUN_TEST(test_stuck_erase);
}
