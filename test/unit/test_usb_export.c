/* U5 task 4: the export state machine (usb_export.h) with the real stores: C: = hdd_cache over hdd_nor on a 4 MB
 * simulated NOR, B: = bdrive on the 768 KB simulated program-flash region, the B: buffer in RAM. The test plays the
 * main loop of core 0 (ru_msc_service, ru_usbx_tick, the cache ticks) and core 1 (re-enumeration, USB events, the
 * READ10/WRITE10 callbacks through usb_msc). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rp2atu/bdrive.h"
#include "rp2atu/hdd_cache.h"
#include "rp2atu/hdd_nor.h"
#include "rp2atu/sim_nor.h"
#include "rp2atu/usb_export.h"
#include "rp2atu/usb_msc.h"
#include "test_suites.h"
#include "unity.h"

#define SEC 512u
#define C_CHIP (4u << 20)
#define C_CODE 0x16u
#define B_REGION RP2ATU_FLASH_B_SIZE
#define B_BYTES (RU_USBX_B_SECTORS * SEC)

static sim_nor_t cs, bs;
static uint8_t *c_mem, *b_mem, *c_lines, *b_lines, *xbuf;
static hdd_nor_t c_hn;
static hdd_cache_t c_hc;
static bdrive_t bd;
static ru_msc_t msc;
static ru_usbx_t x;
static uint64_t now;
static unsigned releases;
static bool core1_reenum = true; /* core 1 applies the re-enumeration in its loop */

static void mem_read(void *ctx, uint32_t off, uint8_t *buf, uint32_t len)
{
    (void)ctx;
    TEST_ASSERT_TRUE(off + len <= B_BYTES);
    memcpy(buf, xbuf + off, len);
}

static void mem_write(void *ctx, uint32_t off, const uint8_t *buf, uint32_t len)
{
    (void)ctx;
    TEST_ASSERT_TRUE(off + len <= B_BYTES);
    memcpy(xbuf + off, buf, len);
}

static void mem_release(void *ctx)
{
    (void)ctx;
    releases++;
}

static void core0_wait(void *ctx)
{
    (void)ctx;
    ru_msc_service(&msc);
}

static void pattern(uint8_t *b, uint32_t n, uint32_t seed)
{
    uint32_t v = seed * 0x9E3779B1u + 0x1234567u;
    for (uint32_t i = 0; i < n; i += 4) {
        v ^= v << 13;
        v ^= v >> 17;
        v ^= v << 5;
        memcpy(b + i, &v, 4);
    }
}

static void setup_with(bool with_c, bool with_b)
{
    if (c_mem == NULL) {
        c_mem = malloc(C_CHIP);
        b_mem = malloc(B_REGION);
        c_lines = malloc(HDD_CACHE_LINES_MAX * HDD_CACHE_LINE);
        b_lines = malloc(BDRIVE_CACHE_LINES * HDD_CACHE_LINE);
        xbuf = malloc(B_BYTES);
    }
    TEST_ASSERT_NOT_NULL(xbuf);
    now = 0;
    releases = 0;
    core1_reenum = true;
    memset(xbuf, 0xEE, B_BYTES); /* guest memory content before the export */
    /* C: formatted 4 MB store */
    TEST_ASSERT_TRUE(sim_nor_init(&cs, c_mem, C_CHIP, true));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&c_hn, sim_nor_port(&cs), C_CODE));
    static uint8_t ff[HDD_NOR_SECTOR];
    memset(ff, 0xFF, sizeof ff);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&c_hn, 0u, ff));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&c_hn, sim_nor_port(&cs), C_CODE));
    TEST_ASSERT_EQUAL_UINT8(HDD_NOR_READY, c_hn.state);
    hdd_cache_store_t st;
    hdd_cache_store_ram(&st, c_lines, HDD_CACHE_LINES_MAX);
    TEST_ASSERT_TRUE(hdd_cache_init(&c_hc, &c_hn, &st));
    /* B: prepared (empty FAT12 disk) */
    TEST_ASSERT_TRUE(sim_nor_init(&bs, b_mem, B_REGION, true));
    sim_nor_set_sync_erase(&bs, true);
    hdd_cache_store_ram(&st, b_lines, BDRIVE_CACHE_LINES);
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_PREPARE, bdrive_open(&bd, sim_nor_port(&bs), &st, 0u));
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_READY, bdrive_prepare(&bd, 0x12345678u));
    ru_msc_init(&msc);
    ru_msc_set_hooks(&msc, NULL, core0_wait, NULL);
    ru_usbx_mem_t mem = {mem_read, mem_write, mem_release, NULL};
    ru_usbx_init(&x, &msc, with_c ? &c_hc : NULL, with_b ? &bd : NULL, &mem);
}

static void setup(void)
{
    setup_with(true, true);
}

/* one main-loop round of core 0 + the core-1 loop (10 ms) */
static void round_(void)
{
    ru_msc_service(&msc);
    ru_usbx_tick(&x, now);
    hdd_cache_tick(&c_hc, now);
    if (!ru_usbx_b_frozen(&x))
        hdd_cache_tick(&bd.hc, now);
    if (ru_msc_poll(&msc) && core1_reenum)
        ru_msc_reenum_apply(&msc); /* tud_disconnect ... tud_connect */
    now += 10000u;
}

static unsigned run_until(uint8_t state, unsigned max)
{
    unsigned n = 0;
    while (x.state != state && n < max) {
        round_();
        n++;
    }
    TEST_ASSERT_EQUAL_UINT8(state, x.state);
    return n;
}

static void status(ru_usbx_status_t *st)
{
    ru_usbx_status(&x, st);
}

/* the PC: whole commands in 4 KB pieces through the callbacks */
static void pc_read(uint32_t lba, uint32_t n, uint8_t *out)
{
    static uint8_t ep[RU_MSC_MAX_BYTES];
    while (n) {
        uint32_t k = n > 8u ? 8u : n;
        int32_t r;
        unsigned spins = 0;
        while ((r = ru_msc_read(&msc, lba, 0, ep, k * SEC, (uint32_t)now)) == 0) {
            round_();
            TEST_ASSERT_TRUE(++spins < 10000u);
        }
        TEST_ASSERT_EQUAL_INT32((int32_t)(k * SEC), r);
        memcpy(out, ep, k * SEC);
        out += k * SEC;
        lba += k;
        n -= k;
    }
}

static void pc_write(uint32_t lba, uint32_t n, const uint8_t *in)
{
    static uint8_t ep[RU_MSC_MAX_BYTES];
    while (n) {
        uint32_t k = n > 8u ? 8u : n;
        memcpy(ep, in, k * SEC);
        int32_t r;
        unsigned spins = 0;
        while ((r = ru_msc_write(&msc, lba, 0, ep, k * SEC, (uint32_t)now)) == 0) {
            round_();
            TEST_ASSERT_TRUE(++spins < 100000u);
        }
        TEST_ASSERT_EQUAL_INT32((int32_t)(k * SEC), r);
        in += k * SEC;
        lba += k;
        n -= k;
    }
}

static bool pc_tur(void)
{
    uint8_t k, a, q;
    return ru_msc_test_unit_ready(&msc, &k, &a, &q);
}

/* begin -> ... -> EXPORTED (the PC configured the device) */
static void export_to_host(char drive)
{
    TEST_ASSERT_TRUE(ru_usbx_begin(&x, drive, now));
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_PREPARE, x.state);
    TEST_ASSERT_TRUE(ru_usbx_active(&x));
    TEST_ASSERT_FALSE(pc_tur()); /* no medium before the re-enumeration */
    run_until(RU_USBX_WAIT_HOST, 1000);
    TEST_ASSERT_TRUE(pc_tur()); /* present at enumeration, no UNIT ATTENTION */
    ru_usbx_status_t st;
    status(&st);
    TEST_ASSERT_EQUAL_STRING("Connect the Zero's USB-C port to the PC", st.text);
    TEST_ASSERT_EQUAL_STRING("Esc Disconnect", st.keys);
    ru_msc_usb_event(&msc, RU_MSC_EV_MOUNT);
    run_until(RU_USBX_EXPORTED, 2);
}

static void test_normal_b(void)
{
    setup();
    /* B: holds data written by DOS before (one cached dirty line: PREPARE must sync it) */
    static uint8_t dos[8 * SEC];
    pattern(dos, sizeof dos, 7);
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_write(&bd.hc, 100, 8, dos));
    TEST_ASSERT_TRUE(hdd_cache_unsynced(&bd.hc));
    TEST_ASSERT_TRUE(ru_usbx_available(&x, 'B'));
    export_to_host('B');
    TEST_ASSERT_FALSE(hdd_cache_unsynced(&bd.hc));
    TEST_ASSERT_EQUAL_UINT32(1, releases); /* guest-memory cache released before the copy */
    TEST_ASSERT_TRUE(ru_usbx_b_frozen(&x));
    uint32_t n;
    uint16_t sz;
    TEST_ASSERT_TRUE(ru_msc_capacity(&msc, &n, &sz));
    TEST_ASSERT_EQUAL_UINT32(RU_USBX_B_LUN_SECTORS, n); /* 1448, no floppy capacity */
    /* the PC sees B: (boot sector of the empty disk, DOS's data) */
    static uint8_t got[16 * SEC], want[SEC];
    pc_read(0, 1, got);
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_read(&bd.hc, 0, 1, want));
    TEST_ASSERT_EQUAL_MEMORY(want, got, SEC);
    pc_read(100, 8, got);
    TEST_ASSERT_EQUAL_MEMORY(dos, got, sizeof dos);
    /* the PC writes 3 homes (sectors 16..23, a part of home 50, home 179) - no flash operation during the export */
    uint32_t ops0 = bs.stats.ops;
    static uint8_t w1[8 * SEC], w2[3 * SEC];
    pattern(w1, sizeof w1, 11);
    pattern(w2, sizeof w2, 12);
    pc_write(16, 8, w1);
    pc_write(401, 3, w2);
    pc_write(1432, 8, w1); /* home 179: still in B:'s cache from the copy (the last homes of each set stay) */
    pc_read(16, 8, got);
    TEST_ASSERT_EQUAL_MEMORY(w1, got, sizeof w1);
    TEST_ASSERT_EQUAL_UINT32(ops0, bs.stats.ops);
    TEST_ASSERT_TRUE(ru_usbx_unsynced(&x));
    ru_usbx_status_t st;
    status(&st);
    TEST_ASSERT_EQUAL_UINT32(8, st.kb_read); /* 1 + 8 + 8 sectors */
    TEST_ASSERT_EQUAL_UINT32(9, st.kb_written);
    /* eject at the PC */
    TEST_ASSERT_TRUE(ru_msc_start_stop(&msc, false, true));
    TEST_ASSERT_FALSE(pc_tur());
    round_();
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_SAVING, x.state);
    uint32_t jobs0 = bd.hn.st.direct + bd.hn.st.copy + bd.hn.st.skipped;
    run_until(RU_USBX_RESTART, 5000);
    TEST_ASSERT_TRUE(ru_usbx_restart_due(&x));
    TEST_ASSERT_FALSE(ru_usbx_unsynced(&x));
    TEST_ASSERT_FALSE(ru_usbx_b_frozen(&x));
    TEST_ASSERT_EQUAL_UINT32(3, bd.hn.st.direct + bd.hn.st.copy + bd.hn.st.skipped - jobs0); /* only the 3 homes */
    /* the flash holds the new data (read through the - invalidated - cache and directly) */
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_read(&bd.hc, 16, 8, got));
    TEST_ASSERT_EQUAL_MEMORY(w1, got, sizeof w1);
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_read(&bd.hc, 1432, 8, got)); /* no stale line */
    TEST_ASSERT_EQUAL_MEMORY(w1, got, sizeof w1);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_read(&bd.hn, 401, 3, got));
    TEST_ASSERT_EQUAL_MEMORY(w2, got, sizeof w2);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_read(&bd.hn, 100, 8, got));
    TEST_ASSERT_EQUAL_MEMORY(dos, got, sizeof dos);
    /* the buffer is cleared, the guest cache released once more */
    for (uint32_t i = 0; i < B_BYTES; i++)
        if (xbuf[i] != 0)
            TEST_FAIL_MESSAGE("buffer not cleared");
    TEST_ASSERT_EQUAL_UINT32(2, releases);
    /* after a reopen (power cycle) as well */
    hdd_cache_store_t s2;
    hdd_cache_store_ram(&s2, b_lines, BDRIVE_CACHE_LINES);
    TEST_ASSERT_EQUAL_UINT8(BDRIVE_READY, bdrive_open(&bd, sim_nor_port(&bs), &s2, 0u));
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_read(&bd.hc, 400, 4, got));
    TEST_ASSERT_EQUAL_MEMORY(w2, got + SEC, sizeof w2);
    ru_usbx_end(&x);
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_OFF, x.state);
    TEST_ASSERT_FALSE(ru_usbx_active(&x));
}

static void test_normal_c(void)
{
    setup();
    TEST_ASSERT_TRUE(ru_usbx_available(&x, 'C'));
    /* a dirty line of C: from DOS */
    static uint8_t dos[2 * SEC];
    pattern(dos, sizeof dos, 3);
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_write(&c_hc, 5000, 2, dos));
    export_to_host('C');
    TEST_ASSERT_FALSE(hdd_cache_unsynced(&c_hc));
    TEST_ASSERT_EQUAL_UINT32(0, releases);
    TEST_ASSERT_TRUE(ru_usbx_b_frozen(&x)); /* no B: flash stop while the PC has C: */
    uint32_t n;
    uint16_t sz;
    TEST_ASSERT_TRUE(ru_msc_capacity(&msc, &n, &sz));
    TEST_ASSERT_EQUAL_UINT32(c_hn.g.sectors, n);
    /* the PC copies 200 KB: more than the dirty cap (32 lines) -> RETRY on core 0, resolved by the ticks */
    static uint8_t big[400 * SEC], got[400 * SEC];
    pattern(big, sizeof big, 21);
    pc_write(1000, 400, big);
    TEST_ASSERT_TRUE(msc.st.retries > 0u);
    TEST_ASSERT_EQUAL_UINT32(0, msc.st.timeouts);
    pc_read(1000, 400, got);
    TEST_ASSERT_EQUAL_MEMORY(big, got, sizeof big);
    /* unmount (safely remove / cable at the PC) instead of eject */
    ru_msc_usb_event(&msc, RU_MSC_EV_UMOUNT);
    round_();
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_SAVING, x.state);
    TEST_ASSERT_FALSE(pc_tur());
    run_until(RU_USBX_RESTART, 100000);
    TEST_ASSERT_FALSE(hdd_cache_unsynced(&c_hc));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_read(&c_hn, 1000, 400, got));
    TEST_ASSERT_EQUAL_MEMORY(big, got, sizeof big);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_read(&c_hn, 5000, 2, got));
    TEST_ASSERT_EQUAL_MEMORY(dos, got, sizeof dos);
}

static void test_esc_without_host(void)
{
    setup();
    TEST_ASSERT_TRUE(ru_usbx_begin(&x, 'B', now));
    run_until(RU_USBX_WAIT_HOST, 1000);
    ru_usbx_key(&x, RU_USBX_KEY_ESC);
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_SAVING, x.state); /* at once, no question */
    run_until(RU_USBX_RESTART, 1000);
    TEST_ASSERT_FALSE(pc_tur());
    for (uint32_t i = 0; i < B_BYTES; i += 4096u)
        TEST_ASSERT_EQUAL_HEX8(0, xbuf[i]);
    /* Esc while the re-enumeration is still pending (core 1 slow) */
    setup();
    core1_reenum = false;
    TEST_ASSERT_TRUE(ru_usbx_begin(&x, 'C', now));
    run_until(RU_USBX_REENUM, 1000);
    ru_usbx_key(&x, RU_USBX_KEY_ESC);
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_SAVING, x.state);
    run_until(RU_USBX_RESTART, 1000);
    /* core 1 gets to the re-enumeration only now - no medium after the export */
    core1_reenum = true;
    TEST_ASSERT_FALSE(ru_msc_poll(&msc)); /* completed without a re-enumeration */
    TEST_ASSERT_TRUE(ru_msc_attached(&msc));
    TEST_ASSERT_FALSE(pc_tur());
    uint32_t n;
    uint16_t sz;
    TEST_ASSERT_FALSE(ru_msc_capacity(&msc, &n, &sz));
    /* Esc in PREPARE (B: copy running): the buffer is cleared, restart */
    setup();
    TEST_ASSERT_TRUE(ru_usbx_begin(&x, 'B', now));
    while (!ru_usbx_b_frozen(&x))
        round_();
    round_();
    round_();
    ru_usbx_key(&x, RU_USBX_KEY_ESC);
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_SAVING, x.state);
    run_until(RU_USBX_RESTART, 1000);
    TEST_ASSERT_EQUAL_UINT32(0, msc.attach_req); /* never attached */
    for (uint32_t i = 0; i < B_BYTES; i += 512u)
        TEST_ASSERT_EQUAL_HEX8(0, xbuf[i]);
}

/* the PC configures the device before core 0 sees the ack of the re-enumeration */
static void test_mount_before_ack(void)
{
    setup();
    core1_reenum = false;
    TEST_ASSERT_TRUE(ru_usbx_begin(&x, 'C', now));
    run_until(RU_USBX_REENUM, 1000);
    TEST_ASSERT_TRUE(ru_msc_poll(&msc));
    ru_msc_reenum_apply(&msc);
    ru_msc_usb_event(&msc, RU_MSC_EV_MOUNT); /* within the same round */
    round_();
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_EXPORTED, x.state);
}

/* an erase of C: that never ends during PREPARE / SAVING: FAILED -> RESTART, not "n blocks left" forever */
static uint32_t c_clock(void *ctx)
{
    (void)ctx;
    return (uint32_t)now;
}

static void make_c_stuck(void)
{
    static uint8_t home[HDD_NOR_SECTOR], d[SEC];
    pattern(home, sizeof home, 31);
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_put_sync(&c_hn, 40u, home)); /* a written home: the next write COPYs */
    hdd_nor_set_clock(&c_hn, c_clock, NULL);
    cs.erase_polls = 0x7FFFFFFFu; /* every erase from now on never ends */
    pattern(d, SEC, 32);
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_write(&c_hc, 40u * 8u, 1u, d));
}

static void test_stuck_store(void)
{
    setup();
    make_c_stuck();
    TEST_ASSERT_TRUE(ru_usbx_begin(&x, 'B', now));
    run_until(RU_USBX_FAILED, 100000);
    TEST_ASSERT_EQUAL_INT(HDD_CACHE_ERR_CTRL, x.err);
    ru_usbx_status_t st;
    status(&st);
    TEST_ASSERT_EQUAL_STRING("Saving C: failed (error 20h)", st.text);
    TEST_ASSERT_EQUAL_UINT32(0, msc.attach_req);
    run_until(RU_USBX_RESTART, 1000);
    /* stuck during the C: export: SAVING ends as well */
    setup();
    export_to_host('C');
    make_c_stuck();
    ru_msc_usb_event(&msc, RU_MSC_EV_UMOUNT);
    run_until(RU_USBX_FAILED, 100000);
    TEST_ASSERT_EQUAL_INT(HDD_CACHE_ERR_CTRL, x.err);
    run_until(RU_USBX_RESTART, 1000);
    TEST_ASSERT_FALSE(pc_tur());
}

static void test_esc_with_host(void)
{
    setup();
    export_to_host('B');
    ru_usbx_key(&x, RU_USBX_KEY_ESC);
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_CONFIRM, x.state);
    ru_usbx_status_t st;
    status(&st);
    TEST_ASSERT_EQUAL_STRING("The PC has not ejected B:. Disconnect anyway? (Y/N)", st.text);
    TEST_ASSERT_TRUE(pc_tur()); /* still served */
    ru_usbx_key(&x, RU_USBX_KEY_NO);
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_EXPORTED, x.state);
    round_();
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_EXPORTED, x.state);
    ru_usbx_key(&x, RU_USBX_KEY_ESC);
    ru_usbx_key(&x, RU_USBX_KEY_ESC); /* Esc in the question = No */
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_EXPORTED, x.state);
    ru_usbx_key(&x, RU_USBX_KEY_ESC);
    static uint8_t w[SEC];
    pattern(w, SEC, 5);
    pc_write(700, 1, w); /* the PC keeps writing while the question is shown */
    ru_usbx_key(&x, RU_USBX_KEY_YES);
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_SAVING, x.state);
    run_until(RU_USBX_RESTART, 5000);
    TEST_ASSERT_FALSE(pc_tur());
    static uint8_t got[SEC];
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_read(&bd.hn, 700, 1, got));
    TEST_ASSERT_EQUAL_MEMORY(w, got, SEC);
    /* an eject while the question is shown ends it as well */
    setup();
    export_to_host('C');
    ru_usbx_key(&x, RU_USBX_KEY_ESC);
    TEST_ASSERT_TRUE(ru_msc_start_stop(&msc, false, true));
    round_();
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_SAVING, x.state);
}

/* a short suspend (< RU_USBX_SUSPEND_END_US) after the mount: text only; resume = nothing happened */
/* the B: LUN reports 1448 sectors (no Windows SFloppy); the volume keeps 1440, the padding
 * LBAs 1440-1447 read zeros; zero writes there are accepted and discarded, non-zero ones refused with
 * 05h/21h - nothing of the padding reaches the buffer or the flash */
static void test_b_lun_padding(void)
{
    setup();
    export_to_host('B');
    uint32_t n;
    uint16_t sz;
    TEST_ASSERT_TRUE(ru_msc_capacity(&msc, &n, &sz));
    TEST_ASSERT_EQUAL_UINT32(1448u, n);
    TEST_ASSERT_EQUAL_UINT16(512u, sz);
    TEST_ASSERT_TRUE(RU_USBX_B_LUN_SECTORS != 1440u && RU_USBX_B_LUN_SECTORS != 2880u);
    static uint8_t got[8 * SEC], zero[8 * SEC], want[4 * SEC];
    memset(got, 0xA5, sizeof got);
    pc_read(1440, 8, got); /* the padding: zeros (Windows reads the last LBA) */
    TEST_ASSERT_EQUAL_MEMORY(zero, got, sizeof got);
    /* a read across the end of the volume: 1436-1439 from the disk, 1440-1443 zeros */
    memset(got, 0xA5, sizeof got);
    pc_read(1436, 8, got);
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_read(&bd.hc, 1436, 4, want));
    TEST_ASSERT_EQUAL_MEMORY(want, got, sizeof want);
    TEST_ASSERT_EQUAL_MEMORY(zero, got + 4 * SEC, 4 * SEC);
    /* beyond the LUN: rejected by core 1 */
    static uint8_t ep[RU_MSC_MAX_BYTES];
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_read(&msc, 1448, 0, ep, SEC, (uint32_t)now));
    /* all-zero writes into the padding are accepted and discarded */
    static uint8_t zw[8 * SEC], mixed[4 * SEC];
    pc_write(1440, 8, zw);
    TEST_ASSERT_FALSE(ru_usbx_unsynced(&x)); /* nothing kept */
    pc_read(1440, 8, got);
    TEST_ASSERT_EQUAL_MEMORY(zero, got, sizeof got);
    /* across the end (1438-1441): the 1438/1439 part is written, the zero padding part discarded */
    pattern(mixed, 2 * SEC, 33);
    pc_write(1438, 4, mixed);
    TEST_ASSERT_TRUE(ru_usbx_unsynced(&x));
    pc_read(1436, 8, got);
    TEST_ASSERT_EQUAL_MEMORY(want, got, 2 * SEC);                   /* 1436/1437 untouched */
    TEST_ASSERT_EQUAL_MEMORY(mixed, got + 2 * SEC, 2 * SEC);         /* 1438/1439 = the PC's data */
    TEST_ASSERT_EQUAL_MEMORY(zero, got + 4 * SEC, 4 * SEC);          /* padding still zero */
    memcpy(want + 2 * SEC, mixed, 2 * SEC);                          /* the disk's 1436-1439 from now on */
    /* writes with non-zero padding data (whole and across the end) fail with 05h/21h and touch nothing */
    memset(ep, 0x5A, sizeof ep);
    for (unsigned k = 0; k < 2; k++) {
        const uint32_t lba = k == 0 ? 1440u : 1438u;
        int32_t r;
        unsigned spins = 0;
        while ((r = ru_msc_write(&msc, lba, 0, ep, 4u * SEC, (uint32_t)now)) == 0) {
            round_();
            TEST_ASSERT_TRUE(++spins < 10000u);
        }
        TEST_ASSERT_EQUAL_INT32(-1, r);
        TEST_ASSERT_EQUAL_HEX8(RU_SENSE_ILLEGAL_REQUEST, msc.sense.key);
        TEST_ASSERT_EQUAL_HEX8(RU_ASC_LBA_OUT_OF_RANGE, msc.sense.asc);
    }
    pc_read(1436, 4, got); /* the refused write across the end left 1438/1439 alone */
    TEST_ASSERT_EQUAL_MEMORY(want, got, sizeof want);
    /* eject: only home 179 (1432-1439) is saved, with the PC's 1438/1439 */
    TEST_ASSERT_TRUE(ru_msc_start_stop(&msc, false, true));
    run_until(RU_USBX_RESTART, 5000);
    TEST_ASSERT_EQUAL_INT(0, x.err);
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_read(&bd.hc, 1436, 4, got));
    TEST_ASSERT_EQUAL_MEMORY(want, got, sizeof want);
}

static void test_suspend_short(void)
{
    setup();
    export_to_host('C');
    ru_usbx_status_t st;
    status(&st);
    TEST_ASSERT_EQUAL_STRING("C: is connected to the PC", st.text);
    TEST_ASSERT_FALSE(st.suspended);
    ru_msc_usb_event(&msc, RU_MSC_EV_SUSPEND);
    for (unsigned i = 0; i < 150; i++) /* 1.5 s */
        round_();
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_EXPORTED, x.state);
    status(&st);
    TEST_ASSERT_TRUE(st.suspended);
    TEST_ASSERT_EQUAL_STRING("C: is connected to the PC (PC suspended)", st.text);
    ru_msc_usb_event(&msc, RU_MSC_EV_RESUME);
    round_();
    status(&st);
    TEST_ASSERT_FALSE(st.suspended);
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_EXPORTED, x.state);
    /* the next suspend starts a new 2 s window (1.5 + 1.5 s do not add up) */
    ru_msc_usb_event(&msc, RU_MSC_EV_SUSPEND);
    for (unsigned i = 0; i < 150; i++)
        round_();
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_EXPORTED, x.state);
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_END_NONE, x.end_reason);
}

/* seen on the board: Explorer's eject of B: only suspended the bus - a suspend >= 2 s after the mount ends the
 * hand-over like an eject; the PC's data are saved */
static void test_suspend_ends_export(void)
{
    setup();
    export_to_host('B');
    static uint8_t w[8 * SEC];
    pattern(w, sizeof w, 21);
    pc_write(200, 8, w);
    ru_msc_usb_event(&msc, RU_MSC_EV_SUSPEND);
    unsigned n = 0;
    while (x.state == RU_USBX_EXPORTED && n < 1000) {
        round_();
        n++;
    }
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_SAVING, x.state);
    TEST_ASSERT_TRUE(n >= 199 && n <= 202); /* 10 ms rounds: after 2 s */
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_END_SUSPEND, x.end_reason);
    ru_usbx_status_t st;
    status(&st);
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_END_SUSPEND, st.end_reason);
    TEST_ASSERT_NOT_NULL(strstr(st.text, "(PC ejected: suspend)"));
    TEST_ASSERT_TRUE(strlen(st.text) <= 54u); /* the status page's value column */
    TEST_ASSERT_FALSE(pc_tur()); /* medium gone */
    run_until(RU_USBX_RESTART, 5000);
    TEST_ASSERT_EQUAL_INT(0, x.err);
    static uint8_t got[8 * SEC];
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_read(&bd.hc, 200, 8, got));
    TEST_ASSERT_EQUAL_MEMORY(w, got, sizeof got);
}

/* a suspend before the PC mounted the drive (WAIT_HOST: PC asleep, cable) never ends the export; nor does a suspend
 * left from before the re-enumeration once the PC mounts */
static void test_suspend_before_mount(void)
{
    setup();
    ru_msc_usb_event(&msc, RU_MSC_EV_SUSPEND); /* the old connection was suspended */
    TEST_ASSERT_TRUE(ru_usbx_begin(&x, 'C', now));
    run_until(RU_USBX_WAIT_HOST, 1000);
    for (unsigned i = 0; i < 500; i++) /* 5 s */
        round_();
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_WAIT_HOST, x.state);
    ru_msc_usb_event(&msc, RU_MSC_EV_MOUNT); /* clears the stale suspend */
    run_until(RU_USBX_EXPORTED, 2);
    for (unsigned i = 0; i < 500; i++)
        round_();
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_EXPORTED, x.state);
    /* the end reasons of the other paths */
    TEST_ASSERT_TRUE(ru_msc_start_stop(&msc, false, true));
    round_();
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_SAVING, x.state);
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_END_EJECT, x.end_reason);
    setup();
    export_to_host('C');
    ru_usbx_key(&x, RU_USBX_KEY_ESC);
    ru_usbx_key(&x, RU_USBX_KEY_YES);
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_END_ESC, x.end_reason);
    setup();
    export_to_host('C');
    ru_msc_usb_event(&msc, RU_MSC_EV_UMOUNT);
    round_();
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_END_UNMOUNT, x.end_reason);
}

static void test_save_failure(void)
{
    setup();
    export_to_host('B');
    static uint8_t w[8 * SEC];
    pattern(w, sizeof w, 9);
    pc_write(0, 8, w);
    pc_write(80, 8, w);
    sim_nor_set_fail(&bs, 1u); /* the first flash operation of the write-back fails */
    TEST_ASSERT_TRUE(ru_msc_start_stop(&msc, false, true));
    run_until(RU_USBX_FAILED, 5000);
    ru_usbx_status_t st;
    status(&st);
    TEST_ASSERT_NOT_EQUAL(0, st.err);
    char want[64];
    snprintf(want, sizeof want, "Saving B: failed (error %02Xh)", (unsigned)st.err);
    TEST_ASSERT_EQUAL_STRING(want, st.text);
    TEST_ASSERT_FALSE(ru_usbx_restart_due(&x));
    uint64_t t_fail = now;
    run_until(RU_USBX_RESTART, 1000);
    TEST_ASSERT_TRUE(now - t_fail >= RU_USBX_FAIL_SHOW_US);
    TEST_ASSERT_TRUE(now - t_fail <= RU_USBX_FAIL_SHOW_US + 20000u);
    /* the other home was still written, the buffer cleared */
    static uint8_t got[8 * SEC];
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_read(&bd.hn, 80, 8, got));
    TEST_ASSERT_EQUAL_MEMORY(w, got, sizeof w);
    TEST_ASSERT_EQUAL_HEX8(0, xbuf[0]);
}

static void test_unavailable(void)
{
    setup_with(false, false);
    TEST_ASSERT_FALSE(ru_usbx_available(&x, 'B'));
    TEST_ASSERT_FALSE(ru_usbx_available(&x, 'C'));
    TEST_ASSERT_FALSE(ru_usbx_begin(&x, 'B', now));
    TEST_ASSERT_FALSE(ru_usbx_begin(&x, 'C', now));
    TEST_ASSERT_FALSE(ru_usbx_begin(&x, 'A', now));
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_OFF, x.state);
    /* B: not ready (incompatible / failed) */
    setup();
    bd.state = BDRIVE_INCOMPATIBLE;
    TEST_ASSERT_FALSE(ru_usbx_available(&x, 'B'));
    TEST_ASSERT_TRUE(ru_usbx_available(&x, 'C'));
    TEST_ASSERT_FALSE(ru_usbx_begin(&x, 'B', now));
    /* C: store not READY (empty NOR) */
    c_hn.state = HDD_NOR_BLANK;
    TEST_ASSERT_FALSE(ru_usbx_available(&x, 'C'));
    TEST_ASSERT_FALSE(ru_usbx_begin(&x, 'C', now));
    /* only one export at a time */
    setup();
    TEST_ASSERT_TRUE(ru_usbx_begin(&x, 'C', now));
    TEST_ASSERT_FALSE(ru_usbx_available(&x, 'B'));
    TEST_ASSERT_FALSE(ru_usbx_begin(&x, 'B', now));
    /* without the buffer hooks B: cannot be exported */
    ru_usbx_mem_t none = {0};
    ru_usbx_init(&x, &msc, &c_hc, &bd, &none);
    TEST_ASSERT_FALSE(ru_usbx_available(&x, 'B'));
}

/* a sync error before the export: no export, still the restart (FAILED first) */
static void test_prepare_failure(void)
{
    setup();
    static uint8_t dos[SEC];
    pattern(dos, SEC, 1);
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_write(&c_hc, 3000, 1, dos));
    sim_nor_set_fail(&cs, 1u);
    TEST_ASSERT_TRUE(ru_usbx_begin(&x, 'B', now));
    run_until(RU_USBX_FAILED, 100000);
    TEST_ASSERT_EQUAL_UINT32(0, msc.attach_req); /* never attached */
    ru_usbx_status_t st;
    status(&st);
    TEST_ASSERT_EQUAL_UINT8('C', st.text[7]); /* "Saving C: failed ..." */
    run_until(RU_USBX_RESTART, 1000);
    TEST_ASSERT_FALSE(ru_usbx_b_frozen(&x));
}

static void test_progress_text(void)
{
    setup();
    TEST_ASSERT_TRUE(ru_usbx_begin(&x, 'B', now));
    ru_usbx_status_t st;
    bool copy_seen = false;
    while (x.state == RU_USBX_PREPARE) {
        round_();
        status(&st);
        if (strncmp(st.text, "Reading B: ", 11) == 0) {
            copy_seen = true;
            TEST_ASSERT_TRUE(st.left <= RU_USBX_B_HOMES);
        }
        if (st.state == RU_USBX_PREPARE)
            TEST_ASSERT_EQUAL_STRING("Esc Disconnect", st.keys); /* Esc in PREPARE too */
    }
    TEST_ASSERT_TRUE(copy_seen);
    run_until(RU_USBX_WAIT_HOST, 10);
    ru_msc_usb_event(&msc, RU_MSC_EV_MOUNT);
    round_();
    static uint8_t w[SEC];
    pc_write(0, 1, w);
    pc_write(1000, 1, w);
    TEST_ASSERT_TRUE(ru_msc_start_stop(&msc, false, true));
    round_();
    status(&st);
    TEST_ASSERT_EQUAL_UINT8(RU_USBX_SAVING, st.state);
    TEST_ASSERT_EQUAL_UINT32(2, st.left);
    TEST_ASSERT_EQUAL_STRING("Saving B: 2 blocks left", st.text);
    TEST_ASSERT_EQUAL_STRING("", st.keys);
}

void run_usb_export_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_normal_b);
    RUN_TEST(test_normal_c);
    RUN_TEST(test_esc_without_host);
    RUN_TEST(test_esc_with_host);
    RUN_TEST(test_mount_before_ack);
    RUN_TEST(test_stuck_store);
    RUN_TEST(test_b_lun_padding);
    RUN_TEST(test_suspend_short);
    RUN_TEST(test_suspend_ends_export);
    RUN_TEST(test_suspend_before_mount);
    RUN_TEST(test_save_failure);
    RUN_TEST(test_unavailable);
    RUN_TEST(test_prepare_failure);
    RUN_TEST(test_progress_text);
}
