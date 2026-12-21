/* usb_msc.h - SCSI semantics of the one USB mass storage LUN and the mailbox core 1 -> core 0 (U5 task 4;
 * design decisions: re-enumeration at the export start, B: served from a PSRAM copy). Pure core C, no SDK,
 * host-tested (test/unit/test_usb_msc.c). The
 * TinyUSB callbacks (src/hw/usb_msc_glue.c) are thin wrappers around the core-1 functions below; core 0 calls
 * ru_msc_service once per main-loop round. Sense bookkeeping: msc_sense.h (TinyUSB 0.18 forces 02h/3Ah/00h after a
 * failed READ10/WRITE10; the glue patches the recorded sense into REQUEST SENSE with ru_msc_request_sense).
 *
 * Ownership (one writer per field, the U1 core rules): core 1 writes the medium state (sectors/writable/attention),
 * the sense, the event counters, the mailbox request (op/lba/count/buf, req_seq, cancel_seq) and its statistics;
 * core 0 writes the staged medium + attach/detach requests, the backend, the mailbox answer (status, rsp_seq,
 * busy_seq) and its statistics. Drive and guest state are touched only by core 0 (inside the backend).
 *
 * Medium:
 *   - ABSENT (sectors == 0, the state outside an export): TEST UNIT READY 02h/3Ah/00h, READ CAPACITY fails, READ10/
 *     WRITE10 02h/3Ah/00h.
 *   - core 0 ru_msc_attach stages a backend (sectors, writable) and raises an attach request; core 1 applies it with
 *     ru_msc_reenum_apply between tud_disconnect and tud_connect (Windows takes a medium that is there at
 *     enumeration, not a runtime change). With attention = true the first TEST UNIT READY / READ10 / WRITE10 after
 *     the apply fails once with 06h/28h/00h (for a platform that attaches without re-enumeration; usb_export uses
 *     false - a fresh enumeration needs no UNIT ATTENTION, the probe that mounted had none).
 *   - START STOP UNIT with LoEj = 1 and Start = 0 (eject at the PC): ABSENT at once (Windows would mount it again at its
 *     next poll) and the eject counter + 1 for core 0. START / STOP without eject, PREVENT ALLOW MEDIUM REMOVAL:
 *     accepted, no lock (Esc stays possible).
 *   - core 0 ru_msc_detach (Esc, unmount, the eject seen): core 0 serves no further job (an open one is answered
 *     "aborted" without touching the buffer); core 1 drops the medium at its next callback or ru_msc_poll. No
 *     re-enumeration at the end ("medium -> none" works). A detach also clears the staged medium:
 *     an attach that core 1 had not applied yet (Esc while the re-enumeration is pending) never brings a medium - the
 *     apply runs the detach after it, and ru_msc_poll completes such an attach without a re-enumeration.
 *
 * Mailbox (one job at a time) with its own 4 KB job buffer: TinyUSB's endpoint buffer also
 * carries CBW, CSW and the built-in SCSI replies, and a bus/BOT reset makes TinyUSB reuse it at once - so core 0 never
 * touches it. Core 1 copies WRITE data into ru_msc_t.job before posting and READ data out of it when the answer is
 * taken (about 10-20 us per 4 KB at 252 MHz).
 *   core 1 (READ10/WRITE10 callback): op, lba, count (1..8 sectors), buf = job; barrier; req_seq + 1; notify (SEV).
 *   core 0 (ru_msc_service): req_seq != rsp_seq -> busy_seq = seq; barrier; cancel_seq == seq? -> answer
 *     "cancelled" untouched; else run the backend; HDD_CACHE_RETRY (C: cache full / dirty cap) -> busy_seq = 0, the
 *     retry hook (C: one hdd_cache_tick) and NO answer - the job stays open and is tried again at the next service
 *     (core 0 never loops on it; the main loop keeps ticking the cache); else status; barrier; rsp_seq = seq;
 *     busy_seq = 0; notify.
 *   core 1 never blocks long either: TinyUSB 0.18 lets READ10/WRITE10 defer - a return of 0 means "not ready": the
 *     driver queues a transfer-complete event for the same endpoint (read: dcd_event_xfer_complete with 0 bytes;
 *     write: "consumed 0 of n bytes", the data stays in the endpoint buffer) and calls the callback again with the
 *     same lba/offset/buffer from the same tud_task (other queued events - control requests - are processed in
 *     between, FIFO). So a callback posts the job and returns 0 until rsp_seq arrives; each call runs the optional wait
 *     hook once (board: a bounded WFE, woken by core 0's SEV; host: core 0's ru_msc_service). Note: tud_task does not
 *     return while a job is open, so the core-1 loop (terminal output) pauses as with a waiting callback.
 *   Time-out: RU_MSC_TIMEOUT_US after the first call of a command (also while waiting for an older job to be
 *     answered) core 1 cancels: cancel_seq = seq; barrier; rsp_seq == seq -> take the answer; busy_seq == seq ->
 *     core 0 is inside the backend, keep waiting (bounded by the backend); else the job is cancelled for good (core 0
 *     sees cancel_seq before it would start) -> -1 with 04h/44h/00h and the time-out counter. The Dekker-style pair
 *     busy_seq/cancel_seq (each side writes its flag, barrier, reads the other's) guarantees that core 0 never touches
 *     the job buffer after core 1 gave the command up (a new job is posted only after the old one is answered).
 *   A callback for another command while a job is open (TinyUSB moved on: bus reset / BOT reset) cancels the old one
 *     the same way first. A callback with the same lba/bytes/buffer after such a reset (the host retries the command)
 *     takes the old job's answer: READ copies the job buffer out (the endpoint buffer's own content does not matter);
 *     WRITE compares the endpoint buffer with the job buffer and posts again if the data differ.
 *   Status: 0 ok; BLOCKDEV_ERR_WRITE_PROTECTED (03h) -> 07h/27h/00h; any other code -> 03h/11h/00h (read) or
 *     03h/0Ch/00h (write); aborted (detach) -> 02h/3Ah/00h; cancelled -> 04h/44h/00h.
 */
#ifndef RP2ATU_USB_MSC_H
#define RP2ATU_USB_MSC_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/hdd_cache.h"
#include "rp2atu/msc_sense.h"

#define RU_MSC_MAX_BYTES 4096u          /* one job = TinyUSB's endpoint buffer size (CFG_TUD_MSC_EP_BUFSIZE) */
#define RU_MSC_TIMEOUT_US 5000000u      /* core 0 must answer a command within 5 s */

#define RU_MSC_OP_READ 1u
#define RU_MSC_OP_WRITE 2u

#define RU_MSC_ST_ABORTED (-1)          /* mailbox status: detached, not run */
#define RU_MSC_ST_CANCELLED (-2)        /* ... core 1 gave the job up (time-out) */

/* USB device events (core 1, from tud_mount_cb etc.) */
#define RU_MSC_EV_MOUNT 1u
#define RU_MSC_EV_UMOUNT 2u
#define RU_MSC_EV_SUSPEND 3u
#define RU_MSC_EV_RESUME 4u

/* The drive behind the LUN (core 0 only). read/write: DOS sectors, 0 or an INT 13h-style status (blockdev.h,
 * hdd_cache.h); write may return HDD_CACHE_RETRY. retry_tick(tick_ctx) (optional): called once per refused attempt. */
typedef struct {
    int (*read)(void *ctx, uint32_t lba, uint32_t n, uint8_t *buf);
    int (*write)(void *ctx, uint32_t lba, uint32_t n, const uint8_t *buf);
    void (*retry_tick)(void *ctx);
    void *ctx;
    uint32_t sectors;   /* medium size in 512-byte sectors */
    bool writable;
    void *tick_ctx;     /* for retry_tick */
} ru_msc_backend_t;

typedef struct {
    /* core 1 */
    volatile uint32_t req_seq;
    volatile uint32_t cancel_seq;
    volatile uint8_t op;
    volatile uint32_t lba, count;
    uint8_t *volatile buf;
    /* core 0 */
    volatile uint32_t rsp_seq;
    volatile uint32_t busy_seq;      /* core 0 is running this job (0 = none) */
    volatile int status;
} ru_msc_mbox_t;

typedef struct {
    /* core 1 */
    uint32_t cmds_read, cmds_write;   /* READ10/WRITE10 pieces completed (<= 4 KB each) */
    uint32_t sectors_read, sectors_written;
    uint32_t attentions;              /* UNIT ATTENTIONs reported */
    uint32_t errors;                  /* failed data callbacks (all causes) */
    uint32_t range_errors;
    uint32_t timeouts;                /* commands given up after RU_MSC_TIMEOUT_US (04h/44h) */
    uint32_t defers;                  /* callbacks answered 0 ("not ready") */
    uint32_t superseded;              /* open jobs cancelled because TinyUSB moved on */
    uint32_t job_us_max;              /* longest command (first call to completion) */
    /* core 0 */
    uint32_t jobs;                    /* jobs answered (any status) */
    uint32_t retries;                 /* backend attempts refused with HDD_CACHE_RETRY */
    uint32_t aborted, cancelled;
} ru_msc_stats_t;

typedef struct {
    ru_msc_mbox_t mb;
    /* core 0 -> core 1 control */
    volatile uint32_t attach_req, detach_req;
    volatile uint32_t staged_sectors;
    volatile bool staged_writable, staged_attention;
    /* core 1: applied control, medium, events */
    volatile uint32_t attach_ack, detach_ack;
    volatile uint32_t sectors;        /* 0 = no medium */
    volatile bool writable;
    bool attention;
    volatile uint32_t mounts, umounts, ejects; /* event counters for core 0 (usb_export) */
    volatile bool suspended;
    ru_msc_sense_t sense;
    /* core 1: the command in work */
    uint8_t c1_state;                 /* 0 idle, 1 waiting to post (an older job open), 2 posted */
    uint8_t c1_op;
    uint32_t c1_lba, c1_off, c1_bytes, c1_seq, c1_t0;
    void *c1_buf;
    /* core 0 */
    const ru_msc_backend_t *be;
    bool serving;
    /* hooks: notify = the other core may wait (board __sev), wait = nothing to do until it answers (board bounded
     * WFE; host tests: run core 0's ru_msc_service) */
    void (*notify)(void *ctx);
    void (*wait)(void *ctx);
    void *hook_ctx;
    volatile ru_msc_stats_t st;       /* read across cores (status page): volatile */
    _Alignas(4) uint8_t job[RU_MSC_MAX_BYTES]; /* the job buffer: core 1 fills/reads it outside a job, core 0 inside */
} ru_msc_t;

void ru_msc_init(ru_msc_t *m);
void ru_msc_set_hooks(ru_msc_t *m, void (*notify)(void *ctx), void (*wait)(void *ctx), void *ctx);

/* ---- core 0 ---- */
/* Stages the medium (be kept by the caller until the detach) and requests the re-enumeration; serving starts. */
void ru_msc_attach(ru_msc_t *m, const ru_msc_backend_t *be, bool attention);
/* core 1 applied the last attach request */
bool ru_msc_attached(const ru_msc_t *m);
/* Ends serving (an open job is answered "aborted"), core 1 drops the medium. */
void ru_msc_detach(ru_msc_t *m);
/* One mailbox job (at most one backend call). true = something was done. */
bool ru_msc_service(ru_msc_t *m);
/* the C: backend over the sector cache (retry_tick: optional, e.g. one hdd_cache_tick) */
void ru_msc_backend_cache(ru_msc_backend_t *be, hdd_cache_t *hc, void (*retry_tick)(void *ctx), void *tick_ctx);

/* ---- core 1 (TinyUSB callbacks, thread mode inside tud_task) ---- */
/* INQUIRY: vendor "RP2ATU", product "RP2AT-UART drive" (constant), revision = last 4 characters of
 * build_id; all space padded. */
void ru_msc_inquiry(uint8_t vendor[8], uint8_t product[16], uint8_t rev[4], const char *build_id);
/* TEST UNIT READY: false with the sense in key, asc, ascq (the glue passes it to tud_msc_set_sense). */
bool ru_msc_test_unit_ready(ru_msc_t *m, uint8_t *key, uint8_t *asc, uint8_t *ascq);
/* READ CAPACITY / READ FORMAT CAPACITIES: false (0 / 0) without a medium. */
bool ru_msc_capacity(ru_msc_t *m, uint32_t *count, uint16_t *size);
bool ru_msc_start_stop(ru_msc_t *m, bool start, bool load_eject);
bool ru_msc_prevent(ru_msc_t *m, bool prevent);
/* SYNCHRONIZE CACHE(10) (35h, Windows sends it before the eject; TinyUSB passes it to tud_msc_scsi_cb): success with a
 * medium (no write cache on the device side - every WRITE10 was answered after core 0 took the data), 02h/3Ah/00h
 * without one. */
bool ru_msc_sync_cache(ru_msc_t *m);
/* MODE SENSE WP bit and TinyUSB's WRITE10 gate (07h/27h/00h); true without a medium (WRITE10 then fails 02h/3Ah). */
bool ru_msc_is_writable(ru_msc_t *m);
/* READ10/WRITE10 piece: bytes (> 0), 0 = not ready (TinyUSB calls again), -1 = failed (sense recorded). */
int32_t ru_msc_read(ru_msc_t *m, uint32_t lba, uint32_t offset, void *buf, uint32_t bytes, uint32_t now_us);
int32_t ru_msc_write(ru_msc_t *m, uint32_t lba, uint32_t offset, uint8_t *buf, uint32_t bytes, uint32_t now_us);
/* REQUEST SENSE hook (tud_msc_request_sense_cb): patches the recorded sense in; true if patched. */
bool ru_msc_request_sense(ru_msc_t *m, uint8_t *buf, uint32_t len);
void ru_msc_usb_event(ru_msc_t *m, unsigned ev);
/* core-1 loop: applies a detach; true = an attach waits for the re-enumeration (tud_disconnect, ru_msc_reenum_apply,
 * tud_connect). */
bool ru_msc_poll(ru_msc_t *m);
/* the staged medium becomes the LUN's medium (core 1, while disconnected) */
void ru_msc_reenum_apply(ru_msc_t *m);

#endif
