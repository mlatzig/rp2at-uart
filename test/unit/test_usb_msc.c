/* U5 task 4: SCSI semantics of the USB LUN and the mailbox core 1 -> core 0 (usb_msc.h). Single-threaded: the wait
 * hook plays core 0 (ru_msc_service) unless a test wants core 0 silent. */
#include <string.h>

#include "rp2atu/usb_msc.h"
#include "test_suites.h"
#include "unity.h"

#define SEC 512u
#define DISK_SECTORS 64u

static ru_msc_t m;
static ru_msc_backend_t be;
static uint8_t disk[DISK_SECTORS * SEC];
static int fail_read, fail_write;   /* status returned by the backend (0 = ok) */
static unsigned retry_left;         /* backend write: HDD_CACHE_RETRY this many times first */
static unsigned retry_ticks, be_calls;
static const uint8_t *last_buf;
static bool core0_on;               /* the wait hook runs ru_msc_service */
static unsigned notifies;

static int be_read(void *ctx, uint32_t lba, uint32_t n, uint8_t *buf)
{
    (void)ctx;
    be_calls++;
    last_buf = buf;
    if (fail_read)
        return fail_read;
    memcpy(buf, disk + lba * SEC, n * SEC);
    return 0;
}

static int be_write(void *ctx, uint32_t lba, uint32_t n, const uint8_t *buf)
{
    (void)ctx;
    be_calls++;
    last_buf = buf;
    if (retry_left) {
        retry_left--;
        return HDD_CACHE_RETRY;
    }
    if (fail_write)
        return fail_write;
    memcpy(disk + lba * SEC, buf, n * SEC);
    return 0;
}

static void be_tick(void *ctx)
{
    (void)ctx;
    retry_ticks++;
}

static void hook_notify(void *ctx)
{
    (void)ctx;
    notifies++;
}

static void hook_wait(void *ctx)
{
    (void)ctx;
    if (core0_on)
        ru_msc_service(&m);
}

static void setup(void)
{
    ru_msc_init(&m);
    ru_msc_set_hooks(&m, hook_notify, hook_wait, NULL);
    for (uint32_t i = 0; i < sizeof disk; i++)
        disk[i] = (uint8_t)(i * 7u + (i >> 9));
    be = (ru_msc_backend_t){.read = be_read, .write = be_write, .retry_tick = be_tick, .sectors = DISK_SECTORS,
                            .writable = true};
    fail_read = fail_write = 0;
    retry_left = 0;
    retry_ticks = be_calls = notifies = 0;
    last_buf = NULL;
    core0_on = true;
}

static void attach(bool attention)
{
    ru_msc_attach(&m, &be, attention);
    TEST_ASSERT_FALSE(ru_msc_attached(&m));
    TEST_ASSERT_TRUE(ru_msc_poll(&m)); /* core 1: re-enumeration wanted */
    ru_msc_reenum_apply(&m);
    TEST_ASSERT_TRUE(ru_msc_attached(&m));
    TEST_ASSERT_FALSE(ru_msc_poll(&m));
}

/* REQUEST SENSE as TinyUSB delivers it after a failed READ10/WRITE10 (driver forced 02h/3Ah/00h), patched */
static void assert_rw_sense(uint8_t key, uint8_t asc)
{
    uint8_t b[18];
    memset(b, 0, sizeof b);
    b[0] = 0x70;
    b[2] = RU_SENSE_NOT_READY;
    b[12] = RU_ASC_MEDIUM_NOT_PRESENT;
    ru_msc_request_sense(&m, b, sizeof b);
    TEST_ASSERT_EQUAL_HEX8(key, b[2] & 0x0Fu);
    TEST_ASSERT_EQUAL_HEX8(asc, b[12]);
    TEST_ASSERT_EQUAL_HEX8(0, b[13]);
}

static void assert_tur(bool ok, uint8_t key, uint8_t asc)
{
    uint8_t k = 0xEE, a = 0xEE, q = 0xEE;
    TEST_ASSERT_EQUAL(ok, ru_msc_test_unit_ready(&m, &k, &a, &q));
    if (!ok) {
        TEST_ASSERT_EQUAL_HEX8(key, k);
        TEST_ASSERT_EQUAL_HEX8(asc, a);
        TEST_ASSERT_EQUAL_HEX8(0, q);
    }
}

static void test_no_medium(void)
{
    setup();
    assert_tur(false, RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT);
    uint32_t n = 99;
    uint16_t sz = 99;
    TEST_ASSERT_FALSE(ru_msc_capacity(&m, &n, &sz));
    TEST_ASSERT_EQUAL_UINT32(0, n);
    TEST_ASSERT_EQUAL_UINT16(0, sz);
    uint8_t buf[RU_MSC_MAX_BYTES];
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_read(&m, 0, 0, buf, 512, 0));
    assert_rw_sense(RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT);
    TEST_ASSERT_TRUE(ru_msc_is_writable(&m)); /* WRITE10 reaches the callback and fails "no medium" */
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_write(&m, 0, 0, buf, 512, 0));
    assert_rw_sense(RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT);
    TEST_ASSERT_EQUAL_UINT32(0, m.mb.req_seq); /* nothing posted */
    TEST_ASSERT_EQUAL_UINT32(0, be_calls);
}

static void test_inquiry(void)
{
    uint8_t v[8], p[16], r[4];
    ru_msc_inquiry(v, p, r, "261220");
    TEST_ASSERT_EQUAL_MEMORY("RP2ATU  ", v, 8);
    TEST_ASSERT_EQUAL_MEMORY("RP2AT-UART drive", p, 16);
    TEST_ASSERT_EQUAL_MEMORY("1220", r, 4);
    ru_msc_inquiry(v, p, r, "12");
    TEST_ASSERT_EQUAL_MEMORY("12  ", r, 4);
}

static void test_attach_attention_once(void)
{
    setup();
    ru_msc_attach(&m, &be, true);
    assert_tur(false, RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT); /* staged, not applied yet */
    TEST_ASSERT_TRUE(ru_msc_poll(&m));
    ru_msc_reenum_apply(&m);
    assert_tur(false, RU_SENSE_UNIT_ATTENTION, RU_ASC_MEDIUM_CHANGED);
    assert_tur(true, 0, 0);
    assert_tur(true, 0, 0);
    TEST_ASSERT_EQUAL_UINT32(1, m.st.attentions);
    uint32_t n;
    uint16_t sz;
    TEST_ASSERT_TRUE(ru_msc_capacity(&m, &n, &sz));
    TEST_ASSERT_EQUAL_UINT32(DISK_SECTORS, n);
    TEST_ASSERT_EQUAL_UINT16(512, sz);
    /* attention on a data command first (no TUR before): reported there, once */
    setup();
    attach(true);
    uint8_t buf[RU_MSC_MAX_BYTES];
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_read(&m, 0, 0, buf, 512, 0));
    assert_rw_sense(RU_SENSE_UNIT_ATTENTION, RU_ASC_MEDIUM_CHANGED);
    TEST_ASSERT_EQUAL_INT32(512, ru_msc_read(&m, 0, 0, buf, 512, 0));
    assert_tur(true, 0, 0);
    /* without attention (usb_export: a fresh enumeration) ready at once */
    setup();
    attach(false);
    assert_tur(true, 0, 0);
}

static void test_capacity_sizes(void)
{
    setup();
    be.sectors = 1440; /* B: */
    attach(false);
    uint32_t n;
    uint16_t sz;
    TEST_ASSERT_TRUE(ru_msc_capacity(&m, &n, &sz));
    TEST_ASSERT_EQUAL_UINT32(1440, n);
    setup();
    be.sectors = 32256; /* C: 16 MB NOR */
    attach(false);
    TEST_ASSERT_TRUE(ru_msc_capacity(&m, &n, &sz));
    TEST_ASSERT_EQUAL_UINT32(32256, n);
    TEST_ASSERT_EQUAL_UINT16(512, sz);
}

static void test_read_write_mailbox(void)
{
    setup();
    attach(false);
    static uint8_t ep[RU_MSC_MAX_BYTES]; /* TinyUSB's endpoint buffer */
    /* 4 KB read: one job; the backend works in the job buffer, never in the endpoint buffer */
    TEST_ASSERT_EQUAL_INT32(4096, ru_msc_read(&m, 8, 0, ep, 4096, 0));
    TEST_ASSERT_EQUAL_MEMORY(disk + 8 * SEC, ep, 4096);
    TEST_ASSERT_EQUAL_PTR(m.job, last_buf);
    TEST_ASSERT_EQUAL_UINT32(1, m.mb.req_seq);
    TEST_ASSERT_EQUAL_UINT32(1, m.mb.rsp_seq);
    TEST_ASSERT_EQUAL_UINT8(RU_MSC_OP_READ, m.mb.op);
    TEST_ASSERT_EQUAL_UINT32(8, m.mb.lba);
    TEST_ASSERT_EQUAL_UINT32(8, m.mb.count);
    TEST_ASSERT_EQUAL_UINT32(0, m.mb.busy_seq);
    TEST_ASSERT_TRUE(notifies >= 2); /* post (core 1) + answer (core 0) */
    /* write 4 KB */
    for (unsigned i = 0; i < sizeof ep; i++)
        ep[i] = (uint8_t)(0xA5 ^ i);
    TEST_ASSERT_EQUAL_INT32(4096, ru_msc_write(&m, 16, 0, ep, 4096, 0));
    TEST_ASSERT_EQUAL_MEMORY(ep, disk + 16 * SEC, 4096);
    TEST_ASSERT_EQUAL_PTR(m.job, last_buf);
    TEST_ASSERT_EQUAL_UINT32(2, m.mb.req_seq);
    TEST_ASSERT_EQUAL_UINT32(2, m.mb.rsp_seq);
    TEST_ASSERT_EQUAL_UINT8(RU_MSC_OP_WRITE, m.mb.op);
    /* the last sectors, a short piece */
    TEST_ASSERT_EQUAL_INT32(1024, ru_msc_read(&m, 62, 0, ep, 1024, 0));
    TEST_ASSERT_EQUAL_UINT32(10, m.st.sectors_read);
    TEST_ASSERT_EQUAL_UINT32(8, m.st.sectors_written);
    TEST_ASSERT_EQUAL_UINT32(3, m.st.jobs);
    /* deferral: core 0 silent -> 0 ("not ready"), TinyUSB calls again with the same piece */
    core0_on = false;
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_read(&m, 0, 0, ep, 4096, 100));
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_read(&m, 0, 0, ep, 4096, 200));
    TEST_ASSERT_EQUAL_UINT32(4, m.mb.req_seq); /* posted once */
    TEST_ASSERT_TRUE(ru_msc_service(&m));      /* core 0's main loop */
    TEST_ASSERT_FALSE(ru_msc_service(&m));
    TEST_ASSERT_EQUAL_INT32(4096, ru_msc_read(&m, 0, 0, ep, 4096, 300));
    TEST_ASSERT_EQUAL_MEMORY(disk, ep, 4096);
    TEST_ASSERT_EQUAL_UINT32(2, m.st.defers);
}

static void test_range_and_alignment(void)
{
    setup();
    attach(false);
    uint8_t ep[RU_MSC_MAX_BYTES];
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_read(&m, DISK_SECTORS, 0, ep, 512, 0));
    assert_rw_sense(RU_SENSE_ILLEGAL_REQUEST, RU_ASC_LBA_OUT_OF_RANGE);
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_write(&m, DISK_SECTORS - 1, 0, ep, 1024, 0));
    assert_rw_sense(RU_SENSE_ILLEGAL_REQUEST, RU_ASC_LBA_OUT_OF_RANGE);
    TEST_ASSERT_EQUAL_UINT32(2, m.st.range_errors);
    /* not whole sectors (cannot happen with 512-byte blocks and a 4 KB buffer): refused, never posted */
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_read(&m, 0, 256, ep, 256, 0));
    assert_rw_sense(RU_SENSE_ILLEGAL_REQUEST, RU_ASC_INVALID_FIELD);
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_read(&m, 0, 0, ep, 8192, 0));
    assert_rw_sense(RU_SENSE_ILLEGAL_REQUEST, RU_ASC_INVALID_FIELD);
    TEST_ASSERT_EQUAL_UINT32(0, be_calls);
}

static void test_storage_errors(void)
{
    setup();
    attach(false);
    uint8_t ep[RU_MSC_MAX_BYTES];
    fail_read = HDD_CACHE_ERR_READ;
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_read(&m, 0, 0, ep, 512, 0));
    assert_rw_sense(RU_SENSE_MEDIUM_ERROR, RU_ASC_UNRECOVERED_READ);
    fail_write = HDD_CACHE_ERR_WRITE;
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_write(&m, 0, 0, ep, 512, 0));
    assert_rw_sense(RU_SENSE_MEDIUM_ERROR, RU_ASC_WRITE_ERROR);
    /* the store refuses writes (EA_PENDING, upload incomplete): write protected */
    fail_write = BLOCKDEV_ERR_WRITE_PROTECTED;
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_write(&m, 0, 0, ep, 512, 0));
    assert_rw_sense(RU_SENSE_DATA_PROTECT, RU_ASC_WRITE_PROTECTED);
    TEST_ASSERT_EQUAL_UINT32(3, m.st.errors);
    /* the medium stays: the next read works */
    fail_read = 0;
    TEST_ASSERT_EQUAL_INT32(512, ru_msc_read(&m, 0, 0, ep, 512, 0));
    /* a stale sense never survives into a later command */
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_write(&m, 0, 0, ep, 512, 0));
    assert_tur(true, 0, 0);
    uint8_t b[18] = {0x70, 0, RU_SENSE_NOT_READY, 0, 0, 0, 0, 10, 0, 0, 0, 0, RU_ASC_MEDIUM_NOT_PRESENT, 0};
    TEST_ASSERT_FALSE(ru_msc_request_sense(&m, b, sizeof b));
}

static void test_write_protect(void)
{
    setup();
    be.writable = false;
    attach(false);
    TEST_ASSERT_FALSE(ru_msc_is_writable(&m)); /* TinyUSB answers WRITE10 with 07h/27h/00h itself */
    uint8_t ep[512];
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_write(&m, 0, 0, ep, 512, 0)); /* guard if it reaches us anyway */
    assert_rw_sense(RU_SENSE_DATA_PROTECT, RU_ASC_WRITE_PROTECTED);
    TEST_ASSERT_EQUAL_UINT32(0, be_calls);
}

/* HDD_CACHE_RETRY is resolved on core 0: no answer, the retry hook ticks, the next service tries again; core 1 sees
 * only "not ready" (0) meanwhile */
static void test_retry_on_core0(void)
{
    setup();
    attach(false);
    core0_on = false;
    static uint8_t ep[RU_MSC_MAX_BYTES];
    memset(ep, 0x5A, sizeof ep);
    retry_left = 3;
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_write(&m, 0, 0, ep, 4096, 0));
    for (unsigned i = 0; i < 3; i++) {
        TEST_ASSERT_TRUE(ru_msc_service(&m));
        TEST_ASSERT_EQUAL_UINT32(0, m.mb.rsp_seq);  /* no answer */
        TEST_ASSERT_EQUAL_UINT32(0, m.mb.busy_seq); /* not inside the backend between attempts */
        TEST_ASSERT_EQUAL_INT32(0, ru_msc_write(&m, 0, 0, ep, 4096, 1000u * (i + 1u)));
    }
    TEST_ASSERT_EQUAL_UINT32(3, retry_ticks);
    TEST_ASSERT_EQUAL_UINT32(3, m.st.retries);
    TEST_ASSERT_TRUE(ru_msc_service(&m));
    TEST_ASSERT_EQUAL_INT32(4096, ru_msc_write(&m, 0, 0, ep, 4096, 5000));
    TEST_ASSERT_EQUAL_MEMORY(ep, disk, 4096);
    TEST_ASSERT_EQUAL_UINT32(4, be_calls);
}

static void test_eject(void)
{
    setup();
    attach(false);
    TEST_ASSERT_TRUE(ru_msc_start_stop(&m, true, false));  /* START: ok, nothing */
    TEST_ASSERT_TRUE(ru_msc_start_stop(&m, false, false)); /* STOP without eject: ok */
    TEST_ASSERT_TRUE(ru_msc_prevent(&m, true));            /* accepted, no lock */
    assert_tur(true, 0, 0);
    /* Windows' eject sequence: SYNCHRONIZE CACHE, PREVENT ALLOW (allow), START STOP (LoEj) */
    TEST_ASSERT_TRUE(ru_msc_sync_cache(&m));
    TEST_ASSERT_TRUE(ru_msc_prevent(&m, false));
    TEST_ASSERT_EQUAL_UINT32(0, m.ejects);
    TEST_ASSERT_EQUAL_UINT32(0, m.ejects);
    TEST_ASSERT_TRUE(ru_msc_start_stop(&m, false, true));  /* eject */
    TEST_ASSERT_EQUAL_UINT32(1, m.ejects);
    assert_tur(false, RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT);
    uint32_t n;
    uint16_t sz;
    TEST_ASSERT_FALSE(ru_msc_capacity(&m, &n, &sz));
    TEST_ASSERT_FALSE(ru_msc_sync_cache(&m));             /* no medium: 02h/3Ah */
    TEST_ASSERT_TRUE(ru_msc_start_stop(&m, false, true)); /* again: counted, still absent */
    TEST_ASSERT_EQUAL_UINT32(2, m.ejects);
}

static void test_timeout(void)
{
    setup();
    attach(false);
    core0_on = false;
    static uint8_t ep[RU_MSC_MAX_BYTES];
    memset(ep, 0x11, sizeof ep);
    uint32_t t0 = 0xFFFFF000u; /* across the 32-bit wrap */
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_read(&m, 0, 0, ep, 4096, t0));
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_read(&m, 0, 0, ep, 4096, t0 + RU_MSC_TIMEOUT_US - 1u));
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_read(&m, 0, 0, ep, 4096, t0 + RU_MSC_TIMEOUT_US));
    assert_rw_sense(RU_SENSE_HARDWARE_ERROR, RU_ASC_INTERNAL_FAILURE);
    TEST_ASSERT_EQUAL_UINT32(1, m.st.timeouts);
    /* core 0 comes back: the cancelled job is answered without touching the buffer */
    TEST_ASSERT_TRUE(ru_msc_service(&m));
    TEST_ASSERT_EQUAL_UINT32(0, be_calls);
    TEST_ASSERT_EQUAL_UINT32(1, m.st.cancelled);
    for (unsigned i = 0; i < sizeof ep; i++)
        TEST_ASSERT_EQUAL_HEX8(0x11, ep[i]);
    /* and the next command works */
    core0_on = true;
    TEST_ASSERT_EQUAL_INT32(4096, ru_msc_read(&m, 0, 0, ep, 4096, 7));
    /* core 0 inside the backend at the time-out: no cancel, keep waiting */
    core0_on = false;
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_read(&m, 8, 0, ep, 4096, 0));
    m.mb.busy_seq = m.mb.req_seq; /* as if core 0 had just entered the backend */
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_read(&m, 8, 0, ep, 4096, RU_MSC_TIMEOUT_US + 10u));
    TEST_ASSERT_EQUAL_UINT32(1, m.st.timeouts);
    /* core 0 completes the job it was running (it passed its cancel check before core 1 set cancel_seq) */
    memcpy(m.job, disk + 8 * SEC, 4096);
    m.mb.status = 0;
    m.mb.rsp_seq = m.mb.req_seq;
    m.mb.busy_seq = 0;
    TEST_ASSERT_EQUAL_INT32(4096, ru_msc_read(&m, 8, 0, ep, 4096, RU_MSC_TIMEOUT_US + 20u));
    TEST_ASSERT_EQUAL_MEMORY(disk + 8 * SEC, ep, 4096);
    /* a waiting job with RETRY that runs into the time-out: cancelled between two attempts */
    retry_left = 1000;
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_write(&m, 0, 0, ep, 512, 0));
    TEST_ASSERT_TRUE(ru_msc_service(&m));
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_write(&m, 0, 0, ep, 512, RU_MSC_TIMEOUT_US));
    unsigned calls = be_calls;
    TEST_ASSERT_TRUE(ru_msc_service(&m));
    TEST_ASSERT_EQUAL_UINT32(calls, be_calls);
    TEST_ASSERT_EQUAL_UINT32(m.mb.req_seq, m.mb.rsp_seq);
}

/* the older job is still open (cancelled, core 0 not yet back) when the next command comes: wait, then post */
static void test_wait_for_older_job(void)
{
    setup();
    attach(false);
    core0_on = false;
    uint8_t ep[RU_MSC_MAX_BYTES];
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_read(&m, 0, 0, ep, 512, 0));
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_read(&m, 0, 0, ep, 512, RU_MSC_TIMEOUT_US)); /* given up */
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_read(&m, 1, 0, ep, 512, RU_MSC_TIMEOUT_US + 1u));
    TEST_ASSERT_EQUAL_UINT32(1, m.mb.req_seq); /* not posted yet */
    TEST_ASSERT_TRUE(ru_msc_service(&m));      /* answers the cancelled one */
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_read(&m, 1, 0, ep, 512, RU_MSC_TIMEOUT_US + 2u));
    TEST_ASSERT_EQUAL_UINT32(2, m.mb.req_seq); /* now posted */
    TEST_ASSERT_TRUE(ru_msc_service(&m));
    TEST_ASSERT_EQUAL_INT32(512, ru_msc_read(&m, 1, 0, ep, 512, RU_MSC_TIMEOUT_US + 3u));
    TEST_ASSERT_EQUAL_MEMORY(disk + SEC, ep, 512);
    /* the same with core 0 never back: the new command times out on its own */
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_read(&m, 0, 0, ep, 512, 0));
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_read(&m, 0, 0, ep, 512, RU_MSC_TIMEOUT_US));
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_read(&m, 2, 0, ep, 512, 2 * RU_MSC_TIMEOUT_US));
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_read(&m, 2, 0, ep, 512, 3 * RU_MSC_TIMEOUT_US));
    assert_rw_sense(RU_SENSE_HARDWARE_ERROR, RU_ASC_INTERNAL_FAILURE);
    TEST_ASSERT_EQUAL_UINT32(3, m.st.timeouts);
}

/* TinyUSB moved on (bus reset) while a job was open: the old one is cancelled, the new one served */
static void test_superseded(void)
{
    setup();
    attach(false);
    core0_on = false;
    static uint8_t ep[RU_MSC_MAX_BYTES];
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_write(&m, 0, 0, ep, 4096, 0));
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_read(&m, 8, 0, ep, 4096, 10));
    TEST_ASSERT_EQUAL_UINT32(1, m.st.superseded);
    TEST_ASSERT_TRUE(ru_msc_service(&m)); /* the cancelled write: answered, not run */
    TEST_ASSERT_EQUAL_UINT32(0, be_calls);
    core0_on = true;
    TEST_ASSERT_EQUAL_INT32(4096, ru_msc_read(&m, 8, 0, ep, 4096, 20));
    TEST_ASSERT_EQUAL_UINT32(1, be_calls);
}

/* a bus/BOT reset while a READ job is open; TinyUSB puts a CBW (and other replies) into its endpoint buffer,
 * then the host retries the same READ10: the data must be the disk's, not the endpoint buffer's */
static void test_reset_same_read(void)
{
    setup();
    attach(false);
    core0_on = false;
    static uint8_t ep[RU_MSC_MAX_BYTES];
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_read(&m, 8, 0, ep, 4096, 0));
    TEST_ASSERT_TRUE(ru_msc_service(&m)); /* core 0 answers late (after the reset) */
    memset(ep, 0x55, 31);                 /* the new CBW */
    memcpy(ep, "USBC", 4);
    TEST_ASSERT_EQUAL_INT32(4096, ru_msc_read(&m, 8, 0, ep, 4096, 100)); /* the retried command */
    TEST_ASSERT_EQUAL_MEMORY(disk + 8 * SEC, ep, 4096);
    /* core 0 still busy when the CBW arrives: it writes the job buffer only */
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_read(&m, 16, 0, ep, 4096, 200));
    memset(ep, 0x55, sizeof ep);
    TEST_ASSERT_TRUE(ru_msc_service(&m));
    for (unsigned i = 0; i < 31; i++)
        TEST_ASSERT_EQUAL_HEX8(0x55, ep[i]);
    TEST_ASSERT_EQUAL_INT32(4096, ru_msc_read(&m, 16, 0, ep, 4096, 300));
    TEST_ASSERT_EQUAL_MEMORY(disk + 16 * SEC, ep, 4096);
}

/* the retried WRITE10 after a reset brings other data with the same parameters: written again */
static void test_reset_same_write(void)
{
    setup();
    attach(false);
    core0_on = false;
    static uint8_t ep[RU_MSC_MAX_BYTES], a[RU_MSC_MAX_BYTES], b[RU_MSC_MAX_BYTES];
    memset(a, 0xA1, sizeof a);
    memset(b, 0xB2, sizeof b);
    memcpy(ep, a, sizeof ep);
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_write(&m, 16, 0, ep, 4096, 0));
    memset(ep, 0x55, 31); /* the CBW lands while the job is open: the job keeps the data */
    TEST_ASSERT_TRUE(ru_msc_service(&m));
    TEST_ASSERT_EQUAL_MEMORY(a, disk + 16 * SEC, 4096);
    memcpy(ep, b, sizeof ep); /* the host's retry with new data */
    core0_on = true;
    TEST_ASSERT_EQUAL_INT32(4096, ru_msc_write(&m, 16, 0, ep, 4096, 100));
    TEST_ASSERT_EQUAL_MEMORY(b, disk + 16 * SEC, 4096);
    TEST_ASSERT_EQUAL_UINT32(1, m.st.superseded);
    TEST_ASSERT_EQUAL_UINT32(2, be_calls);
    /* the normal continuation (same data) is not written twice */
    core0_on = false;
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_write(&m, 24, 0, ep, 4096, 200));
    TEST_ASSERT_TRUE(ru_msc_service(&m));
    TEST_ASSERT_EQUAL_INT32(4096, ru_msc_write(&m, 24, 0, ep, 4096, 300));
    TEST_ASSERT_EQUAL_UINT32(3, be_calls);
}

/* another command while core 0 is inside the backend with the open job: wait (no cancel possible), then
 * post once the old job is answered */
static void test_superseded_in_backend(void)
{
    setup();
    attach(false);
    core0_on = false;
    static uint8_t ep[RU_MSC_MAX_BYTES];
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_read(&m, 0, 0, ep, 4096, 0));
    uint32_t seq = m.mb.req_seq;
    m.mb.busy_seq = seq; /* core 0 entered the backend */
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_read(&m, 8, 0, ep, 4096, 10));
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_read(&m, 8, 0, ep, 4096, 20));
    TEST_ASSERT_EQUAL_UINT32(seq, m.mb.req_seq); /* nothing new posted */
    TEST_ASSERT_EQUAL_UINT32(0, m.st.superseded);
    /* core 0 completes the old job */
    m.mb.status = 0;
    m.mb.rsp_seq = seq;
    m.mb.busy_seq = 0;
    core0_on = true;
    TEST_ASSERT_EQUAL_INT32(4096, ru_msc_read(&m, 8, 0, ep, 4096, 30));
    TEST_ASSERT_EQUAL_MEMORY(disk + 8 * SEC, ep, 4096);
    TEST_ASSERT_EQUAL_UINT32(1, m.st.superseded);
}

/* Esc while the re-enumeration is pending - core 1 applies late, the LUN stays without a medium */
static void test_detach_before_apply(void)
{
    setup();
    ru_msc_attach(&m, &be, false);
    ru_msc_detach(&m);
    TEST_ASSERT_FALSE(ru_msc_poll(&m)); /* completed without a re-enumeration */
    TEST_ASSERT_TRUE(ru_msc_attached(&m));
    assert_tur(false, RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT);
    uint32_t n;
    uint16_t sz;
    TEST_ASSERT_FALSE(ru_msc_capacity(&m, &n, &sz));
    /* the glue already saw the request (poll true) and applies after the detach came in */
    setup();
    ru_msc_attach(&m, &be, true);
    TEST_ASSERT_TRUE(ru_msc_poll(&m));
    ru_msc_detach(&m);
    ru_msc_reenum_apply(&m);
    assert_tur(false, RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT);
    TEST_ASSERT_FALSE(ru_msc_capacity(&m, &n, &sz));
    /* the next export attaches normally */
    attach(false);
    assert_tur(true, 0, 0);
}

static void test_detach(void)
{
    setup();
    attach(false);
    core0_on = false;
    uint8_t ep[RU_MSC_MAX_BYTES];
    TEST_ASSERT_EQUAL_INT32(0, ru_msc_read(&m, 0, 0, ep, 512, 0)); /* a job open at the Esc */
    ru_msc_detach(&m);
    TEST_ASSERT_TRUE(ru_msc_service(&m)); /* answered "aborted", backend untouched */
    TEST_ASSERT_EQUAL_UINT32(0, be_calls);
    TEST_ASSERT_EQUAL_UINT32(1, m.st.aborted);
    TEST_ASSERT_EQUAL_INT32(-1, ru_msc_read(&m, 0, 0, ep, 512, 1));
    assert_rw_sense(RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT);
    assert_tur(false, RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT);
    TEST_ASSERT_EQUAL_UINT32(m.detach_req, m.detach_ack);
    /* detach applied by the core-1 loop too (no callback) */
    setup();
    attach(false);
    ru_msc_detach(&m);
    TEST_ASSERT_FALSE(ru_msc_poll(&m));
    TEST_ASSERT_EQUAL_UINT32(0, m.sectors);
}

static void test_usb_events(void)
{
    setup();
    ru_msc_usb_event(&m, RU_MSC_EV_MOUNT);
    ru_msc_usb_event(&m, RU_MSC_EV_SUSPEND);
    TEST_ASSERT_TRUE(m.suspended);
    ru_msc_usb_event(&m, RU_MSC_EV_RESUME);
    TEST_ASSERT_FALSE(m.suspended);
    ru_msc_usb_event(&m, RU_MSC_EV_UMOUNT);
    TEST_ASSERT_EQUAL_UINT32(1, m.mounts);
    TEST_ASSERT_EQUAL_UINT32(1, m.umounts);
    /* a suspend of the old connection does not survive the next mount (re-enumeration) */
    ru_msc_usb_event(&m, RU_MSC_EV_SUSPEND);
    TEST_ASSERT_TRUE(m.suspended);
    ru_msc_usb_event(&m, RU_MSC_EV_MOUNT);
    TEST_ASSERT_FALSE(m.suspended);
    TEST_ASSERT_EQUAL_UINT32(2, m.mounts);
}

/* the C: backend over hdd_cache: sectors / writable from the store, the cache's codes pass through */
static void test_backend_cache_shape(void)
{
    ru_msc_backend_t b;
    hdd_cache_t *hc = NULL;
    ru_msc_backend_cache(&b, hc, be_tick, NULL);
    TEST_ASSERT_EQUAL_UINT32(0, b.sectors); /* no cache: no medium */
}

void run_usb_msc_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_no_medium);
    RUN_TEST(test_inquiry);
    RUN_TEST(test_attach_attention_once);
    RUN_TEST(test_capacity_sizes);
    RUN_TEST(test_read_write_mailbox);
    RUN_TEST(test_range_and_alignment);
    RUN_TEST(test_storage_errors);
    RUN_TEST(test_write_protect);
    RUN_TEST(test_retry_on_core0);
    RUN_TEST(test_eject);
    RUN_TEST(test_timeout);
    RUN_TEST(test_wait_for_older_job);
    RUN_TEST(test_superseded);
    RUN_TEST(test_reset_same_read);
    RUN_TEST(test_reset_same_write);
    RUN_TEST(test_superseded_in_backend);
    RUN_TEST(test_detach_before_apply);
    RUN_TEST(test_detach);
    RUN_TEST(test_usb_events);
    RUN_TEST(test_backend_cache_shape);
}
