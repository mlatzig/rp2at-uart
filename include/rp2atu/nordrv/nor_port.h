#ifndef RP2ATU_NORDRV_NOR_PORT_H
#define RP2ATU_NORDRV_NOR_PORT_H

#include <stdint.h>

#include "rp2atu/nor.h"
#include "rp2atu/nordrv/nor_dev.h"

/* The NOR port (rp2atu/nor.h) over the NOR driver (nor_dev.h). Pure
 * core: the board binds its driver, the host tests bind the chip model.
 *   read  -> ru_nd_read (the driver's fast read of its mode: QPI EBh 4-4-4, else 1-4-4 / 1-1-1, chunked)
 *   prog  -> ru_nd_program (page-wise: WREN, program, BUSY poll with RU_ND_TMO_PP_US; a range across a page end is
 *            split there - the chip never wraps inside a page; more lenient than nor.h's rule, see there)
 *   erase -> ru_nd_erase_sector (4 KB = RU_NOR_BLOCK, aligned; BUSY poll with RU_ND_TMO_SE_US)
 *   sync  -> BUSY clear (ru_nd_wait_ready with RU_ND_TMO_SE_US; every program/erase above already waited for it)
 *   erase_start -> ru_nd_erase_start (U3: 20h / D8h without waiting; the next read/prog/erase/erase_start first waits
 *            for BUSY clear, as after a failure below - so a guest read during a C: erase stays correct)
 *   busy  -> ru_nd_busy (one SR1 read; "ready" also ends the wait-before-access state)
 * After a program, erase or sync that failed with EIO the chip may still be busy (a time-out): the next call of any
 * kind first waits for BUSY clear (RU_ND_TMO_SE_US) and fails with RU_NOR_EIO if it does not clear - never a read of
 * a busy chip, which would return garbage as RU_NOR_OK (busy_suspect).
 * Every call returns RU_NOR_OK, RU_NOR_EINVAL (outside the chip, an unaligned erase - checked here, nothing is sent)
 * or RU_NOR_EIO (any driver error: BUSY timeout, WEL not latched, chip still busy, refused transaction, the device not
 * initialised); no call panics or loops without a time limit. The driver error of the last failure is kept (last_rc)
 * and counted (errors).
 * Flash LED (rp2atu/led.h): every read is a READ access, every program/erase/erase_start/sync a WRITE access for the
 * duration of the call.
 * Statistics (the bench's `fs bench`, FS_COST calibration): calls, bytes and the time spent in each kind of call,
 * measured with the driver bus's clock (now_us), failed calls included. */

typedef struct {
    uint32_t reads, progs, erases, syncs;
    uint64_t read_bytes, prog_bytes;
    uint64_t read_us, prog_us, erase_us, sync_us;
} ru_nd_nor_stats_t;

typedef struct {
    ru_nor_t nor;           /* first: the port's ru_nor_t points at the binding */
    ru_nd_dev_t *dev;
    ru_nd_nor_stats_t st;
    uint32_t errors;        /* failed calls (EINVAL and EIO) */
    int last_rc;            /* the driver error (RU_ND_ERR_*) of the last EIO, or RU_ND_ERR_RANGE for EINVAL */
    int busy_suspect;       /* a program/erase/sync failed: wait for BUSY clear before the next call */
} ru_nd_nor_t;

/* Binds p to the initialised driver d (d->ready; else NULL and p unbound): p->nor.size = d->size (a multiple of
 * RU_NOR_BLOCK). The driver must outlive the binding; if it is initialised again later (another mode, a failed
 * init), the binding follows it - a driver that is not ready gives RU_NOR_EIO. Statistics and errors start at 0. */
ru_nor_t *ru_nd_nor_bind(ru_nd_nor_t *p, ru_nd_dev_t *d);
/* Statistics back to 0 (errors and last_rc too). */
void ru_nd_nor_reset_stats(ru_nd_nor_t *p);
/* The RU_NOR_* code of a driver result (RU_ND_OK -> RU_NOR_OK, RU_ND_ERR_RANGE -> RU_NOR_EINVAL, others RU_NOR_EIO). */
int ru_nd_nor_err(int nd_rc);

#endif
