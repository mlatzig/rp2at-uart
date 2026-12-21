/* bdrive.h - drive B: (U5 task 3): a 720 KB floppy
 * in the program flash of the Zero, stored with the C: store hdd_nor in the layout "Floppy 720K" (journal, "every 4 KB
 * sector old or new") behind its own write-back cache hdd_cache, plus the blockdev_t that the machine takes as drive 1.
 * Host-testable C11, no globals; the platform gives the ru_nor_t of the region (board: the program flash adapter,
 * size RP2ATU_FLASH_B_SIZE, addresses relative to RP2ATU_FLASH_B_BASE; host: sim_nor) and the line storage of the cache
 * (board: PSRAM A0000h-DFFFFh, BDRIVE_CACHE_LINES lines; host: RAM).
 *
 * Open (bdrive_open, machine stopped):
 *   - first the flash guard: if the running firmware image ends past RP2ATU_FLASH_IMAGE_END
 *     (RP2ATU_FLASH_IMAGE_FITS) the region is never read, erased or attached: BDRIVE_OVERLAP;
 *   - hdd_nor_open_layout(floppy720) - an open journal record is completed here (recovery);
 *   - BLANK (erased, foreign content - remains of an older firmware - or a C: header), or EA_PENDING (an interrupted
 *     erase-all): BDRIVE_PREPARE with an erase-all first;
 *   - READY whose sector 0 still reads all FFh (the empty disk was not written completely - a power cut after the
 *     erase-all): BDRIVE_PREPARE without the erase-all;
 *   - INCOMPATIBLE (a valid B: header of another version/geometry - user data): BDRIVE_INCOMPATIBLE, never formatted
 *     automatically, not attached;
 *   - an error of the flash (or UNSUPPORTED, a wrong region size): BDRIVE_FAILED, not attached;
 *   - else BDRIVE_READY.
 * Prepare (bdrive_prepare, blocking - the platform shows "Preparing drive B: (first start)"): the erase-all of the
 * region through the step machine of hdd_nor (192 sectors of 4 KB, 194 steps - "fully erased", so the first writes to
 * B: run DIRECT), then the empty FAT12 disk (fat12_blank.h) through the cache: sectors 8-13 first and flushed, then 0-7
 * and flushed - the boot sector is written last, so "sector 0 all FFh" (the PREPARE test of the open) holds until the
 * whole template is on the flash. A power cut anywhere in it: the next open finds BLANK/EA_PENDING or the FFh boot
 * sector and starts over. READY afterwards (or FAILED on a flash error).
 *
 * The blockdev (bdrive_blockdev; it sets the change line: once "changed" after every attach): in BDRIVE_READY the
 * read/write of the cache (a write may return HDD_CACHE_RETRY - the BIOS handles it like C:), geometry 80 x 2 x 9, not
 * write protected (except while the store refuses writes), format_track (INT 13h AH=05h) accepted without writing;
 * in any other state no medium (BLOCKDEV_ERR_NO_MEDIA, no geometry). Errors are the cache's hard disk codes and go to
 * INT 13h unchanged: 10h (flash read; a floppy CRC error), 20h (controller failure) - both valid floppy
 * codes - and CCh "write fault" for a failed write-back, which is no floppy code: DOS reports it as "General failure"
 * (accepted, not mapped).
 *
 * Known edge case: a READY B: whose sector 0 is all FFh is treated as an interrupted first prepare and
 * re-templated (sectors 0-13: boot sector, FATs, root) - an image restored with a blank sector 0 loses its FAT/root.
 *
 * Main loop and restart paths as C: - the platform calls hdd_cache_tick(&d->hc, now) once per round,
 * hdd_cache_sync_request at every cold POST, hdd_cache_flush before a restart; hdd_cache_unsynced(&d->hc) is a second
 * source of the LED "unsaved". An optional clock: hdd_nor_set_clock(&d->hn, ...) before bdrive_open (kept by the
 * open), hdd_cache_set_clock(&d->hc, ...) after it. */
#ifndef RP2ATU_BDRIVE_H
#define RP2ATU_BDRIVE_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/blockdev.h"
#include "rp2atu/flash_layout.h"
#include "rp2atu/hdd_cache.h"
#include "rp2atu/hdd_nor.h"
#include "rp2atu/nor.h"

#define BDRIVE_CACHE_LINES 64u          /* 256 KB: 16 sets of 4 ways (board: PSRAM A0000h-DFFFFh) */
#define BDRIVE_PREP_STEPS_MAX 1000000u  /* hdd_nor steps of the erase-all before the prepare gives up (FAILED) */

/* bdrive_t.state */
#define BDRIVE_NONE 0u         /* not opened (no B: on this platform) */
#define BDRIVE_READY 1u        /* attach as drive 1 */
#define BDRIVE_PREPARE 2u      /* bdrive_prepare first (first start: erase-all + empty disk) */
#define BDRIVE_INCOMPATIBLE 3u /* a B: of another format: not attached, data kept */
#define BDRIVE_OVERLAP 4u      /* the running image reaches into the B: region: never touched */
#define BDRIVE_FAILED 5u       /* flash error (bdrive_t.err): not attached */

typedef struct {
    hdd_nor_t hn;
    hdd_cache_t hc;
    blockdev_t cache_bd;  /* hdd_cache_blockdev(&hc) */
    uint8_t state;        /* BDRIVE_* */
    int err;              /* FAILED: the hdd_nor / hdd_cache error */
    bool erase_all;       /* PREPARE: the region needs an erase-all first */
    bool changed;         /* the change line (INT 13h AH=16h) */
    bool prepared;        /* bdrive_prepare completed since the open (the first start) */
    uint32_t prep_steps;  /* hdd_nor steps of the last erase-all */
} bdrive_t;

/* Opens B: on nor (the region, see above) with the line storage of the cache (copied; BDRIVE_CACHE_LINES lines on the
 * board). image_end = flash offset where the running firmware image ends (host: 0). Returns the new state
 * (BDRIVE_READY, _PREPARE, _INCOMPATIBLE, _OVERLAP, _FAILED). Reads the region (and may complete an open journal
 * record), writes nothing else. */
uint8_t bdrive_open(bdrive_t *d, ru_nor_t *nor, const hdd_cache_store_t *store, uint32_t image_end);
/* BDRIVE_PREPARE: erase-all (if needed) + the empty 720 KB disk with this volume serial number; blocking. Returns the
 * new state (READY or FAILED); any other state is returned unchanged. */
uint8_t bdrive_prepare(bdrive_t *d, uint32_t serial);
/* The blockdev_t of the drive (for machine_attach_drive(m, 1, ...)); sets the change line. */
void bdrive_blockdev(bdrive_t *d, blockdev_t *out);
/* B: is attached (BDRIVE_READY, 720 KB) - U5 task 4 */
bool bdrive_ready(const bdrive_t *d);
/* "ready", "prepare", "incompatible format", "image overlaps B:", "failed", "none" */
const char *bdrive_state_name(uint8_t state);

#endif
