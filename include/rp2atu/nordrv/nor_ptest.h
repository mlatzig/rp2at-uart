#ifndef RP2ATU_NORDRV_NOR_PTEST_H
#define RP2ATU_NORDRV_NOR_PTEST_H

#include <stddef.h>
#include <stdint.h>

#include "rp2atu/nordrv/nor_dev.h"

/* NOR pattern test (bench `n test`): erase the range (64 KB blocks where aligned, else 4 KB
 * sectors), check it is blank, program a pattern from a seed, read it back and compare. Errors are counted with the
 * first wrong address; every step is timed for the throughput. Pure core. */

#define RU_ND_PTEST_CHUNK 1024u /* bytes per program/read call (on the stack: the board has 4 KB) */

/* Test pattern byte: address and seed mixed (stuck or aliased address lines show). */
uint8_t ru_nd_pattern(uint32_t addr, uint32_t seed);

typedef struct {
    uint32_t addr, len; /* range: addr and len multiples of RU_ND_SECTOR */
    uint32_t seed;
    /* optional: called after each step chunk (step "erase"/"blank"/"program"/"verify", bytes done of len) */
    void (*progress)(void *ctx, const char *step, uint32_t done, uint32_t len);
    void *ctx;
} ru_nd_ptest_cfg_t;

typedef struct {
    int rc;                    /* RU_ND_OK or the driver error that stopped the test */
    const char *failed_step;   /* the step of rc (NULL if rc == RU_ND_OK) */
    uint32_t failed_addr;      /* the chunk address of rc */
    uint32_t blank_errors;     /* bytes not FFh after the erase */
    uint32_t errors;           /* wrong bytes after programming */
    uint32_t first_addr;       /* first wrong byte (blank or pattern; errors + blank_errors > 0) */
    uint8_t want, got;
    uint32_t us_erase, us_blank, us_prog, us_verify;
    uint32_t bytes;            /* len */
} ru_nd_ptest_result_t;

/* Runs the test; returns r->rc. RU_ND_ERR_RANGE for a bad range (nothing touched). */
int ru_nd_ptest_run(ru_nd_dev_t *d, const ru_nd_ptest_cfg_t *c, ru_nd_ptest_result_t *r);
/* "N errors (+M not blank), first at XXXXXXh (want XXh, got XXh)" or "0 errors"; or the driver error. */
void ru_nd_ptest_describe(const ru_nd_ptest_result_t *r, char *buf, size_t n);
/* KB/s of bytes in us (0 for us == 0) */
uint32_t ru_nd_kbps(uint32_t bytes, uint32_t us);

#endif
