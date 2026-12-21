/* cga_card.h - the CGA text card as the machine's video card (H1 task 2). Host-testable C11, no globals: the card
 * lives in the caller's ru_cga_card_t.
 *
 * Use: ru_cga_card_init(&card); machine_config_t.video = ru_cga_card_video(&card) (required); the card must outlive the
 * machine and belongs to one machine at a time (it keeps that machine's own bus callbacks).
 *
 * Memory: 16 KB of VRAM, mirrored through the whole B8000h-BFFFFh window (offset & 3FFFh). The MDA window B0000h-B7FFFh
 * shows vram[0..4095] mirrored (offset & 0FFFh) - one shared array, so the first 4 KB are the MDA page and the start of
 * the CGA page 0. A0000h-AFFFFh is not the card's (open bus).
 *
 * Registers: ONE 6845 (cga_t) answers both port ranges: 3B4h/3B5h (and the even/odd mirrors 3B0h-3B7h) and
 * 3D4h/3D5h (3D0h-3D7h) reach the same index and data registers. 3D8h/3D9h/3DAh are the CGA mode, colour and status
 * (cga.h); 3B8h is the MDA mode register (stored in mda_mode, write-only, reads FFh) and 3BAh the MDA status (bit 0 =
 * display inactive, bits 7-4 read 1, others 0; the dot-video bit 3 is not modelled). `mono` = 1 selects the MDA view of
 * the memory for the text snapshot (4 KB at B0000h, start address wraps at 4 KB, blink bit from 3B8h); it is set by a
 * write to 3B8h with bit 0 set (the 80x25 text mode 7 sets 29h) or by the BIOS directly, and cleared by a write to 3D8h
 * (a CGA mode set) and by reset. Colour and MDA never coexist: this is a single card that has the faces of both.
 *
 * Time: the 3DAh/3BAh status follows the machine device time; the card advances the model to it before every port
 * access (machine_io_sync), as the EGA glue does. */
#ifndef RP2ATU_CGA_CARD_H
#define RP2ATU_CGA_CARD_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/cga.h"
#include "rp2atu/cpu.h"
#include "rp2atu/machine.h"

#define RU_CGA_VRAM_SIZE 16384u
#define RU_CGA_MDA_BASE 0xB0000u /* MDA window B0000h-B7FFFh */
#define RU_CGA_COL_BASE 0xB8000u /* CGA window B8000h-BFFFFh (mirrored) */
#define RU_CGA_END 0xC0000u      /* first address above the card */
#define RU_CGA_COLS 80u
#define RU_CGA_ROWS 25u

typedef struct ru_cga_card {
    machine_video_t video;  /* MUST be first: the hooks find the card from the machine's video pointer */
    cga_t crtc;             /* 6845 + 3D8h/3D9h/3DAh model (cga.c) */
    uint8_t vram[RU_CGA_VRAM_SIZE]; /* B8000h-BBFFFh, mirrored at BC000h-BFFFFh; MDA window shows vram[0..4095] mirrored */
    uint8_t mda_mode;       /* 3B8h */
    uint8_t mono;           /* 1 = mode 7 view (see above) */
    /* change_seq: incremented on every VRAM write and every CRTC/3D8h/3D9h/3B8h write; "changes since start", core 1
     * may skip a snapshot if it is unchanged. (Kept under the old name `writes`.) */
    uint32_t writes;
    /* Mode-set events for the terminal (the card only records, vt_out on the other core reads them via the snapshot):
     * the BIOS sets hint_mode = 0xFF after every supported mode set (2/3/7) and the refused mode number otherwise,
     * then bumps hint_seq. */
    volatile uint8_t hint_seq;
    volatile uint8_t hint_mode;
    void *ctx;
    /* glue state */
    cpu_bus_t inner;        /* the machine's own callbacks everything outside the card goes to */
    uint64_t synced;        /* device time the model was advanced to */
} ru_cga_card_t;

void ru_cga_card_init(ru_cga_card_t *c);
/* The hooks for machine_config_t.video: attach wraps the CPU bus for B0000h-BFFFFh and the ports 3B0h-3BFh and
 * 3D0h-3DFh. */
const machine_video_t *ru_cga_card_video(ru_cga_card_t *c);

/* Text snapshot for vt_out: 80x25 cells (char, attr) from the CRTC start address (R12/R13; wraps at 16 KB, mono: 4 KB),
 * cursor row/col from R14/R15 relative to the start (visible only inside the 80x25 window and not hidden: hidden if R10
 * bits 5-6 = 01 or R10 bits 0-4 > R11 bits 0-4; a start line below the end line is shown as hidden on purpose - a real
 * CGA would draw a split cursor), blink = bit 5 of 3D8h (mono: 3B8h). cols is always 80 (the BIOS sets no 40-column
 * modes). hint_seq/hint_mode are copied from the card (see there). */
typedef struct {
    uint8_t ch[25][80], at[25][80];
    uint8_t cur_row, cur_col, cur_visible, blink, mono, cols;
    uint8_t hint_seq, hint_mode;
} ru_text_snap_t;
void ru_cga_card_snapshot(const ru_cga_card_t *c, ru_text_snap_t *s);

#endif
