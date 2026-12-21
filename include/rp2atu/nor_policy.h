#ifndef RP2ATU_NOR_POLICY_H
#define RP2ATU_NOR_POLICY_H

/* NOR detection policy (U3 task 2): a pure decision table. The start-up (main_rp2atu.c, nor_start)
 * reads the JEDEC ID, SR2 and the read-path check and asks this module what to do; no hardware here.
 *
 *   absent       ID 00 00 00 / FF FF FF (or manufacturer byte 00h/FFh): no NOR, A: only
 *   unsupported  a chip whose capacity code is not 16h / 17h / 18h (4 / 8 / 16 MB, 3-byte addresses): A: only
 *   supported    capacity 16h..18h of any manufacturer. QE (SR2 bit 1): set once (non-volatile) only for Winbond (EFh)
 *                and GigaDevice (C8h) and only where writing is allowed (the test firmware never writes: qe_blocked);
 *                other manufacturers are used with QE as found: set -> 1-4-4 reads, clear -> 1-1-1. QPI 4-4-4 is
 *                tried only for parts the ID table lists as QPI-capable (the run-time check stays in the driver).
 *   read check   (1) the SFDP signature (when present); (2) always, the head sector read twice at the QSPI level must
 *                equal a slow bit-banged read; both must pass. A failed check makes the chip
 *                "read check failed" (A: only); at auto/normal the caller first moves BOTH chips to safe (retry_safe). */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "rp2atu/nordrv/nor_dev.h"
#include "rp2atu/qspi_level.h"

typedef enum {
    RU_NOR_REASON_OK = 0,
    RU_NOR_REASON_ABSENT,
    RU_NOR_REASON_UNSUPPORTED,
    RU_NOR_REASON_READ_CHECK,
    RU_NOR_REASON_INIT, /* set by the firmware: the driver could not bring the chip up (not decided here) */
} ru_nor_reason_t;

typedef enum {
    RU_NOR_CHECK_SKIPPED = 0, /* not run (no usable chip, or not yet) */
    RU_NOR_CHECK_OK,
    RU_NOR_CHECK_FAILED,
} ru_nor_check_t;

/* What the read-path check found. */
typedef enum {
    RU_NOR_READ_NOT_RUN = 0,
    RU_NOR_READ_SFDP,        /* the SFDP signature came back right */
    RU_NOR_READ_COMPARE_OK,  /* no SFDP, the head-sector comparison agreed */
    RU_NOR_READ_COMPARE_BAD, /* no SFDP, the comparison disagreed (or SFDP-less read was inconsistent) */
} ru_nor_read_t;

typedef struct {
    uint8_t jedec[3];       /* manufacturer, type, capacity as read */
    uint8_t sr2;            /* status register 2 read in SPI mode (QE = bit 1) */
    bool qe_write_allowed;  /* the firmware may write the QE bit (false: the test firmware) */
    ru_nor_read_t read;
    ru_qspi_speed_t speed;  /* build option */
    ru_qspi_level_t level;  /* the level the read check ran at */
} ru_nor_in_t;

typedef struct {
    bool present;       /* an ID other than 00 00 00 / FF FF FF */
    bool supported;     /* C: may use the chip (false after a failed read check too) */
    ru_nd_mode_t mode;  /* RU_ND_MODE_SPI (1-1-1) or RU_ND_MODE_QUAD (1-4-4), QE as it is or will be */
    bool set_qe;        /* write the QE bit now (EFh / C8h, missing, allowed) */
    bool qe_blocked;    /* QE is missing on EFh / C8h but writing is not allowed (reported, mode stays 1-1-1) */
    bool try_qpi;       /* attempt 4-4-4 after the read check */
    ru_nor_check_t check;
    ru_nor_reason_t reason;
    bool retry_safe;    /* the read check failed at normal under auto: both chips to safe, then again */
} ru_nor_decision_t;

void ru_nor_decide(const ru_nor_in_t *in, ru_nor_decision_t *out);
/* The class of a JEDEC ID alone, as ru_nor_decide sees it before any read check: RU_NOR_REASON_ABSENT (no NOR),
 * RU_NOR_REASON_UNSUPPORTED (a chip C: cannot use) or RU_NOR_REASON_OK (a supported chip). The bench (hardware check)
 * uses it so that it accepts exactly the chips the firmware accepts. Inline: the core is built without
 * -ffunction-sections, an out-of-line copy would end up in every firmware. */
static inline ru_nor_reason_t ru_nor_id_reason(const uint8_t id[3])
{
    ru_nor_in_t in;
    memset(&in, 0, sizeof in);
    memcpy(in.jedec, id, sizeof in.jedec);
    ru_nor_decision_t d;
    ru_nor_decide(&in, &d);
    return d.reason;
}
/* "ok", "not found", "not supported", "read check failed", "init failed" */
const char *ru_nor_reason_name(ru_nor_reason_t r);
/* "skipped", "ok", "FAILED" */
const char *ru_nor_check_name(ru_nor_check_t c);

#endif
