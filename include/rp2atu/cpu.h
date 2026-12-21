#ifndef RP2ATU_CPU_H
#define RP2ATU_CPU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The CPU: Intel 80286 (real mode and protected mode) - 186 instruction set, 286 faults (#0/#5/#6/#13 push
 * the address of the faulting instruction), FLAGS bits 15..12 read as 0 in real mode, optional 21-bit addresses (A20,
 * cpu_set_a20), LOADALL, and after LMSW with PE = 1 the protected mode (segment cache, descriptor tables, privilege
 * levels, gates, tasks - cpu_286_pm.c). */

/* Register indices in x86 encoding order (ModRM reg field, 16-bit). 8-bit regs: AL CL DL BL AH CH DH BH = 0..7. */
enum { REG_AX, REG_CX, REG_DX, REG_BX, REG_SP, REG_BP, REG_SI, REG_DI };
enum { SEG_ES, SEG_CS, SEG_SS, SEG_DS };

#define FLAG_CF 0x0001u
#define FLAG_PF 0x0004u
#define FLAG_AF 0x0010u
#define FLAG_ZF 0x0040u
#define FLAG_SF 0x0080u
#define FLAG_TF 0x0100u
#define FLAG_IF 0x0200u
#define FLAG_DF 0x0400u
#define FLAG_OF 0x0800u
/* FLAGS bits a plain flags write (cpu_set_flags: POPF in real mode, SAHF ...) changes; the others (15..12, 1) keep
 * their current value */
#define FLAGS_WRITABLE 0x0FD5u
#define FLAGS_KEPT 0xF002u
/* 80286 real mode: bits 15..12 always read as 0 (IOPL/NT cannot be set), bit 1 as 1 */
#define FLAGS_286_FIXED 0x0002u
/* 80286 protected mode: I/O privilege level (bits 13..12) and nested task (bit 14) */
#define FLAG_IOPL 0x3000u
#define FLAG_NT 0x4000u

/* Exception vectors (8086 numbering; 7 and 13 only on the 286). The core names its exceptions with these. */
#define CPU_EXC_DE 0u    /* divide error */
#define CPU_EXC_DB 1u    /* single step */
#define CPU_EXC_NMI 2u
#define CPU_EXC_BP 3u    /* INT3 */
#define CPU_EXC_OF 4u    /* INTO */
#define CPU_EXC_BR 5u    /* BOUND range exceeded */
#define CPU_EXC_UD 6u    /* invalid opcode (286) */
#define CPU_EXC_NM 7u    /* processor extension not available (286) */
#define CPU_EXC_DF 8u    /* double fault (286 protected mode) */
#define CPU_EXC_TS 10u   /* invalid TSS (286 protected mode) */
#define CPU_EXC_NP 11u   /* segment not present (286 protected mode) */
#define CPU_EXC_SS 12u   /* stack fault (286 protected mode) */
#define CPU_EXC_GP 13u   /* general protection - in real mode: segment limit / instruction length (286) */

/* 80286 machine status word bits */
#define CPU_MSW_PE 0x0001u   /* protection enable - set by LMSW/LOADALL, cleared only by reset */
#define CPU_MSW_MP 0x0002u
#define CPU_MSW_EM 0x0004u
#define CPU_MSW_TS 0x0008u

/* Segment cache access rights in real mode (286 access byte: present, DPL 0, accessed; data read/write resp. code
 * execute/read) */
#define CPU_SEG_RIGHTS_DATA 0x93u
#define CPU_SEG_RIGHTS_CODE 0x9Bu

/* 80286 machine status word after reset (bits 15..4 reserved and read as 1, PE/MP/EM/TS = 0) */
#define CPU_286_MSW_RESET 0xFFF0u


/* All guest memory and I/O goes through these callbacks. addr is a linear 20-bit address (0..0xFFFFF); only a 286
 * with A20 enabled (cpu_set_a20) forms addresses up to 0x10FFEF (segment FFFF, offset up to FFFF; no wrap at 1 MB).
 * 16-bit accesses never cross a segment end - the 286 raises #13 instead (see cpu_t.fault_jmp; outside cpu_run the
 * core splits such a word into two byte accesses). */
typedef struct {
    void *ctx;
    uint8_t (*read8)(void *ctx, uint32_t addr);
    void (*write8)(void *ctx, uint32_t addr, uint8_t v);
    uint16_t (*read16)(void *ctx, uint32_t addr);
    void (*write16)(void *ctx, uint32_t addr, uint16_t v);
    uint8_t (*in8)(void *ctx, uint16_t port);
    void (*out8)(void *ctx, uint16_t port, uint8_t v);
    uint16_t (*in16)(void *ctx, uint16_t port);
    void (*out16)(void *ctx, uint16_t port, uint16_t v);
    uint8_t (*inta)(void *ctx);   /* interrupt acknowledge: returns the vector of the pending INTR (8259) */
    /* Optional code window (NULL = every instruction byte goes through read8): returns a pointer to the bytes
     * at linear address lin and in *avail how many bytes from there on are contiguous and valid (host: up to
     * the end of guest memory, Pico: rest of the cache line). *avail must not reach past linear FFFFF: the byte
     * after it is at 00000 (1 MB wrap) - the core itself only cuts the window at the 16-bit IP wrap (a 286 with A20
     * enabled has no 1 MB wrap: there the window may run on up to 10FFEF). May return NULL or *avail = 0 (read8
     * then).
     * the core keeps the window across instructions (cpu_t.win_*) and decodes straight out of it -
     * it only asks again when CS:IP leaves the window (jump, call, interrupt, CS change, running off its end) or
     * window_gen (below) changed. Hence the window must be "live": every change of guest memory inside it must
     * show up through the returned pointer - writes through write8/write16 as well as writes that bypass the CPU
     * (loaders, disk/DMA emulation, a test harness poking guest memory) - or the bus must bump window_gen for it.
     * (True without further work for a pointer into the guest memory array or into the cache line the writes go
     * to.) The core fetches every byte of an instruction before its first data access (memory, I/O or inta), so
     * the window only has to stay valid from the start of an instruction until its last byte is fetched
     * (guarded by sst_runner --evict-window). Never more than *avail bytes and never across an IP wrap at FFFF
     * are taken from it; the rest of a longer instruction comes from read8. Self-modifying code: a write into
     * the bytes of a later instruction is seen when that instruction is decoded (as before with the
     * per-instruction copy; the real 8088's prefetch queue may still hold the old bytes - not modelled). A REP
     * string op batched by cpu_run counts as one decode: if it overwrites its own prefix or
     * opcode bytes, the change takes effect only after the batch ends or is interrupted (the real CPU's
     * microcode loop does not refetch either); cpu_step still re-decodes every iteration. */
    const uint8_t *(*fetch_window)(void *ctx, uint32_t lin, uint32_t *avail);
    /* Optional window generation counter (NULL = windows stay valid for good, e.g. a flat guest memory array):
     * the bus increments *window_gen whenever a window it handed out may no longer be valid or live (cache line
     * evicted/refilled, memory remapped, a write the window does not see); the core compares it once per
     * instruction and asks for a new window when it changed. Plain (non-volatile) read: the counter may only
     * change inside the bus's own callbacks or between cpu_run/cpu_step calls - never asynchronously from an
     * interrupt handler, the other core or a DMA completion. The core samples it *before* calling fetch_window, so
     * a fetch_window that bumps it itself (e.g. on a refill) just costs one more request at the next
     * instruction. */
    const uint32_t *window_gen;
} cpu_bus_t;

/* Statistics of the REP string instructions,
 * counted in rep_batch_286 (cpu_exec.c) only in cores built with RP2AT_STRING_STATS - the host cores always, the board
 * on request (CMake option RP2AT_STRING_STATS; rep_batch_286 runs once per batch and out of line, so the board's hot
 * path stays as it is). Per kind (CPU_STR_MOVS, CPU_STR_STOS, CPU_STR_OTHER = CMPS/LODS/SCAS): REP batches (a REP split
 * by the slice budget or an interrupt counts once per batch; a REP with CX = 0 not at all), their iterations, and the
 * same for the batches whose destination ES:DI - or, except for STOS, whose source (segment override honoured) - lay
 * in the video memory window A0000h-BFFFFh at the start of the batch. A batch ended by a fault is not counted. Cleared
 * by cpu_init only (not by cpu_reset). */
enum { CPU_STR_MOVS, CPU_STR_STOS, CPU_STR_OTHER, CPU_STR_KINDS };
typedef struct {
    uint32_t batches[CPU_STR_KINDS];
    uint32_t iters[CPU_STR_KINDS];
    uint32_t video_batches[CPU_STR_KINDS];
    uint32_t video_iters[CPU_STR_KINDS];
} cpu_string_stats_t;

/* Protected-mode descriptor cache (cpu_286_fetch_desc):
 * the last descriptors read from the GDT/LDT, direct mapped by selector, so a segment load that hits reads no guest
 * memory. Bit-identical with the uncached path: emptied whenever GDTR/LDTR/the address mask change (LGDT, LLDT, task
 * switch, LOADALL, A20, reset, cpu_desc_cache_flush), an entry dropped by every write into its 8 bytes - the core's own
 * writes test map[] (one bit per 16 KB, set for the pages of addr - 1 and addr + 7 of every valid entry), external
 * writers call cpu_desc_cache_write_check. Never filled from A0000h-FFFFFh (reads there may have side effects). */
#define CPU_DC_ENTRIES 16u
#define CPU_DC_PAGE_SHIFT 14u
#define CPU_DC_MAP_WORDS 32u /* 1024 pages x 16 KB = the 16 MB linear space */
#define CPU_DC_EMPTY 1u      /* tag of an empty entry (a tag is sel & FFFC: bit 0 never set) */
typedef struct {
    uint16_t tag;  /* selector & FFFC (TI included, RPL not) or CPU_DC_EMPTY */
    uint8_t b[8];  /* the descriptor as read */
    uint32_t addr; /* its linear address */
} cpu_dc_entry_t;
typedef struct {
    uint32_t hits, misses, invalidations, flushes; /* counted with RP2AT_STRING_STATS only (host always) */
} cpu_dc_stats_t;
typedef struct {
    cpu_dc_entry_t e[CPU_DC_ENTRIES];
    uint32_t map[CPU_DC_MAP_WORDS];
    bool enabled; /* cpu_init: true; false = never filled (tests: the uncached reference) */
    cpu_dc_stats_t stats;
} cpu_desc_cache_t;

/* guest memory accesses of the core by kind and linear region (after the A20 mask), counted right before the
 * bus call in cpu_rd8/16, cpu_wr8/16 (fast and slow paths), cpu_fetch8_bus and cpu_window_refill - only in cores built
 * with RP2AT_STRING_STATS (host always; board measurement build). Descriptor, IDT, TSS and LOADALL reads are not
 * counted (nor the fault-free IVT reads of the interrupt entry, the instruction-length peeks of cpu_286.c, or any
 * device/DMA access). A word at offset FFFF (two byte accesses) counts as two RD8/WR8. Cleared by cpu_init only.
 * Layout for a debug-probe read: 18 words n[kind][region], kind-major,
 * i.e. word 3 * kind + region. */
enum { CPU_MEM_RD8, CPU_MEM_RD16, CPU_MEM_WR8, CPU_MEM_WR16, CPU_MEM_FETCH8, CPU_MEM_WINDOW, CPU_MEM_KINDS };
enum { CPU_MEM_LOW, CPU_MEM_VIDEO_ROM, CPU_MEM_EXT, CPU_MEM_REGIONS }; /* < A0000h, A0000h-FFFFFh, >= 100000h */
typedef struct {
    uint32_t n[CPU_MEM_KINDS][CPU_MEM_REGIONS];
} cpu_mem_stats_t;

/* The core's fast path for cache hits. A data access or code window request whose masked linear address lies in [0,
 * lo_end) or [hi_base, hi_end) - the addresses the machine hands to the cache unchanged - is served by the core itself
 * when the cache holds the line (cache_2w_hit, cache.h: the same hit check, LRU and hit counting as the cache's own
 * callbacks, write: the line's dirty byte); a miss, a word across a line end and every other address go through
 * cpu_t.bus as before, which then finds the same cache state. The core keeps no pointer into the cache besides the
 * code window (guarded by window_gen as always): tags are read live on every access, so fills, evictions, flushes and
 * invalidations by anybody else (BIOS, DMA, loaders through the bus) need nothing extra. Rules: (1) a bus wrapper
 * (cpu_t.bus) that intercepts addresses inside these ranges must clear them (cpu_set_fastmem(c, NULL, 0, 0, 0));
 * (2) writes past the cache into its backend need
 * cache_invalidate (as before). cache == NULL = off; then all three bounds are 0, so the range test alone rejects
 * every address. */
struct cache;
typedef struct {
    struct cache *cache;
    uint32_t lo_end;   /* [0, lo_end) */
    uint32_t hi_base;  /* [hi_base, hi_end) */
    uint32_t hi_end;
} cpu_fastmem_t;

typedef struct {
    uint16_t r[8];        /* REG_AX .. REG_DI */
    uint16_t sreg[4];     /* SEG_ES .. SEG_DS - read freely, write only via cpu_set_sreg / cpu_load_sreg */
    /* Hidden segment cache (like the 286's descriptor cache): linear base of each segment (every address
     * is seg_base[seg] + offset), its limit and access rights byte. Filled together with sreg[] by cpu_set_sreg /
     * cpu_load_sreg - in real mode base = value * 16, limit FFFF, rights CPU_SEG_RIGHTS_DATA/_CODE. */
    uint32_t seg_base[4];
    uint16_t seg_limit[4];
    uint8_t seg_rights[4];
    uint16_t ip;
    uint16_t flags;       /* real mode: bits 15..12 = 0 and bit 1 = 1 (FLAGS_286_FIXED), set by cpu_reset;
                            * cpu_set_flags keeps them (FLAGS_KEPT) */
    const uint8_t *prefix_class; /* 256-entry prefix classification table (CPU_PFX_*, see cpu_internal.h) */
    /* Persistent code window (see cpu_bus_t.fetch_window): win_ptr points at the byte of linear
     * address win_lin, win_len bytes from there are valid (0 = none, ask again at the next instruction);
     * win_gen = *bus.window_gen when it was handed out. fp/fp_end: the current instruction's next byte in the
     * window and the end of what may be taken from it (window end or IP wrap at FFFF, whichever comes first);
     * cpu_fetch8/16 read from there while fp != fp_end, then via read8. Both NULL without a window. */
    const uint8_t *fp;
    const uint8_t *fp_end;
    const uint8_t *win_ptr;
    uint32_t addr_mask;   /* linear address mask: 0xFFFFF (1 MB wrap), 286 with A20 enabled 0xFFFFFF (cpu_set_a20) */
    uint32_t win_lin;
    uint32_t win_len;
    uint32_t win_gen;
    cpu_bus_t bus;
    bool intr;            /* INTR line level (set by the PIC side) */
    bool nmi_pending;
    bool halted;
    /* 80286 shutdown: a fault while delivering a double fault. Set together with halted; only NMI or
     * cpu_reset end it (INTR is not accepted). A machine reads it after cpu_run - an AT turns it into a CPU reset
     * (that is how a 286 gets back to real mode). */
    bool shutdown;
    uint8_t int_inhibit;  /* > 0: no INTR/NMI/TF before the next instruction (after MOV SS, POP SS, STI) */
    bool pending_tf_trap; /* queued by the previous instruction (TF was set before it ran); checked at the
                            * very next interrupt check, but only takes effect there if neither NMI nor
                            * INTR fires first - single-step is the *lowest* of the three priorities on real
                            * 8088 hardware (Intel's documented priority table; a trap displaced by an
                            * accepted NMI/INTR this way is dropped, not deferred - see cpu_step()) */
    bool rep_active;      /* a REP string instruction is mid-way; IP still points at its first prefix */
    /* decoder state of the current instruction (valid inside cpu_step only) */
    int8_t seg_override;  /* -1 or SEG_xx */
    uint8_t rep_prefix;   /* 0, 0xF2 or 0xF3 */
    uint16_t insn_ip;     /* IP of the first byte (prefix) of the current instruction */
    bool mem_operand;     /* true once cpu_decode_modrm resolved a memory (non-register) operand; drives the
                            * flat memory-operand cycle surcharge in cpu_cycles_lookup() */
    bool tf_trap_suppressed; /* set by cpu_interrupt() whenever it runs (INT3/INT n/INTO and automatic
                               * exceptions like divide error/AAM base 0 alike): the TF trap must not also
                               * fire right after an instruction that already redirected control flow itself */
    bool tf_before;       /* cpu_run's slow path: TF was set before the instruction now running (kept here instead
                            * of a loop local, which the compiler had to clear in memory for every instruction) */
    /* Attention flag: true whenever something has to be
     * looked at between two instructions - INTR asserted with IF set, a pending NMI, int_inhibit counting down,
     * TF set or a queued TF trap, HLT. cpu_run() tests only this byte per instruction and takes the full
     * interrupt-check path (the one cpu_step() always takes) only while it is set; after such a step it recomputes
     * attn from the state above. It may be true needlessly (costs one slow step), but must never be false while one
     * of those conditions holds. Every core path that creates such a condition sets it (cpu_set_intr, cpu_nmi,
     * MOV SS/POP SS/STI, POPF/IRET via cpu_load_flags, HLT, cpu_reset). Code outside the core that writes intr,
     * nmi_pending, int_inhibit, halted, pending_tf_trap or TF/IF in flags directly must set attn = true as well
     * (cpu_step() does not need it: it always runs the full check). */
    bool attn;
    /* Exit request (cpu_request_exit): the next cpu_run step returns instead of executing. Read only on
     * the attn path, so the fast path is unchanged; cpu_step ignores it. */
    bool exit_req;
    /* Cycles consumed by the current cpu_run call (cpu_step: always 0) before the instruction now doing I/O:
     * stored right before every I/O instruction (IN/OUT E4-E7/EC-EF, INS/OUTS 6C-6F), so it is
     * valid inside the in8/out8/in16/out16 callbacks only - a machine uses it to bring its timers up to the
     * current cycle before a port access (cpu_run itself keeps its count in a local; publishing it only for I/O
     * keeps the per-instruction hot path unchanged). Elsewhere (memory callbacks, inta, between calls) the value
     * is stale. Does not include the cycles of the I/O instruction itself. 286: a fault does not restart the count
     * - the cycles before it and its delivery are included (see run_resume). */
    uint32_t run_cycles;
    /* 80286 only. fault_jmp: while cpu_run executes a 286, points at the jmp_buf of its fault handler -
     * cpu_fault() (cpu_internal.h) abandons the current instruction through it; NULL otherwise (cpu_init; cleared
     * when cpu_run returns, not by cpu_reset). fault_vector: the
     * exception being delivered (fault_has_code/fault_code: with an error code), fault_write whether a word write
     * raised it. msw/idtr/gdtr: the system registers the real-mode 0F instructions reach (SMSW/LMSW/
     * CLTS, SIDT/LIDT, SGDT/LGDT); real-mode interrupts use the IDTR base (LIDT relocates the vector table). */
    void *fault_jmp;
    uint8_t fault_vector;
    bool fault_write;     /* the fault came from a word write (cpu_wr16), see cpu_286_fault_fixup */
    bool fault_has_code;  /* the fault pushes an error code (cpu_fault_code; protected mode only) */
    uint16_t fault_code;
    uint16_t msw;
    uint16_t idtr_limit;
    uint16_t gdtr_limit;
    uint32_t idtr_base;
    uint32_t gdtr_base;
    /* LDTR and TR: selector and hidden descriptor cache (LOADALL, LLDT/LTR, task
     * switches). */
    uint16_t ldtr;
    uint16_t tr;
    uint32_t ldt_base;
    uint32_t tss_base;
    uint16_t ldt_limit;
    uint16_t tss_limit;
    uint8_t ldt_rights;   /* 0: no valid LDT (after reset, LLDT with a null selector) */
    uint8_t tss_rights;
    uint8_t cpl;          /* current privilege level: 0 in real mode; protected mode: the DPL of CS */
    /* Access fast path: offsets below seg_rd_end / seg_wr_end may be read / written without further
     * checks (limit + 1 for a plain segment; 0 = every access takes the exact check: expand-down, not readable /
     * writable, unusable). Derived from limit, rights and the mode by cpu_seg_access_update - never set directly. */
    uint32_t seg_rd_end[4];
    uint32_t seg_wr_end[4];
    uint32_t cs_fetch_end;   /* CS limit + 1: code fetch (any rights) stops there (cpu_fetch_begin) */
    /* (Placed here, behind the hot fields at the start of cpu_t, on purpose: the Cortex-M0+ reaches 16-bit fields only up to offset 62 and
     * 32-bit fields up to 124 with an immediate offset - ip, flags, fp and the bus pointers must stay in that range.
     * These are only read indexed or on a window refill, so their offset costs nothing.) */
    /* Clock counts of the model per opcode, [0] register / no-operand form, [1] with a memory operand: filled by
     * cpu_init from the 286 table (cpu_cycles.c); one byte load per instruction. */
    uint8_t cycles[2][256];
    /* 286 fault bookkeeping of cpu_run (behind everything else).
     * run_resume: cycles of the current cpu_run call up to and including the last fault's delivery - cpu_run_286
     * re-enters the loop with it, so the count (and run_cycles) goes on instead of restarting at 0; read once per
     * re-entry. */
    uint32_t run_resume;
    /* rep_k != 0: a REP string batch is running (cycles per iteration, rep_cx0 = CX at its dispatch) - a fault in
     * it adds the iterations done so far (rep_cx0 - CX) to the call's count. Set and cleared
     * per REP dispatch on the 286 only (cpu_exec.c rep_batch_286), consumed by cpu_run_286's fault handler. */
    uint16_t rep_cx0;
    uint8_t rep_k;
    /* One-shot: set by cpu_run_286 right before it calls cpu_run, consumed by that call - it then enters the loop
     * directly (fault handler armed) instead of cpu_run_286 again. A one-shot flag rather than "fault_jmp != NULL",
     * so neither a cpu_reset inside the run nor a foreign longjmp out of it (leaving fault_jmp stale) can make a
     * later call skip arming its own handler. */
    bool run_reenter;
    /* A20 policy (cpu_set_a20_policy): addr_mask while A20 is off / on, and the current state
     * (cpu_set_a20). Only read when A20 or the policy changes - never per instruction (addr_mask holds the result). */
    uint32_t a20_mask_off;
    uint32_t a20_mask_on;
    bool a20_enabled;
    /* REP string statistics (cpu_string_stats_t; stay 0 without RP2AT_STRING_STATS). Behind the hot fields:
     * they keep their offsets. */
    cpu_string_stats_t str_stats;
    /* descriptor cache (behind everything, hot fields keep their offsets) */
    cpu_desc_cache_t dc;
    /* memory access counters (cpu_mem_stats_t; stay 0 without RP2AT_STRING_STATS), behind dc */
    cpu_mem_stats_t mem_stats;
    /* fast path for cache hits (cpu_fastmem_t above, cpu_set_fastmem); last field */
    cpu_fastmem_t fm;
} cpu_t;

void cpu_init(cpu_t *c, const cpu_bus_t *bus);
/* CS = FFFF, IP = 0, DS = ES = SS = 0, flags = FLAGS_286_FIXED, all latches cleared, MSW = CPU_286_MSW_RESET,
 * IDTR = 0/03FF, GDTR = 0/0. The A20 state (cpu_set_a20) is left as it is - on an AT it is an
 * external gate, not part of the CPU. */
void cpu_reset(cpu_t *c);
/* s as one line "string ops: movs B/I video B/I, stos B/I video B/I, other B/I video B/I" (REP batches/
 * iterations, all and in the video window) into out, truncated to n - 1 characters (always terminated if n > 0). */
void cpu_string_stats_describe(const cpu_string_stats_t *s, char *out, size_t n);
/* Enables (true) or disables the 21st address line: addr_mask becomes the A20 policy's "on" or "off" mask
 * (cpu_set_a20_policy). Default policy (cpu_init): off = 0xFFFFF - the core wraps linear addresses at 1 MB
 * (cpu_init's default state) -, on = 0xFFFFFF (addresses up to 10FFEF in real mode, what the SingleStepTests 286
 * suite expects, see cpu_bus_t).
 * Drops the current code window. */
void cpu_set_a20(cpu_t *c, bool enabled);
/* A20 policy of the system model: the address masks while A20 is off / on. Default above (off =
 * 0xFFFFF, the 1 MB wrap); the AT machine: off = 0xEFFFFF (only bit 20 cleared, 24-bit addresses otherwise), on =
 * 0xFFFFFF.
 * Re-applies the current A20 state (and drops the code window). cpu_init restores the default policy; cpu_reset keeps
 * policy and state. */
void cpu_set_a20_policy(cpu_t *c, uint32_t mask_off, uint32_t mask_on);
/* cpu_reset, then the 286's own reset entry as on an AT: CS = F000h with base FF0000h, IP = FFF0h - the
 * first instruction comes from FFFFF0h (with the A20 off mask: from EFFFF0h), the first far jump loads a real-mode
 * base. cpu_reset itself keeps the 8088-style FFFF:0000 (the CPU tests rely on it). */
void cpu_reset_at(cpu_t *c);
/* Sets segment register seg (SEG_ES..SEG_DS) from outside the core - reset, BIOS hooks, test harnesses, loaders,
 * benchmarks - always with real-mode meaning (segment value * 16), never faulting. Code outside the core must
 * not write cpu_t.sreg[] directly: the protected mode keeps a hidden segment cache next to it.
 * Inside the core, instructions load segment registers through cpu_load_sreg (cpu_internal.h). */
void cpu_set_sreg(cpu_t *c, int seg, uint16_t value);
/* Descriptor cache: code outside the core that writes guest memory past machine_poke8/16/machine_copy_in (they call
 * it already) must call cpu_desc_cache_write_check(lin, n) for the bytes written; code that changes gdtr_*, ldt_* or the
 * address mask directly must call cpu_desc_cache_flush. enable(false) empties it and keeps it empty (test reference). */
void cpu_desc_cache_flush(cpu_t *c);
/* switches the fast path for cache hits on (cache != NULL) or off (cpu_fastmem_t above). lo_end, hi_base
 * and hi_end must be multiples of the cache's line size (no line crosses a range end) and hi_base <= hi_end, else the
 * fast path stays off. cpu_init switches it off, cpu_reset keeps it. The cache must be the one behind cpu_t.bus for
 * exactly these addresses (machine_init_bus sets it up for a cache bus). */
void cpu_set_fastmem(cpu_t *c, struct cache *cache, uint32_t lo_end, uint32_t hi_base, uint32_t hi_end);
void cpu_desc_cache_write_check(cpu_t *c, uint32_t lin, uint32_t n);
void cpu_desc_cache_enable(cpu_t *c, bool on);
/* Linear base of segment seg (from the segment cache) - for code outside the core that has to form a
 * linear address from a segment register (BIOS, debugger), instead of computing value * 16 itself. */
static inline uint32_t cpu_seg_base(const cpu_t *c, int seg)
{
    return c->seg_base[seg];
}
/* Executes one step - an accepted interrupt/TF trap, a HLT wait, or one instruction (for REP string ops: one
 * iteration) including prefixes - always with the full interrupt check (attn is ignored, then recomputed).
 * Returns approximate 286 clock cycles (cpu_cycles.c; CPU_CYCLES_HALT_WAIT
 * while halted with nothing to accept). */
uint32_t cpu_step(cpu_t *c);
/* Executes steps (exactly as cpu_step would) until the consumed cycles reach budget_cycles: stops as soon as
 * consumed >= budget_cycles, so it overshoots by at most one step; budget 0 executes nothing. Returns early when
 * the CPU is halted with nothing it could accept (no NMI, no INTR with IF set, no pending trap/inhibit) - also
 * right at entry, then returning 0; the caller advances time to the next event itself - and on cpu_request_exit().
 * So with budget > 0, a return value below the budget means c->halted (or a requested exit); while halted with INTR asserted but IF = 0, every call returns 0
 * at once (the caller must not spin on it without advancing time). Returns the consumed cycles. Between
 * instructions only the attn flag is tested (see cpu_t.attn).
 * REP string iterations run in one go here - same state,
 * cycles and interrupt points as stepping, but the instruction is decoded once per batch instead of once per
 * iteration: the batch stops at the budget and after any iteration that set attn (INTR/NMI from a bus callback),
 * and only runs while attn is clear (with attn set, one iteration per step as in cpu_step). Self-modifying code:
 * a batched REP that overwrites its own instruction bytes keeps running the decoded instruction until the batch
 * ends (see bus.fetch_window). */
uint32_t cpu_run(cpu_t *c, uint32_t budget_cycles);
/* 286 faults inside cpu_run (#0 divide error, #5 BOUND, #6 invalid opcode, #13 word access at offset FFFF or an
 * instruction longer than 10 bytes) end the instruction where it stands - register changes made before the faulting
 * access stay, as on the real CPU - and deliver the exception with the address of the instruction's first byte
 * (prefix) pushed. The cycles counted for it are the interrupt acknowledge cost. */
/* Makes the running cpu_run return before its next step, also with budget left - so a return value below the budget
 * means c->halted or such an exit. Meant for bus callbacks (e.g. inside an OUT): the instruction doing the callback
 * completes first. A request left over when cpu_run ends anyway (budget used up), or made outside cpu_run, is dropped
 * by the next cpu_run call. rt (rt.h) ends a slice after a blocking INT 13h so the timer backlog is
 * replayed before the guest runs on. */
void cpu_request_exit(cpu_t *c);
/* True while a REP string instruction has iterations left (the next cpu_step or
 * cpu_run continues it). */
bool cpu_in_rep(const cpu_t *c);
/* INTR line level / NMI edge. Both may also be called from bus callbacks in the middle of an instruction (e.g. an
 * OUT to the PIC); they set attn, so cpu_run checks them before the next instruction. */
void cpu_set_intr(cpu_t *c, bool level);
void cpu_nmi(cpu_t *c);

#endif
