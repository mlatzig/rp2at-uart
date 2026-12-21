/* qspi_level.c - see rp2atu/qspi_level.h. */
#include "rp2atu/qspi_level.h"

#include <string.h>

ru_qspi_level_t ru_qspi_start_level(ru_qspi_speed_t speed)
{
    return speed == RU_QSPI_SPEED_SAFE ? RU_QSPI_SAFE : RU_QSPI_NORMAL;
}

ru_qspi_step_t ru_qspi_after_test(ru_qspi_speed_t speed, ru_qspi_level_t tried, bool ok)
{
    ru_qspi_step_t st = {tried, false, false, false};
    if (ok) {
        st.fallback = speed == RU_QSPI_SPEED_AUTO && tried == RU_QSPI_SAFE;
        return st;
    }
    if (speed == RU_QSPI_SPEED_AUTO && tried == RU_QSPI_NORMAL) {
        st.level = RU_QSPI_SAFE;
        st.retry = true;
        return st;
    }
    st.failed = true;
    return st;
}

ru_led_alert_t ru_qspi_alert(const ru_qspi_step_t *st)
{
    return !st->failed && !st->retry && st->fallback ? RU_LED_ALERT_QSPI : RU_LED_ALERT_NONE;
}

const char *ru_qspi_speed_name(ru_qspi_speed_t speed)
{
    switch (speed) {
    case RU_QSPI_SPEED_AUTO: return "auto";
    case RU_QSPI_SPEED_NORMAL: return "normal";
    case RU_QSPI_SPEED_SAFE: return "safe";
    }
    return "?";
}

bool ru_qspi_speed_parse(const char *s, ru_qspi_speed_t *out)
{
    static const ru_qspi_speed_t all[] = {RU_QSPI_SPEED_AUTO, RU_QSPI_SPEED_NORMAL, RU_QSPI_SPEED_SAFE};
    for (unsigned i = 0; i < sizeof all / sizeof all[0]; i++) {
        if (strcmp(s, ru_qspi_speed_name(all[i])) == 0) {
            *out = all[i];
            return true;
        }
    }
    return false;
}

const char *ru_qspi_level_name(ru_qspi_level_t level, bool fallback)
{
    if (level == RU_QSPI_SAFE)
        return fallback ? "Safe (auto)" : "Safe";
    return "Normal";
}
