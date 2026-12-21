/* board_info.c - see rp2atu/board_info.h. */
#include "rp2atu/board_info.h"

#include <string.h>

void ru_board_info_clear(ru_board_info_t *bi)
{
    memset(bi, 0, sizeof *bi);
    bi->qspi_level = RU_QSPI_NORMAL;
    bi->hdd_state = RU_HDD_NONE;
}

uint32_t ru_board_nor_size(const uint8_t jedec[3])
{
    const uint8_t c = jedec[2];
    if (c < 0x10u || c > 0x1Fu)
        return 0u; /* implausible, or 20h = 4 GB (does not fit 32 bits) */
    return 1u << c;
}

void ru_board_info_set_nor(ru_board_info_t *bi, const uint8_t jedec[3])
{
    memcpy(bi->nor_jedec, jedec, 3u);
    const bool all00 = jedec[0] == 0u && jedec[1] == 0u && jedec[2] == 0u;
    const bool allff = jedec[0] == 0xFFu && jedec[1] == 0xFFu && jedec[2] == 0xFFu;
    bi->nor_present = !all00 && !allff;
    bi->nor_size_bytes = bi->nor_present ? ru_board_nor_size(jedec) : 0u;
    ru_nor_in_t in;
    memset(&in, 0, sizeof in);
    memcpy(in.jedec, jedec, 3u);
    in.sr2 = RU_ND_SR2_QE;
    in.speed = RU_QSPI_SPEED_AUTO;
    in.level = RU_QSPI_NORMAL;
    ru_nor_decision_t d;
    ru_nor_decide(&in, &d);
    bi->nor_supported = d.supported;
    bi->nor_mode = d.mode;
    bi->nor_qpi_ok = false; /* only a real attempt (firmware) or a fake (host runner, box tests) sets it */
    bi->nor_check = RU_NOR_CHECK_SKIPPED;
    bi->nor_reason = d.reason;
}
