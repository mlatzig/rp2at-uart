/* pit.h - 8253 Programmable Interval Timer, three independent channels. Host-testable C11, no globals: all state
 * lives in the caller's pit_t. Channel 0 drives IRQ0 in the PC (wiring is the caller's job, via
 * pic_set_irq(pit_out(..,0)) after every pit_advance()); channel 1 is unused on the motherboard; channel 2's gate
 * comes from port 61h bit 0 and its output goes to port 61h bit 5 on the AT (also the caller's job - this module only
 * implements the chip).
 *
 * This is an 8253, not an 8254: there is no read-back command. A control word with D7:D6 = 11 (which would
 * select the read-back command on an 8254) is simply ignored by pit_write() (documented resolved point).
 *
 * Internal counting model (documented simplification, all modes): every channel decrements a plain counting
 * element (ce), stored as a decimal integer (0..65535 in binary mode, 0..9999 in BCD mode - never the packed
 * BCD nibble encoding internally; packing/unpacking only happens at the 8-bit port boundary in pit_write()/
 * pit_read()). This is exact for every mode's OUTPUT waveform. It is also exact for the value a LATCH command
 * captures in every mode EXCEPT mode 3: the real 8253 counts mode 3 down by 2 per clock internally (a hardware
 * trick to approximate a square wave with a single down-counter), so a latched read-back during mode 3 only
 * ever shows even values (odd N: N-1, N-3, ...) on real silicon, never the odd intermediate values this model
 * can report. OUT timing (what matters for IRQ0/speaker scheduling) is unaffected either way.
 *
 * Loading a count (resolved point): a full count written to a channel takes effect - the counting element is
 * loaded - on the NEXT PIT input clock after the write, regardless of mode. Equivalently, the moment a full
 * count is written, the next PIT input clock performs the load before doing anything else for that channel.
 * For modes 0 and 4 a count write always (re)schedules this load, restarting the channel immediately (datasheet:
 * these are the two modes where a mid-count rewrite restarts counting). For modes 2 and 3, a count write only
 * schedules an immediate load the *first* time after a control word (there is nothing counting yet, so it has
 * to start somehow); once the channel is already counting, a further count write only updates the value used at
 * the *next* full-period reload - an earlier version restarted
 * modes 2/3 on every write, which would corrupt a channel 0/IRQ0 timer or channel 2/speaker tone re-armed from
 * its own handler without a control word. Mode 3's "end of the current half-cycle" datasheet wording (the new
 * count could in principle take effect at the *next* OUT transition, not only the next full wrap) is simplified
 * here to full-period granularity, the same point mode 2 uses - documented simplification, acceptable because
 * nothing in the BIOS reprograms channel 0/2 mid-period more than once per IRQ0 tick, and this is still enough to
 * fix the actual bug (an immediate restart). For modes 1 and 5 a count write only updates the value used by the
 * NEXT gate trigger (these modes only ever load from a trigger, never directly from a write) - a gate 0->1 edge
 * schedules the load there, same one-tick delay. Modes 2 and 3 also (re)schedule a load on every gate 0->1 edge
 * (resync), per the datasheet's Gate Pin Operations table.
 * Open item (speaker): the full-period simplification above means a
 * count-only rewrite in mode 3 can take effect up to one old period late instead of up to half a period late
 * (a control-word-based rewrite is unaffected - it always takes the `loaded = false` branch and loads on the
 * next tick, matching real hardware exactly). At the BIOS timer rate that is a one-off, non-accumulating delay
 * of at most ~55 ms; harmless. Revisit if a PC speaker user drives channel 2 with fast count-only rewrites in mode 3
 * (e.g. a PWM/"RealSound"-style sample player) where the delay could be audible - mode 0-based tone generation, the
 * more common approach, is unaffected since mode 0 always restarts on a write. The speaker reads pit_reload (the
 * count just written), so its tone changes at once; only OUT2 keeps the full-period simplification.
 *
 * Writing the low byte of a lo/hi (two-byte) count: in mode 0 ONLY, this pauses counting immediately and also
 * drives OUT low right away (datasheet: "the first byte stops the old count and pulls OUT low; the second byte
 * loads on the next CLK") - ce is simply frozen meanwhile, not reset, and the usual mode-0 restart-on-write rule
 * applies once the second byte arrives. In every other mode, the datasheet is explicit that the first byte has
 * no effect on counting (mode 4's wording verbatim: "writing the first byte has no effect on counting"; modes
 * 1/2/3/5 are the same - a new count silently takes effect, or waits for the next trigger/wrap, only once BOTH
 * bytes have arrived, same as before) - counting, and any currently in-progress pulse/cycle, continues
 * completely undisturbed by the first byte alone. An earlier version wrongly applied the halt
 * to every mode; but modes 1-5's write-triggered load is a one-shot/no-
 * restart-while-counting path, which the all-modes halt silently broke again (a count-only rewrite in modes
 * 2/3 froze the counter between the two OUT instructions, reintroducing a smaller version of the drift above).
 *
 * Modes 4 and 5 (software/hardware triggered strobe) pulse OUT low for exactly one tick once, per write
 * (mode 4) or per trigger (mode 5), then latch OUT high and do nothing further - including on every later wrap
 * of the free-running counter - until reprogrammed or retriggered. Strobe note: an earlier version let ce
 * keep wrapping after the strobe and pulsed OUT low again every time it wrapped back through 0 (every 65536
 * ticks in binary mode), which would raise a phantom IRQ0 if channel 0 ever used mode 4/5. `armed` (false
 * outside modes 4/5) tracks this: true from the load until the recovery tick right after the single pulse.
 * A write (mode 4) or retrigger (mode 5) that lands *during* the single low-pulse tick now
 * ends that pulse immediately (OUT back to true for the load tick), then strobes again `reload + 1` ticks
 * after the write/trigger - matching the datasheet ("OUT returns high after one clock [and] will not strobe
 * again until... reprogrammed"); an earlier version left OUT low straight through such a load, so
 * the old and new pulses merged into one over-long low period.
 *
 * Gate Pin Operations (datasheet table, reproduced because it drives pit_set_gate()):
 *   mode 0, 4: low disables counting, high enables it (pause/resume in place, no reload on the edge).
 *   mode 1, 5: a rising edge initiates counting (load + start); the level is otherwise irrelevant - once
 *              triggered, counting proceeds regardless of gate level until retriggered.
 *   mode 2, 3: low disables counting AND forces OUT high *immediately* (an earlier version
 *              only applied this on the next pit_advance() tick, one PIT tick later than the datasheet's
 *              "immediately" - pit_set_gate() now sets it synchronously); a rising edge reloads the counter and
 *              (re)starts it; high (level, no edge) just enables counting to proceed.
 * pit_init() sets every channel's gate to true (enabled): channels 0 and 1 have no external gate control on
 * the PC (hardwired), so a caller normally never calls pit_set_gate() for them; channel 2's gate is driven by
 * port 61h bit 0 as above.
 *
 * Divisor 0 means the maximum count: 65536 in binary mode, 10000 in BCD mode (checked against the resolved
 * point's example: mode 3, divisor 0, at the nominal PIT clock 1.193182 MHz gives a 65536-tick period, i.e.
 * 1193182 / 65536 = 18.2065 Hz).
 *
 * Count 1 in modes 2/3: illegal/degenerate on a real 8253 (the documented minimum is 2),
 * but reachable here (nothing rejects it) and left stuck: ce (and, for mode 3, active_reload) locks at 1,
 * with OUT permanently low (mode 2) or permanently high (mode 3) - until the count is rewritten. (The mode 3 check
 * used to treat "stuck at 1" as permanent regardless of a later count-only rewrite - see
 * pit_ticks_to_next_edge()'s mode 3 case for how a rewrite away from count 1 is detected via `reload != 1`
 * even while `active_reload` is still 1, and the resulting edge computed instead of reporting none.)
 * pit_ticks_to_next_edge() returns UINT32_MAX only while genuinely stuck (not a finite tick count that would
 * never actually arrive) specifically so a caller slicing by it (e.g. machine_run()) does not busy-wake every
 * single PIT tick for as long as a program leaves a channel at count 1 (e.g. muting the speaker on channel 2
 * with a tiny count instead of clearing the port 61h gate bit).
 *
 * pit_advance() and pit_ticks_to_next_edge() are closed-form (O(1) per channel, independent of the number of
 * ticks or the size of the count) - the previous tick-by-tick
 * dry run measured 28.9-210 us per pit_ticks_to_next_edge() call on the host, and estimated 2-18 ms on a Cortex-M0+
 * against a ~210 us machine_run() slice (slices of at most 1000 CPU cycles = ~250 PIT ticks) -
 * clearly unusable once the machine calls this every slice. The reference (tick-by-tick) model this was
 * verified against before the rewrite now lives only in test/unit/test_pit.c (ref_pit_advance()/
 * ref_pit_ticks_to_next_edge()), exercised by a randomized cross-check test comparing it against this file's
 * closed form over many random (mode, count, gate, advance-size) sequences.
 */
#ifndef RP2ATU_PIT_H
#define RP2ATU_PIT_H

#include <stdbool.h>
#include <stdint.h>

#define PIT_CHANNELS 3u

typedef enum {
    PIT_ACCESS_LATCH = 0, /* control word RW field 00: not a persistent access mode, handled at write time */
    PIT_ACCESS_LO = 1,
    PIT_ACCESS_HI = 2,
    PIT_ACCESS_LOHI = 3,
} pit_access_t;

/* Which half of a two-byte (lo/hi) transfer is next, for PIT_ACCESS_LOHI. Unused (stays PIT_RW_LO) for the
 * single-byte access modes. */
typedef enum {
    PIT_RW_LO = 0,
    PIT_RW_HI = 1,
} pit_rw_half_t;

typedef struct {
    uint8_t mode;              /* 0..5 (control word bits 3:1); bit 2 aliases 6->2 and 7->3, folded in at write */
    bool bcd;                   /* control word bit 0 */
    pit_access_t access;         /* control word bits 5:4, persists until the next control word */
    uint32_t reload;              /* most recently written count: 1..65536 (binary) or 1..10000 (bcd); 0 is
                                    * never stored here - a written 0 is substituted with the mode's maximum.
                                    * This is the value the *next* load/wrap will use (immediately for modes
                                    * 0/1/4/5, or at the end of the current period for modes 2/3 already
                                    * counting - see pit.h). */
    uint32_t active_reload;        /* mode 3 only: the reload value governing the *current* period's OUT
                                     * timing (half_high = (active_reload + 1) / 2), refreshed from `reload`
                                     * only at a full-period wrap - see pit.h's "Loading a count" note. Unused by
                                     * other modes. */
    uint32_t ce;                    /* live counting element, same decimal scale as reload; see pit.h top
                                      * comment. For modes 4/5 once `armed` is false, ce is stale/meaningless. */
    bool gate;                       /* current gate input level */
    bool out;                         /* current OUT level */
    bool loaded;                       /* ce holds a value actually being counted (false: idle, OUT at its
                                         * mode default, ce meaningless) */
    bool load_pending;                  /* a write (modes 0/2/3/4, see pit.h) or gate edge (modes 1/2/3/5) is
                                          * due to load ce on the next PIT input clock */
    bool armed;                          /* modes 4/5 only: true from the load until the single strobe's
                                           * recovery tick; false means "already strobed, do nothing more until
                                           * reprogrammed/retriggered" - see pit.h's strobe note */
    bool halted_for_write;                /* mode 0 only: the low byte of a lo/hi count was
                                            * written and the matching high byte has not arrived yet; counting
                                            * is paused, ce frozen. Always false outside mode 0 - see pit.h's
                                            * note on the first byte of a lo/hi count */

    pit_rw_half_t write_half;           /* next half of a LOHI control-word write */
    uint8_t write_lo_byte;              /* staged low byte while waiting for the high byte (LOHI write) */

    pit_rw_half_t read_half;             /* next half of a LOHI read (latched or live, see pit.c) */
    uint32_t read_snapshot;               /* value (decimal scale) captured on the first byte of a LOHI read, so
                                            * both bytes of that pair always describe the same count - see pit.h
                                            * top comment on latching */

    bool latched;                          /* a latch command's value is pending, not yet fully read */
    uint32_t latch_value;                   /* value captured by the latch command (decimal scale) */
    bool count_written;                      /* a complete count was written since the last control word
                                              * (pit_reload; bookkeeping only, counting never reads it) */
} pit_channel_t;

typedef struct pit {
    pit_channel_t ch[PIT_CHANNELS];
} pit_t;

void pit_init(pit_t *t);

/* port_lsb: 0..2 = channel data port (40h/41h/42h), 3 = control port (43h). */
void pit_write(pit_t *t, uint8_t port_lsb, uint8_t v);

/* port_lsb: 0..2 = channel data port read (counter or latch value, per the channel's access mode). port_lsb 3
 * (43h) is write-only on a real 8253 (no readback path); reading it here returns 0xFFu, matching the "unknown
 * port reads FFh" convention used elsewhere in this project. */
uint8_t pit_read(pit_t *t, uint8_t port_lsb);

/* ch: 0..2. See pit.h's "Gate Pin Operations" table above for the effect of a level vs. an edge (mode 2/3's
 * low-forces-OUT-high-immediately is applied synchronously here, not deferred to pit_advance()). ch >= 3 is
 * silently ignored. */
void pit_set_gate(pit_t *t, unsigned ch, bool gate);

/* Advances every channel by pit_ticks PIT input clocks (CPU clock / 4 nominally); gate levels
 * are taken as constant for the whole call (set them via pit_set_gate() before calling, as needed). Closed-form,
 * O(1) per channel regardless of pit_ticks or the channel's count - see pit.h's closed-form note. */
void pit_advance(pit_t *t, uint32_t pit_ticks);

/* ch: 0..2; ch >= 3 returns false (documented: callers are expected to only use 0..2). */
bool pit_out(const pit_t *t, unsigned ch);

/* PIT input clocks until pit_out(t, ch) would next change, or UINT32_MAX if no change is currently scheduled
 * (e.g. an un-armed mode 1/5 channel, a mode 4/5 channel that already strobed once, or a paused mode 0/2/3/4
 * channel). Closed-form, O(1) - see pit.h's closed-form note. ch >= 3 returns UINT32_MAX. */
uint32_t pit_ticks_to_next_edge(const pit_t *t, unsigned ch);

/* For the speaker: channel ch's mode 0..5 as programmed by its last control word (0 after pit_init; 6/7 are stored as
 * 2/3). ch >= 3: 0. Read only. */
uint8_t pit_mode(const pit_t *t, unsigned ch);

/* For the speaker: channel ch's count - the most recently written complete count as a value (1..65536 binary, 1..10000
 * BCD; a written 0 is the maximum), which modes 2/3 already counting take over only at their next period - or 0 while
 * no complete count has been written since the last control word (also after pit_init; a gate edge alone does not
 * count). ch >= 3: 0. Read only: no effect on counting. */
uint32_t pit_reload(const pit_t *t, unsigned ch);

#endif
