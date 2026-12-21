/* test/unit/test_cpu_fastmem.c - the core's fast path for cache hits (cpu_fastmem_t, cpu_set_fastmem).
 * Every case runs twice on a machine over the test cache bus (test_cachebus.h: 4 KB, 32-byte lines, 2-way; here with
 * 64 KB of extended memory): with the fast path machine_init_bus sets up, and as the reference with it switched off
 * (cpu_set_fastmem(NULL) after the init). Both runs must end in the same guest-visible state (values, registers,
 * cycles, PSRAM after cache_flush) and in the same cache state (tags, dirty and LRU bytes, hits, misses, writebacks,
 * window_gen). A spy around the CPU's memory callbacks proves that the fast run really bypassed the bus for hits. */
#include <string.h>

#include "rp2atu/cache.h"
#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"
#include "rp2atu/machine.h"
#include "test_cachebus.h"
#include "test_cga_card_helper.h"
#include "test_suites.h"
#include "unity.h"

#define EXT_SIZE 0x10000u
#define PSRAM_SIZE (MACHINE_EXT_BASE + EXT_SIZE)
#define CODE_ORG 0x0100u

static uint8_t psram[PSRAM_SIZE];
static uint8_t psram_ref[PSRAM_SIZE];
static uint8_t rom[MACHINE_ROM_SIZE];
static test_cachebus_t cb;
static machine_t m;

/* ---- spy on the CPU's memory callbacks ---- */

static cpu_bus_t inner;
static unsigned bus_calls;

static uint8_t spy_rd8(void *ctx, uint32_t a) { bus_calls++; return inner.read8(ctx, a); }
static void spy_wr8(void *ctx, uint32_t a, uint8_t v) { bus_calls++; inner.write8(ctx, a, v); }
static uint16_t spy_rd16(void *ctx, uint32_t a) { bus_calls++; return inner.read16(ctx, a); }
static void spy_wr16(void *ctx, uint32_t a, uint16_t v) { bus_calls++; inner.write16(ctx, a, v); }
static const uint8_t *spy_window(void *ctx, uint32_t lin, uint32_t *avail)
{
    bus_calls++;
    return inner.fetch_window(ctx, lin, avail);
}

/* ---- machines ---- */

static void fill_rom(void)
{
    for (uint32_t i = 0; i < sizeof rom; i++)
        rom[i] = (uint8_t)(i * 7u + 3u);
    static const uint8_t reset_jump[] = {0xEA, 0x00, 0x01, 0x00, 0x00}; /* JMP FAR 0000:0100 */
    memcpy(&rom[0xFFF0], reset_jump, sizeof reset_jump);
}

/* The machine on the cache bus with 64 KB extended memory; psram filled with a pattern (code at 0000:0100 if given).
 * fast = false: the reference without the fast path. The spy wraps the CPU's memory callbacks. */
static void setup(bool fast, const uint8_t *code, size_t n)
{
    for (uint32_t i = 0; i < PSRAM_SIZE; i++)
        psram[i] = (uint8_t)(i * 13u + (i >> 8) + 7u);
    fill_rom();
    if (code != NULL)
        memcpy(&psram[CODE_ORG], code, n);
    test_cachebus_machine_init_ext(&cb, &m, psram, PSRAM_SIZE, EXT_SIZE, rom);
    if (!fast)
        cpu_set_fastmem(&m.cpu, NULL, 0u, 0u, 0u);
    inner = m.cpu.bus;
    m.cpu.bus.read8 = spy_rd8;
    m.cpu.bus.write8 = spy_wr8;
    m.cpu.bus.read16 = spy_rd16;
    m.cpu.bus.write16 = spy_wr16;
    m.cpu.bus.fetch_window = spy_window;
    bus_calls = 0u;
}

/* What one run leaves behind. */
typedef struct {
    uint32_t vals[24];    /* compared between both runs */
    unsigned nvals;
    uint32_t aux[4];      /* not compared (bus calls: they differ on purpose) */
    unsigned naux;
    unsigned bus_calls;
    uint32_t hits, misses, writebacks, window_gen;
    uint32_t tags[TEST_CACHE_LINES];
    uint8_t dirty[TEST_CACHE_LINES];
    uint8_t lru[TEST_CACHE_LINES / 2u];
    uint16_t r[8];
    uint16_t sreg[4];
    uint16_t ip, flags;
} snap_t;

static snap_t snap_fast, snap_ref;

static void val(snap_t *s, uint32_t v)
{
    TEST_ASSERT_TRUE(s->nvals < sizeof s->vals / sizeof s->vals[0]);
    s->vals[s->nvals++] = v;
}

static void aux(snap_t *s, uint32_t v)
{
    TEST_ASSERT_TRUE(s->naux < sizeof s->aux / sizeof s->aux[0]);
    s->aux[s->naux++] = v;
}

static void take(snap_t *s)
{
    s->bus_calls = bus_calls;
    s->hits = cb.cache.hits;
    s->misses = cb.cache.misses;
    s->writebacks = cb.cache.writebacks;
    s->window_gen = cb.cache.window_gen;
    memcpy(s->tags, cb.tags, sizeof s->tags);
    memcpy(s->dirty, cb.dirty, sizeof s->dirty);
    memcpy(s->lru, cb.lru, sizeof s->lru);
    memcpy(s->r, m.cpu.r, sizeof s->r);
    memcpy(s->sreg, m.cpu.sreg, sizeof s->sreg);
    s->ip = m.cpu.ip;
    s->flags = m.cpu.flags;
}

/* Runs a case with and without the fast path; afterwards snap_fast/snap_ref hold both ends, psram the fast run's
 * memory after cache_flush and psram_ref the reference's. Asserts the same state. */
static void run_both(void (*body)(snap_t *s), const uint8_t *code, size_t n)
{
    memset(&snap_ref, 0, sizeof snap_ref);
    setup(false, code, n);
    body(&snap_ref);
    take(&snap_ref);
    cache_flush(&cb.cache);
    memcpy(psram_ref, psram, sizeof psram_ref);

    memset(&snap_fast, 0, sizeof snap_fast);
    setup(true, code, n);
    body(&snap_fast);
    take(&snap_fast);
    cache_flush(&cb.cache);

    TEST_ASSERT_EQUAL_UINT32(snap_ref.nvals, snap_fast.nvals);
    TEST_ASSERT_EQUAL_HEX32_ARRAY(snap_ref.vals, snap_fast.vals, snap_ref.nvals > 0u ? snap_ref.nvals : 1u);
    TEST_ASSERT_EQUAL_UINT32(snap_ref.hits, snap_fast.hits);
    TEST_ASSERT_EQUAL_UINT32(snap_ref.misses, snap_fast.misses);
    TEST_ASSERT_EQUAL_UINT32(snap_ref.writebacks, snap_fast.writebacks);
    TEST_ASSERT_EQUAL_UINT32(snap_ref.window_gen, snap_fast.window_gen);
    TEST_ASSERT_EQUAL_HEX32_ARRAY(snap_ref.tags, snap_fast.tags, TEST_CACHE_LINES);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(snap_ref.dirty, snap_fast.dirty, TEST_CACHE_LINES);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(snap_ref.lru, snap_fast.lru, TEST_CACHE_LINES / 2u);
    TEST_ASSERT_EQUAL_HEX16_ARRAY(snap_ref.r, snap_fast.r, 8);
    TEST_ASSERT_EQUAL_HEX16_ARRAY(snap_ref.sreg, snap_fast.sreg, 4);
    TEST_ASSERT_EQUAL_HEX16(snap_ref.ip, snap_fast.ip);
    TEST_ASSERT_EQUAL_HEX16(snap_ref.flags, snap_fast.flags);
    TEST_ASSERT_EQUAL_MEMORY(psram_ref, psram, PSRAM_SIZE);
}

static uint16_t pat16(uint32_t lin) { return (uint16_t)(psram[lin] | psram[lin + 1u] << 8); }

/* ---- 1: wiring ---- */

static void test_fastmem_wired_by_machine_init_bus(void)
{
    setup(true, NULL, 0);
    TEST_ASSERT_EQUAL_PTR(&cb.cache, m.cpu.fm.cache);
    TEST_ASSERT_EQUAL_HEX32(MACHINE_RAM_SIZE, m.cpu.fm.lo_end);
    TEST_ASSERT_EQUAL_HEX32(MACHINE_EXT_BASE, m.cpu.fm.hi_base);
    TEST_ASSERT_EQUAL_HEX32(m.ext_end, m.cpu.fm.hi_end);
    TEST_ASSERT_EQUAL_HEX32(MACHINE_EXT_BASE + EXT_SIZE, m.ext_end);
    /* cpu_reset keeps it, cpu_set_fastmem with misaligned bounds or NULL switches it off (all bounds 0) */
    cpu_reset(&m.cpu);
    TEST_ASSERT_EQUAL_PTR(&cb.cache, m.cpu.fm.cache);
    cpu_set_fastmem(&m.cpu, &cb.cache, MACHINE_RAM_SIZE + 1u, MACHINE_EXT_BASE, m.ext_end);
    TEST_ASSERT_NULL(m.cpu.fm.cache);
    TEST_ASSERT_EQUAL_HEX32(0u, m.cpu.fm.lo_end | m.cpu.fm.hi_base | m.cpu.fm.hi_end);
    /* the plain test cache bus (no extended memory): an empty upper range */
    test_cachebus_machine_init(&cb, &m, psram, rom);
    TEST_ASSERT_EQUAL_PTR(&cb.cache, m.cpu.fm.cache);
    TEST_ASSERT_EQUAL_HEX32(MACHINE_EXT_BASE, m.cpu.fm.hi_end);
    /* the arrays: no cache, no fast path */
    machine_config_t cfg = {0u, test_cga_card()};
    machine_mem_t mem = {psram, rom, NULL};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    TEST_ASSERT_NULL(m.cpu.fm.cache);
    TEST_ASSERT_EQUAL_HEX32(0u, m.cpu.fm.lo_end | m.cpu.fm.hi_base | m.cpu.fm.hi_end);
}

/* ---- 2: reads ---- */

static void body_read(snap_t *s)
{
    cpu_set_sreg(&m.cpu, SEG_DS, 0x1000u);
    val(s, cpu_rd8(&m.cpu, SEG_DS, 0x0010u));  /* miss */
    unsigned before = bus_calls;
    val(s, cpu_rd8(&m.cpu, SEG_DS, 0x0011u));  /* hits */
    val(s, cpu_rd16(&m.cpu, SEG_DS, 0x0012u));
    val(s, cpu_rd16(&m.cpu, SEG_DS, 0x001Eu));
    aux(s, bus_calls - before);
    val(s, cpu_rd16(&m.cpu, SEG_DS, 0x0040u)); /* miss, then hit */
    val(s, cpu_rd16(&m.cpu, SEG_DS, 0x0042u));
    cpu_set_sreg(&m.cpu, SEG_DS, 0xFFFFu);       /* A20 on (power-up): extended memory */
    val(s, cpu_rd16(&m.cpu, SEG_DS, 0x0020u));
    val(s, cpu_rd8(&m.cpu, SEG_DS, 0x0021u));
}

static void test_fastmem_read_hit_same_state(void)
{
    run_both(body_read, NULL, 0);
    TEST_ASSERT_EQUAL_HEX32(psram[0x10010], snap_fast.vals[0]);
    TEST_ASSERT_EQUAL_HEX32(psram[0x10011], snap_fast.vals[1]);
    TEST_ASSERT_EQUAL_HEX32(pat16(0x10012), snap_fast.vals[2]);
    TEST_ASSERT_EQUAL_HEX32(pat16(0x1001E), snap_fast.vals[3]);
    TEST_ASSERT_EQUAL_HEX32(pat16(0x10040), snap_fast.vals[4]);
    TEST_ASSERT_EQUAL_HEX32(pat16(0x10042), snap_fast.vals[5]);
    TEST_ASSERT_EQUAL_HEX32(pat16(0x100010), snap_fast.vals[6]);
    TEST_ASSERT_EQUAL_HEX32(psram[0x100011], snap_fast.vals[7]);
    /* the three hits: the reference asked the bus three times, the fast path never */
    TEST_ASSERT_EQUAL_UINT32(3u, snap_ref.aux[0]);
    TEST_ASSERT_EQUAL_UINT32(0u, snap_fast.aux[0]);
}

/* ---- 3: writes ---- */

static void body_write(snap_t *s)
{
    cpu_set_sreg(&m.cpu, SEG_ES, 0x2000u);
    val(s, cpu_rd8(&m.cpu, SEG_ES, 0x0100u)); /* the line in the cache */
    unsigned before = bus_calls;
    cpu_wr8(&m.cpu, SEG_ES, 0x0101u, 0x5Au);
    cpu_wr16(&m.cpu, SEG_ES, 0x0104u, 0xBEEFu);
    aux(s, bus_calls - before);
    val(s, cb.dirty[cb.cache.tags[(0x20100u >> 5) & cb.cache.set_mask] == 0x20100u >> 5
                        ? (0x20100u >> 5) & cb.cache.set_mask
                        : ((0x20100u >> 5) & cb.cache.set_mask) + cb.cache.sets]);
    val(s, psram[0x20101]); /* write-back: not yet in the PSRAM */
    cpu_wr16(&m.cpu, SEG_ES, 0x0300u, 0x1234u); /* write miss: allocate */
}

static void test_fastmem_write_dirty_and_writeback(void)
{
    run_both(body_write, NULL, 0);
    TEST_ASSERT_EQUAL_UINT32(1u, snap_fast.vals[1]);             /* dirty */
    TEST_ASSERT_NOT_EQUAL(0x5Au, snap_fast.vals[2]);            /* not in the PSRAM before the flush */
    TEST_ASSERT_EQUAL_UINT32(0u, snap_fast.aux[0]);             /* both writes were hits */
    TEST_ASSERT_EQUAL_UINT32(2u, snap_ref.aux[0]);
    TEST_ASSERT_EQUAL_HEX8(0x5Au, psram[0x20101]);
    TEST_ASSERT_EQUAL_HEX8(0xEFu, psram[0x20104]);
    TEST_ASSERT_EQUAL_HEX8(0xBEu, psram[0x20105]);
    TEST_ASSERT_EQUAL_HEX8(0x34u, psram[0x20300]);
    TEST_ASSERT_EQUAL_HEX8(0x12u, psram[0x20301]);
}

/* ---- 4: a word across a line end ---- */

static void body_line_end(snap_t *s)
{
    cpu_set_sreg(&m.cpu, SEG_DS, 0x1000u);
    (void)cpu_rd8(&m.cpu, SEG_DS, 0x0000u); /* both lines cached */
    (void)cpu_rd8(&m.cpu, SEG_DS, 0x0020u);
    unsigned before = bus_calls;
    val(s, cpu_rd16(&m.cpu, SEG_DS, 0x001Fu));
    cpu_wr16(&m.cpu, SEG_DS, 0x003Fu, 0xC0DEu); /* second line cached, the third not */
    aux(s, bus_calls - before);
    val(s, cpu_rd16(&m.cpu, SEG_DS, 0x003Fu));
}

static void test_fastmem_word_at_line_end(void)
{
    run_both(body_line_end, NULL, 0);
    TEST_ASSERT_EQUAL_HEX32(pat16(0x1001F), snap_fast.vals[0]);
    TEST_ASSERT_EQUAL_UINT32(2u, snap_fast.aux[0]); /* both through the bus */
    TEST_ASSERT_EQUAL_HEX32(0xC0DEu, snap_fast.vals[1]);
    TEST_ASSERT_EQUAL_HEX8(0xDEu, psram[0x1003F]);
    TEST_ASSERT_EQUAL_HEX8(0xC0u, psram[0x10040]);
}

/* ---- 5: the video window ---- */

static void body_video(snap_t *s)
{
    uint32_t hits = cb.cache.hits, misses = cb.cache.misses;
    cpu_set_sreg(&m.cpu, SEG_ES, 0xB800u);
    cpu_wr8(&m.cpu, SEG_ES, 0x0000u, 0x44u);
    cpu_wr16(&m.cpu, SEG_ES, 0x0002u, 0x1F41u);
    val(s, cpu_rd8(&m.cpu, SEG_ES, 0x0000u));
    cpu_set_sreg(&m.cpu, SEG_ES, 0xA000u);
    cpu_wr8(&m.cpu, SEG_ES, 0x0000u, 0x55u); /* outside the text window: ignored by the card */
    val(s, cpu_rd8(&m.cpu, SEG_ES, 0x0000u));
    aux(s, bus_calls);
    val(s, (cb.cache.hits - hits) | (cb.cache.misses - misses));
    val(s, test_cga_text(0u));
    val(s, test_cga_text(2u));
}

static void test_fastmem_video_window_via_card(void)
{
    run_both(body_video, NULL, 0);
    TEST_ASSERT_EQUAL_HEX32(0x44u, snap_fast.vals[0]);
    TEST_ASSERT_EQUAL_HEX32(0xFFu, snap_fast.vals[1]);
    TEST_ASSERT_EQUAL_UINT32(5u, snap_fast.aux[0]); /* every access went to the card */
    TEST_ASSERT_EQUAL_UINT32(0u, snap_fast.vals[2]); /* never to the cache */
    TEST_ASSERT_EQUAL_HEX32(0x44u, snap_fast.vals[3]);
    TEST_ASSERT_EQUAL_HEX32(0x41u, snap_fast.vals[4]);
    TEST_ASSERT_EQUAL_UINT32(0u, snap_fast.misses);
}

/* ---- 6: ROM and open bus ---- */

static void body_rom(snap_t *s)
{
    cpu_set_sreg(&m.cpu, SEG_DS, 0xF000u);
    val(s, cpu_rd8(&m.cpu, SEG_DS, 0x0010u));
    cpu_wr8(&m.cpu, SEG_DS, 0x0010u, 0x99u); /* ignored */
    val(s, cpu_rd16(&m.cpu, SEG_DS, 0x0010u));
    /* the last line of the extended memory, then the first byte above ext_end (base set directly: real-mode segments
     * end at 10FFEFh) */
    m.cpu.seg_base[SEG_DS] = m.ext_end - 0x20u;
    val(s, cpu_rd16(&m.cpu, SEG_DS, 0x001Eu));
    val(s, cpu_rd8(&m.cpu, SEG_DS, 0x0020u));
    cpu_wr8(&m.cpu, SEG_DS, 0x0020u, 0x11u); /* ignored */
    val(s, cpu_rd16(&m.cpu, SEG_DS, 0x0020u));
    aux(s, bus_calls);
}

static void test_fastmem_rom_and_open_bus(void)
{
    run_both(body_rom, NULL, 0);
    TEST_ASSERT_EQUAL_HEX32(rom[0x0010], snap_fast.vals[0]);
    TEST_ASSERT_EQUAL_HEX32((uint32_t)(rom[0x0010] | rom[0x0011] << 8), snap_fast.vals[1]);
    TEST_ASSERT_EQUAL_HEX32(pat16(MACHINE_EXT_BASE + EXT_SIZE - 2u), snap_fast.vals[2]);
    TEST_ASSERT_EQUAL_HEX32(0xFFu, snap_fast.vals[3]);
    TEST_ASSERT_EQUAL_HEX32(0xFFFFu, snap_fast.vals[4]);
    TEST_ASSERT_EQUAL_UINT32(7u, snap_fast.aux[0]); /* all through the bus (the ext word: a miss) */
}

/* ---- 7: A20 ---- */

static void body_a20(snap_t *s)
{
    machine_set_a20(&m, MACHINE_A20_KBC, false);
    TEST_ASSERT_FALSE(machine_a20(&m));
    cpu_set_sreg(&m.cpu, SEG_DS, 0x0000u);
    (void)cpu_rd8(&m.cpu, SEG_DS, 0x0010u); /* the line of 00010h */
    cpu_set_sreg(&m.cpu, SEG_ES, 0xFFFFu);
    unsigned before = bus_calls;
    cpu_wr16(&m.cpu, SEG_ES, 0x0020u, 0x7E57u); /* 100010h -> 00010h */
    val(s, cpu_rd16(&m.cpu, SEG_DS, 0x0010u));
    aux(s, bus_calls - before);
    machine_set_a20(&m, MACHINE_A20_KBC, true);
    val(s, cpu_rd16(&m.cpu, SEG_ES, 0x0020u)); /* now the extended memory */
}

static void test_fastmem_a20_wrap(void)
{
    run_both(body_a20, NULL, 0);
    TEST_ASSERT_EQUAL_HEX32(0x7E57u, snap_fast.vals[0]);
    TEST_ASSERT_EQUAL_UINT32(0u, snap_fast.aux[0]); /* both hits on the low line */
    TEST_ASSERT_EQUAL_UINT32(2u, snap_ref.aux[0]);
    TEST_ASSERT_EQUAL_HEX32(pat16(0x100010), snap_fast.vals[1]);
    TEST_ASSERT_EQUAL_HEX8(0x57u, psram[0x10]);
    TEST_ASSERT_EQUAL_HEX8(0x7Eu, psram[0x11]);
}

/* ---- 8: code window ---- */

static void body_window(snap_t *s)
{
    uint32_t gen = cb.cache.window_gen;
    val(s, cpu_window_refill(&m.cpu, 0x30005u)); /* miss: the bus fills */
    val(s, cb.cache.window_gen - gen);
    val(s, (uint32_t)(m.cpu.win_ptr - cb.cache.data));
    val(s, m.cpu.win_len);
    gen = cb.cache.window_gen;
    unsigned before = bus_calls;
    val(s, cpu_window_refill(&m.cpu, 0x3000Au)); /* hit */
    val(s, (uint32_t)(m.cpu.win_ptr - cb.cache.data));
    val(s, m.cpu.win_len);
    val(s, m.cpu.win_lin);
    val(s, m.cpu.win_gen == gen);
    val(s, cb.cache.window_gen - gen);
    aux(s, bus_calls - before);
    val(s, cpu_window_refill(&m.cpu, 0x10001Fu)); /* extended memory: miss, then hit on the last byte */
    val(s, cpu_window_refill(&m.cpu, 0x10001Fu));
    val(s, m.cpu.win_len);
    val(s, cpu_window_refill(&m.cpu, 0xF0000u)); /* ROM: the machine's window */
    val(s, m.cpu.win_ptr == &rom[0]);
}

static void test_fastmem_fetch_window(void)
{
    run_both(body_window, NULL, 0);
    TEST_ASSERT_EQUAL_UINT32(1u, snap_fast.vals[0]);
    TEST_ASSERT_EQUAL_UINT32(1u, snap_fast.vals[1]);
    TEST_ASSERT_EQUAL_UINT32(32u - 5u, snap_fast.vals[3]);
    TEST_ASSERT_EQUAL_UINT32(1u, snap_fast.vals[4]);
    TEST_ASSERT_EQUAL_UINT32(snap_fast.vals[2] + 5u, snap_fast.vals[5]);
    TEST_ASSERT_EQUAL_UINT32(32u - 10u, snap_fast.vals[6]);
    TEST_ASSERT_EQUAL_HEX32(0x3000Au, snap_fast.vals[7]);
    TEST_ASSERT_EQUAL_UINT32(1u, snap_fast.vals[8]);
    TEST_ASSERT_EQUAL_UINT32(0u, snap_fast.vals[9]);  /* window_gen unchanged by a hit */
    TEST_ASSERT_EQUAL_UINT32(0u, snap_fast.aux[0]); /* the fast path did not ask the bus */
    TEST_ASSERT_EQUAL_UINT32(1u, snap_ref.aux[0]);
    TEST_ASSERT_EQUAL_UINT32(1u, snap_fast.vals[10]);
    TEST_ASSERT_EQUAL_UINT32(1u, snap_fast.vals[11]);
    TEST_ASSERT_EQUAL_UINT32(1u, snap_fast.vals[12]); /* the last byte of the line */
    TEST_ASSERT_EQUAL_UINT32(1u, snap_fast.vals[13]);
    TEST_ASSERT_EQUAL_UINT32(1u, snap_fast.vals[14]);
}

/* ---- 9: the descriptor cache's write watch ---- */

static uint32_t base_10(void)
{
    cpu_desc_t d;
    TEST_ASSERT_TRUE(cpu_286_fetch_desc(&m.cpu, 0x10u, &d));
    return cpu_desc_base(&d);
}

static void test_fastmem_desc_cache_watch(void)
{
    setup(true, NULL, 0);
    static const uint8_t d10[8] = {0xFF, 0xFF, 0x00, 0x00, 0x07, 0x93, 0x00, 0x00}; /* data 70000h */
    machine_copy_in(&m, 0x80010u, d10, sizeof d10);
    m.cpu.gdtr_base = 0x80000u;
    m.cpu.gdtr_limit = 0x0017u;
    cpu_desc_cache_flush(&m.cpu);
    TEST_ASSERT_EQUAL_HEX32(0x070000u, base_10());
    TEST_ASSERT_EQUAL_HEX32(0x070000u, base_10()); /* cached now */
    uint32_t hits = m.cpu.dc.stats.hits;
    TEST_ASSERT_EQUAL_UINT32(1u, hits);
    cpu_set_sreg(&m.cpu, SEG_DS, 0x8000u);
    bus_calls = 0u;
    cpu_wr8(&m.cpu, SEG_DS, 0x0014u, 0x06u); /* base 23..16, the line is cached */
    TEST_ASSERT_EQUAL_UINT32(0u, bus_calls);  /* through the fast path */
    TEST_ASSERT_EQUAL_HEX32(0x060000u, base_10());
    TEST_ASSERT_EQUAL_UINT32(hits, m.cpu.dc.stats.hits); /* fetched again, not from the descriptor cache */
}

/* ---- 10: a whole program ---- */

/* Real mode at 0000:0100 (the ROM's reset jump):
 *   mov ax,1000h / mov ds,ax / mov ax,2000h / mov es,ax / mov ax,3000h / mov ss,ax / mov sp,0100h
 *   xor si,si / xor di,di / mov cx,1000h / cld / rep movsw            ; 8 KB 10000h -> 20000h (evicts, writes back)
 *   mov cx,0400h / xor bx,bx
 * L: mov ax,[bx] / add ax,1234h / mov [es:bx+2001h],ax / push ax / pop dx / add bx,3 / loop L   ; odd words, stack
 *   mov ax,FFFFh / mov es,ax / mov [es:0010h],bx / mov cx,[es:0010h]  ; 100000h: extended memory (A20 on)
 *   mov word [es:002Fh],ABCDh                                          ; 10001Fh: a word across a line end
 *   mov byte [0010h],55h / hlt */
static const uint8_t PROG[] = {
    0xB8, 0x00, 0x10, 0x8E, 0xD8, 0xB8, 0x00, 0x20, 0x8E, 0xC0, 0xB8, 0x00, 0x30, 0x8E, 0xD0, 0xBC, 0x00, 0x01,
    0x31, 0xF6, 0x31, 0xFF, 0xB9, 0x00, 0x10, 0xFC, 0xF3, 0xA5,
    0xB9, 0x00, 0x04, 0x31, 0xDB,
    0x8B, 0x07, 0x05, 0x34, 0x12, 0x26, 0x89, 0x87, 0x01, 0x20, 0x50, 0x5A, 0x83, 0xC3, 0x03, 0xE2, 0xEF,
    0xB8, 0xFF, 0xFF, 0x8E, 0xC0, 0x26, 0x89, 0x1E, 0x10, 0x00, 0x26, 0x8B, 0x0E, 0x10, 0x00,
    0x26, 0xC7, 0x06, 0x2F, 0x00, 0xCD, 0xAB,
    0xC6, 0x06, 0x10, 0x00, 0x55, 0xF4};

static void body_program(snap_t *s)
{
    val(s, cpu_run(&m.cpu, 2000000u));
    val(s, m.cpu.halted);
    aux(s, bus_calls);
}

static void test_fastmem_program_equivalence(void)
{
    run_both(body_program, PROG, sizeof PROG);
    TEST_ASSERT_EQUAL_UINT32(1u, snap_fast.vals[1]);       /* ran to the HLT */
    TEST_ASSERT_EQUAL_HEX16(0x0C00u, snap_fast.r[REG_BX]); /* 400h passes of 3 */
    TEST_ASSERT_EQUAL_HEX16(0x0C00u, snap_fast.r[REG_CX]); /* read back from 100000h */
    TEST_ASSERT_EQUAL_HEX8(0x55u, psram[0x10010]);
    TEST_ASSERT_EQUAL_HEX8(0xCDu, psram[0x10001F]);
    TEST_ASSERT_EQUAL_HEX8(0xABu, psram[0x100020]);
    TEST_ASSERT_TRUE(snap_ref.writebacks > 0u);
    /* the fast run asked the bus far less (only misses, line-end words and the ROM) */
    TEST_ASSERT_TRUE(snap_fast.aux[0] * 4u < snap_ref.aux[0]);
}

void run_cpu_fastmem_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_fastmem_wired_by_machine_init_bus);
    RUN_TEST(test_fastmem_read_hit_same_state);
    RUN_TEST(test_fastmem_write_dirty_and_writeback);
    RUN_TEST(test_fastmem_word_at_line_end);
    RUN_TEST(test_fastmem_video_window_via_card);
    RUN_TEST(test_fastmem_rom_and_open_bus);
    RUN_TEST(test_fastmem_a20_wrap);
    RUN_TEST(test_fastmem_fetch_window);
    RUN_TEST(test_fastmem_desc_cache_watch);
    RUN_TEST(test_fastmem_program_equivalence);
}
