/* hdd_powercut.c - power-cut test of the C: store (rp2atu/hdd_nor.h) on the simulated NOR (rp2atu/sim_nor.h), U3,
 * ctest hdd_powercut. Structure: a random load
 * runs until the armed power cut (at a random program/erase operation) hits, then the power comes back - sometimes with
 * a further cut during the recovery itself - the store is opened again and every home of the working set is compared
 * with the reference model.
 *
 * Load: 4 KB writes (hdd_nor_put_begin + single steps; a fifth without reads in between, as hdd_nor_put_sync) to a
 * working set of homes inside and outside the first 64 KB of the data area, with fresh patterns, all-FFh content (so a
 * home becomes erased again and the next write takes the DIRECT path), mostly-FFh content, rewrites of the current
 * content (skipped) and repeated targets; idle steps in between (pre-erasing slots and the inactive record sector);
 * reads of random homes between the steps of a job (checked against the model: the job's home reads as its new
 * content). Every CHIP_EPOCH cuts the chip gets new foreign content (a blank header), so the formatting at the first write wish (blank/foreign chip) is cut
 * too (the epoch's first cut often early); every other epoch runs without idle steps, so the record sector switch has
 * to erase inside a job; every fourth cut is aimed at a rare phase (formatting, switch, record, done: the cut is armed
 * when a job enters it) instead of a random operation.
 *
 * Oracle (strict, per home): after the reboot a home holds exactly its last completed write, or - only for the home of
 * the job that was running at the cut - that job's new content. Nothing else; all other homes unchanged. A never
 * written home reads 00h while the store is BLANK, and after formatting FFh (first 64 KB of the data area) or the old
 * chip content. Additionally: no program across a page, no 0 -> 1 program wish, no access while the chip is busy, no
 * erase of a journal slot whose COMMIT is still open, at most one NOR operation per step.
 *
 * The weak-erase model of sim_nor is on (a page left reading FFh by a cut erase must
 * never be programmed without a fresh erase: stats.weak_progs = 0); errors without a power cut are injected (a
 * program/erase, a BUSY poll or a read fails once, about every third cycle, and sometimes during the open after a
 * cut): the session goes on - the next reads run the recovery, every home is checked old/new right away, the load
 * continues; homes outside the working set are compared with the chip at the start of the epoch when the epoch ends;
 * about every fourth epoch boundary runs the whole-chip erase (hdd_nor_erase_all) with cuts at random operations,
 * repeated until it completes (a cut leaves the old store, BLANK or EA_PENDING), and the next epoch starts on the
 * erased chip. After a cut that leaves BLANK, half of the time the erase-all is not
 * repeated - the epoch goes on with the normal load and a normal format (unwritten homes = the raw chip, weak programs
 * 0); after a cut that leaves EA_PENDING, guest writes and an upload must be refused (write protect, no NOR operation,
 * reads 00h) before the erase-all is resumed.
 *
 * U5 Task 2: --layout b720 runs the same load on drive B: (hdd_nor_layout_floppy720, the 768 KB region, 9 slots)
 * with the synchronous erase of the program flash adapter (sim_nor_set_sync_erase); the default is the C: layout of a
 * 4 MB NOR (16h), as in U3. B: formatting erases all 192 sectors, its whole-chip erase 4 KB sectors only.
 *
 * Usage: hdd_powercut [--cuts N] [--seed S] [--layout c4|b720]   (defaults 5000, 1, c4); exit 0 = all passed.
 * hdd_powercut --cache [--cuts N] [--seed S] runs the stage through the C: cache, hdd_powercut --measure [--max]
 * the host measurement of its sync (test/host/hdd_powercut_cache.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "rp2atu/crc32.h"
#include "rp2atu/hdd_nor.h"
#include "rp2atu/sim_nor.h"

#define CODE 0x16u
#define WS 48u
#define CHIP_EPOCH 40u
#define MAX_K 400u

static uint8_t *mem;
static uint32_t chip;                         /* bytes of the store's ru_nor_t */
static hdd_nor_layout_t lay;                  /* C: 4 MB (default) or B: (--layout b720) */
static bool lay_b;
static uint32_t fmt_cut_range, ea_cut_range;  /* random cut ranges of the formatting / the erase-all */
static sim_nor_t sim;
static hdd_nor_t hn;
static uint32_t rng_state;
static uint32_t ws_home[WS];
static uint8_t (*committed)[HDD_NOR_SECTOR]; /* last completed write per working-set home */
static uint8_t (*initial)[HDD_NOR_SECTOR];   /* chip content of the home at the start of the chip epoch */
static bool written[WS];
static int inflight = -1;                     /* working-set index of the running job, -1 none */
static uint32_t idle_pct;                     /* share of idle-step bursts in the load (per chip epoch: 0 or 25) */
static bool epoch_start;                      /* the first cut of a chip epoch (early: hits the formatting) */
static int aim = -1;                          /* phase-aimed cut: arm the cut when a job enters this phase */
static unsigned long aim_steps;
static uint8_t inflight_data[HDD_NOR_SECTOR];
static uint8_t *init_chip;                    /* the whole chip at the start of the epoch */
static uint8_t *weak_map;
static uint32_t injected_seen;                /* sim.stats.injected already handled */

static struct {
    unsigned long cuts, rec_cuts, epochs, jobs, sync_jobs, reads, idle_steps, steps;
    unsigned long direct, copy, skipped, formats, switches, recovered, pre_erases;
    unsigned long match_old, match_new, cut_in_job[16], cut_idle;
    unsigned long slot_erases;
    unsigned long errors, err_settled, open_errors, ea_runs, ea_cuts, ea_old_store, ws_checks, ea_left_pending;
    unsigned long ea_refused;
} st;

static unsigned bad_slot_erases;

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
    printf("FAIL after %lu cuts: %s (home %lu)\n", st.cuts, what, (unsigned long)h);
    exit(1);
}

/* ---- slot rule check through a wrapping ru_nor_t ---- */
static ru_nor_t wrap, *inner;

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void check_erase(uint32_t addr, uint32_t size)
{
    uint32_t end = addr + size;
    for (uint32_t k = 0; k < lay.slots; k++) {
        uint32_t a = lay.slot_addr0 + k * HDD_NOR_SECTOR;
        if (a < addr || a >= end)
            continue;
        st.slot_erases++;
        for (uint32_t i = 0; i < HDD_NOR_REC_SECTORS * HDD_NOR_RECS_PER_SECTOR; i++) {
            const uint8_t *r = mem + lay.rec_addr0 + i * HDD_NOR_REC_SIZE;
            if (rd32(r) == HDD_NOR_REC_MAGIC && rd32(r + 24) == crc32_update(0, r, 24) &&
                r[4] == HDD_NOR_REC_COMMIT && r[5] == k && r[28] != 0x00u)
                bad_slot_erases++;
        }
    }
}
static int w_read(ru_nor_t *n, uint32_t a, void *b, uint32_t l)
{
    (void)n;
    return ru_nor_read(inner, a, b, l);
}
static int w_prog(ru_nor_t *n, uint32_t a, const void *b, uint32_t l)
{
    (void)n;
    return ru_nor_prog(inner, a, b, l);
}
static int w_erase(ru_nor_t *n, uint32_t a)
{
    (void)n;
    check_erase(a, RU_NOR_BLOCK);
    return ru_nor_erase(inner, a);
}
static int w_sync(ru_nor_t *n)
{
    (void)n;
    return ru_nor_sync(inner);
}
static int w_erase_start(ru_nor_t *n, uint32_t a, uint32_t sz)
{
    (void)n;
    check_erase(a, sz);
    return ru_nor_erase_start(inner, a, sz);
}
static int w_busy(ru_nor_t *n)
{
    (void)n;
    return ru_nor_busy(inner);
}

/* ---- model ---- */

static void pattern(uint8_t *b)
{
    for (uint32_t i = 0; i < HDD_NOR_SECTOR; i += 4) {
        uint32_t x = rnd();
        memcpy(b + i, &x, 4);
    }
}

/* the content a home must have if nothing in flight touched it */
static void expected(uint32_t i, uint8_t *b)
{
    if (written[i])
        memcpy(b, committed[i], HDD_NOR_SECTOR);
    else if (hn.state == HDD_NOR_BLANK || hn.state == HDD_NOR_EA_PENDING)
        memset(b, 0x00, HDD_NOR_SECTOR);
    else if (ws_home[i] < lay.fmt_data_homes)
        memset(b, 0xFF, HDD_NOR_SECTOR);
    else
        memcpy(b, initial[i], HDD_NOR_SECTOR);
}

static bool in_ws(uint32_t h)
{
    for (uint32_t i = 0; i < WS; i++)
        if (ws_home[i] == h)
            return true;
    return false;
}

/* the chip as it is now is the start of a new epoch (a new foreign chip, or a completed whole-chip erase) */
static void epoch_init(void)
{
    memcpy(init_chip, mem, chip);
    for (uint32_t i = 0; i < WS; i++) {
        memcpy(initial[i], mem + lay.g.data_base + ws_home[i] * HDD_NOR_SECTOR, HDD_NOR_SECTOR);
        written[i] = false;
    }
    inflight = -1;
}

/* homes outside the working set are never written: their raw content must still be that of the epoch start - or,
 * for the homes a normal format erases (C: 0..15, B: all), erased by a formatting of this epoch */
static void check_outside_ws(void)
{
    if (hn.state == HDD_NOR_EA_PENDING)
        return; /* the chip is half erased until the first write resumes the erase-all */
    for (uint32_t h = 0; h < lay.g.homes; h++) {
        uint32_t a = lay.g.data_base + h * HDD_NOR_SECTOR;
        if (in_ws(h) || memcmp(mem + a, init_chip + a, HDD_NOR_SECTOR) == 0)
            continue;
        bool ff = true;
        for (uint32_t j = 0; j < HDD_NOR_SECTOR && ff; j++)
            ff = mem[a + j] == 0xFFu;
        if (!(h < lay.fmt_data_homes && hn.state == HDD_NOR_READY && ff))
            fail("a home outside the working set changed", h);
    }
    st.ws_checks++;
}

static void new_chip(void)
{
    for (uint32_t i = 0; i < chip; i += 4) {
        uint32_t x = rnd();
        memcpy(mem + i, &x, 4);
    }
    /* about half of the homes erased: room for DIRECT writes beyond the formatted area */
    for (uint32_t h = 0; h < chip / HDD_NOR_SECTOR; h++)
        if (rnd() & 1u)
            memset(mem + h * HDD_NOR_SECTOR, 0xFF, HDD_NOR_SECTOR);
    sim_nor_clear_weak(&sim);
    epoch_init();
    /* every other epoch without idle steps: the record sector switch then erases inside the job */
    idle_pct = (rnd() & 1u) ? 25u : 0u;
    epoch_start = true;
    st.epochs++;
}

static void add_stats(void)
{
    st.direct += hn.st.direct;
    st.copy += hn.st.copy;
    st.skipped += hn.st.skipped;
    st.formats += hn.st.formats;
    st.switches += hn.st.switches;
    st.recovered += hn.st.recovered;
    st.pre_erases += hn.st.pre_erases;
}

static void check_sim(void)
{
    if (sim.stats.dirty_progs || sim.stats.violations || sim.stats.busy_violations || bad_slot_erases ||
        sim.stats.weak_progs) {
        printf("FAIL after %lu cuts: NOR rule broken (dirty %lu, page %lu, busy %lu, slot %u, weak %lu)\n", st.cuts,
               (unsigned long)sim.stats.dirty_progs, (unsigned long)sim.stats.violations,
               (unsigned long)sim.stats.busy_violations, bad_slot_erases, (unsigned long)sim.stats.weak_progs);
        exit(1);
    }
}

static bool verify_all(bool after_cut)
{
    static uint8_t b[HDD_NOR_SECTOR], e[HDD_NOR_SECTOR];
    for (uint32_t i = 0; i < WS; i++) {
        if (hdd_nor_read(&hn, ws_home[i] * 8u, 8u, b) != HDD_NOR_OK) {
            if (!sim_nor_powered(&sim))
                return false; /* the armed cut hit the recovery run by this read: checked after the reboot */
            fail("read failed", ws_home[i]);
        }
        expected(i, e);
        if (memcmp(b, e, sizeof b) == 0) {
            if (after_cut && (int)i == inflight)
                st.match_old++;
            continue;
        }
        if (after_cut && (int)i == inflight && memcmp(b, inflight_data, sizeof b) == 0) {
            memcpy(committed[i], b, sizeof b);
            written[i] = true;
            st.match_new++;
            continue;
        }
        fail(after_cut && (int)i == inflight ? "home of the cut job neither old nor new" : "home changed", ws_home[i]);
    }
    inflight = -1;
    return true;
}

/* An operation failed. Power gone: true (the caller returns, the cut is handled by main). Else it must be the
 * injected error: the session goes on - without a job, every home is checked right away (the reads run the
 * recovery; the failed job's home is old or new); false. */
static bool on_error(int rc)
{
    if (!sim_nor_powered(&sim))
        return true;
    if (sim.stats.injected == injected_seen)
        fail(rc == HDD_NOR_ERR_TIMEOUT ? "time-out without an injected error" : "error without a cut or injection", 0);
    injected_seen = sim.stats.injected;
    st.errors++;
    if (hdd_nor_busy(&hn))
        return false; /* a failed read during a job: the job goes on */
    if (!verify_all(true))
        return true;
    st.err_settled++;
    return false;
}

/* one step with the one-operation-per-tick check (at most one kind of NOR operation) */
static int step(void)
{
    sim_nor_stats_t a = sim.stats;
    int rc = hdd_nor_step(&hn);
    sim_nor_stats_t c = sim.stats;
    unsigned kinds = (c.erase_starts - a.erase_starts) + (c.polls - a.polls) + (c.progs != a.progs) +
                     (c.reads != a.reads);
    if (kinds > 1u || c.progs - a.progs > HDD_NOR_STEP_PAGES || c.erases != a.erases)
        fail("more than one NOR operation in a step", hn.job_home);
    st.steps++;
    return rc;
}

/* the load until the cut hits; returns when the power is gone */
static void run_load(void)
{
    static uint8_t d[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR], e[HDD_NOR_SECTOR];
    while (sim_nor_powered(&sim)) {
        uint32_t r = rnd() % 100u;
        if (r < idle_pct) {
            unsigned n = 1u + rnd() % 6u;
            for (unsigned j = 0; j < n && sim_nor_powered(&sim); j++) {
                int rc = step();
                st.idle_steps++;
                if (!sim_nor_powered(&sim)) {
                    st.cut_idle++;
                    return;
                }
                if (rc != HDD_NOR_OK && on_error(rc))
                    return;
            }
            continue;
        }
        uint32_t i = rnd() % WS;
        uint32_t kind = rnd() % 100u;
        if (kind < 10u) {
            memset(d, 0xFF, sizeof d);
        } else if (kind < 20u) {
            expected(i, d); /* unchanged */
        } else if (kind < 30u) {
            memset(d, 0xFF, sizeof d);
            unsigned pages = 1u + rnd() % 3u;
            for (unsigned p = 0; p < pages; p++)
                d[(rnd() % 16u) * 256u + rnd() % 256u] = (uint8_t)rnd();
        } else {
            pattern(d);
        }
        if (aim >= 0 && ++aim_steps > 400u) {
            sim_nor_set_power_cut(&sim, 1u + rnd() % MAX_K); /* the phase did not come: an ordinary cut */
            aim = -1;
        }
        int rc = hdd_nor_put_begin(&hn, ws_home[i], d);
        if (rc != HDD_NOR_OK) {
            if (on_error(rc))
                return;
            continue; /* its recovery failed (injected): the load goes on */
        }
        inflight = (int)i;
        memcpy(inflight_data, d, sizeof d);
        st.jobs++;
        bool sync = rnd() % 5u == 0u;
        st.sync_jobs += sync;
        while (hdd_nor_busy(&hn)) {
            uint8_t ph = hn.phase;
            if (aim >= 0 && ph == (uint8_t)aim) {
                /* the operation of this phase, or one of the next two (e.g. the poll after an erase start) */
                sim_nor_set_power_cut(&sim, 1u + rnd() % 2u);
                aim = -1;
            }
            rc = step();
            if (!sim_nor_powered(&sim)) {
                st.cut_in_job[ph < 16u ? ph : 15u]++;
                return;
            }
            if (rc != HDD_NOR_OK) {
                /* the job ended with the injected error; on_error checked every home (inflight old or new) */
                if (on_error(rc))
                    return;
                break;
            }
            if (!sync && rnd() % 8u == 0u) {
                uint32_t q = rnd() % WS;
                if (hdd_nor_read(&hn, ws_home[q] * 8u, 8u, b) != HDD_NOR_OK) {
                    if (on_error(HDD_NOR_ERR_READ))
                        return;
                    continue;
                }
                st.reads++;
                if ((int)q == inflight)
                    memcpy(e, inflight_data, sizeof e);
                else
                    expected(q, e);
                if (memcmp(b, e, sizeof b) != 0)
                    fail("read during a job: wrong content", ws_home[q]);
            }
        }
        if (inflight == (int)i) { /* completed (a failed job was settled by on_error, inflight -1) */
            memcpy(committed[i], d, sizeof d);
            written[i] = true;
            inflight = -1;
        }
    }
}

/* the whole-chip erase with cuts at random operations, repeated until it completes; then a new epoch on the
 * erased chip */
static void erase_all_epoch(void)
{
    st.ea_runs++;
    for (;;) {
        sim_nor_set_power_cut(&sim, rnd() % 3u ? 1u + rnd() % ea_cut_range : 0u);
        if (hdd_nor_erase_all_begin(&hn) != HDD_NOR_OK)
            fail("erase_all_begin refused", 0);
        bool first_op = false; /* the cut hit the first operation (sector 0): the old store may survive */
        while (hdd_nor_busy(&hn) && sim_nor_powered(&sim)) {
            first_op = hn.phase == HDD_NOR_PH_EA_ERASE && hn.job_idx == 0u;
            if (step() != HDD_NOR_OK && sim_nor_powered(&sim))
                fail("erase-all step failed without a cut", 0);
        }
        sim_nor_set_power_cut(&sim, 0u);
        if (sim_nor_powered(&sim))
            break;
        st.ea_cuts++;
        check_sim();
        sim_nor_power_on(&sim);
        if (hdd_nor_open_layout(&hn, &wrap, &lay) != HDD_NOR_OK)
            fail("open after an erase-all cut failed", 0);
        if (hn.state == HDD_NOR_READY && first_op) {
            /* the cut hit the first operation and left the old header: the old store, intact (it may itself be the
             * result of an earlier erase-all, i.e. fully_erased) */
            st.ea_old_store++;
            verify_all(false);
        } else if (hn.state == HDD_NOR_READY && hn.fully_erased) {
            break; /* the cut done field came out with a 0 bit: complete */
        } else if (hn.state == HDD_NOR_READY) {
            fail("erase-all cut: an old store although the first operation had completed", 0);
        } else if (hn.state == HDD_NOR_EA_PENDING) {
            /* the guest writes on - an EA_PENDING store is a read-only empty disk: every write and an
             * upload are refused (write protect) without any NOR operation; then the loop resumes the erase-all (as
             * the setup would) */
            static uint8_t d[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
            uint32_t ops = sim.stats.ops;
            for (unsigned j = 0; j < 4u; j++) {
                uint32_t i = rnd() % WS;
                pattern(d);
                if (hdd_nor_put_begin(&hn, ws_home[i], d) != HDD_NOR_ERR_WPROT)
                    fail("EA_PENDING: a write was not refused", ws_home[i]);
                if (hdd_nor_read(&hn, ws_home[i] * 8u, 8u, b) != HDD_NOR_OK || b[0] != 0x00u || b[4095] != 0x00u)
                    fail("EA_PENDING: a read did not give 00h", ws_home[i]);
            }
            if (hdd_nor_upload_begin(&hn) != HDD_NOR_ERR_WPROT || sim.stats.ops != ops)
                fail("EA_PENDING: upload not refused or the NOR was touched", 0);
            st.ea_refused++;
        } else if (hn.state == HDD_NOR_BLANK && (rnd() & 1u)) {
            /* BLANK (sector 0 or the marker cut): the guest writes on, a normal format follows; unwritten homes then
             * read the raw chip content of now (a BLANK left by a half-done erase-all would show up as weak
             * programs) */
            st.ea_left_pending++;
            epoch_init();
            idle_pct = (rnd() & 1u) ? 25u : 0u;
            epoch_start = false;
            st.epochs++;
            return;
        } else if (hn.state != HDD_NOR_BLANK && hn.state != HDD_NOR_EA_PENDING) {
            fail("erase-all cut: neither the old store, BLANK nor EA_PENDING", 0);
        }
    }
    if (hn.state != HDD_NOR_READY || !hn.fully_erased)
        fail("erase-all did not end READY + fully erased", 0);
    for (uint32_t a = HDD_NOR_SECTOR; a < chip; a++)
        if (mem[a] != 0xFFu)
            fail("erase-all left a byte not erased", a / HDD_NOR_SECTOR);
    if (hdd_nor_open_layout(&hn, &wrap, &lay) != HDD_NOR_OK || !hn.fully_erased)
        fail("reopen after erase-all", 0);
    epoch_init();
    idle_pct = (rnd() & 1u) ? 25u : 0u;
    epoch_start = false;
    st.epochs++;
}

int hdd_powercut_cache_main(int argc, char **argv);

int main(int argc, char **argv)
{
    for (int a = 1; a < argc; a++)
        if (strcmp(argv[a], "--cache") == 0 || strcmp(argv[a], "--measure") == 0)
            return hdd_powercut_cache_main(argc, argv);
    unsigned long cuts = 5000;
    uint32_t seed = 1;
    for (int a = 1; a < argc; a++) {
        if (strcmp(argv[a], "--cuts") == 0 && a + 1 < argc)
            cuts = strtoul(argv[++a], NULL, 0);
        else if (strcmp(argv[a], "--seed") == 0 && a + 1 < argc)
            seed = (uint32_t)strtoul(argv[++a], NULL, 0);
        else if (strcmp(argv[a], "--layout") == 0 && a + 1 < argc && strcmp(argv[a + 1], "c4") == 0)
            a++;
        else if (strcmp(argv[a], "--layout") == 0 && a + 1 < argc && strcmp(argv[a + 1], "b720") == 0) {
            lay_b = true;
            a++;
        } else {
            printf("usage: hdd_powercut [--cuts N] [--seed S] [--layout c4|b720]\n");
            return 2;
        }
    }
    if (lay_b) {
        hdd_nor_layout_floppy720(&lay);
        fmt_cut_range = 200u; /* 192 erases + header */
        ea_cut_range = 200u;  /* sector 0, marker, 191 sectors, done field */
    } else {
        hdd_nor_layout_nor(CODE, &lay);
        fmt_cut_range = 40u;  /* 33 erases + header (the U3 values) */
        ea_cut_range = 85u;
    }
    chip = lay.g.chip_size;
    rng_state = seed ? seed : 1u;
    mem = malloc(chip);
    committed = malloc(WS * sizeof *committed);
    initial = malloc(WS * sizeof *initial);
    init_chip = malloc(chip);
    weak_map = malloc(SIM_NOR_WEAK_MAP_BYTES(chip));
    if (!mem || !committed || !initial || !init_chip || !weak_map)
        return 2;
    hdd_nor_geom_t g = lay.g;
    /* working set: the formatted area (homes 0..15), its neighbours, and homes spread over the chip */
    for (uint32_t i = 0; i < WS; i++)
        ws_home[i] = i < 20u ? i : 20u + (i - 20u) * (g.homes - 21u) / (WS - 20u);
    if (!sim_nor_init(&sim, mem, chip, false))
        return 2;
    sim_nor_set_sync_erase(&sim, lay_b); /* B: the program flash adapter erases synchronously */
    inner = sim_nor_port(&sim);
    sim_nor_set_weak_map(&sim, weak_map);
    wrap = (ru_nor_t){chip, w_read, w_prog, w_erase, w_sync, w_erase_start, w_busy};
    clock_t t0 = clock();
    new_chip();
    if (hdd_nor_open_layout(&hn, &wrap, &lay) != HDD_NOR_OK || hn.state != HDD_NOR_BLANK)
        fail("open of a foreign chip", 0);
    while (st.cuts < cuts) {
        sim_nor_seed(&sim, rnd());
        /* the first cut of an epoch often early, inside the operations of the formatting (C: 34, B: 193) */
        uint32_t k = epoch_start && (rnd() & 1u) ? 1u + rnd() % fmt_cut_range : 1u + rnd() % MAX_K;
        epoch_start = false;
        sim_nor_set_power_cut(&sim, k);
        /* every fourth cycle aimed at a phase (the rare ones: formatting, record sector switch, record, done) */
        if (rnd() % 4u == 0u) {
            static const uint8_t rare[] = {HDD_NOR_PH_FMT_ERASE, HDD_NOR_PH_FMT_HDR, HDD_NOR_PH_SW_ERASE,
                                           HDD_NOR_PH_SW_EPOCH, HDD_NOR_PH_SLOT_ERASE, HDD_NOR_PH_REC,
                                           HDD_NOR_PH_HOME_ERASE, HDD_NOR_PH_DONE};
            /* the formatting phases only exist while the store is blank */
            aim = hn.state == HDD_NOR_BLANK ? rare[rnd() % sizeof rare] : rare[2u + rnd() % (sizeof rare - 2u)];
            aim_steps = 0;
            sim_nor_set_power_cut(&sim, 0u);
        }
        /* about every third cycle an error without a power cut (fires once) */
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
        injected_seen = sim.stats.injected;
        aim = -1;
        st.cuts++;
        add_stats();
        check_sim();
        sim_nor_power_on(&sim);
        /* cuts during the recovery: up to three times */
        for (int t = 0; t < 3 && rnd() % 3u == 0u; t++) {
            sim_nor_set_power_cut(&sim, 1u + rnd() % 40u);
            (void)hdd_nor_open_layout(&hn, &wrap, &lay);
            add_stats();
            bool cut = !sim_nor_powered(&sim);
            sim_nor_power_on(&sim);
            if (!cut)
                break;
            st.rec_cuts++;
        }
        sim_nor_set_power_cut(&sim, 0u);
        /* sometimes an error during this open (read or write of the recovery): reads must complete it later */
        if (rnd() % 6u == 0u) {
            if (rnd() & 1u)
                sim_nor_set_fail_read(&sim, 1u + rnd() % 40u);
            else
                sim_nor_set_fail(&sim, 1u + rnd() % 20u);
        }
        int orc = hdd_nor_open_layout(&hn, &wrap, &lay);
        sim_nor_set_fail(&sim, 0u);
        sim_nor_set_fail_read(&sim, 0u);
        injected_seen = sim.stats.injected;
        if (orc != HDD_NOR_OK) {
            st.open_errors++;
            if (hn.state != HDD_NOR_READY && hdd_nor_open_layout(&hn, &wrap, &lay) != HDD_NOR_OK)
                fail("open after the cut failed twice", 0); /* the header read itself failed: open again */
        }
        if (hn.state != HDD_NOR_READY && hn.state != HDD_NOR_BLANK && hn.state != HDD_NOR_EA_PENDING)
            fail("store neither READY, BLANK nor EA_PENDING after a cut", 0);
        if (!verify_all(true))
            fail("power gone without a cut armed", 0);
        check_sim();
        if (st.cuts % CHIP_EPOCH == 0u) {
            add_stats();
            check_outside_ws();
            if (rnd() % 4u == 0u) {
                erase_all_epoch();
            } else {
                new_chip();
                if (hdd_nor_open_layout(&hn, &wrap, &lay) != HDD_NOR_OK || hn.state != HDD_NOR_BLANK)
                    fail("open of a foreign chip", 0);
            }
        }
    }
    add_stats();
    double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    printf("hdd_powercut%s: %lu cuts (+%lu during recovery), seed %lu, %lu chip epochs, %.1f s\n",
           lay_b ? " --layout b720" : "", st.cuts, st.rec_cuts, (unsigned long)seed, st.epochs, secs);
    printf("  jobs %lu (%lu synchronous), steps %lu, idle steps %lu, reads during jobs %lu\n", st.jobs, st.sync_jobs,
           st.steps, st.idle_steps, st.reads);
    printf("  completed: direct %lu, copy %lu, skipped %lu; formats %lu, record switches %lu, pre-erases %lu, "
           "slot erases %lu\n", st.direct, st.copy, st.skipped, st.formats, st.switches, st.pre_erases,
           st.slot_erases);
    printf("  recovered records %lu; cut/failed job home afterwards: old %lu, new %lu\n", st.recovered,
           st.match_old, st.match_new);
    printf("  injected errors %lu (settled in session %lu), failed opens %lu; erase-all runs %lu (cuts %lu, old store "
           "kept %lu, BLANK left to the guest %lu, EA_PENDING writes refused %lu); outside-working-set checks %lu; "
           "weak programs %lu\n", st.errors, st.err_settled, st.open_errors, st.ea_runs, st.ea_cuts, st.ea_old_store,
           st.ea_left_pending, st.ea_refused, st.ws_checks, (unsigned long)sim.stats.weak_progs);
    static const char *const names[16] = {"idle", "fmt-erase", "fmt-hdr", "compare", "sw-erase", "sw-epoch",
                                          "slot-erase", "slot-prog", "record", "home-erase", "home-prog", "done",
                                          "ea-erase", "ea-marker", "ea-done", "fmt-check"};
    printf("  cuts by phase:");
    for (unsigned i = 0; i < 16u; i++)
        if (st.cut_in_job[i])
            printf(" %s %lu", names[i], st.cut_in_job[i]);
    printf(", idle %lu\n", st.cut_idle);
    printf("OK\n");
    return 0;
}
