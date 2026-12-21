/* test/unit/test_fat12_blank.c - U5 task 3: the empty 720 KB FAT12 diskette of drive B: (fat12_blank.h). */
#include <stdbool.h>
#include <string.h>

#include "rp2atu/fat12_blank.h"
#include "test_suites.h"
#include "unity.h"

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)rd16(p) | (uint32_t)rd16(p + 2) << 16; }

static bool all_zero(const uint8_t *p, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        if (p[i] != 0u)
            return false;
    return true;
}

/* the BPB: the 720 KB format of DOS FORMAT (tools/mkfloppy.py) */
static void test_boot_sector_bpb(void)
{
    uint8_t s[512];
    fat12_blank_sector(0u, 0x12345678u, s);
    TEST_ASSERT_EQUAL_HEX8(0xEBu, s[0]);
    TEST_ASSERT_EQUAL_HEX8(0x3Cu, s[1]);
    TEST_ASSERT_EQUAL_HEX8(0x90u, s[2]);
    TEST_ASSERT_EQUAL_UINT16(512u, rd16(s + 11));
    TEST_ASSERT_EQUAL_UINT8(2u, s[13]);           /* sectors per cluster */
    TEST_ASSERT_EQUAL_UINT16(1u, rd16(s + 14));   /* reserved */
    TEST_ASSERT_EQUAL_UINT8(2u, s[16]);           /* FATs */
    TEST_ASSERT_EQUAL_UINT16(112u, rd16(s + 17)); /* root entries */
    TEST_ASSERT_EQUAL_UINT16(1440u, rd16(s + 19));
    TEST_ASSERT_EQUAL_HEX8(0xF9u, s[21]);
    TEST_ASSERT_EQUAL_UINT16(3u, rd16(s + 22));   /* sectors per FAT */
    TEST_ASSERT_EQUAL_UINT16(9u, rd16(s + 24));
    TEST_ASSERT_EQUAL_UINT16(2u, rd16(s + 26));
    TEST_ASSERT_EQUAL_UINT32(0u, rd32(s + 28));   /* hidden */
    TEST_ASSERT_EQUAL_UINT32(0u, rd32(s + 32));   /* 32-bit count */
    TEST_ASSERT_EQUAL_HEX8(0x29u, s[38]);
    TEST_ASSERT_EQUAL_HEX32(0x12345678u, rd32(s + 39));
    TEST_ASSERT_EQUAL_MEMORY("RP2ATU B   ", s + 43, 11);
    TEST_ASSERT_EQUAL_MEMORY("FAT12   ", s + 54, 8);
    TEST_ASSERT_EQUAL_HEX8(0x55u, s[510]);
    TEST_ASSERT_EQUAL_HEX8(0xAAu, s[511]);
    /* the boot code: MOV SI points at the message, which is NUL-terminated inside the sector */
    TEST_ASSERT_EQUAL_HEX8(0xFAu, s[0x3E]);
    TEST_ASSERT_EQUAL_HEX8(0xBEu, s[0x3E + 11]);
    uint16_t msg = rd16(s + 0x3E + 12);
    TEST_ASSERT_TRUE(msg > 0x7C3Eu && msg < 0x7C00u + 510u);
    const char *text = (const char *)s + (msg - 0x7C00u);
    TEST_ASSERT_NOT_NULL(strstr(text, "Not a system disk"));
    TEST_ASSERT_TRUE(msg - 0x7C00u + strlen(text) < 510u);
    /* another serial */
    fat12_blank_sector(0u, 0xCAFEu, s);
    TEST_ASSERT_EQUAL_HEX32(0xCAFEu, rd32(s + 39));
}

/* both FATs start with F9 FF FF; everything else of the FATs and the root is zero but the label entry */
static void test_fats_and_root(void)
{
    uint8_t s[512];
    for (uint32_t lba = 1u; lba < FAT12_BLANK_SECTORS; lba++) {
        fat12_blank_sector(lba, 1u, s);
        if (lba == 1u || lba == 4u) {
            TEST_ASSERT_EQUAL_HEX8(0xF9u, s[0]);
            TEST_ASSERT_EQUAL_HEX8(0xFFu, s[1]);
            TEST_ASSERT_EQUAL_HEX8(0xFFu, s[2]);
            TEST_ASSERT_TRUE(all_zero(s + 3, 509u));
        } else if (lba == 7u) {
            TEST_ASSERT_EQUAL_MEMORY("RP2ATU B   ", s, 11);
            TEST_ASSERT_EQUAL_HEX8(0x08u, s[11]);       /* volume label */
            TEST_ASSERT_EQUAL_UINT16(0u, rd16(s + 26)); /* no cluster */
            TEST_ASSERT_EQUAL_UINT32(0u, rd32(s + 28)); /* no size */
            TEST_ASSERT_EQUAL_HEX16(0x5D94u, rd16(s + 24)); /* 2026-12-20 */
            TEST_ASSERT_EQUAL_HEX16(0x6000u, rd16(s + 22)); /* 12:00:00 */
            TEST_ASSERT_TRUE(all_zero(s + 32, 480u));
        } else {
            TEST_ASSERT_TRUE(all_zero(s, 512u));
        }
    }
    /* beyond the template: zeros */
    memset(s, 0xAA, sizeof s);
    fat12_blank_sector(FAT12_BLANK_SECTORS, 1u, s);
    TEST_ASSERT_TRUE(all_zero(s, 512u));
    memset(s, 0xAA, sizeof s);
    fat12_blank_sector(5000u, 1u, s);
    TEST_ASSERT_TRUE(all_zero(s, 512u));
}

/* the free space DIR reports: (1440 - 14) / 2 clusters of 1 KB */
static void test_free_space(void)
{
    uint8_t s[512];
    fat12_blank_sector(0u, 0u, s);
    uint32_t data_first = rd16(s + 14) + s[16] * rd16(s + 22) + rd16(s + 17) * 32u / 512u;
    TEST_ASSERT_EQUAL_UINT32(FAT12_BLANK_SECTORS, data_first);
    uint32_t clusters = (rd16(s + 19) - data_first) / s[13];
    TEST_ASSERT_EQUAL_UINT32(713u, clusters);
    TEST_ASSERT_EQUAL_UINT32(730112u, clusters * s[13] * 512u);
}

void run_fat12_blank_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_boot_sector_bpb);
    RUN_TEST(test_fats_and_root);
    RUN_TEST(test_free_space);
}
