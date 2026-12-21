/* test/unit/test_kbc8042.c - 8042 keyboard controller (kbc8042.h). */
#include "rp2atu/kbc8042.h"
#include "test_suites.h"
#include "unity.h"

#define P60 0u
#define P64 4u

static kbc8042_t k;

static uint8_t st(void) { return kbc8042_read(&k, P64); }
static bool obf(void) { return (st() & KBC8042_ST_OBF) != 0u; }
static void cmd(uint8_t c) { kbc8042_write(&k, P64, c); }
static void data(uint8_t v) { kbc8042_write(&k, P60, v); }

/* Reads 60h, asserting OBF was set. */
static uint8_t rd(void)
{
    TEST_ASSERT_TRUE_MESSAGE(obf(), "OBF expected");
    return kbc8042_read(&k, P60);
}

static void test_init_state(void)
{
    kbc8042_init(&k);
    TEST_ASSERT_EQUAL_HEX8(0x45u, k.cmd_byte);
    TEST_ASSERT_EQUAL_HEX8(0x14u, st());   /* SYS, not inhibited, OBF 0, IBF 0, A2 0 */
    TEST_ASSERT_TRUE(kbc8042_a20(&k));
    TEST_ASSERT_EQUAL_HEX8(0x01u, k.out_port & 0x01u);
    TEST_ASSERT_FALSE(kbc8042_irq1(&k));
    TEST_ASSERT_FALSE(kbc8042_take_reset(&k));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, kbc8042_read(&k, 2u));   /* not a port of the 8042 */
}

static void test_a2_bit(void)
{
    kbc8042_init(&k);
    cmd(0xAEu);
    TEST_ASSERT_EQUAL_HEX8(KBC8042_ST_A2, st() & KBC8042_ST_A2);
    data(0xF4u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, st() & KBC8042_ST_A2);
    TEST_ASSERT_EQUAL_HEX8(0x00u, st() & 0x02u);   /* IBF never set */
}

static void test_cmd_byte_read_write(void)
{
    kbc8042_init(&k);
    cmd(0x20u);
    TEST_ASSERT_EQUAL_HEX8(0x45u, rd());
    TEST_ASSERT_FALSE(obf());
    cmd(0x60u);
    TEST_ASSERT_EQUAL_HEX8(0x60u, k.pending_cmd);
    data(0x20u);   /* IRQ1 off, SYS off, kbd on */
    TEST_ASSERT_EQUAL_HEX8(0x00u, k.pending_cmd);
    TEST_ASSERT_EQUAL_HEX8(0x20u, k.cmd_byte);
    TEST_ASSERT_EQUAL_HEX8(0x00u, st() & KBC8042_ST_SYS);
    cmd(0x20u);
    TEST_ASSERT_EQUAL_HEX8(0x20u, rd());
    cmd(0x60u);
    data(0x45u);
    TEST_ASSERT_EQUAL_HEX8(KBC8042_ST_SYS, st() & KBC8042_ST_SYS);
    /* a command waiting for data is replaced by a new command */
    cmd(0x60u);
    cmd(0x20u);
    TEST_ASSERT_EQUAL_HEX8(0x45u, rd());
    TEST_ASSERT_EQUAL_HEX8(0x00u, k.pending_cmd);
}

static void test_self_tests(void)
{
    kbc8042_init(&k);
    cmd(0xAAu);
    TEST_ASSERT_EQUAL_HEX8(0x55u, rd());
    cmd(0xABu);
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd());
    TEST_ASSERT_FALSE(obf());
    /* a second read without OBF returns the last byte and changes nothing */
    TEST_ASSERT_EQUAL_HEX8(0x00u, kbc8042_read(&k, P60));
    TEST_ASSERT_FALSE(obf());
}

static void test_keyboard_disable_enable(void)
{
    kbc8042_init(&k);
    cmd(0xADu);
    TEST_ASSERT_EQUAL_HEX8(0x10u, k.cmd_byte & 0x10u);
    TEST_ASSERT_TRUE(kbc8042_key(&k, 0x1Eu));
    TEST_ASSERT_FALSE(obf());   /* scancodes wait while the keyboard is disabled */
    TEST_ASSERT_EQUAL_UINT8(1u, k.q_count);
    /* keyboard replies still get through */
    data(0xF2u);
    TEST_ASSERT_EQUAL_HEX8(0xFAu, rd());
    TEST_ASSERT_EQUAL_HEX8(0xABu, rd());
    TEST_ASSERT_EQUAL_HEX8(0x41u, rd());   /* translated (cmd_byte 45h) */
    TEST_ASSERT_FALSE(obf());
    cmd(0xAEu);
    TEST_ASSERT_EQUAL_HEX8(0x00u, k.cmd_byte & 0x10u);
    TEST_ASSERT_EQUAL_HEX8(0x1Eu, rd());
    TEST_ASSERT_FALSE(obf());
}

static void test_output_port_a20(void)
{
    kbc8042_init(&k);
    cmd(0xD0u);
    uint8_t op = rd();
    TEST_ASSERT_EQUAL_HEX8(0x03u, op & 0x03u);
    cmd(0xD1u);
    data(0xDDu);   /* A20 off, reset line released */
    TEST_ASSERT_FALSE(kbc8042_a20(&k));
    TEST_ASSERT_FALSE(kbc8042_take_reset(&k));
    cmd(0xD0u);
    TEST_ASSERT_EQUAL_HEX8(0xDDu, rd());
    cmd(0xD1u);
    data(0xDFu);   /* A20 on */
    TEST_ASSERT_TRUE(kbc8042_a20(&k));
    TEST_ASSERT_FALSE(obf());
    TEST_ASSERT_FALSE(kbc8042_take_reset(&k));
}

static void test_reset_pulse(void)
{
    kbc8042_init(&k);
    cmd(0xFEu);
    TEST_ASSERT_TRUE(k.reset_pulse);
    TEST_ASSERT_TRUE(kbc8042_take_reset(&k));
    TEST_ASSERT_FALSE(kbc8042_take_reset(&k));   /* taking clears it */
    cmd(0xFFu);   /* pulses nothing */
    TEST_ASSERT_FALSE(kbc8042_take_reset(&k));
    cmd(0xFDu);   /* bit 1 pulsed, bit 0 not */
    TEST_ASSERT_FALSE(kbc8042_take_reset(&k));
    cmd(0xF0u);   /* bits 0-3 pulsed */
    TEST_ASSERT_TRUE(kbc8042_take_reset(&k));
    /* D1h with bit 0 = 0: reset pulse, the line reads released again, A20 as written */
    cmd(0xD1u);
    data(0xDEu);
    TEST_ASSERT_TRUE(kbc8042_take_reset(&k));
    TEST_ASSERT_TRUE(kbc8042_a20(&k));
    cmd(0xD0u);
    TEST_ASSERT_EQUAL_HEX8(0xDFu, rd());
    TEST_ASSERT_FALSE(obf());   /* the reset commands put nothing into the output buffer */
}

static void test_keyboard_commands(void)
{
    kbc8042_init(&k);
    data(0xFFu);
    TEST_ASSERT_EQUAL_HEX8(0xFAu, rd());
    TEST_ASSERT_EQUAL_HEX8(0xAAu, rd());
    TEST_ASSERT_FALSE(obf());
    data(0xEDu);
    TEST_ASSERT_EQUAL_HEX8(0xFAu, rd());
    TEST_ASSERT_EQUAL_HEX8(0xEDu, k.kbd_pending);
    data(0x07u);   /* LED byte */
    TEST_ASSERT_EQUAL_HEX8(0xFAu, rd());
    TEST_ASSERT_EQUAL_HEX8(0x00u, k.kbd_pending);
    data(0xF3u);
    TEST_ASSERT_EQUAL_HEX8(0xFAu, rd());
    data(0x20u);   /* typematic rate/delay */
    TEST_ASSERT_EQUAL_HEX8(0xFAu, rd());
    TEST_ASSERT_FALSE(obf());
    data(0xF2u);
    TEST_ASSERT_EQUAL_HEX8(0xFAu, rd());
    TEST_ASSERT_EQUAL_HEX8(0xABu, rd());
    TEST_ASSERT_EQUAL_HEX8(0x41u, rd());   /* translated (cmd_byte 45h) */
    data(0xF4u);
    TEST_ASSERT_EQUAL_HEX8(0xFAu, rd());
    data(0xF6u);
    TEST_ASSERT_EQUAL_HEX8(0xFAu, rd());
    data(0xEEu);
    TEST_ASSERT_EQUAL_HEX8(0xEEu, rd());
    data(0x42u);   /* unknown: resend */
    TEST_ASSERT_EQUAL_HEX8(0xFEu, rd());
    TEST_ASSERT_FALSE(obf());
    /* F5h: scanning off - keys are dropped (accepted, not delivered); F4h on again */
    data(0xF5u);
    TEST_ASSERT_EQUAL_HEX8(0xFAu, rd());
    TEST_ASSERT_TRUE(kbc8042_key(&k, 0x1Eu));
    TEST_ASSERT_FALSE(obf());
    TEST_ASSERT_EQUAL_UINT8(0u, k.q_count);
    data(0xF4u);
    TEST_ASSERT_EQUAL_HEX8(0xFAu, rd());
    TEST_ASSERT_TRUE(kbc8042_key(&k, 0x1Eu));
    TEST_ASSERT_EQUAL_HEX8(0x1Eu, rd());
}

/* F2h: the MF2 ID byte 83h is translated to 41h while cmd_byte bit 6 is set (PCTEST KBD.6). */
static void test_keyboard_id_translation(void)
{
    kbc8042_init(&k);
    TEST_ASSERT_EQUAL_HEX8(0x40u, k.cmd_byte & KBC8042_CMD_TRANSLATE);
    data(0xF2u);
    TEST_ASSERT_EQUAL_HEX8(0xFAu, rd());
    TEST_ASSERT_EQUAL_HEX8(0xABu, rd());
    TEST_ASSERT_EQUAL_HEX8(0x41u, rd());
    TEST_ASSERT_FALSE(obf());
    cmd(0x60u);
    data((uint8_t)(k.cmd_byte & ~KBC8042_CMD_TRANSLATE));
    data(0xF2u);
    TEST_ASSERT_EQUAL_HEX8(0xFAu, rd());
    TEST_ASSERT_EQUAL_HEX8(0xABu, rd());
    TEST_ASSERT_EQUAL_HEX8(0x83u, rd());
    TEST_ASSERT_FALSE(obf());
}

/* Reply pacing (AT + KEYB GR fix): kbc8042_hold_next_reply before a 60h read keeps the reply queued behind the byte
 * read out of the output buffer until kbc8042_release - the machine releases it 1 ms later, as a real keyboard needs
 * that long per byte on the wire. Without the hold everything is delivered at once (as before). */
static void test_reply_hold_release(void)
{
    kbc8042_init(&k);
    data(0xF2u);
    kbc8042_hold_next_reply(&k);
    TEST_ASSERT_EQUAL_HEX8(0xFAu, rd());
    TEST_ASSERT_TRUE(k.hold);
    TEST_ASSERT_FALSE(obf());   /* ABh waits */
    TEST_ASSERT_FALSE(kbc8042_irq1(&k));
    cmd(0xAEu);                 /* enabling the keyboard does not bypass the hold */
    TEST_ASSERT_FALSE(obf());
    TEST_ASSERT_TRUE(kbc8042_key(&k, 0x1Eu));   /* a key queues behind the replies */
    TEST_ASSERT_FALSE(obf());
    kbc8042_release(&k);
    TEST_ASSERT_FALSE(k.hold);
    kbc8042_hold_next_reply(&k);
    TEST_ASSERT_EQUAL_HEX8(0xABu, rd());
    TEST_ASSERT_FALSE(obf());
    kbc8042_release(&k);
    kbc8042_hold_next_reply(&k);   /* 41h is the last reply: a scancode behind it is not held */
    TEST_ASSERT_EQUAL_HEX8(0x41u, rd());
    TEST_ASSERT_FALSE(k.hold);
    TEST_ASSERT_EQUAL_HEX8(0x1Eu, rd());
    TEST_ASSERT_FALSE(obf());
    /* nothing in the output buffer or no reply queued: no hold */
    kbc8042_hold_next_reply(&k);
    TEST_ASSERT_FALSE(k.hold);
    data(0xF4u);
    kbc8042_hold_next_reply(&k);
    TEST_ASSERT_FALSE(k.hold);
    TEST_ASSERT_EQUAL_HEX8(0xFAu, rd());
    /* kbc8042_init clears a pending hold */
    data(0xFFu);
    kbc8042_hold_next_reply(&k);
    TEST_ASSERT_EQUAL_HEX8(0xFAu, rd());
    TEST_ASSERT_TRUE(k.hold);
    kbc8042_init(&k);
    TEST_ASSERT_FALSE(k.hold);
}

/* Keyboard reset flushes pending scancodes; the replies come first. */
static void test_keyboard_reset_flushes(void)
{
    kbc8042_init(&k);
    TEST_ASSERT_TRUE(kbc8042_key(&k, 0x10u));   /* in out_buf */
    TEST_ASSERT_TRUE(kbc8042_key(&k, 0x11u));   /* queued */
    data(0xFFu);
    TEST_ASSERT_EQUAL_HEX8(0x10u, rd());   /* already in the output buffer: stays */
    TEST_ASSERT_EQUAL_HEX8(0xFAu, rd());
    TEST_ASSERT_EQUAL_HEX8(0xAAu, rd());
    TEST_ASSERT_FALSE(obf());
}

/* A controller reply while a scancode sits in out_buf queues ahead of the other scancodes. */
static void test_reply_ordering(void)
{
    kbc8042_init(&k);
    TEST_ASSERT_TRUE(kbc8042_key(&k, 0x1Eu));
    TEST_ASSERT_TRUE(kbc8042_key(&k, 0x9Eu));
    cmd(0x20u);
    TEST_ASSERT_EQUAL_HEX8(0x1Eu, rd());
    TEST_ASSERT_EQUAL_HEX8(0x45u, rd());
    TEST_ASSERT_EQUAL_HEX8(0x9Eu, rd());
    TEST_ASSERT_FALSE(obf());
}

static void test_irq1_needs_cmd_bit0(void)
{
    kbc8042_init(&k);
    TEST_ASSERT_TRUE(kbc8042_key(&k, 0x1Eu));
    TEST_ASSERT_TRUE(kbc8042_irq1(&k));
    (void)rd();
    TEST_ASSERT_FALSE(kbc8042_irq1(&k));
    cmd(0x60u);
    data(0x44u);   /* IRQ1 off */
    TEST_ASSERT_TRUE(kbc8042_key(&k, 0x1Eu));
    TEST_ASSERT_TRUE(obf());
    TEST_ASSERT_FALSE(kbc8042_irq1(&k));
    cmd(0x60u);
    data(0x45u);   /* on again with OBF set: the level rises */
    TEST_ASSERT_TRUE(kbc8042_irq1(&k));
    /* controller replies raise it too (OBF is OBF) */
    (void)rd();
    cmd(0xAAu);
    TEST_ASSERT_TRUE(kbc8042_irq1(&k));
}

/* out_buf plus 16 queue entries; the 18th key is refused. */
static void test_queue_overflow(void)
{
    kbc8042_init(&k);
    for (unsigned i = 0; i < 1u + KBC8042_QUEUE_LEN; i++)
        TEST_ASSERT_TRUE(kbc8042_key(&k, (uint8_t)(0x10u + i)));
    TEST_ASSERT_FALSE(kbc8042_key(&k, 0x7Fu));
    for (unsigned i = 0; i < 1u + KBC8042_QUEUE_LEN; i++)
        TEST_ASSERT_EQUAL_HEX8(0x10u + i, rd());
    TEST_ASSERT_FALSE(obf());
    TEST_ASSERT_TRUE(kbc8042_key(&k, 0x7Fu));
    TEST_ASSERT_EQUAL_HEX8(0x7Fu, rd());
}

void run_kbc8042_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_init_state);
    RUN_TEST(test_a2_bit);
    RUN_TEST(test_cmd_byte_read_write);
    RUN_TEST(test_self_tests);
    RUN_TEST(test_keyboard_disable_enable);
    RUN_TEST(test_output_port_a20);
    RUN_TEST(test_reset_pulse);
    RUN_TEST(test_keyboard_commands);
    RUN_TEST(test_keyboard_id_translation);
    RUN_TEST(test_keyboard_reset_flushes);
    RUN_TEST(test_reply_hold_release);
    RUN_TEST(test_reply_ordering);
    RUN_TEST(test_irq1_needs_cmd_bit0);
    RUN_TEST(test_queue_overflow);
}
