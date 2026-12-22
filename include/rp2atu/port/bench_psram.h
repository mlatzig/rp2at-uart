#ifndef RP2ATU_PORT_BENCH_PSRAM_H
#define RP2ATU_PORT_BENCH_PSRAM_H

/* PSRAM part of the bench (hardware check): command group `p` (bench_psram.c), the read sweep and the throughput
 * (bench_margin.c), the pin diagnosis (bench_diag.c); and the bus timing every `p` and `n` command uses - the clock
 * plan's timing unless `p use` / `n use` set another one (one bus program serves both chips). */

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/port/spi_bus.h"

/* bench_psram.c: the clock plan of the current clk_sys, the bus loaded with its timing (no chip touched), GP5/GP6
 * high; registers the group `p` and the clock hook. */
void bench_psram_init(void);
/* Start-up check: PSRAM ID, bus, the firmware's start-up memory test (overwrites the PSRAM); prints one line.
 * false = no good ID or a wrong byte (red LED code 1). */
bool bench_psram_start_check(void);
/* the ID bytes and MF/KGD as one line */
void bench_print_id(const uint8_t id[8]);

/* The bench's bus timing; bench_bus_use loads another one at once (false = not buildable, the old one stays) and lets
 * the NOR's read budget follow; bench_bus_plan = the clock plan's timing (false = no operating point). */
void bench_bus_cfg(ru_bus_cfg_t *c);
bool bench_bus_use(const ru_bus_cfg_t *c);
bool bench_bus_plan(ru_bus_cfg_t *c);
/* "N 5 d 5 sync on (50.40 MHz)" */
void bench_bus_text(const ru_bus_cfg_t *c, char *buf, unsigned n);
/* `p use` / `n use` (words after the command): N d [on|bypass] | default; prints the ok/FAIL line */
void bench_cmd_use(const char *cmd, char **w, unsigned n);
/* PSRAM ready on the bench timing: bit-banged reset + ID, bus; false = FAIL line printed (cmd names the command) */
bool bench_psram_up(const char *cmd);
/* the PSRAM burst of the bench timing (0 = none fits the CS budget) */
uint32_t bench_psram_burst(void);

/* SysTick as a 24-bit down counter at the system clock (transaction windows in sys clocks), and the longest window of
 * the PSRAM transfers below (or noted by the caller) since bench_win_reset */
void bench_tick_start(void);
void bench_tick_stop(void);
void bench_win_reset(void);
void bench_win_note(uint32_t cycles, uint32_t bytes);
uint32_t bench_win_max_ns(void);
/* SCK periods per byte of the longest window (window clocks / bytes of that transaction / sys clocks per SCK) x 100,
 * CPU overhead included; 0 = nothing measured */
uint32_t bench_win_sck_per_byte_x100(void);
/* PSRAM transfers that note their window (ru_pp_read / ru_pp_write) */
bool bench_ps_read(uint32_t addr, uint8_t *dst, uint32_t n);
bool bench_ps_write(uint32_t addr, const uint8_t *src, uint32_t n);

/* bench_margin.c: p margin - PSRAM written once at N 12, then read at every N of ns, every sample slot d, synchronisers
 * on and bypassed; one table row per N and setting; restores the bench timing. true = every row has a window. */
bool bench_margin_psram(uint32_t kb, const unsigned *ns, unsigned nn);
/* p speed: 1 MB write/read throughput at the bench timing in bursts of bench_psram_burst, then bench_tcem_guard;
 * true = within the budget */
bool bench_speed(void);
/* CS low of the bench timing: 1024 reads and writes of burst bytes at page-aligned addresses (they overwrite PSRAM
 * contents), the longest of each in ns (ru_bus_cycles, SysTick); prints the result. true = read and write within
 * RU_PSRAM_TCEM_BUDGET_NS (7 us) - the guarantee rests on the transfer loop staying in RAM at -O2 without calls (see
 * the post-build check cmake/spi_guard.cmake). false also for a refused transfer. */
bool bench_tcem_guard(uint32_t burst);

/* bench_diag.c: p pins, p pincheck, p raw ...; false = not a diagnosis command */
bool bench_diag_line(const char *line);

#endif
