/* U3 Task 3a */
#ifndef RP2ATU_SIM_NOR_H
#define RP2ATU_SIM_NOR_H

/* sim_nor - a simulated serial NOR flash behind ru_nor_t (rp2atu/nor.h) with power-cut injection, for the host tests
 * of the C: store (hdd_nor.h) and the power-cut harness (test/host/hdd_powercut.c). Host-testable C11, no globals.
 *
 * Geometry as the W25Q family: 256-byte pages, 4 KB sectors, 64 KB blocks; size a multiple of 64 KB.
 * Behaviour:
 *   - read: any range inside the chip;
 *   - prog: inside one page (crossing a page end is refused with RU_NOR_EINVAL and counted as a violation, as the
 *     rule of nor.h demands), new = old & data (only 1 -> 0; a page may be programmed again). A program that wants a
 *     1 bit where the cell already holds 0 is counted in stats.dirty_progs (it changes nothing there - the C: store
 *     must never rely on it);
 *   - erase (4 KB, waits) and erase_start (4 KB or 64 KB, aligned): the range becomes FFh at once; erase_start then
 *     leaves the chip busy for erase_polls (4 KB) or 4 * erase_polls (64 KB) calls of busy(), which return 1 until
 *     the count runs out, then 0. Any read/prog/erase/erase_start while busy is a busy violation (counted; the access
 *     then completes the erase and proceeds, as the board port would after waiting);
 *   - power cut: the K-th program/erase operation (erase and erase_start; a program call is one operation) after
 *     sim_nor_set_power_cut(K) is interrupted. It fails and leaves a partial result: program = the first L bytes of
 *     the range programmed (L random in 0..len), byte L partially (random bits), the rest unchanged; erase = every
 *     256-byte page of the range either erased, unchanged or with random bits set to 1. From then on every call fails
 *     with RU_NOR_EIO (reads too) until sim_nor_power_on (which also ends a busy period: the chip powers up idle).
 *   - weak erase (optional: sim_nor_set_weak_map): a page that an interrupted erase left reading
 *     all FFh is "weakly erased" - it reads like an erased page but is not one. Programming into a weak page without
 *     a complete erase of it in between is counted in stats.weak_progs (with the model on, a quarter of the cut erases
 *     are "late": the whole range reads FFh and is weak) and corrupts the result (one programmed byte
 *     loses a random bit), as marginal cells would. A complete erase clears the flag. Code that trusts an all-FFh read
 *     after a cut erase is caught by this.
 *   - synchronous erase (U5 Task 2, optional: sim_nor_set_sync_erase): as the program flash adapter of drive B:
 *     (src/hw/bflash.c), erase_start erases at once and leaves the chip idle - busy() returns 0 right away;
 *   - injected errors without a power cut: sim_nor_set_fail(K) makes the K-th program/erase operation
 *     (same counter as the cut) fail with RU_NOR_EIO and the partial result of a cut, but the power stays on (a busy
 *     period is not started); sim_nor_set_fail_read(K) / sim_nor_set_fail_busy(K) make the K-th read / busy() call
 *     fail with RU_NOR_EIO and no effect. Each fires once.
 *
 * Storage: the chip content in one caller buffer of size bytes; sim_nor_save/sim_nor_load copy it to/from a host file
 * as a raw NOR image (byte i of the file = chip address i). */

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/nor.h"

#define SIM_NOR_SECTOR 4096u
#define SIM_NOR_ERASE_POLLS 3u /* default busy() polls of a 4 KB erase */

typedef struct {
    uint32_t reads, progs, erases, erase_starts, polls; /* calls (successful or not) */
    uint32_t ops;              /* program/erase operations (the unit of the power-cut counter) */
    uint32_t violations;       /* programs across a page end */
    uint32_t busy_violations;  /* read/prog/erase while busy */
    uint32_t dirty_progs;      /* programs that wanted a 0 -> 1 bit */
    uint32_t power_cuts;       /* interrupted operations */
    uint32_t weak_progs;       /* programs into a weakly erased page */
    uint32_t injected;         /* injected errors (sim_nor_set_fail*) that fired */
} sim_nor_stats_t;

typedef struct {
    ru_nor_t nor;           /* first: ru_nor_t callbacks of this chip (sim_nor_port) */
    uint8_t *mem;
    uint32_t size;
    uint32_t rng;           /* xorshift32 state of the partial results */
    uint32_t cut_countdown; /* operations until the cut (the K-th is interrupted), 0 = none armed */
    uint32_t busy_left;     /* busy() polls until the running erase ends */
    uint32_t erase_polls;   /* busy polls of a 4 KB erase (SIM_NOR_ERASE_POLLS; the caller may change it, >= 1) */
    uint32_t fail_countdown;      /* operations until an injected error (0 = none) */
    uint32_t fail_read_countdown; /* read calls until an injected read error */
    uint32_t fail_busy_countdown; /* busy() calls until an injected status error */
    uint8_t *weak;          /* weak-erase map, one bit per 256-byte page (NULL = model off) */
    bool powered;
    bool sync_erase;        /* erase_start leaves no busy period (sim_nor_set_sync_erase) */
    sim_nor_stats_t stats;
} sim_nor_t;

/* Sets up s on mem (size bytes, a non-zero multiple of 64 KB). format = true: all bytes FFh; false: mem is kept.
 * Powered, idle, no cut armed, rng seeded with 1, statistics 0. false on a bad argument. */
bool sim_nor_init(sim_nor_t *s, void *mem, uint32_t size, bool format);
/* The ru_nor_t of s (callbacks bound to s). */
ru_nor_t *sim_nor_port(sim_nor_t *s);

/* The ru_nor_t operations, also callable directly; RU_NOR_OK / RU_NOR_EIO / RU_NOR_EINVAL, busy: 1/0/RU_NOR_EIO. */
int sim_nor_read(sim_nor_t *s, uint32_t addr, void *buf, uint32_t len);
int sim_nor_prog(sim_nor_t *s, uint32_t addr, const void *buf, uint32_t len);
int sim_nor_erase(sim_nor_t *s, uint32_t addr);
int sim_nor_erase_start(sim_nor_t *s, uint32_t addr, uint32_t size);
int sim_nor_busy(sim_nor_t *s);

void sim_nor_seed(sim_nor_t *s, uint32_t seed); /* partial-result generator (0 -> 1) */
void sim_nor_set_power_cut(sim_nor_t *s, uint32_t k); /* k = 0 disarms */
bool sim_nor_powered(const sim_nor_t *s);
void sim_nor_power_on(sim_nor_t *s);            /* power back: cut disarmed, chip idle */
void sim_nor_set_sync_erase(sim_nor_t *s, bool on); /* erase_start without a busy period (program flash) */
void sim_nor_set_fail(sim_nor_t *s, uint32_t k);      /* k = 0 disarms */
void sim_nor_set_fail_read(sim_nor_t *s, uint32_t k);
void sim_nor_set_fail_busy(sim_nor_t *s, uint32_t k);
/* Weak-erase model on: map = size / 256 / 8 bytes of caller memory (cleared here; NULL turns the model off). The
 * caller clears it again (sim_nor_clear_weak) when it replaces the chip content by hand. */
void sim_nor_set_weak_map(sim_nor_t *s, uint8_t *map);
void sim_nor_clear_weak(sim_nor_t *s);
bool sim_nor_page_weak(const sim_nor_t *s, uint32_t addr);
#define SIM_NOR_WEAK_MAP_BYTES(size) ((size) / 256u / 8u)

/* Raw image to/from a host file (load: the file size must equal s->size). 0 ok, -1 error. */
int sim_nor_save(const sim_nor_t *s, const char *path);
int sim_nor_load(sim_nor_t *s, const char *path);

#endif
