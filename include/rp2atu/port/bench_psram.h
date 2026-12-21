#ifndef RP2ATU_PORT_BENCH_PSRAM_H
#define RP2ATU_PORT_BENCH_PSRAM_H

/* PSRAM part of the bench: command group `p`, the QPI timing sweeps
 * (bench_margin.c) and the diagnosis commands (bench_diag.c). The sweeps need an active QPI path (ru_pp_qpi_begin)
 * with the layout of base; they use the KB from address 0 and leave base loaded (bench_mtest: cfg). */

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/port/psram_port.h"
#include "rp2atu/psram/psram_scan.h"

/* bench_psram.c: plan from the current clk_sys, recovery of the chip (QPI/SPI reset), cfg = plan timing; registers the
 * group `p` with the bench. */
void bench_psram_init(void);
/* Start-up check: QPI on, short memory test (patterns + address walk, overwrites the PSRAM), QPI off again; prints one
 * line. false = no QPI start or a wrong byte. */
bool bench_psram_start_check(void);
/* QPI path up on demand (prints the reason and returns false on failure); the burst (power of two) the tests use */
bool bench_qpi_up(void);
uint32_t bench_qpi_burst(void);
/* the ID bytes and MF/KGD as one line */
void bench_print_id(const uint8_t id[8]);

/* p margin: written once with base, then read with read period N (header at base's write period), every sample slot
 * (REPS reads summed), synchronisers on and bypassed; one table row per N and setting. true = every row has a window. */
bool bench_margin_read(const ru_pp_qpi_cfg_t *base, uint32_t kb, unsigned reps, const unsigned *ns, unsigned nn);
/* p margin write: written with write period N, read back with base. true = all N without errors. */
bool bench_margin_write(const ru_pp_qpi_cfg_t *base, uint32_t kb, const unsigned *ns, unsigned nn);
/* write + read with cfg, or (read_only) written with base and read with cfg; errors in *s; false = transfer refused /
 * not loadable. */
bool bench_mtest(const ru_pp_qpi_cfg_t *cfg, const ru_pp_qpi_cfg_t *base, uint32_t kb, bool read_only,
                 ru_psram_scan_t *s, bool *stalled);
/* p speed: 1 MB write/read throughput with cfg (power-of-two bursts), then bench_tcem_guard at that burst and at the
 * driver's full burst; true = all within the budget. Leaves cfg loaded. */
bool bench_speed(const ru_pp_qpi_cfg_t *cfg);
/* CS low of the loaded program: 1024 reads and writes of burst bytes at page-aligned addresses (they overwrite PSRAM
 * contents), the longest of each in ns (ru_pp_qpi_cycles, SysTick); false = transfer refused. */
bool bench_cs_low(uint32_t burst, uint32_t *ns_r, uint32_t *ns_w);
/* tCEM guard: bench_cs_low, prints the result; true = read and write within RU_PSRAM_TCEM_BUDGET_NS (7 us). Run by
 * p selftest at the driver's full burst - the guarantee rests on the transfer loop staying in RAM at -O2 without calls
 * (see the post-build check cmake/qpi_guard.cmake). */
bool bench_tcem_guard(uint32_t burst);
/* bench_diag.c: p pins, p pincheck, p raw ..., p qpitest, p qpidiag; false = not a diagnosis command */
bool bench_diag_line(const char *line);

#endif
