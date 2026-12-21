/* hdd_cache.h - the write-back sector cache of the hard disk C: in the NOR and its blockdev_t (U3 Task 3b). Cache/sync
 * pattern: set-associative LRU over a storage callback, 1 s idle / 5 s / high mark, a failed page stays dirty and the
 * pass goes on; lines of a whole NOR sector, the step machine, the victim path and the pinned line are new here.
 * Host-testable C11 over hdd_nor.h, no globals.
 *
 * Lines: one line = one home = one 4 KB NOR sector = 8 DOS sectors (HDD_CACHE_LINE). The line data lives behind a
 * storage callback (hdd_cache_store_t: board PSRAM 700000h-7FFFFFh, 256 lines; host/tests RAM, hdd_cache_store_ram)
 * addressed in DOS sectors ("slot" = line * 8 + k). Bookkeeping in SRAM: per line the home (tag), a "present" and a
 * "dirty" mask of its 8 DOS sectors and the LRU age (5 bytes per line). Sets: lines / 4 (64 for 256 lines), set =
 * home mod sets, 4 ways, LRU inside the set.
 *   - read hit: from the line. Read miss: the missing sectors of the home come from the NOR (hdd_nor_read, sector by
 *     sector into a 512-byte scratch - no 4 KB buffer) into a line: the line of the home if it exists (partly present
 *     after writes), else a free way or the least recently used clean way. If the set holds only dirty (or the pinned)
 *     lines, the read is served from the NOR without caching it. A read never writes anything back.
 *   - write: into the home's line (allocated as above without any NOR read; only the written sector becomes
 *     present). The sync completes the missing sectors from the NOR when it assembles the line.
 *   - Admission: a write call is checked at its entry, before anything is written: every home needs
 *     its line or a way, and a call that makes a line newly dirty needs fewer than HDD_CACHE_DIRTY_CAP dirty lines
 *     (an admitted call may go past the cap by its own homes, at most 33). Refused calls return HDD_CACHE_RETRY (the
 *     cap also forces a pass), HDD_CACHE_ERR_CTRL (20h) while an erase is stuck, or HDD_CACHE_ERR_WRITE
 *     (CCh) after a failed victim write-back / at the cap after a failed pass - never an endless RETRY.
 *   - Victim path: if a write needs a way in a set whose 4 ways are all dirty (or pinned), nothing is
 *     written back inside the call. The set is marked urgent and the call returns HDD_CACHE_RETRY. The steps of
 *     hdd_cache_tick write back the least recently used dirty line of every urgent set first (one NOR operation per
 *     step, like every other line), and the caller repeats the call - the BIOS (bios_hdd) loops like its INT
 *     16h wait (live CF, STI/HLT), so the main loop and the key gate keep running. A call of up to 256 sectors touches
 *     at most 33 homes in different sets (sets >= 64), so the repeat always succeeds after at most one write-back per
 *     set. An urgent bit whose set has a free or clean way by the time it is served is dropped (no extra
 *     write-back). Without the loop a caller sees HDD_CACHE_RETRY as an error.
 *   - A write that the store refuses is never cached: EA_PENDING (an interrupted erase-all) and an
 *     incomplete upload give BLOCKDEV_ERR_WRITE_PROTECTED (03h) for the whole call, before anything is written.
 *
 * Synchronisation: a pass writes every dirty line (cursor over the lines) in two rounds - first the lines whose home
 * is erased (DIRECT: the step reads the home; all FFh -> the line is assembled and written), then the rest (COPY or
 * unchanged) - one line at a time through hdd_nor (hdd_nor_put_begin + hdd_nor_step). Assembling builds the new
 * content directly in hdd_nor_put_buf (no second 4 KB buffer): the home from the NOR (only if a sector is missing),
 * overlaid with the present sectors of the line. From assembling to the end of the job the line is "in work" (pinned:
 * never a victim) and its dirty mask is moved to the job; a guest write into it during the job sets its dirty bit
 * again, so it stays dirty for the next pass; a failed job gives the job's bits back (the line stays dirty, the pass
 * goes on with the other lines, the failed line is tried again in the next pass). Lines that become dirty behind the
 * cursor wait for the next pass.
 *   Policy (hdd_cache_tick): a pass starts HDD_CACHE_IDLE_US after the last disk access, at the latest
 *   HDD_CACHE_MAX_DIRTY_US after the first unsynchronised write, with HDD_CACHE_DIRTY_CAP / 2 dirty lines (the cap
 *   is at most the cache size) or at once after hdd_cache_sync_request (a POST, Ctrl+Alt+Del) or a write refused
 *   at the cap. After a pass with errors the next one waits for another idle second. Urgent sets go before the pass.
 *   Whenever no pass runs (also while dirty lines wait), the tick lets hdd_nor pre-erase journal slots and
 *   the other record sector, so the COPY jobs of the next pass find their slot erased.
 *   Header re-check: if the first format's re-check (hdd_nor.h) finds a valid store, the 00h sectors cached while it
 *   looked BLANK are dropped (only dirty sectors stay present); a store that cannot be written then is invalidated.
 *   Each hdd_cache_tick does at most ONE step = at most one NOR operation: an hdd_nor_step (a 4 KB read + compare, a
 *   record, up to 4 page programs, an erase start, or one BUSY poll), the classification read of a home (4 KB), or
 *   assembling a line (at most one 4 KB NOR read, plus up to 4 KB from the cache store) with hdd_nor_put_begin.
 *   While an erase is in flight the step only polls it (assembling and the classification read would wait).
 *
 * Core-0 blocking (U1 rule "< 1 s"; datasheet maxima W25Q128: 4 KB erase 20h 400 ms, 64 KB D8h 2 s, page 3 ms):
 *   - hdd_cache_tick: one step: at most 4 page programs (12 ms) or one 4 KB read (+ 4 KB from the store); never a wait
 *     for an erase. Rare error path: the first put_begin after a failed job runs hdd_nor's recovery synchronously
 *     (about 0.85 s at datasheet maxima, hdd_nor.h).
 *   - read (INT 13h): a miss waits for an erase in flight (at most one 4 KB erase: <= 400 ms; D8h erases only run in
 *     erase-all/upload with the machine stopped) and then reads at most 33 homes (about 0.4 ms each); same rare
 *     recovery path as above.
 *   - write: no NOR access at all (the cache store only), or HDD_CACHE_RETRY.
 *   - hdd_cache_flush: blocking without a bound (the whole cache, a format first on a BLANK store) - only with the
 *     machine stopped (restart paths, before an upload/download).
 *
 * A BLANK store reads 00h (hdd_nor) and is formatted by the first job of the first pass (as hdd_nor steps). After
 * the format, never-written sectors beyond the first 64 KB read as the old chip content, except sectors still held
 * clean in the cache (they keep the 00h read before the format; a home written later keeps them as 00h). DOS reads only
 * what it wrote, so this is invisible to it.
 *
 * LED: hdd_cache_unsynced() = dirty lines or a running hdd_nor job (also the line in work, an erase-all) - not
 * the background pre-erases. EA_PENDING is reported by hdd_nor_erase_pending (box), not by the LED.
 */
#ifndef RP2ATU_HDD_CACHE_H
#define RP2ATU_HDD_CACHE_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/blockdev.h"
#include "rp2atu/hdd_nor.h"

#define HDD_CACHE_LINE HDD_NOR_SECTOR          /* 4 KB */
#define HDD_CACHE_SPL HDD_NOR_DOS_PER_HOME     /* DOS sectors per line: 8 */
#define HDD_CACHE_WAYS 4u
#define HDD_CACHE_LINES_MAX 256u               /* 1 MB (PSRAM 700000h-7FFFFFh on the board) */
#define HDD_CACHE_IDLE_US 1000000u             /* a pass after this long without disk access ... */
#define HDD_CACHE_MAX_DIRTY_US 5000000u        /* ... at the latest this long after the first unsynced write ... */
#define HDD_CACHE_DIRTY_CAP 32u                /* hard cap of dirty lines (128 KB; a design choice among
                                                * 16/32/64): a write call that would make a line newly dirty at the
                                                * cap gets HDD_CACHE_RETRY; a pass starts at cap / 2 dirty lines */
#define HDD_CACHE_STUCK_POLLS 3u               /* failed BUSY polls in a row = the erase is stuck */

/* hdd_cache_write: the call needs a way in a set full of dirty lines - let the main loop tick, then repeat the call
 * (not an INT 13h status: above FFh) */
#define HDD_CACHE_RETRY 0x100
/* INT 13h status codes (besides BLOCKDEV_OK, BLOCKDEV_ERR_SECTOR_NOT_FOUND 04h for an LBA range
 * beyond the disk, BLOCKDEV_ERR_WRITE_PROTECTED 03h, BLOCKDEV_ERR_NO_MEDIA 80h for a store without C:) */
#define HDD_CACHE_ERR_READ 0x10   /* NOR read failed */
#define HDD_CACHE_ERR_CTRL 0x20   /* controller failure (BUSY time-out, recovery failed, ...) */
#define HDD_CACHE_ERR_WRITE 0xCC  /* write fault: the write-back a refused write waited for failed */

typedef struct { /* line storage: callbacks so the board can place it in PSRAM, the host in RAM */
    void (*read)(void *ctx, uint32_t slot, uint8_t buf[512]);        /* slot = line * 8 + DOS sector in the line */
    void (*write)(void *ctx, uint32_t slot, const uint8_t buf[512]);
    uint32_t lines;   /* power of two, 4 .. HDD_CACHE_LINES_MAX (board: 256) */
    void *ctx;
} hdd_cache_store_t;

typedef struct {
    uint32_t hits, misses;        /* DOS sectors of reads and writes found / not found in a line */
    uint32_t nor_sector_reads;    /* DOS sectors read from the NOR (read misses, assembling, uncached reads) */
    uint32_t uncached_reads;      /* read sectors not cached (their set full of dirty lines) */
    uint32_t lines_written;       /* jobs completed (DIRECT + COPY + unchanged) */
    uint32_t sectors_written;     /* DOS sectors of the dirty masks of completed jobs */
    uint32_t direct, copy, skipped; /* by path (hdd_nor's counters since the cache was set up) */
    uint32_t erases;              /* NOR erases started (hdd_nor) */
    uint32_t passes, steps;       /* completed passes; ticks that did a step */
    uint32_t classify_reads;      /* first-round reads of a home that was not erased */
    uint32_t victims;             /* write-backs of urgent sets */
    uint32_t retries;             /* write calls answered HDD_CACHE_RETRY (a full set or the cap) */
    uint32_t cap_waits;           /* ... of them because of HDD_CACHE_DIRTY_CAP */
    uint32_t cap_faults;          /* write calls answered CCh at the cap after a failed pass */
    uint32_t refused;             /* write calls refused with 03h (EA_PENDING, upload incomplete) */
    uint32_t job_errors;          /* failed jobs (the line stayed dirty) */
    uint32_t step_max_us;         /* longest hdd_cache_tick (with a clock, hdd_cache_set_clock) */
    uint32_t wait_max_us;         /* longest NOR access of a guest read (incl. the wait for an erase in flight) */
    uint32_t dirty;               /* dirty lines now (filled in by hdd_cache_stats) */
    bool unsynced;                /* = hdd_cache_unsynced */
} hdd_cache_stats_t;

typedef struct {
    hdd_nor_t *hn;
    hdd_cache_store_t store;
    uint32_t sets;
    uint16_t tag[HDD_CACHE_LINES_MAX];     /* home of the line, HDD_CACHE_NO_TAG = free */
    uint8_t present[HDD_CACHE_LINES_MAX];  /* bit k: DOS sector k of the home is in the line */
    uint8_t dirty[HDD_CACHE_LINES_MAX];    /* bit k: ... and not yet written back */
    uint8_t age[HDD_CACHE_LINES_MAX];      /* LRU age in the set (0 = most recent; a permutation of 0..3) */
    uint32_t n_dirty;                      /* lines with dirty bits */
    int work;                              /* line in work (pinned), -1 none */
    uint8_t work_mask;                     /* its dirty bits taken by the job */
    bool work_urgent;                      /* the job is a victim write-back */
    uint64_t urgent;                       /* bit s: set s needs a way (hdd_cache_write refused with RETRY) */
    int victim_err;                        /* a failed victim write-back, reported by the next refused write */
    /* policy */
    uint64_t now, last_access, dirty_since;
    bool syncing;                          /* a pass is in progress */
    bool forced;                           /* hdd_cache_sync_request: start without waiting */
    bool stuck;                            /* the erase in flight timed out / its polls keep failing */
    uint8_t poll_fails;                    /* failed BUSY polls in a row */
    uint32_t rescued_seen;                 /* hdd_nor st.hdr_rescued handled */
    uint8_t round;                         /* 0: DIRECT round, 1: the rest */
    uint32_t cursor;
    int pass_err;                          /* first error of the pass */
    int last_pass_err;                     /* ... of the last completed pass (0 = clean) */
    int job_err;                           /* the last failed job's error */
    uint8_t failed[HDD_CACHE_LINES_MAX / 8u]; /* lines whose job failed in this pass (skipped until the next) */
    uint32_t base_direct, base_copy, base_skipped, base_erases; /* hdd_nor's counters at setup */
    uint32_t (*clock)(void *ctx);          /* optional microsecond clock for the step/wait maxima */
    void *clock_ctx;
    hdd_cache_stats_t st;
    uint8_t scratch[512];
} hdd_cache_t;

#define HDD_CACHE_NO_TAG 0xFFFFu

/* Sets up hc over the opened store hn (hdd_nor_open done; kept by the caller) and the line storage (copied). false on
 * a bad store (lines not a power of two in 4..HDD_CACHE_LINES_MAX, callbacks missing). The cache starts empty. */
bool hdd_cache_init(hdd_cache_t *hc, hdd_nor_t *hn, const hdd_cache_store_t *store);
/* Optional microsecond clock (board: time_us_32) for hdd_cache_stats_t.step_max_us / wait_max_us. */
void hdd_cache_set_clock(hdd_cache_t *hc, uint32_t (*now_us)(void *ctx), void *ctx);

/* DOS sectors of C: through the cache. 0, BLOCKDEV_ERR_SECTOR_NOT_FOUND, BLOCKDEV_ERR_NO_MEDIA (store without C:),
 * HDD_CACHE_ERR_READ / HDD_CACHE_ERR_CTRL (read), BLOCKDEV_ERR_WRITE_PROTECTED / HDD_CACHE_RETRY /
 * HDD_CACHE_ERR_WRITE (write). n = 0 is a no-op. */
int hdd_cache_read(hdd_cache_t *hc, uint32_t lba, uint32_t n, uint8_t *buf);
int hdd_cache_write(hdd_cache_t *hc, uint32_t lba, uint32_t n, const uint8_t *buf);

/* Main loop (core 0), once per round: the policy and at most one step (one NOR operation). */
void hdd_cache_tick(hdd_cache_t *hc, uint64_t now_us);
/* POST, Ctrl+Alt+Del: start a pass at the next tick without the idle condition (not blocking). */
void hdd_cache_sync_request(hdd_cache_t *hc);
/* Blocking: finishes the running job and writes every dirty line (machine stopped: restart, before a transfer).
 * 0, or the first error (the failed lines stay dirty); an erase that never ends (hdd_nor's HDD_NOR_WAIT_US time-out)
 * ends it with HDD_CACHE_ERR_CTRL. Duration: no bound - measured about 51 s for 256 dirty lines that
 * all take the COPY path at the measured board times, about 232 s at datasheet maxima; one DIRECT line about 15 ms. */
int hdd_cache_flush(hdd_cache_t *hc);
/* Drops every line, also dirty ones (after an upload or an erase-all, which replace C:). A running job is left to
 * hdd_nor (finish it first with hdd_cache_flush if its line matters). */
void hdd_cache_invalidate(hdd_cache_t *hc);
/* Dirty lines or a running job (LED "unsaved"). */
bool hdd_cache_unsynced(const hdd_cache_t *hc);
void hdd_cache_stats(const hdd_cache_t *hc, hdd_cache_stats_t *s);

/* U5 task 4: sync progress for a caller that drives a sync by hdd_cache_sync_request + the main loop's
 * ticks (usb_export): completed passes, the error of the last completed pass, lines left (dirty + a running job), an
 * erase that never ends (stuck: no pass will complete), hdd_cache_unsynced. */
typedef struct {
    uint32_t passes;
    int last_err;
    uint32_t left;
    bool stuck;
    bool unsynced;
} hdd_cache_sync_t;
void hdd_cache_sync_state(const hdd_cache_t *hc, hdd_cache_sync_t *s);
/* The store holds C: and takes writes (READY, no incomplete upload): true with its size in DOS sectors. */
bool hdd_cache_medium(const hdd_cache_t *hc, uint32_t *sectors, bool *writable);

/* The blockdev_t of C: (geometry from hdd_nor: cyl x heads x spt; write_protected on EA_PENDING or an incomplete
 * upload; no geometry for a store without C:). Its write may return HDD_CACHE_RETRY (see above). */
void hdd_cache_blockdev(hdd_cache_t *hc, blockdev_t *out);

/* Line storage in plain memory (host, tests): mem = lines * 4 KB, owned by the caller. */
void hdd_cache_store_ram(hdd_cache_store_t *s, uint8_t *mem, uint32_t lines);

#endif
