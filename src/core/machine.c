/* machine.c - the AT machine: memory map, port dispatch, run loop and time. See machine.h. */
#include "rp2atu/machine.h"

#include <stddef.h>
#include <string.h>

#include "rp2atu/hot.h"

/* Out of line on purpose: the per-I/O sync stays one call, so its inlining does not
 * change the register allocation of the port callbacks. */
#if defined(__GNUC__)
#define MACHINE_NOINLINE __attribute__((noinline))
#else
#define MACHINE_NOINLINE
#endif

#define ONE_MB 0x100000u

/* Bytes from a to the next 1 MB boundary: a code window must not cross it (with A20 off the next byte would be
 * folded back by 1 MB). */
static inline uint32_t to_mb_end(uint32_t a) { return ((a | (ONE_MB - 1u)) + 1u) - a; }

/* ROM aliases above 1 MB (callers have ruled out the extended memory first): FF0000h-FFFFFFh and EF0000h-EFFFFFh
 * (= FF0000h with A20 off: the CPU reset entry EFFFF0h); the ROM offset is
 * a & (MACHINE_ROM_SIZE - 1). */
static inline bool rom_alias(uint32_t a) { return (a | ONE_MB) >= MACHINE_AT_ROM_ALIAS; }

/* ---- memory: arrays (machine_init) ----
 * RAM, ROM, extended memory and the ROM aliases; everything else is open bus (the video card's range B0000h-BFFFFh is taken
 * by the card's wrappers before these are called). */

static uint8_t mem_rd8(void *ctx, uint32_t a)
{
    const machine_t *m = ctx;
    if (a < MACHINE_RAM_SIZE)
        return m->mem.ram[a];
    if (a < ONE_MB)
        return a >= MACHINE_ROM_BASE ? m->mem.rom[a - MACHINE_ROM_BASE] : 0xFFu;
    if (a < m->ext_end)
        return m->mem.ext[a - MACHINE_EXT_BASE];
    if (rom_alias(a))
        return m->mem.rom[a & (MACHINE_ROM_SIZE - 1u)];
    return 0xFFu; /* open bus */
}

static void mem_wr8(void *ctx, uint32_t a, uint8_t v)
{
    machine_t *m = ctx;
    if (a < MACHINE_RAM_SIZE)
        m->mem.ram[a] = v;
    else if (a >= MACHINE_EXT_BASE && a < m->ext_end)
        m->mem.ext[a - MACHINE_EXT_BASE] = v;
    /* ROM, ROM aliases and open bus: ignored */
}

static uint16_t mem_rd16(void *ctx, uint32_t a)
{
    const machine_t *m = ctx;
    if (a < MACHINE_RAM_SIZE - 1u)
        return (uint16_t)(m->mem.ram[a] | (m->mem.ram[a + 1u] << 8));
    if (a >= MACHINE_EXT_BASE && a + 1u < m->ext_end) {
        const uint8_t *p = &m->mem.ext[a - MACHINE_EXT_BASE];
        return (uint16_t)(p[0] | (p[1] << 8));
    }
    return (uint16_t)(mem_rd8(ctx, a) | (mem_rd8(ctx, (a + 1u) & m->cpu.addr_mask) << 8));
}

static void mem_wr16(void *ctx, uint32_t a, uint16_t v)
{
    machine_t *m = ctx;
    if (a < MACHINE_RAM_SIZE - 1u) {
        m->mem.ram[a] = (uint8_t)v;
        m->mem.ram[a + 1u] = (uint8_t)(v >> 8);
        return;
    }
    if (a >= MACHINE_EXT_BASE && a + 1u < m->ext_end) {
        uint8_t *p = &m->mem.ext[a - MACHINE_EXT_BASE];
        p[0] = (uint8_t)v;
        p[1] = (uint8_t)(v >> 8);
        return;
    }
    mem_wr8(ctx, a, (uint8_t)v);
    mem_wr8(ctx, (a + 1u) & m->cpu.addr_mask, (uint8_t)(v >> 8));
}

/* ROM window at linear address lin (F0000h-FFFFFh or an alias above 1 MB), NULL elsewhere. */
static inline const uint8_t *rom_window(const machine_t *m, uint32_t lin, uint32_t *avail)
{
    if ((lin >= MACHINE_ROM_BASE && lin < ONE_MB) || (lin >= ONE_MB && rom_alias(lin) && lin <= MACHINE_AT_ADDR_MASK)) {
        uint32_t off = lin & (MACHINE_ROM_SIZE - 1u);
        *avail = MACHINE_ROM_SIZE - off;
        return &m->mem.rom[off];
    }
    *avail = 0u;
    return NULL;
}

/* Live window straight into the backing array, up to the end of the region (see machine.h). */
static const uint8_t *mem_fetch_window(void *ctx, uint32_t lin, uint32_t *avail)
{
    const machine_t *m = ctx;
    if (lin < MACHINE_RAM_SIZE) {
        *avail = MACHINE_RAM_SIZE - lin;
        return &m->mem.ram[lin];
    }
    if (lin >= MACHINE_EXT_BASE && lin < m->ext_end) {
        uint32_t n = m->ext_end - lin, b = to_mb_end(lin);
        *avail = n < b ? n : b;
        return &m->mem.ext[lin - MACHINE_EXT_BASE];
    }
    return rom_window(m, lin, avail);
}

/* ---- memory behind a bus (machine_init_bus) ----
 * RAM and extended memory go to the bus at their linear addresses, ROM comes from the rom pointer, the rest is open
 * bus. CPU_HOT: every guest memory access of the Pico passes through these dispatchers before it
 * reaches the cache, so they run from RAM like the cache's own callbacks. */

static inline bool on_bus(const machine_t *m, uint32_t a)
{
    return a < MACHINE_RAM_SIZE || (a >= MACHINE_EXT_BASE && a < m->ext_end);
}

CPU_HOT static uint8_t bus_rd8(void *ctx, uint32_t a)
{
    const machine_t *m = ctx;
    if (on_bus(m, a))
        return m->membus.read8(m->membus.ctx, a);
    if (a < ONE_MB)
        return a >= MACHINE_ROM_BASE ? m->mem.rom[a - MACHINE_ROM_BASE] : 0xFFu;
    if (rom_alias(a))
        return m->mem.rom[a & (MACHINE_ROM_SIZE - 1u)];
    return 0xFFu; /* open bus */
}

CPU_HOT static void bus_wr8(void *ctx, uint32_t a, uint8_t v)
{
    const machine_t *m = ctx;
    if (on_bus(m, a))
        m->membus.write8(m->membus.ctx, a, v);
    /* ROM, ROM aliases and open bus: ignored */
}

CPU_HOT static uint16_t bus_rd16(void *ctx, uint32_t a)
{
    const machine_t *m = ctx;
    if (a < MACHINE_RAM_SIZE - 1u || (a >= MACHINE_EXT_BASE && a + 1u < m->ext_end))
        return m->membus.read16(m->membus.ctx, a);
    return (uint16_t)(bus_rd8(ctx, a) | (bus_rd8(ctx, (a + 1u) & m->cpu.addr_mask) << 8));
}

CPU_HOT static void bus_wr16(void *ctx, uint32_t a, uint16_t v)
{
    const machine_t *m = ctx;
    if (a < MACHINE_RAM_SIZE - 1u || (a >= MACHINE_EXT_BASE && a + 1u < m->ext_end)) {
        m->membus.write16(m->membus.ctx, a, v);
        return;
    }
    bus_wr8(ctx, a, (uint8_t)v);
    bus_wr8(ctx, (a + 1u) & m->cpu.addr_mask, (uint8_t)(v >> 8));
}

CPU_HOT static const uint8_t *bus_fetch_window(void *ctx, uint32_t lin, uint32_t *avail)
{
    const machine_t *m = ctx;
    uint32_t limit;
    if (lin < MACHINE_RAM_SIZE) {
        limit = MACHINE_RAM_SIZE - lin;
    } else if (lin >= MACHINE_EXT_BASE && lin < m->ext_end) {
        uint32_t b = to_mb_end(lin);
        limit = m->ext_end - lin;
        if (b < limit)
            limit = b;
    } else {
        return rom_window(m, lin, avail);
    }
    uint32_t n = 0u;
    const uint8_t *p = m->membus.fetch_window != NULL ? m->membus.fetch_window(m->membus.ctx, lin, &n) : NULL;
    if (p == NULL || n == 0u) {
        *avail = 0u;
        return NULL;
    }
    *avail = n < limit ? n : limit;
    return p;
}

/* ---- interrupt lines and time ---- */

DEV_HOT static void update_intr(machine_t *m)
{
    bool level = pic_intr(&m->pic);
    if (level != m->cpu.intr)
        cpu_set_intr(&m->cpu, level); /* sets attn when raised */
}

DEV_HOT static void forward_all(machine_t *m)
{
    pic_set_irq(&m->pic, 0u, pit_out(&m->pit, 0u));
    pic_set_irq(&m->pic, 1u, kbc8042_irq1(&m->kbc));
    update_intr(m);
}

/* The slave PIC's INT output -> the master's IRQ 2, then the CPU's INTR. After every change on the
 * slave: its port accesses, IRQ 8, the INTA it answers. */
DEV_HOT static void cascade(machine_t *m)
{
    pic_set_irq(&m->pic, 2u, pic_intr(&m->pic2));
    update_intr(m);
}

/* The CMOS's irq8 -> the slave PIC's IRQ 0 (IRQ 8). */
DEV_HOT static void irq8(machine_t *m)
{
    pic_set_irq(&m->pic2, 0u, m->cmos.irq8);
    cascade(m);
}

/* ---- keyboard delay queue ---- */

/* A delayed code may go to the 8042: it holds nothing and the keyboard is enabled (see machine.h, "Keyboard delay"). */
static bool key_can_send(const machine_t *m)
{
    return (m->kbc.status & KBC8042_ST_OBF) == 0u && m->kbc.q_count == 0u &&
           (m->kbc.cmd_byte & KBC8042_CMD_KBD_OFF) == 0u;
}

/* Device time at which the queue head may go: 1 ms after the acknowledge; MACHINE_KEY_MOD_HOLD_CYCLES more after an
 * Alt/Ctrl press (38h/1Dh) and before an Alt/Ctrl release (B8h/9Dh) - only for a single combination (at most
 * MACHINE_KEY_MOD_HOLD_QUEUE codes queued): a backlog, e.g. an autorepeated Ctrl+Y, goes on at 1 ms (see machine.h,
 * "Keyboard delay"). */
DEV_HOT static uint64_t key_due(const machine_t *m)
{
    if (m->kq_count > MACHINE_KEY_MOD_HOLD_QUEUE)
        return m->key_release_at;
    uint8_t c = m->kq[m->kq_head];
    bool mod = m->kq_last == 0x38u || m->kq_last == 0x1Du || c == 0xB8u || c == 0x9Du;
    return mod ? m->key_release_at + MACHINE_KEY_MOD_HOLD_CYCLES : m->key_release_at;
}

/* The BIOS keyboard buffer (40:1Eh-3Dh, head 40:1Ah, tail 40:1Ch; the same layout as bios_kbd.c, BDA_KB_*) is full:
 * a make code now would be dropped. */
DEV_HOT static bool bios_kbd_buffer_full(machine_t *m)
{
    uint16_t head = machine_peek16(m, 0x41Au);
    uint16_t next = (uint16_t)(machine_peek16(m, 0x41Cu) + 2u);
    if (next >= 0x3Eu)
        next = 0x1Eu;
    return next == head;
}

/* The BIOS keyboard buffer holds a key the program has not fetched yet. */
DEV_HOT static bool bios_kbd_buffer_nonempty(machine_t *m)
{
    return machine_peek16(m, 0x41Au) != machine_peek16(m, 0x41Cu);
}

/* The most recently stored key of the BIOS buffer (word before the tail) is a gray / keypad navigation key: AL = E0h, or
 * AL = 00h with a scan code 47h-53h - the codes that are the same with and without Shift, so the program must read the
 * shift state when it fetches the key. */
DEV_HOT static bool bios_kbd_last_is_nav(machine_t *m)
{
    uint16_t tail = machine_peek16(m, 0x41Cu);
    uint16_t last = machine_peek16(m, 0x400u + (tail == 0x1Eu ? 0x3Cu : (uint16_t)(tail - 2u)));
    uint8_t al = (uint8_t)last, scan = (uint8_t)(last >> 8);
    return al == 0xE0u || (al == 0u && scan >= 0x47u && scan <= 0x53u);
}

/* The queue head is a Shift release (AAh left, B6h right) that has to wait: the BIOS buffer holds an unfetched navigation key. */
DEV_HOT static bool key_head_is_shift_break_held(machine_t *m)
{
    uint8_t c = m->kq[m->kq_head];
    return (c == 0xAAu || c == 0xB6u) && bios_kbd_buffer_nonempty(m) && bios_kbd_last_is_nav(m);
}

DEV_HOT static void pump_keys(machine_t *m)
{
    if (m->kq_count == 0u || !key_can_send(m) || m->dev_time < key_due(m))
        return;
    /* paste flow control: hold make codes while the guest has not fetched the buffered keys - at most
     * MACHINE_KEY_FULL_WAIT_CYCLES (a program with its own INT 09h never empties the BIOS buffer); break codes and
     * E0h store nothing and go on */
    if (m->kq[m->kq_head] < 0x80u && bios_kbd_buffer_full(m)) {
        if (m->kq_full_since == 0u)
            m->kq_full_since = m->dev_time;
        if (m->dev_time - m->kq_full_since < MACHINE_KEY_FULL_WAIT_CYCLES)
            return;
    } else {
        m->kq_full_since = 0u;
    }
    /* a Shift release waits while the newest unfetched key of the BIOS buffer is a navigation key (Shift+arrow gives the
     * same code as the arrow): INT 09h clears the shift state at once, and a slow program (EDIT) would see Shift up for the
     * queued arrows - at most MACHINE_KEY_BREAK_WAIT_CYCLES (a program with its own INT 09h never empties that buffer) */
    if (key_head_is_shift_break_held(m)) {
        if (m->kq_brk_since == 0u)
            m->kq_brk_since = m->dev_time;
        if (m->dev_time - m->kq_brk_since < MACHINE_KEY_BREAK_WAIT_CYCLES)
            return;
    } else {
        m->kq_brk_since = 0u;
    }
    if (!kbc8042_key(&m->kbc, m->kq[m->kq_head]))
        return;
    m->kq_brk_since = 0u;
    m->kq_last = m->kq[m->kq_head];
    m->kq_head = (uint8_t)((m->kq_head + 1u) % MACHINE_KEY_QUEUE_LEN);
    if (--m->kq_count == 0u)
        m->kq_full_since = 0u; /* the next paste gets its own full-buffer wait */
    pic_set_irq(&m->pic, 1u, kbc8042_irq1(&m->kbc));
    update_intr(m);
}

/* Advances PIT and the keyboard delay by n device cycles. The PIT advance is split at every channel-0 edge so the
 * edge-triggered PIC sees each one, even if n spans several (fast timer, the PIT reprogrammed in the middle of a
 * slice, or a long external-time step). The CMOS follows in devices_synced. */
DEV_HOT static void advance_devices(machine_t *m, uint64_t n)
{
    if (n == 0u)
        return;
    m->dev_time += n;
    uint64_t total = (uint64_t)m->pit_rem + n;
    uint64_t ticks = total >> 2;
    m->pit_rem = (uint8_t)(total & 3u);
    while (ticks != 0u) {
        uint32_t e = pit_ticks_to_next_edge(&m->pit, 0u);
        if (e == 0u)
            e = 1u;
        uint64_t step = e < ticks ? e : ticks;
        ticks -= step;
        while (step != 0u) { /* pit_advance takes 32 bits; only an idle channel 0 lets step get that large */
            uint32_t part = step > 0x80000000u ? 0x80000000u : (uint32_t)step;
            pit_advance(&m->pit, part);
            step -= part;
        }
        pic_set_irq(&m->pic, 0u, pit_out(&m->pit, 0u));
    }
    pump_keys(m);
    update_intr(m);
}

/* After the devices were advanced: the CMOS to the same device time, its irq8 to the slave PIC; a keyboard reply held
 * behind the last 60h read (kbc8042_hold_next_reply) goes to the output buffer 1 ms after that read. */
DEV_HOT static void devices_synced(machine_t *m)
{
    cmos_advance(&m->cmos, m->dev_time);
    irq8(m);
    if (m->kbc.hold && m->dev_time >= m->key_release_at) {
        kbc8042_release(&m->kbc);
        pic_set_irq(&m->pic, 1u, kbc8042_irq1(&m->kbc));
        update_intr(m);
    }
}

/* Cycle mode: credits n CPU cycles to the CPU counter and, as the same amount of device time, to the devices. */
DEV_HOT static void advance(machine_t *m, uint32_t n)
{
    m->cycles += n;
    advance_devices(m, n);
}

/* External-time mode: devices to the time source now (never backwards). */
DEV_HOT static void sync_time(machine_t *m)
{
    uint64_t t = m->time_fn(m->time_ctx);
    if (t > m->dev_time)
        advance_devices(m, t - m->dev_time);
}

/* Before a port access: bring the devices up to the cycle the current I/O instruction starts at (cpu_t.run_cycles)
 * inside a cycle-mode slice, or to the time source in external-time mode (there the CPU counter is brought up to
 * run_cycles as well, so machine_cycles() is exact inside I/O callbacks in both modes); then the CMOS. */
DEV_HOT MACHINE_NOINLINE static void sync_io(machine_t *m)
{
    if (m->time_fn != NULL) {
        if (m->in_slice && m->cpu.run_cycles > m->slice_synced) {
            m->cycles += m->cpu.run_cycles - m->slice_synced;
            m->slice_synced = m->cpu.run_cycles;
        }
        sync_time(m);
    } else if (m->in_slice) {
        uint32_t now = m->cpu.run_cycles;
        if (now > m->slice_synced) {
            advance(m, now - m->slice_synced);
            m->slice_synced = now;
        }
    }
    devices_synced(m);
}

/* Before and after a CPU slice: a reset source that fired (port 92h: cpu_reset_pending; the 8042's pulse: its own
 * flag, taken here) or the 286's shutdown resets the CPU (machine.h "CPU reset"). Before: for a source
 * that fired outside a slice (host code, BIOS hook). */
DEV_HOT static void take_cpu_reset(machine_t *m)
{
    bool kbc = kbc8042_take_reset(&m->kbc);
    if (kbc || m->cpu_reset_pending || m->cpu.shutdown) {
        m->cpu_reset_pending = false;
        machine_cpu_reset(m);
    }
}

/* ---- I/O ---- */

/* 8237 stub: channel 0 address/count look like a running refresh (a counter stepped per read), everything else 00h. */
static uint8_t dma_read(machine_t *m, uint16_t port)
{
    if (port == 0x00u || port == 0x01u) {
        m->dma_refresh++;
        uint8_t v = (uint8_t)m->dma_refresh;
        return port == 0x00u ? v : (uint8_t)~v;
    }
    return 0x00u;
}

/* After an 8042 port access: A20 from its output port (only on a change - cpu_set_a20 drops the code window), the
 * delay queue, IRQ1. */
DEV_HOT static void kbc_sync(machine_t *m)
{
    bool a20 = kbc8042_a20(&m->kbc);
    if (a20 != ((m->a20_sources & MACHINE_A20_KBC) != 0u))
        machine_set_a20(m, MACHINE_A20_KBC, a20);
    pump_keys(m);
    pic_set_irq(&m->pic, 1u, kbc8042_irq1(&m->kbc));
    update_intr(m);
}

DEV_HOT static uint8_t io_in8(void *ctx, uint16_t port)
{
    machine_t *m = ctx;
    sync_io(m);
    switch (port) {
    case 0x20u:
    case 0x21u:
        return pic_read(&m->pic, (uint8_t)(port & 1u));
    case 0x40u:
    case 0x41u:
    case 0x42u:
    case 0x43u:
        return pit_read(&m->pit, (uint8_t)(port & 3u));
    case 0x60u:
    case 0x64u: {
        bool was_full = (m->kbc.status & KBC8042_ST_OBF) != 0u;
        if (port == 0x60u)
            kbc8042_hold_next_reply(&m->kbc); /* the next reply byte 1 ms later, released in devices_synced */
        uint8_t v = kbc8042_read(&m->kbc, (uint8_t)(port - 0x60u));
        if (port == 0x60u && was_full) {
            m->key_release_at = m->dev_time + MACHINE_KEY_DELAY_CYCLES; /* acknowledge: next code in 1 ms */
            pic_set_irq(&m->pic, 1u, false); /* the output buffer emptied: a byte that follows gets its own edge */
        }
        kbc_sync(m);
        return v;
    }
    case 0x61u:
        m->refresh_toggle ^= 0x10u;
        return (uint8_t)((m->port61 & 0x0Fu) | m->refresh_toggle | (pit_out(&m->pit, 2u) ? 0x20u : 0x00u));
    case 0x70u:
    case 0x71u: {
        uint8_t v = cmos_read(&m->cmos, (uint8_t)(port & 1u), m->dev_time);
        irq8(m); /* reading register C drops irq8 */
        return v;
    }
    case MACHINE_PORT92:
        return m->port92;
    case MACHINE_DEBUG_PORT:
        return MACHINE_DEBUG_PORT; /* presence check */
    case 0xA0u:
    case 0xA1u:
        return pic_read(&m->pic2, (uint8_t)(port & 1u));
    default:
        break;
    }
    if (port <= 0x0Fu || port == 0x80u)
        return dma_read(m, port);
    if (port >= 0x81u && port <= 0x8Fu)
        return m->dma_page[port & 0x0Fu];
    return 0xFFu; /* EEh, unknown */
}

DEV_HOT static void io_out8(void *ctx, uint16_t port, uint8_t v)
{
    machine_t *m = ctx;
    sync_io(m);
    switch (port) {
    case 0x20u:
    case 0x21u: {
        if (port == 0x21u && m->pic.init_state == PIC_INIT_ICW3)
            m->pic_icw3 = v; /* the master's ICW3 */
        bool timer_in_service = (m->pic.isr & 1u) != 0u;
        pic_write(&m->pic, (uint8_t)(port & 1u), v);
        update_intr(m);
        if (m->exit_on_timer_eoi && timer_in_service && (m->pic.isr & 1u) == 0u)
            cpu_request_exit(&m->cpu); /* end of the timer interrupt: the platform's catch-up delivers the next tick */
        return;
    }
    case 0x40u:
    case 0x41u:
    case 0x42u:
    case 0x43u:
        pit_write(&m->pit, (uint8_t)(port & 3u), v); /* a control word can move OUT at once */
        pic_set_irq(&m->pic, 0u, pit_out(&m->pit, 0u));
        update_intr(m);
        /* speaker: channel 2's count, or a channel-2 control word that is not a latch command */
        if (m->speaker_fn != NULL &&
            (port == 0x42u || (port == 0x43u && (v & 0xC0u) == 0x80u && (v & 0x30u) != 0u)))
            m->speaker_fn(m->speaker_ctx, m);
        return;
    case 0x60u:
    case 0x64u:
        kbc8042_write(&m->kbc, (uint8_t)(port - 0x60u), v);
        kbc_sync(m);
        if (m->kbc.reset_pulse)
            cpu_request_exit(&m->cpu); /* the pulse stays flagged in m->kbc: take_cpu_reset after the slice */
        return;
    case 0x61u:
        m->port61 = v; /* speaker gate/data stored; no keyboard function */
        pit_set_gate(&m->pit, 2u, (v & 0x01u) != 0u);
        pic_set_irq(&m->pic, 0u, pit_out(&m->pit, 0u));
        update_intr(m);
        if (m->speaker_fn != NULL) /* speaker hook */
            m->speaker_fn(m->speaker_ctx, m);
        return;
    case 0x70u:
    case 0x71u:
        cmos_write(&m->cmos, (uint8_t)(port & 1u), v, m->dev_time); /* 70h bit 7: the NMI mask */
        irq8(m); /* register B can raise or drop irq8 */
        if (m->cmos.clock_written) { /* the guest set the clock */
            m->cmos.clock_written = false;
            if (m->clock_fn != NULL)
                m->clock_fn(m->clock_ctx, m);
        }
        return;
    case MACHINE_PORT92: {
        bool fast_reset = (m->port92 & 0x01u) == 0u && (v & 0x01u) != 0u; /* bit 0: 0 -> 1 */
        m->port92 = v;
        machine_set_a20(m, MACHINE_A20_PORT92, (v & 0x02u) != 0u);
        if (fast_reset) {
            m->cpu_reset_pending = true; /* taken after the slice (take_cpu_reset) */
            cpu_request_exit(&m->cpu);
        }
        return;
    }
    case 0xA0u:
    case 0xA1u: /* slave PIC */
        if (port == 0xA1u && m->pic2.init_state == PIC_INIT_ICW3)
            m->pic2_icw3 = v;
        pic_write(&m->pic2, (uint8_t)(port & 1u), v);
        cascade(m);
        return;
    case MACHINE_DEBUG_PORT:
        if (m->debug_fn != NULL)
            m->debug_fn(m->debug_ctx, v);
        return;
    case MACHINE_BIOS_PORT:
        if (m->bios_fn != NULL) {
            m->bios_fn(m->bios_ctx, m);
            forward_all(m); /* the hook may have touched devices directly */
        }
        return;
    default:
        break;
    }
    if (port >= 0x81u && port <= 0x8Fu)
        m->dma_page[port & 0x0Fu] = v;
    /* DMA stub and unknown ports: ignored */
}

DEV_HOT static uint16_t io_in16(void *ctx, uint16_t port)
{
    uint8_t lo = io_in8(ctx, port);
    return (uint16_t)(lo | (io_in8(ctx, (uint16_t)(port + 1u)) << 8));
}

DEV_HOT static void io_out16(void *ctx, uint16_t port, uint16_t v)
{
    io_out8(ctx, port, (uint8_t)v);
    io_out8(ctx, (uint16_t)(port + 1u), (uint8_t)(v >> 8));
}

/* INTA: the master answers; for its IR2 in cascade mode the slave with ID 2 supplies the vector (no
 * slave with that ID: the data bus floats, FFh). See machine.h. */
static uint8_t bus_inta(void *ctx)
{
    machine_t *m = ctx;
    uint8_t vector = pic_inta(&m->pic);
    if (vector == (uint8_t)(m->pic.vector_base | 2u) && !m->pic.single && (m->pic_icw3 & 0x04u) != 0u)
        vector = (!m->pic2.single && (m->pic2_icw3 & 0x07u) == 2u) ? pic_inta(&m->pic2) : 0xFFu;
    cascade(m);
    return vector;
}

/* ---- public ---- */

/* Common part of the init functions: m->mem / m->membus are set, bus holds the memory callbacks. */
static void init_common(machine_t *m, const machine_config_t *cfg, cpu_bus_t *bus)
{
    m->config = *cfg;
    m->ext_end = MACHINE_EXT_BASE + cfg->ext_size;
    bus->ctx = m;
    bus->in8 = io_in8;
    bus->out8 = io_out8;
    bus->in16 = io_in16;
    bus->out16 = io_out16;
    bus->inta = bus_inta;
    m->video = cfg->video; /* the card wraps the callbacks built above */
    m->video->attach(m, bus);
    cpu_init(&m->cpu, bus);
    /* the CMOS is battery-backed: built here, machine_reset keeps it */
    static const cmos_time_t rtc_default = MACHINE_AT_RTC_DEFAULT;
    cmos_init(&m->cmos, &rtc_default, MACHINE_RAM_SIZE / 1024u, cfg->ext_size / 1024u, MACHINE_AT_FLOPPY_TYPES);
    machine_reset(m);
}

/* The configurations machine_init / machine_init_bus accept (see machine.h). */
static bool config_valid(const machine_config_t *cfg)
{
    if (cfg->video == NULL || cfg->video->attach == NULL || cfg->video->reset == NULL)
        return false;
    return (cfg->ext_size & 0xFFFFu) == 0u && cfg->ext_size <= MACHINE_AT_EXT_MAX;
}

bool machine_init(machine_t *m, const machine_config_t *cfg, const machine_mem_t *mem)
{
    if (!config_valid(cfg) || (cfg->ext_size != 0u && mem->ext == NULL))
        return false;
    memset(m, 0, sizeof *m);
    m->mem = *mem;
    cpu_bus_t bus = {
        .read8 = mem_rd8,
        .write8 = mem_wr8,
        .read16 = mem_rd16,
        .write16 = mem_wr16,
        .fetch_window = mem_fetch_window,
        .window_gen = &m->window_gen,
    };
    init_common(m, cfg, &bus);
    return true;
}

bool machine_init_bus(machine_t *m, const machine_config_t *cfg, const machine_membus_t *membus, const uint8_t *rom)
{
    if (!config_valid(cfg))
        return false;
    memset(m, 0, sizeof *m);
    m->mem.rom = rom;
    m->membus = *membus;
    m->on_membus = true;
    cpu_bus_t bus = {
        .read8 = bus_rd8,
        .write8 = bus_wr8,
        .read16 = bus_rd16,
        .write16 = bus_wr16,
        .fetch_window = bus_fetch_window,
        /* the bus's own counter if it has one (see machine.h, "Window generation") */
        .window_gen = membus->window_gen != NULL ? membus->window_gen : &m->window_gen,
    };
    init_common(m, cfg, &bus);
    /* the core serves cache hits in RAM and extended memory itself (see machine.h, "Code window") */
    if (membus->cache != NULL)
        cpu_set_fastmem(&m->cpu, membus->cache, MACHINE_RAM_SIZE, MACHINE_EXT_BASE, m->ext_end);
    return true;
}

void machine_set_a20(machine_t *m, unsigned source, bool on)
{
    if (on)
        m->a20_sources = (uint8_t)(m->a20_sources | source);
    else
        m->a20_sources = (uint8_t)(m->a20_sources & ~source);
    cpu_set_a20(&m->cpu, m->a20_sources != 0u);
}

bool machine_a20(const machine_t *m)
{
    return m->a20_sources != 0u;
}

void machine_set_rtc(machine_t *m, const cmos_time_t *t)
{
    cmos_set_time(&m->cmos, t);
}

bool machine_nmi_enabled(const machine_t *m)
{
    return (m->cmos.index & CMOS_NMI_OFF) == 0u;
}

void machine_membus_from_cache(machine_membus_t *bus, cache_t *c)
{
    cpu_bus_t cb;
    memset(&cb, 0, sizeof cb);
    cache_bus_attach(c, &cb);
    bus->read8 = cb.read8;
    bus->write8 = cb.write8;
    bus->read16 = cb.read16;
    bus->write16 = cb.write16;
    bus->fetch_window = cb.fetch_window;
    bus->window_gen = cb.window_gen;
    bus->ctx = cb.ctx;
    bus->cache = c;
}

/* ---- guest memory access for BIOS and host code ----
 * Through the CPU's bus callbacks, i.e. the video card's wrappers around the machine's own. These writes bypass the
 * core's write path, so each one tells the CPU's descriptor cache (cpu_desc_cache_write_check) which bytes it wrote -
 * every guest memory writer outside the core (BIOS INT 13h/15h/87h, disk data, the test channel, loaders) goes
 * through machine_poke8/16 or machine_copy_in. Code that writes guest memory past these three must call
 * cpu_desc_cache_write_check itself. */

uint8_t machine_peek8(machine_t *m, uint32_t lin)
{
    return m->cpu.bus.read8(m, lin & MACHINE_AT_ADDR_MASK);
}

void machine_poke8(machine_t *m, uint32_t lin, uint8_t v)
{
    lin &= MACHINE_AT_ADDR_MASK;
    cpu_desc_cache_write_check(&m->cpu, lin, 1u);
    m->cpu.bus.write8(m, lin, v);
}

uint16_t machine_peek16(machine_t *m, uint32_t lin)
{
    return m->cpu.bus.read16(m, lin & MACHINE_AT_ADDR_MASK);
}

void machine_poke16(machine_t *m, uint32_t lin, uint16_t v)
{
    lin &= MACHINE_AT_ADDR_MASK;
    /* a high byte that wraps (lin = FFFFFFh, or a carry out of the A20 mask) lands on an address the descriptor cache
     * never fills (see cpu_286_fetch_desc), so [lin, lin + 2) is enough */
    cpu_desc_cache_write_check(&m->cpu, lin, 2u);
    m->cpu.bus.write16(m, lin, v);
}

/* Array backend: the bytes [lin, lin + n) if they lie inside RAM or inside the extended memory, else NULL. */
static uint8_t *array_span(const machine_t *m, uint32_t lin, uint32_t n)
{
    if (m->on_membus)
        return NULL;
    if (lin < MACHINE_RAM_SIZE && n <= MACHINE_RAM_SIZE - lin)
        return &m->mem.ram[lin];
    if (lin >= MACHINE_EXT_BASE && lin < m->ext_end && n <= m->ext_end - lin)
        return &m->mem.ext[lin - MACHINE_EXT_BASE];
    return NULL;
}

void machine_copy_in(machine_t *m, uint32_t lin, const uint8_t *src, uint32_t n)
{
    lin &= MACHINE_AT_ADDR_MASK;
    uint8_t *p = array_span(m, lin, n);
    if (p != NULL) {
        memcpy(p, src, n);
        cpu_desc_cache_write_check(&m->cpu, lin, n);
        return;
    }
    for (uint32_t i = 0; i < n; i++)
        machine_poke8(m, lin + i, src[i]); /* checks each byte */
}

void machine_copy_out(machine_t *m, uint32_t lin, uint8_t *dst, uint32_t n)
{
    lin &= MACHINE_AT_ADDR_MASK;
    const uint8_t *p = array_span(m, lin, n);
    if (p != NULL) {
        memcpy(dst, p, n);
        return;
    }
    for (uint32_t i = 0; i < n; i++)
        dst[i] = machine_peek8(m, lin + i);
}

void machine_attach_drive(machine_t *m, unsigned drive, const blockdev_t *bd)
{
    if (drive >= MACHINE_DRIVES)
        return;
    if (bd == NULL) {
        memset(&m->drive[drive], 0, sizeof m->drive[drive]);
        m->drive_present[drive] = false;
    } else {
        m->drive[drive] = *bd;
        m->drive_present[drive] = true;
    }
}

const blockdev_t *machine_drive(const machine_t *m, unsigned drive)
{
    if (drive >= MACHINE_DRIVES || !m->drive_present[drive])
        return NULL;
    return &m->drive[drive];
}

void machine_attach_hdd(machine_t *m, const blockdev_t *bd)
{
    if (bd == NULL) {
        memset(&m->hdd, 0, sizeof m->hdd);
        m->hdd_present = false;
    } else {
        m->hdd = *bd;
        m->hdd_present = true;
    }
}

const blockdev_t *machine_hdd(const machine_t *m)
{
    return m->hdd_present ? &m->hdd : NULL;
}

void machine_reset(machine_t *m)
{
    /* A20 policy (cpu_init may have restored the default), the 8042 at power-up and the A20 sources in their power-up
     * state (8042 on - its output port powers up with the A20 bit set -, port 92h off), the 286's reset entry at
     * FFFFF0h */
    cpu_set_a20_policy(&m->cpu, MACHINE_AT_A20_OFF_MASK, MACHINE_AT_A20_ON_MASK);
    kbc8042_init(&m->kbc);
    m->port92 = 0u;
    m->a20_sources = kbc8042_a20(&m->kbc) ? MACHINE_A20_KBC : 0u;
    cpu_set_a20(&m->cpu, m->a20_sources != 0u);
    cpu_reset_at(&m->cpu);
    pic_init(&m->pic);
    pic_init(&m->pic2);
    m->pic_icw3 = 0u;
    m->pic2_icw3 = 0u;
    pit_init(&m->pit);
    m->port61 = 0u;
    pit_set_gate(&m->pit, 2u, false);
    m->refresh_toggle = 0u;
    m->pit_rem = 0u;
    m->dma_refresh = 0u;
    memset(m->dma_page, 0, sizeof m->dma_page);
    m->cpu_reset_pending = false;
    m->kq_count = 0u; /* keyboard delay queue: flushed like the keyboard's buffer */
    m->kq_last = 0u;
    m->kq_full_since = 0u;
    m->kq_brk_since = 0u;
    m->key_release_at = 0u;
    m->video->reset(m);
    m->window_gen++; /* in_slice/slice_synced untouched: a reset from the BIOS hook happens inside a slice */
    forward_all(m);
    if (m->speaker_fn != NULL) /* port 61h = 0 - a tone of the old run ends */
        m->speaker_fn(m->speaker_ctx, m);
}

void machine_cpu_reset(machine_t *m)
{
    cpu_reset_at(&m->cpu); /* the A20 state and policy stay (cpu_reset leaves them) */
    m->window_gen++;
    update_intr(m); /* the reset dropped the INTR line; the PIC may still assert it */
}

uint64_t machine_cycles_to_timer_edge(const machine_t *m)
{
    uint32_t e = pit_ticks_to_next_edge(&m->pit, 0u);
    if (e == UINT32_MAX)
        return UINT64_MAX;
    if (e == 0u)
        e = 1u;
    return (uint64_t)e * 4u - m->pit_rem; /* >= 1: pit_rem <= 3 */
}

uint64_t machine_cycles_to_event(const machine_t *m)
{
    uint64_t best = machine_cycles_to_timer_edge(m);
    if (m->kq_count != 0u && key_can_send(m) && key_due(m) > m->dev_time) {
        uint64_t k = key_due(m) - m->dev_time;
        if (k < best)
            best = k;
    }
    if (m->kbc.hold) { /* a held keyboard reply */
        uint64_t k = m->key_release_at > m->dev_time ? m->key_release_at - m->dev_time : 1u;
        if (k < best)
            best = k;
    }
    uint64_t t = cmos_next_event(&m->cmos);
    if (t != UINT64_MAX) {
        uint64_t c = t > m->dev_time ? t - m->dev_time : 1u;
        if (c < best)
            best = c;
    }
    return best;
}

DEV_HOT uint32_t machine_run_cpu(machine_t *m, uint32_t budget_cycles)
{
    if (m->time_fn == NULL)
        return machine_run(m, budget_cycles);
    if (budget_cycles == 0u)
        return 0u;
    take_cpu_reset(m);
    m->slice_synced = 0u;
    m->in_slice = true;
    uint32_t ran = cpu_run(&m->cpu, budget_cycles);
    m->in_slice = false;
    if (ran > m->slice_synced)
        m->cycles += ran - m->slice_synced;
    sync_time(m);
    devices_synced(m);
    take_cpu_reset(m);
    return ran;
}

void machine_sync_devices(machine_t *m)
{
    if (m->time_fn != NULL)
        sync_time(m);
    devices_synced(m);
}

uint32_t machine_run(machine_t *m, uint32_t budget_cycles)
{
    uint32_t done = 0u;
    if (m->time_fn != NULL) {
        while (done < budget_cycles) {
            uint32_t slice = budget_cycles - done;
            if (slice > MACHINE_SLICE_MAX)
                slice = MACHINE_SLICE_MAX;
            uint32_t ran = machine_run_cpu(m, slice);
            done += ran;
            if (ran < slice && m->cpu.halted)
                break; /* halted with nothing to accept (a short run on cpu_request_exit just goes on) */
        }
        return done;
    }
    while (done < budget_cycles) {
        uint32_t slice = budget_cycles - done;
        if (slice > MACHINE_SLICE_MAX)
            slice = MACHINE_SLICE_MAX;
        uint64_t to_event = machine_cycles_to_event(m);
        if (to_event < slice)
            slice = (uint32_t)to_event;
        take_cpu_reset(m);
        m->slice_synced = 0u;
        m->in_slice = true;
        uint32_t ran = cpu_run(&m->cpu, slice);
        m->in_slice = false;
        if (ran < slice && m->cpu.halted)
            ran = slice; /* halted with nothing to accept: the rest of the slice passes idle (not on an exit request) */
        advance(m, ran - m->slice_synced);
        devices_synced(m);
        take_cpu_reset(m);
        done += ran;
    }
    return done;
}

bool machine_key(machine_t *m, uint8_t scancode)
{
    if (m->key_delay) {
        if (m->kq_count >= MACHINE_KEY_QUEUE_LEN)
            return false;
        m->kq[(m->kq_head + m->kq_count) % MACHINE_KEY_QUEUE_LEN] = scancode;
        m->kq_count++;
        pump_keys(m);
        return true;
    }
    bool ok = kbc8042_key(&m->kbc, scancode);
    pic_set_irq(&m->pic, 1u, kbc8042_irq1(&m->kbc));
    update_intr(m);
    return ok;
}

unsigned machine_key_space(const machine_t *m)
{
    if (m->key_delay)
        return MACHINE_KEY_QUEUE_LEN - m->kq_count;
    return KBC8042_QUEUE_LEN - m->kbc.q_count;
}

void machine_set_key_delay(machine_t *m, bool on)
{
    if (!on) {
        while (m->kq_count != 0u && kbc8042_key(&m->kbc, m->kq[m->kq_head])) {
            m->kq_head = (uint8_t)((m->kq_head + 1u) % MACHINE_KEY_QUEUE_LEN);
            m->kq_count--;
        }
        m->kq_count = 0u;
        m->kq_last = 0u;
        m->kq_full_since = 0u;
        m->kq_brk_since = 0u;
        pic_set_irq(&m->pic, 1u, kbc8042_irq1(&m->kbc));
        update_intr(m);
    }
    m->key_delay = on;
}

uint8_t machine_kbd_typematic(const machine_t *m)
{
    return m->kbc.typematic;
}

DEV_HOT uint64_t machine_cycles(const machine_t *m)
{
    return m->cycles;
}

DEV_HOT uint64_t machine_device_time(const machine_t *m)
{
    return m->dev_time;
}

void machine_set_time_source(machine_t *m, machine_time_fn fn, void *ctx)
{
    m->time_fn = fn;
    m->time_ctx = ctx;
}

void machine_set_bios(machine_t *m, machine_bios_fn fn, void *ctx)
{
    m->bios_fn = fn;
    m->bios_ctx = ctx;
}

void machine_set_debug_port(machine_t *m, machine_debug_fn fn, void *ctx)
{
    m->debug_fn = fn;
    m->debug_ctx = ctx;
}

void machine_set_post_window_hook(machine_t *m, machine_post_window_fn fn, void *ctx)
{
    m->post_window_fn = fn;
    m->post_window_ctx = ctx;
}

void machine_post_window(machine_t *m, bool open)
{
    if (m->post_window_fn != NULL)
        m->post_window_fn(m->post_window_ctx, open);
}

void machine_set_boot_wait_hook(machine_t *m, machine_boot_wait_fn fn, void *ctx)
{
    m->boot_wait_fn = fn;
    m->boot_wait_ctx = ctx;
}

void machine_set_clock_hook(machine_t *m, machine_clock_fn fn, void *ctx)
{
    m->clock_fn = fn;
    m->clock_ctx = ctx;
}

void machine_set_speaker_hook(machine_t *m, machine_speaker_fn fn, void *ctx)
{
    m->speaker_fn = fn;
    m->speaker_ctx = ctx;
}

void machine_boot_wait(machine_t *m)
{
    if (m->boot_wait_fn != NULL)
        m->boot_wait_fn(m->boot_wait_ctx);
}

void machine_invalidate_windows(machine_t *m)
{
    m->window_gen++;
    m->cpu.win_len = 0u; /* also when the CPU watches the bus's counter (machine.h, "Window generation") */
}

DEV_HOT void machine_io_sync(machine_t *m)
{
    sync_io(m);
}
