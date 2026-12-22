#ifndef RP2ATU_NOR_POLICY_H
#define RP2ATU_NOR_POLICY_H

/* NOR detection policy: a pure decision table. The start-up (main_rp2atu.c) reads the JEDEC ID and runs the read-path
 * check and asks this module what to do; no hardware here. The chip is used in 1-bit SPI only; its status registers
 * are never written.
 *
 *   absent       ID 00 00 00 / FF FF FF (or manufacturer byte 00h/FFh): no NOR, A: only
 *   unsupported  a chip whose capacity code is not 16h / 17h / 18h (4 / 8 / 16 MB, 3-byte addresses): A: only
 *   supported    capacity 16h..18h of any manufacturer
 *   read check   (1) the SFDP signature (when present); (2) always, the head sector read twice over the bus must
 *                equal a slow bit-banged read; both must pass. A failed check makes the chip "read check failed"
 *                (C: off, A: only). */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "rp2atu/nordrv/nor_dev.h"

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
    ru_nor_read_t read;
} ru_nor_in_t;

typedef struct {
    bool present;       /* an ID other than 00 00 00 / FF FF FF */
    bool supported;     /* C: may use the chip (false after a failed read check too) */
    ru_nor_check_t check;
    ru_nor_reason_t reason;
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
