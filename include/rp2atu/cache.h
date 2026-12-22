/* cache.h - write-back cache for guest memory.
 *
 * Sits in front of a slow line-oriented backend (on the Pico: the SPI PSRAM) and serves the CPU core's bus
 * (cpu_bus_t). Geometry at init time: line size and line count (both powers of two), 2-way set associative with LRU
 * replacement; all storage comes from the caller (no malloc, no globals).
 * Write-back with write-allocate: a write miss fills the line first, dirty lines go back to the backend on
 * eviction or cache_flush().
 *
 * Addresses are 24-bit linear guest addresses (0..CACHE_ADDR_MASK, the AT's 16 MB). The backend sees the same
 * addresses, always line-aligned and one whole line per call. A line never crosses the top of the space (line size
 * <= 1 MB, aligned). Tags hold the full line number (addr >> line_shift, at most 22 bits), so lines above 1 MB that
 * share a set with lines below are told apart by the same single compare; the hit path does not depend on the address
 * width at all - only the second byte of a word at the top of the space (slow path) wraps with CACHE_ADDR_MASK.
 *
 * Layout (way-major): way w, set s is slot w * sets + s; its bytes are data[slot * line_size ..]. tags[slot]
 * holds the line number (addr >> line_shift) or CACHE_TAG_INVALID, dirty[slot] is 0/1, lru[s] is the way to replace
 * next in set s.
 *
 * Code window (cpu_bus_t.fetch_window): a pointer into the cached line plus the bytes left in that line. Writes
 * through the cache go into the same line, so the window is live; window_gen is bumped on every refill/eviction
 * and on cache_invalidate(). Writes that bypass the cache (to the backend directly, e.g. DMA into PSRAM) must be
 * followed by cache_invalidate() (after a cache_flush() if dirty lines must survive).
 *
 * the CPU core may serve hits itself (cpu_fastmem_t in cpu.h, cpu_set_fastmem) with cache_2w_hit below -
 * it reads tags/data/dirty live on every access and keeps no line pointer of its own (only the code window above,
 * guarded by window_gen), so every fill, eviction, flush or invalidation is seen at once.
 */
#ifndef RP2ATU_CACHE_H
#define RP2ATU_CACHE_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/cpu.h"

#define CACHE_ADDR_MASK 0xFFFFFFu     /* 24-bit linear addresses, 16 MB (the AT) */
#define CACHE_TAG_INVALID 0xFFFFFFFFu   /* never a line number: line_size >= 4 */
#define CACHE_MIN_LINE 4u
#define CACHE_MAX_LINE 0x100000u

/* Line-oriented backend: addr is line-aligned, len = line size. */
typedef struct {
    void *ctx;
    void (*read_line)(void *ctx, uint32_t addr, uint8_t *buf, uint32_t len);
    void (*write_line)(void *ctx, uint32_t addr, const uint8_t *buf, uint32_t len);
} cache_backend_t;

typedef struct {
    uint32_t line_size;   /* power of two, CACHE_MIN_LINE..CACHE_MAX_LINE */
    uint32_t line_count;  /* power of two, >= 2 (two ways); line_size * line_count is the cache size */
    uint8_t *data;        /* line_count * line_size bytes */
    uint32_t *tags;       /* line_count entries */
    uint8_t *dirty;       /* line_count entries */
    uint8_t *lru;         /* line_count / 2 entries */
    cache_backend_t backend;
} cache_config_t;

/* All fields read-only for users except the counters (may be reset to 0 at any time). The hot fields come first
 * (small load offsets on the Cortex-M0+). Named (struct cache) so that cpu.h can point at it (cpu_fastmem_t). */
typedef struct cache {
    uint32_t *tags;
    uint8_t *data;
    uint32_t line_shift;
    uint32_t set_mask;    /* sets - 1 */
    uint32_t index_mask;  /* sets * line_size - 1 = byte offset of addr inside one way */
    uint32_t line_mask;   /* line_size - 1 */
    uint32_t hits;        /* line lookups that hit (a word across a line boundary counts twice); stays 0 in a
                           * build with RP2AT_CACHE_NO_HIT_COUNT (cache.c) */
    uint8_t *dirty;
    uint8_t *lru;
    uint32_t sets;
    uint32_t misses;      /* line refills */
    uint32_t writebacks;  /* dirty lines written to the backend (eviction or flush) */
    uint32_t window_gen;  /* cpu_bus_t.window_gen */
    uint32_t line_count;
    cache_backend_t backend;
} cache_t;

#if defined(__GNUC__)
#define CACHE_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define CACHE_UNLIKELY(x) (x)
#endif

/* Hit counting (cache_t.hits) is a load/add/store on every hit; a build may switch it off with
 * RP2AT_CACHE_NO_HIT_COUNT (~3 instructions of a ~20-instruction hit path). hits then stays 0; misses
 * and writebacks are always counted (they sit on the slow path). The board's definition is PUBLIC on rp2atu_core_board,
 * so cache.c and the core's fast path (cpu.c) always agree. */
#if defined(RP2AT_CACHE_NO_HIT_COUNT)
#define CACHE_COUNT_HIT(c) ((void)(c))
#else
#define CACHE_COUNT_HIT(c) ((c)->hits++)
#endif

/* 2-way hit check, shared with the core's fast path (cpu.c, cpu_fastmem_t) - same hit check, same LRU/hit
 * bookkeeping: true if addr's line is cached, with *off = byte offset of addr in the data array (slot * line_size +
 * offset in line); counts the hit and updates the LRU way. A miss changes nothing (the caller's slow path looks the
 * line up again and fills it). Way 0 = slot set, way 1 = slot set + sets (data offset + sets * line_size). */
static inline bool cache_2w_hit(cache_t *c, uint32_t addr, uint32_t *off)
{
    uint32_t ln = addr >> c->line_shift;
    uint32_t set = ln & c->set_mask;
    const uint32_t *t = c->tags;
    if (t[set] == ln) {
        c->lru[set] = 1;
        *off = addr & c->index_mask;
    } else if (t[set + c->sets] == ln) {
        c->lru[set] = 0;
        *off = (addr & c->index_mask) + c->index_mask + 1u;
    } else {
        return false;
    }
    CACHE_COUNT_HIT(c);
    return true;
}

/* Checks the geometry (incl. line_size * sets <= 1 MB) and starts with all lines invalid.
 * false = invalid config (c untouched). */
bool cache_init(cache_t *c, const cache_config_t *cfg);

/* Writes every dirty line back (lines stay valid and clean; no window_gen change). */
void cache_flush(cache_t *c);
/* Drops every line WITHOUT writing it back (call cache_flush() first to keep dirty data); bumps window_gen. */
void cache_invalidate(cache_t *c);

/* Fills the memory callbacks of bus (ctx, read8/16, write8/16, fetch_window, window_gen) with this cache's
 * functions; the I/O callbacks (in/out/inta) are left alone. */
void cache_bus_attach(cache_t *c, cpu_bus_t *bus);

/* Bus callbacks (ctx = cache_t *, 2-way). read16/write16 handle a word across a line boundary (second byte at
 * (addr + 1) & CACHE_ADDR_MASK). */
uint8_t cache_2w_read8(void *ctx, uint32_t addr);
uint16_t cache_2w_read16(void *ctx, uint32_t addr);
void cache_2w_write8(void *ctx, uint32_t addr, uint8_t v);
void cache_2w_write16(void *ctx, uint32_t addr, uint16_t v);
const uint8_t *cache_2w_fetch_window(void *ctx, uint32_t lin, uint32_t *avail);

/* Convenience accessors for code outside the CPU (loaders, test harnesses). */
uint8_t cache_read8(cache_t *c, uint32_t addr);
void cache_write8(cache_t *c, uint32_t addr, uint8_t v);

/* Host backend: a plain byte array simulating the PSRAM, with access counting. Lines outside [0, size) read as
 * 0xFF and are dropped on write (counted all the same). */
typedef struct {
    uint8_t *mem;
    uint32_t size;
    uint32_t reads;        /* read_line calls */
    uint32_t writes;       /* write_line calls */
    uint32_t read_bytes;
    uint32_t write_bytes;
} cache_array_t;

void cache_array_init(cache_array_t *a, uint8_t *mem, uint32_t size);
cache_backend_t cache_array_backend(cache_array_t *a);

/* a backend without memory - reads 00h, drops writes. The board's guest memory when the PSRAM failed its
 * self-test: only what the cache holds survives (the halted POST's few lines). */
cache_backend_t cache_zero_backend(void);

#endif
