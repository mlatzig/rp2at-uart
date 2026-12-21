/* test/unit/test_term_in.c - terminal byte stream (ASCII, xterm CSI/SS3 sequences) -> set-1 scancode
 * sequences (terminal pass-through). */
#include <string.h>

#include "rp2atu/term_in.h"
#include "test_suites.h"
#include "unity.h"

#define MS 1000u

static uint8_t got[128];
static unsigned got_len;
static term_in_t t;

static void sink(void *ctx, uint8_t code)
{
    TEST_ASSERT_TRUE(ctx == &got_len);
    TEST_ASSERT_TRUE(got_len < sizeof got);
    got[got_len++] = code;
}

static void reset(void)
{
    got_len = 0u;
    term_in_init(&t, sink, &got_len);
}

/* All bytes at time 0 (no ESC timeout in between). */
static void feed(const char *s, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        term_in_byte(&t, (uint8_t)s[i], 0u);
}

/* Feeds the input at time 0, then term_in_flush: held modifiers are let go, so every EXPECT sees the complete
 * stream of the input. */
static void expect(const char *in, unsigned n, const uint8_t *codes, unsigned cn)
{
    reset();
    feed(in, n);
    term_in_flush(&t);
    TEST_ASSERT_EQUAL_UINT(cn, got_len);
    if (cn != 0u)
        TEST_ASSERT_EQUAL_HEX8_ARRAY(codes, got, cn);
}

#define EXPECT(in, ...)                                                                                                \
    do {                                                                                                               \
        static const uint8_t codes_[] = {__VA_ARGS__};                                                                 \
        expect(in, sizeof in - 1u, codes_, sizeof codes_);                                                             \
    } while (0)
#define EXPECT_NONE(in) expect(in, sizeof in - 1u, NULL, 0u)

static void test_term_ascii(void)
{
    EXPECT("a", 0x1E, 0x9E);
    EXPECT("A", 0x2A, 0x1E, 0x9E, 0xAA);
    EXPECT("\r", 0x1C, 0x9C);
    EXPECT(" ", 0x39, 0xB9);
    EXPECT("1!", 0x02, 0x82, 0x2A, 0x02, 0x82, 0xAA);
    EXPECT("\\:", 0x2B, 0xAB, 0x2A, 0x27, 0xA7, 0xAA);
    EXPECT("~`", 0x2A, 0x29, 0xA9, 0xAA, 0x29, 0xA9);
    EXPECT("/?", 0x35, 0xB5, 0x2A, 0x35, 0xB5, 0xAA);
    EXPECT("\"", 0x2A, 0x28, 0xA8, 0xAA);
}

static void test_term_control(void)
{
    EXPECT("\x03", 0x1D, 0x2E, 0xAE, 0x9D);   /* Ctrl+C */
    EXPECT("\x01", 0x1D, 0x1E, 0x9E, 0x9D);   /* Ctrl+A */
    EXPECT("\x1A", 0x1D, 0x2C, 0xAC, 0x9D);   /* Ctrl+Z */
    EXPECT("\x08", 0x0E, 0x8E);               /* backspace */
    EXPECT("\x7F", 0x0E, 0x8E);
    EXPECT("\t", 0x0F, 0x8F);
    EXPECT_NONE("\n");                        /* LF ignored */
    EXPECT("\r\n", 0x1C, 0x9C);
    EXPECT_NONE("\x80\xFF\x00");              /* not keys */
}

static void test_term_sequences(void)
{
    EXPECT("\x1b[A", 0xE0, 0x48, 0xE0, 0xC8);
    EXPECT("\x1b[B", 0xE0, 0x50, 0xE0, 0xD0);
    EXPECT("\x1b[C", 0xE0, 0x4D, 0xE0, 0xCD);
    EXPECT("\x1b[D", 0xE0, 0x4B, 0xE0, 0xCB);
    EXPECT("\x1b[H", 0xE0, 0x47, 0xE0, 0xC7);
    EXPECT("\x1b[F", 0xE0, 0x4F, 0xE0, 0xCF);
    EXPECT("\x1b[1~", 0xE0, 0x47, 0xE0, 0xC7);  /* PuTTY home/end */
    EXPECT("\x1b[4~", 0xE0, 0x4F, 0xE0, 0xCF);
    EXPECT("\x1b[2~", 0xE0, 0x52, 0xE0, 0xD2);
    EXPECT("\x1b[3~", 0xE0, 0x53, 0xE0, 0xD3);
    EXPECT("\x1b[5~", 0xE0, 0x49, 0xE0, 0xC9);
    EXPECT("\x1b[6~", 0xE0, 0x51, 0xE0, 0xD1);
    EXPECT("\x1bOP", 0x3B, 0xBB);
    EXPECT("\x1bOQ", 0x3C, 0xBC);
    EXPECT("\x1bOR", 0x3D, 0xBD);
    EXPECT("\x1bOS", 0x3E, 0xBE);
    EXPECT("\x1b[15~", 0x3F, 0xBF);
    EXPECT("\x1b[17~", 0x40, 0xC0);
    EXPECT("\x1b[18~", 0x41, 0xC1);
    EXPECT("\x1b[19~", 0x42, 0xC2);
    EXPECT("\x1b[20~", 0x43, 0xC3);
    EXPECT("\x1b[21~", 0x44, 0xC4);
    EXPECT("\x1b[23~", 0x57, 0xD7);
    EXPECT("\x1b[24~", 0x58, 0xD8);
    EXPECT("\x1b[11~", 0x3B, 0xBB);   /* PuTTY F1-F4 */
    EXPECT("\x1b[12~", 0x3C, 0xBC);
    EXPECT("\x1b[13~", 0x3D, 0xBD);
    EXPECT("\x1b[14~", 0x3E, 0xBE);
    /* a sequence followed by text */
    EXPECT("\x1b[Ax", 0xE0, 0x48, 0xE0, 0xC8, 0x2D, 0xAD);
}

static void test_term_unknown_dropped(void)
{
    EXPECT_NONE("\x1b[99~");
    EXPECT_NONE("\x1b[2A");     /* a letter final takes no first parameter other than 1 (T: 1;m = modifiers) */
    EXPECT_NONE("\x1bOZ");
    EXPECT("\x1b[16~a", 0x1E, 0x9E);
}

static void test_term_lone_esc(void)
{
    reset();
    term_in_byte(&t, 0x1B, 1000u * MS);
    term_in_poll(&t, 1040u * MS);
    TEST_ASSERT_EQUAL_UINT(0u, got_len);        /* still waiting */
    term_in_poll(&t, 1060u * MS);
    TEST_ASSERT_EQUAL_UINT(2u, got_len);
    TEST_ASSERT_EQUAL_HEX8(0x01, got[0]);
    TEST_ASSERT_EQUAL_HEX8(0x81, got[1]);
    term_in_poll(&t, 2000u * MS);
    TEST_ASSERT_EQUAL_UINT(2u, got_len);        /* only once */

    /* ESC + "[" within 50 ms: no Esc key, the sequence goes on (the timeout counts from the last byte) */
    reset();
    term_in_byte(&t, 0x1B, 0u);
    term_in_byte(&t, '[', 40u * MS);
    term_in_poll(&t, 80u * MS);
    TEST_ASSERT_EQUAL_UINT(0u, got_len);
    term_in_byte(&t, 'A', 85u * MS);
    TEST_ASSERT_EQUAL_UINT(4u, got_len);
    TEST_ASSERT_EQUAL_HEX8(0x48, got[1]);

    /* a byte arriving after the timeout without a poll in between: Esc first, then the byte as text */
    reset();
    term_in_byte(&t, 0x1B, 0u);
    term_in_byte(&t, '[', 60u * MS);
    static const uint8_t esc_bracket[] = {0x01, 0x81, 0x1A, 0x9A};
    TEST_ASSERT_EQUAL_UINT(4u, got_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(esc_bracket, got, 4u);

    /* ESC ESC: the first is an Esc key at once, the second waits */
    reset();
    term_in_byte(&t, 0x1B, 0u);
    term_in_byte(&t, 0x1B, 1u * MS);
    TEST_ASSERT_EQUAL_UINT(2u, got_len);
    term_in_poll(&t, 60u * MS);
    TEST_ASSERT_EQUAL_UINT(4u, got_len);

    /* ESC + control byte within the timeout: Esc, then the byte as usual */
    reset();
    term_in_byte(&t, 0x1B, 0u);
    term_in_byte(&t, '\r', 1u * MS);
    static const uint8_t esc_x[] = {0x01, 0x81, 0x1C, 0x9C};
    TEST_ASSERT_EQUAL_UINT(4u, got_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(esc_x, got, 4u);

    /* an incomplete CSI sequence is dropped after the timeout */
    reset();
    term_in_byte(&t, 0x1B, 0u);
    term_in_byte(&t, '[', 1u * MS);
    term_in_byte(&t, '1', 2u * MS);
    term_in_poll(&t, 100u * MS);
    TEST_ASSERT_EQUAL_UINT(0u, got_len);
    term_in_byte(&t, 'a', 110u * MS);
    TEST_ASSERT_EQUAL_UINT(2u, got_len);
    TEST_ASSERT_EQUAL_HEX8(0x1E, got[0]);
}

static void test_term_flush(void)
{
    /* a pending lone ESC becomes the Esc key at once, without waiting for the timeout */
    reset();
    term_in_byte(&t, 0x1B, 0u);
    term_in_flush(&t);
    static const uint8_t esc[] = {0x01, 0x81};
    TEST_ASSERT_EQUAL_UINT(2u, got_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(esc, got, 2u);
    term_in_poll(&t, 1000u * MS); /* only once */
    TEST_ASSERT_EQUAL_UINT(2u, got_len);
    term_in_byte(&t, '[', 1u * MS); /* back in the normal state: "[" is text */
    TEST_ASSERT_EQUAL_UINT(4u, got_len);
    TEST_ASSERT_EQUAL_HEX8(0x1A, got[2]);

    /* unfinished CSI and SS3 sequences are dropped; the next byte is plain text */
    reset();
    feed("\x1b[1", 3u);
    term_in_flush(&t);
    TEST_ASSERT_EQUAL_UINT(0u, got_len);
    feed("A", 1u);
    static const uint8_t shift_a[] = {0x2A, 0x1E, 0x9E, 0xAA};
    TEST_ASSERT_EQUAL_UINT(4u, got_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(shift_a, got, 4u);
    reset();
    feed("\x1bO", 2u);
    term_in_flush(&t);
    TEST_ASSERT_EQUAL_UINT(0u, got_len);
    feed("P", 1u);
    static const uint8_t shift_p[] = {0x2A, 0x19, 0x99, 0xAA};
    TEST_ASSERT_EQUAL_UINT(4u, got_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(shift_p, got, 4u);

    /* nothing pending: no effect */
    reset();
    term_in_flush(&t);
    TEST_ASSERT_EQUAL_UINT(0u, got_len);
}

/* Ctrl+\, Ctrl+^, Ctrl+_ (and 00h stays dropped) */
static void test_ctrl_punctuation(void)
{
    reset();
    feed("\x1c", 1u);
    static const uint8_t bs[] = {0x1D, 0x2B, 0xAB, 0x9D};
    TEST_ASSERT_EQUAL_UINT(4u, got_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(bs, got, 4u);
    reset();
    feed("\x1e", 1u);
    static const uint8_t caret[] = {0x1D, 0x07, 0x87, 0x9D};
    TEST_ASSERT_EQUAL_UINT(4u, got_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(caret, got, 4u);
    reset();
    feed("\x1f", 1u);
    static const uint8_t under[] = {0x1D, 0x0C, 0x8C, 0x9D};
    TEST_ASSERT_EQUAL_UINT(4u, got_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(under, got, 4u);
    reset();
    feed("\x00", 1u);
    TEST_ASSERT_EQUAL_UINT(0u, got_len);
}

/* term_in_reset: everything pending is discarded without a key (a new client) */
static void test_term_reset(void)
{
    reset();
    term_in_byte(&t, 0x1B, 0u); /* lone ESC pending */
    term_in_reset(&t);
    TEST_ASSERT_EQUAL_UINT(0u, got_len);
    term_in_poll(&t, 1000u * MS);
    TEST_ASSERT_EQUAL_UINT(0u, got_len); /* no Esc key later either */
    feed("\x1b[1", 3u);
    term_in_reset(&t);
    feed("A", 1u);
    TEST_ASSERT_EQUAL_UINT(4u, got_len); /* plain Shift+A */
    reset();
    feed("\x1d", 1u); /* Ctrl+] prefix pending */
    term_in_reset(&t);
    feed("q", 1u);
    TEST_ASSERT_EQUAL_UINT(2u, got_len); /* 'q' is a key, not a command */
    reset();
    feed("\xC3", 1u); /* half a UTF-8 character */
    term_in_reset(&t);
    feed("a", 1u);
    TEST_ASSERT_EQUAL_UINT(2u, got_len);
}

/* PuTTY key table (U0, "ESC[n~" mode), every row -> scancode sequence */
static void test_putty_table(void)
{
    static const char *const fk[12] = {"\x1b[11~", "\x1b[12~", "\x1b[13~", "\x1b[14~", "\x1b[15~", "\x1b[17~",
                                       "\x1b[18~", "\x1b[19~", "\x1b[20~", "\x1b[21~", "\x1b[23~", "\x1b[24~"};
    static const uint8_t fm[12] = {0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58};
    for (unsigned i = 0; i < 12; i++) {
        reset();
        feed(fk[i], (unsigned)strlen(fk[i]));
        TEST_ASSERT_EQUAL_UINT(2u, got_len);
        TEST_ASSERT_EQUAL_HEX8(fm[i], got[0]);
        TEST_ASSERT_EQUAL_HEX8(fm[i] | 0x80u, got[1]);
    }
    EXPECT("\x1b[A", 0xE0, 0x48, 0xE0, 0xC8);
    EXPECT("\x1b[B", 0xE0, 0x50, 0xE0, 0xD0);
    EXPECT("\x1b[C", 0xE0, 0x4D, 0xE0, 0xCD);
    EXPECT("\x1b[D", 0xE0, 0x4B, 0xE0, 0xCB);
    EXPECT("\x1b[1~", 0xE0, 0x47, 0xE0, 0xC7);
    EXPECT("\x1b[4~", 0xE0, 0x4F, 0xE0, 0xCF);
    EXPECT("\x1b[5~", 0xE0, 0x49, 0xE0, 0xC9);
    EXPECT("\x1b[6~", 0xE0, 0x51, 0xE0, 0xD1);
    EXPECT("\x1b[2~", 0xE0, 0x52, 0xE0, 0xD2);
    EXPECT("\x1b[3~", 0xE0, 0x53, 0xE0, 0xD3);
    EXPECT("\x7f", 0x0E, 0x8E);
    EXPECT("\t", 0x0F, 0x8F);
    EXPECT("\x1b[Z", 0x2A, 0x0F, 0x8F, 0xAA);
    EXPECT("\x1b[Z" "b", 0x2A, 0x0F, 0x8F, 0xAA, 0x30, 0xB0);
    EXPECT("\x1bOC", 0x1D, 0xE0, 0x4D, 0xE0, 0xCD, 0x9D);
    EXPECT("\x1bOD", 0x1D, 0xE0, 0x4B, 0xE0, 0xCB, 0x9D);
    EXPECT("\x1bOA", 0x1D, 0xE0, 0x48, 0xE0, 0xC8, 0x9D);
    EXPECT("\x1bOB", 0x1D, 0xE0, 0x50, 0xE0, 0xD0, 0x9D);
}

static void test_alt(void)
{
    EXPECT("\x1b" "x", 0x38, 0x2D, 0xAD, 0xB8);
    EXPECT("\x1b" "X", 0x38, 0x2A, 0x2D, 0xAD, 0xAA, 0xB8);
    EXPECT("\x1b" "1", 0x38, 0x02, 0x82, 0xB8);
    EXPECT("\x1b ", 0x38, 0x39, 0xB9, 0xB8);
    EXPECT("\x1b~", 0x38, 0x2A, 0x29, 0xA9, 0xAA, 0xB8);
    /* after the timeout: Esc, then a plain character */
    reset();
    term_in_byte(&t, 0x1B, 0u);
    term_in_byte(&t, 'x', 60u * MS);
    static const uint8_t late[] = {0x01, 0x81, 0x2D, 0xAD};
    TEST_ASSERT_EQUAL_UINT(4u, got_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(late, got, 4u);
    /* ESC + control byte = Esc then the byte */
    EXPECT("\x1b\r", 0x01, 0x81, 0x1C, 0x9C);
}

static char cmd_log[16];
static unsigned cmd_n;
static void cmd_cb(void *ctx, char c)
{
    TEST_ASSERT_TRUE(ctx == &cmd_n);
    if (cmd_n < sizeof cmd_log)
        cmd_log[cmd_n++] = c;
}

static void test_ctrl_bracket(void)
{
    reset();
    cmd_n = 0u;
    term_in_set_cmd(&t, cmd_cb, &cmd_n);
    feed("\x1d" "r\x1d" "b\x1d" "q\x1d" "s", 8u);
    TEST_ASSERT_EQUAL_UINT(4u, cmd_n);
    TEST_ASSERT_EQUAL_CHAR('r', cmd_log[0]);
    TEST_ASSERT_EQUAL_CHAR('b', cmd_log[1]);
    TEST_ASSERT_EQUAL_CHAR('q', cmd_log[2]);
    TEST_ASSERT_EQUAL_CHAR('s', cmd_log[3]); /* restart into the setup */
    TEST_ASSERT_EQUAL_UINT(0u, got_len);
    cmd_n = 3u;
    /* Ctrl+] twice: a real Ctrl+] to the guest */
    feed("\x1d\x1d", 2u);
    static const uint8_t cb[] = {0x1D, 0x1B, 0x9B, 0x9D};
    TEST_ASSERT_EQUAL_UINT(4u, got_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(cb, got, 4u);
    TEST_ASSERT_EQUAL_UINT(3u, cmd_n);
    /* any other byte: both ignored; no timeout in the command state */
    reset();
    cmd_n = 0u;
    term_in_set_cmd(&t, cmd_cb, &cmd_n);
    feed("\x1d" "x", 2u);
    TEST_ASSERT_EQUAL_UINT(0u, got_len);
    TEST_ASSERT_EQUAL_UINT(0u, cmd_n);
    term_in_byte(&t, 0x1D, 0u);
    term_in_poll(&t, 1000u * MS);
    term_in_byte(&t, 'r', 1001u * MS);
    TEST_ASSERT_EQUAL_UINT(0u, got_len);
    TEST_ASSERT_EQUAL_UINT(1u, cmd_n);
    feed("a", 1u);
    TEST_ASSERT_EQUAL_UINT(2u, got_len);
    /* no callback: r/b/q ignored */
    reset();
    feed("\x1d" "r\x1d" "q", 4u);
    TEST_ASSERT_EQUAL_UINT(0u, got_len);
}

static void test_utf8_alt_keypad(void)
{
    /* ae (84h = 132) */
    EXPECT("\xc3\xa4", 0x38, 0x4F, 0xCF, 0x51, 0xD1, 0x50, 0xD0, 0xB8);
    /* sharp s (E1h = 225) */
    EXPECT("\xc3\x9f", 0x38, 0x50, 0xD0, 0x50, 0xD0, 0x4C, 0xCC, 0xB8);
    /* A-umlaut (8Eh = 142) */
    EXPECT("\xc3\x84", 0x38, 0x4F, 0xCF, 0x4B, 0xCB, 0x50, 0xD0, 0xB8);
    /* 3-byte: box drawing U+2500 = C4h = 196 */
    EXPECT("\xe2\x94\x80", 0x38, 0x4F, 0xCF, 0x49, 0xC9, 0x4D, 0xCD, 0xB8);
    /* 3-byte: U+263A = glyph code 01h */
    EXPECT("\xe2\x98\xba", 0x38, 0x4F, 0xCF, 0xB8);
    /* mixed with ASCII */
    EXPECT("a\xc3\xa4" "b", 0x1E, 0x9E, 0x38, 0x4F, 0xCF, 0x51, 0xD1, 0x50, 0xD0, 0xB8, 0x30, 0xB0);
    /* no CP437 code: dropped (euro sign, 4-byte emoji) */
    EXPECT_NONE("\xe2\x82\xac");
    EXPECT_NONE("\xf0\x9f\x98\x80");
    /* invalid: stray continuation, invalid leads, overlong */
    EXPECT_NONE("\xa4");
    EXPECT_NONE("\xff");
    EXPECT_NONE("\xc0\xa4");
    EXPECT_NONE("\xc1\xbf");
    EXPECT_NONE("\xe0\x80\xaf");
    EXPECT_NONE("\xf8\x88\x80\x80\x80");
    /* an invalid byte does not disturb the next character */
    EXPECT("\xa4" "a", 0x1E, 0x9E);
    /* interrupted by ASCII, ESC, a control byte: the partial sequence is dropped, the byte counts */
    EXPECT("\xc3" "a", 0x1E, 0x9E);
    EXPECT("\xe2\x94\r", 0x1C, 0x9C);
    reset();
    feed("\xc3\x1b", 2u);
    term_in_poll(&t, 60u * MS);
    static const uint8_t esc[] = {0x01, 0x81};
    TEST_ASSERT_EQUAL_UINT(2u, got_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(esc, got, 2u);
    feed("\xa4", 1u); /* the continuation byte alone is invalid now */
    TEST_ASSERT_EQUAL_UINT(2u, got_len);
    /* flush drops a partial sequence */
    reset();
    feed("\xc3", 1u);
    term_in_flush(&t);
    feed("\xa4", 1u);
    TEST_ASSERT_EQUAL_UINT(0u, got_len);
}

static void test_term_state_robustness(void)
{
    /* SS3 does not swallow ESC or control bytes */
    EXPECT("\x1b" "O\r", 0x1C, 0x9C);
    EXPECT("\x1b" "O\x1b" "[A", 0xE0, 0x48, 0xE0, 0xC8);
    /* over-long CSI (20 digits): nothing, the next byte is normal */
    EXPECT("\x1b[12345678901234567890~a", 0x1E, 0x9E);
    /* ESC O, then the timeout: dropped */
    reset();
    term_in_byte(&t, 0x1B, 0u);
    term_in_byte(&t, 'O', 1u * MS);
    term_in_poll(&t, 100u * MS);
    TEST_ASSERT_EQUAL_UINT(0u, got_len);
    term_in_byte(&t, 'a', 110u * MS);
    TEST_ASSERT_EQUAL_UINT(2u, got_len);
    TEST_ASSERT_EQUAL_HEX8(0x1E, got[0]);
    /* ESC inside a CSI: the new sequence wins */
    EXPECT("\x1b[1\x1b[A", 0xE0, 0x48, 0xE0, 0xC8);
    /* ESC then 1Dh: Esc key, then the command prefix */
    reset();
    cmd_n = 0u;
    term_in_set_cmd(&t, cmd_cb, &cmd_n);
    feed("\x1b\x1d" "r", 3u);
    static const uint8_t esc[] = {0x01, 0x81};
    TEST_ASSERT_EQUAL_UINT(2u, got_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(esc, got, 2u);
    TEST_ASSERT_EQUAL_UINT(1u, cmd_n);
    TEST_ASSERT_EQUAL_CHAR('r', cmd_log[0]);
}

/* ---- phase T: xterm-style sequences with modifiers, held modifiers ---- */

/* xterm modifier parameter m = 1 + bits (1 Shift, 2 Alt, 4 Ctrl); presses Ctrl, Alt, Shift, releases in reverse */
static void test_xterm_arrows_home_end(void)
{
    EXPECT("\x1b[1;2A", 0x2A, 0xE0, 0x48, 0xE0, 0xC8, 0xAA);
    EXPECT("\x1b[1;3B", 0x38, 0xE0, 0x50, 0xE0, 0xD0, 0xB8);
    EXPECT("\x1b[1;4C", 0x38, 0x2A, 0xE0, 0x4D, 0xE0, 0xCD, 0xAA, 0xB8);
    EXPECT("\x1b[1;5D", 0x1D, 0xE0, 0x4B, 0xE0, 0xCB, 0x9D);
    EXPECT("\x1b[1;6A", 0x1D, 0x2A, 0xE0, 0x48, 0xE0, 0xC8, 0xAA, 0x9D);
    EXPECT("\x1b[1;7B", 0x1D, 0x38, 0xE0, 0x50, 0xE0, 0xD0, 0xB8, 0x9D);
    EXPECT("\x1b[1;8C", 0x1D, 0x38, 0x2A, 0xE0, 0x4D, 0xE0, 0xCD, 0xAA, 0xB8, 0x9D);
    EXPECT("\x1b[1;2H", 0x2A, 0xE0, 0x47, 0xE0, 0xC7, 0xAA);
    EXPECT("\x1b[1;5F", 0x1D, 0xE0, 0x4F, 0xE0, 0xCF, 0x9D);
    /* m = 1, a missing m, a lone parameter 1, m = 0: no modifier */
    EXPECT("\x1b[1;1A", 0xE0, 0x48, 0xE0, 0xC8);
    EXPECT("\x1b[1A", 0xE0, 0x48, 0xE0, 0xC8);
    EXPECT("\x1b[1;A", 0xE0, 0x48, 0xE0, 0xC8);
    EXPECT("\x1b[1;0A", 0xE0, 0x48, 0xE0, 0xC8);
    /* m > 8 (meta bits of some terminals): (m - 1) & 7 */
    EXPECT("\x1b[1;9A", 0xE0, 0x48, 0xE0, 0xC8);
    EXPECT("\x1b[1;10A", 0x2A, 0xE0, 0x48, 0xE0, 0xC8, 0xAA);
    EXPECT("\x1b[1;13D", 0x1D, 0xE0, 0x4B, 0xE0, 0xCB, 0x9D);
    EXPECT("\x1b[1;16C", 0x1D, 0x38, 0x2A, 0xE0, 0x4D, 0xE0, 0xCD, 0xAA, 0xB8, 0x9D);
    /* keypad 5 (xterm "Begin") */
    EXPECT("\x1b[E", 0x4C, 0xCC);
    EXPECT("\x1b[1;2E", 0x2A, 0x4C, 0xCC, 0xAA);
    EXPECT("\x1b[1;5E", 0x1D, 0x4C, 0xCC, 0x9D);
}

static void test_xterm_tilde_keys(void)
{
    EXPECT("\x1b[1;2~", 0x2A, 0xE0, 0x47, 0xE0, 0xC7, 0xAA);
    EXPECT("\x1b[2;2~", 0x2A, 0xE0, 0x52, 0xE0, 0xD2, 0xAA);
    EXPECT("\x1b[3;5~", 0x1D, 0xE0, 0x53, 0xE0, 0xD3, 0x9D);
    EXPECT("\x1b[3;7~", 0x1D, 0x38, 0xE0, 0x53, 0xE0, 0xD3, 0xB8, 0x9D); /* Ctrl+Alt+Del */
    EXPECT("\x1b[4;2~", 0x2A, 0xE0, 0x4F, 0xE0, 0xCF, 0xAA);
    EXPECT("\x1b[5;5~", 0x1D, 0xE0, 0x49, 0xE0, 0xC9, 0x9D);
    EXPECT("\x1b[6;3~", 0x38, 0xE0, 0x51, 0xE0, 0xD1, 0xB8);
    EXPECT("\x1b[3;1~", 0xE0, 0x53, 0xE0, 0xD3);
    /* function keys, every number with a modifier */
    static const char *const fk[12] = {"11", "12", "13", "14", "15", "17", "18", "19", "20", "21", "23", "24"};
    static const uint8_t fm[12] = {0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58};
    for (unsigned i = 0; i < 12; i++) {
        char in[16];
        strcpy(in, "\x1b[");
        strcat(in, fk[i]);
        strcat(in, ";2~");
        const uint8_t want[4] = {0x2A, fm[i], (uint8_t)(fm[i] | 0x80u), 0xAA};
        expect(in, (unsigned)strlen(in), want, 4u);
        strcpy(in, "\x1b[");
        strcat(in, fk[i]);
        strcat(in, ";5~");
        const uint8_t want_c[4] = {0x1D, fm[i], (uint8_t)(fm[i] | 0x80u), 0x9D};
        expect(in, (unsigned)strlen(in), want_c, 4u);
    }
    /* F1-F4 as xterm sends them with modifiers: CSI 1 ; m P-S */
    EXPECT("\x1b[1;2P", 0x2A, 0x3B, 0xBB, 0xAA);
    EXPECT("\x1b[1;3Q", 0x38, 0x3C, 0xBC, 0xB8);
    EXPECT("\x1b[1;5R", 0x1D, 0x3D, 0xBD, 0x9D);
    EXPECT("\x1b[1;6S", 0x1D, 0x2A, 0x3E, 0xBE, 0xAA, 0x9D);
    EXPECT("\x1b[1;1P", 0x3B, 0xBB);
}

static void test_xterm_dropped(void)
{
    EXPECT_NONE("\x1b[?1h");           /* private parameters */
    EXPECT_NONE("\x1b[<0;1;1M");       /* SGR mouse report */
    EXPECT_NONE("\x1b[1;2;3A");        /* three parameters */
    EXPECT_NONE("\x1b[3;5;1~");
    EXPECT_NONE("\x1b[P");             /* F1-F4 only as CSI 1 ; m P-S */
    EXPECT_NONE("\x1b[1;2Z");          /* Shift+Tab only without parameters */
    EXPECT_NONE("\x1b[;5~");           /* ~ needs a key number */
    EXPECT_NONE("\x1b[16;2~");
    EXPECT_NONE("\x1b[1 A");           /* intermediate byte */
    EXPECT_NONE("\x1b[1;2x");
    /* the next byte is processed normally */
    EXPECT("\x1b[?1ha", 0x1E, 0x9E);
    EXPECT("\x1b[<0;1;1Ma", 0x1E, 0x9E);
    EXPECT("\x1b[1;2;3Aa", 0x1E, 0x9E);
}

/* held modifiers: Shift+Right x 3 (autorepeat, 33 ms apart): Shift pressed once, held, let go 150 ms after the last byte */
static void test_mod_hold_repeat(void)
{
    reset();
    for (unsigned i = 0; i < 3u; i++) {
        const char *s = "\x1b[1;2C";
        for (unsigned j = 0; j < 6u; j++)
            term_in_byte(&t, (uint8_t)s[j], (uint64_t)(i * 33u) * MS + j);
        term_in_poll(&t, (uint64_t)(i * 33u + 20u) * MS);
    }
    static const uint8_t held[] = {0x2A, 0xE0, 0x4D, 0xE0, 0xCD, 0xE0, 0x4D, 0xE0, 0xCD, 0xE0, 0x4D, 0xE0, 0xCD};
    TEST_ASSERT_EQUAL_UINT(sizeof held, got_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(held, got, sizeof held);
    term_in_poll(&t, 66u * MS + 5u + TERM_IN_MOD_RELEASE_US - 1u); /* last byte at 66 ms + 5 us */
    TEST_ASSERT_EQUAL_UINT(sizeof held, got_len);
    term_in_poll(&t, 66u * MS + 5u + TERM_IN_MOD_RELEASE_US);
    TEST_ASSERT_EQUAL_UINT(sizeof held + 1u, got_len);
    TEST_ASSERT_EQUAL_HEX8(0xAA, got[sizeof held]);
    term_in_poll(&t, 10000u * MS); /* only once */
    TEST_ASSERT_EQUAL_UINT(sizeof held + 1u, got_len);
    TEST_ASSERT_EQUAL_UINT(150000u, TERM_IN_MOD_RELEASE_US);
}

/* held modifiers: a different modifier set changes only the difference; plain keys let go first */
static void test_mod_hold_change(void)
{
    /* Shift -> Ctrl+Shift: only Ctrl added */
    EXPECT("\x1b[1;2C\x1b[1;6C", 0x2A, 0xE0, 0x4D, 0xE0, 0xCD, 0x1D, 0xE0, 0x4D, 0xE0, 0xCD, 0xAA, 0x9D);
    /* Ctrl+Shift -> Shift: only Ctrl let go */
    EXPECT("\x1b[1;6C\x1b[1;2C", 0x1D, 0x2A, 0xE0, 0x4D, 0xE0, 0xCD, 0x9D, 0xE0, 0x4D, 0xE0, 0xCD, 0xAA);
    /* Shift -> Ctrl: Shift let go, then Ctrl */
    EXPECT("\x1b[1;2C\x1b[1;5C", 0x2A, 0xE0, 0x4D, 0xE0, 0xCD, 0xAA, 0x1D, 0xE0, 0x4D, 0xE0, 0xCD, 0x9D);
    /* a plain arrow after held Shift: Shift let go first */
    EXPECT("\x1b[1;2C\x1b[C", 0x2A, 0xE0, 0x4D, 0xE0, 0xCD, 0xAA, 0xE0, 0x4D, 0xE0, 0xCD);
    /* a plain character: let go first, then the character as usual (its own Shift) */
    EXPECT("\x1b[1;2C" "a", 0x2A, 0xE0, 0x4D, 0xE0, 0xCD, 0xAA, 0x1E, 0x9E);
    EXPECT("\x1b[1;2C" "A", 0x2A, 0xE0, 0x4D, 0xE0, 0xCD, 0xAA, 0x2A, 0x1E, 0x9E, 0xAA);
    /* control bytes: Enter, Ctrl+letter */
    EXPECT("\x1b[1;5C\r", 0x1D, 0xE0, 0x4D, 0xE0, 0xCD, 0x9D, 0x1C, 0x9C);
    EXPECT("\x1b[1;5C\x03", 0x1D, 0xE0, 0x4D, 0xE0, 0xCD, 0x9D, 0x1D, 0x2E, 0xAE, 0x9D);
    /* ESC + character (Alt+x) after held Ctrl: let go, then Alt+x as before */
    EXPECT("\x1b[1;5C\x1bx", 0x1D, 0xE0, 0x4D, 0xE0, 0xCD, 0x9D, 0x38, 0x2D, 0xAD, 0xB8);
    /* UTF-8 after held Shift: let go, then the Alt+keypad entry */
    EXPECT("\x1b[1;2C\xc3\xa4", 0x2A, 0xE0, 0x4D, 0xE0, 0xCD, 0xAA, 0x38, 0x4F, 0xCF, 0x51, 0xD1, 0x50, 0xD0, 0xB8);
    /* an unknown sequence in between does not let go */
    EXPECT("\x1b[1;2C\x1b[99~\x1b[1;2D", 0x2A, 0xE0, 0x4D, 0xE0, 0xCD, 0xE0, 0x4B, 0xE0, 0xCB, 0xAA);
    /* Ctrl+] prefix: let go */
    EXPECT("\x1b[1;2C\x1d\x1d", 0x2A, 0xE0, 0x4D, 0xE0, 0xCD, 0xAA, 0x1D, 0x1B, 0x9B, 0x9D);
}

/* PuTTY's ESC O A-D (Ctrl+arrows) and ESC [ Z (Shift+Tab) hold their modifier as well */
static void test_mod_hold_putty(void)
{
    reset();
    feed("\x1bOC\x1bOC", 6u);
    static const uint8_t cc[] = {0x1D, 0xE0, 0x4D, 0xE0, 0xCD, 0xE0, 0x4D, 0xE0, 0xCD};
    TEST_ASSERT_EQUAL_UINT(sizeof cc, got_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(cc, got, sizeof cc);
    term_in_poll(&t, TERM_IN_MOD_RELEASE_US);
    TEST_ASSERT_EQUAL_UINT(sizeof cc + 1u, got_len);
    TEST_ASSERT_EQUAL_HEX8(0x9D, got[sizeof cc]);
    /* the xterm form of the same key continues the hold */
    EXPECT("\x1bOC\x1b[1;5C", 0x1D, 0xE0, 0x4D, 0xE0, 0xCD, 0xE0, 0x4D, 0xE0, 0xCD, 0x9D);
    EXPECT("\x1b[Z\x1b[Z", 0x2A, 0x0F, 0x8F, 0x0F, 0x8F, 0xAA);
    /* unmodified PuTTY keys after a held modifier: let go first */
    EXPECT("\x1bOC\x1bOP", 0x1D, 0xE0, 0x4D, 0xE0, 0xCD, 0x9D, 0x3B, 0xBB);
    EXPECT("\x1bOC\x1b[3~", 0x1D, 0xE0, 0x4D, 0xE0, 0xCD, 0x9D, 0xE0, 0x53, 0xE0, 0xD3);
}

/* release on the timeouts, flush and reset */
static void test_mod_hold_release(void)
{
    /* a lone ESC after held Shift: on the ESC timeout Shift is let go, then the Esc key */
    reset();
    feed("\x1b[1;2C\x1b", 7u);
    TEST_ASSERT_EQUAL_UINT(5u, got_len);
    term_in_poll(&t, 50u * MS);
    static const uint8_t esc[] = {0xAA, 0x01, 0x81};
    TEST_ASSERT_EQUAL_UINT(8u, got_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(esc, got + 5, 3u);
    /* an unfinished sequence dropped on the ESC timeout keeps the hold until the modifier timeout */
    reset();
    feed("\x1b[1;2C\x1b[1;2", 11u);
    term_in_poll(&t, 60u * MS);
    TEST_ASSERT_EQUAL_UINT(5u, got_len);
    term_in_poll(&t, TERM_IN_MOD_RELEASE_US);
    TEST_ASSERT_EQUAL_UINT(6u, got_len);
    TEST_ASSERT_EQUAL_HEX8(0xAA, got[5]);
    /* the modifier timeout counts from the last byte, also a byte of an unfinished sequence */
    reset();
    feed("\x1b[1;2C", 6u);
    term_in_byte(&t, 0x1B, 130u * MS);
    term_in_byte(&t, '[', 140u * MS);
    term_in_poll(&t, 155u * MS);
    TEST_ASSERT_EQUAL_UINT(5u, got_len); /* 155 ms after the key, but 15 ms after the last byte */
    term_in_byte(&t, '1', 156u * MS);
    term_in_byte(&t, ';', 157u * MS);
    term_in_byte(&t, '2', 158u * MS);
    term_in_byte(&t, 'D', 160u * MS);
    term_in_poll(&t, 160u * MS + TERM_IN_MOD_RELEASE_US - 1u);
    TEST_ASSERT_EQUAL_UINT(9u, got_len);
    term_in_poll(&t, 160u * MS + TERM_IN_MOD_RELEASE_US);
    TEST_ASSERT_EQUAL_UINT(10u, got_len);
    TEST_ASSERT_EQUAL_HEX8(0xAA, got[9]);
    /* a byte arriving after the modifier timeout without a poll: let go first */
    reset();
    feed("\x1b[1;2C", 6u);
    term_in_byte(&t, 0x1B, 200u * MS);
    TEST_ASSERT_EQUAL_UINT(6u, got_len);
    TEST_ASSERT_EQUAL_HEX8(0xAA, got[5]);
    /* flush: let go (and a pending ESC after it) */
    reset();
    feed("\x1b[1;7C\x1b", 7u);
    term_in_flush(&t);
    static const uint8_t fl[] = {0xB8, 0x9D, 0x01, 0x81};
    TEST_ASSERT_EQUAL_UINT(10u, got_len); /* 1D 38 E0 4D E0 CD, then the flush */
    TEST_ASSERT_EQUAL_HEX8_ARRAY(fl, got + 6, 4u);
    term_in_poll(&t, 10000u * MS);
    TEST_ASSERT_EQUAL_UINT(10u, got_len);
    /* reset: let go, discard the rest */
    reset();
    feed("\x1b[1;2C\x1b[1;2", 11u);
    term_in_reset(&t);
    TEST_ASSERT_EQUAL_UINT(6u, got_len);
    TEST_ASSERT_EQUAL_HEX8(0xAA, got[5]);
    term_in_poll(&t, 10000u * MS);
    TEST_ASSERT_EQUAL_UINT(6u, got_len);
    feed("D", 1u);
    TEST_ASSERT_EQUAL_UINT(10u, got_len); /* plain Shift+d */
    /* nothing held: no codes */
    reset();
    term_in_reset(&t);
    term_in_flush(&t);
    term_in_poll(&t, 10000u * MS);
    TEST_ASSERT_EQUAL_UINT(0u, got_len);
}

/* Random bytes (sequence fragments, modifiers, text, control bytes) at random times: no call emits more than
 * TERM_IN_MAX_CODES codes (core 1's key gate keeps 12 slots free), make/break of the modifiers stay balanced, and
 * after a flush no modifier is down. */
static unsigned fz_n;
static int fz_down[3];
static void fz_sink(void *ctx, uint8_t code)
{
    (void)ctx;
    fz_n++;
    static const uint8_t mk[3] = {0x1D, 0x38, 0x2A};
    for (unsigned i = 0; i < 3u; i++) {
        if (code == mk[i]) {
            TEST_ASSERT_EQUAL_INT(0, fz_down[i]);
            fz_down[i] = 1;
        } else if (code == (mk[i] | 0x80u)) {
            TEST_ASSERT_EQUAL_INT(1, fz_down[i]);
            fz_down[i] = 0;
        }
    }
}

static void test_mod_hold_fuzz(void)
{
    static const char *const parts[] = {"\x1b", "[", "O", "1", ";", "2", "3", "5", "6", "7", "8", "~", "A", "C", "H",
                                        "P", "Z", "E", "a", "A", "\r", "\x03", "\x1d", "\xc3", "\xa4", "?", "<",
                                        "\x1b[1;2C", "\x1b[1;8D", "\x1b[3;7~", "\x1bOC", "\x1b[Z", "\x1b[15;6~"};
    term_in_t f;
    unsigned seed = 12345u;
    term_in_init(&f, fz_sink, NULL);
    memset(fz_down, 0, sizeof fz_down);
    uint64_t now = 0u;
    unsigned max = 0u;
    for (unsigned i = 0; i < 20000u; i++) {
        seed = seed * 1103515245u + 12345u;
        const char *p = parts[(seed >> 16) % (sizeof parts / sizeof parts[0])];
        seed = seed * 1103515245u + 12345u;
        now += (seed >> 16) % 4u == 0u ? ((seed >> 18) % 200u) * MS : 10u;
        for (; *p != '\0'; p++) {
            fz_n = 0u;
            term_in_byte(&f, (uint8_t)*p, now);
            if (fz_n > max)
                max = fz_n;
        }
        fz_n = 0u;
        if ((seed >> 20) % 3u == 0u) {
            now += ((seed >> 22) % 4u) * 60u * MS;
            term_in_poll(&f, now);
        }
        if (fz_n > max)
            max = fz_n;
        if (i % 1000u == 999u) {
            term_in_flush(&f);
            TEST_ASSERT_EQUAL_INT(0, fz_down[0] | fz_down[1] | fz_down[2]);
        }
    }
    TEST_ASSERT_TRUE(max <= TERM_IN_MAX_CODES);
    TEST_ASSERT_TRUE(TERM_IN_MAX_CODES <= 12u);
}

void run_term_in_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_term_ascii);
    RUN_TEST(test_term_control);
    RUN_TEST(test_term_sequences);
    RUN_TEST(test_term_unknown_dropped);
    RUN_TEST(test_term_lone_esc);
    RUN_TEST(test_term_flush);
    RUN_TEST(test_putty_table);
    RUN_TEST(test_alt);
    RUN_TEST(test_ctrl_bracket);
    RUN_TEST(test_ctrl_punctuation);
    RUN_TEST(test_term_reset);
    RUN_TEST(test_utf8_alt_keypad);
    RUN_TEST(test_term_state_robustness);
    RUN_TEST(test_xterm_arrows_home_end);
    RUN_TEST(test_xterm_tilde_keys);
    RUN_TEST(test_xterm_dropped);
    RUN_TEST(test_mod_hold_repeat);
    RUN_TEST(test_mod_hold_change);
    RUN_TEST(test_mod_hold_putty);
    RUN_TEST(test_mod_hold_release);
    RUN_TEST(test_mod_hold_fuzz);
}
