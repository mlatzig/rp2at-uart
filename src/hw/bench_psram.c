/* bench_psram.c - bench command group `p`: the PSRAM (APS6404L, CS1 GP1) on the shared 1-bit SPI bus - ID, pattern
 * tests with bit statistics, the firmware's self-test, soak, pads, the bus timing (`p use`, shared with `n use`) and the
 * diagnosis (bench_diag.c). Every command ends with exactly one "ok: ..." / "FAIL: ..." line (tools/uartctl.py waits for
 * it). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rp2atu/port/bench.h"
#include "rp2atu/port/bench_nor.h"
#include "rp2atu/port/bench_psram.h"
#include "rp2atu/port/board_clock.h"
#include "rp2atu/port/nor_spi.h"
#include "rp2atu/port/psram_port.h"
#include "rp2atu/port/spi_bus.h"
#include "hardware/clocks.h"
#include "hardware/structs/ssi.h"
#include "hardware/structs/systick.h"
#include "pico/stdlib.h"
#include "rp2atu/nordrv/nor_cmd.h"
#include "rp2atu/psram/clock_plan.h"
#include "rp2atu/psram/psram_cmd.h"
#include "rp2atu/psram/psram_scan.h"
#include "rp2atu/psram/psram_test.h"
#include "rp2atu/psram/spi_prog.h"

static ru_clock_plan_t plan; /* the operating point of the current clk_sys */
static bool plan_ok;
static ru_bus_cfg_t cfg; /* the bench timing: the plan's, or what `p use` / `n use` set */
static uint32_t seed = 1u;
static uint8_t last_id[8];
static bool have_id;
static uint32_t win_max_cycles, win_max_bytes;

static uint32_t ms_now(void)
{
    return to_ms_since_boot(get_absolute_time());
}

static void mhz_text(uint32_t hz, char *b, size_t n)
{
    snprintf(b, n, "%lu.%02lu MHz", (unsigned long)(hz / 1000000u), (unsigned long)(hz / 10000u % 100u));
}

static void us_text(uint32_t ns, char *b, size_t n)
{
    snprintf(b, n, "%lu.%02lu us", (unsigned long)(ns / 1000u), (unsigned long)(ns / 10u % 100u));
}

/* ---- bus timing ---- */

static bool make_plan(void)
{
    const uint32_t khz = clock_get_hz(clk_sys) / 1000u;
    plan_ok = ru_clock_plan_make(khz, &plan);
    if (!plan_ok)
        printf("warning: clk_sys %lu Hz is no operating point\n", (unsigned long)clock_get_hz(clk_sys));
    return plan_ok;
}

bool bench_bus_plan(ru_bus_cfg_t *c)
{
    if (!plan_ok)
        return false;
    c->period = plan.bus_period;
    c->sample = plan.bus_sample;
    c->sync_bypass = plan.bus_sync_bypass;
    return true;
}

void bench_bus_cfg(ru_bus_cfg_t *c)
{
    *c = cfg;
}

bool bench_bus_use(const ru_bus_cfg_t *c)
{
    if (!ru_bus_begin(c))
        return false;
    cfg = *c;
    bench_nor_timing_changed();
    return true;
}

void bench_bus_text(const ru_bus_cfg_t *c, char *buf, unsigned n)
{
    char f[24];
    mhz_text(c->period ? clock_get_hz(clk_sys) / c->period : 0u, f, sizeof f);
    snprintf(buf, n, "N %u d %u sync %s (%s)", c->period, c->sample, c->sync_bypass ? "bypass" : "on", f);
}

uint32_t bench_psram_burst(void)
{
    return ru_psram_pow2_burst(ru_pp_burst());
}

void bench_cmd_use(const char *cmd, char **w, unsigned n)
{
    ru_bus_cfg_t c = cfg;
    char *e;
    if (n == 1u && strcmp(w[0], "default") == 0) {
        if (!bench_bus_plan(&c)) {
            bench_fail("%s default: no operating point", cmd);
            return;
        }
    } else if (n >= 2u && n <= 3u) {
        c.period = (unsigned)strtoul(w[0], &e, 10);
        if (*e != '\0')
            n = 0u;
        c.sample = (unsigned)strtoul(w[1], &e, 10);
        if (*e != '\0')
            n = 0u;
        c.sync_bypass = n == 3u && strcmp(w[2], "bypass") == 0;
        if (n == 3u && !c.sync_bypass && strcmp(w[2], "on") != 0)
            n = 0u;
    } else {
        n = 0u;
    }
    if (n == 0u) {
        bench_fail("%s N d [on|bypass] | %s default", cmd, cmd);
        return;
    }
    if (!bench_bus_use(&c)) {
        bench_fail("%s: N %u d %u not buildable (N %u..%u, d < 2N)", cmd, c.period, c.sample, RU_SPI_PROG_PERIOD_MIN,
                   RU_SPI_PROG_PERIOD_MAX);
        return;
    }
    char t[64];
    bench_bus_text(&cfg, t, sizeof t);
    const uint32_t rc = ru_ns_read_clocks_max(), hdr = 8u * RU_ND_HDR_MAX;
    bench_ok("%s %s: PSRAM burst %lu, NOR %lu bytes per read (one timing for both chips)", cmd, t,
             (unsigned long)bench_psram_burst(), (unsigned long)(rc > hdr ? (rc - hdr) / 8u : 0u));
}

bool bench_psram_up(const char *cmd)
{
    ru_pp_info_t info;
    const bool ok = ru_pp_begin(&cfg, &info);
    memcpy(last_id, info.id, sizeof last_id);
    have_id = true;
    if (!ok) {
        bench_print_id(info.id);
        if (!ru_psram_id_ok(info.id[0], info.id[1]))
            bench_fail("%s: PSRAM does not answer (bad ID)", cmd);
        else
            bench_fail("%s: bus timing not usable (burst %lu)", cmd, (unsigned long)info.burst);
        return false;
    }
    return true;
}

/* ---- windows ---- */

void bench_tick_start(void)
{
    systick_hw->csr = 0u;
    systick_hw->rvr = 0x00FFFFFFu;
    systick_hw->cvr = 0u;
    systick_hw->csr = 5u; /* processor clock, enabled, no interrupt */
}

void bench_tick_stop(void)
{
    systick_hw->csr = 0u;
}

void bench_win_reset(void)
{
    win_max_cycles = 0u;
    win_max_bytes = 0u;
}

void bench_win_note(uint32_t c, uint32_t bytes)
{
    if (c > win_max_cycles) {
        win_max_cycles = c;
        win_max_bytes = bytes;
    }
}

uint32_t bench_win_max_ns(void)
{
    return (uint32_t)((uint64_t)win_max_cycles * 1000000000u / clock_get_hz(clk_sys));
}

uint32_t bench_win_sck_per_byte_x100(void)
{
    const uint32_t sck = ru_bus_sck_hz();
    if (win_max_bytes == 0u || sck == 0u)
        return 0u;
    return (uint32_t)((uint64_t)win_max_cycles * 100u * sck / ((uint64_t)win_max_bytes * clock_get_hz(clk_sys)));
}

bool bench_ps_read(uint32_t addr, uint8_t *dst, uint32_t n)
{
    if (!ru_pp_read(addr, dst, n))
        return false;
    bench_win_note(ru_bus_cycles, RU_PSRAM_READ_HDR_LEN + n);
    return true;
}

bool bench_ps_write(uint32_t addr, const uint8_t *src, uint32_t n)
{
    if (!ru_pp_write(addr, src, n))
        return false;
    bench_win_note(ru_bus_cycles, RU_PSRAM_WRITE_HDR_LEN + n);
    return true;
}

/* ---- output helpers ---- */

static void print_clock_line(void)
{
    const uint32_t sys = clock_get_hz(clk_sys);
    const unsigned mv = board_clock_vreg_mv();
    const unsigned div = (unsigned)ssi_hw->baudr;
    const uint32_t fl = div ? sys / div : 0u;
    printf("clock %lu MHz (clk_sys %lu Hz, PLL %lu MHz / %u / %u, core %u.%02u V, flash SCK %lu.%01lu MHz = sys/%u, "
           "clk_peri %lu Hz)\n",
           (unsigned long)(sys / 1000000u), (unsigned long)sys, (unsigned long)(plan.vco_khz / 1000u), plan.postdiv1,
           plan.postdiv2, mv / 1000u, (mv % 1000u) / 10u, (unsigned long)(fl / 1000000u),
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
    ru_bus_pads_t p;
    ru_bus_pads_get(&p);
    printf("pads: SCK %u mA %s, MOSI/MISO %u mA %s, Schmitt %s\n", p.sck_ma, p.sck_fast ? "fast" : "slow", p.data_ma,
           p.data_fast ? "fast" : "slow", p.schmitt ? "on" : "off");
}

static void print_bus(void)
{
    ru_bus_cfg_t c, pc;
    unsigned len;
    char t[64], tp[64];
    ru_bus_get(&c, &len);
    bench_bus_text(&c, t, sizeof t);
    if (bench_bus_plan(&pc))
        bench_bus_text(&pc, tp, sizeof tp);
    else
        snprintf(tp, sizeof tp, "none");
    printf("bus: %s, program %u instructions (plan %s), PSRAM burst %lu, NOR %lu SCK clocks per read\n", t, len, tp,
           (unsigned long)bench_psram_burst(), (unsigned long)ru_ns_read_clocks_max());
}

/* ---- pattern tests with bit statistics ---- */

typedef struct {
    ru_psram_scan_t s;
    uint32_t xfers, bad_xfers; /* read transactions, those with a wrong byte */
    uint32_t f10, f01;         /* wrong bits read 0 instead of 1 / 1 instead of 0 */
    uint32_t later, earlier;   /* bad transactions whose whole bit stream is shifted by one bit */
} scan1_t;

static unsigned bit_at(const uint8_t *b, uint32_t k)
{
    return (b[k >> 3] >> (7u - (k & 7u))) & 1u;
}

/* got = want one bit later (later) or one bit earlier (!later), the first / last bit not compared */
static bool shifted(const uint8_t *want, const uint8_t *got, uint32_t n, bool later)
{
    for (uint32_t k = 1u; k < 8u * n; k++)
        if (later ? bit_at(got, k) != bit_at(want, k - 1u) : bit_at(got, k - 1u) != bit_at(want, k))
            return false;
    return true;
}

/* write total bytes of pattern, read them back and compare (statistics in r) */
static bool scan1_run(uint32_t burst, uint32_t total, scan1_t *r)
{
    uint8_t buf[RU_PSRAM_MAX_XFER], want[RU_PSRAM_MAX_XFER];
    memset(r, 0, sizeof *r);
    ru_psram_scan_init(&r->s, seed++);
    for (uint32_t a = 0; a < total; a += burst) {
        ru_psram_scan_fill(&r->s, buf, a, burst);
        if (!bench_ps_write(a, buf, burst)) {
            printf("transfer refused at %06lXh\n", (unsigned long)a);
            return false;
        }
    }
    for (uint32_t a = 0; a < total; a += burst) {
        if (!bench_ps_read(a, buf, burst)) {
            printf("transfer refused at %06lXh\n", (unsigned long)a);
            return false;
        }
        r->xfers++;
        const uint32_t e0 = r->s.errors;
        ru_psram_scan_check(&r->s, a, buf, burst);
        if (r->s.errors == e0)
            continue;
        r->bad_xfers++;
        ru_psram_scan_fill(&r->s, want, a, burst);
        for (uint32_t i = 0; i < burst; i++) {
            const uint8_t x = (uint8_t)(want[i] ^ buf[i]);
            for (unsigned b = 0; b < 8u; b++)
                if ((x >> b) & 1u) {
                    if ((want[i] >> b) & 1u)
                        r->f10++;
                    else
                        r->f01++;
                }
        }
        if (shifted(want, buf, burst, true))
            r->later++;
        else if (shifted(want, buf, burst, false))
            r->earlier++;
    }
    return true;
}

static void scan1_print(const scan1_t *r)
{
    if (r->s.errors == 0u)
        return;
    for (unsigned i = 0; i < r->s.kept; i++)
        printf("  %06lXh want %02Xh got %02Xh (xor %02Xh)\n", (unsigned long)r->s.first[i].addr, r->s.first[i].want,
               r->s.first[i].got, r->s.first[i].want ^ r->s.first[i].got);
    printf("  wrong bits per bit position 7..0 (MSB first on MOSI when written, on MISO when read):");
    for (int b = 7; b >= 0; b--)
        printf(" %lu", (unsigned long)r->s.bit_err[b]);
    printf("\n  read 0 instead of 1: %lu, read 1 instead of 0: %lu; %lu of %lu read transactions wrong, of them "
           "shifted by one bit: %lu later, %lu earlier\n",
           (unsigned long)r->f10, (unsigned long)r->f01, (unsigned long)r->bad_xfers, (unsigned long)r->xfers,
           (unsigned long)r->later, (unsigned long)r->earlier);
    printf("  errors with address bit k set, k = 22..0:");
    for (int k = RU_PSRAM_SCAN_ADDR_BITS - 1; k >= 0; k--)
        printf(" %lu", (unsigned long)r->s.addr_one[k]);
    printf("\n");
}

/* MB/s with two decimals of bytes in us */
static void mbs_text(uint32_t bytes, uint32_t us, char *b, size_t n)
{
    if (us == 0u)
        us = 1u;
    const uint64_t c = (uint64_t)bytes * 100u / us; /* bytes/us = MB/s (10^6) */
    snprintf(b, n, "%lu.%02lu MB/s", (unsigned long)(c / 100u), (unsigned long)(c % 100u));
}

/* 1 MB write and read throughput (no checks) */
static bool speed1(uint32_t burst, uint32_t *us_w, uint32_t *us_r)
{
    static uint8_t buf[RU_PSRAM_MAX_XFER];
    const uint32_t bytes = 1u << 20;
    memset(buf, 0xA5, sizeof buf);
    uint32_t t0 = time_us_32();
    for (uint32_t a = 0; a < bytes; a += burst)
        if (!bench_ps_write(a, buf, burst))
            return false;
    *us_w = time_us_32() - t0;
    t0 = time_us_32();
    for (uint32_t a = 0; a < bytes; a += burst)
        if (!bench_ps_read(a, buf, burst))
            return false;
    *us_r = time_us_32() - t0;
    return true;
}

/* PSRAM up and a burst that fits the CS budget; false = FAIL line printed */
static bool ps_up(const char *cmd, uint32_t *burst)
{
    if (!bench_psram_up(cmd))
        return false;
    *burst = bench_psram_burst();
    if (*burst == 0u) {
        bench_fail("%s: SCK too slow for a burst within tCEM", cmd);
        return false;
    }
    return true;
}

/* p test [MB]: pattern write/read of MB (default 8) at the bench timing, then 1 MB throughput; bit statistics */
static void cmd_test(char **w, unsigned n)
{
    char *e;
    uint32_t mb = 8u;
    if (n > 0u) {
        mb = (uint32_t)strtoul(w[0], &e, 10);
        if (*e != '\0' || mb == 0u || mb > 8u) {
            bench_fail("p test [MB 1..8]");
            return;
        }
    }
    uint32_t burst;
    if (!ps_up("p test", &burst))
        return;
    printf("burst %lu bytes, read 0Bh, write 02h\n", (unsigned long)burst);
    bench_tick_start();
    bench_win_reset();
    static scan1_t r;
    uint32_t us_w = 0, us_r = 0;
    const bool done = scan1_run(burst, mb << 20, &r) && speed1(burst, &us_w, &us_r);
    const uint32_t win = bench_win_max_ns(), spb = bench_win_sck_per_byte_x100();
    bench_tick_stop();
    if (!done) {
        bench_fail("p test: transfer refused");
        return;
    }
    char nm[64], d[160], sw[24], sr[24], sv[24];
    bench_bus_text(&cfg, nm, sizeof nm);
    scan1_print(&r);
    ru_psram_scan_describe(&r.s, d, sizeof d);
    mbs_text(1u << 20, us_w, sw, sizeof sw);
    mbs_text(1u << 20, us_r, sr, sizeof sr);
    us_text(win, sv, sizeof sv);
    const bool win_ok = win <= RU_PSRAM_TCEM_BUDGET_NS;
    printf("%s: p test %s %lu MB: %s (seed %lu), write %s, read %s, burst %lu, CS window max %s (%lu.%02lu SCK per "
           "byte incl. overhead)%s\n",
           r.s.errors == 0u && win_ok ? "ok" : "FAIL", nm, (unsigned long)mb, d, (unsigned long)r.s.seed, sw, sr,
           (unsigned long)burst, sv, (unsigned long)(spb / 100u), (unsigned long)(spb % 100u),
           win_ok ? "" : " OVER BUDGET (7 us)");
}

/* p soak MIN: 8 MB passes with a new seed each at the bench timing for MIN minutes */
static void cmd_soak(char **w, unsigned n)
{
    char *e;
    const uint32_t min = n > 0u ? (uint32_t)strtoul(w[0], &e, 10) : 0u;
    if (n != 1u || *e != '\0' || min == 0u) {
        bench_fail("p soak MIN");
        return;
    }
    uint32_t burst;
    if (!ps_up("p soak", &burst))
        return;
    bench_tick_start();
    bench_win_reset();
    const uint32_t t0 = ms_now(), until = t0 + min * 60000u;
    uint32_t passes = 0, errors = 0, bad = 0;
    bool done = true;
    static scan1_t r;
    while ((int32_t)(ms_now() - until) < 0) {
        if (!scan1_run(burst, RU_PSRAM_SIZE, &r)) {
            done = false;
            break;
        }
        passes++;
        errors += r.s.errors;
        bad += r.s.errors != 0u;
        scan1_print(&r);
        printf("soak pass %lu: %lu errors (seed %lu), total %lu, %lu s\n", (unsigned long)passes,
               (unsigned long)r.s.errors, (unsigned long)r.s.seed, (unsigned long)errors,
               (unsigned long)((ms_now() - t0) / 1000u));
    }
    const uint32_t win = bench_win_max_ns();
    bench_tick_stop();
    if (!done) {
        bench_fail("p soak: transfer refused");
        return;
    }
    char nm[64], sv[24];
    bench_bus_text(&cfg, nm, sizeof nm);
    us_text(win, sv, sizeof sv);
    const bool win_ok = win <= RU_PSRAM_TCEM_BUDGET_NS;
    printf("%s: p soak %s: %lu passes x 8 MB, %lu errors (%lu passes with errors), %lu min, CS window max %s%s\n",
           errors == 0u && passes > 0u && win_ok ? "ok" : "FAIL", nm, (unsigned long)passes, (unsigned long)errors,
           (unsigned long)bad, (unsigned long)min, sv, win_ok ? "" : " OVER BUDGET (7 us)");
}

/* ---- the firmware's start-up memory test ---- */

static bool st_read(void *ctx, uint32_t addr, uint8_t *dst, uint32_t n)
{
    (void)ctx;
    return ru_pp_read(addr, dst, n);
}

static bool st_write(void *ctx, uint32_t addr, const uint8_t *src, uint32_t n)
{
    (void)ctx;
    return ru_pp_write(addr, src, n);
}

static void cmd_selftest(void)
{
    uint32_t burst;
    if (!ps_up("p selftest", &burst))
        return;
    ru_psram_test_io_t io = {st_read, st_write, NULL, RU_PSRAM_SIZE, burst};
    ru_psram_test_result_t r;
    char d[160];
    const uint32_t t0 = time_us_32();
    const bool ok = ru_psram_test_run(&io, &r);
    const uint32_t us = time_us_32() - t0;
    ru_psram_test_describe(&r, d, sizeof d);
    /* tCEM guard at the burst (after the test: it overwrites PSRAM contents) */
    const bool cs_ok = bench_tcem_guard(burst);
    printf("%s: p selftest %s, CS low %s (%lu bytes, %lu.%03lu ms)\n", ok && cs_ok ? "ok" : "FAIL", d,
           cs_ok ? "within budget" : "OVER BUDGET", (unsigned long)r.bytes, (unsigned long)(us / 1000u),
           (unsigned long)(us % 1000u));
}

/* Start-up check: ID, bus at the plan's timing, the firmware's start-up memory test (overwrites the PSRAM). false = no
 * good ID or a wrong byte -> red blink code 1. */
bool bench_psram_start_check(void)
{
    const uint32_t t0 = time_us_32();
    ru_pp_info_t info;
    const bool up = ru_pp_begin(&cfg, &info);
    memcpy(last_id, info.id, sizeof last_id);
    have_id = true;
    if (!up) {
        if (!ru_psram_id_ok(info.id[0], info.id[1]))
            printf("psram FAILED: no answer (ID %02X %02X) - power the board off and on once\n", info.id[0],
                   info.id[1]);
        else
            printf("psram FAILED: bus timing not usable (burst %lu)\n", (unsigned long)info.burst);
        return false;
    }
    ru_psram_test_io_t io = {st_read, st_write, NULL, RU_PSRAM_SIZE, info.burst};
    ru_psram_test_result_t r;
    char d[160], f[24];
    const bool ok = ru_psram_test_run(&io, &r);
    ru_psram_test_describe(&r, d, sizeof d);
    mhz_text(info.sck_hz, f, sizeof f);
    printf("psram SPI %s (N %u, d %u), burst %lu, self test %s (%lu ms)\n", f, cfg.period, cfg.sample,
           (unsigned long)info.burst, d, (unsigned long)((time_us_32() - t0) / 1000u));
    return ok;
}

/* ---- p id, p info, p pads ---- */

static void cmd_id(void)
{
    uint8_t id[8];
    const bool ok = ru_pp_read_id(id);
    memcpy(last_id, id, sizeof last_id);
    have_id = true;
    printf("reset + read ID, bit-banged (~1 MHz)\n");
    bench_print_id(id);
    printf("%s: p id MF %02Xh KGD %02Xh\n", ok ? "ok" : "FAIL", id[0], id[1]);
}

static void cmd_info(void)
{
    print_clock_line();
    print_bus();
    print_pads();
    printf("GP5/GP6 driven high (reserved); bus: %lu transactions, %lu RX FIFO stalls, contract violations %lu\n",
           (unsigned long)ru_bus_xfers, (unsigned long)ru_bus_rx_stalls, (unsigned long)ru_bus_violations);
    if (have_id)
        bench_print_id(last_id);
    printf("ok: p info\n");
}

static void cmd_pads(char **w, unsigned n)
{
    ru_bus_pads_t p;
    if (n == 1u && strcmp(w[0], "default") == 0) {
        ru_bus_pads_default(&p);
        ru_bus_pads_set(&p);
    } else if (n == 5u) {
        unsigned v[5];
        for (unsigned i = 0; i < 5u; i++) {
            char *e;
            v[i] = (unsigned)strtoul(w[i], &e, 10);
            if (*e != '\0') {
                n = 0u;
                break;
            }
        }
        if (n == 0u) {
            printf("FAIL: p pads <sck mA> <sck fast 0/1> <data mA> <data fast 0/1> <schmitt 0/1> | default\n");
            return;
        }
        p.sck_ma = (uint8_t)v[0];
        p.sck_fast = v[1] != 0u;
        p.data_ma = (uint8_t)v[2];
        p.data_fast = v[3] != 0u;
        p.schmitt = v[4] != 0u;
        ru_bus_pads_set(&p);
    } else if (n != 0u) {
        printf("FAIL: p pads <sck mA> <sck fast 0/1> <data mA> <data fast 0/1> <schmitt 0/1> | default\n");
        return;
    }
    print_pads();
    printf("ok: p pads\n");
}

/* p margin [KB] [N...] */
static void cmd_margin(char **w, unsigned n)
{
    static const unsigned def[] = {8u, 7u, 6u, 5u, 4u};
    unsigned ns[16], nn = 0, i = 0;
    uint32_t kb = 64u;
    char *e;
    if (i < n) {
        const unsigned long v = strtoul(w[i], &e, 10);
        if (*e == '\0') {
            kb = v == 0u ? 64u : v > 8192u ? 8192u : (uint32_t)v;
            i++;
        }
    }
    for (; i < n && nn < 16u; i++) {
        const unsigned long v = strtoul(w[i], &e, 10);
        if (*e != '\0' || v < RU_SPI_PROG_PERIOD_MIN || v > RU_SPI_PROG_PERIOD_MAX) {
            bench_fail("p margin [KB] [N...]: N %s not in %u..%u", w[i], RU_SPI_PROG_PERIOD_MIN, RU_SPI_PROG_PERIOD_MAX);
            return;
        }
        ns[nn++] = (unsigned)v;
    }
    if (nn == 0u)
        for (unsigned k = 0; k < sizeof def / sizeof def[0]; k++)
            ns[nn++] = def[k];
    const uint32_t t0 = ms_now();
    if (!bench_psram_up("p margin"))
        return;
    const bool ok = bench_margin_psram(kb, ns, nn);
    char sv[24];
    us_text(bench_win_max_ns(), sv, sizeof sv);
    printf("%s: p margin %lu KB (%lu ms), CS window max %s\n", ok ? "ok" : "FAIL", (unsigned long)kb,
           (unsigned long)(ms_now() - t0), sv);
}

static void help_p(void)
{
    printf("  p id            bit-banged reset + read ID (~1 MHz)\n"
           "  p test [MB]     pattern write/read of MB (1..8, default 8) + 1 MB MB/s, CS window, bit statistics\n"
           "  p selftest      the firmware's start-up memory test + tCEM guard\n"
           "  p speed         1 MB write/read MB/s, longest transaction vs tCEM\n"
           "  p soak MIN      8 MB passes with a new seed each for MIN minutes\n"
           "  p margin [KB] [N...]  read sweep: every sample slot d, synchronisers on/bypass, window per N\n"
           "  p use N d [on|bypass] | default  bus timing for PSRAM and NOR (default = clock plan)\n"
           "  p info          clock, bus timing, pads, last ID\n"
           "  p pads [S Sf D Df H | default]  pads: SCK mA, SCK fast 0/1, MOSI/MISO mA, fast 0/1, Schmitt 0/1\n"
           "  p pincheck | p pins | p raw spi <hex> [n] [pd] | p raw cs <us>  diagnosis (pincheck/pins need no chip)\n");
}

/* the group entry: argv[0] = "p" */
static void cmd_p(int argc, char **argv)
{
    char line[120];
    size_t len = 0;
    for (int i = 0; i < argc; i++) {
        const size_t l = strlen(argv[i]);
        if (len + l + 2u > sizeof line) {
            bench_fail("p: line too long");
            return;
        }
        if (i > 0)
            line[len++] = ' ';
        memcpy(line + len, argv[i], l);
        len += l;
    }
    line[len] = '\0';
    if (argc < 2) {
        help_p();
        bench_ok("p help");
        return;
    }
    if (bench_diag_line(line))
        return;
    const char *c = argv[1];
    char **w = argv + 2;
    const unsigned n = (unsigned)(argc - 2);
    if (strcmp(c, "id") == 0 && n == 0u)
        cmd_id();
    else if (strcmp(c, "test") == 0)
        cmd_test(w, n);
    else if (strcmp(c, "selftest") == 0 && n == 0u)
        cmd_selftest();
    else if (strcmp(c, "speed") == 0 && n == 0u) {
        if (bench_psram_up("p speed")) {
            const bool ok = bench_speed();
            printf("%s: p speed%s\n", ok ? "ok" : "FAIL", ok ? "" : " (a transaction longer than tCEM)");
        }
    } else if (strcmp(c, "soak") == 0)
        cmd_soak(w, n);
    else if (strcmp(c, "margin") == 0)
        cmd_margin(w, n);
    else if (strcmp(c, "use") == 0)
        bench_cmd_use("p use", w, n);
    else if (strcmp(c, "info") == 0 && n == 0u)
        cmd_info();
    else if (strcmp(c, "pads") == 0)
        cmd_pads(w, n);
    else
        bench_fail("unknown p command (p = help)");
}

/* board_clock hook (bus stopped): the plan of the new clock, its timing loaded (a `p use` timing is replaced) */
static void clock_changed(void)
{
    ru_bus_cfg_t c;
    if (make_plan() && bench_bus_plan(&c) && bench_bus_use(&c))
        return;
    printf("warning: no bus timing for the new clock\n");
}

void bench_psram_init(void)
{
    ru_bus_pins(); /* GP5/GP6 high, both chip selects high - before anything else touches the bus */
    if (make_plan())
        (void)bench_bus_plan(&cfg);
    if (cfg.period != 0u)
        (void)ru_bus_begin(&cfg);
    board_clock_add_hook(clock_changed);
    static const bench_cmd_t cmds[] = {
        {"p", cmd_p, "PSRAM commands (p = list)"},
    };
    bench_register(cmds, 1);
}
