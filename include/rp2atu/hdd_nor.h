/* hdd_nor.h - the hard disk C: in the NOR flash (U3 Task 3a): direct sector mapping plus a small journal, so that a
 * power cut at any NOR operation leaves every
 * 4 KB sector with its old or its new content. Error codes and the "a failed write keeps going" convention of the
 * C: cache (hdd_cache.h). Host-testable C11 over ru_nor_t (rp2atu/nor.h; board: nordrv/nor_port.h, host: sim_nor.h), no
 * globals.
 *
 * NOR layout of C: (4 KB sectors; hdd_nor_layout_nor):
 *   sector 0        header "R2AUHDD" (written only by formatting), see hdd_nor_hdr_t below
 *   sectors 1-2     journal records (32 bytes, 128 per sector, used alternately)
 *   sectors 3-16    14 journal data slots of 4 KB (a ring)
 *   from sector 17  (data_base = 11000h) the DOS sectors of C:, DOS sector n at data_base + n * 512. A "home" h is the
 *                   4 KB NOR sector at data_base + h * 4096 (DOS sectors 8h..8h+7).
 *
 * Layouts (U5 Task 2): the same store runs on other regions with
 * a hdd_nor_layout_t (header magic = type, size, record/slot/data addresses, slot count <= HDD_NOR_SLOTS, homes erased
 * by a normal format, unit of the whole-chip erase, geometry). The C: layouts above are hdd_nor_layout_nor (4/8/16 MB,
 * header, records and behaviour exactly as in U3; hdd_nor_open = hdd_nor_open_layout with it). Drive B: in the program
 * flash uses hdd_nor_layout_floppy720 on its 768 KB region (rp2atu/flash_layout.h, addresses relative to the region):
 *   sector 0        header "R2AUFDB" (type field `code` = HDD_NOR_FD720_TYPE)
 *   sectors 1-2     journal records
 *   sectors 3-11    9 journal data slots
 *   sectors 12-191  (data_base = C000h) the 180 homes of the 1440 DOS sectors (80 x 2 x 9)
 * A normal format of B: erases all 192 sectors (no all-FFh risk, see below); its whole-chip erase uses 4 KB erases only (the program
 * flash adapter erases synchronously, one 4 KB sector per flash_safe_execute). A header is only valid for the layout
 * whose magic it carries: a C: header in the B: region (or a B: header on the NOR) reads as no header (BLANK); a valid
 * header of the own magic with other values is INCOMPATIBLE. Guarantee, journal, recovery and steps are the same for
 * every layout.
 *
 * Journal record (32 bytes, 32-byte aligned, appended to the active record sector, never across a page):
 *   0  u32 magic HDD_NOR_REC_MAGIC       16 u32 data_crc (CRC-32 of the 4 KB new content; 0 otherwise)
 *   4  u8  type (HDD_NOR_REC_*)          20 u32 reserved FFFFFFFFh
 *   5  u8  slot (COMMIT: 0..13, else FFh) 24 u32 rec_crc = CRC-32 of bytes 0..23
 *   6  u16 reserved FFFFh                28 u8  done: FFh open, 00h done (programmed later, outside the CRC)
 *   8  u32 seq (monotonic over both record sectors)   29..31 FFh
 *   12 u32 target (INTENT/COMMIT: home h; EPOCH: 1 = upload incomplete, 0 = complete; else FFFFFFFFh)
 * A record whose CRC does not match was never written; "done" only if the byte is exactly 00h. The active record
 * sector is the one holding the valid record with the highest seq; new records go behind its last non-erased slot.
 *
 * Writing home h (old content `old`, new content `new`; one job at a time):
 *   new == old  -> nothing (skipped);
 *   DIRECT (old all FFh): INTENT{seq, h, crc(new)} -> program h (non-FFh pages) -> done byte 00h;
 *   COPY (otherwise): slot k (erased) <- new -> COMMIT{seq, h, k, crc(new)} -> erase h -> program h -> done byte.
 *   A slot is erased again (in idle steps, or by the next COPY) only after its record is done. Record sector full:
 *   erase the other one, write EPOCH{seq, upload state} there, go on there (all records of the full one are done).
 * Recovery (hdd_nor_open, valid header): only the valid record with the highest seq can be open (one job at a time,
 * every job ends with its done byte before the next record). Open COMMIT: always (slot CRC ok, up to 3 reads) erase h,
 * program it from the slot, done - a CRC match of h proves nothing after a cut erase. Open INTENT:
 * crc(h) == data_crc -> done; else erase h (back to FFh), done. Every step is repeatable, so a cut during recovery is
 * harmless.
 * Guarantee: after a power cut every home holds its old or its new content, never an erased or half-written state (a
 * synchronisation of several homes is durable per home, not atomic across homes). Checked by test/host/hdd_powercut.c.
 *
 * A chip without a valid header (blank or foreign content) is HDD_NOR_BLANK: reads return 00h and nothing is
 * written at open. The first job formats: first it re-reads the header up to twice (HDD_NOR_PH_FMT_CHECK -
 * a misread at open must not wipe a valid C:); if either read is valid, the job ends with HDD_NOR_ERR_STATE before any erase
 * and the state follows the header as at open (READY with the recovery pending, so the next job/read runs it first;
 * INCOMPATIBLE; EA_PENDING). Otherwise it goes on (erase sector 0, sectors 1-16, the first 64 KB of the data area, then program
 * the header - one NOR operation per step) and then writes its home; after that, never-written homes beyond the first
 * 64 KB read as the old chip content. A valid header that does not match (version, chip size, geometry, layout) is
 * HDD_NOR_INCOMPATIBLE: no job is accepted; only hdd_nor_upload_begin formats it again.
 *
 * Known, accepted risk: after a normal formatting (not hdd_nor_erase_all), a home beyond the first 64 KB
 * that holds all-FFh from the chip's earlier life takes the DIRECT path without an erase. If its previous owner left
 * an interrupted erase there, the guest data lands in a weakly erased sector. Low probability; not a power-cut issue
 * of this store (whose own interrupted erases are always repeated: an open COMMIT always re-erases its home, an open
 * INTENT re-erases unless its CRC matches, unknown slots and record sectors are erased before use).
 *
 * Errors without a power cut: a failed job (or open) sets recover_pending; the store then refuses pre-erases, and the
 * next put_begin / read / upload call first runs the scan + recovery synchronously (rare; at datasheet maxima a wait
 * for an erase in flight, one home erase and 12 KB of reads, about 0.85 s). An erase whose BUSY poll fails
 * or times out stays "in flight" and is polled again before any other access.
 *
 * seq is 32 bits and not wrapped: 2^32 records are out of reach (about 4e9 writes of 4 KB).
 *
 * Steps: hdd_nor_put_begin only takes the job (no NOR access); each hdd_nor_step issues at most one NOR operation:
 * a 4 KB read + compare, a record program, up to HDD_NOR_STEP_PAGES page programs, an erase start, or one BUSY poll.
 * Erases never wait inside a step. Without a job, hdd_nor_step pre-erases journal slots (and the inactive record
 * sector) that are not known to be erased - but only after the first write wish since open (put_begin or
 * upload_begin): the start never erases anything without one. Nothing is trusted as erased after open (a blank
 * check would accept a weakly erased sector whose erase was cut). hdd_nor_read waits for a running erase by polling
 * (a guest read miss).
 */
#ifndef RP2ATU_HDD_NOR_H
#define RP2ATU_HDD_NOR_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/flash_layout.h"
#include "rp2atu/nor.h"

#define HDD_NOR_SECTOR 4096u          /* NOR erase sector = home = journal slot */
#define HDD_NOR_DOS_SECTOR 512u
#define HDD_NOR_DOS_PER_HOME 8u
#define HDD_NOR_HDR_ADDR 0x0000u
#define HDD_NOR_REC_ADDR0 0x1000u     /* record sectors 1 and 2 */
#define HDD_NOR_REC_SECTORS 2u
#define HDD_NOR_SLOT_ADDR0 0x3000u    /* slots: sectors 3..16 */
#define HDD_NOR_SLOTS 14u
#define HDD_NOR_DATA_BASE 0x11000u
#define HDD_NOR_REC_SIZE 32u
#define HDD_NOR_RECS_PER_SECTOR (HDD_NOR_SECTOR / HDD_NOR_REC_SIZE) /* 128 */
#define HDD_NOR_FORMAT_DATA_HOMES 16u /* formatting erases the first 64 KB of the data area */
#define HDD_NOR_STEP_PAGES 4u         /* page programs per step */
#define HDD_NOR_VERSION 1u
#define HDD_NOR_REC_MAGIC 0x4A554152u /* "RAUJ" little endian */
#define HDD_NOR_WAIT_US 3000000u      /* longest wait for one erase (4 KB max 400 ms, 64 KB max 2 s) with a clock ... */
#define HDD_NOR_WAIT_POLLS 10000000u  /* ... and without one (hdd_nor_set_clock): BUSY polls before giving up */

/* layout "Floppy 720K" of drive B: (U5) */
#define HDD_NOR_FD720_TYPE 0xF9u        /* header type field (`code`): the media descriptor of a 720 KB floppy */
#define HDD_NOR_FD720_SIZE RP2ATU_FLASH_B_SIZE /* the region: 768 KB = 192 sectors (flash_layout.h) */
#define HDD_NOR_FD720_SLOTS 9u
#define HDD_NOR_FD720_DATA_BASE 0xC000u /* sector 12 */

/* record types */
#define HDD_NOR_REC_INTENT 1u
#define HDD_NOR_REC_COMMIT 2u
#define HDD_NOR_REC_EPOCH 3u
#define HDD_NOR_REC_UPLOAD_BEGIN 4u
#define HDD_NOR_REC_UPLOAD_END 5u

/* job phases (hdd_nor_t.phase; for tests and statistics) */
#define HDD_NOR_PH_IDLE 0u
#define HDD_NOR_PH_FMT_ERASE 1u  /* formatting: erase sector 0, 1..16, the first 16 homes (job_idx 0..32) */
#define HDD_NOR_PH_FMT_HDR 2u    /* formatting: program the header */
#define HDD_NOR_PH_COMPARE 3u    /* read the home: unchanged / DIRECT / COPY */
#define HDD_NOR_PH_SW_ERASE 4u   /* record sector switch: erase the other sector */
#define HDD_NOR_PH_SW_EPOCH 5u   /* record sector switch: EPOCH record */
#define HDD_NOR_PH_SLOT_ERASE 6u
#define HDD_NOR_PH_SLOT_PROG 7u
#define HDD_NOR_PH_REC 8u        /* INTENT / COMMIT record */
#define HDD_NOR_PH_HOME_ERASE 9u
#define HDD_NOR_PH_HOME_PROG 10u
#define HDD_NOR_PH_DONE 11u      /* the done byte */
#define HDD_NOR_PH_EA_ERASE 12u  /* whole-chip erase: the erases (job_idx, see hdd_nor_erase_all_begin) */
#define HDD_NOR_PH_EA_HDR 13u    /* whole-chip erase: the marker header (after sector 0) */
#define HDD_NOR_PH_EA_DONE 14u   /* whole-chip erase: the done byte of the marker */
#define HDD_NOR_PH_FMT_CHECK 15u /* formatting: re-read the header first */
#define HDD_NOR_PHASES 16u

/* store state (hdd_nor_t.state) */
#define HDD_NOR_UNSUPPORTED 0u  /* no geometry for this capacity code / size mismatch: no C: */
#define HDD_NOR_BLANK 1u        /* no valid header (blank or foreign chip): reads 00h, the first job formats */
#define HDD_NOR_INCOMPATIBLE 2u /* valid header of another version/geometry/chip size: no C: until an upload */
#define HDD_NOR_READY 3u        /* formatted, recovered */
#define HDD_NOR_EA_PENDING 4u   /* an erase-all was interrupted (marker header, done field all FFh): a read-only
                                 * empty disk (00h); writes/upload give HDD_NOR_ERR_WPROT; only
                                 * hdd_nor_erase_all_begin resumes it (BIOS setup "Erase C:") */

/* results: 0 or a BIOS INT 13h status */
#define HDD_NOR_OK 0
#define HDD_NOR_ERR_ARG 0x01    /* bad argument (home/LBA outside C:) */
#define HDD_NOR_ERR_WPROT 0x03  /* write protected: an interrupted erase-all (EA_PENDING) - resume it in the setup */
#define HDD_NOR_ERR_READ 0x20   /* NOR read failed (controller failure) */
#define HDD_NOR_ERR_TIMEOUT 0x80 /* an erase did not end within HDD_NOR_WAIT_US (BUSY stuck) */
#define HDD_NOR_ERR_STATE 0xAA  /* not ready: no C: (unsupported/incompatible), or a job is running */
#define HDD_NOR_ERR_WRITE 0xCC  /* NOR program/erase failed, or a verify after a load mismatched */

typedef struct {
    uint8_t code;        /* header type field: JEDEC capacity byte 16h/17h/18h (C:), HDD_NOR_FD720_TYPE (B:) */
    uint32_t chip_size;  /* bytes of the store's ru_nor_t (the whole NOR for C:, the 768 KB region for B:) */
    uint16_t cyl;
    uint8_t heads, spt;
    uint32_t sectors;    /* DOS sectors of C: = cyl * heads * spt */
    uint32_t homes;      /* sectors / 8 */
    uint32_t data_base;
} hdd_nor_geom_t;

/* A store layout (U5 Task 2; see above). The record sectors are always HDD_NOR_REC_SECTORS. */
typedef struct {
    char magic[8];           /* header magic incl. the NUL: "R2AUHDD" (C:), "R2AUFDB" (B:) */
    hdd_nor_geom_t g;        /* geometry; g.code = header type field, g.chip_size = size of the ru_nor_t */
    uint32_t rec_addr0;      /* first record sector */
    uint32_t slot_addr0;     /* first journal data slot */
    uint32_t slots;          /* 1..HDD_NOR_SLOTS */
    uint32_t fmt_data_homes; /* homes 0..n-1 erased by a normal format (C: 16 = the first 64 KB, B: all 180) */
    uint32_t ea_unit;        /* erase unit of the whole-chip erase: RU_NOR_BLOCK64 (C:) or HDD_NOR_SECTOR (B:) */
} hdd_nor_layout_t;

#define HDD_NOR_HDR_F_ERASE_ALL 0x01u /* written by hdd_nor_erase_all as its marker */
#define HDD_NOR_HDR_EA_DONE_OFF 64u   /* erase-all done field in the header page (outside the CRC) ... */
#define HDD_NOR_HDR_EA_DONE_LEN 16u   /* ... programmed 00h at completion; pending only if all bytes read FFh */

/* Header in NOR sector 0 (little endian, the rest of the sector FFh). */
typedef struct {
    char magic[8];       /* "R2AUHDD\0" */
    uint32_t version;    /* HDD_NOR_VERSION */
    uint32_t chip_size;
    uint8_t code, heads, spt;
    uint8_t flags;       /* HDD_NOR_HDR_F_*; not part of the compatibility check */
    uint16_t cyl, reserved1;
    uint32_t sectors;
    uint32_t data_base;
    uint32_t rec_addr0, rec_sectors, slot_addr0, slots;
    uint32_t reserved2[3];
    uint32_t crc;        /* CRC-32 of the bytes before it */
} hdd_nor_hdr_t;

typedef struct {
    uint32_t direct, copy, skipped; /* finished jobs by path */
    uint32_t formats;               /* completed formats */
    uint32_t erase_alls;            /* completed whole-chip erases */
    uint32_t switches;              /* record sector switches */
    uint32_t pre_erases;            /* slot/record sector erases done in idle steps */
    uint32_t recovered;             /* open records completed at open */
    uint32_t recover_bad_slot;      /* open COMMIT whose slot CRC did not match (home left alone) */
    uint32_t erases, progs;         /* NOR erase starts / page programs issued */
    uint32_t wait_polls;            /* BUSY polls spent waiting (reads, synchronous paths) */
    uint32_t errors;
    uint32_t hdr_rescued;           /* formatting refused: the header re-read before it was valid */
} hdd_nor_stats_t;

typedef struct {
    ru_nor_t *nor;
    hdd_nor_geom_t g;         /* = lay.g */
    hdd_nor_layout_t lay;     /* the layout given to the open */
    uint8_t state;            /* HDD_NOR_* */
    bool upload_incomplete;   /* the last upload began but did not end */
    bool fully_erased;        /* formatted by a completed erase-all (marker flag + done byte 00h) */
    int ea_progress;          /* whole-chip erase progress 0..100, -1 none since open */
    /* journal */
    uint32_t seq_next;
    uint8_t rec_active;       /* 0/1: record sector in use */
    uint16_t rec_pos;         /* next record index in it (HDD_NOR_RECS_PER_SECTOR = full) */
    bool rec_other_erased;    /* the inactive record sector is known to be erased */
    uint8_t slot_next;        /* ring position of the next COPY */
    uint16_t slot_erased;     /* bit k: slot k known to be erased (k < lay.slots) */
    int8_t open_slot;         /* slot of the open COMMIT (-1 none): never erased */
    bool recover_pending;     /* the open or a job failed: scan + recovery again before any further access */
    bool bg_allowed;          /* pre-erases allowed: only after the first write wish since open */
    /* the NOR erase in flight (started, BUSY not yet seen clear; stays set after a failed poll) */
    bool erasing;
    uint32_t erase_t0;        /* its start (clock) */
    uint32_t erase_polls;     /* its busy polls so far */
    uint32_t (*now_us)(void *ctx); /* optional clock (hdd_nor_set_clock; kept by hdd_nor_open) */
    void *clock_ctx;
    /* the job */
    bool job;
    uint8_t phase;
    uint8_t path;             /* 0 undecided, 1 DIRECT, 2 COPY */
    uint8_t job_slot;
    uint32_t job_home;
    uint32_t job_crc;
    uint32_t job_idx;         /* progress inside a phase (page / erase index) */
    uint32_t rec_addr;        /* address of the job's record */
    int bg;                   /* what the erase in flight is for: -1 none/synchronous, -2 the job, 0..slots-1 a slot,
                               * 100 the inactive record sector (pre-erase) */
    /* upload: homes of an erased 64 KB block not loaded yet */
    uint32_t up_block_home;
    uint16_t up_block_mask;
    hdd_nor_stats_t st;
    uint8_t tmp[RU_NOR_PAGE];
    uint8_t buf[HDD_NOR_SECTOR]; /* the job's new content (hdd_nor_put_buf) */
} hdd_nor_t;

/* Optional microsecond clock for the erase time-outs (board: time_us_32); without one the time-out counts polls. */
void hdd_nor_set_clock(hdd_nor_t *hn, uint32_t (*now_us)(void *ctx), void *ctx);

/* Geometry of C: for a JEDEC capacity code (16h 4 MB: 15x16x32, 17h 8 MB: 16x16x63, 18h 16 MB: 32x16x63); false for
 * any other code. */
bool hdd_nor_geometry(uint8_t capacity_code, hdd_nor_geom_t *g);

/* The C: layout for a JEDEC capacity code (16h/17h/18h, geometry as hdd_nor_geometry); false for any other code. */
bool hdd_nor_layout_nor(uint8_t capacity_code, hdd_nor_layout_t *l);
/* The layout "Floppy 720K" of drive B: (768 KB region, see above). */
void hdd_nor_layout_floppy720(hdd_nor_layout_t *l);
/* The first 4 KB NOR sector behind the data area of C: for a JEDEC capacity code (16 MB: 4049, 8 MB: 2033,
 * 4 MB: 977); 0 for a code without a C: layout. (Inline: only the bench uses it.) */
static inline uint32_t hdd_nor_first_sector_behind(uint8_t capacity_code)
{
    hdd_nor_geom_t g;
    if (!hdd_nor_geometry(capacity_code, &g))
        return 0u;
    return (g.data_base + g.homes * HDD_NOR_SECTOR) / HDD_NOR_SECTOR;
}
/* true if the 4 KB NOR sector lies behind C: and inside the chip of this capacity code (bench write tests that must
 * not touch C:); false for every sector of C:, past the chip, and for a code without a C: layout. */
static inline bool hdd_nor_sector_behind(uint8_t capacity_code, uint32_t sector)
{
    hdd_nor_geom_t g;
    if (!hdd_nor_geometry(capacity_code, &g))
        return false;
    return sector >= hdd_nor_first_sector_behind(capacity_code) && sector < g.chip_size / HDD_NOR_SECTOR;
}
/* true if all count (>= 1) 4 KB NOR sectors from first lie behind C: and inside the chip (hdd_nor_sector_behind for
 * the first and the last; no wrap-around); false for count 0. */
static inline bool hdd_nor_range_behind(uint8_t capacity_code, uint32_t first, uint32_t count)
{
    return count != 0u && first <= UINT32_MAX - (count - 1u) && hdd_nor_sector_behind(capacity_code, first) &&
           hdd_nor_sector_behind(capacity_code, first + (count - 1u));
}

/* Opens the store on nor with layout (copied; NULL or an inconsistent layout, or nor->size != layout->g.chip_size:
 * HDD_NOR_UNSUPPORTED): reads the header and sets hn->state; READY: reads the journal and completes an open record
 * (recovery, synchronous - the machine is not running yet). BLANK/INCOMPATIBLE: nothing is written. Returns
 * HDD_NOR_OK, or an error of the NOR (READ/WRITE). */
int hdd_nor_open_layout(hdd_nor_t *hn, ru_nor_t *nor, const hdd_nor_layout_t *layout);
/* hdd_nor_open_layout with hdd_nor_layout_nor(capacity_code) (C:; an unknown code: HDD_NOR_UNSUPPORTED). */
int hdd_nor_open(hdd_nor_t *hn, ru_nor_t *nor, uint8_t capacity_code);

/* The job buffer (4 KB): the caller may assemble the new content there and pass it to hdd_nor_put_begin. */
uint8_t *hdd_nor_put_buf(hdd_nor_t *hn);
/* Takes a job: write new (4 KB; may be hdd_nor_put_buf) to home h. No NOR access. HDD_NOR_ERR_STATE if a job is
 * running or the store is UNSUPPORTED/INCOMPATIBLE (or an upload is incomplete), HDD_NOR_ERR_WPROT on EA_PENDING,
 * HDD_NOR_ERR_ARG for h outside C:. */
int hdd_nor_put_begin(hdd_nor_t *hn, uint32_t h, const uint8_t *new_data);
/* One step (at most one NOR operation). With a job: advances it; HDD_NOR_OK, or an error that ended the job (the
 * home's state is then left to the recovery). Without a job: one step of pre-erasing (HDD_NOR_OK). */
int hdd_nor_step(hdd_nor_t *hn);
/* A job is running. */
bool hdd_nor_busy(const hdd_nor_t *hn);
/* An erase (job or background) is in flight: the next step only polls it, and a read would wait for it. */
bool hdd_nor_erasing(const hdd_nor_t *hn);
/* Background work is left (a slot or the inactive record sector to pre-erase, or an erase in flight). */
bool hdd_nor_idle_work(const hdd_nor_t *hn);
/* Synchronous write of one home (a cache victim, a restart sync): finishes a running job first, then put_begin + steps
 * with BUSY polls until done. */
int hdd_nor_put_sync(hdd_nor_t *hn, uint32_t h, const uint8_t *new_data);
/* Finishes the running job (steps until done). */
int hdd_nor_flush(hdd_nor_t *hn);

/* Reads count DOS sectors from lba (inside C:). BLANK and EA_PENDING: 00h. The home of a running job reads as the
 * job's new content. Waits (BUSY polls) for a running erase; after a failed job it first completes that job's record
 * (recovery). HDD_NOR_OK, HDD_NOR_ERR_ARG, HDD_NOR_ERR_READ, HDD_NOR_ERR_STATE (no C:). */
int hdd_nor_read(hdd_nor_t *hn, uint32_t lba, uint32_t count, uint8_t *buf);

/* Whole-chip erase (BIOS setup "Erase C: (whole NOR)"): takes a job like put_begin (no NOR access; refused while a
 * job runs or on an UNSUPPORTED store). It wipes everything and is accepted in every other state - also while an upload
 * is incomplete, on an INCOMPATIBLE store and after a failed open; its first step erases the header, so
 * the store reads as BLANK (00h) from the begin. Steps (hdd_nor_step, one NOR operation each, never waiting):
 *   1. erase sector 0 (4 KB) - a cut leaves the old header page untouched (old store intact) or no header (BLANK);
 *   2. program the marker header (HDD_NOR_HDR_F_ERASE_ALL; the done field of HDD_NOR_HDR_EA_DONE_LEN bytes at
 *      HDD_NOR_HDR_EA_DONE_OFF stays FFh) - from now on an interrupted erase-all opens as HDD_NOR_EA_PENDING;
 *   3. erase the 64 KB blocks 1..N-1 (D8h, asynchronous + BUSY polls);
 *   4. erase sectors 1..15 of block 0 one by one (20h; the header sector survives);
 *   (layout with ea_unit 4 KB - B: - steps 3/4 are the sectors 1..N-1 one by one)
 *   5. program the done field 00h (one program) -> READY, fully_erased (with it, every all-FFh data sector is freshly
 *      erased; the all-FFh home risk above does not apply).
 * At open, any 0 bit in the done field = complete; only all-FFh (read twice) = EA_PENDING (a drifting bit
 * must never turn a used C: into "pending", whose resume would erase it). No top-up of a partly programmed field.
 * A store in EA_PENDING is never formatted normally (that would trust its half-erased blocks) and is
 * not resumed by a write either: it is a read-only empty disk - hdd_nor_put_begin and hdd_nor_upload_begin return
 * HDD_NOR_ERR_WPROT without touching the NOR; only hdd_nor_erase_all_begin resumes it (from step 3). */
int hdd_nor_erase_all_begin(hdd_nor_t *hn);
/* An interrupted erase-all waits for hdd_nor_erase_all_begin (box: "C: erase interrupted - use Setup"). */
bool hdd_nor_erase_pending(const hdd_nor_t *hn);
/* Progress of the running (or last) whole-chip erase, 0..100; -1 if none since open. */
int hdd_nor_erase_all_progress(const hdd_nor_t *hn);

/* Upload (machine stopped, synchronous): begin formats a BLANK/INCOMPATIBLE store (EA_PENDING: HDD_NOR_ERR_WPROT,
 * nothing written), then writes UPLOAD_BEGIN (the store reads as "upload incomplete" until hdd_nor_upload_end).
 * load_block64 erases the 64 KB block that starts at home h0 (its NOR address 64 KB aligned, all 16 homes inside
 * C:); the next load_sector calls for those homes skip their erase. Only for a layout with ea_unit 64 KB:
 * otherwise (B:) block64_start is always false and load_block64 returns HDD_NOR_ERR_ARG without an erase. load_sector writes home h directly (erase unless
 * pre-erased, program non-FFh pages, read back + CRC). */
int hdd_nor_upload_begin(hdd_nor_t *hn);
bool hdd_nor_block64_start(const hdd_nor_t *hn, uint32_t h0);
int hdd_nor_load_block64(hdd_nor_t *hn, uint32_t h0);
int hdd_nor_load_sector(hdd_nor_t *hn, uint32_t h, const uint8_t *data);
int hdd_nor_upload_end(hdd_nor_t *hn);

#endif
