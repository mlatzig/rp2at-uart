/* hdd_nor_u3_script.h - U5 Task 2: the scripted C: store sessions behind the U3 compatibility vectors
 * (hdd_nor_u3_vector.h). The vectors were produced by running exactly these scripts against the U3 code of hdd_nor.c /
 * sim_nor.c as they were before U5 task 2. The generator is not part of the repository. test_hdd_nor.c runs
 * them against the current code and demands the same chip, byte for byte, and opens the U3 chip with the current
 * code. Only the U3 public API is used here. Test-local header (included by test_hdd_nor.c). */
#ifndef RP2ATU_TEST_HDD_NOR_U3_SCRIPT_H
#define RP2ATU_TEST_HDD_NOR_U3_SCRIPT_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "rp2atu/hdd_nor.h"
#include "rp2atu/sim_nor.h"

#define U3S_CHIP (4u << 20)
#define U3S_CODE 0x16u
#define U3S_HOMES 160u /* homes touched by script A (0..159) */

/* the content of generation gen of home h: sparse (mostly FFh) so the vectors stay small; gen 0xFF = all FFh */
static void u3s_content(uint8_t *b, uint32_t h, uint32_t gen)
{
    memset(b, 0xFF, HDD_NOR_SECTOR);
    if (gen == 0xFFu)
        return;
    for (uint32_t i = 0; i < 16u; i++)
        b[i] = (uint8_t)(h * 13u + gen * 7u + i);
    b[2048u + (h % 8u)] = (uint8_t)gen;
}

/* steps until the job is done (or the step budget runs out); false on an error */
static bool u3s_finish(hdd_nor_t *hn)
{
    for (unsigned n = 0; hdd_nor_busy(hn); n++)
        if (hdd_nor_step(hn) != HDD_NOR_OK || n > 100000u)
            return false;
    return true;
}

/* Script A on a blank (all FFh) 4 MB chip: the first job formats; 140 jobs of DIRECT, COPY, skipped and all-FFh
 * writes over homes 0..19 and 100..159 (a record sector switch, the slot ring wraps), idle steps (pre-erases) between
 * some; the last job (a COPY of home 5) stops right after its home erase: an open COMMIT. last_gen[h] = the generation
 * home h must read after the recovery (0 = never written: FFh). false if the code misbehaved. */
static bool u3s_script_a(hdd_nor_t *hn, ru_nor_t *nor, uint32_t last_gen[U3S_HOMES])
{
    static uint8_t d[HDD_NOR_SECTOR];
    memset(last_gen, 0, U3S_HOMES * sizeof last_gen[0]);
    if (hdd_nor_open(hn, nor, U3S_CODE) != HDD_NOR_OK || hn->state != HDD_NOR_BLANK)
        return false;
    for (uint32_t j = 0; j < 140u; j++) {
        uint32_t h = (j % 3u == 0u) ? 100u + (j * 7u) % 60u : j % 20u;
        uint32_t gen = j % 11u == 10u ? 0xFFu : (j % 13u == 12u && last_gen[h] ? last_gen[h] : 1u + j % 200u);
        u3s_content(d, h, gen);
        if (hdd_nor_put_begin(hn, h, d) != HDD_NOR_OK || !u3s_finish(hn))
            return false;
        last_gen[h] = gen;
        if (j % 4u == 1u)
            for (unsigned k = 0; k < 6u; k++)
                if (hdd_nor_step(hn) != HDD_NOR_OK)
                    return false;
    }
    /* home 5 holds data: a COPY job, stopped when its home erase has ended (phase HOME_PROG reached) */
    u3s_content(d, 5u, 201u);
    if (last_gen[5] == 0u || last_gen[5] == 0xFFu || hdd_nor_put_begin(hn, 5u, d) != HDD_NOR_OK)
        return false;
    for (unsigned n = 0; hn->phase != HDD_NOR_PH_HOME_PROG; n++)
        if (!hdd_nor_busy(hn) || hdd_nor_step(hn) != HDD_NOR_OK || n > 100000u)
            return false;
    last_gen[5] = 201u;
    return true;
}

/* Script B on a blank 4 MB chip: a completed whole-chip erase (marker header + done field), then one DIRECT write of
 * home 3 (generation 9). */
static bool u3s_script_b(hdd_nor_t *hn, ru_nor_t *nor)
{
    static uint8_t d[HDD_NOR_SECTOR];
    if (hdd_nor_open(hn, nor, U3S_CODE) != HDD_NOR_OK || hdd_nor_erase_all_begin(hn) != HDD_NOR_OK || !u3s_finish(hn))
        return false;
    if (hn->state != HDD_NOR_READY || !hn->fully_erased)
        return false;
    u3s_content(d, 3u, 9u);
    return hdd_nor_put_begin(hn, 3u, d) == HDD_NOR_OK && u3s_finish(hn);
}

#endif
