#ifndef RP2ATU_QSPI_LEVEL_H
#define RP2ATU_QSPI_LEVEL_H

/* QSPI speed selection at start-up (U2). Pure core: the
 * firmware (main_rp2atu.c) runs the PSRAM self-test at the level these functions name and asks them what to do next.
 *
 * Build option RP2ATU_QSPI_SPEED (no setup field):
 *   auto   (default) normal; if the start-up self-test fails, once more at safe - passing there = run with safe,
 *          "fallback", LED alert code 3 (RU_LED_ALERT_QSPI); failing there too = fatal (red 1, "[exit 98]")
 *   normal only normal, no fallback
 *   safe   only safe (forced), no fallback, no alert */

#include <stdbool.h>

#include "rp2atu/led.h"
#include "rp2atu/psram/clock_plan.h"

typedef enum {
    RU_QSPI_SPEED_AUTO = 0,
    RU_QSPI_SPEED_NORMAL,
    RU_QSPI_SPEED_SAFE,
} ru_qspi_speed_t;

/* The outcome of a self-test at level `tried`: run (level, fallback), test again at `level` (retry), or fail. */
typedef struct {
    ru_qspi_level_t level; /* run: the level to run with; retry: the level to test next */
    bool fallback;         /* auto switched to safe after a failed normal test */
    bool retry;
    bool failed;           /* no level left: fatal */
} ru_qspi_step_t;

/* The level of the first self-test. */
ru_qspi_level_t ru_qspi_start_level(ru_qspi_speed_t speed);
/* What follows a self-test at `tried` that passed (ok) or failed. */
ru_qspi_step_t ru_qspi_after_test(ru_qspi_speed_t speed, ru_qspi_level_t tried, bool ok);
/* The LED alert of a step that runs: RU_LED_ALERT_QSPI after a fallback, else RU_LED_ALERT_NONE. */
ru_led_alert_t ru_qspi_alert(const ru_qspi_step_t *st);

/* "auto" / "normal" / "safe"; parse: false for anything else (*out unchanged). */
const char *ru_qspi_speed_name(ru_qspi_speed_t speed);
bool ru_qspi_speed_parse(const char *s, ru_qspi_speed_t *out);
/* "Normal" / "Safe" / "Safe (auto)" (fallback) - the system box's wording. */
const char *ru_qspi_level_name(ru_qspi_level_t level, bool fallback);

#endif
