/* machine.h - the AT-class machine: 80286, memory map, port dispatch, devices and time: a generic
 * video card hook (machine_video_t, the CGA text card in cga_card.h); no COM1/COM2/mouse, no USB stick (the hard disk
 * C: came back in U3 task 4). Host-testable C11, no globals: all state lives in the caller's
 * machine_t; the guest memory (arrays, or the cache and its backend) and the video card are the caller's too.
 *
 * Memory map (linear 24-bit addresses):
 *   00000h-9FFFFh   RAM, 640 KB
 *   B0000h-BFFFFh   the video card's memory (CGA/MDA text, through the card, see "Video card" below); A0000h-AFFFFh
 *                   and C0000h-EFFFFh are open bus
 *   F0000h-FFFFFh   BIOS ROM, 64 KB (rom pointer), writes ignored
 *   100000h-(100000h + ext_size - 1)  extended memory (array backend: mem.ext; bus backend: the bus, same address)
 *   FF0000h-FFFFFFh the BIOS ROM once more (the 286's reset entry FFFFF0h, see cpu_reset_at), writes ignored
 *   EF0000h-EFFFFFh the ROM a third time, as long as no extended memory lies there (ext_size up to
 *                   DF0000h): FF0000h with A20 off, so a CPU reset with A20 off (entry EFFFF0h) still finds the ROM
 *   everything else: open bus, reads FFh, writes ignored
 * A 16-bit access is split into two byte accesses whenever it straddles a region boundary; the second byte is taken at
 * (address + 1) & the CPU's current address mask (so a word at FFFFFh with A20 off wraps to 00000h).
 * A20 gate: the CPU's address mask follows the AT policy (cpu_set_a20_policy: off = EFFFFFh, on = FFFFFFh); sources
 * are the 8042 output port (MACHINE_A20_KBC) and port 92h bit 1 (MACHINE_A20_PORT92), ORed. machine_reset sets the
 * sources to "8042 on, port 92h off" (the 8042's output port powers up with the A20 bit set), port 92h = 0, and starts
 * the 286 at FFFFF0h (cpu_reset_at). The code window never crosses the end of the extended memory or a 1 MB boundary
 * (where A20 off would fold the next byte).
 *
 * Two memory backends:
 *   - machine_init(): plain arrays (machine_mem_t: ram, rom, ext) - the host's fast path. The CPU bus callbacks index
 *     the arrays directly.
 *   - machine_init_bus(): RAM and extended memory behind a caller-supplied bus (machine_membus_t, e.g. the cache,
 *     machine_membus_from_cache) at their linear addresses (00000h-9FFFFh, 100000h-...), so the bus must take 24-bit
 *     addresses. The machine keeps handling the ROM (straight from the rom pointer, never through the bus) and the
 *     open bus; a 16-bit access is passed on as one read16/write16 only if both bytes lie in the same region (else two
 *     byte accesses). machine_t.mem then holds only rom (ram = ext = NULL).
 * All guest memory accesses outside the CPU - BIOS (BDA, IVT, video RAM, disk sectors), loaders, test and host code -
 * go through machine_peek* / machine_poke* / machine_copy_*, which use the same dispatch as the CPU (so ROM ignores
 * writes, the video card sees its window and the cache sees every access). Touching the arrays directly is only possible with
 * machine_init().
 *
 * Code window (cpu_bus_t.fetch_window), dispatched by address:
 *   - arrays: a pointer straight into ram/ext/rom with *avail = the rest of that region (and of its 1 MB block).
 *     Always live (cpu.h's first option): every write goes to the very arrays the window points into.
 *   - bus: RAM and extended memory from the bus's fetch_window, *avail clipped as above; ROM from the rom pointer.
 *   - the video card's range and the open bus: NULL (the core reads through read8).
 * Window generation (cpu_bus_t.window_gen) - design decision: the CPU watches ONE counter, and the only
 * windows that can go stale are the bus's (a cache line refilled or evicted); ROM windows never do. So with a bus that
 * has its own counter (membus.window_gen != NULL, e.g. the cache's) the CPU's window_gen points straight at it: a cache
 * refill invalidates the current window with no extra work on the hot path; a ROM window is merely requested once
 * more after such a change (harmless). Otherwise (arrays, or a bus without a counter) it points at
 * machine_t.window_gen. The machine cannot bump a counter it does not own, so machine_reset() and
 * machine_invalidate_windows() additionally drop the CPU's current window directly (cpu_t.win_len = 0 - "none, ask
 * again at the next instruction", see cpu.h); both bump machine_t.window_gen as well.
 * Core fast path (cpu_fastmem_t in cpu.h): on a cache bus (membus.cache != NULL) the core takes cache hits
 * in 00000h-9FFFFh and 100000h-ext_end itself, past the video card's wrapper and the dispatch here. Rule for bus
 * wrappers (video cards, future devices): one that intercepts addresses inside these ranges must clear the fast path
 * (cpu_set_fastmem(&m->cpu, NULL, 0, 0, 0)); writes past the cache into its backend need cache_invalidate as before.
 *
 * I/O ports (anything not listed reads FFh, writes ignored):
 *   00h-0Fh, 80h      8237 DMA stub: writes ignored, reads 00h - except 00h/01h (channel 0 address/count), which
 *                     return a counter incremented on every read of either port (00h its low byte, 01h its
 *                     complement), so POST-style "is DRAM refresh running" checks see a changing value
 *   81h-8Fh           DMA page registers: stored and read back, no function
 *   20h-21h           master 8259 PIC
 *   A0h-A1h           slave 8259 (machine_t.pic2). Its INT output (pic_intr) is the master's IRQ 2, re-evaluated
 *                     after every slave port access and every IRQ 8 change. INTA: the master answers; is it IR2 and the
 *                     master in cascade mode (ICW1 SNGL = 0, ICW3 bit 2), the slave supplies the vector if it is in
 *                     cascade mode with ID 2 (ICW3), else the data bus floats (FFh) - as on the 8259A. pic_t does not
 *                     keep ICW3, the machine records it (pic_icw3 / pic2_icw3).
 *   40h-43h           8254 PIT
 *   60h, 64h          8042 keyboard controller (see kbc8042.h); 62h/63h: unknown ports (FFh)
 *   61h               system control port B (machine_t.port61): bits 0-3 stored and read back (bit 0 = PIT gate 2,
 *                     bit 1 = speaker data), bit 4 toggles on every read (refresh toggle for BIOS delay loops), bit 5 =
 *                     PIT OUT2, bits 6/7 read 0 (no parity / IO check); no keyboard function. PIT gate 2 follows bit 0
 *                     after every 61h write. Writes to 42h, to 43h with a channel-2 control word (not a latch) and to
 *                     61h, and machine_reset, call the speaker hook (machine_set_speaker_hook).
 *   70h, 71h          MC146818 CMOS/RTC (see cmos.h): 70h = index, bit 7 = NMI mask (1 = NMI off, machine_nmi_enabled);
 *                     71h = data. Built by machine_init with the default clock (MACHINE_AT_RTC_DEFAULT, 1990-01-01
 *                     00:00:00 - machine_set_rtc sets it), base memory 640 KB, ext_size / 1024 KB and floppy types
 *                     MACHINE_AT_FLOPPY_TYPES; machine_reset keeps it (battery-backed). The CMOS clock is driven by the
 *                     device time (every device advance), its next interrupt time (cmos_next_event) is a machine event
 *                     (machine_cycles_to_event). Its IRQ 8 line (cmos_t.irq8) goes to the slave PIC's IRQ 0 after every
 *                     CMOS advance and every 70h/71h access. A clock set by the guest (cmos_t.clock_written)
 *                     calls the clock hook (machine_set_clock_hook) after the write.
 *   92h               system control port A - reads the last value written; bit 1 = A20 (MACHINE_A20_PORT92), bit 0 =
 *                     fast reset: a 0 -> 1 edge resets the CPU (see "CPU reset"); the bit stays as written, so the next
 *                     reset needs a 0 first
 *   EEh               BIOS callback: a write calls the hook registered with machine_set_bios() (ignored without one);
 *                     reads FFh
 *   3B0h-3DFh         the video card (see "Video card" below)
 * The A20 source MACHINE_A20_KBC follows the 8042's output port bit 1 after every 60h/64h write.
 * CPU reset: the 8042's reset pulse (FEh, D1h with bit 0 = 0), port 92h bit 0 (0 -> 1) and the 286's shutdown (triple
 * fault, cpu_t.shutdown) reset the CPU with memory and devices kept (machine_cpu_reset; A20 stays as set, CMOS shutdown
 * byte 0Fh kept). Port sources only flag the reset and end the slice (cpu_request_exit): the reset itself happens at
 * the slice boundary (machine_run, machine_run_cpu take it both before and after each slice), so the I/O instruction
 * completes first, as on the real machine where the reset arrives some cycles later.
 * Other 16-bit port accesses are two byte accesses (port, port + 1).
 *
 * Video card (machine_config_t.video, required; the CGA text card is cga_card.h): a hook pair attach/reset. At init
 * the card wraps the CPU bus callbacks the machine built (arrays/bus - those stay as they are) and takes the memory it
 * owns (CGA: B0000h-BFFFFh) and its ports (3B0h-3DFh) - always the slow path, never a code window; a 16-bit access
 * touching its range is split into two byte accesses (second byte at (address + 1) & the CPU's address mask). Its port
 * callbacks call machine_io_sync first so a status port (3DAh) sees the exact time. machine_peek* / machine_poke* use the
 * same wrapped callbacks; machine_copy_* never memcpy into the range. machine_reset calls the card's reset hook.
 *
 * Time: the time base is the CPU clock (4.77 MHz nominal); PIT clock = CPU clock / 4 (the remainder is
 * carried in pit_rem). machine_run() calls cpu_run() in slices of at most MACHINE_SLICE_MAX cycles that also end at the
 * next device event (machine_cycles_to_event: the next edge of PIT channel 0's output - closed form,
 * pit_ticks_to_next_edge -, a delayed key, the CMOS), so IRQ0 is raised on time (at
 * most one instruction late - cpu_run overshoots its budget by at most one step). Devices are synchronised:
 *   - before every port access: PIT, CMOS (and, through the card, its status timing) are advanced to the current cycle
 *     (cpu_t.run_cycles) first, so a 3DAh polling loop or a PIT latch sees the exact time, not the slice start;
 *   - at the end of every slice: the rest of the slice is credited.
 * While the CPU is halted with nothing to accept, the slice is credited as idle time (cpu_run returns early), so a
 * HLT loop jumps straight to the next event. A PIT advance that spans several channel-0 edges (a very fast timer,
 * or the PIT reprogrammed mid-slice) is split at every edge, so each edge reaches the PIC.
 *
 * External time: device time and CPU time are two counters. machine_device_time() is the time the
 * devices (PIT, CMOS, video card, keyboard delay) have been advanced to, in nominal CPU cycles (4.7727 MHz = 105/22 MHz, so
 * PIT = 1/4); machine_cycles() counts the CPU's own cycles.
 *   - cycle mode (default): both are the same counter - the devices follow the CPU cycles (halted time included)
 *     exactly as described above.
 *   - external-time mode (machine_set_time_source with a function): the devices follow a caller-supplied clock
 *     that returns the device time "now" (rt.h derives it from the wall clock). The CPU runs in
 *     machine_run_cpu() slices whose length the caller chooses; the machine itself never ends a slice at an event
 *     (the caller does, from machine_cycles_to_event()). The clock is read before every port access (the same
 *     points where cycle mode syncs to cpu_t.run_cycles) and at the end of every slice, so a 3DAh polling loop or
 *     a PIT latch sees the wall-clock time of the access itself, with no CPU rate estimate involved. A value at or
 *     below the current device time is ignored, so device time never runs backwards even if the clock does.
 *     machine_cycles() then counts executed CPU cycles only (halted time is not CPU time).
 *
 * Keyboard delay: with machine_set_key_delay(m, true), machine_key() puts codes into a delay queue
 * of MACHINE_KEY_QUEUE_LEN entries in front of the 8042 (it stands in for the keyboard's own buffer). A code is handed
 * to the 8042 only when it holds nothing (output buffer empty, its queue empty), the keyboard is enabled (command byte
 * bit 4 = 0) and at least MACHINE_KEY_DELAY_CYCLES of device time (1 ms) have passed since the 60h read that emptied
 * the output buffer (the acknowledge).
 * Alt/Ctrl hold: the code after an Alt/Ctrl press (38h, 1Dh) and an Alt/Ctrl release (B8h, 9Dh) wait
 * MACHINE_KEY_MOD_HOLD_CYCLES longer, but only while at most MACHINE_KEY_MOD_HOLD_QUEUE codes are queued (a single
 * combination; a backlog such as an autorepeated Ctrl+Y goes on at 1 ms, or it would run on long after the key is let
 * go). A terminal's Alt+key arrives as four codes at once, and a busy program that polls the shift state must see the
 * modifier down before the key and still down when it fetches the key (FreeDOS EDIT, host real time: 1 ms gaps opened
 * Alt+F's menu in 2 of 5 tries, a hold after the press only in 4 of 8 with the document window open, both holds in
 * 10 of 10). Ctrl is held the same way for programs that read Ctrl from the shift state.
 * Paste flow control: while the BIOS keyboard buffer (40:1Ah/1Ch) is full, make codes wait (a terminal paste outruns a
 * slow program, and the BIOS drops keys into a full buffer) - at most MACHINE_KEY_FULL_WAIT_CYCLES (1 s) per paste, then
 * codes go on (a program with its own INT 09h never empties that buffer). This wait is no event for
 * machine_cycles_to_event(): the guest empties the buffer by running, and the next device advance sends the code.
 * Shift release hold: a Shift release (AAh, B6h) waits while the BIOS keyboard buffer (40:1Ah != 40:1Ch) ends in an unfetched
 * gray / keypad navigation key (stored AL = E0h, or AL = 00h with scan code 47h-53h), at most
 * MACHINE_KEY_BREAK_WAIT_CYCLES (500 ms) per release: Shift+arrow stores the same code as the arrow, INT 09h clears the shift
 * state at once, and a slow program that fetches queued Shift+arrow keys late (e.g. EDIT) would see Shift up. Ctrl/Alt
 * releases, E0h prefixes and releases behind letters are never held (type-ahead and paste are not slowed). Like the paste
 * wait it is no event; the next device advance sends the code.
 * machine_reset() flushes the queue. Checked after every device advance and every 8042 port access; the pending
 * release is an event for machine_cycles_to_event() and ends machine_run()'s slices as well, so it is late by at most
 * one instruction in cycle mode. Off by default (machine_key() goes to the 8042 at once,
 * kbc8042_key).
 *
 * IRQ wiring (the PIC is edge-triggered, see pic.h): IRQ0 = PIT OUT0, forwarded after every PIT advance (and after
 * every edge inside one); IRQ1 = kbc8042_irq1() after every 60h/64h access and every machine_key() - a 60h read that
 * empties the output buffer drives IRQ1 low once before forwarding the new level, so a byte that follows at once gets
 * its own edge; IRQ 8 = the CMOS, IRQ 2 = the slave PIC (above). The CPU's INTR = pic_intr() is
 * updated (cpu_set_intr) after every such change and after every PIC port access; the CPU's INTA calls pic_inta()
 * (cascade above).
 */
#ifndef RP2ATU_MACHINE_H
#define RP2ATU_MACHINE_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/blockdev.h"
#include "rp2atu/cache.h"
#include "rp2atu/cmos.h"
#include "rp2atu/cpu.h"
#include "rp2atu/kbc8042.h"
#include "rp2atu/pic.h"
#include "rp2atu/pit.h"

#define MACHINE_RAM_SIZE 0xA0000u   /* 640 KB at 00000h */
#define MACHINE_ROM_BASE 0xF0000u
#define MACHINE_ROM_SIZE 0x10000u   /* 64 KB */
#define MACHINE_SLICE_MAX 1000u     /* longest cpu_run slice in CPU cycles */
#define MACHINE_DRIVES 2u           /* floppy drive slots: 0 = A:, 1 = B: */
#define MACHINE_BIOS_PORT 0xEEu
#define MACHINE_DEBUG_PORT 0xE9u    /* debug port as in Bochs/QEMU (machine_set_debug_port) */
#define MACHINE_KEY_QUEUE_LEN 64u       /* keyboard delay queue (machine_set_key_delay) */
#define MACHINE_KEY_DELAY_CYCLES 4773u  /* 1 ms of device time at 105/22 MHz (4772.7, rounded up) */
#define MACHINE_KEY_FULL_WAIT_CYCLES (MACHINE_KEY_DELAY_CYCLES * 1000u) /* BIOS key buffer full: hold at most 1 s */
#define MACHINE_KEY_BREAK_WAIT_CYCLES (MACHINE_KEY_DELAY_CYCLES * 500u) /* Shift release held behind an unfetched navigation key: at most 500 ms (below the core-1 key stall time of 1 s) */
#define MACHINE_KEY_MOD_HOLD_QUEUE 4u /* Alt/Ctrl hold only with at most this many codes queued (one combination) */
#define MACHINE_KEY_MOD_HOLD_CYCLES (MACHINE_KEY_DELAY_CYCLES * 100u) /* Alt/Ctrl hold: 100 ms after press and before release */

typedef struct machine machine_t;

/* The machine's video card (required): hooks only, the card keeps its own state around this struct (cga_card.h). */
typedef struct machine_video {
    void (*attach)(machine_t *m, cpu_bus_t *bus); /* machine init, before cpu_init: wraps bus */
    void (*reset)(machine_t *m);                  /* every machine_reset */
} machine_video_t;

/* Machine configuration. */
typedef struct {
    uint32_t ext_size;        /* extended memory in bytes, multiple of 64 KB, <= MACHINE_AT_EXT_MAX */
    const machine_video_t *video; /* the video card hooks, required */
} machine_config_t;

#define MACHINE_AT_EXT_DEFAULT (6u << 20)   /* fixed 6 MB (PSRAM: 1 MB low + 6 MB + 1 MB C: cache) */
#define MACHINE_AT_EXT_MAX 0xEF0000u   /* 15 MB - 64 KB: FF0000h-FFFFFFh is the ROM alias */
#define MACHINE_EXT_BASE 0x100000u      /* extended memory starts at 1 MB */
#define MACHINE_AT_ROM_ALIAS 0xFF0000u  /* second copy of the 64 KB ROM, FF0000h-FFFFFFh */
#define MACHINE_AT_ADDR_MASK 0xFFFFFFu  /* 24-bit addresses */
/* A20 policy of the AT (cpu_set_a20_policy): A20 off clears only bit 20 */
#define MACHINE_AT_A20_OFF_MASK 0xEFFFFFu
#define MACHINE_AT_A20_ON_MASK 0xFFFFFFu
/* A20 gate sources (machine_set_a20; ORed): the 8042's output port bit 1 and port 92h bit 1 */
#define MACHINE_A20_KBC 0x01u
#define MACHINE_A20_PORT92 0x02u
#define MACHINE_PORT92 0x92u
/* CMOS floppy types in 10h (A: and B: 1.44 MB) */
#define MACHINE_AT_FLOPPY_TYPES 0x44u
/* CMOS clock after machine_init: 1990-01-01 00:00:00 (initializer for a cmos_time_t) */
#define MACHINE_AT_RTC_DEFAULT {1990u, 1u, 1u, 0u, 0u, 0u}

/* Hook for the BIOS module: called on every OUT to port EEh, after the devices were synchronised. It runs inside a
 * CPU I/O callback: it may read/write memory, ports, devices and CPU registers, but must not call machine_run(),
 * cpu_run() or cpu_step() (no re-entry into the CPU). */
typedef void (*machine_bios_fn)(void *ctx, machine_t *m);

/* Port E9h (debug port as in Bochs/QEMU): every byte OUT to E9h goes to fn (a 16-bit OUT to E9h
 * sends its low byte here, the high byte goes to EAh, which ignores it); IN E9h returns E9h (presence check). Without a
 * callback the bytes are dropped. Called inside a CPU I/O callback: must not run the CPU. */
typedef void (*machine_debug_fn)(void *ctx, uint8_t ch);

/* POST window hook: the BIOS calls it with open = true when
 * the cold POST shows "Press DEL or F2 for setup" (start of the ~2 s wait) and with open = false when that wait ends
 * (timeout or DEL/F2). If the hint is off (no platform or setup_wait() false) the BIOS still calls open = true and at
 * once open = false at the same point, so a test channel never stays in its window. Not called on a resume through
 * CMOS 0Fh. Called inside the port-EEh hook: must not run the CPU. */
typedef void (*machine_post_window_fn)(void *ctx, bool open);

/* Boot wait hook: INT 19h calls it before every boot from A: ("Booting from A:" and the read) - the
 * platform may wait there for a removable medium that is still coming (the board: a USB stick still being attached,
 * whose A.IMG would otherwise miss the first boot attempt). Synchronous like a disk access; called inside the
 * port-EEh hook: must not run the CPU. */
typedef void (*machine_boot_wait_fn)(void *ctx);

/* the guest set the CMOS clock through ports 70h/71h (cmos.h "Clock write notice": a clock register
 * written with SET clear, or SET cleared after clock writes - one call per SET cycle). Called inside the CPU's port
 * callback right after the write: may read the CMOS (cmos_get_time(&m->cmos, ...)), must not run the machine and should
 * not block (the board writes the DS3231 later, from its main loop). */
typedef void (*machine_clock_fn)(void *ctx, machine_t *m);

/* the PC speaker's inputs may have changed - a write to 42h, to 43h with a channel-2 control word (not a latch
 * command) or to 61h, and machine_reset (port 61h = 0). Called inside the CPU's port callback right after the write:
 * may read m->port61 and m->pit, must not run the machine and must not block (the board only sets PWM registers). */
typedef void (*machine_speaker_fn)(void *ctx, machine_t *m);

/* External time source (see "External time" above): returns the device time now, in nominal CPU cycles (105/22
 * MHz). Called from inside CPU I/O callbacks and machine_run_cpu/machine_sync_devices; must not run the CPU. */
typedef uint64_t (*machine_time_fn)(void *ctx);

typedef struct {
    uint8_t *ram;          /* MACHINE_RAM_SIZE bytes (NULL with machine_init_bus) */
    const uint8_t *rom;    /* MACHINE_ROM_SIZE bytes */
    uint8_t *ext;          /* config.ext_size bytes at 100000h (NULL with machine_init_bus or ext_size 0) */
} machine_mem_t;

/* Memory bus for RAM (00000h-9FFFFh) and extended memory (100000h-...), see the top comment. Same semantics as the
 * memory callbacks of cpu_bus_t (cpu.h): fetch_window may be NULL (no code window), a returned window must be live or
 * covered by *window_gen. read16/write16 are only called for two bytes of the same region. */
typedef struct {
    uint8_t (*read8)(void *ctx, uint32_t lin);
    void (*write8)(void *ctx, uint32_t lin, uint8_t v);
    uint16_t (*read16)(void *ctx, uint32_t lin);
    void (*write16)(void *ctx, uint32_t lin, uint16_t v);
    const uint8_t *(*fetch_window)(void *ctx, uint32_t lin, uint32_t *avail);
    const uint32_t *window_gen;   /* may be NULL */
    void *ctx;
    /* the cache behind these callbacks (machine_membus_from_cache) or NULL (unknown bus). With a cache,
     * machine_init_bus lets the core serve cache hits in RAM and extended memory itself (cpu_set_fastmem: [0,
     * MACHINE_RAM_SIZE) and [MACHINE_EXT_BASE, ext_end)) - the callbacks must then be exactly the cache's. */
    cache_t *cache;
} machine_membus_t;

/* Not copyable by value: cpu.bus.ctx points at this instance. Allocate once and pass by pointer. */
struct machine {
    cpu_t cpu;
    pic_t pic;
    pit_t pit;
    machine_mem_t mem;      /* machine_init: all arrays; machine_init_bus: rom only */
    machine_membus_t membus; /* machine_init_bus only */
    bool on_membus;         /* true after machine_init_bus */
    blockdev_t drive[MACHINE_DRIVES];
    bool drive_present[MACHINE_DRIVES];
    machine_bios_fn bios_fn;
    void *bios_ctx;
    uint64_t cycles;        /* CPU cycles so far (machine_cycles); cycle mode: also the device time */
    uint64_t dev_time;      /* device time in nominal CPU cycles (machine_device_time) */
    uint32_t slice_synced;  /* cycles of the running cpu_run slice already credited (inside a slice only) */
    bool in_slice;          /* true while cpu_run runs inside machine_run (I/O callbacks sync to cpu.run_cycles) */
    bool exit_on_timer_eoi; /* a PIC write that ends the timer interrupt (ISR bit 0 1 -> 0) requests a CPU exit
                             * (cpu_request_exit) - set by the platform during catch-up (rt.h) */
    uint8_t pit_rem;        /* CPU cycles not yet turned into a PIT tick, 0..3 */
    uint16_t dma_refresh;   /* DMA stub: fake channel 0 refresh counter */
    uint32_t window_gen;    /* cpu_bus_t.window_gen, see the top comment */
    machine_time_fn time_fn; /* external-time mode if not NULL */
    void *time_ctx;
    bool key_delay;          /* keyboard delay queue in use (machine_set_key_delay) */
    uint8_t kq[MACHINE_KEY_QUEUE_LEN]; /* keyboard delay queue, ring */
    uint8_t kq_head;
    uint8_t kq_count;
    uint8_t kq_last;         /* last code the delay queue handed to the 8042 (Alt/Ctrl hold, key_due) */
    uint64_t kq_brk_since;   /* device time a Shift release was first held back behind an unfetched navigation key (0 = not) */
    uint64_t kq_full_since;  /* device time the BIOS key buffer was first seen full while a code waited (0 = not) */
    uint64_t key_release_at; /* device time from which the next queued code may go to the 8042 */
    machine_config_t config; /* copy of the configuration */
    uint32_t ext_end;        /* MACHINE_EXT_BASE + config.ext_size (first address above the extended memory) */
    uint8_t a20_sources;     /* MACHINE_A20_* bits currently asking for A20 on (machine_set_a20) */
    uint8_t port92;          /* last value written to port 92h */
    kbc8042_t kbc;           /* keyboard controller on ports 60h/64h */
    uint8_t port61;          /* last value written to port 61h (bits 0-3 read back; bit 0 = PIT gate 2) */
    uint8_t refresh_toggle;  /* port 61h bit 4, flips on every read */
    cmos_t cmos;             /* CMOS/RTC on ports 70h/71h (kept by machine_reset) */
    pic_t pic2;              /* slave PIC on ports A0h/A1h, its INT output on the master's IRQ 2 */
    uint8_t pic_icw3;        /* ICW3 of the master (bit 2 = slave on IR2) - pic_t does not keep it */
    uint8_t pic2_icw3;       /* ICW3 of the slave (bits 0-2 = its ID, 2 on the AT) */
    uint8_t dma_page[16];    /* DMA page registers 81h-8Fh (index = port - 80h; [0] unused) */
    bool cpu_reset_pending;  /* a reset source fired inside a CPU slice; machine_cpu_reset after the slice */
    const machine_video_t *video; /* the video card (config.video) */
    machine_debug_fn debug_fn; /* port E9h (machine_set_debug_port), NULL = dropped */
    void *debug_ctx;
    machine_post_window_fn post_window_fn; /* machine_set_post_window_hook, NULL = none */
    void *post_window_ctx;
    machine_boot_wait_fn boot_wait_fn; /* machine_set_boot_wait_hook, NULL = none */
    void *boot_wait_ctx;
    /* appended at the end (hot fields stay where they are) */
    /* appended at the end */
    machine_clock_fn clock_fn;          /* machine_set_clock_hook, NULL = none */
    void *clock_ctx;
    /* appended at the end */
    machine_speaker_fn speaker_fn;      /* machine_set_speaker_hook, NULL = none */
    void *speaker_ctx;
    /* appended at the end (U3 task 4) */
    blockdev_t hdd;          /* the hard disk C:, INT 13h drive 80h (machine_attach_hdd) */
    bool hdd_present;
};

/* Builds the machine cfg describes over plain arrays (mem->ext: cfg->ext_size bytes, may be NULL for 0). Stores the
 * memory pointers, no drives, no BIOS hook, cycles = 0, builds the CMOS, then machine_reset(). Returns false (machine
 * untouched) for an unsupported configuration: ext_size not a multiple of 64 KB or above MACHINE_AT_EXT_MAX,
 * ext_size != 0 without mem->ext, or no video card (cfg->video NULL or without hooks). */
bool machine_init(machine_t *m, const machine_config_t *cfg, const machine_mem_t *mem);
/* As machine_init, but RAM and extended memory behind bus (copied; see "Two memory backends"); rom
 * (MACHINE_ROM_SIZE bytes) stays with the machine. Pico: the cache bus (machine_membus_from_cache). */
bool machine_init_bus(machine_t *m, const machine_config_t *cfg, const machine_membus_t *bus, const uint8_t *rom);
/* A20 gate: source MACHINE_A20_KBC or MACHINE_A20_PORT92 asks for A20 on/off; A20 is on while any source asks for it
 * (cpu_set_a20 with the AT policy). */
void machine_set_a20(machine_t *m, unsigned source, bool on);
/* Whether A20 is on. */
bool machine_a20(const machine_t *m);
/* Sets the CMOS clock (cmos_set_time; host: the PC clock at start, tests: fixed). */
void machine_set_rtc(machine_t *m, const cmos_time_t *t);
/* Whether NMI is enabled: CMOS index (70h) bit 7 = 0. NMI is never raised (yet). */
bool machine_nmi_enabled(const machine_t *m);
/* Fills bus with the memory callbacks of cache c (its associativity's variants, as cache_bus_attach) and its
 * window_gen. For machine_init_bus the cache's backend should hold RAM and extended memory at the guest addresses
 * (the cache's optional direct region is not used by the machine). */
void machine_membus_from_cache(machine_membus_t *bus, cache_t *c);

/* Guest memory access for BIOS and host code (BDA, IVT, video RAM, sector buffers) - always through the machine's
 * dispatch, i.e. the same memory map as the CPU (ROM read-only, open bus FFh, the video card's window, the bus or the arrays
 * behind it). Addresses are taken modulo 16 MB (24 bits regardless of A20), except that the second byte of
 * peek16/poke16 follows the 16-bit rule above (the A20 mask). Like a CPU access, a peek may change the cache state
 * (refill) - the CPU then just asks for a new window - and a card's side effects. */
uint8_t machine_peek8(machine_t *m, uint32_t lin);
void machine_poke8(machine_t *m, uint32_t lin, uint8_t v);
uint16_t machine_peek16(machine_t *m, uint32_t lin);
void machine_poke16(machine_t *m, uint32_t lin, uint16_t v);
/* n bytes from/to lin upwards (wrapping at FFFFFFh); with the arrays a single memcpy when the range lies inside RAM
 * or inside the extended memory, else byte by byte through the dispatch. */
void machine_copy_in(machine_t *m, uint32_t lin, const uint8_t *src, uint32_t n);
void machine_copy_out(machine_t *m, uint32_t lin, uint8_t *dst, uint32_t n);
/* drive 0 = A:, 1 = B: (floppies); bd is copied. bd = NULL detaches the drive.
 * drive >= MACHINE_DRIVES is ignored. */
void machine_attach_drive(machine_t *m, unsigned drive, const blockdev_t *bd);
/* The attached drive or NULL. */
const blockdev_t *machine_drive(const machine_t *m, unsigned drive);
/* U3 task 4: the hard disk C: (hdd_cache on the NOR) as INT 13h drive 80h; bd is copied, NULL
 * detaches. machine_hdd: the attached one or NULL. Kept by machine_reset. */
void machine_attach_hdd(machine_t *m, const blockdev_t *bd);
const blockdev_t *machine_hdd(const machine_t *m);
/* Resets the CPU (the 286 at FFFFF0h, cpu_reset_at, no code window) and every device: PICs, PIT, port 61h (0: PIT
 * gate 2 off), the 8042 at power-up (kbc8042_init: A20 bit set, queue empty), A20 policy re-applied, A20 sources =
 * MACHINE_A20_KBC, port 92h = 0, refresh toggle 0, DMA stub and page registers 0, no CPU reset pending, keyboard delay
 * queue flushed, the video card (its reset hook); bumps window_gen. Memory
 * contents, attached drives, the BIOS hook, machine_cycles() and the CMOS (registers, clock, index with
 * its NMI bit) are kept. */
void machine_reset(machine_t *m);
/* CPU reset with memory and devices kept (see "CPU reset" above): the CPU only (cpu_reset_at, entry
 * FFFFF0h), its INTR line re-evaluated, the code window dropped. PICs, PIT, 8042, CMOS, DMA page registers, port 92h,
 * the A20 gate and all memory stay as they are. Not from inside a CPU I/O callback (the running instruction would
 * complete on the reset state) - the machine's own reset sources are taken after the slice. */
void machine_cpu_reset(machine_t *m);
/* Runs until at least budget_cycles CPU cycles have elapsed (halted time included); returns the cycles that elapsed,
 * which may exceed the budget by at most one instruction. budget 0 does nothing. Cycle mode only: in external-time
 * mode it calls machine_run_cpu until the budget is used up or the CPU halts with nothing to accept. */
uint32_t machine_run(machine_t *m, uint32_t budget_cycles);
/* Queues a keyboard scancode (set 1, make or break) and forwards IRQ1; false if the queue is full. With the key delay
 * on, the code goes to the delay queue (see "Keyboard delay" above). */
bool machine_key(machine_t *m, uint8_t scancode);
/* Free entries of the queue machine_key() fills (the delay queue with the key delay on, else the 8042's). */
unsigned machine_key_space(const machine_t *m);
/* Keyboard delay queue on/off (default off). Switching it off hands the queued codes to the 8042 as far as its queue
 * takes them; the rest is dropped. */
void machine_set_key_delay(machine_t *m, bool on);
/* The keyboard's typematic setting (F3h data byte, as the program set it), for a keyboard source that repeats held
 * keys itself (the USB keyboard source, usb_hid). */
uint8_t machine_kbd_typematic(const machine_t *m);
/* Total CPU cycles elapsed since machine_init (exact also inside I/O callbacks, e.g. the BIOS hook). Cycle mode:
 * halted time included (= machine_device_time); external-time mode: executed cycles only. */
uint64_t machine_cycles(const machine_t *m);
/* Device time (see "External time" above). */
uint64_t machine_device_time(const machine_t *m);
/* Device cycles from machine_device_time() to the next device event: the next PIT channel 0 output edge, the release
 * of a queued keyboard code that only waits for its 1 ms (key delay) or of a held 8042 reply, the next CMOS interrupt
 * time (cmos_next_event), UINT64_MAX if none is scheduled. Always
 * >= 1. */
uint64_t machine_cycles_to_event(const machine_t *m);
/* Device cycles to the next PIT channel 0 output edge alone (UINT64_MAX if none; always >= 1). */
uint64_t machine_cycles_to_timer_edge(const machine_t *m);
/* External-time mode on (fn != NULL) or back to cycle mode (fn = NULL, the default). Switching keeps both counters;
 * in cycle mode they then advance together again. */
void machine_set_time_source(machine_t *m, machine_time_fn fn, void *ctx);
/* External-time mode: runs one cpu_run slice of budget_cycles (see cpu.h: may overshoot by one instruction, returns
 * early when halted with nothing to accept), syncing the devices to the time source before every port access and at
 * the end. Returns the executed CPU cycles. In cycle mode it is machine_run(m, budget_cycles). */
uint32_t machine_run_cpu(machine_t *m, uint32_t budget_cycles);
/* Advances the devices to the time source now (external-time mode; cycle mode: only the CMOS and a held 8042 reply
 * catch up with the device time). For a caller that let wall time pass outside a slice (an idle wait for HLT). */
void machine_sync_devices(machine_t *m);
void machine_set_bios(machine_t *m, machine_bios_fn fn, void *ctx);
/* Port E9h callback (see machine_debug_fn); NULL drops the bytes. Kept by machine_reset. */
void machine_set_debug_port(machine_t *m, machine_debug_fn fn, void *ctx);
/* POST window hook (see machine_post_window_fn); NULL = none. Kept by machine_reset. */
void machine_set_post_window_hook(machine_t *m, machine_post_window_fn fn, void *ctx);
/* For the BIOS: calls the POST window hook, if any. */
void machine_post_window(machine_t *m, bool open);
/* Boot wait hook (see machine_boot_wait_fn); NULL = none. Kept by machine_reset. */
void machine_set_boot_wait_hook(machine_t *m, machine_boot_wait_fn fn, void *ctx);
/* For the BIOS: calls the boot wait hook, if any. */
void machine_boot_wait(machine_t *m);
/* the clock hook (see machine_clock_fn); NULL = none. Kept by machine_reset. */
void machine_set_clock_hook(machine_t *m, machine_clock_fn fn, void *ctx);
/* the speaker hook (see machine_speaker_fn); NULL = none. Kept by machine_reset. */
void machine_set_speaker_hook(machine_t *m, machine_speaker_fn fn, void *ctx);
/* Bumps machine_t.window_gen and drops the CPU's current code window: the CPU asks for a new one before its next
 * instruction (also when it watches the bus's counter, see the top comment). For callers that re-point the arrays
 * or write guest memory behind the bus's back. With a caching bus (the cache) a write that bypasses the cache (e.g.
 * straight into PSRAM) additionally needs the cache's own invalidation (cache_invalidate) - this call only drops the
 * CPU's window, it does not refresh cached lines. */
void machine_invalidate_windows(machine_t *m);
/* For the card's port callbacks (cga_card.c): brings the devices up to the time of the I/O instruction being
 * executed, as the machine's own port callbacks do before every access (inside a cycle-mode slice: to
 * cpu_t.run_cycles; external-time mode: to the time source; the CMOS as well). */
void machine_io_sync(machine_t *m);

#endif
