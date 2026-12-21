/* usb_export.c - hand-over of B: or C: to the PC as a USB drive; see usb_export.h. */
#include "rp2atu/usb_export.h"

#include <stdio.h>
#include <string.h>

#include "rp2atu/blockdev.h"

#define HOME_BYTES HDD_NOR_SECTOR /* 4 KB */
#define SPH HDD_NOR_DOS_PER_HOME  /* 8 DOS sectors per home */

/* phases of PREPARE */
#define P_SYNC_C 0u
#define P_SYNC_B 1u
#define P_RELEASE 2u
#define P_COPY 3u
/* phases of SAVING */
#define S_WB 10u     /* B: changed homes -> flash */
#define S_CLEAR 11u  /* B: buffer -> 00h */
#define S_SYNC 12u   /* C: cache sync in steps */
#define S_FLUSH 13u  /* C: final hdd_cache_flush */

static const uint8_t zero[512];

void ru_usbx_init(ru_usbx_t *x, ru_msc_t *msc, hdd_cache_t *c, bdrive_t *b, const ru_usbx_mem_t *mem)
{
    memset(x, 0, sizeof *x);
    x->msc = msc;
    x->c = c;
    x->b = b;
    if (mem)
        x->mem = *mem;
}

static bool c_ok(const ru_usbx_t *x)
{
    uint32_t sectors;
    bool writable;
    return hdd_cache_medium(x->c, &sectors, &writable) && writable;
}

static bool b_ok(const ru_usbx_t *x)
{
    return bdrive_ready(x->b) && x->mem.read != NULL && x->mem.write != NULL;
}

bool ru_usbx_available(const ru_usbx_t *x, char drive)
{
    if (x->state != RU_USBX_OFF)
        return false;
    if (drive == 'B')
        return b_ok(x);
    if (drive == 'C')
        return c_ok(x);
    return false;
}

static void enter(ru_usbx_t *x, uint8_t state, uint8_t phase)
{
    x->state = state;
    x->phase = phase;
    x->t_state = x->now;
    x->pos = 0;
}

/* a sync phase of one cache: starts counting its passes */
static void sync_phase(ru_usbx_t *x, uint8_t state, uint8_t phase, hdd_cache_t *hc)
{
    enter(x, state, phase);
    hdd_cache_sync_t s = {0};
    if (hc != NULL)
        hdd_cache_sync_state(hc, &s);
    x->passes0 = s.passes;
}

bool ru_usbx_begin(ru_usbx_t *x, char drive, uint64_t now_us)
{
    if (!ru_usbx_available(x, drive))
        return false;
    x->now = now_us;
    x->drive = drive;
    x->err = 0;
    x->err_drive = 0;
    x->copied = false;
    x->attached = false;
    x->host_seen = false;
    x->susp_since = 0u;
    x->end_reason = RU_USBX_END_NONE;
    memset(x->dirty, 0, sizeof x->dirty);
    x->rd0 = x->msc->st.sectors_read;
    x->wr0 = x->msc->st.sectors_written;
    sync_phase(x, RU_USBX_PREPARE, P_SYNC_C, x->c);
    return true;
}

/* ---- the B: buffer as the LUN's backend (core 0, ru_msc_service) ---- */

static int buf_read(void *ctx, uint32_t lba, uint32_t n, uint8_t *buf)
{
    ru_usbx_t *x = ctx;
    if (lba >= RU_USBX_B_LUN_SECTORS || n > RU_USBX_B_LUN_SECTORS - lba)
        return BLOCKDEV_ERR_SECTOR_NOT_FOUND;
    /* the part inside the volume from the buffer, the padding beyond it as zeros */
    const uint32_t in = lba >= RU_USBX_B_SECTORS ? 0u : (n < RU_USBX_B_SECTORS - lba ? n : RU_USBX_B_SECTORS - lba);
    if (in != 0u)
        x->mem.read(x->mem.ctx, lba * 512u, buf, in * 512u);
    if (in < n)
        memset(buf + in * 512u, 0, (n - in) * 512u);
    return 0;
}

static int buf_write(void *ctx, uint32_t lba, uint32_t n, const uint8_t *buf)
{
    ru_usbx_t *x = ctx;
    if (lba >= RU_USBX_B_LUN_SECTORS || n > RU_USBX_B_LUN_SECTORS - lba)
        return BLOCKDEV_ERR_SECTOR_NOT_FOUND;
    /* the padding LBAs 1440-1447 (design decision): all-zero data are accepted and discarded (a whole-LUN
     * image backup can be written back), anything else is refused with 05h/21h before any of the piece is written */
    const uint32_t in = lba >= RU_USBX_B_SECTORS ? 0u : (n < RU_USBX_B_SECTORS - lba ? n : RU_USBX_B_SECTORS - lba);
    for (uint32_t i = in * 512u; i < n * 512u; i++)
        if (buf[i] != 0u)
            return BLOCKDEV_ERR_SECTOR_NOT_FOUND;
    n = in;
    if (n == 0u)
        return 0;
    x->mem.write(x->mem.ctx, lba * 512u, buf, n * 512u);
    for (uint32_t h = lba / SPH; h <= (lba + n - 1u) / SPH; h++)
        x->dirty[h / 8u] |= (uint8_t)(1u << (h % 8u));
    return 0;
}

static void c_retry_tick(void *ctx)
{
    ru_usbx_t *x = ctx;
    hdd_cache_tick(x->c, x->now);
}

static void attach(ru_usbx_t *x)
{
    if (x->drive == 'B') {
        memset(&x->be, 0, sizeof x->be);
        x->be.read = buf_read;
        x->be.write = buf_write;
        x->be.ctx = x;
        x->be.sectors = RU_USBX_B_LUN_SECTORS; /* no floppy capacity (Windows SFloppy, no eject) */
        x->be.writable = true;
    } else {
        ru_msc_backend_cache(&x->be, x->c, c_retry_tick, x);
    }
    /* the event baseline before the request: the old connection produces no new mount, so every mount
     * from here on belongs to the new enumeration, even one that comes before core 0 sees the ack */
    x->base_mounts = x->msc->mounts;
    x->base_umounts = x->msc->umounts;
    x->base_ejects = x->msc->ejects;
    x->host_seen = false;
    /* a fresh enumeration follows: the medium is there from the start, no UNIT ATTENTION */
    ru_msc_attach(x->msc, &x->be, false);
    x->attached = true;
    enter(x, RU_USBX_REENUM, 0);
}

static uint32_t dirty_count(const ru_usbx_t *x)
{
    uint32_t n = 0;
    for (uint32_t h = 0; h < RU_USBX_B_HOMES; h++)
        n += (x->dirty[h / 8u] >> (h % 8u)) & 1u;
    return n;
}

static void start_saving(ru_usbx_t *x)
{
    if (x->attached)
        ru_msc_detach(x->msc); /* an open job is answered "aborted"; core 1 drops the medium */
    x->attached = false;
    if (x->drive == 'B')
        /* nothing copied (a sync failed before): never invalidate B:'s cache - it may hold the unsaved lines */
        enter(x, RU_USBX_SAVING, x->copied ? S_WB : S_CLEAR);
    else if (x->err != 0) /* C: failed in PREPARE: nothing to save */
        enter(x, RU_USBX_SAVING, S_FLUSH + 1u);
    else
        sync_phase(x, RU_USBX_SAVING, S_SYNC, x->c);
}

static void fail(ru_usbx_t *x, char drive, int err)
{
    if (x->err == 0) {
        x->err = err;
        x->err_drive = drive;
    }
}

/* one tick of a cache sync phase: true = done (clean or failed) */
static bool sync_tick(ru_usbx_t *x, hdd_cache_t *hc, char drive)
{
    if (hc == NULL)
        return true;
    hdd_cache_sync_t s;
    hdd_cache_sync_state(hc, &s);
    if (!s.unsynced)
        return true;
    if (s.stuck) { /* an erase that never ends - no pass will complete */
        fail(x, drive, HDD_CACHE_ERR_CTRL);
        return true;
    }
    if (s.passes != x->passes0 && s.last_err != 0) {
        fail(x, drive, s.last_err);
        return true;
    }
    hdd_cache_sync_request(hc); /* the main loop's hdd_cache_tick does the work */
    return false;
}

static void tick_prepare(ru_usbx_t *x)
{
    switch (x->phase) {
    case P_SYNC_C:
        if (sync_tick(x, x->c, 'C'))
            sync_phase(x, RU_USBX_PREPARE, P_SYNC_B, x->b != NULL ? &x->b->hc : NULL);
        break;
    case P_SYNC_B:
        if (sync_tick(x, bdrive_ready(x->b) ? &x->b->hc : NULL, 'B'))
            enter(x, RU_USBX_PREPARE, x->drive == 'B' ? P_RELEASE : P_COPY);
        break;
    case P_RELEASE:
        if (x->mem.release_guest)
            x->mem.release_guest(x->mem.ctx);
        x->copied = true;
        enter(x, RU_USBX_PREPARE, P_COPY);
        break;
    case P_COPY:
        if (x->drive != 'B' || x->pos >= RU_USBX_B_HOMES) {
            attach(x);
            break;
        }
        for (uint32_t k = 0; k < SPH; k++) {
            uint32_t lba = x->pos * SPH + k;
            int r = hdd_cache_read(&x->b->hc, lba, 1u, x->sec);
            if (r != 0) {
                fail(x, 'B', r);
                return;
            }
            x->mem.write(x->mem.ctx, lba * 512u, x->sec, 512u);
        }
        x->pos++;
        break;
    default:
        break;
    }
    if (x->err != 0)
        start_saving(x);
}

static void tick_saving(ru_usbx_t *x)
{
    switch (x->phase) {
    case S_WB: {
        hdd_nor_t *hn = &x->b->hn;
        if (hdd_nor_busy(hn)) {
            int r = hdd_nor_step(hn);
            if (r != HDD_NOR_OK)
                fail(x, 'B', r); /* the job ended; the other homes go on */
            return;
        }
        while (x->pos < RU_USBX_B_HOMES && !((x->dirty[x->pos / 8u] >> (x->pos % 8u)) & 1u))
            x->pos++;
        if (x->pos < RU_USBX_B_HOMES) {
            uint32_t h = x->pos;
            x->dirty[h / 8u] &= (uint8_t)~(1u << (h % 8u));
            uint8_t *buf = hdd_nor_put_buf(hn);
            x->mem.read(x->mem.ctx, h * HOME_BYTES, buf, HOME_BYTES);
            int r = hdd_nor_put_begin(hn, h, buf);
            if (r != HDD_NOR_OK)
                fail(x, 'B', r);
            x->pos++;
            return;
        }
        /* the write-back bypassed B:'s cache */
        hdd_cache_invalidate(&x->b->hc);
        enter(x, RU_USBX_SAVING, S_CLEAR);
        return;
    }
    case S_CLEAR:
        if (x->copied && x->pos < RU_USBX_B_HOMES) {
            for (uint32_t k = 0; k < SPH; k++)
                x->mem.write(x->mem.ctx, (x->pos * SPH + k) * 512u, zero, 512u);
            x->pos++;
            return;
        }
        if (x->copied && x->mem.release_guest) /* insurance against a guest-cache line read meanwhile */
            x->mem.release_guest(x->mem.ctx);
        x->copied = false;
        break;
    case S_SYNC:
        if (!sync_tick(x, x->c, 'C'))
            return;
        enter(x, RU_USBX_SAVING, S_FLUSH);
        return;
    case S_FLUSH: {
        int r = hdd_cache_flush(x->c); /* safety: nothing left after S_SYNC */
        if (r != 0)
            fail(x, 'C', r);
        break;
    }
    default:
        break;
    }
    if (x->err != 0)
        enter(x, RU_USBX_FAILED, 0);
    else
        enter(x, RU_USBX_RESTART, 0);
}

/* USB events of core 1 (counters of usb_msc) in WAIT_HOST / EXPORTED / CONFIRM */
static void events(ru_usbx_t *x)
{
    ru_msc_t *m = x->msc;
    uint32_t mo = m->mounts, um = m->umounts, ej = m->ejects;
    bool mounted = mo != x->base_mounts, umounted = um != x->base_umounts, ejected = ej != x->base_ejects;
    x->base_mounts = mo;
    x->base_umounts = um;
    x->base_ejects = ej;
    if (mounted)
        x->host_seen = true;
    if (ejected || (umounted && x->host_seen)) {
        x->end_reason = ejected ? RU_USBX_END_EJECT : RU_USBX_END_UNMOUNT;
        start_saving(x);
        return;
    }
    /* a lasting suspend after the mount = the PC ejected the drive without START STOP UNIT */
    if (x->host_seen && m->suspended) {
        if (x->susp_since == 0u)
            x->susp_since = x->now != 0u ? x->now : 1u;
        else if (x->now - x->susp_since >= RU_USBX_SUSPEND_END_US) {
            x->end_reason = RU_USBX_END_SUSPEND;
            start_saving(x);
            return;
        }
    } else {
        x->susp_since = 0u;
    }
    if (mounted && x->state == RU_USBX_WAIT_HOST)
        enter(x, RU_USBX_EXPORTED, 0);
}

void ru_usbx_tick(ru_usbx_t *x, uint64_t now_us)
{
    x->now = now_us;
    switch (x->state) {
    case RU_USBX_PREPARE:
        tick_prepare(x);
        break;
    case RU_USBX_REENUM:
        if (ru_msc_attached(x->msc)) {
            enter(x, RU_USBX_WAIT_HOST, 0);
            events(x); /* a mount that came in already (baseline taken in attach) */
        }
        break;
    case RU_USBX_WAIT_HOST:
    case RU_USBX_EXPORTED:
    case RU_USBX_CONFIRM:
        events(x);
        break;
    case RU_USBX_SAVING:
        tick_saving(x);
        break;
    case RU_USBX_FAILED:
        if (now_us - x->t_state >= RU_USBX_FAIL_SHOW_US)
            enter(x, RU_USBX_RESTART, 0);
        break;
    default:
        break;
    }
}

void ru_usbx_key(ru_usbx_t *x, unsigned key)
{
    switch (x->state) {
    case RU_USBX_PREPARE: /* also a way out of a sync that does not end */
    case RU_USBX_REENUM:
    case RU_USBX_WAIT_HOST:
        if (key == RU_USBX_KEY_ESC) {
            x->end_reason = RU_USBX_END_ESC;
            start_saving(x);
        }
        break;
    case RU_USBX_EXPORTED:
        if (key == RU_USBX_KEY_ESC) /* the PC has the medium (an eject would have ended the export) */
            enter(x, RU_USBX_CONFIRM, 0);
        break;
    case RU_USBX_CONFIRM:
        if (key == RU_USBX_KEY_YES) {
            x->end_reason = RU_USBX_END_ESC;
            start_saving(x);
        }
        else if (key == RU_USBX_KEY_NO || key == RU_USBX_KEY_ESC)
            enter(x, RU_USBX_EXPORTED, 0);
        break;
    default:
        break;
    }
}

static uint32_t cache_left(const hdd_cache_t *hc)
{
    if (hc == NULL)
        return 0u;
    hdd_cache_sync_t s;
    hdd_cache_sync_state(hc, &s);
    return s.left;
}

void ru_usbx_status(const ru_usbx_t *x, ru_usbx_status_t *st)
{
    memset(st, 0, sizeof *st);
    st->state = x->state;
    st->drive = x->state != RU_USBX_OFF ? x->drive : 0;
    st->keys = "";
    st->kb_read = (x->msc->st.sectors_read - x->rd0) / 2u;
    st->kb_written = (x->msc->st.sectors_written - x->wr0) / 2u;
    st->suspended = x->msc->suspended;
    st->end_reason = x->end_reason;
    st->err = x->err;
    char d = x->drive;
    switch (x->state) {
    case RU_USBX_PREPARE:
        st->keys = "Esc Disconnect"; /* Esc is taken in PREPARE too */
        if (x->phase == P_SYNC_C || x->phase == P_SYNC_B) {
            const hdd_cache_t *hc = x->phase == P_SYNC_C ? x->c : (x->b != NULL ? &x->b->hc : NULL);
            st->left = cache_left(hc);
            snprintf(st->text, sizeof st->text, "Saving %c: %lu blocks left", x->phase == P_SYNC_C ? 'C' : 'B',
                     (unsigned long)st->left);
        } else {
            st->left = RU_USBX_B_HOMES - x->pos;
            snprintf(st->text, sizeof st->text, "Reading B: %lu blocks left", (unsigned long)st->left);
        }
        break;
    case RU_USBX_REENUM:
        snprintf(st->text, sizeof st->text, "Connecting %c: to USB ...", d);
        st->keys = "Esc Disconnect";
        break;
    case RU_USBX_WAIT_HOST:
        snprintf(st->text, sizeof st->text, "Connect the Zero's USB-C port to the PC");
        st->keys = "Esc Disconnect";
        break;
    case RU_USBX_EXPORTED:
        snprintf(st->text, sizeof st->text, "%c: is connected to the PC%s", d,
                 st->suspended ? " (PC suspended)" : "");
        st->keys = "Esc Disconnect";
        break;
    case RU_USBX_CONFIRM:
        snprintf(st->text, sizeof st->text, "The PC has not ejected %c:. Disconnect anyway? (Y/N)", d);
        st->keys = "Y Disconnect  N Back";
        break;
    case RU_USBX_SAVING:
        if (x->phase == S_WB) {
            st->left = dirty_count(x) + (hdd_nor_busy(&x->b->hn) ? 1u : 0u);
            snprintf(st->text, sizeof st->text, "Saving B: %lu blocks left%s", (unsigned long)st->left,
                     x->end_reason == RU_USBX_END_SUSPEND ? " (PC ejected: suspend)" : "");
        } else if (x->phase == S_CLEAR) {
            st->left = RU_USBX_B_HOMES - x->pos;
            snprintf(st->text, sizeof st->text, "Clearing the buffer");
        } else {
            st->left = cache_left(x->c);
            snprintf(st->text, sizeof st->text, "Saving C: %lu blocks left%s", (unsigned long)st->left,
                     x->end_reason == RU_USBX_END_SUSPEND ? " (PC ejected: suspend)" : "");
        }
        break;
    case RU_USBX_FAILED:
        snprintf(st->text, sizeof st->text, "Saving %c: failed (error %02Xh)", x->err_drive,
                 (unsigned)x->err);
        break;
    case RU_USBX_RESTART:
        snprintf(st->text, sizeof st->text, "Restarting");
        break;
    default:
        break;
    }
}

bool ru_usbx_active(const ru_usbx_t *x)
{
    return x->state != RU_USBX_OFF;
}

bool ru_usbx_restart_due(const ru_usbx_t *x)
{
    return x->state == RU_USBX_RESTART;
}

void ru_usbx_end(ru_usbx_t *x)
{
    x->state = RU_USBX_OFF;
    x->drive = 0;
    x->phase = 0;
}

bool ru_usbx_b_frozen(const ru_usbx_t *x)
{
    switch (x->state) {
    case RU_USBX_PREPARE: /* B: from its copy on; C: B: was synced in P_SYNC_B (no flash stop while the
                           * PC is connected, whichever drive it has) */
        return x->phase >= P_RELEASE;
    case RU_USBX_REENUM:
    case RU_USBX_WAIT_HOST:
    case RU_USBX_EXPORTED:
    case RU_USBX_CONFIRM:
        return true;
    case RU_USBX_SAVING:
        return x->drive == 'B' && x->phase == S_WB;
    default:
        return false;
    }
}

bool ru_usbx_unsynced(const ru_usbx_t *x)
{
    return x->drive == 'B' && x->state != RU_USBX_OFF && x->b != NULL &&
           (dirty_count(x) != 0u || hdd_nor_busy(&x->b->hn));
}
