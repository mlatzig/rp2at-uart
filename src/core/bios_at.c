/* Without serial ports (H1 task 3); the hard disk since U3 task 4.
 * bios_at.c - the AT parts of the BIOS: POST
 * and the resume after a CPU reset, INT 15h (86h/87h/88h/89h/C0h), the RTC functions of INT 1Ah, INT 70h and the
 * keyboard replies seen by INT 09h; the behaviour is described in bios.h. Devices are programmed through their ports
 * (bios_out/bios_in), as the ROM code of an AT does; only the CMOS floppy byte (cmos_set_floppy), the hard disk type
 * (cmos_set_hdd, in bios_hdd.c) and the clock for the tick count (cmos_get_time) are taken directly. */
#include <stddef.h>

#include "rp2atu/bios_internal.h"
#include "rp2atu/bios_rom.h"
#include "rp2atu/cmos.h"
#include "rp2atu/cpu_internal.h"
#include "rp2atu/kbc8042.h"
#include "rp2atu/version.h"

#define SHUTDOWN_RESUME_EOI 0x05u   /* CMOS 0Fh: EOI, then JMP FAR [40:67h] */
#define SHUTDOWN_BLOCK_MOVE 0x09u   /* return from a block move: SS:SP = [40:67h], POP DS, POP ES, POPA, IRET */
#define SHUTDOWN_RESUME 0x0Au       /* JMP FAR [40:67h] without an EOI */

#define CMOS_BASE_KB_LO 0x15u
#define CMOS_BASE_KB_HI 0x16u
#define CMOS_EXT_KB_LO 0x30u
#define CMOS_EXT_KB_HI 0x31u
#define CMOS_ALARM_SEC 0x01u
#define CMOS_ALARM_MIN 0x03u
#define CMOS_ALARM_HOUR 0x05u
#define CMOS_B_DSE 0x01u

#define EXT_KB_MAX 15360u           /* INT 15h AH=88h reports at most 15 MB */

/* RTC wait of INT 15h AH=83h/86h in the BIOS data area, as on the IBM AT (guest-visible) */
#define BDA_USER_FLAG 0x98u         /* far pointer (offset, segment) to the byte whose bit 7 is set at the end */
#define BDA_RTC_COUNT 0x9Cu         /* dword: the interval in us as requested (CX:DX) */
#define BDA_RTC_WAIT 0xA0u          /* bit 0 = a wait is running, bit 7 = posted (86h: its own flag byte) */
#define RTC_WAIT_ACTIVE 0x01u
#define RTC_WAIT_POSTED 0x80u
#define WAIT_NONE 0x00u
#define WAIT_EVENT 0x83u
#define WAIT_BUSY 0x86u
#define TICKS_PER_DAY 1573040u      /* 1800B0h, the INT 08h midnight count */
#define SECONDS_PER_DAY 86400u

#define AT_RAM_KB 640u

/* ---- devices ---- */

uint8_t bios_cmos_rd(bios_t *b, uint8_t reg)
{
    bios_out(b, 0x70u, (uint8_t)(reg | (b->m->cmos.index & CMOS_NMI_OFF))); /* the NMI mask bit stays */
    return bios_in(b, 0x71u);
}

static void cmos_wr(bios_t *b, uint8_t reg, uint8_t v)
{
    bios_out(b, 0x70u, (uint8_t)(reg | (b->m->cmos.index & CMOS_NMI_OFF)));
    bios_out(b, 0x71u, v);
}

/* One byte from the 8042's output buffer, if there is one. A held keyboard reply (the 8042 paces them 1 ms apart,
 * kbc8042_hold_next_reply) is released at once: a real BIOS polls for it, this one runs without device time passing. */
static bool kbc_read(bios_t *b, uint8_t *v)
{
    if (b->m->kbc.hold)
        kbc8042_release(&b->m->kbc);
    if ((bios_in(b, 0x64u) & KBC8042_ST_OBF) == 0u)
        return false;
    *v = bios_in(b, 0x60u);
    return true;
}

static void kbc_flush(bios_t *b)
{
    uint8_t v;
    for (unsigned i = 0; i < 2u * KBC8042_QUEUE_LEN && kbc_read(b, &v); i++) {
    }
}

static void kbc_output_port(bios_t *b, uint8_t v)
{
    bios_out(b, 0x64u, 0xD1u);
    bios_out(b, 0x60u, v);
}

static void pic_init_pair(bios_t *b, uint8_t master_base, uint8_t slave_base, uint8_t master_mask, uint8_t slave_mask)
{
    bios_out(b, 0x20u, 0x11u);         /* ICW1: edge, cascade, ICW4 */
    bios_out(b, 0x21u, master_base);   /* ICW2 */
    bios_out(b, 0x21u, 0x04u);         /* ICW3: slave on IR2 */
    bios_out(b, 0x21u, 0x01u);         /* ICW4: 8086 mode */
    bios_out(b, 0x21u, master_mask);
    bios_out(b, 0xA0u, 0x11u);
    bios_out(b, 0xA1u, slave_base);
    bios_out(b, 0xA1u, 0x02u);         /* ICW3: slave ID 2 */
    bios_out(b, 0xA1u, 0x01u);
    bios_out(b, 0xA1u, slave_mask);
}

static void eoi_both(bios_t *b)
{
    bios_out(b, 0xA0u, 0x20u);
    bios_out(b, 0x20u, 0x20u);
}

/* CMOS drive type of drive slot d: from the medium (1 = 360K, 2 = 1.2M, 3 = 720K, 4 = 1.44M), 4 for a drive without
 * a medium, 0 if no drive is attached. */
static uint8_t drive_type(bios_t *b, unsigned d)
{
    const blockdev_t *bd = machine_drive(b->m, d);
    if (bd == NULL)
        return 0u;
    uint16_t cyl;
    uint8_t heads, spt;
    bool wp;
    if (bd->geometry == NULL || !bd->geometry(bd->ctx, &cyl, &heads, &spt, &wp))
        return 4u;
    if (spt >= 18u)
        return 4u;
    if (spt >= 15u)
        return 2u;
    return cyl > 40u ? 3u : 1u;
}

/* ---- POST and resume ---- */

/* CMOS 0Fh = 05h/09h/0Ah: back to the program that reset the CPU (40:67h). true if resumed. */
static bool resume(bios_t *b, uint8_t shutdown)
{
    if (shutdown != SHUTDOWN_RESUME_EOI && shutdown != SHUTDOWN_BLOCK_MOVE && shutdown != SHUTDOWN_RESUME)
        return false;
    cpu_t *c = &b->m->cpu;
    if (shutdown == SHUTDOWN_BLOCK_MOVE) {
        /* The IBM AT's return into its INT 15h AH=87h code - 40:67h holds the caller's SS:SP and that
         * stack DS, ES, the PUSHA frame and the INT frame. Windows 3.x standard mode (DOSX.EXE) leaves protected
         * mode this way: it builds the frame itself and resets the CPU with shutdown code 09h. */
        cpu_set_sreg(c, SEG_SS, bios_bda16(b, BDA_RESUME_PTR + 2u));
        c->r[REG_SP] = bios_bda16(b, BDA_RESUME_PTR);
        cpu_set_sreg(c, SEG_DS, cpu_pop(c));
        cpu_set_sreg(c, SEG_ES, cpu_pop(c));
        static const int popa[8] = {REG_DI, REG_SI, REG_BP, REG_SP, REG_BX, REG_DX, REG_CX, REG_AX};
        for (unsigned i = 0; i < 8u; i++) {
            uint16_t v = cpu_pop(c);
            if (popa[i] != REG_SP)
                c->r[popa[i]] = v;
        }
        cpu_iret(c);
        return true;
    }
    if (shutdown != SHUTDOWN_RESUME)
        eoi_both(b);
    cpu_set_sreg(c, SEG_CS, bios_bda16(b, BDA_RESUME_PTR + 2u));
    c->ip = bios_bda16(b, BDA_RESUME_PTR);
    return true;
}

void bios_ticks_from_rtc(bios_t *b)
{
    cmos_time_t t;
    cmos_get_time(&b->m->cmos, &t);
    uint32_t secs = (uint32_t)t.hour * 3600u + (uint32_t)t.min * 60u + t.sec;
    uint32_t ticks = (uint32_t)((uint64_t)secs * TICKS_PER_DAY / SECONDS_PER_DAY);
    bios_set_bda16(b, BDA_TICKS, (uint16_t)ticks);
    bios_set_bda16(b, BDA_TICKS + 2u, (uint16_t)(ticks >> 16));
}

static void post(bios_t *b)
{
    machine_t *m = b->m;
    bios_setup_bda(b);
    /* NumLock is always on at the POST */
    bios_set_bda8(b, BDA_KB_FLAGS, KB_NUM);
    b->sysconf_shown = false; /* the box again at this boot's first INT 19h */
    /* 8042: self-test, command byte (IRQ 1, SYS, translation), keyboard reset, A20 off */
    uint8_t v = 0u;
    kbc_flush(b);
    bios_out(b, 0x64u, 0xAAu);
    (void)kbc_read(b, &v); /* 55h */
    bios_out(b, 0x64u, 0x60u);
    bios_out(b, 0x60u, KBC8042_CMD_DEFAULT);
    bios_out(b, 0x60u, 0xFFu);
    (void)kbc_read(b, &v); /* FAh */
    b->kbd_reset = kbc_read(b, &v) ? v : 0u; /* AAh: keyboard self-test passed */
    kbc_flush(b);
    kbc_output_port(b, 0xDDu); /* A20 off, reset line released */
    bios_out(b, MACHINE_PORT92, 0x00u);
    /* both 8259s (the IRQ edges of the 8042 activity above are cleared by ICW1), all masked meanwhile */
    pic_init_pair(b, 0x08u, 0x70u, 0xFFu, 0xFFu);
    /* 8253 channel 0: 18.2 Hz */
    bios_out(b, 0x43u, 0x36u);
    bios_out(b, 0x40u, 0x00u);
    bios_out(b, 0x40u, 0x00u);
    /* RTC interrupts off, pending flags cleared */
    cmos_wr(b, CMOS_REG_B, CMOS_B_24H);
    (void)bios_cmos_rd(b, CMOS_REG_C);
    /* configuration: floppy types from the attached drives, equipment word and memory from the CMOS */
    cmos_set_floppy(&m->cmos, (uint8_t)(drive_type(b, 0u) << 4 | drive_type(b, 1u)));
    uint8_t types = bios_cmos_rd(b, CMOS_FLOPPY);
    unsigned drives = ((types & 0xF0u) != 0u) + ((types & 0x0Fu) != 0u);
    /* video bits: always 10b = 80x25 colour (the CGA card is fixed, whatever the CMOS says); no serial ports, no printer */
    uint16_t eq = 0x20u;
    if (drives != 0u)
        eq |= (uint16_t)(0x01u | ((drives - 1u) << 6));
    bios_set_bda16(b, BDA_EQUIPMENT, eq);
    unsigned base_kb = bios_cmos_rd(b, CMOS_BASE_KB_LO) | (unsigned)bios_cmos_rd(b, CMOS_BASE_KB_HI) << 8;
    bios_set_bda16(b, BDA_MEMORY_KB, (uint16_t)(base_kb > AT_RAM_KB ? AT_RAM_KB : base_kb));
    bios_hdd_post(b); /* U3 task 4: 40:75h, CMOS 12h/19h + parameters (type 47), the platform's C: sync request */
    bios_disk_post(b); /* U5 task 3: the platform's B: sync request */
    bios_ticks_from_rtc(b); /* time of day from the RTC */
    /* timer, keyboard and the cascade on the master; the RTC (its interrupts are off) on the slave */
    bios_out(b, 0x21u, 0xF8u);
    bios_out(b, 0xA1u, 0xFEu);
    bios_video_set_mode(b, 3u);
    bios_video_puts(b, "RP2AT-UART BIOS " RP2ATU_VERSION "\r\n");   /* the project version, cmake/version.cmake */
    bios_put_uint(b, bios_bda16(b, BDA_MEMORY_KB));
    bios_video_puts(b, " KB RAM, ");
    bios_put_uint(b, bios_cmos_rd(b, CMOS_EXT_KB_LO) | (unsigned)bios_cmos_rd(b, CMOS_EXT_KB_HI) << 8);
    bios_video_puts(b, " KB extended\r\n\r\n");
}

void bios_at_init(bios_t *b)
{
    uint8_t shutdown = bios_cmos_rd(b, CMOS_SHUTDOWN);
    cmos_wr(b, CMOS_SHUTDOWN, 0u);
    bios_out(b, MACHINE_PORT92, (uint8_t)(bios_in(b, MACHINE_PORT92) & 0xFEu)); /* fast reset bit to 0, A20 kept */
    b->wait_kind = WAIT_NONE; /* a resume keeps the BDA, but no wait survives a CPU reset */
    if (!resume(b, shutdown)) {
        post(b);
        bios_post_begin(b); /* the POST window (cold start only) */
    }
}

/* ---- INT 15h ---- */

typedef struct {
    uint32_t base;
    uint16_t limit;
    uint8_t rights;
} desc_t;

/* Descriptor at seg:off (real-mode address; the offset wraps at 64 KB like the 286's ES:SI). */
static desc_t read_desc(bios_t *b, uint16_t seg, uint16_t off)
{
    uint32_t base = (uint32_t)seg << 4;
    desc_t d;
    d.limit = (uint16_t)(machine_peek8(b->m, base + off) | machine_peek8(b->m, base + (uint16_t)(off + 1u)) << 8);
    d.base = 0u;
    for (unsigned i = 0; i < 3u; i++)
        d.base |= (uint32_t)machine_peek8(b->m, base + (uint16_t)(off + 2u + i)) << (8u * i);
    d.rights = machine_peek8(b->m, base + (uint16_t)(off + 5u));
    return d;
}

static bool desc_readable(const desc_t *d)
{
    if ((d->rights & 0x90u) != 0x90u) /* present, code/data */
        return false;
    if ((d->rights & 0x08u) != 0u)    /* code: readable */
        return (d->rights & 0x02u) != 0u;
    return (d->rights & 0x04u) == 0u; /* data: not expand-down */
}

static bool desc_writable(const desc_t *d)
{
    return (d->rights & 0x9Eu) == 0x92u; /* present, data, writable, not expand-down */
}

static void ret_status(bios_t *b, uint8_t ah)
{
    bios_set_ah(b, ah);
    bios_set_ret_flags(b, FLAG_CF, ah != 0u);
}

/* AH=87h: CX words from descriptor 2 to descriptor 3 of the GDT at ES:SI, in 24-bit physical addresses. */
static void block_move(bios_t *b)
{
    cpu_t *c = &b->m->cpu;
    uint16_t es = c->sreg[SEG_ES], si = c->r[REG_SI];
    uint16_t words = c->r[REG_CX];
    desc_t src = read_desc(b, es, (uint16_t)(si + 0x10u));
    desc_t dst = read_desc(b, es, (uint16_t)(si + 0x18u));
    uint32_t len = (uint32_t)words * 2u;
    bool ok = words <= 0x8000u && desc_readable(&src) && desc_writable(&dst) &&
              (len == 0u || (len - 1u <= src.limit && len - 1u <= dst.limit));
    if (!ok) {
        ret_status(b, 0x02u);
        bios_set_ret_flags(b, FLAG_ZF, false);
        return;
    }
    machine_t *m = b->m;
    uint32_t s = src.base, d = dst.base;
    if (d > s && d < s + len) {
        /* the target overlaps the rest of the source: word by word upwards, as REP MOVSW */
        for (uint32_t i = 0; i < len; i += 2u) {
            uint8_t lo = machine_peek8(m, (s + i) & MACHINE_AT_ADDR_MASK);
            uint8_t hi = machine_peek8(m, (s + i + 1u) & MACHINE_AT_ADDR_MASK);
            machine_poke8(m, (d + i) & MACHINE_AT_ADDR_MASK, lo);
            machine_poke8(m, (d + i + 1u) & MACHINE_AT_ADDR_MASK, hi);
        }
    } else {
        for (uint32_t i = 0; i < len; i += BLOCKDEV_SECTOR_SIZE) {
            uint32_t n = len - i < BLOCKDEV_SECTOR_SIZE ? len - i : BLOCKDEV_SECTOR_SIZE;
            machine_copy_out(m, (s + i) & MACHINE_AT_ADDR_MASK, b->sector_buf, n);
            machine_copy_in(m, (d + i) & MACHINE_AT_ADDR_MASK, b->sector_buf, n);
        }
    }
    ret_status(b, 0x00u);
    bios_set_ret_flags(b, FLAG_ZF, true);
}

/* AH=89h: protected mode with the caller's GDT at ES:SI (IBM AT ABI). */
static void to_protected_mode(bios_t *b)
{
    cpu_t *c = &b->m->cpu;
    uint16_t es = c->sreg[SEG_ES], si = c->r[REG_SI];
    uint8_t master_base = (uint8_t)(c->r[REG_BX] >> 8), slave_base = (uint8_t)c->r[REG_BX];
    kbc_output_port(b, 0xDFu); /* A20 on */
    /* both 8259s re-based to BH/BL and masked off completely, as the IBM AT BIOS does (TechRef listing, SET_VMODE) -
     * the protected-mode program unmasks what it handles */
    pic_init_pair(b, master_base, slave_base, 0xFFu, 0xFFu);
    /* descriptor 7 (38h) = the BIOS code segment, as the IBM BIOS fills it in */
    static const uint8_t bios_cs[8] = {0xFF, 0xFF, 0x00, 0x00, 0x0F, 0x9B, 0x00, 0x00};
    for (unsigned i = 0; i < 8u; i++)
        machine_poke8(b->m, ((uint32_t)es << 4) + (uint16_t)(si + 0x38u + i), bios_cs[i]);
    desc_t gdt = read_desc(b, es, (uint16_t)(si + 0x08u));
    desc_t idt = read_desc(b, es, (uint16_t)(si + 0x10u));
    c->gdtr_base = gdt.base;
    c->gdtr_limit = gdt.limit;
    c->idtr_base = idt.base;
    c->idtr_limit = idt.limit;
    /* GDTR set directly - empty the descriptor cache before DS/ES/SS/CS are loaded through the core below */
    cpu_desc_cache_flush(c);
    /* the INT frame: the return offset; CS and FLAGS are dropped (the caller continues at CS = 30h, IF = 0) */
    uint16_t sp = c->r[REG_SP];
    uint16_t ret_ip = machine_peek16(b->m, cpu_seg_base(c, SEG_SS) + sp);
    c->r[REG_SP] = (uint16_t)(sp + 6u);
    bios_set_ah(b, 0x00u);
    c->flags &= (uint16_t)~FLAG_CF;
    c->msw |= CPU_MSW_PE;
    c->attn = true;
    /* Order of the IBM BIOS: DS, ES, SS first, then the far transfer to CS = 30h. Not validated beforehand: a bad
     * descriptor faults through the new IDT, as on the real machine - the exception then reports the BIOS stub
     * (CS:IP of its OUT EEh,AL; CS still the real-mode F000h if DS/ES/SS faulted, SP already past the INT frame). */
    cpu_286_load_sreg_pm(c, SEG_DS, 0x18u);
    cpu_286_load_sreg_pm(c, SEG_ES, 0x20u);
    cpu_286_load_sreg_pm(c, SEG_SS, 0x28u);
    cpu_286_far_jump_pm(c, 0x30u, ret_ip);
}

/* ---- RTC waits (INT 15h AH=83h/86h) ----
 * One wait at a time, as on the IBM AT: 40:A0h bit 0 = running. Its end is a device time (bios_t.wait_until, 105/22
 * cycles per us). 86h polls it in the ROM stub's loop; 83h returns at once and the RTC's periodic interrupt (PIE,
 * 1024 Hz, enabled for the wait) lets INT 70h post the end: bit 7 of the caller's flag byte set, 40:A0h cleared,
 * PIE off. A wait whose end has passed but was never finished (an 86h loop that was left, an INT 70h hooked without
 * chaining) is finished by the next call, so it never blocks the BIOS for good. */

static bool wait_running(bios_t *b) { return (bios_bda8(b, BDA_RTC_WAIT) & RTC_WAIT_ACTIVE) != 0u; }

static void set_pie(bios_t *b, bool on)
{
    uint8_t reg_b = (uint8_t)(bios_cmos_rd(b, CMOS_REG_B) & ~CMOS_B_SET);
    cmos_wr(b, CMOS_REG_B, on ? (uint8_t)(reg_b | CMOS_B_PIE) : (uint8_t)(reg_b & ~CMOS_B_PIE));
}

/* Ends the running wait: bit 7 of the user flag byte, 40:A0h = 0 (the 86h flag byte is 40:A0h itself), PIE off for
 * an 83h wait. */
static void wait_finish(bios_t *b)
{
    uint32_t flag = ((uint32_t)bios_bda16(b, BDA_USER_FLAG + 2u) << 4) + bios_bda16(b, BDA_USER_FLAG);
    machine_poke8(b->m, flag, (uint8_t)(machine_peek8(b->m, flag) | RTC_WAIT_POSTED));
    bios_set_bda8(b, BDA_RTC_WAIT, 0u);
    if (b->wait_kind == WAIT_EVENT)
        set_pie(b, false);
    b->wait_kind = WAIT_NONE;
}

/* A new 83h/86h call: false (busy, CF = 1) while another wait is still running; a running wait whose time is up is
 * finished first. */
static bool wait_start(bios_t *b, uint8_t kind, uint16_t flag_seg, uint16_t flag_off)
{
    cpu_t *c = &b->m->cpu;
    uint64_t now = machine_device_time(b->m);
    if (wait_running(b)) {
        if (b->wait_kind != WAIT_NONE && now < b->wait_until)
            return false;
        wait_finish(b);
    }
    uint32_t us = (uint32_t)c->r[REG_CX] << 16 | c->r[REG_DX];
    b->wait_until = now + ((uint64_t)us * 105u + 21u) / 22u;
    b->wait_kind = kind;
    bios_set_bda16(b, BDA_USER_FLAG, flag_off);
    bios_set_bda16(b, BDA_USER_FLAG + 2u, flag_seg);
    bios_set_bda16(b, BDA_RTC_COUNT, c->r[REG_DX]);
    bios_set_bda16(b, BDA_RTC_COUNT + 2u, c->r[REG_CX]);
    bios_set_bda8(b, BDA_RTC_WAIT, RTC_WAIT_ACTIVE);
    return true;
}

/* AH=86h, a new call: starts the wait (CF = 1 at once while another one runs). The ROM stub then loops through
 * BIOS_FN_INT15W (bios_at_int15_wait) while the live CF is set. */
static void wait_us(bios_t *b)
{
    if (!wait_start(b, WAIT_BUSY, 0x0040u, BDA_RTC_WAIT)) {
        bios_set_ret_flags(b, FLAG_CF, true); /* busy (AH stays 86h) */
        return;
    }
    bios_at_int15_wait(b);
}

void bios_at_int15_wait(bios_t *b)
{
    cpu_t *c = &b->m->cpu;
    c->flags &= (uint16_t)~FLAG_CF;
    if (b->wait_kind == WAIT_BUSY && wait_running(b) && machine_device_time(b->m) < b->wait_until) {
        c->flags |= FLAG_CF; /* not yet: round again (interrupts on) */
        return;
    }
    if (b->wait_kind == WAIT_BUSY && wait_running(b))
        wait_finish(b);
    bios_set_ret_flags(b, FLAG_CF, false);
}

/* AH=83h: AL = 00h start (CX:DX us, flag byte ES:BX), 01h cancel; CF = 1 if busy or AL is neither. */
static void event_wait(bios_t *b)
{
    cpu_t *c = &b->m->cpu;
    bool ok = true;
    if (bios_al(b) == 0x00u) {
        ok = wait_start(b, WAIT_EVENT, c->sreg[SEG_ES], c->r[REG_BX]);
        if (ok) {
            bios_out(b, 0xA1u, (uint8_t)(bios_in(b, 0xA1u) & ~0x01u)); /* IRQ 8 */
            bios_out(b, 0x21u, (uint8_t)(bios_in(b, 0x21u) & ~0x04u)); /* cascade */
            set_pie(b, true);
        }
    } else if (bios_al(b) == 0x01u) {
        if (b->wait_kind == WAIT_EVENT)
            set_pie(b, false);
        bios_set_bda8(b, BDA_RTC_WAIT, 0u);
        b->wait_kind = WAIT_NONE;
    } else {
        ok = false;
    }
    bios_set_ret_flags(b, FLAG_CF, !ok);
}

void bios_at_int15(bios_t *b)
{
    cpu_t *c = &b->m->cpu;
    c->flags &= (uint16_t)~FLAG_CF; /* live CF: 0 = done (see the ROM stub) */
    switch (bios_ah(b)) {
    case 0x4Fu: /* keyboard intercept: process the code in AL unchanged (CF = 1, AX kept) */
        bios_set_ret_flags(b, FLAG_CF, true);
        break;
    case 0x83u:
        event_wait(b);
        break;
    case 0x86u:
        wait_us(b);
        break;
    case 0x87u:
        block_move(b);
        break;
    case 0x88u: {
        unsigned kb = bios_cmos_rd(b, CMOS_EXT_KB_LO) | (unsigned)bios_cmos_rd(b, CMOS_EXT_KB_HI) << 8;
        c->r[REG_AX] = (uint16_t)(kb > EXT_KB_MAX ? EXT_KB_MAX : kb);
        bios_set_ret_flags(b, FLAG_CF, false);
        break;
    }
    case 0x89u:
        to_protected_mode(b);
        break;
    case 0xC0u:
        cpu_set_sreg(c, SEG_ES, BIOS_ROM_SEG);
        c->r[REG_BX] = BIOS_OFF_CONFIG_TABLE;
        ret_status(b, 0x00u);
        break;
    default:
        ret_status(b, 0x86u); /* not supported */
        break;
    }
}

/* ---- INT 1Ah, INT 70h ---- */

/* Register writes with SET held, so no update runs in between. */
static void clock_set_begin(bios_t *b) { cmos_wr(b, CMOS_REG_B, (uint8_t)(bios_cmos_rd(b, CMOS_REG_B) | CMOS_B_SET)); }
static void clock_set_end(bios_t *b) { cmos_wr(b, CMOS_REG_B, (uint8_t)(bios_cmos_rd(b, CMOS_REG_B) & ~CMOS_B_SET)); }

bool bios_at_int1a(bios_t *b)
{
    cpu_t *c = &b->m->cpu;
    uint16_t cx = c->r[REG_CX], dx = c->r[REG_DX];
    bool cf = false;
    switch (bios_ah(b)) {
    case 0x02u: /* read time: CH hours, CL minutes, DH seconds, DL = DST flag */
        c->r[REG_CX] = (uint16_t)(bios_cmos_rd(b, 0x04u) << 8 | bios_cmos_rd(b, 0x02u));
        c->r[REG_DX] = (uint16_t)(bios_cmos_rd(b, 0x00u) << 8 | (bios_cmos_rd(b, CMOS_REG_B) & CMOS_B_DSE));
        break;
    case 0x03u: /* set time */
        clock_set_begin(b);
        cmos_wr(b, 0x04u, (uint8_t)(cx >> 8));
        cmos_wr(b, 0x02u, (uint8_t)cx);
        cmos_wr(b, 0x00u, (uint8_t)(dx >> 8));
        cmos_wr(b, CMOS_REG_B, (uint8_t)((bios_cmos_rd(b, CMOS_REG_B) & ~CMOS_B_DSE) | (dx & CMOS_B_DSE)));
        clock_set_end(b);
        break;
    case 0x04u: /* read date: CH century, CL year, DH month, DL day */
        c->r[REG_CX] = (uint16_t)(bios_cmos_rd(b, CMOS_CENTURY) << 8 | bios_cmos_rd(b, 0x09u));
        c->r[REG_DX] = (uint16_t)(bios_cmos_rd(b, 0x08u) << 8 | bios_cmos_rd(b, 0x07u));
        break;
    case 0x05u: /* set date */
        clock_set_begin(b);
        cmos_wr(b, CMOS_CENTURY, (uint8_t)(cx >> 8));
        cmos_wr(b, 0x09u, (uint8_t)cx);
        cmos_wr(b, 0x08u, (uint8_t)(dx >> 8));
        cmos_wr(b, 0x07u, (uint8_t)dx);
        clock_set_end(b);
        break;
    case 0x06u: /* set alarm: CH hours, CL minutes, DH seconds; CF = 1 if one is set already */
        if ((bios_cmos_rd(b, CMOS_REG_B) & CMOS_B_AIE) != 0u) {
            cf = true;
            break;
        }
        cmos_wr(b, CMOS_ALARM_HOUR, (uint8_t)(cx >> 8));
        cmos_wr(b, CMOS_ALARM_MIN, (uint8_t)cx);
        cmos_wr(b, CMOS_ALARM_SEC, (uint8_t)(dx >> 8));
        cmos_wr(b, CMOS_REG_B, (uint8_t)(bios_cmos_rd(b, CMOS_REG_B) | CMOS_B_AIE));
        bios_out(b, 0xA1u, (uint8_t)(bios_in(b, 0xA1u) & ~0x01u)); /* IRQ 8 */
        bios_out(b, 0x21u, (uint8_t)(bios_in(b, 0x21u) & ~0x04u)); /* cascade */
        break;
    case 0x07u: /* cancel alarm */
        cmos_wr(b, CMOS_REG_B, (uint8_t)(bios_cmos_rd(b, CMOS_REG_B) & ~CMOS_B_AIE));
        break;
    default:
        return false;
    }
    bios_set_ret_flags(b, FLAG_CF, cf);
    return true;
}

void bios_at_int70(bios_t *b)
{
    uint8_t flags = bios_cmos_rd(b, CMOS_REG_C); /* reading C drops IRQ 8 */
    uint8_t enables = bios_cmos_rd(b, CMOS_REG_B);
    if ((flags & CMOS_C_PF) != 0u && b->wait_kind == WAIT_EVENT && wait_running(b) &&
        machine_device_time(b->m) >= b->wait_until)
        wait_finish(b); /* INT 15h AH=83h: interval over */
    eoi_both(b);
    bios_set_ah(b, (flags & CMOS_C_AF) != 0u && (enables & CMOS_B_AIE) != 0u ? 1u : 0u);
}

/* ---- keyboard ---- */

bool bios_at_kbd_reply(bios_t *b, uint8_t code)
{
    switch (code) {
    case 0xFAu: /* acknowledge */
        bios_set_bda8(b, BDA_KB_LEDS, (uint8_t)(bios_bda8(b, BDA_KB_LEDS) | 0x10u));
        return true;
    case 0xFEu: /* resend */
        bios_set_bda8(b, BDA_KB_LEDS, (uint8_t)(bios_bda8(b, BDA_KB_LEDS) | 0x20u));
        return true;
    case 0x00u: /* overrun */
    case 0xFFu:
        return true;
    default:
        return false;
    }
}
