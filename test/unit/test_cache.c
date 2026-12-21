/* test/unit/test_cache.c - write-back guest memory cache (rp2atu/cache.h) against the array backend.
 * Small geometries (16-byte lines, 8 lines) so that evictions are easy to provoke; the randomised test compares
 * many geometries against a flat reference memory. */
#include <string.h>

#include "rp2atu/cache.h"
#include "test_suites.h"
#include "unity.h"

/* 4 MB (+ one line of slack for a word at 3FFFFFh): the tests use addresses up to 3FFFFFh */
#define BACK_SIZE ((4u << 20) + 64u)
#define MAX_LINES 64u
#define MAX_LINE 64u

static uint8_t back_mem[BACK_SIZE];
static uint8_t ref_mem[BACK_SIZE];
static uint8_t data_store[MAX_LINES * MAX_LINE];
static uint32_t tag_store[MAX_LINES];
static uint8_t dirty_store[MAX_LINES];
static uint8_t lru_store[MAX_LINES / 2];

static cache_array_t arr;
static cache_t cache;
static cpu_bus_t bus;

/* Fills the backend with a known pattern, sets up the cache and attaches it to bus. */
static void setup(uint32_t line_size, uint32_t line_count)
{
    for (uint32_t i = 0; i < BACK_SIZE; i++)
        back_mem[i] = (uint8_t)(i * 7u + (i >> 8));
    memcpy(ref_mem, back_mem, BACK_SIZE);
    cache_array_init(&arr, back_mem, BACK_SIZE);
    cache_config_t cfg = {line_size, line_count, data_store, tag_store, dirty_store, lru_store,
                          cache_array_backend(&arr)};
    TEST_ASSERT_TRUE(cache_init(&cache, &cfg));
    memset(&bus, 0, sizeof bus);
    cache_bus_attach(&cache, &bus);
}

static void test_init_rejects_bad_geometry(void)
{
    cache_array_init(&arr, back_mem, BACK_SIZE);
    cache_config_t ok = {16, 8, data_store, tag_store, dirty_store, lru_store, cache_array_backend(&arr)};
    cache_config_t bad;
    bad = ok; bad.line_size = 24;
    TEST_ASSERT_FALSE(cache_init(&cache, &bad));
    bad = ok; bad.line_size = 2;
    TEST_ASSERT_FALSE(cache_init(&cache, &bad));
    bad = ok; bad.line_count = 6;
    TEST_ASSERT_FALSE(cache_init(&cache, &bad));
    bad = ok; bad.line_count = 1;   /* less than two ways */
    TEST_ASSERT_FALSE(cache_init(&cache, &bad));
    bad = ok; bad.lru = NULL;
    TEST_ASSERT_FALSE(cache_init(&cache, &bad));
    bad = ok; bad.data = NULL;
    TEST_ASSERT_FALSE(cache_init(&cache, &bad));
    bad = ok; bad.backend.read_line = NULL;
    TEST_ASSERT_FALSE(cache_init(&cache, &bad));
    bad = ok; bad.line_size = 0x80000; bad.line_count = 8;   /* 4 sets: one way > 1 MB */
    TEST_ASSERT_FALSE(cache_init(&cache, &bad));
    bad = ok; bad.line_size = 0x80000; bad.line_count = 4;   /* exactly 1 MB per way: accepted */
    TEST_ASSERT_TRUE(cache_init(&cache, &bad));
    TEST_ASSERT_TRUE(cache_init(&cache, &ok));
    TEST_ASSERT_EQUAL_UINT32(0, cache.hits + cache.misses + cache.writebacks);
}

static void test_attach_fills_memory_callbacks_only(void)
{
    setup(16, 8);
    TEST_ASSERT_EQUAL_PTR(&cache, bus.ctx);
    TEST_ASSERT_EQUAL_PTR(cache_2w_read8, bus.read8);
    TEST_ASSERT_EQUAL_PTR(cache_2w_write16, bus.write16);
    TEST_ASSERT_EQUAL_PTR(cache_2w_fetch_window, bus.fetch_window);
    TEST_ASSERT_EQUAL_PTR(&cache.window_gen, bus.window_gen);
    TEST_ASSERT_NULL(bus.in8);
}

static void test_hit_miss(void)
{
    setup(16, 8);
    TEST_ASSERT_EQUAL_UINT8(ref_mem[0x1234], bus.read8(bus.ctx, 0x1234));
    TEST_ASSERT_EQUAL_UINT32(1, cache.misses);
    TEST_ASSERT_EQUAL_UINT32(0, cache.hits);
    TEST_ASSERT_EQUAL_UINT32(1, arr.reads);
    TEST_ASSERT_EQUAL_UINT32(16, arr.read_bytes);
    /* same line: hits, no backend traffic */
    for (uint32_t a = 0x1230; a < 0x1240; a++)
        TEST_ASSERT_EQUAL_UINT8(ref_mem[a], bus.read8(bus.ctx, a));
    TEST_ASSERT_EQUAL_UINT16((uint16_t)(ref_mem[0x1236] | ref_mem[0x1237] << 8), bus.read16(bus.ctx, 0x1236));
    TEST_ASSERT_EQUAL_UINT32(1, cache.misses);
    TEST_ASSERT_EQUAL_UINT32(17, cache.hits);
    TEST_ASSERT_EQUAL_UINT32(1, arr.reads);
    /* next line: miss */
    TEST_ASSERT_EQUAL_UINT8(ref_mem[0x1240], bus.read8(bus.ctx, 0x1240));
    TEST_ASSERT_EQUAL_UINT32(2, cache.misses);
    TEST_ASSERT_EQUAL_UINT32(0, arr.writes);
    /* a word inside one line that misses: one lookup, one miss, no hit; write16 alike */
    TEST_ASSERT_EQUAL_UINT16((uint16_t)(ref_mem[0x1254] | ref_mem[0x1255] << 8), bus.read16(bus.ctx, 0x1254));
    bus.write16(bus.ctx, 0x1264, 0x55AA);
    TEST_ASSERT_EQUAL_UINT32(4, cache.misses);
    TEST_ASSERT_EQUAL_UINT32(17, cache.hits);
}

static void test_dirty_writeback_on_eviction(void)
{
    setup(16, 8);   /* 4 sets of 2 ways: 0x1000, 0x1040 and 0x1080 share set 0 */
    bus.write8(bus.ctx, 0x1003, 0xAB);
    bus.write16(bus.ctx, 0x1004, 0x1234);
    TEST_ASSERT_EQUAL_UINT32(1, cache.misses);   /* write-allocate */
    TEST_ASSERT_EQUAL_UINT32(1, arr.reads);
    TEST_ASSERT_EQUAL_UINT8(ref_mem[0x1003], back_mem[0x1003]);   /* not yet written back */
    TEST_ASSERT_EQUAL_UINT8(ref_mem[0x1040], bus.read8(bus.ctx, 0x1040));   /* the other way */
    TEST_ASSERT_EQUAL_UINT32(0, cache.writebacks);
    TEST_ASSERT_EQUAL_UINT8(ref_mem[0x1080], bus.read8(bus.ctx, 0x1080));   /* evicts the LRU line 0x1000 */
    TEST_ASSERT_EQUAL_UINT32(1, cache.writebacks);
    TEST_ASSERT_EQUAL_UINT32(1, arr.writes);
    TEST_ASSERT_EQUAL_UINT32(16, arr.write_bytes);
    TEST_ASSERT_EQUAL_UINT8(0xAB, back_mem[0x1003]);
    TEST_ASSERT_EQUAL_UINT8(0x34, back_mem[0x1004]);
    TEST_ASSERT_EQUAL_UINT8(0x12, back_mem[0x1005]);
    TEST_ASSERT_EQUAL_UINT8(ref_mem[0x1006], back_mem[0x1006]);
    /* clean line (0x1040) evicted: no write-back */
    TEST_ASSERT_EQUAL_UINT8(0xAB, bus.read8(bus.ctx, 0x1003));
    TEST_ASSERT_EQUAL_UINT32(1, cache.writebacks);
    TEST_ASSERT_EQUAL_UINT32(1, arr.writes);
    TEST_ASSERT_EQUAL_UINT32(4, cache.misses);
}

static void test_word_across_line(void)
{
    setup(16, 8);
    uint16_t w = bus.read16(bus.ctx, 0x200F);
    TEST_ASSERT_EQUAL_UINT16((uint16_t)(ref_mem[0x200F] | ref_mem[0x2010] << 8), w);
    TEST_ASSERT_EQUAL_UINT32(2, cache.misses);
    bus.write16(bus.ctx, 0x301F, 0xBEEF);
    TEST_ASSERT_EQUAL_UINT8(0xEF, bus.read8(bus.ctx, 0x301F));
    TEST_ASSERT_EQUAL_UINT8(0xBE, bus.read8(bus.ctx, 0x3020));
    TEST_ASSERT_EQUAL_UINT16(0xBEEF, bus.read16(bus.ctx, 0x301F));
    cache_flush(&cache);
    TEST_ASSERT_EQUAL_UINT8(0xEF, back_mem[0x301F]);
    TEST_ASSERT_EQUAL_UINT8(0xBE, back_mem[0x3020]);
}

static void test_fetch_window(void)
{
    setup(16, 8);
    uint32_t avail = 0;
    const uint8_t *p = bus.fetch_window(bus.ctx, 0x4000, &avail);
    TEST_ASSERT_EQUAL_UINT32(16, avail);
    TEST_ASSERT_EQUAL_MEMORY(&ref_mem[0x4000], p, 16);
    p = bus.fetch_window(bus.ctx, 0x4009, &avail);
    TEST_ASSERT_EQUAL_UINT32(7, avail);
    TEST_ASSERT_EQUAL_MEMORY(&ref_mem[0x4009], p, 7);
    p = bus.fetch_window(bus.ctx, 0x400F, &avail);
    TEST_ASSERT_EQUAL_UINT32(1, avail);
    TEST_ASSERT_EQUAL_UINT8(ref_mem[0x400F], p[0]);
    TEST_ASSERT_EQUAL_UINT32(1, cache.misses);
    /* live: a write through the cache shows through the window pointer */
    bus.write8(bus.ctx, 0x400F, 0x5A);
    TEST_ASSERT_EQUAL_UINT8(0x5A, p[0]);
    /* never past the line end */
    p = bus.fetch_window(bus.ctx, 0xFFFFC, &avail);
    TEST_ASSERT_EQUAL_UINT32(4, avail);
    TEST_ASSERT_EQUAL_MEMORY(&ref_mem[0xFFFFC], p, 4);
}

static void test_window_gen(void)
{
    setup(16, 8);
    uint32_t avail;
    uint32_t g = cache.window_gen;
    bus.fetch_window(bus.ctx, 0x5000, &avail);
    TEST_ASSERT_NOT_EQUAL(g, cache.window_gen);   /* refill */
    g = cache.window_gen;
    bus.fetch_window(bus.ctx, 0x5004, &avail);
    bus.read8(bus.ctx, 0x5001);
    bus.read16(bus.ctx, 0x5002);
    bus.write8(bus.ctx, 0x5003, 1);
    bus.write16(bus.ctx, 0x5004, 2);
    TEST_ASSERT_EQUAL_UINT32(g, cache.window_gen);   /* hits only */
    bus.read8(bus.ctx, 0x6000);
    TEST_ASSERT_NOT_EQUAL(g, cache.window_gen);
    g = cache.window_gen;
    bus.write8(bus.ctx, 0x7000, 1);
    TEST_ASSERT_NOT_EQUAL(g, cache.window_gen);
    g = cache.window_gen;
    bus.read16(bus.ctx, 0x700F);   /* second byte misses */
    TEST_ASSERT_NOT_EQUAL(g, cache.window_gen);
    g = cache.window_gen;
    cache_flush(&cache);
    TEST_ASSERT_EQUAL_UINT32(g, cache.window_gen);
    cache_invalidate(&cache);
    TEST_ASSERT_NOT_EQUAL(g, cache.window_gen);
}

static void test_2way_lru(void)
{
    setup(16, 8);   /* 4 sets of 2 ways: 0x000, 0x040, 0x080 ... all map to set 0 */
    bus.read8(bus.ctx, 0x000);   /* A */
    bus.read8(bus.ctx, 0x040);   /* B */
    TEST_ASSERT_EQUAL_UINT32(2, cache.misses);
    bus.read8(bus.ctx, 0x001);   /* A most recent -> B is LRU */
    TEST_ASSERT_EQUAL_UINT32(2, cache.misses);
    bus.write8(bus.ctx, 0x080, 9);   /* C replaces B */
    TEST_ASSERT_EQUAL_UINT32(3, cache.misses);
    bus.read8(bus.ctx, 0x002);   /* A still there */
    TEST_ASSERT_EQUAL_UINT32(3, cache.misses);
    bus.read8(bus.ctx, 0x041);   /* B gone; replaces the LRU line C (dirty) */
    TEST_ASSERT_EQUAL_UINT32(4, cache.misses);
    TEST_ASSERT_EQUAL_UINT32(1, cache.writebacks);
    TEST_ASSERT_EQUAL_UINT8(9, back_mem[0x080]);
    bus.read8(bus.ctx, 0x003);   /* A still there */
    TEST_ASSERT_EQUAL_UINT32(4, cache.misses);
    /* other sets are independent */
    bus.read8(bus.ctx, 0x010);
    bus.read8(bus.ctx, 0x050);
    bus.read8(bus.ctx, 0x004);
    bus.read8(bus.ctx, 0x042);
    TEST_ASSERT_EQUAL_UINT32(6, cache.misses);
}

static void test_flush_invalidate(void)
{
    setup(16, 8);
    for (uint32_t i = 0; i < 4; i++)
        bus.write8(bus.ctx, 0x100 + i * 0x10, (uint8_t)(0xA0 + i));
    bus.read8(bus.ctx, 0x940);   /* clean line */
    TEST_ASSERT_EQUAL_UINT32(0, arr.writes);
    cache_flush(&cache);
    TEST_ASSERT_EQUAL_UINT32(4, arr.writes);
    TEST_ASSERT_EQUAL_UINT32(4, cache.writebacks);
    for (uint32_t i = 0; i < 4; i++)
        TEST_ASSERT_EQUAL_UINT8(0xA0 + i, back_mem[0x100 + i * 0x10]);
    cache_flush(&cache);   /* all clean now */
    TEST_ASSERT_EQUAL_UINT32(4, arr.writes);
    uint32_t m = cache.misses;
    bus.read8(bus.ctx, 0x100);   /* flush keeps the lines */
    TEST_ASSERT_EQUAL_UINT32(m, cache.misses);
    /* invalidate drops dirty data */
    bus.write8(bus.ctx, 0x100, 0x55);
    cache_invalidate(&cache);
    TEST_ASSERT_EQUAL_UINT8(0xA0, bus.read8(bus.ctx, 0x100));
    TEST_ASSERT_EQUAL_UINT32(m + 1, cache.misses);
    cache_flush(&cache);
    TEST_ASSERT_EQUAL_UINT32(4, arr.writes);
    /* invalidate after a write that bypassed the cache: the new backend contents become visible */
    back_mem[0x940] = 0x77;
    cache_invalidate(&cache);
    TEST_ASSERT_EQUAL_UINT8(0x77, cache_read8(&cache, 0x940));
}

/* xorshift32, fixed seed */
static uint32_t rnd(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *s = x;
}

/* Random reads/writes (8/16 bit, through the bus and the convenience accessors) and code windows inside a
 * working set somewhat larger than the cache, plus occasional far accesses; every read is checked against ref_mem,
 * and after a flush the backend must equal ref_mem byte for byte. */
#define RAND_BASE 0x3000u          /* start of the initial working set */

/* gen: mask for the generated addresses (below BACK_SIZE); the second byte of a word continues at the next address */
static void random_against_reference_mask(uint32_t line_size, uint32_t line_count, uint32_t seed, uint32_t gen)
{
    uint32_t span = line_size * line_count * 3u / 2u;
    uint32_t base = RAND_BASE;
    setup(line_size, line_count);
    for (int i = 0; i < 40000; i++) {
        uint32_t r = rnd(&seed);
        uint32_t a = (r & 0xF) == 0 ? rnd(&seed) & gen : (base + rnd(&seed) % span) & gen;
        switch ((r >> 4) % 7u) {
        case 0:
            TEST_ASSERT_EQUAL_UINT8(ref_mem[a], bus.read8(bus.ctx, a));
            break;
        case 1: {
            uint32_t a1 = (a + 1u) & CACHE_ADDR_MASK;
            TEST_ASSERT_EQUAL_UINT16((uint16_t)(ref_mem[a] | ref_mem[a1] << 8), bus.read16(bus.ctx, a));
            break;
        }
        case 2:
            ref_mem[a] = (uint8_t)(r >> 8);
            bus.write8(bus.ctx, a, (uint8_t)(r >> 8));
            break;
        case 3:
            ref_mem[a] = (uint8_t)(r >> 8);
            ref_mem[(a + 1u) & CACHE_ADDR_MASK] = (uint8_t)(r >> 16);
            bus.write16(bus.ctx, a, (uint16_t)(r >> 8));
            break;
        case 4: {
            uint32_t avail = 0;
            const uint8_t *p = bus.fetch_window(bus.ctx, a, &avail);
            TEST_ASSERT_EQUAL_UINT32(line_size - (a & (line_size - 1u)), avail);
            TEST_ASSERT_EQUAL_MEMORY(&ref_mem[a], p, avail);
            break;
        }
        case 5:
            ref_mem[a] = (uint8_t)(r >> 8);
            cache_write8(&cache, a, (uint8_t)(r >> 8));
            break;
        default:
            TEST_ASSERT_EQUAL_UINT8(ref_mem[a], cache_read8(&cache, a));
            break;
        }
        /* move the working set now and then */
        if ((r & 0xFFF00000u) == 0)
            base = rnd(&seed) & gen;
    }
    TEST_ASSERT_TRUE(cache.misses > 1000u);
    TEST_ASSERT_TRUE(cache.writebacks > 500u);
    TEST_ASSERT_TRUE(cache.hits > 10000u);
    TEST_ASSERT_EQUAL_UINT32(cache.misses, arr.reads);
    cache_flush(&cache);
    TEST_ASSERT_EQUAL_UINT32(cache.writebacks, arr.writes);
    TEST_ASSERT_EQUAL_MEMORY(ref_mem, back_mem, BACK_SIZE);
}

static void random_against_reference(uint32_t line_size, uint32_t line_count, uint32_t seed)
{
    random_against_reference_mask(line_size, line_count, seed, 0xFFFFFu);
}

/* 24-bit addresses (the AT's extended memory) - lines above 1 MB that share a set with lines below are
 * told apart by their tags, written back to their own addresses, and a word at FFFFFh continues at 100000h. */
static void test_addresses_above_1m(void)
{
    setup(16, 8);
    static const uint32_t addr[] = {0x000040u, 0x100040u, 0x200040u, 0x3FFF40u, 0x000140u};   /* one set */
    for (unsigned i = 0; i < 5u; i++)
        bus.write8(bus.ctx, addr[i], (uint8_t)(0xA0u + i));
    for (unsigned i = 0; i < 5u; i++)
        TEST_ASSERT_EQUAL_HEX8(0xA0u + i, bus.read8(bus.ctx, addr[i]));
    bus.write16(bus.ctx, 0xFFFFFu, 0xBEEFu);    /* across the 1 MB line: no wrap */
    bus.write16(bus.ctx, 0x10000Fu, 0xCAFEu);   /* across a line boundary above 1 MB */
    bus.write16(bus.ctx, 0x3FFFFEu, 0x5AA5u);
    TEST_ASSERT_EQUAL_HEX16(0xBEEFu, bus.read16(bus.ctx, 0xFFFFFu));
    TEST_ASSERT_EQUAL_HEX16(0xCAFEu, bus.read16(bus.ctx, 0x10000Fu));
    uint32_t avail = 0;
    const uint8_t *w = bus.fetch_window(bus.ctx, 0x3FFFFEu, &avail);
    TEST_ASSERT_EQUAL_UINT32(2u, avail);
    TEST_ASSERT_EQUAL_HEX8(0xA5u, w[0]);
    cache_flush(&cache);
    for (unsigned i = 0; i < 5u; i++)
        TEST_ASSERT_EQUAL_HEX8(0xA0u + i, back_mem[addr[i]]);
    TEST_ASSERT_EQUAL_HEX8(0xEFu, back_mem[0x0FFFFFu]);
    TEST_ASSERT_EQUAL_HEX8(0xBEu, back_mem[0x100000u]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, back_mem[0x000000u]);   /* not wrapped to 0 */
    TEST_ASSERT_EQUAL_HEX8(0xFEu, back_mem[0x10000Fu]);
    TEST_ASSERT_EQUAL_HEX8(0xCAu, back_mem[0x100010u]);
    TEST_ASSERT_EQUAL_HEX8(0xA5u, back_mem[0x3FFFFEu]);
    TEST_ASSERT_EQUAL_HEX8(0x5Au, back_mem[0x3FFFFFu]);
}

/* At the top of the 16 MB space a word wraps to 000000h (FFFFFFh lies beyond the 4 MB array: FFh) */
static void test_24bit_mask_wraps_at_16m(void)
{
    setup(16, 8);
    TEST_ASSERT_EQUAL_HEX16((uint16_t)(0xFFu | ref_mem[0] << 8), bus.read16(bus.ctx, 0xFFFFFFu));
    bus.write16(bus.ctx, 0xFFFFFFu, 0x4321u);
    cache_flush(&cache);
    TEST_ASSERT_EQUAL_HEX8(0x43u, back_mem[0u]);
}

static void test_random_against_reference(void)
{
    random_against_reference(16, 8, 0x9E3779B9u);
    random_against_reference(4, 64, 0xDEADBEEFu);
    random_against_reference(64, 16, 0x2468ACE0u);
    random_against_reference(32, 2, 0x31415926u);   /* a single set */
    /* 24-bit addresses up to 3FFFFFh (the AT's extended memory) */
    random_against_reference_mask(16, 8, 0x4A7C15E5u, 0x3FFFFFu);
    random_against_reference_mask(32, 64, 0x51ED2701u, 0x3FFFFFu);
}

/* The backend without memory - reads 00h, writes are dropped; behind a cache only the cached lines survive */
static void test_zero_backend(void)
{
    cache_backend_t b = cache_zero_backend();
    uint8_t buf[32];
    memset(buf, 0x5A, sizeof buf);
    b.read_line(b.ctx, 0x123440u, buf, sizeof buf);
    for (unsigned i = 0; i < sizeof buf; i++)
        TEST_ASSERT_EQUAL_HEX8(0x00u, buf[i]);
    b.write_line(b.ctx, 0x123440u, buf, sizeof buf); /* no effect */
    cache_config_t cfg = {16, 8, data_store, tag_store, dirty_store, lru_store, b}; /* 4 sets, set stride 64 bytes */
    TEST_ASSERT_TRUE(cache_init(&cache, &cfg));
    cache_write8(&cache, 0x10u, 0x77u);
    TEST_ASSERT_EQUAL_HEX8(0x77u, cache_read8(&cache, 0x10u));
    cache_write8(&cache, 0x50u, 0x01u); /* same set */
    cache_write8(&cache, 0x90u, 0x02u); /* same set again: 10h is evicted (written back to nowhere) */
    TEST_ASSERT_EQUAL_HEX8(0x00u, cache_read8(&cache, 0x10u));
}

void run_cache_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_init_rejects_bad_geometry);
    RUN_TEST(test_attach_fills_memory_callbacks_only);
    RUN_TEST(test_hit_miss);
    RUN_TEST(test_dirty_writeback_on_eviction);
    RUN_TEST(test_word_across_line);
    RUN_TEST(test_fetch_window);
    RUN_TEST(test_window_gen);
    RUN_TEST(test_2way_lru);
    RUN_TEST(test_flush_invalidate);
    RUN_TEST(test_addresses_above_1m);
    RUN_TEST(test_24bit_mask_wraps_at_16m);
    RUN_TEST(test_random_against_reference);
    RUN_TEST(test_zero_backend);
}
