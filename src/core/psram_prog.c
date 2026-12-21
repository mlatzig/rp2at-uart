/* psram_prog.c - see rp2atu/psram/psram_prog.h. */
#include "rp2atu/psram/psram_prog.h"

/* PIO instruction words: bits 15..13 opcode, 12 (and 11) side-set, then delay, 7..0 operands */
#define OP_JMP 0x0000u
#define OP_IN 0x4000u
#define OP_OUT 0x6000u
#define OP_SET 0xE000u
#define NOP 0xA042u      /* mov y, y - the SDK's pio_encode_nop */
#define SIDE_SCK 0x1000u /* instruction bit 12 in both layouts */
#define SIDE_CS2 0x0800u /* instruction bit 11 (2-bit layout only) */
#define JMP_X_DEC (2u << 5)
#define JMP_NOT_Y (3u << 5)
#define JMP_Y_DEC (4u << 5)
#define OUT_X (1u << 5)
#define OUT_Y (2u << 5)
#define SET_PINDIRS (4u << 5)

typedef struct {
    ru_psram_prog_t *p;
    bool ok;
    bool cs;       /* 2-bit side-set layout with CS */
    unsigned dmax; /* largest delay: 15 or 7 */
} emit_t;

/* side-set field for SCK level sck and CS level cs (cs ignored in the 1-bit layout) */
static unsigned side(const emit_t *e, bool sck, bool cs)
{
    return (sck ? SIDE_SCK : 0u) | (e->cs && cs ? SIDE_CS2 : 0u);
}

static unsigned delay(emit_t *e, unsigned d)
{
    if (d > e->dmax) {
        e->ok = false;
        return 0u;
    }
    return d << 8;
}

static void emit(emit_t *e, unsigned w)
{
    if (e->p->len >= RU_PSRAM_PROG_MAX) {
        e->ok = false;
        return;
    }
    e->p->ins[e->p->len++] = (uint16_t)w;
}

static bool high_at(unsigned c, unsigned period, unsigned high)
{
    return c % period < high;
}

/* nops for the read waveform sys clocks [from, to): one per run of equal SCK level, at most dmax + 1 clocks each; CS low */
static void emit_wave(emit_t *e, unsigned from, unsigned to, unsigned period, unsigned high)
{
    unsigned c = from;
    while (c < to) {
        bool lvl = high_at(c, period, high);
        unsigned n = 1u;
        while (c + n < to && n < e->dmax + 1u && high_at(c + n, period, high) == lvl)
            n++;
        emit(e, NOP | side(e, lvl, false) | delay(e, n - 1u));
        c += n;
    }
}

unsigned ru_psram_prog_period_max(bool cs_in_program)
{
    return cs_in_program ? RU_PSRAM_PROG_PERIOD_MAX_2 : RU_PSRAM_PROG_PERIOD_MAX_1;
}

bool ru_psram_prog_build(const ru_psram_prog_params_t *p, ru_psram_prog_t *out)
{
    const unsigned pmax = ru_psram_prog_period_max(p->cs_in_program);
    if (p->cs_in_program && p->cs_high > 8u)
        return false;
    if (p->wr_period < RU_PSRAM_PROG_PERIOD_MIN || p->wr_period > pmax || p->rd_period < RU_PSRAM_PROG_PERIOD_MIN ||
        p->rd_period > pmax || p->sample >= 2u * p->rd_period)
        return false;
    ru_psram_prog_t t = {{0}, 0u};
    emit_t e = {&t, true, p->cs_in_program, p->cs_in_program ? 7u : 15u};
    const unsigned n = p->rd_period, d = p->sample;
    const unsigned wh = ru_psram_prog_high(p->wr_period), wl = p->wr_period - wh;
    const unsigned rh = ru_psram_prog_high(n), rl = n - rh;
    emit(&e, OP_OUT | OUT_X | 8u | side(&e, false, true) |
              delay(&e, p->cs_in_program && p->cs_high > 1u ? p->cs_high - 1u : 0u)); /* 0 top: idle, CS high >= tCPH */
    emit(&e, OP_OUT | OUT_Y | 8u | side(&e, false, false)); /* CS low */
    emit(&e, OP_SET | SET_PINDIRS | 0xFu | side(&e, false, false));
    emit(&e, OP_OUT | 4u | side(&e, false, false) | delay(&e, wl - 1u)); /* 3 wr: out pins, 4 */
    emit(&e, OP_JMP | JMP_X_DEC | 3u | side(&e, true, false) | delay(&e, wh - 1u));
    emit(&e, OP_JMP | JMP_NOT_Y | 0u | side(&e, false, false)); /* write only: back to top */
    emit(&e, OP_SET | SET_PINDIRS | side(&e, false, false) | delay(&e, rl > 3u ? rl - 3u : 0u)); /* SIO released */
    emit(&e, OP_JMP | JMP_Y_DEC | (t.len + 1u) | side(&e, false, false)); /* y - 1, on to the next one */
    emit_wave(&e, 0u, d, n, rh);                                          /* pre-roll: clocks 0 .. d-1 */
    const unsigned loop = t.len;
    emit(&e, OP_IN | 4u | side(&e, high_at(d, n, rh), false)); /* in pins, 4 at clock d */
    emit_wave(&e, d + 1u, d + n - 1u, n, rh);
    emit(&e, OP_JMP | JMP_Y_DEC | loop | side(&e, high_at(d + n - 1u, n, rh), false));
    if (!e.ok)
        return false;
    *out = t;
    return true;
}

void ru_psram_prog_window(const uint32_t *err, unsigned n, unsigned *first, unsigned *len)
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
