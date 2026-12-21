/* test_cga_card_helper.h - test helper: the CGA text card every test machine needs (machine_config_t.video is
 * required). One card per process: each call of test_cga_card() prepares it again (ru_cga_card_init, VRAM zeroed), so it
 * belongs to the machine built next. */
#ifndef TEST_CGA_CARD_HELPER_H
#define TEST_CGA_CARD_HELPER_H

#include <stdint.h>

#include "rp2atu/cga_card.h"

/* The card's hooks for machine_config_t.video, the card freshly prepared. */
const machine_video_t *test_cga_card(void);
/* The card state itself (snapshot, registers, VRAM). */
ru_cga_card_t *test_cga_state(void);
/* Byte off (0..3FFFh) of the card's VRAM (the B8000h window offset), read without touching the machine. */
uint8_t test_cga_text(uint32_t off);

#endif
