/* usb_msc_glue.c - TinyUSB device + MSC callbacks of rp2atu / rp2atu_test around the core module usb_msc (U5 task 6);
 * see usb_msc_glue.h. TinyUSB 0.18 notes: READ10/WRITE10 are called with or without a medium; a negative
 * return always ends with sense 02h/3Ah/00h (the driver overwrites the callback's sense) - usb_msc records the real
 * one and tud_msc_request_sense_cb patches it in. TEST UNIT READY / START STOP / READ CAPACITY keep a sense set with
 * tud_msc_set_sense. A return of 0 from READ10/WRITE10 makes the driver call again with the same arguments. */
#include "rp2atu/port/usb_msc_glue.h"

#include <stdbool.h>
#include <string.h>

#include "build_id.h"
#include "hardware/irq.h"
#include "hardware/structs/usb.h"
#include "hardware/sync.h"
#include "pico/time.h"
#include "rp2atu/msc_sense.h"
#include "rp2atu/port/board_wdog.h"
#include "tusb.h"

volatile usb_msc_glue_stats_t usb_msc_glue_stats;
ru_msc_t usb_msc_glue_msc;

#define M (&usb_msc_glue_msc)

static void hook_notify(void *ctx)
{
    (void)ctx;
    __sev();
}

/* core 1 inside a deferred READ10/WRITE10: wait for core 0's SEV, bounded (a lost event costs one period) */
static void hook_wait(void *ctx)
{
    (void)ctx;
    RP2ATU_C1_AT(RU_C1_MSC_WAIT);
    board_wdog_beat(); /* a long job is legitimate waiting, not a hang */
    (void)best_effort_wfe_or_timeout(make_timeout_time_us(USB_MSC_GLUE_WAIT_US));
}

void usb_msc_glue_init(void)
{
    ru_msc_init(M);
    ru_msc_set_hooks(M, hook_notify, hook_wait, NULL);
}

int rp2atu_tusb_log(const char *format, ...)
{
    (void)format;
    usb_msc_glue_stats.tusb_logs++;
    return 0;
}

/* ---- TinyUSB device callbacks ---- */

void tud_mount_cb(void)
{
    rp2atu_crumbs.usb_flags |= RU_CRUMB_USB_MOUNTED;
    usb_msc_glue_stats.mounts++;
    ru_msc_usb_event(M, RU_MSC_EV_MOUNT);
}

void tud_umount_cb(void)
{
    rp2atu_crumbs.usb_flags &= (uint8_t)~RU_CRUMB_USB_MOUNTED;
    usb_msc_glue_stats.umounts++;
    ru_msc_usb_event(M, RU_MSC_EV_UMOUNT);
}

void tud_suspend_cb(bool remote_wakeup_en)
{
    (void)remote_wakeup_en;
    rp2atu_crumbs.usb_flags |= RU_CRUMB_USB_SUSPENDED;
    usb_msc_glue_stats.suspends++;
    ru_msc_usb_event(M, RU_MSC_EV_SUSPEND);
}

void tud_resume_cb(void)
{
    rp2atu_crumbs.usb_flags &= (uint8_t)~RU_CRUMB_USB_SUSPENDED;
    usb_msc_glue_stats.resumes++;
    ru_msc_usb_event(M, RU_MSC_EV_RESUME);
}

/* ---- MSC callbacks ---- */

uint8_t tud_msc_get_maxlun_cb(void)
{
    return 1; /* number of LUNs (TinyUSB answers GET MAX LUN with this - 1) */
}

void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor_id[8], uint8_t product_id[16], uint8_t product_rev[4])
{
    (void)lun;
    ru_msc_inquiry(vendor_id, product_id, product_rev, RP2ATU_BUILD_ID);
}

bool tud_msc_test_unit_ready_cb(uint8_t lun)
{
    uint8_t key, asc, ascq;
    if (ru_msc_test_unit_ready(M, &key, &asc, &ascq))
        return true;
    tud_msc_set_sense(lun, key, asc, ascq);
    return false;
}

void tud_msc_capacity_cb(uint8_t lun, uint32_t *block_count, uint16_t *block_size)
{
    (void)lun;
    (void)ru_msc_capacity(M, block_count, block_size); /* 0 / 0 without a medium: TinyUSB fails the command */
}

bool tud_msc_start_stop_cb(uint8_t lun, uint8_t power_condition, bool start, bool load_eject)
{
    (void)lun;
    (void)power_condition;
    return ru_msc_start_stop(M, start, load_eject);
}

bool tud_msc_prevent_allow_medium_removal_cb(uint8_t lun, uint8_t prohibit_removal, uint8_t control)
{
    (void)lun;
    (void)control;
    return ru_msc_prevent(M, prohibit_removal != 0u);
}

bool tud_msc_is_writable_cb(uint8_t lun)
{
    (void)lun;
    return ru_msc_is_writable(M);
}

int32_t tud_msc_request_sense_cb(uint8_t lun, void *buffer, uint16_t bufsize)
{
    (void)lun;
    (void)ru_msc_request_sense(M, buffer, bufsize);
    return bufsize < 18u ? (int32_t)bufsize : 18; /* scsi_sense_fixed_resp_t */
}

int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer, uint32_t bufsize)
{
    (void)lun;
    return ru_msc_read(M, lba, offset, buffer, bufsize, time_us_32());
}

int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buffer, uint32_t bufsize)
{
    (void)lun;
    return ru_msc_write(M, lba, offset, buffer, bufsize, time_us_32());
}

/* SCSI commands TinyUSB does not handle itself */
int32_t tud_msc_scsi_cb(uint8_t lun, uint8_t const scsi_cmd[16], void *buffer, uint16_t bufsize)
{
    (void)buffer;
    (void)bufsize;
    if (scsi_cmd[0] == 0x35u) { /* SYNCHRONIZE CACHE (10): Windows sends it before the eject */
        if (ru_msc_sync_cache(M))
            return 0;
        tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT, 0x00);
        return -1;
    }
    tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00); /* invalid command operation code */
    return -1;
}

/* ---- core-1 loop hook: the re-enumeration ----
 * The board hung once at the first "USB: C: to PC"; the cause is unknown. The suspected
 * BUS_RESET interrupt storm while the pull-up is off was disproved on the board (Ctrl+] d, the unmasked disconnect,
 * re-enumerated fine). Kept as precautions: the USB interrupt is masked for the whole pause and the stale SIE status
 * bits are cleared before the pull-up returns (no USB interrupt work while the host is gone; the host's own bus reset
 * after the re-attach is handled as at every enumeration), the console is held back meanwhile (term_core1.c), and the
 * watchdog + breadcrumbs (board_wdog.h, with panic/HardFault records) turn any recurrence into a
 * reset that names the place. */

static bool disconnected;
static uint32_t t_disc;
static bool disc_masked;
static bool disc_apply; /* the pause belongs to an attach (apply the staged medium at its end) */

static void disconnect(bool mask_irq)
{
    disc_masked = mask_irq;
    if (mask_irq)
        irq_set_enabled(USBCTRL_IRQ, false);
    tud_disconnect();
    t_disc = time_us_32();
    disconnected = true;
    rp2atu_crumbs.usb_flags |= RU_CRUMB_USB_OFFLINE;
}

static void reconnect(void)
{
    if (disc_masked) {
        /* status raised while the line sat in SE0 (bus reset, suspend/resume): dropped */
        ((usb_hw_t *)hw_clear_alias_untyped(usb_hw))->sie_status = USB_SIE_STATUS_BUS_RESET_BITS |
                                                                   USB_SIE_STATUS_SUSPENDED_BITS |
                                                                   USB_SIE_STATUS_RESUME_BITS;
    }
    tud_connect();
    if (disc_masked)
        irq_set_enabled(USBCTRL_IRQ, true);
    disconnected = false;
    rp2atu_crumbs.usb_flags &= (uint8_t)~(RU_CRUMB_USB_OFFLINE | RU_CRUMB_USB_MOUNTED | RU_CRUMB_USB_SUSPENDED);
}

bool usb_msc_glue_offline(void)
{
    return disconnected;
}

void usb_msc_glue_debug_disconnect(void)
{
    if (!disconnected) {
        disc_apply = false;
        disconnect(false); /* the unprotected round-1 behaviour (debug build only; did not hang on the board) */
    }
}

void usb_msc_glue_poll(void)
{
    if (disconnected) {
        if (time_us_32() - t_disc < USB_MSC_GLUE_REENUM_MS * 1000u)
            return;
        if (disc_apply)
            ru_msc_reenum_apply(M);
        reconnect();
        usb_msc_glue_stats.reenums++;
        return;
    }
    if (ru_msc_poll(M)) { /* core 0 staged a medium: Windows takes it only at an enumeration */
        disc_apply = true;
        disconnect(true);
    }
}
