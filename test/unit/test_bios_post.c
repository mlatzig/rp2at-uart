/* Only the POST window (no setup, disk tools, halt) (H1 task 3; hint and beep U2).
 * test/unit/test_bios_post.c - the POST window of the BIOS (bios.h "POST window", src/core/bios_post.c), on the real CPU
 * core in a test machine (the AT with the CGA text card, 1 MB extended memory) without drives (the boot ends in "Boot
 * failed"). The text screen is read from the card's VRAM (test_cga_text). */
#include <string.h>

#include "rp2atu/bios.h"
#include "rp2atu/bios_rom.h"
#include "rp2atu/cache.h"
#include "rp2atu/machine.h"
#include "rp2atu/pit.h"
#include "rp2atu/version.h"
#include "test_cga_card_helper.h"
#include "test_suites.h"
#include "unity.h"

#define CPU_HZ 4772727u
#define AT_EXT (1u << 20)

static uint8_t ram[MACHINE_RAM_SIZE];
static uint8_t ext[AT_EXT];
static machine_t m;
static bios_t bios;

static struct {
    unsigned waits;           /* post_wait calls */
    bool wait;                /* post_wait answer */
    unsigned opens, closes;   /* POST window hook calls */
    bool open;                /* last state reported by the hook */
} fp;

static void fp_window(void *ctx, bool open)
{
    TEST_ASSERT_TRUE(ctx == &fp);
    TEST_ASSERT_TRUE(open != fp.open); /* strictly alternating, starting with open */
    fp.open = open;
    if (open)
        fp.opens++;
    else
        fp.closes++;
}

static bool fp_wait(void *ctx) { (void)ctx; fp.waits++; return fp.wait; }

static const bios_platform_t fake = {.post_wait = fp_wait};

static bool screen_contains(const char *text)
{
    size_t n = strlen(text);
    for (unsigned row = 0; row < 25u; row++)
        for (unsigned col = 0; col + n <= 80u; col++) {
            bool match = true;
            for (size_t i = 0; i < n && match; i++)
                match = test_cga_text((row * 80u + col + i) * 2u) == (uint8_t)text[i];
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

/* The first 4000 bytes of the text screen (page 0, 80x25 cells). */
static void copy_screen(uint8_t *dst)
{
    for (uint32_t i = 0; i < 4000u; i++)
        dst[i] = test_cga_text(i);
}

/* A fresh machine (1 MB extended memory), the fake platform if plat, power on. */
static void power_on(bool plat)
{
    memset(ram, 0, sizeof ram);
    machine_config_t cfg = {AT_EXT, test_cga_card()};
    machine_mem_t mem = {ram, rp2at_bios_rom, ext};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    machine_set_post_window_hook(&m, fp_window, &fp);
    bios_init(&bios, &m);
    if (plat)
        bios_set_platform(&bios, &fake);
    machine_reset(&m);
}

static void reset_fake(void)
{
    memset(&fp, 0, sizeof fp);
}

/* Without a wish to wait the platform changes nothing: same cycles, same CS:IP, same screen. */
static void test_post_wait_off_changes_nothing(void)
{
    reset_fake();
    power_on(false);
    machine_run(&m, 200000u);
    static uint8_t ref[4000], now[4000];
    copy_screen(ref);
    uint16_t ip = m.cpu.ip, cs = m.cpu.sreg[SEG_CS];
    uint64_t cyc = machine_cycles(&m);
    power_on(true);
    machine_run(&m, 200000u);
    TEST_ASSERT_EQUAL_UINT64(cyc, machine_cycles(&m));
    TEST_ASSERT_EQUAL_HEX16(cs, m.cpu.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(ip, m.cpu.ip);
    copy_screen(now);
    TEST_ASSERT_EQUAL_MEMORY(ref, now, sizeof ref);
    TEST_ASSERT_TRUE(screen_contains("Boot failed"));
    TEST_ASSERT_EQUAL_UINT(1u, fp.waits);   /* asked once */
}

/* the banner's first row is "RP2AT-UART BIOS <version>" (the CMake project version, rp2atu/version.h),
 * the rest of the row blank; the version is three dotted numbers */
static void test_banner_shows_version(void)
{
    static const char want[] = "RP2AT-UART BIOS " RP2ATU_VERSION;
    unsigned dots = 0;
    for (const char *p = RP2ATU_VERSION; *p != '\0'; p++) {
        TEST_ASSERT_TRUE((*p >= '0' && *p <= '9') || *p == '.');
        dots += *p == '.';
    }
    TEST_ASSERT_EQUAL_UINT(2u, dots);
    TEST_ASSERT_TRUE(sizeof want - 1u <= 80u);
    reset_fake();
    fp.wait = true;
    power_on(true);
    run_ms(100);
    char row[81];
    for (unsigned col = 0; col < 80u; col++)
        row[col] = (char)test_cga_text(col * 2u);
    row[80] = '\0';
    TEST_ASSERT_EQUAL_MEMORY(want, row, sizeof want - 1u);
    for (unsigned col = sizeof want - 1u; col < 80u; col++)
        TEST_ASSERT_TRUE(row[col] == ' ' || row[col] == '\0');
}

static void test_post_window_waits_two_seconds(void)
{
    reset_fake();
    fp.wait = true;
    power_on(true);
    run_ms(100);
    TEST_ASSERT_TRUE(screen_contains("RP2AT-UART BIOS"));
    TEST_ASSERT_TRUE(screen_contains("640 KB RAM, 1024 KB extended")); /* the banner during the POST window */
    TEST_ASSERT_FALSE(screen_contains("Boot failed"));
    TEST_ASSERT_EQUAL_UINT(1u, fp.opens);
    TEST_ASSERT_EQUAL_UINT(0u, fp.closes);
    run_ms(1800);
    TEST_ASSERT_FALSE(screen_contains("Boot failed"));
    TEST_ASSERT_EQUAL_UINT(0u, fp.closes);
    run_ms(400);
    TEST_ASSERT_TRUE(screen_contains("Boot failed"));
    TEST_ASSERT_EQUAL_UINT(1u, fp.opens);
    TEST_ASSERT_EQUAL_UINT(1u, fp.closes);
    TEST_ASSERT_FALSE(fp.open);
    TEST_ASSERT_EQUAL_UINT(0u, bios.ignored);
}

/* Keys other than DEL/F2 do not end the window early (DEL/F2: test_bios_setup.c); the hint is in row 24. */
static void test_post_window_keys_do_not_end_it(void)
{
    reset_fake();
    fp.wait = true;
    power_on(true);
    run_ms(500);
    TEST_ASSERT_TRUE(screen_contains("Press DEL or F2 for Setup"));
    tap(0x1E); /* A */
    tap(0x3D); /* F3 */
    tap(0x01); /* Esc */
    run_ms(500);
    TEST_ASSERT_EQUAL_UINT(0u, fp.closes);
    TEST_ASSERT_FALSE(screen_contains("Boot failed"));
    run_ms(1500);
    TEST_ASSERT_EQUAL_UINT(1u, fp.closes);
    TEST_ASSERT_TRUE(screen_contains("Boot failed"));
    TEST_ASSERT_FALSE(screen_contains("Press DEL or F2 for Setup")); /* the hint row is cleared (and the box drawn) */
}

/* Window off (platform says no, or no platform at all): open and close at once, exactly once each. */
static void test_post_window_hook_off(void)
{
    for (unsigned plat = 0; plat < 2u; plat++) {
        reset_fake();
        power_on(plat != 0u);
        machine_run(&m, 200000u);
        TEST_ASSERT_TRUE(screen_contains("Boot failed"));
        TEST_ASSERT_EQUAL_UINT(1u, fp.opens);
        TEST_ASSERT_EQUAL_UINT(1u, fp.closes);
        TEST_ASSERT_FALSE(fp.open);
    }
}

/* Ctrl+Alt+Del runs the POST window again (a warm start), each time open then close. */
static void test_post_window_again_after_reboot(void)
{
    reset_fake();
    fp.wait = true;
    power_on(true);
    run_ms(2400);
    TEST_ASSERT_EQUAL_UINT(1u, fp.closes);
    static const uint8_t cad[] = {0x1D, 0x38, 0x53, 0xD3, 0xB8, 0x9D}; /* Ctrl down, Alt down, Del, up */
    for (unsigned i = 0; i < sizeof cad; i++) {
        TEST_ASSERT_TRUE(machine_key(&m, cad[i]));
        machine_run(&m, 5000u);
    }
    run_ms(500);
    TEST_ASSERT_EQUAL_UINT(2u, fp.opens);
    TEST_ASSERT_EQUAL_UINT(1u, fp.closes);
    run_ms(2000);
    TEST_ASSERT_EQUAL_UINT(2u, fp.closes);
    TEST_ASSERT_TRUE(screen_contains("Boot failed"));
}

/* U2 task 3: the POST beep - channel 2 mode 3 with 0533h, port 61h bits 0/1, ~100 ms (ended by a round of the POST
 * wait loop, i.e. the next timer tick after 100 ms) */
static void test_post_beep_in_window(void)
{
    reset_fake();
    fp.wait = true;
    power_on(true);
    run_ms(20);
    TEST_ASSERT_EQUAL_UINT32(1u, bios.beeps);
    TEST_ASSERT_TRUE(bios.beep_on);
    TEST_ASSERT_EQUAL_HEX8(3u, m.port61 & 3u);
    TEST_ASSERT_EQUAL_UINT8(3u, pit_mode(&m.pit, 2u));
    TEST_ASSERT_EQUAL_UINT32(BIOS_BEEP_COUNT, pit_reload(&m.pit, 2u));
    run_ms(60);
    TEST_ASSERT_EQUAL_HEX8(3u, m.port61 & 3u);
    run_ms(120); /* 200 ms: the timer tick after 100 ms has ended it */
    TEST_ASSERT_FALSE(bios.beep_on);
    TEST_ASSERT_EQUAL_HEX8(0u, m.port61 & 3u);
    TEST_ASSERT_EQUAL_UINT8(3u, pit_mode(&m.pit, 2u)); /* channel 2 kept as the IBM BIOS leaves it */
    TEST_ASSERT_EQUAL_UINT(0u, fp.closes);              /* still in the window */
    run_ms(2200);
    TEST_ASSERT_EQUAL_UINT(1u, fp.closes);
    TEST_ASSERT_EQUAL_UINT32(1u, bios.beeps);
    static const uint8_t cad[] = {0x1D, 0x38, 0x53, 0xD3, 0xB8, 0x9D}; /* Ctrl+Alt+Del: again */
    for (unsigned i = 0; i < sizeof cad; i++) {
        TEST_ASSERT_TRUE(machine_key(&m, cad[i]));
        machine_run(&m, 5000u);
    }
    run_ms(20);
    TEST_ASSERT_EQUAL_UINT32(2u, bios.beeps);
    TEST_ASSERT_EQUAL_HEX8(3u, m.port61 & 3u);
}

/* no window (the test firmware): the beep starts and INT 19h ends it before the boot */
static void test_post_beep_without_window(void)
{
    reset_fake();
    power_on(false);
    machine_run(&m, 200000u);
    TEST_ASSERT_TRUE(screen_contains("Boot failed"));
    TEST_ASSERT_EQUAL_UINT32(1u, bios.beeps);
    TEST_ASSERT_FALSE(bios.beep_on);
    TEST_ASSERT_EQUAL_HEX8(0u, m.port61 & 3u);
}

void run_bios_post_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_post_wait_off_changes_nothing);
    RUN_TEST(test_banner_shows_version);
    RUN_TEST(test_post_window_waits_two_seconds);
    RUN_TEST(test_post_window_keys_do_not_end_it);
    RUN_TEST(test_post_window_hook_off);
    RUN_TEST(test_post_window_again_after_reboot);
    RUN_TEST(test_post_beep_in_window);
    RUN_TEST(test_post_beep_without_window);
}
