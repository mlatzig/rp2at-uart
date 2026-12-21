/* U2 task 3: CGA card, no disk tools/turbo/stick/speaker/clock
 * rows; Esc continues the boot.
 * test/unit/test_bios_setup.c - the BIOS setup page (bios.h "Setup page", src/core/bios_setup.c), on the real CPU core
 * in a test machine (AT, CGA text card, 1 MB extended memory, no drives). DEL or F2 in the POST window opens the page;
 * keys are tapped as Set-1 scancodes (grey arrows with E0 in front), the screen is read from the card's VRAM, port E9h
 * is collected through the machine's debug port. The platform's save/restart hooks are fakes that count. */
#include <string.h>

#include "rp2atu/bios.h"
#include "rp2atu/bios_rom.h"
#include "rp2atu/machine.h"
#include "rp2atu/settings.h"
#include "test_cga_card_helper.h"
#include "test_suites.h"
#include "unity.h"

#define CPU_HZ 4772727u
#define AT_EXT (1u << 20)

#define SC_DEL 0x53u
#define SC_F2 0x3Cu

static uint8_t ram[MACHINE_RAM_SIZE];
static uint8_t ext[AT_EXT];
static machine_t m;
static bios_t bios;
static char e9[4096];
static unsigned e9_len;

static settings_t saved;
static uint8_t saved_block[32];
static unsigned saves, restarts;
static bool save_ok = true;

static bool io_save(void *ctx, const settings_t *s)
{
    (void)ctx;
    saves++;
    if (save_ok) {
        saved = *s;
        settings_encode(s, saved_block);
    }
    return save_ok;
}
static void io_restart(void *ctx) { (void)ctx; restarts++; }
static bool wait_yes(void *ctx) { (void)ctx; return true; }
static const bios_platform_t plat_io = {.post_wait = wait_yes, .save = io_save, .restart = io_restart};
static const bios_platform_t plat_no_io = {.post_wait = wait_yes};

/* U3 task 4: the "Erase C:" hooks (fakes): the C: state, begin's result, progress steps per round, a failure */
static struct {
    uint8_t state;
    int begin_rc;
    unsigned begins, rounds;
    int step;       /* progress per round */
    int fail_at;    /* progress returns -fail_code at this round (0 = never) */
    int fail_code;
} fe;
static uint8_t fe_state(void *ctx) { (void)ctx; return fe.state; }
static int fe_begin(void *ctx)
{
    (void)ctx;
    fe.begins++;
    fe.rounds = 0;
    return fe.begin_rc;
}
static int fe_progress(void *ctx)
{
    (void)ctx;
    fe.rounds++;
    if (fe.fail_at != 0 && (int)fe.rounds >= fe.fail_at)
        return -fe.fail_code;
    int p = (int)fe.rounds * fe.step;
    return p > 100 ? 100 : p;
}
static const bios_platform_t plat_erase = {.post_wait = wait_yes, .save = io_save, .restart = io_restart,
                                           .hdd_state = fe_state, .hdd_erase_begin = fe_begin,
                                           .hdd_erase_progress = fe_progress};
static void fe_reset(uint8_t state)
{
    memset(&fe, 0, sizeof fe);
    fe.state = state;
    fe.step = 10;
}

/* U5 task 5: the USB hand-over hooks (fakes): availability per drive, begin's result, the status the page shows, the
 * keys it passes on */
static struct {
    bool avail_b, avail_c, begin_ok;
    unsigned begins, status_calls;
    char drive;
    ru_usbx_status_t st;
    unsigned keys[16];
    unsigned n_keys;
} fu;
static bool fu_avail(void *ctx, char d) { (void)ctx; return d == 'B' ? fu.avail_b : d == 'C' ? fu.avail_c : false; }
static bool fu_begin(void *ctx, char d)
{
    (void)ctx;
    fu.begins++;
    fu.drive = d;
    return fu.begin_ok;
}
static void fu_status(void *ctx, ru_usbx_status_t *st)
{
    (void)ctx;
    fu.status_calls++;
    *st = fu.st;
}
static void fu_key(void *ctx, unsigned key)
{
    (void)ctx;
    if (fu.n_keys < 16u)
        fu.keys[fu.n_keys++] = key;
}
static void fu_reset(bool b, bool c, uint8_t hdd_state)
{
    memset(&fu, 0, sizeof fu);
    fu.avail_b = b;
    fu.avail_c = c;
    fu.begin_ok = true;
    fu.st.keys = "";
    fe_reset(hdd_state);
}
static const bios_platform_t plat_usb = {.post_wait = wait_yes, .save = io_save, .restart = io_restart,
                                         .hdd_state = fe_state, .hdd_erase_begin = fe_begin,
                                         .hdd_erase_progress = fe_progress, .usb_export_available = fu_avail,
                                         .usb_export_begin = fu_begin, .usb_export_status = fu_status,
                                         .usb_export_key = fu_key};
/* the same without the erase hooks */
static const bios_platform_t plat_usb_only = {.post_wait = wait_yes, .save = io_save, .restart = io_restart,
                                              .hdd_state = fe_state, .usb_export_available = fu_avail,
                                              .usb_export_begin = fu_begin, .usb_export_status = fu_status,
                                              .usb_export_key = fu_key};

static void on_e9(void *ctx, uint8_t ch)
{
    (void)ctx;
    if (e9_len + 1u < sizeof e9)
        e9[e9_len++] = (char)ch;
    e9[e9_len] = '\0';
}

static uint8_t char_at(unsigned row, unsigned col) { return test_cga_text((row * 80u + col) * 2u); }
static uint8_t attr_at(unsigned row, unsigned col) { return test_cga_text((row * 80u + col) * 2u + 1u); }

static bool screen_contains(const char *text)
{
    size_t n = strlen(text);
    for (unsigned row = 0; row < 25u; row++)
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

static void tap_ext(uint8_t make) /* E0-prefixed (grey arrows, grey Del) */
{
    TEST_ASSERT_TRUE(machine_key(&m, 0xE0u));
    tap(make);
}

/* Power on with the settings start (NULL = defaults) and the platform plat; in the POST window open the page with the
 * key scan (E0-prefixed if grey). */
static void open_setup_full(const settings_t *start, uint8_t scan, bool grey, const bios_platform_t *plat)
{
    e9_len = 0;
    e9[0] = '\0';
    saves = restarts = 0;
    memset(&saved, 0, sizeof saved);
    memset(saved_block, 0, sizeof saved_block);
    memset(ram, 0, sizeof ram);
    machine_config_t cfg = {AT_EXT, test_cga_card()};
    machine_mem_t mem = {ram, rp2at_bios_rom, ext};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    machine_set_debug_port(&m, on_e9, NULL);
    bios_init(&bios, &m);
    bios_set_platform(&bios, plat);
    bios_set_settings(&bios, start);
    machine_reset(&m);
    run_ms(500);
    TEST_ASSERT_TRUE(screen_contains("Press DEL or F2 for Setup"));
    if (grey)
        tap_ext(scan);
    else
        tap(scan);
    run_ms(50);
}

static void open_setup(const settings_t *start) { open_setup_full(start, SC_DEL, true, &plat_io); }

static void test_del_opens_page(void)
{
    open_setup(NULL);
    TEST_ASSERT_TRUE(screen_contains("RP2AT-UART BIOS Setup"));
    TEST_ASSERT_TRUE(screen_contains("Boot Order"));
    TEST_ASSERT_TRUE(screen_contains("[C:, A:        ]")); /* the default since U3 task 4 */
    TEST_ASSERT_TRUE(screen_contains("Hard Disk C:"));
    TEST_ASSERT_TRUE(screen_contains("[Auto          ]"));
    TEST_ASSERT_FALSE(screen_contains("NumLock")); /* reserved byte: no row */
    TEST_ASSERT_TRUE(screen_contains("Speaker LED"));
    TEST_ASSERT_TRUE(screen_contains("Which drives the BIOS"));
    TEST_ASSERT_FALSE(screen_contains("Press DEL or F2 for Setup"));
    TEST_ASSERT_EQUAL_HEX8('R', char_at(1u, 29u));   /* title centred */
    TEST_ASSERT_EQUAL_HEX8(0x1Fu, attr_at(0u, 0u));   /* the whole screen blue */
    TEST_ASSERT_EQUAL_HEX8(0x1Eu, attr_at(1u, 29u));  /* title yellow */
    TEST_ASSERT_EQUAL_HEX8(0x71u, attr_at(4u, 7u));   /* row 0 selected: label cell inverse */
    TEST_ASSERT_EQUAL_HEX8(0x1Eu, attr_at(5u, 27u));  /* value of an unselected row yellow */
    TEST_ASSERT_EQUAL_HEX8(0xDAu, char_at(3u, 5u));   /* frame top left */
    TEST_ASSERT_EQUAL_HEX8(0xC2u, char_at(3u, 48u));  /* pane divider */
    TEST_ASSERT_EQUAL_HEX8(0xD9u, char_at(9u, 74u));  /* frame bottom right */
    TEST_ASSERT_FALSE(screen_contains("Boot failed"));
}

/* The rest of the layout (bios.h "Setup page"): frame, separator, action, help and key rows. */
static void test_layout(void)
{
    open_setup(NULL);
    TEST_ASSERT_EQUAL_HEX8(0xBFu, char_at(3u, 74u));
    TEST_ASSERT_EQUAL_HEX8(0xC4u, char_at(3u, 6u));
    TEST_ASSERT_EQUAL_HEX8(0xB3u, char_at(4u, 5u));
    TEST_ASSERT_EQUAL_HEX8(0xB3u, char_at(6u, 48u));
    TEST_ASSERT_EQUAL_HEX8(0xB3u, char_at(8u, 74u));
    TEST_ASSERT_EQUAL_HEX8(0xB3u, char_at(7u, 5u));    /* separator row 7 (3 visible fields) */
    TEST_ASSERT_EQUAL_HEX8(0xC4u, char_at(7u, 47u));
    TEST_ASSERT_EQUAL_HEX8(0xB3u, char_at(7u, 48u));
    TEST_ASSERT_EQUAL_HEX8(' ', char_at(7u, 49u));     /* the help pane is not crossed */
    TEST_ASSERT_EQUAL_HEX8(0xC0u, char_at(9u, 5u));
    TEST_ASSERT_EQUAL_HEX8(0xC1u, char_at(9u, 48u));
    TEST_ASSERT_EQUAL_HEX8(0xC4u, char_at(9u, 73u));
    TEST_ASSERT_EQUAL_HEX8('L', char_at(8u, 7u));      /* Load Defaults */
    TEST_ASSERT_TRUE(screen_contains("Load Defaults"));
    TEST_ASSERT_FALSE(screen_contains("Disk Tools"));
    TEST_ASSERT_EQUAL_HEX8('I', char_at(4u, 50u));     /* "Item help:" */
    TEST_ASSERT_EQUAL_HEX8(0x1Eu, attr_at(4u, 50u));
    TEST_ASSERT_EQUAL_HEX8('W', char_at(5u, 50u));
    TEST_ASSERT_EQUAL_HEX8(0x1Fu, attr_at(5u, 50u));
    TEST_ASSERT_EQUAL_HEX8(0x18u, char_at(10u, 2u));   /* key row */
    TEST_ASSERT_TRUE(screen_contains("F10 Save & Restart  Esc Discard & Boot"));
    TEST_ASSERT_EQUAL_HEX8(0x71u, attr_at(4u, 47u));   /* the bar ends at X0+42 */
    TEST_ASSERT_EQUAL_HEX8(0x1Fu, attr_at(4u, 48u));
    TEST_ASSERT_EQUAL_HEX8(0x71u, attr_at(4u, 27u));   /* the value of the selected row inverse too */
    TEST_ASSERT_EQUAL_UINT(0u, bios.ignored);
}

static void test_f2_and_plain_del_open_page(void)
{
    open_setup_full(NULL, SC_F2, false, &plat_io);
    TEST_ASSERT_TRUE(screen_contains("RP2AT-UART BIOS Setup"));
    open_setup_full(NULL, SC_DEL, false, &plat_io);  /* keypad Del */
    TEST_ASSERT_TRUE(screen_contains("RP2AT-UART BIOS Setup"));
}

/* Boot Order (default C:, A:) Right/Space/Left -> A: only, F10: the save hook gets the expected 14-byte block, then
 * the restart hook. */
static void test_change_and_save(void)
{
    open_setup(NULL);
    tap_ext(0x4Du);                                /* right: A: only */
    TEST_ASSERT_TRUE(screen_contains("[A: only       ]"));
    tap(0x39u);                                    /* space: wraps to A:, C: */
    TEST_ASSERT_TRUE(screen_contains("[A:, C:        ]"));
    tap_ext(0x4Bu);                                /* left: A: only */
    TEST_ASSERT_TRUE(screen_contains("[A: only       ]"));
    tap(0x44u);                                    /* F10 */
    run_ms(50);
    TEST_ASSERT_EQUAL_UINT(1u, saves);
    TEST_ASSERT_EQUAL_UINT(1u, restarts);
    TEST_ASSERT_EQUAL_UINT8(SETTINGS_BOOT_A_ONLY, settings_get(&saved, SETTINGS_BOOT_ORDER));
    /* "R2AU", version 1, 4 field bytes 02 00 00 00, CRC-32 */
    static const uint8_t head[] = {'R', '2', 'A', 'U', 1u, 4u, 2u, 0u, 0u, 0u};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(head, saved_block, sizeof head);
    TEST_ASSERT_EQUAL_UINT8(SETTINGS_BOOT_A_ONLY, settings_get(&bios.settings, SETTINGS_BOOT_ORDER)); /* applied */
    TEST_ASSERT_TRUE(screen_contains("Settings saved - restarting"));
    TEST_ASSERT_EQUAL_HEX8(0x1Eu, attr_at(12u, 5u)); /* status row */
    TEST_ASSERT_NOT_NULL(strstr(e9, "[setup] saved, restarting"));
    run_ms(500);                                   /* waits for the platform: no boot */
    TEST_ASSERT_FALSE(screen_contains("Boot failed"));
    tap(0x44u);                                    /* keys after the restart request change nothing */
    run_ms(50);
    TEST_ASSERT_EQUAL_UINT(1u, saves);
    TEST_ASSERT_EQUAL_UINT(1u, restarts);
}

static void test_left_wraps_and_rows(void)
{
    open_setup(NULL);
    tap_ext(0x50u);                                /* down: Hard Disk C: */
    TEST_ASSERT_EQUAL_HEX8(0x71u, attr_at(5u, 7u));
    TEST_ASSERT_EQUAL_HEX8(0x1Fu, attr_at(4u, 7u));
    TEST_ASSERT_TRUE(screen_contains("Auto: use the NOR"));
    tap_ext(0x4Bu);                                /* left: Off */
    TEST_ASSERT_TRUE(screen_contains("[Off           ]"));
    tap_ext(0x48u); tap_ext(0x48u);                /* up twice: wraps to Load Defaults */
    TEST_ASSERT_EQUAL_HEX8(0x71u, attr_at(8u, 7u));
    TEST_ASSERT_TRUE(screen_contains("Sets every item to its"));
    tap_ext(0x4Du);                                /* right on the action: nothing */
    TEST_ASSERT_EQUAL_HEX8(0x71u, attr_at(8u, 7u));
    tap_ext(0x50u);                                /* down from the last row: wraps to row 0 */
    TEST_ASSERT_EQUAL_HEX8(0x71u, attr_at(4u, 7u));
}

static void test_f10_unchanged_only_restarts(void)
{
    open_setup(NULL);
    tap(0x44u);
    run_ms(50);
    TEST_ASSERT_EQUAL_UINT(0u, saves);
    TEST_ASSERT_EQUAL_UINT(1u, restarts);
    TEST_ASSERT_TRUE(screen_contains("No changes - restarting"));
    TEST_ASSERT_NOT_NULL(strstr(e9, "[setup] unchanged, restarting"));
}

/* Esc: nothing stored, no restart, the boot goes on (box, "Boot failed") with the old settings */
static void test_esc_discards_and_boots(void)
{
    open_setup(NULL);
    tap_ext(0x4Du);
    tap(0x01u);                                    /* Esc */
    run_ms(200);
    TEST_ASSERT_EQUAL_UINT(0u, saves);
    TEST_ASSERT_EQUAL_UINT(0u, restarts);
    TEST_ASSERT_NOT_NULL(strstr(e9, "[setup] discarded"));
    TEST_ASSERT_FALSE(screen_contains("RP2AT-UART BIOS Setup"));
    TEST_ASSERT_TRUE(screen_contains("RP2AT-UART System Configuration"));
    TEST_ASSERT_TRUE(screen_contains("Boot Order    : C:, A:"));
    TEST_ASSERT_TRUE(screen_contains("Boot failed"));
    TEST_ASSERT_EQUAL_UINT8(SETTINGS_BOOT_C_A, settings_get(&bios.settings, SETTINGS_BOOT_ORDER));
}

static void test_save_fails_page_stays(void)
{
    save_ok = false;
    open_setup(NULL);
    tap_ext(0x4Du);
    tap(0x44u);
    run_ms(50);
    TEST_ASSERT_EQUAL_UINT(1u, saves);
    TEST_ASSERT_EQUAL_UINT(0u, restarts);
    TEST_ASSERT_TRUE(screen_contains("Saving failed - nothing changed"));
    TEST_ASSERT_TRUE(screen_contains("[A: only       ]"));
    TEST_ASSERT_NOT_NULL(strstr(e9, "[setup] save failed"));
    TEST_ASSERT_EQUAL_UINT8(SETTINGS_BOOT_C_A, settings_get(&bios.settings, SETTINGS_BOOT_ORDER)); /* not applied */
    tap(0x44u);                                    /* a second F10 right away (still failing) */
    run_ms(50);
    TEST_ASSERT_EQUAL_UINT(1u, saves);             /* F10 again right after the failure: ignored (no second erase) */
    TEST_ASSERT_EQUAL_UINT(0u, restarts);
    tap_ext(0x50u);                                /* any other key re-arms it */
    tap(0x44u);
    run_ms(50);
    TEST_ASSERT_EQUAL_UINT(2u, saves);             /* tried again, failed again */
    TEST_ASSERT_EQUAL_UINT(0u, restarts);
    save_ok = true;
    tap(0x44u);                                    /* still latched: ignored although a save would work now */
    run_ms(50);
    TEST_ASSERT_EQUAL_UINT(2u, saves);
    tap_ext(0x4Du);                                /* a change re-arms it too */
    tap(0x44u);
    run_ms(50);
    TEST_ASSERT_EQUAL_UINT(3u, saves);
    TEST_ASSERT_EQUAL_UINT(1u, restarts);
}

static void test_load_defaults(void)
{
    settings_t start;
    settings_defaults(&start);
    start.v[SETTINGS_SPEAKER_LED] = SETTINGS_SPEAKER_LED_OFF;
    open_setup(&start);
    TEST_ASSERT_EQUAL_HEX8('[', char_at(6u, 27u));
    TEST_ASSERT_EQUAL_HEX8('O', char_at(6u, 28u)); /* Speaker LED [Off] */
    TEST_ASSERT_EQUAL_HEX8('f', char_at(6u, 29u));
    tap_ext(0x48u);                                /* up from row 0: Load Defaults */
    tap(0x1Cu);                                    /* Enter */
    TEST_ASSERT_EQUAL_HEX8('n', char_at(6u, 29u)); /* Speaker LED [On] */
    TEST_ASSERT_TRUE(screen_contains("Defaults loaded - F10 saves them"));
    TEST_ASSERT_EQUAL_UINT(0u, saves);             /* only on the page */
    tap(0x44u);
    run_ms(50);
    TEST_ASSERT_EQUAL_UINT(1u, saves);
    TEST_ASSERT_TRUE(settings_speaker_led(&saved));
}

/* Speaker LED Off, F10, the 8042 restart (no restart hook): the next POST uses the new settings; NumLock is always on. */
static void test_speaker_applied_after_8042_restart(void)
{
    open_setup_full(NULL, SC_DEL, true, &plat_no_io);
    tap_ext(0x50u);
    tap_ext(0x50u);                                /* Speaker LED */
    tap_ext(0x4Du);                                /* Off */
    tap(0x44u);                                    /* F10: no save hook = success, 8042 restart */
    run_ms(800);
    TEST_ASSERT_TRUE(screen_contains("Press DEL or F2 for Setup")); /* the POST again */
    TEST_ASSERT_FALSE(settings_speaker_led(&bios.settings));
    TEST_ASSERT_EQUAL_HEX8(KB_NUM, machine_peek8(&m, BIOS_BDA + BDA_KB_FLAGS) & KB_NUM);
}

/* ---- U3 task 4: "Erase C: (whole NOR)" ---- */

/* hidden without the hooks, or with a state NONE / UNSUPPORTED; shown otherwise (also with C: Off) */
static void test_erase_entry_visibility(void)
{
    open_setup(NULL);
    TEST_ASSERT_FALSE(screen_contains("Erase C:"));
    fe_reset(BIOS_HDD_NONE);
    open_setup_full(NULL, SC_DEL, true, &plat_erase);
    TEST_ASSERT_FALSE(screen_contains("Erase C:"));
    fe_reset(BIOS_HDD_UNSUPPORTED);
    open_setup_full(NULL, SC_DEL, true, &plat_erase);
    TEST_ASSERT_FALSE(screen_contains("Erase C:"));
    fe_reset(BIOS_HDD_OFF);
    open_setup_full(NULL, SC_DEL, true, &plat_erase);
    TEST_ASSERT_TRUE(screen_contains("Erase C: (whole NOR)"));
    fe_reset(BIOS_HDD_EMPTY);
    open_setup_full(NULL, SC_DEL, true, &plat_erase);
    /* rows: 3 fields (4-6), separator 7, Load Defaults 8, Erase C: 9, bottom frame 10 */
    TEST_ASSERT_EQUAL_HEX8('E', char_at(9u, 7u));
    TEST_ASSERT_EQUAL_HEX8(0xC0u, char_at(10u, 5u));
    tap_ext(0x48u);                                /* up from row 0: wraps to the last action */
    TEST_ASSERT_EQUAL_HEX8(0x71u, attr_at(9u, 7u));
    TEST_ASSERT_TRUE(screen_contains("Erases the whole NOR"));
    tap_ext(0x50u);                                /* down: wraps to row 0 */
    TEST_ASSERT_EQUAL_HEX8(0x71u, attr_at(4u, 7u));
}

/* Enter asks; any key but Y cancels, nothing is started */
static void test_erase_cancel(void)
{
    fe_reset(BIOS_HDD_READY);
    open_setup_full(NULL, SC_DEL, true, &plat_erase);
    tap_ext(0x48u);
    tap(0x1Cu);                                    /* Enter */
    TEST_ASSERT_TRUE(screen_contains("All data on C: will be lost. Erase? (Y/N)"));
    tap(0x31u);                                    /* N */
    TEST_ASSERT_TRUE(screen_contains("Erase cancelled"));
    TEST_ASSERT_EQUAL_UINT(0u, fe.begins);
    tap(0x1Cu);                                    /* Enter again, then Esc: cancels too (the page stays) */
    tap(0x01u);
    TEST_ASSERT_TRUE(screen_contains("Erase cancelled"));
    TEST_ASSERT_TRUE(screen_contains("RP2AT-UART BIOS Setup"));
    TEST_ASSERT_EQUAL_UINT(0u, fe.begins);
}

/* Y: begin, the progress in percent each round, keys dropped meanwhile, the end message; F10 then restarts */
static void test_erase_runs(void)
{
    fe_reset(BIOS_HDD_READY);
    fe.step = 1;                                   /* 100 rounds */
    open_setup_full(NULL, SC_DEL, true, &plat_erase);
    tap_ext(0x48u);
    tap(0x1Cu);
    tap(0x15u);                                    /* Y */
    TEST_ASSERT_EQUAL_UINT(1u, fe.begins);
    TEST_ASSERT_NOT_NULL(strstr(e9, "[setup] erasing C:"));
    run_ms(300);
    TEST_ASSERT_TRUE(screen_contains("Erasing C: "));
    TEST_ASSERT_TRUE(screen_contains("% - please wait"));
    tap(0x44u);                                    /* F10 while erasing: dropped */
    tap(0x01u);                                    /* Esc: dropped */
    TEST_ASSERT_EQUAL_UINT(0u, restarts);
    TEST_ASSERT_TRUE(screen_contains("RP2AT-UART BIOS Setup"));
    run_ms(8000);                                  /* 18.2 rounds per second */
    TEST_ASSERT_TRUE(fe.rounds >= 100u);
    TEST_ASSERT_TRUE(screen_contains("C: erased - F10 restarts"));
    TEST_ASSERT_FALSE(screen_contains("Esc boots"));
    TEST_ASSERT_NOT_NULL(strstr(e9, "[setup] C: erased"));
    TEST_ASSERT_EQUAL_UINT(1u, fe.begins);
    tap(0x01u);                                    /* Esc after the erase: dropped */
    TEST_ASSERT_TRUE(screen_contains("RP2AT-UART BIOS Setup"));
    TEST_ASSERT_NULL(strstr(e9, "[setup] discarded"));
    tap(0x44u);                                    /* F10: unchanged settings - restart */
    run_ms(50);
    TEST_ASSERT_EQUAL_UINT(1u, restarts);
}

static void test_erase_fails(void)
{
    fe_reset(BIOS_HDD_READY);
    fe.begin_rc = 0x20;
    open_setup_full(NULL, SC_DEL, true, &plat_erase);
    tap_ext(0x48u);
    tap(0x1Cu);
    tap(0x15u);
    TEST_ASSERT_TRUE(screen_contains("Erase failed (error 20h)"));
    TEST_ASSERT_NOT_NULL(strstr(e9, "[setup] erase failed"));
    tap_ext(0x50u);                                /* the page goes on */
    TEST_ASSERT_EQUAL_HEX8(0x71u, attr_at(4u, 7u));
    fe_reset(BIOS_HDD_EMPTY);
    fe.fail_at = 3;
    fe.fail_code = 0xCC;
    open_setup_full(NULL, SC_DEL, true, &plat_erase);
    tap_ext(0x48u);
    tap(0x1Cu);
    tap(0x15u);
    run_ms(1000);
    TEST_ASSERT_TRUE(screen_contains("Erase failed (error CCh)"));
    TEST_ASSERT_EQUAL_UINT(3u, fe.rounds);         /* no more polls after the failure */
}

/* ---- U5 task 5: "USB: B: to PC" / "USB: C: to PC" ---- */

/* B: with the hooks and an available B:; C: only when also READY; none without the hooks */
static void test_usb_actions_visibility(void)
{
    fu_reset(true, true, BIOS_HDD_READY);
    open_setup(NULL);                              /* no USB hooks */
    TEST_ASSERT_FALSE(screen_contains("USB:"));
    open_setup_full(NULL, SC_DEL, true, &plat_usb_only);
    /* rows: 3 fields (4-6), separator 7, Load Defaults 8, USB: B: 9, USB: C: 10, bottom frame 11 */
    TEST_ASSERT_TRUE(screen_contains("USB: B: to PC"));
    TEST_ASSERT_TRUE(screen_contains("USB: C: to PC"));
    TEST_ASSERT_EQUAL_HEX8('B', char_at(9u, 12u));
    TEST_ASSERT_EQUAL_HEX8('C', char_at(10u, 12u));
    TEST_ASSERT_EQUAL_HEX8(0xC0u, char_at(11u, 5u));
    TEST_ASSERT_FALSE(screen_contains("Erase C:"));
    fu_reset(true, true, BIOS_HDD_EMPTY);          /* an empty C: is not handed over */
    open_setup_full(NULL, SC_DEL, true, &plat_usb_only);
    TEST_ASSERT_TRUE(screen_contains("USB: B: to PC"));
    TEST_ASSERT_FALSE(screen_contains("USB: C: to PC"));
    fu_reset(true, true, BIOS_HDD_OFF);            /* nor one that is Off */
    open_setup_full(NULL, SC_DEL, true, &plat_usb_only);
    TEST_ASSERT_FALSE(screen_contains("USB: C: to PC"));
    fu_reset(false, true, BIOS_HDD_READY);         /* no B: (no flash region / incompatible) */
    open_setup_full(NULL, SC_DEL, true, &plat_usb_only);
    TEST_ASSERT_FALSE(screen_contains("USB: B: to PC"));
    TEST_ASSERT_TRUE(screen_contains("USB: C: to PC"));
    fu_reset(true, false, BIOS_HDD_READY);         /* the platform says no for C: */
    open_setup_full(NULL, SC_DEL, true, &plat_usb_only);
    TEST_ASSERT_FALSE(screen_contains("USB: C: to PC"));
    fu_reset(true, true, BIOS_HDD_READY);          /* with "Erase C:": Load Defaults, Erase C:, USB B:, USB C: */
    open_setup_full(NULL, SC_DEL, true, &plat_usb);
    TEST_ASSERT_EQUAL_HEX8('E', char_at(9u, 7u));
    TEST_ASSERT_EQUAL_HEX8('B', char_at(10u, 12u));
    TEST_ASSERT_EQUAL_HEX8('C', char_at(11u, 12u));
    TEST_ASSERT_EQUAL_HEX8(0xC0u, char_at(12u, 5u));
    tap_ext(0x48u);                                /* up from row 0: the last action, USB: C: */
    TEST_ASSERT_EQUAL_HEX8(0x71u, attr_at(11u, 7u));
    TEST_ASSERT_TRUE(screen_contains("Connects the hard disk"));
    tap_ext(0x48u);                                /* USB: B: */
    TEST_ASSERT_EQUAL_HEX8(0x71u, attr_at(10u, 7u));
    TEST_ASSERT_TRUE(screen_contains("Connects drive B: to"));
    tap_ext(0x4Du);                                /* right on an action: nothing */
    TEST_ASSERT_EQUAL_UINT(0u, fu.begins);
}

/* open the page with B: and C: available and select USB: <drive> (plat_usb_only: B: row 9, C: row 10) */
static void usb_select(char drive)
{
    open_setup_full(NULL, SC_DEL, true, &plat_usb_only);
    tap_ext(0x48u);                                /* USB: C: */
    if (drive == 'B')
        tap_ext(0x48u);
}

/* Enter: begin(drive), the status page with the platform's texts; E9 "[setup] USB: B: to PC" */
static void test_usb_begin_status_page(void)
{
    fu_reset(true, true, BIOS_HDD_READY);
    fu.st.state = RU_USBX_PREPARE;
    fu.st.drive = 'B';
    strcpy(fu.st.text, "Saving C: 3 blocks left");
    usb_select('B');
    tap(0x1Cu);                                    /* Enter */
    TEST_ASSERT_EQUAL_UINT(1u, fu.begins);
    TEST_ASSERT_EQUAL_INT('B', fu.drive);
    TEST_ASSERT_NOT_NULL(strstr(e9, "[setup] USB: B: to PC"));
    run_ms(200);
    TEST_ASSERT_TRUE(fu.status_calls > 0u);
    TEST_ASSERT_TRUE(screen_contains("RP2AT-UART BIOS Setup"));
    TEST_ASSERT_TRUE(screen_contains("USB drive     : B: (720 KB floppy, flash)"));
    TEST_ASSERT_TRUE(screen_contains("Status        : Saving C: 3 blocks left"));
    TEST_ASSERT_FALSE(screen_contains("Load Defaults"));
    TEST_ASSERT_FALSE(screen_contains("Boot Order"));
    TEST_ASSERT_NOT_NULL(strstr(e9, "[setup] usb: prepare"));
    /* the PC is connected: texts and counters follow the platform every round */
    fu.st.state = RU_USBX_EXPORTED;
    strcpy(fu.st.text, "B: is connected to the PC");
    fu.st.keys = "Esc Disconnect";
    fu.st.kb_read = 720u;
    fu.st.kb_written = 12u;
    run_ms(200);
    TEST_ASSERT_TRUE(screen_contains("Status        : B: is connected to the PC  "));
    TEST_ASSERT_FALSE(screen_contains("blocks left"));
    TEST_ASSERT_TRUE(screen_contains("Read by the PC: 720 KB"));
    TEST_ASSERT_TRUE(screen_contains("Written by PC : 12 KB"));
    TEST_ASSERT_TRUE(screen_contains("Esc Disconnect"));
    TEST_ASSERT_TRUE(screen_contains("Eject the drive on the PC"));
    TEST_ASSERT_NOT_NULL(strstr(e9, "[setup] usb: exported"));
    TEST_ASSERT_EQUAL_UINT(0u, restarts);
}

/* keys on the status page: Esc/Y/N go to the platform, F10 and the rest are dropped; no save, no restart */
static void test_usb_keys(void)
{
    fu_reset(true, true, BIOS_HDD_READY);
    fu.st.state = RU_USBX_EXPORTED;
    fu.st.drive = 'C';
    usb_select('C');
    tap(0x1Cu);
    TEST_ASSERT_EQUAL_INT('C', fu.drive);
    run_ms(100);
    TEST_ASSERT_TRUE(screen_contains("USB drive     : C: (hard disk)"));
    tap(0x01u);                                    /* Esc */
    tap(0x15u);                                    /* Y */
    tap(0x31u);                                    /* N */
    tap(0x44u);                                    /* F10: dropped */
    tap(0x1Cu);                                    /* Enter: dropped */
    tap_ext(0x48u);                                /* up: dropped */
    run_ms(100);
    TEST_ASSERT_EQUAL_UINT(3u, fu.n_keys);
    TEST_ASSERT_EQUAL_UINT(RU_USBX_KEY_ESC, fu.keys[0]);
    TEST_ASSERT_EQUAL_UINT(RU_USBX_KEY_YES, fu.keys[1]);
    TEST_ASSERT_EQUAL_UINT(RU_USBX_KEY_NO, fu.keys[2]);
    TEST_ASSERT_EQUAL_UINT(1u, fu.begins);
    TEST_ASSERT_EQUAL_UINT(0u, saves);
    TEST_ASSERT_EQUAL_UINT(0u, restarts);
    TEST_ASSERT_NULL(strstr(e9, "[setup] discarded"));
}

/* the export says RESTART: the page asks the platform for the restart once and drops keys from then on */
static void test_usb_restart(void)
{
    fu_reset(true, true, BIOS_HDD_READY);
    fu.st.state = RU_USBX_SAVING;
    fu.st.drive = 'B';
    strcpy(fu.st.text, "Saving B: 7 blocks left");
    usb_select('B');
    tap(0x1Cu);
    run_ms(200);
    TEST_ASSERT_TRUE(screen_contains("Saving B: 7 blocks left"));
    TEST_ASSERT_EQUAL_UINT(0u, restarts);
    fu.st.state = RU_USBX_FAILED;
    strcpy(fu.st.text, "Saving B: failed (error 20h)");
    run_ms(200);
    TEST_ASSERT_TRUE(screen_contains("Saving B: failed (error 20h)"));
    TEST_ASSERT_NOT_NULL(strstr(e9, "[setup] usb: failed"));
    TEST_ASSERT_EQUAL_UINT(0u, restarts);
    fu.st.state = RU_USBX_RESTART;
    strcpy(fu.st.text, "Restarting");
    run_ms(200);
    TEST_ASSERT_EQUAL_UINT(1u, restarts);
    TEST_ASSERT_NOT_NULL(strstr(e9, "[setup] USB done, restarting"));
    TEST_ASSERT_TRUE(screen_contains("Status        : Restarting"));
    tap(0x01u);                                    /* keys after the restart request: dropped */
    run_ms(300);
    TEST_ASSERT_EQUAL_UINT(1u, restarts);
    TEST_ASSERT_EQUAL_UINT(0u, fu.n_keys);
    TEST_ASSERT_EQUAL_UINT(0u, saves);
}

/* begin refused: a status line, the page stays */
static void test_usb_begin_refused(void)
{
    fu_reset(true, true, BIOS_HDD_READY);
    fu.begin_ok = false;
    usb_select('B');
    tap(0x1Cu);
    TEST_ASSERT_EQUAL_UINT(1u, fu.begins);
    TEST_ASSERT_TRUE(screen_contains("B: cannot be connected now"));
    TEST_ASSERT_TRUE(screen_contains("Load Defaults"));
    tap_ext(0x50u);                                /* the page goes on */
    TEST_ASSERT_EQUAL_HEX8(0x71u, attr_at(10u, 7u));
    TEST_ASSERT_EQUAL_UINT(0u, fu.status_calls);
}

/* after "Erase C:" only F10 leaves the page: Enter on a USB action does nothing */
static void test_usb_after_erase(void)
{
    fu_reset(true, true, BIOS_HDD_READY);
    fe.step = 50;
    open_setup_full(NULL, SC_DEL, true, &plat_usb);
    tap_ext(0x48u);                                /* USB: C: */
    tap_ext(0x48u);                                /* USB: B: */
    tap_ext(0x48u);                                /* Erase C: */
    tap(0x1Cu);
    tap(0x15u);                                    /* Y */
    run_ms(500);
    TEST_ASSERT_TRUE(screen_contains("C: erased - F10 restarts"));
    tap_ext(0x50u);                                /* USB: B: */
    tap(0x1Cu);
    run_ms(100);
    TEST_ASSERT_EQUAL_UINT(0u, fu.begins);
    TEST_ASSERT_TRUE(screen_contains("C: erased - press F10 to restart first")); /* the page says why */
}

/* unsaved edits - the USB actions refuse (the hand-over's restart would drop them); undone edits allow it */
static void test_usb_refused_with_edits(void)
{
    fu_reset(true, true, BIOS_HDD_READY);
    fu.st.state = RU_USBX_PREPARE;
    open_setup_full(NULL, SC_DEL, true, &plat_usb_only);
    tap_ext(0x4Du);                                /* Boot Order changed, not saved */
    tap_ext(0x48u);                                /* USB: C: */
    tap_ext(0x48u);                                /* USB: B: */
    tap(0x1Cu);
    run_ms(100);
    TEST_ASSERT_EQUAL_UINT(0u, fu.begins);
    TEST_ASSERT_TRUE(screen_contains("Press F10 to save the changes first"));
    TEST_ASSERT_TRUE(screen_contains("Load Defaults"));      /* the page stays */
    TEST_ASSERT_EQUAL_UINT(0u, saves);
    TEST_ASSERT_EQUAL_UINT(0u, restarts);
    tap_ext(0x48u); tap_ext(0x48u); tap_ext(0x48u); tap_ext(0x48u); /* back to Boot Order (row 0) */
    TEST_ASSERT_EQUAL_HEX8(0x71u, attr_at(4u, 7u));
    tap_ext(0x4Bu);                                /* the change undone */
    tap_ext(0x48u); tap_ext(0x48u);                /* USB: B: */
    tap(0x1Cu);
    TEST_ASSERT_EQUAL_UINT(1u, fu.begins);
    TEST_ASSERT_EQUAL_UINT(0u, saves);
}

/* bios_request_setup (Ctrl+] s, CDC "setup"): the next POST opens the page without DEL/F2; one-shot - the POST after
 * that shows the plain window again; a POST without a window (post_wait says no) consumes the request as well */
static bool wait_flag;
static bool wait_by_flag(void *ctx) { (void)ctx; return wait_flag; }
static const bios_platform_t plat_flag = {.post_wait = wait_by_flag, .save = io_save, .restart = io_restart};

static void power_on_requested(const bios_platform_t *plat, bool request)
{
    e9_len = 0;
    e9[0] = '\0';
    saves = restarts = 0;
    memset(ram, 0, sizeof ram);
    machine_config_t cfg = {AT_EXT, test_cga_card()};
    machine_mem_t mem = {ram, rp2at_bios_rom, ext};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    machine_set_debug_port(&m, on_e9, NULL);
    bios_init(&bios, &m);
    bios_set_platform(&bios, plat);
    bios_set_settings(&bios, NULL);
    if (request)
        bios_request_setup(&bios);
    machine_reset(&m);
}

static void test_request_setup_opens_page(void)
{
    power_on_requested(&plat_io, true);
    run_ms(300);
    TEST_ASSERT_TRUE(screen_contains("RP2AT-UART BIOS Setup"));
    TEST_ASSERT_FALSE(screen_contains("Press DEL or F2 for Setup"));
    TEST_ASSERT_FALSE(screen_contains("Boot failed"));
    run_ms(3000); /* the page stays (no window timeout) */
    TEST_ASSERT_TRUE(screen_contains("RP2AT-UART BIOS Setup"));
    tap(0x01u); /* Esc: the boot goes on */
    run_ms(300);
    TEST_ASSERT_NOT_NULL(strstr(e9, "[setup] discarded"));
    TEST_ASSERT_TRUE(screen_contains("Boot failed"));
    /* one-shot: the next POST has the plain window */
    machine_reset(&m);
    run_ms(300);
    TEST_ASSERT_TRUE(screen_contains("Press DEL or F2 for Setup"));
    TEST_ASSERT_FALSE(screen_contains("RP2AT-UART BIOS Setup"));
}

static void test_request_setup_without_window_consumed(void)
{
    wait_flag = false;
    power_on_requested(&plat_flag, true);
    run_ms(300);
    TEST_ASSERT_FALSE(screen_contains("RP2AT-UART BIOS Setup"));
    TEST_ASSERT_TRUE(screen_contains("Boot failed"));
    wait_flag = true;
    machine_reset(&m);
    run_ms(300);
    TEST_ASSERT_TRUE(screen_contains("Press DEL or F2 for Setup"));
    TEST_ASSERT_FALSE(screen_contains("RP2AT-UART BIOS Setup"));
}

void run_bios_setup_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_del_opens_page);
    RUN_TEST(test_request_setup_opens_page);
    RUN_TEST(test_request_setup_without_window_consumed);
    RUN_TEST(test_layout);
    RUN_TEST(test_f2_and_plain_del_open_page);
    RUN_TEST(test_change_and_save);
    RUN_TEST(test_left_wraps_and_rows);
    RUN_TEST(test_f10_unchanged_only_restarts);
    RUN_TEST(test_esc_discards_and_boots);
    RUN_TEST(test_save_fails_page_stays);
    RUN_TEST(test_load_defaults);
    RUN_TEST(test_speaker_applied_after_8042_restart);
    RUN_TEST(test_erase_entry_visibility);
    RUN_TEST(test_erase_cancel);
    RUN_TEST(test_erase_runs);
    RUN_TEST(test_erase_fails);
    RUN_TEST(test_usb_actions_visibility);
    RUN_TEST(test_usb_begin_status_page);
    RUN_TEST(test_usb_keys);
    RUN_TEST(test_usb_restart);
    RUN_TEST(test_usb_begin_refused);
    RUN_TEST(test_usb_after_erase);
    RUN_TEST(test_usb_refused_with_edits);
}
