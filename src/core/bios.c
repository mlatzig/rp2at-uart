/* Without INT 14h serial ports and disk tools (H1 task 3); settings since U2 task 3.
 * bios.c - BIOS callback dispatch, the cold-start BDA/IVT and the small services (INT 11h/12h/14h (none)/17h/1Ah 00h/01h).
 * See bios.h for the callback protocol; video in bios_video.c, keyboard in bios_kbd.c, INT 13h/19h in bios_disk.c,
 * POST, INT 15h and the CMOS clock in bios_at.c. */
#include "rp2atu/bios.h"

#include <stddef.h>
#include <string.h>

#include "rp2atu/bios_internal.h"
#include "rp2atu/bios_rom.h"
#include "rp2atu/cga_card.h"

/* ---- helpers ---- */

void bios_out(bios_t *b, uint16_t port, uint8_t v)
{
    b->m->cpu.bus.out8(b->m->cpu.bus.ctx, port, v);
}

uint8_t bios_in(bios_t *b, uint16_t port)
{
    return b->m->cpu.bus.in8(b->m->cpu.bus.ctx, port);
}

uint8_t bios_rd8(bios_t *b, uint16_t seg, uint16_t off)
{
    return machine_peek8(b->m, ((uint32_t)seg << 4) + off);
}

void bios_set_ret_flags(bios_t *b, uint16_t mask, bool on)
{
    cpu_t *c = &b->m->cpu;
    uint32_t lin = cpu_seg_base(c, SEG_SS) + (uint16_t)(c->r[REG_SP] + 4u);
    uint16_t f = machine_peek16(b->m, lin); /* wraps at FFFFFh like the byte pair it replaces */
    f = on ? (uint16_t)(f | mask) : (uint16_t)(f & (uint16_t)~mask);
    machine_poke16(b->m, lin, f);
}

void bios_put_uint(bios_t *b, unsigned v)
{
    char buf[12];
    size_t n = sizeof buf - 1u;
    buf[n] = '\0';
    do {
        buf[--n] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v != 0u && n > 0u);
    bios_video_puts(b, &buf[n]);
}

/* ---- reset ---- */

void bios_setup_bda(bios_t *b)
{
    machine_t *m = b->m;
    uint16_t reset_flag = bios_bda16(b, BDA_RESET_FLAG); /* 1234h = warm boot (Ctrl+Alt+Del), kept */
    for (uint32_t i = 0; i < 0x101u; i++)                  /* BDA 40:00-FF and the print screen byte 50:00 */
        machine_poke8(m, BIOS_BDA + i, 0u);
    bios_set_bda16(b, BDA_RESET_FLAG, reset_flag);
    for (unsigned v = 0; v < 256u; v++) {
        uint32_t vec = rp2at_bios_ivt[v];
        machine_poke16(m, v * 4u, (uint16_t)vec);
        machine_poke16(m, v * 4u + 2u, (uint16_t)(vec >> 16));
    }
    bios_set_bda16(b, BDA_KB_HEAD, BDA_KB_BUFFER);
    bios_set_bda16(b, BDA_KB_TAIL, BDA_KB_BUFFER);
    bios_set_bda16(b, BDA_KB_BUF_START, BDA_KB_BUFFER);
    bios_set_bda16(b, BDA_KB_BUF_END, BDA_KB_BUFFER_END);
    /* A 101/102-key keyboard. 40:97h (LED and command flags) starts at 00h. */
    bios_set_bda8(b, BDA_KB_FLAGS3, KB3_ENHANCED);
    bios_set_bda8(b, BDA_KB_LEDS, 0u);
}

/* ---- small services ---- */

/* ---- INT 14h: no serial ports in rp2at-uart ---- */

static void int14_serial(bios_t *b)
{
    bios_set_ah(b, 0x80u); /* timeout (AL is not defined by the IBM BIOS for a missing port, left as it is) */
}

static void int17_printer(bios_t *b)
{
    bios_set_ah(b, 0x01u); /* no printer: timeout */
}

static void int1a_time(bios_t *b)
{
    cpu_t *c = &b->m->cpu;
    switch (bios_ah(b)) {
    case 0x00u:
        c->r[REG_CX] = bios_bda16(b, BDA_TICKS + 2u);
        c->r[REG_DX] = bios_bda16(b, BDA_TICKS);
        bios_set_al(b, bios_bda8(b, BDA_MIDNIGHT));
        bios_set_bda8(b, BDA_MIDNIGHT, 0u);
        break;
    case 0x01u:
        bios_set_bda16(b, BDA_TICKS + 2u, c->r[REG_CX]);
        bios_set_bda16(b, BDA_TICKS, c->r[REG_DX]);
        bios_set_bda8(b, BDA_MIDNIGHT, 0u);
        break;
    default: /* not a clock function (02h-07h are the CMOS clock's, bios_at.c) */
        bios_set_ret_flags(b, FLAG_CF, true);
        break;
    }
}

/* ---- dispatch ---- */

static const bios_rom_entry_t *find_entry(uint16_t off)
{
    for (unsigned i = 0; i < BIOS_ROM_ENTRY_COUNT; i++)
        if (rp2at_bios_entries[i].off == off)
            return &rp2at_bios_entries[i];
    return NULL;
}

static void bios_callback(void *ctx, machine_t *m)
{
    bios_t *b = ctx;
    cpu_t *c = &m->cpu;
    uint16_t off = (uint16_t)(c->ip - 2u); /* IP points behind OUT EEh,AL */
    const bios_rom_entry_t *e = NULL;
    if (c->sreg[SEG_CS] == BIOS_ROM_SEG)
        e = find_entry(off);
    if (e == NULL || m->mem.rom[off] != 0xE6u || m->mem.rom[off + 1u] != 0xEEu) {
        b->ignored++;
        return;
    }
    b->calls++;
    if (b->beep_on)
        bios_beep_check(b); /* a beep's end, also without a polling platform */
    switch (e->fn) {
    case BIOS_FN_INIT:
        b->post_phase = BIOS_POST_NONE; /* a reboot during the hint wait starts over */
        bios_at_init(b);
        break;
    case BIOS_FN_INT10: bios_int10(b); break;
    case BIOS_FN_INT11: c->r[REG_AX] = bios_bda16(b, BDA_EQUIPMENT); break;
    case BIOS_FN_INT12: c->r[REG_AX] = bios_bda16(b, BDA_MEMORY_KB); break;
    case BIOS_FN_INT13: bios_int13(b); break;
    case BIOS_FN_INT14: int14_serial(b); break;
    case BIOS_FN_INT15: bios_at_int15(b); break;
    case BIOS_FN_INT16: bios_int16(b); break;
    case BIOS_FN_INT17: int17_printer(b); break;
    case BIOS_FN_INT19: bios_int19(b); break;
    case BIOS_FN_INT18: bios_int18(b); break;      /* U3 task 4: the next boot device */
    case BIOS_FN_INT1A:
        if (!bios_at_int1a(b))
            int1a_time(b);
        break;
    case BIOS_FN_KBD: bios_kbd_irq(b); break;
    case BIOS_FN_INT70: bios_at_int70(b); break;
    case BIOS_FN_INT15W: bios_at_int15_wait(b); break;
    case BIOS_FN_POSTW: bios_post_wait(b); break;      /* POST wait loop */
    default: break;
    }
}

void bios_init(bios_t *b, machine_t *m)
{
    memset(b, 0, sizeof *b);
    b->m = m;
    b->card = (ru_cga_card_t *)m->video; /* the card's video member is its first one (cga_card.h) */
    settings_defaults(&b->settings);
    machine_set_bios(m, bios_callback, b);
}

void bios_set_video_card(bios_t *b, ru_cga_card_t *card)
{
    b->card = card;
}

void bios_set_platform(bios_t *b, const bios_platform_t *plat)
{
    if (plat != NULL)
        b->plat = *plat;
    else
        memset(&b->plat, 0, sizeof b->plat);
}

void bios_set_settings(bios_t *b, const settings_t *s)
{
    if (s != NULL)
        b->settings = *s;
    else
        settings_defaults(&b->settings);
}

void bios_poll(bios_t *b)
{
    if (b->beep_on)
        bios_beep_check(b);
}
