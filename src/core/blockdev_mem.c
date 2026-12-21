/* blockdev_mem.c - read-only block device over a byte array (the flash floppy). See blockdev_mem.h. */
#include "rp2atu/blockdev_mem.h"

#include <string.h>

static int mem_read(void *ctx, uint32_t lba, uint32_t n, uint8_t *buf)
{
    const blockdev_mem_t *d = ctx;
    if (((uint64_t)lba + n) * BLOCKDEV_SECTOR_SIZE > d->size)
        return BLOCKDEV_ERR_SECTOR_NOT_FOUND;
    if (n != 0u)
        memcpy(buf, &d->data[lba * BLOCKDEV_SECTOR_SIZE], (size_t)n * BLOCKDEV_SECTOR_SIZE);
    return BLOCKDEV_OK;
}

/* The medium stays read-only, but a write whose data equal the sectors already there succeeds (nothing changes):
 * FreeDOS rewrites the unchanged directory entry on every FCB close (FcbClose -> DosSetFtimeSft), so GW-BASIC's LOAD
 * would otherwise end in "Disk write protected" and a hanging SYSTEM (U2b task 2). Any changed sector refuses the
 * whole request with 03h. Risk: a program that probes write protection by writing a sector back unchanged sees a
 * writable disk; its first real change still gets 03h. */
static int mem_write(void *ctx, uint32_t lba, uint32_t n, const uint8_t *buf)
{
    const blockdev_mem_t *d = ctx;
    if (((uint64_t)lba + n) * BLOCKDEV_SECTOR_SIZE > d->size)
        return BLOCKDEV_ERR_SECTOR_NOT_FOUND;
    if (n != 0u && memcmp(buf, &d->data[lba * BLOCKDEV_SECTOR_SIZE], (size_t)n * BLOCKDEV_SECTOR_SIZE) != 0)
        return BLOCKDEV_ERR_WRITE_PROTECTED;
    return BLOCKDEV_OK;
}

static bool mem_geometry(void *ctx, uint16_t *cyl, uint8_t *heads, uint8_t *spt, bool *write_protected)
{
    const blockdev_mem_t *d = ctx;
    *cyl = d->cyl;
    *heads = d->heads;
    *spt = d->spt;
    *write_protected = false; /* not up front: mem_write decides per request (identical data succeed) */
    return true;
}

static bool mem_take_changed(void *ctx)
{
    blockdev_mem_t *d = ctx;
    bool changed = d->changed;
    d->changed = false;
    return changed;
}

bool blockdev_mem_init(blockdev_mem_t *d, const uint8_t *data, uint32_t size)
{
    memset(d, 0, sizeof *d);
    if (data == NULL || !blockdev_flash_floppy_geometry(size, &d->cyl, &d->heads, &d->spt))
        return false;
    d->data = data;
    d->size = size;
    d->changed = true;
    d->dev.read = mem_read;
    d->dev.write = mem_write;
    d->dev.geometry = mem_geometry;
    d->dev.take_changed = mem_take_changed;
    d->dev.ctx = d;
    return true;
}

const blockdev_t *blockdev_mem_dev(blockdev_mem_t *d)
{
    return &d->dev;
}
