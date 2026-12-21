/* nor_ptest.c - see rp2atu/nordrv/nor_ptest.h. */
#include "rp2atu/nordrv/nor_ptest.h"

#include <stdio.h>
#include <string.h>

uint8_t ru_nd_pattern(uint32_t addr, uint32_t seed)
{
    uint32_t v = addr * 0x9E3779B1u ^ seed * 0x85EBCA77u;
    v ^= v >> 15;
    v *= 0x2C1B3C6Du;
    v ^= v >> 12;
    return (uint8_t)(v ^ (v >> 8) ^ (addr >> 16));
}

static uint32_t now(ru_nd_dev_t *d)
{
    return d->bus.now_us(d->bus.ctx);
}

static void note(const ru_nd_ptest_cfg_t *c, const char *step, uint32_t done)
{
    if (c->progress)
        c->progress(c->ctx, step, done, c->len);
}

static void record(ru_nd_ptest_result_t *r, uint32_t addr, uint8_t want, uint8_t got)
{
    if (r->errors + r->blank_errors == 0u) {
        r->first_addr = addr;
        r->want = want;
        r->got = got;
    }
}

static int fail(ru_nd_ptest_result_t *r, int rc, const char *step, uint32_t addr)
{
    r->rc = rc;
    r->failed_step = step;
    r->failed_addr = addr;
    return rc;
}

int ru_nd_ptest_run(ru_nd_dev_t *d, const ru_nd_ptest_cfg_t *c, ru_nd_ptest_result_t *r)
{
    uint8_t buf[RU_ND_PTEST_CHUNK];
    memset(r, 0, sizeof r[0]);
    r->bytes = c->len;
    if (!d->ready)
        return fail(r, RU_ND_ERR_NONE, "init", 0u);
    if (c->len == 0u || c->addr % RU_ND_SECTOR || c->len % RU_ND_SECTOR || c->addr >= d->size ||
        c->len > d->size - c->addr)
        return fail(r, RU_ND_ERR_RANGE, "range", c->addr);
    const uint32_t end = c->addr + c->len;
    int rc;

    uint32_t t0 = now(d);
    for (uint32_t a = c->addr; a < end;) {
        bool big = a % RU_ND_BLOCK64 == 0u && end - a >= RU_ND_BLOCK64;
        rc = big ? ru_nd_erase_block64(d, a) : ru_nd_erase_sector(d, a);
        if (rc)
            return fail(r, rc, "erase", a);
        a += big ? RU_ND_BLOCK64 : RU_ND_SECTOR;
        if (big || a % RU_ND_BLOCK64 == 0u || a == end)
            note(c, "erase", a - c->addr);
    }
    r->us_erase = now(d) - t0;

    t0 = now(d);
    for (uint32_t a = c->addr; a < end; a += RU_ND_PTEST_CHUNK) {
        if ((rc = ru_nd_read(d, a, buf, RU_ND_PTEST_CHUNK)) != RU_ND_OK)
            return fail(r, rc, "blank", a);
        for (uint32_t i = 0; i < RU_ND_PTEST_CHUNK; i++)
            if (buf[i] != 0xFFu) {
                record(r, a + i, 0xFFu, buf[i]);
                r->blank_errors++;
            }
        if ((a + RU_ND_PTEST_CHUNK - c->addr) % RU_ND_BLOCK64 == 0u)
            note(c, "blank", a + RU_ND_PTEST_CHUNK - c->addr);
    }
    r->us_blank = now(d) - t0;

    t0 = now(d);
    for (uint32_t a = c->addr; a < end; a += RU_ND_PTEST_CHUNK) {
        for (uint32_t i = 0; i < RU_ND_PTEST_CHUNK; i++)
            buf[i] = ru_nd_pattern(a + i, c->seed);
        if ((rc = ru_nd_program(d, a, buf, RU_ND_PTEST_CHUNK)) != RU_ND_OK)
            return fail(r, rc, "program", a);
        if ((a + RU_ND_PTEST_CHUNK - c->addr) % RU_ND_BLOCK64 == 0u)
            note(c, "program", a + RU_ND_PTEST_CHUNK - c->addr);
    }
    r->us_prog = now(d) - t0;

    t0 = now(d);
    for (uint32_t a = c->addr; a < end; a += RU_ND_PTEST_CHUNK) {
        if ((rc = ru_nd_read(d, a, buf, RU_ND_PTEST_CHUNK)) != RU_ND_OK)
            return fail(r, rc, "verify", a);
        for (uint32_t i = 0; i < RU_ND_PTEST_CHUNK; i++) {
            uint8_t want = ru_nd_pattern(a + i, c->seed);
            if (buf[i] != want) {
                record(r, a + i, want, buf[i]);
                r->errors++;
            }
        }
        if ((a + RU_ND_PTEST_CHUNK - c->addr) % RU_ND_BLOCK64 == 0u)
            note(c, "verify", a + RU_ND_PTEST_CHUNK - c->addr);
    }
    r->us_verify = now(d) - t0;
    r->rc = RU_ND_OK;
    return RU_ND_OK;
}

void ru_nd_ptest_describe(const ru_nd_ptest_result_t *r, char *buf, size_t n)
{
    if (r->rc != RU_ND_OK) {
        snprintf(buf, n, "%s at %06lXh: %s", r->failed_step ? r->failed_step : "?", (unsigned long)r->failed_addr,
                 ru_nd_err_name(r->rc));
        return;
    }
    if (r->errors + r->blank_errors == 0u) {
        snprintf(buf, n, "0 errors");
        return;
    }
    snprintf(buf, n, "%lu errors (+%lu not blank), first at %06lXh (want %02Xh, got %02Xh)", (unsigned long)r->errors,
             (unsigned long)r->blank_errors, (unsigned long)r->first_addr, r->want, r->got);
}

uint32_t ru_nd_kbps(uint32_t bytes, uint32_t us)
{
    return us ? (uint32_t)((uint64_t)bytes * 1000000u / 1024u / us) : 0u;
}
