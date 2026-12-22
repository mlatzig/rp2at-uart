/* psram_test.c - see rp2atu/psram/psram_test.h. */
#include "rp2atu/psram/psram_test.h"

#include <stdio.h>
#include <string.h>

#include "rp2atu/psram/psram_cmd.h"

uint8_t ru_psram_test_byte(unsigned pass, uint32_t addr)
{
    bool odd = (addr & 1u) != 0u;
    switch (pass) {
    case 0: return odd ? 0xFFu : 0x00u;
    case 1: return odd ? 0x00u : 0xFFu;
    case 2: return odd ? 0xF0u : 0x0Fu;
    case RU_PSRAM_TEST_PASS_WALK: return ru_psram_pattern(addr, RU_PSRAM_TEST_SEED ^ RU_PSRAM_TEST_WALK_XOR);
    default: return ru_psram_pattern(addr, RU_PSRAM_TEST_SEED);
    }
}

static bool io_valid(const ru_psram_test_io_t *io)
{
    uint32_t b = io->burst;
    return io->read != NULL && io->write != NULL && b != 0u && (b & (b - 1u)) == 0u && b <= RU_PSRAM_TEST_BURST_MAX &&
           io->size != 0u && io->size % RU_PSRAM_TEST_REGION == 0u;
}

static void set_fail(ru_psram_test_result_t *r, unsigned pass, uint32_t addr, uint8_t want, uint8_t got, bool io_error)
{
    r->ok = false;
    r->io_error = io_error;
    r->pass = (uint8_t)pass;
    r->addr = addr;
    r->want = want;
    r->got = got;
}

static bool burst_is(unsigned pass, uint32_t a, const uint8_t *buf, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if (buf[i] != ru_psram_test_byte(pass, a + i))
            return false;
    return true;
}

/* A wrong burst of pass 3/4 (address-dependent data): does it hold the data of another address that differs from a in
 * one or two address bits (swapped, shorted or stuck address lines)? */
static void find_alias(const ru_psram_test_io_t *io, unsigned pass, uint32_t a, const uint8_t *buf,
                       ru_psram_test_result_t *r)
{
    if (pass < 3u)
        return;
    unsigned lo = 0u, hi = 0u;
    while ((1u << lo) < io->burst)
        lo++;
    while ((1u << hi) < io->size)
        hi++;
    for (unsigned i = lo; i < hi; i++) {
        uint32_t c = a ^ (1u << i);
        if (burst_is(pass, c, buf, io->burst)) {
            r->has_alias = true;
            r->alias_addr = c;
            return;
        }
    }
    for (unsigned i = lo; i < hi; i++)
        for (unsigned j = i + 1u; j < hi; j++) {
            uint32_t c = a ^ (1u << i) ^ (1u << j);
            if (burst_is(pass, c, buf, io->burst)) {
                r->has_alias = true;
                r->alias_addr = c;
                return;
            }
        }
}

/* Compares one read burst at a; false (r filled) at the first wrong byte. */
static bool compare(const ru_psram_test_io_t *io, unsigned pass, uint32_t a, const uint8_t *buf,
                    ru_psram_test_result_t *r)
{
    for (uint32_t i = 0; i < io->burst; i++) {
        uint8_t want = ru_psram_test_byte(pass, a + i);
        if (buf[i] != want) {
            set_fail(r, pass, a + i, want, buf[i], false);
            find_alias(io, pass, a, buf, r);
            return false;
        }
    }
    r->bytes += io->burst;
    return true;
}

static bool write_blocks(const ru_psram_test_io_t *io, uint32_t regions, unsigned pass, ru_psram_test_result_t *r)
{
    uint8_t buf[RU_PSRAM_TEST_BURST_MAX];
    for (uint32_t k = 0; k < regions; k++) {
        uint32_t base = k * RU_PSRAM_TEST_REGION;
        for (uint32_t a = base; a < base + RU_PSRAM_TEST_BLOCK; a += io->burst) {
            for (uint32_t i = 0; i < io->burst; i++)
                buf[i] = ru_psram_test_byte(pass, a + i);
            if (!io->write(io->ctx, a, buf, io->burst)) {
                set_fail(r, pass, a, 0u, 0u, true);
                return false;
            }
        }
    }
    return true;
}

static bool verify_blocks(const ru_psram_test_io_t *io, uint32_t regions, unsigned pass, ru_psram_test_result_t *r)
{
    uint8_t buf[RU_PSRAM_TEST_BURST_MAX];
    for (uint32_t k = 0; k < regions; k++) {
        uint32_t base = k * RU_PSRAM_TEST_REGION;
        for (uint32_t a = base; a < base + RU_PSRAM_TEST_BLOCK; a += io->burst) {
            if (!io->read(io->ctx, a, buf, io->burst)) {
                set_fail(r, pass, a, 0u, 0u, true);
                return false;
            }
            if (!compare(io, pass, a, buf, r))
                return false;
        }
    }
    return true;
}

/* Address of walk burst i: 0, then 1 << b for b = log2(burst) .. log2(size) - 1 (count = walk_count). */
static uint32_t walk_addr(const ru_psram_test_io_t *io, uint32_t i)
{
    return i == 0u ? 0u : io->burst << (i - 1u);
}

static uint32_t walk_count(const ru_psram_test_io_t *io)
{
    uint32_t n = 1u;
    for (uint32_t a = io->burst; a != 0u && a < io->size; a <<= 1) /* a != 0: no endless loop above 2 GB */
        n++;
    return n;
}

static bool walk(const ru_psram_test_io_t *io, ru_psram_test_result_t *r)
{
    const unsigned pass = RU_PSRAM_TEST_PASS_WALK;
    uint8_t buf[RU_PSRAM_TEST_BURST_MAX];
    uint32_t count = walk_count(io);
    for (uint32_t k = 0; k < count; k++) {
        uint32_t a = walk_addr(io, k);
        for (uint32_t i = 0; i < io->burst; i++)
            buf[i] = ru_psram_test_byte(pass, a + i);
        if (!io->write(io->ctx, a, buf, io->burst)) {
            set_fail(r, pass, a, 0u, 0u, true);
            return false;
        }
    }
    for (uint32_t k = 0; k < count; k++) {
        uint32_t a = walk_addr(io, k);
        if (!io->read(io->ctx, a, buf, io->burst)) {
            set_fail(r, pass, a, 0u, 0u, true);
            return false;
        }
        if (!compare(io, pass, a, buf, r))
            return false;
    }
    return true;
}

bool ru_psram_test_run(const ru_psram_test_io_t *io, ru_psram_test_result_t *r)
{
    memset(r, 0, sizeof *r);
    if (!io_valid(io)) {
        set_fail(r, 0u, 0u, 0u, 0u, true);
        return false;
    }
    uint32_t regions = io->size / RU_PSRAM_TEST_REGION;
    for (unsigned pass = 0; pass < RU_PSRAM_TEST_PASSES; pass++) {
        /* the walk before pass 3, so that pass 3 blocks stay in place for ru_psram_test_check */
        if (pass == RU_PSRAM_TEST_PASSES - 1u && !walk(io, r))
            return false;
        if (!write_blocks(io, regions, pass, r) || !verify_blocks(io, regions, pass, r))
            return false;
    }
    r->ok = true;
    return true;
}

bool ru_psram_test_check(const ru_psram_test_io_t *io, uint32_t regions, ru_psram_test_result_t *r)
{
    memset(r, 0, sizeof *r);
    if (!io_valid(io) || regions == 0u || regions > io->size / RU_PSRAM_TEST_REGION) {
        set_fail(r, RU_PSRAM_TEST_PASSES - 1u, 0u, 0u, 0u, true);
        return false;
    }
    if (!verify_blocks(io, regions, RU_PSRAM_TEST_PASSES - 1u, r))
        return false;
    r->ok = true;
    return true;
}

static unsigned bit_index(unsigned v) /* v has exactly one bit set */
{
    unsigned i = 0;
    while (!(v & 1u)) {
        v >>= 1;
        i++;
    }
    return i;
}

static bool one_bit(unsigned v)
{
    return v != 0u && (v & (v - 1u)) == 0u;
}

/* got is want shifted by one bit position on the wire (one bit late or early, any bit shifted in): the typical
 * symptom of a sample point one slot off */
static bool shifted_by_one(uint8_t want, uint8_t got)
{
    for (unsigned in = 0; in < 2u; in++)
        if (got == (uint8_t)((unsigned)want >> 1 | in << 7) || got == (uint8_t)((unsigned)want << 1 | in))
            return true;
    return false;
}

void ru_psram_test_describe(const ru_psram_test_result_t *r, char *buf, size_t n)
{
    if (n == 0u)
        return;
    if (r->ok) {
        snprintf(buf, n, "ok");
        return;
    }
    if (r->io_error) {
        snprintf(buf, n, "FAILED at %06lXh (transfer refused)", (unsigned long)r->addr);
        return;
    }
    char hint[48] = "";
    unsigned x = (unsigned)(r->want ^ r->got);
    if (r->has_alias)
        snprintf(hint, sizeof hint, "; reads data of %06lXh", (unsigned long)r->alias_addr);
    else if (one_bit(x))
        snprintf(hint, sizeof hint, "; data bit %u", bit_index(x));
    else if (shifted_by_one(r->want, r->got))
        snprintf(hint, sizeof hint, "; shifted by one bit (sample point)");
    snprintf(buf, n, "FAILED at %06lXh (pass %u: want %02Xh, got %02Xh%s)", (unsigned long)r->addr, (unsigned)r->pass,
             (unsigned)r->want, (unsigned)r->got, hint);
}
