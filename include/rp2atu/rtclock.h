/* rtclock.h - the battery clock behind the CMOS,
 * shared by the board firmware and the host runner. Pure core: the DS3231 through ds3231_bus_t.
 *
 *   rtclock_init      the bus (NULL = no clock at all)
 *   rtclock_start     once, after machine_init and before the machine runs: probe, read; a valid time (DS3231_OK) sets
 *                     the CMOS clock (machine_set_rtc), otherwise the CMOS keeps its default (MACHINE_AT_RTC_DEFAULT);
 *                     a chip that answered the probe also gets the machine's clock hook (machine_set_clock_hook) -
 *                     also with an invalid time, so DOS can set it
 *   clock hook        rtclock_clock_written, inside the CPU's port callback: only a snapshot of the CMOS clock
 *                     (cmos_get_time), marked pending - no bus access there; a later notice replaces the snapshot
 *   rtclock_poll      from the main loop: writes a pending snapshot (ds3231_write_time: 24 h, day of week, clears
 *                     EOSC/OSF); a time outside 2000-2199 or no valid date is dropped (counted in rejected); a failed
 *                     write keeps it for the next poll, up to RTCLOCK_WRITE_TRIES tries (then dropped); a written
 *                     time becomes the state shown (status DS3231_OK, time) without another read. Before writing it
 *                     reads the chip: a valid time (OSF and EOSC clear) less than RTCLOCK_KEEP_SECONDS away
 *                     from the snapshot (over the whole date and time) is kept - the set counts as done (unchanged,
 *                     status DS3231_OK, the chip's time shown). The FreeDOS kernel sets the clock at every boot with
 *                     the time it just read, which lags the chip by up to about 1 s - written back, the chip would
 *                     fall behind with every start. A failed read: written as before.
 *   rtclock_resync    at every POST (the POST window): a pending set is written first (rtclock_poll),
 *                     then the chip is read; a valid time (DS3231_OK) with nothing left pending sets the CMOS clock
 *                     again - a warm restart (Ctrl+Alt+Del, 8042/port-92h reset, F11 restart) keeps the CMOS, which
 *                     runs on the emulator's time base and drifts from the chip; without this the FreeDOS kernel's
 *                     write-back at boot would carry that drift into the chip
 *   rtclock_set_read_only  the test firmware's switch: snapshots are dropped, never written
 *   rtclock_read      reads the chip again (status, time, temperature), e.g. for the test channel's "rtc"
 *   rtclock_describe  the start line / "rtc" text from the last read: "DS3231 2026-11-20 14:03:05 (33 C)" (the
 *                     temperature in whole degrees, omitted with its brackets if it could not be read),
 *                     "DS3231 time invalid (OSF)", "DS3231 time invalid", "DS3231 read error" (the chip answered the
 *                     probe, the read failed), "none" (no bus or no answer at the start)
 *   rtclock_box_name  the value of the box "System Configuration": "DS3231", "DS3231 invalid" (OSF, invalid
 *                     registers, read error) or NULL (no clock: the box shows "None") */
#ifndef RP2ATU_RTCLOCK_H
#define RP2ATU_RTCLOCK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rp2atu/cmos.h"
#include "rp2atu/ds3231.h"
#include "rp2atu/machine.h"

typedef struct {
    ds3231_bus_t bus;
    bool has_bus;
    bool present;             /* the chip answered the probe at rtclock_start */
    ds3231_status_t status;   /* of the last read (DS3231_NO_DEVICE before any) */
    cmos_time_t time;         /* the last time read (decoded registers; meaningful with DS3231_OK) */
    bool temp_ok;
    int16_t temp_q;           /* quarter degrees Celsius */
    bool pending;             /* a snapshot waits for rtclock_poll */
    cmos_time_t pending_time;
    uint32_t notices;         /* clock hook calls */
    uint32_t writes;          /* successful ds3231_write_time */
    uint32_t errors;          /* failed reads/writes after the start */
    uint32_t rejected;        /* snapshots outside the DS3231's range */
    /* appended */
    uint8_t tries;            /* failed writes of the pending snapshot */
    uint32_t dropped;         /* snapshots given up after RTCLOCK_WRITE_TRIES failed writes */
    /* appended */
    uint32_t unchanged;       /* snapshots not written: the chip's time was less than RTCLOCK_KEEP_SECONDS away */
    /* appended (U6a) */
    bool read_only;           /* rtclock_poll drops every snapshot (the test firmware never writes the chip) */
    uint32_t suppressed;      /* snapshots dropped because of read_only */
} rtclock_t;

/* rtclock_poll tries to write a snapshot this often (once per poll) before it gives up on it */
#define RTCLOCK_WRITE_TRIES 3u
/* rtclock_poll keeps the chip's valid time if the snapshot is less than this many seconds away from it */
#define RTCLOCK_KEEP_SECONDS 2u

void rtclock_init(rtclock_t *r, const ds3231_bus_t *bus);
ds3231_status_t rtclock_start(rtclock_t *r, machine_t *m);
void rtclock_clock_written(void *ctx, machine_t *m);   /* the machine_clock_fn rtclock_start installs */
bool rtclock_present(const rtclock_t *r);
bool rtclock_pending(const rtclock_t *r);
/* Writes a pending snapshot; true if one was written (false also for a snapshot kept as unchanged). Nothing pending:
 * false at once (no bus access). */
bool rtclock_poll(rtclock_t *r);
/* Read-only mode - rtclock_poll then drops a pending snapshot at once (counted in suppressed;
 * no bus access, no write) while start, rtclock_read and rtclock_resync work as usual. Default off. */
void rtclock_set_read_only(rtclock_t *r, bool read_only);
/* Without a chip (present false): DS3231_NO_DEVICE at once, no bus access; the status of the read otherwise. */
ds3231_status_t rtclock_resync(rtclock_t *r, machine_t *m);
/* Without a chip (present false): DS3231_NO_DEVICE at once, no bus access. */
ds3231_status_t rtclock_read(rtclock_t *r);
void rtclock_describe(const rtclock_t *r, char *buf, size_t n);
const char *rtclock_box_name(const rtclock_t *r);

/* U6a task 2 (shared by the board and the host runner): */
struct bios;
/* BIOS_RTC_NONE (no chip, NULL), BIOS_RTC_OK (DS3231_OK at the last read), BIOS_RTC_INVALID (the rest) */
uint8_t rtclock_bios_state(const rtclock_t *r);
/* The machine's POST window hook body (machine_post_window_fn, open == true; open == false does nothing): rtclock_resync
 * and, if the chip's time was taken (valid, nothing pending), bios_ticks_from_rtc - the POST has already set the day tick
 * count 40:6Ch from the old CMOS time. Without a chip: no bus access. ~2-3 ms of I2C at the board. */
void rtclock_post_window(rtclock_t *r, machine_t *m, struct bios *b, bool open);

#endif
