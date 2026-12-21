/* test/unit/test_keyname.c - key names ("ctrl+alt+del", "f10", "a") -> set-1 scancode sequences
 * (the test channel's command "key"). */
#include <string.h>

#include "rp2atu/keyname.h"
#include "test_suites.h"
#include "unity.h"

static uint8_t got[64];
static unsigned got_len;

static void sink(void *ctx, uint8_t code)
{
    TEST_ASSERT_TRUE(ctx == &got_len);
    TEST_ASSERT_TRUE(got_len < sizeof got);
    got[got_len++] = code;
}

static void expect(const char *name, const uint8_t *codes, unsigned n)
{
    got_len = 0u;
    TEST_ASSERT_TRUE_MESSAGE(keyname_send(name, sink, &got_len), name);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(n, got_len, name);
    TEST_ASSERT_EQUAL_HEX8_ARRAY_MESSAGE(codes, got, n, name);
}

#define EXPECT(name, ...)                                                                                              \
    do {                                                                                                               \
        static const uint8_t codes_[] = {__VA_ARGS__};                                                                 \
        expect(name, codes_, sizeof codes_);                                                                           \
    } while (0)

static void test_keyname_plain(void)
{
    EXPECT("esc", 0x01, 0x81);
    EXPECT("enter", 0x1C, 0x9C);
    EXPECT("tab", 0x0F, 0x8F);
    EXPECT("bksp", 0x0E, 0x8E);
    EXPECT("space", 0x39, 0xB9);
    EXPECT("f1", 0x3B, 0xBB);
    EXPECT("f10", 0x44, 0xC4);
    EXPECT("f11", 0x57, 0xD7);
    EXPECT("f12", 0x58, 0xD8);
    EXPECT("a", 0x1E, 0x9E);
    EXPECT("1", 0x02, 0x82);
    EXPECT("A", 0x2A, 0x1E, 0x9E, 0xAA); /* a shifted character brings its own shift */
}

static void test_keyname_extended(void)
{
    EXPECT("up", 0xE0, 0x48, 0xE0, 0xC8);
    EXPECT("down", 0xE0, 0x50, 0xE0, 0xD0);
    EXPECT("left", 0xE0, 0x4B, 0xE0, 0xCB);
    EXPECT("right", 0xE0, 0x4D, 0xE0, 0xCD);
    EXPECT("home", 0xE0, 0x47, 0xE0, 0xC7);
    EXPECT("end", 0xE0, 0x4F, 0xE0, 0xCF);
    EXPECT("pgup", 0xE0, 0x49, 0xE0, 0xC9);
    EXPECT("pgdn", 0xE0, 0x51, 0xE0, 0xD1);
    EXPECT("ins", 0xE0, 0x52, 0xE0, 0xD2);
    EXPECT("del", 0xE0, 0x53, 0xE0, 0xD3);
}

static void test_keyname_modifiers(void)
{
    EXPECT("ctrl+alt+del", 0x1D, 0x38, 0xE0, 0x53, 0xE0, 0xD3, 0xB8, 0x9D);
    EXPECT("alt+f", 0x38, 0x21, 0xA1, 0xB8);
    EXPECT("shift+f10", 0x2A, 0x44, 0xC4, 0xAA);
    EXPECT("alt+ctrl+del", 0x38, 0x1D, 0xE0, 0x53, 0xE0, 0xD3, 0x9D, 0xB8); /* the given order, broken in reverse */
    EXPECT("CTRL+c", 0x1D, 0x2E, 0xAE, 0x9D); /* names case-insensitive, single characters literal */
    EXPECT("ctrl+C", 0x1D, 0x2A, 0x2E, 0xAE, 0xAA, 0x9D);
    EXPECT("F1", 0x3B, 0xBB);
    EXPECT("+", 0x2A, 0x0D, 0x8D, 0xAA);                                    /* a lone "+" is the character */
    EXPECT("ctrl++", 0x1D, 0x2A, 0x0D, 0x8D, 0xAA, 0x9D);
}

static void test_keyname_unknown(void)
{
    static const char *const bad[] = {"foo", "f13", "", "ctrl+", "ctrl+foo", "meta+a", "ctrl+ctrl+a", "f0"};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        got_len = 0u;
        TEST_ASSERT_FALSE_MESSAGE(keyname_send(bad[i], sink, &got_len), bad[i]);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(0u, got_len, bad[i]);
    }
}

void run_keyname_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_keyname_plain);
    RUN_TEST(test_keyname_extended);
    RUN_TEST(test_keyname_modifiers);
    RUN_TEST(test_keyname_unknown);
}
