/* U2 task 3: CGA card, own rows (QSPI, PSRAM clock, NOR from
 * the board info), no C:/stick/serial/clock/keyboard rows.
 * test/unit/test_bios_sysconf.c - the box "System Configuration" before the boot (bios.h "System Configuration",
 * src/core/bios_sysconf.c), on the real CPU core in a test machine (AT, CGA text card, 1 MB extended memory). A: is an
 * optional 1.44M RAM image whose boot sector is "JMP $" (the screen then stays as INT 19h left it). The screen is read
 * from the card's VRAM. */
#include <string.h>

#include "rp2atu/bdrive.h"
#include "rp2atu/bios.h"
#include "rp2atu/bios_internal.h"
#include "rp2atu/bios_rom.h"
#include "rp2atu/board_info.h"
#include "rp2atu/cmos.h"
#include "rp2atu/machine.h"
#include "rp2atu/settings.h"
#include "test_cga_card_helper.h"
#include "test_suites.h"
#include "unity.h"

#define CPU_HZ 4772727u
#define AT_EXT (1u << 20)
#define FLOPPY_144 1474560u
#define FLOPPY_720 737280u

static uint8_t ram[MACHINE_RAM_SIZE];
static uint8_t ext[AT_EXT];
static uint8_t image_a[FLOPPY_144];
static machine_t m;
static bios_t bios;
static blockdev_t bd_a;
static blockdev_ram_t ram_a;
static bool attach_b;              /* U5 task 3: power_on attaches a 720K RAM drive as B: */
static uint8_t image_b[FLOPPY_720];
static blockdev_t bd_b;
static blockdev_ram_t ram_b;
static uint8_t rtc_st;             /* the platform's rtc_state (U6a task 2) */
static uint8_t fdb_state;          /* the platform's bdrive_state */
static unsigned fdb_syncs;         /* its bdrive_sync_request calls */

static uint8_t plat_fdb_state(void *ctx)
{
    (void)ctx;
    return fdb_state;
}

static uint8_t plat_rtc_state(void *ctx)
{
    (void)ctx;
    return rtc_st;
}

static void plat_fdb_sync(void *ctx)
{
    (void)ctx;
    fdb_syncs++;
}

static uint8_t char_at(unsigned row, unsigned col) { return test_cga_text((row * 80u + col) * 2u); }
static uint8_t attr_at(unsigned row, unsigned col) { return test_cga_text((row * 80u + col) * 2u + 1u); }

/* text at any column of that screen row */
static bool row_has(unsigned row, const char *text)
{
    size_t n = strlen(text);
    for (unsigned col = 0; col + n <= 80u; col++) {
        bool match = true;
        for (size_t i = 0; i < n && match; i++)
            match = char_at(row, col + (unsigned)i) == (uint8_t)text[i];
        if (match)
            return true;
    }
    return false;
}

static void run_ms(unsigned ms)
{
    uint64_t end = machine_cycles(&m) + (uint64_t)ms * (CPU_HZ / 1000u);
    while (machine_cycles(&m) < end)
        machine_run(&m, 5000u);
}

static void tap(uint8_t make)
{
    TEST_ASSERT_TRUE(machine_key(&m, make));
    machine_run(&m, 5000u);
    TEST_ASSERT_TRUE(machine_key(&m, (uint8_t)(make | 0x80u)));
    machine_run(&m, 20000u);
}

/* A fresh machine with the settings s (NULL = defaults), the platform plat (NULL = none), A: an image of a_size bytes
 * (0 = none; boot sector "JMP $"); power on and run 1 s (no POST window: the box comes at once). */
static void power_on(const bios_platform_t *plat, const settings_t *s, uint32_t a_size)
{
    memset(ram, 0, sizeof ram);
    machine_config_t cfg = {AT_EXT, test_cga_card()};
    machine_mem_t mem = {ram, rp2at_bios_rom, ext};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    if (a_size != 0u) {
        memset(image_a, 0, sizeof image_a);
        image_a[0] = 0xEBu; /* JMP $ */
        image_a[1] = 0xFEu;
        blockdev_ram_init(&bd_a, &ram_a, image_a, a_size);
        machine_attach_drive(&m, 0u, &bd_a);
    }
    if (attach_b) {
        blockdev_ram_init(&bd_b, &ram_b, image_b, sizeof image_b);
        machine_attach_drive(&m, 1u, &bd_b);
    }
    bios_init(&bios, &m);
    bios_set_platform(&bios, plat);
    bios_set_settings(&bios, s);
    machine_reset(&m);
    run_ms(1000);
}

/* a board info: level, fallback, PSRAM SCK in kHz, NOR JEDEC ID */
static ru_board_info_t board(ru_qspi_level_t level, bool fallback, uint32_t sck_khz, uint8_t j0, uint8_t j1, uint8_t j2)
{
    ru_board_info_t bi;
    ru_board_info_clear(&bi);
    bi.qspi_level = level;
    bi.qspi_fallback = fallback;
    bi.psram_sck_khz = sck_khz;
    bi.nor_sck_khz = 31500u;
    const uint8_t id[3] = {j0, j1, j2};
    ru_board_info_set_nor(&bi, id);
    if (bi.nor_supported && bi.nor_mode == RU_ND_MODE_QUAD) { /* fake: the QPI attempt succeeded */
        bi.nor_qpi_ok = true;
        bi.nor_mode = RU_ND_MODE_QPI;
    }
    return bi;
}

/* ---- tests ---- */

static void test_box_defaults_no_platform(void)
{
    power_on(NULL, NULL, 0u);
    TEST_ASSERT_EQUAL_HEX8(0xC9u, char_at(0u, 2u));
    TEST_ASSERT_EQUAL_HEX8(0xCDu, char_at(0u, 39u));
    TEST_ASSERT_EQUAL_HEX8(0xBBu, char_at(0u, 77u));
    TEST_ASSERT_EQUAL_HEX8(0xBAu, char_at(1u, 2u));
    TEST_ASSERT_EQUAL_HEX8(0xBAu, char_at(1u, 77u));
    TEST_ASSERT_EQUAL_HEX8(0xCCu, char_at(2u, 2u));
    TEST_ASSERT_EQUAL_HEX8(0xD1u, char_at(2u, 39u));
    TEST_ASSERT_EQUAL_HEX8(0xB9u, char_at(2u, 77u));
    for (unsigned row = 3u; row <= 8u; row++) { /* U5 task 3: 6 rows (Floppy B:) */
        TEST_ASSERT_EQUAL_HEX8(0xBAu, char_at(row, 2u));
        TEST_ASSERT_EQUAL_HEX8(0xB3u, char_at(row, 39u));
        TEST_ASSERT_EQUAL_HEX8(0xBAu, char_at(row, 77u));
    }
    TEST_ASSERT_EQUAL_HEX8(0xC8u, char_at(9u, 2u));
    TEST_ASSERT_EQUAL_HEX8(0xCFu, char_at(9u, 39u));
    TEST_ASSERT_EQUAL_HEX8(0xBCu, char_at(9u, 77u));
    TEST_ASSERT_EQUAL_HEX8(0x20u, char_at(0u, 0u)); /* the screen was cleared: nothing left of the POST banner */
    TEST_ASSERT_FALSE(row_has(0u, "RP2AT-UART BIOS"));
    TEST_ASSERT_TRUE(row_has(1u, "RP2AT-UART System Configuration"));
    TEST_ASSERT_EQUAL_HEX8('R', char_at(1u, 24u));
    /* the whole box is light grey 07h: no cell of rows 0-9 has another attribute */
    for (unsigned row = 0; row <= 9u; row++)
        for (unsigned col = 0; col < 80u; col++)
            TEST_ASSERT_EQUAL_HEX8(0x07u, attr_at(row, col));
    TEST_ASSERT_TRUE(row_has(3u, "Processor     : 80286"));
    TEST_ASSERT_EQUAL_HEX8('P', char_at(3u, 4u));
    TEST_ASSERT_EQUAL_HEX8(':', char_at(3u, 18u));
    TEST_ASSERT_EQUAL_HEX8('8', char_at(3u, 20u));
    TEST_ASSERT_TRUE(row_has(3u, "Hard Disk C:  : none (no NOR)")); /* U3 task 4: no platform state, no C: */
    TEST_ASSERT_EQUAL_HEX8('H', char_at(3u, 41u));
    TEST_ASSERT_EQUAL_HEX8(':', char_at(3u, 55u));
    TEST_ASSERT_EQUAL_HEX8('n', char_at(3u, 57u));
    TEST_ASSERT_TRUE(row_has(4u, "Base Memory   : 640 KB"));
    TEST_ASSERT_TRUE(row_has(4u, "Boot Order    : C:, A: (no C:)")); /* the default since U3 task 4 */
    TEST_ASSERT_TRUE(row_has(5u, "Ext. Memory   : 1024 KB")); /* the test machine has 1 MB */
    TEST_ASSERT_TRUE(row_has(5u, "QSPI Speed    : -"));
    TEST_ASSERT_TRUE(row_has(6u, "Display       : CGA (text only)"));
    TEST_ASSERT_TRUE(row_has(6u, "PSRAM Clock   : -"));
    TEST_ASSERT_TRUE(row_has(7u, "Floppy A:     : None"));
    TEST_ASSERT_TRUE(row_has(7u, "NOR Flash     : -"));
    TEST_ASSERT_TRUE(row_has(8u, "Floppy B:     : None")); /* U5 task 3: no B: */
    TEST_ASSERT_TRUE(row_has(8u, "RTC           : None"));  /* U6a task 2: the right column ends with RTC */
    TEST_ASSERT_TRUE(row_has(10u, "Booting from A:")); /* the messages below the box */
    TEST_ASSERT_TRUE(row_has(11u, "Boot failed"));
    TEST_ASSERT_EQUAL_HEX8(0x07u, attr_at(10u, 0u));
}

static void test_box_board_and_floppy(void)
{
    const ru_board_info_t bi = board(RU_QSPI_NORMAL, false, 21000u, 0xEFu, 0x40u, 0x18u);
    const bios_platform_t plat = {.board = &bi, .floppy_src = "flash"};
    power_on(&plat, NULL, FLOPPY_144);
    TEST_ASSERT_TRUE(row_has(7u, "Floppy A:     : 1440 KB (flash)"));
    TEST_ASSERT_TRUE(row_has(5u, "QSPI Speed    : Normal"));
    TEST_ASSERT_TRUE(row_has(6u, "PSRAM Clock   : 21.00 MHz"));
    TEST_ASSERT_TRUE(row_has(7u, "NOR Flash     : W25Q128 16 MB QPI"));
    TEST_ASSERT_TRUE(row_has(10u, "Booting from A:"));
    TEST_ASSERT_EQUAL_HEX16(0x7C00u, m.cpu.ip); /* booted: the JMP $ of the boot sector */
}

/* U2b: the boot floppy is a 720 KB medium: the box shows its size, CMOS 10h reports drive type 3 for A: and INT 19h
 * boots from it */
static void test_box_floppy_720k(void)
{
    const ru_board_info_t bi = board(RU_QSPI_NORMAL, false, 21000u, 0xEFu, 0x40u, 0x18u);
    const bios_platform_t plat = {.board = &bi, .floppy_src = "flash"};
    power_on(&plat, NULL, FLOPPY_720);
    TEST_ASSERT_TRUE(row_has(7u, "Floppy A:     : 720 KB (flash)"));
    TEST_ASSERT_TRUE(row_has(10u, "Booting from A:"));
    TEST_ASSERT_EQUAL_HEX16(0x7C00u, m.cpu.ip);
    TEST_ASSERT_EQUAL_HEX8(0x30u, bios_cmos_rd(&bios, CMOS_FLOPPY));
}

static void test_box_qspi_and_nor_variants(void)
{
    ru_board_info_t bi = board(RU_QSPI_SAFE, true, 10500u, 0x00u, 0x00u, 0x00u);
    const bios_platform_t plat = {.board = &bi};
    power_on(&plat, NULL, FLOPPY_144);
    TEST_ASSERT_TRUE(row_has(5u, "QSPI Speed    : Safe (auto)"));
    TEST_ASSERT_TRUE(row_has(6u, "PSRAM Clock   : 10.50 MHz"));
    TEST_ASSERT_TRUE(row_has(7u, "NOR Flash     : not found"));
    TEST_ASSERT_TRUE(row_has(7u, "Floppy A:     : 1440 KB"));
    TEST_ASSERT_FALSE(row_has(7u, "("));
    bi = board(RU_QSPI_SAFE, false, 12600u, 0xC2u, 0x20u, 0x18u);
    power_on(&plat, NULL, 0u);
    TEST_ASSERT_TRUE(row_has(5u, "QSPI Speed    : Safe"));
    TEST_ASSERT_FALSE(row_has(5u, "(auto)"));
    TEST_ASSERT_TRUE(row_has(7u, "NOR Flash     : C22018 16 MB QPI"));
    bi = board(RU_QSPI_NORMAL, false, 21000u, 0xEFu, 0x70u, 0x14u); /* W25Q80, 1 MB: below 4 MB, not supported */
    power_on(&plat, NULL, 0u);
    TEST_ASSERT_TRUE(row_has(7u, "NOR Flash     : not supported"));
    TEST_ASSERT_TRUE(row_has(10u, "NOR: not supported (EF 70 14)"));
    TEST_ASSERT_TRUE(row_has(11u, "Booting from A:")); /* the cursor moved down by the note */
    bi = board(RU_QSPI_NORMAL, false, 21000u, 0xFFu, 0xFFu, 0xFFu);
    power_on(&plat, NULL, 0u);
    TEST_ASSERT_TRUE(row_has(7u, "NOR Flash     : not found"));
}

/* U3 task 2: the NOR row's mode word and the notes under the box (QE written once, read check failed, init failed) */
static void test_box_nor_modes_and_notes(void)
{
    ru_board_info_t bi = board(RU_QSPI_NORMAL, false, 21000u, 0xEFu, 0x40u, 0x18u);
    const bios_platform_t plat = {.board = &bi};
    TEST_ASSERT_TRUE(bi.nor_qpi_ok);
    power_on(&plat, NULL, FLOPPY_144);
    TEST_ASSERT_TRUE(row_has(7u, "NOR Flash     : W25Q128 16 MB QPI")); /* attempt ok */
    bi.nor_qpi_ok = false; /* attempt failed: the base mode shows */
    bi.nor_mode = RU_ND_MODE_QUAD;
    power_on(&plat, NULL, FLOPPY_144);
    TEST_ASSERT_TRUE(row_has(7u, "NOR Flash     : W25Q128 16 MB QUAD"));
    bi.nor_mode = RU_ND_MODE_SPI;
    power_on(&plat, NULL, FLOPPY_144);
    TEST_ASSERT_TRUE(row_has(7u, "NOR Flash     : W25Q128 16 MB SPI"));
    TEST_ASSERT_TRUE(row_has(10u, "Booting from A:")); /* no note */
    bi.nor_mode = RU_ND_MODE_QUAD;
    power_on(&plat, NULL, FLOPPY_144);
    TEST_ASSERT_TRUE(row_has(7u, "NOR Flash     : W25Q128 16 MB QUAD"));
    bi.nor_qe_written = true;
    power_on(&plat, NULL, FLOPPY_144);
    TEST_ASSERT_TRUE(row_has(10u, "NOR: QE bit set (one-time)"));
    TEST_ASSERT_TRUE(row_has(11u, "Booting from A:"));
    bi.nor_qe_written = false;
    bi.nor_qe_blocked = true;
    power_on(&plat, NULL, FLOPPY_144);
    TEST_ASSERT_TRUE(row_has(10u, "NOR: QE bit missing (not written)"));
    bi.nor_qe_blocked = false;
    bi.nor_supported = false;
    bi.nor_reason = RU_NOR_REASON_READ_CHECK;
    bi.nor_check = RU_NOR_CHECK_FAILED;
    power_on(&plat, NULL, FLOPPY_144);
    TEST_ASSERT_TRUE(row_has(7u, "NOR Flash     : read check failed"));
    TEST_ASSERT_TRUE(row_has(10u, "NOR: read check failed (C: off)"));
    TEST_ASSERT_TRUE(row_has(11u, "Booting from A:"));
    bi.nor_reason = RU_NOR_REASON_INIT;
    power_on(&plat, NULL, FLOPPY_144);
    TEST_ASSERT_TRUE(row_has(7u, "NOR Flash     : init failed"));
    TEST_ASSERT_TRUE(row_has(10u, "NOR: init failed (C: off)"));
    /* read check failed and QE written: two notes */
    bi.nor_reason = RU_NOR_REASON_READ_CHECK;
    bi.nor_qe_written = true;
    power_on(&plat, NULL, FLOPPY_144);
    TEST_ASSERT_TRUE(row_has(10u, "NOR: read check failed (C: off)"));
    TEST_ASSERT_TRUE(row_has(11u, "NOR: QE bit set (one-time)"));
    TEST_ASSERT_TRUE(row_has(12u, "Booting from A:"));
}

static void test_box_settings(void)
{
    settings_t s;
    settings_defaults(&s);
    s.v[SETTINGS_BOOT_ORDER] = SETTINGS_BOOT_C_A;
    s.v[SETTINGS_HARD_DISK] = SETTINGS_HDD_OFF;
    power_on(NULL, &s, FLOPPY_144);
    TEST_ASSERT_TRUE(row_has(4u, "Boot Order    : C:, A: (no C:)"));
    TEST_ASSERT_TRUE(row_has(3u, "Hard Disk C:  : Off"));
    TEST_ASSERT_FALSE(row_has(3u, "Auto"));
    TEST_ASSERT_EQUAL_HEX16(0x7C00u, m.cpu.ip); /* C:, A: without a C: boots from A: */
    s.v[SETTINGS_BOOT_ORDER] = SETTINGS_BOOT_A_ONLY;
    power_on(NULL, &s, FLOPPY_144);
    TEST_ASSERT_TRUE(row_has(4u, "Boot Order    : A: only"));
    TEST_ASSERT_FALSE(row_has(4u, "(no C:)"));
    TEST_ASSERT_EQUAL_HEX16(0x7C00u, m.cpu.ip);
}

static void test_box_once_per_boot(void)
{
    power_on(NULL, NULL, 0u);
    tap(0x1Cu);                                     /* Boot failed -> retry */
    run_ms(500);
    TEST_ASSERT_TRUE(row_has(12u, "Booting from A:"));
    TEST_ASSERT_TRUE(row_has(13u, "Boot failed"));  /* the retry's messages below the first ones: no redraw */
    TEST_ASSERT_TRUE(row_has(10u, "Booting from A:"));
    TEST_ASSERT_EQUAL_HEX8(0xC9u, char_at(0u, 2u)); /* the box is still there */
}

/* U5 task 3: the row "Floppy B:" - from the platform state (READY with the size of the medium, incompatible + a note),
 * without a platform hook from drive 1; CMOS 10h and the equipment word count B:; every cold POST asks for a B: sync */
/* U6a task 2: the row "RTC" (6th row of the right column - the box keeps its height, bottom frame row 9), the values
 * None / DS3231 / DS3231 invalid, the note under the box only for "invalid" */
static void test_box_rtc(void)
{
    power_on(NULL, NULL, 0u); /* no platform: None */
    TEST_ASSERT_TRUE(row_has(8u, "RTC           : None"));
    TEST_ASSERT_TRUE(row_has(10u, "Booting from A:"));
    TEST_ASSERT_EQUAL_HEX8(0xC8u, char_at(9u, 2u)); /* bottom frame unchanged */
    const bios_platform_t none = {.board = NULL};   /* a platform without the hook: None */
    power_on(&none, NULL, 0u);
    TEST_ASSERT_TRUE(row_has(8u, "RTC           : None"));
    const bios_platform_t plat = {.rtc_state = plat_rtc_state};
    rtc_st = BIOS_RTC_NONE;
    power_on(&plat, NULL, 0u);
    TEST_ASSERT_TRUE(row_has(8u, "RTC           : None"));
    TEST_ASSERT_FALSE(row_has(10u, "RTC:"));
    TEST_ASSERT_TRUE(row_has(10u, "Booting from A:"));
    rtc_st = BIOS_RTC_OK;
    power_on(&plat, NULL, 0u);
    TEST_ASSERT_TRUE(row_has(8u, "RTC           : DS3231"));
    TEST_ASSERT_FALSE(row_has(8u, "invalid"));
    TEST_ASSERT_FALSE(row_has(10u, "RTC:"));
    TEST_ASSERT_TRUE(row_has(10u, "Booting from A:"));
    TEST_ASSERT_EQUAL_HEX8(0xBAu, char_at(8u, 77u)); /* the value stays inside the box */
    rtc_st = BIOS_RTC_INVALID;
    power_on(&plat, NULL, 0u);
    TEST_ASSERT_TRUE(row_has(8u, "RTC           : DS3231 invalid"));
    TEST_ASSERT_EQUAL_HEX8(0xBAu, char_at(8u, 77u));
    TEST_ASSERT_TRUE(row_has(10u, "RTC: time invalid - set it with DATE and TIME"));
    TEST_ASSERT_TRUE(row_has(11u, "Booting from A:"));
    TEST_ASSERT_EQUAL_HEX8(0xC8u, char_at(9u, 2u));
}

static void test_box_floppy_b(void)
{
    attach_b = true;
    power_on(NULL, NULL, FLOPPY_720); /* no platform: B: from drive 1 */
    TEST_ASSERT_TRUE(row_has(8u, "Floppy B:     : 720 KB (flash)"));
    TEST_ASSERT_TRUE(row_has(10u, "Booting from A:"));
    TEST_ASSERT_EQUAL_HEX8(0x33u, bios_cmos_rd(&bios, CMOS_FLOPPY)); /* A: and B: 720K */
    TEST_ASSERT_EQUAL_HEX16(0x0041u, machine_peek16(&m, BIOS_BDA + BDA_EQUIPMENT) & 0x00C1u); /* two drives */
    const bios_platform_t plat = {.bdrive_state = plat_fdb_state, .bdrive_sync_request = plat_fdb_sync};
    fdb_state = BIOS_FDB_READY;
    fdb_syncs = 0u;
    power_on(&plat, NULL, FLOPPY_720);
    TEST_ASSERT_TRUE(row_has(8u, "Floppy B:     : 720 KB (flash)"));
    TEST_ASSERT_EQUAL_UINT(1u, fdb_syncs);
    /* incompatible: not attached, the value and a note; the boot moves down by one row */
    attach_b = false;
    fdb_state = BIOS_FDB_INCOMPATIBLE;
    power_on(&plat, NULL, FLOPPY_720);
    TEST_ASSERT_TRUE(row_has(8u, "Floppy B:     : incompatible"));
    TEST_ASSERT_TRUE(row_has(10u, "B: incompatible format - not attached"));
    TEST_ASSERT_TRUE(row_has(11u, "Booting from A:"));
    TEST_ASSERT_EQUAL_HEX8(0x30u, bios_cmos_rd(&bios, CMOS_FLOPPY)); /* only A: */
    TEST_ASSERT_EQUAL_HEX16(0x0001u, machine_peek16(&m, BIOS_BDA + BDA_EQUIPMENT) & 0x00C1u);
    /* overlap and flash error are told apart from "no B:" */
    fdb_state = BIOS_FDB_OVERLAP;
    power_on(&plat, NULL, FLOPPY_720);
    TEST_ASSERT_TRUE(row_has(8u, "Floppy B:     : not attached"));
    TEST_ASSERT_TRUE(row_has(10u, "B: not attached - firmware image overlaps B:"));
    TEST_ASSERT_TRUE(row_has(11u, "Booting from A:"));
    fdb_state = BIOS_FDB_FAILED;
    power_on(&plat, NULL, FLOPPY_720);
    TEST_ASSERT_TRUE(row_has(8u, "Floppy B:     : not attached"));
    TEST_ASSERT_TRUE(row_has(10u, "B: not attached - flash error"));
    TEST_ASSERT_TRUE(row_has(11u, "Booting from A:"));
    fdb_state = BIOS_FDB_NONE;
    power_on(&plat, NULL, FLOPPY_720);
    TEST_ASSERT_TRUE(row_has(8u, "Floppy B:     : None"));
    TEST_ASSERT_TRUE(row_has(10u, "Booting from A:"));
    /* the state mapping of bdrive */
    TEST_ASSERT_EQUAL_UINT8(BIOS_FDB_READY, bios_fdb_state_of(BDRIVE_READY));
    TEST_ASSERT_EQUAL_UINT8(BIOS_FDB_INCOMPATIBLE, bios_fdb_state_of(BDRIVE_INCOMPATIBLE));
    TEST_ASSERT_EQUAL_UINT8(BIOS_FDB_NONE, bios_fdb_state_of(BDRIVE_NONE));
    TEST_ASSERT_EQUAL_UINT8(BIOS_FDB_NONE, bios_fdb_state_of(BDRIVE_PREPARE));
    TEST_ASSERT_EQUAL_UINT8(BIOS_FDB_OVERLAP, bios_fdb_state_of(BDRIVE_OVERLAP));
    TEST_ASSERT_EQUAL_UINT8(BIOS_FDB_FAILED, bios_fdb_state_of(BDRIVE_FAILED));
}

/* the longest values end with a blank column before the divider resp. the right frame */
static void test_box_value_widths(void)
{
    const ru_board_info_t bi = board(RU_QSPI_SAFE, true, 10500u, 0xC2u, 0x20u, 0x18u);
    const bios_platform_t plat = {.board = &bi, .floppy_src = "a-long-source"};
    power_on(&plat, NULL, FLOPPY_144);
    TEST_ASSERT_EQUAL_HEX8(0x20u, char_at(7u, 38u)); /* "1440 KB (a-long-so" cut at 18 */
    TEST_ASSERT_EQUAL_HEX8('o', char_at(7u, 37u));
    TEST_ASSERT_EQUAL_HEX8(0xB3u, char_at(7u, 39u));
    TEST_ASSERT_EQUAL_HEX8(0x20u, char_at(7u, 76u));
    TEST_ASSERT_EQUAL_HEX8(0xBAu, char_at(7u, 77u));
}

void run_bios_sysconf_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_box_defaults_no_platform);
    RUN_TEST(test_box_board_and_floppy);
    RUN_TEST(test_box_floppy_720k);
    RUN_TEST(test_box_qspi_and_nor_variants);
    RUN_TEST(test_box_nor_modes_and_notes);
    RUN_TEST(test_box_settings);
    RUN_TEST(test_box_once_per_boot);
    RUN_TEST(test_box_value_widths);
    RUN_TEST(test_box_floppy_b);
    RUN_TEST(test_box_rtc);
}
