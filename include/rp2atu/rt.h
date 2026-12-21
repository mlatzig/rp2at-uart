/* rt.h - real-time coupling of the AT machine. Host-testable C11, no globals: all state
 * lives in the caller's rt_t; the wall clock (and optionally a wait function) is injected, so the host tests drive it
 * with a simulated clock.
 *
 * Time model: the devices (PIT 1.193182 MHz, CMOS periodic interrupt, keyboard delay, video) follow the wall clock; the
 * CPU runs unthrottled (turbo, the default) or is held to the nominal 6 MHz of the IBM 5170 (turbo off: 132/105 CPU
 * cycles per device cycle, applied to the throttle, the slice budget and the cycle-locked hold below). rt_init switches
 * the machine to external-time mode (machine.h, "External time") with this module as its time source:
 *   device time W(now) = dev0 + (now_us - t0_us) * 105 / 22 - dropped
 * in nominal CPU cycles (105/22 MHz = 4.7727 MHz, PIT = W / 4). "dropped" is the backlog thrown away by the 1 s cap.
 * The conversion is integrated incrementally in 32.32 fixed point (no division per clock read); the machine reads this
 * clock at every port access, so a slice sees exact time without any rate estimate. A gap of more than 2^28 us between
 * two reads falls back to one division.
 *
 * Three decisions (details at the code):
 *   1. Slices (rt_step): a slice ends when the wall clock reaches the next device event (machine_cycles_to_event); the
 *      CPU budget is the remaining device time times the measured CPU rate (turbo) or 132/105 (turbo off), clamped to
 *      [1, max_cycles]. Turbo off waits at the slice end until the wall clock has caught up with the cycles run; a lag
 *      above RT_THROTTLE_SLACK_US moves the throttle base (no sprint later), a lead above RT_THROTTLE_LEAD_US runs no
 *      CPU at all (the wait hook may return early). A halted CPU (HLT with nothing to accept) waits (wait hook, or a
 *      busy poll without one) for the next device event, at most RT_HALT_WAIT_MAX_US, so the caller polls its inputs.
 *   2. Catch-up after a block (rt_after_block, e.g. after a blocking disk access) or any other stall of the caller's
 *      loop (e.g. a long blocking console write): while the devices are behind the wall clock each slice advances them
 *      only up to the next event and gets the full budget, so the guest services timer interrupts one by one. A rising
 *      PIT channel 0 edge is held while IRQ0 is pending or in service (the BIOS INT 08h sends its EOI only after INT
 *      1Ch); while held the devices are cycle-locked (guest CPU cycles, clamped to one cycle before the edge) for up to
 *      one channel-0 period of cycle-locked guest cycles (at most RT_HOLD_MAX_CYCLES, the period of divisor 0) and
 *      RT_HOLD_MAX_STEPS slices, then the edge is delivered anyway (ticks_forced). The bound is in guest cycles, not
 *      in the device distance to the edge: in PIT mode 2 (Windows 3.x programs it) the falling edge precedes the
 *      rising one by a single PIT clock, so a distance-based hold would last a few cycles and every catch-up tick
 *      would be forced.
 *      The next rising edge is also held (CPU running) until a gap of guest cycles has passed since the previous timer
 *      interrupt ended (IRQ0 busy -> idle, i.e. its EOI): RT_CATCHUP_EOI_GAP, at most a quarter channel-0 period of
 *      guest cycles at the current rate (so a fast timer still catches up; such a slice ends with the gap), none
 *      while the CPU is halted (a guest idling in HLT has finished its handler; the hold would only spin). Reason: a
 *      handler may still run long after its EOI with interrupts enabled - Windows 3.x standard mode (DOSX) reflects
 *      IRQ0 through a protected -> real -> protected mode switch and unwinds for ~10 000 cycles after the EOI. Ticks
 *      delivered right at the EOI nest these reflections (300h bytes of DOSX stack each) until DOSX crashes (a 1.2 s
 *      stall froze Windows). A gap hold that reaches the hold bound releases the edge (gaps_cut).
 *      Right after a block that left a backlog, RT_BLOCK_FREE_TICKS ticks may follow without the gap (a guest
 *      blocking back-to-back runs too few cycles between its blocks to earn it, and must not lose its ticks). While
 *      IRQ0 is idle and no gap holds the edge, a catch-up step runs no CPU, it only delivers the next event; the slice
 *      with IRQ0 busy ends at the timer interrupt's EOI (machine_t.exit_on_timer_eoi). rt_after_block inside a CPU I/O
 *      callback ends the running slice (cpu_request_exit) so back-to-back blocks replay their backlog before the
 *      guest runs on.
 *   3. The backlog is capped at RT_BACKLOG_MAX_US (1 s): the rest is dropped (drops / dropped_us).
 *
 * Statistics (rt_stats), over the last complete wall-clock second (all 0 before the first):
 *   cycles_per_s     executed CPU cycles per wall-clock second, halted time included;
 *   run_cycles_per_s executed CPU cycles per second of non-halted wall time (turbo off reads ~6 MHz also at idle);
 *   busy_permille    share of wall time not spent in the HLT wait.
 * drops counts the times the backlog reached the cap, dropped_us the total time thrown away, ticks_forced the held
 * edges delivered while IRQ0 was still busy (hold limit reached), gaps_cut the EOI gaps ended by the hold limit.
 */
#ifndef RP2ATU_RT_H
#define RP2ATU_RT_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/machine.h"

#define RT_CPU_NUM 105u                 /* nominal CPU clock = 105/22 MHz = 4.7727 MHz (device time unit) */
#define RT_CPU_DEN 22u
#define RT_BACKLOG_MAX_US 1000000u      /* catch-up limit: at most 1 s behind the wall clock */
#define RT_BACKLOG_MAX_CYCLES 4772727u  /* the same in device cycles */
#define RT_HALT_WAIT_MAX_US 1000u       /* longest idle wait for a halted CPU */
#define RT_THROTTLE_SLACK_US 20000u     /* turbo off: CPU lag that is still made up */
#define RT_THROTTLE_LEAD_US 2000u       /* turbo off: CPU lead above which no slice is started */
#define RT_HOLD_MAX_STEPS 1024u         /* catch-up: longest hold of a timer edge in slices (HLT with IF = 0) */
#define RT_HOLD_MAX_CYCLES 329000u      /* catch-up: longest hold in guest cycles (65536 * 4 device cycles * 132/105;
                                         * shorter periods: one period, decision 2) */
#define RT_CATCHUP_EOI_GAP 30000u       /* catch-up: guest cycles after a timer EOI before the next tick (DOSX needs
                                         * ~8 000-12 000; at most a quarter period, decision 2) */
#define RT_BLOCK_FREE_TICKS 3u          /* catch-up: ticks without that gap right after a block */
#define RT_RATE_ONE 65536u              /* rate fixed point: CPU cycles per device cycle, 16.16 */
#define RT_AT_MHZ 6u                    /* turbo off: 6 MHz ... */
#define RT_AT_CPU_NUM 132u              /* ... = 132/105 CPU cycles per device cycle (6 * 22 / 105) */
#define RT_AT_CPU_DEN 105u

/* Wall clock in microseconds (monotonic; Pico: time_us_64). */
typedef uint64_t (*rt_now_fn)(void *ctx);
/* Waits until now_us >= until_us (or returns earlier, e.g. on input activity - the step copes). Same ctx as now_us. */
typedef void (*rt_wait_fn)(void *ctx, uint64_t until_us);

typedef struct {
    uint32_t drops;            /* backlog cap reached (events) */
    uint64_t dropped_us;       /* wall time thrown away by the cap */
    uint32_t blocks;           /* rt_after_block calls */
    uint32_t halt_waits;       /* idle waits of a halted CPU */
    uint32_t ticks_forced;     /* catch-up: held timer edges delivered at the hold limit */
    uint32_t gaps_cut;         /* catch-up: EOI gaps ended by the hold limit (IRQ0 idle) */
    uint32_t cycles_per_s;     /* see the top comment */
    uint32_t run_cycles_per_s;
    uint32_t busy_permille;
    uint32_t rate_q16;         /* current CPU rate estimate, CPU cycles per device cycle (16.16) */
    bool turbo;
} rt_stats_t;

typedef struct rt rt_t;
struct rt {
    machine_t *m;
    rt_now_fn now_us;
    void *ctx;
    rt_wait_fn wait;
    bool turbo;
    bool capping;          /* the backlog sat at the cap at the last clock read */
    uint64_t dev0;         /* device time at rt_init */
    uint64_t clk_us;       /* incremental wall clock -> device time (32.32): last read ... */
    uint64_t clk_dev;      /* ... device cycles since dev0 (integer part, before "dropped") ... */
    uint32_t clk_frac;     /* ... and the fraction */
    uint64_t dropped;      /* device cycles thrown away by the cap */
    uint64_t limit;        /* clamp for the time source during the current slice (UINT64_MAX: none) */
    bool holding;          /* catch-up: a rising timer edge is held, devices cycle-locked (decision 2) */
    uint64_t hold_edge;    /* the held edge (device time) */
    uint64_t hold_dev0;    /* device time and CPU cycles at the start of the hold */
    uint64_t hold_cyc0;
    uint32_t hold_steps;   /* slices so far */
    bool irq0_was_busy;    /* IRQ0 pending or in service at the start of the last step */
    uint64_t eoi_cycles;   /* CPU cycles when the last timer interrupt ended (busy -> idle) */
    uint32_t free_ticks;   /* catch-up ticks still allowed without the EOI gap (set by rt_after_block) */
    uint64_t thr_us;       /* turbo off: throttle base (wall clock, CPU cycles) */
    uint64_t thr_cycles;
    uint32_t rate_q16;
    uint64_t acc_cycles;   /* rate measurement: CPU cycles and wall time of the slices run since the last update */
    uint64_t acc_us;
    uint64_t win_us;       /* statistics window start, its CPU cycles and halted time so far */
    uint64_t win_cycles;
    uint64_t win_halt_us;
    rt_stats_t st;
};

/* Takes over machine m (switches it to external-time mode with this module as the time source); turbo on, no wait
 * hook (busy poll). */
void rt_init(rt_t *rt, machine_t *m, rt_now_fn now_us, void *ctx);
void rt_set_wait(rt_t *rt, rt_wait_fn wait);
void rt_set_turbo(rt_t *rt, bool turbo);
/* Runs one slice: CPU free (or throttled when !turbo), devices advanced by wall-clock time; returns CPU cycles.
 * max_cycles bounds the slice; 0 does nothing. See decision 1. */
uint32_t rt_step(rt_t *rt, uint32_t max_cycles);
/* After a blocking operation: catch up, at most 1 s behind (decision 2). Safe inside a CPU I/O callback; there it ends
 * the running slice (cpu_request_exit) so the backlog is replayed before the guest runs on. */
void rt_after_block(rt_t *rt);
void rt_stats(const rt_t *rt, rt_stats_t *out);

#endif
