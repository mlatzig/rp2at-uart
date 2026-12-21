/* settings_flash.h - the settings block (rp2atu/settings.h) in the last 4 KB sector of the program flash (rp2at-uart
 * U2). The firmware image never reaches that sector (build guard cmake/flash_guard.cmake), so the settings survive
 * re-flashing. Core 0 only; core 1 must have called multicore_lockout_victim_init() (term_core1.c does at its start). */
#ifndef RP2ATU_PORT_SETTINGS_FLASH_H
#define RP2ATU_PORT_SETTINGS_FLASH_H

#include "rp2atu/settings.h"

typedef enum {
    SETTINGS_FLASH_OK,
    SETTINGS_FLASH_LOCKOUT, /* flash_safe_execute failed: core 1 did not stop in time / is not a lockout victim */
    SETTINGS_FLASH_VERIFY,  /* the sector does not read back as the block */
    SETTINGS_FLASH_LAYOUT   /* the firmware image reaches into the settings sector: nothing written */
} settings_flash_result_t;

/* Size of the settings sector: the last one of the program flash (offset PICO_FLASH_SIZE_BYTES - 4096, read through
 * XIP at XIP_BASE + that offset; settings_flash.c). */
#define SETTINGS_FLASH_SECTOR_BYTES 4096u

/* Decodes the sector through XIP (always fills s: defaults where it says nothing valid); the result tells why. */
settings_load_t settings_flash_load(settings_t *s);
/* Erases the sector and programs the block through flash_safe_execute (interrupts off on core 0, core 1 parked in the
 * SDK's lockout handler in RAM; the sector erase takes typically 45 ms, up to about 400 ms on a W25Q), then reads it
 * back. Refuses (SETTINGS_FLASH_LAYOUT) without touching the flash if settings_flash_layout_ok() is false. */
settings_flash_result_t settings_flash_save(const settings_t *s);
/* "ok", "lockout failed", "verify failed", "image overlaps the settings sector" */
const char *settings_flash_result_name(settings_flash_result_t r);
/* The flash image ends below the settings sector (__flash_binary_end). */
bool settings_flash_layout_ok(void);
/* U5 task 3: the flash offset where the running image ends (__flash_binary_end - XIP_BASE) - the image_end of
 * bdrive_open, which never touches drive B: when it is past RP2ATU_FLASH_IMAGE_END (flash_layout.h). */
uint32_t settings_flash_image_end(void);

#endif
