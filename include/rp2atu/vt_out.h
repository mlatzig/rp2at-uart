/* vt_out.h - CGA text snapshot diff -> VT/ANSI byte stream (rp2at-uart H1 task 4). Pure core C: no SDK, no malloc.
 *
 * The caller takes a snapshot (ru_cga_card_snapshot) and calls ru_vt_out_step() with it; the module compares the snapshot
 * with its shadow of what the terminal shows and writes the difference. Output is bounded by a byte budget per call;
 * every piece (cursor position, SGR, one character, a clear-sequence part, cursor visibility) is written whole or not at
 * all. The longest piece is a 12-byte SGR (ESC[0;97;47;5m), so RU_VT_OUT_MIN_BUDGET bytes always make progress; with a
 * smaller budget step() may return 0, which is then indistinguishable from "settled".
 * A pass scans the 25 x 80 cells from (row, col); when the budget runs out the position is kept and the next call
 * continues there with its (new) snapshot. Cells are only recorded in the shadow once written. */
#ifndef RP2ATU_VT_OUT_H
#define RP2ATU_VT_OUT_H

#include <stddef.h>
#include <stdint.h>

#include "rp2atu/cga_card.h"

#define RU_VT_OUT_MIN_BUDGET 12

typedef struct {
    ru_text_snap_t shadow;      /* what the terminal shows */
    uint16_t cur_attr;          /* SGR state on the terminal (0xFFFF = unknown, 0x100 = hint video) */
    uint8_t valid;              /* 0 = full redraw due (clear sequence pending), 1 = diff, 2 = full pass in progress, 3 = blink-only pass */
    uint8_t init_stage;         /* progress of the clear sequence (0..5: SGR 0, ED 2, home, DECCKM off, DECKPNM) */
    uint8_t term_row, term_col; /* terminal cursor (255 = unknown) */
    uint8_t row, col;           /* resume position of an interrupted pass (row 25 = pass end stage) */
    uint8_t cur_vis;            /* cursor visibility on the terminal: 0 hidden, 1 shown, 2 unknown */
    uint8_t force24;            /* 1 = redraw all of row 25 (hint changed), 2 = armed (row 25 scan started at col 0) */
    uint8_t hint_pending;       /* 0 none, 1 hint active (drawn over row 25) */
    uint8_t hint_seen;          /* last snapshot hint_seq handled */
    char hint[48];
} ru_vt_out_t;

void ru_vt_out_init(ru_vt_out_t *v);
/* full redraw on the next call; its clear sequence ESC[0m ESC[2J ESC[H ESC[?1l ESC> also resets the terminal's cursor
 * key mode (DECCKM off) and keypad mode (DECKPNM), so arrows arrive as ESC [ A..D (rp2at-uart T, term_in.h) */
void ru_vt_out_invalidate(ru_vt_out_t *v);
/* One-line notice (<= 47 chars, truncated), shown in reverse video over row 25 until it is cleared with NULL (the real
 * row 25 is redrawn then). ru_vt_out_step calls it itself from the snapshot's hint_seq/hint_mode (the card records the
 * BIOS mode sets: refused mode N -> "graphics mode N not supported", a supported mode set clears it). */
void ru_vt_out_hint(ru_vt_out_t *v, const char *text);
/* Writes at most `budget` bytes into out; returns the number written. Resumes where the previous call stopped; never
 * emits a partial escape sequence or partial UTF-8 character. A complete pass ends with the cursor position and
 * visibility (only what changed). */
size_t ru_vt_out_step(ru_vt_out_t *v, const ru_text_snap_t *s, uint8_t *out, size_t budget);

#endif
