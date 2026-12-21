/* test/unit/test_term_keys.c - key names of the terminal input ({F2} -> the bytes PuTTY sends; term_keys.h), shared
 * by the host runner's --keys-at and the USB CDC console's "keys". */
#include <stdio.h>
#include <string.h>

#include "rp2atu/term_in.h"
#include "rp2atu/term_keys.h"
#include "test_suites.h"
#include "unity.h"

static void expect_seq(const char *text, const char *seq, size_t name_len)
{
    size_t n = 99u;
    const char *got = ru_term_key_seq(text, &n);
    TEST_ASSERT_NOT_NULL_MESSAGE(got, text);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(seq, got, text);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(name_len, n, text);
}

static void test_term_keys_names(void)
{
    expect_seq("{ENTER}", "\r", 7u);
    expect_seq("{ESC}", "\x1b", 5u);
    expect_seq("{TAB}", "\t", 5u);
    expect_seq("{BKSP}", "\x7f", 6u);
    expect_seq("{UP}", "\x1b[A", 4u);
    expect_seq("{DOWN}", "\x1b[B", 6u);
    expect_seq("{RIGHT}", "\x1b[C", 7u);
    expect_seq("{LEFT}", "\x1b[D", 6u);
    expect_seq("{HOME}", "\x1b[1~", 6u);
    expect_seq("{INS}", "\x1b[2~", 5u);
    expect_seq("{DEL}", "\x1b[3~", 5u);
    expect_seq("{END}", "\x1b[4~", 5u);
    expect_seq("{PGUP}", "\x1b[5~", 6u);
    expect_seq("{PGDN}", "\x1b[6~", 6u);
    expect_seq("{F1}", "\x1b[11~", 4u);
    expect_seq("{F2}", "\x1b[12~", 4u);
    expect_seq("{F4}", "\x1b[14~", 4u);
    expect_seq("{F5}", "\x1b[15~", 4u);
    expect_seq("{F6}", "\x1b[17~", 4u);
    expect_seq("{F9}", "\x1b[20~", 4u);
    expect_seq("{F10}", "\x1b[21~", 5u);
    expect_seq("{F11}", "\x1b[23~", 5u);
    expect_seq("{F12}", "\x1b[24~", 5u);
    /* case-insensitive, followed by more text */
    expect_seq("{f10}abc", "\x1b[21~", 5u);
    expect_seq("{Enter}{ESC}", "\r", 7u);
}

static void test_term_keys_unknown(void)
{
    size_t n = 7u;
    TEST_ASSERT_NULL(ru_term_key_seq("{F13}", &n));
    TEST_ASSERT_NULL(ru_term_key_seq("{F1", &n));
    TEST_ASSERT_NULL(ru_term_key_seq("{}", &n));
    TEST_ASSERT_NULL(ru_term_key_seq("{RESET}", &n)); /* runner-only names are not in the table */
    TEST_ASSERT_NULL(ru_term_key_seq("ENTER", &n));
    TEST_ASSERT_NULL(ru_term_key_seq("{ENTERX}", &n));
    TEST_ASSERT_EQUAL_UINT(7u, n); /* untouched */
}

/* every sequence of the table is understood by term_in (one key, no leftovers) */
static uint8_t got[32];
static unsigned got_len;
static void sink(void *ctx, uint8_t code)
{
    (void)ctx;
    if (got_len < sizeof got)
        got[got_len++] = code;
}

static void test_term_keys_through_term_in(void)
{
    static const struct {
        const char *name;
        uint8_t make;
        bool ext;
    } k[] = {{"{ENTER}", 0x1C, false}, {"{TAB}", 0x0F, false},  {"{BKSP}", 0x0E, false}, {"{UP}", 0x48, true},
             {"{HOME}", 0x47, true},   {"{PGDN}", 0x51, true},  {"{INS}", 0x52, true},   {"{DEL}", 0x53, true},
             {"{F1}", 0x3B, false},    {"{F10}", 0x44, false},  {"{F12}", 0x58, false}};
    for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++) {
        term_in_t t;
        term_in_init(&t, sink, NULL);
        got_len = 0u;
        size_t n;
        const char *seq = ru_term_key_seq(k[i].name, &n);
        TEST_ASSERT_NOT_NULL(seq);
        for (; *seq != '\0'; seq++)
            term_in_byte(&t, (uint8_t)*seq, 0u);
        term_in_flush(&t);
        if (k[i].ext) {
            const uint8_t want[] = {0xE0, k[i].make, 0xE0, (uint8_t)(k[i].make | 0x80u)};
            TEST_ASSERT_EQUAL_UINT_MESSAGE(4u, got_len, k[i].name);
            TEST_ASSERT_EQUAL_HEX8_ARRAY_MESSAGE(want, got, 4u, k[i].name);
        } else {
            const uint8_t want[] = {k[i].make, (uint8_t)(k[i].make | 0x80u)};
            TEST_ASSERT_EQUAL_UINT_MESSAGE(2u, got_len, k[i].name);
            TEST_ASSERT_EQUAL_HEX8_ARRAY_MESSAGE(want, got, 2u, k[i].name);
        }
    }
}

/* phase T: modifier prefixes -> xterm sequences, every combination */
static void test_term_keys_modifiers_fixed(void)
{
    expect_seq("{SHIFT+UP}", "\x1b[1;2A", 10u);
    expect_seq("{CTRL+F5}", "\x1b[15;5~", 9u);
    expect_seq("{SHIFT+F1}", "\x1b[1;2P", 10u);
    expect_seq("{CTRL+ALT+DEL}", "\x1b[3;7~", 14u);
    expect_seq("{ctrl+right}x", "\x1b[1;5C", 12u);
    expect_seq("{ALT+SHIFT+HOME}", "\x1b[1;4H", 16u);
    expect_seq("{CTRL+END}", "\x1b[1;5F", 10u);
    expect_seq("{CTRL+SHIFT+ALT+PGDN}", "\x1b[6;8~", 21u);
    expect_seq("{ALT+F4}", "\x1b[1;3S", 8u);
    expect_seq("{SHIFT+TAB}", "\x1b[Z", 11u);
    expect_seq("{ALT+x}", "\x1b" "x", 7u);
    expect_seq("{alt+X}", "\x1b" "X", 7u);
    expect_seq("{ALT+1}", "\x1b" "1", 7u);
    expect_seq("{ALT+ }", "\x1b" " ", 7u);
    expect_seq("{ALT+}}", "\x1b" "}", 7u);
    /* without a prefix the PuTTY names are unchanged */
    expect_seq("{DEL}", "\x1b[3~", 5u);
    expect_seq("{F1}", "\x1b[11~", 4u);
}

static void test_term_keys_modifiers_all(void)
{
    static const struct {
        const char *name;
        char letter;
        unsigned num;
    } k[] = {{"UP", 'A', 0},   {"DOWN", 'B', 0}, {"RIGHT", 'C', 0}, {"LEFT", 'D', 0}, {"HOME", 'H', 0},
             {"END", 'F', 0},  {"INS", 0, 2},    {"DEL", 0, 3},    {"PGUP", 0, 5},   {"PGDN", 0, 6},
             {"F1", 'P', 0},   {"F2", 'Q', 0},   {"F3", 'R', 0},   {"F4", 'S', 0},   {"F5", 0, 15},
             {"F6", 0, 17},    {"F7", 0, 18},    {"F8", 0, 19},    {"F9", 0, 20},    {"F10", 0, 21},
             {"F11", 0, 23},   {"F12", 0, 24}};
    static const char *const pre[] = {"SHIFT+", "ALT+", "CTRL+"};
    for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++) {
        for (unsigned mods = 1; mods < 8u; mods++) {
            /* bit 0 Shift, 1 Alt, 2 Ctrl; the prefixes in a rotated order to show that the order is free */
            char text[64] = "{";
            for (unsigned r = 0; r < 3u; r++) {
                unsigned b = (r + i) % 3u;
                if ((mods & (1u << b)) != 0u)
                    strcat(text, pre[b]);
            }
            strcat(text, k[i].name);
            strcat(text, "}");
            char want[24];
            if (k[i].letter != 0)
                snprintf(want, sizeof want, "\x1b[1;%u%c", 1u + mods, k[i].letter);
            else
                snprintf(want, sizeof want, "\x1b[%u;%u~", k[i].num, 1u + mods);
            expect_seq(text, want, strlen(text));
        }
    }
}

static void test_term_keys_modifiers_unknown(void)
{
    static const char *const bad[] = {"{SHIFT+SHIFT+UP}", "{CTRL+CTRL+F1}", "{ALT+ALT+x}", "{FOO+UP}", "{SHIFT+}", "{SHIFT+F13}",
                                      "{CTRL+ENTER}", "{CTRL+ESC}", "{ALT+TAB}", "{CTRL+SHIFT+TAB}", "{SHIFT+x}", "{CTRL+x}",
                                      "{ALT+[}", "{ALT+O}", "{ALT+xy}", "{ALT+SHIFT+x}", "{SHIFT+UP", "{SHIFT UP}", "{SHIFT+RESET}",
                                      "{ALT+\x01}"};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        size_t n = 7u;
        TEST_ASSERT_NULL_MESSAGE(ru_term_key_seq(bad[i], &n), bad[i]);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(7u, n, bad[i]);
    }
}

/* the modified sequences are understood by term_in as the key with its modifiers held (one key, then flush lets go) */
static void test_term_keys_modifiers_through_term_in(void)
{
    static const struct {
        const char *name;
        uint8_t want[12];
        unsigned n;
    } c[] = {
        {"{SHIFT+RIGHT}", {0x2A, 0xE0, 0x4D, 0xE0, 0xCD, 0xAA}, 6u},
        {"{CTRL+HOME}", {0x1D, 0xE0, 0x47, 0xE0, 0xC7, 0x9D}, 6u},
        {"{ALT+F4}", {0x38, 0x3E, 0xBE, 0xB8}, 4u},
        {"{SHIFT+F1}", {0x2A, 0x3B, 0xBB, 0xAA}, 4u},
    };
    for (unsigned i = 0; i < sizeof c / sizeof c[0]; i++) {
        term_in_t t;
        term_in_init(&t, sink, NULL);
        got_len = 0u;
        size_t n;
        for (const char *q = ru_term_key_seq(c[i].name, &n); *q != '\0'; q++)
            term_in_byte(&t, (uint8_t)*q, 0u);
        term_in_flush(&t);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(c[i].n, got_len, c[i].name);
        TEST_ASSERT_EQUAL_HEX8_ARRAY_MESSAGE(c[i].want, got, c[i].n, c[i].name);
    }
}

void run_term_keys_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_term_keys_names);
    RUN_TEST(test_term_keys_unknown);
    RUN_TEST(test_term_keys_through_term_in);
    RUN_TEST(test_term_keys_modifiers_fixed);
    RUN_TEST(test_term_keys_modifiers_all);
    RUN_TEST(test_term_keys_modifiers_unknown);
    RUN_TEST(test_term_keys_modifiers_through_term_in);
}
