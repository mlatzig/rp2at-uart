/* fat12_blank.h - the empty 720 KB FAT12 diskette of drive B: (U5 task 3): what bdrive writes onto a freshly erased
 * B: at its first start. Host-testable C11, no globals.
 *
 * Format (as DOS FORMAT leaves a non-system 720 KB disk, the values of tools/mkfloppy.py): 512 bytes per sector,
 * 2 sectors per cluster, 1 reserved sector, 2 FATs of 3 sectors, 112 root entries (7 sectors), 1440 sectors, media
 * F9h, 9 sectors per track, 2 heads; extended BPB with signature 29h, the serial number given by the caller (board: from
 * the build ID), the label "RP2ATU B" and "FAT12". The boot code prints "Not a system disk - press a key to retry",
 * waits for a key and calls INT 19h (B: is never booted - the boot order only knows A: and C:). Both FATs start with
 * F9 FF FF; the root directory holds the volume label entry (2026-12-20 12:00). The data area (713 clusters = 730 112
 * bytes) is free.
 *
 *   sector 0      boot sector (55AAh)
 *   sectors 1-3   FAT 1,  sectors 4-6 FAT 2
 *   sectors 7-13  root directory
 *   sectors 14-   data (not part of the template: whatever the medium holds) */
#ifndef RP2ATU_FAT12_BLANK_H
#define RP2ATU_FAT12_BLANK_H

#include <stdint.h>

#define FAT12_BLANK_SECTORS 14u     /* the template: boot sector, both FATs, the root directory */
#define FAT12_BLANK_TOTAL 1440u     /* DOS sectors of the 720 KB disk */
#define FAT12_BLANK_MEDIA 0xF9u
#define FAT12_BLANK_LABEL "RP2ATU B   " /* 11 characters */

/* Sector lba (0 .. FAT12_BLANK_SECTORS - 1) of the empty disk into buf; any other lba gives 512 zero bytes. */
void fat12_blank_sector(uint32_t lba, uint32_t serial, uint8_t buf[512]);

#endif
