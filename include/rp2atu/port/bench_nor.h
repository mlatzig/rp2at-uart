#ifndef RP2ATU_PORT_BENCH_NOR_H
#define RP2ATU_PORT_BENCH_NOR_H

#include <stdbool.h>

#include "rp2atu/psram/clock_plan.h"

/* Registers the group `n` (NOR, read-only except `n wtest yes <sector>`) with the bench. */
void bench_nor_init(void);
/* Start-up check: initialises the NOR driver (never writes: QE is not set by us) and reads the JEDEC ID once; prints
 * one line. true = a supported chip that came up, or no NOR at all ("no NOR flash (optional)"); false = a chip the
 * firmware does not support (ru_nor_id_reason) or a supported one whose init failed. */
bool bench_nor_start_check(void);
/* applies the clock plan's NOR timing (period, sample, synchronisers) to nor_spi.c; false = not buildable */
bool bench_nor_apply_plan(void);
/* U2: the NOR timing of the clock plan's safe / normal level (bench_psram.c keeps both plans), applied at once; false =
 * no operating point or not buildable. The level stays over clock changes. */
bool bench_nor_set_level(ru_qspi_level_t level);
const char *bench_nor_level_name(void); /* "normal" / "safe" */
/* the NOR timing of the clock plan's normal level at the current clock (n bus reference read); false = no operating
 * point */
bool bench_nor_normal_timing(unsigned *period, unsigned *sample, bool *sync_bypass);

#endif
