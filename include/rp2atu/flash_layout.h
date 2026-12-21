/* flash_layout.h - the map of the 2 MB program flash of the RP2040-Zero (U5). Core header, visible on the host; the
 * board build compares it with the flash guard of CMake and with the SDK (PICO_FLASH_SIZE_BYTES, settings sector).
 *
 *   000000h - 13EFFFh  firmware image (every firmware must end at or below RP2ATU_FLASH_IMAGE_END)
 *   13F000h - 1FEFFFh  drive B: (768 KB = 192 sectors of 4 KB), store layout "Floppy 720K" (hdd_nor_layout_floppy720)
 *   1FF000h - 1FFFFFh  settings "R2AU" (U2, the last sector)
 *
 * Offsets from the start of the flash (XIP address = XIP_BASE + offset). */
#ifndef RP2ATU_FLASH_LAYOUT_H
#define RP2ATU_FLASH_LAYOUT_H

#define RP2ATU_FLASH_SIZE 0x200000u          /* 2 MB */
#define RP2ATU_FLASH_B_BASE 0x13F000u        /* drive B: region */
#define RP2ATU_FLASH_B_SIZE 0xC0000u         /* 768 KB */
#define RP2ATU_FLASH_IMAGE_END RP2ATU_FLASH_B_BASE
#define RP2ATU_FLASH_SETTINGS_BASE 0x1FF000u /* the settings sector (last 4 KB) */

/* U5 task 3: true if a firmware image that ends at flash offset image_end (board: the linker symbol
 * __flash_binary_end - XIP_BASE) leaves the B: region alone. The build guard (cmake/flash_guard.cmake) stops every
 * firmware that does not; this runtime check is the second line: B: is never opened, erased or attached without it
 * (bdrive_open). */
#define RP2ATU_FLASH_IMAGE_FITS(image_end) ((image_end) <= RP2ATU_FLASH_IMAGE_END)

#endif
