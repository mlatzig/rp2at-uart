/* ws2812.c - see ws2812.h. */
#include "rp2atu/port/ws2812.h"

#include "hardware/clocks.h"
#include "hardware/pio.h"
#include "hardware/pio_instructions.h"
#include "hardware/sync.h"
#include "pico/platform.h"

#define WS_PIO pio1
#define WS_HZ 8000000u   /* PIO clock: 10 clocks per bit = 800 kbit/s */
#define SS(v) pio_encode_sideset(1u, (v))
#define DL(n) pio_encode_delay(n)

/* addresses relative to 0 (pio_add_program relocates the jumps) */
enum { P_START = 0, P_BITLOOP = 2, P_DO_ZERO = 6, P_LATCH = 7, P_OUTER = 8, P_INNER = 9, P_LEN = 11 };
static uint16_t prog[P_LEN];
static int sm = -1;
static uint offset;
static uint32_t want, sent = 0xFFFFFFFFu, frames;

static void build(void)
{
    prog[0] = (uint16_t)(pio_encode_pull(false, true) | SS(0));               /* start: next word (blocks)       */
    prog[1] = (uint16_t)(pio_encode_set(pio_y, 23) | SS(0));                  /* 24 bits                         */
    prog[2] = (uint16_t)(pio_encode_out(pio_x, 1) | SS(0) | DL(2));           /* bitloop: 3 clocks low           */
    prog[3] = (uint16_t)(pio_encode_jmp_not_x(P_DO_ZERO) | SS(1) | DL(1));    /* 2 clocks high                   */
    prog[4] = (uint16_t)(pio_encode_jmp_y_dec(P_BITLOOP) | SS(1) | DL(4));    /* a 1: 5 more clocks high         */
    prog[5] = (uint16_t)(pio_encode_jmp(P_LATCH) | SS(0));                    /* last bit was a 1                */
    prog[6] = (uint16_t)(pio_encode_jmp_y_dec(P_BITLOOP) | SS(0) | DL(4));    /* do_zero: 5 clocks low           */
    prog[7] = (uint16_t)(pio_encode_set(pio_y, 15) | SS(0));                  /* latch: 16 x                     */
    prog[8] = (uint16_t)(pio_encode_set(pio_x, 31) | SS(0));                  /* outer:   32 x                   */
    prog[9] = (uint16_t)(pio_encode_jmp_x_dec(P_INNER) | SS(0) | DL(15));     /* inner:     16 clocks            */
    prog[10] = (uint16_t)(pio_encode_jmp_y_dec(P_OUTER) | SS(0));             /* = ~8200 clocks low, then wrap   */
}

static void set_div(void)
{
    uint32_t d256 = (uint32_t)(((uint64_t)clock_get_hz(clk_sys) * 256u + WS_HZ / 2u) / WS_HZ);
    pio_sm_set_clkdiv_int_frac8(WS_PIO, (uint)sm, d256 >> 8, (uint8_t)(d256 & 0xFFu));
}

bool ws2812_init(void)
{
    if (sm >= 0)
        return true;
    build();
    pio_program_t p = {prog, P_LEN, -1, 0};
    if (!pio_can_add_program(WS_PIO, &p))
        return false;
    int s = pio_claim_unused_sm(WS_PIO, false);
    if (s < 0)
        return false;
    offset = pio_add_program(WS_PIO, &p);
    sm = s;
    pio_gpio_init(WS_PIO, WS2812_PIN);
    pio_sm_set_consecutive_pindirs(WS_PIO, (uint)sm, WS2812_PIN, 1, true);
    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, offset, offset + P_LEN - 1u);
    sm_config_set_sideset(&c, 1, false, false);
    sm_config_set_sideset_pins(&c, WS2812_PIN);
    sm_config_set_out_shift(&c, false, false, 32); /* shift left: MSB first, no autopull */
    pio_sm_init(WS_PIO, (uint)sm, offset, &c);
    set_div();
    pio_sm_set_enabled(WS_PIO, (uint)sm, true);
    return true;
}

bool ws2812_ready(void)
{
    return sm >= 0;
}

static void ws2812_poll(void)
{
    if (sm < 0 || want == sent)
        return;
    /* a colour still waiting in the FIFO (behind the frame on the wire / its latch) is outdated - replace it,
     * so the newest colour is on the wire within ~1.1 ms (never a stale "off" during a long write). The running frame
     * is already in the OSR; clearing the FIFO does not touch it. */
    if (!pio_sm_is_tx_fifo_empty(WS_PIO, (uint)sm))
        pio_sm_clear_fifos(WS_PIO, (uint)sm);
    pio_sm_put(WS_PIO, (uint)sm, want);
    sent = want;
    frames++;
}

void ws2812_set(uint8_t r, uint8_t g, uint8_t b)
{
    want = (uint32_t)g << 24 | (uint32_t)r << 16 | (uint32_t)b << 8; /* GRB */
    ws2812_poll();
}

void ws2812_clock_changed(void)
{
    if (sm >= 0)
        set_div();
}

uint32_t ws2812_frames(void)
{
    return frames;
}

void ws2812_led_hook(void *ctx, ru_led_state_t s)
{
    (void)ctx;
    switch (s) {
    case RU_LED_READ:
    case RU_LED_WRITE:
    case RU_LED_DRIVE:
    case RU_LED_DIRTY:
        ws2812_set(0, 0, WS2812_LEVEL); /* blue: drive / flash access (read and write alike) / unsaved data */
        break;
    case RU_LED_SPEAKER: /* white: the PC speaker sounds */
        ws2812_set(WS2812_LEVEL * 3u / 2u, WS2812_LEVEL * 3u / 2u, WS2812_LEVEL * 3u / 2u);
        break;
    case RU_LED_FATAL:
        ws2812_set(WS2812_LEVEL * 2u, 0, 0);
        break;
    case RU_LED_ALERT: /* orange: a warning code, the system runs on */
        ws2812_set(WS2812_LEVEL * 2u, WS2812_LEVEL / 2u, 0);
        break;
    default:
        ws2812_set(0, 0, 0);
        break;
    }
}
