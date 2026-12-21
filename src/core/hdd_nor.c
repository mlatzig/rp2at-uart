/* hdd_nor.c - the hard disk C: in the NOR flash: direct mapping + journal (see rp2atu/hdd_nor.h). The store dates from
 * U3 Task 3a. U5 Task 2:
 * addresses, slot count, formatting and whole-chip erase from a layout (C: on the NOR unchanged, B: "Floppy 720K"). */
#include "rp2atu/hdd_nor.h"

#include <stddef.h>
#include <string.h>

#include "rp2atu/crc32.h"

#define PAGES_PER_SECTOR (HDD_NOR_SECTOR / RU_NOR_PAGE) /* 16 */
#define REC_DONE_OFF 28u

/* job phases: HDD_NOR_PH_* (hdd_nor.h) */
#define PH_IDLE HDD_NOR_PH_IDLE
#define PH_FMT_ERASE HDD_NOR_PH_FMT_ERASE
#define PH_FMT_HDR HDD_NOR_PH_FMT_HDR
#define PH_COMPARE HDD_NOR_PH_COMPARE
#define PH_SW_ERASE HDD_NOR_PH_SW_ERASE
#define PH_SW_EPOCH HDD_NOR_PH_SW_EPOCH
#define PH_SLOT_ERASE HDD_NOR_PH_SLOT_ERASE
#define PH_SLOT_PROG HDD_NOR_PH_SLOT_PROG
#define PH_REC HDD_NOR_PH_REC
#define PH_HOME_ERASE HDD_NOR_PH_HOME_ERASE
#define PH_HOME_PROG HDD_NOR_PH_HOME_PROG
#define PH_DONE HDD_NOR_PH_DONE
#define PH_EA_ERASE HDD_NOR_PH_EA_ERASE
#define PH_EA_HDR HDD_NOR_PH_EA_HDR
#define PH_EA_DONE HDD_NOR_PH_EA_DONE
#define PH_FMT_CHECK HDD_NOR_PH_FMT_CHECK

enum { PATH_NONE = 0, PATH_DIRECT, PATH_COPY, PATH_ERASE_ALL };

/* what the erase in flight is for */
#define BG_NONE (-1)
#define BG_JOB (-2)
#define BG_REC 100

static const hdd_nor_geom_t GEOMS[3] = {
    {0x16u, 4u << 20, 15u, 16u, 32u, 7680u, 960u, HDD_NOR_DATA_BASE},
    {0x17u, 8u << 20, 16u, 16u, 63u, 16128u, 2016u, HDD_NOR_DATA_BASE},
    {0x18u, 16u << 20, 32u, 16u, 63u, 32256u, 4032u, HDD_NOR_DATA_BASE},
};

_Static_assert(sizeof(hdd_nor_hdr_t) == 64u, "hdd_nor_hdr_t is the on-NOR header: 64 bytes");
_Static_assert(HDD_NOR_SLOTS <= 16u, "hdd_nor_t.slot_erased: one bit per slot");
_Static_assert(offsetof(hdd_nor_hdr_t, crc) == 60u, "hdd_nor_hdr_t: crc at byte 60");

void hdd_nor_set_clock(hdd_nor_t *hn, uint32_t (*now_us)(void *ctx), void *ctx)
{
    hn->now_us = now_us;
    hn->clock_ctx = ctx;
}

bool hdd_nor_geometry(uint8_t capacity_code, hdd_nor_geom_t *g)
{
    for (unsigned i = 0; i < 3u; i++) {
        if (GEOMS[i].code == capacity_code) {
            *g = GEOMS[i];
            return true;
        }
    }
    return false;
}

/* ---- layouts (U5 Task 2) ---- */

bool hdd_nor_layout_nor(uint8_t capacity_code, hdd_nor_layout_t *l)
{
    hdd_nor_geom_t g;
    if (!hdd_nor_geometry(capacity_code, &g))
        return false;
    memset(l, 0, sizeof *l);
    memcpy(l->magic, "R2AUHDD", 8);
    l->g = g;
    l->rec_addr0 = HDD_NOR_REC_ADDR0;
    l->slot_addr0 = HDD_NOR_SLOT_ADDR0;
    l->slots = HDD_NOR_SLOTS;
    l->fmt_data_homes = HDD_NOR_FORMAT_DATA_HOMES;
    l->ea_unit = RU_NOR_BLOCK64;
    return true;
}

void hdd_nor_layout_floppy720(hdd_nor_layout_t *l)
{
    memset(l, 0, sizeof *l);
    memcpy(l->magic, "R2AUFDB", 8);
    l->g = (hdd_nor_geom_t){HDD_NOR_FD720_TYPE, HDD_NOR_FD720_SIZE, 80u, 2u, 9u, 1440u, 180u, HDD_NOR_FD720_DATA_BASE};
    l->rec_addr0 = HDD_NOR_REC_ADDR0;
    l->slot_addr0 = HDD_NOR_SLOT_ADDR0;
    l->slots = HDD_NOR_FD720_SLOTS;
    l->fmt_data_homes = 180u; /* a normal format erases the whole data area */
    l->ea_unit = HDD_NOR_SECTOR;
}

/* the rules the store relies on: header in sector 0, two record sectors, the slots and the data in this order, all
 * inside the chip, sector aligned */
static bool layout_ok(const hdd_nor_layout_t *l)
{
    const hdd_nor_geom_t *g = &l->g;
    return l->magic[7] == '\0' && l->slots >= 1u && l->slots <= HDD_NOR_SLOTS &&
           (l->ea_unit == HDD_NOR_SECTOR || l->ea_unit == RU_NOR_BLOCK64) && g->chip_size >= l->ea_unit &&
           g->chip_size % l->ea_unit == 0u &&
           g->chip_size % HDD_NOR_SECTOR == 0u && l->rec_addr0 >= HDD_NOR_SECTOR &&
           l->rec_addr0 % HDD_NOR_SECTOR == 0u &&
           l->slot_addr0 >= l->rec_addr0 + HDD_NOR_REC_SECTORS * HDD_NOR_SECTOR &&
           l->slot_addr0 % HDD_NOR_SECTOR == 0u && g->data_base >= l->slot_addr0 + l->slots * HDD_NOR_SECTOR &&
           g->data_base % HDD_NOR_SECTOR == 0u && g->data_base < g->chip_size &&
           g->sectors == g->homes * HDD_NOR_DOS_PER_HOME &&
           g->sectors == (uint32_t)g->cyl * g->heads * g->spt &&
           g->homes <= (g->chip_size - g->data_base) / HDD_NOR_SECTOR && l->fmt_data_homes <= g->homes;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t home_addr(const hdd_nor_t *hn, uint32_t h)
{
    return hn->g.data_base + h * HDD_NOR_SECTOR;
}

static uint32_t slot_addr(const hdd_nor_t *hn, uint32_t k)
{
    return hn->lay.slot_addr0 + k * HDD_NOR_SECTOR;
}

static uint32_t rec_sector_addr(const hdd_nor_t *hn, uint32_t which)
{
    return hn->lay.rec_addr0 + which * HDD_NOR_SECTOR;
}

/* erases of a normal format: header, record sectors, slots, the first fmt_data_homes homes (C: 33, B: 192) */
static uint32_t fmt_erases(const hdd_nor_t *hn)
{
    return 1u + HDD_NOR_REC_SECTORS + hn->lay.slots + hn->lay.fmt_data_homes;
}

static bool all_ff(const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if (p[i] != 0xFFu)
            return false;
    return true;
}

static void build_header(const hdd_nor_t *hn, hdd_nor_hdr_t *h)
{
    memset(h, 0xFF, sizeof *h);
    memcpy(h->magic, hn->lay.magic, 8);
    h->version = HDD_NOR_VERSION;
    h->chip_size = hn->g.chip_size;
    h->code = hn->g.code;
    h->heads = hn->g.heads;
    h->spt = hn->g.spt;
    h->flags = 0u;
    h->cyl = hn->g.cyl;
    h->sectors = hn->g.sectors;
    h->data_base = hn->g.data_base;
    h->rec_addr0 = hn->lay.rec_addr0;
    h->rec_sectors = HDD_NOR_REC_SECTORS;
    h->slot_addr0 = hn->lay.slot_addr0;
    h->slots = hn->lay.slots;
    h->crc = crc32_update(0, (const uint8_t *)h, offsetof(hdd_nor_hdr_t, crc));
}

static void build_rec(uint8_t r[HDD_NOR_REC_SIZE], uint8_t type, uint8_t slot, uint32_t seq, uint32_t target,
                      uint32_t data_crc)
{
    memset(r, 0xFF, HDD_NOR_REC_SIZE);
    wr32(r, HDD_NOR_REC_MAGIC);
    r[4] = type;
    r[5] = slot;
    wr32(r + 8, seq);
    wr32(r + 12, target);
    wr32(r + 16, data_crc);
    wr32(r + 24, crc32_update(0, r, 24));
}

static bool rec_valid(const uint8_t *r)
{
    return rd32(r) == HDD_NOR_REC_MAGIC && rd32(r + 24) == crc32_update(0, r, 24);
}

/* ---- NOR access with statistics ---- */

static int n_read(hdd_nor_t *hn, uint32_t addr, void *buf, uint32_t len)
{
    return ru_nor_read(hn->nor, addr, buf, len);
}

static int n_prog(hdd_nor_t *hn, uint32_t addr, const void *buf, uint32_t len)
{
    hn->st.progs++;
    return ru_nor_prog(hn->nor, addr, buf, len);
}

static int n_erase_start(hdd_nor_t *hn, uint32_t addr, uint32_t size, int what)
{
    hn->st.erases++;
    int rc = ru_nor_erase_start(hn->nor, addr, size);
    if (rc == RU_NOR_OK) {
        hn->erasing = true;
        hn->bg = what;
        hn->erase_t0 = hn->now_us ? hn->now_us(hn->clock_ctx) : 0u;
        hn->erase_polls = 0;
    }
    return rc;
}

/* CRC-32 of a 4 KB NOR sector */
static int crc_sector(hdd_nor_t *hn, uint32_t addr, uint32_t *crc)
{
    uint32_t c = 0;
    for (uint32_t off = 0; off < HDD_NOR_SECTOR; off += RU_NOR_PAGE) {
        if (n_read(hn, addr + off, hn->tmp, RU_NOR_PAGE) != RU_NOR_OK)
            return HDD_NOR_ERR_READ;
        c = crc32_update(c, hn->tmp, RU_NOR_PAGE);
    }
    *crc = c;
    return HDD_NOR_OK;
}

/* ---- whole-chip erase operation list ----
 * Erase unit U = layout ea_unit (C: 64 KB, B: 4 KB; the chip a multiple of U), N = units of the chip. job_idx 0:
 * sector 0 (4 KB); then (after the marker header, PH_EA_HDR) 1..N-1: unit idx; N..N+U/4 KB-2: the sectors 1.. of unit
 * 0 one by one (the header sector survives). C: blocks 1..N-1, then sectors 1..15 - the U3 order. B: sectors 1..191. */
static uint32_t ea_units(const hdd_nor_t *hn)
{
    return hn->g.chip_size / hn->lay.ea_unit;
}

static uint32_t ea_last_idx(const hdd_nor_t *hn)
{
    return ea_units(hn) + hn->lay.ea_unit / HDD_NOR_SECTOR - 2u;
}

static void ea_erase_of(const hdd_nor_t *hn, uint32_t idx, uint32_t *addr, uint32_t *size)
{
    uint32_t n = ea_units(hn);
    *size = HDD_NOR_SECTOR;
    if (idx == 0u) {
        *addr = HDD_NOR_HDR_ADDR;
    } else if (idx < n) {
        *addr = idx * hn->lay.ea_unit;
        *size = hn->lay.ea_unit;
    } else {
        *addr = (idx - n + 1u) * HDD_NOR_SECTOR;
    }
}

/* ---- the end of an erase (seen by a step's poll or by a wait) ---- */

static void erase_finished(hdd_nor_t *hn)
{
    int what = hn->bg;
    hn->erasing = false;
    hn->bg = BG_NONE;
    if (what == BG_REC) {
        hn->rec_other_erased = true;
        hn->st.pre_erases++;
        return;
    }
    if (what >= 0) {
        hn->slot_erased |= (uint16_t)(1u << what);
        hn->st.pre_erases++;
        return;
    }
    if (what != BG_JOB || !hn->job)
        return;
    switch (hn->phase) {
    case PH_FMT_ERASE:
        if (++hn->job_idx >= fmt_erases(hn))
            hn->phase = PH_FMT_HDR;
        break;
    case PH_EA_ERASE:
        if (hn->job_idx == 0u)
            hn->phase = PH_EA_HDR; /* sector 0 erased: the marker header next */
        if (++hn->job_idx > ea_last_idx(hn))
            hn->phase = PH_EA_DONE;
        break;
    case PH_SW_ERASE:
        hn->rec_other_erased = true;
        hn->phase = PH_SW_EPOCH;
        break;
    case PH_SLOT_ERASE:
        hn->slot_erased |= (uint16_t)(1u << hn->job_slot);
        hn->phase = PH_SLOT_PROG;
        hn->job_idx = 0;
        break;
    case PH_HOME_ERASE:
        hn->phase = PH_HOME_PROG;
        hn->job_idx = 0;
        break;
    default:
        break;
    }
}

/* One BUSY poll of the erase in flight: 1 still busy, 0 ended (bookkeeping done), or an error - HDD_NOR_ERR_READ
 * (status read failed) or HDD_NOR_ERR_TIMEOUT (busy longer than HDD_NOR_WAIT_US by the clock, or HDD_NOR_WAIT_POLLS
 * polls without one). On an error the erase stays "in flight": the next access polls again first (the chip may still
 * be busy), so nothing is ever sent to a busy chip. */
static int poll_erase(hdd_nor_t *hn)
{
    int b = ru_nor_busy(hn->nor);
    if (b < 0)
        return HDD_NOR_ERR_READ;
    if (b == 0) {
        erase_finished(hn);
        return 0;
    }
    hn->erase_polls++;
    bool expired = hn->now_us ? (uint32_t)(hn->now_us(hn->clock_ctx) - hn->erase_t0) > HDD_NOR_WAIT_US
                              : hn->erase_polls > HDD_NOR_WAIT_POLLS;
    return expired ? HDD_NOR_ERR_TIMEOUT : 1;
}

/* Polls until the erase in flight ends (reads and the synchronous paths). */
static int wait_idle(hdd_nor_t *hn)
{
    while (hn->erasing) {
        int r = poll_erase(hn);
        if (r == 1)
            hn->st.wait_polls++;
        else if (r != 0)
            return r;
    }
    return HDD_NOR_OK;
}

static int erase_sync(hdd_nor_t *hn, uint32_t addr, uint32_t size)
{
    int rc = wait_idle(hn);
    if (rc != HDD_NOR_OK)
        return rc;
    if (n_erase_start(hn, addr, size, BG_NONE) != RU_NOR_OK)
        return HDD_NOR_ERR_WRITE;
    rc = wait_idle(hn);
    return rc == HDD_NOR_OK ? HDD_NOR_OK : HDD_NOR_ERR_WRITE;
}

/* programs the non-FFh pages of a 4 KB sector from src (synchronous paths) */
static int prog_sector(hdd_nor_t *hn, uint32_t addr, const uint8_t *src)
{
    for (uint32_t p = 0; p < PAGES_PER_SECTOR; p++) {
        const uint8_t *d = src + p * RU_NOR_PAGE;
        if (!all_ff(d, RU_NOR_PAGE) && n_prog(hn, addr + p * RU_NOR_PAGE, d, RU_NOR_PAGE) != RU_NOR_OK)
            return HDD_NOR_ERR_WRITE;
    }
    return HDD_NOR_OK;
}

static int prog_done(hdd_nor_t *hn, uint32_t rec_addr)
{
    const uint8_t z = 0x00u;
    return n_prog(hn, rec_addr + REC_DONE_OFF, &z, 1u) == RU_NOR_OK ? HDD_NOR_OK : HDD_NOR_ERR_WRITE;
}

/* ---- journal scan and recovery ---- */

/* Completes the open record at addr (r = its bytes); every step repeatable.
 * INTENT (DIRECT, the home was erased before): crc(home) == data_crc -> done; else erase the home (back to FFh), done.
 * COMMIT (COPY): always erase the home and program it from the slot, then done - never trust a CRC match of the home:
 * with all-FFh new content a cut home erase can read FFh (CRC match) while being only weakly erased, and a later
 * DIRECT write would then program into it. The slot CRC is checked up to 3 times (a marginal read must not
 * give up a recoverable home); a slot that never matches is a media fault (recover_bad_slot, home left as
 * is, record closed). */
static int recover_record(hdd_nor_t *hn, uint32_t addr, const uint8_t *r)
{
    uint32_t h = rd32(r + 12), want = rd32(r + 16), crc;
    int rc;
    if (h >= hn->g.homes)
        return prog_done(hn, addr); /* cannot be written by this code: close it */
    if (r[4] == HDD_NOR_REC_INTENT) {
        rc = crc_sector(hn, home_addr(hn, h), &crc);
        if (rc == HDD_NOR_OK && crc != want)
            rc = erase_sync(hn, home_addr(hn, h), HDD_NOR_SECTOR);
    } else {
        uint32_t k = r[5], sc = 0;
        if (k >= hn->lay.slots)
            return prog_done(hn, addr);
        rc = HDD_NOR_OK;
        bool slot_ok = false;
        for (unsigned t = 0; t < 3u && !slot_ok; t++) {
            rc = crc_sector(hn, slot_addr(hn, k), &sc);
            if (rc != HDD_NOR_OK)
                return rc;
            slot_ok = sc == want;
        }
        if (!slot_ok) {
            hn->st.recover_bad_slot++; /* the slot was complete before the record: a media fault */
        } else {
            rc = erase_sync(hn, home_addr(hn, h), HDD_NOR_SECTOR);
            for (uint32_t p = 0; rc == HDD_NOR_OK && p < PAGES_PER_SECTOR; p++) {
                if (n_read(hn, slot_addr(hn, k) + p * RU_NOR_PAGE, hn->tmp, RU_NOR_PAGE) != RU_NOR_OK)
                    rc = HDD_NOR_ERR_READ;
                else if (!all_ff(hn->tmp, RU_NOR_PAGE) &&
                         n_prog(hn, home_addr(hn, h) + p * RU_NOR_PAGE, hn->tmp, RU_NOR_PAGE) != RU_NOR_OK)
                    rc = HDD_NOR_ERR_WRITE;
            }
        }
    }
    if (rc != HDD_NOR_OK)
        return rc;
    rc = prog_done(hn, addr);
    if (rc == HDD_NOR_OK)
        hn->st.recovered++;
    return rc;
}

/* Reads both record sectors: active sector, append position, next seq, upload state, slot ring; completes the open
 * record (only the one with the highest seq can be open). */
static int scan_and_recover(hdd_nor_t *hn)
{
    /* until the scan and the recovery succeeded, the store refuses pre-erases and retries this before any access */
    hn->recover_pending = true;
    uint32_t max_seq = 0, up_seq = 0, commit_seq = 0, max_addr = 0;
    int last_used[HDD_NOR_REC_SECTORS] = {-1, -1};
    bool any = false;
    uint8_t max_rec[HDD_NOR_REC_SIZE] = {0}; /* only read when any is set; zeroed for gcc 13 -Wmaybe-uninitialized */
    hn->upload_incomplete = false;
    hn->slot_next = 0;
    for (uint32_t s = 0; s < HDD_NOR_REC_SECTORS; s++) {
        for (uint32_t off = 0; off < HDD_NOR_SECTOR; off += RU_NOR_PAGE) {
            if (n_read(hn, rec_sector_addr(hn, s) + off, hn->tmp, RU_NOR_PAGE) != RU_NOR_OK)
                return HDD_NOR_ERR_READ;
            for (uint32_t i = 0; i < RU_NOR_PAGE; i += HDD_NOR_REC_SIZE) {
                const uint8_t *r = hn->tmp + i;
                if (!all_ff(r, HDD_NOR_REC_SIZE))
                    last_used[s] = (int)((off + i) / HDD_NOR_REC_SIZE);
                if (!rec_valid(r))
                    continue;
                uint32_t seq = rd32(r + 8);
                if (!any || seq > max_seq) {
                    any = true;
                    max_seq = seq;
                    max_addr = rec_sector_addr(hn, s) + off + i;
                    memcpy(max_rec, r, sizeof max_rec);
                    hn->rec_active = (uint8_t)s;
                }
                uint8_t t = r[4];
                if ((t == HDD_NOR_REC_UPLOAD_BEGIN || t == HDD_NOR_REC_UPLOAD_END || t == HDD_NOR_REC_EPOCH) &&
                    seq >= up_seq) {
                    up_seq = seq;
                    hn->upload_incomplete =
                        t == HDD_NOR_REC_UPLOAD_BEGIN || (t == HDD_NOR_REC_EPOCH && rd32(r + 12) == 1u);
                }
                if (t == HDD_NOR_REC_COMMIT && seq >= commit_seq && r[5] < hn->lay.slots) {
                    commit_seq = seq;
                    hn->slot_next = (uint8_t)((r[5] + 1u) % hn->lay.slots);
                }
            }
        }
    }
    if (!any)
        hn->rec_active = 0;
    hn->rec_pos = (uint16_t)(last_used[hn->rec_active] + 1);
    hn->seq_next = any ? max_seq + 1u : 1u;
    hn->rec_other_erased = false;
    hn->slot_erased = 0;
    hn->open_slot = -1;
    if (any && (max_rec[4] == HDD_NOR_REC_INTENT || max_rec[4] == HDD_NOR_REC_COMMIT) &&
        max_rec[REC_DONE_OFF] != 0x00u) {
        int rc = recover_record(hn, max_addr, max_rec);
        if (rc != HDD_NOR_OK)
            return rc;
        hn->rec_addr = max_addr;
    }
    hn->recover_pending = false;
    return HDD_NOR_OK;
}

/* a header of this store's type (magic of the layout: a C: header is never valid for B: and vice versa) */
static bool hdr_valid(const hdd_nor_t *hn, const hdd_nor_hdr_t *hd)
{
    return memcmp(hd->magic, hn->lay.magic, 8) == 0 &&
           hd->crc == crc32_update(0, (const uint8_t *)hd, offsetof(hdd_nor_hdr_t, crc));
}

/* The state of a store with the valid header hd (open, and the first format's check): INCOMPATIBLE, EA_PENDING
 * or READY (fully_erased set as found). Reads the erase-all done field if the marker flag is set. */
static int hdr_state(hdd_nor_t *hn, const hdd_nor_hdr_t *hd)
{
    hdd_nor_hdr_t want;
    build_header(hn, &want);
    hn->fully_erased = false;
    if (hd->version != want.version || hd->chip_size != want.chip_size || hd->code != want.code ||
        hd->heads != want.heads || hd->spt != want.spt || hd->cyl != want.cyl || hd->sectors != want.sectors ||
        hd->data_base != want.data_base || hd->rec_addr0 != want.rec_addr0 || hd->rec_sectors != want.rec_sectors ||
        hd->slot_addr0 != want.slot_addr0 || hd->slots != want.slots) {
        hn->state = HDD_NOR_INCOMPATIBLE;
        return HDD_NOR_OK;
    }
    if (hd->flags & HDD_NOR_HDR_F_ERASE_ALL) {
        /* the done field is programmed (00h) only after every erase of the run ended, so any 0 bit proves
         * completion; pending only if every byte reads FFh, twice. A drifting bit can at worst give a false
         * "complete" (accepted all-FFh risk), never a false "pending" whose resume would erase the user's C: */
        bool pending = true;
        for (unsigned t = 0; t < 2u && pending; t++) {
            uint8_t f[HDD_NOR_HDR_EA_DONE_LEN];
            if (n_read(hn, HDD_NOR_HDR_ADDR + HDD_NOR_HDR_EA_DONE_OFF, f, sizeof f) != RU_NOR_OK)
                return HDD_NOR_ERR_READ;
            pending = all_ff(f, sizeof f);
        }
        if (pending) {
            hn->state = HDD_NOR_EA_PENDING; /* interrupted: read-only empty disk until hdd_nor_erase_all_begin */
            return HDD_NOR_OK;
        }
        hn->fully_erased = true;
    }
    hn->state = HDD_NOR_READY;
    return HDD_NOR_OK;
}

int hdd_nor_open(hdd_nor_t *hn, ru_nor_t *nor, uint8_t capacity_code)
{
    hdd_nor_layout_t l;
    return hdd_nor_open_layout(hn, nor, hdd_nor_layout_nor(capacity_code, &l) ? &l : NULL);
}

int hdd_nor_open_layout(hdd_nor_t *hn, ru_nor_t *nor, const hdd_nor_layout_t *layout)
{
    /* a copy first: layout may point into hn (a re-open with &hn->lay), which the memset below clears */
    hdd_nor_layout_t lay;
    if (layout)
        lay = *layout;
    uint32_t (*now_us)(void *) = hn->now_us;
    void *clock_ctx = hn->clock_ctx;
    memset(hn, 0, offsetof(hdd_nor_t, tmp));
    hn->now_us = now_us;
    hn->clock_ctx = clock_ctx;
    hn->nor = nor;
    hn->open_slot = -1;
    hn->bg = BG_NONE;
    hn->ea_progress = -1;
    hn->state = HDD_NOR_UNSUPPORTED;
    if (!layout || !layout_ok(&lay))
        return HDD_NOR_OK;
    hn->lay = lay;
    hn->g = lay.g;
    if (!nor || nor->size != hn->g.chip_size)
        return HDD_NOR_OK;
    /* the chip may still be busy (an erase started before a re-open): wait for it before the first read */
    hn->erasing = true;
    hn->erase_t0 = now_us ? now_us(clock_ctx) : 0u;
    int rc = wait_idle(hn);
    hn->st.wait_polls = 0;
    if (rc != HDD_NOR_OK)
        return rc;
    hdd_nor_hdr_t hd;
    if (n_read(hn, HDD_NOR_HDR_ADDR, &hd, sizeof hd) != RU_NOR_OK)
        return HDD_NOR_ERR_READ;
    if (!hdr_valid(hn, &hd)) {
        hn->state = HDD_NOR_BLANK;
        return HDD_NOR_OK;
    }
    rc = hdr_state(hn, &hd);
    if (rc != HDD_NOR_OK || hn->state != HDD_NOR_READY)
        return rc;
    return scan_and_recover(hn);
}

/* ---- formatting ---- */

/* format erase idx: 0 = header, then the record sectors, the slots, the first fmt_data_homes homes */
static uint32_t fmt_erase_addr(const hdd_nor_t *hn, uint32_t idx)
{
    if (idx == 0u)
        return HDD_NOR_HDR_ADDR;
    if (idx <= HDD_NOR_REC_SECTORS)
        return rec_sector_addr(hn, idx - 1u);
    if (idx <= HDD_NOR_REC_SECTORS + hn->lay.slots)
        return slot_addr(hn, idx - 1u - HDD_NOR_REC_SECTORS);
    return home_addr(hn, idx - (1u + HDD_NOR_REC_SECTORS + hn->lay.slots));
}

/* programs the header (flags: 0 for a normal format, HDD_NOR_HDR_F_ERASE_ALL for the erase-all marker) */
static int prog_header(hdd_nor_t *hn, uint8_t flags)
{
    hdd_nor_hdr_t hd;
    build_header(hn, &hd);
    hd.flags = flags;
    hd.crc = crc32_update(0, (const uint8_t *)&hd, offsetof(hdd_nor_hdr_t, crc));
    return n_prog(hn, HDD_NOR_HDR_ADDR, &hd, sizeof hd) == RU_NOR_OK ? HDD_NOR_OK : HDD_NOR_ERR_WRITE;
}

/* the RAM state of a freshly formatted store (journal sectors and slots erased) */
static void fmt_ready(hdd_nor_t *hn, bool fully_erased)
{
    hn->state = HDD_NOR_READY;
    hn->seq_next = 1u;
    hn->rec_active = 0;
    hn->rec_pos = 0;
    hn->rec_other_erased = true;
    hn->slot_erased = (uint16_t)((1u << hn->lay.slots) - 1u);
    hn->slot_next = 0;
    hn->open_slot = -1;
    hn->upload_incomplete = false;
    hn->recover_pending = false;
    hn->fully_erased = fully_erased;
    hn->st.formats++;
}

static int fmt_header(hdd_nor_t *hn)
{
    if (prog_header(hn, 0u) != HDD_NOR_OK)
        return HDD_NOR_ERR_WRITE;
    fmt_ready(hn, false);
    return HDD_NOR_OK;
}

static int format_sync(hdd_nor_t *hn)
{
    for (uint32_t i = 0; i < fmt_erases(hn); i++) {
        int rc = erase_sync(hn, fmt_erase_addr(hn, i), HDD_NOR_SECTOR);
        if (rc != HDD_NOR_OK)
            return rc;
    }
    return fmt_header(hn);
}

/* ---- records ---- */

static uint32_t rec_addr_now(const hdd_nor_t *hn)
{
    return rec_sector_addr(hn, hn->rec_active) + (uint32_t)hn->rec_pos * HDD_NOR_REC_SIZE;
}

static int write_epoch(hdd_nor_t *hn)
{
    uint8_t r[HDD_NOR_REC_SIZE];
    uint8_t other = (uint8_t)(hn->rec_active ^ 1u);
    build_rec(r, HDD_NOR_REC_EPOCH, 0xFFu, hn->seq_next, hn->upload_incomplete ? 1u : 0u, 0u);
    if (n_prog(hn, rec_sector_addr(hn, other), r, sizeof r) != RU_NOR_OK)
        return HDD_NOR_ERR_WRITE;
    hn->seq_next++;
    hn->rec_active = other;
    hn->rec_pos = 1;
    hn->rec_other_erased = false;
    hn->st.switches++;
    return HDD_NOR_OK;
}

/* appends a record synchronously (switching the record sector if full); *addr = where it went */
static int append_raw(hdd_nor_t *hn, uint8_t type, uint8_t slot, uint32_t target, uint32_t data_crc, uint32_t *addr)
{
    int rc = wait_idle(hn);
    if (rc != HDD_NOR_OK)
        return rc;
    if (hn->rec_pos >= HDD_NOR_RECS_PER_SECTOR) {
        if (!hn->rec_other_erased) {
            rc = erase_sync(hn, rec_sector_addr(hn, hn->rec_active ^ 1u), HDD_NOR_SECTOR);
            if (rc != HDD_NOR_OK)
                return rc;
            hn->rec_other_erased = true;
        }
        rc = write_epoch(hn);
        if (rc != HDD_NOR_OK)
            return rc;
    }
    uint8_t r[HDD_NOR_REC_SIZE];
    build_rec(r, type, slot, hn->seq_next, target, data_crc);
    uint32_t a = rec_addr_now(hn);
    hn->rec_pos++; /* a failed program still uses the position (it may be half written) */
    if (n_prog(hn, a, r, sizeof r) != RU_NOR_OK)
        return HDD_NOR_ERR_WRITE;
    hn->seq_next++;
    if (addr)
        *addr = a;
    return HDD_NOR_OK;
}

/* append_raw; a failure leaves the journal state unknown (half switch, half record): rescan before the next use */
static int append_sync(hdd_nor_t *hn, uint8_t type, uint8_t slot, uint32_t target, uint32_t data_crc, uint32_t *addr)
{
    int rc = append_raw(hn, type, slot, target, data_crc, addr);
    if (rc != HDD_NOR_OK) {
        hn->recover_pending = true;
        hn->st.errors++;
    }
    return rc;
}

/* ---- the job ---- */

uint8_t *hdd_nor_put_buf(hdd_nor_t *hn)
{
    return hn->buf;
}

bool hdd_nor_busy(const hdd_nor_t *hn)
{
    return hn->job;
}

bool hdd_nor_erasing(const hdd_nor_t *hn)
{
    return hn->erasing;
}

static bool usable(const hdd_nor_t *hn)
{
    return hn->state == HDD_NOR_READY || hn->state == HDD_NOR_BLANK || hn->state == HDD_NOR_EA_PENDING;
}

/* After a failed open or job: wait for a pending erase and run the scan + recovery again (synchronous, rare). */
static int ensure_recovered(hdd_nor_t *hn)
{
    if (hn->state != HDD_NOR_READY || !hn->recover_pending)
        return HDD_NOR_OK;
    int rc = wait_idle(hn);
    if (rc == HDD_NOR_OK)
        rc = scan_and_recover(hn);
    return rc;
}

int hdd_nor_put_begin(hdd_nor_t *hn, uint32_t h, const uint8_t *new_data)
{
    if (hn->state == HDD_NOR_EA_PENDING && !hn->job)
        return HDD_NOR_ERR_WPROT; /* only hdd_nor_erase_all_begin resumes an interrupted erase-all */
    if (!usable(hn) || hn->job || hn->upload_incomplete)
        return HDD_NOR_ERR_STATE;
    if (h >= hn->g.homes)
        return HDD_NOR_ERR_ARG;
    if (ensure_recovered(hn) != HDD_NOR_OK)
        return HDD_NOR_ERR_WRITE; /* a job or the open failed before: its record is completed first */
    hn->bg_allowed = true;        /* pre-erases only after the first write wish */
    if (new_data != hn->buf)
        memcpy(hn->buf, new_data, HDD_NOR_SECTOR);
    hn->job = true;
    hn->job_home = h;
    hn->path = PATH_NONE;
    hn->job_idx = 0;
    hn->phase = hn->state == HDD_NOR_BLANK ? PH_FMT_CHECK : PH_COMPARE;
    return HDD_NOR_OK;
}

static int fail_job(hdd_nor_t *hn, int rc)
{
    hn->job = false;
    hn->phase = PH_IDLE;
    hn->st.errors++;
    if (hn->state == HDD_NOR_READY)
        hn->recover_pending = true;
    return rc;
}

static void end_job(hdd_nor_t *hn)
{
    hn->job = false;
    hn->phase = PH_IDLE;
}

/* after the compare (and a switch): the first phase of the chosen path */
static void path_start(hdd_nor_t *hn)
{
    if (hn->rec_pos >= HDD_NOR_RECS_PER_SECTOR) {
        hn->phase = hn->rec_other_erased ? PH_SW_EPOCH : PH_SW_ERASE;
        return;
    }
    if (hn->path == PATH_DIRECT) {
        hn->phase = PH_REC;
        return;
    }
    hn->job_slot = hn->slot_next;
    hn->phase = (hn->slot_erased & (1u << hn->job_slot)) ? PH_SLOT_PROG : PH_SLOT_ERASE;
    hn->job_idx = 0;
}

/* up to HDD_NOR_STEP_PAGES programs of the job's non-FFh pages to base; true when all 16 pages are done */
static int prog_pages(hdd_nor_t *hn, uint32_t base, bool *complete)
{
    uint32_t n = 0;
    while (hn->job_idx < PAGES_PER_SECTOR && n < HDD_NOR_STEP_PAGES) {
        const uint8_t *d = hn->buf + hn->job_idx * RU_NOR_PAGE;
        if (!all_ff(d, RU_NOR_PAGE)) {
            if (n_prog(hn, base + hn->job_idx * RU_NOR_PAGE, d, RU_NOR_PAGE) != RU_NOR_OK)
                return HDD_NOR_ERR_WRITE;
            n++;
        }
        hn->job_idx++;
    }
    *complete = hn->job_idx >= PAGES_PER_SECTOR;
    return HDD_NOR_OK;
}

static int job_step(hdd_nor_t *hn)
{
    int rc;
    bool complete;
    switch (hn->phase) {
    case PH_FMT_CHECK: {
        /* the header once more (twice) before the first erase. One valid read is proof enough (a CRC-valid
         * header does not come from read noise): format only if both reads are invalid */
        hdd_nor_hdr_t hd;
        bool valid = false;
        for (unsigned t = 0; t < 2u && !valid; t++) {
            if (n_read(hn, HDD_NOR_HDR_ADDR, &hd, sizeof hd) != RU_NOR_OK)
                return fail_job(hn, HDD_NOR_ERR_READ);
            valid = hdr_valid(hn, &hd);
        }
        if (!valid) {
            hn->phase = PH_FMT_ERASE;
            hn->job_idx = 0;
            return HDD_NOR_OK;
        }
        hn->st.hdr_rescued++;
        int r = hdr_state(hn, &hd);
        if (r != HDD_NOR_OK) { /* the done field could not be read: stay BLANK (no format without a clear header) */
            hn->state = HDD_NOR_BLANK;
            return fail_job(hn, r);
        }
        hn->recover_pending = hn->state == HDD_NOR_READY; /* scan + recovery before the next access */
        fail_job(hn, HDD_NOR_ERR_STATE);
        hn->st.errors--; /* not a NOR error */
        return HDD_NOR_ERR_STATE;
    }
    case PH_FMT_ERASE:
        if (n_erase_start(hn, fmt_erase_addr(hn, hn->job_idx), HDD_NOR_SECTOR, BG_JOB) != RU_NOR_OK)
            return fail_job(hn, HDD_NOR_ERR_WRITE);
        return HDD_NOR_OK;
    case PH_FMT_HDR:
        if (fmt_header(hn) != HDD_NOR_OK)
            return fail_job(hn, HDD_NOR_ERR_WRITE);
        hn->phase = PH_COMPARE;
        return HDD_NOR_OK;
    case PH_EA_ERASE: {
        uint32_t addr, size;
        ea_erase_of(hn, hn->job_idx, &addr, &size);
        if (n_erase_start(hn, addr, size, BG_JOB) != RU_NOR_OK)
            return fail_job(hn, HDD_NOR_ERR_WRITE);
        hn->ea_progress = (int)(hn->job_idx * 100u / (ea_last_idx(hn) + 2u));
        return HDD_NOR_OK;
    }
    case PH_EA_HDR:
        /* the marker: a valid header with HDD_NOR_HDR_F_ERASE_ALL, done byte still FFh = erase-all in progress */
        if (prog_header(hn, HDD_NOR_HDR_F_ERASE_ALL) != HDD_NOR_OK)
            return fail_job(hn, HDD_NOR_ERR_WRITE);
        hn->state = HDD_NOR_EA_PENDING;
        hn->phase = PH_EA_ERASE; /* job_idx is 1 already */
        return HDD_NOR_OK;
    case PH_EA_DONE: {
        static const uint8_t z[HDD_NOR_HDR_EA_DONE_LEN] = {0};
        if (n_prog(hn, HDD_NOR_HDR_ADDR + HDD_NOR_HDR_EA_DONE_OFF, z, sizeof z) != RU_NOR_OK)
            return fail_job(hn, HDD_NOR_ERR_WRITE);
        fmt_ready(hn, true);
        hn->st.erase_alls++;
        hn->ea_progress = 100;
        end_job(hn);
        return HDD_NOR_OK;
    }
    case PH_COMPARE: {
        bool same = true, ff = true;
        uint32_t base = home_addr(hn, hn->job_home);
        for (uint32_t off = 0; off < HDD_NOR_SECTOR; off += RU_NOR_PAGE) {
            if (n_read(hn, base + off, hn->tmp, RU_NOR_PAGE) != RU_NOR_OK)
                return fail_job(hn, HDD_NOR_ERR_READ);
            if (same && memcmp(hn->tmp, hn->buf + off, RU_NOR_PAGE) != 0)
                same = false;
            if (ff && !all_ff(hn->tmp, RU_NOR_PAGE))
                ff = false;
        }
        if (same) {
            hn->st.skipped++;
            end_job(hn);
            return HDD_NOR_OK;
        }
        hn->path = ff ? PATH_DIRECT : PATH_COPY;
        hn->job_crc = crc32_update(0, hn->buf, HDD_NOR_SECTOR);
        path_start(hn);
        return HDD_NOR_OK;
    }
    case PH_SW_ERASE:
        if (n_erase_start(hn, rec_sector_addr(hn, hn->rec_active ^ 1u), HDD_NOR_SECTOR, BG_JOB) != RU_NOR_OK)
            return fail_job(hn, HDD_NOR_ERR_WRITE);
        return HDD_NOR_OK;
    case PH_SW_EPOCH:
        if (write_epoch(hn) != HDD_NOR_OK)
            return fail_job(hn, HDD_NOR_ERR_WRITE);
        path_start(hn);
        return HDD_NOR_OK;
    case PH_SLOT_ERASE:
        if (n_erase_start(hn, slot_addr(hn, hn->job_slot), HDD_NOR_SECTOR, BG_JOB) != RU_NOR_OK)
            return fail_job(hn, HDD_NOR_ERR_WRITE);
        return HDD_NOR_OK;
    case PH_SLOT_PROG:
        hn->slot_erased &= (uint16_t)~(1u << hn->job_slot);
        rc = prog_pages(hn, slot_addr(hn, hn->job_slot), &complete);
        if (rc != HDD_NOR_OK)
            return fail_job(hn, rc);
        if (complete)
            hn->phase = PH_REC;
        return HDD_NOR_OK;
    case PH_REC: {
        uint8_t r[HDD_NOR_REC_SIZE];
        bool copy = hn->path == PATH_COPY;
        build_rec(r, copy ? HDD_NOR_REC_COMMIT : HDD_NOR_REC_INTENT, copy ? hn->job_slot : 0xFFu, hn->seq_next,
                  hn->job_home, hn->job_crc);
        hn->rec_addr = rec_addr_now(hn);
        hn->rec_pos++;
        if (copy)
            hn->open_slot = (int8_t)hn->job_slot;
        if (n_prog(hn, hn->rec_addr, r, sizeof r) != RU_NOR_OK)
            return fail_job(hn, HDD_NOR_ERR_WRITE);
        hn->seq_next++;
        hn->phase = copy ? PH_HOME_ERASE : PH_HOME_PROG;
        hn->job_idx = 0;
        return HDD_NOR_OK;
    }
    case PH_HOME_ERASE:
        if (n_erase_start(hn, home_addr(hn, hn->job_home), HDD_NOR_SECTOR, BG_JOB) != RU_NOR_OK)
            return fail_job(hn, HDD_NOR_ERR_WRITE);
        return HDD_NOR_OK;
    case PH_HOME_PROG:
        rc = prog_pages(hn, home_addr(hn, hn->job_home), &complete);
        if (rc != HDD_NOR_OK)
            return fail_job(hn, rc);
        if (complete)
            hn->phase = PH_DONE;
        return HDD_NOR_OK;
    case PH_DONE:
        if (prog_done(hn, hn->rec_addr) != HDD_NOR_OK)
            return fail_job(hn, HDD_NOR_ERR_WRITE);
        if (hn->path == PATH_COPY) {
            hn->open_slot = -1;
            hn->slot_next = (uint8_t)((hn->job_slot + 1u) % hn->lay.slots);
            hn->st.copy++;
        } else {
            hn->st.direct++;
        }
        end_job(hn);
        return HDD_NOR_OK;
    default:
        end_job(hn);
        return HDD_NOR_OK;
    }
}

/* the next background erase target, or BG_NONE */
static int bg_target(const hdd_nor_t *hn)
{
    if (hn->state != HDD_NOR_READY || hn->recover_pending || !hn->bg_allowed)
        return BG_NONE;
    if (!hn->rec_other_erased)
        return BG_REC;
    for (uint32_t i = 0; i < hn->lay.slots; i++) {
        uint32_t k = (hn->slot_next + i) % hn->lay.slots;
        if (!(hn->slot_erased & (1u << k)) && (int)k != hn->open_slot)
            return (int)k;
    }
    return BG_NONE;
}

bool hdd_nor_idle_work(const hdd_nor_t *hn)
{
    return hn->erasing || bg_target(hn) != BG_NONE;
}

int hdd_nor_step(hdd_nor_t *hn)
{
    if (hn->erasing) {
        int r = poll_erase(hn);
        if (r > 1) { /* an error: the job ends, the erase stays in flight (polled again before any access) */
            hn->st.errors += hn->job ? 0u : 1u;
            return hn->job ? fail_job(hn, r) : r;
        }
        return HDD_NOR_OK;
    }
    if (hn->job)
        return job_step(hn);
    int t = bg_target(hn);
    if (t == BG_NONE)
        return HDD_NOR_OK;
    uint32_t addr = t == BG_REC ? rec_sector_addr(hn, hn->rec_active ^ 1u) : slot_addr(hn, (uint32_t)t);
    if (n_erase_start(hn, addr, HDD_NOR_SECTOR, t) != RU_NOR_OK) {
        hn->st.errors++;
        return HDD_NOR_ERR_WRITE;
    }
    return HDD_NOR_OK;
}

int hdd_nor_flush(hdd_nor_t *hn)
{
    uint32_t guard = 0;
    while (hn->job) {
        int rc = hdd_nor_step(hn);
        if (rc != HDD_NOR_OK)
            return rc;
        if (hn->erasing)
            hn->st.wait_polls++;
        if (++guard > HDD_NOR_WAIT_POLLS)
            return fail_job(hn, HDD_NOR_ERR_WRITE);
    }
    return HDD_NOR_OK;
}

int hdd_nor_put_sync(hdd_nor_t *hn, uint32_t h, const uint8_t *new_data)
{
    int rc = hdd_nor_flush(hn);
    if (rc != HDD_NOR_OK)
        return rc;
    rc = hdd_nor_put_begin(hn, h, new_data);
    if (rc != HDD_NOR_OK)
        return rc;
    return hdd_nor_flush(hn);
}

/* ---- reading ---- */

int hdd_nor_read(hdd_nor_t *hn, uint32_t lba, uint32_t count, uint8_t *buf)
{
    if (!usable(hn))
        return HDD_NOR_ERR_STATE;
    if (lba > hn->g.sectors || count > hn->g.sectors - lba)
        return HDD_NOR_ERR_ARG;
    for (uint32_t i = 0; i < count; i++, buf += HDD_NOR_DOS_SECTOR) {
        uint32_t s = lba + i, h = s / HDD_NOR_DOS_PER_HOME, off = (s % HDD_NOR_DOS_PER_HOME) * HDD_NOR_DOS_SECTOR;
        if (hn->job && h == hn->job_home) {
            memcpy(buf, hn->buf + off, HDD_NOR_DOS_SECTOR);
        } else if (hn->state == HDD_NOR_BLANK || hn->state == HDD_NOR_EA_PENDING) {
            memset(buf, 0x00, HDD_NOR_DOS_SECTOR);
        } else {
            int rc = ensure_recovered(hn); /* a failed job may have left its home half written */
            if (rc == HDD_NOR_OK)
                rc = wait_idle(hn);
            if (rc != HDD_NOR_OK)
                return rc;
            if (n_read(hn, home_addr(hn, h) + off, buf, HDD_NOR_DOS_SECTOR) != RU_NOR_OK)
                return HDD_NOR_ERR_READ;
        }
    }
    return HDD_NOR_OK;
}

/* ---- whole-chip erase ---- */

int hdd_nor_erase_all_begin(hdd_nor_t *hn)
{
    if (hn->state == HDD_NOR_UNSUPPORTED || hn->job)
        return HDD_NOR_ERR_STATE;
    /* an interrupted one (marker header present) is resumed after its marker; else from sector 0 */
    hn->job_idx = hn->state == HDD_NOR_EA_PENDING ? 1u : 0u;
    if (hn->state != HDD_NOR_EA_PENDING)
        hn->state = HDD_NOR_BLANK; /* the first step erases the header; until the marker: reads 00h, no journal */
    hn->recover_pending = false;
    hn->upload_incomplete = false;
    hn->fully_erased = false;
    hn->job = true;
    hn->job_home = 0xFFFFFFFFu;
    hn->path = PATH_ERASE_ALL;
    hn->phase = PH_EA_ERASE;
    hn->ea_progress = 0;
    return HDD_NOR_OK;
}

bool hdd_nor_erase_pending(const hdd_nor_t *hn)
{
    return hn->state == HDD_NOR_EA_PENDING;
}

int hdd_nor_erase_all_progress(const hdd_nor_t *hn)
{
    return hn->ea_progress;
}

/* ---- upload ---- */

int hdd_nor_upload_begin(hdd_nor_t *hn)
{
    if (hn->state == HDD_NOR_UNSUPPORTED || hn->job)
        return HDD_NOR_ERR_STATE;
    int rc = wait_idle(hn);
    if (rc != HDD_NOR_OK)
        return rc;
    if (hn->state == HDD_NOR_EA_PENDING) {
        return HDD_NOR_ERR_WPROT; /* only hdd_nor_erase_all_begin resumes an interrupted erase-all */
    } else if (hn->state != HDD_NOR_READY) {
        rc = format_sync(hn);
        if (rc != HDD_NOR_OK)
            return rc;
    } else if (ensure_recovered(hn) != HDD_NOR_OK) {
        return HDD_NOR_ERR_WRITE;
    }
    hn->bg_allowed = true;
    rc = append_sync(hn, HDD_NOR_REC_UPLOAD_BEGIN, 0xFFu, 0xFFFFFFFFu, 0u, NULL);
    if (rc != HDD_NOR_OK)
        return rc;
    hn->upload_incomplete = true;
    hn->up_block_mask = 0;
    return HDD_NOR_OK;
}

bool hdd_nor_block64_start(const hdd_nor_t *hn, uint32_t h0)
{
    /* only layouts whose region allows 64 KB erases (ea_unit 64 KB: C: on the NOR); B: (4 KB unit, region base not
     * 64 KB aligned in the program flash) never gets one - load_sector erases its homes one by one */
    return hn->lay.ea_unit == RU_NOR_BLOCK64 && h0 < hn->g.homes && hn->g.homes - h0 >= RU_NOR_BLOCK64 / HDD_NOR_SECTOR &&
           home_addr(hn, h0) % RU_NOR_BLOCK64 == 0u;
}

int hdd_nor_load_block64(hdd_nor_t *hn, uint32_t h0)
{
    if (hn->state != HDD_NOR_READY || !hn->upload_incomplete)
        return HDD_NOR_ERR_STATE;
    if (ensure_recovered(hn) != HDD_NOR_OK)
        return HDD_NOR_ERR_WRITE;
    if (!hdd_nor_block64_start(hn, h0))
        return HDD_NOR_ERR_ARG;
    hn->up_block_mask = 0;
    int rc = erase_sync(hn, home_addr(hn, h0), RU_NOR_BLOCK64);
    if (rc != HDD_NOR_OK)
        return rc;
    hn->up_block_home = h0;
    hn->up_block_mask = 0xFFFFu;
    return HDD_NOR_OK;
}

int hdd_nor_load_sector(hdd_nor_t *hn, uint32_t h, const uint8_t *data)
{
    if (hn->state != HDD_NOR_READY || !hn->upload_incomplete)
        return HDD_NOR_ERR_STATE;
    if (ensure_recovered(hn) != HDD_NOR_OK)
        return HDD_NOR_ERR_WRITE;
    if (h >= hn->g.homes)
        return HDD_NOR_ERR_ARG;
    int rc;
    uint32_t bit = h - hn->up_block_home;
    if (h >= hn->up_block_home && bit < 16u && (hn->up_block_mask & (1u << bit))) {
        hn->up_block_mask &= (uint16_t)~(1u << bit); /* erased by load_block64 */
        rc = wait_idle(hn);
    } else {
        rc = erase_sync(hn, home_addr(hn, h), HDD_NOR_SECTOR);
    }
    if (rc == HDD_NOR_OK)
        rc = prog_sector(hn, home_addr(hn, h), data);
    for (uint32_t off = 0; rc == HDD_NOR_OK && off < HDD_NOR_SECTOR; off += RU_NOR_PAGE) {
        if (n_read(hn, home_addr(hn, h) + off, hn->tmp, RU_NOR_PAGE) != RU_NOR_OK)
            rc = HDD_NOR_ERR_READ;
        else if (memcmp(hn->tmp, data + off, RU_NOR_PAGE) != 0)
            rc = HDD_NOR_ERR_WRITE; /* verify */
    }
    return rc;
}

int hdd_nor_upload_end(hdd_nor_t *hn)
{
    if (hn->state != HDD_NOR_READY || !hn->upload_incomplete)
        return HDD_NOR_ERR_STATE;
    if (ensure_recovered(hn) != HDD_NOR_OK || !hn->upload_incomplete)
        return HDD_NOR_ERR_WRITE;
    int rc = append_sync(hn, HDD_NOR_REC_UPLOAD_END, 0xFFu, 0xFFFFFFFFu, 0u, NULL);
    if (rc != HDD_NOR_OK)
        return rc;
    hn->upload_incomplete = false;
    return HDD_NOR_OK;
}
