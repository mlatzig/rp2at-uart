#ifndef RP2ATU_PORT_BENCH_NOR_H
#define RP2ATU_PORT_BENCH_NOR_H

#include <stdbool.h>

/* Registers the group `n` (NOR; read only except the commands that need `yes`) with the bench. */
void bench_nor_init(void);
/* Start-up check like the firmware's: reset + ID (never writes), the firmware's policy, the read check (SFDP signature
 * + head sector against a bit-banged read); prints one line. true = a supported chip that passed, or no NOR at all
 * ("no NOR flash (optional)"); false = a chip the firmware does not support (ru_nor_id_reason), or a supported one
 * whose init or read check failed (red LED code 2). */
bool bench_nor_start_check(void);
/* After a bus timing change (bench_bus_use, clock change): the driver's read budget follows (nor_spi.h ru_ns_budget). */
void bench_nor_timing_changed(void);

#endif
