/* cache.c - write-back guest memory cache, see rp2atu/cache.h.
 *
 * Hit path: line number = addr >> line_shift, set = line number & set_mask, one tag compare per way (tags hold the
 * full line number, so no extra valid bit is needed: CACHE_TAG_INVALID never matches). In way 0 the byte offset
 * inside the data array is simply addr & index_mask (slot = set, slot * line_size + offset in line), way 1 adds
 * sets * line_size. No division anywhere; everything is shifts and masks. The miss path (cache_fill) is a separate,
 * non-inlined function so the hit path stays small; it is CPU_HOT as well (on the Pico it runs from RAM like the CPU core). */
#include "rp2atu/cache.h"

#include <stddef.h>
#include <string.h>

#include "rp2atu/hot.h"

#if defined(__GNUC__)
#define CACHE_NOINLINE __attribute__((noinline))
#else
#define CACHE_NOINLINE
#endif

/* CACHE_UNLIKELY, CACHE_COUNT_HIT and cache_2w_hit (the 2-way hit check) live in cache.h: the core's fast path
 * (cpu.c) uses the very same check and bookkeeping. */

static bool is_pow2(uint32_t v) { return v != 0u && (v & (v - 1u)) == 0u; }

static uint32_t log2_u32(uint32_t v)
{
    uint32_t n = 0;
    while (v > 1u) {
        v >>= 1;
        n++;
    }
    return n;
}

bool cache_init(cache_t *c, const cache_config_t *cfg)
{
    if (!is_pow2(cfg->line_size) || cfg->line_size < CACHE_MIN_LINE || cfg->line_size > CACHE_MAX_LINE)
        return false;
    if (!is_pow2(cfg->line_count) || cfg->line_count < 2u)
        return false;
    if (!cfg->data || !cfg->tags || !cfg->dirty || !cfg->lru)
        return false;
    if (!cfg->backend.read_line || !cfg->backend.write_line)
        return false;
    /* one way must not span more than 1 MB (no cache of that size fits the Pico anyway) */
    if ((cfg->line_count >> 1) > (CACHE_MAX_LINE >> log2_u32(cfg->line_size)))
        return false;
    memset(c, 0, sizeof *c);
    c->tags = cfg->tags;
    c->data = cfg->data;
    c->dirty = cfg->dirty;
    c->lru = cfg->lru;
    c->line_shift = log2_u32(cfg->line_size);
    c->line_mask = cfg->line_size - 1u;
    c->line_count = cfg->line_count;
    c->sets = cfg->line_count >> 1;
    c->set_mask = c->sets - 1u;
    c->index_mask = (c->sets << c->line_shift) - 1u;
    c->backend = cfg->backend;
    for (uint32_t i = 0; i < c->line_count; i++) {
        c->tags[i] = CACHE_TAG_INVALID;
        c->dirty[i] = 0;
    }
    memset(c->lru, 0, c->sets);
    return true;
}

/* Miss: picks the victim slot of addr's set (the LRU way), writes it back if dirty, loads addr's line into
 * it. Returns the slot. Every fill bumps window_gen (a window may point into the replaced line). */
CPU_HOT CACHE_NOINLINE static uint32_t cache_fill(cache_t *c, uint32_t addr)
{
    uint32_t shift = c->line_shift;
    uint32_t ln = addr >> shift;
    uint32_t set = ln & c->set_mask;
    uint32_t slot = set;
    uint32_t way = c->lru[set];
    c->lru[set] = (uint8_t)(way ^ 1u);
    if (way)
        slot += c->sets;
    uint8_t *line = c->data + (slot << shift);
    uint32_t len = c->line_mask + 1u;
    if (c->dirty[slot]) {   /* only ever set on a valid line */
        c->backend.write_line(c->backend.ctx, c->tags[slot] << shift, line, len);
        c->writebacks++;
    }
    c->backend.read_line(c->backend.ctx, ln << shift, line, len);
    c->tags[slot] = ln;
    c->dirty[slot] = 0;
    c->misses++;
    c->window_gen++;
    return slot;
}

/* Slot holding addr's line (filled on a miss). */
CPU_HOT static inline uint32_t cache_lookup(cache_t *c, uint32_t addr)
{
    uint32_t ln = addr >> c->line_shift;
    uint32_t set = ln & c->set_mask;
    const uint32_t *t = c->tags;
    if (t[set] == ln) {
        CACHE_COUNT_HIT(c);
        c->lru[set] = 1;
        return set;
    }
    uint32_t s1 = set + c->sets;
    if (t[s1] == ln) {
        CACHE_COUNT_HIT(c);
        c->lru[set] = 0;
        return s1;
    }
    return cache_fill(c, addr);
}

/* Byte offset of addr inside the data array, given its slot. */
static inline uint32_t cache_offset(const cache_t *c, uint32_t slot, uint32_t addr)
{
    return (slot << c->line_shift) | (addr & c->line_mask);
}

/* ---- slow paths (miss, word across a line boundary): generic, out of line ----
 * Kept out of the hit-path functions so those stay leaf functions without a register save/restore. */

CPU_HOT CACHE_NOINLINE static uint8_t cache_slow_read8(cache_t *c, uint32_t addr)
{
    return c->data[cache_offset(c, cache_lookup(c, addr), addr)];
}

CPU_HOT CACHE_NOINLINE static void cache_slow_write8(cache_t *c, uint32_t addr, uint8_t v)
{
    uint32_t slot = cache_lookup(c, addr);
    c->dirty[slot] = 1;
    c->data[cache_offset(c, slot, addr)] = v;
}

CPU_HOT CACHE_NOINLINE static uint16_t cache_slow_read16(cache_t *c, uint32_t addr)
{
    if ((addr & c->line_mask) != c->line_mask) {   /* miss inside one line: one lookup (counts one miss) */
        const uint8_t *p = c->data + cache_offset(c, cache_lookup(c, addr), addr);
        return (uint16_t)(p[0] | p[1] << 8);
    }
    uint8_t lo = cache_slow_read8(c, addr);
    return (uint16_t)(lo | cache_slow_read8(c, (addr + 1u) & CACHE_ADDR_MASK) << 8);
}

CPU_HOT CACHE_NOINLINE static void cache_slow_write16(cache_t *c, uint32_t addr, uint16_t v)
{
    if ((addr & c->line_mask) != c->line_mask) {
        uint32_t slot = cache_lookup(c, addr);
        c->dirty[slot] = 1;
        uint8_t *p = c->data + cache_offset(c, slot, addr);
        p[0] = (uint8_t)v;
        p[1] = (uint8_t)(v >> 8);
        return;
    }
    cache_slow_write8(c, addr, (uint8_t)v);
    cache_slow_write8(c, (addr + 1u) & CACHE_ADDR_MASK, (uint8_t)(v >> 8));
}

CPU_HOT CACHE_NOINLINE static const uint8_t *cache_slow_fetch(cache_t *c, uint32_t lin, uint32_t *avail)
{
    uint32_t slot = cache_lookup(c, lin);
    *avail = c->line_mask + 1u - (lin & c->line_mask);
    return c->data + cache_offset(c, slot, lin);
}

/* ---- 2-way hit paths: way 0 = slot set, way 1 = slot set + sets (data offset + sets * line_size) ---- */

CPU_HOT uint8_t cache_2w_read8(void *ctx, uint32_t addr)
{
    cache_t *c = ctx;
    uint32_t off;
    if (CACHE_UNLIKELY(!cache_2w_hit(c, addr, &off)))
        return cache_slow_read8(c, addr);
    return c->data[off];
}

CPU_HOT uint16_t cache_2w_read16(void *ctx, uint32_t addr)
{
    cache_t *c = ctx;
    if (CACHE_UNLIKELY((addr & c->line_mask) == c->line_mask))
        return cache_slow_read16(c, addr);
    uint32_t off;
    if (CACHE_UNLIKELY(!cache_2w_hit(c, addr, &off)))
        return cache_slow_read16(c, addr);
    const uint8_t *p = c->data + off;
    return (uint16_t)(p[0] | p[1] << 8);
}

CPU_HOT void cache_2w_write8(void *ctx, uint32_t addr, uint8_t v)
{
    cache_t *c = ctx;
    uint32_t off;
    if (CACHE_UNLIKELY(!cache_2w_hit(c, addr, &off))) {
        cache_slow_write8(c, addr, v);
        return;
    }
    c->dirty[off >> c->line_shift] = 1;   /* off = slot * line_size + offset in line */
    c->data[off] = v;
}

CPU_HOT void cache_2w_write16(void *ctx, uint32_t addr, uint16_t v)
{
    cache_t *c = ctx;
    if (CACHE_UNLIKELY((addr & c->line_mask) == c->line_mask)) {
        cache_slow_write16(c, addr, v);
        return;
    }
    uint32_t off;
    if (CACHE_UNLIKELY(!cache_2w_hit(c, addr, &off))) {
        cache_slow_write16(c, addr, v);
        return;
    }
    c->dirty[off >> c->line_shift] = 1;
    uint8_t *p = c->data + off;
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

CPU_HOT const uint8_t *cache_2w_fetch_window(void *ctx, uint32_t lin, uint32_t *avail)
{
    cache_t *c = ctx;
    uint32_t off;
    if (CACHE_UNLIKELY(!cache_2w_hit(c, lin, &off)))
        return cache_slow_fetch(c, lin, avail);
    *avail = c->line_mask + 1u - (lin & c->line_mask);
    return c->data + off;
}

/* ---- maintenance, attach, convenience ---- */

void cache_flush(cache_t *c)
{
    uint32_t len = c->line_mask + 1u;
    for (uint32_t slot = 0; slot < c->line_count; slot++) {
        if (c->dirty[slot]) {
            c->backend.write_line(c->backend.ctx, c->tags[slot] << c->line_shift,
                                  c->data + (slot << c->line_shift), len);
            c->dirty[slot] = 0;
            c->writebacks++;
        }
    }
}

void cache_invalidate(cache_t *c)
{
    for (uint32_t slot = 0; slot < c->line_count; slot++) {
        c->tags[slot] = CACHE_TAG_INVALID;
        c->dirty[slot] = 0;
    }
    memset(c->lru, 0, c->sets);
    c->window_gen++;
}

void cache_bus_attach(cache_t *c, cpu_bus_t *bus)
{
    bus->ctx = c;
    bus->read8 = cache_2w_read8;
    bus->write8 = cache_2w_write8;
    bus->read16 = cache_2w_read16;
    bus->write16 = cache_2w_write16;
    bus->fetch_window = cache_2w_fetch_window;
    bus->window_gen = &c->window_gen;
}

uint8_t cache_read8(cache_t *c, uint32_t addr)
{
    return cache_2w_read8(c, addr);
}

void cache_write8(cache_t *c, uint32_t addr, uint8_t v)
{
    cache_2w_write8(c, addr, v);
}

/* ---- host array backend ---- */

static void array_read_line(void *ctx, uint32_t addr, uint8_t *buf, uint32_t len)
{
    cache_array_t *a = ctx;
    a->reads++;
    a->read_bytes += len;
    if (addr < a->size && len <= a->size - addr)
        memcpy(buf, a->mem + addr, len);
    else
        memset(buf, 0xFF, len);
}

static void array_write_line(void *ctx, uint32_t addr, const uint8_t *buf, uint32_t len)
{
    cache_array_t *a = ctx;
    a->writes++;
    a->write_bytes += len;
    if (addr < a->size && len <= a->size - addr)
        memcpy(a->mem + addr, buf, len);
}

void cache_array_init(cache_array_t *a, uint8_t *mem, uint32_t size)
{
    memset(a, 0, sizeof *a);
    a->mem = mem;
    a->size = size;
}

cache_backend_t cache_array_backend(cache_array_t *a)
{
    cache_backend_t b = {a, array_read_line, array_write_line};
    return b;
}

/* ---- backend without memory ---- */

static void zero_read_line(void *ctx, uint32_t addr, uint8_t *buf, uint32_t len)
{
    (void)ctx;
    (void)addr;
    memset(buf, 0, len);
}

static void zero_write_line(void *ctx, uint32_t addr, const uint8_t *buf, uint32_t len)
{
    (void)ctx;
    (void)addr;
    (void)buf;
    (void)len;
}

cache_backend_t cache_zero_backend(void)
{
    cache_backend_t b = {NULL, zero_read_line, zero_write_line};
    return b;
}
