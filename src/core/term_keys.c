/* term_keys.c - key names of the terminal input. See term_keys.h. */
#include "rp2atu/term_keys.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define MOD_SHIFT 1u /* the xterm modifier parameter is 1 + these bits */
#define MOD_ALT 2u
#define MOD_CTRL 4u

static const struct {
    const char *name; /* without the braces, upper case */
    const char *seq;
} keys[] = {
    {"ENTER", "\r"},       {"ESC", "\x1b"},       {"TAB", "\t"},         {"BKSP", "\x7f"},     {"UP", "\x1b[A"},
    {"DOWN", "\x1b[B"},    {"RIGHT", "\x1b[C"},   {"LEFT", "\x1b[D"},    {"HOME", "\x1b[1~"},  {"INS", "\x1b[2~"},
    {"DEL", "\x1b[3~"},    {"END", "\x1b[4~"},    {"PGUP", "\x1b[5~"},   {"PGDN", "\x1b[6~"},  {"F1", "\x1b[11~"},
    {"F2", "\x1b[12~"},    {"F3", "\x1b[13~"},    {"F4", "\x1b[14~"},    {"F5", "\x1b[15~"},   {"F6", "\x1b[17~"},
    {"F7", "\x1b[18~"},    {"F8", "\x1b[19~"},    {"F9", "\x1b[20~"},    {"F10", "\x1b[21~"},  {"F11", "\x1b[23~"},
    {"F12", "\x1b[24~"},
};

/* modified forms (xterm): letter != 0: ESC [ 1 ; m <letter>, else ESC [ <num> ; m ~ */
static const struct {
    const char *name;
    char letter;
    unsigned num;
} xkeys[] = {
    {"UP", 'A', 0},   {"DOWN", 'B', 0}, {"RIGHT", 'C', 0}, {"LEFT", 'D', 0}, {"HOME", 'H', 0}, {"END", 'F', 0},
    {"INS", 0, 2},    {"DEL", 0, 3},    {"PGUP", 0, 5},    {"PGDN", 0, 6},   {"F1", 'P', 0},   {"F2", 'Q', 0},
    {"F3", 'R', 0},   {"F4", 'S', 0},   {"F5", 0, 15},     {"F6", 0, 17},    {"F7", 0, 18},    {"F8", 0, 19},
    {"F9", 0, 20},    {"F10", 0, 21},   {"F11", 0, 23},    {"F12", 0, 24},
};

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

/* p starts with prefix (upper case, ends with '+'), case-insensitive */
static bool has_prefix(const char *p, const char *prefix)
{
    size_t k = 0;
    while (prefix[k] != '\0' && upper(p[k]) == prefix[k])
        k++;
    return prefix[k] == '\0';
}

/* p is the text after the braces' '{' and the prefixes; true if it is exactly NAME followed by '}' */
static bool name_is(const char *p, const char *name)
{
    size_t k = 0;
    while (name[k] != '\0' && upper(p[k]) == name[k])
        k++;
    return name[k] == '\0' && p[k] == '}';
}

static const char *modified_seq(unsigned mods, const char *rest)
{
    static char buf[16]; /* the result of the latest call (one caller at a time: the runner, core 1's CDC console) */
    if (mods == MOD_ALT && rest[0] >= 0x20 && rest[0] <= 0x7e && rest[1] == '}' && rest[0] != '[' && rest[0] != 'O') {
        buf[0] = '\x1b'; /* Alt+character: ESC + the character ("[" and "O" would start a CSI / SS3 sequence) */
        buf[1] = rest[0];
        buf[2] = '\0';
        return buf;
    }
    if (mods == MOD_SHIFT && name_is(rest, "TAB"))
        return "\x1b[Z";
    for (size_t i = 0; i < sizeof xkeys / sizeof xkeys[0]; i++) {
        if (!name_is(rest, xkeys[i].name))
            continue;
        unsigned m = 1u + mods;
        if (xkeys[i].letter != 0)
            snprintf(buf, sizeof buf, "\x1b[1;%u%c", m, xkeys[i].letter);
        else
            snprintf(buf, sizeof buf, "\x1b[%u;%u~", xkeys[i].num, m);
        return buf;
    }
    return NULL;
}

const char *ru_term_key_seq(const char *p, size_t *name_len)
{
    if (p[0] != '{')
        return NULL;
    unsigned mods = 0u;
    const char *rest = p + 1;
    for (;;) {
        unsigned bit = has_prefix(rest, "SHIFT+") ? MOD_SHIFT : has_prefix(rest, "CTRL+") ? MOD_CTRL
                     : has_prefix(rest, "ALT+")   ? MOD_ALT   : 0u;
        if (bit == 0u)
            break;
        if ((mods & bit) != 0u)
            return NULL; /* a prefix twice */
        mods |= bit;
        rest += bit == MOD_SHIFT ? 6 : bit == MOD_CTRL ? 5 : 4;
    }
    if (mods != 0u) {
        const char *seq = modified_seq(mods, rest);
        if (seq != NULL) {
            const char *e = rest[1] == '}' ? rest + 1 : strchr(rest, '}'); /* {ALT+}} is Alt+"}" */
            *name_len = (size_t)(e - p) + 1u;
        }
        return seq;
    }
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        if (name_is(p + 1, keys[i].name)) {
            *name_len = strlen(keys[i].name) + 2u;
            return keys[i].seq;
        }
    }
    return NULL;
}
