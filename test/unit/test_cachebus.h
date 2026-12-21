/* test_cachebus.h - test helper: a machine on the cache bus instead of the plain arrays.
 * Deliberately small geometry to stress the cache: 4 KB, 32-byte lines, 2-way; the guest RAM lives in a simulated
 * PSRAM (cache_array_t over a caller array of MACHINE_RAM_SIZE bytes). No extended memory; the video card is the
 * test CGA card (test_cga_card_helper.h). */
#ifndef TEST_CACHEBUS_H
#define TEST_CACHEBUS_H

#include <stdint.h>

#include "rp2atu/cache.h"
#include "rp2atu/machine.h"

#define TEST_CACHE_LINE 32u
#define TEST_CACHE_LINES 128u /* 4 KB */

typedef struct {
    cache_t cache;
    cache_array_t psram;
    uint8_t data[TEST_CACHE_LINE * TEST_CACHE_LINES];
    uint32_t tags[TEST_CACHE_LINES];
    uint8_t dirty[TEST_CACHE_LINES];
    uint8_t lru[TEST_CACHE_LINES / 2u];
} test_cachebus_t;

/* Sets up the cache (all lines invalid) and calls machine_init_bus(m, {0, test_cga_card()}, <cache bus>, rom). The
 * caller fills psram before (it is the backing memory, read on the first access). */
void test_cachebus_machine_init(test_cachebus_t *t, machine_t *m, uint8_t *psram, const uint8_t *rom);
/* The same with ext_size bytes of extended memory (a multiple of 64 KB) and a psram of psram_size bytes (it holds
 * RAM and extended memory at their guest addresses, so at least MACHINE_EXT_BASE + ext_size for the extended memory
 * to be real). Used by test_cpu_fastmem.c. */
void test_cachebus_machine_init_ext(test_cachebus_t *t, machine_t *m, uint8_t *psram, uint32_t psram_size,
                                    uint32_t ext_size, const uint8_t *rom);

#endif
