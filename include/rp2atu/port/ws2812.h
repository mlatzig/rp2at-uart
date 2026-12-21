#ifndef RP2ATU_PORT_WS2812_H
#define RP2ATU_PORT_WS2812_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/led.h"

/* The WS2812 on the RP2040-Zero (GP16) as the status LED - PIO
 * pio1 (pio0 belongs to the QSPI bus). The PIO program is built at run time (11 instructions): it pulls one 24-bit
 * word, shifts it out at 800 kbit/s and then holds the line low for about 1 ms (latch) before it takes the next word.
 *
 * Non-blocking: ws2812_set puts the colour into the TX FIFO at once; a colour still waiting there is replaced - the
 * newest colour is on the wire within ~1.1 ms. Equal colours are not sent again. Colour order on the wire: GRB. */

#define WS2812_PIN 16u
#define WS2812_LEVEL 16u   /* brightness of the status colours (0..255; low: the LED sits next to the user) */

bool ws2812_init(void);
bool ws2812_ready(void);
void ws2812_set(uint8_t r, uint8_t g, uint8_t b);
/* the PIO clock divider again after a change of clk_sys */
void ws2812_clock_changed(void);
/* frames sent since ws2812_init */
uint32_t ws2812_frames(void);

/* The port hook of the status LED (ru_led_bind(ws2812_led_hook, NULL)): OFF dark, READ/WRITE/DRIVE/DIRTY blue,
 * SPEAKER white, FATAL red, ALERT orange. */
void ws2812_led_hook(void *ctx, ru_led_state_t s);

#endif
