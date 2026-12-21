/* pit.c - 8253 PIT, three independent channels; see rp2atu/pit.h for the per-mode model, the
 * closed-form advance, and the other documented simplifications. */
#include "rp2atu/pit.h"

#include "rp2atu/hot.h"

#define PIT_MAX_BINARY 65536u
#define PIT_MAX_BCD 10000u

DEV_HOT static uint32_t pit_cycle_max(const pit_channel_t *c)
{
    return c->bcd ? PIT_MAX_BCD : PIT_MAX_BINARY;
}

/* v: 0..9999. */
static uint16_t decimal_to_bcd16(uint32_t v)
{
    uint16_t d0 = (uint16_t)(v % 10u);
    v /= 10u;
    uint16_t d1 = (uint16_t)(v % 10u);
    v /= 10u;
    uint16_t d2 = (uint16_t)(v % 10u);
    v /= 10u;
    uint16_t d3 = (uint16_t)(v % 10u);
    return (uint16_t)((uint16_t)(d3 << 12) | (uint16_t)(d2 << 8) | (uint16_t)(d1 << 4) | d0);
}

static uint32_t bcd16_to_decimal(uint16_t b)
{
    uint32_t d3 = (uint32_t)((b >> 12) & 0xFu);
    uint32_t d2 = (uint32_t)((b >> 8) & 0xFu);
    uint32_t d1 = (uint32_t)((b >> 4) & 0xFu);
    uint32_t d0 = (uint32_t)(b & 0xFu);
    return d3 * 1000u + d2 * 100u + d1 * 10u + d0;
}

/* Encodes a decimal-scale value (ce or a latch snapshot) into the 16-bit wire representation, BCD-packed if
 * the channel is in BCD mode. value == the channel's cycle max encodes as 0 (see pit.h: that is exactly the
 * value held right after loading a divisor-0/max count, before the first decrement). */
static uint16_t pit_encode(const pit_channel_t *c, uint32_t value)
{
    if (c->bcd) {
        if (value >= PIT_MAX_BCD)
            value = 0u;
        return decimal_to_bcd16(value);
    }
    return (uint16_t)value; /* PIT_MAX_BINARY (65536) truncates to 0 automatically */
}

static uint32_t pit_decode(const pit_channel_t *c, uint16_t wire)
{
    return c->bcd ? bcd16_to_decimal(wire) : (uint32_t)wire;
}

static void pit_reset_channel(pit_channel_t *c)
{
    c->mode = 0u;
    c->bcd = false;
    c->access = PIT_ACCESS_LOHI;
    c->reload = PIT_MAX_BINARY;
    c->active_reload = PIT_MAX_BINARY;
    c->ce = 0u;
    c->gate = true; /* see pit.h: channels 0/1 have no external gate, channel 2's gate is the caller's job */
    c->out = false; /* arbitrary until a real control word is written (mode 0's write-time default) */
    c->loaded = false;
    c->load_pending = false;
    c->armed = false;
    c->halted_for_write = false;
    c->write_half = PIT_RW_LO;
    c->write_lo_byte = 0u;
    c->read_half = PIT_RW_LO;
    c->read_snapshot = 0u;
    c->latched = false;
    c->latch_value = 0u;
    c->count_written = false;
}

void pit_init(pit_t *t)
{
    for (unsigned i = 0; i < PIT_CHANNELS; i++)
        pit_reset_channel(&t->ch[i]);
}

DEV_HOT static void pit_latch(pit_channel_t *c)
{
    if (c->latched)
        return; /* an unread latch is not replaced, see pit.h */
    c->latched = true;
    c->latch_value = c->ce;
    c->read_half = PIT_RW_LO;
}

static void pit_write_control(pit_channel_t *c, uint8_t v)
{
    pit_access_t rw = (pit_access_t)((v >> 4) & 0x03u);
    if (rw == PIT_ACCESS_LATCH) {
        pit_latch(c);
        return;
    }
    c->access = rw;
    c->mode = (uint8_t)((v >> 1) & 0x07u);
    if (c->mode >= 6u)
        c->mode = (uint8_t)(c->mode & 0x03u); /* modes 6/7 alias 2/3 (bit 2 ignored), per the datasheet */
    c->bcd = (v & 0x01u) != 0u;
    c->write_half = PIT_RW_LO;
    c->read_half = PIT_RW_LO;
    c->latched = false; /* reprogramming moots any pending latch */
    c->loaded = false;
    c->load_pending = false;
    c->armed = false;
    c->halted_for_write = false;
    c->count_written = false; /* pit_reload waits for a new count */
    c->out = (c->mode == 0u) ? false : true; /* mode 0: low immediately; others: idle high, see pit.h */
}

/* A full count is now known (both bytes of a lo/hi pair, or a single lo-only/hi-only byte). Updates `reload`
 * unconditionally and decides whether this restarts the channel - see pit.h on count writes: modes 0/4 always
 * restart; modes 2/3 only restart the first time since the last control word (nothing counting yet); modes 1/5
 * never load from a write, only from a gate trigger. */
DEV_HOT static void pit_apply_written_count(pit_channel_t *c, uint16_t wire)
{
    uint32_t value = pit_decode(c, wire);
    uint32_t max = pit_cycle_max(c);
    c->reload = (value == 0u) ? max : value;
    c->count_written = true;
    if (c->mode == 1u || c->mode == 5u)
        return;
    if ((c->mode == 2u || c->mode == 3u) && c->loaded)
        return; /* already counting - reload takes effect at the next full-period wrap, not now */
    c->load_pending = true;
    if (c->mode == 0u)
        c->out = false; /* datasheet: mode 0's OUT goes low immediately on a full count write */
}

static void pit_write_data(pit_channel_t *c, uint8_t v)
{
    if (c->access == PIT_ACCESS_LO) {
        pit_apply_written_count(c, v);
    } else if (c->access == PIT_ACCESS_HI) {
        pit_apply_written_count(c, (uint16_t)((uint16_t)v << 8));
    } else if (c->access == PIT_ACCESS_LOHI) {
        if (c->write_half == PIT_RW_LO) {
            c->write_lo_byte = v;
            c->write_half = PIT_RW_HI;
            /* The datasheet only stops counting on the first byte in mode 0 ("the first
             * byte... loads on the next CLK, counting stops until the second byte"); modes 1-5 explicitly do
             * NOT stop counting on the first byte alone (mode 4's datasheet wording: "writing the first byte
             * has no effect on counting") - an earlier version wrongly applied the halt to every mode. */
            if (c->mode == 0u) {
                c->halted_for_write = true;
                c->out = false; /* mode 0: OUT also goes low immediately on the first byte, not just the second */
            }
        } else {
            uint16_t wire = (uint16_t)(((uint16_t)v << 8) | c->write_lo_byte);
            c->halted_for_write = false;
            pit_apply_written_count(c, wire);
            c->write_half = PIT_RW_LO;
        }
    }
    /* PIT_ACCESS_LATCH is never the stored access mode (pit_write_control() only stores LO/HI/LOHI) */
}

DEV_HOT void pit_write(pit_t *t, uint8_t port_lsb, uint8_t v)
{
    if (port_lsb == 3u) {
        unsigned sc = (unsigned)((v >> 6) & 0x03u);
        if (sc == 3u)
            return; /* 8254 read-back command: not applicable to an 8253, ignored (resolved point) */
        pit_write_control(&t->ch[sc], v);
        return;
    }
    if (port_lsb < PIT_CHANNELS)
        pit_write_data(&t->ch[port_lsb], v);
}

DEV_HOT static uint8_t pit_read_data(pit_channel_t *c)
{
    if (c->access == PIT_ACCESS_LO) {
        uint32_t value = c->latched ? c->latch_value : c->ce;
        c->latched = false;
        return (uint8_t)pit_encode(c, value);
    }
    if (c->access == PIT_ACCESS_HI) {
        uint32_t value = c->latched ? c->latch_value : c->ce;
        c->latched = false;
        return (uint8_t)(pit_encode(c, value) >> 8);
    }
    if (c->access == PIT_ACCESS_LOHI) {
        if (c->read_half == PIT_RW_LO) {
            /* Snapshot now (latched or live): both bytes of this pair always describe the same count. This
             * deviates from a real 8253, where an unlatched (live) lo/hi pair can be read inconsistently if the
             * counter changes between the two byte reads - documented benign deviation. */
            c->read_snapshot = c->latched ? c->latch_value : c->ce;
            c->read_half = PIT_RW_HI;
            return (uint8_t)pit_encode(c, c->read_snapshot);
        }
        c->read_half = PIT_RW_LO;
        c->latched = false;
        return (uint8_t)(pit_encode(c, c->read_snapshot) >> 8);
    }
    return 0xFFu; /* PIT_ACCESS_LATCH is never the stored access mode, see pit_write_data() */
}

DEV_HOT uint8_t pit_read(pit_t *t, uint8_t port_lsb)
{
    if (port_lsb < PIT_CHANNELS)
        return pit_read_data(&t->ch[port_lsb]);
    return 0xFFu; /* control port (43h): write-only on an 8253, see pit.h */
}

void pit_set_gate(pit_t *t, unsigned ch, bool gate)
{
    if (ch >= PIT_CHANNELS)
        return;
    pit_channel_t *c = &t->ch[ch];
    bool prev = c->gate;
    c->gate = gate;
    if (!gate && prev && (c->mode == 2u || c->mode == 3u))
        c->out = true; /* forced high immediately, not deferred to the next pit_advance() */
    if (gate && !prev) {
        /* rising edge: modes 1/5 (re)trigger, modes 2/3 resync - all load on the next tick, see pit.h */
        if (c->mode == 1u || c->mode == 2u || c->mode == 3u || c->mode == 5u)
            c->load_pending = true;
    }
}

/* Resolves a pending load (write- or gate-triggered): ce takes the current reload value, and the mode-specific
 * "freshly loaded" OUT/armed state is set up. This is the one place both pit_channel_advance() and
 * pit_ticks_to_next_edge() apply the one-tick load delay (pit.h). */
DEV_HOT static void pit_load_now(pit_channel_t *c)
{
    c->ce = c->reload;
    c->loaded = true;
    c->load_pending = false;
    c->active_reload = c->reload;
    if (c->mode == 1u) {
        c->out = false; /* one-shot pulse starts low immediately on the trigger's load tick */
    } else if (c->mode == 2u) {
        c->out = (c->ce != 1u);
    } else if (c->mode == 3u) {
        uint32_t half_high = (c->active_reload + 1u) / 2u;
        c->out = (0u < half_high); /* pos = active_reload - ce = 0 right after loading */
    } else if (c->mode == 4u || c->mode == 5u) {
        c->armed = true; /* one strobe is now due, see pit.h's strobe note */
        /* A count write (mode 4) or retrigger (mode 5) that lands during an in-progress low
         * pulse must end that pulse right here (OUT back to true for exactly one tick before the new strobe,
         * matching the datasheet's "OUT returns high after one clock, strobes again N+1 clocks after the
         * write/trigger") - without this, OUT stayed low through the load and the old and new pulses merged. */
        c->out = true;
    }
    /* mode 0: OUT was already set at write time, nothing more to do here */
    if ((c->mode == 2u || c->mode == 3u) && !c->gate)
        c->out = true; /* gate low overrides even a just-resolved load, see pit.h */
}

/* Closed-form (O(1)) advance for modes 0/1: OUT starts false, goes true (and stays true - sticky) exactly
 * `ce` ticks after the channel was loaded, then ce free-runs (wraps modulo the cycle max) forever with no
 * further OUT change, until reprogrammed/retriggered. */
DEV_HOT static void pit_advance_mode01(pit_channel_t *c, uint32_t n)
{
    uint32_t max = pit_cycle_max(c);
    if (c->ce != 0u && n < c->ce) {
        c->ce -= n;
        return;
    }
    uint32_t k = (c->ce != 0u) ? (n - c->ce) : n; /* ticks spent free-running past terminal count */
    c->out = true;
    c->ce = (k == 0u) ? 0u : (max - 1u - ((k - 1u) % max));
}

/* Closed-form rate generator: OUT is low for exactly the one tick where ce == 1, high otherwise; ce cycles
 * reload, reload-1, ..., 1, reload, ... with period `reload` ("reload" here is always the *current* value of
 * c->reload, so a write that arrives while already counting only affects the cycle starting at the next wrap). */
DEV_HOT static void pit_advance_mode2(pit_channel_t *c, uint32_t n)
{
    if (n < c->ce) {
        c->ce -= n;
        c->out = (c->ce != 1u);
        return;
    }
    uint32_t k = n - c->ce;
    uint32_t reload = c->reload;
    c->ce = reload - (k % reload);
    c->out = (c->ce != 1u);
}

/* Closed-form square wave: same ce trajectory as mode 2 (so a count write only affects the cycle starting at
 * the next full-period wrap - the pit.h-documented full-period simplification of the datasheet's half-cycle
 * wording); OUT is high while pos = active_reload - ce < half_high, low otherwise. active_reload only refreshes
 * from `reload` at the wrap (not mid-cycle), so the *current* cycle's timing is never disturbed by a write that
 * arrives mid-cycle. */
DEV_HOT static void pit_advance_mode3(pit_channel_t *c, uint32_t n)
{
    if (n < c->ce) {
        c->ce -= n;
        uint32_t half_high = (c->active_reload + 1u) / 2u;
        uint32_t pos = c->active_reload - c->ce;
        c->out = (pos < half_high);
        return;
    }
    uint32_t k = n - c->ce;
    uint32_t reload = c->reload;
    c->ce = reload - (k % reload);
    c->active_reload = reload; /* the wrap: a pending write takes effect here */
    uint32_t half_high = (c->active_reload + 1u) / 2u;
    uint32_t pos = c->active_reload - c->ce;
    c->out = (pos < half_high);
}

/* Closed-form single strobe: while armed, ce counts down to the pulse tick (ce == 0, OUT false); the
 * tick right after that recovers OUT to true and disarms permanently (until reprogrammed/retriggered) - no
 * further state change for any n, however large. */
DEV_HOT static void pit_advance_mode45(pit_channel_t *c, uint32_t n)
{
    if (!c->armed)
        return;
    if (n < c->ce) {
        c->ce -= n;
        return;
    }
    if (n == c->ce) {
        c->ce = 0u;
        c->out = false; /* the single low pulse */
        return;
    }
    c->ce = 0u;
    c->out = true;
    c->armed = false; /* strobed once: done until reprogrammed/retriggered */
}

DEV_HOT static void pit_channel_advance(pit_channel_t *c, uint32_t n)
{
    if (n == 0u || c->halted_for_write)
        return;

    uint32_t remaining = n;
    if (c->load_pending) {
        pit_load_now(c);
        remaining -= 1u;
        if (remaining == 0u)
            return;
    }
    if (!c->loaded)
        return;

    if ((c->mode == 2u || c->mode == 3u) && !c->gate) {
        c->out = true;
        return;
    }
    if ((c->mode == 0u || c->mode == 4u) && !c->gate)
        return;
    /* modes 1, 5: gate level is irrelevant once triggered - fall through and keep counting */

    switch (c->mode) {
    case 0:
    case 1:
        pit_advance_mode01(c, remaining);
        break;
    case 2:
        pit_advance_mode2(c, remaining);
        break;
    case 3:
        pit_advance_mode3(c, remaining);
        break;
    case 4:
    case 5:
        pit_advance_mode45(c, remaining);
        break;
    default:
        break;
    }
}

DEV_HOT void pit_advance(pit_t *t, uint32_t pit_ticks)
{
    for (unsigned ch = 0; ch < PIT_CHANNELS; ch++)
        pit_channel_advance(&t->ch[ch], pit_ticks);
}

DEV_HOT bool pit_out(const pit_t *t, unsigned ch)
{
    return (ch < PIT_CHANNELS) ? t->ch[ch].out : false;
}

DEV_HOT uint32_t pit_ticks_to_next_edge(const pit_t *t, unsigned ch)
{
    if (ch >= PIT_CHANNELS)
        return UINT32_MAX;

    pit_channel_t c = t->ch[ch]; /* scratch copy: this function never mutates the real channel */
    if (c.halted_for_write)
        return UINT32_MAX;

    uint32_t offset = 0u;
    if (c.load_pending) {
        bool out_before = c.out;
        pit_load_now(&c);
        offset = 1u;
        if (c.out != out_before)
            return offset; /* the load tick itself was the edge (e.g. mode 1's idle-high -> trigger-low) */
    }

    if (!c.loaded)
        return UINT32_MAX;
    if ((c.mode == 2u || c.mode == 3u) && !c.gate)
        return UINT32_MAX; /* forced high and frozen until the next gate edge, see pit.h */
    if ((c.mode == 0u || c.mode == 4u) && !c.gate)
        return UINT32_MAX; /* paused in place until the next gate edge */

    uint32_t ticks;
    switch (c.mode) {
    case 0:
    case 1:
        /* Sticky: once OUT is true, it never flips again on its own (even though ce keeps changing as it
         * free-runs past terminal count - found by the randomized cross-check below:
         * an earlier version checked `ce == 0` here, which is only true at the exact tick terminal count is
         * reached, not for every later free-running tick). */
        if (c.out)
            return UINT32_MAX;
        ticks = c.ce;
        break;
    case 2:
        /* Count 1 is an illegal/degenerate divisor on a real 8253 (minimum useful count is
         * 2); here it makes ce stick at 1 forever (every wrap reproduces reload == 1), so OUT is permanently
         * low and no edge is ever coming - reporting "1" here (as an earlier version did) would make the
         * machine re-query (and the SRAM/PSRAM bus re-sync) every single PIT tick for as long as a program
         * (e.g. one muting the speaker with a tiny channel 2 count) leaves the count at 1. */
        if (c.ce == 1u && c.reload == 1u)
            return UINT32_MAX;
        ticks = (c.ce == 1u) ? 1u : (c.ce - 1u);
        break;
    case 3: {
        /* out=true: ticks until pos reaches half_high (the high->low transition). out=false: ticks until the
         * full-period wrap (pos resets to 0, the low->high transition) - that wrap is triggered by advancing
         * exactly `ce` ticks (see pit_advance_mode3(): n == c->ce is the first n that takes the wrap branch),
         * NOT ce - 1 (that would only be "ticks until ce reaches 1", a different, mode-2-specific quantity -
         * an earlier version of this formula wrongly reused mode 2's ce==1 shape here).
         * The same degenerate count-1 case as mode 2 - active_reload == 1 means OUT is
         * permanently high (pos == 0 < half_high == 1 always), out == false is unreachable in that state. */
        uint32_t half_high = (c.active_reload + 1u) / 2u;
        uint32_t pos = c.active_reload - c.ce;
        if (c.out) {
            if (c.active_reload == 1u) {
                /* An earlier version of this check
                 * (plain "active_reload == 1u -> UINT32_MAX") was too wide - it also fired right after a
                 * count-only rewrite (no control word) away from the degenerate count 1, which is exactly
                 * the count-rewrite case where `reload` already holds the new value but `active_reload` only catches up
                 * at the next wrap. In that case an edge IS still coming: the wrap happens in `ce` ticks
                 * (ce == 1 in the stuck state), then the new cycle's high half lasts (reload + 1) / 2 ticks
                 * before its own high->low transition. Only report "no edge" if the rewrite never happened
                 * (reload is still 1 too, so the wrap would just reproduce the same stuck state). */
                if (c.reload == 1u)
                    return UINT32_MAX;
                ticks = c.ce + (c.reload + 1u) / 2u;
            } else {
                ticks = half_high - pos;
            }
        } else {
            ticks = c.ce;
        }
        break;
    }
    case 4:
    case 5:
        if (!c.armed)
            return UINT32_MAX; /* already strobed once, see pit.h's strobe note */
        ticks = (c.ce == 0u) ? 1u : c.ce;
        break;
    default:
        return UINT32_MAX;
    }
    return offset + ticks;
}

uint8_t pit_mode(const pit_t *t, unsigned ch)
{
    return (ch < PIT_CHANNELS) ? t->ch[ch].mode : 0u;
}

uint32_t pit_reload(const pit_t *t, unsigned ch)
{
    if (ch >= PIT_CHANNELS || !t->ch[ch].count_written)
        return 0u;
    return t->ch[ch].reload;
}
