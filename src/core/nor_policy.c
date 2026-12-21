/* nor_policy.c - see rp2atu/nor_policy.h. */
#include "rp2atu/nor_policy.h"

#include <string.h>

#define MF_WINBOND 0xEFu
#define MF_GIGADEVICE 0xC8u

static bool is_blank(const uint8_t id[3])
{
    return (id[0] == 0x00u && id[1] == 0x00u && id[2] == 0x00u) ||
           (id[0] == 0xFFu && id[1] == 0xFFu && id[2] == 0xFFu);
}

void ru_nor_decide(const ru_nor_in_t *in, ru_nor_decision_t *out)
{
    memset(out, 0, sizeof *out);
    out->mode = RU_ND_MODE_SPI;
    out->check = RU_NOR_CHECK_SKIPPED;
    const uint8_t *id = in->jedec;
    if (is_blank(id) || id[0] == 0x00u || id[0] == 0xFFu) {
        out->reason = RU_NOR_REASON_ABSENT;
        return;
    }
    out->present = true;
    if (id[2] < 0x16u || id[2] > 0x18u) {
        out->reason = RU_NOR_REASON_UNSUPPORTED;
        return;
    }
    out->supported = true;
    out->reason = RU_NOR_REASON_OK;

    const bool qe = (in->sr2 & RU_ND_SR2_QE) != 0u;
    const bool writable_vendor = id[0] == MF_WINBOND || id[0] == MF_GIGADEVICE;
    if (!qe && writable_vendor) {
        if (in->qe_write_allowed)
            out->set_qe = true;
        else
            out->qe_blocked = true;
    }
    if (qe || out->set_qe)
        out->mode = RU_ND_MODE_QUAD;
    out->try_qpi = out->mode == RU_ND_MODE_QUAD && ru_nd_id_lookup(id).qpi_capable;

    switch (in->read) {
    case RU_NOR_READ_NOT_RUN:
        break;
    case RU_NOR_READ_SFDP:
    case RU_NOR_READ_COMPARE_OK:
        out->check = RU_NOR_CHECK_OK;
        break;
    case RU_NOR_READ_COMPARE_BAD:
        out->check = RU_NOR_CHECK_FAILED;
        out->supported = false;
        out->reason = RU_NOR_REASON_READ_CHECK;
        out->set_qe = false;
        out->try_qpi = false;
        out->retry_safe = ru_qspi_after_test(in->speed, in->level, false).retry;
        break;
    }
}

const char *ru_nor_reason_name(ru_nor_reason_t r)
{
    switch (r) {
    case RU_NOR_REASON_OK: return "ok";
    case RU_NOR_REASON_ABSENT: return "not found";
    case RU_NOR_REASON_UNSUPPORTED: return "not supported";
    case RU_NOR_REASON_READ_CHECK: return "read check failed";
    case RU_NOR_REASON_INIT: return "init failed";
    }
    return "?";
}

const char *ru_nor_check_name(ru_nor_check_t c)
{
    switch (c) {
    case RU_NOR_CHECK_SKIPPED: return "skipped";
    case RU_NOR_CHECK_OK: return "ok";
    case RU_NOR_CHECK_FAILED: return "FAILED";
    }
    return "?";
}
