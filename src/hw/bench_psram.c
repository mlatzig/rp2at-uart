/* bench_psram.c - bench command group `p`: PSRAM (APS6404L, CS1 GP1) over QPI on the shared bus, diagnosis, timing
 * sweeps, soak. Every command ends with exactly one "ok: ..." / "FAIL: ..." line (tools/uartctl.py waits for it). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rp2atu/port/bench.h"
#include "rp2atu/port/bench_nor.h"
#include "rp2atu/port/bench_psram.h"
#include "rp2atu/port/board_clock.h"
#include "rp2atu/port/nor_spi.h"
#include "hardware/clocks.h"
#include "hardware/structs/ssi.h"
#include "hardware/vreg.h"
#include "pico/stdlib.h"
#include "rp2atu/port/qspi_bus.h"
#include "rp2atu/psram/clock_plan.h"
#include "rp2atu/psram/psram_cmd.h"
#include "rp2atu/psram/psram_prog.h"
#include "rp2atu/psram/psram_scan.h"
#include "rp2atu/psram/psram_test.h"

static ru_clock_plan_t plan;     /* PSRAM timing: the operating point at ps_level */
static ru_clock_plan_t nor_plan; /* NOR timing: the operating point at nor_level */
/* U2: `p safe` / `p normal` and `n safe` / `n normal` switch the PSRAM's and the NOR's timing level (clock_plan.h) */
static ru_qspi_level_t ps_level = RU_QSPI_NORMAL, nor_level = RU_QSPI_NORMAL;
static bool cs_in_program = true; /* `p layout`: 2-bit side-set layout first */
static ru_pp_qpi_cfg_t cfg;
static ru_pp_qpi_info_t qinfo;
static uint32_t seed = 1u;
static uint8_t last_id[8];
static bool have_id;

static uint32_t ms_now(void)
{
    return to_ms_since_boot(get_absolute_time());
}

static unsigned vreg_mv(void)
{
    unsigned v = (unsigned)vreg_get_voltage();
    return v <= 15u ? 550u + 50u * v : 0u;
}

static const char *level_name(ru_qspi_level_t l)
{
    return l == RU_QSPI_SAFE ? "safe" : "normal";
}

/* plan and nor_plan for the current clk_sys at the selected levels; false = no operating point (plans unchanged) */
static bool make_plans(void)
{
    const uint32_t khz = clock_get_hz(clk_sys) / 1000u;
    ru_clock_plan_t p, n;
    if (!ru_clock_plan_make_level(khz, ps_level, &p) || !ru_clock_plan_make_level(khz, nor_level, &n)) {
        printf("warning: clk_sys %lu Hz is no operating point\n", (unsigned long)clock_get_hz(clk_sys));
        return false;
    }
    plan = p;
    nor_plan = n;
    return true;
}

/* the plan's timing (operating point) with the selected layout */
static ru_pp_qpi_cfg_t plan_cfg(void)
{
    ru_pp_qpi_cfg_t c;
    c.rd_period = plan.psram_period;
    c.wr_period = plan.psram_wr_period;
    c.sample = plan.psram_sample;
    c.sync_bypass = plan.psram_sync_bypass;
    c.cs_in_program = cs_in_program;
    c.cs_high = plan.psram_cs_high;
    return c;
}

/* cfg = the plan's timing (start, clock change, `p use default`); `p use` overrides it */
static void cfg_from_plan(void)
{
    cfg = plan_cfg();
}

static uint32_t cfg_burst(const ru_pp_qpi_cfg_t *c)
{
    return ru_psram_max_burst_periods(clock_get_hz(clk_sys), c->wr_period, c->rd_period);
}

static void print_clock_line(const char *prefix)
{
    uint32_t sys = clock_get_hz(clk_sys);
    unsigned mv = vreg_mv();
    unsigned div = (unsigned)ssi_hw->baudr;
    uint32_t fl = div ? sys / div : 0u;
    printf("%sclock %lu MHz (clk_sys %lu Hz, PLL %lu MHz / %u / %u, core %u.%02u V, flash SCK %lu.%01lu MHz = sys/%u, "
           "clk_peri %lu Hz)\n",
           prefix, (unsigned long)(sys / 1000000u), (unsigned long)sys, (unsigned long)(plan.vco_khz / 1000u),
           plan.postdiv1, plan.postdiv2, mv / 1000u, (mv % 1000u) / 10u, (unsigned long)(fl / 1000000u),
           (unsigned long)(fl / 100000u % 10u), div, (unsigned long)clock_get_hz(clk_peri));
}

void bench_print_id(const uint8_t id[8])
{
    printf("ID bytes:");
    for (unsigned i = 0; i < 8u; i++)
        printf(" %02X", id[i]);
    printf(" (MF %02Xh, KGD %02Xh)\n", id[0], id[1]);
}

static void print_pads(void)
{
    ru_pp_pads_t p;
    ru_pp_pads_get(&p);
    printf("pads: SCK %u mA %s, SIO %u mA %s, Schmitt %s\n", p.sck_ma, p.sck_fast ? "fast" : "slow", p.sio_ma,
           p.sio_fast ? "fast" : "slow", p.schmitt ? "on" : "off");
}

static void print_cfg(void)
{
    uint32_t sys = clock_get_hz(clk_sys);
    printf("QPI: read N %u (SCK %lu.%02lu MHz), write N %u, sample %u, synchronisers %s, layout %s, CS high %u clocks, "
           "burst %lu (test %lu)\n",
           cfg.rd_period, (unsigned long)(sys / cfg.rd_period / 1000000u),
           (unsigned long)(sys / cfg.rd_period / 10000u % 100u), cfg.wr_period, cfg.sample,
           cfg.sync_bypass ? "bypassed" : "on", cfg.cs_in_program ? "cs (2-bit side-set)" : "soft (software CS)",
           cfg.cs_high, (unsigned long)cfg_burst(&cfg), (unsigned long)ru_psram_pow2_burst(cfg_burst(&cfg)));
}

/* ---- QPI on demand ---- */

static bool qpi_up(void)
{
    if (ru_pp_qpi_active())
        return true;
    if (!ru_pp_qpi_begin(&cfg, &qinfo)) {
        memcpy(last_id, qinfo.id, sizeof last_id);
        have_id = true;
        bench_print_id(qinfo.id);
        printf("FAIL: QPI start (bad ID or program not buildable)\n");
        return false;
    }
    memcpy(last_id, qinfo.id, sizeof last_id);
    have_id = true;
    return true;
}

bool bench_nor_apply_plan(void)
{
    return ru_ns_set_timing(nor_plan.nor_period, nor_plan.nor_period, nor_plan.nor_sample, nor_plan.nor_sync_bypass);
}

bool bench_nor_set_level(ru_qspi_level_t level)
{
    const ru_qspi_level_t old = nor_level;
    nor_level = level;
    if (!make_plans()) {
        nor_level = old;
        return false;
    }
    return bench_nor_apply_plan();
}

bool bench_nor_normal_timing(unsigned *period, unsigned *sample, bool *sync_bypass)
{
    ru_clock_plan_t n;
    if (!ru_clock_plan_make_level(clock_get_hz(clk_sys) / 1000u, RU_QSPI_NORMAL, &n))
        return false;
    *period = n.nor_period;
    *sample = n.nor_sample;
    *sync_bypass = n.nor_sync_bypass;
    return true;
}

const char *bench_nor_level_name(void)
{
    return level_name(nor_level);
}

bool bench_qpi_up(void)
{
    return qpi_up();
}

uint32_t bench_qpi_burst(void)
{
    return ru_psram_pow2_burst(cfg_burst(&cfg));
}

/* ---- whole-chip pattern scan ---- */

typedef bool (*rd_fn)(uint32_t, uint8_t *, uint32_t);
typedef bool (*wr_fn)(uint32_t, const uint8_t *, uint32_t);

static bool scan_chip(rd_fn rd, wr_fn wr, void (*sync)(void), uint32_t burst, ru_psram_scan_t *s, uint32_t *ms_w,
                      uint32_t *ms_r, uint32_t total)
{
    uint8_t buf[RU_PSRAM_MAX_XFER];
    ru_psram_scan_init(s, seed++);
    uint32_t t0 = ms_now();
    for (uint32_t a = 0; a < total; a += burst) {
        ru_psram_scan_fill(s, buf, a, burst);
        if (!wr(a, buf, burst)) {
            printf("transfer refused at %06lXh\n", (unsigned long)a);
            return false;
        }
    }
    if (sync)
        sync();
    uint32_t t1 = ms_now();
    for (uint32_t a = 0; a < total; a += burst) {
        if (!rd(a, buf, burst)) {
            printf("transfer refused at %06lXh\n", (unsigned long)a);
            return false;
        }
        ru_psram_scan_check(s, a, buf, burst);
    }
    *ms_w = t1 - t0;
    *ms_r = ms_now() - t1;
    return true;
}

static void print_scan(const ru_psram_scan_t *s)
{
    if (s->errors == 0u)
        return;
    for (unsigned i = 0; i < s->kept; i++)
        printf("  %06lXh want %02Xh got %02Xh (xor %02Xh)\n", (unsigned long)s->first[i].addr, s->first[i].want,
               s->first[i].got, s->first[i].want ^ s->first[i].got);
    printf("  wrong bits per data bit 7..0 (SIO = bit & 3; 7..4 first nibble):");
    for (int b = 7; b >= 0; b--)
        printf(" %lu", (unsigned long)s->bit_err[b]);
    printf("\n  errors with address bit k set, k = 22..0:");
    for (int k = RU_PSRAM_SCAN_ADDR_BITS - 1; k >= 0; k--)
        printf(" %lu", (unsigned long)s->addr_one[k]);
    printf("\n");
}

static void cmd_scan_result(const char *name, bool done, const ru_psram_scan_t *s, uint32_t ms_w, uint32_t ms_r)
{
    char d[160];
    if (!done) {
        printf("FAIL: %s transfer refused\n", name);
        return;
    }
    print_scan(s);
    ru_psram_scan_describe(s, d, sizeof d);
    printf("%s: %s %s (seed %lu, write %lu ms, read %lu ms)\n", s->errors == 0u ? "ok" : "FAIL", name, d,
           (unsigned long)s->seed, (unsigned long)ms_w, (unsigned long)ms_r);
}

/* ---- commands ---- */

static void cmd_id(const char *arg)
{
    uint32_t mhz = (uint32_t)strtoul(arg, NULL, 10), hz;
    uint8_t id[8];
    bool ok = ru_pp_read_id(mhz * 1000000u, id, &hz);
    memcpy(last_id, id, sizeof last_id);
    have_id = true;
    printf("read ID %s at %lu Hz\n", mhz ? "SPI0" : "bit-banged", (unsigned long)hz);
    bench_print_id(id);
    printf("%s: p id MF %02Xh KGD %02Xh\n", ok ? "ok" : "FAIL", id[0], id[1]);
}

static void cmd_spi(const char *arg)
{
    uint32_t mhz = (uint32_t)strtoul(arg, NULL, 10);
    if (mhz == 0u)
        mhz = 10u;
    uint8_t id[8];
    uint32_t hz;
    bool id_ok = ru_pp_read_id(0u, id, &hz);
    bench_print_id(id);
    if (!id_ok) {
        printf("FAIL: p spi bad ID\n");
        return;
    }
    hz = ru_pp_spi_begin(mhz * 1000000u);
    uint32_t burst = ru_pp_spi_burst();
    printf("SPI mode at %lu Hz, %lu bytes per transaction, read %s\n", (unsigned long)hz, (unsigned long)burst,
           hz <= 33000000u ? "03h" : "0Bh");
    if (burst == 0u) {
        ru_pp_spi_end();
        printf("FAIL: p spi SCK too slow for tCEM\n");
        return;
    }
    ru_psram_scan_t s;
    uint32_t mw = 0, mr = 0;
    bool done = scan_chip(ru_pp_spi_read, ru_pp_spi_write, NULL, burst, &s, &mw, &mr, RU_PSRAM_SIZE);
    ru_pp_spi_end();
    char name[32];
    snprintf(name, sizeof name, "p spi %lu Hz", (unsigned long)hz);
    cmd_scan_result(name, done, &s, mw, mr);
}

static void cmd_qpi(void)
{
    if (!qpi_up())
        return;
    print_cfg();
    ru_psram_scan_t s;
    uint32_t mw = 0, mr = 0;
    (void)ru_pp_qpi_rx_stalled();
    bool done = scan_chip(ru_pp_qpi_read, ru_pp_qpi_write, ru_pp_qpi_sync, ru_psram_pow2_burst(cfg_burst(&cfg)), &s, &mw, &mr, RU_PSRAM_SIZE);
    printf("RX FIFO stalls: %s\n", ru_pp_qpi_rx_stalled() ? "yes" : "no");
    cmd_scan_result("p qpi", done, &s, mw, mr);
}

static bool st_read(void *ctx, uint32_t addr, uint8_t *dst, uint32_t n)
{
    (void)ctx;
    return ru_pp_qpi_read(addr, dst, n);
}

static bool st_write(void *ctx, uint32_t addr, const uint8_t *src, uint32_t n)
{
    (void)ctx;
    return ru_pp_qpi_write(addr, src, n);
}

static void cmd_selftest(void)
{
    if (!qpi_up())
        return;
    ru_psram_test_io_t io = {st_read, st_write, NULL, RU_PSRAM_SIZE, ru_psram_pow2_burst(cfg_burst(&cfg))};
    ru_psram_test_result_t r;
    char d[160];
    uint32_t t0 = time_us_32();
    bool ok = ru_psram_test_run(&io, &r);
    uint32_t us = time_us_32() - t0;
    ru_psram_test_describe(&r, d, sizeof d);
    /* tCEM guard at the driver's full burst (after the test: it overwrites PSRAM contents) */
    bool cs_ok = bench_tcem_guard(cfg_burst(&cfg));
    printf("%s: p selftest %s, CS low %s (%lu bytes, %lu.%03lu ms)\n", ok && cs_ok ? "ok" : "FAIL", d,
           cs_ok ? "within budget" : "OVER BUDGET", (unsigned long)r.bytes, (unsigned long)(us / 1000u),
           (unsigned long)(us % 1000u));
}

/* Start-up check: QPI on, the short memory test (patterns + address walk, overwrites the PSRAM),
 * QPI off again (the bench starts with the PSRAM path off). false = no QPI start or a wrong byte -> red blink code 1. */
bool bench_psram_start_check(void)
{
    uint32_t t0 = time_us_32();
    bool ok = ru_pp_qpi_begin(&cfg, &qinfo);
    memcpy(last_id, qinfo.id, sizeof last_id);
    have_id = true;
    if (!ok) {
        printf("psram FAILED: no QPI start (ID %02X %02X)\n", qinfo.id[0], qinfo.id[1]);
        return false;
    }
    ru_psram_test_io_t io = {st_read, st_write, NULL, RU_PSRAM_SIZE, ru_psram_pow2_burst(cfg_burst(&cfg))};
    ru_psram_test_result_t r;
    char d[160];
    ok = ru_psram_test_run(&io, &r);
    ru_pp_qpi_end();
    ru_psram_test_describe(&r, d, sizeof d);
    printf("psram self test %s (%lu ms)\n", d, (unsigned long)((time_us_32() - t0) / 1000u));
    return ok;
}

static void cmd_info(void)
{
    print_clock_line("");
    printf("QSPI level: PSRAM %s, NOR %s (p safe|normal, n safe|normal)\n", level_name(ps_level), level_name(nor_level));
    print_cfg();
    print_pads();
    printf("bus: owner %s, hand-overs %lu, contract violations %lu\n", ru_bus_owner == RU_BUS_PSRAM ? "PSRAM"
           : ru_bus_owner == RU_BUS_NOR ? "NOR" : "GPIO", (unsigned long)ru_bus_handovers,
           (unsigned long)ru_bus_violations);
    printf("PSRAM path: %s\n", ru_pp_qpi_active() ? "QPI" : ru_pp_spi_active() ? "SPI" : "off (pins GPIO)");
    if (have_id)
        bench_print_id(last_id);
    printf("ok: p info\n");
}

static void cmd_pads(const char *arg)
{
    ru_pp_pads_t p;
    while (*arg == ' ')
        arg++;
    if (strcmp(arg, "default") == 0) {
        ru_pp_pads_default(&p);
        ru_pp_pads_set(&p);
    } else if (*arg != '\0') {
        unsigned v[5];
        const char *q = arg;
        for (unsigned i = 0; i < 5u; i++) {
            char *e;
            v[i] = (unsigned)strtoul(q, &e, 10);
            if (e == q) {
                printf("FAIL: p pads <sck mA> <sck fast 0/1> <sio mA> <sio fast 0/1> <schmitt 0/1> | default\n");
                return;
            }
            q = e;
        }
        p.sck_ma = (uint8_t)v[0];
        p.sck_fast = v[1] != 0u;
        p.sio_ma = (uint8_t)v[2];
        p.sio_fast = v[3] != 0u;
        p.schmitt = v[4] != 0u;
        ru_pp_pads_set(&p);
    }
    print_pads();
    printf("ok: p pads\n");
}

/* p use N d on|bypass | p use default: QPI read period N (= write period), sample slot d, synchronisers; reloaded
 * at once if QPI is active */
static void cmd_use(const char *arg)
{
    ru_pp_qpi_cfg_t c = cfg;
    while (*arg == ' ')
        arg++;
    if (strcmp(arg, "default") == 0) {
        c = plan_cfg();
    } else {
        char *e;
        unsigned n = (unsigned)strtoul(arg, &e, 10);
        unsigned d = (unsigned)strtoul(e, &e, 10);
        while (*e == ' ')
            e++;
        bool on = strncmp(e, "on", 2) == 0, by = strncmp(e, "bypass", 6) == 0;
        if (n == 0u || (!on && !by)) {
            printf("FAIL: p use N d on|bypass | p use default\n");
            return;
        }
        c.rd_period = n;
        c.wr_period = n;
        c.sample = d;
        c.sync_bypass = by;
    }
    ru_psram_prog_params_t pp = {c.wr_period, c.rd_period, c.sample, c.cs_in_program, c.cs_high};
    ru_psram_prog_t t;
    if (!ru_psram_prog_build(&pp, &t) || cfg_burst(&c) < 32u) {
        printf("FAIL: p use: not buildable (N 4..%u, d < 2N) or burst < 32\n", ru_psram_prog_period_max(c.cs_in_program));
        return;
    }
    if (ru_pp_qpi_active() && !ru_pp_qpi_reload(&c, &qinfo)) {
        printf("FAIL: p use: reload failed\n");
        return;
    }
    cfg = c;
    print_cfg();
    printf("ok: p use\n");
}

/* p safe | p normal: the PSRAM timing of the clock plan's safe / normal level (U2); reloaded at once if QPI is active.
 * Replaces a `p use` timing. */
static void cmd_level(ru_qspi_level_t level)
{
    const ru_qspi_level_t old = ps_level;
    ps_level = level;
    if (!make_plans()) {
        ps_level = old;
        printf("FAIL: p %s: no operating point\n", level_name(level));
        return;
    }
    ru_pp_qpi_cfg_t c = plan_cfg();
    if (ru_pp_qpi_active() && !ru_pp_qpi_reload(&c, &qinfo)) {
        printf("FAIL: p %s: reload failed\n", level_name(level));
        return;
    }
    cfg = c;
    print_cfg();
    printf("ok: p %s (PSRAM N %u d %u %s)\n", level_name(level), cfg.rd_period, cfg.sample,
           cfg.sync_bypass ? "bypass" : "on");
}

/* numbers after the command: [KB] [N...] */
static unsigned parse_nums(const char *arg, unsigned *v, unsigned max)
{
    unsigned n = 0;
    while (n < max) {
        char *e;
        unsigned long x = strtoul(arg, &e, 10);
        if (e == arg)
            break;
        v[n++] = (unsigned)x;
        arg = e;
    }
    return n;
}

/* the N list from v[first..] (only 4 .. the layout's maximum), default 12 10 9 8 7 6 5 4 */
static unsigned margin_ns(const unsigned *v, unsigned nv, unsigned first, unsigned *ns)
{
    static const unsigned def[] = {12u, 10u, 9u, 8u, 7u, 6u, 5u, 4u};
    unsigned pmax = ru_psram_prog_period_max(cs_in_program), k = 0;
    if (nv > first) {
        for (unsigned i = first; i < nv && k < 16u; i++)
            if (v[i] >= RU_PSRAM_PROG_PERIOD_MIN && v[i] <= pmax)
                ns[k++] = v[i];
        return k;
    }
    for (unsigned i = 0; i < sizeof def / sizeof def[0]; i++)
        ns[k++] = def[i];
    return k;
}

/* p margin [KB] [REPS] [N...] | p margin write [KB] [N...]: base = the plan's timing; cfg is loaded again afterwards */
static void cmd_margin(const char *arg)
{
    while (*arg == ' ')
        arg++;
    bool wr = strncmp(arg, "write", 5) == 0;
    unsigned v[17], ns[16];
    unsigned nv = parse_nums(wr ? arg + 5 : arg, v, 17u);
    uint32_t kb = nv > 0u && v[0] > 0u ? v[0] : 64u;
    unsigned reps = !wr && nv > 1u && v[1] > 0u ? v[1] : 1u;
    if (kb > 8192u)
        kb = 8192u;
    unsigned nn = margin_ns(v, nv, wr ? 1u : 2u, ns);
    if (!qpi_up())
        return;
    ru_pp_qpi_cfg_t base = plan_cfg();
    uint32_t t0 = ms_now();
    bool ok = wr ? bench_margin_write(&base, kb, ns, nn) : bench_margin_read(&base, kb, reps, ns, nn);
    (void)ru_pp_qpi_reload(&cfg, &qinfo);
    printf("%s: p margin%s %lu KB (%lu ms)\n", ok ? "ok" : "FAIL", wr ? " write" : "", (unsigned long)kb,
           (unsigned long)(ms_now() - t0));
}

static void cmd_speed(void)
{
    if (!qpi_up())
        return;
    print_cfg();
    bool ok = bench_speed(&cfg);
    printf("%s: p speed%s\n", ok ? "ok" : "FAIL", ok ? "" : " (a transaction longer than tCEM)");
}

/* p soak MIN: 8 MB pattern write/read passes with a new seed each, at the current timing, until MIN minutes are up */
static void cmd_soak(const char *arg)
{
    uint32_t min = (uint32_t)strtoul(arg, NULL, 10);
    if (min == 0u)
        min = 1u;
    if (!qpi_up())
        return;
    print_cfg();
    const uint32_t t0 = ms_now(), until = t0 + min * 60000u;
    uint32_t passes = 0, errors = 0, bad = 0;
    while ((int32_t)(ms_now() - until) < 0) {
        ru_psram_scan_t s;
        uint32_t mw, mr;
        if (!scan_chip(ru_pp_qpi_read, ru_pp_qpi_write, ru_pp_qpi_sync, ru_psram_pow2_burst(cfg_burst(&cfg)), &s, &mw,
                       &mr, RU_PSRAM_SIZE)) {
            printf("FAIL: p soak transfer refused\n");
            return;
        }
        passes++;
        errors += s.errors;
        bad += s.errors != 0u;
        if (s.errors != 0u)
            print_scan(&s);
        printf("soak pass %lu: %lu errors (seed %lu), total %lu, %lu s\n", (unsigned long)passes,
               (unsigned long)s.errors, (unsigned long)s.seed, (unsigned long)errors,
               (unsigned long)((ms_now() - t0) / 1000u));
    }
    printf("%s: soak done: %lu passes x 8 MB, %lu errors (%lu passes with errors), %lu min\n", errors == 0u ? "ok" : "FAIL",
           (unsigned long)passes, (unsigned long)errors, (unsigned long)bad, (unsigned long)min);
}

/* p mtest [KB] [ro]: KB written and read with the current timing (cfg), or (ro) written with the plan's timing and
 * read with cfg */
static void cmd_mtest(const char *arg)
{
    unsigned v[1];
    bool ro = strstr(arg, "ro") != NULL;
    uint32_t kb = parse_nums(arg, v, 1u) == 1u && v[0] > 0u ? v[0] : 1024u;
    if (kb > 8192u)
        kb = 8192u;
    if (!qpi_up())
        return;
    ru_pp_qpi_cfg_t base = plan_cfg();
    ru_psram_scan_t s;
    bool st = false;
    char d[160];
    print_cfg();
    bool done = bench_mtest(&cfg, &base, kb, ro, &s, &st);
    if (!done) {
        (void)ru_pp_qpi_reload(&cfg, &qinfo);
        printf("FAIL: p mtest transfer refused / not loadable\n");
        return;
    }
    print_scan(&s);
    ru_psram_scan_describe(&s, d, sizeof d);
    printf("%s: p mtest %s N %u d %u %s: %s%s\n", s.errors == 0u ? "ok" : "FAIL", ro ? "read-only (written at plan)" : "write+read",
           cfg.rd_period, cfg.sample, cfg.sync_bypass ? "bypass" : "on", d, st ? " (RX FIFO stalls)" : "");
}

static void cmd_layout(const char *arg)
{
    while (*arg == ' ')
        arg++;
    if (strcmp(arg, "cs") == 0 || strcmp(arg, "soft") == 0) {
        bool want = arg[0] == 'c';
        if (want != cs_in_program && ru_pp_qpi_active())
            ru_pp_qpi_end(); /* the next QPI command loads the other layout */
        cs_in_program = want;
        cfg.cs_in_program = want;
    } else if (*arg != '\0') {
        printf("FAIL: p layout cs|soft\n");
        return;
    }
    printf("ok: p layout %s\n", cs_in_program ? "cs" : "soft");
}

static void help_p(void)
{
    printf("  p id [MHz]      reset + read ID in SPI mode (no MHz: bit-banged ~1 MHz, else SPI0)\n"
           "  p spi [MHz]     8 MB pattern write/read in SPI mode through SPI0 (default 10 MHz)\n"
           "  p qpi           QPI on (plan timing), 8 MB pattern write/read\n"
           "  p selftest      short memory test (patterns + address walk) over QPI + tCEM guard\n"
           "  p test [MB]     QPI pattern write/read over MB (1..8, default 8)\n"
           "  p info          clock, QPI timing, pads, path, last ID\n"
           "  p pads [S Sf I If H | default]  pads: SCK mA, SCK fast 0/1, SIO mA, SIO fast 0/1, Schmitt 0/1\n"
           "  p use N d on|bypass | default  QPI read = write period N, sample slot d, synchronisers\n"
           "  p margin [KB] [REPS] [N...]  read sweep: every slot d, synchronisers on/bypass\n"
           "  p margin write [KB] [N...]  write at period N, read back at the plan timing\n"
           "  p speed         1 MB write/read MB/s at the current timing, longest transaction vs tCEM\n"
           "  p soak MIN      8 MB passes with a new seed each for MIN minutes\n"
           "  p mtest [KB] [ro]  KB write+read at the p use timing; ro = written at the plan timing\n"
           "  p pincheck | p pins | p qpidiag | p qpitest | p raw ...  diagnosis (no chip needed for pincheck/pins)\n"
           "  p layout cs|soft  QPI CS in the PIO program or by software\n"
           "  p safe | p normal  PSRAM timing of the clock plan's safe / normal QSPI level (U2)\n");
}

static void cmd_ptest(const char *arg)
{
    unsigned v[1];
    uint32_t mb = parse_nums(arg, v, 1u) == 1u && v[0] > 0u ? v[0] : 8u;
    if (mb > 8u)
        mb = 8u;
    if (!qpi_up())
        return;
    print_cfg();
    ru_psram_scan_t s;
    uint32_t mw = 0, mr = 0;
    (void)ru_pp_qpi_rx_stalled();
    bool done = scan_chip(ru_pp_qpi_read, ru_pp_qpi_write, ru_pp_qpi_sync, ru_psram_pow2_burst(cfg_burst(&cfg)), &s,
                          &mw, &mr, mb << 20);
    char name[24];
    snprintf(name, sizeof name, "p test %lu MB", (unsigned long)mb);
    cmd_scan_result(name, done, &s, mw, mr);
}

static bool word_is(const char *line, const char *cmd)
{
    size_t n = strlen(cmd);
    return strncmp(line, cmd, n) == 0 && (line[n] == ' ' || line[n] == '\0');
}

/* the group entry: argv[0] = "p"; the arguments are joined again to one line (the commands parse their own text) */
static void cmd_p(int argc, char **argv)
{
    char line[120];
    size_t n = 0;
    for (int i = 0; i < argc; i++) {
        size_t l = strlen(argv[i]);
        if (n + l + 2u > sizeof line) {
            bench_fail("p: line too long");
            return;
        }
        if (i > 0)
            line[n++] = ' ';
        memcpy(line + n, argv[i], l);
        n += l;
    }
    line[n] = '\0';
    if (argc < 2) {
        help_p();
        bench_ok("p help");
    } else if (word_is(line, "p id"))
        cmd_id(line + 4);
    else if (word_is(line, "p spi"))
        cmd_spi(line + 5);
    else if (word_is(line, "p qpi"))
        cmd_qpi();
    else if (word_is(line, "p test"))
        cmd_ptest(line + 6);
    else if (word_is(line, "p selftest"))
        cmd_selftest();
    else if (word_is(line, "p use"))
        cmd_use(line + 5);
    else if (word_is(line, "p margin"))
        cmd_margin(line + 8);
    else if (word_is(line, "p speed"))
        cmd_speed();
    else if (word_is(line, "p soak"))
        cmd_soak(line + 6);
    else if (word_is(line, "p mtest"))
        cmd_mtest(line + 7);
    else if (word_is(line, "p info"))
        cmd_info();
    else if (word_is(line, "p pads"))
        cmd_pads(line + 6);
    else if (word_is(line, "p layout"))
        cmd_layout(line + 8);
    else if (word_is(line, "p safe"))
        cmd_level(RU_QSPI_SAFE);
    else if (word_is(line, "p normal"))
        cmd_level(RU_QSPI_NORMAL);
    else if (bench_diag_line(line))
        ;
    else
        bench_fail("unknown p command (p = help)");
}

/* board_clock hook (bus parked, QPI path off): plan, QPI cfg and NOR timing of the new clock */
static void clock_changed(void)
{
    (void)make_plans(); /* the levels stay */
    cfg_from_plan();
    if (!bench_nor_apply_plan())
        printf("warning: NOR timing of the clock plan not buildable, old timing kept\n");
}

void bench_psram_init(void)
{
    ru_pp_pins_gpio(); /* CS1/CS2 high, recovery sequence (QPI F5h/66h/99h, SPI 66h/99h): chip in SPI mode */
    (void)make_plans();
    cfg_from_plan();
    board_clock_add_hook(clock_changed);
    static const bench_cmd_t cmds[] = {
        {"p", cmd_p, "PSRAM commands (p = list)"},
    };
    bench_register(cmds, 1);
}
