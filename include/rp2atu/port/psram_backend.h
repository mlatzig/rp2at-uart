/* psram_backend.h - the guest memory cache's backend (cache_backend_t, rp2atu/cache.h) on the PSRAM's QPI path
 * (psram_qpi.c, ru_pp_qpi_read/ru_pp_qpi_write). rp2at-uart U1. */
#ifndef RP2ATU_PORT_PSRAM_BACKEND_H
#define RP2ATU_PORT_PSRAM_BACKEND_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/cache.h"
#include "rp2atu/hdd_cache.h"
#include "rp2atu/machine.h"

/* PSRAM map (8 MB): 0-9FFFFh conventional and 100000h-6FFFFFh extended memory at the guest address (A0000h-FFFFFh
 * never reach the PSRAM); from RU_PSRAM_HDD_CACHE_BASE to the end: the C: sector cache (U3), accessed with
 * ru_pp_qpi_* directly, never through cache_t. */
#define RU_PSRAM_HDD_CACHE_BASE 0x700000u
_Static_assert(0x100000u + MACHINE_AT_EXT_DEFAULT <= RU_PSRAM_HDD_CACHE_BASE,
               "extended memory would overlap the C: sector cache");

_Static_assert(RU_PSRAM_HDD_CACHE_BASE + HDD_CACHE_LINES_MAX * HDD_CACHE_LINE <= 0x800000u,
               "the C: sector cache must end inside the 8 MB PSRAM");

/* The backend: one QPI transaction per cache line (identity mapping, guest address = PSRAM address). Valid only after
 * ru_pp_qpi_begin and only for line sizes the QPI path takes in one transaction (ru_psram_backend_line_ok). Core 0 only
 * (the shared bus, qspi_bus.h: ru_bus_take panics elsewhere). A refused transaction (cannot happen for a checked line
 * size) is counted in ru_psram_backend_errors; a read then leaves the line as FFh. */
cache_backend_t ru_psram_backend(void);
/* Whether lines of line_size bytes fit one transaction of a QPI path with this burst limit (ru_pp_qpi_info_t.burst):
 * line_size <= burst and line_size divides the PSRAM page (1 KB), so an aligned line never crosses a page. */
bool ru_psram_backend_line_ok(uint32_t line_size, uint32_t burst);
/* The line storage of a sector cache (hdd_cache_store_t, rp2atu/hdd_cache.h) in the PSRAM: `lines` lines of 4 KB from
 * `base`, slot k (512 bytes) at base + k * 512. C: (U3 task 5): RU_PSRAM_HDD_CACHE_BASE, HDD_CACHE_LINES_MAX lines
 * (700000h-7FFFFFh); B: (U5 task 6): RU_PSRAM_B_CACHE_BASE, BDRIVE_CACHE_LINES lines (A0000h-DFFFFh, a hole the guest
 * never reaches). Each slot moves in chunks of at most `burst` bytes (ru_pp_qpi_info_t.burst of the running QPI path;
 * shared by all stores) - never across a 1 KB PSRAM page. ru_pp_qpi_* directly, never through cache_t (the guest memory
 * cache never holds these addresses). Callbacks in RAM (INT 13h path); core 0 only. A refused transaction counts in
 * ru_psram_backend_errors (a read then gives FFh). Call again after the QPI path restarted with another burst. */
void ru_psram_hdd_store(hdd_cache_store_t *s, uint32_t burst, uint32_t base, uint32_t lines);
#define RU_PSRAM_B_CACHE_BASE 0xA0000u
_Static_assert(RU_PSRAM_B_CACHE_BASE >= 0xA0000u && RU_PSRAM_B_CACHE_BASE + 64u * HDD_CACHE_LINE <= 0x100000u,
               "the B: sector cache must stay in the PSRAM hole A0000h-FFFFFh the guest never reaches");
/* U5 task 6: direct PSRAM copies (the B: export buffer in guest memory from RU_USBX_B_BUF_GUEST; usb_export.h): any
 * address/length, split at the burst and the 1 KB pages as above. Core 0 only; never through cache_t - the caller must
 * have written back and invalidated the guest-memory cache over the range (usb_export's release_guest). */
void ru_psram_read(uint32_t addr, uint8_t *buf, uint32_t len);
void ru_psram_write(uint32_t addr, const uint8_t *buf, uint32_t len);
/* Refused transactions so far (0 in normal operation; SWD/statistics). */
extern volatile uint32_t ru_psram_backend_errors;

#endif
