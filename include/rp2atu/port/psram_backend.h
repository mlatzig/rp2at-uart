/* psram_backend.h - the guest memory cache's backend (cache_backend_t, rp2atu/cache.h) on the PSRAM's 1-bit SPI path
 * (psram_port.h, ru_pp_read/ru_pp_write). */
#ifndef RP2ATU_PORT_PSRAM_BACKEND_H
#define RP2ATU_PORT_PSRAM_BACKEND_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/cache.h"
#include "rp2atu/hdd_cache.h"
#include "rp2atu/machine.h"

/* PSRAM map (8 MB): 0-9FFFFh conventional and 100000h-6FFFFFh extended memory at the guest address (A0000h-FFFFFh
 * never reach the PSRAM); from RU_PSRAM_HDD_CACHE_BASE to the end: the C: sector cache, accessed with ru_pp_read/
 * ru_pp_write directly, never through cache_t. */
#define RU_PSRAM_HDD_CACHE_BASE 0x700000u
_Static_assert(0x100000u + MACHINE_AT_EXT_DEFAULT <= RU_PSRAM_HDD_CACHE_BASE,
               "extended memory would overlap the C: sector cache");

_Static_assert(RU_PSRAM_HDD_CACHE_BASE + HDD_CACHE_LINES_MAX * HDD_CACHE_LINE <= 0x800000u,
               "the C: sector cache must end inside the 8 MB PSRAM");

/* The backend (identity mapping, guest address = PSRAM address): a cache line moves in transactions of `burst` bytes
 * (one transaction when the line is not longer than the burst). Valid only after ru_pp_begin, with the burst of the
 * bus timing (ru_pp_burst) and a line size that ru_psram_backend_line_ok accepts. Core 0 only (the shared bus,
 * spi_bus.h: every bus call panics elsewhere). A refused transaction (cannot happen for a checked line size) is
 * counted in ru_psram_backend_errors; a read then leaves the line as FFh. */
cache_backend_t ru_psram_backend(uint32_t burst);
/* Whether lines of line_size bytes can be served with this burst: the burst is usable (ru_psram_burst_ok: a power of
 * two, 8..64) and line_size is a power of two that divides the PSRAM page (1 KB), so an aligned line never crosses a
 * page and splits into whole bursts when it is longer. */
bool ru_psram_backend_line_ok(uint32_t line_size, uint32_t burst);
/* The line storage of a sector cache (hdd_cache_store_t, rp2atu/hdd_cache.h) in the PSRAM: `lines` lines of 4 KB from
 * `base`, slot k (512 bytes) at base + k * 512. C: RU_PSRAM_HDD_CACHE_BASE, HDD_CACHE_LINES_MAX lines
 * (700000h-7FFFFFh); B: RU_PSRAM_B_CACHE_BASE, BDRIVE_CACHE_LINES lines (A0000h-DFFFFh, a hole the guest never
 * reaches). Each slot moves in chunks of at most `burst` bytes (ru_pp_burst of the bus timing; shared by all stores) -
 * never across a 1 KB PSRAM page. ru_pp_read/ru_pp_write directly, never through cache_t (the guest memory cache never
 * holds these addresses). Callbacks in RAM (INT 13h path); core 0 only. A refused transaction counts in
 * ru_psram_backend_errors (a read then gives FFh). */
void ru_psram_hdd_store(hdd_cache_store_t *s, uint32_t burst, uint32_t base, uint32_t lines);
#define RU_PSRAM_B_CACHE_BASE 0xA0000u
_Static_assert(RU_PSRAM_B_CACHE_BASE >= 0xA0000u && RU_PSRAM_B_CACHE_BASE + 64u * HDD_CACHE_LINE <= 0x100000u,
               "the B: sector cache must stay in the PSRAM hole A0000h-FFFFFh the guest never reaches");
/* Direct PSRAM copies (the B: export buffer in guest memory from RU_USBX_B_BUF_GUEST; usb_export.h): any
 * address/length, split at the burst and the 1 KB pages as above. Core 0 only; never through cache_t - the caller must
 * have written back and invalidated the guest-memory cache over the range (usb_export's release_guest). */
void ru_psram_read(uint32_t addr, uint8_t *buf, uint32_t len);
void ru_psram_write(uint32_t addr, const uint8_t *buf, uint32_t len);
/* Refused transactions so far (0 in normal operation; SWD/statistics). */
extern volatile uint32_t ru_psram_backend_errors;

#endif
