/* usb_export.h - hand-over of drive B: or C: to the PC as a USB drive (U5 task 4; design decisions: re-enumeration at
 * the start, B: served from a PSRAM copy). Pure core state machine on core 0, no SDK, host-tested
 * (test/unit/test_usb_export.c). Exactly one drive at a time; every export ends with a cold restart of the machine.
 *
 *   OFF --begin(B|C)--> PREPARE --> REENUM --> WAIT_HOST --mount--> EXPORTED --Esc--> CONFIRM --N/Esc--> EXPORTED
 *                                                 |                  |   ^                |Y
 *                                                 |Esc               |   +-- suspend/resume: text only
 *                                                 v                  v eject / unmount   v
 *                                               SAVING <-------------+-------------------+
 *                                                 |  ok                    error
 *                                                 v                          v
 *                                              RESTART <--- 2 s --------- FAILED
 *   (eject / unmount are also taken in WAIT_HOST and CONFIRM; Esc is also taken in PREPARE and REENUM (-> SAVING); an
 *    error in PREPARE goes through SAVING's clean-up to FAILED as well - no export without the restart. A sync that
 *    cannot end - a stuck erase, hdd_cache's "stuck" - fails with HDD_CACHE_ERR_CTRL.)
 *
 * PREPARE (machine stopped in the setup): sync C: and B: (hdd_cache_sync_request each tick until hdd_cache_unsynced
 *   is false; the platform's main loop ticks the caches as always; a pass that ends with an error fails the export).
 *   B: only: the release hook (write back + invalidate the guest-memory cache_t over the buffer area, so no old guest
 *   line is ever written over the copy and no stale line survives), then the copy of the 720 KB image through B:'s
 *   cache into the buffer (one 4 KB home per tick). Then ru_msc_attach (no UNIT ATTENTION: a fresh enumeration).
 * REENUM: core 1 does tud_disconnect, ru_msc_reenum_apply, tud_connect; done when ru_msc_attached. The event
 *   counters of usb_msc are taken as the baseline right before ru_msc_attach (nothing from the old connection counts;
 *   a mount before core 0 sees the ack is not lost).
 * WAIT_HOST: medium present, the PC has not configured the device yet ("Connect the Zero's USB-C port to the PC").
 * EXPORTED: the PC configured the device; jobs run through the mailbox: B: against the buffer (dirty map per 4 KB
 *   home, no flash access, so no flash_safe_execute and no core-1 stop during the export), C: against hdd_cache
 *   (HDD_CACHE_RETRY handled by usb_msc; the main loop keeps syncing C: in steps).
 * SAVING: ru_msc_detach first (an open job is answered "aborted"), then
 *   B: the changed homes from the buffer into the flash through hdd_nor (put_begin + one hdd_nor_step per tick, the
 *      journal guarantee "every 4 KB sector old or new"); a failed home is remembered and the others go on; then
 *      hdd_cache_invalidate of B:'s cache (the write-back bypassed it) and the buffer is cleared (00h, one home
 *      per tick - no file data left in guest memory), then the release hook once more (insurance);
 *   C: the sync as in PREPARE, then hdd_cache_flush (safety, returns the final error).
 * FAILED: "Saving B: failed (error XXh)" for RU_USBX_FAIL_SHOW_US, then RESTART.
 * RESTART: ru_usbx_restart_due; the platform runs its cold restart (as Ctrl+] b: flush C: and B:, POST) and calls
 *   ru_usbx_end (-> OFF).
 * Suspend of the bus: before the PC mounted the drive, and for less than RU_USBX_SUSPEND_END_US after it, only the
 *   text changes ("(PC suspended)"); a longer suspend after a mount ends the hand-over like an eject (the
 *   Windows Explorer eject of some drive letters only suspends the bus). Resume within the limit = nothing happened.
 *
 * Platform duties: call ru_msc_service and ru_usbx_tick once per main-loop round; do not tick B:'s cache
 * while ru_usbx_b_frozen (any export from the end of PREPARE's syncs on, for B: until the end of the write-back - its
 * tick would step the write-back job of hdd_nor, and its pre-erases park core 1 with flash_safe_execute while the PC
 * is connected); no guest-memory cache_t access to the buffer area (guest RU_USBX_B_BUF_GUEST + 720 KB) from the
 * first release_guest until RESTART - the buffer hooks address the PSRAM directly; LED "unsaved" also while
 * ru_usbx_unsynced; keys of the status page through ru_usbx_key. */
#ifndef RP2ATU_USB_EXPORT_H
#define RP2ATU_USB_EXPORT_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/bdrive.h"
#include "rp2atu/hdd_cache.h"
#include "rp2atu/usb_msc.h"

#define RU_USBX_B_SECTORS 1440u                      /* 720 KB */
#define RU_USBX_B_HOMES (RU_USBX_B_SECTORS / 8u)     /* 180 homes of 4 KB */
/* the size the B: LUN reports (READ CAPACITY and - through TinyUSB, which builds it from the
 * same callback - READ FORMAT CAPACITIES). Windows' usbstor classifies a removable LUN with a floppy format capacity
 * (1440 x 512 = 720 KB, 2880, ...) as USBSTOR\SFloppy (sfloppy.sys): Explorer then offers no eject at all. 1448 is no
 * floppy format: the LUN becomes a normal removable disk with an eject (START STOP UNIT). The FAT12 volume keeps its
 * 1440 sectors (BPB); the padding LBAs 1440-1447 read as zeros; writes there are accepted and discarded when the data
 * are all zero (a whole-LUN image backup, e.g. Win32 Disk Imager, can be written back) and refused with
 * 05h/21h otherwise (nothing of such a piece is written - a "format" of the whole LUN by the PC fails instead of making a
 * volume DOS's 80/2/9 geometry cannot hold). */
#define RU_USBX_B_LUN_SECTORS 1448u
#define RU_USBX_B_BUF_GUEST 0x100000u                /* suggested buffer: guest memory from 1 MB (paused guest) */
#define RU_USBX_FAIL_SHOW_US 2000000u
/* Seen on the board with Windows 11: Explorer's "Eject" on a drive letter like B: may send no START STOP UNIT at all -
 * Windows removes the volume and only suspends the bus. A suspend that lasts this long after the PC mounted the drive
 * in this export ends the hand-over like an eject. */
#define RU_USBX_SUSPEND_END_US 2000000u

/* why the hand-over ended (ru_usbx_status_t.end_reason) */
#define RU_USBX_END_NONE 0u
#define RU_USBX_END_EJECT 1u     /* START STOP UNIT with eject */
#define RU_USBX_END_UNMOUNT 2u   /* the device was unconfigured (tud_umount_cb) */
#define RU_USBX_END_SUSPEND 3u   /* suspended >= RU_USBX_SUSPEND_END_US after a mount */
#define RU_USBX_END_ESC 4u       /* Esc (without host) or Esc + Y */

/* states */
#define RU_USBX_OFF 0u
#define RU_USBX_PREPARE 1u
#define RU_USBX_REENUM 2u
#define RU_USBX_WAIT_HOST 3u
#define RU_USBX_EXPORTED 4u
#define RU_USBX_CONFIRM 5u
#define RU_USBX_SAVING 6u
#define RU_USBX_FAILED 7u
#define RU_USBX_RESTART 8u

/* keys */
#define RU_USBX_KEY_ESC 1u
#define RU_USBX_KEY_YES 2u
#define RU_USBX_KEY_NO 3u

/* the B: buffer (board: PSRAM, guest RU_USBX_B_BUF_GUEST, core 0; host: RAM); off/len in bytes */
typedef struct {
    void (*read)(void *ctx, uint32_t off, uint8_t *buf, uint32_t len);
    void (*write)(void *ctx, uint32_t off, const uint8_t *buf, uint32_t len);
    void (*release_guest)(void *ctx); /* optional: write back + invalidate the guest-memory cache over the buffer */
    void *ctx;
} ru_usbx_mem_t;

typedef struct {
    uint8_t state;
    char drive;            /* 'B' / 'C', 0 when OFF */
    char text[72];         /* the status line */
    const char *keys;      /* the key line ("" none) */
    uint32_t left;         /* PREPARE/SAVING: blocks (4 KB) left */
    uint32_t kb_read, kb_written; /* by the PC */
    bool suspended;
    int err;               /* FAILED: the error */
    uint8_t end_reason;    /* RU_USBX_END_* (SAVING and later) */
} ru_usbx_status_t;

typedef struct {
    ru_msc_t *msc;
    hdd_cache_t *c;        /* C: (NULL: none) */
    bdrive_t *b;           /* B: (NULL: none) */
    ru_usbx_mem_t mem;
    uint8_t state;
    char drive;
    uint8_t phase;         /* step inside PREPARE / SAVING */
    uint64_t now, t_state;
    uint32_t pos;          /* home index of the copy / write-back / clear */
    uint32_t passes0;      /* hdd_cache st.passes at the start of a sync phase */
    int err;               /* first error (FAILED) ... */
    char err_drive;        /* ... of this drive */
    uint32_t rd0, wr0;     /* usb_msc sector counters at the start */
    bool copied;           /* B: the buffer holds data (clear it) */
    bool attached;         /* ru_msc_attach done (detach at the end) */
    bool host_seen;        /* a mount since REENUM */
    uint32_t base_mounts, base_umounts, base_ejects;
    uint64_t susp_since;   /* the suspend seen since (0 = not suspended) */
    uint8_t end_reason;    /* RU_USBX_END_* */
    uint8_t dirty[(RU_USBX_B_HOMES + 7u) / 8u];
    ru_msc_backend_t be;
    uint8_t sec[512];
} ru_usbx_t;

void ru_usbx_init(ru_usbx_t *x, ru_msc_t *msc, hdd_cache_t *c, bdrive_t *b, const ru_usbx_mem_t *mem);
/* drive 'B' / 'C' may be exported now (setup: the action is visible) */
bool ru_usbx_available(const ru_usbx_t *x, char drive);
/* start (OFF only, drive available); false = refused */
bool ru_usbx_begin(ru_usbx_t *x, char drive, uint64_t now_us);
/* once per main-loop round (after ru_msc_service) */
void ru_usbx_tick(ru_usbx_t *x, uint64_t now_us);
void ru_usbx_key(ru_usbx_t *x, unsigned key);
void ru_usbx_status(const ru_usbx_t *x, ru_usbx_status_t *st);
bool ru_usbx_active(const ru_usbx_t *x);
bool ru_usbx_restart_due(const ru_usbx_t *x);
/* the platform ran the restart: OFF */
void ru_usbx_end(ru_usbx_t *x);
/* B:'s cache must not be ticked (see above; also during a C: export) */
bool ru_usbx_b_frozen(const ru_usbx_t *x);
/* B: data in the buffer not yet in the flash (LED "unsaved") */
bool ru_usbx_unsynced(const ru_usbx_t *x);

#endif
