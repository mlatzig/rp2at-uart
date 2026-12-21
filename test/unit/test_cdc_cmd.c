/* test/unit/test_cdc_cmd.c - the USB CDC command console's pure part (cdc_cmd.h): line assembly, command parsing, the
 * "keys" text -> terminal bytes, the screen lines. */
#include <string.h>

#include "rp2atu/cdc_cmd.h"
#include "test_suites.h"
#include "unity.h"

static ru_cdc_line_t line;

/* feeds text; returns the result of the last byte */
static ru_cdc_line_res_t feed(const char *text)
{
    ru_cdc_line_res_t r = RU_CDC_LINE_MORE;
    for (const char *p = text; *p != '\0'; p++)
        r = ru_cdc_line_byte(&line, (uint8_t)*p);
    return r;
}

static void test_cdc_line_cr_lf(void)
{
    ru_cdc_line_init(&line);
    TEST_ASSERT_EQUAL_INT(RU_CDC_LINE_MORE, feed("scre"));
    TEST_ASSERT_EQUAL_INT(RU_CDC_LINE_READY, feed("en\r"));
    TEST_ASSERT_EQUAL_STRING("screen", line.buf);
    /* CR LF: the LF ends an empty line - ignored */
    TEST_ASSERT_EQUAL_INT(RU_CDC_LINE_MORE, feed("\n"));
    TEST_ASSERT_EQUAL_INT(RU_CDC_LINE_READY, feed("help\n"));
    TEST_ASSERT_EQUAL_STRING("help", line.buf);
    TEST_ASSERT_EQUAL_INT(RU_CDC_LINE_MORE, feed("\r\n\r\n"));
}

static void test_cdc_line_ignores_other_bytes(void)
{
    ru_cdc_line_init(&line);
    TEST_ASSERT_EQUAL_INT(RU_CDC_LINE_READY, feed("re\x1b\x01s\x7f\xc3\xa4" "et\t\r"));
    TEST_ASSERT_EQUAL_STRING("reset", line.buf);
}

static void test_cdc_line_too_long(void)
{
    ru_cdc_line_init(&line);
    for (unsigned i = 0; i < RU_CDC_LINE_MAX; i++)
        TEST_ASSERT_EQUAL_INT(RU_CDC_LINE_MORE, ru_cdc_line_byte(&line, 'a'));
    TEST_ASSERT_EQUAL_INT(RU_CDC_LINE_MORE, ru_cdc_line_byte(&line, 'b')); /* one too many: dropped until the end */
    TEST_ASSERT_EQUAL_INT(RU_CDC_LINE_TOO_LONG, ru_cdc_line_byte(&line, '\r'));
    /* the next line is fine again */
    TEST_ASSERT_EQUAL_INT(RU_CDC_LINE_READY, feed("help\r"));
    TEST_ASSERT_EQUAL_STRING("help", line.buf);
    /* exactly RU_CDC_LINE_MAX characters fit */
    for (unsigned i = 0; i < RU_CDC_LINE_MAX; i++)
        (void)ru_cdc_line_byte(&line, 'k');
    TEST_ASSERT_EQUAL_INT(RU_CDC_LINE_READY, ru_cdc_line_byte(&line, '\n'));
    TEST_ASSERT_EQUAL_UINT(RU_CDC_LINE_MAX, strlen(line.buf));
}

static ru_cdc_cmd_t cmd;

static void test_cdc_cmd_words(void)
{
    ru_cdc_cmd_parse("screen", &cmd);
    TEST_ASSERT_EQUAL_INT(RU_CDC_SCREEN, cmd.kind);
    ru_cdc_cmd_parse("  SCREEN  ", &cmd);
    TEST_ASSERT_EQUAL_INT(RU_CDC_SCREEN, cmd.kind);
    ru_cdc_cmd_parse("reset", &cmd);
    TEST_ASSERT_EQUAL_INT(RU_CDC_RESET, cmd.kind);
    ru_cdc_cmd_parse("Setup", &cmd);
    TEST_ASSERT_EQUAL_INT(RU_CDC_SETUP, cmd.kind);
    ru_cdc_cmd_parse(" RTC ", &cmd);
    TEST_ASSERT_EQUAL_INT(RU_CDC_RTC, cmd.kind);
    ru_cdc_cmd_parse("help", &cmd);
    TEST_ASSERT_EQUAL_INT(RU_CDC_HELP, cmd.kind);
    ru_cdc_cmd_parse("?", &cmd);
    TEST_ASSERT_EQUAL_INT(RU_CDC_HELP, cmd.kind);
    ru_cdc_cmd_parse("   ", &cmd);
    TEST_ASSERT_EQUAL_INT(RU_CDC_EMPTY, cmd.kind);
}

static void test_cdc_cmd_errors(void)
{
    ru_cdc_cmd_parse("screens", &cmd);
    TEST_ASSERT_EQUAL_INT(RU_CDC_ERROR, cmd.kind);
    TEST_ASSERT_EQUAL_STRING("RP2ATU: unknown command \"screens\" (help lists the commands)", cmd.msg);
    ru_cdc_cmd_parse("reset now", &cmd);
    TEST_ASSERT_EQUAL_INT(RU_CDC_ERROR, cmd.kind);
    TEST_ASSERT_EQUAL_STRING("RP2ATU: reset takes no arguments", cmd.msg);
    ru_cdc_cmd_parse("rtc set", &cmd);
    TEST_ASSERT_EQUAL_INT(RU_CDC_ERROR, cmd.kind);
    TEST_ASSERT_EQUAL_STRING("RP2ATU: rtc takes no arguments", cmd.msg);
    ru_cdc_cmd_parse("keys", &cmd);
    TEST_ASSERT_EQUAL_INT(RU_CDC_ERROR, cmd.kind);
    TEST_ASSERT_EQUAL_STRING("RP2ATU: keys: nothing to type", cmd.msg);
    ru_cdc_cmd_parse("keys ab{F13}", &cmd);
    TEST_ASSERT_EQUAL_INT(RU_CDC_ERROR, cmd.kind);
    TEST_ASSERT_EQUAL_STRING("RP2ATU: keys: unknown key name at column 3", cmd.msg);
    /* a very long unknown word is cut in the message */
    char longw[RU_CDC_LINE_MAX + 1];
    memset(longw, 'x', RU_CDC_LINE_MAX);
    longw[RU_CDC_LINE_MAX] = '\0';
    ru_cdc_cmd_parse(longw, &cmd);
    TEST_ASSERT_EQUAL_INT(RU_CDC_ERROR, cmd.kind);
    TEST_ASSERT_TRUE(strlen(cmd.msg) < sizeof cmd.msg);
}

static void expect_keys(const char *line_text, const uint8_t *bytes, size_t n)
{
    ru_cdc_cmd_parse(line_text, &cmd);
    TEST_ASSERT_EQUAL_INT_MESSAGE(RU_CDC_KEYS, cmd.kind, line_text);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(n, cmd.nkeys, line_text);
    TEST_ASSERT_EQUAL_HEX8_ARRAY_MESSAGE(bytes, cmd.keys, n, line_text);
}

#define EXPECT_KEYS(line_text, ...)                                                                                    \
    do {                                                                                                               \
        static const uint8_t b_[] = {__VA_ARGS__};                                                                     \
        expect_keys(line_text, b_, sizeof b_);                                                                         \
    } while (0)

static void test_cdc_cmd_keys(void)
{
    /* plain text, a final flush mark (00h) */
    EXPECT_KEYS("keys dir", 'd', 'i', 'r', 0x00);
    /* everything after "keys " counts, spaces too */
    EXPECT_KEYS("keys  a ", ' ', 'a', ' ', 0x00);
    EXPECT_KEYS("KEYS x{ENTER}", 'x', '\r', 0x00);
    /* {ESC} is followed by a flush mark: Esc then 'y', not Alt+y */
    EXPECT_KEYS("keys {ESC}y", 0x1B, 0x00, 'y', 0x00);
    EXPECT_KEYS("keys {F2}{down}", 0x1B, '[', '1', '2', '~', 0x1B, '[', 'B', 0x00);
    EXPECT_KEYS("keys {BKSP}{TAB}", 0x7F, '\t', 0x00);
}

static void test_cdc_cmd_keys_capacity(void)
{
    /* the worst expansion ({F1} = 4 characters -> 5 bytes) of a full line fits */
    char text[RU_CDC_LINE_MAX + 1];
    size_t n = 0;
    memcpy(text, "keys ", 5u);
    n = 5u;
    while (n + 4u <= RU_CDC_LINE_MAX) {
        memcpy(text + n, "{F1}", 4u);
        n += 4u;
    }
    text[n] = '\0';
    ru_cdc_cmd_parse(text, &cmd);
    TEST_ASSERT_EQUAL_INT(RU_CDC_KEYS, cmd.kind);
    TEST_ASSERT_EQUAL_UINT((n - 5u) / 4u * 5u + 1u, cmd.nkeys);
}

static void test_cdc_help(void)
{
    unsigned n = 0;
    bool keys = false, screen = false, rtc = false;
    for (const char *l; (l = ru_cdc_help_line(n)) != NULL; n++) {
        TEST_ASSERT_EQUAL_INT(0, strncmp(l, "RP2ATU: ", 8u));
        keys = keys || strstr(l, "keys <text>") != NULL;
        screen = screen || strstr(l, "screen") != NULL;
        rtc = rtc || strstr(l, "  rtc  ") != NULL;
    }
    TEST_ASSERT_TRUE(n >= 5u);
    TEST_ASSERT_TRUE(keys);
    TEST_ASSERT_TRUE(screen);
    TEST_ASSERT_TRUE(rtc);
}

static ru_text_snap_t snap;

static void blank_snap(void)
{
    memset(&snap, 0, sizeof snap);
    memset(snap.ch, ' ', sizeof snap.ch);
    memset(snap.at, 0x07, sizeof snap.at);
    snap.cols = 80u;
}

static void test_cdc_screen_rows(void)
{
    char out[RU_CDC_ROW_MAX + 1];
    blank_snap();
    memcpy(snap.ch[0], "C:\\>dir", 7u);
    snap.ch[1][0] = 0xC9u; /* box corner -> U+2554 */
    snap.ch[1][1] = 0x00u; /* NUL cell = blank */
    snap.ch[1][2] = 0x84u; /* a umlaut -> U+00E4 */
    snap.ch[2][79] = 'x';
    snap.ch[3][5] = 0x00u; /* trailing NUL cells are trimmed as well */
    unsigned n = ru_cdc_screen_row(&snap, 0u, out);
    out[n] = '\0';
    TEST_ASSERT_EQUAL_STRING("C:\\>dir", out);
    n = ru_cdc_screen_row(&snap, 1u, out);
    out[n] = '\0';
    TEST_ASSERT_EQUAL_STRING("\xe2\x95\x94 \xc3\xa4", out);
    n = ru_cdc_screen_row(&snap, 2u, out);
    TEST_ASSERT_EQUAL_UINT(80u, n);
    TEST_ASSERT_EQUAL_CHAR('x', out[79]);
    TEST_ASSERT_EQUAL_UINT(0u, ru_cdc_screen_row(&snap, 3u, out));
    /* the longest row: 80 three-byte characters */
    memset(snap.ch[4], 0xC4u, 80u);
    TEST_ASSERT_EQUAL_UINT(RU_CDC_ROW_MAX, ru_cdc_screen_row(&snap, 4u, out));
}

static void test_cdc_screen_begin(void)
{
    char out[80];
    blank_snap();
    snap.cur_row = 3u;
    snap.cur_col = 10u;
    snap.cur_visible = 1u;
    ru_cdc_screen_begin(&snap, out, sizeof out);
    TEST_ASSERT_EQUAL_STRING("RP2ATU: screen begin 80x25 cursor row 3 col 10", out);
    snap.cur_visible = 0u;
    ru_cdc_screen_begin(&snap, out, sizeof out);
    TEST_ASSERT_EQUAL_STRING("RP2ATU: screen begin 80x25 cursor hidden (row 3 col 10)", out);
}

void run_cdc_cmd_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_cdc_line_cr_lf);
    RUN_TEST(test_cdc_line_ignores_other_bytes);
    RUN_TEST(test_cdc_line_too_long);
    RUN_TEST(test_cdc_cmd_words);
    RUN_TEST(test_cdc_cmd_errors);
    RUN_TEST(test_cdc_cmd_keys);
    RUN_TEST(test_cdc_cmd_keys_capacity);
    RUN_TEST(test_cdc_help);
    RUN_TEST(test_cdc_screen_rows);
    RUN_TEST(test_cdc_screen_begin);
}
