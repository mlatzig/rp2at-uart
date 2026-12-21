/* rt.c - real-time coupling: devices by wall clock, CPU free or throttled, catch-up. See rt.h. */
#include "rp2atu/rt.h"

#include <string.h>

#include "rp2atu/hot.h"

#if defined(__GNUC__)
#define CPU_NOINLINE __attribute__((noinline))
#else
#define CPU_NOINLINE
#endif

#define RATE_MIN (RT_RATE_ONE / 64u)     /* rate estimate clamp: 1/64 .. 256 times the nominal speed */
#define RATE_MAX (RT_RATE_ONE * 256u)
#define RATE_WINDOW_US 1000u                  /* measure the rate over at least 1 ms of running */
#define STATS_WINDOW_US 1000000u
/* Device cycles per microsecond as 32.32 fixed point: 105/22 * 2^32 = 4 * 2^32 + US_TO_DEV_K_LO (rounded) */
#define US_TO_DEV_K_LO 3318838365u
#define CLK_DT_MAX (1u << 28)                 /* larger gaps between clock reads: one exact division instead */

DEV_HOT static uint64_t now(const rt_t *rt)
{
    return rt->now_us(rt->ctx);
}

/* Reads the wall clock and integrates it into clk_dev/clk_frac (no division on the normal path). */
DEV_HOT static void clock_update(rt_t *rt)
{
    uint64_t t = now(rt);
    if (t <= rt->clk_us)
        return; /* same microsecond, or a clock going backwards: nothing new */
    uint64_t dt = t - rt->clk_us;
    rt->clk_us = t;
    if (dt >= CLK_DT_MAX) {
        rt->clk_dev += dt * RT_CPU_NUM / RT_CPU_DEN;
        return;
    }
    uint32_t d = (uint32_t)dt;
    uint64_t p = ((uint64_t)d << 34) + (uint64_t)d * US_TO_DEV_K_LO + rt->clk_frac;
    rt->clk_dev += p >> 32;
    rt->clk_frac = (uint32_t)p;
}

/* Wall clock as device time (rt.h), before the cap. */
DEV_HOT static uint64_t wall_dev(rt_t *rt)
{
    clock_update(rt);
    return rt->dev0 + rt->clk_dev - rt->dropped;
}

/* Wall-clock microsecond at which device time dev is reached (W(result) >= dev), relative to the last clock read;
 * UINT64_MAX if that lies more than ~4 ms (2 * 4773 * 2 device cycles) ahead (the callers wait at most 1 ms anyway). */
static uint64_t dev_to_us(const rt_t *rt, uint64_t dev)
{
    uint64_t w = rt->dev0 + rt->clk_dev - rt->dropped;
    if (dev <= w)
        return rt->clk_us;
    uint64_t need = dev - w;
    if (need > 2u * 4773u * 2u)
        return UINT64_MAX;
    uint64_t k = (4ull << 32) + US_TO_DEV_K_LO;
    uint64_t num = (need << 32) - rt->clk_frac;
    return rt->clk_us + (num + k - 1u) / k;
}

/* Wall clock as device time with the backlog cap applied: anything more than 1 s ahead of the devices is dropped.
 * Never inlined (keeps rt_time's code lean - GCC inlined it there once hold_lock moved out). */
DEV_HOT CPU_NOINLINE static uint64_t capped_wall(rt_t *rt)
{
    uint64_t w = wall_dev(rt);
    uint64_t d = machine_device_time(rt->m);
    if (w > d + RT_BACKLOG_MAX_CYCLES) {
        uint64_t excess = w - d - RT_BACKLOG_MAX_CYCLES;
        rt->dropped += excess;
        rt->st.dropped_us += excess * RT_CPU_DEN / RT_CPU_NUM;
        if (!rt->capping)
            rt->st.drops++;
        rt->capping = true;
        return d + RT_BACKLOG_MAX_CYCLES;
    }
    rt->capping = false;
    return w;
}

/* A held timer edge: device time runs with the guest CPU cycles (6 MHz), see decision 2. Out of line:
 * rt_time, called at every guest port access, keeps its lean frame. */
CPU_COLD static uint64_t hold_lock(const rt_t *rt)
{
    uint64_t dc = (machine_cycles(rt->m) - rt->hold_cyc0) * RT_AT_CPU_DEN / RT_AT_CPU_NUM;
    return rt->hold_dev0 + dc;
}

/* The machine's time source: the capped wall clock, clamped to the current slice's limit (catch-up). */
DEV_HOT static uint64_t rt_time(void *ctx)
{
    rt_t *rt = ctx;
    uint64_t w = capped_wall(rt);
    if (rt->holding) {
        uint64_t lock = hold_lock(rt);
        if (lock < w)
            w = lock;
    }
    return w < rt->limit ? w : rt->limit;
}

static void wait_until(rt_t *rt, uint64_t until_us)
{
    if (rt->wait != NULL) {
        rt->wait(rt->ctx, until_us);
        return;
    }
    while (now(rt) < until_us) {
    }
}

static void throttle_rebase(rt_t *rt)
{
    rt->thr_us = now(rt);
    rt->thr_cycles = machine_cycles(rt->m);
}

/* Turbo off: wall-clock time by which the CPU cycles run since the throttle base are due at 6 MHz. */
static uint64_t throttle_target(const rt_t *rt)
{
    uint64_t c = machine_cycles(rt->m) - rt->thr_cycles;
    return rt->thr_us + (c + RT_AT_MHZ - 1u) / RT_AT_MHZ;
}

void rt_init(rt_t *rt, machine_t *m, uint64_t (*now_us)(void *), void *ctx)
{
    memset(rt, 0, sizeof *rt);
    rt->m = m;
    rt->now_us = now_us;
    rt->ctx = ctx;
    rt->turbo = true;
    rt->clk_us = now(rt);
    rt->dev0 = machine_device_time(m);
    rt->limit = UINT64_MAX;
    rt->rate_q16 = RT_RATE_ONE;
    throttle_rebase(rt);
    rt->win_us = rt->thr_us;
    rt->win_cycles = rt->thr_cycles;
    machine_set_time_source(m, rt_time, rt);
}

void rt_set_wait(rt_t *rt, rt_wait_fn wait)
{
    rt->wait = wait;
}

void rt_set_turbo(rt_t *rt, bool turbo)
{
    rt->turbo = turbo;
    throttle_rebase(rt);
}

/* CPU budget for dist device cycles at the measured rate (turbo) or 1:1 (turbo off: 132/105 CPU cycles per device cycle = 6 MHz / 4.7727 MHz), clamped to [1, max]. */
static uint32_t budget_for(const rt_t *rt, uint64_t dist, uint32_t max_cycles)
{
    if (dist >= max_cycles * (uint64_t)RATE_MAX / RT_RATE_ONE)
        return max_cycles; /* also UINT64_MAX (no event) - and no overflow below */
    uint64_t b = rt->turbo ? (dist * rt->rate_q16) >> 16 : dist * RT_AT_CPU_NUM / RT_AT_CPU_DEN;
    if (b > max_cycles)
        b = max_cycles;
    return b == 0u ? 1u : (uint32_t)b;
}

static void update_rate(rt_t *rt, uint32_t ran, uint64_t us)
{
    rt->acc_cycles += ran;
    rt->acc_us += us;
    if (rt->acc_us < RATE_WINDOW_US)
        return;
    uint64_t dev = rt->acc_us * RT_CPU_NUM / RT_CPU_DEN;
    uint64_t r = (rt->acc_cycles << 16) / dev;
    rt->rate_q16 = (uint32_t)(r < RATE_MIN ? RATE_MIN : r > RATE_MAX ? RATE_MAX : r);
    rt->acc_cycles = 0u;
    rt->acc_us = 0u;
}

/* IRQ0 still pending (and not masked) or in service: the guest has not finished the last timer tick. */
static bool irq0_busy(const machine_t *m)
{
    return ((m->pic.irr & ~m->pic.imr) & 1u) != 0u || (m->pic.isr & 1u) != 0u;
}

static void stats_window(rt_t *rt)
{
    uint64_t t = now(rt);
    uint64_t span = t - rt->win_us;
    if (span < STATS_WINDOW_US)
        return;
    uint64_t c = machine_cycles(rt->m) - rt->win_cycles;
    uint64_t halt = rt->win_halt_us < span ? rt->win_halt_us : span;
    rt->st.cycles_per_s = (uint32_t)(c * 1000000u / span);
    rt->st.run_cycles_per_s = span > halt ? (uint32_t)(c * 1000000u / (span - halt)) : 0u;
    rt->st.busy_permille = (uint32_t)((span - halt) * 1000u / span);
    rt->win_us = t;
    rt->win_cycles = machine_cycles(rt->m);
    rt->win_halt_us = 0u;
}

uint32_t rt_step(rt_t *rt, uint32_t max_cycles)
{
    if (max_cycles == 0u)
        return 0u;
    machine_t *m = rt->m;

    /* Turbo off with the CPU too far ahead (the wait hook returned early): no slice, wait again (decision 1). */
    if (!rt->turbo) {
        uint64_t target = throttle_target(rt);
        if (target > now(rt) + RT_THROTTLE_LEAD_US) {
            wait_until(rt, target);
            stats_window(rt);
            return 0u;
        }
    }

    /* Slice plan (decisions 1 and 2): behind the wall clock -> exactly up to the next event (or held before a rising
     * timer edge while IRQ0 is busy or its last EOI is too recent), full budget; else up to the wall-clock time of the
     * next event at the estimated rate, the devices free to follow the wall clock. */
    bool busy = irq0_busy(m);
    if (rt->irq0_was_busy && !busy)
        rt->eoi_cycles = machine_cycles(m); /* the timer interrupt ended in the last slice (slices end at its EOI) */
    rt->irq0_was_busy = busy;
    uint64_t w = capped_wall(rt);
    uint64_t d = machine_device_time(m);
    uint64_t ev = machine_cycles_to_event(m);
    uint64_t edge = ev == UINT64_MAX ? UINT64_MAX : d + ev;
    uint32_t budget;
    bool was_holding = rt->holding;
    rt->holding = false;
    if (edge <= w) {
        budget = max_cycles;
        bool rising_timer_edge = ev == machine_cycles_to_timer_edge(m) && !pit_out(&m->pit, 0u);
        uint64_t hold_max = 0u;
        bool too_soon = false;
        uint64_t gap_left = 0u;
        if (rising_timer_edge) {
            /* Both bounds follow the channel-0 period (decision 2): the hold at most one period of cycle-locked guest
             * cycles, the EOI gap at most a quarter period of guest cycles at the current rate - so a fast timer
             * (games, PC speaker) still catches up. A halted CPU has finished unwinding: no gap. Too soon after the
             * last timer EOI, the handler may still be unwinding with IF = 1 (DOSX). */
            uint64_t period_dev = (uint64_t)m->pit.ch[0].reload * 4u;
            hold_max = period_dev * RT_AT_CPU_NUM / RT_AT_CPU_DEN;
            if (hold_max > RT_HOLD_MAX_CYCLES)
                hold_max = RT_HOLD_MAX_CYCLES;
            uint64_t gap = (rt->turbo ? (period_dev * rt->rate_q16) >> 16 : hold_max) / 4u;
            if (gap > RT_CATCHUP_EOI_GAP)
                gap = RT_CATCHUP_EOI_GAP;
            uint64_t since = machine_cycles(m) - rt->eoi_cycles;
            too_soon = rt->free_ticks == 0u && !m->cpu.halted && since < gap;
            if (too_soon)
                gap_left = gap - since;
        }
        if (rising_timer_edge && (busy || too_soon)) {
            if (!was_holding || rt->hold_edge != edge) { /* a new hold (or the PIT was reprogrammed) */
                rt->hold_edge = edge;
                rt->hold_dev0 = d;
                rt->hold_cyc0 = machine_cycles(m);
                rt->hold_steps = 0u;
            }
            /* bounded in guest cycles, not by the device distance to the edge (one PIT clock in mode 2) */
            if (machine_cycles(m) - rt->hold_cyc0 < hold_max && rt->hold_steps < RT_HOLD_MAX_STEPS) {
                rt->holding = true; /* devices cycle-locked, clamped to one cycle before the edge */
                if (!busy && gap_left < budget)
                    budget = (uint32_t)gap_left; /* a gap hold: the slice ends with the gap (fast timers) */
            }
            else if (busy)
                rt->st.ticks_forced++; /* a full tick period of guest cycles (or the slice bound): deliver */
            else
                rt->st.gaps_cut++; /* the EOI gap reached the hold bound */
        }
        if (rising_timer_edge && !rt->holding && rt->free_ticks != 0u)
            rt->free_ticks--; /* this step releases one of the ticks a block allowed without the gap */
        rt->limit = rt->holding ? edge - 1u : edge;
        if (!busy && !rt->holding) {
            /* the timer interrupt is idle: only deliver the event, the guest's own code waits (decision 2) */
            machine_sync_devices(m);
            stats_window(rt);
            return 0u;
        }
        m->exit_on_timer_eoi = true; /* run the timer handler, end the slice at its EOI */
    } else {
        rt->limit = UINT64_MAX;
        budget = budget_for(rt, edge == UINT64_MAX ? UINT64_MAX : edge - w, max_cycles);
    }

    uint32_t blocks = rt->st.blocks;
    uint64_t t0 = now(rt);
    uint32_t ran = machine_run_cpu(m, budget);
    m->exit_on_timer_eoi = false;
    uint64_t t1 = now(rt);
    bool halted = ran < budget && m->cpu.halted;
    if (!halted && t1 >= t0 && rt->st.blocks == blocks && edge > w)
        update_rate(rt, ran, t1 - t0); /* a slice with a block in it (or a catch-up slice) says nothing about the rate */

    if (rt->holding)
        rt->hold_steps++;

    if (halted) {
        /* Turbo off: the cycles run before the HLT are throttled first (so "while running" reads 6 MHz). */
        if (!rt->turbo) {
            uint64_t target = throttle_target(rt);
            if (t1 < target) {
                wait_until(rt, target);
                t1 = now(rt);
            }
        }
        /* Skip ahead to the next device event in wall time (at most 1 ms, so the caller polls USB and the console). */
        uint64_t until = t1 + RT_HALT_WAIT_MAX_US;
        uint64_t e = machine_cycles_to_event(m);
        if (e != UINT64_MAX) {
            wall_dev(rt); /* fresh clock reference for dev_to_us */
            uint64_t at = dev_to_us(rt, machine_device_time(m) + e);
            if (at < until)
                until = at;
        }
        if (until > t1 && rt->limit == UINT64_MAX) {
            wait_until(rt, until);
            rt->st.halt_waits++;
        }
        machine_sync_devices(m);
        uint64_t t2 = now(rt);
        if (t2 > t1)
            rt->win_halt_us += t2 - t1;
        throttle_rebase(rt); /* halted time is not owed to the CPU */
    } else if (!rt->turbo) {
        /* Turbo off: wait until the wall clock has caught up with the cycles run (6 MHz). */
        uint64_t target = throttle_target(rt);
        uint64_t t = now(rt);
        if (t < target)
            wait_until(rt, target);
        else if (t - target > RT_THROTTLE_SLACK_US)
            throttle_rebase(rt); /* too slow for 6 MHz: no sprint later */
    }

    stats_window(rt);
    return ran;
}

void rt_after_block(rt_t *rt)
{
    rt->st.blocks++;
    uint64_t w = capped_wall(rt);
    uint64_t d = machine_device_time(rt->m);
    uint64_t ev = machine_cycles_to_event(rt->m);
    rt->free_ticks = 0u;
    if (ev != UINT64_MAX && d + ev <= w) {
        rt->free_ticks = RT_BLOCK_FREE_TICKS; /* the backlog's first ticks may come without the EOI gap (decision 2) */
        rt->limit = d + ev; /* catch up from here, one event per slice */
        rt->holding = false;
        if (rt->m->in_slice) {
            /* End the slice: the backlog first (back-to-back blocks, decision 2). Its end sync must not deliver the
             * next event yet - a timer request still pending (e.g. raised just before the block, in an STI shadow)
             * would be withdrawn by a falling edge before the CPU could take it; the next step delivers it. */
            cpu_request_exit(&rt->m->cpu);
            rt->limit = d;
        }
    }
    throttle_rebase(rt);
}

void rt_stats(const rt_t *rt, rt_stats_t *out)
{
    *out = rt->st;
    out->rate_q16 = rt->rate_q16;
    out->turbo = rt->turbo;
}
