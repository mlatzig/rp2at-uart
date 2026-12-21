/* cdc_cmd.c - the USB CDC command console, pure part. See cdc_cmd.h. */
#include "rp2atu/cdc_cmd.h"

#include <stdio.h>
#include <string.h>

#include "rp2atu/cp437.h"
#include "rp2atu/term_keys.h"

void ru_cdc_line_init(ru_cdc_line_t *l)
{
    memset(l, 0, sizeof *l);
}

ru_cdc_line_res_t ru_cdc_line_byte(ru_cdc_line_t *l, uint8_t b)
{
    if (l->done) {
        l->done = false;
        l->len = 0u;
    }
    if (b == '\r' || b == '\n') {
        if (l->overflow) {
            l->overflow = false;
            l->len = 0u;
            return RU_CDC_LINE_TOO_LONG;
        }
        if (l->len == 0u)
            return RU_CDC_LINE_MORE;
        l->buf[l->len] = '\0';
        l->done = true;
        return RU_CDC_LINE_READY;
    }
    if (b < 0x20u || b > 0x7Eu || l->overflow)
        return RU_CDC_LINE_MORE;
    if (l->len == RU_CDC_LINE_MAX) {
        l->overflow = true;
        return RU_CDC_LINE_MORE;
    }
    l->buf[l->len++] = (char)b;
    return RU_CDC_LINE_MORE;
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

/* the command word [w, w+n) equals word (case-insensitive) */
static bool word_is(const char *w, size_t n, const char *word)
{
    if (strlen(word) != n)
        return false;
    for (size_t i = 0; i < n; i++)
        if (lower(w[i]) != word[i])
            return false;
    return true;
}

static void set_error(ru_cdc_cmd_t *c, const char *msg)
{
    c->kind = RU_CDC_ERROR;
    snprintf(c->msg, sizeof c->msg, "RP2ATU: %s", msg);
}

static bool put_key(ru_cdc_cmd_t *c, uint8_t b)
{
    if (c->nkeys == RU_CDC_KEYS_MAX)
        return false;
    c->keys[c->nkeys++] = b;
    return true;
}

/* "keys" text -> terminal bytes with flush marks (cdc_cmd.h) */
static void parse_keys(ru_cdc_cmd_t *c, const char *text)
{
    c->nkeys = 0u;
    if (*text == '\0') {
        set_error(c, "keys: nothing to type");
        return;
    }
    for (const char *p = text; *p != '\0';) {
        if (*p == '{') {
            size_t n;
            const char *seq = ru_term_key_seq(p, &n);
            if (seq == NULL) {
                c->kind = RU_CDC_ERROR;
                snprintf(c->msg, sizeof c->msg, "RP2ATU: keys: unknown key name at column %u",
                         (unsigned)(p - text + 1));
                return;
            }
            bool ok = true;
            for (const char *s = seq; *s != '\0'; s++)
                ok = ok && put_key(c, (uint8_t)*s);
            if (strcmp(seq, "\x1b") == 0)
                ok = ok && put_key(c, 0x00u);
            if (!ok) {
                set_error(c, "keys: text too long");
                return;
            }
            p += n;
        } else {
            if (!put_key(c, (uint8_t)*p)) {
                set_error(c, "keys: text too long");
                return;
            }
            p++;
        }
    }
    if (!put_key(c, 0x00u)) {
        set_error(c, "keys: text too long");
        return;
    }
    c->kind = RU_CDC_KEYS;
}

void ru_cdc_cmd_parse(const char *line, ru_cdc_cmd_t *c)
{
    c->kind = RU_CDC_EMPTY;
    c->nkeys = 0u;
    c->msg[0] = '\0';
    while (*line == ' ')
        line++;
    const char *w = line;
    size_t n = 0;
    while (w[n] != '\0' && w[n] != ' ')
        n++;
    if (n == 0u)
        return;
    if (word_is(w, n, "keys")) {
        parse_keys(c, w[n] == ' ' ? w + n + 1 : w + n);
        return;
    }
    const char *rest = w + n;
    while (*rest == ' ')
        rest++;
    static const struct {
        const char *word;
        ru_cdc_kind_t kind;
    } words[] = {{"screen", RU_CDC_SCREEN}, {"reset", RU_CDC_RESET}, {"setup", RU_CDC_SETUP},
                 {"rtc", RU_CDC_RTC},       {"help", RU_CDC_HELP},     {"?", RU_CDC_HELP}};
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) {
        if (word_is(w, n, words[i].word)) {
            if (*rest != '\0') {
                c->kind = RU_CDC_ERROR;
                snprintf(c->msg, sizeof c->msg, "RP2ATU: %s takes no arguments", words[i].word);
                return;
            }
            c->kind = words[i].kind;
            return;
        }
    }
    c->kind = RU_CDC_ERROR;
    snprintf(c->msg, sizeof c->msg, "RP2ATU: unknown command \"%.*s\" (help lists the commands)",
             (int)(n > 32u ? 32u : n), w);
}

static const char *const help[] = {
    "RP2ATU: commands (end each with CR or LF):",
    "RP2ATU:   screen       the 80x25 text screen between \"screen begin\" / \"screen end\" lines",
    "RP2ATU:   reset        restart the machine (as Ctrl+] b: C:/B: saved first)",
    "RP2ATU:   setup        restart into the BIOS setup (as Ctrl+] s)",
    "RP2ATU:   rtc          the battery clock (DS3231): a pending set written, read again, counters",
    "RP2ATU:   keys <text>  type text; key names {ENTER} {ESC} {TAB} {BKSP} {UP} {DOWN} {LEFT} {RIGHT}",
    "RP2ATU:                {HOME} {END} {PGUP} {PGDN} {INS} {DEL} {F1}..{F12}; xterm modifiers",
    "RP2ATU:                {SHIFT+UP} {CTRL+F5} {CTRL+ALT+DEL} {ALT+x} (SHIFT+ CTRL+ ALT+)",
    "RP2ATU:   help         this list",
};

const char *ru_cdc_help_line(unsigned i)
{
    return i < sizeof help / sizeof help[0] ? help[i] : NULL;
}

void ru_cdc_screen_begin(const ru_text_snap_t *s, char *out, size_t cap)
{
    if (s->cur_visible)
        snprintf(out, cap, "RP2ATU: screen begin 80x25 cursor row %u col %u", (unsigned)s->cur_row,
                 (unsigned)s->cur_col);
    else
        snprintf(out, cap, "RP2ATU: screen begin 80x25 cursor hidden (row %u col %u)", (unsigned)s->cur_row,
                 (unsigned)s->cur_col);
}

unsigned ru_cdc_screen_row(const ru_text_snap_t *s, unsigned row, char *out)
{
    unsigned last = RU_CGA_COLS;
    while (last > 0u && (s->ch[row][last - 1u] == ' ' || s->ch[row][last - 1u] == 0u))
        last--;
    unsigned n = 0;
    for (unsigned c = 0; c < last; c++)
        n += ru_cp437_utf8(s->ch[row][c], out + n);
    return n;
}
