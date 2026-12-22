/* hdd_powercut_cache.c - the stage "through the cache" of the C: power-cut harness (U3 Task 3b; hdd_powercut --cache)
 * and the host measurement of the cache's sync (hdd_powercut --measure). Same structure as the store stage in
 * hdd_powercut.c: a guest load runs until the armed power cut hits,
 * the power comes back (sometimes with further cuts during the store's recovery), the store and an empty cache are
 * set up again and every DOS sector of the working set is checked.
 *
 * Load: guest writes of 512-byte sectors (1..16 per call, inside a home or across two neighbouring homes) and reads,
 * through hdd_cache_write/hdd_cache_read; a write answered HDD_CACHE_RETRY is repeated after a tick, as the BIOS will;
 * between the calls the main loop ticks (1 ms of main-loop time each; sometimes idle seconds, so passes and pre-erases
 * run; sometimes hdd_cache_sync_request). The cache has 16 lines (4 sets) or 64 lines per chip epoch, so the victim
 * path runs often. Every CHIP_EPOCH cuts a new chip (blank FFh or foreign content, no header: nothing is written before the first write wish, the first pass
 * formats it). Every written sector carries its LBA and a write id (monotonic) and a pattern derived from both.
 *
 * Oracle (per DOS sector, as the plan asks): after the cut a sector holds the content of the last completed write-back
 * of its home (or, never written back, the store's view: 00h while BLANK, after formatting FFh in the first 64 KB of the
 * data area, else the chip's old content), or a value the guest wrote later (a valid sector of this LBA with a write id
 * above the write counter at the assembly of that write-back). Stricter, per home: the home is exactly its last
 * completed write-back or exactly the job in flight at the cut (the assembled 4 KB). During the load every read must
 * return the newest written value (never-written sectors: the durable view, or 00h/the store's post-format view of a blank/foreign chip).
 * Plus the NOR rules (no 0 -> 1 program, no page crossing, no access while busy, no weak program) and at most one NOR
 * operation per tick.
 *
 * U5 Task 2: --layout b720 runs the stage on drive B: (hdd_nor_layout_floppy720, 768 KB, synchronous erase as the
 * program flash adapter); the default stays the C: layout of a 4 MB NOR.
 *
 * Measurement (--measure): sequential, random and FAT-like write loads on a formatted 16 MB chip with a 256-line cache
 * and a time model of the board (measured: 4 KB erase 88 ms, 64 KB 190 ms, page program 0.65 ms, reads 0.1 us/byte;
 * main loop 1 ms per round; --max: datasheet maxima 400 ms / 2 s / 3 ms): passes, steps per pass, NOR operations per KB
 * written, simulated time until synchronised, longest tick and longest guest read wait. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "rp2atu/hdd_cache.h"
#include "rp2atu/hdd_nor.h"
#include "rp2atu/sim_nor.h"

#define CODE 0x16u
#define WS 40u
#define CHIP_EPOCH 40u
#define MAX_K 400u
#define SEC 512u

static uint8_t *mem, *init_chip, *weak_map, *store_mem;
static uint32_t chip;        /* bytes of the store's ru_nor_t */
static hdd_nor_layout_t lay; /* C: 4 MB (default) or B: (--layout b720) */
static bool lay_b;
static sim_nor_t sim;
static hdd_nor_t hn;
static hdd_cache_t hc;
static uint32_t rng_state;
static uint32_t ws_home[WS];
static uint64_t now;
static uint32_t wcount;                       /* write id counter */
/* per working-set home */
static uint8_t (*dur)[HDD_NOR_SECTOR];        /* content of the last completed write-back */
static bool dur_valid[WS];                    /* else: the store's view (base) */
static uint32_t dur_mark[WS];                 /* write counter at that write-back's assembly */
static uint8_t (*cur)[HDD_NOR_SECTOR];        /* the guest's newest written value per sector (this session) */
static uint8_t cur_written[WS];               /* bit k: sector k written in this session */
/* the job in flight */
static int fl_i = -1;
/* jobs that failed by an injected error leave their home old or new (the store's recovery
 * decides) until the next completed write-back of the home */
static uint8_t (*fx)[HDD_NOR_SECTOR];
static bool fx_valid[WS];
static uint32_t injected_base;                /* sim.stats.injected at the start of the session */
static uint8_t fl_data[HDD_NOR_SECTOR];
static uint32_t fl_mark;
static uint32_t lines;
static uint32_t tick_share;                   /* per mille of load rounds that are a plain tick (per chip epoch) */

static struct {
    unsigned long cuts, rec_cuts, epochs, writes, write_retries, reads, ticks, jobs_done, inflight_cut;
    unsigned long injected, read_errors, write_errors, failed_jobs, match_failed;
    unsigned long rewrites, match_old, match_new, victims, passes, formats, direct, copy, skipped, sector_later;
} st;

static uint32_t rnd(void)
{
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

static void fail(const char *what, uint32_t h)
{
    printf("FAIL (cache stage) after %lu cuts: %s (home %lu)\n", st.cuts, what, (unsigned long)h);
    exit(1);
}

static int ws_index(uint32_t h)
{
    for (uint32_t i = 0; i < WS; i++)
        if (ws_home[i] == h)
            return (int)i;
    return -1;
}

/* a written sector: LBA, write id, pattern from both */
static void make_sector(uint8_t *b, uint32_t lba, uint32_t id)
{
    uint32_t x = lba * 0x9E3779B1u ^ id * 0x85EBCA77u ^ 0x5bd1e995u;
    memcpy(b, &lba, 4);
    memcpy(b + 4, &id, 4);
    for (uint32_t i = 8; i < SEC; i += 4) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        memcpy(b + i, &x, 4);
    }
}

/* a valid written sector of lba with a write id above mark */
static bool written_later(const uint8_t *b, uint32_t lba, uint32_t mark)
{
    uint32_t l, id;
    memcpy(&l, b, 4);
    memcpy(&id, b + 4, 4);
    if (l != lba || id <= mark || id > wcount)
        return false;
    static uint8_t e[SEC];
    make_sector(e, lba, id);
    return memcmp(b, e, SEC) == 0;
}

/* the store's view of a never written-back home */
static void base_view(uint32_t i, uint8_t *b)
{
    if (hn.state == HDD_NOR_BLANK)
        memset(b, 0x00, HDD_NOR_SECTOR);
    else if (ws_home[i] < lay.fmt_data_homes)
        memset(b, 0xFF, HDD_NOR_SECTOR);
    else
        memcpy(b, init_chip + lay.g.data_base + ws_home[i] * HDD_NOR_SECTOR, HDD_NOR_SECTOR);
}

static void durable(uint32_t i, uint8_t *b)
{
    if (dur_valid[i])
        memcpy(b, dur[i], HDD_NOR_SECTOR);
    else
        base_view(i, b);
}

static void check_sim(void)
{
    if (sim.stats.dirty_progs || sim.stats.violations || sim.stats.busy_violations || sim.stats.weak_progs) {
        printf("FAIL (cache stage) after %lu cuts: NOR rule broken (dirty %lu, page %lu, busy %lu, weak %lu)\n",
               st.cuts, (unsigned long)sim.stats.dirty_progs, (unsigned long)sim.stats.violations,
               (unsigned long)sim.stats.busy_violations, (unsigned long)sim.stats.weak_progs);
        exit(1);
    }
}

static void cache_up(void)
{
    hdd_cache_store_t s;
    hdd_cache_store_ram(&s, store_mem, lines);
    if (!hdd_cache_init(&hc, &hn, &s))
        fail("cache init", 0);
    memset(cur_written, 0, sizeof cur_written);
    fl_i = -1;
}

static void new_chip(void)
{
    bool foreign = rnd() & 1u;
    for (uint32_t a = 0; a < chip; a += 4) {
        uint32_t x = foreign ? rnd() : 0xFFFFFFFFu;
        memcpy(mem + a, &x, 4);
    }
    if (foreign)
        for (uint32_t h = 0; h < chip / HDD_NOR_SECTOR; h++)
            if (rnd() & 1u)
                memset(mem + h * HDD_NOR_SECTOR, 0xFF, HDD_NOR_SECTOR);
    sim_nor_clear_weak(&sim);
    memcpy(init_chip, mem, chip);
    memset(dur_valid, 0, sizeof dur_valid);
    memset(fx_valid, 0, sizeof fx_valid);
    lines = (rnd() & 1u) ? 16u : 64u;
    tick_share = (rnd() & 1u) ? 450u : 920u;  /* a heavy load (victims) or a light one (passes, pre-erases) */
    if (hdd_nor_open_layout(&hn, sim_nor_port(&sim), &lay) != HDD_NOR_OK || hn.state != HDD_NOR_BLANK)
        fail("open of a new chip", 0);
    cache_up();
    st.epochs++;
}

/* job tracking around every call that may step hdd_nor */
static uint32_t done_count(void)
{
    return hn.st.direct + hn.st.copy + hn.st.skipped;
}

static void track(bool was_busy, uint32_t done_before)
{
    bool busy = hdd_nor_busy(&hn);
    if (was_busy && !busy && fl_i >= 0) {
        if (done_count() != done_before) { /* completed: the new durable content */
            memcpy(dur[fl_i], fl_data, HDD_NOR_SECTOR);
            dur_valid[fl_i] = true;
            dur_mark[fl_i] = fl_mark;
            fx_valid[fl_i] = false;
            st.jobs_done++;
        } else if (sim.stats.injected != injected_base) { /* failed (injected): old or new until written again */
            memcpy(fx[fl_i], fl_data, HDD_NOR_SECTOR);
            fx_valid[fl_i] = true;
            st.failed_jobs++;
        } else {
            fail("a job failed without a cut or an injected error", hn.job_home);
        }
        fl_i = -1;
    }
    if (!was_busy && busy) {
        fl_i = ws_index(hn.job_home);
        if (fl_i < 0)
            fail("a job for a home outside the working set", hn.job_home);
        memcpy(fl_data, hdd_nor_put_buf(&hn), HDD_NOR_SECTOR);
        fl_mark = wcount;
    }
}

/* one main-loop round: a tick with the one-operation-per-tick check */
static void tick(void)
{
    bool was_busy = hdd_nor_busy(&hn);
    uint32_t done_before = done_count();
    bool recovering = hn.recover_pending; /* after an injected error: the store's synchronous recovery may run */
    sim_nor_stats_t a = sim.stats;
    hdd_cache_tick(&hc, now);
    sim_nor_stats_t c = sim.stats;
    unsigned kinds = (c.erase_starts - a.erase_starts) + (c.polls - a.polls) + (c.progs != a.progs) +
                     (c.reads != a.reads);
    if (sim_nor_powered(&sim) && !recovering &&
        (kinds > 1u || c.progs - a.progs > HDD_NOR_STEP_PAGES || c.erases != a.erases || c.reads - a.reads > 16u))
        fail("more than one NOR operation in a tick", hn.job_home);
    if (sim_nor_powered(&sim))
        track(was_busy, done_before);
    st.ticks++;
    now += 1000u;
}

/* the expected guest view of sector k of working-set home i during the session; *alt = a second allowed value */
static void guest_view(uint32_t i, uint32_t k, uint8_t *e, bool *alt, uint8_t *e2)
{
    *alt = false;
    if (cur_written[i] & (1u << k)) {
        memcpy(e, cur[i] + k * SEC, SEC);
        return;
    }
    static uint8_t b[HDD_NOR_SECTOR];
    durable(i, b);
    memcpy(e, b + k * SEC, SEC);
    if (!dur_valid[i]) { /* blank/foreign chip: 00h (read while BLANK, maybe still cached) or the post-format view */
        *alt = true;
        if (ws_home[i] < lay.fmt_data_homes)
            memset(e2, 0xFF, SEC);
        else
            memcpy(e2, init_chip + lay.g.data_base + ws_home[i] * HDD_NOR_SECTOR + k * SEC, SEC);
        memset(e, 0x00, SEC);
    }
}

/* a guest write call, repeated after a tick while the cache answers RETRY (as the BIOS will); false = power gone */
static bool guest_write(uint32_t lba, uint32_t n, const uint8_t *buf)
{
    int rc;
    unsigned tries = 0;
    while ((rc = hdd_cache_write(&hc, lba, n, buf)) == HDD_CACHE_RETRY) {
        st.write_retries++;
        tick();
        if (!sim_nor_powered(&sim))
            return false;
        if (++tries > 100000u)
            fail("write retried forever", lba / 8u);
    }
    if (rc != BLOCKDEV_OK) {
        /* after an injected error: a failed victim write-back or a failed pass at the cap (CCh) - nothing was
         * written (the admission refuses the whole call) */
        if (rc == HDD_CACHE_ERR_WRITE && sim.stats.injected != injected_base) {
            st.write_errors++;
            return true;
        }
        fail("write failed", lba / 8u);
    }
    st.writes++;
    for (uint32_t q = 0; q < n; q++) {
        uint32_t s = lba + q, ii = (uint32_t)ws_index(s / 8u);
        memcpy(cur[ii] + (s % 8u) * SEC, buf + q * SEC, SEC);
        cur_written[ii] |= (uint8_t)(1u << (s % 8u));
    }
    return true;
}

/* the load until the cut hits */
static void run_load(void)
{
    static uint8_t buf[16 * SEC], e[SEC], e2[SEC];
    unsigned idle_burst = 0;
    while (sim_nor_powered(&sim)) {
        uint32_t r = rnd() % 1000u;
        if (idle_burst) {
            idle_burst--;
            tick();
            continue;
        }
        if (r < 3u) { /* an idle stretch: 1..3 s */
            idle_burst = 1000u + rnd() % 2000u;
            continue;
        }
        if (r < 5u) {
            hdd_cache_sync_request(&hc);
        } else if (r < tick_share) {
            tick();
            continue;
        } else if (r < tick_share + (1000u - tick_share) * 6u / 10u) { /* write */
            uint32_t i = rnd() % WS, h = ws_home[i], k = rnd() % 8u;
            uint32_t n = 1u + rnd() % (8u - k);
            int j = ws_index(h + 1u);
            if (j >= 0 && rnd() % 3u == 0u)
                n += rnd() % 9u; /* into the next home */
            uint32_t lba = h * 8u + k;
            for (uint32_t q = 0; q < n; q++)
                make_sector(buf + q * SEC, lba + q, ++wcount);
            if (!guest_write(lba, n, buf))
                return;
        } else { /* read */
            uint32_t i = rnd() % WS, k = rnd() % 8u, n = 1u + rnd() % (8u - k);
            uint32_t lba = ws_home[i] * 8u + k;
            bool was_busy = hdd_nor_busy(&hn);
            uint32_t done_before = done_count();
            uint32_t inj = sim.stats.injected;
            int rc = hdd_cache_read(&hc, lba, n, buf);
            if (!sim_nor_powered(&sim))
                return;
            if (rc != BLOCKDEV_OK) {
                if (sim.stats.injected == inj)
                    fail("read failed", ws_home[i]);
                st.read_errors++; /* the injected read error (or one during the recovery the read ran) */
                track(was_busy, done_before);
                continue;
            }
            track(was_busy, done_before);
            st.reads++;
            for (uint32_t q = 0; q < n; q++) {
                bool alt;
                guest_view(i, k + q, e, &alt, e2);
                if (memcmp(buf + q * SEC, e, SEC) != 0 && !(alt && memcmp(buf + q * SEC, e2, SEC) == 0))
                    fail("read during the load: not the newest value", ws_home[i]);
            }
            /* sometimes written back unchanged (as DOS does with directory sectors): the "unchanged" path */
            if (rnd() % 3u == 0u) {
                st.rewrites++;
                if (!guest_write(lba, n, buf))
                    return;
            }
        }
    }
}

/* after the reboot: every working-set home against the oracle */
static void verify_after_cut(void)
{
    static uint8_t b[HDD_NOR_SECTOR], d[HDD_NOR_SECTOR];
    for (uint32_t i = 0; i < WS; i++) {
        if (hdd_cache_read(&hc, ws_home[i] * 8u, 8u, b) != BLOCKDEV_OK)
            fail("read after the cut failed", ws_home[i]);
        durable(i, d);
        bool old = memcmp(b, d, sizeof b) == 0;
        bool nw = (int)i == fl_i && memcmp(b, fl_data, sizeof b) == 0;
        bool fxm = fx_valid[i] && memcmp(b, fx[i], sizeof b) == 0;
        /* the plan's per-sector oracle */
        for (uint32_t k = 0; k < 8u; k++) {
            const uint8_t *x = b + k * SEC;
            if (memcmp(x, d + k * SEC, SEC) == 0)
                continue;
            /* the job in flight: its assembled sector (a written value, or the store's view at the assembly - blank/foreign chip:
             * 00h while BLANK) */
            if ((int)i == fl_i && memcmp(x, fl_data + k * SEC, SEC) == 0 &&
                !written_later(x, ws_home[i] * 8u + k, dur_valid[i] ? dur_mark[i] : 0u))
                continue;
            if (fx_valid[i] && memcmp(x, fx[i] + k * SEC, SEC) == 0)
                continue; /* a failed job's assembled sector */
            if (!written_later(x, ws_home[i] * 8u + k, dur_valid[i] ? dur_mark[i] : 0u))
                fail("a sector neither durable nor written later", ws_home[i]);
            st.sector_later++;
        }
        /* per home: the last completed write-back, or the job in flight */
        if (!old && !nw && !fxm)
            fail((int)i == fl_i ? "home of the job in flight neither old nor new" : "home changed", ws_home[i]);
        if (fxm && !old && !nw) {
            memcpy(dur[i], fx[i], HDD_NOR_SECTOR);
            dur_valid[i] = true;
            st.match_failed++;
        }
        fx_valid[i] = false;
        if ((int)i == fl_i) {
            if (old)
                st.match_old++;
            else
                st.match_new++;
        }
        if (nw && !old) {
            memcpy(dur[i], fl_data, HDD_NOR_SECTOR);
            dur_valid[i] = true;
            dur_mark[i] = fl_mark;
        }
    }
    fl_i = -1;
}

static void add_stats(void)
{
    hdd_cache_stats_t s;
    hdd_cache_stats(&hc, &s);
    st.victims += s.victims;
    st.passes += s.passes;
    st.direct += hn.st.direct;
    st.copy += hn.st.copy;
    st.skipped += hn.st.skipped;
    st.formats += hn.st.formats;
}

static int powercut_stage(unsigned long cuts, uint32_t seed)
{
    rng_state = seed ? seed : 1u;
    if (lay_b)
        hdd_nor_layout_floppy720(&lay);
    else
        hdd_nor_layout_nor(CODE, &lay);
    chip = lay.g.chip_size;
    mem = malloc(chip);
    init_chip = malloc(chip);
    weak_map = malloc(SIM_NOR_WEAK_MAP_BYTES(chip));
    store_mem = malloc(64u * HDD_CACHE_LINE);
    dur = malloc(WS * sizeof *dur);
    fx = malloc(WS * sizeof *fx);
    cur = malloc(WS * sizeof *cur);
    if (!mem || !init_chip || !weak_map || !store_mem || !dur || !cur || !fx)
        return 2;
    hdd_nor_geom_t g = lay.g;
    /* working set: homes 0..23 (the formatted area and its neighbours: runs across homes, 4 KB-set conflicts) and 16
     * homes spread over the chip */
    for (uint32_t i = 0; i < WS; i++)
        ws_home[i] = i < 24u ? i : 24u + (i - 24u) * (g.homes - 25u) / (WS - 24u);
    if (!sim_nor_init(&sim, mem, chip, true))
        return 2;
    sim_nor_set_sync_erase(&sim, lay_b); /* B: the program flash adapter erases synchronously */
    sim_nor_set_weak_map(&sim, weak_map);
    clock_t t0 = clock();
    new_chip();
    while (st.cuts < cuts) {
        sim_nor_seed(&sim, rnd());
        sim_nor_set_power_cut(&sim, 1u + rnd() % MAX_K);
        /* about every third cycle an injected error without a power cut (fires once) */
        injected_base = sim.stats.injected;
        uint32_t ek = rnd() % 9u;
        if (ek == 0u)
            sim_nor_set_fail(&sim, 1u + rnd() % MAX_K);
        else if (ek == 1u)
            sim_nor_set_fail_busy(&sim, 1u + rnd() % 60u);
        else if (ek == 2u)
            sim_nor_set_fail_read(&sim, 1u + rnd() % 3000u);
        run_load();
        sim_nor_set_fail(&sim, 0u);
        sim_nor_set_fail_busy(&sim, 0u);
        sim_nor_set_fail_read(&sim, 0u);
        st.injected += sim.stats.injected - injected_base;
        if (fl_i >= 0)
            st.inflight_cut++;
        st.cuts++;
        add_stats();
        check_sim();
        sim_nor_power_on(&sim);
        for (int t = 0; t < 3 && rnd() % 3u == 0u; t++) { /* cuts during the recovery */
            sim_nor_set_power_cut(&sim, 1u + rnd() % 40u);
            (void)hdd_nor_open_layout(&hn, sim_nor_port(&sim), &lay);
            bool cut = !sim_nor_powered(&sim);
            sim_nor_power_on(&sim);
            if (!cut)
                break;
            st.rec_cuts++;
        }
        sim_nor_set_power_cut(&sim, 0u);
        if (hdd_nor_open_layout(&hn, sim_nor_port(&sim), &lay) != HDD_NOR_OK)
            fail("open after the cut", 0);
        if (hn.state != HDD_NOR_READY && hn.state != HDD_NOR_BLANK)
            fail("store neither READY nor BLANK after a cut", 0);
        int keep_fl = fl_i;
        cache_up();
        fl_i = keep_fl;
        injected_base = sim.stats.injected;
        verify_after_cut();
        check_sim();
        if (st.cuts % CHIP_EPOCH == 0u)
            new_chip();
    }
    double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    printf("hdd_powercut --cache%s: %lu cuts (+%lu during recovery), seed %lu, %lu chip epochs, %.1f s\n",
           lay_b ? " --layout b720" : "", st.cuts, st.rec_cuts, (unsigned long)seed, st.epochs, secs);
    printf("  lines 16 or 64 per epoch; guest writes %lu (unchanged rewrites %lu, retries %lu), reads %lu, ticks %lu; passes %lu, victim write-backs %lu\n", st.writes,
           st.rewrites, st.write_retries, st.reads, st.ticks, st.passes, st.victims);
    printf("  completed write-backs %lu: direct %lu, copy %lu, unchanged %lu; formats %lu\n", st.jobs_done, st.direct,
           st.copy, st.skipped, st.formats);
    printf("  cuts with a job in flight %lu: home afterwards old %lu, new %lu; sectors with a later written value %lu;"
           " weak programs %lu\n", st.inflight_cut, st.match_old, st.match_new, st.sector_later,
           (unsigned long)sim.stats.weak_progs);
    printf("  injected errors %lu: failed jobs %lu (home afterwards = the failed job's content %lu), guest read errors "
           "%lu, write faults %lu\n", st.injected, st.failed_jobs, st.match_failed, st.read_errors, st.write_errors);
    printf("OK\n");
    return 0;
}

/* ---- measurement with a time model of the board ---- */

static uint64_t tus;   /* model time, us */
static uint64_t erase_end;
static uint32_t t_e4, t_e64, t_prog;
static ru_nor_t tw, *tin;
static struct {
    unsigned long reads, read_bytes, progs, erases, polls;
} ops;

static void drain(void)
{
    while (ru_nor_busy(tin) == 1) {
    }
}
static int t_read(ru_nor_t *n, uint32_t a, void *b, uint32_t l)
{
    (void)n;
    ops.reads++;
    ops.read_bytes += l;
    tus += 2u + l / 5u; /* about 0.2 us per byte (1-bit SPI at 50 MHz, measured 5.2 MB/s) + command */
    return ru_nor_read(tin, a, b, l);
}
static int t_prog_fn(ru_nor_t *n, uint32_t a, const void *b, uint32_t l)
{
    (void)n;
    ops.progs++;
    tus += t_prog;
    return ru_nor_prog(tin, a, b, l);
}
static int t_erase(ru_nor_t *n, uint32_t a)
{
    (void)n;
    ops.erases++;
    tus += t_e4;
    return ru_nor_erase(tin, a);
}
static int t_sync(ru_nor_t *n)
{
    (void)n;
    return ru_nor_sync(tin);
}
static int t_erase_start(ru_nor_t *n, uint32_t a, uint32_t sz)
{
    (void)n;
    ops.erases++;
    tus += 5u;
    erase_end = tus + (sz == RU_NOR_BLOCK64 ? t_e64 : t_e4);
    return ru_nor_erase_start(tin, a, sz);
}
static int t_busy(ru_nor_t *n)
{
    (void)n;
    ops.polls++;
    tus += 2u;
    if (tus < erase_end)
        return 1;
    drain();
    return 0;
}
static uint32_t t_clock(void *ctx)
{
    (void)ctx;
    return (uint32_t)tus;
}

#define M_CHIP (16u << 20)
#define M_CODE 0x18u

static void m_tick(void)
{
    hdd_cache_tick(&hc, tus);
    tus += 1000u; /* the rest of the main-loop round (emulation slice) */
}

static void m_write(uint32_t lba, uint32_t n, uint8_t *buf)
{
    for (uint32_t q = 0; q < n; q++)
        make_sector(buf + q * SEC, lba + q, ++wcount);
    int rc;
    while ((rc = hdd_cache_write(&hc, lba, n, buf)) == HDD_CACHE_RETRY)
        m_tick();
    if (rc != BLOCKDEV_OK) {
        printf("measure: write failed %d\n", rc);
        exit(1);
    }
}

static void m_report(const char *name, uint32_t kb, uint64_t t_start, uint64_t t_load_end)
{
    hdd_cache_stats_t s;
    hdd_cache_stats(&hc, &s);
    double steps_per_pass = s.passes ? (double)s.steps / s.passes : 0.0;
    printf("%-14s %6lu KB | passes %4lu, steps %7lu (%.0f/pass), victims %4lu, retries %5lu | per KB: reads %.2f "
           "(%.1f KB), progs %.2f, erases %.3f | direct %lu copy %lu same %lu | load %.2f s, synced after %.2f s | "
           "tick max %.2f ms, read wait max %.1f ms\n",
           name, (unsigned long)kb, (unsigned long)s.passes, (unsigned long)s.steps, steps_per_pass,
           (unsigned long)s.victims, (unsigned long)s.retries, (double)ops.reads / kb,
           (double)ops.read_bytes / 1024.0 / kb, (double)ops.progs / kb, (double)ops.erases / kb,
           (unsigned long)s.direct, (unsigned long)s.copy, (unsigned long)s.skipped,
           (double)(t_load_end - t_start) / 1e6, (double)(tus - t_start) / 1e6, s.step_max_us / 1000.0,
           s.wait_max_us / 1000.0);
}

/* one load: kind 0 sequential into erased homes, 1 sequential overwrite, 2 random single sectors, 3 FAT-like */
static void measure_one(int kind, bool max)
{
    t_e4 = max ? 400000u : 88000u;
    t_e64 = max ? 2000000u : 190000u;
    t_prog = max ? 3000u : 650u;
    static uint8_t buf[16 * SEC];
    if (!sim_nor_init(&sim, mem, M_CHIP, true))
        exit(2);
    tin = sim_nor_port(&sim);
    tw = (ru_nor_t){M_CHIP, t_read, t_prog_fn, t_erase, t_sync, t_erase_start, t_busy};
    tus = 0;
    erase_end = 0;
    hdd_nor_set_clock(&hn, t_clock, NULL);
    hdd_nor_open(&hn, &tw, M_CODE);
    /* formatted, and for the overwrite/random/FAT loads the disk area filled with old data (COPY) */
    static uint8_t d[HDD_NOR_SECTOR];
    memset(d, 0xFF, sizeof d);
    hdd_nor_put_sync(&hn, 0u, d);
    uint32_t fill_homes = 8192u / 4u; /* 8 MB */
    if (kind != 0)
        for (uint32_t h = 0; h < fill_homes; h++)
            memset(mem + HDD_NOR_DATA_BASE + h * HDD_NOR_SECTOR, 0x5A, HDD_NOR_SECTOR);
    hdd_nor_open(&hn, &tw, M_CODE);
    hdd_cache_store_t s;
    hdd_cache_store_ram(&s, store_mem, 256u);
    hdd_cache_init(&hc, &hn, &s);
    hdd_cache_set_clock(&hc, t_clock, NULL);
    memset(&ops, 0, sizeof ops);
    uint64_t t0 = tus;
    uint32_t kb = 0;
    uint32_t reads_every = 50; /* a guest read of another home every 50 calls (read wait) */
    uint32_t calls = 0;
    if (kind <= 1) { /* 2 MB in calls of 16 sectors, one call per 20 ms (about 400 KB/s) */
        for (uint32_t lba = 16u * 8u; lba < 16u * 8u + 4096u; lba += 16u) {
            m_write(lba, 16u, buf);
            kb += 8u;
            for (int t = 0; t < 20; t++)
                m_tick();
            if (++calls % reads_every == 0u)
                hdd_cache_read(&hc, (2100u + calls % 1000u) * 8u, 1u, buf);
        }
    } else if (kind == 2) { /* 2000 single sectors at random over 8 MB, one call per 5 ms */
        for (uint32_t c = 0; c < 2000u; c++) {
            m_write(rnd() % (fill_homes * 8u), 1u, buf);
            for (int t = 0; t < 5; t++)
                m_tick();
            if (++calls % reads_every == 0u)
                hdd_cache_read(&hc, (2100u + calls % 1000u) * 8u, 1u, buf);
        }
        kb = 1000u;
    } else if (kind == 6) {
        /* a burst of 12 single-sector COPY writes, one every 300 ms (no pass before the 1 s idle / 5 s
         * rule): the journal slots are pre-erased while the lines wait, so the pass needs one erase per line */
        for (uint32_t c = 0; c < 12u; c++) {
            m_write((40u + 7u * c) * 8u + c % 8u, 1u, buf);
            for (int t = 0; t < 300; t++)
                m_tick();
        }
        kb = 6u;
        while (!hc.syncing)
            m_tick();
        uint64_t tp = tus;
        unsigned long e0 = ops.erases;
        uint32_t w0 = hc.st.lines_written;
        while (hdd_cache_unsynced(&hc) || hc.syncing)
            m_tick();
        uint32_t nw = hc.st.lines_written - w0;
        printf("burst of 12 COPY lines: the last pass wrote %lu lines in %.2f s = %.0f ms per line, %lu erases\n",
               (unsigned long)nw, (double)(tus - tp) / 1e6, nw ? (double)(tus - tp) / 1e3 / nw : 0.0,
               ops.erases - e0);
    } else if (kind == 4 || kind == 5) {
        /* the blocking flush at the dirty cap, all COPY, no ticks before (no slot pre-erased: a fresh open).
         * kind 4: HDD_CACHE_DIRTY_CAP lines (the cap); kind 5: the absolute worst - cap - 1 lines, then one admitted
         * call of 256 sectors over 33 homes */
        uint32_t nl = kind == 4 ? HDD_CACHE_DIRTY_CAP : HDD_CACHE_DIRTY_CAP - 1u;
        for (uint32_t h = 0; h < nl; h++)
            if (hdd_cache_write(&hc, (h + 32u) * 8u + h % 8u, 1u, buf) != BLOCKDEV_OK) {
                printf("measure: write below the cap refused\n");
                exit(1);
            }
        if (kind == 5) {
            static uint8_t big[256 * SEC];
            memset(big, 0xA5, sizeof big);
            if (hdd_cache_write(&hc, 600u * 8u + 4u, 256u, big) != BLOCKDEV_OK) {
                printf("measure: admitted call refused\n");
                exit(1);
            }
        }
        kb = 4u * hc.n_dirty;
        uint32_t lines_dirty = hc.n_dirty;
        uint64_t tf = tus;
        int rc = hdd_cache_flush(&hc);
        printf("flush %lu COPY lines (%s): rc %d, %.2f s blocking, %lu erases, %lu page programs\n",
               (unsigned long)lines_dirty, kind == 4 ? "at the cap" : "cap - 1 + one 33-home call", rc,
               (double)(tus - tf) / 1e6, ops.erases, ops.progs);
    } else { /* FAT-like file copy: per 2 KB cluster 4 data sectors, the FAT sector in both FATs, every 16 clusters
              * the directory sector; data area erased (DIRECT), FAT/directory not (COPY); 2 MB */
        for (uint32_t h = 256; h < 256u + 512u; h++)
            memset(mem + HDD_NOR_DATA_BASE + h * HDD_NOR_SECTOR, 0xFF, HDD_NOR_SECTOR);
        hdd_nor_open(&hn, &tw, M_CODE);
        hdd_cache_init(&hc, &hn, &s);
        hdd_cache_set_clock(&hc, t_clock, NULL);
        uint32_t fat1 = 1u, fat2 = 1u + 64u, dir = 1u + 128u, data = 256u * 8u;
        for (uint32_t c = 0; c < 1024u; c++) {
            m_write(data + c * 4u, 4u, buf);
            m_write(fat1 + c / 256u, 1u, buf);
            m_write(fat2 + c / 256u, 1u, buf);
            if (c % 16u == 15u)
                m_write(dir, 1u, buf);
            kb += 2u;
            for (int t = 0; t < 10; t++)
                m_tick();
            if (++calls % reads_every == 0u)
                hdd_cache_read(&hc, (2100u + calls % 1000u) * 8u, 1u, buf);
        }
    }
    uint64_t t_load = tus;
    while (hdd_cache_unsynced(&hc) || hc.syncing)
        m_tick();
    static const char *const names[7] = {"seq-erased", "seq-overwrite", "random-1sec", "fat-like", "flush-cap",
                                         "flush-worst", "burst-12-copy"};
    m_report(names[kind], kb, t0, t_load);
}

static int measure(uint32_t seed, bool max)
{
    rng_state = seed ? seed : 1u;
    mem = malloc(M_CHIP);
    store_mem = malloc(256u * HDD_CACHE_LINE);
    if (!mem || !store_mem)
        return 2;
    printf("hdd_powercut --measure (%s): 16 MB, 256 lines, dirty cap %u, main loop 1 ms/round\n",
           max ? "datasheet maxima: 20h 400 ms, D8h 2 s, page 3 ms" : "measured board times: 20h 88 ms, page 0.65 ms",
           HDD_CACHE_DIRTY_CAP);
    for (int k = 0; k < 7; k++)
        measure_one(k, max);
    return 0;
}

int hdd_powercut_cache_main(int argc, char **argv)
{
    unsigned long cuts = 1000;
    uint32_t seed = 1;
    bool meas = false, max = false;
    for (int a = 1; a < argc; a++) {
        if (strcmp(argv[a], "--cache") == 0)
            continue;
        if (strcmp(argv[a], "--measure") == 0)
            meas = true;
        else if (strcmp(argv[a], "--max") == 0)
            max = true;
        else if (strcmp(argv[a], "--cuts") == 0 && a + 1 < argc)
            cuts = strtoul(argv[++a], NULL, 0);
        else if (strcmp(argv[a], "--seed") == 0 && a + 1 < argc)
            seed = (uint32_t)strtoul(argv[++a], NULL, 0);
        else if (strcmp(argv[a], "--layout") == 0 && a + 1 < argc && strcmp(argv[a + 1], "c4") == 0)
            a++;
        else if (strcmp(argv[a], "--layout") == 0 && a + 1 < argc && strcmp(argv[a + 1], "b720") == 0) {
            lay_b = true;
            a++;
        } else {
            printf("usage: hdd_powercut --cache [--cuts N] [--seed S] [--layout c4|b720] | --measure [--max] "
                   "[--seed S]\n");
            return 2;
        }
    }
    return meas ? measure(seed, max) : powercut_stage(cuts, seed);
}
