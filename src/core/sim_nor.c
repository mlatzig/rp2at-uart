/* U3 Task 3a */
/* sim_nor.c - simulated NOR flash with power-cut injection (see rp2atu/sim_nor.h). */
#include "rp2atu/sim_nor.h"

#include <stdio.h>
#include <string.h>

#define PAGE RU_NOR_PAGE

static sim_nor_t *of(ru_nor_t *n)
{
    return (sim_nor_t *)(void *)n; /* nor is the first member */
}

static uint32_t rnd(sim_nor_t *s)
{
    uint32_t x = s->rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s->rng = x;
    return x;
}

static bool in_chip(const sim_nor_t *s, uint32_t addr, uint32_t len)
{
    return addr < s->size && len <= s->size - addr;
}

/* An access while an erase runs: counted; the access then waits for its end (as the board port does). */
static void busy_check(sim_nor_t *s)
{
    if (s->busy_left != 0u) {
        s->stats.busy_violations++;
        s->busy_left = 0u;
    }
}

static void weak_set(sim_nor_t *s, uint32_t page, bool on)
{
    if (!s->weak)
        return;
    if (on)
        s->weak[page >> 3] |= (uint8_t)(1u << (page & 7u));
    else
        s->weak[page >> 3] &= (uint8_t)~(1u << (page & 7u));
}

bool sim_nor_page_weak(const sim_nor_t *s, uint32_t addr)
{
    uint32_t page = addr / PAGE;
    return s->weak && (s->weak[page >> 3] & (1u << (page & 7u))) != 0u;
}

/* Counts a program/erase operation; true if it is interrupted - by the armed power cut (power gone) or by an injected
 * error (power stays, *cut tells which). */
static bool cut_now(sim_nor_t *s, bool *cut)
{
    s->stats.ops++;
    *cut = false;
    /* both counters count every operation; the power cut wins when both hit the same one */
    bool cut_hit = s->cut_countdown != 0u && --s->cut_countdown == 0u;
    bool fail_hit = s->fail_countdown != 0u && --s->fail_countdown == 0u;
    if (fail_hit && !cut_hit) {
        s->stats.injected++;
        return true;
    }
    if (!cut_hit)
        return false;
    s->powered = false;
    s->busy_left = 0u;
    s->stats.power_cuts++;
    *cut = true;
    return true;
}

int sim_nor_read(sim_nor_t *s, uint32_t addr, void *buf, uint32_t len)
{
    s->stats.reads++;
    if (!s->powered)
        return RU_NOR_EIO;
    if (!in_chip(s, addr, len))
        return RU_NOR_EINVAL;
    busy_check(s);
    if (s->fail_read_countdown != 0u && --s->fail_read_countdown == 0u) {
        s->stats.injected++;
        return RU_NOR_EIO;
    }
    memcpy(buf, s->mem + addr, len);
    return RU_NOR_OK;
}

int sim_nor_prog(sim_nor_t *s, uint32_t addr, const void *buf, uint32_t len)
{
    s->stats.progs++;
    if (!s->powered)
        return RU_NOR_EIO;
    if (!in_chip(s, addr, len))
        return RU_NOR_EINVAL;
    if (len > PAGE - addr % PAGE) {
        s->stats.violations++;
        return RU_NOR_EINVAL;
    }
    busy_check(s);
    const uint8_t *b = buf;
    uint8_t *d = s->mem + addr;
    bool cut;
    bool weak = sim_nor_page_weak(s, addr);
    if (weak)
        s->stats.weak_progs++;
    if (cut_now(s, &cut)) {
        uint32_t l = rnd(s) % (len + 1u);
        for (uint32_t i = 0; i < l; i++)
            d[i] &= b[i];
        if (l < len)
            d[l] &= (uint8_t)(b[l] | rnd(s));
        return RU_NOR_EIO;
    }
    bool dirty = false;
    for (uint32_t i = 0; i < len; i++) {
        if ((uint8_t)(d[i] & b[i]) != b[i])
            dirty = true;
        d[i] &= b[i];
    }
    if (dirty)
        s->stats.dirty_progs++;
    if (weak) /* marginal cells: one programmed byte loses a bit */
        d[rnd(s) % len] &= (uint8_t)~(1u << (rnd(s) % 8u));
    return RU_NOR_OK;
}

/* the range erased, or - interrupted - every page erased, unchanged or with random bits set */
static int do_erase(sim_nor_t *s, uint32_t addr, uint32_t size)
{
    busy_check(s);
    uint8_t *d = s->mem + addr;
    bool cut;
    if (cut_now(s, &cut)) {
        if (s->weak && rnd(s) % 4u == 0u) {
            /* cut late: every cell reads 1, but the whole range is only weakly erased */
            memset(d, 0xFF, size);
            for (uint32_t p = 0; p < size; p += PAGE)
                weak_set(s, (addr + p) / PAGE, true);
            return RU_NOR_EIO;
        }
        for (uint32_t p = 0; p < size; p += PAGE) {
            switch (rnd(s) % 3u) {
            case 0:
                memset(d + p, 0xFF, PAGE);
                weak_set(s, (addr + p) / PAGE, true); /* reads erased, is not */
                break;
            case 1:
                break;
            default:
                for (uint32_t i = 0; i < PAGE; i++)
                    d[p + i] |= (uint8_t)rnd(s);
                break;
            }
        }
        return RU_NOR_EIO;
    }
    memset(d, 0xFF, size);
    for (uint32_t p = 0; p < size; p += PAGE)
        weak_set(s, (addr + p) / PAGE, false);
    return RU_NOR_OK;
}

int sim_nor_erase(sim_nor_t *s, uint32_t addr)
{
    s->stats.erases++;
    if (!s->powered)
        return RU_NOR_EIO;
    if (addr % SIM_NOR_SECTOR != 0u || !in_chip(s, addr, SIM_NOR_SECTOR))
        return RU_NOR_EINVAL;
    return do_erase(s, addr, SIM_NOR_SECTOR);
}

int sim_nor_erase_start(sim_nor_t *s, uint32_t addr, uint32_t size)
{
    s->stats.erase_starts++;
    if (!s->powered)
        return RU_NOR_EIO;
    if ((size != RU_NOR_BLOCK && size != RU_NOR_BLOCK64) || addr % size != 0u || !in_chip(s, addr, size))
        return RU_NOR_EINVAL;
    int rc = do_erase(s, addr, size);
    if (rc == RU_NOR_OK && !s->sync_erase) {
        uint32_t polls = s->erase_polls ? s->erase_polls : 1u;
        s->busy_left = size == RU_NOR_BLOCK64 ? 4u * polls : polls;
    }
    return rc;
}

int sim_nor_busy(sim_nor_t *s)
{
    s->stats.polls++;
    if (!s->powered)
        return RU_NOR_EIO;
    if (s->fail_busy_countdown != 0u && --s->fail_busy_countdown == 0u) {
        s->stats.injected++;
        return RU_NOR_EIO;
    }
    if (s->busy_left == 0u)
        return 0;
    s->busy_left--;
    return 1;
}

static int p_read(ru_nor_t *n, uint32_t addr, void *buf, uint32_t len)
{
    return sim_nor_read(of(n), addr, buf, len);
}

static int p_prog(ru_nor_t *n, uint32_t addr, const void *buf, uint32_t len)
{
    return sim_nor_prog(of(n), addr, buf, len);
}

static int p_erase(ru_nor_t *n, uint32_t addr)
{
    return sim_nor_erase(of(n), addr);
}

static int p_sync(ru_nor_t *n)
{
    sim_nor_t *s = of(n);
    if (!s->powered)
        return RU_NOR_EIO;
    s->busy_left = 0u; /* waits for the end of a running erase */
    return RU_NOR_OK;
}

static int p_erase_start(ru_nor_t *n, uint32_t addr, uint32_t size)
{
    return sim_nor_erase_start(of(n), addr, size);
}

static int p_busy(ru_nor_t *n)
{
    return sim_nor_busy(of(n));
}

bool sim_nor_init(sim_nor_t *s, void *mem, uint32_t size, bool format)
{
    if (!s || !mem || size == 0u || size % RU_NOR_BLOCK64 != 0u)
        return false;
    memset(s, 0, sizeof *s);
    s->mem = mem;
    s->size = size;
    s->rng = 1u;
    s->erase_polls = SIM_NOR_ERASE_POLLS;
    s->powered = true;
    s->nor.size = size;
    s->nor.read = p_read;
    s->nor.prog = p_prog;
    s->nor.erase = p_erase;
    s->nor.sync = p_sync;
    s->nor.erase_start = p_erase_start;
    s->nor.busy = p_busy;
    if (format)
        memset(mem, 0xFF, size);
    return true;
}

ru_nor_t *sim_nor_port(sim_nor_t *s)
{
    return &s->nor;
}

void sim_nor_seed(sim_nor_t *s, uint32_t seed)
{
    s->rng = seed ? seed : 1u;
}

void sim_nor_set_sync_erase(sim_nor_t *s, bool on)
{
    s->sync_erase = on;
}

void sim_nor_set_fail(sim_nor_t *s, uint32_t k)
{
    s->fail_countdown = k;
}

void sim_nor_set_fail_read(sim_nor_t *s, uint32_t k)
{
    s->fail_read_countdown = k;
}

void sim_nor_set_fail_busy(sim_nor_t *s, uint32_t k)
{
    s->fail_busy_countdown = k;
}

void sim_nor_set_weak_map(sim_nor_t *s, uint8_t *map)
{
    s->weak = map;
    sim_nor_clear_weak(s);
}

void sim_nor_clear_weak(sim_nor_t *s)
{
    if (s->weak)
        memset(s->weak, 0, SIM_NOR_WEAK_MAP_BYTES(s->size));
}

void sim_nor_set_power_cut(sim_nor_t *s, uint32_t k)
{
    s->cut_countdown = k;
}

bool sim_nor_powered(const sim_nor_t *s)
{
    return s->powered;
}

void sim_nor_power_on(sim_nor_t *s)
{
    s->powered = true;
    s->cut_countdown = 0u;
    s->busy_left = 0u;
}

int sim_nor_save(const sim_nor_t *s, const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return -1;
    size_t n = fwrite(s->mem, 1, s->size, f);
    int rc = fclose(f);
    return (n == s->size && rc == 0) ? 0 : -1;
}

int sim_nor_load(sim_nor_t *s, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    int rc = -1;
    if (fseek(f, 0, SEEK_END) == 0 && ftell(f) == (long)s->size && fseek(f, 0, SEEK_SET) == 0 &&
        fread(s->mem, 1, s->size, f) == s->size)
        rc = 0;
    fclose(f);
    return rc;
}
