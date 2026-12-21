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
    case RU_ND_ERR_QE:
        return "QE bit not settable";
    case RU_ND_ERR_NONE:
        return "not initialised";
    case RU_ND_ERR_BUSY:
        return "chip busy";
    default:
        return "error";
    }
}

const char *ru_nd_mode_name(ru_nd_mode_t m)
{
    return m == RU_ND_MODE_QPI ? "4-4-4 QPI" : m == RU_ND_MODE_QUAD ? "1-4-4" : "1-1-1";
}

void ru_nd_attach(ru_nd_dev_t *d, const ru_nd_bus_t *bus)
{
    memset(d, 0, sizeof *d);
    d->bus = *bus;
    d->mode = RU_ND_MODE_SPI;
    d->qpi_dummy = RU_ND_QPI_DUMMY;
}

/* ---- transactions ---- */

static unsigned cmd_lanes(const ru_nd_dev_t *d)
{
    return d->mode == RU_ND_MODE_QPI ? 4u : 1u;
}

static void xf_init(ru_nd_xfer_t *x, uint8_t cmd, unsigned lanes)
{
    memset(x, 0, sizeof *x);
    x->cmd = cmd;
    x->cmd_lanes = (uint8_t)lanes;
    x->addr_lanes = (uint8_t)lanes;
    x->data_lanes = (uint8_t)lanes;
}

static int run(ru_nd_dev_t *d, const ru_nd_xfer_t *x)
{
    return d->bus.xfer(d->bus.ctx, x) ? RU_ND_OK : RU_ND_ERR_BUS;
}

/* a command without address and data in the given framing */
static int simple(ru_nd_dev_t *d, uint8_t cmd, unsigned lanes)
{
    ru_nd_xfer_t x;
    xf_init(&x, cmd, lanes);
    return run(d, &x);
}

/* command + n data bytes out/in, no address */
static int cmd_out(ru_nd_dev_t *d, uint8_t cmd, const uint8_t *out, uint16_t n)
{
    ru_nd_xfer_t x;
    xf_init(&x, cmd, cmd_lanes(d));
    x.out = out;
    x.n_out = n;
    return run(d, &x);
}

static int cmd_in(ru_nd_dev_t *d, uint8_t cmd, uint8_t *in, uint16_t n)
{
    ru_nd_xfer_t x;
    xf_init(&x, cmd, cmd_lanes(d));
    x.in = in;
    x.n_in = n;
    return run(d, &x);
}

/* ---- recovery, ID, status ---- */

int ru_nd_recover(ru_nd_dev_t *d)
{
    static const uint8_t ones[7] = {0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu};
    ru_nd_xfer_t x;
    int rc = RU_ND_OK;
    /* 16 clocks with all IO high: ends a continuous read (M = FFh), an unknown command in any framing */
    xf_init(&x, 0xFFu, 4u);
    x.out = ones;
    x.n_out = sizeof ones;
    rc |= run(d, &x);
    rc |= simple(d, RU_ND_CMD_QPI_EXIT, 4u);
    rc |= simple(d, RU_ND_CMD_RESET_EN, 4u);
    rc |= simple(d, RU_ND_CMD_RESET, 4u);
    d->bus.wait_us(d->bus.ctx, RU_ND_RESET_US);
    rc |= simple(d, RU_ND_CMD_QPI_EXIT, 4u); /* in case the reset kept QPI */
    rc |= simple(d, RU_ND_CMD_RESET_EN, 1u);
    rc |= simple(d, RU_ND_CMD_RESET, 1u);
    d->bus.wait_us(d->bus.ctx, RU_ND_RESET_US);
    rc |= simple(d, RU_ND_CMD_RELEASE_PD, 1u);
    d->bus.wait_us(d->bus.ctx, 5u); /* tRES1 3 us */
    d->mode = RU_ND_MODE_SPI;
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

int ru_nd_write_enable(ru_nd_dev_t *d)
{
    uint8_t sr1;
    int rc = simple(d, RU_ND_CMD_WREN, cmd_lanes(d));
    if (rc == RU_ND_OK)
        rc = ru_nd_read_sr(d, 1u, &sr1);
    if (rc)
        return rc;
    if (sr1 & RU_ND_SR1_WEL)
        return RU_ND_OK;
    return (sr1 & RU_ND_SR1_BUSY) ? RU_ND_ERR_BUSY : RU_ND_ERR_WEL;
}

int ru_nd_set_qe(ru_nd_dev_t *d, bool *written)
{
    uint8_t sr1, sr2;
    *written = false;
    if (d->mode == RU_ND_MODE_QPI)
        return RU_ND_OK; /* QPI implies QE */
    int rc = ru_nd_read_sr(d, 2u, &sr2);
    if (rc)
        return rc;
    if ((sr2 & RU_ND_SR2_QE) == 0u) {
        /* 31h (Write Status Register-2) first; parts without it take SR2 as the second byte of 01h */
        uint8_t v = (uint8_t)(sr2 | RU_ND_SR2_QE);
        *written = true;
        if ((rc = ru_nd_write_enable(d)) != RU_ND_OK || (rc = cmd_out(d, RU_ND_CMD_WRSR2, &v, 1u)) != RU_ND_OK ||
            (rc = ru_nd_wait_ready(d, RU_ND_TMO_WRSR_US)) != RU_ND_OK || (rc = ru_nd_read_sr(d, 2u, &sr2)) != RU_ND_OK)
            return rc;
        if ((sr2 & RU_ND_SR2_QE) == 0u) {
            uint8_t two[2];
            if ((rc = ru_nd_read_sr(d, 1u, &sr1)) != RU_ND_OK)
                return rc;
            two[0] = (uint8_t)(sr1 & ~(RU_ND_SR1_BUSY | RU_ND_SR1_WEL));
            two[1] = v;
            if ((rc = ru_nd_write_enable(d)) != RU_ND_OK || (rc = cmd_out(d, RU_ND_CMD_WRSR1, two, 2u)) != RU_ND_OK ||
                (rc = ru_nd_wait_ready(d, RU_ND_TMO_WRSR_US)) != RU_ND_OK ||
                (rc = ru_nd_read_sr(d, 2u, &sr2)) != RU_ND_OK)
                return rc;
            if ((sr2 & RU_ND_SR2_QE) == 0u)
                return RU_ND_ERR_QE;
        }
    }
    d->mode = RU_ND_MODE_QUAD;
    return RU_ND_OK;
}

int ru_nd_exit_qpi(ru_nd_dev_t *d)
{
    if (d->mode != RU_ND_MODE_QPI)
        return RU_ND_OK;
    int rc = simple(d, RU_ND_CMD_QPI_EXIT, 4u);
    d->mode = RU_ND_MODE_QUAD;
    return rc;
}

bool ru_nd_try_qpi(ru_nd_dev_t *d, uint32_t ref_addr, const uint8_t *ref, uint32_t ref_len)
{
    uint8_t buf[RU_ND_PAGE];
    if (d->mode != RU_ND_MODE_QUAD || ref_len > sizeof buf)
        return false;
    memset(d->qpi_idv, 0, sizeof d->qpi_idv);
    if (simple(d, RU_ND_CMD_QPI_ENTER, 1u) != RU_ND_OK)
        return false;
    d->mode = RU_ND_MODE_QPI;
    bool ok = ru_nd_read_id(d, d->qpi_idv) == RU_ND_OK;
    if (ok) {
        ru_nd_chip_t q = ru_nd_id_lookup(d->qpi_idv);
        ok = q.valid && d->qpi_idv[0] == d->id[0] && d->qpi_idv[2] == d->id[2];
    }
    if (ok) {
        static const uint8_t params = RU_ND_QPI_READ_PARAMS;
        ok = cmd_out(d, RU_ND_CMD_READ_PARAMS, &params, 1u) == RU_ND_OK;
    }
    if (ok && ref_len > 0u)
        ok = ru_nd_read(d, ref_addr, buf, ref_len) == RU_ND_OK && memcmp(buf, ref, ref_len) == 0;
    if (!ok) {
        (void)ru_nd_exit_qpi(d);
        return false;
    }
    d->qpi_verified = ref_len > 0u;
    d->qpi_ref_addr = ref_addr;
    return true;
}

static uint8_t nibble(const uint8_t *b, uint32_t i)
{
    return (uint8_t)((b[i / 2u] >> ((i & 1u) ? 0u : 4u)) & 0xFu);
}

bool ru_nd_ref_usable(const uint8_t *ref, uint32_t len)
{
    if (len < 16u)
        return false;
    const uint32_t nib = 2u * len;
    for (uint32_t k = 1u; k <= RU_ND_REF_SHIFT_MAX; k++) {
        uint32_t i = 0u;
        while (i + k < nib && nibble(ref, i) == nibble(ref, i + k))
            i++;
        if (i + k >= nib)
            return false; /* shifted by k nibbles it is itself */
    }
    return true;
}

bool ru_nd_try_qpi_auto(ru_nd_dev_t *d)
{
    if (!d->ready || d->mode != RU_ND_MODE_QUAD || !d->chip.qpi_capable)
        return false;
    /* a reference area with contents: the start, a few block/MB steps, the middle and the end of the chip */
    const uint32_t cand[8] = {0u, RU_ND_SECTOR, RU_ND_BLOCK64, 1u << 20, d->size / 4u, d->size / 2u,
                              d->size - RU_ND_BLOCK64, d->size - RU_ND_PAGE};
    uint8_t ref[RU_ND_PAGE];
    uint32_t ref_len = 0u, ref_addr = 0u;
    for (unsigned i = 0; i < 8u && ref_len == 0u; i++) {
        if (cand[i] > d->size - RU_ND_PAGE || ru_nd_read(d, cand[i], ref, sizeof ref) != RU_ND_OK)
            continue;
        if (ru_nd_ref_usable(ref, sizeof ref)) {
            ref_len = sizeof ref;
            ref_addr = cand[i];
        }
    }
    return ru_nd_try_qpi(d, ref_addr, ref, ref_len);
}

int ru_nd_init(ru_nd_dev_t *d, const ru_nd_init_opts_t *opts)
{
    uint8_t sr2;
    d->ready = false;
    d->qe_written = false;
    d->qpi_verified = false;
    d->qpi_ref_addr = 0u;
    memset(d->qpi_idv, 0, sizeof d->qpi_idv);
    int rc = ru_nd_recover(d);
    if (rc == RU_ND_OK)
        rc = ru_nd_read_id(d, d->id);
    if (rc)
        return rc;
    d->chip = ru_nd_id_lookup(d->id);
    if (!d->chip.valid)
        return RU_ND_ERR_ID;
    d->size = d->chip.size;
    if (opts->set_qe) {
        if ((rc = ru_nd_set_qe(d, &d->qe_written)) != RU_ND_OK)
            return rc;
    } else {
        if ((rc = ru_nd_read_sr(d, 2u, &sr2)) != RU_ND_OK)
            return rc;
        d->mode = (sr2 & RU_ND_SR2_QE) ? RU_ND_MODE_QUAD : RU_ND_MODE_SPI;
    }
    d->ready = true;
    if (opts->try_qpi)
        (void)ru_nd_try_qpi_auto(d);
    return RU_ND_OK;
}

/* ---- data ---- */

void ru_nd_read_xfer(const ru_nd_dev_t *d, ru_nd_xfer_t *x)
{
    if (d->mode == RU_ND_MODE_SPI) {
        xf_init(x, RU_ND_CMD_FAST_READ, 1u);
        x->dummy = RU_ND_FAST_DUMMY;
    } else {
        xf_init(x, RU_ND_CMD_QIO_READ, 4u);
        x->cmd_lanes = (uint8_t)cmd_lanes(d);
        x->has_mode = true;
        x->mode = RU_ND_MODE_BYTE;
        x->dummy = d->mode == RU_ND_MODE_QPI ? d->qpi_dummy : RU_ND_QUAD_DUMMY;
    }
    x->addr_bytes = 3u;
}

uint32_t ru_nd_read_chunk(const ru_nd_xfer_t *t, uint32_t clocks_max)
{
    uint32_t n = ru_nd_max_in(t->data_lanes, t->dummy);
    if (clocks_max != 0u && n > 0u) {
        ru_nd_xfer_t h = *t;
        uint32_t wr, rd;
        h.n_in = 0u;
        h.n_out = 0u;
        ru_nd_clocks(&h, &wr, &rd);
        const uint32_t per = t->data_lanes == 4u ? 2u : 8u, fixed = wr + t->dummy;
        const uint32_t fit = clocks_max > fixed ? (clocks_max - fixed) / per : 0u;
        if (fit < n)
            n = fit;
    }
    return n > 0u ? n : 1u;
}

static bool range_ok(const ru_nd_dev_t *d, uint32_t addr, uint32_t len)
{
    return addr < d->size && len <= d->size - addr;
}

/* chunked read with transaction template x (command, lanes, dummy set; addr/data filled in here) */
static int read_with(ru_nd_dev_t *d, ru_nd_xfer_t *x, uint32_t addr, uint8_t *buf, uint32_t len)
{
    if (ru_nd_max_in(x->data_lanes, x->dummy) == 0u)
        return RU_ND_ERR_BUS;
    const uint32_t chunk = ru_nd_read_chunk(x, d->read_clocks_max);
    if (chunk == 0u)
        return RU_ND_ERR_BUS; /* defensive: a zero chunk would never advance */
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
    if (d->mode == RU_ND_MODE_QPI)
        return RU_ND_ERR_BUS; /* 5Ah exists in 1-bit framing only; the caller leaves QPI first */
    if (len == 0u)
        return RU_ND_OK;
    if (addr > RU_ND_SFDP_SIZE || len > RU_ND_SFDP_SIZE - addr)
        return RU_ND_ERR_RANGE;
    ru_nd_xfer_t x;
    xf_init(&x, RU_ND_CMD_SFDP, 1u);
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
    if (d->mode == RU_ND_MODE_QUAD) {
        xf_init(&x, RU_ND_CMD_QPP, 1u);
        x.data_lanes = 4u;
    } else {
        xf_init(&x, RU_ND_CMD_PP, cmd_lanes(d)); /* 1-1-1 or 4-4-4 */
    }
    x.addr_bytes = 3u;
    const uint32_t max = ru_nd_max_out(x.data_lanes);
    while (len > 0u) {
        uint32_t n = RU_ND_PAGE - (addr % RU_ND_PAGE); /* never across a page end: the chip would wrap */
        if (n > len)
            n = len;
        if (n > max)
            n = max;
        x.addr = addr;
        x.out = buf;
        x.n_out = (uint16_t)n;
        int rc = ru_nd_write_enable(d);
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
    xf_init(&x, cmd, cmd_lanes(d));
    if (has_addr) {
        x.addr_bytes = 3u;
        x.addr = addr;
    }
    int rc = ru_nd_write_enable(d);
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
    xf_init(&x, block64 ? RU_ND_CMD_BE64 : RU_ND_CMD_SE, cmd_lanes(d));
    x.addr_bytes = 3u;
    x.addr = addr;
    int rc = ru_nd_write_enable(d);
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
