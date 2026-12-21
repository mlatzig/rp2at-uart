/* msc_sense.h - SCSI sense bookkeeping for the USB mass storage LUN (rp2at-uart U5 task 1). Pure core C,
 * no SDK, host-tested (test/unit/test_msc_sense.c); used by src/hw/usb_msc_glue.c, later by the usb_msc module.
 *
 * TinyUSB 0.18 answers a negative READ10/WRITE10 callback return always with sense 02h/3Ah/00h ("medium not
 * present"), overwriting what the callback set. For Windows that means "medium removed": the volume is dropped and
 * mounted again - an out-of-range read (Windows' UDF recognizer reads byte 32 768) then loops forever. So the glue keeps
 * its own pending sense: the data callback records it (ru_msc_sense_set) before returning -1, and
 * tud_msc_request_sense_cb (called after the driver filled the fixed-format REQUEST SENSE data, before it clears its
 * sense) patches it in with ru_msc_sense_patch - only while the driver's data still holds its default 02h/3Ah/00h, so
 * a sense the driver produced itself for a later command (write protect 07h/27h, invalid field, ...) is never
 * replaced. Every command callback of the glue starts with ru_msc_sense_clear (a stale pending sense never survives
 * into the next command).
 *
 * ru_msc_rw_check decides a READ10/WRITE10 callback: medium, pending UNIT ATTENTION (reported on data commands as well,
 * SPC: the next command other than INQUIRY / REQUEST SENSE), range. */
#ifndef RP2ATU_MSC_SENSE_H
#define RP2ATU_MSC_SENSE_H

#include <stdbool.h>
#include <stdint.h>

#define RU_MSC_SECTOR 512u

/* sense keys and additional sense codes used by the LUN */
#define RU_SENSE_NOT_READY 0x02u
#define RU_SENSE_MEDIUM_ERROR 0x03u
#define RU_SENSE_ILLEGAL_REQUEST 0x05u
#define RU_SENSE_UNIT_ATTENTION 0x06u
#define RU_ASC_MEDIUM_NOT_PRESENT 0x3Au
#define RU_ASC_LBA_OUT_OF_RANGE 0x21u
#define RU_ASC_UNRECOVERED_READ 0x11u
#define RU_ASC_WRITE_ERROR 0x0Cu
#define RU_ASC_MEDIUM_CHANGED 0x28u
/* U5 task 4 (usb_msc.h) */
#define RU_SENSE_HARDWARE_ERROR 0x04u
#define RU_SENSE_DATA_PROTECT 0x07u
#define RU_ASC_INTERNAL_FAILURE 0x44u /* 04h/44h/00h: core 0 did not answer in time */
#define RU_ASC_WRITE_PROTECTED 0x27u
#define RU_ASC_INVALID_FIELD 0x24u    /* 05h/24h/00h: a transfer that is not whole sectors */

typedef struct {
    bool pending;
    uint8_t key, asc, ascq;
} ru_msc_sense_t;

typedef enum {
    RU_MSC_RW_OK,         /* transfer the data */
    RU_MSC_RW_NO_MEDIUM,  /* 02h/3Ah/00h */
    RU_MSC_RW_ATTENTION,  /* 06h/28h/00h (the caller clears its attention flag) */
    RU_MSC_RW_RANGE       /* 05h/21h/00h */
} ru_msc_rw_t;

static inline void ru_msc_sense_clear(ru_msc_sense_t *s)
{
    s->pending = false;
}

static inline void ru_msc_sense_set(ru_msc_sense_t *s, uint8_t key, uint8_t asc, uint8_t ascq)
{
    s->pending = true;
    s->key = key;
    s->asc = asc;
    s->ascq = ascq;
}

/* READ10/WRITE10 callback check: `sectors` = medium size (0 = no medium), the callback's lba / byte offset / byte
 * count (TinyUSB: offset < 512, lba advanced by whole sectors). */
ru_msc_rw_t ru_msc_rw_check(uint32_t sectors, bool attention, uint32_t lba, uint32_t offset, uint32_t bytes);

/* Records the sense for a failed check (RU_MSC_RW_OK: nothing). */
void ru_msc_sense_for(ru_msc_sense_t *s, ru_msc_rw_t r);

/* REQUEST SENSE hook: patches key (byte 2, low nibble), ASC (12), ASCQ (13) of the fixed-format data in buf when a
 * sense is pending and buf still holds the driver's default 02h/3Ah/00h; always clears the pending sense. Returns true
 * if patched. len < 14 or a non-fixed-format response (byte 0 not 70h/71h): untouched. */
bool ru_msc_sense_patch(ru_msc_sense_t *s, uint8_t *buf, uint32_t len);

#endif
