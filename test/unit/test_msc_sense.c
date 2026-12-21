/* SCSI sense bookkeeping of the USB mass storage LUN (msc_sense.h): READ10/WRITE10 checks and the REQUEST SENSE patch
 * that replaces TinyUSB's forced 02h/3Ah/00h after a failed data callback. */
#include <string.h>

#include "rp2atu/msc_sense.h"
#include "test_suites.h"
#include "unity.h"

/* fixed-format sense data as TinyUSB fills it (18 bytes) */
static void driver_sense(uint8_t *b, uint8_t key, uint8_t asc, uint8_t ascq)
{
    memset(b, 0, 18);
    b[0] = 0x70;
    b[2] = key;
    b[7] = 10;
    b[12] = asc;
    b[13] = ascq;
}

static void test_rw_check(void)
{
    TEST_ASSERT_EQUAL(RU_MSC_RW_NO_MEDIUM, ru_msc_rw_check(0, false, 0, 0, 512));
    TEST_ASSERT_EQUAL(RU_MSC_RW_NO_MEDIUM, ru_msc_rw_check(0, true, 0, 0, 512)); /* no medium wins */
    TEST_ASSERT_EQUAL(RU_MSC_RW_ATTENTION, ru_msc_rw_check(64, true, 0, 0, 512));
    TEST_ASSERT_EQUAL(RU_MSC_RW_OK, ru_msc_rw_check(64, false, 0, 0, 4096));
    TEST_ASSERT_EQUAL(RU_MSC_RW_OK, ru_msc_rw_check(64, false, 56, 0, 4096));   /* last 8 sectors */
    TEST_ASSERT_EQUAL(RU_MSC_RW_RANGE, ru_msc_rw_check(64, false, 57, 0, 4096)); /* one sector past the end */
    TEST_ASSERT_EQUAL(RU_MSC_RW_RANGE, ru_msc_rw_check(64, false, 64, 0, 512));  /* UDF probe at byte 32 768 */
    TEST_ASSERT_EQUAL(RU_MSC_RW_OK, ru_msc_rw_check(64, false, 63, 256, 256));
    TEST_ASSERT_EQUAL(RU_MSC_RW_RANGE, ru_msc_rw_check(64, false, 63, 256, 257));
    TEST_ASSERT_EQUAL(RU_MSC_RW_RANGE, ru_msc_rw_check(64, false, 0xFFFFFFFFu, 0, 512));
}

static void test_patch_out_of_range(void)
{
    ru_msc_sense_t s = {0};
    uint8_t b[18];
    ru_msc_sense_for(&s, ru_msc_rw_check(64, false, 64, 0, 512));
    driver_sense(b, RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT, 0); /* what TinyUSB forced */
    TEST_ASSERT_TRUE(ru_msc_sense_patch(&s, b, sizeof b));
    TEST_ASSERT_EQUAL_HEX8(0x05, b[2]);
    TEST_ASSERT_EQUAL_HEX8(0x21, b[12]);
    TEST_ASSERT_EQUAL_HEX8(0x00, b[13]);
    TEST_ASSERT_FALSE(s.pending);
    /* a second REQUEST SENSE sees the driver's cleared sense, nothing pending any more */
    driver_sense(b, 0, 0, 0);
    TEST_ASSERT_FALSE(ru_msc_sense_patch(&s, b, sizeof b));
    TEST_ASSERT_EQUAL_HEX8(0x00, b[2]);
}

static void test_patch_attention_and_errors(void)
{
    ru_msc_sense_t s = {0};
    uint8_t b[18];
    ru_msc_sense_for(&s, RU_MSC_RW_ATTENTION);
    driver_sense(b, RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT, 0);
    TEST_ASSERT_TRUE(ru_msc_sense_patch(&s, b, sizeof b));
    TEST_ASSERT_EQUAL_HEX8(0x06, b[2]);
    TEST_ASSERT_EQUAL_HEX8(0x28, b[12]);

    ru_msc_sense_set(&s, RU_SENSE_MEDIUM_ERROR, RU_ASC_UNRECOVERED_READ, 0);
    driver_sense(b, RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT, 0);
    TEST_ASSERT_TRUE(ru_msc_sense_patch(&s, b, sizeof b));
    TEST_ASSERT_EQUAL_HEX8(0x03, b[2]);
    TEST_ASSERT_EQUAL_HEX8(0x11, b[12]);

    ru_msc_sense_set(&s, RU_SENSE_MEDIUM_ERROR, RU_ASC_WRITE_ERROR, 0);
    driver_sense(b, RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT, 0);
    TEST_ASSERT_TRUE(ru_msc_sense_patch(&s, b, sizeof b));
    TEST_ASSERT_EQUAL_HEX8(0x0C, b[12]);

    /* no medium: the patch writes the same 02h/3Ah/00h */
    ru_msc_sense_for(&s, RU_MSC_RW_NO_MEDIUM);
    driver_sense(b, RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT, 0);
    TEST_ASSERT_TRUE(ru_msc_sense_patch(&s, b, sizeof b));
    TEST_ASSERT_EQUAL_HEX8(0x02, b[2]);
    TEST_ASSERT_EQUAL_HEX8(0x3A, b[12]);
}

static void test_driver_sense_kept(void)
{
    ru_msc_sense_t s = {0};
    uint8_t b[18];
    /* the driver's own sense (write protect) is never replaced, and the stale pending sense is dropped */
    ru_msc_sense_for(&s, RU_MSC_RW_RANGE);
    driver_sense(b, 0x07, 0x27, 0);
    TEST_ASSERT_FALSE(ru_msc_sense_patch(&s, b, sizeof b));
    TEST_ASSERT_EQUAL_HEX8(0x07, b[2]);
    TEST_ASSERT_EQUAL_HEX8(0x27, b[12]);
    TEST_ASSERT_FALSE(s.pending);
    /* nothing pending: untouched */
    driver_sense(b, RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT, 0);
    TEST_ASSERT_FALSE(ru_msc_sense_patch(&s, b, sizeof b));
    TEST_ASSERT_EQUAL_HEX8(0x3A, b[12]);
    /* cleared by the next command */
    ru_msc_sense_for(&s, RU_MSC_RW_RANGE);
    ru_msc_sense_clear(&s);
    TEST_ASSERT_FALSE(ru_msc_sense_patch(&s, b, sizeof b));
}

static void test_patch_bad_buffer(void)
{
    ru_msc_sense_t s = {0};
    uint8_t b[18];
    ru_msc_sense_for(&s, RU_MSC_RW_RANGE);
    driver_sense(b, RU_SENSE_NOT_READY, RU_ASC_MEDIUM_NOT_PRESENT, 0);
    TEST_ASSERT_FALSE(ru_msc_sense_patch(&s, b, 13)); /* too short */
    ru_msc_sense_for(&s, RU_MSC_RW_RANGE);
    b[0] = 0x72; /* descriptor format */
    TEST_ASSERT_FALSE(ru_msc_sense_patch(&s, b, sizeof b));
    TEST_ASSERT_EQUAL_HEX8(0x02, b[2]);
    ru_msc_sense_for(&s, RU_MSC_RW_RANGE);
    b[0] = 0xF0; /* fixed format with the VALID bit */
    TEST_ASSERT_TRUE(ru_msc_sense_patch(&s, b, sizeof b));
    TEST_ASSERT_EQUAL_HEX8(0x05, b[2]);
}

void run_msc_sense_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_rw_check);
    RUN_TEST(test_patch_out_of_range);
    RUN_TEST(test_patch_attention_and_errors);
    RUN_TEST(test_driver_sense_kept);
    RUN_TEST(test_patch_bad_buffer);
}
