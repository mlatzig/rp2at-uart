/* CGA card; no COM/EGA/graphics tests (H1 task 3).
 * test_bios.c - the BIOS (rp2atu/bios.h) - ROM stub from tools/mkbios.py plus the C side,
 * executed on the real CPU core in a test machine (the AT with the CGA text card, no extended memory, no drives attached). The
 * AT-specific services (POST details, INT 15h, CMOS clock): test_bios_at.c; INT 10h modes: test_bios_video.c.
 * Video RAM is read as the program sees it (machine_peek8 at B8000h, through the card).
 *
 * Every test boots the machine from reset (F000:FFF0) into the BIOS's INT 19h key wait ("Boot failed - press a key
 * to retry", no drive attached) and then moves the CPU to an idle loop at 0000:0110 (so typed keys reach the test,
 * not the boot retry). BIOS calls are then made by a tiny program at 0000:0100 ("INT nn / CLI / HLT"), entered by
 * loading CS:IP directly; call_int() runs the machine until that program has halted. INT 13h/19h: test_bios_disk.c. */
#include <stdio.h>
#include <string.h>

#include "rp2atu/bios.h"
#include "rp2atu/bios_rom.h"
#include "rp2atu/machine.h"
#include "test_cachebus.h"
#include "test_cga_card_helper.h"
#include "test_suites.h"
#include "unity.h"

static uint8_t ram[MACHINE_RAM_SIZE];  /* RAM array, or the simulated PSRAM behind the cache bus */
static machine_t m;
static bios_t bios;
static bool on_cache;       /* run_bios_cache_tests: the machine on the cache bus (test_cachebus.h) */
static test_cachebus_t cb;
static bool boot_halted; /* CPU state right after boot (before idle()): halted in F000 with IF = 1 */

#define CPU_HZ 4772727u
#define TICK_CYCLES (65536u * 4u) /* one 18.2 Hz timer tick in CPU cycles */
#define PROG 0x0100u
#define PROG_END (PROG + 4u)      /* IP after INT nn / CLI / HLT */
#define IDLE 0x0110u              /* STI / HLT / JMP back: idle loop with interrupts on between BIOS calls */
#define COUNTER 0x0500u           /* counters written by the hook handlers below */
#define OLDVEC 0x0504u

static uint16_t rd16(uint32_t a) { return machine_peek16(&m, a); }
static void wr16(uint32_t a, uint16_t v) { machine_poke16(&m, a, v); }
static uint8_t bda8(uint32_t off) { return machine_peek8(&m, BIOS_BDA + off); }
static uint16_t bda16(uint32_t off) { return rd16(BIOS_BDA + off); }
static uint8_t crtc(unsigned r) { return cga_crtc_reg(&test_cga_state()->crtc, r); }
/* Byte off of the B8000h window as a program reads it (through the card). */
static uint8_t vram_at(uint32_t off) { return machine_peek8(&m, 0xB8000u + off); }
static uint16_t crtc_cursor(void) { return (uint16_t)(crtc(14) << 8 | crtc(15)); }
static uint16_t crtc_start(void) { return (uint16_t)(crtc(12) << 8 | crtc(13)); }
static uint8_t ah(void) { return (uint8_t)(m.cpu.r[REG_AX] >> 8); }
static uint8_t al(void) { return (uint8_t)m.cpu.r[REG_AX]; }

static void idle(void);

static void boot(void)
{
    static const uint8_t idle_loop[] = {0xFB, 0xF4, 0xEB, 0xFD}; /* STI; HLT; JMP $-3 */
    memset(ram, 0, sizeof ram);
    if (on_cache) {
        test_cachebus_machine_init(&cb, &m, ram, rp2at_bios_rom);
    } else {
        machine_config_t cfg = {0u, test_cga_card()};
        machine_mem_t mem = {ram, rp2at_bios_rom, NULL};
        TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    }
    bios_init(&bios, &m);
    machine_run(&m, 50000u);
    machine_copy_in(&m, IDLE, idle_loop, sizeof idle_loop);
    boot_halted = m.cpu.halted && m.cpu.sreg[SEG_CS] == 0xF000u && (m.cpu.flags & FLAG_IF) != 0u;
    /* the POST turns NumLock on; these keyboard tests expect the flags of a POST without it */
    machine_poke8(&m, BIOS_BDA + BDA_KB_FLAGS, 0u);
    idle(); /* leave the INT 19h key wait */
}

static bool prog_done(void)
{
    return m.cpu.halted && m.cpu.sreg[SEG_CS] == 0u && m.cpu.ip == PROG_END;
}

/* Starts "INT vec / CLI / HLT" at 0000:0100 with the registers as they are now (stack 0000:7000). */
static void start_int(uint8_t vec)
{
    static const uint8_t tail[] = {0xFA, 0xF4};             /* CLI; HLT */
    static const uint8_t idle[] = {0xFB, 0xF4, 0xEB, 0xFD}; /* STI; HLT; JMP $-3 */
    machine_poke8(&m, PROG, 0xCD);
    machine_poke8(&m, PROG + 1u, vec);
    machine_copy_in(&m, PROG + 2u, tail, sizeof tail);
    machine_copy_in(&m, IDLE, idle, sizeof idle);
    cpu_set_sreg(&m.cpu, SEG_CS, 0u);
    m.cpu.ip = PROG;
    cpu_set_sreg(&m.cpu, SEG_SS, 0u);
    m.cpu.r[REG_SP] = 0x7000u;
    m.cpu.halted = false;
    m.cpu.attn = true;
}

static bool run_until_done(uint32_t max_cycles)
{
    uint32_t done = 0u;
    while (!prog_done() && done < max_cycles)
        done += machine_run(&m, 500u);
    return prog_done();
}

/* Back to an idle loop with interrupts enabled (keyboard and timer keep working); CF/ZF stay as returned. */
static void idle(void)
{
    cpu_set_sreg(&m.cpu, SEG_CS, 0u);
    m.cpu.ip = IDLE;
    m.cpu.flags |= FLAG_IF;
    m.cpu.halted = false;
    m.cpu.attn = true;
}

static void call_int(uint8_t vec)
{
    start_int(vec);
    TEST_ASSERT_TRUE_MESSAGE(run_until_done(200000u), "BIOS call did not return");
    idle();
}

static void int10(uint16_t ax, uint16_t bx, uint16_t cx, uint16_t dx)
{
    m.cpu.r[REG_AX] = ax;
    m.cpu.r[REG_BX] = bx;
    m.cpu.r[REG_CX] = cx;
    m.cpu.r[REG_DX] = dx;
    call_int(0x10);
}

/* Text cell (char | attr << 8) of page 0 in an 80-column mode. */
static uint16_t cell(unsigned row, unsigned col)
{
    uint32_t o = (row * 80u + col) * 2u;
    return (uint16_t)(vram_at(o) | (vram_at(o + 1u) << 8));
}

static bool screen_contains(const char *text)
{
    size_t n = strlen(text);
    for (unsigned row = 0; row < 25u; row++) {
        char line[81];
        for (unsigned col = 0; col < 80u; col++)
            line[col] = (char)vram_at((row * 80u + col) * 2u);
        line[80] = '\0';
        for (unsigned col = 0; col + n <= 80u; col++)
            if (memcmp(&line[col], text, n) == 0)
                return true;
    }
    return false;
}

/* Feeds scancodes and lets INT 09h process each one. */
static void keys(const uint8_t *codes, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        TEST_ASSERT_TRUE(machine_key(&m, codes[i]));
        machine_run(&m, 5000u);
    }
}
static void tap(uint8_t make)
{
    uint8_t c[2] = {make, (uint8_t)(make | 0x80u)};
    keys(c, 2);
}

/* INT 16h AH=00h: next key from the buffer (must not block). */
static uint16_t read_key(void)
{
    m.cpu.r[REG_AX] = 0x0000u;
    call_int(0x16);
    return m.cpu.r[REG_AX];
}

static bool key_available(void)
{
    m.cpu.r[REG_AX] = 0x0100u;
    call_int(0x16);
    return (m.cpu.flags & FLAG_ZF) == 0u;
}

/* ---- ROM layout ---- */

static void test_bios_rom_layout(void)
{
    const uint8_t *rom = rp2at_bios_rom;
    uint32_t sum = 0;
    for (uint32_t i = 0; i < 65536u; i++)
        sum += rom[i];
    TEST_ASSERT_EQUAL_HEX8(0u, (uint8_t)sum);                 /* checksum byte at FFFFh */
    TEST_ASSERT_EQUAL_HEX8(0xEAu, rom[0xFFF0]);               /* JMP FAR F000:E05B */
    TEST_ASSERT_EQUAL_HEX16(BIOS_OFF_RESET, (uint16_t)(rom[0xFFF1] | rom[0xFFF2] << 8));
    TEST_ASSERT_EQUAL_HEX16(0xF000u, (uint16_t)(rom[0xFFF3] | rom[0xFFF4] << 8));
    TEST_ASSERT_EQUAL_HEX8(0xFCu, rom[0xFFFE]);               /* model byte AT */
    bool seen[BIOS_FN_COUNT] = {false};
    for (unsigned i = 0; i < BIOS_ROM_ENTRY_COUNT; i++) {
        const bios_rom_entry_t *e = &rp2at_bios_entries[i];
        TEST_ASSERT_EQUAL_HEX8(0xE6u, rom[e->off]);
        TEST_ASSERT_EQUAL_HEX8(0xEEu, rom[e->off + 1u]);
        TEST_ASSERT_TRUE(e->fn < BIOS_FN_COUNT);
        TEST_ASSERT_FALSE(seen[e->fn]);
        seen[e->fn] = true;
        if (i > 0)
            TEST_ASSERT_TRUE(rp2at_bios_entries[i - 1].off < e->off);
    }
    TEST_ASSERT_EQUAL_HEX32(0xF000u << 16 | BIOS_OFF_INT08, rp2at_bios_ivt[0x08]);
    TEST_ASSERT_EQUAL_HEX32(0xF000u << 16 | BIOS_OFF_INT09, rp2at_bios_ivt[0x09]);
    TEST_ASSERT_EQUAL_HEX32(0xF000u << 16 | BIOS_OFF_INT10, rp2at_bios_ivt[0x10]);
    TEST_ASSERT_EQUAL_HEX32(0xF000u << 16 | BIOS_OFF_INT16, rp2at_bios_ivt[0x16]);
    TEST_ASSERT_EQUAL_HEX32(0xF000u << 16 | BIOS_OFF_DUMMY_IRET, rp2at_bios_ivt[0x1C]);
    TEST_ASSERT_EQUAL_HEX32(0xF000u << 16 | BIOS_OFF_VIDEO_PARMS, rp2at_bios_ivt[0x1D]);
    TEST_ASSERT_EQUAL_HEX32(0u, rp2at_bios_ivt[0x1F]);
    TEST_ASSERT_EQUAL_HEX8(0xCFu, rom[BIOS_OFF_DUMMY_IRET]);
    TEST_ASSERT_EQUAL_HEX8(0xCFu, rom[BIOS_OFF_INT05]);
}

/* ---- reset / init ---- */

static void test_bios_reset_reaches_boot(void)
{
    boot();
    TEST_ASSERT_TRUE(screen_contains("RP2AT-UART System Configuration")); /* U2: the box before INT 19h */
    TEST_ASSERT_TRUE(screen_contains("Base Memory   : 640 KB"));
    TEST_ASSERT_TRUE(screen_contains("Boot failed - press a key to retry"));
    /* halted in INT 19h's key wait with interrupts enabled */
    TEST_ASSERT_TRUE(boot_halted);
    TEST_ASSERT_EQUAL_UINT32(0u, bios.ignored);
    /* BDA */
    /* no drives, video bits 10b (80x25 colour), no serial ports */
    TEST_ASSERT_EQUAL_HEX16(0x0020u, bda16(BDA_EQUIPMENT));
    TEST_ASSERT_EQUAL_HEX16(0u, bda16(0x00u));         /* 40:00h COM1 base: none */
    TEST_ASSERT_EQUAL_HEX16(0u, bda16(0x02u));
    TEST_ASSERT_EQUAL_UINT16(640u, bda16(BDA_MEMORY_KB));
    TEST_ASSERT_EQUAL_HEX16(BDA_KB_BUFFER, bda16(BDA_KB_HEAD));
    TEST_ASSERT_EQUAL_HEX16(BDA_KB_BUFFER, bda16(BDA_KB_TAIL));
    TEST_ASSERT_EQUAL_HEX8(3u, bda8(BDA_VIDEO_MODE));
    TEST_ASSERT_EQUAL_UINT16(80u, bda16(BDA_VIDEO_COLUMNS));
    TEST_ASSERT_EQUAL_HEX16(0x1000u, bda16(BDA_VIDEO_PAGE_SIZE));
    TEST_ASSERT_EQUAL_HEX16(0x03D4u, bda16(BDA_CRTC_BASE));
    TEST_ASSERT_EQUAL_HEX8(0x29u, bda8(BDA_CRT_MODE_SET));
    TEST_ASSERT_EQUAL_HEX16(0x0607u, bda16(BDA_CURSOR_SHAPE));
    /* IVT: every vector set (except INT 44h, which the test's idle loop at 0000:0110 overwrites) */
    for (unsigned v = 0; v < 256u; v++) {
        if (v == IDLE / 4u)
            continue;
        uint32_t want = rp2at_bios_ivt[v];
        TEST_ASSERT_EQUAL_HEX16((uint16_t)want, rd16(v * 4u));
        TEST_ASSERT_EQUAL_HEX16((uint16_t)(want >> 16), rd16(v * 4u + 2u));
    }
    /* devices */
    TEST_ASSERT_EQUAL_HEX8(0x08u, m.pic.vector_base);
    TEST_ASSERT_EQUAL_HEX8(0xF8u, m.pic.imr);          /* timer, keyboard, cascade */
    TEST_ASSERT_EQUAL_UINT8(3u, m.pit.ch[0].mode);
    TEST_ASSERT_EQUAL_UINT32(65536u, m.pit.ch[0].reload);
    TEST_ASSERT_EQUAL_HEX8(0xAAu, bios.kbd_reset);     /* self-test answer consumed */
    TEST_ASSERT_EQUAL_HEX8(0x00u, m.kbc.status & KBC8042_ST_OBF); /* 8042 output buffer empty */
    TEST_ASSERT_EQUAL_HEX8(0x71u, crtc(0));            /* 80x25 CGA table of INT 1Dh */
    TEST_ASSERT_EQUAL_HEX8(0x50u, crtc(1));
    TEST_ASSERT_EQUAL_HEX8(0x06u, crtc(10));           /* cursor 0607h written as is */
    TEST_ASSERT_EQUAL_HEX8(0x07u, crtc(11));
    /* cursor below the last message, CRTC agrees with the BDA */
    uint16_t pos = bda16(BDA_CURSOR_POS);
    TEST_ASSERT_EQUAL_HEX16((uint16_t)((pos >> 8) * 80u + (pos & 0xFFu)), crtc_cursor());
}

/* ---- INT 10h ---- */

static void test_bios_int10_teletype(void)
{
    boot();
    int10(0x0200u, 0x0000u, 0, 0x0500u);              /* cursor row 5, col 0 */
    int10(0x0E41u, 0, 0, 0);                           /* 'A' */
    int10(0x0E42u, 0, 0, 0);                           /* 'B' */
    TEST_ASSERT_EQUAL_HEX16(0x0741u, cell(5, 0));
    TEST_ASSERT_EQUAL_HEX16(0x0742u, cell(5, 1));
    TEST_ASSERT_EQUAL_HEX16(0x0502u, bda16(BDA_CURSOR_POS));
    TEST_ASSERT_EQUAL_HEX16(5u * 80u + 2u, crtc_cursor());
    int10(0x0E08u, 0, 0, 0);                           /* BS */
    TEST_ASSERT_EQUAL_HEX16(0x0501u, bda16(BDA_CURSOR_POS));
    TEST_ASSERT_EQUAL_HEX16(0x0742u, cell(5, 1));      /* BS does not erase */
    int10(0x0E07u, 0, 0, 0);                           /* BEL: no output, no move */
    TEST_ASSERT_EQUAL_HEX16(0x0501u, bda16(BDA_CURSOR_POS));
    int10(0x0E0Du, 0, 0, 0);                           /* CR */
    TEST_ASSERT_EQUAL_HEX16(0x0500u, bda16(BDA_CURSOR_POS));
    int10(0x0E0Au, 0, 0, 0);                           /* LF */
    TEST_ASSERT_EQUAL_HEX16(0x0600u, bda16(BDA_CURSOR_POS));
    TEST_ASSERT_EQUAL_HEX16(6u * 80u, crtc_cursor());
    int10(0x0E08u, 0, 0, 0);                           /* BS at column 0 stays */
    TEST_ASSERT_EQUAL_HEX16(0x0600u, bda16(BDA_CURSOR_POS));
    /* line wrap */
    int10(0x0200u, 0, 0, 0x064Fu);                     /* row 6, col 79 */
    int10(0x0E43u, 0, 0, 0);
    TEST_ASSERT_EQUAL_HEX16(0x0743u, cell(6, 79));
    TEST_ASSERT_EQUAL_HEX16(0x0700u, bda16(BDA_CURSOR_POS));
}

static void test_bios_int10_teletype_scrolls(void)
{
    boot();
    int10(0x0200u, 0, 0, 0x1800u);                     /* row 24 */
    int10(0x0E58u, 0, 0, 0);                           /* 'X' at 24,0 */
    TEST_ASSERT_EQUAL_HEX16(0x0758u, cell(24, 0));
    uint16_t row1 = cell(1, 0);
    int10(0x0E0Au, 0, 0, 0);                           /* LF on the last line scrolls */
    TEST_ASSERT_EQUAL_HEX16(0x0758u, cell(23, 0));
    TEST_ASSERT_EQUAL_HEX16(0x0720u, cell(24, 0));
    TEST_ASSERT_EQUAL_HEX16(row1, cell(0, 0));
    TEST_ASSERT_EQUAL_HEX16(0x1801u, bda16(BDA_CURSOR_POS)); /* LF keeps the column */
    int10(0x0200u, 0, 0, 0x184Fu);                     /* row 24, col 79 */
    int10(0x0E59u, 0, 0, 0);                           /* wrap past the end scrolls too */
    TEST_ASSERT_EQUAL_HEX16(0x0759u, cell(23, 79));
    TEST_ASSERT_EQUAL_HEX16(0x0758u, cell(22, 0));
    TEST_ASSERT_EQUAL_HEX16(0x1800u, bda16(BDA_CURSOR_POS));
    TEST_ASSERT_EQUAL_HEX16(24u * 80u, crtc_cursor());
}

static void test_bios_int10_cursor_shape_and_pages(void)
{
    boot();
    int10(0x0200u, 0x0000u, 0, 0x0A14u);               /* page 0: row 10, col 20 */
    TEST_ASSERT_EQUAL_HEX16(10u * 80u + 20u, crtc_cursor());
    int10(0x0300u, 0x0000u, 0, 0);
    TEST_ASSERT_EQUAL_HEX16(0x0A14u, m.cpu.r[REG_DX]);
    TEST_ASSERT_EQUAL_HEX16(0x0607u, m.cpu.r[REG_CX]);
    int10(0x0100u, 0, 0x0105u, 0);                     /* cursor lines 1..5, written to R10/R11 as is */
    TEST_ASSERT_EQUAL_HEX8(1u, crtc(10));
    TEST_ASSERT_EQUAL_HEX8(5u, crtc(11));
    TEST_ASSERT_EQUAL_HEX16(0x0105u, bda16(BDA_CURSOR_SHAPE));
    int10(0x0300u, 0, 0, 0);
    TEST_ASSERT_EQUAL_HEX16(0x0105u, m.cpu.r[REG_CX]);
    /* page 1 cursor: BDA only, the CRTC keeps showing page 0 */
    int10(0x0200u, 0x0100u, 0, 0x0302u);
    TEST_ASSERT_EQUAL_HEX16(0x0302u, bda16(BDA_CURSOR_POS + 2u));
    TEST_ASSERT_EQUAL_HEX16(10u * 80u + 20u, crtc_cursor());
    int10(0x0300u, 0x0100u, 0, 0);
    TEST_ASSERT_EQUAL_HEX16(0x0302u, m.cpu.r[REG_DX]);
    /* select page 1: start address and cursor follow */
    int10(0x0501u, 0, 0, 0);
    TEST_ASSERT_EQUAL_HEX8(1u, bda8(BDA_VIDEO_PAGE));
    TEST_ASSERT_EQUAL_HEX16(0x1000u, bda16(BDA_VIDEO_PAGE_START));
    TEST_ASSERT_EQUAL_HEX16(0x0800u, crtc_start());
    TEST_ASSERT_EQUAL_HEX16(0x0800u + 3u * 80u + 2u, crtc_cursor());
    int10(0x0E5Au, 0, 0, 0);                           /* teletype goes to the active page */
    TEST_ASSERT_EQUAL_HEX8('Z', vram_at(0x1000u + (3u * 80u + 2u) * 2u));
    int10(0x0F00u, 0, 0, 0);
    TEST_ASSERT_EQUAL_HEX8(3u, al());
    TEST_ASSERT_EQUAL_HEX8(80u, ah());
    TEST_ASSERT_EQUAL_HEX8(1u, (uint8_t)(m.cpu.r[REG_BX] >> 8));
    int10(0x0500u, 0, 0, 0);
    TEST_ASSERT_EQUAL_HEX16(0u, crtc_start());
}

static void fill_screen(void)
{
    for (unsigned r = 0; r < 25u; r++)
        for (unsigned c = 0; c < 80u; c++) {
            uint32_t o = (r * 80u + c) * 2u;
            machine_poke8(&m, 0xB8000u + o, (uint8_t)('A' + r));
            machine_poke8(&m, 0xB8000u + o + 1u, 0x07u);
        }
}

static void test_bios_int10_scroll_window(void)
{
    boot();
    fill_screen();
    int10(0x0601u, 0x1F00u, 0x020Au, 0x0414u);         /* up 1, rows 2-4, cols 10-20, attr 1Fh */
    TEST_ASSERT_EQUAL_HEX16(0x0700u | 'D', cell(2, 10));
    TEST_ASSERT_EQUAL_HEX16(0x0700u | 'E', cell(3, 20));
    TEST_ASSERT_EQUAL_HEX16(0x1F20u, cell(4, 15));
    TEST_ASSERT_EQUAL_HEX16(0x0700u | 'C', cell(2, 9));   /* outside the window untouched */
    TEST_ASSERT_EQUAL_HEX16(0x0700u | 'C', cell(2, 21));
    TEST_ASSERT_EQUAL_HEX16(0x0700u | 'F', cell(5, 15));
    fill_screen();
    int10(0x0702u, 0x2E00u, 0x0000u, 0x184Fu);         /* down 2, whole screen */
    TEST_ASSERT_EQUAL_HEX16(0x2E20u, cell(0, 0));
    TEST_ASSERT_EQUAL_HEX16(0x2E20u, cell(1, 79));
    TEST_ASSERT_EQUAL_HEX16(0x0700u | 'A', cell(2, 0));
    TEST_ASSERT_EQUAL_HEX16(0x0700u | 'W', cell(24, 79));
    int10(0x0600u, 0x7000u, 0x0101u, 0x0303u);         /* AL = 0: clear the window */
    TEST_ASSERT_EQUAL_HEX16(0x7020u, cell(1, 1));
    TEST_ASSERT_EQUAL_HEX16(0x7020u, cell(3, 3));
    TEST_ASSERT_EQUAL_HEX16(0x0700u | 'B', cell(3, 4));
}

static void test_bios_int10_modes(void)
{
    boot();
    int10(0x0002u, 0, 0, 0);                           /* 80x25 black and white text */
    TEST_ASSERT_EQUAL_HEX8(2u, bda8(BDA_VIDEO_MODE));
    TEST_ASSERT_EQUAL_UINT16(80u, bda16(BDA_VIDEO_COLUMNS));
    TEST_ASSERT_EQUAL_HEX16(0x1000u, bda16(BDA_VIDEO_PAGE_SIZE));
    TEST_ASSERT_EQUAL_HEX8(0x2Du, bda8(BDA_CRT_MODE_SET));
    TEST_ASSERT_EQUAL_HEX8(0x71u, crtc(0));
    TEST_ASSERT_EQUAL_HEX16(0x0720u, (uint16_t)(vram_at(0) | vram_at(1) << 8));
    TEST_ASSERT_EQUAL_HEX16(0x0720u, (uint16_t)(vram_at(0x3FFE) | vram_at(0x3FFF) << 8));
    TEST_ASSERT_EQUAL_HEX16(0u, bda16(BDA_CURSOR_POS));
    TEST_ASSERT_EQUAL_HEX16(0u, crtc_cursor());
    int10(0x0003u, 0, 0, 0);
    TEST_ASSERT_EQUAL_HEX8(3u, bda8(BDA_VIDEO_MODE));
    TEST_ASSERT_EQUAL_HEX8(0x29u, bda8(BDA_CRT_MODE_SET));
    TEST_ASSERT_EQUAL_HEX8(0x30u, bda8(BDA_CRT_PALETTE));
    TEST_ASSERT_EQUAL_HEX16(0x0720u, cell(12, 40));
    int10(0x0F00u, 0, 0, 0);
    TEST_ASSERT_EQUAL_HEX8(3u, al());
    TEST_ASSERT_EQUAL_HEX8(80u, ah());
    /* palette (AH=0Bh, register 3D9h) */
    int10(0x0B00u, 0x0001u, 0, 0);                     /* background/border = 1 (bits 0-4, intensity cleared) */
    TEST_ASSERT_EQUAL_HEX8(0x21u, bda8(BDA_CRT_PALETTE));
    TEST_ASSERT_EQUAL_HEX8(0x21u, cga_color(&test_cga_state()->crtc));
    int10(0x0B00u, 0x0100u, 0, 0);                     /* palette 0 */
    TEST_ASSERT_EQUAL_HEX8(0x01u, bda8(BDA_CRT_PALETTE));
}

/* FreeDOS's V-tools (VECHO etc., used by the installer) take the screen height from 40:84h
 * (rows - 1, an EGA/VGA BDA field) without checking for an EGA - with 0 there every line feed scrolled only row 0.
 * The video BIOS sets 40:84h = 24 in every mode 0-6 and 40:85h = the character height (16 in a 400-line
 * text mode, 8 in the CGA graphics modes). */
static void test_bios_bda_rows_and_char_height(void)
{
    boot();
    TEST_ASSERT_EQUAL_HEX8(24u, bda8(BDA_VIDEO_ROWS));
    TEST_ASSERT_EQUAL_HEX16(8u, bda16(BDA_VIDEO_CHAR_HEIGHT));
    for (uint16_t mode = 2; mode <= 3u; mode++) {
        machine_poke8(&m, BIOS_BDA + BDA_VIDEO_ROWS, 0u);
        wr16(BIOS_BDA + BDA_VIDEO_CHAR_HEIGHT, 0u);
        int10(mode, 0, 0, 0);
        TEST_ASSERT_EQUAL_HEX8(24u, bda8(BDA_VIDEO_ROWS));
        TEST_ASSERT_EQUAL_HEX16(8u, bda16(BDA_VIDEO_CHAR_HEIGHT));
    }
}

static void test_bios_int10_char_functions(void)
{
    boot();
    int10(0x0200u, 0, 0, 0x1605u);                     /* row 22, col 5 */
    int10(0x0958u, 0x004Eu, 3u, 0);                    /* 'X' attr 4Eh x3 */
    TEST_ASSERT_EQUAL_HEX16(0x4E58u, cell(22, 5));
    TEST_ASSERT_EQUAL_HEX16(0x4E58u, cell(22, 7));
    TEST_ASSERT_EQUAL_HEX16(0x0720u, cell(22, 8));
    TEST_ASSERT_EQUAL_HEX16(0x1605u, bda16(BDA_CURSOR_POS)); /* cursor does not move */
    int10(0x0A59u, 0x0000u, 1u, 0);                    /* 'Y', attribute kept */
    TEST_ASSERT_EQUAL_HEX16(0x4E59u, cell(22, 5));
    int10(0x0800u, 0x0000u, 0, 0);
    TEST_ASSERT_EQUAL_HEX16(0x4E59u, m.cpu.r[REG_AX]);
    /* AH=13h: string with cursor update, CR/LF handled */
    static const char str[] = "Hi\r\nyo";
    machine_copy_in(&m, 0x0600, (const uint8_t *)str, sizeof str - 1u);
    cpu_set_sreg(&m.cpu, SEG_ES, 0x0060u);
    m.cpu.r[REG_BP] = 0x0000u;
    int10(0x1301u, 0x001Eu, (uint16_t)(sizeof str - 1u), 0x0A00u);
    TEST_ASSERT_EQUAL_HEX16(0x1E48u, cell(10, 0));
    TEST_ASSERT_EQUAL_HEX16(0x1E69u, cell(10, 1));
    TEST_ASSERT_EQUAL_HEX16(0x1E79u, cell(11, 0));
    TEST_ASSERT_EQUAL_HEX16(0x1E6Fu, cell(11, 1));
    TEST_ASSERT_EQUAL_HEX16(0x0B02u, bda16(BDA_CURSOR_POS));
    /* AL = 2: char/attribute pairs, cursor restored */
    static const uint8_t pairs[] = {'Q', 0x5A, 'R', 0x5B};
    machine_copy_in(&m, 0x0600, pairs, sizeof pairs);
    int10(0x1302u, 0x0000u, 2u, 0x1400u);
    TEST_ASSERT_EQUAL_HEX16(0x5A51u, cell(20, 0));
    TEST_ASSERT_EQUAL_HEX16(0x5B52u, cell(20, 1));
    TEST_ASSERT_EQUAL_HEX16(0x0B02u, bda16(BDA_CURSOR_POS));
}

/* ---- INT 11h/12h/15h/14h/17h ---- */

static void test_bios_int11_int12_int15(void)
{
    boot();
    call_int(0x11);
    TEST_ASSERT_EQUAL_HEX16(0x0020u, m.cpu.r[REG_AX]); /* no drives, 80x25 colour, no serial ports */
    call_int(0x12);
    TEST_ASSERT_EQUAL_UINT16(640u, m.cpu.r[REG_AX]);
    m.cpu.r[REG_AX] = 0x8800u;
    m.cpu.flags |= FLAG_CF;
    call_int(0x15);                                    /* AH=88h: no extended memory here */
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.r[REG_AX]);
    TEST_ASSERT_FALSE((m.cpu.flags & FLAG_CF) != 0u);
    m.cpu.r[REG_AX] = 0x4100u;
    m.cpu.flags &= (uint16_t)~FLAG_CF;
    call_int(0x15);                                    /* not supported: CF = 1, AH = 86h */
    TEST_ASSERT_EQUAL_HEX8(0x86u, ah());
    TEST_ASSERT_TRUE((m.cpu.flags & FLAG_CF) != 0u);
    m.cpu.r[REG_AX] = 0x0300u;
    m.cpu.r[REG_DX] = 2u;
    call_int(0x14);                                    /* no serial ports: timeout */
    TEST_ASSERT_TRUE((ah() & 0x80u) != 0u);
    m.cpu.r[REG_AX] = 0x0200u;
    call_int(0x17);                                    /* no printer: timeout */
    TEST_ASSERT_TRUE((ah() & 0x01u) != 0u);
}

/* ---- INT 16h ---- */

static void test_bios_int16_plain_key(void)
{
    boot();
    TEST_ASSERT_FALSE(key_available());
    TEST_ASSERT_TRUE((m.cpu.flags & FLAG_ZF) != 0u);
    tap(0x1E);                                         /* 'a' */
    TEST_ASSERT_TRUE(key_available());
    TEST_ASSERT_EQUAL_HEX16(0x1E61u, m.cpu.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(0x1E61u, read_key());
    TEST_ASSERT_FALSE(key_available());
    tap(0x1C);                                         /* Enter */
    tap(0x39);                                         /* space */
    tap(0x02);                                         /* '1' */
    TEST_ASSERT_EQUAL_HEX16(0x1C0Du, read_key());
    m.cpu.r[REG_AX] = 0x1000u;                         /* AH=10h alias */
    call_int(0x16);
    TEST_ASSERT_EQUAL_HEX16(0x3920u, m.cpu.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(0x0231u, read_key());
}

static void test_bios_int16_shift_ctrl_alt(void)
{
    boot();
    static const uint8_t shift_a[] = {0x2A, 0x1E, 0x9E};
    keys(shift_a, sizeof shift_a);
    TEST_ASSERT_EQUAL_HEX8(KB_LSHIFT, bda8(BDA_KB_FLAGS));
    m.cpu.r[REG_AX] = 0x0200u;                         /* shift status */
    call_int(0x16);
    TEST_ASSERT_EQUAL_HEX8(KB_LSHIFT, al());
    static const uint8_t shift_2_up[] = {0x03, 0x83, 0xAA};
    keys(shift_2_up, sizeof shift_2_up);
    TEST_ASSERT_EQUAL_HEX8(0u, bda8(BDA_KB_FLAGS));
    TEST_ASSERT_EQUAL_HEX16(0x1E41u, read_key());      /* 'A' */
    TEST_ASSERT_EQUAL_HEX16(0x0340u, read_key());      /* '@' */
    static const uint8_t ctrl_c[] = {0x1D, 0x2E, 0xAE, 0x9D};
    keys(ctrl_c, sizeof ctrl_c);
    TEST_ASSERT_EQUAL_HEX16(0x2E03u, read_key());
    static const uint8_t alt_x[] = {0x38, 0x2D, 0xAD, 0xB8};
    keys(alt_x, sizeof alt_x);
    TEST_ASSERT_EQUAL_HEX16(0x2D00u, read_key());
    static const uint8_t rshift_slash[] = {0x36, 0x35, 0xB5, 0xB6};
    keys(rshift_slash, sizeof rshift_slash);
    TEST_ASSERT_EQUAL_HEX16(0x353Fu, read_key());      /* '?' */
    TEST_ASSERT_FALSE(key_available());
}

static void test_bios_int16_caps_and_num_lock(void)
{
    boot();
    tap(0x3A);                                         /* CapsLock on */
    TEST_ASSERT_EQUAL_HEX8(KB_CAPS, bda8(BDA_KB_FLAGS));
    TEST_ASSERT_FALSE(key_available());                /* toggles produce no key */
    tap(0x10);                                         /* 'Q' */
    tap(0x02);                                         /* '1' (no effect on digits) */
    static const uint8_t shift_q[] = {0x2A, 0x10, 0x90, 0xAA};
    keys(shift_q, sizeof shift_q);                     /* Shift inverts CapsLock: 'q' */
    TEST_ASSERT_EQUAL_HEX16(0x1051u, read_key());
    TEST_ASSERT_EQUAL_HEX16(0x0231u, read_key());
    TEST_ASSERT_EQUAL_HEX16(0x1071u, read_key());
    tap(0x3A);                                         /* CapsLock off */
    TEST_ASSERT_EQUAL_HEX8(0u, bda8(BDA_KB_FLAGS));
    /* held key (typematic make codes) toggles only once */
    static const uint8_t caps_held[] = {0x3A, 0x3A, 0x3A, 0xBA};
    keys(caps_held, sizeof caps_held);
    TEST_ASSERT_EQUAL_HEX8(KB_CAPS, bda8(BDA_KB_FLAGS));
    tap(0x3A);
    /* NumLock: keypad digits */
    tap(0x47);                                         /* Home */
    tap(0x45);                                         /* NumLock on */
    TEST_ASSERT_EQUAL_HEX8(KB_NUM, bda8(BDA_KB_FLAGS));
    tap(0x47);                                         /* '7' */
    tap(0x4A);                                         /* keypad '-' */
    TEST_ASSERT_EQUAL_HEX16(0x4700u, read_key());
    TEST_ASSERT_EQUAL_HEX16(0x4737u, read_key());
    TEST_ASSERT_EQUAL_HEX16(0x4A2Du, read_key());
}

static void test_bios_int16_extended_keys(void)
{
    boot();
    tap(0x3B);                                         /* F1 */
    tap(0x48);                                         /* Up */
    tap(0x53);                                         /* Del */
    static const uint8_t shift_f1[] = {0x2A, 0x3B, 0xBB, 0xAA};
    keys(shift_f1, sizeof shift_f1);
    static const uint8_t ctrl_f10[] = {0x1D, 0x44, 0xC4, 0x9D};
    keys(ctrl_f10, sizeof ctrl_f10);
    static const uint8_t alt_f2[] = {0x38, 0x3C, 0xBC, 0xB8};
    keys(alt_f2, sizeof alt_f2);
    static const uint8_t ctrl_left[] = {0x1D, 0x4B, 0xCB, 0x9D};
    keys(ctrl_left, sizeof ctrl_left);
    TEST_ASSERT_EQUAL_HEX16(0x3B00u, read_key());
    TEST_ASSERT_EQUAL_HEX16(0x4800u, read_key());
    TEST_ASSERT_EQUAL_HEX16(0x5300u, read_key());
    TEST_ASSERT_EQUAL_HEX16(0x5400u, read_key());
    TEST_ASSERT_EQUAL_HEX16(0x6700u, read_key());
    TEST_ASSERT_EQUAL_HEX16(0x6900u, read_key());
    TEST_ASSERT_EQUAL_HEX16(0x7300u, read_key());
    /* Alt + keypad digits: ASCII code on Alt release */
    static const uint8_t alt_65[] = {0x38, 0x4D, 0xCD, 0x4C, 0xCC, 0xB8};
    keys(alt_65, sizeof alt_65);
    TEST_ASSERT_EQUAL_HEX16(0x0041u, read_key());
    TEST_ASSERT_FALSE(key_available());
}

/* Two keys queued at once: the second only arrives after INT 09h read the first from the 8042. */
static void test_bios_int16_two_keys_back_to_back(void)
{
    boot();
    TEST_ASSERT_TRUE(machine_key(&m, 0x1E));           /* a */
    TEST_ASSERT_TRUE(machine_key(&m, 0x30));           /* b */
    TEST_ASSERT_TRUE(machine_key(&m, 0x9E));
    TEST_ASSERT_TRUE(machine_key(&m, 0xB0));
    machine_run(&m, 50000u);
    TEST_ASSERT_EQUAL_UINT8(0u, m.kbc.q_count);
    TEST_ASSERT_EQUAL_HEX8(0x00u, m.kbc.status & KBC8042_ST_OBF);
    TEST_ASSERT_EQUAL_HEX16(0x1E61u, read_key());
    TEST_ASSERT_EQUAL_HEX16(0x3062u, read_key());
    TEST_ASSERT_FALSE(key_available());
}

static void test_bios_int16_wait_for_key(void)
{
    boot();
    m.cpu.r[REG_AX] = 0x0000u;
    start_int(0x16);
    TEST_ASSERT_FALSE(run_until_done(3u * TICK_CYCLES)); /* waits, timer keeps running */
    TEST_ASSERT_EQUAL_HEX16(0xF000u, m.cpu.sreg[SEG_CS]);
    uint16_t ticks = bda16(BDA_TICKS);
    TEST_ASSERT_TRUE(ticks >= 2u);
    TEST_ASSERT_TRUE(machine_key(&m, 0x15));           /* 'y' */
    TEST_ASSERT_TRUE(run_until_done(20000u));
    TEST_ASSERT_EQUAL_HEX16(0x1579u, m.cpu.r[REG_AX]);
}

static void test_bios_int16_buffer_full(void)
{
    boot();
    for (unsigned i = 0; i < 20u; i++)
        tap(0x1E);
    unsigned n = 0;
    while (key_available()) {
        read_key();
        n++;
    }
    TEST_ASSERT_EQUAL_UINT(15u, n);                    /* 16 slots, one kept free */
    m.cpu.r[REG_AX] = 0x0500u;                         /* AH=05h: store CX */
    m.cpu.r[REG_CX] = 0x1234u;
    call_int(0x16);
    TEST_ASSERT_EQUAL_HEX8(0u, al());
    TEST_ASSERT_EQUAL_HEX16(0x1234u, read_key());
}

/* ---- INT 08h / 1Ah ---- */

static void test_bios_ticks_at_18_2_hz(void)
{
    boot();
    uint32_t t0 = (uint32_t)bda16(BDA_TICKS) | (uint32_t)bda16(BDA_TICKS + 2u) << 16;
    machine_run(&m, 10u * CPU_HZ);                     /* 10 s in the BIOS halt loop */
    uint32_t t1 = (uint32_t)bda16(BDA_TICKS) | (uint32_t)bda16(BDA_TICKS + 2u) << 16;
    TEST_ASSERT_UINT32_WITHIN(1u, 182u, t1 - t0);
    m.cpu.r[REG_AX] = 0x0000u;                         /* AH=00h: read */
    call_int(0x1A);
    uint32_t t2 = (uint32_t)m.cpu.r[REG_CX] << 16 | m.cpu.r[REG_DX];
    TEST_ASSERT_TRUE(t2 >= t1 && t2 <= t1 + 1u);
    TEST_ASSERT_EQUAL_HEX8(0u, al());
    m.cpu.r[REG_AX] = 0x0100u;                         /* set */
    m.cpu.r[REG_CX] = 0x0012u;
    m.cpu.r[REG_DX] = 0x3456u;
    call_int(0x1A);
    TEST_ASSERT_EQUAL_HEX16(0x3456u, bda16(BDA_TICKS));
    TEST_ASSERT_EQUAL_HEX16(0x0012u, bda16(BDA_TICKS + 2u));
}

static void test_bios_ticks_midnight(void)
{
    boot();
    wr16(BIOS_BDA + BDA_TICKS, 0x00AFu);
    wr16(BIOS_BDA + BDA_TICKS + 2u, 0x0018u);
    /* one tick (the halt loop runs with interrupts on); stop as soon as the counter moved */
    for (unsigned i = 0; i < 100u && bda16(BDA_TICKS) == 0x00AFu; i++)
        machine_run(&m, TICK_CYCLES / 50u);
    TEST_ASSERT_EQUAL_HEX16(0u, bda16(BDA_TICKS));
    TEST_ASSERT_EQUAL_HEX16(0u, bda16(BDA_TICKS + 2u));
    TEST_ASSERT_EQUAL_HEX8(1u, bda8(BDA_MIDNIGHT));
    m.cpu.r[REG_AX] = 0x0000u;
    call_int(0x1A);
    TEST_ASSERT_EQUAL_HEX8(1u, al());                  /* midnight flag reported once ... */
    TEST_ASSERT_EQUAL_HEX8(0u, bda8(BDA_MIDNIGHT));    /* ... and cleared */
    TEST_ASSERT_EQUAL_HEX16(0u, m.cpu.r[REG_CX]);
}

/* A user INT 1Ch handler (INC WORD CS:[0500h]; IRET at 0000:0200) is called on every tick. */
static void test_bios_int1c_called_per_tick(void)
{
    boot();
    static const uint8_t handler[] = {0x2E, 0xFF, 0x06, 0x00, 0x05, 0xCF};
    machine_copy_in(&m, 0x0200, handler, sizeof handler);
    wr16(0x1Cu * 4u, 0x0200u);
    wr16(0x1Cu * 4u + 2u, 0x0000u);
    uint16_t t0 = bda16(BDA_TICKS);
    machine_run(&m, CPU_HZ);
    TEST_ASSERT_EQUAL_UINT16((uint16_t)(bda16(BDA_TICKS) - t0), rd16(COUNTER));
    TEST_ASSERT_UINT16_WITHIN(1u, 18u, rd16(COUNTER));
}

/* A program that hooks INT 09h (counts, then JMP FAR to the saved BIOS vector) still gets its keys. */
static void test_bios_int09_hook_chains(void)
{
    boot();
    static const uint8_t handler[] = {
        0x2E, 0xFF, 0x06, 0x00, 0x05,   /* INC WORD CS:[0500h] */
        0x2E, 0xFF, 0x2E, 0x04, 0x05,   /* JMP FAR CS:[0504h] */
    };
    machine_copy_in(&m, 0x0200, handler, sizeof handler);
    wr16(OLDVEC, rd16(0x09u * 4u));
    wr16(OLDVEC + 2u, rd16(0x09u * 4u + 2u));
    wr16(0x09u * 4u, 0x0200u);
    wr16(0x09u * 4u + 2u, 0x0000u);
    tap(0x1E);
    tap(0x30);
    TEST_ASSERT_EQUAL_UINT16(4u, rd16(COUNTER));
    TEST_ASSERT_EQUAL_HEX16(0x1E61u, read_key());
    TEST_ASSERT_EQUAL_HEX16(0x3062u, read_key());
    TEST_ASSERT_EQUAL_HEX8(0u, m.pic.isr);             /* every IRQ1 got its EOI */
}

/* ---- enhanced 101/102-key keyboard ---- */

/* INT 16h AH=10h: next key as stored (enhanced form). */
static uint16_t read_key_ext(void)
{
    m.cpu.r[REG_AX] = 0x1000u;
    call_int(0x16);
    return m.cpu.r[REG_AX];
}

static void test_bios_kbd_enhanced_flag_at_init(void)
{
    boot();
    TEST_ASSERT_EQUAL_HEX8(KB3_ENHANCED, bda8(BDA_KB_FLAGS3)); /* 40:96h: 101/102-key keyboard */
    TEST_ASSERT_EQUAL_HEX8(0x00u, bda8(BDA_KB_LEDS));
}

/* E0 is remembered in 40:96h bit 1 for exactly one code; E1 1D 45 (Pause) produces nothing. */
static void test_bios_kbd_e0_prefix_state(void)
{
    boot();
    static const uint8_t e0[] = {0xE0};
    keys(e0, 1);
    TEST_ASSERT_EQUAL_HEX8(KB3_ENHANCED | KB3_E0, bda8(BDA_KB_FLAGS3));
    tap(0x48); /* E0 48 = grey Up; its break comes without E0 here: just a plain break */
    TEST_ASSERT_EQUAL_HEX8(KB3_ENHANCED, bda8(BDA_KB_FLAGS3));
    TEST_ASSERT_EQUAL_HEX16(0x48E0u, read_key_ext());
    static const uint8_t pause[] = {0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5};
    keys(pause, sizeof pause);
    TEST_ASSERT_FALSE(key_available());
    TEST_ASSERT_EQUAL_HEX8(KB3_ENHANCED, bda8(BDA_KB_FLAGS3));
    TEST_ASSERT_EQUAL_HEX8(0u, bda8(BDA_KB_FLAGS) & (KB_CTRL | KB_NUM)); /* the 1D/45 inside were not Ctrl/NumLock */
}

/* Right Ctrl/Alt: their own bits in 40:96h, left ones in 40:18h, 40:17h = either; AH=12h reports them apart. */
static void test_bios_kbd_right_ctrl_alt(void)
{
    boot();
    static const uint8_t ralt_down[] = {0xE0, 0x38};
    keys(ralt_down, sizeof ralt_down);
    TEST_ASSERT_EQUAL_HEX8(KB3_ENHANCED | KB3_RALT, bda8(BDA_KB_FLAGS3));
    TEST_ASSERT_TRUE((bda8(BDA_KB_FLAGS) & KB_ALT) != 0u);
    TEST_ASSERT_EQUAL_HEX8(0u, bda8(BDA_KB_FLAGS2) & KB2_LALT);
    tap(0x10); /* right Alt + Q without KEYB = Alt+Q */
    TEST_ASSERT_EQUAL_HEX16(0x1000u, read_key_ext());
    static const uint8_t lalt_down[] = {0x38};
    keys(lalt_down, 1);
    m.cpu.r[REG_AX] = 0x1200u;
    call_int(0x16);
    TEST_ASSERT_EQUAL_HEX8(0x0Au, ah() & 0x0Fu); /* left Alt (bit 1) + right Alt (bit 3) */
    static const uint8_t ralt_up[] = {0xE0, 0xB8};
    keys(ralt_up, sizeof ralt_up);
    TEST_ASSERT_TRUE((bda8(BDA_KB_FLAGS) & KB_ALT) != 0u); /* the left one is still held */
    static const uint8_t lalt_up[] = {0xB8};
    keys(lalt_up, 1);
    TEST_ASSERT_EQUAL_HEX8(0u, bda8(BDA_KB_FLAGS) & KB_ALT);
    /* right Ctrl + C = Ctrl+C; AH=12h bit 2 while held */
    static const uint8_t rctrl_down[] = {0xE0, 0x1D};
    keys(rctrl_down, sizeof rctrl_down);
    m.cpu.r[REG_AX] = 0x1200u;
    call_int(0x16);
    TEST_ASSERT_EQUAL_HEX8(0x04u, ah() & 0x0Fu);
    TEST_ASSERT_TRUE((al() & KB_CTRL) != 0u);
    tap(0x2E);
    static const uint8_t rctrl_up[] = {0xE0, 0x9D};
    keys(rctrl_up, sizeof rctrl_up);
    TEST_ASSERT_EQUAL_HEX16(0x2E03u, read_key());
    TEST_ASSERT_EQUAL_HEX8(KB3_ENHANCED, bda8(BDA_KB_FLAGS3));
    TEST_ASSERT_EQUAL_HEX8(0u, bda8(BDA_KB_FLAGS) & KB_CTRL);
    /* right Alt + keypad digits still enter a character code (on its release) */
    static const uint8_t ralt_65[] = {0xE0, 0x38, 0x4D, 0xCD, 0x4C, 0xCC, 0xE0, 0xB8};
    keys(ralt_65, sizeof ralt_65);
    TEST_ASSERT_EQUAL_HEX16(0x0041u, read_key());
}

/* Grey keys: cursor keys whatever NumLock says; AH=10h xxE0h, AH=00h xx00h; with Ctrl/Alt; keypad Enter and /. */
static void test_bios_kbd_grey_keys(void)
{
    boot();
    tap(0x45); /* NumLock on: keypad 8 = '8', grey Up stays Up */
    static const uint8_t grey[] = {0xE0, 0x48, 0xE0, 0xC8, 0x48, 0xC8, 0xE0, 0x53, 0xE0, 0xD3,
                                   0xE0, 0x1C, 0xE0, 0x9C, 0xE0, 0x35, 0xE0, 0xB5};
    keys(grey, sizeof grey);
    TEST_ASSERT_EQUAL_HEX16(0x48E0u, read_key_ext()); /* grey Up */
    TEST_ASSERT_EQUAL_HEX16(0x4838u, read_key_ext()); /* keypad 8 with NumLock */
    TEST_ASSERT_EQUAL_HEX16(0x53E0u, read_key_ext()); /* grey Del */
    TEST_ASSERT_EQUAL_HEX16(0xE00Du, read_key_ext()); /* keypad Enter */
    TEST_ASSERT_EQUAL_HEX16(0xE02Fu, read_key_ext()); /* keypad / */
    keys(grey, sizeof grey);
    TEST_ASSERT_EQUAL_HEX16(0x4800u, read_key()); /* the same through AH=00h: 83-key forms */
    TEST_ASSERT_EQUAL_HEX16(0x4838u, read_key());
    TEST_ASSERT_EQUAL_HEX16(0x5300u, read_key());
    TEST_ASSERT_EQUAL_HEX16(0x1C0Du, read_key());
    TEST_ASSERT_EQUAL_HEX16(0x352Fu, read_key());
    TEST_ASSERT_FALSE(key_available());
    /* fake Shift around a grey key (E0 2A ... E0 AA) changes nothing; grey Ins toggles Insert */
    static const uint8_t fake_shift_ins[] = {0xE0, 0x2A, 0xE0, 0x52, 0xE0, 0xD2, 0xE0, 0xAA};
    keys(fake_shift_ins, sizeof fake_shift_ins);
    TEST_ASSERT_EQUAL_HEX8(0u, bda8(BDA_KB_FLAGS) & (KB_LSHIFT | KB_RSHIFT));
    TEST_ASSERT_TRUE((bda8(BDA_KB_FLAGS) & KB_INSERT) != 0u);
    TEST_ASSERT_EQUAL_HEX16(0x52E0u, read_key_ext());
    /* Ctrl + grey Left = 73E0h (AH=00h: 7300h); Ctrl + grey Up = 8DE0h, skipped by AH=00h; Alt + grey Home 9700h */
    static const uint8_t ctrl_grey[] = {0x1D, 0xE0, 0x4B, 0xE0, 0xCB, 0xE0, 0x48, 0xE0, 0xC8, 0x9D,
                                        0x38, 0xE0, 0x47, 0xE0, 0xC7, 0xB8};
    keys(ctrl_grey, sizeof ctrl_grey);
    TEST_ASSERT_EQUAL_HEX16(0x73E0u, read_key_ext());
    TEST_ASSERT_EQUAL_HEX16(0x8DE0u, read_key_ext());
    TEST_ASSERT_EQUAL_HEX16(0x9700u, read_key_ext());
    keys(ctrl_grey, sizeof ctrl_grey);
    TEST_ASSERT_EQUAL_HEX16(0x7300u, read_key());
    TEST_ASSERT_FALSE(key_available()); /* 8DE0h and 9700h have no 83-key form: dropped */
}

/* F11/F12 (57h/58h): only through AH=10h/11h; the 102nd key 56h = '\' / '|'. */
static void test_bios_kbd_f11_f12_and_key_102(void)
{
    boot();
    static const uint8_t f[] = {0x57, 0xD7, 0x2A, 0x58, 0xD8, 0xAA, 0x1D, 0x57, 0xD7, 0x9D, 0x38, 0x58, 0xD8, 0xB8};
    keys(f, sizeof f);
    TEST_ASSERT_EQUAL_HEX16(0x8500u, read_key_ext());
    TEST_ASSERT_EQUAL_HEX16(0x8800u, read_key_ext()); /* Shift+F12 */
    TEST_ASSERT_EQUAL_HEX16(0x8900u, read_key_ext()); /* Ctrl+F11 */
    TEST_ASSERT_EQUAL_HEX16(0x8C00u, read_key_ext()); /* Alt+F12 */
    keys(f, sizeof f);
    tap(0x1E);
    m.cpu.r[REG_AX] = 0x0100u; /* AH=01h skips (and removes) the F11/F12 keys in front of the 'a' */
    call_int(0x16);
    TEST_ASSERT_EQUAL_HEX16(0x1E61u, m.cpu.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(0x1E61u, read_key());
    static const uint8_t k102[] = {0x56, 0xD6, 0x2A, 0x56, 0xD6, 0xAA};
    keys(k102, sizeof k102);
    TEST_ASSERT_EQUAL_HEX16(0x565Cu, read_key());
    TEST_ASSERT_EQUAL_HEX16(0x567Cu, read_key());
    static const uint8_t beyond[] = {0x59, 0xD9, 0x54, 0xD4, 0xE0, 0x5B, 0xE0, 0xDB}; /* not keys of this keyboard */
    keys(beyond, sizeof beyond);
    TEST_ASSERT_FALSE(key_available());
}

/* INT 09h calls INT 15h AH=4Fh with CF = 1 before processing: a hook may change AL or drop the code (CF = 0). */
static void test_bios_kbd_int15_intercept(void)
{
    boot();
    static const uint8_t hook[] = {
        0x80, 0xFC, 0x4F,               /* 00 CMP AH,4Fh */
        0x75, 0x0E,                     /* 03 JNE chain (13h) */
        0x3C, 0x1E,                     /* 05 CMP AL,1Eh ('a' make) */
        0x75, 0x02,                     /* 07 JNE +2 */
        0xB0, 0x30,                     /* 09 MOV AL,30h ('b' make) */
        0x3C, 0x10,                     /* 0B CMP AL,10h ('q' make) */
        0x75, 0x04,                     /* 0D JNE chain */
        0xF8,                           /* 0F CLC: drop */
        0xCA, 0x02, 0x00,               /* 10 RETF 2 */
        0x2E, 0xFF, 0x2E, 0x04, 0x05,   /* 13 chain: JMP FAR CS:[0504h] */
    };
    machine_copy_in(&m, 0x0200, hook, sizeof hook);
    wr16(OLDVEC, rd16(0x15u * 4u));
    wr16(OLDVEC + 2u, rd16(0x15u * 4u + 2u));
    wr16(0x15u * 4u, 0x0200u);
    wr16(0x15u * 4u + 2u, 0x0000u);
    tap(0x1E); /* changed to 'b' */
    tap(0x10); /* dropped */
    tap(0x1F); /* 's' unchanged through the BIOS's own INT 15h (CF = 1, AL kept) */
    TEST_ASSERT_EQUAL_HEX16(0x3062u, read_key());
    TEST_ASSERT_EQUAL_HEX16(0x1F73u, read_key());
    TEST_ASSERT_FALSE(key_available());
    TEST_ASSERT_EQUAL_HEX8(0u, m.pic.isr); /* every IRQ1 got its EOI, the dropped one too */
    /* the BIOS's INT 15h AH=4Fh itself: CF = 1, AX unchanged */
    wr16(0x15u * 4u, rd16(OLDVEC));
    wr16(0x15u * 4u + 2u, rd16(OLDVEC + 2u));
    m.cpu.r[REG_AX] = 0x4F1Eu;
    m.cpu.flags &= (uint16_t)~FLAG_CF;
    call_int(0x15);
    TEST_ASSERT_EQUAL_HEX16(0x4F1Eu, m.cpu.r[REG_AX]);
    TEST_ASSERT_TRUE((m.cpu.flags & FLAG_CF) != 0u);
}

static void test_bios_ctrl_break_calls_int1b(void)
{
    boot();
    static const uint8_t handler[] = {0x2E, 0xFF, 0x06, 0x00, 0x05, 0xCF}; /* INC WORD CS:[0500h]; IRET */
    machine_copy_in(&m, 0x0200, handler, sizeof handler);
    wr16(0x1Bu * 4u, 0x0200u);
    wr16(0x1Bu * 4u + 2u, 0x0000u);
    tap(0x1E);                                         /* pending key is flushed by Ctrl+Break */
    static const uint8_t ctrl_break[] = {0x1D, 0x46, 0xC6, 0x9D};
    keys(ctrl_break, sizeof ctrl_break);
    TEST_ASSERT_EQUAL_UINT16(1u, rd16(COUNTER));
    TEST_ASSERT_TRUE((bda8(BDA_BREAK) & 0x80u) != 0u);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, read_key());
    TEST_ASSERT_FALSE(key_available());
    TEST_ASSERT_EQUAL_HEX8(0u, bda8(BDA_KB_FLAGS) & KB_SCROLL); /* not a ScrollLock toggle */
}

static void test_bios_ctrl_alt_del_reboots(void)
{
    boot();
    uint32_t calls = bios.calls;
    int10(0x0200u, 0, 0, 0x1000u);
    int10(0x0E21u, 0, 0, 0);                           /* '!' at row 16 */
    TEST_ASSERT_EQUAL_HEX8('!', vram_at(16u * 160u));
    static const uint8_t cad[] = {0x1D, 0x38, 0x53};
    keys(cad, sizeof cad);
    machine_run(&m, 20000u);
    TEST_ASSERT_EQUAL_HEX16(0x1234u, bda16(BDA_RESET_FLAG)); /* warm boot */
    TEST_ASSERT_EQUAL_HEX8(0x20u, vram_at(16u * 160u)); /* screen cleared, the POST again */
    TEST_ASSERT_TRUE(screen_contains("RP2AT-UART System Configuration"));
    TEST_ASSERT_TRUE(screen_contains("Boot failed"));
    TEST_ASSERT_EQUAL_HEX8(KB_NUM, bda8(BDA_KB_FLAGS)); /* the cold POST turns NumLock on */
    TEST_ASSERT_TRUE(bios.calls > calls);
    TEST_ASSERT_EQUAL_HEX8(0u, m.pic.isr);
    idle();                                            /* leave the INT 19h key wait again */
    machine_poke8(&m, BIOS_BDA + BDA_KB_FLAGS, 0u);
    tap(0x1E);                                         /* keyboard works after the reboot */
    TEST_ASSERT_EQUAL_HEX16(0x1E61u, read_key());
}

/* ---- callback protocol ---- */

/* OUT EEh,AL from anywhere but a stub entry does nothing. */
static void test_bios_foreign_port_ee_write_ignored(void)
{
    boot();
    static const uint8_t prog[] = {
        0xB8, 0x41, 0x0E,   /* MOV AX,0E41h (would be a teletype 'A') */
        0xE6, 0xEE,         /* OUT EEh,AL */
        0xFA, 0xF4,         /* CLI; HLT */
    };
    machine_copy_in(&m, 0x0300, prog, sizeof prog);
    uint32_t calls = bios.calls;
    uint16_t pos = bda16(BDA_CURSOR_POS);
    cpu_set_sreg(&m.cpu, SEG_CS, 0u);
    m.cpu.ip = 0x0300u;
    m.cpu.halted = false;
    m.cpu.attn = true;
    machine_run(&m, 2000u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0307u, m.cpu.ip);
    TEST_ASSERT_EQUAL_UINT32(1u, bios.ignored);
    TEST_ASSERT_EQUAL_UINT32(calls, bios.calls);
    TEST_ASSERT_EQUAL_HEX16(pos, bda16(BDA_CURSOR_POS));
    TEST_ASSERT_EQUAL_HEX16(0x0E41u, m.cpu.r[REG_AX]);
}

/* ---- ROM font ---- */

static void test_bios_rom_font8(void)
{
    TEST_ASSERT_EQUAL_HEX16(0xFA6Eu, BIOS_OFF_FONT8);
    /* glyphs 00h-7Fh of the PxPlus IBM CGA font (tools/data/font_cp437_8x8.c) */
    TEST_ASSERT_EQUAL_HEX8(0x30u, rp2at_bios_rom[BIOS_OFF_FONT8 + 0x41u * 8u]); /* 'A' row 0 */
    TEST_ASSERT_EQUAL_HEX8(0x00u, rp2at_bios_rom[BIOS_OFF_FONT8 + 0x20u * 8u]); /* blank */
    TEST_ASSERT_EQUAL_HEX8(0x00u, rp2at_bios_rom[BIOS_OFF_FONT8 + 0x41u * 8u + 7u]); /* 'A' last row */
}

static void run_all(void)
{
    RUN_TEST(test_bios_rom_layout);
    RUN_TEST(test_bios_reset_reaches_boot);
    RUN_TEST(test_bios_int10_teletype);
    RUN_TEST(test_bios_int10_teletype_scrolls);
    RUN_TEST(test_bios_int10_cursor_shape_and_pages);
    RUN_TEST(test_bios_int10_scroll_window);
    RUN_TEST(test_bios_int10_modes);
    RUN_TEST(test_bios_bda_rows_and_char_height);
    RUN_TEST(test_bios_rom_font8);
    RUN_TEST(test_bios_int10_char_functions);
    RUN_TEST(test_bios_int11_int12_int15);
    RUN_TEST(test_bios_int16_plain_key);
    RUN_TEST(test_bios_int16_shift_ctrl_alt);
    RUN_TEST(test_bios_int16_caps_and_num_lock);
    RUN_TEST(test_bios_int16_extended_keys);
    RUN_TEST(test_bios_int16_two_keys_back_to_back);
    RUN_TEST(test_bios_int16_wait_for_key);
    RUN_TEST(test_bios_int16_buffer_full);
    RUN_TEST(test_bios_ticks_at_18_2_hz);
    RUN_TEST(test_bios_ticks_midnight);
    RUN_TEST(test_bios_int1c_called_per_tick);
    RUN_TEST(test_bios_int09_hook_chains);
    RUN_TEST(test_bios_kbd_enhanced_flag_at_init);
    RUN_TEST(test_bios_kbd_e0_prefix_state);
    RUN_TEST(test_bios_kbd_right_ctrl_alt);
    RUN_TEST(test_bios_kbd_grey_keys);
    RUN_TEST(test_bios_kbd_f11_f12_and_key_102);
    RUN_TEST(test_bios_kbd_int15_intercept);
    RUN_TEST(test_bios_ctrl_break_calls_int1b);
    RUN_TEST(test_bios_ctrl_alt_del_reboots);
    RUN_TEST(test_bios_foreign_port_ee_write_ignored);
}

void run_bios_tests(void)
{
    UnitySetTestFile(__FILE__);
    on_cache = false;
    run_all();
}

/* The same tests with guest RAM behind the 4 KB cache (test_cachebus.h). */
void run_bios_cache_tests(void)
{
    UnitySetTestFile(__FILE__ " (cache bus)");
    on_cache = true;
    run_all();
    on_cache = false;
}
