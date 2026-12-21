/* psram_backend.c - cache_backend_t over the PSRAM's QPI path, see psram_backend.h (U1). */
#include "rp2atu/port/psram_backend.h"

#include <string.h>

#include "pico.h"
#include "rp2atu/port/psram_port.h"
#include "rp2atu/psram/psram_cmd.h"

volatile uint32_t ru_psram_backend_errors;

/* Both in RAM: every cache miss / write-back of the guest runs through them (the core's miss path is RAM code). */
static void __not_in_flash_func(read_line)(void *ctx, uint32_t addr, uint8_t *buf, uint32_t len)
{
    (void)ctx;
    if (!ru_pp_qpi_read(addr, buf, len)) {
        memset(buf, 0xFF, len);
        ru_psram_backend_errors++;
    }
}

static void __not_in_flash_func(write_line)(void *ctx, uint32_t addr, const uint8_t *buf, uint32_t len)
{
    (void)ctx;
    if (!ru_pp_qpi_write(addr, buf, len))
        ru_psram_backend_errors++;
}

/* ---- direct PSRAM copies: the sector caches' line storage (C: U3 task 5, B: U5 task 6) and the B: export buffer ---- */

static uint32_t hdd_burst = 32u;

/* chunks of at most the burst, never across a 1 KB PSRAM page; a refused transaction counts (a read gives FFh) */
static void __not_in_flash_func(copy_out)(uint32_t addr, uint8_t *buf, uint32_t len)
{
    while (len != 0u) {
        uint32_t n = RU_PSRAM_PAGE - (addr % RU_PSRAM_PAGE);
        if (n > hdd_burst)
            n = hdd_burst;
        if (n > len)
            n = len;
        if (!ru_pp_qpi_read(addr, buf, n)) {
            memset(buf, 0xFF, n);
            ru_psram_backend_errors++;
        }
        addr += n;
        buf += n;
        len -= n;
    }
}

static void __not_in_flash_func(copy_in)(uint32_t addr, const uint8_t *buf, uint32_t len)
{
    while (len != 0u) {
        uint32_t n = RU_PSRAM_PAGE - (addr % RU_PSRAM_PAGE);
        if (n > hdd_burst)
            n = hdd_burst;
        if (n > len)
            n = len;
        if (!ru_pp_qpi_write(addr, buf, n))
            ru_psram_backend_errors++;
        addr += n;
        buf += n;
        len -= n;
    }
}

/* ctx = the store's PSRAM base address */
static void __not_in_flash_func(hdd_slot_read)(void *ctx, uint32_t slot, uint8_t buf[512])
{
    copy_out((uint32_t)(uintptr_t)ctx + slot * 512u, buf, 512u);
}

static void __not_in_flash_func(hdd_slot_write)(void *ctx, uint32_t slot, const uint8_t buf[512])
{
    copy_in((uint32_t)(uintptr_t)ctx + slot * 512u, buf, 512u);
}

void ru_psram_hdd_store(hdd_cache_store_t *s, uint32_t burst, uint32_t base, uint32_t lines)
{
    hdd_burst = burst != 0u ? burst : 32u;
    s->read = hdd_slot_read;
    s->write = hdd_slot_write;
    s->lines = lines;
    s->ctx = (void *)(uintptr_t)base;
}

void ru_psram_read(uint32_t addr, uint8_t *buf, uint32_t len)
{
    copy_out(addr, buf, len);
}

void ru_psram_write(uint32_t addr, const uint8_t *buf, uint32_t len)
{
    copy_in(addr, buf, len);
}

cache_backend_t ru_psram_backend(void)
{
    cache_backend_t b = {NULL, read_line, write_line};
    return b;
}

bool ru_psram_backend_line_ok(uint32_t line_size, uint32_t burst)
{
    return line_size != 0u && line_size <= burst && RU_PSRAM_PAGE % line_size == 0u;
}
