/* blockdev.c - block device helpers and the RAM backend (test backend). See blockdev.h. */
#include "rp2atu/blockdev.h"

#include <string.h>

bool blockdev_floppy_geometry(uint32_t size, uint16_t *cyl, uint8_t *heads, uint8_t *spt)
{
    static const struct {
        uint32_t size;
        uint16_t cyl;
        uint8_t heads;
        uint8_t spt;
    } formats[] = {
        {163840u, 40u, 1u, 8u},   /* 160K */
        {184320u, 40u, 1u, 9u},   /* 180K */
        {327680u, 40u, 2u, 8u},   /* 320K */
        {368640u, 40u, 2u, 9u},   /* 360K */
        {737280u, 80u, 2u, 9u},   /* 720K */
        {1228800u, 80u, 2u, 15u}, /* 1.2M */
        {1474560u, 80u, 2u, 18u}, /* 1.44M */
        {2949120u, 80u, 2u, 36u}, /* 2.88M */
    };
    for (size_t i = 0; i < sizeof formats / sizeof formats[0]; i++) {
        if (formats[i].size == size) {
            *cyl = formats[i].cyl;
            *heads = formats[i].heads;
            *spt = formats[i].spt;
            return true;
        }
    }
    return false;
}

bool blockdev_flash_floppy_geometry(uint32_t size, uint16_t *cyl, uint8_t *heads, uint8_t *spt)
{
    if (size != 737280u && size != 1474560u && size != 2949120u)
        return false;
    return blockdev_floppy_geometry(size, cyl, heads, spt);
}

/* True if sectors [lba, lba + n) lie inside the image (overflow-safe). */
static bool ram_in_range(const blockdev_ram_t *s, uint32_t lba, uint32_t n)
{
    uint64_t end = ((uint64_t)lba + n) * BLOCKDEV_SECTOR_SIZE;
    return end <= s->size;
}

static int ram_read(void *ctx, uint32_t lba, uint32_t n, uint8_t *buf)
{
    blockdev_ram_t *s = ctx;
    if (s->image == NULL)
        return BLOCKDEV_ERR_NO_MEDIA;
    if (!ram_in_range(s, lba, n))
        return BLOCKDEV_ERR_SECTOR_NOT_FOUND;
    if (n != 0u)
        memcpy(buf, &s->image[lba * BLOCKDEV_SECTOR_SIZE], (size_t)n * BLOCKDEV_SECTOR_SIZE);
    return BLOCKDEV_OK;
}

static int ram_write(void *ctx, uint32_t lba, uint32_t n, const uint8_t *buf)
{
    blockdev_ram_t *s = ctx;
    if (s->image == NULL)
        return BLOCKDEV_ERR_NO_MEDIA;
    if (s->write_protected)
        return BLOCKDEV_ERR_WRITE_PROTECTED;
    if (!ram_in_range(s, lba, n))
        return BLOCKDEV_ERR_SECTOR_NOT_FOUND;
    if (n != 0u)
        memcpy(&s->image[lba * BLOCKDEV_SECTOR_SIZE], buf, (size_t)n * BLOCKDEV_SECTOR_SIZE);
    return BLOCKDEV_OK;
}

static bool ram_geometry(void *ctx, uint16_t *cyl, uint8_t *heads, uint8_t *spt, bool *write_protected)
{
    blockdev_ram_t *s = ctx;
    if (s->image == NULL || !blockdev_floppy_geometry(s->size, cyl, heads, spt))
        return false;
    *write_protected = s->write_protected;
    return true;
}

static bool ram_take_changed(void *ctx)
{
    blockdev_ram_t *s = ctx;
    bool changed = s->changed;
    s->changed = false;
    return changed;
}

void blockdev_ram_init(blockdev_t *bd, void *state, uint8_t *image, uint32_t size)
{
    blockdev_ram_t *s = state;
    s->image = image;
    s->size = size;
    s->write_protected = false;
    s->changed = true;
    bd->read = ram_read;
    bd->write = ram_write;
    bd->geometry = ram_geometry;
    bd->take_changed = ram_take_changed;
    bd->ctx = s;
    bd->format_track = NULL; /* AH=05h: write protected (as before U5) */
}
