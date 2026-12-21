/* usb_msc.c - SCSI semantics of the USB LUN and the mailbox core 1 -> core 0; see usb_msc.h. */
#include "rp2atu/usb_msc.h"

#include <limits.h>
#include <string.h>

#include "rp2atu/blockdev.h"
#include "rp2atu/spsc.h"

#define BARRIER() RU_SPSC_BARRIER()

#define C1_IDLE 0u
#define C1_WAIT_POST 1u
#define C1_POSTED 2u

void ru_msc_init(ru_msc_t *m)
{
    memset(m, 0, sizeof *m);
}

void ru_msc_set_hooks(ru_msc_t *m, void (*notify)(void *ctx), void (*wait)(void *ctx), void *ctx)
{
    m->notify = notify;
    m->wait = wait;
    m->hook_ctx = ctx;
}

static void notify(ru_msc_t *m)
{
    if (m->notify)
        m->notify(m->hook_ctx);
}

/* ---- core 0 ---- */

void ru_msc_attach(ru_msc_t *m, const ru_msc_backend_t *be, bool attention)
{
    m->be = be;
    m->serving = true;
    m->staged_sectors = be->sectors;
    m->staged_writable = be->writable;
    m->staged_attention = attention;
    BARRIER();
    m->attach_req = m->attach_req + 1u;
    notify(m);
}

bool ru_msc_attached(const ru_msc_t *m)
{
    return m->attach_ack == m->attach_req;
}

void ru_msc_detach(ru_msc_t *m)
{
    m->serving = false;
    m->staged_sectors = 0; /* an attach core 1 has not applied yet never brings a medium */
    m->staged_attention = false;
    BARRIER();
    m->detach_req = m->detach_req + 1u;
    notify(m);
}

static void answer(ru_msc_t *m, uint32_t seq, int status)
{
    m->mb.status = status;
    BARRIER();
    m->mb.rsp_seq = seq;
    BARRIER();
    m->mb.busy_seq = 0;
    m->st.jobs++;
    notify(m);
}

bool ru_msc_service(ru_msc_t *m)
{
    uint32_t seq = m->mb.req_seq;
    if (seq == m->mb.rsp_seq)
        return false;
    BARRIER();
    m->mb.busy_seq = seq;
    BARRIER();
    if (m->mb.cancel_seq == seq) {
        m->st.cancelled++;
        answer(m, seq, RU_MSC_ST_CANCELLED);
        return true;
    }
    const ru_msc_backend_t *be = m->be;
    if (!m->serving || be == NULL) {
        m->st.aborted++;
        answer(m, seq, RU_MSC_ST_ABORTED);
        return true;
    }
    uint8_t op = m->mb.op;
    uint32_t lba = m->mb.lba, count = m->mb.count;
    uint8_t *buf = m->mb.buf;
    int r;
    if (lba >= be->sectors || count > be->sectors - lba)
        r = BLOCKDEV_ERR_SECTOR_NOT_FOUND; /* core 1 checked it already */
    else if (op == RU_MSC_OP_READ)
        r = be->read(be->ctx, lba, count, buf);
    else
        r = be->write(be->ctx, lba, count, buf);
    if (r == HDD_CACHE_RETRY) {
        /* no answer: the job stays open and is tried again at the next service (core 0 never loops on it) */
        BARRIER();
        m->mb.busy_seq = 0;
        m->st.retries++;
        if (be->retry_tick)
            be->retry_tick(be->tick_ctx);
        return true;
    }
    answer(m, seq, r);
    return true;
}

static int cache_read(void *ctx, uint32_t lba, uint32_t n, uint8_t *buf)
{
    return hdd_cache_read(ctx, lba, n, buf);
}

static int cache_write(void *ctx, uint32_t lba, uint32_t n, const uint8_t *buf)
{
    return hdd_cache_write(ctx, lba, n, buf);
}

void ru_msc_backend_cache(ru_msc_backend_t *be, hdd_cache_t *hc, void (*retry_tick)(void *ctx), void *tick_ctx)
{
    memset(be, 0, sizeof *be);
    uint32_t sectors;
    bool writable;
    if (!hdd_cache_medium(hc, &sectors, &writable))
        return;
    be->read = cache_read;
    be->write = cache_write;
    be->retry_tick = retry_tick;
    be->tick_ctx = tick_ctx;
    be->ctx = hc;
    be->sectors = sectors;
    be->writable = writable;
}

/* ---- core 1 ---- */

static void pad(uint8_t *dst, const char *src, unsigned len)
{
    unsigned i = 0;
    for (; i < len && src[i] != '\0'; i++)
        dst[i] = (uint8_t)src[i];
    for (; i < len; i++)
        dst[i] = ' ';
}

void ru_msc_inquiry(uint8_t vendor[8], uint8_t product[16], uint8_t rev[4], const char *build_id)
{
    pad(vendor, "RP2ATU", 8);
    pad(product, "RP2AT-UART drive", 16);
    size_t n = strlen(build_id);
    pad(rev, n > 4u ? build_id + n - 4u : build_id, 4);
}

/* a detach of core 0 becomes visible (core 1 owns the medium state) */
static void apply_detach(ru_msc_t *m)
{
    uint32_t req = m->detach_req;
    if (req == m->detach_ack)
        return;
    BARRIER();
    m->sectors = 0;
    m->attention = false;
    m->detach_ack = req;
}

bool ru_msc_poll(ru_msc_t *m)
{
    apply_detach(m);
    if (m->attach_req == m->attach_ack)
        return false;
    BARRIER();
    if (m->staged_sectors == 0u) { /* detached before core 1 got to it: complete it without a re-enumeration */
        ru_msc_reenum_apply(m);
        return false;
    }
    return true;
}

void ru_msc_reenum_apply(ru_msc_t *m)
{
    uint32_t req = m->attach_req;
    BARRIER();
    m->writable = m->staged_writable;
    m->attention = m->staged_attention;
    m->sectors = m->staged_sectors;
    BARRIER();
    m->attach_ack = req;
    apply_detach(m); /* a detach that came in meanwhile wins */
}

void ru_msc_usb_event(ru_msc_t *m, unsigned ev)
{
    switch (ev) {
    case RU_MSC_EV_MOUNT:
        m->suspended = false; /* a configured bus is active - no stale suspend of the old connection */
        m->mounts = m->mounts + 1u;
        break;
    case RU_MSC_EV_UMOUNT:
        m->umounts = m->umounts + 1u;
        break;
    case RU_MSC_EV_SUSPEND:
        m->suspended = true;
        break;
    case RU_MSC_EV_RESUME:
        m->suspended = false;
        break;
    default:
        break;
    }
}

bool ru_msc_test_unit_ready(ru_msc_t *m, uint8_t *key, uint8_t *asc, uint8_t *ascq)
{
    ru_msc_sense_clear(&m->sense);
    apply_detach(m);
    *ascq = 0;
    if (m->sectors == 0u) {
        *key = RU_SENSE_NOT_READY;
        *asc = RU_ASC_MEDIUM_NOT_PRESENT;
        return false;
    }
    if (m->attention) {
        m->attention = false;
        m->st.attentions++;
        *key = RU_SENSE_UNIT_ATTENTION;
        *asc = RU_ASC_MEDIUM_CHANGED;
        return false;
    }
    *key = 0;
    *asc = 0;
    return true;
}

bool ru_msc_capacity(ru_msc_t *m, uint32_t *count, uint16_t *size)
{
    ru_msc_sense_clear(&m->sense);
    apply_detach(m);
    *count = m->sectors;
    *size = m->sectors != 0u ? (uint16_t)RU_MSC_SECTOR : 0u;
    return m->sectors != 0u;
}

bool ru_msc_start_stop(ru_msc_t *m, bool start, bool load_eject)
{
    ru_msc_sense_clear(&m->sense);
    apply_detach(m);
    if (load_eject && !start) {
        m->sectors = 0; /* at once: Windows would mount it again at its next poll */
        m->attention = false;
        BARRIER();
        m->ejects = m->ejects + 1u;
    }
    return true;
}

bool ru_msc_prevent(ru_msc_t *m, bool prevent)
{
    (void)prevent;
    ru_msc_sense_clear(&m->sense);
    return true; /* accepted, never locks */
}

bool ru_msc_sync_cache(ru_msc_t *m)
{
    ru_msc_sense_clear(&m->sense);
    apply_detach(m);
    if (m->sectors == 0u) {
        ru_msc_sense_set(&m->sense, RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT, 0u);
        return false;
    }
    return true;
}

bool ru_msc_is_writable(ru_msc_t *m)
{
    ru_msc_sense_clear(&m->sense);
    apply_detach(m);
    return m->sectors == 0u || m->writable;
}

bool ru_msc_request_sense(ru_msc_t *m, uint8_t *buf, uint32_t len)
{
    return ru_msc_sense_patch(&m->sense, buf, len);
}

static int32_t fail(ru_msc_t *m, uint8_t key, uint8_t asc)
{
    ru_msc_sense_set(&m->sense, key, asc, 0);
    m->st.errors++;
    return -1;
}

/* core 1 gives the posted job up. true = cancelled for good (or answered meanwhile: then c1 sees rsp_seq), false =
 * core 0 is inside the backend - keep waiting. */
static bool cancel(ru_msc_t *m)
{
    uint32_t seq = m->c1_seq;
    m->mb.cancel_seq = seq;
    BARRIER();
    if (m->mb.rsp_seq == seq)
        return true;
    return m->mb.busy_seq != seq;
}

static uint32_t next_seq(uint32_t s)
{
    s++;
    return s != 0u ? s : 1u; /* 0 = "none" for busy_seq */
}

static int32_t finish(ru_msc_t *m, void *buf, uint32_t now_us)
{
    BARRIER();
    int st = m->mb.status;
    if (st == 0 && m->c1_op == RU_MSC_OP_READ)
        memcpy(buf, m->job, m->c1_bytes); /* the job buffer, never the endpoint buffer, is core 0's */
    m->c1_state = C1_IDLE;
    uint32_t dt = now_us - m->c1_t0;
    if (dt > m->st.job_us_max)
        m->st.job_us_max = dt;
    bool rd = m->c1_op == RU_MSC_OP_READ;
    if (st == 0) {
        if (rd) {
            m->st.cmds_read++;
            m->st.sectors_read += m->c1_bytes / RU_MSC_SECTOR;
        } else {
            m->st.cmds_write++;
            m->st.sectors_written += m->c1_bytes / RU_MSC_SECTOR;
        }
        return (int32_t)m->c1_bytes;
    }
    if (st == RU_MSC_ST_ABORTED)
        return fail(m, RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT);
    if (st == RU_MSC_ST_CANCELLED) { /* given up after core 0 had been inside the backend once (RETRY) */
        m->st.timeouts++;
        return fail(m, RU_SENSE_HARDWARE_ERROR, RU_ASC_INTERNAL_FAILURE);
    }
    if (st == BLOCKDEV_ERR_WRITE_PROTECTED)
        return fail(m, RU_SENSE_DATA_PROTECT, RU_ASC_WRITE_PROTECTED);
    if (st == BLOCKDEV_ERR_SECTOR_NOT_FOUND)
        return fail(m, RU_SENSE_ILLEGAL_REQUEST, RU_ASC_LBA_OUT_OF_RANGE);
    return rd ? fail(m, RU_SENSE_MEDIUM_ERROR, RU_ASC_UNRECOVERED_READ)
              : fail(m, RU_SENSE_MEDIUM_ERROR, RU_ASC_WRITE_ERROR);
}

static int32_t timed_out(ru_msc_t *m)
{
    m->c1_state = C1_IDLE;
    m->st.timeouts++;
    return fail(m, RU_SENSE_HARDWARE_ERROR, RU_ASC_INTERNAL_FAILURE);
}

#define C1_REPOST INT32_MIN /* internal: the answered WRITE job held other data - post again */

/* the posted job is answered. A WRITE whose endpoint data differ from the job buffer belongs to an older command with
 * the same parameters (the host retried after a reset with new data): post it again. */
static int32_t answered(ru_msc_t *m, void *buf, uint32_t now_us)
{
    if (m->c1_op == RU_MSC_OP_WRITE && memcmp(buf, m->job, m->c1_bytes) != 0) {
        BARRIER();
        m->st.superseded++;
        m->c1_state = C1_WAIT_POST;
        m->c1_t0 = now_us;
        return C1_REPOST;
    }
    return finish(m, buf, now_us);
}

static int32_t xfer_once(ru_msc_t *m, uint8_t op, uint32_t lba, uint32_t offset, void *buf, uint32_t bytes,
                         uint32_t now_us)
{
    ru_msc_sense_clear(&m->sense);
    apply_detach(m);
    bool same = m->c1_op == op && m->c1_lba == lba && m->c1_off == offset && m->c1_bytes == bytes &&
                m->c1_buf == buf;
    if (m->c1_state != C1_IDLE && !same) {
        /* TinyUSB moved on (bus / BOT reset): give the open job up first */
        if (m->c1_state == C1_POSTED && !cancel(m)) {
            /* core 0 is inside the backend with the old buffer: wait for it (the bounded wait hook, not a
             * busy re-call by TinyUSB) */
            if (m->wait)
                m->wait(m->hook_ctx);
            return 0;
        }
        if (m->c1_state == C1_POSTED)
            m->st.superseded++;
        m->c1_state = C1_IDLE;
    }
    if (m->c1_state == C1_IDLE) {
        ru_msc_rw_t r = ru_msc_rw_check(m->sectors, m->attention, lba, offset, bytes);
        if (r != RU_MSC_RW_OK) {
            if (r == RU_MSC_RW_ATTENTION) {
                m->attention = false;
                m->st.attentions++;
            } else {
                m->st.errors++;
                if (r == RU_MSC_RW_RANGE)
                    m->st.range_errors++;
            }
            ru_msc_sense_for(&m->sense, r);
            return -1;
        }
        if (offset != 0u || bytes == 0u || bytes % RU_MSC_SECTOR != 0u || bytes > RU_MSC_MAX_BYTES)
            return fail(m, RU_SENSE_ILLEGAL_REQUEST, RU_ASC_INVALID_FIELD);
        if (op == RU_MSC_OP_WRITE && !m->writable)
            return fail(m, RU_SENSE_DATA_PROTECT, RU_ASC_WRITE_PROTECTED);
        m->c1_op = op;
        m->c1_lba = lba;
        m->c1_off = offset;
        m->c1_bytes = bytes;
        m->c1_buf = buf;
        m->c1_t0 = now_us;
        m->c1_state = C1_WAIT_POST;
    }
    if (m->c1_state == C1_WAIT_POST) {
        if (m->mb.rsp_seq != m->mb.req_seq) { /* an older (cancelled) job is not answered yet */
            if (now_us - m->c1_t0 >= RU_MSC_TIMEOUT_US)
                return timed_out(m);
            if (m->wait)
                m->wait(m->hook_ctx);
            m->st.defers++;
            return 0;
        }
        uint32_t seq = next_seq(m->mb.req_seq);
        if (op == RU_MSC_OP_WRITE)
            memcpy(m->job, buf, bytes);
        m->mb.op = op;
        m->mb.lba = lba;
        m->mb.count = bytes / RU_MSC_SECTOR;
        m->mb.buf = m->job;
        m->c1_seq = seq;
        BARRIER();
        m->mb.req_seq = seq;
        m->c1_state = C1_POSTED;
        notify(m);
    }
    /* posted */
    if (m->mb.rsp_seq != m->c1_seq && m->wait)
        m->wait(m->hook_ctx);
    if (m->mb.rsp_seq == m->c1_seq)
        return answered(m, buf, now_us);
    if (now_us - m->c1_t0 >= RU_MSC_TIMEOUT_US && m->mb.cancel_seq != m->c1_seq) {
        if (cancel(m)) {
            if (m->mb.rsp_seq == m->c1_seq)
                return answered(m, buf, now_us);
            return timed_out(m);
        }
        /* core 0 is inside the backend: its answer comes (cancel_seq stays set; the answer is taken as it comes) */
    }
    m->st.defers++;
    return 0;
}

static int32_t xfer(ru_msc_t *m, uint8_t op, uint32_t lba, uint32_t offset, void *buf, uint32_t bytes,
                    uint32_t now_us)
{
    int32_t r = xfer_once(m, op, lba, offset, buf, bytes, now_us);
    if (r == C1_REPOST)
        r = xfer_once(m, op, lba, offset, buf, bytes, now_us);
    return r == C1_REPOST ? 0 : r;
}

int32_t ru_msc_read(ru_msc_t *m, uint32_t lba, uint32_t offset, void *buf, uint32_t bytes, uint32_t now_us)
{
    return xfer(m, RU_MSC_OP_READ, lba, offset, buf, bytes, now_us);
}

int32_t ru_msc_write(ru_msc_t *m, uint32_t lba, uint32_t offset, uint8_t *buf, uint32_t bytes, uint32_t now_us)
{
    return xfer(m, RU_MSC_OP_WRITE, lba, offset, buf, bytes, now_us);
}
