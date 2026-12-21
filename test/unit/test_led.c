/* Status LED state machine (led.h): priorities, the red blink code, the alert code. */
#include <string.h>

#include "rp2atu/led.h"
#include "test_suites.h"
#include "unity.h"

#define LOG_MAX 64u

static ru_led_state_t seen[LOG_MAX];
static unsigned nseen;

static void hook(void *ctx, ru_led_state_t s)
{
    (void)ctx;
    if (nseen < LOG_MAX) seen[nseen] = s;
    nseen++;
}

static void bind(void)
{
    ru_led_reset();
    ru_led_bind(hook, NULL);
    TEST_ASSERT_EQUAL_UINT(1u, nseen > 0u ? 1u : 0u);
    nseen = 0;
}

static void test_priorities(void)
{
    nseen = 0;
    ru_led_reset();
    ru_led_bind(hook, NULL);
    TEST_ASSERT_EQUAL_UINT(1u, nseen);                   /* the bind shows OFF once */
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, seen[0]);
    nseen = 0;
    ru_led_dirty_add(1);
    TEST_ASSERT_EQUAL_INT(RU_LED_DIRTY, ru_led_state());
    ru_led_access_begin(0);
    TEST_ASSERT_EQUAL_INT(RU_LED_READ, ru_led_state());
    ru_led_access_begin(1);
    TEST_ASSERT_EQUAL_INT(RU_LED_WRITE, ru_led_state());
    ru_led_access_end(1);
    TEST_ASSERT_EQUAL_INT(RU_LED_READ, ru_led_state());
    ru_led_access_end(0);
    TEST_ASSERT_EQUAL_INT(RU_LED_DIRTY, ru_led_state());
    ru_led_dirty_add(1);                                 /* a second source: no change shown */
    ru_led_dirty_add(-1);
    TEST_ASSERT_EQUAL_INT(RU_LED_DIRTY, ru_led_state());
    ru_led_dirty_add(-1);
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, ru_led_state());
    ru_led_dirty_add(-1);                                /* never below 0 */
    ru_led_dirty_add(1);
    TEST_ASSERT_EQUAL_INT(RU_LED_DIRTY, ru_led_state());
    ru_led_dirty_add(-1);
    const ru_led_state_t want[] = {RU_LED_DIRTY, RU_LED_READ, RU_LED_WRITE, RU_LED_READ, RU_LED_DIRTY, RU_LED_OFF,
                                   RU_LED_DIRTY, RU_LED_OFF};
    TEST_ASSERT_EQUAL_UINT(sizeof want / sizeof want[0], nseen);
    TEST_ASSERT_EQUAL_INT_ARRAY(want, seen, sizeof want / sizeof want[0]);
    TEST_ASSERT_EQUAL_UINT32(nseen, ru_led_stats()->changes);
    TEST_ASSERT_EQUAL_UINT32(3u, ru_led_stats()->entered[RU_LED_DIRTY]);
    TEST_ASSERT_EQUAL_UINT32(2u, ru_led_stats()->entered[RU_LED_READ]);
    TEST_ASSERT_EQUAL_STRING("dirty", ru_led_state_name(RU_LED_DIRTY));
    /* an end without a begin is ignored */
    ru_led_access_end(1);
    ru_led_access_end(0);
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, ru_led_state());
    /* a bind keeps the state (a dirty source may exist already) and shows it at once */
    ru_led_dirty_add(1);
    nseen = 0;
    ru_led_bind(hook, NULL);
    TEST_ASSERT_EQUAL_UINT(1u, nseen);
    TEST_ASSERT_EQUAL_INT(RU_LED_DIRTY, seen[0]);
    TEST_ASSERT_EQUAL_UINT32(0u, ru_led_stats()->changes);
    ru_led_dirty_add(-1);
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, ru_led_state());
    /* without a hook the state is still kept and counted */
    ru_led_bind(NULL, NULL);
    ru_led_access_begin(1);
    TEST_ASSERT_EQUAL_INT(RU_LED_WRITE, ru_led_state());
    ru_led_access_end(1);
    TEST_ASSERT_EQUAL_UINT32(2u, ru_led_stats()->changes);
}

static void test_blink_code(void)
{
    /* kind 2: on 0..249, off 250..499, on 500..749, off 750..999, pause until 2499, then again */
    TEST_ASSERT_EQUAL_INT(0, ru_led_blink_on(0u, 0u));
    TEST_ASSERT_EQUAL_INT(1, ru_led_blink_on(2u, 0u));
    TEST_ASSERT_EQUAL_INT(1, ru_led_blink_on(2u, 249u));
    TEST_ASSERT_EQUAL_INT(0, ru_led_blink_on(2u, 250u));
    TEST_ASSERT_EQUAL_INT(1, ru_led_blink_on(2u, 500u));
    TEST_ASSERT_EQUAL_INT(0, ru_led_blink_on(2u, 750u));
    TEST_ASSERT_EQUAL_INT(0, ru_led_blink_on(2u, 1000u));
    TEST_ASSERT_EQUAL_INT(0, ru_led_blink_on(2u, 2499u));
    TEST_ASSERT_EQUAL_INT(1, ru_led_blink_on(2u, 2500u));
    /* pulses per cycle = kind */
    for (unsigned kind = 1; kind <= 3u; kind++) {
        unsigned pulses = 0;
        int prev = 0;
        uint32_t cycle = 2u * kind * RU_LED_PULSE_MS + RU_LED_PAUSE_MS;
        for (uint32_t t = 0; t < cycle; t += 10u) {
            int on = ru_led_blink_on(kind, t);
            pulses += on && !prev;
            prev = on;
        }
        TEST_ASSERT_EQUAL_UINT(kind, pulses);
    }
    /* the code replaces the file states, the tick drives it, NONE gives them back */
    bind();
    ru_led_dirty_add(1);
    ru_led_fatal(RU_LED_FATAL_NOR, 1000u);
    TEST_ASSERT_EQUAL_INT(RU_LED_FATAL_NOR, ru_led_fatal_kind());
    TEST_ASSERT_EQUAL_INT(RU_LED_FATAL, ru_led_state());
    ru_led_tick(1300u);
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, ru_led_state());
    ru_led_access_begin(1);                              /* an access does not show through the code */
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, ru_led_state());
    ru_led_access_end(1);
    ru_led_tick(1500u);
    TEST_ASSERT_EQUAL_INT(RU_LED_FATAL, ru_led_state());
    unsigned red = 0;
    nseen = 0;
    for (uint32_t t = 1000u; t < 1000u + 2u * 2500u; t += 5u)
        ru_led_tick(t);
    for (unsigned i = 0; i < nseen && i < LOG_MAX; i++)
        red += seen[i] == RU_LED_FATAL;
    TEST_ASSERT_EQUAL_UINT(3u, red);                     /* two cycles of two pulses, the first one already red */
    ru_led_fatal(RU_LED_FATAL_NONE, 0u);
    TEST_ASSERT_EQUAL_INT(RU_LED_DIRTY, ru_led_state());
    ru_led_tick(99999u);                                 /* no code: no effect */
    TEST_ASSERT_EQUAL_INT(RU_LED_DIRTY, ru_led_state());
    ru_led_dirty_add(-1);
    ru_led_fatal((ru_led_fatal_t)99, 0u);
    TEST_ASSERT_EQUAL_INT(RU_LED_FATAL_MAX, ru_led_fatal_kind());
    ru_led_fatal(RU_LED_FATAL_NONE, 0u);
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, ru_led_state());
}

/* The alert code lies below the file states (blue still shows unsaved data) and below a fatal code; its
 * pulses are RU_LED_ALERT, the tick drives it, NONE ends it. */
static void test_alert_code(void)
{
    bind();
    ru_led_alert(RU_LED_ALERT_UART, 1000u);
    TEST_ASSERT_EQUAL_INT(RU_LED_ALERT_UART, ru_led_alert_kind());
    TEST_ASSERT_EQUAL_INT(RU_LED_ALERT, ru_led_state());
    ru_led_tick(1300u);
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, ru_led_state());
    ru_led_tick(1500u);
    TEST_ASSERT_EQUAL_INT(RU_LED_ALERT, ru_led_state());
    ru_led_dirty_add(1);                                 /* unsaved data wins */
    TEST_ASSERT_EQUAL_INT(RU_LED_DIRTY, ru_led_state());
    ru_led_access_begin(0);
    TEST_ASSERT_EQUAL_INT(RU_LED_READ, ru_led_state());
    ru_led_access_end(0);
    ru_led_dirty_add(-1);
    TEST_ASSERT_EQUAL_INT(RU_LED_ALERT, ru_led_state());
    ru_led_fatal(RU_LED_FATAL_NOR, 1500u);               /* a fatal code wins */
    TEST_ASSERT_EQUAL_INT(RU_LED_FATAL, ru_led_state());
    ru_led_fatal(RU_LED_FATAL_NONE, 0u);
    unsigned pulses = 0;
    nseen = 0;
    for (uint32_t t = 1000u; t < 1000u + 2u * 2500u; t += 5u)   /* two cycles of two pulses, the first one on */
        ru_led_tick(t);
    for (unsigned i = 0; i < nseen && i < LOG_MAX; i++)
        pulses += seen[i] == RU_LED_ALERT;
    TEST_ASSERT_EQUAL_UINT(3u, pulses);
    TEST_ASSERT_EQUAL_STRING("alert", ru_led_state_name(RU_LED_ALERT));
    ru_led_alert(RU_LED_ALERT_NONE, 0u);
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, ru_led_state());
    ru_led_tick(99999u);
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, ru_led_state());
}

/* Warning code 1 = USB not enumerated: orange pulse, only while no file state shows; NONE ends it. */
static void test_alert_usb(void)
{
    bind();
    ru_led_alert(RU_LED_ALERT_USB, 5000u);
    TEST_ASSERT_EQUAL_INT(RU_LED_ALERT_USB, ru_led_alert_kind());
    TEST_ASSERT_EQUAL_INT(RU_LED_ALERT, ru_led_state());
    ru_led_tick(5250u);                                  /* one pulse: dark after 250 ms */
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, ru_led_state());
    ru_led_tick(5000u + 500u + 1500u);                   /* the pause is over: next cycle */
    TEST_ASSERT_EQUAL_INT(RU_LED_ALERT, ru_led_state());
    ru_led_access_begin(0);                              /* a file state hides it ... */
    TEST_ASSERT_EQUAL_INT(RU_LED_READ, ru_led_state());
    ru_led_access_end(0);                                /* ... and gives it back */
    TEST_ASSERT_EQUAL_INT(RU_LED_ALERT, ru_led_state());
    ru_led_fatal(RU_LED_FATAL_FLASH, 7000u);
    TEST_ASSERT_EQUAL_INT(RU_LED_FATAL, ru_led_state());
    ru_led_fatal(RU_LED_FATAL_NONE, 0u);
    ru_led_alert(RU_LED_ALERT_NONE, 0u);
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, ru_led_state());
    TEST_ASSERT_EQUAL_INT(RU_LED_ALERT_NONE, ru_led_alert_kind());
    ru_led_bind(NULL, NULL);
}

void run_led_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_priorities);
    RUN_TEST(test_blink_code);
    RUN_TEST(test_alert_code);
    RUN_TEST(test_alert_usb);
}
