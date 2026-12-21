/* U3 Task 3a: the simulated NOR (rp2atu/sim_nor.h) - semantics, busy model, partial results of a power cut, file */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rp2atu/sim_nor.h"
#include "test_suites.h"
#include "unity.h"

#define SZ (256u * 1024u)

static uint8_t *mem;
static sim_nor_t s;

static void up(void)
{
    if (!mem)
        mem = malloc(SZ);
    TEST_ASSERT_NOT_NULL(mem);
    TEST_ASSERT_TRUE(sim_nor_init(&s, mem, SZ, true));
}

static void test_init_rules(void)
{
    uint8_t m[65536];
    sim_nor_t t;
    TEST_ASSERT_FALSE(sim_nor_init(&t, m, 4096u, true));
    TEST_ASSERT_FALSE(sim_nor_init(&t, m, 0u, true));
    TEST_ASSERT_FALSE(sim_nor_init(&t, NULL, 65536u, true));
    memset(m, 0x12, sizeof m);
    TEST_ASSERT_TRUE(sim_nor_init(&t, m, 65536u, false));
    TEST_ASSERT_EQUAL_HEX8(0x12u, m[100]);
    TEST_ASSERT_TRUE(sim_nor_init(&t, m, 65536u, true));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, m[100]);
    ru_nor_t *n = sim_nor_port(&t);
    TEST_ASSERT_EQUAL_UINT32(65536u, n->size);
    TEST_ASSERT_TRUE(sim_nor_powered(&t));
}

static void test_program_ands_and_stays_in_page(void)
{
    up();
    ru_nor_t *n = sim_nor_port(&s);
    uint8_t w[256], r[256];
    for (unsigned i = 0; i < 256u; i++)
        w[i] = (uint8_t)(i ^ 0x5Au);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_prog(n, 0x1000u, w, 256u));
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_read(n, 0x1000u, r, 256u));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(w, r, 256u);
    TEST_ASSERT_EQUAL_UINT32(0u, s.stats.dirty_progs);
    /* program again: AND, and the 0 -> 1 wish is counted */
    uint8_t v = 0xF0u;
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_prog(n, 0x1000u, &v, 1u));   /* 5A & F0 = 50 */
    TEST_ASSERT_EQUAL_HEX8(0x50u, mem[0x1000u]);
    TEST_ASSERT_EQUAL_UINT32(1u, s.stats.dirty_progs);                    /* F0 has bit 7 set, cell bit 7 was 0 */
    v = 0x00u;
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_prog(n, 0x1001u, &v, 1u));   /* a "done" byte: 1 -> 0 only */
    TEST_ASSERT_EQUAL_HEX8(0x00u, mem[0x1001u]);
    TEST_ASSERT_EQUAL_UINT32(1u, s.stats.dirty_progs);
    /* across a page end: refused, counted, nothing changed */
    TEST_ASSERT_EQUAL_INT(RU_NOR_EINVAL, ru_nor_prog(n, 0x10F0u, w, 32u));
    TEST_ASSERT_EQUAL_UINT32(1u, s.stats.violations);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, mem[0x1100u]);
    TEST_ASSERT_EQUAL_INT(RU_NOR_EINVAL, ru_nor_read(n, SZ - 1u, r, 2u));
    TEST_ASSERT_EQUAL_INT(RU_NOR_EINVAL, ru_nor_prog(n, SZ, w, 1u));
    TEST_ASSERT_EQUAL_UINT32(5u, s.stats.progs);                         /* the refused calls included */
    TEST_ASSERT_EQUAL_UINT32(3u, s.stats.ops);                            /* refused calls are no operation */
}

static void test_erase_and_async_erase(void)
{
    up();
    ru_nor_t *n = sim_nor_port(&s);
    memset(mem, 0x00, SZ);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_erase(n, 0x2000u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, mem[0x1FFFu]);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, mem[0x2000u]);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, mem[0x2FFFu]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, mem[0x3000u]);
    TEST_ASSERT_EQUAL_INT(0, ru_nor_busy(n));
    TEST_ASSERT_EQUAL_INT(RU_NOR_EINVAL, ru_nor_erase(n, 0x2100u));
    /* asynchronous 4 KB: busy for erase_polls polls */
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_erase_start(n, 0x4000u, RU_NOR_BLOCK));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, mem[0x4FFFu]);
    for (unsigned i = 0; i < SIM_NOR_ERASE_POLLS; i++)
        TEST_ASSERT_EQUAL_INT(1, ru_nor_busy(n));
    TEST_ASSERT_EQUAL_INT(0, ru_nor_busy(n));
    TEST_ASSERT_EQUAL_UINT32(0u, s.stats.busy_violations);
    /* 64 KB: four times as long, aligned only */
    TEST_ASSERT_EQUAL_INT(RU_NOR_EINVAL, ru_nor_erase_start(n, 0x1000u, RU_NOR_BLOCK64));
    TEST_ASSERT_EQUAL_INT(RU_NOR_EINVAL, ru_nor_erase_start(n, 0x1000u, 8192u));
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_erase_start(n, 0x10000u, RU_NOR_BLOCK64));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, mem[0x1FFFFu]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, mem[0x20000u]);
    unsigned polls = 0;
    while (ru_nor_busy(n) == 1)
        polls++;
    TEST_ASSERT_EQUAL_UINT(4u * SIM_NOR_ERASE_POLLS, polls);
    /* an access while busy: a violation, the access proceeds */
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_erase_start(n, 0x5000u, RU_NOR_BLOCK));
    uint8_t r[4];
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_read(n, 0x5000u, r, 4u));
    TEST_ASSERT_EQUAL_UINT32(1u, s.stats.busy_violations);
    TEST_ASSERT_EQUAL_INT(0, ru_nor_busy(n));
    TEST_ASSERT_EQUAL_UINT32(4u, s.stats.ops);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_sync(n));
}

/* a cut program: a prefix programmed, one byte partially, the rest unchanged; everything fails until power on */
static void test_power_cut_program(void)
{
    unsigned partial_seen = 0, none = 0, full = 0;
    for (uint32_t seed = 1; seed <= 200u; seed++) {
        up();
        ru_nor_t *n = sim_nor_port(&s);
        sim_nor_seed(&s, seed);
        uint8_t w[256];
        memset(w, 0x00, sizeof w);
        uint8_t ok = 0x11u;
        TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_prog(n, 0x300u, &ok, 1u));
        sim_nor_set_power_cut(&s, 2u);                                   /* the second operation from here */
        TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_prog(n, 0x301u, &ok, 1u));
        TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_prog(n, 0x100u, w, 256u));
        TEST_ASSERT_FALSE(sim_nor_powered(&s));
        TEST_ASSERT_EQUAL_UINT32(1u, s.stats.power_cuts);
        uint32_t l = 0;
        while (l < 256u && mem[0x100u + l] == 0x00u)
            l++;
        for (uint32_t i = l + 1u; i < 256u; i++)
            TEST_ASSERT_EQUAL_HEX8(0xFFu, mem[0x100u + i]);
        if (l == 256u)
            full++;
        else if (l == 0u && mem[0x100u] == 0xFFu)
            none++;
        else
            partial_seen++;
        uint8_t r[1];
        TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_read(n, 0u, r, 1u));
        TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_prog(n, 0u, r, 1u));
        TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_erase(n, 0u));
        TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_erase_start(n, 0u, RU_NOR_BLOCK));
        TEST_ASSERT_TRUE(ru_nor_busy(n) < 0);
        sim_nor_power_on(&s);
        TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_read(n, 0x300u, r, 1u));
        TEST_ASSERT_EQUAL_HEX8(0x11u, r[0]);
        TEST_ASSERT_EQUAL_HEX8(0x11u, mem[0x301u]);
    }
    TEST_ASSERT_TRUE(partial_seen > 100u);
    TEST_ASSERT_TRUE(none + full < 100u);
}

/* a cut erase: every page erased, unchanged or with bits set - all three seen; the busy period ends at power on */
static void test_power_cut_erase(void)
{
    unsigned erased = 0, same = 0, mixed = 0;
    for (uint32_t seed = 1; seed <= 20u; seed++) {
        up();
        ru_nor_t *n = sim_nor_port(&s);
        sim_nor_seed(&s, seed * 77u);
        memset(mem + 0x10000u, 0x00, 0x10000u);
        sim_nor_set_power_cut(&s, 1u);
        TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_erase_start(n, 0x10000u, RU_NOR_BLOCK64));
        for (uint32_t p = 0; p < 256u; p++) {
            const uint8_t *d = mem + 0x10000u + p * 256u;
            unsigned ff = 0, zero = 0;
            for (unsigned i = 0; i < 256u; i++) {
                ff += d[i] == 0xFFu;
                zero += d[i] == 0x00u;
            }
            if (ff == 256u)
                erased++;
            else if (zero == 256u)
                same++;
            else
                mixed++;
        }
        sim_nor_power_on(&s);
        TEST_ASSERT_EQUAL_INT(0, ru_nor_busy(n));
        TEST_ASSERT_EQUAL_HEX8(0xFFu, mem[0x20000u]);   /* outside the block untouched */
    }
    TEST_ASSERT_TRUE(erased > 100u);
    TEST_ASSERT_TRUE(same > 100u);
    TEST_ASSERT_TRUE(mixed > 100u);
}

static void test_cut_counts_erase_and_program_only(void)
{
    up();
    ru_nor_t *n = sim_nor_port(&s);
    uint8_t b[4] = {0, 0, 0, 0};
    sim_nor_set_power_cut(&s, 3u);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_read(n, 0u, b, 4u));
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_erase_start(n, 0u, RU_NOR_BLOCK));
    while (ru_nor_busy(n) == 1) {
    }
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_prog(n, 0u, b, 4u));
    TEST_ASSERT_TRUE(sim_nor_powered(&s));
    TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_erase(n, 0x1000u));
    TEST_ASSERT_FALSE(sim_nor_powered(&s));
    sim_nor_power_on(&s);
    TEST_ASSERT_TRUE(sim_nor_powered(&s));
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_erase(n, 0x1000u));      /* disarmed */
}

static void test_save_load(void)
{
    up();
    for (uint32_t i = 0; i < SZ; i++)
        mem[i] = (uint8_t)(i * 31u + (i >> 8));
    const char *path = "test_sim_nor.img";
    TEST_ASSERT_EQUAL_INT(0, sim_nor_save(&s, path));
    static uint8_t m2[SZ];
    sim_nor_t t;
    TEST_ASSERT_TRUE(sim_nor_init(&t, m2, SZ, true));
    TEST_ASSERT_EQUAL_INT(0, sim_nor_load(&t, path));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(mem, m2, SZ);
    sim_nor_t small;
    static uint8_t m3[65536];
    TEST_ASSERT_TRUE(sim_nor_init(&small, m3, sizeof m3, true));
    TEST_ASSERT_EQUAL_INT(-1, sim_nor_load(&small, path));           /* size mismatch */
    remove(path);
    TEST_ASSERT_EQUAL_INT(-1, sim_nor_load(&t, path));
}

/* a cut erase leaves weak pages that read FFh; programming them without an erase is counted and
 * corrupts the data; a complete erase heals them */
static void test_weak_erase_model(void)
{
    up();
    ru_nor_t *n = sim_nor_port(&s);
    static uint8_t map[SIM_NOR_WEAK_MAP_BYTES(SZ)];
    sim_nor_set_weak_map(&s, map);
    unsigned weak_pages = 0;
    for (uint32_t seed = 1; seed < 10u && weak_pages == 0u; seed++) {
        memset(mem + 0x8000u, 0x00, 0x1000u);
        sim_nor_seed(&s, seed);
        sim_nor_set_power_cut(&s, 1u);
        TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_erase_start(n, 0x8000u, RU_NOR_BLOCK));
        sim_nor_power_on(&s);
        for (uint32_t p = 0; p < 16u; p++)
            weak_pages += sim_nor_page_weak(&s, 0x8000u + p * 256u);
    }
    TEST_ASSERT_TRUE(weak_pages > 0u);
    uint32_t a = 0x8000u;
    while (!sim_nor_page_weak(&s, a))
        a += 256u;
    for (unsigned i = 0; i < 256u; i++)
        TEST_ASSERT_EQUAL_HEX8(0xFFu, mem[a + i]);   /* reads like an erased page */
    uint8_t w[256], r[256];
    memset(w, 0x5Au, sizeof w);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_prog(n, a, w, 256u));
    TEST_ASSERT_EQUAL_UINT32(1u, s.stats.weak_progs);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_read(n, a, r, 256u));
    unsigned diff = 0;
    for (unsigned i = 0; i < 256u; i++)
        diff += r[i] != w[i];
    TEST_ASSERT_TRUE(diff <= 1u);                     /* corrupt unless the lost bit was already 0 */
    /* a complete erase heals the sector */
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_erase(n, 0x8000u));
    TEST_ASSERT_FALSE(sim_nor_page_weak(&s, a));
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_prog(n, a, w, 256u));
    TEST_ASSERT_EQUAL_UINT32(1u, s.stats.weak_progs);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_read(n, a, r, 256u));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(w, r, 256u);
    sim_nor_set_weak_map(&s, NULL);
}

/* injected errors without a power cut */
static void test_injected_errors(void)
{
    up();
    ru_nor_t *n = sim_nor_port(&s);
    uint8_t w[4] = {0, 0, 0, 0}, r[4];
    sim_nor_set_fail(&s, 2u);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_prog(n, 0x100u, w, 4u));
    TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_erase_start(n, 0x1000u, RU_NOR_BLOCK));
    TEST_ASSERT_TRUE(sim_nor_powered(&s));
    TEST_ASSERT_EQUAL_INT(0, ru_nor_busy(n));        /* a failed start leaves the chip idle */
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_erase_start(n, 0x1000u, RU_NOR_BLOCK)); /* fires once */
    while (ru_nor_busy(n) == 1) {
    }
    sim_nor_set_fail_busy(&s, 1u);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_erase_start(n, 0x2000u, RU_NOR_BLOCK));
    TEST_ASSERT_TRUE(ru_nor_busy(n) < 0);
    TEST_ASSERT_EQUAL_INT(1, ru_nor_busy(n));
    while (ru_nor_busy(n) == 1) {
    }
    sim_nor_set_fail_read(&s, 2u);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_read(n, 0u, r, 4u));
    TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_read(n, 0u, r, 4u));
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_read(n, 0u, r, 4u));
    TEST_ASSERT_EQUAL_UINT32(3u, s.stats.injected);
    TEST_ASSERT_EQUAL_UINT32(0u, s.stats.power_cuts);
    /* an injected error and an armed cut share the operation counter */
    sim_nor_set_power_cut(&s, 3u);
    sim_nor_set_fail(&s, 1u);
    TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_prog(n, 0x200u, w, 4u));
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_prog(n, 0x300u, w, 4u));
    TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_prog(n, 0x400u, w, 4u));
    TEST_ASSERT_FALSE(sim_nor_powered(&s));
}

/* U5 Task 2: the B: region size (768 KB) and the synchronous erase of the program flash adapter: erase_start erases
 * at once and leaves the chip idle (busy() 0), a power cut still leaves the partial result */
static void test_sync_erase_768k(void)
{
    uint8_t *m = malloc(768u * 1024u);
    TEST_ASSERT_NOT_NULL(m);
    sim_nor_t t;
    TEST_ASSERT_TRUE(sim_nor_init(&t, m, 768u * 1024u, true));
    ru_nor_t *n = sim_nor_port(&t);
    TEST_ASSERT_EQUAL_UINT32(768u * 1024u, n->size);
    TEST_ASSERT_FALSE(t.sync_erase);
    sim_nor_set_sync_erase(&t, true);
    memset(m, 0x00, 768u * 1024u);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_erase_start(n, 0xBF000u, RU_NOR_BLOCK));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, m[0xBF000u]);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, m[0xBFFFFu]);
    TEST_ASSERT_EQUAL_INT(0, ru_nor_busy(n));
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_read(n, 0x0u, m, 1u)); /* no busy violation */
    TEST_ASSERT_EQUAL_UINT32(0u, t.stats.busy_violations);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_erase_start(n, 0xB0000u, RU_NOR_BLOCK64));
    TEST_ASSERT_EQUAL_INT(0, ru_nor_busy(n));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, m[0xB0000u]);
    sim_nor_set_power_cut(&t, 1u);
    TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_erase_start(n, 0x1000u, RU_NOR_BLOCK));
    TEST_ASSERT_FALSE(sim_nor_powered(&t));
    sim_nor_set_sync_erase(&t, false);
    sim_nor_power_on(&t);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_erase_start(n, 0x2000u, RU_NOR_BLOCK));
    TEST_ASSERT_EQUAL_INT(1, ru_nor_busy(n));
    free(m);
}

void run_sim_nor_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_init_rules);
    RUN_TEST(test_program_ands_and_stays_in_page);
    RUN_TEST(test_erase_and_async_erase);
    RUN_TEST(test_power_cut_program);
    RUN_TEST(test_power_cut_erase);
    RUN_TEST(test_cut_counts_erase_and_program_only);
    RUN_TEST(test_save_load);
    RUN_TEST(test_weak_erase_model);
    RUN_TEST(test_injected_errors);
    RUN_TEST(test_sync_erase_768k);
}
