/* blockdev.h - block device interface for the emulated floppy drives. Fixed 512-byte sectors addressed by LBA; the BIOS
 * (INT 13h) converts CHS to LBA with the geometry reported here. Backends: RAM image (this file, for
 * tests), flash diskette (blockdev_mem), drive B: (bdrive.h), the hard disk C: (hdd_cache.h).
 * Host-testable C11, no globals.
 *
 * Return values of read/write are INT 13h status codes (0 = ok), so the BIOS can pass them on unchanged:
 * BLOCKDEV_ERR_SECTOR_NOT_FOUND (04h) for an LBA range outside the medium, BLOCKDEV_ERR_WRITE_PROTECTED (03h),
 * BLOCKDEV_ERR_NO_MEDIA (80h, "timeout / not ready") when no medium is present.
 */
#ifndef RP2ATU_BLOCKDEV_H
#define RP2ATU_BLOCKDEV_H

#include <stdbool.h>
#include <stdint.h>

#define BLOCKDEV_SECTOR_SIZE 512u

#define BLOCKDEV_OK 0x00
#define BLOCKDEV_ERR_WRITE_PROTECTED 0x03
#define BLOCKDEV_ERR_SECTOR_NOT_FOUND 0x04
#define BLOCKDEV_ERR_NO_MEDIA 0x80

typedef struct {
    /* n sectors from lba into buf (n * 512 bytes). 0 = ok, else INT 13h status; n = 0 is a no-op returning 0. */
    int (*read)(void *ctx, uint32_t lba, uint32_t n, uint8_t *buf);
    int (*write)(void *ctx, uint32_t lba, uint32_t n, const uint8_t *buf);
    /* Floppy geometry of the medium; false = no medium / unknown size (outputs untouched then). */
    bool (*geometry)(void *ctx, uint16_t *cyl, uint8_t *heads, uint8_t *spt, bool *write_protected);
    /* Disk change line: true once after a medium change (reading it clears it). */
    bool (*take_changed)(void *ctx);
    void *ctx;
    /* U5 task 3 (last member, so positional initialisers leave it NULL): INT 13h AH=05h "format track" on a writable
     * floppy - 0 or an INT 13h status. NULL = the medium cannot be formatted (the BIOS answers 03h, write protected:
     * A: in the program flash). Drive B: (bdrive.h) accepts it without writing anything; FORMAT then writes the boot
     * sector, the FATs and the root directory with AH=03h. */
    int (*format_track)(void *ctx, uint16_t cyl, uint8_t head);
} blockdev_t;

/* RAM backend state (test backend): the image lives in the caller's buffer and is modified in place by writes. The
 * geometry is derived from the size (standard PC floppy formats 160K/180K/320K/360K/720K/1.2M/1.44M/2.88M; any
 * other size reports no geometry but stays readable/writable by LBA). changed starts true (a freshly inserted medium,
 * like a real drive's change line after power-on); write_protected starts false - both may be set by the test
 * directly. */
typedef struct {
    uint8_t *image;
    uint32_t size;          /* bytes */
    bool write_protected;
    bool changed;
} blockdev_ram_t;

/* state must point to a blockdev_ram_t (kept by the caller for the lifetime of bd); fills bd's callbacks. */
void blockdev_ram_init(blockdev_t *bd, void *state, uint8_t *image, uint32_t size);

/* Standard PC floppy geometry for an image size in bytes; false if the size is none of the formats above. */
bool blockdev_floppy_geometry(uint32_t size, uint16_t *cyl, uint8_t *heads, uint8_t *spt);
/* The same for the 3.5-inch formats the flash floppy and the stick images take (720K, 1.44M, 2.88M); false for any
 * other size (outputs untouched then). */
bool blockdev_flash_floppy_geometry(uint32_t size, uint16_t *cyl, uint8_t *heads, uint8_t *spt);

#endif
