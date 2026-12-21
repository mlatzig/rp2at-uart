/* test_bios_video.c - rp2at-uart H1 task 3: INT 10h of the BIOS on the CGA text card (src/core/bios_video.c, bios.h
 * "INT 10h"): modes 2/3 (B8000h, CRTC 3D4h) and 7 (B0000h, CRTC 3B4h, 3B8h = 29h), the refused modes 0/1/4/5/6 and
 * above 7 (the card's unsupported_mode callback, BDA unchanged), the cursor, teletype with scrolling, the "not present"
 * EGA/VGA functions. The machine boots the real BIOS ROM without a drive; BIOS calls are made by a tiny program
 * ("INT 10h / CLI / HLT") at 0000:0100 as in test_bios.c. */
#include <string.h>

#include "rp2atu/bios.h"
#include "rp2atu/bios_rom.h"
#include "rp2atu/machine.h"
#include "rp2atu/pit.h"
#include "test_cga_card_helper.h"
#include "test_suites.h"
#include "unity.h"

#define PROG 0x0100u
#define PROG_END (PROG + 4u)
#define IDLE 0x0110u

static uint8_t ram[MACHINE_RAM_SIZE];
static machine_t m;
static bios_t bios;

static struct {
    unsigned calls;
    uint8_t last;
    unsigned seen[256];
    uint8_t seq;
    unsigned clears; /* supported mode sets (hint_mode 0xFF) */
} um;

/* The card records mode-set events (hint_seq/hint_mode); the last event of an INT 10h counts. */
static void poll_events(void)
{
    ru_cga_card_t *c = test_cga_state();
    if (c->hint_seq == um.seq)
        return;
    um.seq = c->hint_seq;
    if (c->hint_mode == 0xFFu) {
        um.clears++;
    } else {
        um.calls++;
        um.last = c->hint_mode;
        um.seen[c->hint_mode]++;
    }
}

static uint8_t bda8(uint32_t off) { return machine_peek8(&m, BIOS_BDA + off); }
static uint16_t bda16(uint32_t off) { return machine_peek16(&m, BIOS_BDA + off); }
static uint8_t crtc(unsigned r) { return cga_crtc_reg(&test_cga_state()->crtc, r); }
static uint16_t crtc_cursor(void) { return (uint16_t)(crtc(14) << 8 | crtc(15)); }
static uint8_t ah(void) { return (uint8_t)(m.cpu.r[REG_AX] >> 8); }
static uint8_t al(void) { return (uint8_t)m.cpu.r[REG_AX]; }
/* B8000h/B0000h window as a program reads it. */
static uint16_t cell_at(uint32_t base, unsigned row, unsigned col)
{
    return machine_peek16(&m, base + (row * 80u + col) * 2u);
}

static void idle(void)
{
    static const uint8_t idle_loop[] = {0xFB, 0xF4, 0xEB, 0xFD}; /* STI; HLT; JMP $-3 */
    machine_copy_in(&m, IDLE, idle_loop, sizeof idle_loop);
    cpu_set_sreg(&m.cpu, SEG_CS, 0u);
    m.cpu.ip = IDLE;
    m.cpu.flags |= FLAG_IF;
    m.cpu.halted = false;
    m.cpu.attn = true;
}

static void boot(void)
{
    memset(ram, 0, sizeof ram);
    machine_config_t cfg = {0u, test_cga_card()};
    machine_mem_t mem = {ram, rp2at_bios_rom, NULL};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    memset(&um, 0, sizeof um);
    um.seq = test_cga_state()->hint_seq;
    bios_init(&bios, &m);
    machine_run(&m, 50000u);
    idle();
}

static void int10(uint16_t ax, uint16_t bx, uint16_t cx, uint16_t dx)
{
    static const uint8_t tail[] = {0xFA, 0xF4}; /* CLI; HLT */
    m.cpu.r[REG_AX] = ax;
    m.cpu.r[REG_BX] = bx;
    m.cpu.r[REG_CX] = cx;
    m.cpu.r[REG_DX] = dx;
    machine_poke8(&m, PROG, 0xCDu);
    machine_poke8(&m, PROG + 1u, 0x10u);
    machine_copy_in(&m, PROG + 2u, tail, sizeof tail);
    cpu_set_sreg(&m.cpu, SEG_CS, 0u);
    m.cpu.ip = PROG;
    cpu_set_sreg(&m.cpu, SEG_SS, 0u);
    m.cpu.r[REG_SP] = 0x7000u;
    m.cpu.halted = false;
    m.cpu.attn = true;
    uint32_t done = 0u;
    while (!(m.cpu.halted && m.cpu.sreg[SEG_CS] == 0u && m.cpu.ip == PROG_END) && done < 400000u)
        done += machine_run(&m, 500u);
    TEST_ASSERT_TRUE_MESSAGE(m.cpu.halted && m.cpu.ip == PROG_END, "INT 10h did not return");
    idle();
    poll_events();
}

static void test_video_mode3_after_post(void)
{
    boot();
    TEST_ASSERT_EQUAL_HEX8(3u, bda8(BDA_VIDEO_MODE));
    TEST_ASSERT_EQUAL_UINT16(80u, bda16(BDA_VIDEO_COLUMNS));
    TEST_ASSERT_EQUAL_HEX16(0x1000u, bda16(BDA_VIDEO_PAGE_SIZE));
    TEST_ASSERT_EQUAL_HEX16(0x03D4u, bda16(BDA_CRTC_BASE));
    TEST_ASSERT_EQUAL_HEX8(0x29u, bda8(BDA_CRT_MODE_SET));
    TEST_ASSERT_EQUAL_HEX8(0x30u, bda8(BDA_CRT_PALETTE));
    TEST_ASSERT_EQUAL_HEX8(0x29u, cga_mode(&test_cga_state()->crtc)); /* 3D8h as the table has it */
    TEST_ASSERT_EQUAL_HEX8(0x71u, crtc(0));
    TEST_ASSERT_EQUAL_HEX8(0x50u, crtc(1));
    TEST_ASSERT_EQUAL_HEX8(0x1Fu, crtc(4));
    TEST_ASSERT_EQUAL_HEX8(0x06u, crtc(10));
    TEST_ASSERT_EQUAL_HEX8(0x07u, crtc(11));
    TEST_ASSERT_EQUAL_UINT8(0u, test_cga_state()->mono);
    /* the box "System Configuration" is on the screen (U2: it replaced the POST banner before INT 19h) */
    TEST_ASSERT_EQUAL_HEX8(0xC9u, machine_peek8(&m, 0xB8004u));
    TEST_ASSERT_EQUAL_HEX8(0x07u, machine_peek8(&m, 0xB8005u));
    TEST_ASSERT_EQUAL_HEX8(0x07u, machine_peek8(&m, 0xB8001u));
}

static void test_video_set_mode3_clears_and_sets_bda(void)
{
    boot();
    machine_poke16(&m, 0xB8000u, 0x1F41u);
    machine_poke16(&m, 0xBBFFEu, 0x1F42u);                       /* last cell of the 16 KB */
    int10(0x0003u, 0, 0, 0);
    TEST_ASSERT_EQUAL_HEX8(3u, bda8(BDA_VIDEO_MODE));
    TEST_ASSERT_EQUAL_UINT16(80u, bda16(BDA_VIDEO_COLUMNS));
    TEST_ASSERT_EQUAL_HEX16(0x1000u, bda16(BDA_VIDEO_PAGE_SIZE));
    TEST_ASSERT_EQUAL_HEX16(0u, bda16(BDA_VIDEO_PAGE_START));
    TEST_ASSERT_EQUAL_HEX16(0x03D4u, bda16(BDA_CRTC_BASE));
    TEST_ASSERT_EQUAL_HEX16(0x0720u, cell_at(0xB8000u, 0, 0));
    TEST_ASSERT_EQUAL_HEX16(0x0720u, machine_peek16(&m, 0xBBFFEu));
    TEST_ASSERT_EQUAL_HEX16(0u, bda16(BDA_CURSOR_POS));
    TEST_ASSERT_EQUAL_HEX16(0x0607u, bda16(BDA_CURSOR_SHAPE));
    TEST_ASSERT_EQUAL_UINT(0u, um.calls);
}

static void test_video_cursor_position_reaches_crtc(void)
{
    boot();
    int10(0x0200u, 0x0000u, 0, 0x0A14u);               /* row 10, column 20 */
    TEST_ASSERT_EQUAL_HEX16(0x0A14u, bda16(BDA_CURSOR_POS));
    TEST_ASSERT_EQUAL_HEX8(((10u * 80u + 20u) >> 8) & 0xFFu, crtc(14));
    TEST_ASSERT_EQUAL_HEX8((10u * 80u + 20u) & 0xFFu, crtc(15));
    TEST_ASSERT_EQUAL_HEX16(10u * 80u + 20u, crtc_cursor());
    int10(0x0300u, 0x0000u, 0, 0);
    TEST_ASSERT_EQUAL_HEX16(0x0A14u, m.cpu.r[REG_DX]);
    TEST_ASSERT_EQUAL_HEX16(0x0607u, m.cpu.r[REG_CX]);
    /* the snapshot of the card sees the cursor */
    ru_text_snap_t snap;
    ru_cga_card_snapshot(test_cga_state(), &snap);
    TEST_ASSERT_EQUAL_UINT8(10u, snap.cur_row);
    TEST_ASSERT_EQUAL_UINT8(20u, snap.cur_col);
    TEST_ASSERT_EQUAL_UINT8(1u, snap.cur_visible);
}

static void test_video_teletype_writes_and_scrolls(void)
{
    boot();
    int10(0x0200u, 0, 0, 0x1800u);                     /* row 24, column 0 */
    int10(0x0E58u, 0, 0, 0);                           /* 'X' */
    TEST_ASSERT_EQUAL_HEX16(0x0758u, cell_at(0xB8000u, 24, 0));
    uint16_t row1 = cell_at(0xB8000u, 1, 0);
    int10(0x0E0Au, 0, 0, 0);                           /* LF on the last line scrolls the screen up */
    TEST_ASSERT_EQUAL_HEX16(0x0758u, cell_at(0xB8000u, 23, 0));
    TEST_ASSERT_EQUAL_HEX16(0x0720u, cell_at(0xB8000u, 24, 0));
    TEST_ASSERT_EQUAL_HEX16(row1, cell_at(0xB8000u, 0, 0));
    TEST_ASSERT_EQUAL_HEX16(0x1801u, bda16(BDA_CURSOR_POS));
    TEST_ASSERT_EQUAL_HEX16(24u * 80u + 1u, crtc_cursor());
}

static void test_video_mode7_mono(void)
{
    boot();
    machine_poke16(&m, 0xB0000u, 0x7F41u);
    int10(0x0007u, 0, 0, 0);
    TEST_ASSERT_EQUAL_HEX8(7u, bda8(BDA_VIDEO_MODE));
    TEST_ASSERT_EQUAL_UINT16(80u, bda16(BDA_VIDEO_COLUMNS));
    TEST_ASSERT_EQUAL_HEX16(4096u, bda16(BDA_VIDEO_PAGE_SIZE));
    TEST_ASSERT_EQUAL_HEX16(0x03B4u, bda16(BDA_CRTC_BASE));
    TEST_ASSERT_EQUAL_HEX8(0x29u, bda8(BDA_CRT_MODE_SET));
    TEST_ASSERT_EQUAL_HEX8(0x29u, test_cga_state()->mda_mode);       /* 3B8h = 29h */
    TEST_ASSERT_EQUAL_UINT8(1u, test_cga_state()->mono);
    static const uint8_t mda[16] = {0x61, 0x50, 0x52, 0x0F, 0x19, 0x06, 0x19, 0x19,
                                    0x02, 0x0D, 0x0B, 0x0C, 0x00, 0x00, 0x00, 0x00};
    for (unsigned r = 0; r < 16u; r++)
        TEST_ASSERT_EQUAL_HEX8_MESSAGE(mda[r], crtc(r), "R0..R15 of the MDA table");
    TEST_ASSERT_EQUAL_HEX16(0x0B0Cu, bda16(BDA_CURSOR_SHAPE));
    TEST_ASSERT_EQUAL_HEX16(0x0720u, machine_peek16(&m, 0xB0000u)); /* cleared */
    TEST_ASSERT_EQUAL_HEX16(0x0720u, machine_peek16(&m, 0xB0000u + 4094u));
    TEST_ASSERT_EQUAL_HEX8(24u, bda8(BDA_VIDEO_ROWS));
    /* teletype goes to B0000h, the cursor to the CRTC behind 3B4h/3B5h */
    int10(0x0200u, 0, 0, 0x0502u);
    int10(0x0E4Du, 0, 0, 0);                           /* 'M' */
    TEST_ASSERT_EQUAL_HEX16(0x074Du, cell_at(0xB0000u, 5, 2));
    TEST_ASSERT_EQUAL_HEX16(5u * 80u + 3u, crtc_cursor());
    int10(0x0F00u, 0, 0, 0);
    TEST_ASSERT_EQUAL_HEX8(7u, al());
    TEST_ASSERT_EQUAL_HEX8(80u, ah());
    /* scrolling stays inside the 4 KB page */
    int10(0x0200u, 0, 0, 0x1800u);
    int10(0x0E0Au, 0, 0, 0);
    TEST_ASSERT_EQUAL_HEX16(0x074Du, cell_at(0xB0000u, 4, 2));
    TEST_ASSERT_EQUAL_UINT(0u, um.calls);
    /* back to mode 3: the colour face of the card again */
    int10(0x0003u, 0, 0, 0);
    TEST_ASSERT_EQUAL_HEX8(3u, bda8(BDA_VIDEO_MODE));
    TEST_ASSERT_EQUAL_HEX16(0x03D4u, bda16(BDA_CRTC_BASE));
    TEST_ASSERT_EQUAL_UINT8(0u, test_cga_state()->mono);
    TEST_ASSERT_EQUAL_HEX8(0x71u, crtc(0));
    TEST_ASSERT_EQUAL_HEX16(0x0720u, cell_at(0xB8000u, 0, 0));
}

static void test_video_unsupported_modes(void)
{
    static const uint8_t modes[] = {0, 1, 4, 5, 6, 8, 0x0D, 0x13, 0x7F};
    boot();
    int10(0x0200u, 0, 0, 0x0305u);
    machine_poke16(&m, 0xB8000u + 160u * 12u, 0x1E43u);
    for (unsigned i = 0; i < sizeof modes; i++) {
        unsigned before = um.calls;
        int10((uint16_t)modes[i], 0, 0, 0);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(before + 1u, um.calls, "event recorded");
        TEST_ASSERT_EQUAL_HEX8(modes[i], um.last);
        TEST_ASSERT_EQUAL_HEX8(3u, bda8(BDA_VIDEO_MODE));          /* BDA unchanged */
        TEST_ASSERT_EQUAL_UINT16(80u, bda16(BDA_VIDEO_COLUMNS));
        TEST_ASSERT_EQUAL_HEX16(0x1000u, bda16(BDA_VIDEO_PAGE_SIZE));
        TEST_ASSERT_EQUAL_HEX8(0x29u, bda8(BDA_CRT_MODE_SET));
        TEST_ASSERT_EQUAL_HEX16(0x0305u, bda16(BDA_CURSOR_POS));    /* screen and cursor untouched */
        TEST_ASSERT_EQUAL_HEX16(0x1E43u, machine_peek16(&m, 0xB8000u + 160u * 12u));
        TEST_ASSERT_EQUAL_HEX8(0x29u, cga_mode(&test_cga_state()->crtc));
    }
    /* bit 7 (keep the memory) does not make a mode supported or unsupported */
    unsigned before = um.calls;
    int10(0x0084u, 0, 0, 0);
    TEST_ASSERT_EQUAL_UINT(before + 1u, um.calls);
    TEST_ASSERT_EQUAL_HEX8(4u, um.last);
    /* a supported mode set records the clear event */
    unsigned clears = um.clears;
    int10(0x0003u, 0, 0, 0);
    TEST_ASSERT_EQUAL_UINT(clears + 1u, um.clears);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, test_cga_state()->hint_mode);
    TEST_ASSERT_EQUAL_HEX8(3u, bda8(BDA_VIDEO_MODE));
}

/* AH=10h-12h and 1Ah are not there: AL/BL stay as the caller had them, so programs see a plain CGA. */
static void test_video_ega_vga_functions_absent(void)
{
    boot();
    int10(0x1200u, 0x0010u, 0x1234u, 0x5678u);         /* AH=12h BL=10h: EGA information */
    TEST_ASSERT_EQUAL_HEX8(0x10u, (uint8_t)m.cpu.r[REG_BX]);   /* BL unchanged (an EGA returns 0..3 here) */
    TEST_ASSERT_EQUAL_HEX8(0x00u, al());
    TEST_ASSERT_EQUAL_HEX16(0x1234u, m.cpu.r[REG_CX]);
    int10(0x1A00u, 0x0000u, 0, 0);                     /* AH=1Ah: VGA display combination */
    TEST_ASSERT_NOT_EQUAL(0x1Au, al());                /* AL = 1Ah would mean "present" */
    TEST_ASSERT_EQUAL_HEX8(0x00u, al());
    int10(0x1000u, 0, 0, 0);
    TEST_ASSERT_EQUAL_UINT(0u, um.calls);
    TEST_ASSERT_EQUAL_HEX8(3u, bda8(BDA_VIDEO_MODE));
}

/* The functions of a CGA text BIOS that remain: palette register, string write, page select. */
static void test_video_palette_and_pages(void)
{
    boot();
    int10(0x0B00u, 0x0004u, 0, 0);                     /* background/border = 4 */
    TEST_ASSERT_EQUAL_HEX8(0x24u, bda8(BDA_CRT_PALETTE));
    TEST_ASSERT_EQUAL_HEX8(0x24u, cga_color(&test_cga_state()->crtc));
    int10(0x0501u, 0, 0, 0);                           /* page 1: start address R12/R13 = 0800h */
    TEST_ASSERT_EQUAL_HEX8(1u, bda8(BDA_VIDEO_PAGE));
    TEST_ASSERT_EQUAL_HEX16(0x1000u, bda16(BDA_VIDEO_PAGE_START));
    TEST_ASSERT_EQUAL_HEX8(0x08u, crtc(12));
    TEST_ASSERT_EQUAL_HEX8(0x00u, crtc(13));
    int10(0x0E5Au, 0, 0, 0);                           /* 'Z' to page 1 */
    TEST_ASSERT_EQUAL_HEX8('Z', machine_peek8(&m, 0xB8000u + 0x1000u));
    int10(0x0500u, 0, 0, 0);
    TEST_ASSERT_EQUAL_HEX8(0x00u, crtc(12));
}

/* ---- BEL (U2 task 3, bios.h "POST beep") ---- */

static unsigned spk_calls;
static void spk_hook(void *ctx, machine_t *mm)
{
    (void)ctx;
    (void)mm;
    spk_calls++;
}

static void run_ms(unsigned ms)
{
    uint64_t end = machine_cycles(&m) + (uint64_t)ms * 4773u;
    while (machine_cycles(&m) < end)
        machine_run(&m, 5000u);
}

static void port_out(uint16_t port, uint8_t v) { m.cpu.bus.out8(m.cpu.bus.ctx, port, v); }

/* BEL starts the 0533h beep (no character, no cursor move); a second BEL during it only moves its end (no hook call,
 * no new beep); bios_poll ends it after 100 ms of device time from the last BEL. */
static void test_video_bel_beeps(void)
{
    boot();
    TEST_ASSERT_EQUAL_UINT32(1u, bios.beeps);              /* the POST beep ... */
    TEST_ASSERT_EQUAL_HEX8(0u, m.port61 & 3u);              /* ... ended by INT 19h */
    TEST_ASSERT_FALSE(bios.beep_on);
    machine_set_speaker_hook(&m, spk_hook, NULL);
    spk_calls = 0;
    uint16_t cur = bda16(BDA_CURSOR_POS);
    int10(0x0E07u, 0u, 0u, 0u);
    TEST_ASSERT_EQUAL_HEX16(cur, bda16(BDA_CURSOR_POS));
    TEST_ASSERT_EQUAL_UINT32(2u, bios.beeps);
    TEST_ASSERT_TRUE(bios.beep_on);
    TEST_ASSERT_EQUAL_HEX8(3u, m.port61 & 3u);
    TEST_ASSERT_EQUAL_UINT8(3u, pit_mode(&m.pit, 2u));
    TEST_ASSERT_EQUAL_UINT32(BIOS_BEEP_COUNT, pit_reload(&m.pit, 2u));
    const unsigned calls = spk_calls;
    TEST_ASSERT_TRUE(calls >= 2u);
    run_ms(60);
    bios_poll(&bios);
    TEST_ASSERT_EQUAL_HEX8(3u, m.port61 & 3u);              /* 60 ms: still on */
    int10(0x0E07u, 0u, 0u, 0u);                            /* second BEL: extends */
    TEST_ASSERT_EQUAL_UINT32(2u, bios.beeps);
    TEST_ASSERT_EQUAL_UINT(calls, spk_calls);
    run_ms(70);
    bios_poll(&bios);
    TEST_ASSERT_EQUAL_HEX8(3u, m.port61 & 3u);              /* 130 ms after the first, 70 after the second */
    run_ms(40);
    bios_poll(&bios);
    TEST_ASSERT_EQUAL_HEX8(0u, m.port61 & 3u);
    TEST_ASSERT_FALSE(bios.beep_on);
    TEST_ASSERT_EQUAL_UINT(calls + 1u, spk_calls);         /* the end: one write to 61h */
    TEST_ASSERT_EQUAL_UINT8(3u, pit_mode(&m.pit, 2u));      /* channel 2 stays in mode 3 with 0533h */
    TEST_ASSERT_EQUAL_UINT32(BIOS_BEEP_COUNT, pit_reload(&m.pit, 2u));
    bios_poll(&bios);                                      /* nothing more */
    TEST_ASSERT_EQUAL_UINT(calls + 1u, spk_calls);
    int10(0x0E07u, 0u, 0u, 0u);                            /* a new beep after the end */
    TEST_ASSERT_EQUAL_UINT32(3u, bios.beeps);
    run_ms(150);
    int10(0x0E41u, 0u, 0u, 0u);                            /* any BIOS call ends a due beep too (no poll) */
    TEST_ASSERT_EQUAL_HEX8(0u, m.port61 & 3u);
}

/* a program that reprograms channel 2 during the beep keeps its tone */
static void test_video_bel_keeps_program_tone(void)
{
    boot();
    int10(0x0E07u, 0u, 0u, 0u);
    port_out(0x43u, 0xB6u);
    port_out(0x42u, 0x00u);
    port_out(0x42u, 0x10u);                                /* 1000h */
    run_ms(150);
    bios_poll(&bios);
    TEST_ASSERT_FALSE(bios.beep_on);
    TEST_ASSERT_EQUAL_HEX8(3u, m.port61 & 3u);
    TEST_ASSERT_EQUAL_UINT32(0x1000u, pit_reload(&m.pit, 2u));
}

void run_bios_video_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_video_mode3_after_post);
    RUN_TEST(test_video_bel_beeps);
    RUN_TEST(test_video_bel_keeps_program_tone);
    RUN_TEST(test_video_set_mode3_clears_and_sets_bda);
    RUN_TEST(test_video_cursor_position_reaches_crtc);
    RUN_TEST(test_video_teletype_writes_and_scrolls);
    RUN_TEST(test_video_mode7_mono);
    RUN_TEST(test_video_unsupported_modes);
    RUN_TEST(test_video_ega_vga_functions_absent);
    RUN_TEST(test_video_palette_and_pages);
}
