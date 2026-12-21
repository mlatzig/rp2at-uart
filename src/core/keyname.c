/* keyname.c - key names and ASCII characters -> set-1 scancodes. See keyname.h. */
#include "rp2atu/keyname.h"

#include <stddef.h>
#include <string.h>

#define SC_LCTRL 0x1Du
#define SC_LALT 0x38u
#define SC_LSHIFT 0x2Au
#define SC_BREAK 0x80u
#define SHIFTED 0x80u /* flag in ascii_keys: Shift needed */

/* US layout, ASCII 20h-7Eh: set-1 make code | SHIFTED */
static const uint8_t ascii_keys[0x5F] = {
    0x39,           0x02 | SHIFTED, 0x28 | SHIFTED, 0x04 | SHIFTED, /*   ! " # */
    0x05 | SHIFTED, 0x06 | SHIFTED, 0x08 | SHIFTED, 0x28,           /* $ % & ' */
    0x0A | SHIFTED, 0x0B | SHIFTED, 0x09 | SHIFTED, 0x0D | SHIFTED, /* ( ) * + */
    0x33,           0x0C,           0x34,           0x35,           /* , - . / */
    0x0B,           0x02,           0x03,           0x04,           /* 0 1 2 3 */
    0x05,           0x06,           0x07,           0x08,           /* 4 5 6 7 */
    0x09,           0x0A,           0x27 | SHIFTED, 0x27,           /* 8 9 : ; */
    0x33 | SHIFTED, 0x0D,           0x34 | SHIFTED, 0x35 | SHIFTED, /* < = > ? */
    0x03 | SHIFTED, 0x1E | SHIFTED, 0x30 | SHIFTED, 0x2E | SHIFTED, /* @ A B C */
    0x20 | SHIFTED, 0x12 | SHIFTED, 0x21 | SHIFTED, 0x22 | SHIFTED, /* D E F G */
    0x23 | SHIFTED, 0x17 | SHIFTED, 0x24 | SHIFTED, 0x25 | SHIFTED, /* H I J K */
    0x26 | SHIFTED, 0x32 | SHIFTED, 0x31 | SHIFTED, 0x18 | SHIFTED, /* L M N O */
    0x19 | SHIFTED, 0x10 | SHIFTED, 0x13 | SHIFTED, 0x1F | SHIFTED, /* P Q R S */
    0x14 | SHIFTED, 0x16 | SHIFTED, 0x2F | SHIFTED, 0x11 | SHIFTED, /* T U V W */
    0x2D | SHIFTED, 0x15 | SHIFTED, 0x2C | SHIFTED, 0x1A,           /* X Y Z [ */
    0x2B,           0x1B,           0x07 | SHIFTED, 0x0C | SHIFTED, /* \ ] ^ _ */
    0x29,           0x1E,           0x30,           0x2E,           /* ` a b c */
    0x20,           0x12,           0x21,           0x22,           /* d e f g */
    0x23,           0x17,           0x24,           0x25,           /* h i j k */
    0x26,           0x32,           0x31,           0x18,           /* l m n o */
    0x19,           0x10,           0x13,           0x1F,           /* p q r s */
    0x14,           0x16,           0x2F,           0x11,           /* t u v w */
    0x2D,           0x15,           0x2C,           0x1A | SHIFTED, /* x y z { */
    0x2B | SHIFTED, 0x1B | SHIFTED, 0x29 | SHIFTED,                 /* | } ~ */
};

static const struct {
    const char *name;
    uint16_t key; /* make code | KEYNAME_EXT */
} named_keys[] = {
    {"esc", 0x01u},
    {"f1", 0x3Bu},
    {"f2", 0x3Cu},
    {"f3", 0x3Du},
    {"f4", 0x3Eu},
    {"f5", 0x3Fu},
    {"f6", 0x40u},
    {"f7", 0x41u},
    {"f8", 0x42u},
    {"f9", 0x43u},
    {"f10", 0x44u},
    {"f11", 0x57u},
    {"f12", 0x58u},
    {"enter", 0x1Cu},
    {"tab", 0x0Fu},
    {"bksp", 0x0Eu},
    {"space", 0x39u},
    {"up", KEYNAME_EXT | 0x48u},
    {"down", KEYNAME_EXT | 0x50u},
    {"left", KEYNAME_EXT | 0x4Bu},
    {"right", KEYNAME_EXT | 0x4Du},
    {"home", KEYNAME_EXT | 0x47u},
    {"end", KEYNAME_EXT | 0x4Fu},
    {"pgup", KEYNAME_EXT | 0x49u},
    {"pgdn", KEYNAME_EXT | 0x51u},
    {"ins", KEYNAME_EXT | 0x52u},
    {"del", KEYNAME_EXT | 0x53u},
};

static const struct {
    const char *name;
    uint8_t code;
} modifiers[] = {
    {"ctrl", SC_LCTRL},
    {"alt", SC_LALT},
    {"shift", SC_LSHIFT},
};

#define MAX_MODS (sizeof modifiers / sizeof modifiers[0])

static char lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

/* Case-insensitive compare of s[0..n) with the lower-case word w (exact length). */
static bool word_eq(const char *s, size_t n, const char *w)
{
    if (strlen(w) != n)
        return false;
    for (size_t i = 0; i < n; i++) {
        if (lower(s[i]) != w[i])
            return false;
    }
    return true;
}

void keyname_press(uint16_t key, key_sink_fn sink, void *ctx)
{
    uint8_t code = (uint8_t)(key & 0x7Fu);
    if (key & KEYNAME_EXT)
        sink(ctx, 0xE0u);
    sink(ctx, code);
    if (key & KEYNAME_EXT)
        sink(ctx, 0xE0u);
    sink(ctx, (uint8_t)(code | SC_BREAK));
}

bool keyname_send_char(uint8_t ch, key_sink_fn sink, void *ctx)
{
    if (ch < 0x20u || ch > 0x7Eu)
        return false;
    uint8_t k = ascii_keys[ch - 0x20u];
    if (k & SHIFTED)
        sink(ctx, SC_LSHIFT);
    keyname_press((uint16_t)(k & 0x7Fu), sink, ctx);
    if (k & SHIFTED)
        sink(ctx, (uint8_t)(SC_LSHIFT | SC_BREAK));
    return true;
}

bool keyname_send(const char *name, key_sink_fn sink, void *ctx)
{
    uint8_t mods[MAX_MODS];
    unsigned nmods = 0u;
    const char *p = name;

    /* modifier prefixes: "<mod>+" followed by at least one more character */
    for (;;) {
        const char *plus = strchr(p, '+');
        if (plus == NULL || plus == p || plus[1] == '\0')
            break;
        size_t n = (size_t)(plus - p);
        unsigned m = 0u;
        while (m < MAX_MODS && !word_eq(p, n, modifiers[m].name))
            m++;
        if (m == MAX_MODS)
            break; /* not a modifier: the rest is the key name (e.g. "ctrl+foo+x" fails below) */
        for (unsigned i = 0; i < nmods; i++) {
            if (mods[i] == modifiers[m].code)
                return false; /* the same modifier twice */
        }
        mods[nmods++] = modifiers[m].code;
        p = plus + 1;
    }

    size_t len = strlen(p);
    int key = -1; /* named key, or -2 = single character */
    if (len == 1u && (uint8_t)p[0] >= 0x20u && (uint8_t)p[0] <= 0x7Eu) {
        key = -2;
    } else {
        for (size_t i = 0; i < sizeof named_keys / sizeof named_keys[0]; i++) {
            if (word_eq(p, len, named_keys[i].name)) {
                key = named_keys[i].key;
                break;
            }
        }
    }
    if (key == -1)
        return false;

    for (unsigned i = 0; i < nmods; i++)
        sink(ctx, mods[i]);
    if (key == -2)
        keyname_send_char((uint8_t)p[0], sink, ctx);
    else
        keyname_press((uint16_t)key, sink, ctx);
    for (unsigned i = nmods; i-- > 0u;)
        sink(ctx, (uint8_t)(mods[i] | SC_BREAK));
    return true;
}
