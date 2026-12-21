/* usb_msc_glue.h - the TinyUSB device and MSC callbacks of rp2atu / rp2atu_test (U5 task 6): thin
 * wrappers around the core module usb_msc (rp2atu/usb_msc.h:
 * SCSI semantics, medium state, sense, the mailbox to core 0) on the one shared object usb_msc_glue_msc.
 *
 * Core 1 (term_core1.c), inside tud_task() in thread mode: every callback maps to its ru_msc_* function with
 * time_us_32() as the clock; READ10/WRITE10 post a job and return 0 ("not ready", TinyUSB calls again) until core 0
 * answered, each call waiting once in a bounded WFE (USB_MSC_GLUE_WAIT_US, woken by core 0's SEV); TEST UNIT READY's
 * sense goes to tud_msc_set_sense, REQUEST SENSE gets usb_msc's recorded sense patched in (TinyUSB forces 02h/3Ah/00h
 * after a failed READ10/WRITE10), SYNCHRONIZE CACHE (35h) through ru_msc_sync_cache in tud_msc_scsi_cb, PREVENT ALLOW
 * MEDIUM REMOVAL (1Eh) through ru_msc_prevent; mount / unmount / suspend / resume -> ru_msc_usb_event. Never printf in
 * a callback (stdio_usb would re-enter tud_task).
 * usb_msc_glue_poll (core-1 loop, after tud_task): applies a detach; when core 0 staged a medium (ru_msc_poll true) the
 * re-enumeration (design decision): tud_disconnect, USB_MSC_GLUE_REENUM_MS later (non-blocking, the loop
 * keeps running) ru_msc_reenum_apply + tud_connect - the USB COM port disappears for about 1-2 s.
 *
 * Core 0: usb_msc_glue_init() once before core 1 starts (sets the notify/wait hooks), then ru_msc_service /
 * usb_export on usb_msc_glue_msc. Outside a hand-over the LUN has no medium (an empty removable drive). */
#ifndef RP2ATU_PORT_USB_MSC_GLUE_H
#define RP2ATU_PORT_USB_MSC_GLUE_H

#include <stdint.h>

#include "rp2atu/usb_msc.h"

#define USB_MSC_GLUE_WAIT_US 200u    /* longest WFE per deferred READ10/WRITE10 call */
#define USB_MSC_GLUE_REENUM_MS 300u  /* disconnected time of the re-enumeration (the host sees the detach) */

typedef struct {
    uint32_t reenums;     /* re-enumerations done (tud_disconnect/tud_connect) */
    uint32_t mounts, umounts, suspends, resumes;
    uint32_t tusb_logs;   /* TinyUSB debug messages dropped (CFG_TUSB_DEBUG_PRINTF) */
} usb_msc_glue_stats_t;

extern volatile usb_msc_glue_stats_t usb_msc_glue_stats;
/* the LUN (shared by both cores, see usb_msc.h for who writes what) */
extern ru_msc_t usb_msc_glue_msc;

/* core 0, once before term_core1_launch */
void usb_msc_glue_init(void);
/* TinyUSB's debug output (tusb_config.h CFG_TUSB_DEBUG_PRINTF): counted, never printed */
int rp2atu_tusb_log(const char *format, ...);
/* core-1 loop, after tud_task(): detach / re-enumeration (see above). The USB interrupt is masked while
 * the pull-up is off - a precaution (a hang seen once is unexplained; an interrupt storm was disproved on the board),
 * see usb_msc_glue.c. */
void usb_msc_glue_poll(void);
/* core 1: inside the re-enumeration pause (the console is held back meanwhile) */
bool usb_msc_glue_offline(void);
/* core 1, RP2ATU_WD_TEST builds only (Ctrl+] d): a disconnect WITHOUT masking the USB interrupt, reconnected after the
 * same pause (the plain-disconnect path; it did not hang on the board) */
void usb_msc_glue_debug_disconnect(void);

#endif
