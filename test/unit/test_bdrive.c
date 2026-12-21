/* test/unit/test_bdrive.c - U5 task 3: drive B: on the flash store (bdrive.h): the flash guard, the first start
 * (erase-all + empty disk), power cuts during it, the states and the blockdev. The B: region is a simulated NOR of
 * 768 KB with synchronous erases (as the program flash adapter) and the weak-erase model. */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "rp2atu/bdrive.h"
#include "rp2atu/crc32.h"
#include "rp2atu/fat12_blank.h"
#include "rp2atu/sim_nor.h"
#include "test_suites.h"
#include "unity.h"

#define REGION RP2ATU_FLASH_B_SIZE
#define SERIAL 0x20261220u

static sim_nor_t s;
static uint8_t *mem;
static uint8_t weak_map[SIM_NOR_WEAK_MAP_BYTES(REGION)];
static uint8_t line_mem[BDRIVE_CACHE_LINES * HDD_CACHE_LINE];
static hdd_cache_store_t store;
static bdrive_t d;

static ru_nor_t *region_up(bool blank)
{
    if (mem == NULL)
        mem = malloc(REGION);
    TEST_ASSERT_NOT_NULL(mem);
    TEST_ASSERT_TRUE(sim_nor_init(&s, mem, REGION, blank));
    sim_nor_set_sync_erase(&s, true);
    sim_nor_set_weak_map(&s, weak_map);
    hdd_cache_store_ram(&store, line_mem, BDRIVE_CACHE_LINES);
    return sim_nor_port(&s);
}

static void foreign_fill(uint32_t seed)
{
    uint32_t x = seed | 1u;
    for (uint32_t i = 0; i < REGION; i += 4u) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        memcpy(mem + i, &x, 4u);
    }
}

/* the 14 template sectors read through the drive equal fat12_blank */
static void assert_template(void)
{
    uint8_t got[512], want[512];
    for (uint32_t lba = 0; lba < FAT12_BLANK_SECTORS; lba++) {
        TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, hdd_cache_read(&d.hc, lba, 1u, got));
        fat12_blank_sector(lba, SERIAL, want);
        TEST_ASSERT_EQUAL_MEMORY(want, got, 512u);
    }
}

/* an image that reaches past 13F000h never lets B: touch the region (no read, no operation) */
static void test_overlap_guard(void)
{
    ru_nor_t *n = region_up(true);
    TEST_ASSERT_TRUE(RP2ATU_FLASH_IMAGE_FITS(RP2ATU_FLASH_B_BASE));
    TEST_ASSERT_FALSE(RP2ATU_FLASH_IMAGE_FITS(RP2ATU_FLASH_B_BASE + 1u));
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_OVERLAP, bdrive_open(&d, n, &store, RP2ATU_FLASH_B_BASE + 1u));
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_OVERLAP, bdrive_prepare(&d, SERIAL));
    TEST_ASSERT_EQUAL_UINT32(0u, s.stats.reads);
    TEST_ASSERT_EQUAL_UINT32(0u, s.stats.ops);
    blockdev_t bd;
    bdrive_blockdev(&d, &bd);
    uint16_t cyl;
    uint8_t heads, spt;
    bool wp;
    uint8_t sec[512];
    TEST_ASSERT_FALSE(bd.geometry(bd.ctx, &cyl, &heads, &spt, &wp));
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_NO_MEDIA, bd.read(bd.ctx, 0u, 1u, sec));
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_NO_MEDIA, bd.write(bd.ctx, 0u, 1u, sec));
    TEST_ASSERT_EQUAL_UINT32(0u, s.stats.reads);
    /* exactly at the limit: opened */
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_PREPARE, bdrive_open(&d, n, &store, RP2ATU_FLASH_B_BASE));
    TEST_ASSERT_EQUAL_STRING("image overlaps B:", bdrive_state_name(BDRIVE_OVERLAP));
}

/* first start on foreign content: erase-all (194 operations, 4 KB only) + the empty disk; then READY on every open */
static void test_first_start(void)
{
    ru_nor_t *n = region_up(true);
    foreign_fill(7u);
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_PREPARE, bdrive_open(&d, n, &store, 0u));
    TEST_ASSERT_TRUE(d.erase_all);
    TEST_ASSERT_EQUAL_UINT32(0u, s.stats.ops); /* the open writes nothing */
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_READY, bdrive_prepare(&d, SERIAL));
    TEST_ASSERT_TRUE(d.prepared);
    TEST_ASSERT_TRUE(d.hn.fully_erased);
    TEST_ASSERT_EQUAL_UINT32(192u, s.stats.erase_starts + s.stats.erases); /* every sector once */
    TEST_ASSERT_EQUAL_UINT32(0u, s.stats.weak_progs);
    TEST_ASSERT_EQUAL_UINT32(2u, d.hn.st.direct); /* both template homes DIRECT into the erased region */
    TEST_ASSERT_EQUAL_UINT32(0u, d.hn.st.copy);
    TEST_ASSERT_FALSE(hdd_cache_unsynced(&d.hc));
    assert_template();
    /* the data area reads erased (DOS never reads it before writing) */
    uint8_t sec[512];
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, hdd_cache_read(&d.hc, 1439u, 1u, sec));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, sec[0]);
    /* reopen: READY at once, nothing written */
    uint32_t ops = s.stats.ops;
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_READY, bdrive_open(&d, n, &store, 0u));
    TEST_ASSERT_FALSE(d.prepared);
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_READY, bdrive_prepare(&d, SERIAL)); /* nothing to do */
    TEST_ASSERT_EQUAL_UINT32(ops, s.stats.ops);
    assert_template();
    /* a blank (all FFh) region and a C: header behave the same (BLANK) */
    n = region_up(true);
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_PREPARE, bdrive_open(&d, n, &store, 0u));
    TEST_ASSERT_TRUE(d.erase_all);
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_READY, bdrive_prepare(&d, SERIAL));
    assert_template();
}

/* the blockdev: geometry 80 x 2 x 9, writable, the change line once per attach, AH=05h accepted without writing,
 * data through the cache and back after a flush and a reopen */
static void test_blockdev(void)
{
    ru_nor_t *n = region_up(true);
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_PREPARE, bdrive_open(&d, n, &store, 0u));
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_READY, bdrive_prepare(&d, SERIAL));
    blockdev_t bd;
    bdrive_blockdev(&d, &bd);
    uint16_t cyl = 0;
    uint8_t heads = 0, spt = 0;
    bool wp = true;
    TEST_ASSERT_TRUE(bd.geometry(bd.ctx, &cyl, &heads, &spt, &wp));
    TEST_ASSERT_EQUAL_UINT16(80u, cyl);
    TEST_ASSERT_EQUAL_UINT8(2u, heads);
    TEST_ASSERT_EQUAL_UINT8(9u, spt);
    TEST_ASSERT_FALSE(wp);
    TEST_ASSERT_TRUE(bd.take_changed(bd.ctx));
    TEST_ASSERT_FALSE(bd.take_changed(bd.ctx));
    uint32_t ops = s.stats.ops;
    TEST_ASSERT_NOT_NULL(bd.format_track);
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, bd.format_track(bd.ctx, 79u, 1u));
    TEST_ASSERT_FALSE(hdd_cache_unsynced(&d.hc));
    TEST_ASSERT_EQUAL_UINT32(ops, s.stats.ops);
    uint8_t w[2 * 512], r[2 * 512];
    for (unsigned i = 0; i < sizeof w; i++)
        w[i] = (uint8_t)(i * 7u + 3u);
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, bd.write(bd.ctx, 1000u, 2u, w));
    TEST_ASSERT_TRUE(hdd_cache_unsynced(&d.hc));
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, bd.read(bd.ctx, 1000u, 2u, r));
    TEST_ASSERT_EQUAL_MEMORY(w, r, sizeof w);
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_SECTOR_NOT_FOUND, bd.read(bd.ctx, 1440u, 1u, r));
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_flush(&d.hc));
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_READY, bdrive_open(&d, n, &store, 0u));
    bdrive_blockdev(&d, &bd);
    TEST_ASSERT_TRUE(bd.take_changed(bd.ctx)); /* set again by the attach */
    memset(r, 0, sizeof r);
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, bd.read(bd.ctx, 1000u, 2u, r));
    TEST_ASSERT_EQUAL_MEMORY(w, r, sizeof w);
    assert_template();
    TEST_ASSERT_EQUAL_UINT32(0u, s.stats.weak_progs);
}

/* a power cut at every operation of the first start: the next start finds PREPARE (or READY once the boot sector is
 * on the flash) and ends with the complete empty disk */
static void test_first_start_power_cuts(void)
{
    ru_nor_t *n = region_up(true);
    foreign_fill(3u);
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_PREPARE, bdrive_open(&d, n, &store, 0u));
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_READY, bdrive_prepare(&d, SERIAL));
    const uint32_t total = s.stats.ops;
    TEST_ASSERT_TRUE(total > 194u);
    unsigned ready_direct = 0, again = 0, without_erase_all = 0;
    for (uint32_t k = 1u; k <= total; k++) {
        n = region_up(true);
        foreign_fill(3u);
        sim_nor_seed(&s, k);
        TEST_ASSERT_EQUAL_UINT8(BDRIVE_PREPARE, bdrive_open(&d, n, &store, 0u));
        sim_nor_set_power_cut(&s, k);
        uint8_t st = bdrive_prepare(&d, SERIAL);
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(BDRIVE_FAILED, st, "the cut must stop the prepare");
        TEST_ASSERT_FALSE(sim_nor_powered(&s));
        sim_nor_power_on(&s);
        st = bdrive_open(&d, n, &store, 0u);
        if (st == BDRIVE_READY) {
            ready_direct++;
        } else {
            TEST_ASSERT_EQUAL_UINT8_MESSAGE(BDRIVE_PREPARE, st, "after a cut: PREPARE or READY");
            if (!d.erase_all)
                without_erase_all++;
            again++;
            TEST_ASSERT_EQUAL_UINT8(BDRIVE_READY, bdrive_prepare(&d, SERIAL));
        }
        assert_template();
        TEST_ASSERT_EQUAL_UINT32(0u, s.stats.weak_progs);
    }
    TEST_ASSERT_TRUE(again > 0u);
    TEST_ASSERT_TRUE(without_erase_all > 0u); /* cuts in the template writes */
    TEST_ASSERT_TRUE(ready_direct > 0u);      /* cuts after the boot sector's home */
}

/* a B: of another format version: INCOMPATIBLE, nothing written, no medium; the prepare does nothing */
static void test_incompatible(void)
{
    ru_nor_t *n = region_up(true);
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_PREPARE, bdrive_open(&d, n, &store, 0u));
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_READY, bdrive_prepare(&d, SERIAL));
    hdd_nor_hdr_t h;
    memcpy(&h, mem, sizeof h);
    TEST_ASSERT_EQUAL_MEMORY("R2AUFDB", h.magic, 8u);
    h.version = HDD_NOR_VERSION + 1u;
    h.crc = crc32_update(0, (const uint8_t *)&h, offsetof(hdd_nor_hdr_t, crc));
    memcpy(mem, &h, sizeof h);
    uint32_t ops = s.stats.ops;
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_INCOMPATIBLE, bdrive_open(&d, n, &store, 0u));
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_INCOMPATIBLE, bdrive_prepare(&d, SERIAL));
    TEST_ASSERT_EQUAL_UINT32(ops, s.stats.ops);
    blockdev_t bd;
    bdrive_blockdev(&d, &bd);
    uint16_t cyl;
    uint8_t heads, spt, sec[512];
    bool wp;
    TEST_ASSERT_FALSE(bd.geometry(bd.ctx, &cyl, &heads, &spt, &wp));
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_NO_MEDIA, bd.read(bd.ctx, 0u, 1u, sec));
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_NO_MEDIA, bd.format_track(bd.ctx, 0u, 0u));
    TEST_ASSERT_EQUAL_STRING("incompatible format", bdrive_state_name(BDRIVE_INCOMPATIBLE));
}

/* a flash read error at the open, a region of the wrong size: FAILED, not attached */
static void test_failed(void)
{
    ru_nor_t *n = region_up(true);
    sim_nor_set_fail_read(&s, 1u);
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_FAILED, bdrive_open(&d, n, &store, 0u));
    TEST_ASSERT_NOT_EQUAL(0, d.err);
    /* 1 MB instead of 768 KB */
    static uint8_t big[0x100000];
    sim_nor_t s2;
    TEST_ASSERT_TRUE(sim_nor_init(&s2, big, sizeof big, true));
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_FAILED, bdrive_open(&d, sim_nor_port(&s2), &store, 0u));
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_FAILED, bdrive_open(&d, NULL, &store, 0u));
    /* an error during the erase-all: FAILED (the next start begins again) */
    n = region_up(true);
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_PREPARE, bdrive_open(&d, n, &store, 0u));
    sim_nor_set_fail(&s, 20u);
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_FAILED, bdrive_prepare(&d, SERIAL));
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_PREPARE, bdrive_open(&d, n, &store, 0u));
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_READY, bdrive_prepare(&d, SERIAL));
    assert_template();
}

void run_bdrive_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_overlap_guard);
    RUN_TEST(test_first_start);
    RUN_TEST(test_blockdev);
    RUN_TEST(test_first_start_power_cuts);
    RUN_TEST(test_incompatible);
    RUN_TEST(test_failed);
}
