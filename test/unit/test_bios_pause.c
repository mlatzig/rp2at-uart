/* H1 task 3.
 * test/unit/test_bios_pause.c - the Pause key (bios.h "Keyboard", src/core/bios_kbd.c and the INT 09h
 * stub of tools/mkbios.py), on the real CPU core in a test machine (AT, CGA text card, 1 MB extended memory). A: is a 1.44M RAM
 * image whose boot sector loops "MOV AH,01h / INT 16h / OUT E9h,AL / JMP" - every round writes one byte to port E9h,
 * so the count of those bytes shows whether the program runs. */
#include <string.h>

#include "rp2atu/bios.h"
#include "rp2atu/bios_rom.h"
#include "rp2atu/machine.h"
#include "test_cga_card_helper.h"
#include "test_suites.h"
#include "unity.h"

#define CPU_HZ 4772727u
#define AT_EXT (1u << 20)
#define FLOPPY_144 1474560u

static uint8_t ram[MACHINE_RAM_SIZE];
static uint8_t ext[AT_EXT];
static uint8_t image_a[FLOPPY_144];
static machine_t m;
static bios_t bios;
static blockdev_ram_t ram_a;
static unsigned e9_count;

static void on_e9(void *ctx, uint8_t ch)
{
    (void)ctx;
    (void)ch;
    e9_count++;
}

static void run_ms(unsigned ms)
{
    uint64_t end = machine_cycles(&m) + (uint64_t)ms * (CPU_HZ / 1000u);
    while (machine_cycles(&m) < end)
        machine_run(&m, 5000u);
}

static void key(uint8_t code)
{
    TEST_ASSERT_TRUE(machine_key(&m, code));
    machine_run(&m, 5000u);
}

static void tap(uint8_t make)
{
    key(make);
    key((uint8_t)(make | 0x80u));
    machine_run(&m, 20000u);
}

/* Power on with the loop program on A: and run until it writes to port E9h. */
static void power_on_prompt(void)
{
    static const uint8_t prog[] = {
        0xB4, 0x01,       /* loop: MOV AH,01h */
        0xCD, 0x16,       /* INT 16h */
        0xE6, 0xE9,       /* OUT E9h,AL */
        0xEB, 0xF8,       /* JMP loop */
    };
    memset(ram, 0, sizeof ram);
    memset(image_a, 0, sizeof image_a);
    memcpy(image_a, prog, sizeof prog);
    machine_config_t cfg = {AT_EXT, test_cga_card()};
    machine_mem_t mem = {ram, rp2at_bios_rom, ext};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    blockdev_t bd;
    blockdev_ram_init(&bd, &ram_a, image_a, sizeof image_a);
    machine_attach_drive(&m, 0u, &bd);
    machine_set_debug_port(&m, on_e9, NULL);
    bios_init(&bios, &m);
    machine_reset(&m);
    e9_count = 0;
    run_ms(1000);
    TEST_ASSERT_TRUE(e9_count > 0u);
}

static uint8_t bda8(uint32_t off) { return machine_peek8(&m, BIOS_BDA + off); }

static void assert_buffer_empty(void)
{
    TEST_ASSERT_EQUAL_HEX16(machine_peek16(&m, BIOS_BDA + BDA_KB_HEAD), machine_peek16(&m, BIOS_BDA + BDA_KB_TAIL));
}

/* The program stands still while 40:18h bit 3 is set; a key ends the pause and is dropped. */
static void assert_paused_then_resume(void)
{
    TEST_ASSERT_EQUAL_HEX8(KB2_PAUSE, bda8(BDA_KB_FLAGS2) & KB2_PAUSE);
    unsigned before = e9_count;
    run_ms(500);
    TEST_ASSERT_EQUAL_UINT(before, e9_count); /* the program stands still */
    TEST_ASSERT_EQUAL_HEX8(KB2_PAUSE, bda8(BDA_KB_FLAGS2) & KB2_PAUSE);
    tap(0x1Eu);                               /* 'A' ends the pause and is dropped */
    run_ms(50);
    TEST_ASSERT_EQUAL_HEX8(0x00u, bda8(BDA_KB_FLAGS2) & KB2_PAUSE);
    TEST_ASSERT_TRUE(e9_count > before);
    assert_buffer_empty();
    tap(0x1Eu);                               /* the next key is a key again */
    TEST_ASSERT_EQUAL_HEX16(0x1E61u, machine_peek16(&m, BIOS_BDA + machine_peek16(&m, BIOS_BDA + BDA_KB_HEAD)));
}

static void test_pause_halts_until_key(void)
{
    power_on_prompt();
    static const uint8_t seq[6] = {0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5};
    for (unsigned i = 0; i < 6u; i++)
        key(seq[i]);
    run_ms(50);
    TEST_ASSERT_EQUAL_HEX8(0x00u, bda8(BDA_KB_FLAGS) & KB_CTRL); /* the E1 1D is no Ctrl */
    assert_paused_then_resume();
}

/* Ctrl+NumLock pauses as well; the releases (NumLock, Ctrl) do not end it, the NumLock state stays. */
static void test_ctrl_numlock_pauses(void)
{
    power_on_prompt();
    uint8_t num = bda8(BDA_KB_FLAGS) & KB_NUM;
    key(0x1Du);
    key(0x45u);
    key(0xC5u);
    key(0x9Du);
    run_ms(50);
    TEST_ASSERT_EQUAL_HEX8(num, bda8(BDA_KB_FLAGS) & KB_NUM);
    TEST_ASSERT_EQUAL_HEX8(0x00u, bda8(BDA_KB_FLAGS) & KB_CTRL);
    assert_paused_then_resume();
    TEST_ASSERT_EQUAL_HEX8(num, bda8(BDA_KB_FLAGS) & KB_NUM);
}

/* Shift during the pause is a shift key only (no end); NumLock alone still toggles and does not end it either. */
static void test_pause_shift_keys_do_not_end(void)
{
    power_on_prompt();
    uint8_t num = bda8(BDA_KB_FLAGS) & KB_NUM;
    static const uint8_t seq[6] = {0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5};
    for (unsigned i = 0; i < 6u; i++)
        key(seq[i]);
    tap(0x2Au);  /* left Shift */
    tap(0x45u);  /* NumLock */
    run_ms(50);
    TEST_ASSERT_EQUAL_HEX8((uint8_t)(num ^ KB_NUM), bda8(BDA_KB_FLAGS) & KB_NUM);
    assert_paused_then_resume();
}

/* Ctrl+NumLock held: the typematic repeats of NumLock neither end the pause nor toggle NumLock (IBM: no end of the
 * hold on NumLock). */
static void test_ctrl_numlock_repeats_keep_pause(void)
{
    power_on_prompt();
    uint8_t num = bda8(BDA_KB_FLAGS) & KB_NUM;
    key(0x1Du);
    for (unsigned i = 0; i < 5u; i++) { /* the first starts the pause, every repeat must keep it */
        key(0x45u);
        run_ms(5);
        TEST_ASSERT_EQUAL_HEX8(KB2_PAUSE, bda8(BDA_KB_FLAGS2) & KB2_PAUSE);
    }
    key(0xC5u);
    key(0x9Du);
    run_ms(50);
    TEST_ASSERT_EQUAL_HEX8(num, bda8(BDA_KB_FLAGS) & KB_NUM);
    assert_paused_then_resume();
}

/* Insert (grey E0 52) during the pause only toggles the insert state, as on the IBM BIOS; the pause stays. */
static void test_pause_insert_toggles_only(void)
{
    power_on_prompt();
    static const uint8_t seq[6] = {0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5};
    for (unsigned i = 0; i < 6u; i++)
        key(seq[i]);
    uint8_t ins = bda8(BDA_KB_FLAGS) & KB_INSERT;
    key(0xE0u);
    key(0x52u);
    key(0xE0u);
    key(0xD2u);
    run_ms(50);
    TEST_ASSERT_EQUAL_HEX8((uint8_t)(ins ^ KB_INSERT), bda8(BDA_KB_FLAGS) & KB_INSERT);
    assert_paused_then_resume();
}

/* Keypad Insert (52 without E0) with NumLock on is the digit 0: a normal key, so it ends the pause (and is dropped)
 * without touching the insert state. */
static void test_pause_keypad_insert_digit_ends(void)
{
    power_on_prompt();
    if ((bda8(BDA_KB_FLAGS) & KB_NUM) == 0u)
        tap(0x45u); /* NumLock on: digit mode */
    run_ms(50);
    TEST_ASSERT_EQUAL_HEX8(KB_NUM, bda8(BDA_KB_FLAGS) & KB_NUM);
    static const uint8_t seq[6] = {0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5};
    for (unsigned i = 0; i < 6u; i++)
        key(seq[i]);
    run_ms(50);
    TEST_ASSERT_EQUAL_HEX8(KB2_PAUSE, bda8(BDA_KB_FLAGS2) & KB2_PAUSE);
    uint8_t ins = bda8(BDA_KB_FLAGS) & KB_INSERT;
    unsigned before = e9_count;
    run_ms(200);
    TEST_ASSERT_EQUAL_UINT(before, e9_count); /* paused */
    tap(0x52u);                               /* keypad Insert = '0' ends the pause and is dropped */
    run_ms(50);
    TEST_ASSERT_EQUAL_HEX8(0x00u, bda8(BDA_KB_FLAGS2) & KB2_PAUSE);
    TEST_ASSERT_EQUAL_HEX8(ins, bda8(BDA_KB_FLAGS) & KB_INSERT);
    TEST_ASSERT_TRUE(e9_count > before);
    assert_buffer_empty();
}

void run_bios_pause_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_pause_halts_until_key);
    RUN_TEST(test_ctrl_numlock_pauses);
    RUN_TEST(test_pause_shift_keys_do_not_end);
    RUN_TEST(test_ctrl_numlock_repeats_keep_pause);
    RUN_TEST(test_pause_insert_toggles_only);
    RUN_TEST(test_pause_keypad_insert_digit_ends);
}
