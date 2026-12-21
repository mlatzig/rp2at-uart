/* test/unit/test_settings.c - the settings block (settings.h; rp2at-uart U2 task 1). */
#include <string.h>

#include "rp2atu/crc32.h"
#include "rp2atu/settings.h"
#include "test_suites.h"
#include "unity.h"

/* "R2AU", version 1, 4 fields (Boot Order 1 = C:, A: since U3 task 4, the rest 0), CRC-32 LE (zlib crc32 of the first
 * 10 bytes = 4C16C034) */
static const uint8_t default_block[14] = {0x52, 0x32, 0x41, 0x55, 1, 4, 1, 0, 0, 0, 0x34, 0xC0, 0x16, 0x4C};

static void put_crc(uint8_t *blk, size_t covered); /* CRC-32 LE behind the first covered bytes */

static void test_defaults(void)
{
    settings_t s;
    memset(&s, 0x77, sizeof s);
    settings_defaults(&s);
    TEST_ASSERT_EQUAL_UINT8(SETTINGS_BOOT_C_A, settings_get(&s, SETTINGS_BOOT_ORDER)); /* U3 task 4 */
    TEST_ASSERT_EQUAL_UINT8(SETTINGS_HDD_AUTO, settings_get(&s, SETTINGS_HARD_DISK));
    TEST_ASSERT_TRUE(settings_hdd_auto(&s));
    TEST_ASSERT_TRUE(settings_speaker_led(&s));
    TEST_ASSERT_EQUAL_UINT8(0u, s.fields);
    TEST_ASSERT_EQUAL_STRING("C:, A:", settings_value_name(&s, SETTINGS_BOOT_ORDER));
    TEST_ASSERT_EQUAL_STRING("Auto", settings_value_name(&s, SETTINGS_HARD_DISK));
    TEST_ASSERT_EQUAL_STRING("Boot Order", settings_field(SETTINGS_BOOT_ORDER)->label);
    TEST_ASSERT_EQUAL_STRING("Hard Disk C:", settings_field(SETTINGS_HARD_DISK)->label);
    TEST_ASSERT_NULL(settings_field(SETTINGS_NUMLOCK)->label); /* reserved byte, never shown */
    TEST_ASSERT_EQUAL_STRING("Speaker LED", settings_field(SETTINGS_SPEAKER_LED)->label);
    TEST_ASSERT_NULL(settings_field(SETTINGS_FIELD_COUNT));
    TEST_ASSERT_EQUAL_UINT(4u, SETTINGS_FIELD_COUNT);
}

static void test_field_table(void)
{
    for (unsigned f = 0; f < SETTINGS_FIELD_COUNT; f++) {
        const settings_field_info_t *i = settings_field(f);
        TEST_ASSERT_NOT_NULL(i);
        if (!i->label)
            continue; /* reserved */
        TEST_ASSERT_NOT_NULL(i->help);
        TEST_ASSERT_TRUE(i->count >= 1);
        TEST_ASSERT_TRUE(i->def < i->count);
    }
    TEST_ASSERT_EQUAL_UINT8(3, settings_field(SETTINGS_BOOT_ORDER)->count);
    TEST_ASSERT_EQUAL_UINT8(2, settings_field(SETTINGS_HARD_DISK)->count);
    TEST_ASSERT_EQUAL_UINT8(2, settings_field(SETTINGS_SPEAKER_LED)->count);
}

static void test_encode_defaults(void)
{
    settings_t s;
    uint8_t out[32];
    memset(out, 0xEE, sizeof out);
    settings_defaults(&s);
    TEST_ASSERT_EQUAL_UINT(14u, settings_block_size());
    TEST_ASSERT_EQUAL_UINT(14u, settings_encode(&s, out));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(default_block, out, 14);
    TEST_ASSERT_EQUAL_UINT8(0xEE, out[14]); /* nothing behind the block */
}

static void test_roundtrip(void)
{
    settings_t s, r;
    uint8_t out[32];
    settings_defaults(&s);
    s.v[SETTINGS_BOOT_ORDER] = SETTINGS_BOOT_A_ONLY;
    s.v[SETTINGS_HARD_DISK] = SETTINGS_HDD_OFF;
    s.v[SETTINGS_SPEAKER_LED] = SETTINGS_SPEAKER_LED_OFF;
    settings_encode(&s, out);
    TEST_ASSERT_EQUAL_INT(SETTINGS_LOAD_OK, settings_decode(out, sizeof out, &r));
    TEST_ASSERT_TRUE(settings_equal(&s, &r));
    TEST_ASSERT_FALSE(settings_hdd_auto(&r));
    TEST_ASSERT_FALSE(settings_speaker_led(&r));
    TEST_ASSERT_TRUE(settings_has(&r, SETTINGS_SPEAKER_LED));
}

/* the reserved byte (old NumLock field) is encoded as 0, decoded values are ignored, it is never stepped or shown */
static void test_reserved_byte(void)
{
    settings_t s, r;
    uint8_t out[32];
    settings_defaults(&s);
    s.v[SETTINGS_NUMLOCK] = 1u;
    settings_encode(&s, out);
    TEST_ASSERT_EQUAL_UINT8(0u, out[SETTINGS_HEADER_BYTES + SETTINGS_NUMLOCK]);
    out[SETTINGS_HEADER_BYTES + SETTINGS_NUMLOCK] = 1u; /* an old block with NumLock Off */
    put_crc(out, SETTINGS_HEADER_BYTES + SETTINGS_FIELD_COUNT);
    TEST_ASSERT_EQUAL_INT(SETTINGS_LOAD_OK, settings_decode(out, sizeof out, &r));
    TEST_ASSERT_EQUAL_UINT8(0u, r.v[SETTINGS_NUMLOCK]);
    settings_step(&r, SETTINGS_NUMLOCK, +1);
    TEST_ASSERT_EQUAL_UINT8(0u, r.v[SETTINGS_NUMLOCK]);
    TEST_ASSERT_EQUAL_STRING("", settings_value_name(&r, SETTINGS_NUMLOCK));
}

static void check_defaults_from(const uint8_t *blk, size_t n, settings_load_t want)
{
    settings_t s, d;
    memset(&s, 0x55, sizeof s);
    settings_defaults(&d);
    TEST_ASSERT_EQUAL_INT(want, settings_decode(blk, n, &s));
    TEST_ASSERT_TRUE(settings_equal(&d, &s));
}

static void test_empty_sector(void)
{
    uint8_t blk[64];
    memset(blk, 0xFF, sizeof blk);
    check_defaults_from(blk, sizeof blk, SETTINGS_LOAD_EMPTY);
    check_defaults_from(blk, 3, SETTINGS_LOAD_EMPTY); /* not even a magic */
}

static void test_foreign_magic(void)
{
    uint8_t blk[14];
    memcpy(blk, default_block, sizeof blk);
    memcpy(blk, "R2AT", 4); /* a foreign settings block */
    check_defaults_from(blk, sizeof blk, SETTINGS_LOAD_FOREIGN);
}

static void test_bad_version(void)
{
    uint8_t blk[14];
    memcpy(blk, default_block, sizeof blk);
    blk[4] = 2;
    put_crc(blk, 10);
    check_defaults_from(blk, sizeof blk, SETTINGS_LOAD_BAD_VERSION);
}

static void test_bad_crc(void)
{
    uint8_t blk[14];
    memcpy(blk, default_block, sizeof blk);
    blk[6] = SETTINGS_BOOT_A_ONLY; /* changed after the CRC */
    check_defaults_from(blk, sizeof blk, SETTINGS_LOAD_BAD_CRC);
    check_defaults_from(default_block, 12, SETTINGS_LOAD_BAD_CRC); /* cut off inside the CRC */
    check_defaults_from(default_block, 5, SETTINGS_LOAD_BAD_CRC);  /* cut off inside the header */
}

static void test_shorter_block(void)
{
    /* an older firmware with 1 field: boot A:, C: - a stored value stays although the default is C:, A: since U3; the
     * others take their defaults */
    uint8_t blk[11] = {0x52, 0x32, 0x41, 0x55, 1, 1, SETTINGS_BOOT_A_C};
    put_crc(blk, 7);
    settings_t s;
    TEST_ASSERT_EQUAL_INT(SETTINGS_LOAD_OK, settings_decode(blk, sizeof blk, &s));
    TEST_ASSERT_EQUAL_UINT8(SETTINGS_BOOT_A_C, settings_get(&s, SETTINGS_BOOT_ORDER));
    TEST_ASSERT_TRUE(settings_hdd_auto(&s));
    TEST_ASSERT_EQUAL_UINT8(1u, s.fields);
    TEST_ASSERT_TRUE(settings_has(&s, SETTINGS_BOOT_ORDER));
    TEST_ASSERT_FALSE(settings_has(&s, SETTINGS_HARD_DISK));
}

static void test_longer_block(void)
{
    /* a newer firmware with 6 fields: the two unknown bytes are ignored */
    uint8_t blk[16] = {0x52, 0x32, 0x41, 0x55, 1, 6, 2, 1, 1, 1, 0x42, 0x99};
    put_crc(blk, 12);
    settings_t s;
    TEST_ASSERT_EQUAL_INT(SETTINGS_LOAD_OK, settings_decode(blk, sizeof blk, &s));
    TEST_ASSERT_EQUAL_UINT8(SETTINGS_BOOT_A_ONLY, settings_get(&s, SETTINGS_BOOT_ORDER));
    TEST_ASSERT_FALSE(settings_hdd_auto(&s));
    TEST_ASSERT_FALSE(settings_speaker_led(&s));
    TEST_ASSERT_EQUAL_UINT8(SETTINGS_FIELD_COUNT, s.fields);
}

static void test_value_out_of_range(void)
{
    uint8_t blk[14] = {0x52, 0x32, 0x41, 0x55, 1, 4, 3, 2, 1, 2};
    put_crc(blk, 10);
    settings_t s;
    TEST_ASSERT_EQUAL_INT(SETTINGS_LOAD_OK, settings_decode(blk, sizeof blk, &s));
    TEST_ASSERT_EQUAL_UINT8(SETTINGS_BOOT_C_A, settings_get(&s, SETTINGS_BOOT_ORDER)); /* 3 >= 3: the default */
    TEST_ASSERT_TRUE(settings_hdd_auto(&s));                                           /* 2 >= 2 */
    TEST_ASSERT_TRUE(settings_speaker_led(&s));                                        /* 2 >= 2 */
    TEST_ASSERT_EQUAL_UINT8(4u, s.fields); /* present, the values fell back */
}

static void test_step_wraps(void)
{
    settings_t s;
    settings_defaults(&s);
    settings_step(&s, SETTINGS_BOOT_ORDER, -1);
    TEST_ASSERT_EQUAL_STRING("A:, C:", settings_value_name(&s, SETTINGS_BOOT_ORDER));
    settings_step(&s, SETTINGS_BOOT_ORDER, -1);
    TEST_ASSERT_EQUAL_STRING("A: only", settings_value_name(&s, SETTINGS_BOOT_ORDER));
    settings_step(&s, SETTINGS_BOOT_ORDER, +1);
    TEST_ASSERT_EQUAL_STRING("A:, C:", settings_value_name(&s, SETTINGS_BOOT_ORDER));
    settings_step(&s, SETTINGS_HARD_DISK, +1);
    TEST_ASSERT_EQUAL_STRING("Off", settings_value_name(&s, SETTINGS_HARD_DISK));
    settings_step(&s, SETTINGS_HARD_DISK, +1);
    TEST_ASSERT_EQUAL_STRING("Auto", settings_value_name(&s, SETTINGS_HARD_DISK));
    settings_step(&s, SETTINGS_SPEAKER_LED, +1);
    TEST_ASSERT_FALSE(settings_speaker_led(&s));
    settings_step(&s, SETTINGS_FIELD_COUNT, +1); /* out of range: untouched */
}

/* fields: 0 for defaults and every failed load, else the known field bytes of the block */
static void test_fields_count(void)
{
    settings_t s;
    uint8_t blk[64];
    memset(blk, 0xFF, sizeof blk);
    (void)settings_decode(blk, sizeof blk, &s);
    TEST_ASSERT_EQUAL_UINT8(0u, s.fields);
    TEST_ASSERT_FALSE(settings_has(&s, SETTINGS_BOOT_ORDER));
    TEST_ASSERT_EQUAL_INT(SETTINGS_LOAD_OK, settings_decode(default_block, sizeof default_block, &s));
    TEST_ASSERT_EQUAL_UINT8(SETTINGS_FIELD_COUNT, s.fields);
    TEST_ASSERT_FALSE(settings_has(&s, SETTINGS_FIELD_COUNT));
    uint8_t bad[14];
    memcpy(bad, default_block, sizeof bad);
    bad[6] = 2; /* CRC no longer fits */
    TEST_ASSERT_EQUAL_INT(SETTINGS_LOAD_BAD_CRC, settings_decode(bad, sizeof bad, &s));
    TEST_ASSERT_EQUAL_UINT8(0u, s.fields);
}

static void test_load_names(void)
{
    TEST_ASSERT_EQUAL_STRING("ok", settings_load_name(SETTINGS_LOAD_OK));
    TEST_ASSERT_EQUAL_STRING("empty", settings_load_name(SETTINGS_LOAD_EMPTY));
    TEST_ASSERT_EQUAL_STRING("foreign", settings_load_name(SETTINGS_LOAD_FOREIGN));
    TEST_ASSERT_EQUAL_STRING("bad version", settings_load_name(SETTINGS_LOAD_BAD_VERSION));
    TEST_ASSERT_EQUAL_STRING("bad crc", settings_load_name(SETTINGS_LOAD_BAD_CRC));
}

void run_settings_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_defaults);
    RUN_TEST(test_field_table);
    RUN_TEST(test_encode_defaults);
    RUN_TEST(test_roundtrip);
    RUN_TEST(test_reserved_byte);
    RUN_TEST(test_empty_sector);
    RUN_TEST(test_foreign_magic);
    RUN_TEST(test_bad_version);
    RUN_TEST(test_bad_crc);
    RUN_TEST(test_shorter_block);
    RUN_TEST(test_longer_block);
    RUN_TEST(test_value_out_of_range);
    RUN_TEST(test_step_wraps);
    RUN_TEST(test_fields_count);
    RUN_TEST(test_load_names);
}

static void put_crc(uint8_t *blk, size_t covered)
{
    uint32_t c = crc32_update(0, blk, covered);
    for (int i = 0; i < 4; i++)
        blk[covered + (size_t)i] = (uint8_t)(c >> (8 * i));
}
