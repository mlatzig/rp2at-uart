/* cpu.c - 80286 core: init/reset, memory/stack helpers, interrupt dispatch, 286 faults.
 * Instruction decoding (cpu_step/cpu_run) lives in cpu_exec.c. */
#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"
#include "rp2atu/cache.h"

#include <setjmp.h>
#include <stdio.h>
#include <string.h>

/* Prefix classification (see CPU_PFX_* in cpu_internal.h); read-only, one table load per byte. 64-67 are invalid
 * opcodes on the 286, F1 is not a LOCK alias. */
static const uint8_t PREFIX_CLASS_286[256] = {
    [0x26] = CPU_PFX_SEG_ES + SEG_ES, [0x2E] = CPU_PFX_SEG_ES + SEG_CS,
    [0x36] = CPU_PFX_SEG_ES + SEG_SS, [0x3E] = CPU_PFX_SEG_ES + SEG_DS,
    [0xF0] = CPU_PFX_LOCK, [0xF2] = CPU_PFX_REP, [0xF3] = CPU_PFX_REP
};

void cpu_init(cpu_t *c, const cpu_bus_t *bus)
{
    memset(c, 0, sizeof *c);
    c->prefix_class = PREFIX_CLASS_286;
    c->bus = *bus;
    c->addr_mask = 0xFFFFFu;   /* A20 off (cpu_set_a20) */
    /* default A20 policy (cpu_set_a20_policy): 1 MB wrap when off; 24 bits when on */
    c->a20_mask_off = 0xFFFFFu;
    c->a20_mask_on = 0xFFFFFFu;
    c->a20_enabled = false;
    cpu_cycles_init(c);
    cpu_reset(c);   /* empties the descriptor cache */
    c->dc.enabled = true;
    c->dc.stats.flushes = 0u;   /* the statistics count from here (tests) */
}

void cpu_set_fastmem(cpu_t *c, struct cache *cache, uint32_t lo_end, uint32_t hi_base, uint32_t hi_end)
{
    memset(&c->fm, 0, sizeof c->fm);   /* off: all bounds 0 - the range test alone rejects every address */
    if (cache == NULL || ((lo_end | hi_base | hi_end) & cache->line_mask) != 0u || hi_end < hi_base)
        return;
    c->fm.cache = cache;
    c->fm.lo_end = lo_end;
    c->fm.hi_base = hi_base;
    c->fm.hi_end = hi_end;
}

void cpu_set_sreg(cpu_t *c, int seg, uint16_t value)
{
    cpu_seg_load_real(c, seg, value);
}

void cpu_set_a20(cpu_t *c, bool enabled)
{
    c->a20_enabled = enabled;
    c->addr_mask = enabled ? c->a20_mask_on : c->a20_mask_off;
    c->win_len = 0u;   /* the window was handed out for the old mapping: ask again at the next instruction */
    cpu_desc_cache_flush(c);   /* cached descriptor addresses were formed with the old mask */
}

void cpu_set_a20_policy(cpu_t *c, uint32_t mask_off, uint32_t mask_on)
{
    c->a20_mask_off = mask_off;
    c->a20_mask_on = mask_on;
    cpu_set_a20(c, c->a20_enabled);
}

void cpu_reset_at(cpu_t *c)
{
    cpu_reset(c);
    cpu_set_sreg(c, SEG_CS, 0xF000u);   /* limit and rights as in real mode */
    c->seg_base[SEG_CS] = 0xFF0000u;    /* what the 286 loads at reset: A23..A20 high until the first far jump */
    c->ip = 0xFFF0u;
    c->insn_ip = c->ip;
}

void cpu_reset(cpu_t *c)
{
    c->msw = CPU_286_MSW_RESET;   /* first: the segment loads below derive their access ranges from PE */
    cpu_set_sreg(c, SEG_CS, 0xFFFFu);
    c->ip = 0x0000u;
    cpu_set_sreg(c, SEG_DS, 0x0000u);
    cpu_set_sreg(c, SEG_ES, 0x0000u);
    cpu_set_sreg(c, SEG_SS, 0x0000u);
    c->flags = FLAGS_286_FIXED;
    c->idtr_base = 0u;
    c->idtr_limit = 0x03FFu;
    c->gdtr_base = 0u;
    c->gdtr_limit = 0u;
    c->ldtr = 0u;
    c->tr = 0u;
    c->ldt_base = 0u;
    c->tss_base = 0u;
    c->ldt_limit = 0u;
    c->tss_limit = 0u;
    c->ldt_rights = 0u;
    c->tss_rights = 0u;
    cpu_desc_cache_flush(c);   /* new GDTR/LDTR */
    c->cpl = 0u;
    /* fault_jmp (and the other cpu_run bookkeeping) is run state, not CPU state: a reset from a bus callback inside a
     * running 286 cpu_run must keep its fault handler armed */
    c->fault_has_code = false;
    c->fault_code = 0u;
    c->halted = false;
    c->shutdown = false;
    c->intr = false;
    c->nmi_pending = false;
    c->int_inhibit = 0;
    c->pending_tf_trap = false;
    c->rep_active = false;
    c->seg_override = -1;
    c->rep_prefix = 0;
    c->insn_ip = c->ip;
    c->mem_operand = false;
    c->tf_trap_suppressed = false;
    c->fp = NULL;
    c->fp_end = NULL;
    c->win_ptr = NULL;
    c->win_lin = 0u;
    c->win_len = 0u;   /* no window yet: the first instruction asks the bus */
    c->win_gen = 0u;
    c->run_cycles = 0u;
    c->attn = true;   /* conservative: the first cpu_run step recomputes it from the state above */
    c->exit_req = false;
}

void cpu_request_exit(cpu_t *c)
{
    c->exit_req = true;
    c->attn = true;   /* the exit is checked on the attn path only */
}

bool cpu_in_rep(const cpu_t *c)
{
    return c->rep_active;
}

CPU_HOT void cpu_set_intr(cpu_t *c, bool level)
{
    c->intr = level;
    if (level)
        c->attn = true;   /* lowering needs nothing: the next attn step recomputes the flag */
}

void cpu_nmi(cpu_t *c)
{
    c->nmi_pending = true;
    c->attn = true;
}

/* The fixed bits (15..12 and 1) are taken from the current flags rather than from a constant: cpu_reset put the
 * real-mode value there (0002) and only the protected-mode paths (IRET, task switch) change IOPL/NT. */
CPU_HOT void cpu_set_flags(cpu_t *c, uint16_t v)
{
    c->flags = (uint16_t)((v & FLAGS_WRITABLE) | (c->flags & FLAGS_KEPT));
}

/* Data accesses (cpu_286_pm.c step 4): one compare against the precomputed end of the fast range (cpu_t.seg_rd_end /
 * seg_wr_end); everything else - beyond the limit, expand-down, missing rights, a word at offset FFFF - goes
 * through cpu_seg_check, which faults or returns for an allowed access. */
/* The slow halves (CPU_COLD, out of line): exact check, then the access. A word at offset FFFF exceeds even a limit
 * of FFFF (#13 in real mode); only outside cpu_run (no fault handler armed) does it go on and wrap to offset 0. */
static CPU_COLD uint8_t rd8_slow(cpu_t *c, int seg, uint16_t off)
{
    cpu_seg_check(c, seg, off, 1u, false);
    uint32_t lin = cpu_linear(c, seg, off);
    cpu_mem_count(c, CPU_MEM_RD8, lin);
    return c->bus.read8(c->bus.ctx, lin);
}

static CPU_COLD void wr8_slow(cpu_t *c, int seg, uint16_t off, uint8_t v)
{
    cpu_seg_check(c, seg, off, 1u, true);
    uint32_t lin = cpu_linear(c, seg, off);
    cpu_dc_note_write(c, lin);
    cpu_mem_count(c, CPU_MEM_WR8, lin);
    c->bus.write8(c->bus.ctx, lin, v);
}

static CPU_COLD uint16_t rd16_slow(cpu_t *c, int seg, uint16_t off)
{
    cpu_seg_check(c, seg, off, 2u, false);
    if (off == 0xFFFFu) {
        uint32_t lin_lo = cpu_linear(c, seg, off);
        cpu_mem_count(c, CPU_MEM_RD8, lin_lo);
        uint16_t lo = c->bus.read8(c->bus.ctx, lin_lo);
        uint32_t lin_hi = cpu_linear(c, seg, 0x0000u);
        cpu_mem_count(c, CPU_MEM_RD8, lin_hi);
        uint16_t hi = c->bus.read8(c->bus.ctx, lin_hi);
        return (uint16_t)(lo | (uint16_t)(hi << 8));
    }
    uint32_t lin = cpu_linear(c, seg, off);
    cpu_mem_count(c, CPU_MEM_RD16, lin);
    return c->bus.read16(c->bus.ctx, lin);
}

static CPU_COLD void wr16_slow(cpu_t *c, int seg, uint16_t off, uint16_t v)
{
    cpu_seg_check(c, seg, off, 2u, true);
    if (off == 0xFFFFu) {
        uint32_t lo = cpu_linear(c, seg, off);
        cpu_dc_note_write(c, lo);
        cpu_mem_count(c, CPU_MEM_WR8, lo);
        c->bus.write8(c->bus.ctx, lo, (uint8_t)v);
        uint32_t hi = cpu_linear(c, seg, 0x0000u);
        cpu_dc_note_write(c, hi);
        cpu_mem_count(c, CPU_MEM_WR8, hi);
        c->bus.write8(c->bus.ctx, hi, (uint8_t)(v >> 8));
        return;
    }
    uint32_t lin = cpu_linear(c, seg, off);
    cpu_dc_note_write(c, lin);
    cpu_mem_count(c, CPU_MEM_WR16, lin);
    c->bus.write16(c->bus.ctx, lin, v);
}

/* Cache hit straight from the core (cpu_fastmem_t, see cpu.h). Only for addresses the machine passes to
 * the cache unchanged; a miss, a word across a line end and every other address take the bus as before (which then
 * repeats the hit check, finds the same miss and fills - the cache ends in the same state either way). Off = cache
 * NULL (tested first: one well-predicted branch for the host's array machines). lin is already masked (A20).
 * The *_slow paths keep the bus (rare). */
CPU_HOT static inline bool fm_hit(cpu_t *c, uint32_t lin, uint32_t len_minus_1, uint8_t **p)
{
    cache_t *k = c->fm.cache;
    uint32_t off;
    if (k == NULL || !(lin < c->fm.lo_end || lin - c->fm.hi_base < c->fm.hi_end - c->fm.hi_base) ||
        (lin & k->line_mask) + len_minus_1 > k->line_mask || CACHE_UNLIKELY(!cache_2w_hit(k, lin, &off)))
        return false;
    *p = k->data + off;
    return true;
}

/* The same for a write: marks the line dirty (as cache_2w_write8/16). */
CPU_HOT static inline bool fm_hit_wr(cpu_t *c, uint32_t lin, uint32_t len_minus_1, uint8_t **p)
{
    cache_t *k = c->fm.cache;
    uint32_t off;
    if (k == NULL || !(lin < c->fm.lo_end || lin - c->fm.hi_base < c->fm.hi_end - c->fm.hi_base) ||
        (lin & k->line_mask) + len_minus_1 > k->line_mask || CACHE_UNLIKELY(!cache_2w_hit(k, lin, &off)))
        return false;
    k->dirty[off >> k->line_shift] = 1;   /* off = slot * line_size + offset in line */
    *p = k->data + off;
    return true;
}

CPU_HOT uint8_t cpu_rd8(cpu_t *c, int seg, uint16_t off)
{
    if (off >= c->seg_rd_end[seg])
        return rd8_slow(c, seg, off);
    uint32_t lin = cpu_linear(c, seg, off);
    cpu_mem_count(c, CPU_MEM_RD8, lin);
    uint8_t *p;
    if (fm_hit(c, lin, 0u, &p))
        return *p;
    return c->bus.read8(c->bus.ctx, lin);
}

CPU_HOT void cpu_wr8(cpu_t *c, int seg, uint16_t off, uint8_t v)
{
    if (off >= c->seg_wr_end[seg]) {
        wr8_slow(c, seg, off, v);
        return;
    }
    uint32_t lin = cpu_linear(c, seg, off);
    cpu_dc_note_write(c, lin);
    cpu_mem_count(c, CPU_MEM_WR8, lin);
    uint8_t *p;
    if (fm_hit_wr(c, lin, 0u, &p)) {
        *p = v;
        return;
    }
    c->bus.write8(c->bus.ctx, lin, v);
}

CPU_HOT uint16_t cpu_rd16(cpu_t *c, int seg, uint16_t off)
{
    if ((uint32_t)off + 1u >= c->seg_rd_end[seg])
        return rd16_slow(c, seg, off);
    uint32_t lin = cpu_linear(c, seg, off);
    cpu_mem_count(c, CPU_MEM_RD16, lin);
    uint8_t *p;
    if (fm_hit(c, lin, 1u, &p))
        return (uint16_t)(p[0] | p[1] << 8);
    return c->bus.read16(c->bus.ctx, lin);
}

CPU_HOT void cpu_wr16(cpu_t *c, int seg, uint16_t off, uint16_t v)
{
    if ((uint32_t)off + 1u >= c->seg_wr_end[seg]) {
        wr16_slow(c, seg, off, v);
        return;
    }
    uint32_t lin = cpu_linear(c, seg, off);
    cpu_dc_note_write(c, lin);
    cpu_mem_count(c, CPU_MEM_WR16, lin);
    uint8_t *p;
    if (fm_hit_wr(c, lin, 1u, &p)) {
        p[0] = (uint8_t)v;
        p[1] = (uint8_t)(v >> 8);
        return;
    }
    c->bus.write16(c->bus.ctx, lin, v);
}

CPU_HOT void cpu_seg_access_update(cpu_t *c, int seg)
{
    uint8_t r = c->seg_rights[seg];
    uint32_t end = (uint32_t)c->seg_limit[seg] + 1u;
    uint32_t rd = end;
    uint32_t wr = end;
    if ((r & (CPU_DESC_S | CPU_DESC_CODE | CPU_DESC_CONF)) == (CPU_DESC_S | CPU_DESC_CONF)) {
        rd = 0u;   /* expand-down data: valid offsets above the limit - always the exact check */
        wr = 0u;
    }
    if (cpu_286_pm(c)) {
        if ((r & (CPU_DESC_P | CPU_DESC_S)) != (CPU_DESC_P | CPU_DESC_S)) {
            rd = 0u;   /* null selector / unusable */
            wr = 0u;
        } else if ((r & CPU_DESC_CODE) != 0u) {
            wr = 0u;   /* code is never writable */
            if ((r & CPU_DESC_RW) == 0u)
                rd = 0u;   /* execute-only */
        } else if ((r & CPU_DESC_RW) == 0u) {
            wr = 0u;   /* read-only data */
        }
    }
    c->seg_rd_end[seg] = rd;
    c->seg_wr_end[seg] = wr;
    if (seg == SEG_CS)
        c->cs_fetch_end = end;
}

void cpu_seg_access_update_all(cpu_t *c)
{
    for (int seg = SEG_ES; seg <= SEG_DS; seg++)
        cpu_seg_access_update(c, seg);
}

CPU_HOT CPU_COLD void cpu_seg_check(cpu_t *c, int seg, uint16_t off, unsigned size, bool write)
{
    uint8_t r = c->seg_rights[seg];
    uint32_t first = off;
    uint32_t last = first + size - 1u;
    uint32_t limit = c->seg_limit[seg];
    bool ok;
    if ((r & (CPU_DESC_S | CPU_DESC_CODE | CPU_DESC_CONF)) == (CPU_DESC_S | CPU_DESC_CONF))
        ok = first > limit && last <= 0xFFFFu;   /* expand-down */
    else
        ok = last <= limit;
    bool pm = cpu_286_pm(c);
    if (ok && pm) {
        if ((r & (CPU_DESC_P | CPU_DESC_S)) != (CPU_DESC_P | CPU_DESC_S))
            ok = false;
        else if (write)
            ok = (r & (CPU_DESC_CODE | CPU_DESC_RW)) == CPU_DESC_RW;
        else
            ok = (r & CPU_DESC_CODE) == 0u || (r & CPU_DESC_RW) != 0u;
    }
    if (ok)
        return;
    c->fault_write = write;   /* for cpu_286_fault_fixup */
    if (!pm)
        cpu_fault(c, CPU_EXC_GP);
    else
        cpu_fault_code(c, seg == SEG_SS ? CPU_EXC_SS : CPU_EXC_GP, 0u);
}

void cpu_fetch_limit_fault(cpu_t *c)
{
    if (cpu_286_pm(c))
        cpu_fault_code(c, CPU_EXC_GP, 0u);
    else
        cpu_fault(c, CPU_EXC_GP);
}

void cpu_fault_code(cpu_t *c, uint8_t vector, uint16_t code)
{
    if (c->fault_jmp == NULL) {
        c->fault_write = false;
        return;   /* no 286 run active (see cpu_internal.h) */
    }
    c->fault_vector = vector;
    c->fault_has_code = true;
    c->fault_code = code;
    longjmp(*(jmp_buf *)c->fault_jmp, 1);
}

void cpu_fault(cpu_t *c, uint8_t vector)
{
    if (c->fault_jmp == NULL) {
        c->fault_write = false;
        return;   /* no 286 run active (see cpu_internal.h) */
    }
    c->fault_vector = vector;
    c->fault_has_code = false;
    longjmp(*(jmp_buf *)c->fault_jmp, 1);
}

void cpu_deliver_exception(cpu_t *c, uint8_t vector, bool has_code, uint16_t code)
{
    if (cpu_286_pm(c)) {
        c->tf_trap_suppressed = true;   /* see cpu_interrupt */
        cpu_286_exception_pm(c, vector, has_code, code);
        return;
    }
    cpu_interrupt(c, vector);
    if (has_code) {
        /* pushed after the return address, like cpu_interrupt's frame without fault checks (a fault
         * here would be a double fault - not modelled yet) */
        void *fault_jmp = c->fault_jmp;
        c->fault_jmp = NULL;
        cpu_push(c, code);
        c->fault_jmp = fault_jmp;
    }
}

void cpu_divide_error(cpu_t *c)
{
    cpu_fault(c, CPU_EXC_DE);   /* returns only outside cpu_run (no fault handler armed): then a plain INT 0 */
    cpu_interrupt(c, CPU_EXC_DE);
}

CPU_HOT uint8_t cpu_fetch8_bus(cpu_t *c)
{
    /* the fetch needs no read right (execute-only code), only the CS limit */
    if (c->ip > c->seg_limit[SEG_CS])
        cpu_fetch_limit_fault(c);
    uint32_t lin = cpu_linear(c, SEG_CS, c->ip);
    cpu_mem_count(c, CPU_MEM_FETCH8, lin);
    uint8_t v = c->bus.read8(c->bus.ctx, lin);
    c->ip = (uint16_t)(c->ip + 1u);
    return v;
}

/* Asks the bus for a code window at lin (see cpu_fetch_begin in cpu_internal.h). Returns false - and leaves no
 * window (win_len 0, so the next instruction asks again) - without fetch_window, or if it returns NULL / 0. The
 * generation is sampled before the call: a bus that bumps it while handing out the window just causes one more
 * request at the next instruction. */
CPU_HOT bool cpu_window_refill(cpu_t *c, uint32_t lin)
{
    c->win_len = 0u;
    if (c->bus.fetch_window == NULL)
        return false;
    if (c->bus.window_gen != NULL)
        c->win_gen = *c->bus.window_gen;
    uint32_t avail = 0u;
    cpu_mem_count(c, CPU_MEM_WINDOW, lin);
    /* A cached line straight from the core - the rest of the line, as the cache's own fetch_window
     * (no line reaches past A0000h, a 1 MB boundary or the end of the extended memory, so the machine would not
     * clip it either) */
    uint8_t *hit;
    const uint8_t *p;
    if (fm_hit(c, lin, 0u, &hit)) {
        p = hit;
        avail = c->fm.cache->line_mask + 1u - (lin & c->fm.cache->line_mask);
    } else {
        p = c->bus.fetch_window(c->bus.ctx, lin, &avail);
    }
    if (p == NULL || avail == 0u)
        return false;
    c->win_ptr = p;
    c->win_lin = lin;
    c->win_len = avail;
    return true;
}

CPU_HOT void cpu_push(cpu_t *c, uint16_t v)
{
    c->r[REG_SP] = (uint16_t)(c->r[REG_SP] - 2u);
    cpu_wr16(c, SEG_SS, c->r[REG_SP], v);
}

CPU_HOT uint16_t cpu_pop(cpu_t *c)
{
    uint16_t v = cpu_rd16(c, SEG_SS, c->r[REG_SP]);
    c->r[REG_SP] = (uint16_t)(c->r[REG_SP] + 2u);
    return v;
}

void cpu_interrupt(cpu_t *c, uint8_t vector)
{
    /* Covers every dispatch alike - INT3/INT n/INTO from cpu_exec.c's switch, automatic exceptions (divide
     * error, AAM base 0, from cpu_muldiv.c/cpu_bcd.c) and the top-of-cpu_step NMI/INTR/TF-trap acceptance
     * itself: whichever instruction (or exception) just redirected control flow this way, the TF trap must
     * not also fire right after it (on the 8088 an automatic exception behaves like INT n
     * here, not like a traced normal instruction). For the top-of-step callers this flag is irrelevant -
     * they return immediately - and gets reset at the next normal instruction dispatch regardless. */
    c->tf_trap_suppressed = true;
    if (cpu_286_pm(c)) {
        cpu_286_external_int_pm(c, vector);   /* NMI, INTR, TF trap: through the IDT (cpu_286_pm.c steps 5c, 7) */
        return;
    }
    /* 286: the frame is pushed without fault checks (a fault here would be a double fault / shutdown on the real
     * CPU, not modelled - the pushes wrap at offset FFFF like the 8088's instead). */
    void *fault_jmp = c->fault_jmp;
    c->fault_jmp = NULL;
    cpu_push(c, c->flags);
    cpu_push(c, c->sreg[SEG_CS]);
    cpu_push(c, c->ip);
    c->fault_jmp = fault_jmp;
    c->flags = (uint16_t)(c->flags & (uint16_t)~(FLAG_IF | FLAG_TF));

    /* IVT entry at linear 0000:vector*4 (IP word, then CS word); read byte-wise so the 1 MB wrap (cpu_lin) is
     * applied to each byte independently, matching cpu_rd16's segment-end behaviour. 286: the table starts at the
     * IDTR base (0 unless LIDT moved it; the IDTR limit is not checked). */
    uint32_t base = c->idtr_base + (uint32_t)vector * 4u;
    uint8_t ip_lo = c->bus.read8(c->bus.ctx, base & c->addr_mask);
    uint8_t ip_hi = c->bus.read8(c->bus.ctx, (base + 1u) & c->addr_mask);
    uint8_t cs_lo = c->bus.read8(c->bus.ctx, (base + 2u) & c->addr_mask);
    uint8_t cs_hi = c->bus.read8(c->bus.ctx, (base + 3u) & c->addr_mask);
    c->ip = (uint16_t)((uint16_t)ip_lo | (uint16_t)((uint16_t)ip_hi << 8));
    cpu_seg_load_real_base(c, SEG_CS, (uint16_t)((uint16_t)cs_lo | (uint16_t)((uint16_t)cs_hi << 8)));
}

void cpu_soft_interrupt(cpu_t *c, uint8_t vector)
{
    if (cpu_286_pm(c)) {
        c->tf_trap_suppressed = true;   /* see cpu_interrupt */
        cpu_286_soft_int_pm(c, vector);
        return;
    }
    cpu_interrupt(c, vector);
}

void cpu_string_stats_describe(const cpu_string_stats_t *s, char *out, size_t n)
{
    if (n == 0u)
        return;
    snprintf(out, n,
             "string ops: movs %lu/%lu video %lu/%lu, stos %lu/%lu video %lu/%lu, other %lu/%lu video %lu/%lu",
             (unsigned long)s->batches[CPU_STR_MOVS], (unsigned long)s->iters[CPU_STR_MOVS],
             (unsigned long)s->video_batches[CPU_STR_MOVS], (unsigned long)s->video_iters[CPU_STR_MOVS],
             (unsigned long)s->batches[CPU_STR_STOS], (unsigned long)s->iters[CPU_STR_STOS],
             (unsigned long)s->video_batches[CPU_STR_STOS], (unsigned long)s->video_iters[CPU_STR_STOS],
             (unsigned long)s->batches[CPU_STR_OTHER], (unsigned long)s->iters[CPU_STR_OTHER],
             (unsigned long)s->video_batches[CPU_STR_OTHER], (unsigned long)s->video_iters[CPU_STR_OTHER]);
}
