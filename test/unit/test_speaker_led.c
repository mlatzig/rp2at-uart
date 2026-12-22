/* Speaker -> LED helper (speaker_led.h) and the LED states for drive access / speaker (led.h). */
#include "rp2atu/led.h"
#include "rp2atu/pit.h"
#include "rp2atu/speaker_led.h"
#include "test_suites.h"
#include "unity.h"

static void test_tone_rule(void)
{
    TEST_ASSERT_TRUE(ru_spkled_tone(3u, 3u, 0x533u));
    TEST_ASSERT_TRUE(ru_spkled_tone(0x0Fu, 2u, 80u));
    TEST_ASSERT_FALSE(ru_spkled_tone(1u, 3u, 0x533u));   /* data bit missing */
    TEST_ASSERT_FALSE(ru_spkled_tone(2u, 3u, 0x533u));   /* gate missing */
    TEST_ASSERT_FALSE(ru_spkled_tone(3u, 3u, 79u));      /* inaudible */
    TEST_ASSERT_FALSE(ru_spkled_tone(3u, 3u, 1u));
    TEST_ASSERT_FALSE(ru_spkled_tone(3u, 0u, 0x533u));   /* not a periodic mode */
    TEST_ASSERT_FALSE(ru_spkled_tone(3u, 1u, 0x533u));
}

static void test_on_off_and_min_time(void)
{
    ru_spkled_t s;
    ru_spkled_init(&s, true);
    TEST_ASSERT_FALSE(ru_spkled_lit(&s, 1000u));
    ru_spkled_update(&s, 3u, 3u, 0x533u, 1000u);
    TEST_ASSERT_TRUE(ru_spkled_lit(&s, 1000u));
    TEST_ASSERT_TRUE(ru_spkled_lit(&s, 1400u));          /* still sounding */
    ru_spkled_update(&s, 0u, 3u, 0x533u, 1400u);         /* tone off ... */
    TEST_ASSERT_TRUE(ru_spkled_lit(&s, 1400u));          /* ... lit for the minimum time */
    TEST_ASSERT_TRUE(ru_spkled_lit(&s, 1449u));
    TEST_ASSERT_FALSE(ru_spkled_lit(&s, 1450u));
    TEST_ASSERT_FALSE(ru_spkled_lit(&s, 1451u));
    /* a very short beep (on and off in the same millisecond) is still shown */
    ru_spkled_update(&s, 3u, 3u, 0x533u, 5000u);
    ru_spkled_update(&s, 0u, 3u, 0x533u, 5000u);
    TEST_ASSERT_TRUE(ru_spkled_lit(&s, 5030u));
    TEST_ASSERT_FALSE(ru_spkled_lit(&s, 5050u));
}

static void test_inaudible_ignored_and_disabled(void)
{
    ru_spkled_t s;
    ru_spkled_init(&s, true);
    ru_spkled_update(&s, 3u, 3u, 10u, 100u);
    TEST_ASSERT_FALSE(ru_spkled_lit(&s, 100u));
    ru_spkled_init(&s, false);
    ru_spkled_update(&s, 3u, 3u, 0x533u, 100u);
    TEST_ASSERT_FALSE(ru_spkled_lit(&s, 100u));
}

static void test_led_drive_and_speaker_priority(void)
{
    ru_led_reset();
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, ru_led_state());
    ru_led_speaker(1);
    TEST_ASSERT_EQUAL_INT(RU_LED_SPEAKER, ru_led_state());
    ru_led_drive_begin();                                /* blue wins over white */
    TEST_ASSERT_EQUAL_INT(RU_LED_DRIVE, ru_led_state());
    ru_led_drive_begin();                                /* nesting */
    ru_led_drive_end();
    TEST_ASSERT_EQUAL_INT(RU_LED_DRIVE, ru_led_state());
    ru_led_drive_end();
    TEST_ASSERT_EQUAL_INT(RU_LED_DRIVE, ru_led_state()); /* minimum visible time */
    ru_led_tick(2000u);                                  /* stamps */
    ru_led_tick(2029u);
    TEST_ASSERT_EQUAL_INT(RU_LED_DRIVE, ru_led_state());
    ru_led_tick(2030u);
    TEST_ASSERT_EQUAL_INT(RU_LED_SPEAKER, ru_led_state());
    ru_led_dirty_add(1);                                 /* dirty (blue) over white */
    TEST_ASSERT_EQUAL_INT(RU_LED_DIRTY, ru_led_state());
    ru_led_dirty_add(-1);
    ru_led_alert(RU_LED_ALERT_USB, 3000u);               /* white over orange */
    TEST_ASSERT_EQUAL_INT(RU_LED_SPEAKER, ru_led_state());
    ru_led_speaker(0);
    TEST_ASSERT_EQUAL_INT(RU_LED_ALERT, ru_led_state());
    ru_led_speaker(1);
    ru_led_fatal(RU_LED_FATAL_PSRAM, 3000u);             /* red over everything */
    TEST_ASSERT_EQUAL_INT(RU_LED_FATAL, ru_led_state());
    ru_led_fatal(RU_LED_FATAL_NONE, 3000u);
    ru_led_alert(RU_LED_ALERT_NONE, 3000u);
    ru_led_speaker(0);
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, ru_led_state());
    /* a new access during the minimum time restarts it; an end without a begin is ignored */
    ru_led_drive_end();
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, ru_led_state());
    ru_led_drive_begin();
    ru_led_drive_end();
    ru_led_tick(4000u);
    ru_led_drive_begin();
    ru_led_drive_end();
    ru_led_tick(4040u);                                  /* stamped anew at 4040 */
    ru_led_tick(4060u);
    TEST_ASSERT_EQUAL_INT(RU_LED_DRIVE, ru_led_state());
    ru_led_tick(4070u);
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, ru_led_state());
}

/* U2 task 3: a written count 0 is the PIT's largest count (65536 binary, 10000 BCD: pit_reload, as the 8253 reloads
 * it), i.e. the lowest tone (18.2 Hz) - a tone, not "inaudible" */
static void test_pit_count_zero_is_lowest_tone(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3u, 0xB6u); /* channel 2, lo/hi, mode 3, binary */
    pit_write(&t, 2u, 0x00u);
    pit_write(&t, 2u, 0x00u);
    TEST_ASSERT_EQUAL_UINT32(65536u, pit_reload(&t, 2u));
    TEST_ASSERT_TRUE(ru_spkled_tone(3u, pit_mode(&t, 2u), pit_reload(&t, 2u)));
    pit_write(&t, 3u, 0xB7u); /* BCD */
    pit_write(&t, 2u, 0x00u);
    pit_write(&t, 2u, 0x00u);
    TEST_ASSERT_EQUAL_UINT32(10000u, pit_reload(&t, 2u));
    TEST_ASSERT_TRUE(ru_spkled_tone(3u, pit_mode(&t, 2u), pit_reload(&t, 2u)));
    pit_write(&t, 3u, 0xB6u); /* control word only: no count yet -> 0, no tone */
    TEST_ASSERT_EQUAL_UINT32(0u, pit_reload(&t, 2u));
    TEST_ASSERT_FALSE(ru_spkled_tone(3u, pit_mode(&t, 2u), pit_reload(&t, 2u)));
}

void run_speaker_led_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_tone_rule);
    RUN_TEST(test_on_off_and_min_time);
    RUN_TEST(test_inaudible_ignored_and_disabled);
    RUN_TEST(test_led_drive_and_speaker_priority);
    RUN_TEST(test_pit_count_zero_is_lowest_tone);
}
