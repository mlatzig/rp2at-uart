/* bflash.c - ru_nor_t port of drive B:'s program flash region (rp2at-uart U5 task 6); see bflash.h. Pattern:
 * settings_flash.c (flash_safe_execute with core 1 as the lockout victim). */
#include "rp2atu/port/bflash.h"

#include <stdbool.h>
#include <string.h>

#include "hardware/flash.h"
#include "hardware/regs/addressmap.h"
#include "pico/flash.h"
#include "pico/time.h"
#include "rp2atu/flash_layout.h"
#include "rp2atu/port/board_wdog.h"
#include "rp2atu/port/settings_flash.h"

/* how long core 0 waits for core 1 to park (as settings_flash.c); the operation itself runs afterwards */
#define SAFE_TIMEOUT_MS 500u

_Static_assert(FLASH_SECTOR_SIZE == RU_NOR_BLOCK, "4 KB erase unit");
_Static_assert(FLASH_PAGE_SIZE == RU_NOR_PAGE, "256-byte program page");
_Static_assert(RP2ATU_FLASH_B_SIZE % RU_NOR_BLOCK == 0u, "B: region in whole sectors");
_Static_assert(RP2ATU_FLASH_B_BASE + RP2ATU_FLASH_B_SIZE <= PICO_FLASH_SIZE_BYTES, "B: region inside the flash");

volatile bflash_stats_t bflash_stats;

static ru_nor_t port;
static bool fits; /* the flash guard's result at bflash_port() */

typedef struct {
    uint32_t offset;     /* flash offset */
    const uint8_t *page; /* program: one page */
} op_t;

/* Inside flash_safe_execute, in RAM (core 1 parked, interrupts off; the SDK flash functions are RAM code). */
static void __not_in_flash_func(do_erase)(void *param)
{
    const op_t *o = param;
    flash_range_erase(o->offset, FLASH_SECTOR_SIZE);
}

static void __not_in_flash_func(do_prog)(void *param)
{
    const op_t *o = param;
    flash_range_program(o->offset, o->page, FLASH_PAGE_SIZE);
}

/* the guard and the range for a program/erase: false = refused (counted) */
static bool allowed(uint32_t addr, uint32_t len)
{
    if (!fits || !RP2ATU_FLASH_IMAGE_FITS(settings_flash_image_end()) || addr >= RP2ATU_FLASH_B_SIZE ||
        len > RP2ATU_FLASH_B_SIZE - addr) {
        bflash_stats.refused++;
        return false;
    }
    return true;
}

/* one flash_safe_execute; updates the maximum */
static int run(void (*fn)(void *), op_t *o, volatile uint32_t *max_us)
{
    const uint32_t t0 = time_us_32();
    const int rc = flash_safe_execute(fn, o, SAFE_TIMEOUT_MS);
    const uint32_t dt = time_us_32() - t0;
    if (dt > *max_us)
        *max_us = dt;
    if (rc != PICO_OK) {
        bflash_stats.lockout_fails++;
        rp2atu_wd_poll(); /* feeds only if core 1's beat moves */
        return RU_NOR_EIO;
    }
    /* B:'s erase-all (~7 s) and flushes are long but legitimate; core 1 just answered the lock-out */
    rp2atu_wd_core1_alive();
    return RU_NOR_OK;
}

static int b_read(ru_nor_t *n, uint32_t addr, void *buf, uint32_t len)
{
    (void)n;
    if (addr >= RP2ATU_FLASH_B_SIZE || len > RP2ATU_FLASH_B_SIZE - addr)
        return RU_NOR_EINVAL;
    bflash_stats.reads++;
    memcpy(buf, (const void *)(uintptr_t)(XIP_NOCACHE_NOALLOC_BASE + RP2ATU_FLASH_B_BASE + addr), len);
    return RU_NOR_OK;
}

static int b_prog(ru_nor_t *n, uint32_t addr, const void *buf, uint32_t len)
{
    (void)n;
    static uint8_t page[FLASH_PAGE_SIZE] __attribute__((aligned(4)));
    if (!allowed(addr, len))
        return RU_NOR_EINVAL;
    const uint8_t *src = buf;
    while (len != 0u) {
        const uint32_t base = addr & ~(FLASH_PAGE_SIZE - 1u);
        const uint32_t in = addr - base;
        uint32_t k = FLASH_PAGE_SIZE - in;
        if (k > len)
            k = len;
        memset(page, 0xFF, sizeof page);
        memcpy(page + in, src, k);
        op_t o = {RP2ATU_FLASH_B_BASE + base, page};
        const int rc = run(do_prog, &o, &bflash_stats.prog_us_max);
        if (rc != RU_NOR_OK)
            return rc;
        bflash_stats.progs++;
        addr += k;
        src += k;
        len -= k;
    }
    return RU_NOR_OK;
}

static int b_erase_range(uint32_t addr, uint32_t size)
{
    if (size != RU_NOR_BLOCK && size != RU_NOR_BLOCK64)
        return RU_NOR_EINVAL;
    if ((addr & (size - 1u)) != 0u || !allowed(addr, size))
        return RU_NOR_EINVAL;
    for (uint32_t off = 0; off < size; off += FLASH_SECTOR_SIZE) {
        op_t o = {RP2ATU_FLASH_B_BASE + addr + off, NULL};
        const int rc = run(do_erase, &o, &bflash_stats.erase_us_max);
        if (rc != RU_NOR_OK)
            return rc;
        bflash_stats.erases++;
    }
    return RU_NOR_OK;
}

static int b_erase(ru_nor_t *n, uint32_t addr)
{
    (void)n;
    return b_erase_range(addr, RU_NOR_BLOCK);
}

static int b_erase_start(ru_nor_t *n, uint32_t addr, uint32_t size)
{
    (void)n;
    return b_erase_range(addr, size); /* synchronous: done when it returns, busy() reports 0 */
}

static int b_busy(ru_nor_t *n)
{
    (void)n;
    return 0;
}

static int b_sync(ru_nor_t *n)
{
    (void)n;
    return RU_NOR_OK;
}

ru_nor_t *bflash_port(void)
{
    fits = RP2ATU_FLASH_IMAGE_FITS(settings_flash_image_end());
    if (!fits)
        return NULL;
    port.size = RP2ATU_FLASH_B_SIZE;
    port.read = b_read;
    port.prog = b_prog;
    port.erase = b_erase;
    port.sync = b_sync;
    port.erase_start = b_erase_start;
    port.busy = b_busy;
    return &port;
}
