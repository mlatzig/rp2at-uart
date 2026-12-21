/* hdd_cache.c - the write-back sector cache of C: over the NOR store (see rp2atu/hdd_cache.h). Set-associative LRU
 * bookkeeping, write-back policy and error conventions; lines of a NOR sector, the step machine, the victim path
 * and the pinned line (U3 Task 3b). */
#include "rp2atu/hdd_cache.h"

#include <string.h>

#define SEC 512u

/* ---- helpers ---- */

static uint32_t clk(const hdd_cache_t *hc)
{
    return hc->clock ? hc->clock(hc->clock_ctx) : 0u;
}

static bool has_disk(const hdd_cache_t *hc)
{
    uint8_t st = hc->hn->state;
    return st == HDD_NOR_READY || st == HDD_NOR_BLANK || st == HDD_NOR_EA_PENDING;
}

static bool write_refused(const hdd_cache_t *hc)
{
    return hc->hn->state == HDD_NOR_EA_PENDING || hc->hn->upload_incomplete;
}

static uint32_t set_of(const hdd_cache_t *hc, uint32_t home)
{
    return home & (hc->sets - 1u);
}

/* the dirty-line cap (HDD_CACHE_DIRTY_CAP, at most the cache size) */
static uint32_t dirty_cap(const hdd_cache_t *hc)
{
    return hc->store.lines < HDD_CACHE_DIRTY_CAP ? hc->store.lines : HDD_CACHE_DIRTY_CAP;
}

static uint32_t slot(uint32_t line, uint32_t k)
{
    return line * HDD_CACHE_SPL + k;
}

static unsigned popcount8(uint8_t v)
{
    unsigned n = 0;
    for (; v; v &= (uint8_t)(v - 1u))
        n++;
    return n;
}

static bool all_ff(const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if (p[i] != 0xFFu)
            return false;
    return true;
}

static int find_line(const hdd_cache_t *hc, uint32_t home)
{
    uint32_t base = set_of(hc, home) * HDD_CACHE_WAYS;
    for (uint32_t w = 0; w < HDD_CACHE_WAYS; w++)
        if (hc->tag[base + w] == home)
            return (int)(base + w);
    return -1;
}

/* the line becomes the most recently used way of its set (ages stay a permutation of 0..3) */
static void touch(hdd_cache_t *hc, uint32_t line)
{
    uint32_t base = line - line % HDD_CACHE_WAYS;
    uint8_t old = hc->age[line];
    for (uint32_t w = 0; w < HDD_CACHE_WAYS; w++)
        if (base + w != line && hc->age[base + w] < old)
            hc->age[base + w]++;
    hc->age[line] = 0;
}

/* a way for home: free, else the least recently used clean one that is not in work; -1 if none */
static int pick_way(const hdd_cache_t *hc, uint32_t home)
{
    uint32_t base = set_of(hc, home) * HDD_CACHE_WAYS;
    int best = -1;
    for (uint32_t w = 0; w < HDD_CACHE_WAYS; w++) {
        uint32_t l = base + w;
        if (hc->tag[l] == HDD_CACHE_NO_TAG)
            return (int)l;
        if (hc->dirty[l] == 0u && (int)l != hc->work && (best < 0 || hc->age[l] > hc->age[best]))
            best = (int)l;
    }
    return best;
}

static void claim(hdd_cache_t *hc, uint32_t line, uint32_t home)
{
    hc->tag[line] = (uint16_t)home;
    hc->present[line] = 0;
    hc->dirty[line] = 0;
}

static bool unsynced(const hdd_cache_t *hc)
{
    return hc->n_dirty != 0u || hdd_nor_busy(hc->hn);
}

static void set_dirty(hdd_cache_t *hc, uint32_t line, uint8_t bits)
{
    if (hc->dirty[line] == 0u) {
        if (!unsynced(hc))
            hc->dirty_since = hc->now; /* the 5 s window starts with the first unsynced write */
        hc->n_dirty++;
    }
    hc->dirty[line] |= bits;
}

static int map_read_err(int rc)
{
    if (rc == HDD_NOR_ERR_READ)
        return HDD_CACHE_ERR_READ;
    if (rc == HDD_NOR_ERR_ARG)
        return BLOCKDEV_ERR_SECTOR_NOT_FOUND;
    return HDD_CACHE_ERR_CTRL;
}

/* a guest-path NOR read (may wait for an erase in flight): measured for wait_max_us */
static int guest_nor_read(hdd_cache_t *hc, uint32_t lba, uint8_t *buf)
{
    uint32_t t0 = clk(hc);
    int rc = hdd_nor_read(hc->hn, lba, 1u, buf);
    uint32_t dt = clk(hc) - t0;
    if (dt > hc->st.wait_max_us)
        hc->st.wait_max_us = dt;
    hc->st.nor_sector_reads++;
    return rc == HDD_NOR_OK ? 0 : map_read_err(rc);
}

/* ---- set-up ---- */

bool hdd_cache_init(hdd_cache_t *hc, hdd_nor_t *hn, const hdd_cache_store_t *store)
{
    uint32_t n = store->lines;
    if (n < HDD_CACHE_WAYS || n > HDD_CACHE_LINES_MAX || (n & (n - 1u)) != 0u || !store->read || !store->write ||
        !hn)
        return false;
    memset(hc, 0, sizeof *hc);
    hc->hn = hn;
    hc->store = *store;
    hc->sets = n / HDD_CACHE_WAYS;
    for (uint32_t l = 0; l < HDD_CACHE_LINES_MAX; l++) {
        hc->tag[l] = HDD_CACHE_NO_TAG;
        hc->age[l] = (uint8_t)(l % HDD_CACHE_WAYS);
    }
    hc->work = -1;
    hc->base_direct = hn->st.direct;
    hc->base_copy = hn->st.copy;
    hc->base_skipped = hn->st.skipped;
    hc->base_erases = hn->st.erases;
    hc->rescued_seen = hn->st.hdr_rescued;
    return true;
}

void hdd_cache_set_clock(hdd_cache_t *hc, uint32_t (*now_us)(void *ctx), void *ctx)
{
    hc->clock = now_us;
    hc->clock_ctx = ctx;
}

/* ---- guest access ---- */

static bool in_range(const hdd_cache_t *hc, uint32_t lba, uint32_t n)
{
    return (uint64_t)lba + n <= hc->hn->g.sectors;
}

int hdd_cache_read(hdd_cache_t *hc, uint32_t lba, uint32_t n, uint8_t *buf)
{
    if (!has_disk(hc))
        return BLOCKDEV_ERR_NO_MEDIA;
    if (!in_range(hc, lba, n))
        return BLOCKDEV_ERR_SECTOR_NOT_FOUND;
    if (n == 0u)
        return BLOCKDEV_OK;
    hc->last_access = hc->now;
    for (uint32_t i = 0; i < n; i++, buf += SEC) {
        uint32_t s = lba + i, home = s / HDD_CACHE_SPL, k = s % HDD_CACHE_SPL;
        uint8_t bit = (uint8_t)(1u << k);
        int l = find_line(hc, home);
        if (l >= 0 && (hc->present[l] & bit)) {
            hc->st.hits++;
            hc->store.read(hc->store.ctx, slot((uint32_t)l, k), buf);
            touch(hc, (uint32_t)l);
            continue;
        }
        hc->st.misses++;
        if (l < 0) {
            l = pick_way(hc, home);
            if (l >= 0)
                claim(hc, (uint32_t)l, home);
        }
        if (l < 0) { /* the set holds only dirty lines (or the one in work): not cached */
            hc->st.uncached_reads++;
            int rc = guest_nor_read(hc, s, buf);
            if (rc != 0)
                return rc;
            continue;
        }
        /* the missing sectors of the home into the line (the requested one also into buf) */
        for (uint32_t j = 0; j < HDD_CACHE_SPL; j++) {
            if (hc->present[l] & (1u << j))
                continue;
            int rc = guest_nor_read(hc, home * HDD_CACHE_SPL + j, hc->scratch);
            if (rc != 0)
                return rc;
            hc->store.write(hc->store.ctx, slot((uint32_t)l, j), hc->scratch);
            hc->present[l] |= (uint8_t)(1u << j);
            if (j == k)
                memcpy(buf, hc->scratch, SEC);
        }
        touch(hc, (uint32_t)l);
    }
    return BLOCKDEV_OK;
}

int hdd_cache_write(hdd_cache_t *hc, uint32_t lba, uint32_t n, const uint8_t *buf)
{
    if (!has_disk(hc))
        return BLOCKDEV_ERR_NO_MEDIA;
    if (!in_range(hc, lba, n))
        return BLOCKDEV_ERR_SECTOR_NOT_FOUND;
    if (n == 0u)
        return BLOCKDEV_OK;
    if (write_refused(hc)) { /* never cached */
        hc->st.refused++;
        return BLOCKDEV_ERR_WRITE_PROTECTED;
    }
    /* admission at the call entry (nothing written if refused): every home needs its line or a way, and a call that
     * makes a line newly dirty needs the dirty count below the cap (an admitted call may go past it) */
    uint32_t h0 = lba / HDD_CACHE_SPL, h1 = (lba + n - 1u) / HDD_CACHE_SPL;
    bool new_dirty = false;
    uint64_t blocked = 0;
    for (uint32_t h = h0; h <= h1; h++) {
        int l = find_line(hc, h);
        if (l < 0 || hc->dirty[l] == 0u)
            new_dirty = true;
        if (l < 0 && pick_way(hc, h) < 0)
            blocked |= 1ull << set_of(hc, h);
    }
    bool capped = new_dirty && hc->n_dirty >= dirty_cap(hc);
    if (blocked || capped) {
        if (hc->stuck) /* an erase that never ends - no write-back can free anything */
            return HDD_CACHE_ERR_CTRL;
        if (blocked) {
            if (hc->victim_err != 0) {
                hc->victim_err = 0;
                return HDD_CACHE_ERR_WRITE;
            }
            /* the ticks write the set's LRU line back, the caller repeats. Not for a set whose
             * line in work will free a way when its job ends */
            if (hc->work >= 0)
                blocked &= ~(1ull << ((uint32_t)hc->work / HDD_CACHE_WAYS));
            hc->urgent |= blocked;
        } else {
            hc->forced = true; /* the cap: a pass now */
            if (hc->last_pass_err != 0 && !hc->syncing && !hdd_nor_busy(hc->hn)) {
                hc->st.cap_faults++;
                return HDD_CACHE_ERR_WRITE; /* the last pass failed: no endless RETRY (the forced pass tries again) */
            }
            hc->st.cap_waits++;
        }
        hc->st.retries++;
        return HDD_CACHE_RETRY;
    }
    hc->last_access = hc->now;
    for (uint32_t i = 0; i < n; i++, buf += SEC) {
        uint32_t s = lba + i, home = s / HDD_CACHE_SPL, k = s % HDD_CACHE_SPL;
        int l = find_line(hc, home);
        if (l >= 0) {
            hc->st.hits++;
        } else {
            hc->st.misses++;
            l = pick_way(hc, home);
            if (l < 0) { /* no write-back here - the ticks write the set's LRU line, the caller repeats */
                if (hc->stuck) /* as at the admission - no endless RETRY on a stuck erase */
                    return HDD_CACHE_ERR_CTRL;
                if (hc->victim_err != 0) {
                    hc->victim_err = 0;
                    return HDD_CACHE_ERR_WRITE;
                }
                hc->urgent |= 1ull << set_of(hc, home);
                hc->st.retries++;
                return HDD_CACHE_RETRY;
            }
            claim(hc, (uint32_t)l, home);
            hc->urgent &= ~(1ull << set_of(hc, home)); /* the set got its way - the request is done */
        }
        hc->store.write(hc->store.ctx, slot((uint32_t)l, k), buf);
        hc->present[l] |= (uint8_t)(1u << k);
        set_dirty(hc, (uint32_t)l, (uint8_t)(1u << k));
        touch(hc, (uint32_t)l);
    }
    return BLOCKDEV_OK;
}

/* ---- synchronisation ---- */

/* the dirty line of an urgent set to write back first (its LRU dirty line), or -1 (bits of sets without one cleared) */
static int urgent_line(hdd_cache_t *hc)
{
    while (hc->urgent) {
        uint32_t s = 0;
        while (!(hc->urgent & (1ull << s)))
            s++;
        int best = -1;
        bool way_free = false; /* a stale bit (the way was freed meanwhile) - no extra write-back */
        for (uint32_t w = 0; w < HDD_CACHE_WAYS; w++) {
            uint32_t l = s * HDD_CACHE_WAYS + w;
            if (hc->tag[l] == HDD_CACHE_NO_TAG || (hc->dirty[l] == 0u && (int)l != hc->work))
                way_free = true;
            if (hc->dirty[l] && (int)l != hc->work && (best < 0 || hc->age[l] > hc->age[best]))
                best = (int)l;
        }
        hc->urgent &= ~(1ull << s);
        if (best >= 0 && !way_free)
            return best;
    }
    return -1;
}

static void job_end(hdd_cache_t *hc, int rc)
{
    uint32_t l = (uint32_t)hc->work;
    hc->work = -1;
    if (rc == HDD_NOR_OK) {
        hc->st.lines_written++;
        hc->st.sectors_written += popcount8(hc->work_mask);
        if (hc->work_urgent) {
            hc->st.victims++;
            hc->victim_err = 0;
        }
    } else { /* the line keeps its data: dirty again, tried in the next pass */
        hc->st.job_errors++;
        hc->job_err = rc;
        if (hc->tag[l] != HDD_CACHE_NO_TAG) /* not dropped by hdd_cache_invalidate meanwhile */
            set_dirty(hc, l, hc->work_mask);
        hc->failed[l / 8u] |= (uint8_t)(1u << (l % 8u));
        if (hc->pass_err == 0)
            hc->pass_err = rc;
        if (hc->work_urgent)
            hc->victim_err = HDD_CACHE_ERR_WRITE;
    }
    hc->work_mask = 0;
    hc->work_urgent = false;
}

/* Assembles line l in hdd_nor_put_buf (the home from the NOR if a sector is missing - or already there: have_home -,
 * overlaid with the present sectors) and starts its job. One NOR operation at most (the 4 KB read). */
static void start_job(hdd_cache_t *hc, uint32_t l, bool urgent, bool have_home)
{
    hdd_nor_t *hn = hc->hn;
    uint8_t *b = hdd_nor_put_buf(hn);
    uint32_t home = hc->tag[l];
    int rc = HDD_NOR_OK;
    if (!have_home && hc->present[l] != 0xFFu) {
        rc = hdd_nor_read(hn, home * HDD_CACHE_SPL, HDD_CACHE_SPL, b);
        hc->st.nor_sector_reads += HDD_CACHE_SPL;
    }
    for (uint32_t k = 0; rc == HDD_NOR_OK && k < HDD_CACHE_SPL; k++)
        if (hc->present[l] & (1u << k))
            hc->store.read(hc->store.ctx, slot(l, k), b + k * SEC);
    /* the job takes the dirty bits; a guest write during the job sets them again */
    hc->work = (int)l;
    hc->work_mask = hc->dirty[l];
    hc->work_urgent = urgent;
    hc->dirty[l] = 0;
    hc->n_dirty--;
    if (rc == HDD_NOR_OK)
        rc = hdd_nor_put_begin(hn, home, b);
    if (rc != HDD_NOR_OK)
        job_end(hc, rc);
}

static void begin_pass(hdd_cache_t *hc)
{
    hc->syncing = true;
    hc->last_pass_err = 0; /* reported only for a pass that ended */
    hc->forced = false;
    hc->round = hc->hn->state == HDD_NOR_BLANK ? 1u : 0u; /* BLANK reads 00h: nothing is DIRECT before the format */
    hc->cursor = 0;
    hc->pass_err = 0;
    memset(hc->failed, 0, sizeof hc->failed);
}

static void end_pass(hdd_cache_t *hc)
{
    hc->syncing = false;
    hc->st.passes++;
    hc->last_pass_err = hc->pass_err;
    if (hc->pass_err != 0) /* failed: the next pass waits for another idle second (no busy retrying) */
        hc->last_access = hc->now;
    if (hc->n_dirty != 0u) /* written during the pass, or failed: a new window */
        hc->dirty_since = hc->now;
}

/* the next step of the pass (cursor), false if the pass ended without a step */
static bool pass_step(hdd_cache_t *hc)
{
    hdd_nor_t *hn = hc->hn;
    for (;;) {
        if (hc->cursor >= hc->store.lines) {
            if (hc->round == 0u) {
                hc->round = 1u;
                hc->cursor = 0;
                continue;
            }
            end_pass(hc);
            return false;
        }
        uint32_t l = hc->cursor++;
        if (hc->dirty[l] == 0u || (int)l == hc->work || (hc->failed[l / 8u] & (1u << (l % 8u))))
            continue;
        if (hc->round == 0u) {
            /* DIRECT first - a home that reads all FFh is written in this round, the rest in the next */
            uint8_t *b = hdd_nor_put_buf(hn);
            int rc = hdd_nor_read(hn, (uint32_t)hc->tag[l] * HDD_CACHE_SPL, HDD_CACHE_SPL, b);
            hc->st.nor_sector_reads += HDD_CACHE_SPL;
            if (rc != HDD_NOR_OK) {
                if (hc->pass_err == 0)
                    hc->pass_err = map_read_err(rc);
                return true;
            }
            if (!all_ff(b, HDD_CACHE_LINE)) {
                hc->st.classify_reads++;
                return true;
            }
            start_job(hc, l, false, true);
            return true;
        }
        start_job(hc, l, false, false);
        return true;
    }
}

void hdd_cache_invalidate(hdd_cache_t *hc);

/* the header re-check of the first format (hdd_nor) found a valid store - the 00h sectors read while it
 * looked BLANK are not its content: keep only the guest's dirty sectors (the rest comes from the NOR again); a store
 * that cannot be written now (INCOMPATIBLE, EA_PENDING) drops everything */
static void after_rescue(hdd_cache_t *hc)
{
    if (hc->hn->state != HDD_NOR_READY) {
        hdd_cache_invalidate(hc);
        return;
    }
    for (uint32_t l = 0; l < hc->store.lines; l++) {
        hc->present[l] = hc->dirty[l];
        if (hc->dirty[l] == 0u && (int)l != hc->work)
            hc->tag[l] = HDD_CACHE_NO_TAG;
    }
}

/* One step: true if it did something (at most one NOR operation). flush: no policy, no pre-erases. */
static bool do_step(hdd_cache_t *hc, bool flush)
{
    hdd_nor_t *hn = hc->hn;
    if (hdd_nor_busy(hn) || hdd_nor_erasing(hn)) {
        int rc = hdd_nor_step(hn);
        if (hc->work >= 0 && !hdd_nor_busy(hn))
            job_end(hc, rc);
        /* an erase whose BUSY poll failed or timed out stays in flight (hdd_nor): stuck after the time-out or
         * HDD_CACHE_STUCK_POLLS failed polls in a row (a single failed status read is not) */
        if (rc != HDD_NOR_OK && hdd_nor_erasing(hn)) {
            if (rc == HDD_NOR_ERR_TIMEOUT || ++hc->poll_fails >= HDD_CACHE_STUCK_POLLS)
                hc->stuck = true;
        } else {
            hc->poll_fails = 0;
            hc->stuck = false;
        }
        if (hn->st.hdr_rescued != hc->rescued_seen) {
            hc->rescued_seen = hn->st.hdr_rescued;
            after_rescue(hc);
        }
        return true;
    }
    if (hc->work >= 0) /* the job ended outside a step (cannot happen; defensive) */
        job_end(hc, HDD_NOR_OK);
    if (hn->state != HDD_NOR_READY && hn->state != HDD_NOR_BLANK) {
        hc->syncing = false; /* nothing can be written (EA_PENDING, no C:) */
        hc->urgent = 0;
        return false;
    }
    int u = urgent_line(hc);
    if (u >= 0) {
        start_job(hc, (uint32_t)u, true, false);
        return true;
    }
    if (!hc->syncing) {
        if (flush)
            return false; /* hdd_cache_flush runs exactly one pass */
        bool start = hc->n_dirty != 0u &&
                     (hc->forced || hc->now - hc->last_access >= HDD_CACHE_IDLE_US ||
                      hc->now - hc->dirty_since >= HDD_CACHE_MAX_DIRTY_US ||
                      (hc->n_dirty >= dirty_cap(hc) / 2u && hc->last_pass_err == 0));
        if (!start) {
            if (hc->n_dirty == 0u)
                hc->forced = false;
            /* pre-erase journal slots (and the other record sector) whenever no pass runs - also while
             * dirty lines wait - so the COPY jobs of the next pass find their slot erased */
            if (hdd_nor_idle_work(hn)) {
                hdd_nor_step(hn);
                return true;
            }
            return false;
        }
        begin_pass(hc);
    }
    return pass_step(hc);
}

void hdd_cache_tick(hdd_cache_t *hc, uint64_t now_us)
{
    hc->now = now_us;
    uint32_t t0 = clk(hc);
    if (do_step(hc, false)) {
        hc->st.steps++;
        uint32_t dt = clk(hc) - t0;
        if (dt > hc->st.step_max_us)
            hc->st.step_max_us = dt;
    }
}

void hdd_cache_sync_request(hdd_cache_t *hc)
{
    hc->forced = true;
}

int hdd_cache_flush(hdd_cache_t *hc)
{
    uint32_t errors = hc->st.job_errors;
    /* the running job (and an erase in flight) first */
    hc->stuck = false;
    while ((hdd_nor_busy(hc->hn) || hdd_nor_erasing(hc->hn)) && !hc->stuck)
        do_step(hc, true);
    /* then one whole pass over every dirty line (urgent sets first); a failed line is tried once */
    if (!hc->stuck) {
        begin_pass(hc);
        while (do_step(hc, true) && !hc->stuck) {
        }
    }
    hc->syncing = false;
    hc->forced = false;
    if (hc->stuck) /* BUSY never cleared (time-out) or the status read failed: give up, the lines stay dirty */
        return HDD_CACHE_ERR_CTRL;
    if (hc->last_pass_err != 0)
        return hc->last_pass_err;
    return hc->st.job_errors != errors ? hc->job_err : 0;
}

void hdd_cache_invalidate(hdd_cache_t *hc)
{
    for (uint32_t l = 0; l < HDD_CACHE_LINES_MAX; l++) {
        hc->tag[l] = HDD_CACHE_NO_TAG;
        hc->present[l] = 0;
        hc->dirty[l] = 0;
    }
    hc->n_dirty = 0;
    hc->work = -1;
    hc->work_mask = 0;
    hc->work_urgent = false;
    hc->urgent = 0;
    hc->victim_err = 0;
    hc->syncing = false;
    hc->forced = false;
    hc->last_pass_err = 0;
}

bool hdd_cache_unsynced(const hdd_cache_t *hc)
{
    return unsynced(hc);
}

void hdd_cache_sync_state(const hdd_cache_t *hc, hdd_cache_sync_t *s)
{
    s->passes = hc->st.passes;
    s->last_err = hc->last_pass_err;
    s->left = hc->n_dirty + (hdd_nor_busy(hc->hn) ? 1u : 0u);
    s->stuck = hc->stuck;
    s->unsynced = unsynced(hc);
}

bool hdd_cache_medium(const hdd_cache_t *hc, uint32_t *sectors, bool *writable)
{
    const hdd_nor_t *hn = hc != NULL ? hc->hn : NULL;
    bool ok = hn != NULL && hn->state == HDD_NOR_READY && hn->g.sectors != 0u;
    *sectors = ok ? hn->g.sectors : 0u;
    *writable = ok && !hn->upload_incomplete;
    return ok;
}

void hdd_cache_stats(const hdd_cache_t *hc, hdd_cache_stats_t *s)
{
    *s = hc->st;
    s->direct = hc->hn->st.direct - hc->base_direct;
    s->copy = hc->hn->st.copy - hc->base_copy;
    s->skipped = hc->hn->st.skipped - hc->base_skipped;
    s->erases = hc->hn->st.erases - hc->base_erases;
    s->dirty = hc->n_dirty;
    s->unsynced = unsynced(hc);
}

/* ---- blockdev_t ---- */

static int bd_read(void *ctx, uint32_t lba, uint32_t n, uint8_t *buf)
{
    return hdd_cache_read(ctx, lba, n, buf);
}

static int bd_write(void *ctx, uint32_t lba, uint32_t n, const uint8_t *buf)
{
    return hdd_cache_write(ctx, lba, n, buf);
}

static bool bd_geometry(void *ctx, uint16_t *cyl, uint8_t *heads, uint8_t *spt, bool *write_protected)
{
    const hdd_cache_t *hc = ctx;
    if (!has_disk(hc))
        return false;
    *cyl = hc->hn->g.cyl;
    *heads = hc->hn->g.heads;
    *spt = hc->hn->g.spt;
    *write_protected = write_refused(hc);
    return true;
}

static bool bd_take_changed(void *ctx)
{
    (void)ctx;
    return false; /* a fixed disk */
}

void hdd_cache_blockdev(hdd_cache_t *hc, blockdev_t *out)
{
    out->read = bd_read;
    out->write = bd_write;
    out->geometry = bd_geometry;
    out->take_changed = bd_take_changed;
    out->ctx = hc;
    out->format_track = NULL;
}

/* ---- RAM line storage ---- */

static void ram_read(void *ctx, uint32_t s, uint8_t buf[512])
{
    memcpy(buf, (const uint8_t *)ctx + (size_t)s * SEC, SEC);
}

static void ram_write(void *ctx, uint32_t s, const uint8_t buf[512])
{
    memcpy((uint8_t *)ctx + (size_t)s * SEC, buf, SEC);
}

void hdd_cache_store_ram(hdd_cache_store_t *s, uint8_t *mem, uint32_t lines)
{
    s->read = ram_read;
    s->write = ram_write;
    s->lines = lines;
    s->ctx = mem;
}
