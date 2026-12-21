/* led.c - see rp2atu/led.h. */
#include "rp2atu/led.h"

#include <string.h>

static struct {
    ru_port_led_fn fn;
    void *ctx;
    unsigned reads, writes;   /* NOR accesses running (nesting) */
    int dirty;                /* dirty sources */
    ru_led_fatal_t fatal;
    uint32_t fatal_t0;
    int fatal_on;             /* the blink code's current phase */
    ru_led_alert_t alert;     /* the alert blink code (below the file states) */
    uint32_t alert_t0;
    int alert_on;
    unsigned drives;          /* drive accesses running */
    int linger;               /* 0 none, 1 ended (the next tick stamps it), 2 stamped */
    uint32_t linger_t0;
    int speaker;
    ru_led_state_t shown;
    ru_led_stats_t st;
} led;

static ru_led_state_t wanted(void)
{
    if (led.fatal != RU_LED_FATAL_NONE) return led.fatal_on ? RU_LED_FATAL : RU_LED_OFF;
    if (led.writes) return RU_LED_WRITE;
    if (led.reads) return RU_LED_READ;
    if (led.drives || led.linger) return RU_LED_DRIVE;
    if (led.dirty > 0) return RU_LED_DIRTY;
    if (led.speaker) return RU_LED_SPEAKER;
    if (led.alert != RU_LED_ALERT_NONE && led.alert_on) return RU_LED_ALERT;
    return RU_LED_OFF;
}

static void show(void)
{
    ru_led_state_t s = wanted();
    if (s == led.shown) return;
    led.shown = s;
    led.st.changes++;
    led.st.entered[s]++;
    if (led.fn) led.fn(led.ctx, s);
}

void ru_led_reset(void)
{
    memset(&led, 0, sizeof led);
}

void ru_led_bind(ru_port_led_fn fn, void *ctx)
{
    /* the state stays (a drive may already be a dirty source when the port binds) */
    memset(&led.st, 0, sizeof led.st);
    led.fn = fn;
    led.ctx = ctx;
    led.shown = wanted();
    if (fn) fn(ctx, led.shown);
}

void ru_led_access_begin(int write)
{
    if (write) led.writes++;
    else led.reads++;
    show();
}

void ru_led_access_end(int write)
{
    if (write && led.writes) led.writes--;
    else if (!write && led.reads) led.reads--;
    show();
}

void ru_led_drive_begin(void)
{
    led.drives++;
    led.linger = 0;
    show();
}

void ru_led_drive_end(void)
{
    if (led.drives && --led.drives == 0u) led.linger = 1;
    show();
}

void ru_led_speaker(int on)
{
    led.speaker = on != 0;
    show();
}

void ru_led_dirty_add(int delta)
{
    led.dirty += delta;
    if (led.dirty < 0) led.dirty = 0;
    show();
}

int ru_led_blink_on(unsigned kind, uint32_t t_ms)
{
    if (kind == 0u) return 0;
    uint32_t pulses = 2u * kind * RU_LED_PULSE_MS;
    uint32_t t = t_ms % (pulses + RU_LED_PAUSE_MS);
    if (t >= pulses) return 0;
    return (t / RU_LED_PULSE_MS) % 2u == 0u;
}

void ru_led_fatal(ru_led_fatal_t kind, uint32_t now_ms)
{
    if (kind > RU_LED_FATAL_MAX) kind = RU_LED_FATAL_MAX;
    led.fatal = kind;
    led.fatal_t0 = now_ms;
    led.fatal_on = ru_led_blink_on((unsigned)kind, 0u);
    show();
}

ru_led_fatal_t ru_led_fatal_kind(void) { return led.fatal; }

void ru_led_alert(ru_led_alert_t kind, uint32_t now_ms)
{
    if (kind > RU_LED_ALERT_MAX) kind = RU_LED_ALERT_MAX;
    led.alert = kind;
    led.alert_t0 = now_ms;
    led.alert_on = ru_led_blink_on((unsigned)kind, 0u);
    show();
}

ru_led_alert_t ru_led_alert_kind(void) { return led.alert; }

void ru_led_tick(uint32_t now_ms)
{
    if (led.linger == 1) {
        led.linger_t0 = now_ms;
        led.linger = 2;
    } else if (led.linger == 2 && (int32_t)(now_ms - led.linger_t0) >= (int32_t)RU_LED_DRIVE_MIN_MS) {
        led.linger = 0;
        show();
    }
    if (led.fatal == RU_LED_FATAL_NONE && led.alert == RU_LED_ALERT_NONE) return;
    if (led.fatal != RU_LED_FATAL_NONE) led.fatal_on = ru_led_blink_on((unsigned)led.fatal, now_ms - led.fatal_t0);
    if (led.alert != RU_LED_ALERT_NONE) led.alert_on = ru_led_blink_on((unsigned)led.alert, now_ms - led.alert_t0);
    show();
}

ru_led_state_t ru_led_state(void) { return led.shown; }

const ru_led_stats_t *ru_led_stats(void) { return &led.st; }

const char *ru_led_state_name(ru_led_state_t s)
{
    static const char *const names[RU_LED_STATES] = {"off", "read", "write", "dirty", "fatal", "alert", "drive", "speaker"};
    return (unsigned)s < RU_LED_STATES ? names[s] : "?";
}
