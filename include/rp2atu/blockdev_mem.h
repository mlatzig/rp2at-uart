/* blockdev_mem.h - read-only block device over a byte array: the flash floppy - XIP flash on the Pico, a file buffer
 * on the host. Host-testable C11, no globals.
 *
 * The geometry follows from the size: 1474560 -> 80/2/18 (1.44M), 737280 -> 80/2/9 (720K), 2949120 -> 80/2/36
 * (2.88M); any other size (or data NULL) makes init fail. The medium is read-only: a write whose data equal the
 * sectors already there succeeds without effect (FreeDOS rewrites unchanged directory entries on FCB close, U2b), any
 * other write returns BLOCKDEV_ERR_WRITE_PROTECTED (03h, passed on by INT 13h unchanged); geometry() therefore reports
 * write_protected = false. The change line is set once after init (a
 * freshly inserted medium, as with the RAM backend). */
#ifndef RP2ATU_BLOCKDEV_MEM_H
#define RP2ATU_BLOCKDEV_MEM_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/blockdev.h"

typedef struct {
    blockdev_t dev;        /* callbacks, ctx = this instance */
    const uint8_t *data;
    uint32_t size;         /* bytes */
    uint16_t cyl;
    uint8_t heads;
    uint8_t spt;
    bool changed;
} blockdev_mem_t;

/* Builds the device over data (size bytes, kept by the caller for the device's lifetime). false = unsupported size or
 * data NULL (d then holds no usable device). */
bool blockdev_mem_init(blockdev_mem_t *d, const uint8_t *data, uint32_t size);
/* The block device interface of d (for machine_attach_drive). */
const blockdev_t *blockdev_mem_dev(blockdev_mem_t *d);

#endif
