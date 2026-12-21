/* test/unit/test_cga_card.c - rp2at-uart H1 task 2: the CGA text card (rp2atu/cga_card.h) on a machine: VRAM window and
 * mirrors, the MDA window, one 6845 on 3B4h/3B5h and 3D4h/3D5h, the text snapshot (start address, cursor), the status
 * ports following the device time. The 6845 register model itself is tested in test_cga.c. */
#include <string.h>

#include "rp2atu/cga_card.h"
#include "rp2atu/machine.h"
#include "test_cga_card_helper.h"
#include "test_suites.h"
#include "unity.h"

static uint8_t ram[MACHINE_RAM_SIZE];
static uint8_t rom[MACHINE_ROM_SIZE];
static machine_t m;
static ru_cga_card_t *card;

/* Machine with the card and a program that spins (JMP $) at 0000:0100. */
static void setup(void)
{
    memset(ram, 0, sizeof ram);
    memset(rom, 0, sizeof rom);
    static const uint8_t reset_jump[] = {0xEA, 0x00, 0x01, 0x00, 0x00}; /* JMP FAR 0000:0100 */
    memcpy(&rom[0xFFF0], reset_jump, sizeof reset_jump);
    ram[0x100] = 0xEB; /* JMP $ */
    ram[0x101] = 0xFE;
    machine_config_t cfg = {0u, test_cga_card()};
    machine_mem_t mem = {ram, rom, NULL};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    card = test_cga_state();
}

static uint8_t io_in(uint16_t p) { return m.cpu.bus.in8(m.cpu.bus.ctx, p); }
static void io_out(uint16_t p, uint8_t v) { m.cpu.bus.out8(m.cpu.bus.ctx, p, v); }
static void crtc(uint16_t index_port, uint8_t i, uint8_t v)
{
    io_out(index_port, i);
    io_out((uint16_t)(index_port + 1u), v);
}

static void test_card_vram_window_and_mirror(void)
{
    setup();
    machine_poke8(&m, 0xB8000u, 0x41u);
    machine_poke8(&m, 0xB8001u, 0x1Fu);
    TEST_ASSERT_EQUAL_HEX8(0x41u, card->vram[0]);
    TEST_ASSERT_EQUAL_HEX8(0x1Fu, card->vram[1]);
    TEST_ASSERT_EQUAL_HEX8(0x41u, machine_peek8(&m, 0xBC000u)); /* mirrored: 16 KB at B8000h-BFFFFh */
    machine_poke8(&m, 0xBFFFFu, 0x77u);
    TEST_ASSERT_EQUAL_HEX8(0x77u, card->vram[0x3FFF]);
    TEST_ASSERT_EQUAL_HEX8(0x77u, machine_peek8(&m, 0xBBFFFu));
    TEST_ASSERT_EQUAL_UINT32(3u, card->writes);
    /* 16-bit access inside the window: low byte first */
    machine_poke16(&m, 0xB8100u, 0x1F42u);
    TEST_ASSERT_EQUAL_HEX8(0x42u, card->vram[0x100]);
    TEST_ASSERT_EQUAL_HEX8(0x1Fu, card->vram[0x101]);
    TEST_ASSERT_EQUAL_HEX16(0x1F42u, machine_peek16(&m, 0xB8100u));
    /* a word at the card's last byte: second byte on open bus */
    TEST_ASSERT_EQUAL_HEX16(0xFF77u, machine_peek16(&m, 0xBFFFFu));
    /* below and above: not the card */
    machine_poke8(&m, 0xAFFFFu, 0x11u);
    machine_poke8(&m, 0xC0000u, 0x11u);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, machine_peek8(&m, 0xAFFFFu));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, machine_peek8(&m, 0xC0000u));
}

static void test_card_mda_window_shows_first_4k(void)
{
    setup();
    machine_poke8(&m, 0xB8010u, 0x5Au);
    TEST_ASSERT_EQUAL_HEX8(0x5Au, machine_peek8(&m, 0xB0010u));
    TEST_ASSERT_EQUAL_HEX8(0x5Au, machine_peek8(&m, 0xB1010u)); /* mirrored every 4 KB */
    TEST_ASSERT_EQUAL_HEX8(0x5Au, machine_peek8(&m, 0xB7010u));
    machine_poke8(&m, 0xB0FFFu, 0x66u);
    TEST_ASSERT_EQUAL_HEX8(0x66u, card->vram[0xFFF]);
    machine_poke8(&m, 0xB2020u, 0x33u);
    TEST_ASSERT_EQUAL_HEX8(0x33u, card->vram[0x020]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, card->vram[0x1000]); /* the MDA window never reaches above 4 KB */
}

static void test_card_crtc_ports_cursor_in_snapshot(void)
{
    setup();
    crtc(0x3D4u, 14u, 0x00u);            /* R14/R15 = cell 80 * 3 + 5 = 245 */
    crtc(0x3D4u, 15u, 245u);
    TEST_ASSERT_EQUAL_HEX8(245u, io_in(0x3D5u)); /* R15 reads back */
    TEST_ASSERT_EQUAL_HEX8(0xFFu, io_in(0x3D4u)); /* index is write-only */
    crtc(0x3D4u, 10u, 0x06u);            /* normal cursor lines 6..7 */
    crtc(0x3D4u, 11u, 0x07u);
    ru_text_snap_t s;
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8(3u, s.cur_row);
    TEST_ASSERT_EQUAL_UINT8(5u, s.cur_col);
    TEST_ASSERT_EQUAL_UINT8(1u, s.cur_visible);
    TEST_ASSERT_EQUAL_UINT8(80u, s.cols);
    TEST_ASSERT_EQUAL_UINT8(0u, s.mono);
    /* the same through the mirror ports 3D0h/3D1h and 3D6h/3D7h */
    io_out(0x3D6u, 15u);
    io_out(0x3D7u, 10u);
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8(0u, s.cur_row);
    TEST_ASSERT_EQUAL_UINT8(10u, s.cur_col);
    /* the cursor beyond the 25th row is not shown */
    crtc(0x3D4u, 14u, 0x08u);
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8(0u, s.cur_visible);
}

static void test_card_cursor_hidden_rules(void)
{
    setup();
    crtc(0x3D4u, 14u, 0x00u);
    crtc(0x3D4u, 15u, 0x00u);
    ru_text_snap_t s;
    crtc(0x3D4u, 10u, 0x06u);
    crtc(0x3D4u, 11u, 0x07u);
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8(1u, s.cur_visible);
    crtc(0x3D4u, 10u, 0x20u); /* R10 bits 6/5 = 01: cursor off */
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8(0u, s.cur_visible);
    crtc(0x3D4u, 10u, 0x46u); /* 10: blink 1/16 - still on */
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8(1u, s.cur_visible);
    crtc(0x3D4u, 10u, 0x60u); /* 11: blink 1/32 - still on, start 0 */
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8(1u, s.cur_visible);
    crtc(0x3D4u, 10u, 0x08u); /* start line 8 > end line 7: off */
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8(0u, s.cur_visible);
    crtc(0x3D4u, 10u, 0x07u); /* start = end: one line, on */
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8(1u, s.cur_visible);
}

static void test_card_start_address_moves_the_snapshot(void)
{
    setup();
    machine_poke8(&m, 0xB8000u, 'A'); /* cell 0 */
    machine_poke8(&m, 0xB8001u, 0x07u);
    machine_poke8(&m, 0xB8000u + 2u * 80u, 'B'); /* cell 80 = row 1 */
    machine_poke8(&m, 0xB8001u + 2u * 80u, 0x1Fu);
    ru_text_snap_t s;
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8('A', s.ch[0][0]);
    TEST_ASSERT_EQUAL_UINT8(0x07u, s.at[0][0]);
    TEST_ASSERT_EQUAL_UINT8('B', s.ch[1][0]);
    TEST_ASSERT_EQUAL_UINT8(0x1Fu, s.at[1][0]);
    crtc(0x3D4u, 12u, 0x00u); /* start = 80 cells: 'B' is row 0 */
    crtc(0x3D4u, 13u, 80u);
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8('B', s.ch[0][0]);
    TEST_ASSERT_EQUAL_UINT8(0x1Fu, s.at[0][0]);
    TEST_ASSERT_EQUAL_UINT8(0u, s.ch[1][0]);
    /* the cursor is relative to the start */
    crtc(0x3D4u, 15u, 80u + 7u);
    crtc(0x3D4u, 10u, 0x06u);
    crtc(0x3D4u, 11u, 0x07u);
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8(0u, s.cur_row);
    TEST_ASSERT_EQUAL_UINT8(7u, s.cur_col);
    /* the start address wraps at 16 KB: 8192 cells; 8191 shows the last cell, then cell 0 */
    machine_poke8(&m, 0xB8000u + 2u * 8191u, 'Z');
    crtc(0x3D4u, 12u, 0x1Fu);
    crtc(0x3D4u, 13u, 0xFFu);
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8('Z', s.ch[0][0]);
    TEST_ASSERT_EQUAL_UINT8('A', s.ch[0][1]);
    /* blink enable = 3D8h bit 5 */
    TEST_ASSERT_EQUAL_UINT8(0u, s.blink);
    io_out(0x3D8u, 0x29u);
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8(1u, s.blink);
    io_out(0x3D8u, 0x09u);
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8(0u, s.blink);
}

static void test_card_mono_mode_uses_3b4_and_4k(void)
{
    setup();
    machine_poke8(&m, 0xB0000u, 'M');
    machine_poke8(&m, 0xB0001u, 0x07u);
    machine_poke8(&m, 0xB0000u + 2u * 2047u, 'E'); /* the last cell of the 4 KB page */
    io_out(0x3B8u, 0x29u);                          /* mode 7 text, blink on */
    TEST_ASSERT_EQUAL_UINT8(1u, card->mono);
    TEST_ASSERT_EQUAL_HEX8(0x29u, card->mda_mode);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, io_in(0x3B8u)); /* write-only */
    crtc(0x3B4u, 14u, 0x00u);                     /* the one 6845 through 3B4h/3B5h */
    crtc(0x3B4u, 15u, 81u);
    TEST_ASSERT_EQUAL_HEX8(81u, io_in(0x3B5u));
    TEST_ASSERT_EQUAL_HEX8(81u, io_in(0x3D5u)); /* the same register through the colour ports */
    TEST_ASSERT_EQUAL_HEX8(81u, cga_crtc_reg(&card->crtc, 15u));
    crtc(0x3B4u, 10u, 0x0Bu);
    crtc(0x3B4u, 11u, 0x0Cu);
    ru_text_snap_t s;
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8(1u, s.mono);
    TEST_ASSERT_EQUAL_UINT8('M', s.ch[0][0]);
    TEST_ASSERT_EQUAL_UINT8(1u, s.cur_row);
    TEST_ASSERT_EQUAL_UINT8(1u, s.cur_col);
    TEST_ASSERT_EQUAL_UINT8(1u, s.cur_visible);
    TEST_ASSERT_EQUAL_UINT8(1u, s.blink);
    /* the start address wraps at 4 KB (2048 cells) */
    crtc(0x3B4u, 12u, 0x07u);
    crtc(0x3B4u, 13u, 0xFFu);
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8('E', s.ch[0][0]);
    TEST_ASSERT_EQUAL_UINT8('M', s.ch[0][1]);
    /* a CGA mode set (3D8h) switches back to the 16 KB view */
    io_out(0x3D8u, 0x09u);
    TEST_ASSERT_EQUAL_UINT8(0u, card->mono);
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8(0u, s.mono);
    TEST_ASSERT_EQUAL_UINT8(0u, s.blink);
    /* 3B8h without bit 0 (blanking the screen) does not change the view; a reset clears it */
    io_out(0x3B8u, 0x29u);
    io_out(0x3B8u, 0x28u);
    TEST_ASSERT_EQUAL_UINT8(1u, card->mono);
    machine_reset(&m);
    TEST_ASSERT_EQUAL_UINT8(0u, card->mono);
    TEST_ASSERT_EQUAL_HEX8(0x00u, card->mda_mode);
}

/* 3DAh/3BAh follow the device time: over two frames of spinning the status shows display-inactive (bit 0) and
 * vertical retrace (bit 3), and the MDA status mirrors bit 0. */
static void test_card_status_follows_device_time(void)
{
    setup();
    unsigned inactive = 0, active = 0, vsync = 0, mda_inactive = 0;
    for (unsigned i = 0; i < 170u; i++) {
        machine_run(&m, 997u);
        uint8_t s = io_in(0x3DAu);
        if ((s & 0x01u) != 0u)
            inactive++;
        else
            active++;
        if ((s & 0x08u) != 0u)
            vsync++;
        TEST_ASSERT_EQUAL_HEX8(0xF0u, s & 0xF0u);
        if ((io_in(0x3BAu) & 0x01u) != 0u)
            mda_inactive++;
    }
    TEST_ASSERT_TRUE(inactive > 10u);
    TEST_ASSERT_TRUE(active > 10u);
    TEST_ASSERT_TRUE(vsync > 0u);
    TEST_ASSERT_TRUE(mda_inactive > 10u);
    /* a 16-bit read of 3DAh/3DBh is two byte reads; 3DBh reads FFh */
    TEST_ASSERT_EQUAL_HEX8(0xFFu, (uint8_t)(m.cpu.bus.in16(m.cpu.bus.ctx, 0x3DAu) >> 8));
}

/* The mode-set events and the change counter reach the snapshot; CRTC/mode register writes count as changes. */
static void test_card_hint_events_and_change_seq(void)
{
    setup();
    ru_text_snap_t s;
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8(0u, s.hint_seq);
    card->hint_mode = 4u;
    card->hint_seq++;
    ru_cga_card_snapshot(card, &s);
    TEST_ASSERT_EQUAL_UINT8(1u, s.hint_seq);
    TEST_ASSERT_EQUAL_UINT8(4u, s.hint_mode);
    uint32_t w = card->writes;
    io_out(0x3D4u, 10u);
    TEST_ASSERT_EQUAL_UINT32(w + 1u, card->writes);
    io_out(0x3D8u, 0x29u);
    io_out(0x3B8u, 0x29u);
    io_out(0x3D9u, 0x30u);
    TEST_ASSERT_EQUAL_UINT32(w + 4u, card->writes);
}

void run_cga_card_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_card_vram_window_and_mirror);
    RUN_TEST(test_card_mda_window_shows_first_4k);
    RUN_TEST(test_card_crtc_ports_cursor_in_snapshot);
    RUN_TEST(test_card_cursor_hidden_rules);
    RUN_TEST(test_card_start_address_moves_the_snapshot);
    RUN_TEST(test_card_mono_mode_uses_3b4_and_4k);
    RUN_TEST(test_card_status_follows_device_time);
    RUN_TEST(test_card_hint_events_and_change_seq);
}
