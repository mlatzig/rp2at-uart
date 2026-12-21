/* test_cga_card_helper.c - see test_cga_card_helper.h. */
#include "test_cga_card_helper.h"

static ru_cga_card_t card;

const machine_video_t *test_cga_card(void)
{
    ru_cga_card_init(&card);
    return ru_cga_card_video(&card);
}

ru_cga_card_t *test_cga_state(void)
{
    return &card;
}

uint8_t test_cga_text(uint32_t off)
{
    return card.vram[off & (RU_CGA_VRAM_SIZE - 1u)];
}
