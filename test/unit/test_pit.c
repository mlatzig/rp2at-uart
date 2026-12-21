/* test/unit/test_pit.c - 8253 PIT (rp2atu/pit.h) unit tests.
 *
 * Control word byte layout used throughout (datasheet): bits 7:6 = channel, bits 5:4 = access (00 latch, 01 lo,
 * 10 hi, 11 lo/hi), bits 3:1 = mode, bit 0 = BCD. All dedicated (non-randomized) tests use channel 0 via the
 * CTRL() macro below; the randomized tests use CTRLC() with a randomly chosen channel.
 */
#include <stdint.h>

#include "rp2atu/pit.h"
#include "test_suites.h"
#include "unity.h"

#define CTRL(mode, access, bcd) (uint8_t)((0u << 6) | ((access) << 4) | ((mode) << 1) | (bcd))
/* CTRL() always targets channel 0, which is fine for the dedicated channel-0 tests above but
 * was also used (wrongly) for the randomized tests below, where counts/gates/comparisons go to a randomly
 * chosen channel - that left channels 1/2 stuck in their reset-state mode 0 for
 * about two thirds of the randomized runs, which is why a mode-3-only bug slipped through for so long. */
#define CTRLC(ch, mode, access, bcd) (uint8_t)(((ch) << 6) | ((access) << 4) | ((mode) << 1) | (bcd))

static void write_count16(pit_t *t, uint8_t lo, uint8_t hi)
{
    pit_write(t, 0, lo);
    pit_write(t, 0, hi);
}

/* ---- mode 0: interrupt on terminal count ---- */

static void test_pit_mode0_basic_terminal_count(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(0, 3, 0)); /* lo/hi, binary */
    TEST_ASSERT_FALSE(pit_out(&t, 0)); /* datasheet: OUT low immediately after the control word */

    pit_write(&t, 0, 3); /* lo byte only: count not complete yet */
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, pit_ticks_to_next_edge(&t, 0));

    pit_write(&t, 0, 0); /* hi byte completes the count (3) */
    TEST_ASSERT_FALSE(pit_out(&t, 0)); /* datasheet: a full count write forces OUT low immediately too */
    TEST_ASSERT_EQUAL_UINT32(4, pit_ticks_to_next_edge(&t, 0)); /* reload + 1 (1 load tick + 3 decrements) */

    pit_advance(&t, 4);
    TEST_ASSERT_TRUE(pit_out(&t, 0));
    pit_advance(&t, 10); /* one-shot: stays high */
    TEST_ASSERT_TRUE(pit_out(&t, 0));
}

static void test_pit_mode0_gate_pauses_in_place(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(0, 3, 0));
    write_count16(&t, 5, 0);

    pit_advance(&t, 2); /* 1 load tick + 1 decrement: ce == 4 */
    TEST_ASSERT_FALSE(pit_out(&t, 0));
    pit_set_gate(&t, 0, false);
    pit_advance(&t, 10); /* paused: no change however many ticks pass */
    TEST_ASSERT_FALSE(pit_out(&t, 0));
    pit_set_gate(&t, 0, true); /* mode 0: resumes from where it left off, no reload on the edge */
    pit_advance(&t, 4); /* 4 remaining decrements: 4 -> 3 -> 2 -> 1 -> 0 */
    TEST_ASSERT_TRUE(pit_out(&t, 0));
}

static void test_pit_mode0_new_count_write_resets_out_immediately(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(0, 3, 0));
    write_count16(&t, 2, 0);
    pit_advance(&t, 3); /* reaches terminal count (2 + 1) */
    TEST_ASSERT_TRUE(pit_out(&t, 0));

    write_count16(&t, 9, 0); /* new count, even though the old one already finished */
    TEST_ASSERT_FALSE(pit_out(&t, 0)); /* reset immediately, before any further tick */
    TEST_ASSERT_EQUAL_UINT32(10, pit_ticks_to_next_edge(&t, 0));
}

static void test_pit_mode0_divisor_zero_is_max_count(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(0, 3, 0));
    write_count16(&t, 0, 0); /* divisor 0 -> 65536, see pit.h */
    TEST_ASSERT_EQUAL_UINT32(65537u, pit_ticks_to_next_edge(&t, 0));
}

/* ---- mode 1: hardware-retriggerable one-shot ---- */

static void test_pit_mode1_triggered_by_gate_edge(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(1, 3, 0));
    write_count16(&t, 3, 0); /* a count write alone never loads mode 1/5, see pit.h */

    TEST_ASSERT_TRUE(pit_out(&t, 0)); /* idle high, not yet triggered */
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, pit_ticks_to_next_edge(&t, 0));

    pit_set_gate(&t, 0, false);
    pit_set_gate(&t, 0, true); /* 0->1 edge: trigger */
    TEST_ASSERT_EQUAL_UINT32(1, pit_ticks_to_next_edge(&t, 0)); /* OUT drops on the load tick */
    pit_advance(&t, 1);
    TEST_ASSERT_FALSE(pit_out(&t, 0));
    TEST_ASSERT_EQUAL_UINT32(3, pit_ticks_to_next_edge(&t, 0)); /* reload decrements */
    pit_advance(&t, 3);
    TEST_ASSERT_TRUE(pit_out(&t, 0));
    pit_advance(&t, 20); /* sticky: stays high until retriggered */
    TEST_ASSERT_TRUE(pit_out(&t, 0));
}

static void test_pit_mode1_retrigger_mid_pulse_restarts_cycle(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(1, 3, 0));
    write_count16(&t, 4, 0);
    pit_set_gate(&t, 0, false);
    pit_set_gate(&t, 0, true);
    pit_advance(&t, 1); /* load: ce = 4 */
    pit_advance(&t, 2); /* 2 decrements: ce = 2, not yet terminal */
    TEST_ASSERT_FALSE(pit_out(&t, 0));

    pit_set_gate(&t, 0, false);
    pit_set_gate(&t, 0, true); /* retrigger mid-cycle */
    pit_advance(&t, 1); /* reload resets ce to 4 again (not continuing from 2) */
    pit_advance(&t, 3); /* only 3 of the 4 needed decrements */
    TEST_ASSERT_FALSE(pit_out(&t, 0)); /* would already be true if the old partial count had been kept */
    pit_advance(&t, 1); /* the 4th */
    TEST_ASSERT_TRUE(pit_out(&t, 0));
}

/* ---- mode 2: rate generator ---- */

static void test_pit_mode2_rate_generator_period(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(2, 3, 0));
    write_count16(&t, 4, 0);

    TEST_ASSERT_TRUE(pit_out(&t, 0)); /* idle high until the load tick lands */
    /* the first edge now falls exactly `reload` ticks after the write (not reload + 1 - the
     * phase fix also removed the extra tick the old ce-before-decrement formula introduced). */
    TEST_ASSERT_EQUAL_UINT32(4, pit_ticks_to_next_edge(&t, 0));
    pit_advance(&t, 4);
    TEST_ASSERT_FALSE(pit_out(&t, 0)); /* the one-tick low pulse */

    TEST_ASSERT_EQUAL_UINT32(1, pit_ticks_to_next_edge(&t, 0));
    pit_advance(&t, 1);
    TEST_ASSERT_TRUE(pit_out(&t, 0));
    /* The recovery tick above already consumed one decrement of the fresh cycle, so only reload - 1 ticks
     * remain to the next pulse (period between pulses is exactly reload, see pit.c). */
    TEST_ASSERT_EQUAL_UINT32(3, pit_ticks_to_next_edge(&t, 0));
    pit_advance(&t, 3);
    TEST_ASSERT_FALSE(pit_out(&t, 0));
}

static void test_pit_mode2_gate_low_forces_out_high_and_resyncs(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(2, 3, 0));
    write_count16(&t, 4, 0);
    pit_advance(&t, 4); /* reach the low pulse */
    TEST_ASSERT_FALSE(pit_out(&t, 0));

    /* gate low forces OUT high immediately (synchronously in pit_set_gate()), not merely on
     * the next pit_advance() tick - so pit_ticks_to_next_edge() must already be UINT32_MAX right away. */
    pit_set_gate(&t, 0, false);
    TEST_ASSERT_TRUE(pit_out(&t, 0));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, pit_ticks_to_next_edge(&t, 0));
    pit_advance(&t, 100); /* paused & forced high regardless of how many ticks pass */
    TEST_ASSERT_TRUE(pit_out(&t, 0));

    pit_set_gate(&t, 0, true); /* rising edge: resync - a fresh cycle, identical shape to the first one */
    TEST_ASSERT_EQUAL_UINT32(4, pit_ticks_to_next_edge(&t, 0));
    pit_advance(&t, 4);
    TEST_ASSERT_FALSE(pit_out(&t, 0));
}

static void test_pit_mode_alias_6_is_mode2(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(6, 3, 0)); /* mode field 6: bit 2 ignored -> aliases to mode 2 */
    write_count16(&t, 4, 0);
    TEST_ASSERT_TRUE(pit_out(&t, 0));
    TEST_ASSERT_EQUAL_UINT32(4, pit_ticks_to_next_edge(&t, 0));
}

/* ---- mode 3: square wave ---- */

static void test_pit_mode3_divisor_zero_period_is_18_2hz(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(3, 3, 0));
    write_count16(&t, 0, 0); /* divisor 0 -> reload 65536, period 1193182 / 65536 = 18.2065 Hz */
    pit_advance(&t, 1);      /* load */

    /* Skip past the (slightly irregular, load-adjacent) first half cycle into steady state, then measure one
     * full period as the sum of two consecutive half-periods (fall-to-rise + rise-to-fall): this is immune to
     * the load tick's one-off accounting and must equal exactly reload PIT ticks. */
    pit_advance(&t, pit_ticks_to_next_edge(&t, 0)); /* to the first fall */
    pit_advance(&t, pit_ticks_to_next_edge(&t, 0)); /* to the first rise: now in steady state */

    uint32_t half_a = pit_ticks_to_next_edge(&t, 0);
    pit_advance(&t, half_a);
    uint32_t half_b = pit_ticks_to_next_edge(&t, 0);
    TEST_ASSERT_EQUAL_UINT32(65536u, half_a + half_b);
}

static void test_pit_mode3_small_count_duty_cycle(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(3, 3, 0));
    write_count16(&t, 4, 0); /* even reload: exact 50/50 duty, high phase first */
    pit_advance(&t, 1);      /* load */

    TEST_ASSERT_TRUE(pit_out(&t, 0));
    uint32_t to_fall = pit_ticks_to_next_edge(&t, 0);
    pit_advance(&t, to_fall);
    TEST_ASSERT_FALSE(pit_out(&t, 0));
    uint32_t to_rise = pit_ticks_to_next_edge(&t, 0);
    pit_advance(&t, to_rise);
    TEST_ASSERT_TRUE(pit_out(&t, 0));
    /* Unlike modes 0/2/4, mode 3's load branch computes OUT directly from pos == 0 (no extra "load tick"
     * artifact bleeds into the ce-based math here), so to_fall + to_rise is exactly one period: reload ticks. */
    TEST_ASSERT_EQUAL_UINT32(4u, to_fall + to_rise);
    TEST_ASSERT_EQUAL_UINT32(2u, to_fall); /* even reload: exact 50/50 duty, high phase first */
    TEST_ASSERT_EQUAL_UINT32(2u, to_rise);
}

/* ---- mode 4: software-triggered strobe ---- */

static void test_pit_mode4_strobe_pulses_once_then_recovers(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(4, 3, 0));
    write_count16(&t, 3, 0);

    TEST_ASSERT_TRUE(pit_out(&t, 0)); /* idle high: unlike mode 0, a write does not force OUT immediately */
    TEST_ASSERT_EQUAL_UINT32(4, pit_ticks_to_next_edge(&t, 0)); /* reload + 1, same shape as mode 0 */
    pit_advance(&t, 4);
    TEST_ASSERT_FALSE(pit_out(&t, 0)); /* one-tick low pulse */
    pit_advance(&t, 1);
    TEST_ASSERT_TRUE(pit_out(&t, 0)); /* auto-recovers (unlike mode 0/1's sticky terminal count) */

    /* The strobe must happen exactly once, not every time the free-running counter wraps
     * back through 0 (every 65536 ticks in binary mode). The original failure case advanced 200 000
     * ticks and found 3 extra low ticks; cover comfortably more than two wraps here. */
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, pit_ticks_to_next_edge(&t, 0));
    pit_advance(&t, 200000);
    TEST_ASSERT_TRUE(pit_out(&t, 0));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, pit_ticks_to_next_edge(&t, 0));
}

static void test_pit_mode4_gate_pauses_in_place(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(4, 3, 0));
    write_count16(&t, 5, 0);
    pit_advance(&t, 2); /* load + 1 decrement */
    pit_set_gate(&t, 0, false);
    pit_advance(&t, 10);
    TEST_ASSERT_TRUE(pit_out(&t, 0)); /* never reached the pulse while paused */
    pit_set_gate(&t, 0, true);
    pit_advance(&t, 4); /* 4 remaining decrements */
    TEST_ASSERT_FALSE(pit_out(&t, 0));
}

static void test_pit_mode4_count_write_during_pulse_ends_it_after_one_tick(void)
{
    /* A count write landing during the single low-pulse tick must end that pulse after
     * exactly one tick (OUT back to true), then strobe again `reload + 1` ticks after the write - not merge
     * the old and new pulses into one over-long low period. */
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(4, 3, 0));
    write_count16(&t, 5, 0);
    pit_advance(&t, 6); /* load (1) + 5 decrements: exactly the pulse tick, ce == 0 */
    TEST_ASSERT_FALSE(pit_out(&t, 0));

    write_count16(&t, 7, 0); /* a write right in the middle of the low pulse */
    TEST_ASSERT_EQUAL_UINT32(1u, pit_ticks_to_next_edge(&t, 0)); /* ends the OLD pulse after just 1 tick */
    pit_advance(&t, 1);
    TEST_ASSERT_TRUE(pit_out(&t, 0)); /* back high: the old and new pulses did not merge */
    TEST_ASSERT_EQUAL_UINT32(7u, pit_ticks_to_next_edge(&t, 0)); /* new strobe: reload (7) ticks from here */
    pit_advance(&t, 7);
    TEST_ASSERT_FALSE(pit_out(&t, 0));
}

/* ---- mode 5: hardware-triggered strobe ---- */

static void test_pit_mode5_triggered_by_gate_edge_then_free_runs(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(5, 3, 0));
    write_count16(&t, 3, 0);

    TEST_ASSERT_TRUE(pit_out(&t, 0));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, pit_ticks_to_next_edge(&t, 0)); /* not armed yet */

    pit_set_gate(&t, 0, false);
    pit_set_gate(&t, 0, true); /* trigger */
    TEST_ASSERT_EQUAL_UINT32(4, pit_ticks_to_next_edge(&t, 0));
    pit_advance(&t, 4);
    TEST_ASSERT_FALSE(pit_out(&t, 0));
    pit_advance(&t, 1);
    TEST_ASSERT_TRUE(pit_out(&t, 0));

    /* Counting continues regardless of a gate drop afterward - only edges matter once triggered. */
    pit_set_gate(&t, 0, false);
    pit_advance(&t, 100);
    TEST_ASSERT_TRUE(pit_out(&t, 0)); /* still high: no pulse repeats without a new trigger */

    /* No further strobe ever, however many ticks pass, until retriggered. */
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, pit_ticks_to_next_edge(&t, 0));
    pit_advance(&t, 200000);
    TEST_ASSERT_TRUE(pit_out(&t, 0));

    /* Retriggering re-arms it for exactly one more strobe. */
    pit_set_gate(&t, 0, true);
    TEST_ASSERT_EQUAL_UINT32(4, pit_ticks_to_next_edge(&t, 0));
    pit_advance(&t, 4);
    TEST_ASSERT_FALSE(pit_out(&t, 0));
    pit_advance(&t, 1);
    TEST_ASSERT_TRUE(pit_out(&t, 0));
    pit_advance(&t, 200000);
    TEST_ASSERT_TRUE(pit_out(&t, 0));
}

static void test_pit_mode5_retrigger_during_pulse_ends_it_after_one_tick(void)
{
    /* Same as the mode 4 case above, but triggered by a gate edge instead of a write. */
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(5, 3, 0));
    write_count16(&t, 5, 0);
    pit_set_gate(&t, 0, false);
    pit_set_gate(&t, 0, true); /* trigger */
    pit_advance(&t, 6); /* load (1) + 5 decrements: exactly the pulse tick */
    TEST_ASSERT_FALSE(pit_out(&t, 0));

    pit_set_gate(&t, 0, false);
    pit_set_gate(&t, 0, true); /* retrigger right in the middle of the low pulse */
    TEST_ASSERT_EQUAL_UINT32(1u, pit_ticks_to_next_edge(&t, 0));
    pit_advance(&t, 1);
    TEST_ASSERT_TRUE(pit_out(&t, 0)); /* old and new pulses did not merge */
    TEST_ASSERT_EQUAL_UINT32(5u, pit_ticks_to_next_edge(&t, 0)); /* same count (5): new strobe 5 ticks away */
}

/* ---- access modes (lo-only, hi-only, lo/hi order, latch, BCD) ---- */

static void test_pit_access_lo_only_is_8_bit(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(0, 1, 0)); /* lo-only access */
    pit_write(&t, 0, 5);             /* a single byte is the whole count */
    TEST_ASSERT_EQUAL_UINT32(6, pit_ticks_to_next_edge(&t, 0));
    pit_advance(&t, 6);
    TEST_ASSERT_TRUE(pit_out(&t, 0));
    TEST_ASSERT_EQUAL_UINT8(0u, pit_read(&t, 0)); /* ce == 0 at terminal count */
}

static void test_pit_access_hi_only_shifts_value(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(0, 2, 0)); /* hi-only access */
    pit_write(&t, 0, 0x01u);         /* the byte lands in the high half: count = 0x0100 = 256 */
    TEST_ASSERT_EQUAL_UINT32(257u, pit_ticks_to_next_edge(&t, 0));
}

static void test_pit_lohi_live_read_snapshots_on_first_byte(void)
{
    /* This snapshot-on-first-byte behaviour deviates from a real 8253, where an
     * unlatched lo/hi pair can be read inconsistently if the counter changes between the two byte reads -
     * documented in pit.h as a benign, deliberate deviation. This test asserts OUR behaviour, not the
     * datasheet's. */
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(2, 3, 0));
    write_count16(&t, 0xE8u, 0x03u); /* reload = 0x03E8 = 1000 */
    pit_advance(&t, 1);              /* load: ce == 1000, no decrement yet */

    uint8_t lo = pit_read(&t, 0); /* live snapshot taken now */
    pit_advance(&t, 300);          /* ce changes well before the matching high-byte read */
    uint8_t hi = pit_read(&t, 0); /* must still describe the snapshot taken at the low-byte read */

    TEST_ASSERT_EQUAL_UINT8(0xE8u, lo);
    TEST_ASSERT_EQUAL_UINT8(0x03u, hi);
}

static void test_pit_mode0_lohi_write_halts_counting_until_high_byte(void)
{
    /* In mode 0 (and ONLY mode 0, see below), writing the low byte of a new lo/hi
     * count must pull OUT low immediately AND pause counting - with the old count still running, OUT could
     * otherwise rise (or the old count could keep draining) between the two writes. Start from OUT == true (a
     * finished, sticky terminal count) so the low-byte write's OUT-low effect is unambiguous, not just "it was
     * already low". */
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(0, 3, 0));
    write_count16(&t, 2, 0);
    pit_advance(&t, 3); /* reach terminal count: OUT == true, sticky */
    TEST_ASSERT_TRUE(pit_out(&t, 0));

    pit_write(&t, 0, 9); /* low byte of a new count: OUT forced low right here, counting halts */
    TEST_ASSERT_FALSE(pit_out(&t, 0));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, pit_ticks_to_next_edge(&t, 0));
    pit_advance(&t, 1000); /* would have reached (and passed) a terminal count if still running */
    TEST_ASSERT_FALSE(pit_out(&t, 0)); /* frozen: no spurious edge while only the low byte has arrived */

    pit_write(&t, 0, 0); /* high byte completes the new count (9): resumes under the normal mode-0 rule */
    TEST_ASSERT_FALSE(pit_out(&t, 0));
    TEST_ASSERT_EQUAL_UINT32(10, pit_ticks_to_next_edge(&t, 0));
    pit_advance(&t, 10);
    TEST_ASSERT_TRUE(pit_out(&t, 0));
}

static void test_pit_mode4_lohi_low_byte_write_does_not_halt_or_delay_strobe(void)
{
    /* An earlier version widened the mode-0-only halt to every mode, contradicting the
     * datasheet's explicit mode-4 wording ("writing the first byte has no effect on counting"). A pending new
     * count's low byte must not pause the OLD count's countdown, nor delay its strobe. */
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(4, 3, 0));
    write_count16(&t, 100, 0);
    pit_advance(&t, 1 + 50); /* load + 50 decrements: ce == 50, strobe still 50 ticks away */
    TEST_ASSERT_TRUE(pit_out(&t, 0));
    TEST_ASSERT_EQUAL_UINT32(50u, pit_ticks_to_next_edge(&t, 0));

    pit_write(&t, 0, 77); /* low byte of an unrelated new count: must not halt or delay anything */
    TEST_ASSERT_EQUAL_UINT32(50u, pit_ticks_to_next_edge(&t, 0)); /* unchanged */
    pit_advance(&t, 50);
    TEST_ASSERT_FALSE(pit_out(&t, 0)); /* the ORIGINAL (count-100) strobe, exactly on schedule */
}

static void test_pit_mode2_lohi_low_byte_write_does_not_halt_counting(void)
{
    /* Modes 2/3 (datasheet: "writing a new count while counting does not affect the current counting
     * sequence") must also keep counting through a low-byte-only write, unlike mode 0. */
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(2, 3, 0));
    write_count16(&t, 50, 0);
    pit_advance(&t, 1 + 20); /* load + 20 decrements: ce == 30 */
    uint32_t before = pit_ticks_to_next_edge(&t, 0);

    pit_write(&t, 0, 5); /* low byte only: must not pause counting */
    TEST_ASSERT_EQUAL_UINT32(before, pit_ticks_to_next_edge(&t, 0));
    pit_advance(&t, 5);
    TEST_ASSERT_EQUAL_UINT32(before - 5u, pit_ticks_to_next_edge(&t, 0)); /* still counting down normally */
}

static void test_pit_mode2_count_write_during_counting_does_not_restart(void)
{
    /* The original failure case - rewriting the divisor from inside the channel's
     * own IRQ0 handler (no control word) must not restart the period. */
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(2, 3, 0));
    write_count16(&t, 100, 0);
    pit_advance(&t, 50); /* 50 ticks into the 100-tick period */
    uint32_t before = pit_ticks_to_next_edge(&t, 0);

    write_count16(&t, 100, 0); /* rewrite the SAME count mid-period, no control word */
    TEST_ASSERT_EQUAL_UINT32(before, pit_ticks_to_next_edge(&t, 0)); /* edge timing unchanged */

    write_count16(&t, 7, 0); /* rewrite to a DIFFERENT count mid-period */
    TEST_ASSERT_EQUAL_UINT32(before, pit_ticks_to_next_edge(&t, 0)); /* still unaffected: no restart */
    pit_advance(&t, before);
    TEST_ASSERT_FALSE(pit_out(&t, 0)); /* the original (100-tick) period's pulse, right on schedule */

    /* The new count (7) only takes effect at the wrap that just happened. */
    TEST_ASSERT_EQUAL_UINT32(1, pit_ticks_to_next_edge(&t, 0));
    pit_advance(&t, 1);
    TEST_ASSERT_TRUE(pit_out(&t, 0));
    TEST_ASSERT_EQUAL_UINT32(6, pit_ticks_to_next_edge(&t, 0)); /* period 7 now: pulse at ce == 1, 6 ticks away */
}

static void test_pit_mode3_count_write_during_counting_does_not_restart(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(3, 3, 0));
    write_count16(&t, 100, 0);
    pit_advance(&t, 1); /* load */
    uint32_t to_fall = pit_ticks_to_next_edge(&t, 0);
    pit_advance(&t, to_fall / 2); /* partway into the high half */
    uint32_t before = pit_ticks_to_next_edge(&t, 0);

    write_count16(&t, 100, 0); /* same count mid-cycle: must not disturb the current half-cycle's timing */
    TEST_ASSERT_EQUAL_UINT32(before, pit_ticks_to_next_edge(&t, 0));

    write_count16(&t, 40, 0); /* different count mid-cycle: still must not restart or distort it */
    TEST_ASSERT_EQUAL_UINT32(before, pit_ticks_to_next_edge(&t, 0));
}

static void test_pit_mode2_count_1_never_edges(void)
{
    /* Count 1 is illegal/degenerate in mode 2 (datasheet minimum is 2) - ce sticks at 1,
     * OUT stays permanently low, no edge ever comes. pit_ticks_to_next_edge() must say UINT32_MAX, not a
     * finite number that would make a caller (e.g. machine_run()) re-query every single tick forever. */
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(2, 3, 0));
    write_count16(&t, 1, 0);
    pit_advance(&t, 1); /* load */

    TEST_ASSERT_FALSE(pit_out(&t, 0));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, pit_ticks_to_next_edge(&t, 0));
    pit_advance(&t, 5000);
    TEST_ASSERT_FALSE(pit_out(&t, 0)); /* confirmed: still never changed */
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, pit_ticks_to_next_edge(&t, 0));
}

static void test_pit_mode3_count_1_never_edges(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(3, 3, 0));
    write_count16(&t, 1, 0);
    pit_advance(&t, 1); /* load */

    TEST_ASSERT_TRUE(pit_out(&t, 0)); /* half_high == 1, pos == 0: permanently high */
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, pit_ticks_to_next_edge(&t, 0));
    pit_advance(&t, 5000);
    TEST_ASSERT_TRUE(pit_out(&t, 0));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, pit_ticks_to_next_edge(&t, 0));
}

static void test_pit_mode3_count_1_rewritten_still_edges(void)
{
    /* An earlier "active_reload == 1 -> UINT32_MAX"
     * check was too wide - a count-only rewrite away from the degenerate count 1 (no control word, so
     * `active_reload` only catches up at the next wrap) DOES bring back a real edge, and that
     * version wrongly reported UINT32_MAX for it (a missed-edge, scheduler-contract bug, worse than the
     * "too early" count-1 report before it). Verified case: count 1, then a count-only rewrite to 9 -> the wrap
     * happens after ce (1) tick, then the new cycle's high half lasts (9 + 1) / 2 == 5 more ticks, so the
     * falling edge is at tick 1 + 5 == 6. */
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(3, 3, 0));
    write_count16(&t, 1, 0);
    pit_advance(&t, 1); /* load: stuck at count 1, OUT permanently high (for now) */
    TEST_ASSERT_TRUE(pit_out(&t, 0));

    write_count16(&t, 9, 0); /* count-only rewrite: no control word, counting never restarts */
    TEST_ASSERT_EQUAL_UINT32(6u, pit_ticks_to_next_edge(&t, 0));
    pit_advance(&t, 5);
    TEST_ASSERT_TRUE(pit_out(&t, 0)); /* not yet - confirms the edge is exactly at 6, not earlier */
    pit_advance(&t, 1);
    TEST_ASSERT_FALSE(pit_out(&t, 0)); /* the falling edge, right on schedule */
}

static void test_pit_mode3_odd_count_duty_cycle(void)
{
    /* Odd N -> high (N+1)/2, low (N-1)/2, high phase first. */
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(3, 3, 0));
    write_count16(&t, 5, 0);
    pit_advance(&t, 1); /* load */

    TEST_ASSERT_TRUE(pit_out(&t, 0));
    uint32_t to_fall = pit_ticks_to_next_edge(&t, 0);
    pit_advance(&t, to_fall);
    TEST_ASSERT_FALSE(pit_out(&t, 0));
    uint32_t to_rise = pit_ticks_to_next_edge(&t, 0);
    pit_advance(&t, to_rise);
    TEST_ASSERT_TRUE(pit_out(&t, 0));

    TEST_ASSERT_EQUAL_UINT32(3u, to_fall); /* high: (5 + 1) / 2 = 3 */
    TEST_ASSERT_EQUAL_UINT32(2u, to_rise); /* low: 5 - 3 = 2 */
}

static void test_pit_latch_mid_count_not_immediately_after_load(void)
{
    /* The original latch test latched right after the load (ce == reload); latch at
     * an arbitrary point mid-count instead. */
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(0, 3, 0));
    write_count16(&t, 200, 0);
    pit_advance(&t, 1 + 73); /* load + 73 decrements: ce == 200 - 73 == 127 */

    pit_write(&t, 3, 0x00u); /* latch, channel 0 */
    uint8_t lo = pit_read(&t, 0);
    uint8_t hi = pit_read(&t, 0);
    TEST_ASSERT_EQUAL_UINT16(127u, (uint16_t)((uint16_t)hi << 8 | lo));
}

static void test_pit_latch_in_lo_only_and_hi_only_access(void)
{
    /* Latch behaviour in the single-byte access modes, not just lo/hi. */
    pit_t t;
    pit_init(&t);

    pit_write(&t, 3, CTRL(0, 1, 0)); /* lo-only */
    pit_write(&t, 0, 50);
    pit_advance(&t, 1 + 10); /* ce == 40 */
    pit_write(&t, 3, 0x00u); /* latch */
    pit_advance(&t, 5); /* counting continues after the latch */
    TEST_ASSERT_EQUAL_UINT8(40u, pit_read(&t, 0)); /* still the latched value, not the live (now lower) one */

    pit_init(&t);
    pit_write(&t, 3, CTRL(0, 2, 0)); /* hi-only */
    pit_write(&t, 0, 0x01u);         /* count = 256 */
    pit_advance(&t, 1 + 10);          /* ce == 246 == 0x00F6 */
    pit_write(&t, 3, 0x00u);
    pit_advance(&t, 5);
    TEST_ASSERT_EQUAL_UINT8(0x00u, pit_read(&t, 0)); /* high byte of the latched 246 (0x00F6) */
}

static void test_pit_second_latch_while_pending_is_ignored(void)
{
    /* A second latch command before the first is fully read must not replace the pending value. */
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(0, 3, 0));
    write_count16(&t, 200, 0);
    pit_advance(&t, 1 + 20); /* ce == 180 */

    pit_write(&t, 3, 0x00u); /* first latch: captures 180 */
    pit_advance(&t, 30);      /* ce drops further, e.g. to 150 */
    pit_write(&t, 3, 0x00u); /* second latch while the first is still unread: must be a no-op */
    uint8_t lo = pit_read(&t, 0);
    uint8_t hi = pit_read(&t, 0);
    TEST_ASSERT_EQUAL_UINT16(180u, (uint16_t)((uint16_t)hi << 8 | lo)); /* the FIRST latch's value */
}

static void test_pit_mode0_bcd_divisor_zero_is_10000(void)
{
    /* BCD divisor 0 -> 10000, not the binary 65536. */
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(0, 3, 1)); /* lo/hi, BCD */
    write_count16(&t, 0, 0);
    TEST_ASSERT_EQUAL_UINT32(10001u, pit_ticks_to_next_edge(&t, 0)); /* reload (10000) + 1 */
}

static void test_pit_latch_during_counting_is_stable_and_bcd_round_trips(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, CTRL(2, 3, 1)); /* lo/hi, BCD */
    write_count16(&t, 0x34u, 0x12u); /* BCD count: decimal 1234 */
    pit_advance(&t, 1);              /* load: ce == 1234 (decimal) */

    pit_write(&t, 3, (uint8_t)(0u << 6)); /* latch command, channel 0 */
    uint8_t lo = pit_read(&t, 0);
    pit_advance(&t, 500); /* counting continues after the latch snapshot was taken */
    uint8_t hi = pit_read(&t, 0);

    TEST_ASSERT_EQUAL_UINT8(0x34u, lo); /* low byte read first: BCD "34" */
    TEST_ASSERT_EQUAL_UINT8(0x12u, hi); /* still the latched value's high byte, BCD "12" */
}

static void test_pit_8254_readback_command_ignored(void)
{
    pit_t t;
    pit_init(&t);
    pit_write(&t, 3, 0xC0u); /* bits 7:6 = channel 0, bits 5:4 = 11 -> 8254 read-back: not an 8253 command */
    TEST_ASSERT_FALSE(pit_out(&t, 0)); /* channel 0 untouched (still at its post-init default) */

    pit_write(&t, 3, CTRL(0, 3, 0)); /* channel still programmable normally afterwards */
    write_count16(&t, 2, 0);
    TEST_ASSERT_EQUAL_UINT32(3, pit_ticks_to_next_edge(&t, 0));
}

/* ---- out-of-range ports/channels ---- */

static void test_pit_control_port_reads_ff(void)
{
    pit_t t;
    pit_init(&t);
    TEST_ASSERT_EQUAL_UINT8(0xFFu, pit_read(&t, 3));
}

static void test_pit_out_of_range_channel_is_safe(void)
{
    pit_t t;
    pit_init(&t);
    TEST_ASSERT_FALSE(pit_out(&t, 5));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, pit_ticks_to_next_edge(&t, 5));
}

/* ---- tick-by-tick reference model, randomized cross-check against the closed form ----
 *
 * pit_write()/pit_read()/pit_set_gate() are unchanged by the closed-form rewrite (only pit_advance()/
 * pit_ticks_to_next_edge() became closed-form), so the reference model reuses them as-is and only
 * reimplements an independent, tick-by-tick advance/edge-search pair - mirroring the fixed (single armed strobe,
 * no-restart-while-counting, load phase) semantics that pit.c's closed form is checked against. This is
 * deliberately kept test-only: it is the same shape as the old production
 * implementation, just no longer shipped. */

static void ref_pit_load_now(pit_channel_t *c)
{
    c->ce = c->reload;
    c->loaded = true;
    c->load_pending = false;
    c->active_reload = c->reload;
    if (c->mode == 1u) {
        c->out = false;
    } else if (c->mode == 2u) {
        c->out = (c->ce != 1u);
    } else if (c->mode == 3u) {
        uint32_t half_high = (c->active_reload + 1u) / 2u;
        c->out = (0u < half_high);
    } else if (c->mode == 4u || c->mode == 5u) {
        c->armed = true;
        c->out = true; /* ends an in-progress low pulse right here, mirroring pit.c */
    }
    if ((c->mode == 2u || c->mode == 3u) && !c->gate)
        c->out = true;
}

static void ref_pit_tick(pit_channel_t *c)
{
    uint32_t max = c->bcd ? 10000u : 65536u;

    if (c->halted_for_write)
        return;
    if (c->load_pending) {
        ref_pit_load_now(c);
        return; /* the load consumes this tick; counting starts next tick */
    }
    if (!c->loaded)
        return;
    if ((c->mode == 2u || c->mode == 3u) && !c->gate) {
        c->out = true;
        return;
    }
    if ((c->mode == 0u || c->mode == 4u) && !c->gate)
        return;

    switch (c->mode) {
    case 0:
    case 1:
        c->ce = (c->ce == 0u) ? (max - 1u) : (c->ce - 1u);
        if (c->ce == 0u)
            c->out = true;
        break;
    case 2:
        c->ce = (c->ce <= 1u) ? c->reload : (c->ce - 1u);
        c->out = (c->ce != 1u);
        break;
    case 3: {
        bool wraps = (c->ce <= 1u);
        c->ce = wraps ? c->reload : (c->ce - 1u);
        if (wraps)
            c->active_reload = c->reload;
        uint32_t half_high = (c->active_reload + 1u) / 2u;
        uint32_t pos = c->active_reload - c->ce;
        c->out = (pos < half_high);
        break;
    }
    case 4:
    case 5:
        if (!c->armed)
            break;
        if (c->ce == 0u) {
            c->out = true;
            c->armed = false;
        } else {
            c->ce -= 1u;
            if (c->ce == 0u)
                c->out = false;
        }
        break;
    default:
        break;
    }
}

static void ref_pit_advance(pit_t *t, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        for (unsigned ch = 0; ch < PIT_CHANNELS; ch++)
            ref_pit_tick(&t->ch[ch]);
}

#define REF_EDGE_SEARCH_BOUND (2u * 65536u + 4u)

static uint32_t ref_pit_ticks_to_next_edge(const pit_t *t, unsigned ch)
{
    if (ch >= PIT_CHANNELS)
        return UINT32_MAX;
    pit_channel_t scratch = t->ch[ch];
    bool initial_out = scratch.out;
    for (uint32_t i = 1; i <= REF_EDGE_SEARCH_BOUND; i++) {
        ref_pit_tick(&scratch);
        if (scratch.out != initial_out)
            return i;
    }
    return UINT32_MAX;
}

/* Small, fast, deterministic PRNG (xorshift32) - good enough to explore many sequences; a fixed seed makes any
 * failure reproducible without extra plumbing. State lives in a local/passed-in struct, not
 * a file-scope variable (the core rule against mutable globals does not apply to tests, but this is cleaner
 * and lets two independent sequences run without interfering, as the two tests below now do). */
typedef struct {
    uint32_t state;
} rng_t;

static uint32_t rng_next(rng_t *r)
{
    uint32_t x = r->state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    r->state = x;
    return x;
}

static uint16_t rng_bcd16(uint32_t decimal) /* decimal: 0..9999 */
{
    uint16_t d0 = (uint16_t)(decimal % 10u);
    decimal /= 10u;
    uint16_t d1 = (uint16_t)(decimal % 10u);
    decimal /= 10u;
    uint16_t d2 = (uint16_t)(decimal % 10u);
    decimal /= 10u;
    uint16_t d3 = (uint16_t)(decimal % 10u);
    return (uint16_t)((uint16_t)(d3 << 12) | (uint16_t)(d2 << 8) | (uint16_t)(d1 << 4) | d0);
}

/* Weighted towards the edge cases most likely to expose off-by-one/degenerate bugs (divisor
 * 0 = chip max, 1, 2, 3, max-1, small odd/even), rather than uniform - a weighted harness
 * found the count-1/strobe bugs within a few hundred seeds using exactly this kind of weighting; the previous uniform
 * distribution here (60 x 200 steps, seed 0xC0FFEE) found neither. Returns a wire-level value: 0 means
 * divisor 0 (substituted with the chip max by pit_apply_written_count()), 1..max_wire otherwise. */
static uint32_t rng_weighted_wire_value(rng_t *r, bool bcd)
{
    uint32_t max_wire = bcd ? 9999u : 65535u;
    switch (rng_next(r) % 12u) {
    case 0: return 0u;
    case 1: return 1u;
    case 2: return 2u;
    case 3: return 3u;
    case 4: return max_wire;
    case 5: return max_wire - 1u;
    case 6: return 4u + (rng_next(r) % 2u);   /* small, even (4) or odd (5) */
    case 7: return 16u + (rng_next(r) % 2u);
    default: return 1u + rng_next(r) % max_wire;
    }
}

/* Splits a decimal wire value into the two bytes a write would use, honouring BCD packing. */
static void wire_bytes(bool bcd, uint32_t decimal, uint8_t *lo, uint8_t *hi)
{
    uint16_t wire = bcd ? rng_bcd16(decimal) : (uint16_t)decimal;
    *lo = (uint8_t)(wire & 0xFFu);
    *hi = (uint8_t)(wire >> 8);
}

/* Closed-form self-checks shared by both randomized tests below - no reference model needed, so they stay
 * O(1) regardless of how large an advance is tested ("split-advance equivalence" and an
 * "edge self-check" that OUT flips exactly at the tick pit_ticks_to_next_edge() reports, and only there). */
static void assert_split_advance_equivalent(const pit_t *base, unsigned ch, uint32_t n, uint32_t a)
{
    pit_t whole = *base;
    pit_t split = *base;
    uint32_t b = n - a;
    pit_advance(&whole, n);
    pit_advance(&split, a);
    pit_advance(&split, b);
    TEST_ASSERT_EQUAL_MESSAGE(whole.ch[ch].out, split.ch[ch].out, "split-advance OUT mismatch");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(whole.ch[ch].ce, split.ch[ch].ce, "split-advance ce mismatch");
}

static void assert_edge_self_consistent(const pit_t *base, unsigned ch)
{
    uint32_t edge = pit_ticks_to_next_edge(base, ch);
    if (edge == UINT32_MAX) {
        pit_t probe = *base;
        pit_advance(&probe, 4000u); /* bounded horizon: UINT32_MAX must not be a lie for a good while */
        TEST_ASSERT_EQUAL_MESSAGE(base->ch[ch].out, probe.ch[ch].out,
                                   "pit_ticks_to_next_edge said UINT32_MAX but OUT changed within the horizon");
        return;
    }
    if (edge >= 1u) {
        pit_t just_before = *base;
        pit_advance(&just_before, edge - 1u);
        TEST_ASSERT_EQUAL_MESSAGE(base->ch[ch].out, just_before.ch[ch].out,
                                   "OUT changed before the reported edge");
    }
    pit_t at_edge = *base;
    pit_advance(&at_edge, edge);
    TEST_ASSERT_TRUE_MESSAGE(at_edge.ch[ch].out != base->ch[ch].out,
                              "OUT did not flip exactly at the reported edge");
}

static void test_pit_closed_form_matches_reference_model_randomized(void)
{
    rng_t rng;
    rng.state = 0xC0FFEEu; /* fixed seed: any failure is reproducible */

    for (int run = 0; run < 30; run++) {
        pit_t prod;
        pit_t ref;
        pit_init(&prod);
        pit_init(&ref);
        unsigned ch = rng_next(&rng) % PIT_CHANNELS; /* all 3 channels, varied across runs */

        /* Seed a quarter of the runs with the exact pattern the mode-3 count-1 bug needed - a
         * mode 2/3 channel loaded at the degenerate count 1 - so a subsequent random count rewrite (choice 1/2
         * below, ~29% of steps) reliably exercises the "stuck at 1, then rewritten" case within the step
         * budget, rather than leaving it to chance (a weighted harness needed hundreds of
         * seeds to hit this once; this run budget alone would not reliably reproduce it otherwise). */
        if (run % 4 == 0) {
            uint8_t seed_mode = (rng_next(&rng) & 1u) ? 2u : 3u;
            uint8_t seed_ctrl = CTRLC((uint8_t)ch, seed_mode, 3u, 0u);
            pit_write(&prod, 3, seed_ctrl);
            pit_write(&ref, 3, seed_ctrl);
            pit_write(&prod, (uint8_t)ch, 1u);
            pit_write(&prod, (uint8_t)ch, 0u);
            pit_write(&ref, (uint8_t)ch, 1u);
            pit_write(&ref, (uint8_t)ch, 0u);
            pit_advance(&prod, 1);
            ref_pit_advance(&ref, 1); /* load: now stuck at count 1 */
        }

        for (int step = 0; step < 120; step++) {
            uint32_t choice = rng_next(&rng) % 7u;
            if (choice == 0u) {
                /* New control word: mode 0..7 (6/7 alias 2/3), access LO/HI/LOHI (not always
                 * lo/hi), bcd. */
                uint8_t mode = (uint8_t)(rng_next(&rng) % 8u);
                uint8_t access = (uint8_t)(1u + rng_next(&rng) % 3u);
                uint8_t bcd = (uint8_t)(rng_next(&rng) % 2u);
                uint8_t ctrl = CTRLC((uint8_t)ch, mode, access, bcd);
                pit_write(&prod, 3, ctrl);
                pit_write(&ref, 3, ctrl);
            } else if (choice == 1u || choice == 2u) {
                /* Write a weighted-random count through the CURRENT access mode (choice 1: complete; choice 2:
                 * for lo/hi access only, the low byte alone, exercising the mode-0-only halt without
                 * always completing the pair - for lo-only/hi-only access this is identical to choice 1, a
                 * single byte is always the whole count). */
                bool bcd = prod.ch[ch].bcd;
                pit_access_t access = prod.ch[ch].access;
                uint32_t wire = rng_weighted_wire_value(&rng, bcd);
                uint8_t lo, hi;
                wire_bytes(bcd, wire, &lo, &hi);
                if (access == PIT_ACCESS_HI) {
                    pit_write(&prod, (uint8_t)ch, hi);
                    pit_write(&ref, (uint8_t)ch, hi);
                } else {
                    pit_write(&prod, (uint8_t)ch, lo);
                    pit_write(&ref, (uint8_t)ch, lo);
                    if (access == PIT_ACCESS_LOHI && choice == 1u) {
                        pit_write(&prod, (uint8_t)ch, hi);
                        pit_write(&ref, (uint8_t)ch, hi);
                    }
                }
            } else if (choice == 3u) {
                bool gate = (rng_next(&rng) & 1u) != 0u;
                pit_set_gate(&prod, ch, gate);
                pit_set_gate(&ref, ch, gate);
            } else if (choice == 4u) {
                /* Latch command + read-back (1 or 2 bytes, per the current access mode), compared between
                 * both models. */
                uint8_t ctl = (uint8_t)(ch << 6); /* RW = 00 (latch) */
                pit_write(&prod, 3, ctl);
                pit_write(&ref, 3, ctl);
                uint8_t byte1_p = pit_read(&prod, (uint8_t)ch);
                uint8_t byte1_r = pit_read(&ref, (uint8_t)ch);
                TEST_ASSERT_EQUAL_UINT8_MESSAGE(byte1_r, byte1_p, "latch byte 1 mismatch");
                if (prod.ch[ch].access == PIT_ACCESS_LOHI) {
                    uint8_t byte2_p = pit_read(&prod, (uint8_t)ch);
                    uint8_t byte2_r = pit_read(&ref, (uint8_t)ch);
                    TEST_ASSERT_EQUAL_UINT8_MESSAGE(byte2_r, byte2_p, "latch byte 2 mismatch");
                }
            } else {
                /* Advance sizes: mostly small/medium, occasionally up to 70 000 (several wraps of a small
                 * count, still cheap enough for the O(n) reference model). */
                uint32_t bucket = rng_next(&rng) % 10u;
                uint32_t n = (bucket < 5u) ? (1u + rng_next(&rng) % 8u)
                                            : (bucket < 9u) ? (1u + rng_next(&rng) % 400u)
                                                             : (1u + rng_next(&rng) % 70000u);
                pit_advance(&prod, n);
                ref_pit_advance(&ref, n);
            }

            TEST_ASSERT_EQUAL_MESSAGE(ref.ch[ch].out, prod.ch[ch].out, "OUT mismatch");
            uint32_t edge_p = pit_ticks_to_next_edge(&prod, ch);
            uint32_t edge_r = ref_pit_ticks_to_next_edge(&ref, ch);
            TEST_ASSERT_EQUAL_UINT32_MESSAGE(edge_r, edge_p, "ticks_to_next_edge mismatch");

            /* Closed-form-only self-checks (cheap, no reference model): run every step. */
            assert_edge_self_consistent(&prod, ch);
            uint32_t split_n = 1u + rng_next(&rng) % 2000u;
            assert_split_advance_equivalent(&prod, ch, split_n, rng_next(&rng) % (split_n + 1u));
        }
    }
}

static void test_pit_closed_form_self_consistent_for_large_advances(void)
{
    /* Advances well above 2 x 65536 (the largest possible period) - cheap for the closed
     * form, deliberately NOT run through the O(n) reference model (that would cost real seconds in this -Og
     * debug build), only through the reference-free self-checks above, which do not care how large n is. */
    rng_t rng;
    rng.state = 0xBADC0FFEu;

    for (int run = 0; run < 20; run++) {
        pit_t t;
        pit_init(&t);
        unsigned ch = rng_next(&rng) % PIT_CHANNELS;
        uint8_t mode = (uint8_t)(rng_next(&rng) % 8u); /* includes the 6/7 aliases */
        uint8_t bcd = (uint8_t)(rng_next(&rng) % 2u);
        pit_write(&t, 3, CTRLC((uint8_t)ch, mode, 3u, bcd)); /* lo/hi: exercises the full two-byte write path */

        uint32_t wire = rng_weighted_wire_value(&rng, bcd != 0u);
        uint8_t lo, hi;
        wire_bytes(bcd != 0u, wire, &lo, &hi);
        pit_write(&t, (uint8_t)ch, lo);
        pit_write(&t, (uint8_t)ch, hi);
        if (rng_next(&rng) & 1u)
            pit_set_gate(&t, ch, false); /* also exercise the paused/forced-high paths at this scale */

        uint32_t n = (2u * 65536u) + 1u + rng_next(&rng) % 200000u; /* comfortably above 2 x 65536 */
        assert_split_advance_equivalent(&t, ch, n, rng_next(&rng) % (n + 1u));
        assert_edge_self_consistent(&t, ch); /* on the freshly written (pre-advance) state */

        /* Also check the self-checks AFTER actually taking the large advance, not only on
         * the freshly written state - a bug that only manifests once active_reload/ce have travelled through
         * several wraps (as the mode-3 count-1 bug did) would otherwise never be exercised here. */
        pit_advance(&t, n);
        assert_edge_self_consistent(&t, ch);
        uint32_t n2 = 1u + rng_next(&rng) % 200000u;
        assert_split_advance_equivalent(&t, ch, n2, rng_next(&rng) % (n2 + 1u));
    }
}

/* The read-only queries pit_mode/pit_reload (channel 2 as the speaker uses it). */
static void test_pit_mode_and_reload_queries(void)
{
    pit_t t;
    pit_init(&t);
    for (unsigned ch = 0; ch < PIT_CHANNELS; ch++) {
        TEST_ASSERT_EQUAL_UINT8(0u, pit_mode(&t, ch));
        TEST_ASSERT_EQUAL_UINT32(0u, pit_reload(&t, ch)); /* no count written yet */
    }
    pit_write(&t, 3, CTRLC(2, 3, 3, 0)); /* channel 2, lo/hi, mode 3, binary */
    TEST_ASSERT_EQUAL_UINT8(3u, pit_mode(&t, 2));
    TEST_ASSERT_EQUAL_UINT32(0u, pit_reload(&t, 2));
    pit_write(&t, 2, 0x33);
    TEST_ASSERT_EQUAL_UINT32(0u, pit_reload(&t, 2)); /* low byte only: not complete */
    pit_write(&t, 2, 0x05);
    TEST_ASSERT_EQUAL_UINT32(0x0533u, pit_reload(&t, 2));
    pit_set_gate(&t, 2, true);
    pit_advance(&t, 10);
    pit_write(&t, 2, 0x00); /* count-only rewrite while counting: 0 = 65536 */
    pit_write(&t, 2, 0x00);
    TEST_ASSERT_EQUAL_UINT32(65536u, pit_reload(&t, 2));
    TEST_ASSERT_EQUAL_UINT32(0x0533u, t.ch[2].active_reload); /* the counting itself keeps its period */
    pit_write(&t, 3, CTRLC(2, 6, 3, 0)); /* mode 6 = 2 */
    TEST_ASSERT_EQUAL_UINT8(2u, pit_mode(&t, 2));
    TEST_ASSERT_EQUAL_UINT32(0u, pit_reload(&t, 2)); /* a control word drops the count */
    pit_write(&t, 3, CTRLC(2, 3, 3, 1)); /* BCD */
    pit_write(&t, 2, 0x00);
    pit_write(&t, 2, 0x00);
    TEST_ASSERT_EQUAL_UINT32(10000u, pit_reload(&t, 2));
    pit_write(&t, 3, CTRLC(2, 0, 0, 0)); /* latch command: mode and count stay */
    TEST_ASSERT_EQUAL_UINT8(3u, pit_mode(&t, 2));
    TEST_ASSERT_EQUAL_UINT32(10000u, pit_reload(&t, 2));
    TEST_ASSERT_EQUAL_UINT8(0u, pit_mode(&t, 3));
    TEST_ASSERT_EQUAL_UINT32(0u, pit_reload(&t, 3));
}

/* A gate edge after a control word loads the stale reload, but that is no count for pit_reload; a single-byte
 * access mode completes the count with one write. */
static void test_pit_reload_needs_a_count(void)
{
    pit_t t;
    pit_init(&t);
    pit_set_gate(&t, 2, false);
    pit_write(&t, 3, CTRLC(2, 3, 3, 0));
    pit_set_gate(&t, 2, true);
    pit_advance(&t, 5);
    TEST_ASSERT_EQUAL_UINT32(0u, pit_reload(&t, 2));
    pit_write(&t, 3, CTRLC(2, 3, 1, 0)); /* LSB only */
    pit_write(&t, 2, 100);
    TEST_ASSERT_EQUAL_UINT32(100u, pit_reload(&t, 2));
}

void run_pit_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_pit_mode0_basic_terminal_count);
    RUN_TEST(test_pit_mode0_gate_pauses_in_place);
    RUN_TEST(test_pit_mode0_new_count_write_resets_out_immediately);
    RUN_TEST(test_pit_mode0_divisor_zero_is_max_count);
    RUN_TEST(test_pit_mode1_triggered_by_gate_edge);
    RUN_TEST(test_pit_mode1_retrigger_mid_pulse_restarts_cycle);
    RUN_TEST(test_pit_mode2_rate_generator_period);
    RUN_TEST(test_pit_mode2_gate_low_forces_out_high_and_resyncs);
    RUN_TEST(test_pit_mode_alias_6_is_mode2);
    RUN_TEST(test_pit_mode3_divisor_zero_period_is_18_2hz);
    RUN_TEST(test_pit_mode3_small_count_duty_cycle);
    RUN_TEST(test_pit_mode4_strobe_pulses_once_then_recovers);
    RUN_TEST(test_pit_mode4_gate_pauses_in_place);
    RUN_TEST(test_pit_mode4_count_write_during_pulse_ends_it_after_one_tick);
    RUN_TEST(test_pit_mode5_triggered_by_gate_edge_then_free_runs);
    RUN_TEST(test_pit_mode5_retrigger_during_pulse_ends_it_after_one_tick);
    RUN_TEST(test_pit_access_lo_only_is_8_bit);
    RUN_TEST(test_pit_access_hi_only_shifts_value);
    RUN_TEST(test_pit_lohi_live_read_snapshots_on_first_byte);
    RUN_TEST(test_pit_mode0_lohi_write_halts_counting_until_high_byte);
    RUN_TEST(test_pit_mode4_lohi_low_byte_write_does_not_halt_or_delay_strobe);
    RUN_TEST(test_pit_mode2_lohi_low_byte_write_does_not_halt_counting);
    RUN_TEST(test_pit_mode2_count_write_during_counting_does_not_restart);
    RUN_TEST(test_pit_mode3_count_write_during_counting_does_not_restart);
    RUN_TEST(test_pit_mode2_count_1_never_edges);
    RUN_TEST(test_pit_mode3_count_1_never_edges);
    RUN_TEST(test_pit_mode3_count_1_rewritten_still_edges);
    RUN_TEST(test_pit_mode3_odd_count_duty_cycle);
    RUN_TEST(test_pit_latch_during_counting_is_stable_and_bcd_round_trips);
    RUN_TEST(test_pit_latch_mid_count_not_immediately_after_load);
    RUN_TEST(test_pit_latch_in_lo_only_and_hi_only_access);
    RUN_TEST(test_pit_second_latch_while_pending_is_ignored);
    RUN_TEST(test_pit_mode0_bcd_divisor_zero_is_10000);
    RUN_TEST(test_pit_8254_readback_command_ignored);
    RUN_TEST(test_pit_control_port_reads_ff);
    RUN_TEST(test_pit_out_of_range_channel_is_safe);
    RUN_TEST(test_pit_closed_form_matches_reference_model_randomized);
    RUN_TEST(test_pit_closed_form_self_consistent_for_large_advances);
    RUN_TEST(test_pit_mode_and_reload_queries);
    RUN_TEST(test_pit_reload_needs_a_count);
}
