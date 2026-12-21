/* settings_flash.c - the settings block in the last flash sector, written through flash_safe_execute (RP2040: boot2
 * restores the flash divider after every flash_range_* call, so no clock re-apply is needed). See settings_flash.h. */
#include "rp2atu/port/settings_flash.h"

#include <stdint.h>
#include <string.h>

#include "hardware/flash.h"
#include "pico/flash.h"
#include "rp2atu/flash_layout.h"

#define SETTINGS_OFFSET (PICO_FLASH_SIZE_BYTES - FLASH_SECTOR_SIZE)
/* How long core 0 waits for core 1 to park (flash_safe_execute's timeout). The erase itself (up to ~400 ms for a
 * W25Q sector) runs afterwards and is not covered by it. */
#define SAFE_TIMEOUT_MS 500u

_Static_assert(FLASH_SECTOR_SIZE == SETTINGS_FLASH_SECTOR_BYTES, "settings sector size");
/* U5 task 3: the flash map of flash_layout.h (also read by cmake/flash_guard.cmake) is the board's */
_Static_assert(RP2ATU_FLASH_SIZE == PICO_FLASH_SIZE_BYTES, "flash_layout.h: flash size of the board");
_Static_assert(RP2ATU_FLASH_SETTINGS_BASE == SETTINGS_OFFSET, "flash_layout.h: settings sector");
_Static_assert(RP2ATU_FLASH_B_BASE + RP2ATU_FLASH_B_SIZE == RP2ATU_FLASH_SETTINGS_BASE, "flash_layout.h: B: region");
_Static_assert(RP2ATU_FLASH_B_BASE % FLASH_SECTOR_SIZE == 0u, "flash_layout.h: B: region alignment");

extern char __flash_binary_end;

typedef struct {
    const uint8_t *page;
} erase_program_ctx_t;

/* Inside flash_safe_execute, in RAM (core 1 parked, interrupts off). */
static void __not_in_flash_func(erase_program)(void *param)
{
    const erase_program_ctx_t *ctx = param;
    flash_range_erase(SETTINGS_OFFSET, FLASH_SECTOR_SIZE);
    flash_range_program(SETTINGS_OFFSET, ctx->page, FLASH_PAGE_SIZE);
}

settings_load_t settings_flash_load(settings_t *s)
{
    return settings_decode((const uint8_t *)(XIP_BASE + SETTINGS_OFFSET), FLASH_SECTOR_SIZE, s);
}

settings_flash_result_t settings_flash_save(const settings_t *s)
{
    static uint8_t page[FLASH_PAGE_SIZE]; /* static: the page is not on the CPU callback's stack */
    if (!settings_flash_layout_ok())
        return SETTINGS_FLASH_LAYOUT; /* the erase would destroy firmware (the build guard should have stopped it) */
    memset(page, 0xFF, sizeof page);
    size_t n = settings_encode(s, page);
    erase_program_ctx_t ctx = {page};
    if (flash_safe_execute(erase_program, &ctx, SAFE_TIMEOUT_MS) != PICO_OK)
        return SETTINGS_FLASH_LOCKOUT;
    return memcmp((const uint8_t *)(XIP_BASE + SETTINGS_OFFSET), page, n) == 0 ? SETTINGS_FLASH_OK
                                                                                : SETTINGS_FLASH_VERIFY;
}

const char *settings_flash_result_name(settings_flash_result_t r)
{
    switch (r) {
    case SETTINGS_FLASH_OK: return "ok";
    case SETTINGS_FLASH_LOCKOUT: return "lockout failed";
    case SETTINGS_FLASH_VERIFY: return "verify failed";
    case SETTINGS_FLASH_LAYOUT: return "image overlaps the settings sector";
    }
    return "?";
}

uint32_t settings_flash_image_end(void)
{
    return (uint32_t)((uintptr_t)&__flash_binary_end - (uintptr_t)XIP_BASE);
}

bool settings_flash_layout_ok(void)
{
    return (uintptr_t)&__flash_binary_end <= (uintptr_t)(XIP_BASE + SETTINGS_OFFSET);
}
