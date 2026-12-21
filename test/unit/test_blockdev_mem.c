/* test/unit/test_blockdev_mem.c - the read-only memory block device (the flash floppy; XIP flash on
 * the Pico, a file buffer on the host): geometry from the size, reads straight from the array, changed writes refused
 * with the write-protect status, writes of identical data accepted without effect (U2b), unsupported sizes refused. */
#include <string.h>

#include "rp2atu/blockdev_mem.h"
#include "test_suites.h"
#include "unity.h"

#define SIZE_144M 1474560u
#define SIZE_720K 737280u
#define SIZE_288M 2949120u

static uint8_t image[SIZE_288M];

static void fill_image(uint32_t size)
{
    for (uint32_t i = 0; i < size; i++)
        image[i] = (uint8_t)(i * 13u + (i >> 9));
}

static void check_geometry(uint32_t size, uint16_t cyl, uint8_t heads, uint8_t spt)
{
    blockdev_mem_t d;
    TEST_ASSERT_TRUE(blockdev_mem_init(&d, image, size));
    const blockdev_t *bd = blockdev_mem_dev(&d);
    uint16_t c = 0;
    uint8_t h = 0, s = 0;
    bool wp = false;
    TEST_ASSERT_TRUE(bd->geometry(bd->ctx, &c, &h, &s, &wp));
    TEST_ASSERT_EQUAL_UINT16(cyl, c);
    TEST_ASSERT_EQUAL_UINT8(heads, h);
    TEST_ASSERT_EQUAL_UINT8(spt, s);
    TEST_ASSERT_FALSE(wp); /* not up front: the write itself decides (identical data succeed) */
}

static void test_mem_geometry(void)
{
    check_geometry(SIZE_144M, 80u, 2u, 18u);
    check_geometry(SIZE_720K, 80u, 2u, 9u);
    check_geometry(SIZE_288M, 80u, 2u, 36u);
}

static void test_mem_read(void)
{
    fill_image(SIZE_144M);
    blockdev_mem_t d;
    TEST_ASSERT_TRUE(blockdev_mem_init(&d, image, SIZE_144M));
    const blockdev_t *bd = blockdev_mem_dev(&d);
    uint8_t buf[2 * BLOCKDEV_SECTOR_SIZE];
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, bd->read(bd->ctx, 0u, 1u, buf));
    TEST_ASSERT_EQUAL_MEMORY(image, buf, BLOCKDEV_SECTOR_SIZE);
    uint32_t last = SIZE_144M / BLOCKDEV_SECTOR_SIZE - 1u;
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, bd->read(bd->ctx, last, 1u, buf));
    TEST_ASSERT_EQUAL_MEMORY(&image[last * BLOCKDEV_SECTOR_SIZE], buf, BLOCKDEV_SECTOR_SIZE);
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, bd->read(bd->ctx, 5u, 2u, buf));
    TEST_ASSERT_EQUAL_MEMORY(&image[5u * BLOCKDEV_SECTOR_SIZE], buf, 2u * BLOCKDEV_SECTOR_SIZE);
    /* beyond the end */
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_SECTOR_NOT_FOUND, bd->read(bd->ctx, last, 2u, buf));
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_SECTOR_NOT_FOUND, bd->read(bd->ctx, 0xFFFFFFFFu, 1u, buf));
}

static void test_mem_write_protected(void)
{
    fill_image(SIZE_144M);
    blockdev_mem_t d;
    TEST_ASSERT_TRUE(blockdev_mem_init(&d, image, SIZE_144M));
    const blockdev_t *bd = blockdev_mem_dev(&d);
    uint8_t buf[BLOCKDEV_SECTOR_SIZE];
    memset(buf, 0xAA, sizeof buf);
    uint8_t before = image[0];
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_WRITE_PROTECTED, bd->write(bd->ctx, 0u, 1u, buf));
    TEST_ASSERT_EQUAL_HEX8(before, image[0]);
}

/* U2b: writing back what is already there succeeds (FreeDOS FCB close rewrites unchanged directory entries); one
 * changed byte anywhere in the request refuses all of it, the image stays as it was. */
static void test_mem_write_identical(void)
{
    fill_image(SIZE_720K);
    blockdev_mem_t d;
    TEST_ASSERT_TRUE(blockdev_mem_init(&d, image, SIZE_720K));
    const blockdev_t *bd = blockdev_mem_dev(&d);
    static uint8_t buf[3 * BLOCKDEV_SECTOR_SIZE], copy[3 * BLOCKDEV_SECTOR_SIZE];
    memcpy(buf, &image[10u * BLOCKDEV_SECTOR_SIZE], sizeof buf);
    memcpy(copy, buf, sizeof copy);
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, bd->write(bd->ctx, 10u, 1u, buf));
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, bd->write(bd->ctx, 10u, 3u, buf));
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, bd->write(bd->ctx, 10u, 0u, buf));
    /* the last byte of the third sector changed */
    buf[sizeof buf - 1u] ^= 0x01u;
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_WRITE_PROTECTED, bd->write(bd->ctx, 10u, 3u, buf));
    TEST_ASSERT_EQUAL_MEMORY(copy, &image[10u * BLOCKDEV_SECTOR_SIZE], sizeof copy);
    /* the identical first two sectors alone still pass */
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, bd->write(bd->ctx, 10u, 2u, buf));
    /* beyond the end */
    uint32_t last = SIZE_720K / BLOCKDEV_SECTOR_SIZE - 1u;
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_SECTOR_NOT_FOUND, bd->write(bd->ctx, last, 2u, buf));
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_SECTOR_NOT_FOUND, bd->write(bd->ctx, 0xFFFFFFFFu, 1u, buf));
}

/* A fresh medium reports the change line once (like the RAM backend). */
static void test_mem_change_line(void)
{
    blockdev_mem_t d;
    TEST_ASSERT_TRUE(blockdev_mem_init(&d, image, SIZE_144M));
    const blockdev_t *bd = blockdev_mem_dev(&d);
    TEST_ASSERT_TRUE(bd->take_changed(bd->ctx));
    TEST_ASSERT_FALSE(bd->take_changed(bd->ctx));
}

static void test_mem_bad_size(void)
{
    blockdev_mem_t d;
    TEST_ASSERT_FALSE(blockdev_mem_init(&d, image, 1000u));
    TEST_ASSERT_FALSE(blockdev_mem_init(&d, image, 368640u)); /* 360K: not a flash floppy format */
    TEST_ASSERT_FALSE(blockdev_mem_init(&d, NULL, SIZE_144M));
}

void run_blockdev_mem_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_mem_geometry);
    RUN_TEST(test_mem_read);
    RUN_TEST(test_mem_write_protected);
    RUN_TEST(test_mem_write_identical);
    RUN_TEST(test_mem_change_line);
    RUN_TEST(test_mem_bad_size);
}
