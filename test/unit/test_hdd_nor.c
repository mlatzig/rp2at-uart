/* U3 Task 3a: the C: store in the NOR (rp2atu/hdd_nor.h) on the simulated NOR (sim_nor.h): geometry, formatting at the first write wish,
 * DIRECT/COPY/unchanged, record sector switch, recovery at every cut point (and cuts during the recovery), slots not
 * reused before "done", upload records, one NOR operation per step.
 * U5 Task 2: layouts - the C: layouts unchanged (U3 vectors: same chip byte for byte, U3 chips open), the layout
 * "Floppy 720K" of B: (768 KB, synchronous erase as the program flash adapter): table, headers of the other layout
 * rejected, erase-all and format over the region, journal with 9 slots, recovery at every cut point. */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "rp2atu/crc32.h"
#include "rp2atu/flash_layout.h"
#include "rp2atu/hdd_nor.h"
#include "rp2atu/sim_nor.h"
#include "hdd_nor_u3_script.h"
#include "hdd_nor_u3_vector.h"
#include "test_suites.h"
#include "unity.h"

#define CHIP (4u << 20)
#define CODE 0x16u
#define SNAP_LEN (HDD_NOR_DATA_BASE + 64u * HDD_NOR_SECTOR) /* the cut tests touch homes < 64 only */

#define FD HDD_NOR_FD720_SIZE /* the B: region */

static uint8_t *mem, *snap;
static sim_nor_t s;
static hdd_nor_t hn;
static hdd_nor_layout_t cur_lay; /* the layout of the chip set up by chip_up / fd_up */
static uint32_t chk_slots = HDD_NOR_SLOTS;

/* ---- a NOR wrapper that checks the slot rule: a slot is never erased while a valid COMMIT for it is open ---- */
typedef struct {
    ru_nor_t nor;
    ru_nor_t *in;
    unsigned bad_slot_erases;
    unsigned slot_erases;
    unsigned hdr_flip;   /* the n-th read of the header address (0) returns a flipped byte */
    unsigned big_erases; /* U5 Task 2: 64 KB erase starts */
} wrap_t;
static wrap_t wr;

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool rec_valid(const uint8_t *r)
{
    return rd32(r) == HDD_NOR_REC_MAGIC && rd32(r + 24) == crc32_update(0, r, 24);
}

static bool slot_open_in_journal(uint32_t k)
{
    for (uint32_t i = 0; i < HDD_NOR_REC_SECTORS * HDD_NOR_RECS_PER_SECTOR; i++) {
        const uint8_t *r = mem + HDD_NOR_REC_ADDR0 + i * HDD_NOR_REC_SIZE;
        if (rec_valid(r) && r[4] == HDD_NOR_REC_COMMIT && r[5] == k && r[28] != 0x00u)
            return true;
    }
    return false;
}

static void check_erase(uint32_t addr)
{
    if (addr >= HDD_NOR_SLOT_ADDR0 && addr < HDD_NOR_SLOT_ADDR0 + chk_slots * HDD_NOR_SECTOR) {
        wr.slot_erases++;
        if (slot_open_in_journal((addr - HDD_NOR_SLOT_ADDR0) / HDD_NOR_SECTOR))
            wr.bad_slot_erases++;
    }
}
static ru_nor_t *inner(ru_nor_t *n)
{
    return ((wrap_t *)(void *)n)->in;
}
static int w_read(ru_nor_t *n, uint32_t a, void *b, uint32_t l)
{
    int rc = ru_nor_read(inner(n), a, b, l);
    if (a == 0u && l > 8u && wr.hdr_flip && --wr.hdr_flip == 0u)
        ((uint8_t *)b)[8] ^= 1u; /* an intermittent misread */
    return rc;
}
static int w_prog(ru_nor_t *n, uint32_t a, const void *b, uint32_t l) { return ru_nor_prog(inner(n), a, b, l); }
static int w_erase(ru_nor_t *n, uint32_t a)
{
    check_erase(a);
    return ru_nor_erase(((wrap_t *)(void *)n)->in, a);
}
static int w_sync(ru_nor_t *n) { return ru_nor_sync(((wrap_t *)(void *)n)->in); }
static int w_erase_start(ru_nor_t *n, uint32_t a, uint32_t sz)
{
    check_erase(a);
    if (sz == RU_NOR_BLOCK64)
        wr.big_erases++;
    return ru_nor_erase_start(((wrap_t *)(void *)n)->in, a, sz);
}
static int w_busy(ru_nor_t *n) { return ru_nor_busy(((wrap_t *)(void *)n)->in); }

static ru_nor_t *chip_up_size(uint32_t size, bool blank)
{
    if (!mem) {
        mem = malloc(CHIP);
        snap = malloc(CHIP);
    }
    TEST_ASSERT_NOT_NULL(mem);
    TEST_ASSERT_NOT_NULL(snap);
    TEST_ASSERT_TRUE(sim_nor_init(&s, mem, size, blank));
    static uint8_t weak_map[SIM_NOR_WEAK_MAP_BYTES(CHIP)];
    sim_nor_set_weak_map(&s, weak_map); /* weak erases are modelled in every test */
    memset(&wr, 0, sizeof wr);
    wr.in = sim_nor_port(&s);
    wr.nor = (ru_nor_t){size, w_read, w_prog, w_erase, w_sync, w_erase_start, w_busy};
    return &wr.nor;
}

static ru_nor_t *chip_up(bool blank)
{
    ru_nor_t *n = chip_up_size(CHIP, blank);
    TEST_ASSERT_TRUE(hdd_nor_layout_nor(CODE, &cur_lay));
    chk_slots = HDD_NOR_SLOTS;
    return n;
}

/* U5 Task 2: the B: region (768 KB) with the layout "Floppy 720K"; sync_erase as the program flash adapter */
static ru_nor_t *fd_up(bool blank, bool sync_erase)
{
    ru_nor_t *n = chip_up_size(FD, blank);
    sim_nor_set_sync_erase(&s, sync_erase);
    hdd_nor_layout_floppy720(&cur_lay);
    chk_slots = HDD_NOR_FD720_SLOTS;
    return n;
}

/* opens the store with the layout of the current chip */
static int open_cur(ru_nor_t *n)
{
    return hdd_nor_open_layout(&hn, n, &cur_lay);
}

static void foreign_fill(uint32_t seed)
{
    uint32_t x = seed | 1u;
    for (uint32_t i = 0; i < s.size; i += 4) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        memcpy(mem + i, &x, 4);
    }
}

static void pattern(uint8_t *b, uint32_t h, uint32_t ver)
{
    uint32_t x = (h * 0x9E3779B1u) ^ (ver * 0x85EBCA77u) ^ 0x1234567u;
    for (uint32_t i = 0; i < HDD_NOR_SECTOR; i += 4) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        memcpy(b + i, &x, 4);
    }
}

static uint8_t *home_mem(uint32_t h)
{
    return mem + cur_lay.g.data_base + h * HDD_NOR_SECTOR;
}

static void read_home(uint32_t h, uint8_t *b)
{
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_read(&hn, h * 8u, 8u, b));
}

/* one step with the one-operation-per-tick check: at most one kind of NOR operation, <= 4 page programs, one 4 KB read, never a blocking
 * erase, never an access while busy */
static int step_checked(void)
{
    sim_nor_stats_t a = s.stats;
    int rc = hdd_nor_step(&hn);
    sim_nor_stats_t b = s.stats;
    unsigned kinds = (b.erase_starts - a.erase_starts) + (b.polls - a.polls) + (b.progs != a.progs) +
                     (b.reads != a.reads);
    TEST_ASSERT_TRUE_MESSAGE(kinds <= 1u, "more than one NOR operation in a step");
    TEST_ASSERT_TRUE(b.progs - a.progs <= HDD_NOR_STEP_PAGES);
    TEST_ASSERT_TRUE(b.reads - a.reads <= HDD_NOR_SECTOR / RU_NOR_PAGE);
    TEST_ASSERT_EQUAL_UINT32(a.erases, b.erases);
    TEST_ASSERT_EQUAL_UINT32(0u, b.busy_violations);
    return rc;
}

static void run_job(uint32_t h, const uint8_t *d)
{
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_begin(&hn, h, d));
    unsigned n = 0;
    while (hdd_nor_busy(&hn)) {
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked());
        TEST_ASSERT_TRUE(++n < 10000u);
    }
}

static void clean_checks(void)
{
    TEST_ASSERT_EQUAL_UINT32(0u, s.stats.dirty_progs);
    TEST_ASSERT_EQUAL_UINT32(0u, s.stats.violations);
    TEST_ASSERT_EQUAL_UINT32(0u, s.stats.busy_violations);
    TEST_ASSERT_EQUAL_UINT32(0u, s.stats.weak_progs);
    TEST_ASSERT_EQUAL_UINT32(0u, wr.bad_slot_erases);
}

/* ---- geometry ---- */
static void test_geometry_table(void)
{
    hdd_nor_geom_t g;
    const struct {
        uint8_t code;
        uint32_t chip;
        uint16_t cyl;
        uint8_t spt;
        uint32_t sectors, rest;
    } t[3] = {{0x18u, 16u << 20, 32u, 63u, 32256u, 188u * 1024u},
              {0x17u, 8u << 20, 16u, 63u, 16128u, 60u * 1024u},
              {0x16u, 4u << 20, 15u, 32u, 7680u, 188u * 1024u}};
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_TRUE(hdd_nor_geometry(t[i].code, &g));
        TEST_ASSERT_EQUAL_UINT32(t[i].chip, g.chip_size);
        TEST_ASSERT_EQUAL_UINT16(t[i].cyl, g.cyl);
        TEST_ASSERT_EQUAL_UINT8(16u, g.heads);
        TEST_ASSERT_EQUAL_UINT8(t[i].spt, g.spt);
        TEST_ASSERT_EQUAL_UINT32(t[i].sectors, g.sectors);
        TEST_ASSERT_EQUAL_UINT32((uint32_t)g.cyl * g.heads * g.spt, g.sectors);
        TEST_ASSERT_EQUAL_UINT32(0u, g.sectors % HDD_NOR_DOS_PER_HOME);
        TEST_ASSERT_EQUAL_UINT32(g.sectors / 8u, g.homes);
        TEST_ASSERT_EQUAL_HEX32(0x11000u, g.data_base);
        /* metadata (header + journal) + data <= chip, and the rest as in the plan's table */
        uint64_t used = (uint64_t)g.data_base + (uint64_t)g.sectors * 512u;
        TEST_ASSERT_TRUE(used <= g.chip_size);
        TEST_ASSERT_EQUAL_UINT32(t[i].rest, (uint32_t)(g.chip_size - used));
        TEST_ASSERT_EQUAL_UINT32(HDD_NOR_SLOT_ADDR0 + HDD_NOR_SLOTS * HDD_NOR_SECTOR, g.data_base);
    }
    TEST_ASSERT_FALSE(hdd_nor_geometry(0x15u, &g));
    TEST_ASSERT_FALSE(hdd_nor_geometry(0x19u, &g));
    TEST_ASSERT_EQUAL_UINT32(64u, sizeof(hdd_nor_hdr_t));
}

static void test_open_unsupported(void)
{
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, 0x18u)); /* 16 MB code on a 4 MB chip */
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_UNSUPPORTED, hn.state);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, 0x42u));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_UNSUPPORTED, hn.state);
    uint8_t b[512];
    TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_STATE, hdd_nor_read(&hn, 0u, 1u, b));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_STATE, hdd_nor_put_begin(&hn, 0u, b));
}

/* ---- blank / foreign chip: nothing written at open, reads 00h; the first job formats ---- */
static void test_blank_and_foreign_read_zero_without_writing(void)
{
    for (int foreign = 0; foreign < 2; foreign++) {
        ru_nor_t *n = chip_up(true);
        if (foreign)
            foreign_fill(99u);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
        TEST_ASSERT_EQUAL_UINT8(HDD_NOR_BLANK, hn.state);
        static uint8_t b[HDD_NOR_SECTOR], z[HDD_NOR_SECTOR];
        memset(b, 0x55, sizeof b);
        read_home(0u, b);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(z, b, sizeof b);
        read_home(hn.g.homes - 1u, b);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(z, b, sizeof b);
        for (int i = 0; i < 50; i++)
            TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked()); /* idle steps: no pre-erase on a blank chip */
        TEST_ASSERT_FALSE(hdd_nor_idle_work(&hn));
        TEST_ASSERT_EQUAL_UINT32(0u, s.stats.ops);
        TEST_ASSERT_EQUAL_UINT32(0u, s.stats.erase_starts + s.stats.erases);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_ARG, hdd_nor_read(&hn, hn.g.sectors - 1u, 2u, b));
    }
}

static void test_first_write_formats(void)
{
    ru_nor_t *n = chip_up(true);
    foreign_fill(7u);
    static uint8_t keep[HDD_NOR_SECTOR], d[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
    memcpy(keep, home_mem(40u), sizeof keep);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    pattern(d, 20u, 1u);
    run_job(20u, d);
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    TEST_ASSERT_EQUAL_UINT32(1u, hn.st.formats);
    TEST_ASSERT_EQUAL_UINT32(1u, hn.st.copy);   /* foreign content at home 20: COPY */
    read_home(20u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
    read_home(3u, b);                            /* the first 64 KB of the data area: erased */
    for (unsigned i = 0; i < sizeof b; i++)
        TEST_ASSERT_EQUAL_HEX8(0xFFu, b[i]);
    read_home(40u, b);                           /* beyond: the old chip content (documented) */
    TEST_ASSERT_EQUAL_UINT8_ARRAY(keep, b, sizeof b);
    /* the header */
    hdd_nor_hdr_t hd;
    memcpy(&hd, mem, sizeof hd);
    TEST_ASSERT_EQUAL_STRING("R2AUHDD", hd.magic);
    TEST_ASSERT_EQUAL_UINT32(HDD_NOR_VERSION, hd.version);
    TEST_ASSERT_EQUAL_UINT32(CHIP, hd.chip_size);
    TEST_ASSERT_EQUAL_UINT32(7680u, hd.sectors);
    TEST_ASSERT_EQUAL_HEX32(crc32_update(0, mem, sizeof hd - 4u), hd.crc);
    clean_checks();
    /* reopen: READY, contents kept, a DIRECT write into the erased area */
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    read_home(20u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
    pattern(d, 5u, 1u);
    run_job(5u, d);
    TEST_ASSERT_EQUAL_UINT32(1u, hn.st.direct);
    TEST_ASSERT_EQUAL_UINT32(0u, hn.st.formats);
    read_home(5u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
    clean_checks();
}

static void test_put_sync_formats_too(void)
{
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    static uint8_t d[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
    pattern(d, 100u, 3u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 100u, d));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    TEST_ASSERT_EQUAL_UINT32(1u, hn.st.direct); /* a blank chip: home 100 is erased */
    read_home(100u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
    TEST_ASSERT_FALSE(hdd_nor_busy(&hn));
    clean_checks();
}

static void test_incompatible_header(void)
{
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    static uint8_t d[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
    pattern(d, 1u, 1u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 1u, d));
    /* other version, CRC fixed up: a valid header that does not match */
    hdd_nor_hdr_t hd;
    memcpy(&hd, mem, sizeof hd);
    const uint32_t fields = 3u;
    for (uint32_t f = 0; f < fields; f++) {
        hdd_nor_hdr_t x = hd;
        if (f == 0u)
            x.version = 2u;
        else if (f == 1u)
            x.sectors = 7000u;
        else
            x.chip_size = 8u << 20;
        x.crc = crc32_update(0, (const uint8_t *)&x, sizeof x - 4u);
        memcpy(mem, &x, sizeof x);
        uint32_t ops = s.stats.ops;
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
        TEST_ASSERT_EQUAL_UINT8(HDD_NOR_INCOMPATIBLE, hn.state);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_STATE, hdd_nor_put_begin(&hn, 1u, d));
        TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_STATE, hdd_nor_read(&hn, 0u, 1u, b));
        for (int i = 0; i < 20; i++)
            TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_step(&hn));
        TEST_ASSERT_EQUAL_UINT32(ops, s.stats.ops);
    }
    /* a broken CRC = no header = BLANK */
    mem[8] ^= 1u;
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_BLANK, hn.state);
}

/* ---- DIRECT / COPY / unchanged ---- */
static void test_direct_copy_unchanged(void)
{
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    static uint8_t d[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
    pattern(d, 50u, 1u);
    run_job(50u, d);                            /* formats, then DIRECT (blank chip) */
    uint32_t er = s.stats.erase_starts, pr = s.stats.progs;
    pattern(d, 50u, 1u);
    run_job(50u, d);                            /* unchanged: skipped, nothing written */
    TEST_ASSERT_EQUAL_UINT32(1u, hn.st.skipped);
    TEST_ASSERT_EQUAL_UINT32(er, s.stats.erase_starts);
    TEST_ASSERT_EQUAL_UINT32(pr, s.stats.progs);
    pattern(d, 50u, 2u);
    run_job(50u, d);                            /* COPY */
    TEST_ASSERT_EQUAL_UINT32(1u, hn.st.direct);
    TEST_ASSERT_EQUAL_UINT32(1u, hn.st.copy);
    read_home(50u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
    /* DIRECT erases nothing; partial page content: FFh pages are not programmed */
    memset(d, 0xFF, sizeof d);
    d[300] = 0x12u;
    er = s.stats.erase_starts;
    pr = s.stats.progs;
    run_job(51u, d);
    TEST_ASSERT_EQUAL_UINT32(2u, hn.st.direct);
    TEST_ASSERT_EQUAL_UINT32(er, s.stats.erase_starts);
    TEST_ASSERT_EQUAL_UINT32(pr + 3u, s.stats.progs); /* the record, one page, the done byte */
    read_home(51u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
    /* all-FFh onto written content: COPY, home erased and nothing programmed, then DIRECT again */
    memset(d, 0xFF, sizeof d);
    run_job(51u, d);
    TEST_ASSERT_EQUAL_UINT32(2u, hn.st.copy);
    read_home(51u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
    pattern(d, 51u, 5u);
    run_job(51u, d);
    TEST_ASSERT_EQUAL_UINT32(3u, hn.st.direct);
    /* a DOS-sector read across homes */
    static uint8_t two[2 * HDD_NOR_SECTOR];
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_read(&hn, 50u * 8u + 4u, 8u, two));
    pattern(d, 50u, 2u);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d + 2048, two, 2048);
    pattern(d, 51u, 5u);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, two + 2048, 2048);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_ARG, hdd_nor_put_begin(&hn, hn.g.homes, d));
    clean_checks();
}

/* the home of a running job reads as its new content; a read during an erase waits (polls) without a violation */
static void test_read_during_job(void)
{
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    static uint8_t d[HDD_NOR_SECTOR], o[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
    pattern(o, 60u, 1u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 60u, o));
    pattern(o, 61u, 1u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 61u, o));
    pattern(d, 60u, 2u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_begin(&hn, 60u, d));
    unsigned waits = 0;
    while (hdd_nor_busy(&hn)) {
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked());
        uint32_t polls = hn.st.wait_polls;
        read_home(60u, b);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
        read_home(61u, b);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(o, b, sizeof b);
        waits += hn.st.wait_polls != polls;
    }
    TEST_ASSERT_TRUE(waits >= 1u);                /* at least the home erase was waited for */
    read_home(60u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
    clean_checks();
}

/* ---- record sector switch, slots ring, pre-erase ---- */
static void test_record_switch_and_slot_ring(void)
{
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    static uint8_t d[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
    const uint32_t jobs = 3u * HDD_NOR_RECS_PER_SECTOR + 10u;
    for (uint32_t j = 0; j < jobs; j++) {
        pattern(d, j % 7u, j + 1u);
        run_job(j % 7u, d);
        for (int i = 0; i < (int)(j % 3u) * 4; i++)  /* sometimes idle steps (pre-erase) between the jobs */
            TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked());
    }
    TEST_ASSERT_TRUE(hn.st.switches >= 3u);
    TEST_ASSERT_TRUE(hn.st.pre_erases > 0u);
    TEST_ASSERT_TRUE(wr.slot_erases > HDD_NOR_SLOTS);
    clean_checks();
    uint32_t seq = hn.seq_next;
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    TEST_ASSERT_EQUAL_UINT32(seq, hn.seq_next);
    TEST_ASSERT_EQUAL_UINT32(0u, hn.st.recovered);
    for (uint32_t h = 0; h < 7u; h++) {
        uint32_t last = jobs - 1u;
        while (last % 7u != h)
            last--;
        pattern(d, h, last + 1u);
        read_home(h, b);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
    }
    /* after open nothing is erased without a write wish */
    uint32_t e0 = s.stats.erase_starts + s.stats.erases;
    TEST_ASSERT_FALSE(hdd_nor_idle_work(&hn));
    for (int j = 0; j < 50; j++)
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked());
    TEST_ASSERT_EQUAL_UINT32(e0, s.stats.erase_starts + s.stats.erases);
    pattern(d, 3u, 5000u);
    run_job(3u, d);
    TEST_ASSERT_TRUE(hdd_nor_idle_work(&hn));
    /* idle work runs out */
    unsigned i = 0;
    while (hdd_nor_idle_work(&hn) && i < 1000u) {
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked());
        i++;
    }
    TEST_ASSERT_FALSE(hdd_nor_idle_work(&hn));
    TEST_ASSERT_EQUAL_UINT16((1u << HDD_NOR_SLOTS) - 1u, hn.slot_erased);
    TEST_ASSERT_TRUE(hn.rec_other_erased);
    clean_checks();
}

/* ---- recovery at every cut point ---- */

/* Runs a job (h, ver) on the snapshot with a cut at operation k; returns false if the job finished before. Then the
 * power comes back, optionally with cuts during the recovery (rk > 0: cut at the rk-th operation of the open), and the
 * store is opened; the home must hold old or new, every other checked home its content. */
typedef struct {
    unsigned cut, old_seen, new_seen, rec_cuts;
    unsigned phase_cut[32];
} cut_stats_t;

static bool cut_run(uint32_t h, const uint8_t *oldc, const uint8_t *newc, uint32_t other, const uint8_t *otherc,
                    uint32_t k, uint32_t rk, cut_stats_t *cs)
{
    memcpy(mem, snap, SNAP_LEN);
    sim_nor_clear_weak(&s);
    sim_nor_power_on(&s);
    sim_nor_seed(&s, k * 2654435761u + rk);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(&wr.nor));
    sim_nor_set_power_cut(&s, k);
    int rc = hdd_nor_put_begin(&hn, h, newc);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, rc);
    while (hdd_nor_busy(&hn) && sim_nor_powered(&s)) {
        uint8_t ph = hn.phase;
        rc = step_checked();
        if (!sim_nor_powered(&s)) {
            cs->phase_cut[ph < 32u ? ph : 31u]++;
            break;
        }
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, rc);
    }
    if (sim_nor_powered(&s)) {
        sim_nor_set_power_cut(&s, 0u);
        return false;
    }
    cs->cut++;
    sim_nor_power_on(&s);
    if (rk) {
        sim_nor_set_power_cut(&s, rk);
        (void)open_cur(&wr.nor);
        if (!sim_nor_powered(&s))
            cs->rec_cuts++;
        sim_nor_power_on(&s);
    }
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(&wr.nor));
    static uint8_t b[HDD_NOR_SECTOR];
    if (hn.state == HDD_NOR_BLANK) {
        /* cut while formatting: nothing was ever written, all reads 00h ("old" of an unformatted chip) */
        static uint8_t z[HDD_NOR_SECTOR];
        read_home(h, b);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(z, b, sizeof b);
        cs->old_seen++;
        return true;
    }
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    read_home(h, b);
    if (memcmp(b, oldc, sizeof b) == 0)
        cs->old_seen++;
    else if (memcmp(b, newc, sizeof b) == 0)
        cs->new_seen++;
    else
        TEST_FAIL_MESSAGE("home neither old nor new after a cut");
    read_home(other, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(otherc, b, sizeof b);
    /* the store goes on: the next job works and its slot rule holds */
    static uint8_t d2[HDD_NOR_SECTOR];
    pattern(d2, h, 999u);
    run_job(h, d2);
    read_home(h, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d2, b, sizeof b);
    clean_checks();
    return true;
}

static void cut_all(uint32_t h, const uint8_t *oldc, const uint8_t *newc, uint32_t other, const uint8_t *otherc,
                    bool with_rec_cuts, cut_stats_t *cs)
{
    memset(cs, 0, sizeof *cs);
    for (uint32_t k = 1;; k++) {
        if (!cut_run(h, oldc, newc, other, otherc, k, 0u, cs))
            break;
        if (with_rec_cuts)
            for (uint32_t rk = 1; rk <= 40u; rk++)
                cut_run(h, oldc, newc, other, otherc, k, rk, cs);
        TEST_ASSERT_TRUE(k < 500u);
    }
}

static void test_recovery_copy_every_cut_point(void)
{
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    static uint8_t o[HDD_NOR_SECTOR], d[HDD_NOR_SECTOR], x[HDD_NOR_SECTOR];
    pattern(o, 30u, 1u);
    pattern(x, 31u, 1u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 30u, o));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 31u, x));
    memcpy(snap, mem, SNAP_LEN);
    pattern(d, 30u, 2u);
    cut_stats_t cs;
    cut_all(30u, o, d, 31u, x, true, &cs);
    /* COPY: slot erase + program (4 steps), COMMIT, home erase, home program, done byte */
    TEST_ASSERT_TRUE(cs.cut >= 30u);
    TEST_ASSERT_TRUE(cs.old_seen > 0u);
    TEST_ASSERT_TRUE(cs.new_seen > 0u);
    TEST_ASSERT_TRUE(cs.rec_cuts > 0u);
    unsigned phases = 0;
    for (unsigned i = 0; i < 32u; i++)
        phases += cs.phase_cut[i] != 0u;
    TEST_ASSERT_TRUE(phases >= 5u);               /* slot erase, slot program, record, home erase/program, done */
}

static void test_recovery_direct_every_cut_point(void)
{
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    static uint8_t o[HDD_NOR_SECTOR], d[HDD_NOR_SECTOR], x[HDD_NOR_SECTOR];
    pattern(x, 31u, 1u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 31u, x));
    memset(o, 0xFF, sizeof o);                     /* home 30 erased: DIRECT */
    memcpy(snap, mem, SNAP_LEN);
    pattern(d, 30u, 2u);
    cut_stats_t cs;
    cut_all(30u, o, d, 31u, x, true, &cs);
    TEST_ASSERT_TRUE(cs.cut >= 6u);                /* INTENT, 4 page steps (16 programs), done */
    TEST_ASSERT_TRUE(cs.old_seen > 0u);
    TEST_ASSERT_TRUE(cs.new_seen > 0u);
    TEST_ASSERT_TRUE(cs.rec_cuts > 0u);
}

/* cuts during the formatting of a foreign chip (BLANK until the header is complete) */
static void test_recovery_format_every_cut_point(void)
{
    ru_nor_t *n = chip_up(true);
    foreign_fill(3u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    memcpy(snap, mem, SNAP_LEN);
    static uint8_t o[HDD_NOR_SECTOR], d[HDD_NOR_SECTOR], x[HDD_NOR_SECTOR];
    memcpy(o, home_mem(30u), sizeof o);            /* after formatting: old chip content beyond 64 KB */
    memcpy(x, home_mem(31u), sizeof x);
    pattern(d, 30u, 2u);
    cut_stats_t cs;
    cut_all(30u, o, d, 31u, x, false, &cs);
    TEST_ASSERT_TRUE(cs.cut >= 35u);               /* 34 erases + header, then the COPY */
    TEST_ASSERT_TRUE(cs.old_seen > 0u);
    TEST_ASSERT_TRUE(cs.new_seen > 0u);
}

/* cuts around a record sector switch (erase of the other sector, EPOCH) */
static void test_recovery_switch_every_cut_point(void)
{
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    static uint8_t o[HDD_NOR_SECTOR], d[HDD_NOR_SECTOR], x[HDD_NOR_SECTOR];
    pattern(x, 31u, 1u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 31u, x));
    uint32_t v = 1u;
    /* the second sector full: the first one holds old records (formatting erased both, so the first switch is free) */
    while (!(hn.st.switches >= 1u && hn.rec_pos == HDD_NOR_RECS_PER_SECTOR)) {
        pattern(o, 30u, ++v);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 30u, o));
    }
    TEST_ASSERT_FALSE(hn.rec_other_erased);         /* no idle steps: the switch must erase within the job */
    memcpy(snap, mem, SNAP_LEN);
    pattern(d, 30u, 1000u);
    cut_stats_t cs;
    cut_all(30u, o, d, 31u, x, true, &cs);
    TEST_ASSERT_TRUE(cs.cut >= 30u);
    TEST_ASSERT_TRUE(cs.old_seen > 0u);
    TEST_ASSERT_TRUE(cs.new_seen > 0u);
}

/* the done byte half programmed: not exactly 00h = open, recovered at open */
static void test_done_byte_half_is_open(void)
{
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    static uint8_t d[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
    pattern(d, 9u, 1u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 9u, d));
    pattern(d, 9u, 2u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 9u, d));
    uint32_t a = hn.rec_addr;                      /* the COMMIT of the last job */
    TEST_ASSERT_EQUAL_HEX8(0x00u, mem[a + 28u]);
    mem[a + 28u] = 0x40u;                          /* half programmed */
    memset(home_mem(9u) + 1000u, 0xFF, 100u);      /* and the home damaged as by a half erase */
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    TEST_ASSERT_EQUAL_UINT32(1u, hn.st.recovered);
    TEST_ASSERT_EQUAL_HEX8(0x00u, mem[a + 28u]);
    read_home(9u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
    /* an older record that looks open (not the highest seq) is ignored */
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 10u, d));
    mem[a + 28u] = 0xFFu;                          /* impossible on the chip, but must not matter */
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    TEST_ASSERT_EQUAL_UINT32(0u, hn.st.recovered);
}

/* ---- upload records ---- */
static void test_upload_states(void)
{
    ru_nor_t *n = chip_up(true);
    foreign_fill(11u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_BLANK, hn.state);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_upload_begin(&hn));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    TEST_ASSERT_TRUE(hn.upload_incomplete);
    /* a power cut now: incomplete after the restart, the guest may not write */
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    TEST_ASSERT_TRUE(hn.upload_incomplete);
    static uint8_t d[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
    TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_STATE, hdd_nor_put_begin(&hn, 0u, d));
    /* the 64 KB blocks: home h starts one when data_base + h * 4 KB is 64 KB aligned */
    TEST_ASSERT_FALSE(hdd_nor_block64_start(&hn, 0u));
    TEST_ASSERT_TRUE(hdd_nor_block64_start(&hn, 15u));
    TEST_ASSERT_TRUE(hdd_nor_block64_start(&hn, 31u));
    TEST_ASSERT_FALSE(hdd_nor_block64_start(&hn, hn.g.homes - 1u));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_ARG, hdd_nor_load_block64(&hn, 16u));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_upload_begin(&hn));
    for (uint32_t h = 0; h < 15u; h++) {
        pattern(d, h, 7u);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_load_sector(&hn, h, d));
    }
    uint32_t e = s.stats.erase_starts + s.stats.erases;
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_load_block64(&hn, 15u));
    for (uint32_t h = 15u; h < 31u; h++) {
        pattern(d, h, 7u);
        if (h == 20u)
            memset(d, 0xFF, sizeof d);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_load_sector(&hn, h, d));
    }
    TEST_ASSERT_EQUAL_UINT32(e + 1u, s.stats.erase_starts + s.stats.erases); /* one D8h for 16 homes */
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_upload_end(&hn));
    TEST_ASSERT_FALSE(hn.upload_incomplete);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    TEST_ASSERT_FALSE(hn.upload_incomplete);
    for (uint32_t h = 0; h < 31u; h++) {
        pattern(d, h, 7u);
        if (h == 20u)
            memset(d, 0xFF, sizeof d);
        read_home(h, b);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
    }
    /* the guest writes again; an incompatible store is reformatted by an upload only */
    pattern(d, 3u, 8u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 3u, d));
    hdd_nor_hdr_t hd;
    memcpy(&hd, mem, sizeof hd);
    hd.version = 9u;
    hd.crc = crc32_update(0, (const uint8_t *)&hd, sizeof hd - 4u);
    memcpy(mem, &hd, sizeof hd);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_INCOMPATIBLE, hn.state);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_upload_begin(&hn));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_upload_end(&hn));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    TEST_ASSERT_FALSE(hn.upload_incomplete);
    clean_checks();
}

/* the upload state survives a record sector switch (EPOCH carries it) */
static void test_upload_state_survives_switch(void)
{
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    static uint8_t d[HDD_NOR_SECTOR];
    uint32_t v = 0;
    while (hn.rec_pos < HDD_NOR_RECS_PER_SECTOR - 1u || hn.state != HDD_NOR_READY) {
        pattern(d, 2u, ++v);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 2u, d));
    }
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_upload_begin(&hn)); /* the last record of the sector */
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_upload_end(&hn));   /* switch, EPOCH{incomplete}, UPLOAD_END */
    TEST_ASSERT_EQUAL_UINT32(1u, hn.st.switches);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    TEST_ASSERT_FALSE(hn.upload_incomplete);
    /* and an incomplete state across a switch */
    while (hn.rec_pos < HDD_NOR_RECS_PER_SECTOR) {
        pattern(d, 2u, ++v);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 2u, d));
    }
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_upload_begin(&hn));   /* switch first, then UPLOAD_BEGIN */
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    TEST_ASSERT_TRUE(hn.upload_incomplete);
    clean_checks();
}

/* ---- weak erases, injected errors, time-outs ---- */

/* a COPY of all-FFh content cut during the home erase can leave the home reading FFh but weakly erased; the
 * recovery must re-erase it, so the following DIRECT write does not program into a weak sector (weak model on) */
static void test_recovery_copy_all_ff_every_cut_point(void)
{
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    static uint8_t o[HDD_NOR_SECTOR], d[HDD_NOR_SECTOR], x[HDD_NOR_SECTOR];
    pattern(o, 30u, 1u);
    pattern(x, 31u, 1u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 30u, o));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 31u, x));
    memcpy(snap, mem, SNAP_LEN);
    memset(d, 0xFF, sizeof d);
    cut_stats_t cs;
    cut_all(30u, o, d, 31u, x, true, &cs); /* cut_run's next job writes a pattern: DIRECT onto the FFh home */
    TEST_ASSERT_TRUE(cs.new_seen > 0u);
    TEST_ASSERT_TRUE(cs.phase_cut[HDD_NOR_PH_HOME_ERASE] > 0u);
}

/* runs a job with an injected error (kind 0: the k-th program/erase, 1: the k-th BUSY poll) and no power cut; the
 * session goes on: reads complete the recovery, the home is old or new, the next jobs work, a reopen agrees */
static bool err_run(uint32_t h, const uint8_t *oldc, const uint8_t *newc, uint32_t other, const uint8_t *otherc,
                    uint32_t k, int kind, unsigned *seen)
{
    memcpy(mem, snap, SNAP_LEN);
    sim_nor_clear_weak(&s);
    sim_nor_power_on(&s);
    sim_nor_seed(&s, k * 7919u + (uint32_t)kind);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, &wr.nor, CODE));
    uint32_t inj = s.stats.injected;
    if (kind == 0)
        sim_nor_set_fail(&s, k);
    else
        sim_nor_set_fail_busy(&s, k);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_begin(&hn, h, newc));
    int rc = HDD_NOR_OK;
    while (hdd_nor_busy(&hn) && rc == HDD_NOR_OK)
        rc = step_checked();
    sim_nor_set_fail(&s, 0u);
    sim_nor_set_fail_busy(&s, 0u);
    if (s.stats.injected == inj) {
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, rc);
        return false;
    }
    TEST_ASSERT_TRUE(sim_nor_powered(&s));
    TEST_ASSERT_TRUE_MESSAGE(rc != HDD_NOR_OK, "injected error not reported");
    TEST_ASSERT_FALSE(hdd_nor_busy(&hn));
    TEST_ASSERT_TRUE(hn.recover_pending);
    /* no pre-erase while the recovery is pending (a failed BUSY poll is only polled again) */
    for (int i = 0; i < 10; i++) {
        uint32_t e = s.stats.erase_starts;
        (void)step_checked();
        TEST_ASSERT_EQUAL_UINT32(e, s.stats.erase_starts);
    }
    static uint8_t b[HDD_NOR_SECTOR];
    read_home(h, b);
    TEST_ASSERT_FALSE(hn.recover_pending);
    if (memcmp(b, oldc, sizeof b) == 0)
        seen[0]++;
    else if (memcmp(b, newc, sizeof b) == 0)
        seen[1]++;
    else
        TEST_FAIL_MESSAGE("home neither old nor new after an error");
    read_home(other, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(otherc, b, sizeof b);
    static uint8_t d2[HDD_NOR_SECTOR];
    pattern(d2, h, 4242u);
    run_job(h, d2);
    for (int i = 0; i < 40; i++)
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked());
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, &wr.nor, CODE));
    read_home(h, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d2, b, sizeof b);
    read_home(other, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(otherc, b, sizeof b);
    clean_checks();
    return true;
}

/* an error without a power cut in every operation / every BUSY poll of a COPY and a DIRECT job */
static void test_errors_in_session(void)
{
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    static uint8_t o[HDD_NOR_SECTOR], d[HDD_NOR_SECTOR], x[HDD_NOR_SECTOR], ff[HDD_NOR_SECTOR];
    pattern(o, 30u, 1u);
    pattern(x, 31u, 1u);
    memset(ff, 0xFF, sizeof ff);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 30u, o));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 31u, x));
    memcpy(snap, mem, SNAP_LEN);
    pattern(d, 30u, 2u);
    unsigned seen[2] = {0, 0}, runs = 0;
    for (int kind = 0; kind < 2; kind++)
        for (uint32_t k = 1; err_run(30u, o, d, 31u, x, k, kind, seen); k++)
            runs++;
    TEST_ASSERT_TRUE(runs >= 40u);
    TEST_ASSERT_TRUE(seen[0] > 0u && seen[1] > 0u);
    /* DIRECT: home 32 erased */
    pattern(d, 32u, 2u);
    seen[0] = seen[1] = 0;
    for (int kind = 0; kind < 2; kind++)
        for (uint32_t k = 1; err_run(32u, ff, d, 31u, x, k, kind, seen); k++)
            runs++;
    TEST_ASSERT_TRUE(seen[0] > 0u && seen[1] > 0u);
}

/* the open fails during the recovery (read error or write error): the store keeps recover_pending, never
 * pre-erases, and the next read completes the recovery */
static void test_open_failure_keeps_recovery_pending(void)
{
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    static uint8_t o[HDD_NOR_SECTOR], d[HDD_NOR_SECTOR], x[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
    pattern(o, 30u, 1u);
    pattern(x, 31u, 1u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 30u, o));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 31u, x));
    /* an open COMMIT: cut right at the home erase */
    pattern(d, 30u, 2u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_begin(&hn, 30u, d));
    while (hn.phase != HDD_NOR_PH_HOME_ERASE)
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked());
    sim_nor_set_power_cut(&s, 1u);
    (void)step_checked();
    TEST_ASSERT_FALSE(sim_nor_powered(&s));
    sim_nor_power_on(&s);
    memcpy(snap, mem, SNAP_LEN);
    unsigned failed = 0;
    for (int kind = 0; kind < 2; kind++) {
        for (uint32_t k = 1; k <= 40u; k++) {
            memcpy(mem, snap, SNAP_LEN);
            sim_nor_clear_weak(&s);
            if (kind == 0)
                sim_nor_set_fail_read(&s, k);
            else
                sim_nor_set_fail(&s, k);
            int rc = hdd_nor_open(&hn, n, CODE);
            sim_nor_set_fail_read(&s, 0u);
            sim_nor_set_fail(&s, 0u);
            if (rc == HDD_NOR_OK) {
                TEST_ASSERT_FALSE(hn.recover_pending);
                continue;
            }
            if (hn.state != HDD_NOR_READY)
                continue; /* the header read failed: not opened at all */
            failed++;
            TEST_ASSERT_TRUE(hn.recover_pending);
            uint32_t e = s.stats.erase_starts + s.stats.erases;
            for (int i = 0; i < 30; i++)
                (void)step_checked();
            if (!hn.erasing)
                TEST_ASSERT_EQUAL_UINT32(e, s.stats.erase_starts + s.stats.erases);
            TEST_ASSERT_EQUAL_UINT32(0u, wr.bad_slot_erases);
            read_home(30u, b);
            TEST_ASSERT_FALSE(hn.recover_pending);
            TEST_ASSERT_TRUE(memcmp(b, o, sizeof b) == 0 || memcmp(b, d, sizeof b) == 0);
            read_home(31u, b);
            TEST_ASSERT_EQUAL_UINT8_ARRAY(x, b, sizeof b);
        }
    }
    TEST_ASSERT_TRUE(failed >= 10u);
    clean_checks();
}

/* a BUSY that never clears ends in HDD_NOR_ERR_TIMEOUT after HDD_NOR_WAIT_US of the clock; afterwards (BUSY
 * clear again) the store recovers */
static uint64_t fake_now;
static uint32_t fake_clock(void *ctx)
{
    (void)ctx;
    fake_now += 1000u; /* every look at the clock is 1 ms later */
    return (uint32_t)fake_now;
}

static void test_busy_timeout_by_clock(void)
{
    ru_nor_t *n = chip_up(true);
    hdd_nor_set_clock(&hn, fake_clock, NULL);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    static uint8_t o[HDD_NOR_SECTOR], d[HDD_NOR_SECTOR], x[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
    pattern(o, 30u, 1u);
    pattern(x, 31u, 1u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 30u, o));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 31u, x));
    s.erase_polls = 0xFFFFFFFFu;             /* BUSY stuck */
    pattern(d, 30u, 2u);
    uint64_t t0 = fake_now;
    TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_TIMEOUT, hdd_nor_put_sync(&hn, 30u, d));
    TEST_ASSERT_TRUE(fake_now - t0 >= HDD_NOR_WAIT_US);
    TEST_ASSERT_TRUE(fake_now - t0 < HDD_NOR_WAIT_US + 100000u);
    t0 = fake_now;
    TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_TIMEOUT, hdd_nor_read(&hn, 31u * 8u, 8u, b));
    TEST_ASSERT_TRUE(fake_now - t0 < 10000u); /* the same erase: no second 3 s wait */
    s.erase_polls = SIM_NOR_ERASE_POLLS;
    s.busy_left = 0u;                         /* BUSY clears */
    read_home(30u, b);
    TEST_ASSERT_TRUE(memcmp(b, o, sizeof b) == 0 || memcmp(b, d, sizeof b) == 0);
    read_home(31u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(x, b, sizeof b);
    hdd_nor_set_clock(&hn, NULL, NULL);
    clean_checks();
}

/* whole-chip erase in steps, progress, header flag */
static void test_erase_all(void)
{
    ru_nor_t *n = chip_up(true);
    foreign_fill(5u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    TEST_ASSERT_EQUAL_INT(-1, hdd_nor_erase_all_progress(&hn));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_erase_all_begin(&hn));
    static uint8_t d[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
    TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_STATE, hdd_nor_put_begin(&hn, 1u, d));
    int last = 0;
    unsigned steps = 0;
    while (hdd_nor_busy(&hn)) {
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked());
        int p = hdd_nor_erase_all_progress(&hn);
        TEST_ASSERT_TRUE(p >= last && p <= 100);
        last = p;
        steps++;
        if (steps % 50u == 0u) {
            memset(b, 0x55, sizeof b);
            read_home(100u, b);              /* BLANK while erasing: 00h, no NOR access */
            for (unsigned i = 0; i < sizeof b; i++)
                TEST_ASSERT_EQUAL_HEX8(0x00u, b[i]);
        }
    }
    TEST_ASSERT_EQUAL_INT(100, hdd_nor_erase_all_progress(&hn));
    /* sector 0, blocks 1..63, sectors 1..15 of block 0 */
    TEST_ASSERT_EQUAL_UINT32(CHIP / RU_NOR_BLOCK64 + 15u, s.stats.erase_starts);
    for (uint32_t i = 0; i < HDD_NOR_HDR_EA_DONE_LEN; i++)
        TEST_ASSERT_EQUAL_HEX8(0x00u, mem[HDD_NOR_HDR_EA_DONE_OFF + i]);
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    TEST_ASSERT_TRUE(hn.fully_erased);
    TEST_ASSERT_EQUAL_UINT32(1u, hn.st.erase_alls);
    for (uint32_t a = HDD_NOR_SECTOR; a < CHIP; a++)
        if (mem[a] != 0xFFu)
            TEST_FAIL_MESSAGE("chip not erased");
    for (uint32_t a = HDD_NOR_HDR_EA_DONE_OFF + HDD_NOR_HDR_EA_DONE_LEN; a < HDD_NOR_SECTOR; a++)
        if (mem[a] != 0xFFu)
            TEST_FAIL_MESSAGE("header sector not erased behind the header");
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    TEST_ASSERT_TRUE(hn.fully_erased);
    read_home(hn.g.homes - 1u, b);
    for (unsigned i = 0; i < sizeof b; i++)
        TEST_ASSERT_EQUAL_HEX8(0xFFu, b[i]);
    pattern(d, 500u, 1u);
    run_job(500u, d);
    TEST_ASSERT_EQUAL_UINT32(1u, hn.st.direct);
    /* a normal format has no flag */
    ru_nor_t *n2 = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n2, CODE));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 1u, d));
    TEST_ASSERT_FALSE(hn.fully_erased);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n2, CODE));
    TEST_ASSERT_FALSE(hn.fully_erased);
    clean_checks();
}

/* cuts at every operation of the whole-chip erase leave the old store (only a cut of the first operation) or
 * BLANK; repeating the erase completes it, and nothing is then programmed into a weak sector */
static void test_erase_all_every_cut_point(void)
{
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    static uint8_t o[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
    pattern(o, 300u, 1u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 300u, o));
    memcpy(snap, mem, CHIP);
    unsigned blank = 0, pending = 0, cuts = 0;
    for (uint32_t k = 1;; k++) {
        memcpy(mem, snap, CHIP);
        sim_nor_clear_weak(&s);
        sim_nor_power_on(&s);
        sim_nor_seed(&s, k * 31u + 7u);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
        sim_nor_set_power_cut(&s, k);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_erase_all_begin(&hn));
        while (hdd_nor_busy(&hn) && sim_nor_powered(&s))
            (void)step_checked();
        if (sim_nor_powered(&s)) {
            sim_nor_set_power_cut(&s, 0u);
            break;
        }
        cuts++;
        sim_nor_power_on(&s);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
        if (hn.state == HDD_NOR_READY && hn.fully_erased) {
            /* a cut done byte that came out as 00h anyway: complete (only the last operation) */
            TEST_ASSERT_EQUAL_UINT32(CHIP / RU_NOR_BLOCK64 + 17u, k);
        } else if (hn.state == HDD_NOR_READY) {
            /* only a cut of the first operation (sector 0) may leave the old store - intact */
            TEST_ASSERT_EQUAL_UINT32(1u, k);
            read_home(300u, b);
            TEST_ASSERT_EQUAL_UINT8_ARRAY(o, b, sizeof b);
        } else if (hn.state == HDD_NOR_BLANK) {
            TEST_ASSERT_TRUE(k <= 2u);           /* sector 0 or the marker header cut */
            blank++;
        } else {
            TEST_ASSERT_EQUAL_UINT8(HDD_NOR_EA_PENDING, hn.state);
            TEST_ASSERT_TRUE(k >= 2u);
            pending++;
            for (unsigned i = 0; i < 8u; i++) {
                memset(b, 0x55, sizeof b);
                read_home(i * 100u, b);          /* reads 00h like BLANK */
                TEST_ASSERT_EQUAL_HEX8(0x00u, b[0]);
            }
            TEST_ASSERT_FALSE(hdd_nor_idle_work(&hn));
            TEST_ASSERT_TRUE(hdd_nor_erase_pending(&hn));
            uint32_t ops = s.stats.ops;
            TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_WPROT, hdd_nor_put_begin(&hn, 7u, b));   /* write protect */
            TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_WPROT, hdd_nor_upload_begin(&hn));
            TEST_ASSERT_EQUAL_UINT32(ops, s.stats.ops);
        }
        /* repeat the erase (the user starts it again) */
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_erase_all_begin(&hn));
        while (hdd_nor_busy(&hn))
            TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked());
        TEST_ASSERT_TRUE(hn.fully_erased);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
        TEST_ASSERT_TRUE(hn.fully_erased);
        read_home(300u, b);
        for (unsigned i = 0; i < sizeof b; i++)
            TEST_ASSERT_EQUAL_HEX8(0xFFu, b[i]);
        pattern(b, 300u, 2u);
        run_job(300u, b);                      /* DIRECT: no weak program after a cut erase-all */
        clean_checks();
        TEST_ASSERT_TRUE(k < 200u);
    }
    /* sector 0, marker header, blocks 1..63, sectors 1..15, done byte */
    TEST_ASSERT_EQUAL_UINT32(CHIP / RU_NOR_BLOCK64 + 17u, cuts);
    TEST_ASSERT_TRUE(blank > 0u);
    TEST_ASSERT_TRUE(pending > 60u);
}

/* a cut erase-all followed by the guest's writes: an EA_PENDING store refuses them (write protect, NOR
 * untouched) until the setup resumes the erase-all; a BLANK one (only sector 0 touched) is formatted normally; either
 * way no write lands in a half-erased block (weak programs 0) */
static void test_erase_all_cut_then_normal_writes(void)
{
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    static uint8_t o[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR], d[HDD_NOR_SECTOR];
    pattern(o, 300u, 1u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 300u, o));
    memcpy(snap, mem, CHIP);
    unsigned resumed = 0, late_cuts = 0;
    for (uint32_t k = 1;; k++) {
        memcpy(mem, snap, CHIP);
        sim_nor_clear_weak(&s);
        sim_nor_power_on(&s);
        sim_nor_seed(&s, k * 131u + 3u);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
        sim_nor_set_power_cut(&s, k);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_erase_all_begin(&hn));
        while (hdd_nor_busy(&hn) && sim_nor_powered(&s))
            (void)step_checked();
        if (sim_nor_powered(&s)) {
            sim_nor_set_power_cut(&s, 0u);
            break;
        }
        uint32_t weak_before = 0;
        for (uint32_t a = 0; a < CHIP; a += RU_NOR_PAGE)
            weak_before += sim_nor_page_weak(&s, a);
        late_cuts += weak_before != 0u;
        sim_nor_power_on(&s);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
        bool was_pending = hn.state == HDD_NOR_EA_PENDING;
        if (was_pending) {
            /* the guest's writes and an upload are refused (write protect), the NOR stays untouched */
            uint32_t ops = s.stats.ops;
            pattern(d, 5u, k);
            TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_WPROT, hdd_nor_put_sync(&hn, 5u, d));
            TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_WPROT, hdd_nor_upload_begin(&hn));
            TEST_ASSERT_EQUAL_UINT32(ops, s.stats.ops);
            read_home(5u, b);
            TEST_ASSERT_EQUAL_HEX8(0x00u, b[0]);
            /* the user resumes it in the setup */
            TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_erase_all_begin(&hn));
            while (hdd_nor_busy(&hn))
                TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked());
            TEST_ASSERT_FALSE(hdd_nor_erase_pending(&hn));
        }
        /* the guest writes: one home in every 64 KB block (FDISK/FORMAT would) */
        for (uint32_t h = 5u; h < hn.g.homes; h += 16u) {
            pattern(d, h, k);
            TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, h, d));
        }
        TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
        if (was_pending) {
            resumed++;
            TEST_ASSERT_TRUE(hn.fully_erased);
            TEST_ASSERT_EQUAL_UINT32(1u, hn.st.erase_alls);
        }
        for (uint32_t h = 5u; h < hn.g.homes; h += 16u) {
            pattern(d, h, k);
            read_home(h, b);
            TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
        }
        clean_checks(); /* weak_progs 0 */
        TEST_ASSERT_TRUE(k < 200u);
    }
    TEST_ASSERT_TRUE(resumed > 60u);
    TEST_ASSERT_TRUE(late_cuts > 0u);
}

/* any 0 bit in the done field = complete; only all FFh = pending */
static void test_erase_all_done_field_rule(void)
{
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_erase_all_begin(&hn));
    while (hdd_nor_busy(&hn))
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked());
    static uint8_t d[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
    pattern(d, 40u, 1u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 40u, d));
    uint8_t *f = mem + HDD_NOR_HDR_EA_DONE_OFF;
    const uint8_t first[4] = {0x01u, 0x7Fu, 0xFEu, 0xFFu};
    for (unsigned v = 0; v < 5u; v++) {
        memset(f, 0xFF, HDD_NOR_HDR_EA_DONE_LEN);
        if (v < 3u)
            f[0] = first[v];                 /* one byte drifted, the rest erased-looking */
        else if (v == 3u)
            f[HDD_NOR_HDR_EA_DONE_LEN - 1u] = 0x00u;
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
        if (v < 4u) {
            TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
            TEST_ASSERT_TRUE(hn.fully_erased);
            TEST_ASSERT_FALSE(hdd_nor_erase_pending(&hn));
            read_home(40u, b);
            TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
        } else {
            TEST_ASSERT_EQUAL_UINT8(HDD_NOR_EA_PENDING, hn.state);
            TEST_ASSERT_TRUE(hdd_nor_erase_pending(&hn));
        }
    }
    clean_checks();
}

/* a header misread at open (store BLANK) must not let the first write format a valid store: the
 * first step of the formatting re-reads the header; valid now -> the job ends with HDD_NOR_ERR_STATE before any erase,
 * the state follows the header (READY: recovery before the next job; INCOMPATIBLE: no C:) */
static void test_format_rechecks_header(void)
{
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    static uint8_t d[HDD_NOR_SECTOR], d2[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
    pattern(d, 30u, 1u);
    pattern(d2, 31u, 1u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 30u, d));
    for (int variant = 0; variant < 2; variant++) {
        hdd_nor_hdr_t good;
        memcpy(&good, mem, sizeof good);
        mem[8] ^= 1u; /* the misread at open */
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
        TEST_ASSERT_EQUAL_UINT8(HDD_NOR_BLANK, hn.state);
        mem[8] ^= 1u;
        if (variant == 1) { /* the header read again is valid but of another geometry */
            hdd_nor_hdr_t x = good;
            x.sectors = 7000u;
            x.crc = crc32_update(0, (const uint8_t *)&x, sizeof x - 4u);
            memcpy(mem, &x, sizeof x);
        }
        uint32_t erases = s.stats.erase_starts + s.stats.erases, progs = s.stats.progs;
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_begin(&hn, 31u, d2));
        TEST_ASSERT_EQUAL_UINT8(HDD_NOR_PH_FMT_CHECK, hn.phase);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_STATE, step_checked());
        TEST_ASSERT_FALSE(hdd_nor_busy(&hn));
        TEST_ASSERT_EQUAL_UINT32(erases, s.stats.erase_starts + s.stats.erases);
        TEST_ASSERT_EQUAL_UINT32(progs, s.stats.progs);
        TEST_ASSERT_EQUAL_UINT32(1u, hn.st.hdr_rescued);
        if (variant == 1) {
            TEST_ASSERT_EQUAL_UINT8(HDD_NOR_INCOMPATIBLE, hn.state);
            TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_STATE, hdd_nor_put_begin(&hn, 31u, d2));
            memcpy(mem, &good, sizeof good);
            TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
            break;
        }
        TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
        read_home(30u, b); /* the store is intact */
        TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
        run_job(31u, d2);
        read_home(31u, b);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(d2, b, sizeof b);
        TEST_ASSERT_EQUAL_UINT32(0u, hn.st.formats);
    }
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    read_home(30u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
    /* one of the two re-reads misread (the first or the second): still rescued, nothing erased */
    for (unsigned which = 1; which <= 2u; which++) {
        mem[8] ^= 1u;
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
        TEST_ASSERT_EQUAL_UINT8(HDD_NOR_BLANK, hn.state);
        mem[8] ^= 1u;
        uint32_t erases = s.stats.erase_starts + s.stats.erases;
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_begin(&hn, 31u, d2));
        wr.hdr_flip = which;
        TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_STATE, step_checked());
        wr.hdr_flip = 0;
        TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
        TEST_ASSERT_EQUAL_UINT32(erases, s.stats.erase_starts + s.stats.erases);
        read_home(30u, b);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
    }
    /* a really blank chip: the check finds no header and the formatting goes on */
    n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_begin(&hn, 31u, d2));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked());
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_PH_FMT_ERASE, hn.phase);
    while (hdd_nor_busy(&hn))
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked());
    TEST_ASSERT_EQUAL_UINT32(1u, hn.st.formats);
    TEST_ASSERT_EQUAL_UINT32(0u, hn.st.hdr_rescued);
    clean_checks();
}

/* ==== U5 Task 2: layouts ==== */

/* the C: layouts are the U3 constants; the B: layout "Floppy 720K" fills the 768 KB region of flash_layout.h */
static void test_layout_table(void)
{
    static const uint8_t codes[3] = {0x16u, 0x17u, 0x18u};
    hdd_nor_layout_t l;
    hdd_nor_geom_t g;
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_TRUE(hdd_nor_layout_nor(codes[i], &l));
        TEST_ASSERT_TRUE(hdd_nor_geometry(codes[i], &g));
        TEST_ASSERT_EQUAL_HEX8(g.code, l.g.code); /* field by field: the struct has padding */
        TEST_ASSERT_EQUAL_UINT32(g.chip_size, l.g.chip_size);
        TEST_ASSERT_EQUAL_UINT16(g.cyl, l.g.cyl);
        TEST_ASSERT_EQUAL_UINT8(g.heads, l.g.heads);
        TEST_ASSERT_EQUAL_UINT8(g.spt, l.g.spt);
        TEST_ASSERT_EQUAL_UINT32(g.sectors, l.g.sectors);
        TEST_ASSERT_EQUAL_UINT32(g.homes, l.g.homes);
        TEST_ASSERT_EQUAL_HEX32(g.data_base, l.g.data_base);
        TEST_ASSERT_EQUAL_STRING("R2AUHDD", l.magic);
        TEST_ASSERT_EQUAL_HEX32(HDD_NOR_REC_ADDR0, l.rec_addr0);
        TEST_ASSERT_EQUAL_HEX32(HDD_NOR_SLOT_ADDR0, l.slot_addr0);
        TEST_ASSERT_EQUAL_UINT32(HDD_NOR_SLOTS, l.slots);
        TEST_ASSERT_EQUAL_UINT32(HDD_NOR_FORMAT_DATA_HOMES, l.fmt_data_homes);
        TEST_ASSERT_EQUAL_UINT32(RU_NOR_BLOCK64, l.ea_unit);
        TEST_ASSERT_EQUAL_HEX32(HDD_NOR_DATA_BASE, l.g.data_base);
    }
    TEST_ASSERT_FALSE(hdd_nor_layout_nor(0x15u, &l));
    TEST_ASSERT_FALSE(hdd_nor_layout_nor(0x19u, &l));

    hdd_nor_layout_floppy720(&l);
    TEST_ASSERT_EQUAL_STRING("R2AUFDB", l.magic);
    TEST_ASSERT_EQUAL_HEX8(HDD_NOR_FD720_TYPE, l.g.code);
    TEST_ASSERT_EQUAL_UINT32(768u * 1024u, l.g.chip_size);
    TEST_ASSERT_EQUAL_UINT32(RP2ATU_FLASH_B_SIZE, l.g.chip_size);
    TEST_ASSERT_EQUAL_UINT16(80u, l.g.cyl);
    TEST_ASSERT_EQUAL_UINT8(2u, l.g.heads);
    TEST_ASSERT_EQUAL_UINT8(9u, l.g.spt);
    TEST_ASSERT_EQUAL_UINT32(1440u, l.g.sectors);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)l.g.cyl * l.g.heads * l.g.spt, l.g.sectors);
    TEST_ASSERT_EQUAL_UINT32(180u, l.g.homes);
    TEST_ASSERT_EQUAL_HEX32(0x1000u, l.rec_addr0);   /* sectors 1-2 */
    TEST_ASSERT_EQUAL_HEX32(0x3000u, l.slot_addr0);  /* sectors 3-11 */
    TEST_ASSERT_EQUAL_UINT32(9u, l.slots);
    TEST_ASSERT_EQUAL_HEX32(0xC000u, l.g.data_base); /* sectors 12-191 */
    TEST_ASSERT_EQUAL_HEX32(RP2ATU_FLASH_B_SIZE, HDD_NOR_FD720_SIZE);
    TEST_ASSERT_EQUAL_UINT32(l.slot_addr0 + l.slots * HDD_NOR_SECTOR, l.g.data_base);
    /* header + journal + data = 192 sectors = the whole region, nothing left */
    TEST_ASSERT_EQUAL_UINT32(192u, 1u + HDD_NOR_REC_SECTORS + l.slots + l.g.homes);
    TEST_ASSERT_EQUAL_UINT32(l.g.chip_size, l.g.data_base + l.g.homes * HDD_NOR_SECTOR);
    TEST_ASSERT_EQUAL_UINT32(180u, l.fmt_data_homes);    /* a normal format erases the whole data area */
    TEST_ASSERT_EQUAL_UINT32(HDD_NOR_SECTOR, l.ea_unit); /* the program flash: 4 KB erases only */
    TEST_ASSERT_TRUE(l.slots <= HDD_NOR_SLOTS);

    /* the program flash map */
    TEST_ASSERT_EQUAL_HEX32(0x200000u, RP2ATU_FLASH_SIZE);
    TEST_ASSERT_EQUAL_HEX32(0x13F000u, RP2ATU_FLASH_B_BASE);
    TEST_ASSERT_EQUAL_HEX32(RP2ATU_FLASH_B_BASE, RP2ATU_FLASH_IMAGE_END);
    TEST_ASSERT_EQUAL_HEX32(0x1FF000u, RP2ATU_FLASH_SETTINGS_BASE);
    TEST_ASSERT_EQUAL_HEX32(RP2ATU_FLASH_SETTINGS_BASE, RP2ATU_FLASH_B_BASE + RP2ATU_FLASH_B_SIZE);
    TEST_ASSERT_EQUAL_HEX32(RP2ATU_FLASH_SIZE, RP2ATU_FLASH_SETTINGS_BASE + HDD_NOR_SECTOR);
    TEST_ASSERT_EQUAL_UINT32(0u, RP2ATU_FLASH_B_BASE % HDD_NOR_SECTOR);
}

static void load_runs(const uint32_t (*runs)[2], size_t nruns, const uint8_t *data)
{
    memset(mem, 0xFF, CHIP);
    for (size_t i = 0; i < nruns; i++) {
        memcpy(mem + runs[i][0], data, runs[i][1]);
        data += runs[i][1];
    }
    sim_nor_clear_weak(&s);
}

#define RUNS_OF(v) v##_RUNS, sizeof v##_RUNS / sizeof v##_RUNS[0], v##_DATA

/* compatibility gate: the U3 vectors. Running the U3 scripts with the current code gives the U3 chip byte for byte; the U3 chips
 * open with the current code (hdd_nor_open and hdd_nor_open_layout) and read the right content */
static void test_u3_vectors_compatible(void)
{
    static uint8_t b[HDD_NOR_SECTOR], e[HDD_NOR_SECTOR];
    static uint32_t last_gen[U3S_HOMES];
    /* script A: the same chip */
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_TRUE(u3s_script_a(&hn, n, last_gen));
    TEST_ASSERT_EQUAL_HEX32(U3S_A_CRC, crc32_update(0, mem, CHIP));
    memcpy(snap, mem, CHIP);
    load_runs(RUNS_OF(U3S_A));
    TEST_ASSERT_EQUAL_MEMORY(snap, mem, CHIP);
    for (int how = 0; how < 2; how++) {
        load_runs(RUNS_OF(U3S_A));
        if (how == 0)
            TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, U3S_CODE));
        else
            TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
        TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
        TEST_ASSERT_EQUAL_UINT32(1u, hn.st.recovered); /* the open COMMIT of home 5 */
        TEST_ASSERT_FALSE(hn.fully_erased);
        for (uint32_t h = 0; h < U3S_HOMES; h++) {
            read_home(h, b);
            u3s_content(e, h, last_gen[h] ? last_gen[h] : 0xFFu);
            TEST_ASSERT_EQUAL_UINT8_ARRAY(e, b, sizeof b);
        }
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, U3S_CODE));
        TEST_ASSERT_EQUAL_UINT32(0u, hn.st.recovered);
        /* the store goes on */
        pattern(e, 5u, 77u);
        run_job(5u, e);
        read_home(5u, b);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(e, b, sizeof b);
        clean_checks();
    }
    /* script B: completed erase-all + one write */
    n = chip_up(true);
    TEST_ASSERT_TRUE(u3s_script_b(&hn, n));
    TEST_ASSERT_EQUAL_HEX32(U3S_B_CRC, crc32_update(0, mem, CHIP));
    load_runs(RUNS_OF(U3S_B));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, U3S_CODE));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    TEST_ASSERT_TRUE(hn.fully_erased);
    read_home(3u, b);
    u3s_content(e, 3u, 9u);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(e, b, sizeof b);
    read_home(hn.g.homes - 1u, b);
    memset(e, 0xFF, sizeof e);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(e, b, sizeof b);
    clean_checks();
}

/* a header of the other layout is no header (BLANK, the first job formats / B: gets its erase-all); a valid header of
 * the own type with other values is INCOMPATIBLE; a layout on a chip of another size is UNSUPPORTED */
static void test_layout_headers_rejected(void)
{
    static uint8_t c_hdr[HDD_NOR_SECTOR], f_hdr[HDD_NOR_SECTOR], d[HDD_NOR_SECTOR];
    pattern(d, 1u, 1u);
    /* a C: header */
    ru_nor_t *n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 1u, d));
    memcpy(c_hdr, mem, sizeof c_hdr);
    /* a B: header */
    n = fd_up(true, true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_BLANK, hn.state);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 1u, d));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    memcpy(f_hdr, mem, sizeof f_hdr);
    TEST_ASSERT_EQUAL_MEMORY("R2AUFDB", f_hdr, 8u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    /* the C: header in the B: region: BLANK, and the first job's header check does not trust it either */
    memcpy(mem, c_hdr, sizeof c_hdr);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_BLANK, hn.state);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 2u, d));
    TEST_ASSERT_EQUAL_UINT32(1u, hn.st.formats);
    TEST_ASSERT_EQUAL_UINT32(0u, hn.st.hdr_rescued);
    TEST_ASSERT_EQUAL_MEMORY("R2AUFDB", mem, 8u);
    /* a B: header on the C: chip: BLANK */
    n = chip_up(true);
    memcpy(mem, f_hdr, sizeof f_hdr);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_BLANK, hn.state);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 2u, d));
    TEST_ASSERT_EQUAL_UINT32(0u, hn.st.hdr_rescued);
    TEST_ASSERT_EQUAL_MEMORY("R2AUHDD", mem, 8u);
    /* a valid B: header with other values: INCOMPATIBLE */
    n = fd_up(true, true);
    hdd_nor_hdr_t h;
    memcpy(&h, f_hdr, sizeof h);
    h.slots = 8u;
    h.crc = crc32_update(0, (const uint8_t *)&h, offsetof(hdd_nor_hdr_t, crc));
    memcpy(mem, &h, sizeof h);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_INCOMPATIBLE, hn.state);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_STATE, hdd_nor_put_begin(&hn, 0u, d));
    memcpy(&h, f_hdr, sizeof h);
    h.version = HDD_NOR_VERSION + 1u;
    h.crc = crc32_update(0, (const uint8_t *)&h, offsetof(hdd_nor_hdr_t, crc));
    memcpy(mem, &h, sizeof h);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_INCOMPATIBLE, hn.state);
    /* sizes: the B: layout on the 4 MB chip and a C: layout on the 768 KB region */
    n = chip_up(true);
    hdd_nor_layout_t l;
    hdd_nor_layout_floppy720(&l);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open_layout(&hn, n, &l));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_UNSUPPORTED, hn.state);
    n = fd_up(true, true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&hn, n, CODE));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_UNSUPPORTED, hn.state);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open_layout(&hn, n, NULL));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_UNSUPPORTED, hn.state);
    /* a broken layout (more slots than the store can track) */
    l.slots = HDD_NOR_SLOTS + 1u;
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open_layout(&hn, n, &l));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_UNSUPPORTED, hn.state);
}

/* B: erase-all over the 768 KB region in 4 KB erases (fully erased), then DIRECT; a normal format of a foreign
 * region erases all 192 sectors */
static void test_floppy_erase_all_and_format(void)
{
    static uint8_t d[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
    ru_nor_t *n = fd_up(true, true);
    foreign_fill(5u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_BLANK, hn.state);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_erase_all_begin(&hn));
    int last = -1;
    unsigned steps = 0;
    while (hdd_nor_busy(&hn)) {
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked());
        TEST_ASSERT_TRUE(hdd_nor_erase_all_progress(&hn) >= last);
        last = hdd_nor_erase_all_progress(&hn);
        TEST_ASSERT_TRUE(++steps < 2000u);
    }
    TEST_ASSERT_EQUAL_INT(100, hdd_nor_erase_all_progress(&hn));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    TEST_ASSERT_TRUE(hn.fully_erased);
    TEST_ASSERT_EQUAL_UINT32(192u, s.stats.erase_starts); /* sector 0 + 191 sectors, all 4 KB */
    TEST_ASSERT_EQUAL_UINT32(0u, wr.big_erases);
    for (uint32_t a = HDD_NOR_SECTOR; a < FD; a++)
        if (mem[a] != 0xFFu)
            TEST_FAIL_MESSAGE("erase-all left a byte");
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
    TEST_ASSERT_TRUE(hn.fully_erased);
    /* the last home is the last sector of the region */
    pattern(d, 179u, 1u);
    run_job(179u, d);
    TEST_ASSERT_EQUAL_UINT32(1u, hn.st.direct);
    TEST_ASSERT_EQUAL_MEMORY(d, mem + FD - HDD_NOR_SECTOR, HDD_NOR_SECTOR);
    read_home(179u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_ARG, hdd_nor_put_begin(&hn, 180u, d));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_ARG, hdd_nor_read(&hn, 1439u, 2u, b));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_read(&hn, 1439u, 1u, b));
    clean_checks();

    /* a normal format (first write on a foreign region): all 192 sectors erased, then the write */
    n = fd_up(true, true);
    foreign_fill(6u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
    pattern(d, 7u, 1u);
    run_job(7u, d);
    TEST_ASSERT_EQUAL_UINT32(1u, hn.st.formats);
    TEST_ASSERT_EQUAL_UINT32(192u, s.stats.erase_starts); /* 192 format erases; the job then goes DIRECT */
    TEST_ASSERT_EQUAL_UINT32(1u, hn.st.direct);
    TEST_ASSERT_EQUAL_UINT32(0u, wr.big_erases);
    for (uint32_t h = 0; h < 180u; h++) {
        read_home(h, b);
        if (h == 7u) {
            TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
        } else {
            for (unsigned i = 0; i < sizeof b; i++)
                TEST_ASSERT_EQUAL_HEX8(0xFFu, b[i]);
        }
    }
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    TEST_ASSERT_FALSE(hn.fully_erased);
    clean_checks();
}

/* the B: journal: 9 slots in a ring (sectors 3-11 only), record sector switches, pre-erases; reopen reads all */
static void test_floppy_journal_nine_slots(void)
{
    static uint8_t d[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
    static uint32_t ver[180];
    ru_nor_t *n = fd_up(true, true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_erase_all_begin(&hn));
    while (hdd_nor_busy(&hn))
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked());
    memset(ver, 0, sizeof ver);
    const uint32_t jobs = 3u * HDD_NOR_RECS_PER_SECTOR + 10u;
    for (uint32_t j = 0; j < jobs; j++) {
        uint32_t h = (j % 3u == 0u) ? 170u + j % 10u : j % 7u;
        pattern(d, h, j + 1u);
        run_job(h, d);
        ver[h] = j + 1u;
        TEST_ASSERT_TRUE(hn.slot_next < 9u);
        for (int i = 0; i < (int)(j % 3u) * 4; i++)
            TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked());
    }
    TEST_ASSERT_TRUE(hn.st.switches >= 3u);
    TEST_ASSERT_TRUE(hn.st.copy > 3u * 9u);
    TEST_ASSERT_TRUE(hn.st.pre_erases > 0u);
    TEST_ASSERT_TRUE(wr.slot_erases > 9u);
    TEST_ASSERT_EQUAL_UINT32(0u, wr.big_erases);
    unsigned i = 0;
    while (hdd_nor_idle_work(&hn) && i++ < 1000u)
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked());
    TEST_ASSERT_EQUAL_HEX16(0x01FFu, hn.slot_erased);
    clean_checks();
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    TEST_ASSERT_TRUE(hn.slot_next < 9u);
    for (uint32_t h = 0; h < 180u; h++) {
        read_home(h, b);
        if (ver[h]) {
            pattern(d, h, ver[h]);
            TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
        } else {
            TEST_ASSERT_EQUAL_HEX8(0xFFu, b[0]);
            TEST_ASSERT_EQUAL_HEX8(0xFFu, b[4095]);
        }
    }
}

/* B: recovery at every cut point (COPY, COPY to all FFh, DIRECT; cuts during the recovery), synchronous erase */
static void test_floppy_recovery_every_cut_point(void)
{
    ru_nor_t *n = fd_up(true, true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
    static uint8_t o[HDD_NOR_SECTOR], d[HDD_NOR_SECTOR], x[HDD_NOR_SECTOR], f[HDD_NOR_SECTOR];
    pattern(o, 30u, 1u);
    pattern(x, 31u, 1u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 30u, o));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 31u, x));
    memcpy(snap, mem, SNAP_LEN);
    pattern(d, 30u, 2u);
    cut_stats_t cs;
    cut_all(30u, o, d, 31u, x, true, &cs);
    TEST_ASSERT_TRUE(cs.cut >= 20u);
    TEST_ASSERT_TRUE(cs.old_seen > 0u);
    TEST_ASSERT_TRUE(cs.new_seen > 0u);
    TEST_ASSERT_TRUE(cs.rec_cuts > 0u);
    /* COPY to all FFh (the weak-erase class) */
    memset(f, 0xFF, sizeof f);
    cut_all(30u, o, f, 31u, x, true, &cs);
    TEST_ASSERT_TRUE(cs.old_seen > 0u && cs.new_seen > 0u);
    /* DIRECT into the erased home 32 */
    memset(o, 0xFF, sizeof o);
    pattern(d, 32u, 2u);
    cut_all(32u, o, d, 31u, x, true, &cs);
    TEST_ASSERT_TRUE(cs.cut >= 6u);
    TEST_ASSERT_TRUE(cs.old_seen > 0u && cs.new_seen > 0u);
}

/* B: cuts at every operation of the erase-all: old store (first operation only), BLANK or EA_PENDING; repeating it
 * completes; then DIRECT writes without weak programs */
static void test_floppy_erase_all_every_cut_point(void)
{
    ru_nor_t *n = fd_up(true, true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
    static uint8_t o[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
    pattern(o, 100u, 1u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 100u, o));
    memcpy(snap, mem, FD);
    unsigned pending = 0, cuts = 0;
    for (uint32_t k = 1;; k++) {
        memcpy(mem, snap, FD);
        sim_nor_clear_weak(&s);
        sim_nor_power_on(&s);
        sim_nor_seed(&s, k * 31u + 7u);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
        sim_nor_set_power_cut(&s, k);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_erase_all_begin(&hn));
        while (hdd_nor_busy(&hn) && sim_nor_powered(&s))
            (void)step_checked();
        if (sim_nor_powered(&s)) {
            sim_nor_set_power_cut(&s, 0u);
            break;
        }
        cuts++;
        sim_nor_power_on(&s);
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
        if (hn.state == HDD_NOR_READY && hn.fully_erased) {
            TEST_ASSERT_EQUAL_UINT32(194u, k); /* only the done field */
        } else if (hn.state == HDD_NOR_READY) {
            TEST_ASSERT_EQUAL_UINT32(1u, k);
            read_home(100u, b);
            TEST_ASSERT_EQUAL_UINT8_ARRAY(o, b, sizeof b);
        } else if (hn.state == HDD_NOR_BLANK) {
            TEST_ASSERT_TRUE(k <= 2u);
        } else {
            TEST_ASSERT_EQUAL_UINT8(HDD_NOR_EA_PENDING, hn.state);
            pending++;
            uint32_t ops = s.stats.ops;
            TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_WPROT, hdd_nor_put_begin(&hn, 7u, b));
            TEST_ASSERT_EQUAL_UINT32(ops, s.stats.ops);
        }
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_erase_all_begin(&hn));
        while (hdd_nor_busy(&hn))
            TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, step_checked());
        TEST_ASSERT_TRUE(hn.fully_erased);
        for (uint32_t h = 95u; h < 105u; h++) {
            pattern(b, h, k);
            run_job(h, b); /* DIRECT into the region: no weak program */
        }
        TEST_ASSERT_EQUAL_UINT32(0u, wr.big_erases);
        clean_checks();
        TEST_ASSERT_TRUE(k < 400u);
    }
    /* sector 0, marker header, sectors 1..191, done field */
    TEST_ASSERT_EQUAL_UINT32(194u, cuts);
    TEST_ASSERT_TRUE(pending > 180u);
}

/* layout details: (1) re-open with the store's own layout (aliasing), (2) no 64 KB erase in the B: upload path,
 * (3) a geometry whose cyl x heads x spt does not give the sectors is no layout */
static void test_layout_edge_cases(void)
{
    static uint8_t d[HDD_NOR_SECTOR], b[HDD_NOR_SECTOR];
    /* (1) */
    ru_nor_t *n = fd_up(true, true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
    pattern(d, 20u, 1u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&hn, 20u, d));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open_layout(&hn, n, &hn.lay));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, hn.state);
    TEST_ASSERT_EQUAL_STRING("R2AUFDB", hn.lay.magic);
    TEST_ASSERT_EQUAL_UINT32(9u, hn.lay.slots);
    read_home(20u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
    /* (2) B: upload loads sector by sector, never a 64 KB erase */
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_upload_begin(&hn));
    for (uint32_t h = 0; h < hn.g.homes; h++)
        TEST_ASSERT_FALSE(hdd_nor_block64_start(&hn, h));
    uint32_t e0 = s.stats.erase_starts + s.stats.erases;
    TEST_ASSERT_EQUAL_INT(HDD_NOR_ERR_ARG, hdd_nor_load_block64(&hn, 4u)); /* C000h + 4 x 4 KB = 10000h */
    TEST_ASSERT_EQUAL_UINT32(e0, s.stats.erase_starts + s.stats.erases);
    pattern(d, 4u, 2u);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_load_sector(&hn, 4u, d));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_upload_end(&hn));
    read_home(4u, b);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, b, sizeof b);
    TEST_ASSERT_EQUAL_UINT32(0u, wr.big_erases);
    clean_checks();
    /* the C: upload keeps its 64 KB erases */
    n = chip_up(true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, open_cur(n));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_upload_begin(&hn));
    TEST_ASSERT_TRUE(hdd_nor_block64_start(&hn, 15u));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_load_block64(&hn, 15u));
    TEST_ASSERT_EQUAL_UINT32(1u, wr.big_erases);
    /* (3) */
    hdd_nor_layout_t l;
    hdd_nor_layout_floppy720(&l);
    l.g.cyl = 79u;
    n = fd_up(true, true);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open_layout(&hn, n, &l));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_UNSUPPORTED, hn.state);
}

/* The bench's write tests may only touch sectors behind C: - the boundary per chip size */
static void test_sectors_behind_c(void)
{
    TEST_ASSERT_EQUAL_UINT32(4049u, hdd_nor_first_sector_behind(0x18u));
    TEST_ASSERT_EQUAL_UINT32(2033u, hdd_nor_first_sector_behind(0x17u));
    TEST_ASSERT_EQUAL_UINT32(977u, hdd_nor_first_sector_behind(0x16u));
    TEST_ASSERT_EQUAL_UINT32(0u, hdd_nor_first_sector_behind(0x19u));
    /* 16 MB: C: ends at FD0FFFh (32256 DOS sectors from 11000h) */
    TEST_ASSERT_EQUAL_UINT32(0xFD1000u, 4049u * HDD_NOR_SECTOR);
    TEST_ASSERT_FALSE(hdd_nor_sector_behind(0x18u, 0u));
    TEST_ASSERT_FALSE(hdd_nor_sector_behind(0x18u, 17u));
    TEST_ASSERT_FALSE(hdd_nor_sector_behind(0x18u, 3840u)); /* last 1 MB, still C: */
    TEST_ASSERT_FALSE(hdd_nor_sector_behind(0x18u, 4048u));
    TEST_ASSERT_TRUE(hdd_nor_sector_behind(0x18u, 4049u));
    TEST_ASSERT_TRUE(hdd_nor_sector_behind(0x18u, 4095u));
    TEST_ASSERT_FALSE(hdd_nor_sector_behind(0x18u, 4096u));
    TEST_ASSERT_FALSE(hdd_nor_sector_behind(0x17u, 2032u));
    TEST_ASSERT_TRUE(hdd_nor_sector_behind(0x17u, 2033u));
    TEST_ASSERT_TRUE(hdd_nor_sector_behind(0x17u, 2047u));
    TEST_ASSERT_FALSE(hdd_nor_sector_behind(0x17u, 2048u));
    TEST_ASSERT_FALSE(hdd_nor_sector_behind(0x16u, 976u));
    TEST_ASSERT_TRUE(hdd_nor_sector_behind(0x16u, 977u));
    TEST_ASSERT_FALSE(hdd_nor_sector_behind(0x16u, 1024u));
    TEST_ASSERT_FALSE(hdd_nor_sector_behind(0x00u, 4095u));
    TEST_ASSERT_FALSE(hdd_nor_sector_behind(0x19u, 8000u));
    /* every DOS sector of C: lies below the boundary */
    hdd_nor_geom_t g;
    for (uint8_t code = 0x16u; code <= 0x18u; code++) {
        TEST_ASSERT_TRUE(hdd_nor_geometry(code, &g));
        const uint32_t last = g.data_base + g.sectors * HDD_NOR_DOS_SECTOR - 1u;
        TEST_ASSERT_FALSE(hdd_nor_sector_behind(code, last / HDD_NOR_SECTOR));
        TEST_ASSERT_EQUAL_UINT32(last / HDD_NOR_SECTOR + 1u, hdd_nor_first_sector_behind(code));
    }
}

/* The bench's multi-sector write tests (n etest, n async 64): the whole range must lie behind C: */
static void test_range_behind_c(void)
{
    TEST_ASSERT_FALSE(hdd_nor_range_behind(0x18u, 4049u, 0u));
    TEST_ASSERT_TRUE(hdd_nor_range_behind(0x18u, 4049u, 1u));
    TEST_ASSERT_TRUE(hdd_nor_range_behind(0x18u, 4049u, 47u)); /* every sector behind C: on 16 MB */
    TEST_ASSERT_FALSE(hdd_nor_range_behind(0x18u, 4049u, 48u)); /* one past the chip */
    TEST_ASSERT_FALSE(hdd_nor_range_behind(0x18u, 4048u, 2u));  /* starts in C: */
    TEST_ASSERT_FALSE(hdd_nor_range_behind(0x18u, 3840u, 64u)); /* the old "last 1 MB" area */
    TEST_ASSERT_TRUE(hdd_nor_range_behind(0x18u, 4064u, 16u));  /* the two whole 64 KB blocks behind C: */
    TEST_ASSERT_TRUE(hdd_nor_range_behind(0x18u, 4080u, 16u));
    TEST_ASSERT_FALSE(hdd_nor_range_behind(0x18u, 4048u, 16u));
    TEST_ASSERT_FALSE(hdd_nor_range_behind(0x17u, 2032u, 16u)); /* 8 MB: no whole block behind C: */
    TEST_ASSERT_TRUE(hdd_nor_range_behind(0x17u, 2033u, 15u));
    TEST_ASSERT_TRUE(hdd_nor_range_behind(0x16u, 992u, 16u));
    TEST_ASSERT_TRUE(hdd_nor_range_behind(0x16u, 1008u, 16u));
    TEST_ASSERT_FALSE(hdd_nor_range_behind(0x16u, 1009u, 16u));
    TEST_ASSERT_FALSE(hdd_nor_range_behind(0x18u, 4090u, 0xFFFFFFFFu)); /* no wrap-around */
    TEST_ASSERT_FALSE(hdd_nor_range_behind(0x19u, 8000u, 1u));
}

void run_hdd_nor_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_geometry_table);
    RUN_TEST(test_sectors_behind_c);
    RUN_TEST(test_range_behind_c);
    RUN_TEST(test_open_unsupported);
    RUN_TEST(test_blank_and_foreign_read_zero_without_writing);
    RUN_TEST(test_first_write_formats);
    RUN_TEST(test_put_sync_formats_too);
    RUN_TEST(test_incompatible_header);
    RUN_TEST(test_direct_copy_unchanged);
    RUN_TEST(test_read_during_job);
    RUN_TEST(test_record_switch_and_slot_ring);
    RUN_TEST(test_recovery_copy_every_cut_point);
    RUN_TEST(test_recovery_direct_every_cut_point);
    RUN_TEST(test_recovery_format_every_cut_point);
    RUN_TEST(test_recovery_switch_every_cut_point);
    RUN_TEST(test_done_byte_half_is_open);
    RUN_TEST(test_upload_states);
    RUN_TEST(test_upload_state_survives_switch);
    RUN_TEST(test_recovery_copy_all_ff_every_cut_point);
    RUN_TEST(test_errors_in_session);
    RUN_TEST(test_open_failure_keeps_recovery_pending);
    RUN_TEST(test_busy_timeout_by_clock);
    RUN_TEST(test_erase_all);
    RUN_TEST(test_erase_all_every_cut_point);
    RUN_TEST(test_erase_all_cut_then_normal_writes);
    RUN_TEST(test_erase_all_done_field_rule);
    RUN_TEST(test_format_rechecks_header);
    RUN_TEST(test_layout_table);
    RUN_TEST(test_u3_vectors_compatible);
    RUN_TEST(test_layout_headers_rejected);
    RUN_TEST(test_floppy_erase_all_and_format);
    RUN_TEST(test_floppy_journal_nine_slots);
    RUN_TEST(test_floppy_recovery_every_cut_point);
    RUN_TEST(test_floppy_erase_all_every_cut_point);
    RUN_TEST(test_layout_edge_cases);
}
