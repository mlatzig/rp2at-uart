#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rp2atu/cp437.h"
#include "rp2atu/vt_out.h"
#include "test_suites.h"
#include "unity.h"

/* clear sequence of a full redraw; T: + DECCKM off, DECKPNM (term_in.h: arrows as ESC [ A..D) */
#define CLEAR_SEQ "\x1b[0m\x1b[2J\x1b[H\x1b[?1l\x1b>"
#define CLEAR_LEN 18u

static ru_vt_out_t V;
static ru_text_snap_t S;
static uint8_t buf[131072];

static void blank(ru_text_snap_t *s)
{
    memset(s, 0, sizeof *s);
    memset(s->ch, ' ', sizeof s->ch);
    memset(s->at, 0x07, sizeof s->at);
    s->cols = 80;
}

/* repeat step() with `budget` until it returns 0; returns the total length */
static size_t run_all(ru_vt_out_t *v, const ru_text_snap_t *s, uint8_t *out, size_t budget)
{
    size_t total = 0;
    for (int i = 0; i < 100000; i++) {
        size_t n = ru_vt_out_step(v, s, out + total, budget);
        TEST_ASSERT_TRUE(n <= budget);
        if (n == 0) return total;
        total += n;
    }
    TEST_FAIL_MESSAGE("step() never settled");
    return 0;
}

/* the stream contains no cut-off escape sequence or UTF-8 character: validate by parsing */
static void check_wellformed(const uint8_t *p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        if (p[i] == 0x1B && i + 1 < n && p[i + 1] == '>') { /* DECKPNM (clear sequence) */
            i += 2;
        } else if (p[i] == 0x1B) {
            TEST_ASSERT_TRUE(i + 2 < n || (i + 1 < n && p[i + 1] == '['));
            TEST_ASSERT_EQUAL_UINT8('[', p[i + 1]);
            i += 2;
            while (i < n && !(p[i] >= 0x40 && p[i] <= 0x7E)) i++;
            TEST_ASSERT_TRUE(i < n);
            i++;
        } else if (p[i] < 0x80) {
            i++;
        } else {
            size_t l = (p[i] >= 0xE0) ? 3 : 2;
            TEST_ASSERT_TRUE(i + l <= n);
            i += l;
        }
    }
}

static int contains(const uint8_t *p, size_t n, const char *needle)
{
    size_t m = strlen(needle);
    for (size_t i = 0; i + m <= n; i++)
        if (memcmp(p + i, needle, m) == 0) return 1;
    return 0;
}

/* initial full draw so that the next call is a pure diff */
static void settle(void)
{
    ru_vt_out_init(&V);
    blank(&S);
    run_all(&V, &S, buf, sizeof buf);
}

static void test_vt_first_output(void)
{
    ru_vt_out_init(&V);
    blank(&S);
    size_t n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_TRUE(n > CLEAR_LEN);
    TEST_ASSERT_EQUAL_MEMORY(CLEAR_SEQ, buf, CLEAR_LEN);
    /* all 2000 cells follow */
    TEST_ASSERT_TRUE(contains(buf, n, "\x1b[0;37;40m"));
    check_wellformed(buf, n);
}

static void test_vt_empty_diff(void)
{
    settle();
    TEST_ASSERT_EQUAL_UINT(0, ru_vt_out_step(&V, &S, buf, sizeof buf));
    /* a cursor change only produces the cursor */
    S.cur_visible = 1;
    S.cur_row = 3;
    S.cur_col = 4;
    size_t n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_EQUAL_UINT(strlen("\x1b[4;5H\x1b[?25h"), n);
    TEST_ASSERT_EQUAL_MEMORY("\x1b[4;5H\x1b[?25h", buf, n);
    TEST_ASSERT_EQUAL_UINT(0, ru_vt_out_step(&V, &S, buf, sizeof buf));
    S.cur_visible = 0;
    n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_EQUAL_UINT(6, n);
    TEST_ASSERT_EQUAL_MEMORY("\x1b[?25l", buf, 6);
}

static void test_vt_single_char(void)
{
    settle();
    S.ch[4][9] = 'X';
    size_t n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_EQUAL_UINT(strlen("\x1b[5;10HX"), n);
    TEST_ASSERT_EQUAL_MEMORY("\x1b[5;10HX", buf, n);
}

static void test_vt_adjacent_and_gap(void)
{
    settle();
    S.ch[2][0] = 'A';
    S.ch[2][1] = 'B';   /* adjacent: no second cursor move */
    S.ch[2][4] = 'C';   /* gap of 2 blanks (same attribute): written, shorter than a move */
    size_t n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_EQUAL_UINT(strlen("\x1b[3;1HAB  C"), n);
    TEST_ASSERT_EQUAL_MEMORY("\x1b[3;1HAB  C", buf, n);
    /* a large gap needs a move */
    S.ch[2][20] = 'D';
    n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_EQUAL_UINT(strlen("\x1b[15CD"), n);
    TEST_ASSERT_EQUAL_MEMORY("\x1b[15CD", buf, n);
    /* other row: absolute move */
    S.ch[5][3] = 'E';
    n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_EQUAL_UINT(strlen("\x1b[6;4HE"), n);
    TEST_ASSERT_EQUAL_MEMORY("\x1b[6;4HE", buf, n);
    /* gap of 4 (> 3): cursor forward */
    S.ch[5][8] = 'F';
    n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_EQUAL_UINT(strlen("\x1b[4CF"), n);
    TEST_ASSERT_EQUAL_MEMORY("\x1b[4CF", buf, n);
}

static void test_vt_sgr_colour(void)
{
    settle();
    S.ch[0][0] = 'x';
    S.at[0][0] = 0x1E;
    size_t n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_EQUAL_UINT(strlen("\x1b[1;1H\x1b[0;93;44mx"), n);
    TEST_ASSERT_EQUAL_MEMORY("\x1b[1;1H\x1b[0;93;44mx", buf, n);
    /* same attribute again: no SGR */
    S.ch[0][1] = 'y';
    S.at[0][1] = 0x1E;
    n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_EQUAL_UINT(1, n);
    TEST_ASSERT_EQUAL_MEMORY("y", buf, 1);
}

static void test_vt_bit7(void)
{
    settle();
    S.blink = 0;
    S.ch[0][0] = 'a';
    S.at[0][0] = 0x9F; /* bright bg 1 (blue) */
    size_t n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_TRUE(contains(buf, n, "\x1b[0;97;104ma"));
    settle();
    S.blink = 1;
    run_all(&V, &S, buf, sizeof buf); /* blink change -> full redraw, settled */
    S.ch[0][0] = 'a';
    S.at[0][0] = 0x9F;
    n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_TRUE(contains(buf, n, "\x1b[0;97;44;5ma"));
}

static void test_vt_blink_change_redraws(void)
{
    settle();
    /* blink only: no clear, only cells with attribute bit 7 are redrawn */
    S.at[3][3] = 0x9F;
    S.ch[3][3] = 'b';
    run_all(&V, &S, buf, sizeof buf);
    S.blink = 1;
    size_t n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_EQUAL_UINT(strlen("\x1b[4;4H\x1b[0;97;44;5mb"), n);
    TEST_ASSERT_EQUAL_MEMORY("\x1b[4;4H\x1b[0;97;44;5mb", buf, n);
    TEST_ASSERT_EQUAL_UINT(0, ru_vt_out_step(&V, &S, buf, sizeof buf));
    /* colour <-> mono is a full redraw */
    S.mono = 1;
    n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_TRUE(n > CLEAR_LEN);
    TEST_ASSERT_EQUAL_MEMORY(CLEAR_SEQ, buf, CLEAR_LEN);
}

static void test_vt_mono(void)
{
    ru_vt_out_init(&V);
    blank(&S);
    S.mono = 1;
    run_all(&V, &S, buf, sizeof buf);
    S.ch[0][0] = 'a';
    S.at[0][0] = 0x70;
    size_t n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_EQUAL_UINT(strlen("\x1b[1;1H\x1b[0;7ma"), n);
    TEST_ASSERT_EQUAL_MEMORY("\x1b[1;1H\x1b[0;7ma", buf, n);
    S.ch[0][1] = 'b';
    S.at[0][1] = 0x0F;
    n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_EQUAL_MEMORY("\x1b[0;1mb", buf, n);
    S.ch[0][2] = 'c';
    S.at[0][2] = 0x01;
    n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_EQUAL_MEMORY("\x1b[0;4mc", buf, n);
    S.ch[0][3] = 'd';
    S.at[0][3] = 0x00;
    n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_EQUAL_MEMORY("\x1b[0;8md", buf, n);
    S.ch[0][4] = 'e';
    S.at[0][4] = 0x07;
    n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_EQUAL_MEMORY("\x1b[0me", buf, n);
}

static void test_vt_utf8(void)
{
    settle();
    S.ch[1][1] = 0xB3;
    size_t n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_EQUAL_UINT(strlen("\x1b[2;2H") + 3, n);
    TEST_ASSERT_EQUAL_MEMORY("\xE2\x94\x82", buf + n - 3, 3);
}

static void random_image(ru_text_snap_t *s, int colour)
{
    for (int r = 0; r < 25; r++)
        for (int c = 0; c < 80; c++) {
            s->ch[r][c] = (uint8_t)(rand() & 0xFF);
            static const uint8_t mono_at[] = {0x07, 0x0F, 0x01, 0x70, 0x00, 0x88};
            s->at[r][c] = colour ? (uint8_t)(rand() & 0xFF) : mono_at[rand() % 6];
        }
}

/* the same stream regardless of the budget, never a cut sequence */
static void budget_equal(int colour, size_t small)
{
    static ru_vt_out_t a, b;
    static ru_text_snap_t s;
    static uint8_t bb[131072];
    blank(&s);
    s.mono = colour ? 0 : 1;
    s.blink = (uint8_t)(rand() & 1);
    random_image(&s, colour);
    s.cur_visible = 1;
    s.cur_row = 7;
    s.cur_col = 33;
    ru_vt_out_init(&a);
    ru_vt_out_init(&b);
    size_t na = run_all(&a, &s, buf, sizeof buf);
    size_t nb = run_all(&b, &s, bb, small);
    TEST_ASSERT_EQUAL_UINT(na, nb);
    TEST_ASSERT_EQUAL_MEMORY(buf, bb, na);
    check_wellformed(bb, nb);
    /* now a random diff */
    for (int i = 0; i < 300; i++) {
        s.ch[rand() % 25][rand() % 80] = (uint8_t)rand();
        s.at[rand() % 25][rand() % 80] = colour ? (uint8_t)rand() : (uint8_t)((rand() & 1) ? 0x0F : 0x88);
    }
    s.cur_row = 20;
    s.cur_col = 70;
    na = run_all(&a, &s, buf, sizeof buf);
    nb = run_all(&b, &s, bb, small);
    TEST_ASSERT_EQUAL_UINT(na, nb);
    TEST_ASSERT_EQUAL_MEMORY(buf, bb, na);
    check_wellformed(bb, nb);
    TEST_ASSERT_TRUE(na > 0);
}

static void test_vt_budget_10(void) { srand(1); budget_equal(0, 10); }
static void test_vt_budget_min_colour(void) { srand(2); budget_equal(1, RU_VT_OUT_MIN_BUDGET); }
static void test_vt_budget_17_colour(void) { srand(3); budget_equal(1, 17); }

/* ---- a small VT terminal model (CUP, CUF, ED 2, SGR, DECTCEM, UTF-8, pending wrap, no scrolling) ---- */
typedef struct {
    uint32_t ch[25][80], sgr[25][80];
    unsigned row, col, wrap, vis; /* vis: 0 hidden, 1 shown, 2 unknown */
    unsigned ckm_off, kpnm;       /* ESC[?1l and ESC> seen (keyboard modes reset by the clear sequence) */
    uint32_t sgr_now;
    int errors;
    char msg[96];
} model_t;

static void m_err(model_t *m, const char *s)
{
    if (!m->errors++) snprintf(m->msg, sizeof m->msg, "%s", s);
}

static void m_init(model_t *m)
{
    memset(m, 0, sizeof *m);
    memset(m->ch, 0xFF, sizeof m->ch);
    m->vis = 2;
}

/* sgr key: fg | bg << 8 | flags << 16 (1 bold, 2 underline, 4 blink, 8 reverse, 16 invisible) */
static uint32_t sgr_expected(uint8_t at, int mono, int blink, int hint)
{
    static const uint8_t c2a[8] = {0, 4, 2, 6, 1, 5, 3, 7};
    if (hint) return 8u << 16;
    if (mono) {
        uint32_t f = 0;
        if ((at & 8) && (at & 0x77)) f |= 1;
        if ((at & 7) == 1) f |= 2;
        if ((at & 0x80) && blink) f |= 4;
        if ((at & 0x77) == 0x70) f |= 8;
        if ((at & 0x77) == 0) f |= 16;
        return f << 16;
    }
    uint32_t fg = (uint32_t)((at & 8 ? 90 : 30) + c2a[at & 7]);
    uint32_t g = c2a[(at >> 4) & 7];
    uint32_t bg = ((at & 0x80) && !blink) ? 100 + g : 40 + g;
    return fg | bg << 8 | (((at & 0x80) && blink) ? 4u << 16 : 0);
}

static uint32_t utf8_key(const uint8_t *p, unsigned len)
{
    uint32_t k = 0;
    for (unsigned i = 0; i < len; i++) k = k << 8 | p[i];
    return k;
}

/* one chunk = one step() result: must be self-contained (no cut sequence) */
static void m_feed(model_t *m, const uint8_t *p, size_t n)
{
    size_t j = 0;
    while (j < n) {
        uint8_t b = p[j];
        if (b == 0x1B && j + 1 < n && p[j + 1] == '>') { /* DECKPNM: keypad mode, no effect on the picture */
            m->kpnm++;
            j += 2;
            continue;
        }
        if (b == 0x1B) {
            if (j + 1 >= n || p[j + 1] != '[') { m_err(m, "cut/non-CSI escape"); return; }
            size_t k = j + 2;
            while (k < n && !(p[k] >= 0x40 && p[k] <= 0x7E)) k++;
            if (k >= n) { m_err(m, "cut CSI"); return; }
            char par[24];
            size_t pl = k - (j + 2);
            if (pl >= sizeof par) { m_err(m, "long CSI"); return; }
            memcpy(par, p + j + 2, pl);
            par[pl] = 0;
            char fin = (char)p[k];
            j = k + 1;
            if (fin == 'H') {
                unsigned r = 1, c = 1;
                if (par[0] && sscanf(par, "%u;%u", &r, &c) != 2) { m_err(m, "bad CUP"); return; }
                if (r < 1 || r > 25 || c < 1 || c > 80) { m_err(m, "CUP range"); return; }
                m->row = r - 1;
                m->col = c - 1;
                m->wrap = 0;
            } else if (fin == 'C') {
                unsigned n2 = par[0] ? (unsigned)atoi(par) : 1;
                if (m->wrap || m->col + n2 > 79) { m_err(m, "CUF past col 80 / in wrap"); return; }
                m->col += n2;
            } else if (fin == 'J') {
                if (strcmp(par, "2")) m_err(m, "ED arg");
                for (int r = 0; r < 25; r++)
                    for (int c = 0; c < 80; c++) { m->ch[r][c] = ' '; m->sgr[r][c] = m->sgr_now; }
            } else if (fin == 'm') {
                uint32_t fg = 0, bg = 0, fl = 0;
                char *q = par;
                int first = 1;
                for (;;) {
                    unsigned x = (unsigned)strtoul(q, &q, 10);
                    if (first && x != 0) m_err(m, "SGR without leading 0");
                    first = 0;
                    if (x == 0) fg = bg = fl = 0;
                    else if (x == 1) fl |= 1;
                    else if (x == 4) fl |= 2;
                    else if (x == 5) fl |= 4;
                    else if (x == 7) fl |= 8;
                    else if (x == 8) fl |= 16;
                    else if ((x >= 30 && x <= 37) || (x >= 90 && x <= 97)) fg = x;
                    else if ((x >= 40 && x <= 47) || (x >= 100 && x <= 107)) bg = x;
                    else m_err(m, "SGR code");
                    if (*q != ';') break;
                    q++;
                }
                m->sgr_now = fg | bg << 8 | fl << 16;
            } else if (fin == 'h' && !strcmp(par, "?25")) {
                m->vis = 1;
            } else if (fin == 'l' && !strcmp(par, "?25")) {
                m->vis = 0;
            } else if (fin == 'l' && !strcmp(par, "?1")) {
                m->ckm_off++; /* DECCKM off: no effect on the picture */
            } else {
                m_err(m, "unknown CSI");
                return;
            }
            continue;
        }
        if (b < 0x20 || b == 0x7F) { m_err(m, "control byte"); j++; continue; }
        unsigned l = b < 0x80 ? 1 : (b < 0xE0 ? 2 : 3);
        if (j + l > n) { m_err(m, "cut UTF-8"); return; }
        uint32_t key = utf8_key(p + j, l);
        j += l;
        if (m->wrap) { m_err(m, "print in pending wrap (terminal would wrap/scroll)"); return; }
        m->ch[m->row][m->col] = key;
        m->sgr[m->row][m->col] = m->sgr_now;
        if (m->col == 79) m->wrap = 1; else m->col++;
    }
}

static void m_check(const model_t *m, const ru_vt_out_t *v, const ru_text_snap_t *s)
{
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, m->errors, m->msg);
    for (unsigned r = 0; r < 25; r++)
        for (unsigned c = 0; c < 80; c++) {
            uint8_t ch = s->ch[r][c], at = s->at[r][c];
            int hint = (r == 24 && v->hint_pending);
            if (hint) {
                size_t len = strlen(v->hint);
                ch = (c >= 1 && c - 1 < len) ? (uint8_t)v->hint[c - 1] : (uint8_t)' ';
            }
            char u[3];
            unsigned l = ru_cp437_utf8(ch, u);
            char msg[48];
            snprintf(msg, sizeof msg, "cell %u,%u", r, c);
            TEST_ASSERT_EQUAL_HEX32_MESSAGE(utf8_key((uint8_t *)u, l), m->ch[r][c], msg);
            TEST_ASSERT_EQUAL_HEX32_MESSAGE(sgr_expected(at, s->mono, s->blink, hint), m->sgr[r][c], msg);
        }
    if (s->cur_visible) {
        TEST_ASSERT_EQUAL_UINT(1, m->vis);
        TEST_ASSERT_EQUAL_UINT(s->cur_row, m->row);
        TEST_ASSERT_EQUAL_UINT(s->cur_col, m->col);
        TEST_ASSERT_EQUAL_UINT(0, m->wrap);
    } else {
        TEST_ASSERT_EQUAL_UINT(0, m->vis);
    }
}

static void random_attrs(ru_text_snap_t *s)
{
    for (int r = 0; r < 25; r++)
        for (int c = 0; c < 80; c++) s->at[r][c] = s->mono ? (uint8_t)(rand() & 0x8F) : (uint8_t)rand();
}

/* random interrupted passes with changing snapshots: the terminal model must end up showing exactly the picture */
static void test_vt_model_fuzz(void)
{
    static model_t m;
    static ru_vt_out_t v;
    static ru_text_snap_t s;
    static uint8_t o[64];
    unsigned redraws = 1; /* the first pass */
    srand(77);
    m_init(&m);
    ru_vt_out_init(&v);
    blank(&s);
    s.cur_visible = 1;
    for (int it = 0; it < 400; it++) {
        if (it % 50 == 49) { s.mono ^= 1; random_attrs(&s); }
        else if (it % 17 == 16) s.blink ^= 1;
        else if (it % 23 == 22) { ru_vt_out_invalidate(&v); redraws++; }
        else if (it % 11 == 10) ru_vt_out_hint(&v, rand() & 1 ? "graphics mode 4 not supported" : NULL);
        for (int i = 0; i < 1 + (rand() % 8) * 20; i++) {
            unsigned r = (unsigned)(rand() % 25), c = (unsigned)(rand() % 80);
            if (rand() % 6 == 0) { r = 24; c = 76 + (unsigned)(rand() % 4); }
            if (rand() & 1) s.ch[r][c] = (uint8_t)rand();
            else s.at[r][c] = s.mono ? (uint8_t)(rand() & 0x8F) : (uint8_t)rand();
        }
        s.cur_visible = (uint8_t)(rand() % 5 != 0);
        s.cur_row = (uint8_t)(rand() % 25);
        s.cur_col = (uint8_t)(rand() % 80);
        if (rand() % 6 == 0) { s.cur_row = 24; s.cur_col = 79; }
        /* a few interrupted calls (the picture changes in between), then settle */
        for (int i = 0; i < 1 + rand() % 6; i++) {
            size_t n = ru_vt_out_step(&v, &s, o, (size_t)RU_VT_OUT_MIN_BUDGET + (size_t)(rand() % 9));
            m_feed(&m, o, n);
            s.ch[rand() % 25][rand() % 80] = (uint8_t)rand();
        }
        for (int guard = 0; guard < 100000; guard++) {
            size_t n = ru_vt_out_step(&v, &s, o, (size_t)RU_VT_OUT_MIN_BUDGET + (size_t)(rand() % 9));
            if (!n) break;
            m_feed(&m, o, n);
        }
        m_check(&m, &v, &s);
    }
    /* every full redraw reset the keyboard modes (mono changes redraw as well: at least the counted ones) */
    TEST_ASSERT_EQUAL_UINT(m.ckm_off, m.kpnm);
    TEST_ASSERT_TRUE(m.ckm_off >= redraws);
}

static void test_vt_last_cell(void)
{
    settle();
    S.ch[24][79] = 'Z';
    S.ch[24][78] = 'Y';
    size_t n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_FALSE(contains(buf, n, "\r"));
    TEST_ASSERT_FALSE(contains(buf, n, "\n"));
    TEST_ASSERT_TRUE(contains(buf, n, "\x1b[25;79HY\x1b[25;80HZ"));
    /* last cell of a row above: re-positions before the next cell */
    S.ch[3][79] = 'a';
    S.ch[4][0] = 'b';
    n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_EQUAL_UINT(strlen("\x1b[4;80Ha\x1b[5;1Hb"), n);
    TEST_ASSERT_EQUAL_MEMORY("\x1b[4;80Ha\x1b[5;1Hb", buf, n);
}

static void test_vt_hint(void)
{
    settle();
    ru_vt_out_hint(&V, "graphics mode 4 not supported");
    size_t n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_TRUE(contains(buf, n, "\x1b[25;1H\x1b[0;7m graphics mode 4 not supported"));
    check_wellformed(buf, n);
    /* stable: nothing more */
    TEST_ASSERT_EQUAL_UINT(0, ru_vt_out_step(&V, &S, buf, sizeof buf));
    /* a change in the real row 25 does NOT remove the hint any more */
    S.ch[24][2] = 'Q';
    n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_EQUAL_UINT(0, n);
    TEST_ASSERT_EQUAL_UINT8(1, V.hint_pending);
}

/* the card's events through the snapshot: refused mode -> hint, supported mode set (0xFF) -> hint gone, row 25 back */
static void test_vt_hint_from_snapshot(void)
{
    settle();
    S.ch[24][2] = 'Q';
    run_all(&V, &S, buf, sizeof buf);
    S.hint_mode = 4u;
    S.hint_seq = 1u;
    size_t n = run_all(&V, &S, buf, sizeof buf);
    TEST_ASSERT_TRUE(contains(buf, n, "graphics mode 4 not supported"));
    TEST_ASSERT_EQUAL_UINT(0, ru_vt_out_step(&V, &S, buf, sizeof buf)); /* the same seq again: nothing */
    S.hint_mode = 6u;
    S.hint_seq = 2u;
    n = run_all(&V, &S, buf, sizeof buf);
    TEST_ASSERT_TRUE(contains(buf, n, "graphics mode 6 not supported"));
    S.hint_mode = 0xFFu;
    S.hint_seq = 3u;
    n = run_all(&V, &S, buf, sizeof buf);
    TEST_ASSERT_TRUE(contains(buf, n, "Q"));
    TEST_ASSERT_FALSE(contains(buf, n, "graphics"));
    TEST_ASSERT_EQUAL_UINT8(0, V.hint_pending);
    TEST_ASSERT_EQUAL_MEMORY(S.ch, V.shadow.ch, sizeof S.ch);
}

static void test_vt_hint_clear(void)
{
    settle();
    ru_vt_out_hint(&V, "hello");
    run_all(&V, &S, buf, sizeof buf);
    ru_vt_out_hint(&V, NULL);
    size_t n = run_all(&V, &S, buf, sizeof buf);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_FALSE(contains(buf, n, "hello"));
    TEST_ASSERT_EQUAL_MEMORY(S.ch, V.shadow.ch, sizeof S.ch);
    TEST_ASSERT_EQUAL_MEMORY(S.at, V.shadow.at, sizeof S.at);
}

static void test_vt_hint_truncated(void)
{
    ru_vt_out_t v;
    ru_vt_out_init(&v);
    ru_vt_out_hint(&v, "0123456789012345678901234567890123456789012345678901234567890123456789");
    TEST_ASSERT_EQUAL_UINT(47, strlen(v.hint));
}

static void test_vt_invalidate(void)
{
    settle();
    ru_vt_out_invalidate(&V);
    size_t n = ru_vt_out_step(&V, &S, buf, sizeof buf);
    TEST_ASSERT_TRUE(n > CLEAR_LEN);
    TEST_ASSERT_EQUAL_MEMORY(CLEAR_SEQ, buf, CLEAR_LEN);
}

/* byte counts, printed for the report */
static void test_vt_sizes(void)
{
    ru_vt_out_t v;
    static ru_text_snap_t s;
    ru_vt_out_init(&v);
    blank(&s);
    /* EDIT-like screen: blue background, white-on-blue text, a cyan status bar, a menu line, a frame */
    memset(s.at, 0x1F, sizeof s.at);
    for (int c = 0; c < 80; c++) {
        s.at[0][c] = 0x70;
        s.at[24][c] = 0x30;
        s.ch[1][c] = (c == 0) ? 0xDA : (c == 79 ? 0xBF : 0xC4);
        s.ch[22][c] = (c == 0) ? 0xC0 : (c == 79 ? 0xD9 : 0xC4);
    }
    memcpy(&s.ch[0][1], "File  Edit  Search  Options  Help", 32);
    memcpy(&s.ch[10][5], "The quick brown fox jumps over the lazy dog", 43);
    s.cur_visible = 1;
    s.cur_row = 10;
    s.cur_col = 48;
    size_t full = run_all(&v, &s, buf, sizeof buf);
    s.ch[10][48] = 'x';
    s.cur_col = 49;
    size_t key = run_all(&v, &s, buf, sizeof buf);
    s.blink = 1;
    size_t blk = run_all(&v, &s, buf, sizeof buf);
    printf("vt_out sizeof=%u full_redraw=%u keystroke=%u blink_toggle=%u\n", (unsigned)sizeof(ru_vt_out_t),
           (unsigned)full, (unsigned)key, (unsigned)blk);
    TEST_ASSERT_TRUE(full < 6000);
    TEST_ASSERT_TRUE(key < 20);
}

void run_vt_out_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_vt_first_output);
    RUN_TEST(test_vt_empty_diff);
    RUN_TEST(test_vt_single_char);
    RUN_TEST(test_vt_adjacent_and_gap);
    RUN_TEST(test_vt_sgr_colour);
    RUN_TEST(test_vt_bit7);
    RUN_TEST(test_vt_blink_change_redraws);
    RUN_TEST(test_vt_mono);
    RUN_TEST(test_vt_utf8);
    RUN_TEST(test_vt_budget_10);
    RUN_TEST(test_vt_budget_min_colour);
    RUN_TEST(test_vt_budget_17_colour);
    RUN_TEST(test_vt_model_fuzz);
    RUN_TEST(test_vt_last_cell);
    RUN_TEST(test_vt_hint);
    RUN_TEST(test_vt_hint_from_snapshot);
    RUN_TEST(test_vt_hint_clear);
    RUN_TEST(test_vt_hint_truncated);
    RUN_TEST(test_vt_invalidate);
    RUN_TEST(test_vt_sizes);
}
