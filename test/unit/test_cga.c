/* test/unit/test_cga.c - CGA register state and status timing (rp2atu/cga.h) unit tests. */
#include "rp2atu/cga.h"
#include <string.h>

#include "test_suites.h"
#include "unity.h"

#define CGA_INDEX 0x3D4u
#define CGA_DATA 0x3D5u
#define CGA_MODE 0x3D8u
#define CGA_COLOR 0x3D9u
#define CGA_STATUS 0x3DAu

/* One frame in CPU cycles: 912 * 262 pixel clocks / 3. */
#define FRAME_CYCLES (CGA_PIXELS_PER_LINE * CGA_LINES_PER_FRAME / 3u)
#define LINE_CYCLES (CGA_PIXELS_PER_LINE / 3u)

static void crtc_set(cga_t *v, uint8_t idx, uint8_t val)
{
    cga_write(v, CGA_INDEX, idx);
    cga_write(v, CGA_DATA, val);
}

static uint8_t crtc_get(cga_t *v, uint8_t idx)
{
    cga_write(v, CGA_INDEX, idx);
    return cga_read(v, CGA_DATA);
}

static void test_cga_timing_constants(void)
{
    TEST_ASSERT_EQUAL_UINT32(912u, CGA_PIXELS_PER_LINE);
    TEST_ASSERT_EQUAL_UINT32(262u, CGA_LINES_PER_FRAME);
    TEST_ASSERT_EQUAL_UINT32(79648u, FRAME_CYCLES);
}

static void test_cga_crtc_registers_write_and_readback(void)
{
    cga_t v;
    cga_init(&v);
    /* BIOS mode 3 values. */
    static const uint8_t mode3[16] = {0x71, 0x50, 0x5A, 0x0A, 0x1F, 0x06, 0x19, 0x1C,
                                      0x02, 0x07, 0x06, 0x07, 0x00, 0x00, 0x00, 0x00};
    for (uint8_t i = 0; i < 16u; i++) {
        crtc_set(&v, i, mode3[i]);
    }
    for (uint8_t i = 0; i < 16u; i++) {
        TEST_ASSERT_EQUAL_HEX8(mode3[i], cga_crtc_reg(&v, i));
    }
    /* Write-only registers R0-R13 read back 00h through 3D5h. */
    for (uint8_t i = 0; i < 14u; i++) {
        TEST_ASSERT_EQUAL_HEX8(0x00u, crtc_get(&v, i));
    }
    /* Cursor address R14/R15 is readable. */
    crtc_set(&v, 14, 0x07u);
    crtc_set(&v, 15, 0xD0u);
    TEST_ASSERT_EQUAL_HEX8(0x07u, crtc_get(&v, 14));
    TEST_ASSERT_EQUAL_HEX8(0xD0u, crtc_get(&v, 15));
    /* Start address R12/R13 is stored but not readable. */
    crtc_set(&v, 12, 0x01u);
    crtc_set(&v, 13, 0x40u);
    TEST_ASSERT_EQUAL_HEX8(0x01u, cga_crtc_reg(&v, 12));
    TEST_ASSERT_EQUAL_HEX8(0x40u, cga_crtc_reg(&v, 13));
    TEST_ASSERT_EQUAL_HEX8(0x00u, crtc_get(&v, 12));
}

static void test_cga_crtc_register_widths_are_masked(void)
{
    cga_t v;
    cga_init(&v);
    crtc_set(&v, 14, 0xFFu); /* cursor high: 6 bits */
    TEST_ASSERT_EQUAL_HEX8(0x3Fu, crtc_get(&v, 14));
    crtc_set(&v, 12, 0xFFu); /* start high: 6 bits */
    TEST_ASSERT_EQUAL_HEX8(0x3Fu, cga_crtc_reg(&v, 12));
    crtc_set(&v, 9, 0xFFu); /* max scan line: 5 bits */
    TEST_ASSERT_EQUAL_HEX8(0x1Fu, cga_crtc_reg(&v, 9));
    crtc_set(&v, 10, 0xFFu); /* cursor start incl. blink mode: 7 bits */
    TEST_ASSERT_EQUAL_HEX8(0x7Fu, cga_crtc_reg(&v, 10));
    crtc_set(&v, 0, 0xFFu); /* horizontal total: 8 bits */
    TEST_ASSERT_EQUAL_HEX8(0xFFu, cga_crtc_reg(&v, 0));
}

static void test_cga_light_pen_and_invalid_registers(void)
{
    cga_t v;
    cga_init(&v);
    crtc_set(&v, 16, 0x12u); /* light pen registers are read-only: write ignored */
    crtc_set(&v, 17, 0x34u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, crtc_get(&v, 16));
    TEST_ASSERT_EQUAL_HEX8(0x00u, crtc_get(&v, 17));
    TEST_ASSERT_EQUAL_HEX8(0x00u, cga_crtc_reg(&v, 16));
    crtc_set(&v, 18, 0x55u); /* no such register */
    TEST_ASSERT_EQUAL_HEX8(0x00u, crtc_get(&v, 18));
    TEST_ASSERT_EQUAL_HEX8(0x00u, cga_crtc_reg(&v, 18));
    TEST_ASSERT_EQUAL_HEX8(0x00u, cga_crtc_reg(&v, 1000u));
    /* The index register only has 5 bits: 20h + 0Eh selects R14. */
    crtc_set(&v, 14, 0x05u);
    cga_write(&v, CGA_INDEX, 0x2Eu);
    TEST_ASSERT_EQUAL_HEX8(0x05u, cga_read(&v, CGA_DATA));
}

static void test_cga_crtc_ports_mirror_through_3d0_3d7(void)
{
    cga_t v;
    cga_init(&v);
    cga_write(&v, 0x3D0u, 15u); /* even = index */
    cga_write(&v, 0x3D3u, 0x9Au); /* odd = data */
    TEST_ASSERT_EQUAL_HEX8(0x9Au, cga_crtc_reg(&v, 15));
    cga_write(&v, 0x3D6u, 15u);
    TEST_ASSERT_EQUAL_HEX8(0x9Au, cga_read(&v, 0x3D7u));
    TEST_ASSERT_EQUAL_HEX8(0x9Au, cga_read(&v, 0x3D1u));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, cga_read(&v, CGA_INDEX)); /* index register is write-only */
}

static void test_cga_mode_and_color_registers(void)
{
    cga_t v;
    cga_init(&v);
    cga_write(&v, CGA_MODE, 0x29u);
    cga_write(&v, CGA_COLOR, 0x30u);
    TEST_ASSERT_EQUAL_HEX8(0x29u, cga_mode(&v));
    TEST_ASSERT_EQUAL_HEX8(0x30u, cga_color(&v));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, cga_read(&v, CGA_MODE));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, cga_read(&v, CGA_COLOR));
}

static void test_cga_other_ports_are_harmless(void)
{
    cga_t v;
    cga_init(&v);
    cga_write(&v, 0x3DBu, 0x00u); /* light pen latch clear/set: ignored */
    cga_write(&v, 0x3DCu, 0x00u);
    cga_write(&v, 0x3DFu, 0x00u);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, cga_read(&v, 0x3DBu));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, cga_read(&v, 0x3DCu));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, cga_read(&v, 0x3DFu));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, cga_read(&v, 0x3B4u)); /* not a CGA port */
}

static void test_cga_status_starts_in_active_display(void)
{
    cga_t v;
    cga_init(&v);
    uint8_t s = cga_read(&v, CGA_STATUS);
    TEST_ASSERT_EQUAL_HEX8(0x00u, s & 0x0Fu);
    TEST_ASSERT_EQUAL_HEX8(0xF0u, s & 0xF0u); /* undriven bits read 1 */
}

/* Samples the status register once per CPU cycle over exactly one frame. */
static void test_cga_status_bits_over_one_full_frame(void)
{
    cga_t v;
    cga_init(&v);
    uint32_t inactive = 0, vretrace = 0, lightpen = 0, vr_not_inactive = 0;
    for (uint32_t i = 0; i < FRAME_CYCLES; i++) {
        uint8_t s = cga_read(&v, CGA_STATUS);
        if (s & 0x01u) {
            inactive++;
        }
        if (s & 0x08u) {
            vretrace++;
            if (!(s & 0x01u)) {
                vr_not_inactive++;
            }
        }
        if (s & 0x06u) {
            lightpen++;
        }
        cga_advance(&v, 1u);
    }
    /* Samples hit pixel clocks 0, 3, 6, ...; 912 is divisible by 3, so every line is sampled at the same
     * horizontal positions: 304 samples per line, 214 of them (h = 0..639) inside the visible window. */
    TEST_ASSERT_EQUAL_UINT32(FRAME_CYCLES - 214u * 200u, inactive);
    TEST_ASSERT_EQUAL_UINT32(CGA_VSYNC_LINES * LINE_CYCLES, vretrace);
    TEST_ASSERT_EQUAL_UINT32(16u, CGA_VSYNC_LINES);
    TEST_ASSERT_EQUAL_UINT32(0u, vr_not_inactive);
    TEST_ASSERT_EQUAL_UINT32(0u, lightpen);
    /* Back to the start of the frame. */
    TEST_ASSERT_EQUAL_HEX8(0x00u, cga_read(&v, CGA_STATUS) & 0x0Fu);
}

static void test_cga_status_line_and_retrace_boundaries(void)
{
    cga_t v;
    cga_init(&v);
    /* Pixel clock 639 visible, 640 is horizontal blanking: CPU cycle 213 -> clock 639, 214 -> 642. */
    cga_advance(&v, 213u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, cga_read(&v, CGA_STATUS) & 0x09u);
    cga_advance(&v, 1u);
    TEST_ASSERT_EQUAL_HEX8(0x01u, cga_read(&v, CGA_STATUS) & 0x09u);
    /* Next line starts visible again. */
    cga_advance(&v, LINE_CYCLES - 214u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, cga_read(&v, CGA_STATUS) & 0x09u);

    /* Line 200 (first below the visible area): inactive, not yet retrace. */
    cga_init(&v);
    cga_advance(&v, 200u * LINE_CYCLES);
    TEST_ASSERT_EQUAL_HEX8(0x01u, cga_read(&v, CGA_STATUS) & 0x09u);
    /* Vertical retrace window: lines CGA_VSYNC_START .. +15. */
    cga_init(&v);
    cga_advance(&v, CGA_VSYNC_START * LINE_CYCLES - 1u);
    TEST_ASSERT_EQUAL_HEX8(0x01u, cga_read(&v, CGA_STATUS) & 0x09u);
    cga_advance(&v, 1u);
    TEST_ASSERT_EQUAL_HEX8(0x09u, cga_read(&v, CGA_STATUS) & 0x09u);
    cga_advance(&v, CGA_VSYNC_LINES * LINE_CYCLES - 1u);
    TEST_ASSERT_EQUAL_HEX8(0x09u, cga_read(&v, CGA_STATUS) & 0x09u);
    cga_advance(&v, 1u);
    TEST_ASSERT_EQUAL_HEX8(0x01u, cga_read(&v, CGA_STATUS) & 0x09u);
}

static void test_cga_vsync_position_is_plausible(void)
{
    /* Real CGA 80x25: R7 = 28 rows * 8 scan lines = line 224; 6845 vsync width 16 lines. */
    TEST_ASSERT_EQUAL_UINT32(224u, CGA_VSYNC_START);
    TEST_ASSERT_TRUE(CGA_VSYNC_START >= CGA_VISIBLE_LINES);
    TEST_ASSERT_TRUE(CGA_VSYNC_START + CGA_VSYNC_LINES <= CGA_LINES_PER_FRAME);
}

static void test_cga_advance_large_steps_match_small_steps(void)
{
    cga_t a, b;
    cga_init(&a);
    cga_init(&b);
    /* Huge single advance (overflow-safe) equals the same amount in frame-sized pieces plus the remainder. */
    uint32_t big = 0xFFFFFFFFu;
    cga_advance(&a, big);
    uint32_t rest = big;
    while (rest >= FRAME_CYCLES) {
        cga_advance(&b, FRAME_CYCLES);
        rest -= FRAME_CYCLES;
    }
    for (uint32_t i = 0; i < rest; i++) {
        cga_advance(&b, 1u);
    }
    for (uint32_t i = 0; i < 2u * FRAME_CYCLES; i += 97u) {
        TEST_ASSERT_EQUAL_HEX8(cga_read(&b, CGA_STATUS), cga_read(&a, CGA_STATUS));
        cga_advance(&a, 97u);
        cga_advance(&b, 97u);
    }
}

static void test_cga_vram_summary(void)
{
    cga_t v;
    static uint8_t vram[CGA_VRAM_BYTES];
    char buf[80];
    cga_init(&v);
    cga_write(&v, CGA_MODE, 0x1Eu);
    cga_write(&v, CGA_COLOR, 0x2Fu);
    crtc_set(&v, 12, 0x12u);
    crtc_set(&v, 13, 0x34u);
    /* all zero: zlib.crc32(bytes(16384)) */
    TEST_ASSERT_EQUAL_INT(45, cga_vram_summary(&v, vram, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("vram crc=AB54D286 mode=1E color=2F start=1234", buf);
    /* 00h..FFh repeated: zlib.crc32(bytes(range(256)) * 64) */
    for (unsigned i = 0; i < sizeof vram; i++)
        vram[i] = (uint8_t)i;
    TEST_ASSERT_EQUAL_INT(45, cga_vram_summary(&v, vram, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("vram crc=E81722F0 mode=1E color=2F start=1234", buf);
    /* too small a buffer: -1, still terminated */
    TEST_ASSERT_EQUAL_INT(-1, cga_vram_summary(&v, vram, buf, 20));
    TEST_ASSERT_EQUAL_UINT8(0, (uint8_t)buf[19]);
}

void run_cga_tests(void)
{
    RUN_TEST(test_cga_timing_constants);
    RUN_TEST(test_cga_crtc_registers_write_and_readback);
    RUN_TEST(test_cga_crtc_register_widths_are_masked);
    RUN_TEST(test_cga_light_pen_and_invalid_registers);
    RUN_TEST(test_cga_crtc_ports_mirror_through_3d0_3d7);
    RUN_TEST(test_cga_mode_and_color_registers);
    RUN_TEST(test_cga_other_ports_are_harmless);
    RUN_TEST(test_cga_status_starts_in_active_display);
    RUN_TEST(test_cga_status_bits_over_one_full_frame);
    RUN_TEST(test_cga_status_line_and_retrace_boundaries);
    RUN_TEST(test_cga_vsync_position_is_plausible);
    RUN_TEST(test_cga_advance_large_steps_match_small_steps);
    RUN_TEST(test_cga_vram_summary);
}
