/* bflash.h - the ru_nor_t port of drive B:'s region in the program flash of the RP2040-Zero (U5 task 6). The region
 * is RP2ATU_FLASH_B_BASE .. + RP2ATU_FLASH_B_SIZE
 * (flash_layout.h, 13F000h-1FEFFFh); port addresses are relative to its start. bdrive.h runs the store layout
 * "Floppy 720K" (hdd_nor) on it.
 *
 *   read        memcpy from the uncached XIP alias (XIP_NOCACHE_NOALLOC_BASE): no eviction of core 0/1 code from the
 *               16 KB XIP cache, never stale after a program/erase.
 *   prog        per 256-byte page: the page buffer is filled with FFh, the data copied to its place, the whole page
 *               programmed (FFh programs nothing - so 32-byte journal records and the "done" byte of hdd_nor can be
 *               programmed into a page that already holds data). A range across page ends is split (one
 *               flash_safe_execute per page). Never verified here (hdd_nor reads back what it needs).
 *   erase /     synchronous: one flash_safe_execute(flash_range_erase) per 4 KB sector; a 64 KB request becomes 16
 *   erase_start such calls (core 1 runs between them; the B: layout never asks for 64 KB - its erase unit is 4 KB).
 *   busy        always 0 (nothing runs in the background); sync 0.
 * Every program/erase: core 0 with interrupts off, core 1 parked in the SDK's lockout handler (term_core1.c registers
 * it as the victim), at most one 4 KB erase (typ. 33 ms on the board's flash, datasheet max 400 ms) or one page
 * (~0.5 ms) per flash_safe_execute. Core 0 thread mode only (the main loop, the CPU's INT 13h path, the start).
 *
 * Flash guard: bflash_port() itself checks RP2ATU_FLASH_IMAGE_FITS(settings_flash_image_end())
 * - the running image must end at or below the B: region - and returns NULL otherwise; every erase/program checks the
 * same result again (RU_NOR_EINVAL without touching the flash), so a port obtained on a fitting image can never be
 * used against an overlapping one. */
#ifndef RP2ATU_PORT_BFLASH_H
#define RP2ATU_PORT_BFLASH_H

#include <stdint.h>

#include "rp2atu/nor.h"

typedef struct {
    uint32_t reads, progs, erases;   /* port calls (progs: pages programmed, erases: 4 KB sectors) */
    uint32_t lockout_fails;          /* flash_safe_execute refused (core 1 did not park in time) */
    uint32_t refused;                /* program/erase refused by the flash guard or a bad range */
    uint32_t erase_us_max, prog_us_max; /* longest single flash_safe_execute (= longest core-1 stop) */
} bflash_stats_t;

extern volatile bflash_stats_t bflash_stats;

/* The port of the B: region, or NULL if the running firmware image reaches into it (nothing is touched then). */
ru_nor_t *bflash_port(void);

#endif
