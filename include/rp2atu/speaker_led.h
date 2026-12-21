#ifndef RP2ATU_SPEAKER_LED_H
#define RP2ATU_SPEAKER_LED_H

#include <stdbool.h>
#include <stdint.h>

/* PC speaker -> white status LED (rp2at-uart U2 task 2b; the speaker itself is not played). Pure core: the port feeds it
 * the machine's speaker inputs when the machine's speaker hook fires (and the time), asks for the lit state in its
 * main loop and passes that to ru_led_speaker().
 *
 * A tone is "on" when port 61h bit 0 (PIT gate 2) AND bit 1 (speaker data) are set and channel 2 runs a periodic mode
 * (2 or 3) with a count in the audible range (>= RU_SPKLED_MIN_COUNT: smaller counts are
 * ultrasonic / used to mute). The LED stays lit for at least RU_SPKLED_MIN_MS after the tone was last seen on, so a
 * short beep is noticed. `enabled` (setup field Speaker LED) = false never lights. */

#define RU_SPKLED_MIN_COUNT 80u
#define RU_SPKLED_MIN_MS 50u

typedef struct {
    bool enabled;
    bool tone;          /* the last update said: tone on */
    bool hold;          /* a tone was seen and its minimum time may still run */
    uint32_t until_ms;  /* end of the minimum time */
} ru_spkled_t;

void ru_spkled_init(ru_spkled_t *s, bool enabled);
/* pure: is this a tone? (port61 = machine_t.port61, mode/count = pit_mode/pit_reload of channel 2) */
bool ru_spkled_tone(uint8_t port61, uint8_t pit_mode, uint32_t pit_count);
/* the speaker inputs may have changed (the machine's speaker hook) */
void ru_spkled_update(ru_spkled_t *s, uint8_t port61, uint8_t pit_mode, uint32_t pit_count, uint32_t now_ms);
/* whether the LED should be white now (call regularly: the minimum time ends without a hook call) */
bool ru_spkled_lit(ru_spkled_t *s, uint32_t now_ms);

#endif
