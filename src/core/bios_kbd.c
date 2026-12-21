/* bios_kbd.c - keyboard side of the BIOS: scancode translation for INT 09h (BIOS_FN_KBD, called from the 8086
 * INT 09h code after it read port 60h) and INT 16h. See bios.h.
 *
 * Enhanced 101/102-key keyboard (40:96h bit 4 is set at init), scancode set 1 as the 8042
 * translates it (make = 01h-58h, break = make | 80h, E0/E1 prefixes). The 83 original keys follow the IBM
 * PC/XT tables: Shift, Ctrl, Alt, CapsLock (letters only), NumLock (keypad; Shift inverts it), keys without ASCII
 * return 00h plus a scan code (F1-F10 with Shift/Ctrl/Alt: 54h-5Dh/5Eh-67h/68h-71h, Alt+letter/digit, cursor
 * keys, Ctrl+cursor keys), Alt+keypad digits enter a character code (stored on Alt release; any other key
 * pressed meanwhile discards it). Toggle keys (Caps,
 * Num, Scroll, Insert) only toggle on the first make of a press (typematic repeats are ignored). Special keys:
 * Ctrl+Break (Ctrl+ScrollLock) flushes the buffer, sets 40:71h bit 7, stores 0000h and lets the stub call INT 1Bh;
 * Shift+PrtSc lets the stub call INT 05h; Ctrl+Alt+Del sets 40:72h = 1234h and jumps to FFFF:0000. Pause:
 * E1 1D 45 or Ctrl+NumLock (make) sets 40:18h bit 3 and lets the stub wait inside INT 09h (KBD_ACTION_PAUSE) until
 * the next make code of a key that is no shift key (Shift/Ctrl/Alt, Caps/Num/ScrollLock without Ctrl and Insert -
 * grey, or keypad without NumLock - work as usual; NumLock with Ctrl, i.e. Ctrl+NumLock and its repeats, is ignored)
 * and not part of the E1 sequence: it clears the bit and is dropped (also Ctrl+CapsLock and Ctrl+ScrollLock, which
 * then do not break). Not implemented: the beep on a full buffer (the key is dropped).
 *
 * Enhanced keys, as on an AT BIOS: E0 is remembered in 40:96h bit 1 for the next code. E0 1D / E0 38 = right Ctrl /
 * right Alt (40:96h bits 2/3; the left ones in 40:18h bits 0/1; 40:17h Ctrl/Alt = either). E0 2A/AA/36/B6 (the
 * keyboard's fake Shift around grey keys) are ignored. Grey keys (E0 47-53 without 4A/4C/4E) are cursor keys
 * whatever NumLock/Shift say: xxE0h (Ctrl: the Ctrl+cursor code with E0h, e.g. 73E0h; Alt: 97h-A3h with 00h); keypad
 * Enter E0 1C = E00Dh (Ctrl E00Ah, Alt A600h), keypad / E0 35 = E02Fh (Ctrl 9500h, Alt A400h); E0 37 = PrtSc (INT
 * 05h), E0 46 = Break (Ctrl+Break). F11/F12 (57h/58h) = 85h/86h (Shift 87h/88h, Ctrl 89h/8Ah, Alt 8Bh/8Ch); the 102nd
 * key 56h = '\' / '|' (US). INT 16h AH=10h/11h return the codes as stored, AH=00h/01h the 83-key compatible form
 * (xxE0h -> xx00h, E00Dh/E00Ah -> 1C0Dh/1C0Ah, E02Fh -> 352Fh) and skip keys an 83-key keyboard cannot produce (00h
 * with a scan code from 85h up), like an AT BIOS. AH=12h reports left/right Ctrl and Alt separately.
 *
 * Buffer: 16 words at 40:1Eh-3Dh, head 40:1Ah, tail 40:1Ch (offsets relative to 40:00h); full when tail + 2 would
 * meet head (15 usable entries, as on the IBM BIOS). */
#include <stddef.h>

#include "rp2atu/bios_internal.h"

#define NO_KEY 0xFFFFu
#define KBD_ACTION_NONE 0u
#define KBD_ACTION_BREAK 1u  /* stub calls INT 1Bh */
#define KBD_ACTION_PRTSC 2u  /* stub calls INT 05h */
#define KBD_ACTION_PAUSE 3u  /* stub sends the EOI and waits while 40:18h bit 3 (KB2_PAUSE) is set */

#define SC_CTRL 0x1Du
#define SC_LSHIFT 0x2Au
#define SC_RSHIFT 0x36u
#define SC_PRTSC 0x37u
#define SC_ALT 0x38u
#define SC_CAPS 0x3Au
#define SC_F1 0x3Bu
#define SC_F10 0x44u
#define SC_NUM 0x45u
#define SC_SCROLL 0x46u
#define SC_KP_FIRST 0x47u
#define SC_KP_MINUS 0x4Au
#define SC_KP_PLUS 0x4Eu
#define SC_INS 0x52u
#define SC_DEL 0x53u
#define SC_KP_ENTER 0x1Cu /* with E0 */
#define SC_KP_SLASH 0x35u /* with E0 */
#define SC_102 0x56u      /* the 102nd key (<>| on a German keyboard) */
#define SC_F11 0x57u
#define SC_F12 0x58u
#define PFX_E0 0xE0u
#define PFX_E1 0xE1u

/* 40:18h: toggle keys currently held */
#define KB2_SCROLL_DOWN 0x10u
#define KB2_NUM_DOWN 0x20u
#define KB2_CAPS_DOWN 0x40u
#define KB2_INS_DOWN 0x80u

/* Scancodes 00h-39h without and with Shift (0 = no character for that key). */
static const char k_lower[0x3A] = {
    0, 0x1B, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 0x08, 0x09,
    'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', 0x0D, 0, 'a', 's',
    'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\', 'z', 'x', 'c', 'v',
    'b', 'n', 'm', ',', '.', '/', 0, '*', 0, ' ',
};
static const char k_upper[0x3A] = {
    0, 0x1B, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', 0x08, 0,
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', 0x0D, 0, 'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|', 'Z', 'X', 'C', 'V',
    'B', 'N', 'M', '<', '>', '?', 0, 0, 0, ' ',
};
/* Keypad 47h-53h with NumLock: characters; Alt+keypad digit values (0xFF = not a digit). */
static const char k_keypad[13] = {'7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.'};
static const uint8_t k_keypad_digit[13] = {7, 8, 9, 0xFF, 4, 5, 6, 0xFF, 1, 2, 3, 0, 0xFF};
/* Grey keys E0 47h-53h (0 = not a grey key: keypad -, 5, +): scan code with Ctrl, with Alt */
static const uint8_t k_grey_ctrl[13] = {0x77, 0x8D, 0x84, 0, 0x73, 0, 0x74, 0, 0x75, 0x91, 0x76, 0x92, 0x93};
static const uint8_t k_grey_alt[13] = {0x97, 0x98, 0x99, 0, 0x9B, 0, 0x9D, 0, 0x9F, 0xA0, 0xA1, 0xA2, 0xA3};

static bool is_letter(uint8_t sc)
{
    return (sc >= 0x10u && sc <= 0x19u) || (sc >= 0x1Eu && sc <= 0x26u) || (sc >= 0x2Cu && sc <= 0x32u);
}

/* ---- buffer ---- */

static uint16_t next_slot(uint16_t p)
{
    p = (uint16_t)(p + 2u);
    return p >= BDA_KB_BUFFER_END ? (uint16_t)BDA_KB_BUFFER : p;
}

static bool buffer_put(bios_t *b, uint16_t key)
{
    uint16_t tail = bios_bda16(b, BDA_KB_TAIL);
    uint16_t next = next_slot(tail);
    if (next == bios_bda16(b, BDA_KB_HEAD))
        return false; /* full: dropped */
    bios_set_bda16(b, tail, key);
    bios_set_bda16(b, BDA_KB_TAIL, next);
    return true;
}

static bool buffer_empty(const bios_t *b) { return bios_bda16(b, BDA_KB_HEAD) == bios_bda16(b, BDA_KB_TAIL); }

/* ---- translation ---- */

static uint16_t key_ctrl(uint8_t sc)
{
    if (is_letter(sc))
        return (uint16_t)(sc << 8 | (k_lower[sc] - 'a' + 1));
    switch (sc) {
    case 0x01u: return 0x011Bu;
    case 0x03u: return 0x0300u; /* Ctrl+2 = NUL */
    case 0x07u: return 0x071Eu; /* Ctrl+6 */
    case 0x0Cu: return 0x0C1Fu; /* Ctrl+- */
    case 0x0Eu: return 0x0E7Fu;
    case 0x1Au: return 0x1A1Bu;
    case 0x1Bu: return 0x1B1Du;
    case 0x1Cu: return 0x1C0Au;
    case 0x2Bu: return 0x2B1Cu;
    case 0x39u: return 0x3920u;
    case SC_PRTSC: return 0x7200u;
    case 0x47u: return 0x7700u; /* Ctrl+Home */
    case 0x49u: return 0x8400u; /* Ctrl+PgUp */
    case 0x4Bu: return 0x7300u; /* Ctrl+Left */
    case 0x4Du: return 0x7400u; /* Ctrl+Right */
    case 0x4Fu: return 0x7500u; /* Ctrl+End */
    case 0x51u: return 0x7600u; /* Ctrl+PgDn */
    default: break;
    }
    if (sc >= SC_F1 && sc <= SC_F10)
        return (uint16_t)((sc + 0x23u) << 8);
    return NO_KEY;
}

static uint16_t key_alt(uint8_t sc)
{
    if (is_letter(sc))
        return (uint16_t)(sc << 8);
    if (sc >= 0x02u && sc <= 0x0Du)
        return (uint16_t)((sc + 0x76u) << 8); /* Alt+1 .. Alt+= : 78h-83h */
    if (sc == 0x39u)
        return 0x3920u;
    if (sc >= SC_F1 && sc <= SC_F10)
        return (uint16_t)((sc + 0x2Du) << 8);
    return NO_KEY;
}

static uint16_t key_plain(bios_t *b, uint8_t sc, uint8_t flags, bool shift)
{
    if (sc >= SC_F1 && sc <= SC_F10)
        return (uint16_t)((shift ? sc + 0x19u : sc) << 8);
    if (sc >= SC_KP_FIRST && sc <= SC_DEL) {
        if (sc == SC_KP_MINUS || sc == SC_KP_PLUS)
            return (uint16_t)(sc << 8 | (uint8_t)k_keypad[sc - SC_KP_FIRST]);
        bool numeric = ((flags & KB_NUM) != 0u) != shift;
        if (numeric)
            return (uint16_t)(sc << 8 | (uint8_t)k_keypad[sc - SC_KP_FIRST]);
        if (sc == 0x4Cu)
            return NO_KEY; /* keypad 5 without NumLock */
        if (sc == SC_INS) {
            if ((bios_bda8(b, BDA_KB_FLAGS2) & KB2_INS_DOWN) == 0u)
                bios_set_bda8(b, BDA_KB_FLAGS, (uint8_t)(bios_bda8(b, BDA_KB_FLAGS) ^ KB_INSERT));
            bios_set_bda8(b, BDA_KB_FLAGS2, (uint8_t)(bios_bda8(b, BDA_KB_FLAGS2) | KB2_INS_DOWN));
        }
        return (uint16_t)(sc << 8);
    }
    if (sc >= sizeof k_lower)
        return NO_KEY;
    if (sc == 0x0Fu && shift)
        return 0x0F00u; /* Shift+Tab */
    bool upper = shift;
    if (is_letter(sc) && (flags & KB_CAPS) != 0u)
        upper = !upper;
    char ch = upper ? k_upper[sc] : k_lower[sc];
    if (ch == 0)
        return NO_KEY;
    return (uint16_t)(sc << 8 | (uint8_t)ch);
}

/* Toggle key make/break: flag in 40:17h, "held" bit in 40:18h. */
static void toggle_key(bios_t *b, bool make, uint8_t flag, uint8_t held)
{
    uint8_t f2 = bios_bda8(b, BDA_KB_FLAGS2);
    if (make) {
        if ((f2 & held) == 0u)
            bios_set_bda8(b, BDA_KB_FLAGS, (uint8_t)(bios_bda8(b, BDA_KB_FLAGS) ^ flag));
        f2 |= held;
    } else {
        f2 &= (uint8_t)~held;
    }
    bios_set_bda8(b, BDA_KB_FLAGS2, f2);
}

static void reboot(bios_t *b)
{
    cpu_t *c = &b->m->cpu;
    bios_set_bda16(b, BDA_RESET_FLAG, 0x1234u);
    c->flags &= (uint16_t)~FLAG_IF; /* no interrupt before the reset code's own CLI */
    cpu_set_sreg(c, SEG_CS, 0xFFFFu);
    c->ip = 0x0000u;
}

static void ctrl_break(bios_t *b)
{
    bios_set_bda16(b, BDA_KB_HEAD, BDA_KB_BUFFER);
    bios_set_bda16(b, BDA_KB_TAIL, BDA_KB_BUFFER);
    bios_set_bda8(b, BDA_BREAK, 0x80u);
    buffer_put(b, 0x0000u);
}

static void insert_make(bios_t *b)
{
    if ((bios_bda8(b, BDA_KB_FLAGS2) & KB2_INS_DOWN) == 0u)
        bios_set_bda8(b, BDA_KB_FLAGS, (uint8_t)(bios_bda8(b, BDA_KB_FLAGS) ^ KB_INSERT));
    bios_set_bda8(b, BDA_KB_FLAGS2, (uint8_t)(bios_bda8(b, BDA_KB_FLAGS2) | KB2_INS_DOWN));
}

/* Left or right Ctrl/Alt (make or break): the side's own bit (40:18h left, 40:96h right), 40:17h = either. */
static void ctrl_alt_key(bios_t *b, uint8_t sc, bool right, bool make)
{
    bool is_ctrl = sc == SC_CTRL;
    uint8_t f2 = bios_bda8(b, BDA_KB_FLAGS2);
    uint8_t f3 = bios_bda8(b, BDA_KB_FLAGS3);
    uint8_t lbit = is_ctrl ? KB2_LCTRL : KB2_LALT;
    uint8_t rbit = is_ctrl ? KB3_RCTRL : KB3_RALT;
    if (right)
        f3 = make ? (uint8_t)(f3 | rbit) : (uint8_t)(f3 & ~rbit);
    else
        f2 = make ? (uint8_t)(f2 | lbit) : (uint8_t)(f2 & ~lbit);
    bios_set_bda8(b, BDA_KB_FLAGS2, f2);
    bios_set_bda8(b, BDA_KB_FLAGS3, f3);
    bool held = (f2 & lbit) != 0u || (f3 & rbit) != 0u;
    uint8_t bit = is_ctrl ? KB_CTRL : KB_ALT;
    uint8_t flags = bios_bda8(b, BDA_KB_FLAGS);
    bios_set_bda8(b, BDA_KB_FLAGS, held ? (uint8_t)(flags | bit) : (uint8_t)(flags & ~bit));
    if (!is_ctrl && !held && bios_bda8(b, BDA_KB_ALT_INPUT) != 0u) { /* Alt+keypad entry ends with the last Alt */
        buffer_put(b, bios_bda8(b, BDA_KB_ALT_INPUT));
        bios_set_bda8(b, BDA_KB_ALT_INPUT, 0u);
    }
}

/* Pause key or Ctrl+NumLock: start the pause (a second one while paused changes nothing). */
static uint8_t pause_start(bios_t *b)
{
    uint8_t f2 = bios_bda8(b, BDA_KB_FLAGS2);
    if ((f2 & KB2_PAUSE) != 0u)
        return KBD_ACTION_NONE;
    bios_set_bda8(b, BDA_KB_FLAGS2, (uint8_t)(f2 | KB2_PAUSE));
    return KBD_ACTION_PAUSE;
}

/* Make of an E0-prefixed key other than Ctrl/Alt/Shift (see the top comment). */
static uint8_t enhanced_make(bios_t *b, uint8_t sc, bool ctrl, bool alt)
{
    uint16_t key = NO_KEY;
    if (sc >= SC_KP_FIRST && sc <= SC_DEL && k_grey_ctrl[sc - SC_KP_FIRST] != 0u) {
        unsigned k = sc - SC_KP_FIRST;
        if (alt) {
            if (ctrl && sc == SC_DEL) {
                reboot(b);
                return KBD_ACTION_NONE;
            }
            key = (uint16_t)(k_grey_alt[k] << 8);
        } else if (ctrl) {
            key = (uint16_t)(k_grey_ctrl[k] << 8 | 0xE0u);
        } else {
            if (sc == SC_INS)
                insert_make(b);
            key = (uint16_t)(sc << 8 | 0xE0u);
        }
    } else if (sc == SC_KP_ENTER) {
        key = alt ? 0xA600u : ctrl ? 0xE00Au : 0xE00Du;
    } else if (sc == SC_KP_SLASH) {
        key = alt ? 0xA400u : ctrl ? 0x9500u : 0xE02Fu;
    } else if (sc == SC_PRTSC) {
        return KBD_ACTION_PRTSC;
    } else if (sc == SC_SCROLL) { /* the Break key */
        ctrl_break(b);
        return KBD_ACTION_BREAK;
    }
    if (key != NO_KEY) {
        if (alt)
            bios_set_bda8(b, BDA_KB_ALT_INPUT, 0u);
        buffer_put(b, key);
    }
    return KBD_ACTION_NONE;
}

/* Returns the action for the stub (KBD_ACTION_*). */
static uint8_t process(bios_t *b, uint8_t code)
{
    uint8_t f3 = bios_bda8(b, BDA_KB_FLAGS3);
    if (code == PFX_E0 || code == PFX_E1) {
        f3 = (uint8_t)((f3 & ~(KB3_E0 | KB3_E1)) | (code == PFX_E0 ? KB3_E0 : KB3_E1));
        bios_set_bda8(b, BDA_KB_FLAGS3, f3);
        return KBD_ACTION_NONE;
    }
    bool e0 = (f3 & KB3_E0) != 0u;
    bool e1 = (f3 & KB3_E1) != 0u;
    bool make = (code & 0x80u) == 0u;
    uint8_t sc = (uint8_t)(code & 0x7Fu);
    if (e1) { /* Pause: E1 1D 45 (E1 9D C5) - the 1D/9D keeps the prefix, the 45/C5 ends it */
        if (sc != SC_CTRL)
            bios_set_bda8(b, BDA_KB_FLAGS3, (uint8_t)(f3 & ~KB3_E1));
        if (sc == SC_NUM && make)
            return pause_start(b);
        return KBD_ACTION_NONE;
    }
    if (e0)
        bios_set_bda8(b, BDA_KB_FLAGS3, (uint8_t)(f3 & ~KB3_E0));

    if (sc == 0u || sc > SC_F12 || (sc > SC_DEL && sc < SC_102))
        return KBD_ACTION_NONE; /* overrun (00h/FFh) or no key of a 101/102-key keyboard */
    if (sc == SC_CTRL || sc == SC_ALT) {
        ctrl_alt_key(b, sc, e0, make);
        return KBD_ACTION_NONE;
    }
    if (e0 && (sc == SC_LSHIFT || sc == SC_RSHIFT))
        return KBD_ACTION_NONE; /* the keyboard's fake Shift around grey keys */

    uint8_t flags = bios_bda8(b, BDA_KB_FLAGS);
    bool shift = (flags & (KB_LSHIFT | KB_RSHIFT)) != 0u;
    if (sc == SC_LSHIFT || sc == SC_RSHIFT) {
        uint8_t bit = sc == SC_LSHIFT ? KB_LSHIFT : KB_RSHIFT;
        bios_set_bda8(b, BDA_KB_FLAGS, make ? (uint8_t)(flags | bit) : (uint8_t)(flags & ~bit));
        return KBD_ACTION_NONE;
    }
    bool ctrl = (flags & KB_CTRL) != 0u;
    bool alt = (flags & KB_ALT) != 0u;

    if (!e0) {
        /* With Ctrl held, a toggle key's make is no toggle (Ctrl+ScrollLock = Break, Ctrl+NumLock = Pause), but its
         * release must still clear the "held" bit, or the next press would not toggle. */
        if (sc == SC_CAPS && (!ctrl || !make)) {
            toggle_key(b, make, KB_CAPS, KB2_CAPS_DOWN);
            return KBD_ACTION_NONE;
        }
        if (sc == SC_NUM && (!ctrl || !make)) {
            toggle_key(b, make, KB_NUM, KB2_NUM_DOWN);
            return KBD_ACTION_NONE;
        }
        if (sc == SC_SCROLL && (!ctrl || !make)) {
            toggle_key(b, make, KB_SCROLL, KB2_SCROLL_DOWN);
            return KBD_ACTION_NONE;
        }
    }
    if (make && (bios_bda8(b, BDA_KB_FLAGS2) & KB2_PAUSE) != 0u) {
        if (!e0 && sc == SC_NUM)
            return KBD_ACTION_NONE; /* Ctrl+NumLock (also its typematic repeats) cannot end the pause (IBM) */
        bool numeric = ((flags & KB_NUM) != 0u) != shift;
        if (sc == SC_INS && !alt && !ctrl && (e0 || !numeric)) {
            insert_make(b); /* Insert only toggles, as on the IBM BIOS; the pause stays */
            return KBD_ACTION_NONE;
        }
        /* any other make ends the pause and is dropped */
        bios_set_bda8(b, BDA_KB_FLAGS2, (uint8_t)(bios_bda8(b, BDA_KB_FLAGS2) & ~KB2_PAUSE));
        return KBD_ACTION_NONE;
    }
    if (!e0 && make && ctrl && sc == SC_NUM) /* Ctrl+NumLock */
        return pause_start(b);
    if (!make) {
        if (sc == SC_INS)
            bios_set_bda8(b, BDA_KB_FLAGS2, (uint8_t)(bios_bda8(b, BDA_KB_FLAGS2) & ~KB2_INS_DOWN));
        return KBD_ACTION_NONE;
    }
    if (e0)
        return enhanced_make(b, sc, ctrl, alt);

    uint16_t key;
    if (sc == SC_F11 || sc == SC_F12) {
        unsigned n = sc - SC_F11;
        key = (uint16_t)((alt ? 0x8Bu + n : ctrl ? 0x89u + n : shift ? 0x87u + n : 0x85u + n) << 8);
        if (alt)
            bios_set_bda8(b, BDA_KB_ALT_INPUT, 0u);
    } else if (sc == SC_102) {
        key = (alt || ctrl) ? NO_KEY : shift ? 0x567Cu : 0x565Cu;
    } else if (alt) {
        if (ctrl && sc == SC_DEL) {
            reboot(b);
            return KBD_ACTION_NONE;
        }
        if (sc >= SC_KP_FIRST && k_keypad_digit[sc - SC_KP_FIRST] != 0xFFu) {
            uint8_t v = bios_bda8(b, BDA_KB_ALT_INPUT);
            bios_set_bda8(b, BDA_KB_ALT_INPUT, (uint8_t)(v * 10u + k_keypad_digit[sc - SC_KP_FIRST]));
            return KBD_ACTION_NONE;
        }
        bios_set_bda8(b, BDA_KB_ALT_INPUT, 0u); /* any other key discards an Alt+keypad entry */
        key = key_alt(sc);
    } else if (ctrl) {
        if (sc == SC_SCROLL) { /* Ctrl+Break */
            ctrl_break(b);
            return KBD_ACTION_BREAK;
        }
        key = key_ctrl(sc);
    } else {
        if (sc == SC_PRTSC && shift)
            return KBD_ACTION_PRTSC;
        key = key_plain(b, sc, flags, shift);
    }
    if (key != NO_KEY)
        buffer_put(b, key);
    return KBD_ACTION_NONE;
}

/* 40:17h bits 4-6 (Scroll, Num, Caps) are the LED bits 0-2 of keyboard command EDh. */
uint8_t bios_kbd_leds(const bios_t *b)
{
    return (uint8_t)((bios_bda8(b, BDA_KB_FLAGS) >> 4) & 0x07u);
}

void bios_kbd_irq(bios_t *b)
{
    if (bios_at_kbd_reply(b, bios_al(b))) { /* a reply of the keyboard, not a key */
        bios_set_ah(b, KBD_ACTION_NONE);
        return;
    }
    bios_set_ah(b, process(b, bios_al(b)));
}

/* ---- INT 16h ---- */

/* The 83-key compatible form of a buffered key for INT 16h AH=00h/01h, or NO_KEY for a key an 83-key keyboard
 * cannot produce (skipped, as an AT BIOS does). */
static uint16_t compat_key(uint16_t key)
{
    uint8_t hi = (uint8_t)(key >> 8), lo = (uint8_t)key;
    if (hi == 0xE0u) /* keypad Enter / keypad / */
        hi = lo == '/' ? SC_KP_SLASH : SC_KP_ENTER;
    else if (lo == 0xE0u && hi != 0u) /* grey keys (00E0h is Alt+224, a character) */
        lo = 0u;
    if (lo == 0u && hi >= 0x85u)
        return NO_KEY;
    return (uint16_t)(hi << 8 | lo);
}

/* AH=00h/01h: drops leading keys without an 83-key form; true if a key is left at the head (*key = its form). */
static bool compat_head(bios_t *b, uint16_t *key)
{
    while (!buffer_empty(b)) {
        uint16_t head = bios_bda16(b, BDA_KB_HEAD);
        uint16_t k = compat_key(bios_bda16(b, head));
        if (k != NO_KEY) {
            *key = k;
            return true;
        }
        bios_set_bda16(b, BDA_KB_HEAD, next_slot(head));
    }
    return false;
}

void bios_int16(bios_t *b)
{
    cpu_t *c = &b->m->cpu;
    c->flags &= (uint16_t)~FLAG_CF; /* live CF: 0 = done, IRET (see bios.h) */
    uint8_t fn = bios_ah(b);
    switch (fn) {
    case 0x00u:
    case 0x10u: {
        uint16_t key = 0u;
        bool have = fn == 0x10u ? !buffer_empty(b) : compat_head(b, &key);
        if (!have) {
            c->flags |= FLAG_CF; /* wait for an interrupt and ask again */
            break;
        }
        uint16_t head = bios_bda16(b, BDA_KB_HEAD);
        c->r[REG_AX] = fn == 0x10u ? bios_bda16(b, head) : key;
        bios_set_bda16(b, BDA_KB_HEAD, next_slot(head));
        break;
    }
    case 0x01u:
    case 0x11u: {
        uint16_t key = 0u;
        bool have = fn == 0x11u ? !buffer_empty(b) : compat_head(b, &key);
        if (!have) {
            bios_set_ret_flags(b, FLAG_ZF, true);
        } else {
            c->r[REG_AX] = fn == 0x11u ? bios_bda16(b, bios_bda16(b, BDA_KB_HEAD)) : key;
            bios_set_ret_flags(b, FLAG_ZF, false);
        }
        break;
    }
    case 0x02u:
        bios_set_al(b, bios_bda8(b, BDA_KB_FLAGS));
        break;
    case 0x12u: {
        /* AH: bits 0/1 left Ctrl/Alt, 2/3 right Ctrl/Alt, 4-6 Scroll/Num/Caps held, 7 SysReq held */
        uint8_t f = bios_bda8(b, BDA_KB_FLAGS);
        uint8_t f2 = bios_bda8(b, BDA_KB_FLAGS2);
        uint8_t f3 = bios_bda8(b, BDA_KB_FLAGS3);
        uint8_t hi = (uint8_t)((f2 & (0x70u | KB2_LCTRL | KB2_LALT)) | (f3 & (KB3_RCTRL | KB3_RALT)));
        if ((f2 & 0x04u) != 0u)
            hi |= 0x80u;
        c->r[REG_AX] = (uint16_t)(hi << 8 | f);
        break;
    }
    case 0x05u:
        bios_set_al(b, buffer_put(b, c->r[REG_CX]) ? 0u : 1u);
        break;
    default:
        break;
    }
}
