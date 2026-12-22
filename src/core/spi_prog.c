/* spi_prog.c - see rp2atu/psram/spi_prog.h. */
#include "rp2atu/psram/spi_prog.h"

/* PIO instruction words: bits 15..13 opcode, 12 side-set (SCK), 11..8 delay, 7..0 operands */
#define OP_JMP 0x0000u
#define OP_IN 0x4000u
#define OP_OUT 0x6000u
#define PULL_BLOCK 0x80A0u
#define PULL_IFEMPTY_BLOCK 0x80E0u
#define NOP 0xA042u /* mov y, y - the SDK's pio_encode_nop */
#define SIDE_SCK 0x1000u
#define JMP_X_DEC (2u << 5)
#define JMP_NOT_Y (3u << 5)
#define JMP_Y_DEC (4u << 5)
#define OUT_PINS 0u
#define OUT_X (1u << 5)
#define OUT_Y (2u << 5)
#define DELAY_MAX 15u

typedef struct {
    ru_spi_prog_t *p;
    bool ok;
} emit_t;

static unsigned side(bool sck)
{
    return sck ? SIDE_SCK : 0u;
}

static unsigned delay(emit_t *e, unsigned d)
{
    if (d > DELAY_MAX) {
        e->ok = false;
        return 0u;
    }
    return d << 8;
}

static void emit(emit_t *e, unsigned w)
{
    if (e->p->len >= RU_SPI_PROG_MAX) {
        e->ok = false;
        return;
    }
    e->p->ins[e->p->len++] = (uint16_t)w;
}

static bool high_at(unsigned c, unsigned period, unsigned high)
{
    return c % period < high;
}

/* nops for the read waveform sys clocks [from, to): one per run of equal SCK level, at most 16 clocks each */
static void emit_wave(emit_t *e, unsigned from, unsigned to, unsigned period, unsigned high)
{
    unsigned c = from;
    while (c < to) {
        bool lvl = high_at(c, period, high);
        unsigned n = 1u;
        while (c + n < to && n < DELAY_MAX + 1u && high_at(c + n, period, high) == lvl)
            n++;
        emit(e, NOP | side(lvl) | delay(e, n - 1u));
        c += n;
    }
}

bool ru_spi_prog_build(const ru_spi_prog_params_t *p, ru_spi_prog_t *out)
{
    if (p->period < RU_SPI_PROG_PERIOD_MIN || p->period > RU_SPI_PROG_PERIOD_MAX || p->sample >= 2u * p->period)
        return false;
    ru_spi_prog_t t = {{0}, 0u};
    emit_t e = {&t, true};
    const unsigned n = p->period, d = p->sample;
    const unsigned h = n / 2u, l = n - h; /* high phase first, low >= high, l >= 2 */
    emit(&e, PULL_BLOCK | side(false));         /* 0 top: idle with SCK low, waits for the header */
    emit(&e, OP_OUT | OUT_X | 16u | side(false)); /* x = write bits - 1 */
    emit(&e, OP_OUT | OUT_Y | 16u | side(false)); /* y = read bits */
    /* 3 write loop: low phase = pull (only at a byte boundary) + out, high phase = jmp */
    emit(&e, PULL_IFEMPTY_BLOCK | side(false));
    emit(&e, OP_OUT | OUT_PINS | 1u | side(false) | delay(&e, l - 2u));
    emit(&e, OP_JMP | JMP_X_DEC | 3u | side(true) | delay(&e, h - 1u));
    emit(&e, OP_JMP | JMP_NOT_Y | 0u | side(false)); /* write only: back to the top */
    /* y - 1 (y = read bits - 1 afterwards, the loop runs read bits times); this and the previous instruction are the
     * low phase in front of the first read bit (l clocks) */
    emit(&e, OP_JMP | JMP_Y_DEC | RU_SPI_PROG_LOOP | side(false) | delay(&e, l - 2u));
    emit_wave(&e, 0u, d, n, h); /* pre-roll: clocks 0 .. d-1 of the read waveform */
    const unsigned loop = t.len;
    emit(&e, OP_IN | 1u | side(high_at(d, n, h))); /* in pins, 1 at clock d */
    emit_wave(&e, d + 1u, d + n - 1u, n, h);
    emit(&e, OP_JMP | JMP_Y_DEC | loop | side(high_at(d + n - 1u, n, h)));
    if (!e.ok)
        return false;
    *out = t;
    return true;
}

void ru_spi_prog_window(const uint32_t *err, unsigned n, unsigned *first, unsigned *len)
{
    unsigned bf = 0u, bl = 0u, run = 0u;
    for (unsigned i = 0u; i < n; i++) {
        if (err[i] != 0u) {
            run = 0u;
            continue;
        }
        run++;
        if (run > bl) {
            bl = run;
            bf = i + 1u - run;
        }
    }
    *first = bf;
    *len = bl;
}
