/* test/unit/test_machine_cache.c - the swappable memory bus of the machine (rp2atu/machine.h,
 * machine_init_bus) on the cache bus (test_cachebus.h: 4 KB / 32-byte lines / 2-way), and the guest memory
 * accessors machine_peek / poke / copy_* on both buses. The BIOS and disk tests also run on the cache bus
 * (run_bios_cache_tests, run_bios_disk_cache_tests). */
#include <string.h>

#include "rp2atu/cache.h"
#include "rp2atu/cpu_internal.h"
#include "rp2atu/machine.h"
#include "test_cachebus.h"
#include "test_cga_card_helper.h"
#include "test_suites.h"
#include "unity.h"

static uint8_t psram[MACHINE_RAM_SIZE];
static uint8_t rom[MACHINE_ROM_SIZE];
static uint8_t buf[0x4000];
static uint8_t buf2[0x4000];
static test_cachebus_t cb;
static machine_t m;

#define CODE_ORG 0x0100u

static void fill_rom(void)
{
    for (uint32_t i = 0; i < sizeof rom; i++)
        rom[i] = (uint8_t)(i * 7u + 3u);
    static const uint8_t reset_jump[] = {0xEA, 0x00, 0x01, 0x00, 0x00}; /* JMP FAR 0000:0100 */
    memcpy(&rom[0xFFF0], reset_jump, sizeof reset_jump);
}

/* Machine on the cache bus; psram holds code at 0000:0100 if given. */
static void setup_cache(const uint8_t *code, size_t n)
{
    memset(psram, 0, sizeof psram);
    fill_rom();
    if (code != NULL)
        memcpy(&psram[CODE_ORG], code, n);
    test_cachebus_machine_init(&cb, &m, psram, rom);
}

/* Machine on the plain arrays (machine_init); psram doubles as the RAM array. */
static void setup_array(void)
{
    memset(psram, 0, sizeof psram);
    fill_rom();
    machine_config_t cfg = {0u, test_cga_card()};
    machine_mem_t mem = {psram, rom, NULL};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
}

static uint16_t bus_rd16(uint32_t a) { return m.cpu.bus.read16(m.cpu.bus.ctx, a); }
static void bus_wr16(uint32_t a, uint16_t v) { m.cpu.bus.write16(m.cpu.bus.ctx, a, v); }

/* ---- wiring ---- */

static void test_mcache_bus_wiring(void)
{
    setup_cache(NULL, 0);
    machine_membus_t bus;
    machine_membus_from_cache(&bus, &cb.cache);
    TEST_ASSERT_EQUAL_PTR(&cb.cache, bus.ctx);
    TEST_ASSERT_TRUE(bus.read8 == cache_2w_read8);
    TEST_ASSERT_TRUE(bus.write16 == cache_2w_write16);
    TEST_ASSERT_TRUE(bus.fetch_window == cache_2w_fetch_window);
    TEST_ASSERT_EQUAL_PTR(&cb.cache.window_gen, bus.window_gen);
    /* the CPU sees the machine's dispatch (ROM, open bus) but the cache's generation counter */
    TEST_ASSERT_EQUAL_PTR(&m, m.cpu.bus.ctx);
    TEST_ASSERT_EQUAL_PTR(&cb.cache.window_gen, m.cpu.bus.window_gen);
    TEST_ASSERT_EQUAL_PTR(rom, m.mem.rom);
    TEST_ASSERT_NULL(m.mem.ram);
    TEST_ASSERT_NULL(m.mem.ext);
}

/* A bus without a generation counter: the CPU falls back to the machine's own. */
static void test_mcache_bus_without_window_gen(void)
{
    setup_cache(NULL, 0);
    machine_membus_t bus;
    machine_membus_from_cache(&bus, &cb.cache);
    bus.window_gen = NULL;
    machine_config_t cfg = {0u, test_cga_card()};
    TEST_ASSERT_TRUE(machine_init_bus(&m, &cfg, &bus, rom));
    TEST_ASSERT_EQUAL_PTR(&m.window_gen, m.cpu.bus.window_gen);
}

/* ---- memory map ---- */

static void test_mcache_memory_map(void)
{
    setup_cache(NULL, 0);
    machine_poke8(&m, 0x00000u, 0x11u);
    machine_poke8(&m, 0x9FFFFu, 0x22u);
    TEST_ASSERT_EQUAL_HEX8(0x11u, machine_peek8(&m, 0x00000u));
    TEST_ASSERT_EQUAL_HEX8(0x22u, machine_peek8(&m, 0x9FFFFu));
    TEST_ASSERT_EQUAL_HEX8(0x00u, psram[0]);              /* write-back: still in the cache */
    cache_flush(&cb.cache);
    TEST_ASSERT_EQUAL_HEX8(0x11u, psram[0]);
    TEST_ASSERT_EQUAL_HEX8(0x22u, psram[0x9FFFF]);
    /* open bus and the video card: never the cache */
    uint32_t misses = cb.cache.misses;
    machine_poke8(&m, 0xA0000u, 0x33u);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, machine_peek8(&m, 0xA0000u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, machine_peek8(&m, 0xB7FFFu)); /* the MDA window: the card's first 4 KB */
    TEST_ASSERT_EQUAL_HEX8(0xFFu, machine_peek8(&m, 0xC0000u));  /* open bus above the card */
    TEST_ASSERT_EQUAL_HEX8(0xFFu, machine_peek8(&m, 0xEFFFFu));
    /* video RAM: the CGA text window (its memory, not the cache) */
    machine_poke8(&m, 0xB8000u, 0x44u);
    machine_poke8(&m, 0xB8123u, 0x55u);
    TEST_ASSERT_EQUAL_HEX8(0x44u, test_cga_text(0x0000u));
    TEST_ASSERT_EQUAL_HEX8(0x55u, test_cga_text(0x0123u));
    TEST_ASSERT_EQUAL_HEX8(0x55u, machine_peek8(&m, 0xB8123u));
    TEST_ASSERT_EQUAL_UINT32(misses, cb.cache.misses);
    TEST_ASSERT_EQUAL_HEX8(0x00u, psram[0x123]);
    /* ROM: from the rom pointer, writes ignored, never in the cache */
    TEST_ASSERT_EQUAL_HEX8(rom[0x1234], machine_peek8(&m, 0xF1234u));
    machine_poke8(&m, 0xF1234u, (uint8_t)~rom[0x1234]);
    TEST_ASSERT_EQUAL_HEX8((uint8_t)(0x1234u * 7u + 3u), machine_peek8(&m, 0xF1234u));
    TEST_ASSERT_EQUAL_UINT32(misses, cb.cache.misses);
    /* addresses are 24 bits: 100000h is not RAM (no extended memory here), 1000000h wraps to 0 */
    TEST_ASSERT_EQUAL_HEX8(0xFFu, machine_peek8(&m, 0x100000u));
    TEST_ASSERT_EQUAL_HEX8(0x11u, machine_peek8(&m, 0x1000000u));
}

/* 16-bit accesses straddling a cache line, and with pressure on the 4 KB cache: data survives evictions. */
static void test_mcache_word_across_lines(void)
{
    setup_cache(NULL, 0);
    machine_poke16(&m, 0x101Fu, 0xBEEFu);                  /* 101Fh / 1020h: two lines */
    TEST_ASSERT_EQUAL_HEX8(0xEFu, machine_peek8(&m, 0x101Fu));
    TEST_ASSERT_EQUAL_HEX8(0xBEu, machine_peek8(&m, 0x1020u));
    TEST_ASSERT_EQUAL_HEX16(0xBEEFu, machine_peek16(&m, 0x101Fu));
    bus_wr16(0x203Fu, 0x1234u);
    TEST_ASSERT_EQUAL_HEX16(0x1234u, bus_rd16(0x203Fu));
    for (uint32_t a = 0x10000u; a < 0x10000u + 3u * sizeof buf; a += 2u)    /* 48 KB, odd words */
        machine_poke16(&m, a + 1u, (uint16_t)(a * 3u + 1u));
    for (uint32_t a = 0x10000u; a < 0x10000u + 3u * sizeof buf; a += 2u)
        TEST_ASSERT_EQUAL_HEX16((uint16_t)(a * 3u + 1u), machine_peek16(&m, a + 1u));
    TEST_ASSERT_EQUAL_HEX16(0xBEEFu, machine_peek16(&m, 0x101Fu));
    TEST_ASSERT_TRUE(cb.cache.writebacks > 0u);
    cache_flush(&cb.cache);
    TEST_ASSERT_EQUAL_HEX8(0xEFu, psram[0x101F]);
    TEST_ASSERT_EQUAL_HEX8(0xBEu, psram[0x1020]);
}

/* 16-bit accesses at the region ends are split: RAM / open bus, the card / open bus, ROM / above 1 MB (open bus, A20 on after
 * reset). */
static void test_mcache_word_across_regions(void)
{
    setup_cache(NULL, 0);
    machine_poke16(&m, 0x9FFFFu, 0xA1B2u);
    TEST_ASSERT_EQUAL_HEX8(0xB2u, machine_peek8(&m, 0x9FFFFu));
    TEST_ASSERT_EQUAL_HEX16(0xFFB2u, machine_peek16(&m, 0x9FFFFu));
    TEST_ASSERT_EQUAL_HEX16(0xFFB2u, bus_rd16(0x9FFFFu));
    TEST_ASSERT_EQUAL_HEX16(0xFF00u, machine_peek16(&m, 0xBFFFFu));   /* the card's last byte -> open bus */
    machine_poke8(&m, 0x00000u, 0x5Au);
    TEST_ASSERT_EQUAL_HEX16((uint16_t)(0xFF00u | rom[0xFFFF]), bus_rd16(0xFFFFFu));
    machine_poke16(&m, 0xFFFFFu, 0x7788u);                  /* ROM byte ignored, nothing above 1 MB */
    TEST_ASSERT_EQUAL_HEX8(0x5Au, machine_peek8(&m, 0x00000u));
    TEST_ASSERT_EQUAL_HEX16((uint16_t)(rom[0x1001] << 8 | rom[0x1000]), machine_peek16(&m, 0xF1000u));
}

/* The AT over the cache bus as on the Pico - the cache in the 16 MB address space (addr_mask
 * CACHE_ADDR_MASK), the simulated PSRAM holding 1 MB + 3 MB of extended memory at the guest addresses. Words across a
 * cache line inside the extended memory, and the low and high megabytes sharing cache sets, stay apart. */
static uint8_t at_psram[MACHINE_EXT_BASE + MACHINE_AT_EXT_DEFAULT];

static void test_mcache_at_extended_memory(void)
{
    static test_cachebus_t t;
    memset(&t, 0, sizeof t);
    memset(at_psram, 0, sizeof at_psram);
    fill_rom();
    cache_array_init(&t.psram, at_psram, sizeof at_psram);
    cache_config_t cfg = {
        .line_size = TEST_CACHE_LINE,
        .line_count = TEST_CACHE_LINES,
        .data = t.data,
        .tags = t.tags,
        .dirty = t.dirty,
        .lru = t.lru,
        .backend = cache_array_backend(&t.psram),
    };
    TEST_ASSERT_TRUE(cache_init(&t.cache, &cfg));
    machine_membus_t bus;
    machine_membus_from_cache(&bus, &t.cache);
    const machine_config_t mc = {MACHINE_AT_EXT_DEFAULT, test_cga_card()};
    TEST_ASSERT_TRUE(machine_init_bus(&m, &mc, &bus, rom));
    TEST_ASSERT_TRUE(machine_a20(&m));
    machine_poke16(&m, 0x10001Fu, 0xBEEFu);              /* two cache lines above 1 MB */
    machine_poke16(&m, 0x00001Fu, 0x1234u);              /* the same sets below 1 MB */
    bus_wr16(0x3FFFDFu, 0xCAFEu);                         /* CPU bus, top of the extended memory */
    TEST_ASSERT_EQUAL_HEX16(0xBEEFu, machine_peek16(&m, 0x10001Fu));
    TEST_ASSERT_EQUAL_HEX16(0x1234u, machine_peek16(&m, 0x00001Fu));
    TEST_ASSERT_EQUAL_HEX16(0xCAFEu, bus_rd16(0x3FFFDFu));
    cache_flush(&t.cache);
    TEST_ASSERT_EQUAL_HEX8(0xEFu, at_psram[0x10001F]);
    TEST_ASSERT_EQUAL_HEX8(0xBEu, at_psram[0x100020]);
    TEST_ASSERT_EQUAL_HEX8(0x34u, at_psram[0x00001F]);
    TEST_ASSERT_EQUAL_HEX8(0x12u, at_psram[0x000020]);
    TEST_ASSERT_EQUAL_HEX8(0xFEu, at_psram[0x3FFFDF]);
    TEST_ASSERT_EQUAL_HEX8(0xCAu, at_psram[0x3FFFE0]);
}

/* ---- code window ---- */

static void test_mcache_fetch_window(void)
{
    setup_cache(NULL, 0);
    machine_poke8(&m, 0x1234u, 0x9Au);
    uint32_t avail = 0u;
    const uint8_t *p = m.cpu.bus.fetch_window(m.cpu.bus.ctx, 0x1234u, &avail);
    TEST_ASSERT_NOT_NULL(p);
    TEST_ASSERT_EQUAL_UINT32(TEST_CACHE_LINE - (0x1234u & (TEST_CACHE_LINE - 1u)), avail);
    TEST_ASSERT_EQUAL_HEX8(0x9Au, p[0]);
    machine_poke8(&m, 0x1235u, 0x9Bu);                      /* live: writes through the bus show up */
    TEST_ASSERT_EQUAL_HEX8(0x9Bu, p[1]);
    /* the last line of RAM: never beyond 9FFFFh */
    p = m.cpu.bus.fetch_window(m.cpu.bus.ctx, 0x9FFFEu, &avail);
    TEST_ASSERT_NOT_NULL(p);
    TEST_ASSERT_EQUAL_UINT32(2u, avail);
    /* video RAM: the CGA card's, no code window */
    avail = 123u;
    TEST_ASSERT_NULL(m.cpu.bus.fetch_window(m.cpu.bus.ctx, 0xB8010u, &avail));
    TEST_ASSERT_EQUAL_UINT32(0u, avail);
    /* ROM: the rom pointer */
    p = m.cpu.bus.fetch_window(m.cpu.bus.ctx, 0xF1234u, &avail);
    TEST_ASSERT_EQUAL_PTR(&rom[0x1234], p);
    TEST_ASSERT_EQUAL_UINT32(0x10000u - 0x1234u, avail);
    /* open bus */
    avail = 123u;
    TEST_ASSERT_NULL(m.cpu.bus.fetch_window(m.cpu.bus.ctx, 0xA0000u, &avail));
    TEST_ASSERT_EQUAL_UINT32(0u, avail);
    avail = 123u;
    TEST_ASSERT_NULL(m.cpu.bus.fetch_window(m.cpu.bus.ctx, 0xC0000u, &avail));
    TEST_ASSERT_EQUAL_UINT32(0u, avail);
    avail = 123u;
    TEST_ASSERT_NULL(m.cpu.bus.fetch_window(m.cpu.bus.ctx, 0xD0000u, &avail));
    TEST_ASSERT_EQUAL_UINT32(0u, avail);
}

/* machine_invalidate_windows / machine_reset drop the CPU's window even though the generation counter it watches
 * is the cache's (the machine cannot bump that one). */
static void test_mcache_invalidate_drops_window(void)
{
    static const uint8_t code[] = {0x90, 0xEB, 0xFE}; /* NOP; JMP $ (keeps fetching) */
    setup_cache(code, sizeof code);
    machine_run(&m, 50u);
    TEST_ASSERT_TRUE(m.cpu.win_len != 0u);
    machine_invalidate_windows(&m);
    TEST_ASSERT_EQUAL_UINT32(0u, m.cpu.win_len);
    machine_run(&m, 50u);
    TEST_ASSERT_TRUE(m.cpu.win_len != 0u);
    machine_reset(&m);
    TEST_ASSERT_EQUAL_UINT32(0u, m.cpu.win_len);
}

/* ---- copy ---- */

static void test_mcache_copy_in_out(void)
{
    setup_cache(NULL, 0);
    for (uint32_t i = 0; i < sizeof buf; i++)
        buf[i] = (uint8_t)(i * 13u + (i >> 8));
    machine_copy_in(&m, 0x20007u, buf, sizeof buf);         /* unaligned, 513 lines, 4x the cache */
    memset(buf2, 0, sizeof buf2);
    machine_copy_out(&m, 0x20007u, buf2, sizeof buf2);
    TEST_ASSERT_EQUAL_MEMORY(buf, buf2, sizeof buf);
    cache_flush(&cb.cache);
    TEST_ASSERT_EQUAL_MEMORY(buf, &psram[0x20007], sizeof buf);
    /* across 1 MB: ROM bytes are not written, the rest is open bus (no extended memory, 24-bit addresses) */
    static const uint8_t four[] = {1, 2, 3, 4};
    machine_copy_in(&m, 0xFFFFEu, four, sizeof four);
    uint8_t out[4];
    machine_copy_out(&m, 0xFFFFEu, out, sizeof out);
    TEST_ASSERT_EQUAL_HEX8(rom[0xFFFE], out[0]);
    TEST_ASSERT_EQUAL_HEX8(rom[0xFFFF], out[1]);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, out[2]);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, out[3]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, machine_peek8(&m, 0x00000u));
    /* across the end of the 1 MB space at 16 MB: wraps to 00000h */
    machine_copy_in(&m, 0xFFFFFEu, four, sizeof four);
    TEST_ASSERT_EQUAL_HEX8(3u, machine_peek8(&m, 0x00000u));
    TEST_ASSERT_EQUAL_HEX8(4u, machine_peek8(&m, 0x00001u));
    /* into video RAM: the CGA text window */
    machine_copy_in(&m, 0xB9000u, four, sizeof four);
    for (unsigned i = 0; i < sizeof four; i++)
        TEST_ASSERT_EQUAL_HEX8(four[i], test_cga_text(0x1000u + i));
}

/* ---- a program on the small cache: evictions, self-modifying code ---- */

static void test_mcache_program_runs(void)
{
    static const uint8_t code[] = {
        0xFC,                               /* 0100 CLD */
        0xBF, 0x00, 0x20,                   /* 0101 MOV DI,2000h */
        0xB9, 0x00, 0x10,                   /* 0104 MOV CX,1000h */
        0xB8, 0x34, 0x12,                   /* 0107 MOV AX,1234h */
        0xF3, 0xAB,                         /* 010A REP STOSW (8 KB) */
        0xBE, 0x00, 0x20,                   /* 010C MOV SI,2000h */
        0xB9, 0x00, 0x20,                   /* 010F MOV CX,2000h */
        0x31, 0xDB,                         /* 0112 XOR BX,BX */
        0x30, 0xE4,                         /* 0114 XOR AH,AH */
        0xAC,                               /* 0116 LODSB */
        0x01, 0xC3,                         /* 0117 ADD BX,AX */
        0xE2, 0xFB,                         /* 0119 LOOP 0116 */
        0x89, 0x1E, 0x00, 0x05,             /* 011B MOV [0500h],BX */
        0xC7, 0x06, 0x25, 0x01, 0xB0, 0x77, /* 011F MOV WORD [0125h],77B0h (= MOV AL,77h) */
        0x90, 0x90,                         /* 0125 patched */
        0xA2, 0x02, 0x05,                   /* 0127 MOV [0502h],AL */
        0xF4,                               /* 012A HLT */
    };
    setup_cache(code, sizeof code);
    for (uint32_t done = 0; !m.cpu.halted && done < 2000000u;)
        done += machine_run(&m, 10000u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(0x6000u, machine_peek16(&m, 0x0500u)); /* 4096 * (34h + 12h) mod 10000h */
    TEST_ASSERT_EQUAL_HEX8(0x77u, machine_peek8(&m, 0x0502u));
    TEST_ASSERT_EQUAL_HEX16(0x1234u, machine_peek16(&m, 0x2000u));
    TEST_ASSERT_EQUAL_HEX16(0x1234u, machine_peek16(&m, 0x3FFEu));
    TEST_ASSERT_EQUAL_HEX16(0x0000u, machine_peek16(&m, 0x4000u));
    TEST_ASSERT_TRUE(cb.cache.misses > TEST_CACHE_LINES);   /* the 8 KB block did not fit */
}

/* ---- the same accessors on the plain arrays ---- */

static void test_mbus_array_accessors(void)
{
    setup_array();
    machine_poke8(&m, 0x00123u, 0xA5u);
    TEST_ASSERT_EQUAL_HEX8(0xA5u, psram[0x123]);
    psram[0x9FFFF] = 0x42u;
    TEST_ASSERT_EQUAL_HEX8(0x42u, machine_peek8(&m, 0x9FFFFu));
    TEST_ASSERT_EQUAL_HEX16(0xFF42u, machine_peek16(&m, 0x9FFFFu));
    machine_poke16(&m, 0x00400u, 0x1234u);
    TEST_ASSERT_EQUAL_HEX8(0x34u, psram[0x400]);
    TEST_ASSERT_EQUAL_HEX8(0x12u, psram[0x401]);
    machine_poke8(&m, 0xF0010u, 0x00u);
    TEST_ASSERT_EQUAL_HEX8(rom[0x10], machine_peek8(&m, 0xF0010u));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, machine_peek8(&m, 0xA0000u));
    static const uint8_t four[] = {1, 2, 3, 4};
    machine_copy_in(&m, 0xFFFFFEu, four, sizeof four);   /* wraps at 16 MB */
    TEST_ASSERT_EQUAL_HEX8(3u, psram[0]);
    TEST_ASSERT_EQUAL_HEX8(4u, psram[1]);
    uint8_t out[4];
    machine_copy_out(&m, 0x00400u, out, sizeof out);
    TEST_ASSERT_EQUAL_HEX8(0x34u, out[0]);
    TEST_ASSERT_EQUAL_HEX8(0x12u, out[1]);
    /* the array bus keeps its own generation counter */
    TEST_ASSERT_EQUAL_PTR(&m.window_gen, m.cpu.bus.window_gen);
}

void run_machine_cache_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_mcache_bus_wiring);
    RUN_TEST(test_mcache_bus_without_window_gen);
    RUN_TEST(test_mcache_memory_map);
    RUN_TEST(test_mcache_word_across_lines);
    RUN_TEST(test_mcache_word_across_regions);
    RUN_TEST(test_mcache_at_extended_memory);
    RUN_TEST(test_mcache_fetch_window);
    RUN_TEST(test_mcache_invalidate_drops_window);
    RUN_TEST(test_mcache_copy_in_out);
    RUN_TEST(test_mcache_program_runs);
    RUN_TEST(test_mbus_array_accessors);
}
