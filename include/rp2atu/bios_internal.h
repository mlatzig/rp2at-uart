/* bios_internal.h (H1 task 3) - shared helpers of the BIOS C side (the bios*.c files in src/core/). Not part of the
 * public interface (see bios.h). All functions run inside the port-EEh hook (machine.h: memory, ports, devices and
 * CPU registers may be used, but no machine_run/cpu_run/cpu_step). */
#ifndef RP2ATU_BIOS_INTERNAL_H
#define RP2ATU_BIOS_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/bios.h"

/* BIOS data area (always inside RAM), through the machine's memory bus (the cache on the Pico). */
static inline uint8_t bios_bda8(const bios_t *b, uint32_t off) { return machine_peek8(b->m, BIOS_BDA + off); }
static inline uint16_t bios_bda16(const bios_t *b, uint32_t off) { return machine_peek16(b->m, BIOS_BDA + off); }
static inline void bios_set_bda8(bios_t *b, uint32_t off, uint8_t v) { machine_poke8(b->m, BIOS_BDA + off, v); }
static inline void bios_set_bda16(bios_t *b, uint32_t off, uint16_t v)
{
    machine_poke16(b->m, BIOS_BDA + off, v);
}

/* CPU registers of the caller. */
static inline uint8_t bios_ah(const bios_t *b) { return (uint8_t)(b->m->cpu.r[REG_AX] >> 8); }
static inline uint8_t bios_al(const bios_t *b) { return (uint8_t)b->m->cpu.r[REG_AX]; }
static inline void bios_set_ah(bios_t *b, uint8_t v)
{
    b->m->cpu.r[REG_AX] = (uint16_t)((b->m->cpu.r[REG_AX] & 0x00FFu) | (uint16_t)(v << 8));
}
static inline void bios_set_al(bios_t *b, uint8_t v)
{
    b->m->cpu.r[REG_AX] = (uint16_t)((b->m->cpu.r[REG_AX] & 0xFF00u) | v);
}

/* Ports through the machine's own dispatch (so device wiring - IRQ forwarding, PIT gate 2 - stays exact). Never
 * port EEh. */
void bios_out(bios_t *b, uint16_t port, uint8_t v);
uint8_t bios_in(bios_t *b, uint16_t port);
/* Any guest memory (full memory map, e.g. ES:BP strings). */
uint8_t bios_rd8(bios_t *b, uint16_t seg, uint16_t off);
/* Sets or clears flag bits in the FLAGS word pushed by the INT (SS:SP+4), returned by the stub's IRET. */
void bios_set_ret_flags(bios_t *b, uint16_t mask, bool on);
/* Teletype of an unsigned decimal number. */
void bios_put_uint(bios_t *b, unsigned v);
/* Cold-start BDA and IVT: 40:00-FFh and 50:00h cleared (40:72h kept), the IVT from the ROM's template
 * (rp2at_bios_ivt), keyboard buffer pointers, 101/102-key flag 40:96h, 40:97h = 0. */
void bios_setup_bda(bios_t *b);

/* Text video RAM of the CGA modes (the card's B8000h window; mode 7: B0000h, bios_video.c). */
#define BIOS_TEXT_VRAM 0xB8000u

/* bios_video.c */
void bios_video_set_mode(bios_t *b, uint8_t mode); /* AH=00h (AL); the POST's mode 3 */
void bios_video_puts(bios_t *b, const char *s); /* teletype on the active page */
void bios_video_set_cursor(bios_t *b, unsigned row, unsigned col); /* page 0, BDA + CRTC */
void bios_int10(bios_t *b);

/* bios_disk.c */
void bios_int13(bios_t *b);
void bios_int19(bios_t *b); /* BIOS_FN_INT19: the boot order from its start (CS:IP = 0000:7C00h) or the retry message */
void bios_int18(bios_t *b); /* BIOS_FN_INT18: the next device of the boot order (a boot sector gave up), or the message */

/* bios_hdd.c (U3 task 4: the hard disk C: = drive 80h) */
void bios_hdd_int13(bios_t *b);       /* INT 13h with DL >= 80h */
uint8_t bios_hdd_count(const bios_t *b); /* 1 with an attached C: that reports a geometry, else 0 */
void bios_hdd_post(bios_t *b);        /* POST: 40:75h, 40:74h, CMOS 12h/19h/1Bh-23h; the platform's sync request */
void bios_hdd_reset(bios_t *b);       /* 40:74h = 0 */
uint8_t bios_hdd_read_mbr(bios_t *b); /* MBR of C: to 0000:7C00h, the status (also in 40:74h) */
/* BIOS_HDD_* of C: - the platform's hdd_state, else from the setting and the machine's C: slot (READY / NONE) */
uint8_t bios_hdd_state(bios_t *b);

/* bios_at.c (POST, INT 15h, the CMOS clock, INT 70h; see bios.h) */
void bios_at_init(bios_t *b);       /* BIOS_FN_INIT: resume through CMOS 0Fh or the cold POST */
void bios_at_int15(bios_t *b);
void bios_at_int15_wait(bios_t *b); /* BIOS_FN_INT15W: one round of the AH=86h wait loop */
bool bios_at_int1a(bios_t *b);      /* AH=02h-07h; false: not an RTC function (bios.c handles it) */
void bios_at_int70(bios_t *b);      /* BIOS_FN_INT70 */
bool bios_at_kbd_reply(bios_t *b, uint8_t code); /* true: a keyboard reply (FAh/FEh/00h/FFh), consumed */
uint8_t bios_cmos_rd(bios_t *b, uint8_t reg);    /* CMOS register reg through ports 70h/71h (NMI mask bit kept) */

/* bios_post.c (the POST window, see bios.h "POST window") */
void bios_post_begin(bios_t *b); /* end of the cold POST: the window (CS:IP -> the POST wait loop if it waits) */
void bios_post_wait(bios_t *b);  /* BIOS_FN_POSTW: one round of the POST wait loop (live CF = 1: wait on) */
/* screen row in text mode 3 (page 0 at B800:0000): text padded with blanks to 80 columns, attribute attr */
void bios_post_put_text(bios_t *b, unsigned row, const char *text, uint8_t attr);
/* pops one key word from the BIOS keyboard buffer (0 = empty) */
uint16_t bios_post_pop_key(bios_t *b);
/* text mode 3, page 0: only the text's cells (no padding), clipped at column 80 */
void bios_text_put(bios_t *b, unsigned row, unsigned col, const char *text, uint8_t attr);
/* "[<tag>] <text>\r\n" to port E9h (the test channel's output in test mode) */
void bios_e9_line(bios_t *b, const char *tag, const char *text);

/* bios_post.c: the beep (bios.h "POST beep") */
void bios_beep(bios_t *b);          /* start one (or extend the running one) */
void bios_beep_check(bios_t *b);    /* end it when its time is up */
void bios_beep_end(bios_t *b);      /* end it now (if one runs) */

/* bios_setup.c (bios.h "Setup page"; runs in the POST wait loop, post_phase BIOS_POST_SETUP) */
void bios_setup_open(bios_t *b);
void bios_setup_round(bios_t *b);   /* one round of the POST wait loop: the keys typed since */

/* bios_disk.c, U5 task 3: POST part of the floppies - forgets a refused write, asks the platform to sync B: soon */
void bios_disk_post(bios_t *b);
/* BIOS_FDB_* of B: - the platform's bdrive_state, else READY if drive 1 has a medium, else NONE */
uint8_t bios_fdb_state(bios_t *b);

/* bios_sysconf.c (bios.h "System Configuration") */
void bios_sysconf_show(bios_t *b);

/* bios_kbd.c */
void bios_kbd_irq(bios_t *b); /* BIOS_FN_KBD: scancode in AL, action in AH */
void bios_int16(bios_t *b);

#endif
