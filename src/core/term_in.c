/* term_in.c - terminal byte stream -> set-1 scancodes. See term_in.h. */
#include "rp2atu/term_in.h"

#include <string.h>

#include "rp2atu/cp437.h"

#define SC_ESC 0x01u
#define SC_BKSP 0x0Eu
#define SC_TAB 0x0Fu
#define SC_ENTER 0x1Cu
#define SC_LCTRL 0x1Du
#define SC_LALT 0x38u
#define SC_LSHIFT 0x2Au
#define SC_RBRACKET 0x1Bu
#define EXT KEYNAME_EXT

/* Ctrl+A..Z: the letters' make codes */
static const uint8_t letter_keys[26] = {0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                        0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C};

/* CSI n ~ */
static const struct {
    uint8_t n;
    uint16_t key;
} tilde_keys[] = {
    {1u, EXT | 0x47u},  {2u, EXT | 0x52u},  {3u, EXT | 0x53u},  {4u, EXT | 0x4Fu}, {5u, EXT | 0x49u},
    {6u, EXT | 0x51u},  {11u, 0x3Bu},       {12u, 0x3Cu},       {13u, 0x3Du},      {14u, 0x3Eu},
    {15u, 0x3Fu},       {17u, 0x40u},       {18u, 0x41u},       {19u, 0x42u},      {20u, 0x43u},
    {21u, 0x44u},       {23u, 0x57u},       {24u, 0x58u},
};

/* Final letter of a CSI or SS3 sequence; 0 = none. P-S (F1-F4) only in SS3 or with the CSI parameters "1 ; m"
 * (fkeys), E (keypad 5) only in CSI. */
static uint16_t letter_key(uint8_t f, bool ss3, bool fkeys)
{
    switch (f) {
    case 'A': return EXT | 0x48u;
    case 'B': return EXT | 0x50u;
    case 'C': return EXT | 0x4Du;
    case 'D': return EXT | 0x4Bu;
    case 'H': return EXT | 0x47u;
    case 'F': return EXT | 0x4Fu;
    case 'E': return ss3 ? 0u : 0x4Cu;
    case 'P': return ss3 || fkeys ? 0x3Bu : 0u;
    case 'Q': return ss3 || fkeys ? 0x3Cu : 0u;
    case 'R': return ss3 || fkeys ? 0x3Du : 0u;
    case 'S': return ss3 || fkeys ? 0x3Eu : 0u;
    default: return 0u;
    }
}

static void press(term_in_t *t, uint16_t key)
{
    keyname_press(key, t->sink, t->ctx);
}

/* Held modifiers -> set m (TERM_IN_MOD_* bits): breaks of those no longer wanted (Shift, Alt, Ctrl), then makes of the
 * new ones (Ctrl, Alt, Shift). */
static void mods_set(term_in_t *t, uint8_t m)
{
    static const uint8_t bit[3] = {TERM_IN_MOD_CTRL, TERM_IN_MOD_ALT, TERM_IN_MOD_SHIFT};
    static const uint8_t code[3] = {SC_LCTRL, SC_LALT, SC_LSHIFT};
    if (t->mods_held == m)
        return;
    for (unsigned i = 3u; i-- != 0u;) {
        if ((t->mods_held & bit[i]) != 0u && (m & bit[i]) == 0u)
            t->sink(t->ctx, (uint8_t)(code[i] | 0x80u));
    }
    for (unsigned i = 0; i < 3u; i++) {
        if ((t->mods_held & bit[i]) == 0u && (m & bit[i]) != 0u)
            t->sink(t->ctx, code[i]);
    }
    t->mods_held = m;
}

/* A key with modifiers m: the modifiers stay held after it (see term_in.h). */
static void mod_press(term_in_t *t, uint8_t m, uint16_t key)
{
    mods_set(t, m);
    press(t, key);
}

/* CSI parameters "p1" or "p1 ; p2" (decimal, each may be empty = 0); np = their number (0 without parameter bytes).
 * false: more than two parameters or a non-digit (private markers ? < = >, intermediate bytes). */
static bool csi_params(const term_in_t *t, unsigned *np, unsigned *p1, unsigned *p2)
{
    unsigned v[2] = {0u, 0u}, k = 0u;
    for (unsigned i = 0; i < t->nparam; i++) {
        uint8_t c = t->param[i];
        if (c == ';') {
            if (++k > 1u)
                return false;
        } else if (c >= '0' && c <= '9') {
            v[k] = v[k] * 10u + (unsigned)(c - '0'); /* at most TERM_IN_PARAM_MAX digits: no overflow */
        } else {
            return false;
        }
    }
    *np = t->nparam == 0u ? 0u : k + 1u;
    *p1 = v[0];
    *p2 = v[1];
    return true;
}

static void csi_final(term_in_t *t, uint8_t f)
{
    unsigned np, p1, p2;
    if (t->bad || !csi_params(t, &np, &p1, &p2))
        return;
    /* modifier parameter m = 1 + bits; 0 or missing = 1; meta bits above 8 cut off */
    uint8_t m = (np == 2u && p2 != 0u) ? (uint8_t)((p2 - 1u) & 7u) : 0u;
    if (f == 'Z') { /* Shift+Tab, only without parameters */
        if (np == 0u)
            mod_press(t, TERM_IN_MOD_SHIFT, SC_TAB);
        return;
    }
    if (f == '~') {
        for (size_t i = 0; np != 0u && i < sizeof tilde_keys / sizeof tilde_keys[0]; i++) {
            if (tilde_keys[i].n == p1) {
                mod_press(t, m, tilde_keys[i].key);
                return;
            }
        }
        return;
    }
    if (np != 0u && p1 > 1u) /* letter finals: no parameter, "1" or "1 ; m" (an empty first parameter counts as 1) */
        return;
    uint16_t k = letter_key(f, false, np == 2u);
    if (k != 0u)
        mod_press(t, m, k);
}

static void ctrl_key(term_in_t *t, uint16_t key)
{
    t->sink(t->ctx, SC_LCTRL);
    press(t, key);
    t->sink(t->ctx, (uint8_t)(SC_LCTRL | 0x80u));
}

/* Alt+keypad entry of a decimal character code (BIOS: Alt held, keypad digits, value on Alt release). */
static void alt_code(term_in_t *t, unsigned code)
{
    static const uint8_t keypad[10] = {0x52, 0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49};
    char digits[3];
    unsigned n = 0u;
    while (code != 0u) {
        digits[n++] = (char)(code % 10u);
        code /= 10u;
    }
    t->sink(t->ctx, SC_LALT);
    while (n != 0u)
        press(t, keypad[(unsigned)digits[--n]]);
    t->sink(t->ctx, (uint8_t)(SC_LALT | 0x80u));
}

/* A complete UTF-8 code point: CP437 text characters are typed as Alt+keypad entries (at most 8 scancodes). */
static void utf8_done(term_in_t *t)
{
    int c = ru_cp437_from_unicode(t->utf_cp);
    if (c > 0)
        alt_code(t, (unsigned)c);
}

/* Bytes 80h-FFh: UTF-8 decoding (2-4 byte sequences). Returns true if the byte was consumed. */
static bool utf8_byte(term_in_t *t, uint8_t b)
{
    if (t->utf_need != 0u) {
        if ((b & 0xC0u) != 0x80u) {
            t->utf_need = 0u; /* interrupted: drop the partial sequence, the byte is processed as usual */
            return false;
        }
        t->utf_cp = (t->utf_cp << 6) | (b & 0x3Fu);
        if (--t->utf_need == 0u && t->utf_cp >= t->utf_min)
            utf8_done(t); /* shorter-than-necessary (overlong) encodings are dropped */
        return true;
    }
    if (b < 0x80u)
        return false;
    if (b >= 0xC2u && b <= 0xDFu) {
        t->utf_need = 1u;
        t->utf_cp = b & 0x1Fu;
        t->utf_min = 0x80u;
    } else if (b >= 0xE0u && b <= 0xEFu) {
        t->utf_need = 2u;
        t->utf_cp = b & 0x0Fu;
        t->utf_min = 0x800u;
    } else if (b >= 0xF0u && b <= 0xF4u) {
        t->utf_need = 3u;
        t->utf_cp = b & 0x07u;
        t->utf_min = 0x10000u;
    } /* else: a stray continuation byte or an invalid lead: dropped */
    return true;
}

static void normal_byte(term_in_t *t, uint8_t b, uint64_t now_us)
{
    if (b != 0x1Bu)
        mods_set(t, 0u); /* any input but the start of a sequence lets held modifiers go first */
    if (utf8_byte(t, b))
        return;
    if (b == 0x1Bu) {
        t->state = TERM_IN_ESC;
        t->last_us = now_us;
    } else if (b == 0x1Du) {
        t->state = TERM_IN_CMD;
    } else if (b == 0x0Du) {
        press(t, SC_ENTER);
    } else if (b == 0x08u || b == 0x7Fu) {
        press(t, SC_BKSP);
    } else if (b == 0x09u) {
        press(t, SC_TAB);
    } else if (b == 0x1Cu) {
        ctrl_key(t, 0x2Bu); /* Ctrl+\ */
    } else if (b == 0x1Eu) {
        ctrl_key(t, 0x07u); /* Ctrl+^ = Ctrl + key '6' */
    } else if (b == 0x1Fu) {
        ctrl_key(t, 0x0Cu); /* Ctrl+_ = Ctrl + key '-' */
    } else if (b >= 0x01u && b <= 0x1Au && b != 0x0Au) {
        t->sink(t->ctx, SC_LCTRL);
        press(t, letter_keys[b - 1u]);
        t->sink(t->ctx, (uint8_t)(SC_LCTRL | 0x80u));
    } else {
        (void)keyname_send_char(b, t->sink, t->ctx); /* printable, else dropped */
    }
}

void term_in_init(term_in_t *t, key_sink_fn sink, void *ctx)
{
    memset(t, 0, sizeof *t);
    t->sink = sink;
    t->ctx = ctx;
    t->state = TERM_IN_NORMAL;
}

void term_in_set_cmd(term_in_t *t, term_in_cmd_fn cmd, void *ctx)
{
    t->cmd = cmd;
    t->cmd_ctx = ctx;
}

void term_in_poll(term_in_t *t, uint64_t now_us)
{
    if (t->state != TERM_IN_NORMAL && t->state != TERM_IN_CMD && now_us - t->last_us >= TERM_IN_ESC_TIMEOUT_US) {
        if (t->state == TERM_IN_ESC) {
            mods_set(t, 0u); /* the Esc key is another key */
            press(t, SC_ESC);
        }
        t->state = TERM_IN_NORMAL; /* an unfinished CSI/SS3 sequence is dropped */
    }
    if (t->mods_held != 0u && now_us - t->mods_us >= TERM_IN_MOD_RELEASE_US)
        mods_set(t, 0u);
}

void term_in_flush(term_in_t *t)
{
    mods_set(t, 0u);
    if (t->state == TERM_IN_ESC)
        press(t, SC_ESC);
    t->state = TERM_IN_NORMAL; /* an unfinished CSI/SS3 sequence is dropped */
    t->utf_need = 0u;
}

void term_in_reset(term_in_t *t)
{
    mods_set(t, 0u);
    t->state = TERM_IN_NORMAL;
    t->nparam = 0u;
    t->bad = false;
    t->utf_need = 0u;
}

void term_in_byte(term_in_t *t, uint8_t b, uint64_t now_us)
{
    term_in_poll(t, now_us);
    t->mods_us = now_us; /* the modifier timeout counts from the last byte */
    switch (t->state) {
    case TERM_IN_NORMAL:
        normal_byte(t, b, now_us);
        return;
    case TERM_IN_ESC:
        if (b == '[') {
            t->state = TERM_IN_CSI;
            t->nparam = 0u;
            t->bad = false;
            t->last_us = now_us;
        } else if (b == 'O') {
            t->state = TERM_IN_SS3;
            t->last_us = now_us;
        } else if (b >= 0x20u && b <= 0x7Eu) { /* Alt+key */
            t->state = TERM_IN_NORMAL;
            mods_set(t, 0u);
            t->sink(t->ctx, SC_LALT);
            (void)keyname_send_char(b, t->sink, t->ctx);
            t->sink(t->ctx, (uint8_t)(SC_LALT | 0x80u));
        } else {
            mods_set(t, 0u);
            press(t, SC_ESC);
            t->state = TERM_IN_NORMAL;
            normal_byte(t, b, now_us);
        }
        return;
    case TERM_IN_SS3: {
        t->state = TERM_IN_NORMAL;
        if (b < 0x20u || b == 0x7Fu) { /* ESC, control bytes: end the sequence, the byte counts as usual */
            normal_byte(t, b, now_us);
            return;
        }
        if (b >= 'A' && b <= 'D') { /* Ctrl+arrow (PuTTY), Ctrl held */
            mod_press(t, TERM_IN_MOD_CTRL, letter_key(b, false, false));
            return;
        }
        uint16_t k = letter_key(b, true, false);
        if (k != 0u)
            mod_press(t, 0u, k);
        return;
    }
    case TERM_IN_CMD:
        t->state = TERM_IN_NORMAL;
        if (b == 0x1Du)
            ctrl_key(t, SC_RBRACKET); /* a real Ctrl+] (guest sees 1Dh): Ctrl, ']', Ctrl */
        else if ((b == 'r' || b == 'b' || b == 's' || b == 'q') && t->cmd != NULL)
            t->cmd(t->cmd_ctx, (char)b);
        return;
    case TERM_IN_CSI:
        t->last_us = now_us;
        if (b >= 0x20u && b <= 0x3Fu) { /* parameter / intermediate bytes */
            if (t->nparam < TERM_IN_PARAM_MAX)
                t->param[t->nparam++] = b;
            else
                t->bad = true;
        } else if (b >= 0x40u && b <= 0x7Eu) {
            t->state = TERM_IN_NORMAL;
            csi_final(t, b);
        } else {
            t->state = TERM_IN_NORMAL; /* malformed: drop the sequence, take the byte as usual */
            normal_byte(t, b, now_us);
        }
        return;
    }
}
