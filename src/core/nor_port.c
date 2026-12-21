/* nor_port.c - see rp2atu/nordrv/nor_port.h. */
#include "rp2atu/nordrv/nor_port.h"

#include "rp2atu/led.h"

#include <stddef.h>
#include <string.h>

static ru_nd_nor_t *of(ru_nor_t *n)
{
    return (ru_nd_nor_t *)(void *)n;   /* nor is the first member */
}

static uint32_t now(const ru_nd_nor_t *p)
{
    return p->dev->bus.now_us(p->dev->bus.ctx);
}

int ru_nd_nor_err(int nd_rc)
{
    if (nd_rc == RU_ND_OK) return RU_NOR_OK;
    return nd_rc == RU_ND_ERR_RANGE ? RU_NOR_EINVAL : RU_NOR_EIO;
}

static int done(ru_nd_nor_t *p, int rc)
{
    if (rc == RU_ND_OK) return RU_NOR_OK;
    p->errors++;
    p->last_rc = rc;
    return ru_nd_nor_err(rc);
}

/* a program/erase/sync that failed may have left the chip busy: before the next call, BUSY must be clear */
static void suspect(ru_nd_nor_t *p, int rc)
{
    if (rc != RU_ND_OK && rc != RU_ND_ERR_RANGE) p->busy_suspect = 1;
}

/* RU_ND_OK when the chip may be used (no failure before, or BUSY clear now), else the wait's error */
static int ready(ru_nd_nor_t *p)
{
    if (!p->busy_suspect) return RU_ND_OK;
    if (!p->dev->ready) return RU_ND_ERR_NONE;
    int rc = ru_nd_wait_ready(p->dev, RU_ND_TMO_SE_US);
    if (rc == RU_ND_OK) p->busy_suspect = 0;
    return rc;
}

static int in_chip(const ru_nd_nor_t *p, uint32_t addr, uint32_t len)
{
    return addr < p->nor.size && len <= p->nor.size - addr;
}

static int nd_read(ru_nor_t *n, uint32_t addr, void *buf, uint32_t len)
{
    ru_nd_nor_t *p = of(n);
    if (!in_chip(p, addr, len)) return done(p, RU_ND_ERR_RANGE);
    uint32_t t0 = now(p);
    ru_led_access_begin(0);                           /* the flash LED (led.h) */
    int rc = ready(p);                                /* a read while still busy would return garbage as OK */
    if (rc == RU_ND_OK) rc = ru_nd_read(p->dev, addr, buf, len);
    ru_led_access_end(0);
    p->st.read_us += (uint32_t)(now(p) - t0);
    p->st.reads++;
    p->st.read_bytes += len;
    return done(p, rc);
}

static int nd_prog(ru_nor_t *n, uint32_t addr, const void *buf, uint32_t len)
{
    ru_nd_nor_t *p = of(n);
    if (!in_chip(p, addr, len)) return done(p, RU_ND_ERR_RANGE);
    uint32_t t0 = now(p);
    ru_led_access_begin(1);
    int rc = ready(p);
    if (rc == RU_ND_OK) rc = ru_nd_program(p->dev, addr, buf, len);   /* split at page ends by the driver */
    ru_led_access_end(1);
    suspect(p, rc);
    p->st.prog_us += (uint32_t)(now(p) - t0);
    p->st.progs++;
    p->st.prog_bytes += len;
    return done(p, rc);
}

static int nd_erase(ru_nor_t *n, uint32_t addr)
{
    ru_nd_nor_t *p = of(n);
    if (addr % RU_NOR_BLOCK != 0u || !in_chip(p, addr, RU_NOR_BLOCK)) return done(p, RU_ND_ERR_RANGE);
    uint32_t t0 = now(p);
    ru_led_access_begin(1);
    int rc = ready(p);
    if (rc == RU_ND_OK) rc = ru_nd_erase_sector(p->dev, addr);
    ru_led_access_end(1);
    suspect(p, rc);
    p->st.erase_us += (uint32_t)(now(p) - t0);
    p->st.erases++;
    return done(p, rc);
}

static int nd_sync(ru_nor_t *n)
{
    ru_nd_nor_t *p = of(n);
    if (!p->dev->ready) return done(p, RU_ND_ERR_NONE);
    uint32_t t0 = now(p);
    ru_led_access_begin(1);
    int rc = ru_nd_wait_ready(p->dev, RU_ND_TMO_SE_US);
    ru_led_access_end(1);
    if (rc == RU_ND_OK) p->busy_suspect = 0;
    else suspect(p, rc);
    p->st.sync_us += (uint32_t)(now(p) - t0);
    p->st.syncs++;
    return done(p, rc);
}

/* U3: start an erase and return; the chip stays busy - busy_suspect makes every later access wait for its end */
static int nd_erase_start(ru_nor_t *n, uint32_t addr, uint32_t size)
{
    ru_nd_nor_t *p = of(n);
    if ((size != RU_NOR_BLOCK && size != RU_NOR_BLOCK64) || addr % size != 0u || !in_chip(p, addr, size))
        return done(p, RU_ND_ERR_RANGE);
    uint32_t t0 = now(p);
    ru_led_access_begin(1);
    int rc = ready(p);
    if (rc == RU_ND_OK) rc = ru_nd_erase_start(p->dev, addr, size == RU_NOR_BLOCK64);
    ru_led_access_end(1);
    if (rc == RU_ND_OK) p->busy_suspect = 1;   /* running: the next read/prog/erase waits for BUSY clear */
    else suspect(p, rc);
    p->st.erase_us += (uint32_t)(now(p) - t0);
    p->st.erases++;
    return done(p, rc);
}

/* U3: one SR1 read; 1 = busy, 0 = ready (and the wait before the next access is no longer needed) */
static int nd_busy(ru_nor_t *n)
{
    ru_nd_nor_t *p = of(n);
    if (!p->dev->ready) return done(p, RU_ND_ERR_NONE);
    bool b = false;
    int rc = ru_nd_busy(p->dev, &b);
    if (rc != RU_ND_OK) return done(p, rc);
    if (!b) p->busy_suspect = 0;
    return b ? 1 : 0;
}

ru_nor_t *ru_nd_nor_bind(ru_nd_nor_t *p, ru_nd_dev_t *d)
{
    memset(p, 0, sizeof *p);
    if (!d || !d->ready || d->size == 0u || d->size % RU_NOR_BLOCK != 0u) return NULL;
    p->dev = d;
    p->nor.size = d->size;
    p->nor.read = nd_read;
    p->nor.prog = nd_prog;
    p->nor.erase = nd_erase;
    p->nor.sync = nd_sync;
    p->nor.erase_start = nd_erase_start;
    p->nor.busy = nd_busy;
    return &p->nor;
}

void ru_nd_nor_reset_stats(ru_nd_nor_t *p)
{
    memset(&p->st, 0, sizeof p->st);
    p->errors = 0;
    p->last_rc = RU_ND_OK;
}
