/* bdrive.c - drive B: in the program flash (U5 task 3). See bdrive.h. */
#include "rp2atu/bdrive.h"

#include <string.h>

#include "rp2atu/fat12_blank.h"

#define SEC BLOCKDEV_SECTOR_SIZE

static uint8_t fail(bdrive_t *d, int err)
{
    d->err = err;
    d->state = BDRIVE_FAILED;
    return d->state;
}

static bool all_ff(const uint8_t *p, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        if (p[i] != 0xFFu)
            return false;
    return true;
}

uint8_t bdrive_open(bdrive_t *d, ru_nor_t *nor, const hdd_cache_store_t *store, uint32_t image_end)
{
    /* hn is left to hdd_nor_open_layout (it keeps a clock set before) */
    d->state = BDRIVE_NONE;
    d->err = 0;
    d->erase_all = false;
    d->changed = false;
    d->prepared = false;
    d->prep_steps = 0u;
    if (!RP2ATU_FLASH_IMAGE_FITS(image_end)) {
        d->state = BDRIVE_OVERLAP; /* never touch the region the running image reaches into */
        return d->state;
    }
    if (nor == NULL || store == NULL)
        return fail(d, HDD_NOR_ERR_ARG);
    hdd_nor_layout_t l;
    hdd_nor_layout_floppy720(&l);
    int rc = hdd_nor_open_layout(&d->hn, nor, &l);
    if (rc != HDD_NOR_OK)
        return fail(d, rc);
    if (!hdd_cache_init(&d->hc, &d->hn, store))
        return fail(d, HDD_NOR_ERR_ARG);
    hdd_cache_blockdev(&d->hc, &d->cache_bd);
    switch (d->hn.state) {
    case HDD_NOR_INCOMPATIBLE:
        d->state = BDRIVE_INCOMPATIBLE;
        return d->state;
    case HDD_NOR_BLANK:
    case HDD_NOR_EA_PENDING:
        d->erase_all = true;
        d->state = BDRIVE_PREPARE;
        return d->state;
    case HDD_NOR_READY: {
        uint8_t sec[SEC];
        rc = hdd_nor_read(&d->hn, 0u, 1u, sec);
        if (rc != HDD_NOR_OK)
            return fail(d, rc);
        d->state = all_ff(sec, SEC) ? BDRIVE_PREPARE : BDRIVE_READY;
        return d->state;
    }
    default: /* UNSUPPORTED: a region of the wrong size */
        return fail(d, HDD_NOR_ERR_STATE);
    }
}

/* the template sectors first .. last through the cache, then a flush */
static int write_template(bdrive_t *d, uint32_t first, uint32_t last, uint32_t serial)
{
    uint8_t sec[SEC];
    for (uint32_t lba = first; lba <= last; lba++) {
        fat12_blank_sector(lba, serial, sec);
        int rc = hdd_cache_write(&d->hc, lba, 1u, sec);
        if (rc != BLOCKDEV_OK)
            return rc;
    }
    return hdd_cache_flush(&d->hc);
}

uint8_t bdrive_prepare(bdrive_t *d, uint32_t serial)
{
    if (d->state != BDRIVE_PREPARE)
        return d->state;
    if (d->erase_all) {
        hdd_cache_invalidate(&d->hc);
        int rc = hdd_nor_erase_all_begin(&d->hn);
        if (rc != HDD_NOR_OK)
            return fail(d, rc);
        d->prep_steps = 0u;
        while (hdd_nor_busy(&d->hn)) {
            if (++d->prep_steps > BDRIVE_PREP_STEPS_MAX)
                return fail(d, HDD_NOR_ERR_TIMEOUT);
            rc = hdd_nor_step(&d->hn);
            if (rc != HDD_NOR_OK)
                return fail(d, rc);
        }
        if (d->hn.state != HDD_NOR_READY || !d->hn.fully_erased)
            return fail(d, HDD_NOR_ERR_WRITE);
        d->erase_all = false;
    }
    /* the sectors 8-13 of the root directory (home 1), then the boot sector, the FATs and the first root sector
     * (home 0): sector 0 last, see bdrive.h */
    int rc = write_template(d, 8u, FAT12_BLANK_SECTORS - 1u, serial);
    if (rc == BLOCKDEV_OK)
        rc = write_template(d, 0u, 7u, serial);
    if (rc != BLOCKDEV_OK)
        return fail(d, rc);
    d->prepared = true;
    d->state = BDRIVE_READY;
    return d->state;
}

/* ---- the blockdev ---- */

static int bd_read(void *ctx, uint32_t lba, uint32_t n, uint8_t *buf)
{
    bdrive_t *d = ctx;
    if (d->state != BDRIVE_READY)
        return BLOCKDEV_ERR_NO_MEDIA;
    return hdd_cache_read(&d->hc, lba, n, buf);
}

static int bd_write(void *ctx, uint32_t lba, uint32_t n, const uint8_t *buf)
{
    bdrive_t *d = ctx;
    if (d->state != BDRIVE_READY)
        return BLOCKDEV_ERR_NO_MEDIA;
    return hdd_cache_write(&d->hc, lba, n, buf);
}

static bool bd_geometry(void *ctx, uint16_t *cyl, uint8_t *heads, uint8_t *spt, bool *write_protected)
{
    bdrive_t *d = ctx;
    if (d->state != BDRIVE_READY)
        return false;
    return d->cache_bd.geometry(d->cache_bd.ctx, cyl, heads, spt, write_protected);
}

static bool bd_take_changed(void *ctx)
{
    bdrive_t *d = ctx;
    bool c = d->changed;
    d->changed = false;
    return c;
}

/* AH=05h: accepted without writing - FORMAT then writes the boot sector, the FATs and the root with AH=03h */
static int bd_format_track(void *ctx, uint16_t cyl, uint8_t head)
{
    bdrive_t *d = ctx;
    (void)cyl;
    (void)head;
    return d->state == BDRIVE_READY ? BLOCKDEV_OK : BLOCKDEV_ERR_NO_MEDIA;
}

void bdrive_blockdev(bdrive_t *d, blockdev_t *out)
{
    out->read = bd_read;
    out->write = bd_write;
    out->geometry = bd_geometry;
    out->take_changed = bd_take_changed;
    out->ctx = d;
    out->format_track = bd_format_track;
    d->changed = true; /* "changed" once after every attach */
}

bool bdrive_ready(const bdrive_t *d)
{
    return d != NULL && d->state == BDRIVE_READY && d->hn.g.sectors == 1440u;
}

const char *bdrive_state_name(uint8_t state)
{
    switch (state) {
    case BDRIVE_READY: return "ready";
    case BDRIVE_PREPARE: return "prepare";
    case BDRIVE_INCOMPATIBLE: return "incompatible format";
    case BDRIVE_OVERLAP: return "image overlaps B:";
    case BDRIVE_FAILED: return "failed";
    default: return "none";
    }
}
