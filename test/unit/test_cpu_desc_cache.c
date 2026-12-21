/* test/unit/test_cpu_desc_cache.c - the protected-mode descriptor cache: hits without guest memory reads, emptied by
 * LGDT/LLDT/A20/flush, entries dropped by every write into their 8 bytes (core writes, the accessed bit, external
 * writes through cpu_desc_cache_write_check), never filled from A0000h-FFFFFh, and the protected-mode round trip
 * bit-identical with and without the cache.
 * Layout: code 1000:0100 (entered in real mode, CS keeps its real-mode cache in protected mode), stack 3000:1000, GDT at
 * 80000 - 08h data 60000 (rights 92h: not accessed), 10h data 70000, 18h LDT at 81000, 20h data alias of the GDT
 * (writable), 28h LDT2 at 82000; LDT/LDT2 entry 1 (selector 0Ch): data 50000/58000; GDT2 at 84000 (for LGDT): 10h data
 * 74000. GDTR images in the code segment: CS:0F00 -> GDT (limit 2Fh), CS:0F08 -> GDT2 (limit 17h).
 * The fill-condition edge cases run on a separate 16 MB bus (big_*), each with and without the cache. */
#include <string.h>

#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"
#include "pm_roundtrip.h"
#include "test_suites.h"
#include "unity.h"

#define MEM_SIZE (1u << 21)
static uint8_t mem[MEM_SIZE];
static uint32_t watch = 0xFFFFFFFFu;
static unsigned watch_writes;
static uint8_t rd8(void *ctx, uint32_t a) { (void)ctx; return mem[a & (MEM_SIZE - 1u)]; }
static void wr8(void *ctx, uint32_t a, uint8_t v)
{
    (void)ctx;
    a &= MEM_SIZE - 1u;
    watch_writes += a == watch;
    mem[a] = v;
}
static uint16_t rd16(void *ctx, uint32_t a) { return (uint16_t)(rd8(ctx, a) | rd8(ctx, a + 1u) << 8); }
static void wr16(void *ctx, uint32_t a, uint16_t v)
{
    wr8(ctx, a, (uint8_t)v);
    wr8(ctx, a + 1u, (uint8_t)(v >> 8));
}
static uint8_t in8(void *ctx, uint16_t p) { (void)ctx; (void)p; return 0xFF; }
static void out8(void *ctx, uint16_t p, uint8_t v) { (void)ctx; (void)p; (void)v; }
static uint16_t in16(void *ctx, uint16_t p) { (void)ctx; (void)p; return 0xFFFF; }
static void out16(void *ctx, uint16_t p, uint16_t v) { (void)ctx; (void)p; (void)v; }
static uint8_t inta(void *ctx) { (void)ctx; return 0x08; }
static const cpu_bus_t BUS = {NULL, rd8, wr8, rd16, wr16, in8, out8, in16, out16, inta, NULL, NULL};
static cpu_t c;

#define GDT 0x80000u
#define LDT 0x81000u
#define LDT2 0x82000u
#define GDT2 0x84000u
#define CODE_CS 0x1000u
#define CODE_IP 0x0100u

static void put_desc(uint32_t table, unsigned index, uint32_t base, uint16_t limit, uint8_t rights)
{
    uint8_t *d = &mem[table + index * 8u];
    d[0] = (uint8_t)limit;
    d[1] = (uint8_t)(limit >> 8);
    d[2] = (uint8_t)base;
    d[3] = (uint8_t)(base >> 8);
    d[4] = (uint8_t)(base >> 16);
    d[5] = rights;
    d[6] = 0;
    d[7] = 0;
}

/* copies code to CS:IP and runs `steps` instructions */
static void exec(const uint8_t *code, size_t n, unsigned steps)
{
    memcpy(&mem[c.seg_base[SEG_CS] + c.ip], code, n);
    for (unsigned i = 0u; i < steps; i++)
        cpu_step(&c);
}

static void pm_setup(void)
{
    memset(mem, 0, sizeof mem);
    put_desc(GDT, 1, 0x060000u, 0xFFFFu, 0x92u);
    put_desc(GDT, 2, 0x070000u, 0xFFFFu, 0x93u);
    put_desc(GDT, 3, LDT, 0x000Fu, 0x82u);
    put_desc(GDT, 4, GDT, 0xFFFFu, 0x93u);
    put_desc(GDT, 5, LDT2, 0x000Fu, 0x82u);
    put_desc(LDT, 1, 0x050000u, 0xFFFFu, 0x93u);
    put_desc(LDT2, 1, 0x058000u, 0xFFFFu, 0x93u);
    put_desc(GDT2, 2, 0x074000u, 0xFFFFu, 0x93u);
    static const uint8_t img[16] = {0x2F, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00,
                                    0x17, 0x00, 0x00, 0x40, 0x08, 0x00, 0x00, 0x00};
    memcpy(&mem[CODE_CS * 16u + 0x0F00u], img, sizeof img);
    cpu_init(&c, &BUS);
    cpu_set_a20(&c, true);
    cpu_set_sreg(&c, SEG_CS, CODE_CS);
    cpu_set_sreg(&c, SEG_SS, 0x3000u);
    c.r[REG_SP] = 0x1000u;
    c.ip = CODE_IP;
    static const uint8_t enter[] = {0x2E, 0x0F, 0x01, 0x16, 0x00, 0x0F, /* lgdt cs:[0F00h] */
                                    0xB8, 0x01, 0x00,                   /* mov ax, 1 */
                                    0x0F, 0x01, 0xF0};                  /* lmsw ax */
    exec(enter, sizeof enter, 3u);
    TEST_ASSERT_TRUE(cpu_286_pm(&c));
}

static cpu_desc_t fetch_ok(uint16_t sel)
{
    cpu_desc_t d;
    TEST_ASSERT_TRUE(cpu_286_fetch_desc(&c, sel, &d));
    return d;
}

static void test_hit_after_miss(void)
{
    pm_setup();
    static const uint8_t code[] = {0xB8, 0x10, 0x00, 0x8E, 0xD8, 0x8E, 0xC0, 0x8E, 0xD8}; /* ax=10h; ds; es; ds */
    exec(code, sizeof code, 4u);
    TEST_ASSERT_EQUAL_HEX32(0x070000u, c.seg_base[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX32(0x070000u, c.seg_base[SEG_ES]);
    TEST_ASSERT_EQUAL_UINT32(1u, c.dc.stats.misses);
    TEST_ASSERT_EQUAL_UINT32(2u, c.dc.stats.hits);
}

/* rights 92h: the first load writes the accessed bit (that write drops the entry), the second fills it, the third hits;
 * the bit is written once */
static void test_accessed_bit_written_once(void)
{
    pm_setup();
    watch = GDT + 8u + 5u;
    watch_writes = 0u;
    static const uint8_t code[] = {0xB8, 0x08, 0x00, 0x8E, 0xD8, 0x8E, 0xD8, 0x8E, 0xD8};
    exec(code, sizeof code, 4u);
    watch = 0xFFFFFFFFu;
    TEST_ASSERT_EQUAL_HEX8(0x93u, mem[GDT + 13u]);
    TEST_ASSERT_EQUAL_HEX8(0x93u, c.seg_rights[SEG_DS]);
    TEST_ASSERT_EQUAL_UINT(1u, watch_writes);
    TEST_ASSERT_EQUAL_UINT32(2u, c.dc.stats.misses);
    TEST_ASSERT_EQUAL_UINT32(1u, c.dc.stats.hits);
}

/* a guest byte write through the GDT alias (ES = 20h) into descriptor 10h's base 23..16 */
static void test_guest_write_invalidates(void)
{
    pm_setup();
    static const uint8_t code[] = {0xB8, 0x10, 0x00, 0x8E, 0xD8,             /* ds = 10h (cached) */
                                   0xB8, 0x20, 0x00, 0x8E, 0xC0,             /* es = GDT alias */
                                   0x26, 0xC6, 0x06, 0x14, 0x00, 0x06,       /* mov byte es:[0014h], 06h */
                                   0xB8, 0x10, 0x00, 0x8E, 0xD8};            /* ds = 10h again */
    exec(code, sizeof code, 7u);
    TEST_ASSERT_EQUAL_HEX32(0x060000u, c.seg_base[SEG_DS]);
    TEST_ASSERT_TRUE(c.dc.stats.invalidations >= 1u);
}

/* a word that starts one byte before a descriptor at the start of a 16-KB page (the page of addr - 1 is watched) */
static void test_word_before_page_start(void)
{
    pm_setup();
    c.gdtr_base = 0x83FF8u; /* entry 1 (08h) at 84000h */
    c.gdtr_limit = 0x000Fu;
    cpu_desc_cache_flush(&c);
    put_desc(0x83FF8u, 1, 0x050000u, 0xFFFFu, 0x93u);
    fetch_ok(0x08u);
    fetch_ok(0x08u);
    TEST_ASSERT_EQUAL_UINT32(1u, c.dc.stats.hits);
    cpu_set_sreg(&c, SEG_ES, 0x83F0u);   /* base 83F00h: offset FFh = 83FFFh */
    cpu_wr16(&c, SEG_ES, 0x00FFu, 0x3400u); /* 83FFFh = 00, 84000h (limit low) = 34h */
    cpu_desc_t d = fetch_ok(0x08u);
    TEST_ASSERT_EQUAL_HEX16(0xFF34u, cpu_desc_limit(&d));
}

static void test_external_write_check(void)
{
    pm_setup();
    fetch_ok(0x10u);
    fetch_ok(0x10u);
    mem[GDT + 0x14u] = 0x06u;
    cpu_desc_cache_write_check(&c, GDT + 0x14u, 1u);
    cpu_desc_t d = fetch_ok(0x10u);
    TEST_ASSERT_EQUAL_HEX32(0x060000u, cpu_desc_base(&d));
}

/* a write into the same 16-KB page but outside every cached descriptor keeps the entries */
static void test_write_elsewhere_in_page(void)
{
    pm_setup();
    fetch_ok(0x10u);
    cpu_desc_cache_write_check(&c, GDT + 0x28u, 2u);
    fetch_ok(0x10u);
    TEST_ASSERT_EQUAL_UINT32(1u, c.dc.stats.hits);
    TEST_ASSERT_EQUAL_UINT32(0u, c.dc.stats.invalidations);
}

static void test_lgdt_flushes(void)
{
    pm_setup();
    static const uint8_t code[] = {0xB8, 0x10, 0x00, 0x8E, 0xD8,             /* ds = 10h: 70000 */
                                   0x2E, 0x0F, 0x01, 0x16, 0x08, 0x0F,       /* lgdt cs:[0F08h] (GDT2) */
                                   0x8E, 0xD8};                              /* ds = 10h: 74000 */
    exec(code, 5u, 2u);
    TEST_ASSERT_EQUAL_HEX32(0x070000u, c.seg_base[SEG_DS]);
    exec(code + 5, sizeof code - 5u, 2u);
    TEST_ASSERT_EQUAL_HEX32(0x074000u, c.seg_base[SEG_DS]);
}

static void test_lldt_flushes(void)
{
    pm_setup();
    static const uint8_t a[] = {0xB8, 0x18, 0x00, 0x0F, 0x00, 0xD0,  /* lldt 18h */
                                0xB8, 0x0C, 0x00, 0x8E, 0xD8};       /* ds = 0Ch: 50000 */
    exec(a, sizeof a, 4u);
    TEST_ASSERT_EQUAL_HEX32(0x050000u, c.seg_base[SEG_DS]);
    static const uint8_t b[] = {0xB8, 0x28, 0x00, 0x0F, 0x00, 0xD0,  /* lldt 28h */
                                0xB8, 0x0C, 0x00, 0x8E, 0xD8};       /* ds = 0Ch: 58000 */
    exec(b, sizeof b, 4u);
    TEST_ASSERT_EQUAL_HEX32(0x058000u, c.seg_base[SEG_DS]);
}

/* a smaller table (limit changed directly + flush, as bios_at does): the selector is outside again */
static void test_limit_after_flush(void)
{
    pm_setup();
    fetch_ok(0x10u);
    c.gdtr_limit = 0x000Fu;
    cpu_desc_cache_flush(&c);
    cpu_desc_t d;
    TEST_ASSERT_FALSE(cpu_286_fetch_desc(&c, 0x10u, &d));
}

static void test_video_window_not_cached(void)
{
    pm_setup();
    c.gdtr_base = 0xB8000u;
    c.gdtr_limit = 0x000Fu;
    cpu_desc_cache_flush(&c);
    put_desc(0xB8000u, 1, 0x050000u, 0xFFFFu, 0x93u);
    uint32_t hits = c.dc.stats.hits;
    fetch_ok(0x08u);
    fetch_ok(0x08u);
    TEST_ASSERT_EQUAL_UINT32(hits, c.dc.stats.hits);
}

static void test_a20_flushes(void)
{
    pm_setup();
    fetch_ok(0x10u);
    uint32_t flushes = c.dc.stats.flushes;
    cpu_set_a20(&c, false);
    TEST_ASSERT_EQUAL_UINT32(flushes + 1u, c.dc.stats.flushes);
    fetch_ok(0x10u);
    TEST_ASSERT_EQUAL_UINT32(2u, c.dc.stats.misses);
    TEST_ASSERT_EQUAL_UINT32(0u, c.dc.stats.hits);
}

static void test_disabled(void)
{
    pm_setup();
    cpu_desc_cache_enable(&c, false);
    fetch_ok(0x10u);
    fetch_ok(0x10u);
    TEST_ASSERT_EQUAL_UINT32(0u, c.dc.stats.hits);
    TEST_ASSERT_EQUAL_UINT32(0u, c.dc.stats.misses);
}

/* pm_roundtrip (LGDT/LIDT, ring 3, call gate, INT 30h, #GP, LTR, task switch and back) with and without the cache:
 * same memory, registers, segment cache and cycles */
static uint8_t mem_off[MEM_SIZE];
static uint32_t roundtrip(bool cache)
{
    memset(mem, 0, sizeof mem);
    memcpy(&mem[PM_ROUNDTRIP_ORG], pm_roundtrip, sizeof pm_roundtrip);
    cpu_init(&c, &BUS);
    cpu_desc_cache_enable(&c, cache);
    cpu_set_a20(&c, true);
    cpu_set_sreg(&c, SEG_CS, 0x0000u);
    c.ip = PM_ROUNDTRIP_ORG;
    uint32_t cycles = 0u;
    for (int i = 0; i < 100 && (mem[PM_ROUNDTRIP_DONE] | mem[PM_ROUNDTRIP_DONE + 1u]) == 0u && !c.halted; i++)
        cycles += cpu_run(&c, 1000u);
    return cycles;
}

static void test_roundtrip_same_with_and_without_cache(void)
{
    uint32_t cyc_off = roundtrip(false);
    static cpu_t off;
    off = c;
    memcpy(mem_off, mem, sizeof mem);
    uint32_t cyc_on = roundtrip(true);
    TEST_ASSERT_EQUAL_UINT8(1u, mem[PM_ROUNDTRIP_DONE]);
    TEST_ASSERT_TRUE(c.dc.stats.hits > 0u);
    TEST_ASSERT_EQUAL_UINT32(cyc_off, cyc_on);
    TEST_ASSERT_EQUAL_MEMORY(mem_off, mem, sizeof mem);
    TEST_ASSERT_EQUAL_MEMORY(off.r, c.r, sizeof c.r);
    TEST_ASSERT_EQUAL_MEMORY(off.sreg, c.sreg, sizeof c.sreg);
    TEST_ASSERT_EQUAL_MEMORY(off.seg_base, c.seg_base, sizeof c.seg_base);
    TEST_ASSERT_EQUAL_MEMORY(off.seg_limit, c.seg_limit, sizeof c.seg_limit);
    TEST_ASSERT_EQUAL_MEMORY(off.seg_rights, c.seg_rights, sizeof c.seg_rights);
    TEST_ASSERT_EQUAL_HEX16(off.ip, c.ip);
    TEST_ASSERT_EQUAL_HEX16(off.flags, c.flags);
    TEST_ASSERT_EQUAL_UINT8(off.cpl, c.cpl);
    TEST_ASSERT_EQUAL_HEX16(off.tr, c.tr);
    TEST_ASSERT_EQUAL_HEX16(off.ldtr, c.ldtr);
}

/* GDT selector 08h and LDT selector 0Ch have the same index (1): both cached, in different slots, kept apart */
static void test_gdt_and_ldt_same_index(void)
{
    pm_setup();
    static const uint8_t code[] = {0xB8, 0x18, 0x00, 0x0F, 0x00, 0xD0}; /* lldt 18h */
    exec(code, sizeof code, 2u);
    put_desc(GDT, 1, 0x060000u, 0xFFFFu, 0x93u); /* accessed already: no write drops the entry */
    cpu_desc_cache_flush(&c);
    const uint32_t misses = c.dc.stats.misses, hits = c.dc.stats.hits; /* LLDT fetched 18h */
    cpu_desc_t g = fetch_ok(0x08u), l = fetch_ok(0x0Cu);
    TEST_ASSERT_EQUAL_HEX32(0x060000u, cpu_desc_base(&g));
    TEST_ASSERT_EQUAL_HEX32(0x050000u, cpu_desc_base(&l));
    g = fetch_ok(0x08u);
    l = fetch_ok(0x0Cu);
    TEST_ASSERT_EQUAL_HEX32(0x060000u, cpu_desc_base(&g));
    TEST_ASSERT_EQUAL_HEX32(0x050000u, cpu_desc_base(&l));
    TEST_ASSERT_EQUAL_UINT32(misses + 2u, c.dc.stats.misses);
    TEST_ASSERT_EQUAL_UINT32(hits + 2u, c.dc.stats.hits);
}

/* LDT selector 0Ch cached under LDT (50000), then a JMP to a TSS whose task has LDT2: DS = 0Ch now comes from LDT2
 * (58000). Extra GDT entries: 30h current TSS at 83000 (busy), 38h new TSS at 83100, 40h code base 10000. */
static void test_task_switch_refetches_ldt_selector(void)
{
    pm_setup();
    put_desc(GDT, 6, 0x083000u, 0x002Bu, 0x83u);
    put_desc(GDT, 7, 0x083100u, 0x002Bu, 0x81u);
    put_desc(GDT, 8, CODE_CS * 16u, 0xFFFFu, 0x9Bu);
    c.gdtr_limit = 0x0047u;
    cpu_desc_cache_flush(&c);
    c.tr = 0x30u;
    c.tss_base = 0x083000u;
    c.tss_limit = 0x002Bu;
    c.tss_rights = 0x83u;
    uint8_t *t = &mem[0x083100u];
    t[0x0E] = 0x00; /* IP 0200 */
    t[0x0F] = 0x02;
    t[0x10] = 0x02; /* FLAGS */
    t[0x1A] = 0x00; /* SP 0800 */
    t[0x1B] = 0x08;
    t[0x24] = 0x40; /* CS */
    t[0x26] = 0x10; /* SS */
    t[0x28] = 0x0C; /* DS: an LDT selector */
    t[0x2A] = 0x28; /* LDT2 */
    static const uint8_t code[] = {0xB8, 0x18, 0x00, 0x0F, 0x00, 0xD0, /* lldt 18h */
                                   0xB8, 0x0C, 0x00, 0x8E, 0xD8,       /* ds = 0Ch: 50000 (cached) */
                                   0xEA, 0x00, 0x00, 0x38, 0x00};      /* jmp 0038:0000 (task switch) */
    exec(code, sizeof code, 4u);
    TEST_ASSERT_EQUAL_HEX32(0x050000u, c.seg_base[SEG_DS]);
    exec(code + 11, sizeof code - 11u, 1u);
    TEST_ASSERT_EQUAL_HEX16(0x0038u, c.tr);
    TEST_ASSERT_EQUAL_HEX16(0x0028u, c.ldtr);
    TEST_ASSERT_EQUAL_HEX16(0x0200u, c.ip);
    TEST_ASSERT_EQUAL_HEX32(0x058000u, c.seg_base[SEG_DS]);
}

/* ---- edge cases of the fill condition: a 16 MB bus whose word write wraps like machine.c's
 * (second byte at (a + 1) & addr_mask) and whose video window A0000-BFFFF reads through a card state ---- */
#define BIG_SIZE (1u << 24)
static uint8_t big[BIG_SIZE];
static uint8_t video_xor; /* models a read-map change of the card: what a read of A0000-BFFFF returns */
static uint8_t big_rd8(void *ctx, uint32_t a)
{
    (void)ctx;
    a &= BIG_SIZE - 1u;
    return (a >= 0xA0000u && a < 0xC0000u) ? (uint8_t)(big[a] ^ video_xor) : big[a];
}
static void big_wr8(void *ctx, uint32_t a, uint8_t v)
{
    (void)ctx;
    big[a & (BIG_SIZE - 1u)] = v;
}
static uint16_t big_rd16(void *ctx, uint32_t a)
{
    return (uint16_t)(big_rd8(ctx, a) | big_rd8(ctx, (a + 1u) & c.addr_mask) << 8);
}
static void big_wr16(void *ctx, uint32_t a, uint16_t v)
{
    big_wr8(ctx, a, (uint8_t)v);
    big_wr8(ctx, (a + 1u) & c.addr_mask, (uint8_t)(v >> 8));
}
static const cpu_bus_t BIG_BUS = {NULL, big_rd8, big_wr8, big_rd16, big_wr16, in8, out8, in16, out16, inta, NULL, NULL};

static void big_desc(uint32_t at, uint32_t base, uint8_t rights)
{
    const uint8_t d[8] = {0xFF, 0xFF, (uint8_t)base, (uint8_t)(base >> 8), (uint8_t)(base >> 16), rights, 0, 0};
    for (unsigned i = 0u; i < 8u; i++)
        big[(at + i) & (BIG_SIZE - 1u)] = d[i];
}

/* protected mode by hand: A20 policy (off mask, A20 on/off), GDT at gdt (limit 0Fh), an LDT at ldt (one entry) */
static void big_setup(bool cache, uint32_t off_mask, bool a20, uint32_t gdt, uint32_t ldt)
{
    cpu_init(&c, &BIG_BUS);
    cpu_desc_cache_enable(&c, cache);
    cpu_set_a20_policy(&c, off_mask, 0xFFFFFFu);
    cpu_set_a20(&c, a20);
    c.msw |= 1u;
    c.gdtr_base = gdt;
    c.gdtr_limit = 0x000Fu;
    c.ldt_base = ldt;
    c.ldt_limit = 0x0007u;
    c.ldt_rights = 0x82u;
    cpu_desc_cache_flush(&c);
}

/* fetch sel, a core write (byte, or word with the bus's wrap) of v at linear lin, fetch sel again; returns the second
 * descriptor. ES base = lin - FFFE (masked by the core), offset FFFE: no segment wrap. */
static cpu_desc_t big_fetch_write_fetch(uint16_t sel, uint32_t lin, uint16_t v, bool word)
{
    cpu_desc_t d;
    TEST_ASSERT_TRUE(cpu_286_fetch_desc(&c, sel, &d));
    cpu_set_sreg(&c, SEG_ES, 0x0000u);
    c.seg_base[SEG_ES] = lin - 0xFFFEu;
    if (word)
        cpu_wr16(&c, SEG_ES, 0xFFFEu, v);
    else
        cpu_wr8(&c, SEG_ES, 0xFFFEu, (uint8_t)v);
    TEST_ASSERT_TRUE(cpu_286_fetch_desc(&c, sel, &d));
    return d;
}

/* P1: AT policy, A20 off (EFFFFFh): a descriptor at 2FFFFC takes bytes 4..7 from 200000; a write there is seen */
static cpu_desc_t p1_run(bool cache)
{
    memset(big, 0, sizeof big);
    big_desc(0x2FFFFCu, 0x123456u, 0x93u);
    big[0x200000u] = 0x12u; /* bytes 4..7 as the masked reads see them */
    big[0x200001u] = 0x93u;
    big_setup(cache, 0xEFFFFFu, false, 0x2FFFF4u, 0u);
    return big_fetch_write_fetch(0x08u, 0x200000u, 0x34u, false);
}

/* P2: a descriptor at 9FFFC reaches into the video window; the card's read result changes without a memory write */
static cpu_desc_t p2_run(bool cache)
{
    memset(big, 0, sizeof big);
    video_xor = 0u;
    big_desc(0x9FFFCu, 0x123456u, 0x93u);
    big_setup(cache, 0xFFFFFu, true, 0x9FFF4u, 0u);
    cpu_desc_t d;
    TEST_ASSERT_TRUE(cpu_286_fetch_desc(&c, 0x08u, &d));
    video_xor = 0x01u;
    TEST_ASSERT_TRUE(cpu_286_fetch_desc(&c, 0x08u, &d));
    video_xor = 0u;
    return d;
}

/* P3: A20 on, LDT entry at linear 0; a word write at FFFFFF wraps onto its byte 0 */
static cpu_desc_t p3_run(bool cache)
{
    memset(big, 0, sizeof big);
    big_desc(0x000000u, 0x123456u, 0x93u);
    big_setup(cache, 0xEFFFFFu, true, 0x1000u, 0u);
    return big_fetch_write_fetch(0x04u, 0xFFFFFFu, 0x2200u, true);
}

/* P4: AT policy, A20 off: LDT entry at 0, a word write at 0FFFFF wraps onto its byte 0 */
static cpu_desc_t p4_run(bool cache)
{
    memset(big, 0, sizeof big);
    big_desc(0x000000u, 0x123456u, 0x93u);
    big_setup(cache, 0xEFFFFFu, false, 0x1000u, 0u);
    return big_fetch_write_fetch(0x04u, 0x0FFFFFu, 0x2200u, true);
}

/* P5: AT policy, A20 off: LDT entry at 200000, a word write at 2FFFFF wraps (bit-20 carry) onto its byte 0 */
static cpu_desc_t p5_run(bool cache)
{
    memset(big, 0, sizeof big);
    big_desc(0x200000u, 0x123456u, 0x93u);
    big_setup(cache, 0xEFFFFFu, false, 0x1000u, 0x200000u);
    return big_fetch_write_fetch(0x04u, 0x2FFFFFu, 0x2200u, true);
}

static void same_with_and_without_cache(cpu_desc_t (*run)(bool))
{
    cpu_desc_t off = run(false);
    cpu_desc_t on = run(true);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(off.b, on.b, 8);
    TEST_ASSERT_EQUAL_HEX32(off.addr, on.addr);
}

static void test_a20_off_bit20_carry_not_cached(void) { same_with_and_without_cache(p1_run); }
static void test_straddle_into_video_window_not_cached(void) { same_with_and_without_cache(p2_run); }
static void test_wrap_onto_zero_a20_on(void) { same_with_and_without_cache(p3_run); }
static void test_wrap_onto_zero_a20_off(void) { same_with_and_without_cache(p4_run); }
static void test_wrap_onto_2mb_a20_off(void) { same_with_and_without_cache(p5_run); }

void run_cpu_desc_cache_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_hit_after_miss);
    RUN_TEST(test_accessed_bit_written_once);
    RUN_TEST(test_guest_write_invalidates);
    RUN_TEST(test_word_before_page_start);
    RUN_TEST(test_external_write_check);
    RUN_TEST(test_write_elsewhere_in_page);
    RUN_TEST(test_lgdt_flushes);
    RUN_TEST(test_lldt_flushes);
    RUN_TEST(test_limit_after_flush);
    RUN_TEST(test_video_window_not_cached);
    RUN_TEST(test_a20_flushes);
    RUN_TEST(test_disabled);
    RUN_TEST(test_roundtrip_same_with_and_without_cache);
    RUN_TEST(test_gdt_and_ldt_same_index);
    RUN_TEST(test_task_switch_refetches_ldt_selector);
    RUN_TEST(test_a20_off_bit20_carry_not_cached);
    RUN_TEST(test_straddle_into_video_window_not_cached);
    RUN_TEST(test_wrap_onto_zero_a20_on);
    RUN_TEST(test_wrap_onto_zero_a20_off);
    RUN_TEST(test_wrap_onto_2mb_a20_off);
}
