/* test/unit/test_nor_policy.c - the NOR detection policy (rp2atu/nor_policy.h): decision table from JEDEC ID, SR2, SFDP /
 * read comparison and QSPI level; rp2at-uart U3 task 2. */
#include <string.h>

#include "rp2atu/board_info.h"
#include "rp2atu/nor_policy.h"
#include "test_suites.h"
#include "unity.h"

/* a decision for the ID a b c, SR2 sr2, writes allowed or not, read-path state `read` (auto, normal level) */
static ru_nor_decision_t decide(uint8_t a, uint8_t b, uint8_t c, uint8_t sr2, bool allow, ru_nor_read_t read)
{
    ru_nor_in_t in;
    memset(&in, 0, sizeof in);
    in.jedec[0] = a;
    in.jedec[1] = b;
    in.jedec[2] = c;
    in.sr2 = sr2;
    in.qe_write_allowed = allow;
    in.read = read;
    in.speed = RU_QSPI_SPEED_AUTO;
    in.level = RU_QSPI_NORMAL;
    ru_nor_decision_t d;
    ru_nor_decide(&in, &d);
    return d;
}

static void test_winbond_128_variants(void)
{
    static const uint8_t types[] = {0x40u, 0x60u, 0x70u}; /* JV / FV (QPI ID) / FW, IM/JW */
    for (unsigned i = 0; i < sizeof types; i++) {
        /* QE missing, writes allowed: set it once, then 1-4-4 and the QPI attempt */
        ru_nor_decision_t d = decide(0xEFu, types[i], 0x18u, 0x00u, true, RU_NOR_READ_NOT_RUN);
        TEST_ASSERT_TRUE(d.present);
        TEST_ASSERT_TRUE(d.supported);
        TEST_ASSERT_TRUE(d.set_qe);
        TEST_ASSERT_FALSE(d.qe_blocked);
        TEST_ASSERT_EQUAL_INT(RU_ND_MODE_QUAD, d.mode);
        TEST_ASSERT_TRUE(d.try_qpi);
        TEST_ASSERT_EQUAL_INT(RU_NOR_CHECK_SKIPPED, d.check);
        TEST_ASSERT_EQUAL_INT(RU_NOR_REASON_OK, d.reason);
        /* QE already set: nothing to write */
        d = decide(0xEFu, types[i], 0x18u, 0x02u, true, RU_NOR_READ_NOT_RUN);
        TEST_ASSERT_TRUE(d.supported);
        TEST_ASSERT_FALSE(d.set_qe);
        TEST_ASSERT_EQUAL_INT(RU_ND_MODE_QUAD, d.mode);
    }
}

static void test_winbond_smaller(void)
{
    ru_nor_decision_t d = decide(0xEFu, 0x40u, 0x17u, 0x00u, true, RU_NOR_READ_NOT_RUN); /* 8 MB */
    TEST_ASSERT_TRUE(d.supported);
    TEST_ASSERT_TRUE(d.set_qe);
    d = decide(0xEFu, 0x40u, 0x16u, 0x02u, true, RU_NOR_READ_NOT_RUN); /* 4 MB */
    TEST_ASSERT_TRUE(d.supported);
    TEST_ASSERT_FALSE(d.set_qe);
}

static void test_gigadevice(void)
{
    ru_nor_decision_t d = decide(0xC8u, 0x40u, 0x18u, 0x00u, true, RU_NOR_READ_NOT_RUN); /* GD25Q128 */
    TEST_ASSERT_TRUE(d.supported);
    TEST_ASSERT_TRUE(d.set_qe);
    TEST_ASSERT_EQUAL_INT(RU_ND_MODE_QUAD, d.mode);
}

static void test_qe_write_not_allowed(void)
{
    /* the test firmware never writes: QE missing is reported (qe_blocked), the mode stays 1-1-1, no QPI */
    ru_nor_decision_t d = decide(0xEFu, 0x40u, 0x18u, 0x00u, false, RU_NOR_READ_NOT_RUN);
    TEST_ASSERT_TRUE(d.supported);
    TEST_ASSERT_FALSE(d.set_qe);
    TEST_ASSERT_TRUE(d.qe_blocked);
    TEST_ASSERT_EQUAL_INT(RU_ND_MODE_SPI, d.mode);
    TEST_ASSERT_FALSE(d.try_qpi);
    /* QE set: nothing blocked */
    d = decide(0xEFu, 0x40u, 0x18u, 0x02u, false, RU_NOR_READ_NOT_RUN);
    TEST_ASSERT_FALSE(d.qe_blocked);
    TEST_ASSERT_EQUAL_INT(RU_ND_MODE_QUAD, d.mode);
}

static void test_foreign_manufacturer(void)
{
    /* 20 BA 18 (N25Q128): QE is never written for other vendors */
    ru_nor_decision_t d = decide(0x20u, 0xBAu, 0x18u, 0x00u, true, RU_NOR_READ_NOT_RUN);
    TEST_ASSERT_TRUE(d.supported);
    TEST_ASSERT_FALSE(d.set_qe);
    TEST_ASSERT_FALSE(d.qe_blocked);
    TEST_ASSERT_EQUAL_INT(RU_ND_MODE_SPI, d.mode); /* 1-1-1 */
    TEST_ASSERT_FALSE(d.try_qpi);
    /* with QE already set: 1-4-4 (still no QPI: the part is not QPI-capable in the table) */
    d = decide(0x20u, 0xBAu, 0x18u, 0x02u, true, RU_NOR_READ_NOT_RUN);
    TEST_ASSERT_TRUE(d.supported);
    TEST_ASSERT_FALSE(d.set_qe);
    TEST_ASSERT_EQUAL_INT(RU_ND_MODE_QUAD, d.mode);
    TEST_ASSERT_FALSE(d.try_qpi);
}

static void test_unsupported_capacity(void)
{
    ru_nor_decision_t d = decide(0xEFu, 0x40u, 0x19u, 0x00u, true, RU_NOR_READ_NOT_RUN); /* 32 MB: 4-byte addresses */
    TEST_ASSERT_TRUE(d.present);
    TEST_ASSERT_FALSE(d.supported);
    TEST_ASSERT_FALSE(d.set_qe);
    TEST_ASSERT_FALSE(d.try_qpi);
    TEST_ASSERT_EQUAL_INT(RU_NOR_REASON_UNSUPPORTED, d.reason);
    d = decide(0xEFu, 0x40u, 0x15u, 0x00u, true, RU_NOR_READ_NOT_RUN); /* 2 MB */
    TEST_ASSERT_TRUE(d.present);
    TEST_ASSERT_FALSE(d.supported);
    TEST_ASSERT_EQUAL_INT(RU_NOR_REASON_UNSUPPORTED, d.reason);
    d = decide(0xEFu, 0x40u, 0x20u, 0x00u, true, RU_NOR_READ_NOT_RUN); /* 128 MB */
    TEST_ASSERT_FALSE(d.supported);
    d = decide(0xEFu, 0x40u, 0x05u, 0x00u, true, RU_NOR_READ_NOT_RUN); /* garbage capacity code */
    TEST_ASSERT_TRUE(d.present);
    TEST_ASSERT_FALSE(d.supported);
}

static void test_absent(void)
{
    ru_nor_decision_t d = decide(0x00u, 0x00u, 0x00u, 0x00u, true, RU_NOR_READ_NOT_RUN);
    TEST_ASSERT_FALSE(d.present);
    TEST_ASSERT_FALSE(d.supported);
    TEST_ASSERT_EQUAL_INT(RU_NOR_REASON_ABSENT, d.reason);
    TEST_ASSERT_FALSE(d.set_qe);
    d = decide(0xFFu, 0xFFu, 0xFFu, 0xFFu, true, RU_NOR_READ_NOT_RUN);
    TEST_ASSERT_FALSE(d.present);
    TEST_ASSERT_FALSE(d.supported);
    TEST_ASSERT_EQUAL_INT(RU_NOR_REASON_ABSENT, d.reason);
    /* a manufacturer byte of 00h/FFh is no chip either, even with a plausible capacity */
    d = decide(0xFFu, 0x40u, 0x18u, 0x00u, true, RU_NOR_READ_NOT_RUN);
    TEST_ASSERT_FALSE(d.supported);
}

static void test_read_check(void)
{
    /* SFDP signature present: the check passes on its own */
    ru_nor_decision_t d = decide(0xEFu, 0x40u, 0x18u, 0x02u, true, RU_NOR_READ_SFDP);
    TEST_ASSERT_TRUE(d.supported);
    TEST_ASSERT_EQUAL_INT(RU_NOR_CHECK_OK, d.check);
    /* SFDP missing, the head-sector comparison agrees: supported */
    d = decide(0xEFu, 0x40u, 0x18u, 0x02u, true, RU_NOR_READ_COMPARE_OK);
    TEST_ASSERT_TRUE(d.supported);
    TEST_ASSERT_EQUAL_INT(RU_NOR_CHECK_OK, d.check);
    TEST_ASSERT_EQUAL_INT(RU_NOR_REASON_OK, d.reason);
    /* comparison disagrees: read check failed, C: off, nothing more is set up */
    d = decide(0xEFu, 0x40u, 0x18u, 0x02u, true, RU_NOR_READ_COMPARE_BAD);
    TEST_ASSERT_FALSE(d.supported);
    TEST_ASSERT_TRUE(d.present);
    TEST_ASSERT_EQUAL_INT(RU_NOR_CHECK_FAILED, d.check);
    TEST_ASSERT_EQUAL_INT(RU_NOR_REASON_READ_CHECK, d.reason);
    TEST_ASSERT_FALSE(d.try_qpi);
    TEST_ASSERT_FALSE(d.set_qe);
    /* the check never rescues an unsupported or absent chip */
    d = decide(0xEFu, 0x40u, 0x19u, 0x00u, true, RU_NOR_READ_SFDP);
    TEST_ASSERT_FALSE(d.supported);
    TEST_ASSERT_EQUAL_INT(RU_NOR_REASON_UNSUPPORTED, d.reason);
    TEST_ASSERT_EQUAL_INT(RU_NOR_CHECK_SKIPPED, d.check);
    d = decide(0x00u, 0x00u, 0x00u, 0x00u, true, RU_NOR_READ_COMPARE_BAD);
    TEST_ASSERT_EQUAL_INT(RU_NOR_REASON_ABSENT, d.reason);
}

static void test_fallback_to_safe(void)
{
    ru_nor_in_t in;
    ru_nor_decision_t d;
    memset(&in, 0, sizeof in);
    in.jedec[0] = 0xEFu;
    in.jedec[1] = 0x40u;
    in.jedec[2] = 0x18u;
    in.sr2 = 0x02u;
    in.read = RU_NOR_READ_COMPARE_BAD;
    /* auto at normal: both chips go to safe (one common level) */
    in.speed = RU_QSPI_SPEED_AUTO;
    in.level = RU_QSPI_NORMAL;
    ru_nor_decide(&in, &d);
    TEST_ASSERT_TRUE(d.retry_safe);
    /* auto already at safe, normal / safe forced: no way back, C: stays off */
    in.level = RU_QSPI_SAFE;
    ru_nor_decide(&in, &d);
    TEST_ASSERT_FALSE(d.retry_safe);
    TEST_ASSERT_FALSE(d.supported);
    in.speed = RU_QSPI_SPEED_NORMAL;
    in.level = RU_QSPI_NORMAL;
    ru_nor_decide(&in, &d);
    TEST_ASSERT_FALSE(d.retry_safe);
    in.speed = RU_QSPI_SPEED_SAFE;
    in.level = RU_QSPI_SAFE;
    ru_nor_decide(&in, &d);
    TEST_ASSERT_FALSE(d.retry_safe);
    /* a passing check never asks for a retry */
    in.speed = RU_QSPI_SPEED_AUTO;
    in.level = RU_QSPI_NORMAL;
    in.read = RU_NOR_READ_SFDP;
    ru_nor_decide(&in, &d);
    TEST_ASSERT_FALSE(d.retry_safe);
}

static void test_names(void)
{
    TEST_ASSERT_EQUAL_STRING("ok", ru_nor_reason_name(RU_NOR_REASON_OK));
    TEST_ASSERT_EQUAL_STRING("not found", ru_nor_reason_name(RU_NOR_REASON_ABSENT));
    TEST_ASSERT_EQUAL_STRING("not supported", ru_nor_reason_name(RU_NOR_REASON_UNSUPPORTED));
    TEST_ASSERT_EQUAL_STRING("read check failed", ru_nor_reason_name(RU_NOR_REASON_READ_CHECK));
    TEST_ASSERT_EQUAL_STRING("init failed", ru_nor_reason_name(RU_NOR_REASON_INIT));
    TEST_ASSERT_EQUAL_STRING("skipped", ru_nor_check_name(RU_NOR_CHECK_SKIPPED));
    TEST_ASSERT_EQUAL_STRING("ok", ru_nor_check_name(RU_NOR_CHECK_OK));
    TEST_ASSERT_EQUAL_STRING("FAILED", ru_nor_check_name(RU_NOR_CHECK_FAILED));
}

/* the ID class the bench (hardware check) uses: the same table as the firmware's start-up */
static void test_id_reason(void)
{
    static const uint8_t ok[][3] = {
        {0xEFu, 0x40u, 0x16u}, {0xEFu, 0x40u, 0x17u}, {0xEFu, 0x40u, 0x18u}, /* W25Q32 / W25Q64 / W25Q128 JV, FV */
        {0xEFu, 0x60u, 0x18u}, {0xEFu, 0x70u, 0x17u},                         /* FV QPI ID, JV-IM/FW */
        {0xC8u, 0x40u, 0x17u}, {0xC2u, 0x20u, 0x18u},                         /* GigaDevice, Macronix */
    };
    static const uint8_t absent[][3] = {
        {0x00u, 0x00u, 0x00u}, {0xFFu, 0xFFu, 0xFFu}, {0x00u, 0x40u, 0x18u}, {0xFFu, 0x40u, 0x18u},
    };
    static const uint8_t unsupported[][3] = {
        {0xEFu, 0x40u, 0x15u}, /* W25Q16: 2 MB */
        {0xEFu, 0x40u, 0x19u}, /* W25Q256: needs 4-byte addresses */
        {0xEFu, 0x40u, 0x08u}, /* implausible capacity */
        {0x9Du, 0x60u, 0x14u},
    };
    for (size_t i = 0; i < sizeof ok / sizeof ok[0]; i++)
        TEST_ASSERT_EQUAL_INT_MESSAGE(RU_NOR_REASON_OK, ru_nor_id_reason(ok[i]), "ok");
    for (size_t i = 0; i < sizeof absent / sizeof absent[0]; i++)
        TEST_ASSERT_EQUAL_INT_MESSAGE(RU_NOR_REASON_ABSENT, ru_nor_id_reason(absent[i]), "absent");
    for (size_t i = 0; i < sizeof unsupported / sizeof unsupported[0]; i++)
        TEST_ASSERT_EQUAL_INT_MESSAGE(RU_NOR_REASON_UNSUPPORTED, ru_nor_id_reason(unsupported[i]), "unsupported");
    /* the same answer as the board info (the BIOS box) for each class */
    ru_board_info_t bi;
    ru_board_info_clear(&bi);
    ru_board_info_set_nor(&bi, ok[0]);
    TEST_ASSERT_TRUE(bi.nor_supported);
    ru_board_info_set_nor(&bi, unsupported[1]);
    TEST_ASSERT_TRUE(bi.nor_present);
    TEST_ASSERT_FALSE(bi.nor_supported);
    ru_board_info_set_nor(&bi, absent[1]);
    TEST_ASSERT_FALSE(bi.nor_present);
}

/* the board info derives the NOR fields from an ID alone (box tests, host runner --nor-id) */
static void test_board_info_set_nor(void)
{
    ru_board_info_t bi;
    ru_board_info_clear(&bi);
    TEST_ASSERT_FALSE(bi.nor_supported);
    TEST_ASSERT_EQUAL_INT(RU_HDD_NONE, bi.hdd_state);
    TEST_ASSERT_EQUAL_UINT32(0u, bi.hdd_sectors);
    const uint8_t w[3] = {0xEFu, 0x40u, 0x18u};
    ru_board_info_set_nor(&bi, w);
    TEST_ASSERT_TRUE(bi.nor_present);
    TEST_ASSERT_TRUE(bi.nor_supported);
    TEST_ASSERT_EQUAL_INT(RU_ND_MODE_QUAD, bi.nor_mode); /* the base mode: no QPI attempt was made */
    TEST_ASSERT_FALSE(bi.nor_qpi_ok);
    TEST_ASSERT_EQUAL_INT(RU_NOR_CHECK_SKIPPED, bi.nor_check);
    const uint8_t big[3] = {0xEFu, 0x40u, 0x19u};
    ru_board_info_set_nor(&bi, big);
    TEST_ASSERT_TRUE(bi.nor_present);
    TEST_ASSERT_FALSE(bi.nor_supported);
    TEST_ASSERT_EQUAL_INT(RU_NOR_REASON_UNSUPPORTED, bi.nor_reason);
    const uint8_t none[3] = {0u, 0u, 0u};
    ru_board_info_set_nor(&bi, none);
    TEST_ASSERT_FALSE(bi.nor_present);
    TEST_ASSERT_FALSE(bi.nor_supported);
    TEST_ASSERT_EQUAL_INT(RU_NOR_REASON_ABSENT, bi.nor_reason);
}

void run_nor_policy_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_winbond_128_variants);
    RUN_TEST(test_winbond_smaller);
    RUN_TEST(test_gigadevice);
    RUN_TEST(test_qe_write_not_allowed);
    RUN_TEST(test_foreign_manufacturer);
    RUN_TEST(test_unsupported_capacity);
    RUN_TEST(test_absent);
    RUN_TEST(test_read_check);
    RUN_TEST(test_fallback_to_safe);
    RUN_TEST(test_names);
    RUN_TEST(test_board_info_set_nor);
    RUN_TEST(test_id_reason);
}
