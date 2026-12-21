/* test_cachebus.c - see test_cachebus.h. */
#include "test_cachebus.h"

#include <string.h>

#include "test_cga_card_helper.h"
#include "unity.h"

void test_cachebus_machine_init(test_cachebus_t *t, machine_t *m, uint8_t *psram, const uint8_t *rom)
{
    test_cachebus_machine_init_ext(t, m, psram, MACHINE_RAM_SIZE, 0u, rom);
}

void test_cachebus_machine_init_ext(test_cachebus_t *t, machine_t *m, uint8_t *psram, uint32_t psram_size,
                                    uint32_t ext_size, const uint8_t *rom)
{
    memset(t, 0, sizeof *t);
    cache_array_init(&t->psram, psram, psram_size);
    cache_config_t cfg = {
        .line_size = TEST_CACHE_LINE,
        .line_count = TEST_CACHE_LINES,
        .data = t->data,
        .tags = t->tags,
        .dirty = t->dirty,
        .lru = t->lru,
        .backend = cache_array_backend(&t->psram),
    };
    TEST_ASSERT_TRUE(cache_init(&t->cache, &cfg));
    machine_membus_t bus;
    machine_membus_from_cache(&bus, &t->cache);
    machine_config_t mc = {ext_size, test_cga_card()};
    TEST_ASSERT_TRUE(machine_init_bus(m, &mc, &bus, rom));
}
