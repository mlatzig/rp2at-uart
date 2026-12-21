/* Status LED of the bench: WS2812 on GP16 (core state machine rp2atu/led.h). Start sequence: yellow from the first
 * statement of main until USB is mounted; no mount 5 s after the start = warning code 1 (orange pulse), which shows
 * a USB enumeration problem without a console. */
#include <stdio.h>
#include <string.h>

#include "rp2atu/port/bench.h"
#include "pico/stdlib.h"
#include "rp2atu/args.h"
#include "rp2atu/led.h"
#include "tusb.h"
#include "rp2atu/port/ws2812.h"

#define USB_WAIT_MS 5000u

static bool booting;           /* start sequence: yellow instead of the state machine's colour */
static bool mounted;
static uint32_t mount_ms;      /* ms since start at the first mount */
static uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

static void hook(void *ctx, ru_led_state_t s)
{
    /* a fatal code raised during the start sequence must show red at once, never hidden behind yellow */
    if (booting && ru_led_fatal_kind() != RU_LED_FATAL_NONE)
        booting = false;
    if (booting)
        return;
    ws2812_led_hook(ctx, s);
}

void bench_led_start(void)
{
    ws2812_init();
    booting = true;
    ws2812_set(WS2812_LEVEL * 3u / 2u, WS2812_LEVEL * 3u / 2u, 0); /* yellow */
    ru_led_bind(hook, NULL);
}

void bench_led_poll(void)
{
    uint32_t t = now_ms();
    if (!mounted && tud_mounted()) {
        mounted = true;
        mount_ms = t;
        if (ru_led_alert_kind() == RU_LED_ALERT_USB)
            ru_led_alert(RU_LED_ALERT_NONE, t);
        if (booting) {
            booting = false;
            ws2812_led_hook(NULL, ru_led_state());
        }
    }
    if (!mounted && t >= USB_WAIT_MS && ru_led_alert_kind() != RU_LED_ALERT_USB) {
        ru_led_alert(RU_LED_ALERT_USB, t);
        if (booting) {
            booting = false;
            ws2812_led_hook(NULL, ru_led_state());
        }
    }
    ru_led_tick(t);
}

#define LED_TEST_DEFAULT_MS 500u
#define LED_TEST_MIN_MS 100u
#define LED_TEST_MAX_MS 5000u

/* blocks on purpose: every colour for ms (default 500 ms, 5 colours) */
static void led_test(uint32_t ms)
{
    static const struct { const char *name; uint8_t r, g, b; } col[] = {
        {"yellow", 24, 24, 0}, {"green", 0, 16, 0}, {"blue", 0, 0, 16}, {"red", 32, 0, 0}, {"orange", 32, 8, 0}};
    for (unsigned i = 0; i < sizeof col / sizeof col[0]; i++) {
        printf("  %s\n", col[i].name);
        ws2812_set(col[i].r, col[i].g, col[i].b);
        sleep_ms(ms);
    }
    ws2812_set(0, 0, 0);
    sleep_ms(300);
    ws2812_led_hook(NULL, ru_led_state()); /* the state machine's colour again */
    bench_ok("led test");
}

static void cmd_led(int argc, char **argv)
{
    if (argc == 1) {
        const ru_led_stats_t *st = ru_led_stats();
        if (mounted)
            bench_ok("led state %s fatal %d alert %d changes %lu usb mounted at %lu ms",
                     ru_led_state_name(ru_led_state()), (int)ru_led_fatal_kind(), (int)ru_led_alert_kind(),
                     (unsigned long)st->changes, (unsigned long)mount_ms);
        else
            bench_ok("led state %s fatal %d alert %d changes %lu usb not mounted", ru_led_state_name(ru_led_state()),
                     (int)ru_led_fatal_kind(), (int)ru_led_alert_kind(), (unsigned long)st->changes);
        return;
    }
    if (strcmp(argv[1], "test") == 0 && argc <= 3) {
        uint32_t ms = LED_TEST_DEFAULT_MS;
        if (argc == 3 && (!ru_args_u32(argv[2], &ms) || ms < LED_TEST_MIN_MS || ms > LED_TEST_MAX_MS)) {
            bench_fail("led test [ms] (100..5000)");
            return;
        }
        led_test(ms);
        return;
    }
    uint32_t n;
    if (argc == 3 && (strcmp(argv[1], "fatal") == 0 || strcmp(argv[1], "alert") == 0) && ru_args_u32(argv[2], &n) &&
        n <= 9u) {
        if (argv[1][0] == 'f')
            ru_led_fatal((ru_led_fatal_t)n, now_ms());
        else
            ru_led_alert((ru_led_alert_t)n, now_ms());
        bench_ok("led %s %lu", argv[1], (unsigned long)n);
        return;
    }
    bench_fail("usage: led | led test [ms] | led fatal <0..9> | led alert <0..9>");
}

static const bench_cmd_t cmds[] = {
    {"led", cmd_led, "status LED: (no arg) state | test [ms] (each colour ms, 100..5000, default 500) | fatal <n> | alert <n> (0 = off)"},
};

void bench_led_register(void) { bench_register(cmds, sizeof cmds / sizeof cmds[0]); }
