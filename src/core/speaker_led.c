/* speaker_led.c - see rp2atu/speaker_led.h. */
#include "rp2atu/speaker_led.h"

void ru_spkled_init(ru_spkled_t *s, bool enabled)
{
    s->enabled = enabled;
    s->tone = false;
    s->hold = false;
    s->until_ms = 0u;
}

bool ru_spkled_tone(uint8_t port61, uint8_t pit_mode, uint32_t pit_count)
{
    if ((port61 & 3u) != 3u) return false;
    if (pit_mode != 2u && pit_mode != 3u) return false;
    return pit_count >= RU_SPKLED_MIN_COUNT;
}

void ru_spkled_update(ru_spkled_t *s, uint8_t port61, uint8_t pit_mode, uint32_t pit_count, uint32_t now_ms)
{
    s->tone = ru_spkled_tone(port61, pit_mode, pit_count);
    if (s->tone) {
        s->hold = true;
        s->until_ms = now_ms + RU_SPKLED_MIN_MS;
    }
}

bool ru_spkled_lit(ru_spkled_t *s, uint32_t now_ms)
{
    if (!s->enabled) return false;
    if (s->tone) {
        s->until_ms = now_ms + RU_SPKLED_MIN_MS; /* still sounding: the minimum runs from now */
        return true;
    }
    if (s->hold && (int32_t)(now_ms - s->until_ms) < 0) return true;
    s->hold = false;
    return false;
}
