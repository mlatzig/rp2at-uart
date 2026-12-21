#include <string.h>
#include "rp2atu/cp437.h"
#include "test_suites.h"
#include "unity.h"

static void check(uint8_t c, const char *want)
{
    char out[3];
    unsigned n = ru_cp437_utf8(c, out);
    TEST_ASSERT_EQUAL_UINT(strlen(want), n);
    TEST_ASSERT_EQUAL_MEMORY(want, out, n);
}

static void test_cp437_ascii(void) { check('A', "A"); check(' ', " "); check('~', "~"); }
static void test_cp437_blank(void) { check(0x00, " "); }
static void test_cp437_glyphs(void)
{
    check(0x01, "\xE2\x98\xBA");  /* U+263A */
    check(0x7F, "\xE2\x8C\x82");  /* U+2302 */
    check(0xC9, "\xE2\x95\x94");  /* U+2554 */
    check(0xB3, "\xE2\x94\x82");  /* U+2502 */
    check(0xE1, "\xC3\x9F");      /* U+00DF */
    check(0x84, "\xC3\xA4");      /* U+00E4 */
    check(0xFF, "\xC2\xA0");      /* U+00A0 */
}
static void test_cp437_more(void)
{
    check(0xB0, "\xE2\x96\x91");  /* U+2591 */
    check(0xDB, "\xE2\x96\x88");  /* U+2588 */
    check(0xE0, "\xCE\xB1");      /* U+03B1 */
    check(0xF8, "\xC2\xB0");      /* U+00B0 */
    check(0x9B, "\xC2\xA2");      /* U+00A2 */
    check(0x80, "\xC3\x87");      /* U+00C7 */
    check(0x1F, "\xE2\x96\xBC");  /* U+25BC */
    check(0x0D, "\xE2\x99\xAA");  /* U+266A */
    check(0x1B, "\xE2\x86\x90");  /* U+2190 */
}

static void test_cp437_from_unicode(void)
{
    TEST_ASSERT_EQUAL_INT(0x41, ru_cp437_from_unicode(0x41u));
    TEST_ASSERT_EQUAL_INT(0x20, ru_cp437_from_unicode(0x20u));
    TEST_ASSERT_EQUAL_INT(0x7E, ru_cp437_from_unicode(0x7Eu));
    TEST_ASSERT_EQUAL_INT(0x84, ru_cp437_from_unicode(0xE4u));
    TEST_ASSERT_EQUAL_INT(0xE1, ru_cp437_from_unicode(0xDFu));
    TEST_ASSERT_EQUAL_INT(0x8E, ru_cp437_from_unicode(0xC4u));
    TEST_ASSERT_EQUAL_INT(0x01, ru_cp437_from_unicode(0x263Au));
    TEST_ASSERT_EQUAL_INT(0x7F, ru_cp437_from_unicode(0x2302u));
    TEST_ASSERT_EQUAL_INT(0xFF, ru_cp437_from_unicode(0xA0u));
    TEST_ASSERT_EQUAL_INT(-1, ru_cp437_from_unicode(0x20ACu)); /* euro */
    TEST_ASSERT_EQUAL_INT(-1, ru_cp437_from_unicode(0u));
    TEST_ASSERT_EQUAL_INT(-1, ru_cp437_from_unicode(0x7Fu));   /* DEL has no glyph mapping of its own */
    TEST_ASSERT_EQUAL_INT(-1, ru_cp437_from_unicode(0x1F600u));
    /* round trip over the whole table (code 0 shows as a blank and is not reversible) */
    for (unsigned c = 1u; c < 256u; c++) {
        char u[3];
        unsigned n = ru_cp437_utf8((uint8_t)c, u);
        uint32_t cp = n == 1u ? (uint8_t)u[0]
                    : n == 2u ? (uint32_t)(((uint8_t)u[0] & 0x1Fu) << 6 | ((uint8_t)u[1] & 0x3Fu))
                              : (uint32_t)(((uint8_t)u[0] & 0x0Fu) << 12 | ((uint8_t)u[1] & 0x3Fu) << 6 | ((uint8_t)u[2] & 0x3Fu));
        TEST_ASSERT_EQUAL_INT((int)c, ru_cp437_from_unicode(cp));
    }
}

void run_cp437_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_cp437_ascii);
    RUN_TEST(test_cp437_blank);
    RUN_TEST(test_cp437_glyphs);
    RUN_TEST(test_cp437_more);
    RUN_TEST(test_cp437_from_unicode);
}
