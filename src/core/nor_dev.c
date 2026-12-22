/* nor_dev.c - see rp2atu/nordrv/nor_dev.h. */
#include "rp2atu/nordrv/nor_dev.h"

#include <string.h>

const char *ru_nd_err_name(int rc)
{
    switch (rc) {
    case RU_ND_OK:
        return "ok";
    case RU_ND_ERR_BUS:
        return "transaction refused";
    case RU_ND_ERR_TIMEOUT:
        return "BUSY timeout";
    case RU_ND_ERR_WEL:
        return "WEL not set";
    case RU_ND_ERR_RANGE:
        return "address out of range or unaligned";
    case RU_ND_ERR_ID:
        return "no chip (implausible ID)";
    case RU_ND_ERR_NONE:
        return "not initialised";
    case RU_ND_ERR_BUSY:
        return "chip busy";
    default:
        return "error";
    }
}

void ru_nd_attach(ru_nd_dev_t *d, const ru_nd_bus_t *bus)
{
    memset(d, 0, sizeof *d);
    d->bus = *bus;
}

/* ---- transactions ---- */

static void xf_init(ru_nd_xfer_t *x, uint8_t cmd)
{
    memset(x, 0, sizeof *x);
    x->cmd = cmd;
}

static int run(ru_nd_dev_t *d, const ru_nd_xfer_t *x)
{
    return ru_nd_xfer_ok(x) && d->bus.xfer(d->bus.ctx, x) ? RU_ND_OK : RU_ND_ERR_BUS;
}

/* a command without address and data */
static int simple(ru_nd_dev_t *d, uint8_t cmd)
{
    ru_nd_xfer_t x;
    xf_init(&x, cmd);
    return run(d, &x);
}

/* command + n data bytes in, no address */
static int cmd_in(ru_nd_dev_t *d, uint8_t cmd, uint8_t *in, uint16_t n)
{
    ru_nd_xfer_t x;
    xf_init(&x, cmd);
    x.in = in;
    x.n_in = n;
    return run(d, &x);
}

/* ---- recovery, ID, status ---- */

int ru_nd_recover(ru_nd_dev_t *d)
{
    int rc = RU_ND_OK;
    rc |= simple(d, RU_ND_CMD_RESET_EN);
    rc |= simple(d, RU_ND_CMD_RESET);
    d->bus.wait_us(d->bus.ctx, RU_ND_RESET_US);
    rc |= simple(d, RU_ND_CMD_RELEASE_PD);
    d->bus.wait_us(d->bus.ctx, 5u); /* tRES1 3 us */
    return rc ? RU_ND_ERR_BUS : RU_ND_OK;
}

int ru_nd_read_id(ru_nd_dev_t *d, uint8_t id[3])
{
    return cmd_in(d, RU_ND_CMD_RDID, id, 3u);
}

int ru_nd_read_sr(ru_nd_dev_t *d, unsigned which, uint8_t *v)
{
    static const uint8_t cmds[3] = {RU_ND_CMD_RDSR1, RU_ND_CMD_RDSR2, RU_ND_CMD_RDSR3};
    if (which < 1u || which > 3u)
        return RU_ND_ERR_RANGE;
    return cmd_in(d, cmds[which - 1u], v, 1u);
}

int ru_nd_wait_ready(ru_nd_dev_t *d, uint32_t timeout_us)
{
    const uint32_t t0 = d->bus.now_us(d->bus.ctx);
    for (;;) {
        uint8_t sr1;
        int rc = ru_nd_read_sr(d, 1u, &sr1);
        if (rc)
            return rc;
        d->polls++;
        uint32_t el = d->bus.now_us(d->bus.ctx) - t0;
        if ((sr1 & RU_ND_SR1_BUSY) == 0u) {
            d->last_wait_us = el;
            return RU_ND_OK;
        }
        if (el > timeout_us) {
            d->last_wait_us = el;
            return RU_ND_ERR_TIMEOUT;
        }
        d->bus.wait_us(d->bus.ctx, RU_ND_POLL_US);
    }
}

/* 06h and check WEL in SR1 (RU_ND_ERR_WEL; RU_ND_ERR_BUSY if BUSY is set instead). Only for a chip that passed
 * ru_nd_init: nothing that writes goes out before. */
static int write_enable(ru_nd_dev_t *d)
{
    uint8_t sr1;
    if (!d->ready)
        return RU_ND_ERR_NONE;
    int rc = simple(d, RU_ND_CMD_WREN);
    if (rc == RU_ND_OK)
        rc = ru_nd_read_sr(d, 1u, &sr1);
    if (rc)
        return rc;
    if (sr1 & RU_ND_SR1_WEL)
        return RU_ND_OK;
    return (sr1 & RU_ND_SR1_BUSY) ? RU_ND_ERR_BUSY : RU_ND_ERR_WEL;
}

int ru_nd_init(ru_nd_dev_t *d)
{
    d->ready = false;
    int rc = ru_nd_recover(d);
    if (rc == RU_ND_OK)
        rc = ru_nd_read_id(d, d->id);
    if (rc)
        return rc;
    d->chip = ru_nd_id_lookup(d->id);
    if (!d->chip.valid)
        return RU_ND_ERR_ID;
    d->size = d->chip.size;
    d->ready = true;
    return RU_ND_OK;
}

/* ---- data ---- */

void ru_nd_read_xfer(const ru_nd_dev_t *d, ru_nd_xfer_t *x)
{
    (void)d;
    xf_init(x, RU_ND_CMD_FAST_READ);
    x->addr_bytes = 3u;
    x->dummy = RU_ND_FAST_DUMMY;
}

uint32_t ru_nd_read_chunk(const ru_nd_xfer_t *t, uint32_t clocks_max)
{
    uint32_t n = RU_ND_MAX_IN;
    if (clocks_max != 0u) {
        const uint32_t fixed = 8u * (1u + t->addr_bytes + t->dummy);
        const uint32_t fit = clocks_max > fixed ? (clocks_max - fixed) / 8u : 0u;
        if (fit < n)
            n = fit;
    }
    return n;
}

static bool range_ok(const ru_nd_dev_t *d, uint32_t addr, uint32_t len)
{
    return addr < d->size && len <= d->size - addr;
}

/* chunked read with transaction template x (command, address bytes, dummy set; addr/data filled in here) */
static int read_with(ru_nd_dev_t *d, ru_nd_xfer_t *x, uint32_t addr, uint8_t *buf, uint32_t len)
{
    const uint32_t chunk = ru_nd_read_chunk(x, d->read_clocks_max);
    if (chunk == 0u)
        return RU_ND_ERR_BUS; /* the budget leaves no room for one data byte */
    while (len > 0u) {
        uint32_t n = len < chunk ? len : chunk;
        x->addr = addr;
        x->in = buf;
        x->n_in = (uint16_t)n;
        int rc = run(d, x);
        if (rc)
            return rc;
        addr += n;
        buf += n;
        len -= n;
    }
    return RU_ND_OK;
}

int ru_nd_read(ru_nd_dev_t *d, uint32_t addr, uint8_t *buf, uint32_t len)
{
    if (!d->ready)
        return RU_ND_ERR_NONE;
    if (len == 0u)
        return RU_ND_OK;
    if (!range_ok(d, addr, len))
        return RU_ND_ERR_RANGE;
    ru_nd_xfer_t x;
    ru_nd_read_xfer(d, &x);
    return read_with(d, &x, addr, buf, len);
}

int ru_nd_read_sfdp(ru_nd_dev_t *d, uint32_t addr, uint8_t *buf, uint32_t len)
{
    if (len == 0u)
        return RU_ND_OK;
    if (addr > RU_ND_SFDP_SIZE || len > RU_ND_SFDP_SIZE - addr)
        return RU_ND_ERR_RANGE;
    ru_nd_xfer_t x;
    xf_init(&x, RU_ND_CMD_SFDP);
    x.addr_bytes = 3u;
    x.dummy = RU_ND_FAST_DUMMY;
    return read_with(d, &x, addr, buf, len);
}

int ru_nd_program(ru_nd_dev_t *d, uint32_t addr, const uint8_t *buf, uint32_t len)
{
    if (!d->ready)
        return RU_ND_ERR_NONE;
    if (len == 0u)
        return RU_ND_OK;
    if (!range_ok(d, addr, len))
        return RU_ND_ERR_RANGE;
    ru_nd_xfer_t x;
    xf_init(&x, RU_ND_CMD_PP);
    x.addr_bytes = 3u;
    while (len > 0u) {
        uint32_t n = RU_ND_PAGE - (addr % RU_ND_PAGE); /* never across a page end: the chip would wrap */
        if (n > len)
            n = len;
        x.addr = addr;
        x.out = buf;
        x.n_out = (uint16_t)n;
        int rc = write_enable(d);
        if (rc == RU_ND_OK)
            rc = run(d, &x);
        if (rc == RU_ND_OK)
            rc = ru_nd_wait_ready(d, RU_ND_TMO_PP_US);
        if (rc)
            return rc;
        if (d->last_wait_us > d->max_prog_us)
            d->max_prog_us = d->last_wait_us;
        addr += n;
        buf += n;
        len -= n;
    }
    return RU_ND_OK;
}

static int erase(ru_nd_dev_t *d, uint8_t cmd, bool has_addr, uint32_t addr, uint32_t timeout_us)
{
    if (!d->ready)
        return RU_ND_ERR_NONE;
    ru_nd_xfer_t x;
    xf_init(&x, cmd);
    if (has_addr) {
        x.addr_bytes = 3u;
        x.addr = addr;
    }
    int rc = write_enable(d);
    if (rc == RU_ND_OK)
        rc = run(d, &x);
    if (rc == RU_ND_OK)
        rc = ru_nd_wait_ready(d, timeout_us);
    return rc;
}

int ru_nd_erase_start(ru_nd_dev_t *d, uint32_t addr, bool block64)
{
    const uint32_t unit = block64 ? RU_ND_BLOCK64 : RU_ND_SECTOR;
    if (!d->ready)
        return RU_ND_ERR_NONE;
    if (addr % unit != 0u || addr >= d->size)
        return RU_ND_ERR_RANGE;
    ru_nd_xfer_t x;
    xf_init(&x, block64 ? RU_ND_CMD_BE64 : RU_ND_CMD_SE);
    x.addr_bytes = 3u;
    x.addr = addr;
    int rc = write_enable(d);
    if (rc == RU_ND_OK)
        rc = run(d, &x);
    return rc;
}

int ru_nd_busy(ru_nd_dev_t *d, bool *busy)
{
    uint8_t sr1;
    int rc = ru_nd_read_sr(d, 1u, &sr1);
    if (rc == RU_ND_OK) {
        *busy = (sr1 & RU_ND_SR1_BUSY) != 0u;
        d->polls++;
    }
    return rc;
}

int ru_nd_erase_sector(ru_nd_dev_t *d, uint32_t addr)
{
    if (d->ready && (addr % RU_ND_SECTOR != 0u || addr >= d->size))
        return RU_ND_ERR_RANGE;
    return erase(d, RU_ND_CMD_SE, true, addr, RU_ND_TMO_SE_US);
}

int ru_nd_erase_block64(ru_nd_dev_t *d, uint32_t addr)
{
    if (d->ready && (addr % RU_ND_BLOCK64 != 0u || addr >= d->size))
        return RU_ND_ERR_RANGE;
    return erase(d, RU_ND_CMD_BE64, true, addr, RU_ND_TMO_BE64_US);
}

int ru_nd_erase_chip(ru_nd_dev_t *d)
{
    return erase(d, RU_ND_CMD_CE, false, 0u, RU_ND_TMO_CE_US);
}
