/* cpu_286_pm.c - 80286 protected mode, in steps (the section headers below refer to them).
 * Step 3a: descriptor access (GDT/LDT) and the protected-mode-only instructions - 0F00 group (SLDT, STR, LLDT, LTR,
 * VERR, VERW), LAR, LSL, ARPL. Step 3b: segment register loads with protection checks. Step 5b: far transfers - call
 * gates, the call to an inner and the return to an outer privilege level. Access checks: cpu.c (step 4). Step 5a:
 * FLAGS in protected mode (IOPL/NT); the IOPL/CPL 0 checks themselves are inline (cpu_internal.h). Step 5c: the IDT,
 * step 6: tasks, step 7: double fault and shutdown.
 * Behaviour after the Intel 80286 Programmer's Reference Manual (1987); cold path in real mode (none of this runs
 * there). Under a protected-mode guest (Windows 3.x) the descriptor fetch, the segment loads and the far
 * CALL/RET/IRET are hot - they run from RAM (CPU_HOT); task switches, LOADALL and the exceptions stay in flash. */
#include <setjmp.h>
#include <string.h>

#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"

#ifdef RP2AT_STRING_STATS
#define DC_STAT(f) (c->dc.stats.f++)
#else
#define DC_STAT(f) ((void)0)
#endif

static uint8_t phys_rd8(const cpu_t *c, uint32_t addr)
{
    return c->bus.read8(c->bus.ctx, addr & c->addr_mask);
}

/* Every direct (unsegmented) write of this file: descriptor bits, TSS words - through the descriptor cache's watch.
 * CPU_HOT: called from seg_commit / cs_commit (accessed bit) under a protected-mode guest. */
CPU_HOT static void phys_wr8(cpu_t *c, uint32_t addr, uint8_t v)
{
    addr &= c->addr_mask;
    cpu_dc_note_write(c, addr);
    c->bus.write8(c->bus.ctx, addr, v);
}

/* Descriptor cache (cpu.h cpu_desc_cache_t): set / clear the write-watch bit of the 16-KB page holding lin */
static inline void dc_mark(cpu_t *c, uint32_t lin)
{
    uint32_t p = (lin >> CPU_DC_PAGE_SHIFT) & (CPU_DC_MAP_WORDS * 32u - 1u);
    c->dc.map[p >> 5] |= 1u << (p & 31u);
}

static inline void dc_unmark(cpu_t *c, uint32_t lin)
{
    uint32_t p = (lin >> CPU_DC_PAGE_SHIFT) & (CPU_DC_MAP_WORDS * 32u - 1u);
    c->dc.map[p >> 5] &= ~(1u << (p & 31u));
}

void cpu_desc_cache_flush(cpu_t *c)
{
    for (unsigned i = 0u; i < CPU_DC_ENTRIES; i++)
        c->dc.e[i].tag = CPU_DC_EMPTY;
    memset(c->dc.map, 0, sizeof c->dc.map);
    DC_STAT(flushes);
}

void cpu_desc_cache_enable(cpu_t *c, bool on)
{
    cpu_desc_cache_flush(c);
    c->dc.enabled = on;
}

/* A write of n bytes at lin hit a watched page: drop every entry it overlaps and clear the page bits of the dropped
 * entries, then set the bits of every remaining entry again (they may share those pages). Bits of other pages stay
 * (e.g. left by evicted entries): the map is a superset, which only costs a false alarm - same page, no overlap -
 * that leaves entries and map as they are. No memset: this runs from RAM. */
CPU_HOT void cpu_dc_write_hit(cpu_t *c, uint32_t lin, uint32_t n)
{
    bool dropped = false;
    for (unsigned i = 0u; i < CPU_DC_ENTRIES; i++) {
        cpu_dc_entry_t *e = &c->dc.e[i];
        if (e->tag != CPU_DC_EMPTY && lin < e->addr + 8u && e->addr < lin + n) {
            e->tag = CPU_DC_EMPTY;
            dc_unmark(c, e->addr - 1u);
            dc_unmark(c, e->addr + 7u);
            DC_STAT(invalidations);
            dropped = true;
        }
    }
    if (dropped)
        for (unsigned i = 0u; i < CPU_DC_ENTRIES; i++)
            if (c->dc.e[i].tag != CPU_DC_EMPTY) {
                dc_mark(c, c->dc.e[i].addr - 1u);   /* in range: see the fill condition in cpu_286_fetch_desc */
                dc_mark(c, c->dc.e[i].addr + 7u);
            }
}

void cpu_desc_cache_write_check(cpu_t *c, uint32_t lin, uint32_t n)
{
    if (n == 0u)
        return;
    uint32_t last = lin + n - 1u;
    for (uint32_t p = lin >> CPU_DC_PAGE_SHIFT; p <= (last >> CPU_DC_PAGE_SHIFT) && p < CPU_DC_MAP_WORDS * 32u; p++)
        if (((c->dc.map[p >> 5] >> (p & 31u)) & 1u) != 0u) {
            cpu_dc_write_hit(c, lin, n);
            return;
        }
}

CPU_HOT bool cpu_286_fetch_desc(cpu_t *c, uint16_t sel, cpu_desc_t *d)
{
    const uint16_t tag = (uint16_t)(sel & 0xFFFCu);
    cpu_dc_entry_t *e = &c->dc.e[((sel >> 3) ^ ((sel & 4u) << 1)) & (CPU_DC_ENTRIES - 1u)];
    if (e->tag == tag) {   /* a hit - valid because every table/mask change empties the cache */
        memcpy(d->b, e->b, sizeof d->b);
        d->addr = e->addr;
        DC_STAT(hits);
        return true;
    }
    uint32_t index = sel & 0xFFF8u;
    uint32_t base;
    if ((sel & 4u) != 0u) {   /* TI: local descriptor table */
        if (c->ldt_rights == 0u || index + 7u > c->ldt_limit)
            return false;
        base = c->ldt_base;
    } else {
        if (index + 7u > c->gdtr_limit)
            return false;
        base = c->gdtr_base;
    }
    d->addr = (base + index) & c->addr_mask;
    for (unsigned i = 0u; i < 8u; i++)
        d->b[i] = phys_rd8(c, d->addr + i);
    if (c->dc.enabled) {
        DC_STAT(misses);
        /* Cached only if (a) none of the 8 bytes lies in the video/ROM window A0000h-FFFFFh (reads there may have
         * side effects or depend on card state), and (b) the 9 bytes addr - 1 .. addr + 7 keep their linear addresses
         * under the mask (no carry out of it: no 1 MB / 16 MB wrap, no bit-20 carry with the AT's A20-off mask
         * EFFFFFh). (b) makes [addr, addr + 8) exactly the bytes read, and the only word write that can reach byte 0
         * is the one at addr - 1 (a wrapping word write lands on a 1 MB-aligned address, which (b) excludes - that
         * includes addr 0), so the page bits of addr - 1 and addr + 7 catch every write into the entry. */
        const uint32_t first = d->addr - 1u, last = d->addr + 7u;
        if ((last < 0xA0000u || d->addr >= 0x100000u) && ((first | last) & ~c->addr_mask) == 0u) {
            e->tag = tag;
            memcpy(e->b, d->b, sizeof e->b);
            e->addr = d->addr;
            dc_mark(c, first);
            dc_mark(c, last);
        }
    }
    return true;
}

void cpu_286_mark_accessed(cpu_t *c, cpu_desc_t *d)
{
    if ((d->b[5] & CPU_DESC_A) == 0u) {
        d->b[5] = (uint8_t)(d->b[5] | CPU_DESC_A);
        phys_wr8(c, d->addr + 5u, d->b[5]);
    }
}

static void set_zf(cpu_t *c, bool on)
{
    c->flags = on ? (uint16_t)(c->flags | FLAG_ZF) : (uint16_t)(c->flags & (uint16_t)~FLAG_ZF);
}

/* Error code of a selector-related fault: the selector with RPL cleared (TI kept, EXT = 0). */
static uint16_t sel_code(uint16_t sel)
{
    return (uint16_t)(sel & 0xFFFCu);
}

/* LAR/LSL/VERR/VERW privilege rule: a conforming code segment is always visible, everything else needs
 * DPL >= CPL and DPL >= RPL. */
static bool visible(const cpu_t *c, uint16_t sel, const cpu_desc_t *d)
{
    uint8_t r = cpu_desc_rights(d);
    if ((r & (CPU_DESC_S | CPU_DESC_CODE | CPU_DESC_CONF)) == (CPU_DESC_S | CPU_DESC_CODE | CPU_DESC_CONF))
        return true;
    uint8_t dpl = cpu_desc_dpl(d);
    return dpl >= c->cpl && dpl >= (sel & 3u);
}

/* LLDT: CPL 0; a null selector leaves no valid LDT; otherwise a present LDT descriptor in the GDT. Every fault is
 * followed by a return: cpu_fault_code returns when no cpu_run is active. */
static void lldt(cpu_t *c, uint16_t sel)
{
    if (c->cpl != 0u) {
        cpu_fault_code(c, CPU_EXC_GP, 0u);
        return;
    }
    if ((sel & 0xFFFCu) == 0u) {
        c->ldtr = sel;
        c->ldt_base = 0u;
        c->ldt_limit = 0u;
        c->ldt_rights = 0u;
        cpu_desc_cache_flush(c);   /* the LDT entries are gone */
        return;
    }
    cpu_desc_t d;
    if ((sel & 4u) != 0u || !cpu_286_fetch_desc(c, sel, &d) ||
        (cpu_desc_rights(&d) & (CPU_DESC_S | 0x0Fu)) != CPU_SYS_LDT) {
        cpu_fault_code(c, CPU_EXC_GP, sel_code(sel));
        return;
    }
    if ((cpu_desc_rights(&d) & CPU_DESC_P) == 0u) {
        cpu_fault_code(c, CPU_EXC_NP, sel_code(sel));
        return;
    }
    c->ldtr = sel;
    c->ldt_base = cpu_desc_base(&d);
    c->ldt_limit = cpu_desc_limit(&d);
    c->ldt_rights = cpu_desc_rights(&d);
    cpu_desc_cache_flush(c);   /* a new LDT */
}

/* LTR: CPL 0; a present, available 286 TSS in the GDT, which becomes busy (type 1 -> 3, written back). Faults
 * followed by a return as in lldt. */
static void ltr(cpu_t *c, uint16_t sel)
{
    if (c->cpl != 0u || (sel & 0xFFFCu) == 0u) {
        cpu_fault_code(c, CPU_EXC_GP, 0u);
        return;
    }
    cpu_desc_t d;
    if ((sel & 4u) != 0u || !cpu_286_fetch_desc(c, sel, &d) ||
        (cpu_desc_rights(&d) & (CPU_DESC_S | 0x0Fu)) != CPU_SYS_TSS) {
        cpu_fault_code(c, CPU_EXC_GP, sel_code(sel));
        return;
    }
    if ((cpu_desc_rights(&d) & CPU_DESC_P) == 0u) {
        cpu_fault_code(c, CPU_EXC_NP, sel_code(sel));
        return;
    }
    d.b[5] = (uint8_t)(d.b[5] | 0x02u);   /* busy */
    phys_wr8(c, d.addr + 5u, d.b[5]);
    c->tr = sel;
    c->tss_base = cpu_desc_base(&d);
    c->tss_limit = cpu_desc_limit(&d);
    c->tss_rights = d.b[5];
}

/* VERR/VERW: ZF = the segment is readable resp. writable at the current privilege (no fault for a bad selector, the
 * present bit is not checked). */
static void verify(cpu_t *c, uint16_t sel, bool write)
{
    cpu_desc_t d;
    bool ok = (sel & 0xFFFCu) != 0u && cpu_286_fetch_desc(c, sel, &d) &&
              (cpu_desc_rights(&d) & CPU_DESC_S) != 0u && visible(c, sel, &d);
    if (ok) {
        uint8_t r = cpu_desc_rights(&d);
        bool code = (r & CPU_DESC_CODE) != 0u;
        ok = write ? (!code && (r & CPU_DESC_RW) != 0u) : (!code || (r & CPU_DESC_RW) != 0u);
    }
    set_zf(c, ok);
}

void cpu_286_group_0f00(cpu_t *c)
{
    cpu_modrm_t m;
    cpu_decode_modrm(c, &m);
    switch (m.reg) {
    case 0: cpu_rm_write16(c, &m, c->ldtr); break;                      /* SLDT */
    case 1: cpu_rm_write16(c, &m, c->tr); break;                        /* STR */
    case 2: lldt(c, cpu_rm_read16(c, &m)); break;                       /* LLDT */
    case 3: ltr(c, cpu_rm_read16(c, &m)); break;                        /* LTR */
    case 4: verify(c, cpu_rm_read16(c, &m), false); break;              /* VERR */
    case 5: verify(c, cpu_rm_read16(c, &m), true); break;               /* VERW */
    default: cpu_fault(c, CPU_EXC_UD); break;
    }
}

/* LAR r16, r/m16: access rights byte into bits 15..8 (bits 7..0 cleared); LSL r16, r/m16: the limit. ZF = valid:
 * selector not null, inside its table, visible (see visible()), and a type the instruction accepts - every code/data
 * segment; system descriptors: LAR all defined 286 types (TSS, LDT, gates), LSL only TSS and LDT. */
void cpu_286_lar_lsl(cpu_t *c, bool lsl)
{
    cpu_modrm_t m;
    cpu_decode_modrm(c, &m);
    uint16_t sel = cpu_rm_read16(c, &m);
    cpu_desc_t d;
    bool ok = (sel & 0xFFFCu) != 0u && cpu_286_fetch_desc(c, sel, &d) && visible(c, sel, &d);
    if (ok && (cpu_desc_rights(&d) & CPU_DESC_S) == 0u) {
        unsigned type = cpu_desc_rights(&d) & 0x0Fu;
        unsigned last = lsl ? CPU_SYS_TSS_BUSY : CPU_SYS_TRAP_GATE;
        ok = type >= CPU_SYS_TSS && type <= last;
    }
    if (ok)
        c->r[m.reg] = lsl ? cpu_desc_limit(&d) : (uint16_t)(cpu_desc_rights(&d) << 8);
    set_zf(c, ok);
}

/* ARPL r/m16, r16: raise the RPL of the destination selector to that of the source (ZF = 1), else ZF = 0. */
void cpu_286_arpl(cpu_t *c)
{
    cpu_modrm_t m;
    cpu_decode_modrm(c, &m);
    uint16_t dst = cpu_rm_read16(c, &m);
    uint16_t src = c->r[m.reg];
    if ((dst & 3u) < (src & 3u)) {
        cpu_rm_write16(c, &m, (uint16_t)((dst & 0xFFFCu) | (src & 3u)));
        set_zf(c, true);
    } else {
        set_zf(c, false);
    }
}

/* ---- Segment register loads (step 3b) ---- */

/* Raises the fault; false for the callers' early return (cpu_fault_code returns when no 286 run is active). */
static bool fail(cpu_t *c, uint8_t vector, uint16_t code)
{
    cpu_fault_code(c, vector, code);
    return false;
}

/* The checks pass: accessed bit, then selector and cache. The only writer of sreg[] besides cpu_seg_load_real* and
 * LOADALL (it is the protected-mode half of cpu_load_sreg). */
CPU_HOT static void seg_commit(cpu_t *c, int seg, uint16_t sel, cpu_desc_t *d)
{
    cpu_286_mark_accessed(c, d);
    c->sreg[seg] = sel;
    c->seg_base[seg] = cpu_desc_base(d);
    c->seg_limit[seg] = cpu_desc_limit(d);
    c->seg_rights[seg] = cpu_desc_rights(d);
    cpu_seg_access_update(c, seg);
}

/* DS/ES (non-null): a data segment or a readable code segment, visible at max(CPL, RPL) unless conforming code;
 * else #GP(sel); not present #NP(sel). */
static bool check_data(cpu_t *c, uint16_t sel, cpu_desc_t *d)
{
    if (!cpu_286_fetch_desc(c, sel, d))
        return fail(c, CPU_EXC_GP, sel_code(sel));
    uint8_t r = cpu_desc_rights(d);
    if ((r & CPU_DESC_S) == 0u || (r & (CPU_DESC_CODE | CPU_DESC_RW)) == CPU_DESC_CODE || !visible(c, sel, d))
        return fail(c, CPU_EXC_GP, sel_code(sel));
    if ((r & CPU_DESC_P) == 0u)
        return fail(c, CPU_EXC_NP, sel_code(sel));
    return true;
}

/* SS: null #GP(0); RPL = CPL, a writable data segment with DPL = CPL, else #GP(sel); not present #SS(sel). */
static bool check_stack(cpu_t *c, uint16_t sel, cpu_desc_t *d)
{
    if ((sel & 0xFFFCu) == 0u)
        return fail(c, CPU_EXC_GP, 0u);
    if (!cpu_286_fetch_desc(c, sel, d) || (sel & 3u) != c->cpl)
        return fail(c, CPU_EXC_GP, sel_code(sel));
    uint8_t r = cpu_desc_rights(d);
    if ((r & (CPU_DESC_S | CPU_DESC_CODE | CPU_DESC_RW)) != (CPU_DESC_S | CPU_DESC_RW) || cpu_desc_dpl(d) != c->cpl)
        return fail(c, CPU_EXC_GP, sel_code(sel));
    if ((r & CPU_DESC_P) == 0u)
        return fail(c, CPU_EXC_SS, sel_code(sel));
    return true;
}

/* Set DS/ES to the null selector (unusable: rights 0, limit 0 - an access faults, step 4). */
static void seg_null(cpu_t *c, int seg, uint16_t sel)
{
    c->sreg[seg] = sel;
    c->seg_base[seg] = 0u;
    c->seg_limit[seg] = 0u;
    c->seg_rights[seg] = 0u;
    cpu_seg_access_update(c, seg);
}

static bool conforming(const cpu_desc_t *d)
{
    return (cpu_desc_rights(d) & CPU_DESC_CONF) != 0u;
}

/* The descriptor of a new CS: null #GP(0); outside its table or not a code segment #GP(sel). Present and privilege
 * are the callers' business (the order of the checks decides which fault comes first). */
CPU_HOT static bool fetch_code(cpu_t *c, uint16_t sel, cpu_desc_t *d)
{
    if ((sel & 0xFFFCu) == 0u)
        return fail(c, CPU_EXC_GP, 0u);
    if (!cpu_286_fetch_desc(c, sel, d) ||
        (cpu_desc_rights(d) & (CPU_DESC_S | CPU_DESC_CODE)) != (CPU_DESC_S | CPU_DESC_CODE))
        return fail(c, CPU_EXC_GP, sel_code(sel));
    return true;
}

/* Last checks of every far transfer: the code segment present (#NP(sel)), the new IP inside its limit (#GP(0)). */
static bool code_ready(cpu_t *c, uint16_t sel, const cpu_desc_t *d, uint16_t ip)
{
    if ((cpu_desc_rights(d) & CPU_DESC_P) == 0u)
        return fail(c, CPU_EXC_NP, sel_code(sel));
    if (ip > cpu_desc_limit(d))
        return fail(c, CPU_EXC_GP, 0u);
    return true;
}

/* CS gets the selector with RPL = CPL (set c->cpl first when the level changes). */
CPU_HOT static void cs_commit(cpu_t *c, uint16_t sel, cpu_desc_t *d)
{
    seg_commit(c, SEG_CS, (uint16_t)((sel & 0xFFFCu) | c->cpl), d);
}

/* Whether the bytes [first, first + size) lie inside the segment of descriptor d (expand-down aware), before it is
 * loaded - the stack checks of the privilege changes. */
static bool desc_range_ok(const cpu_desc_t *d, uint16_t first, unsigned size)
{
    uint32_t lo = first;
    uint32_t hi = lo + size - 1u;
    uint32_t limit = cpu_desc_limit(d);
    if ((cpu_desc_rights(d) & (CPU_DESC_CODE | CPU_DESC_CONF)) == CPU_DESC_CONF)
        return lo > limit && hi <= 0xFFFFu;   /* expand-down */
    return hi <= limit;
}

/* A new stack segment for privilege level `level` (inner call: from the TSS, `vec` = #TS; return to an outer level:
 * from the stack, `vec` = #GP): RPL = DPL = level, a writable data segment, else vec(sel) (null: vec(0)); not present
 * #SS(sel). `ext` (0/1) goes into the error code: 1 while delivering an external event or exception (step 5c). */
static bool check_new_stack(cpu_t *c, uint16_t sel, cpu_desc_t *d, unsigned level, uint8_t vec, uint16_t ext)
{
    if ((sel & 0xFFFCu) == 0u)
        return fail(c, vec, ext);
    if (!cpu_286_fetch_desc(c, sel, d) || (sel & 3u) != level)
        return fail(c, vec, (uint16_t)(sel_code(sel) | ext));
    uint8_t r = cpu_desc_rights(d);
    if ((r & (CPU_DESC_S | CPU_DESC_CODE | CPU_DESC_RW)) != (CPU_DESC_S | CPU_DESC_RW) || cpu_desc_dpl(d) != level)
        return fail(c, vec, (uint16_t)(sel_code(sel) | ext));
    if ((r & CPU_DESC_P) == 0u)
        return fail(c, CPU_EXC_SS, (uint16_t)(sel_code(sel) | ext));
    return true;
}

/* ---- Tasks (step 6) ---- */

/* Word of the current TSS (inner stacks, saved state), read / written without segment checks. 286 TSS: 00 back link,
 * 02-0C SP0/SS0..SP2/SS2, 0E IP, 10 FLAGS, 12-20 AX CX DX BX SP BP SI DI, 22 ES, 24 CS, 26 SS, 28 DS, 2A LDT. */
static uint16_t tss_word(const cpu_t *c, unsigned off)
{
    uint32_t a = c->tss_base + off;
    return (uint16_t)(c->bus.read8(c->bus.ctx, a & c->addr_mask) |
                      (c->bus.read8(c->bus.ctx, (a + 1u) & c->addr_mask) << 8));
}

static void tss_put(cpu_t *c, unsigned off, uint16_t v)
{
    uint32_t a = c->tss_base + off;
    phys_wr8(c, a, (uint8_t)v);
    phys_wr8(c, a + 1u, (uint8_t)(v >> 8));
}

enum { TASK_JMP, TASK_CALL, TASK_IRET, TASK_INT };

/* A fault of the new task, raised after the switch (loading its LDT and segment registers). */
typedef struct {
    bool pending;
    uint8_t vec;
    uint16_t code;
} task_fault_t;

#define TSS_MIN_LIMIT 0x002Bu
enum { TSS_LINK = 0x00, TSS_IP = 0x0E, TSS_FLAGS = 0x10, TSS_REGS = 0x12, TSS_ES = 0x22, TSS_LDT = 0x2A };

static void desc_write_rights(cpu_t *c, const cpu_desc_t *d)
{
    phys_wr8(c, d->addr + 5u, d->b[5]);
}

/* The new task's LDT, CS, SS, DS, ES (selectors in sel[], the registers already hold them, unusable): LDT - null or
 * an LDT descriptor in the GDT, present, else #TS(sel); CS - a code segment, conforming DPL <= RPL, else DPL = RPL
 * (#TS(sel)), present (#NP), IP inside its limit (#GP(0)); SS - as a stack for the new CPL (#TS, not present #SS);
 * DS/ES - null, or data / readable code visible at max(CPL, RPL) unless conforming (#TS), present (#NP). */
static void task_load_segments(cpu_t *c, const uint16_t *sel)
{
    uint16_t ldt = sel[0];
    cpu_desc_t d;
    cpu_desc_cache_flush(c);   /* the new task brings its own LDT */
    c->ldt_rights = 0u;   /* no valid LDT until the new one passed (not the old task's) */
    if ((ldt & 0xFFFCu) != 0u) {
        if ((ldt & 4u) != 0u || !cpu_286_fetch_desc(c, ldt, &d) ||
            (cpu_desc_rights(&d) & (CPU_DESC_P | CPU_DESC_S | 0x0Fu)) != (CPU_DESC_P | CPU_SYS_LDT)) {
            fail(c, CPU_EXC_TS, sel_code(ldt));
            return;
        }
        c->ldt_base = cpu_desc_base(&d);
        c->ldt_limit = cpu_desc_limit(&d);
        c->ldt_rights = cpu_desc_rights(&d);
    }
    uint16_t cs = sel[2];
    if ((cs & 0xFFFCu) == 0u || !cpu_286_fetch_desc(c, cs, &d) ||
        (cpu_desc_rights(&d) & (CPU_DESC_S | CPU_DESC_CODE)) != (CPU_DESC_S | CPU_DESC_CODE) ||
        (conforming(&d) ? cpu_desc_dpl(&d) > c->cpl : cpu_desc_dpl(&d) != c->cpl)) {
        fail(c, CPU_EXC_TS, sel_code(cs));
        return;
    }
    if (!code_ready(c, cs, &d, c->ip))
        return;
    seg_commit(c, SEG_CS, cs, &d);
    if (!check_new_stack(c, sel[3], &d, c->cpl, CPU_EXC_TS, 0u))
        return;
    seg_commit(c, SEG_SS, sel[3], &d);
    static const int data_seg[2] = {SEG_DS, SEG_ES};
    for (unsigned i = 0u; i < 2u; i++) {
        int seg = data_seg[i];
        uint16_t s = sel[seg == SEG_DS ? 4 : 1];
        if ((s & 0xFFFCu) == 0u) {
            seg_null(c, seg, s);
            continue;
        }
        if (!cpu_286_fetch_desc(c, s, &d)) {
            fail(c, CPU_EXC_TS, sel_code(s));
            return;
        }
        uint8_t r = cpu_desc_rights(&d);
        if ((r & CPU_DESC_S) == 0u || (r & (CPU_DESC_CODE | CPU_DESC_RW)) == CPU_DESC_CODE || !visible(c, s, &d)) {
            fail(c, CPU_EXC_TS, sel_code(s));
            return;
        }
        if ((r & CPU_DESC_P) == 0u) {
            fail(c, CPU_EXC_NP, sel_code(s));
            return;
        }
        seg_commit(c, seg, s, &d);
    }
}

/* task_load_segments under a jump buffer of its own: its faults belong to the new task (reported in *tf). */
static void task_load_guarded(cpu_t *c, const uint16_t *sel, task_fault_t *tf)
{
    jmp_buf jb;
    void *outer = c->fault_jmp;
    c->fault_jmp = &jb;
    if (setjmp(jb) != 0) {
        c->fault_jmp = outer;
        c->fault_write = false;
        tf->pending = true;
        tf->vec = c->fault_vector;
        tf->code = c->fault_has_code ? c->fault_code : 0u;
        return;
    }
    task_load_segments(c, sel);
    c->fault_jmp = outer;
}

/* Task switch to the TSS selected by sel (JMP/CALL on a TSS or task gate, INT through a task gate, IRET with NT).
 * Before the switch (faults leave everything as it was): sel in the GDT, an available TSS (IRET: a busy one), else
 * #GP(sel) (IRET: #TS(sel)); present (#NP(sel)); limit >= 2B (#TS(sel)); the old TSS large enough (#TS(TR)). The
 * switch: the state into the old TSS (IP = c->ip, the return address; IRET saves NT = 0), busy bit of the old TSS
 * cleared (JMP, IRET), of the new one set (not IRET), back link = old TR and NT set (CALL, INT), TR and its cache,
 * MSW.TS set, registers, FLAGS, IP and the selectors from the new TSS, CPL = RPL of the new CS. Then the segment
 * checks of the new task - a fault there is reported in *tf, to be raised in the new task. Returns false after a
 * fault before the switch. */
static bool task_switch(cpu_t *c, uint16_t sel, int how, task_fault_t *tf)
{
    tf->pending = false;
    uint8_t bad = how == TASK_IRET ? CPU_EXC_TS : CPU_EXC_GP;
    cpu_desc_t d;
    if ((sel & 0xFFFCu) == 0u || (sel & 4u) != 0u || !cpu_286_fetch_desc(c, sel, &d))
        return fail(c, bad, sel_code(sel));
    unsigned type = cpu_desc_rights(&d) & (CPU_DESC_S | 0x0Fu);
    if (type != (how == TASK_IRET ? CPU_SYS_TSS_BUSY : CPU_SYS_TSS))
        return fail(c, bad, sel_code(sel));
    if ((cpu_desc_rights(&d) & CPU_DESC_P) == 0u)
        return fail(c, CPU_EXC_NP, sel_code(sel));
    if (cpu_desc_limit(&d) < TSS_MIN_LIMIT)
        return fail(c, CPU_EXC_TS, sel_code(sel));
    if (c->tss_limit < TSS_LDT - 1u)
        return fail(c, CPU_EXC_TS, sel_code(c->tr));
    /* old task */
    uint16_t fl = c->flags;
    if (how == TASK_IRET)
        fl = (uint16_t)(fl & (uint16_t)~FLAG_NT);
    tss_put(c, TSS_IP, c->ip);
    tss_put(c, TSS_FLAGS, fl);
    for (unsigned i = 0u; i < 8u; i++)
        tss_put(c, TSS_REGS + 2u * i, c->r[i]);
    for (int seg = SEG_ES; seg <= SEG_DS; seg++)
        tss_put(c, TSS_ES + 2u * (unsigned)seg, c->sreg[seg]);
    cpu_desc_t od;
    if ((how == TASK_JMP || how == TASK_IRET) && cpu_286_fetch_desc(c, c->tr, &od)) {
        od.b[5] = (uint8_t)(od.b[5] & ~0x02u);   /* not busy */
        desc_write_rights(c, &od);
    }
    if (how != TASK_IRET) {
        d.b[5] = (uint8_t)(d.b[5] | 0x02u);   /* busy */
        desc_write_rights(c, &d);
    }
    uint16_t old_tr = c->tr;
    /* new task */
    c->tr = sel;
    c->tss_base = cpu_desc_base(&d);
    c->tss_limit = cpu_desc_limit(&d);
    c->tss_rights = d.b[5];
    if (how == TASK_CALL || how == TASK_INT)
        tss_put(c, TSS_LINK, old_tr);
    c->msw = (uint16_t)(c->msw | CPU_MSW_TS);
    c->ip = tss_word(c, TSS_IP);
    fl = (uint16_t)((tss_word(c, TSS_FLAGS) & (FLAGS_WRITABLE | FLAG_IOPL | FLAG_NT)) | FLAGS_286_FIXED);
    if (how == TASK_CALL || how == TASK_INT)
        fl = (uint16_t)(fl | FLAG_NT);
    c->flags = fl;
    for (unsigned i = 0u; i < 8u; i++)
        c->r[i] = tss_word(c, TSS_REGS + 2u * i);
    uint16_t sels[5];
    sels[0] = tss_word(c, TSS_LDT);
    for (int seg = SEG_ES; seg <= SEG_DS; seg++) {
        sels[1 + seg] = tss_word(c, TSS_ES + 2u * (unsigned)seg);
        seg_null(c, seg, sels[1 + seg]);   /* the selector, unusable until its check passed */
    }
    c->ldtr = sels[0];
    c->cpl = (uint8_t)(sels[1 + SEG_CS] & 3u);
    c->attn = true;   /* new FLAGS (TF, IF) */
    task_load_guarded(c, sels, tf);
    return true;
}

/* Task switch started by an instruction (JMP, CALL, IRET): a fault of the new task is raised with the new task's
 * CS:IP as the faulting instruction. */
static void task_from_insn(cpu_t *c, uint16_t sel, int how)
{
    task_fault_t tf;
    if (!task_switch(c, sel, how, &tf) || !tf.pending)
        return;
    c->insn_ip = c->ip;
    cpu_fault_code(c, tf.vec, tf.code);
}

/* Target of a far JMP/CALL: a code segment directly, or a call gate (then *gate holds the gate and sel/off are
 * replaced by its target). Checks: code segment - conforming DPL <= CPL, else RPL <= CPL and DPL = CPL (#GP(sel));
 * call gate - DPL >= max(CPL, RPL) (#GP(gate)), present (#NP(gate)), target a code segment with DPL <= CPL (#GP),
 * for a JMP DPL = CPL unless conforming (no privilege change through JMP). TSS (DPL >= max(CPL, RPL), else #GP(sel))
 * and task gate (DPL as for a call gate, present): *task = the TSS selector, for task_switch (its own checks).
 * Returns false after a fault. */
CPU_HOT static bool far_target(cpu_t *c, uint16_t *sel, uint16_t *off, cpu_desc_t *d, cpu_desc_t *gate,
                               bool call, uint16_t *task)
{
    uint16_t s = *sel;
    *task = 0u;
    if ((s & 0xFFFCu) == 0u)
        return fail(c, CPU_EXC_GP, 0u);
    if (!cpu_286_fetch_desc(c, s, d))
        return fail(c, CPU_EXC_GP, sel_code(s));
    uint8_t r = cpu_desc_rights(d);
    gate->b[5] = 0u;   /* no gate */
    if ((r & CPU_DESC_S) != 0u) {
        uint8_t dpl = cpu_desc_dpl(d);
        bool ok = (r & CPU_DESC_CODE) != 0u &&
                  (conforming(d) ? dpl <= c->cpl : ((s & 3u) <= c->cpl && dpl == c->cpl));
        if (!ok)
            return fail(c, CPU_EXC_GP, sel_code(s));
        return code_ready(c, s, d, *off);
    }
    unsigned type = r & 0x0Fu;
    uint8_t gdpl = cpu_desc_dpl(d);
    bool tss = type == CPU_SYS_TSS || type == CPU_SYS_TSS_BUSY;
    if (!tss && type != CPU_SYS_TASK_GATE && type != CPU_SYS_CALL_GATE)
        return fail(c, CPU_EXC_GP, sel_code(s));
    if (gdpl < c->cpl || gdpl < (s & 3u))
        return fail(c, CPU_EXC_GP, sel_code(s));
    if (tss) {
        *task = s;   /* busy / present / limit: task_switch */
        return true;
    }
    if ((r & CPU_DESC_P) == 0u)
        return fail(c, CPU_EXC_NP, sel_code(s));
    if (type == CPU_SYS_TASK_GATE) {
        *task = (uint16_t)(d->b[2] | (d->b[3] << 8));
        if ((*task & 0xFFFCu) == 0u)
            return fail(c, CPU_EXC_GP, sel_code(*task));
        return true;
    }
    *gate = *d;
    uint16_t t = (uint16_t)(gate->b[2] | (gate->b[3] << 8));
    uint16_t toff = (uint16_t)(gate->b[0] | (gate->b[1] << 8));
    if (!fetch_code(c, t, d))
        return false;
    uint8_t dpl = cpu_desc_dpl(d);
    bool ok = dpl <= c->cpl && (call || conforming(d) || dpl == c->cpl);
    if (!ok)
        return fail(c, CPU_EXC_GP, sel_code(t));
    if (!code_ready(c, t, d, toff))
        return false;
    *sel = t;
    *off = toff;
    return true;
}

void cpu_286_far_jump_pm(cpu_t *c, uint16_t sel, uint16_t off)
{
    cpu_desc_t d;
    cpu_desc_t gate;
    uint16_t task;
    if (!far_target(c, &sel, &off, &d, &gate, false, &task))
        return;
    if (task != 0u) {
        task_from_insn(c, task, TASK_JMP);
        return;
    }
    cs_commit(c, sel, &d);
    c->ip = off;
}

CPU_HOT void cpu_286_load_sreg_pm(cpu_t *c, int seg, uint16_t sel)
{
    cpu_desc_t d;
    switch (seg) {
    case SEG_CS:   /* not reached: far transfers have their own entries (a load of CS alone = JMP to CS:IP) */
        cpu_286_far_jump_pm(c, sel, c->ip);
        break;
    case SEG_SS:
        if (check_stack(c, sel, &d))
            seg_commit(c, SEG_SS, sel, &d);
        break;
    default:
        if ((sel & 0xFFFCu) == 0u)
            seg_null(c, seg, sel);   /* allowed in DS/ES; the access fault follows in cpu_seg_check */
        else if (check_data(c, sel, &d))
            seg_commit(c, seg, sel, &d);
        break;
    }
}

void cpu_286_pop_sreg_pm(cpu_t *c, int seg)
{
    uint16_t v = cpu_rd16(c, SEG_SS, c->r[REG_SP]);
    cpu_286_load_sreg_pm(c, seg, v);
    c->r[REG_SP] = (uint16_t)(c->r[REG_SP] + 2u);
}

/* CALL through a call gate to an inner level (target DPL < CPL, non-conforming): new SS:SP for that level from the
 * TSS (offset 2 + 4 * DPL; beyond the TSS limit #TS(TR); SS invalid #TS(SS), not present #SS(SS)), room on it for
 * the old SS:SP, the parameters and CS:IP (#SS(SS)), parameters read from the old stack (#SS(0) via cpu_rd16) - all
 * before anything changes. Then: CPL = DPL, new stack, push old SS, old SP, the gate's word count of parameters (same
 * order as on the old stack), old CS, old IP; jump. */
static void call_inner(cpu_t *c, const cpu_desc_t *gate, uint16_t sel, cpu_desc_t *d, uint16_t off)
{
    unsigned level = cpu_desc_dpl(d);
    unsigned at = 2u + 4u * level;
    if (at + 3u > c->tss_limit) {
        fail(c, CPU_EXC_TS, sel_code(c->tr));
        return;
    }
    uint16_t nsp = tss_word(c, at);
    uint16_t nss = tss_word(c, at + 2u);
    cpu_desc_t ssd;
    if (!check_new_stack(c, nss, &ssd, level, CPU_EXC_TS, 0u))
        return;
    unsigned words = gate->b[4] & 0x1Fu;
    unsigned need = 2u * (4u + words);
    if (!desc_range_ok(&ssd, (uint16_t)(nsp - need), need)) {
        fail(c, CPU_EXC_SS, sel_code(nss));
        return;
    }
    uint16_t param[32];
    uint16_t osp = c->r[REG_SP];
    for (unsigned i = 0u; i < words; i++)
        param[i] = cpu_rd16(c, SEG_SS, (uint16_t)(osp + 2u * i));
    uint16_t oss = c->sreg[SEG_SS];
    uint16_t ocs = c->sreg[SEG_CS];
    uint16_t oip = c->ip;
    c->cpl = (uint8_t)level;
    seg_commit(c, SEG_SS, nss, &ssd);
    c->r[REG_SP] = nsp;
    cpu_push(c, oss);
    cpu_push(c, osp);
    for (unsigned i = words; i-- > 0u;)
        cpu_push(c, param[i]);
    cpu_push(c, ocs);
    cpu_push(c, oip);
    cs_commit(c, sel, d);
    c->ip = off;
}

/* CALL FAR: target checked first (far_target; also the room for CS:IP on the stack, #SS(0)), then CS and IP pushed,
 * then the jump - or the inner-level call through a gate. */
CPU_HOT void cpu_286_far_call_pm(cpu_t *c, uint16_t sel, uint16_t off)
{
    cpu_desc_t d;
    cpu_desc_t gate;
    uint16_t task;
    if (!far_target(c, &sel, &off, &d, &gate, true, &task))
        return;
    if (task != 0u) {
        task_from_insn(c, task, TASK_CALL);
        return;
    }
    if (gate.b[5] != 0u && !conforming(&d) && cpu_desc_dpl(&d) < c->cpl) {
        call_inner(c, &gate, sel, &d, off);
        return;
    }
    cpu_seg_check(c, SEG_SS, (uint16_t)(c->r[REG_SP] - 4u), 4u, true);   /* both pushes or none */
    cpu_push(c, c->sreg[SEG_CS]);
    cpu_push(c, c->ip);
    cs_commit(c, sel, &d);
    c->ip = off;
}

/* Return to an outer level: DS and ES are set to null when their segment would not be accessible there (data or
 * non-conforming code with DPL < new CPL). */
static void drop_inner_segment(cpu_t *c, int seg)
{
    uint8_t r = c->seg_rights[seg];
    bool data_or_nc = (r & CPU_DESC_S) != 0u &&
                      (r & (CPU_DESC_CODE | CPU_DESC_CONF)) != (CPU_DESC_CODE | CPU_DESC_CONF);
    if (data_or_nc && ((r >> 5) & 3u) < c->cpl)
        seg_null(c, seg, 0u);
}

/* RETF [imm16] / IRET: IP, CS (and FLAGS) read without moving SP; CS: null #GP(0), RPL < CPL or not code #GP(sel),
 * conforming DPL <= RPL / non-conforming DPL = RPL (#GP(sel)), present, IP in the limit. RPL = CPL: same level, SP +=
 * 4 (6) + pop. RPL > CPL: outer level - SS:SP follow on the stack (after the pop bytes), new SS checked like a stack
 * for level RPL (#GP(sel), not present #SS(sel)); then CPL = RPL, CS:IP, SS:SP + pop, DS/ES dropped if inaccessible.
 * IRET loads FLAGS with the rules of the old CPL (cpu_load_flags, step 5a); with NT set it is the return from a nested
 * task instead - a task switch to the back link of the current TSS (step 6). */
CPU_HOT void cpu_286_far_return_pm(cpu_t *c, uint16_t pop, bool iret)
{
    if (iret && (c->flags & FLAG_NT) != 0u) {
        task_from_insn(c, tss_word(c, TSS_LINK), TASK_IRET);   /* return from a nested task (step 6) */
        return;
    }
    uint16_t sp = c->r[REG_SP];
    unsigned frame = iret ? 6u : 4u;
    uint16_t ip = cpu_rd16(c, SEG_SS, sp);
    uint16_t cs = cpu_rd16(c, SEG_SS, (uint16_t)(sp + 2u));
    uint16_t fl = iret ? cpu_rd16(c, SEG_SS, (uint16_t)(sp + 4u)) : 0u;
    cpu_desc_t d;
    if (!fetch_code(c, cs, &d))
        return;
    unsigned rpl = cs & 3u;
    uint8_t dpl = cpu_desc_dpl(&d);
    if (rpl < c->cpl || (conforming(&d) ? dpl > rpl : dpl != rpl)) {
        fail(c, CPU_EXC_GP, sel_code(cs));
        return;
    }
    if (!code_ready(c, cs, &d, ip))
        return;
    if (rpl == c->cpl) {
        cs_commit(c, cs, &d);
        c->ip = ip;
        c->r[REG_SP] = (uint16_t)(sp + frame + pop);
        if (iret)
            cpu_load_flags(c, fl);
        return;
    }
    uint16_t at = (uint16_t)(sp + frame + pop);
    uint16_t nsp = cpu_rd16(c, SEG_SS, at);
    uint16_t nss = cpu_rd16(c, SEG_SS, (uint16_t)(at + 2u));
    cpu_desc_t ssd;
    if (!check_new_stack(c, nss, &ssd, rpl, CPU_EXC_GP, 0u))
        return;
    if (iret)
        cpu_load_flags(c, fl);   /* still with the old CPL */
    c->cpl = (uint8_t)rpl;
    cs_commit(c, cs, &d);
    c->ip = ip;
    seg_commit(c, SEG_SS, nss, &ssd);
    c->r[REG_SP] = (uint16_t)(nsp + pop);
    drop_inner_segment(c, SEG_DS);
    drop_inner_segment(c, SEG_ES);
}

/* ---- Interrupts and exceptions through the IDT (step 5c) ---- */

/* Enters the handler of `vector`: IDT entry (vector * 8 + 7 beyond the IDT limit #GP(vector * 8 + 2 + EXT)); interrupt
 * (6) or trap gate (7) - task gate (5): task switch (step 6) -, anything else #GP(idt); software interrupts need gate
 * DPL >= CPL (#GP(idt)); gate present (#NP(idt)); target a code segment (null #GP(EXT), else #GP(sel + EXT)) with DPL
 * <= CPL, present (#NP(sel + EXT)), offset inside its limit (#GP(EXT)). Non-conforming with DPL < CPL: inner level -
 * SS:SP from the TSS as for an inner call (#TS/#SS with EXT), push old SS, old SP; otherwise the current stack. Then
 * FLAGS, CS, IP and the error code (room checked first: #SS); TF and NT cleared, IF too for an interrupt gate; CPL =
 * DPL for the inner level. EXT = 1 for everything but INT n/INT3/INTO. Faults through fail() - the caller runs this
 * under its own jump buffer (int_deliver). */
static void gate_enter(cpu_t *c, uint8_t vector, bool soft, bool has_code, uint16_t code, task_fault_t *tf)
{
    tf->pending = false;
    uint16_t ext = soft ? 0u : 1u;
    uint16_t idt_code = (uint16_t)(vector * 8u + 2u + ext);
    if ((uint32_t)vector * 8u + 7u > c->idtr_limit) {
        fail(c, CPU_EXC_GP, idt_code);
        return;
    }
    cpu_desc_t g;
    g.addr = (c->idtr_base + (uint32_t)vector * 8u) & c->addr_mask;
    for (unsigned i = 0u; i < 8u; i++)
        g.b[i] = c->bus.read8(c->bus.ctx, (g.addr + i) & c->addr_mask);
    uint8_t gr = cpu_desc_rights(&g);
    unsigned type = gr & (CPU_DESC_S | 0x0Fu);
    if (type != CPU_SYS_INT_GATE && type != CPU_SYS_TRAP_GATE && type != CPU_SYS_TASK_GATE) {
        fail(c, CPU_EXC_GP, idt_code);
        return;
    }
    if (soft && cpu_desc_dpl(&g) < c->cpl) {
        fail(c, CPU_EXC_GP, idt_code);
        return;
    }
    if ((gr & CPU_DESC_P) == 0u) {
        fail(c, CPU_EXC_NP, idt_code);
        return;
    }
    uint16_t sel = (uint16_t)(g.b[2] | (g.b[3] << 8));
    if (type == CPU_SYS_TASK_GATE) {
        /* task switch; the error code goes onto the new task's stack (step 6) */
        if (!task_switch(c, sel, TASK_INT, tf) || tf->pending)
            return;
        if (has_code) {
            cpu_seg_check(c, SEG_SS, (uint16_t)(c->r[REG_SP] - 2u), 2u, true);
            cpu_push(c, code);
        }
        return;
    }
    uint16_t off = (uint16_t)(g.b[0] | (g.b[1] << 8));
    cpu_desc_t d;
    if ((sel & 0xFFFCu) == 0u) {
        fail(c, CPU_EXC_GP, ext);
        return;
    }
    if (!cpu_286_fetch_desc(c, sel, &d) ||
        (cpu_desc_rights(&d) & (CPU_DESC_S | CPU_DESC_CODE)) != (CPU_DESC_S | CPU_DESC_CODE) ||
        cpu_desc_dpl(&d) > c->cpl) {
        fail(c, CPU_EXC_GP, (uint16_t)(sel_code(sel) | ext));
        return;
    }
    if ((cpu_desc_rights(&d) & CPU_DESC_P) == 0u) {
        fail(c, CPU_EXC_NP, (uint16_t)(sel_code(sel) | ext));
        return;
    }
    if (off > cpu_desc_limit(&d)) {
        fail(c, CPU_EXC_GP, ext);
        return;
    }
    unsigned level = cpu_desc_dpl(&d);
    bool inner = !conforming(&d) && level < c->cpl;
    unsigned need = 2u * (3u + (has_code ? 1u : 0u) + (inner ? 2u : 0u));
    uint16_t oss = c->sreg[SEG_SS];
    uint16_t osp = c->r[REG_SP];
    if (inner) {
        unsigned at = 2u + 4u * level;
        if (at + 3u > c->tss_limit) {
            fail(c, CPU_EXC_TS, (uint16_t)(sel_code(c->tr) | ext));
            return;
        }
        uint16_t nsp = tss_word(c, at);
        uint16_t nss = tss_word(c, at + 2u);
        cpu_desc_t ssd;
        if (!check_new_stack(c, nss, &ssd, level, CPU_EXC_TS, ext))
            return;
        if (!desc_range_ok(&ssd, (uint16_t)(nsp - need), need)) {
            fail(c, CPU_EXC_SS, (uint16_t)(sel_code(nss) | ext));
            return;
        }
        c->cpl = (uint8_t)level;
        seg_commit(c, SEG_SS, nss, &ssd);
        c->r[REG_SP] = nsp;
        cpu_push(c, oss);
        cpu_push(c, osp);
    } else {
        cpu_seg_check(c, SEG_SS, (uint16_t)(osp - need), need, true);   /* #SS(0) before any push */
    }
    cpu_push(c, c->flags);
    cpu_push(c, c->sreg[SEG_CS]);
    cpu_push(c, c->ip);
    if (has_code)
        cpu_push(c, code);
    cs_commit(c, sel, &d);
    c->ip = off;
    uint16_t clear = FLAG_TF | FLAG_NT | (type == CPU_SYS_INT_GATE ? FLAG_IF : 0u);
    c->flags = (uint16_t)(c->flags & (uint16_t)~clear);
}

/* gate_enter under a jump buffer of its own: a fault inside comes back here as (vector, error code) instead of
 * abandoning the instruction - the callers decide what it means. */
static bool int_deliver(cpu_t *c, uint8_t vector, bool soft, bool has_code, uint16_t code, uint8_t *fvec,
                        uint16_t *fcode, task_fault_t *tf)
{
    jmp_buf jb;
    void *outer = c->fault_jmp;
    c->fault_jmp = &jb;
    if (setjmp(jb) != 0) {
        c->fault_jmp = outer;
        c->fault_write = false;
        *fvec = c->fault_vector;
        *fcode = c->fault_has_code ? c->fault_code : 0u;
        return false;
    }
    gate_enter(c, vector, soft, has_code, code, tf);
    c->fault_jmp = outer;
    return true;
}

void cpu_286_soft_int_pm(cpu_t *c, uint8_t vector)
{
    uint8_t fvec;
    uint16_t fcode;
    task_fault_t tf;
    if (!int_deliver(c, vector, true, false, 0u, &fvec, &fcode, &tf))
        cpu_fault_code(c, fvec, fcode);   /* the INT instruction faults (IP back to it) */
    else if (tf.pending)
        cpu_286_exception_pm(c, tf.vec, true, tf.code);   /* a fault of the new task (task gate) */
}

/* 286 exception classes for the double-fault rule (step 7): contributory #DE, #TS, #NP, #SS, #GP; every other
 * exception is benign, and so is every external interrupt whatever its vector. */
static bool contributory(uint8_t vector)
{
    return vector == CPU_EXC_DE || (vector >= CPU_EXC_TS && vector <= CPU_EXC_GP);
}

/* Shutdown: the CPU stops until NMI or reset (cpu_t.shutdown). */
static void shutdown(cpu_t *c)
{
    c->halted = true;
    c->shutdown = true;
    c->pending_tf_trap = false;
    c->attn = true;
}

/* Delivers an exception (external: an interrupt or the TF trap - benign) and handles a fault while doing so: in #8 a
 * shutdown; contributory after contributory a double fault (#8, error code 0); otherwise the fault itself (always
 * #TS/#NP/#SS/#GP, EXT set in its error code) is delivered - serially, with the same rules, so this ends after at
 * most #8. A fault of a new task (task gate) is delivered in that task. */
static void exception_deliver(cpu_t *c, uint8_t vector, bool external, bool has_code, uint16_t code)
{
    uint8_t fvec;
    uint16_t fcode;
    task_fault_t tf;
    if (int_deliver(c, vector, false, has_code, code, &fvec, &fcode, &tf)) {
        if (tf.pending)
            exception_deliver(c, tf.vec, false, true, tf.code);
        return;
    }
    if (!external && vector == CPU_EXC_DF) {
        shutdown(c);
        return;
    }
    if (!external && contributory(vector) && contributory(fvec))
        exception_deliver(c, CPU_EXC_DF, false, true, 0u);
    else
        exception_deliver(c, fvec, false, true, fcode);
}

void cpu_286_exception_pm(cpu_t *c, uint8_t vector, bool has_code, uint16_t code)
{
    exception_deliver(c, vector, false, has_code, code);
}

void cpu_286_external_int_pm(cpu_t *c, uint8_t vector)
{
    exception_deliver(c, vector, true, false, 0u);
}

/* ---- Privileges (step 5a) ---- */

void cpu_286_load_flags_pm(cpu_t *c, uint16_t v)
{
    uint16_t mask = FLAGS_WRITABLE | FLAG_NT;
    if (c->cpl == 0u)
        mask = (uint16_t)(mask | FLAG_IOPL);
    if (c->cpl > cpu_iopl(c))
        mask = (uint16_t)(mask & (uint16_t)~FLAG_IF);
    c->flags = (uint16_t)((v & mask) | (c->flags & (uint16_t)~mask));   /* bit 15 stays 0, bit 1 stays 1 */
}
