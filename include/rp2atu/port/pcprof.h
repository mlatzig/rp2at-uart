/* pcprof.h - core-0 PC sampling profiler of rp2atu_test (rp2at-uart U1 task 3; CMake option RP2ATU_PCPROF): the
 * SysTick interrupt samples the interrupted PC at a fixed rate into two histograms (RAM code in 8-byte buckets, flash
 * code in 16-byte buckets); ru_pcprof_dump prints every non-empty bucket as "PROF <addr> <count>", which
 * tools/pcprof_map.py maps to functions with the ELF's symbol table. Uses SysTick (psram_qpi.c's transfer-cycle
 * reading ru_pp_qpi_cycles is not meaningful while it runs). Samples falling into interrupt-off windows are taken
 * right after them. */
#ifndef RP2ATU_PORT_PCPROF_H
#define RP2ATU_PORT_PCPROF_H

#include <stdbool.h>
#include <stdint.h>

void ru_pcprof_start(uint32_t sys_hz, uint32_t rate_hz);
void ru_pcprof_stop(void);
void ru_pcprof_dump(void (*out)(const char *fmt, ...));

#endif
