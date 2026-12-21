/* vt_out.c - text snapshot diff -> VT/ANSI (see vt_out.h). New module of rp2at-uart. */
#include "rp2atu/vt_out.h"

#include <string.h>

#include "rp2atu/cp437.h"
#include "rp2atu/hot.h"

#define ATTR_UNKNOWN 0xFFFFu
#define ATTR_HINT 0x100u /* pseudo attribute of the hint line: SGR 0;7 */
#define POS_UNKNOWN 255u

typedef struct {
    uint8_t *out;
    size_t budget, n;
} sink_t;

static int put(sink_t *k, const void *p, size_t len)
{
    if (k->n + len > k->budget) return 0;
    memcpy(k->out + k->n, p, len);
    k->n += len;
    return 1;
}

static size_t put_num(char *d, unsigned v)
{
    char t[3];
    size_t n = 0, i = 0;
    do {
        t[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v);
    while (n) d[i++] = t[--n];
    return i;
}

/* ESC [ row ; col H (1-based arguments from 0-based cell coordinates) */
static size_t fmt_cup(char *b, unsigned r, unsigned c)
{
    size_t n = 0;
    b[n++] = 27;
    b[n++] = '[';
    n += put_num(b + n, r + 1u);
    b[n++] = ';';
    n += put_num(b + n, c + 1u);
    b[n++] = 'H';
    return n;
}

/* CGA colour bits (B G R) -> ANSI colour number (R G B) */
static unsigned ansi_colour(unsigned x) { return ((x & 1u) << 2) | (x & 2u) | ((x >> 2) & 1u); }

static size_t fmt_sgr(char *b, unsigned eat, int mono, int blink)
{
    size_t n = 0;
    b[n++] = 27;
    b[n++] = '[';
    b[n++] = '0';
    if (eat == ATTR_HINT) {
        b[n++] = ';';
        b[n++] = '7';
    } else if (mono) {
        unsigned a = eat & 0xFFu;
        if ((a & 0x08u) && (a & 0x77u) != 0u) { b[n++] = ';'; b[n++] = '1'; }
        if ((a & 0x07u) == 0x01u) { b[n++] = ';'; b[n++] = '4'; }
        if ((a & 0x80u) && blink) { b[n++] = ';'; b[n++] = '5'; }
        if ((a & 0x77u) == 0x70u) { b[n++] = ';'; b[n++] = '7'; }
        if ((a & 0x77u) == 0x00u) { b[n++] = ';'; b[n++] = '8'; }
    } else {
        unsigned a = eat & 0xFFu, f = a & 15u, g = ansi_colour((a >> 4) & 7u);
        unsigned fg = (f < 8u ? 30u : 90u) + ansi_colour(f & 7u);
        unsigned bg = ((a & 0x80u) && !blink) ? 100u + g : 40u + g;
        b[n++] = ';';
        n += put_num(b + n, fg);
        b[n++] = ';';
        n += put_num(b + n, bg);
        if ((a & 0x80u) && blink) { b[n++] = ';'; b[n++] = '5'; }
    }
    b[n++] = 'm';
    return n;
}

void ru_vt_out_invalidate(ru_vt_out_t *v)
{
    v->valid = 0;
    v->init_stage = 0;
    v->row = v->col = 0;
    v->cur_attr = ATTR_UNKNOWN;
    v->term_row = v->term_col = POS_UNKNOWN;
    v->cur_vis = 2;
}

void ru_vt_out_init(ru_vt_out_t *v)
{
    memset(v, 0, sizeof *v);
    ru_vt_out_invalidate(v);
}

void ru_vt_out_hint(ru_vt_out_t *v, const char *text)
{
    v->force24 = 1;
    if (!text) {
        v->hint_pending = 0;
        return;
    }
    size_t n = 0;
    while (text[n] && n < sizeof v->hint - 1) {
        v->hint[n] = text[n];
        n++;
    }
    v->hint[n] = 0;
    v->hint_pending = 1;
}

/* effective cell: the snapshot, with the hint line over row 25 */
static void eff_cell(const ru_vt_out_t *v, const ru_text_snap_t *s, unsigned r, unsigned c, uint8_t *ch, uint8_t *at,
                     unsigned *eat)
{
    if (r == 24 && v->hint_pending) {
        size_t len = strlen(v->hint);
        *ch = (c >= 1 && c - 1 < len) ? (uint8_t)v->hint[c - 1] : (uint8_t)' ';
        *at = 0x70;
        *eat = ATTR_HINT;
    } else {
        *ch = s->ch[r][c];
        *at = s->at[r][c];
        *eat = *at;
    }
}

/* writes one character cell at the terminal cursor and commits the shadow/cursor state */
TERM_HOT static int put_char(ru_vt_out_t *v, sink_t *k, unsigned r, unsigned c, uint8_t ch, uint8_t at)
{
    char u[3];
    unsigned n = ru_cp437_utf8(ch, u);
    if (!put(k, u, n)) return 0;
    v->shadow.ch[r][c] = ch;
    v->shadow.at[r][c] = at;
    if (c >= 79 || (r == 24 && c == 78)) { /* (25,80) is always entered by an explicit cursor move */
        v->term_row = v->term_col = POS_UNKNOWN; /* deferred wrap: always re-position afterwards */
    } else {
        v->term_col = (uint8_t)(c + 1);
    }
    return 1;
}

TERM_HOT size_t ru_vt_out_step(ru_vt_out_t *v, const ru_text_snap_t *s, uint8_t *out, size_t budget)
{
    sink_t k = {out, budget, 0};
    char b[24];
    size_t len;

    /* attribute decoding changed -> everything on the terminal is stale */
    if (v->valid != 0 && s->mono != v->shadow.mono) {
        ru_vt_out_invalidate(v);
    } else if (v->valid != 0 && s->blink != v->shadow.blink) {
        if (v->valid == 2) {
            ru_vt_out_invalidate(v); /* cells written earlier in this full pass used the old blink */
        } else {
            /* blink only: just the cells with attribute bit 7 look different; no clear */
            v->shadow.blink = s->blink;
            v->valid = 3;
            v->cur_attr = ATTR_UNKNOWN;
            v->row = v->col = 0;
        }
    }

    /* mode-set events recorded by the card (hint_mode 0xFF = supported mode set: clear the hint) */
    if (s->hint_seq != v->hint_seen) {
        v->hint_seen = s->hint_seq;
        if (s->hint_mode == 0xFFu) {
            ru_vt_out_hint(v, NULL);
        } else {
            char text[48];
            static const char pre[] = "graphics mode ";
            static const char suf[] = " not supported";
            size_t n = 0;
            memcpy(text, pre, sizeof pre - 1u);
            n = sizeof pre - 1u;
            n += put_num(text + n, s->hint_mode);
            memcpy(text + n, suf, sizeof suf);
            ru_vt_out_hint(v, text);
        }
    }

    if (v->valid == 0) {
        /* clear sequence: SGR 0, ED 2, cursor home, then the terminal's keyboard modes back to normal (T): DECCKM
         * off (plain arrows as ESC [ A - an xterm-style terminal in application cursor mode would send ESC O A, which
         * means Ctrl+Up in PuTTY's default) and DECKPNM (the keypad sends digits) */
        static const struct {
            char s[5];
            uint8_t n;
        } seq[5] = {{{27, '[', '0', 'm'}, 4},
                    {{27, '[', '2', 'J'}, 4},
                    {{27, '[', 'H'}, 3},
                    {{27, '[', '?', '1', 'l'}, 5},
                    {{27, '>'}, 2}};
        while (v->init_stage < 5) {
            if (!put(&k, seq[v->init_stage].s, seq[v->init_stage].n)) return k.n;
            v->init_stage++;
        }
        v->shadow.mono = s->mono;
        v->shadow.blink = s->blink;
        v->shadow.cols = s->cols;
        v->term_row = v->term_col = 0;
        v->cur_attr = ATTR_UNKNOWN;
        v->cur_vis = 2;
        v->valid = 2;
        v->row = v->col = 0;
        v->force24 = 0;
    }

    while (v->row < 25) {
        unsigned r = v->row, c = v->col;
        uint8_t ch, at;
        unsigned eat;
        if (r == 24 && c == 0 && v->force24 == 1) v->force24 = 2;
        eff_cell(v, s, r, c, &ch, &at, &eat);
        int dirty = v->valid == 2 || (v->valid == 3 && (at & 0x80u) && eat != ATTR_HINT) || (r == 24 && v->force24) || ch != v->shadow.ch[r][c] || at != v->shadow.at[r][c];
        if (dirty) {
            int at_target = (v->term_row == r && v->term_col == c);
            int last = (r == 24 && c == 79);
            if (!at_target) {
                /* cheap gap fill: same row, up to 3 cells, no attribute change, shorter than a cursor move */
                int gap_ok = 0, fwd = 0;
                unsigned tc = v->term_col;
                if (!last && v->term_row == r && tc != POS_UNKNOWN && tc < c) fwd = 1;
                if (fwd && c - tc <= 3) {
                    size_t cup = 3 + (c - tc >= 10 ? 2 : 1), sum = 0; /* ESC [ n C */
                    gap_ok = 1;
                    for (unsigned g = tc; g < c; g++) {
                        uint8_t gch, gat;
                        unsigned geat;
                        char u[3];
                        eff_cell(v, s, r, g, &gch, &gat, &geat);
                        if (geat != v->cur_attr) {
                            gap_ok = 0;
                            break;
                        }
                        sum += ru_cp437_utf8(gch, u);
                    }
                    if (sum >= cup) gap_ok = 0;
                }
                if (gap_ok) {
                    while (v->term_col < c) {
                        uint8_t gch, gat;
                        unsigned geat, g = v->term_col;
                        eff_cell(v, s, r, g, &gch, &gat, &geat);
                        if (!put_char(v, &k, r, g, gch, gat)) return k.n;
                    }
                } else if (fwd) {
                    /* cursor forward within the row (never crosses column 80) */
                    b[0] = 27;
                    b[1] = '[';
                    len = 2 + put_num(b + 2, c - v->term_col);
                    b[len++] = 'C';
                    if (!put(&k, b, len)) return k.n;
                    v->term_col = (uint8_t)c;
                } else {
                    len = fmt_cup(b, r, c);
                    if (!put(&k, b, len)) return k.n;
                    v->term_row = (uint8_t)r;
                    v->term_col = (uint8_t)c;
                }
            }
            if (v->cur_attr != eat) {
                len = fmt_sgr(b, eat, s->mono, s->blink);
                if (!put(&k, b, len)) return k.n;
                v->cur_attr = (uint16_t)eat;
            }
            if (!put_char(v, &k, r, c, ch, at)) return k.n;
        }
        if (++v->col >= 80) {
            v->col = 0;
            if (r == 24 && v->force24 == 2) v->force24 = 0;
            v->row++;
        }
    }

    /* pass end: cursor position and visibility, only what changed */
    if (v->valid >= 2) v->valid = 1;
    if (s->cur_visible) {
        unsigned r = s->cur_row > 24 ? 24 : s->cur_row, c = s->cur_col > 79 ? 79 : s->cur_col;
        if (v->term_row != r || v->term_col != c) {
            len = fmt_cup(b, r, c);
            if (!put(&k, b, len)) return k.n;
            v->term_row = (uint8_t)r;
            v->term_col = (uint8_t)c;
        }
        if (v->cur_vis != 1) {
            if (!put(&k, "\x1b[?25h", 6)) return k.n;
            v->cur_vis = 1;
        }
    } else if (v->cur_vis != 0) {
        if (!put(&k, "\x1b[?25l", 6)) return k.n;
        v->cur_vis = 0;
    }
    v->row = v->col = 0;
    return k.n;
}
