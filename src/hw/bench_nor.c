/* bench_nor.c - bench command group `n`: the optional NOR (CS2 GP7) on the shared QSPI bus.
 *   n id | n read <addr> [len] | n speed [MB] | n bus [passes]   read only, never erase or program
 *   n sfdp                                                        read only (leaves QPI and returns to it)
 *   n wtest yes <sector>                                          DESTRUCTIVE, only in the last 1 MB of the chip
 *                                                                 (still inside drive C:, it destroys C: data)
 *   n etest yes <sector> [count] | n async yes <sector> [64] | n reprog yes <sector>   same rule (U3 task 1)
 * Which chips count as supported comes from the firmware's own policy (ru_nor_id_reason, rp2atu/nor_policy.h): no NOR
 * (ID 00 00 00 / FF FF FF) is no fault, a chip C: cannot use is one (red LED 2x at the start).
 * The NOR holds drive C: - nothing here writes it except the DESTRUCTIVE commands above. The driver is initialised
 * without set_qe (the non-volatile QE bit is never written; a chip without QE stays in 1-1-1 mode). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rp2atu/port/bench.h"
#include "rp2atu/port/bench_nor.h"
#include "rp2atu/port/bench_psram.h"
#include "hardware/clocks.h"
#include "rp2atu/port/nor_spi.h"
#include "pico/stdlib.h"
#include "rp2atu/port/psram_port.h"
#include "rp2atu/port/qspi_bus.h"
#include "rp2atu/args.h"
#include "rp2atu/led.h"
#include "rp2atu/nor_policy.h"
#include "rp2atu/nordrv/nor_dev.h"
#include "rp2atu/nordrv/nor_ptest.h"
#include "rp2atu/psram/psram_cmd.h"
#include "rp2atu/psram/psram_scan.h"

#define NOR_LAST_SECTORS 256u /* the destructive commands: only the last 1 MB (256 sectors of 4 KB) of the chip */
#define NOTE_NO_NOR "no NOR flash (optional)"

static ru_nd_dev_t nd;
static int nd_rc = RU_ND_ERR_NONE; /* result of the last init */

static void print_id(const char *what, const uint8_t id[3])
{
    ru_nd_chip_t c = ru_nd_id_lookup(id);
    printf("%s: ID %02X %02X %02X", what, id[0], id[1], id[2]);
    if (c.valid)
        printf(" = %s, %lu MB%s\n", c.name, (unsigned long)(c.size >> 20), c.full_size > c.size ? " (3-byte part)" : "");
    else
        printf(" (no chip / implausible)\n");
}

static void print_timing(void)
{
    unsigned n, d, len;
    bool by;
    ru_ns_get_timing(&n, &d, &by, &len);
    uint32_t sys = clock_get_hz(clk_sys);
    printf("NOR PIO: N %u (SCK %lu.%02lu MHz), sample %u, synchronisers %s, program %u instructions\n", n,
           (unsigned long)(sys / n / 1000000u), (unsigned long)(sys / n / 10000u % 100u), d, by ? "bypassed" : "on", len);
}

static int nor_init(void)
{
    if (!bench_nor_apply_plan())
        printf("warning: NOR timing of the clock plan not buildable, old timing kept\n");
    ru_nd_bus_t b = ru_ns_bus_pio();
    ru_nd_attach(&nd, &b);
    nd.read_clocks_max = (uint16_t)ru_ns_read_clocks_max(); /* interrupt-off budget (nor_spi.h) */
    ru_nd_init_opts_t o = {false, true};                    /* set_qe false: no status register write, ever */
    nd_rc = ru_nd_init(&nd, &o);
    return nd_rc;
}

/* the class of the ID the last init read: no NOR / not supported / supported (the firmware's policy) */
static ru_nor_reason_t nor_class(void)
{
    return ru_nor_id_reason(nd.id);
}

static bool need_nor(const char *cmd)
{
    if (nd.ready)
        return true;
    if (nor_class() == RU_NOR_REASON_ABSENT)
        bench_fail("%s: " NOTE_NO_NOR, cmd);
    else
        bench_fail("%s: no NOR (%s; n id)", cmd, ru_nd_err_name(nd_rc));
    return false;
}

/* first sector of the destructive commands' area: the last 1 MB of the detected size (3840 on a 16 MB chip) */
static uint32_t last_mb_first(void)
{
    const uint32_t n = nd.size / RU_ND_SECTOR;
    return n > NOR_LAST_SECTORS ? n - NOR_LAST_SECTORS : 0u;
}

bool bench_nor_start_check(void)
{
    int rc = nor_init();
    switch (nor_class()) {
    case RU_NOR_REASON_ABSENT: /* like the firmware: an ID read the driver refused counts as ID 00 00 00 */
        if (rc != RU_ND_ERR_ID)
            printf("nor: " NOTE_NO_NOR " - driver: %s\n", ru_nd_err_name(rc));
        else
            printf("nor: " NOTE_NO_NOR "\n");
        return true;
    case RU_NOR_REASON_UNSUPPORTED:
        printf("nor FAILED: ID %02X %02X %02X not supported (C: needs 4, 8 or 16 MB; bench commands may still run)\n",
               nd.id[0], nd.id[1], nd.id[2]);
        return false;
    default:
        break;
    }
    if (rc != RU_ND_OK) {
        printf("nor FAILED: ID %02X %02X %02X: %s\n", nd.id[0], nd.id[1], nd.id[2], ru_nd_err_name(rc));
        return false;
    }
    printf("nor %02X%02X%02X %lu MB %s\n", nd.id[0], nd.id[1], nd.id[2], (unsigned long)(nd.size >> 20),
           ru_nd_mode_name(nd.mode));
    return true;
}

static void print_sr(void)
{
    uint8_t sr[3] = {0, 0, 0};
    char d[160];
    for (unsigned i = 0; i < 3u; i++)
        if (ru_nd_read_sr(&nd, i + 1u, &sr[i]) != RU_ND_OK)
            printf("status %u: transaction refused\n", i + 1u);
    ru_nd_status_describe(sr[0], sr[1], sr[2], d, sizeof d);
    printf("%s\n", d);
}

/* n id: bit-banged recovery + ID, then the init over the PIO (recovery, ID, QPI detection), status */
static void cmd_id(void)
{
    ru_nd_dev_t bb;
    ru_nd_bus_t b = ru_ns_bus_bb();
    uint8_t id_bb[3] = {0, 0, 0};
    ru_nd_attach(&bb, &b);
    if (ru_nd_recover(&bb) == RU_ND_OK)
        (void)ru_nd_read_id(&bb, id_bb);
    print_id("bit-banged (~1 MHz)", id_bb);
    print_timing();
    int rc = nor_init();
    print_id("PIO", nd.id);
    const ru_nor_reason_t cls = nor_class();
    if (cls == RU_NOR_REASON_ABSENT && ru_nor_id_reason(id_bb) == RU_NOR_REASON_ABSENT) {
        bench_ok("n id: " NOTE_NO_NOR);
        return;
    }
    if (cls == RU_NOR_REASON_UNSUPPORTED) {
        bench_fail("n id %02X%02X%02X: not supported (C: needs 4, 8 or 16 MB)", nd.id[0], nd.id[1], nd.id[2]);
        return;
    }
    if (rc != RU_ND_OK) {
        bench_fail("n id %02X%02X%02X (bit-banged %02X%02X%02X): %s", nd.id[0], nd.id[1], nd.id[2], id_bb[0],
                   id_bb[1], id_bb[2], ru_nd_err_name(rc));
        return;
    }
    if (nd.qpi_idv[0] || nd.qpi_idv[1] || nd.qpi_idv[2])
        print_id("PIO in QPI mode", nd.qpi_idv);
    printf("mode %s%s\n", ru_nd_mode_name(nd.mode),
           nd.mode == RU_ND_MODE_QPI ? (nd.qpi_verified ? ", QPI read checked" : " (QPI unverified)") : "");
    print_sr();
    const bool same = memcmp(id_bb, nd.id, 3u) == 0;
    if (!same) {
        bench_fail("n id %02X%02X%02X (bit-banged %02X%02X%02X differs)", nd.id[0], nd.id[1], nd.id[2], id_bb[0],
                   id_bb[1], id_bb[2]);
        return;
    }
    bench_ok("n id %02X%02X%02X %s, %lu MB, %s", nd.id[0], nd.id[1], nd.id[2], nd.chip.name,
             (unsigned long)(nd.size >> 20), ru_nd_mode_name(nd.mode));
}

static void cmd_read(int argc, char **argv)
{
    static uint8_t buf[256];
    uint32_t addr, len = 256u;
    if (argc < 3 || !ru_args_u32(argv[2], &addr) || (argc > 3 && !ru_args_u32(argv[3], &len)) || len == 0u ||
        len > sizeof buf) {
        bench_fail("n read ADDR [LEN] (LEN <= 256)");
        return;
    }
    if (!need_nor("n read"))
        return;
    uint32_t t0 = time_us_32();
    int rc = ru_nd_read(&nd, addr, buf, len);
    uint32_t us = time_us_32() - t0;
    if (rc) {
        bench_fail("n read %06lXh: %s", (unsigned long)addr, ru_nd_err_name(rc));
        return;
    }
    for (uint32_t i = 0; i < len; i += 16u) {
        printf("%06lX:", (unsigned long)(addr + i));
        for (uint32_t j = i; j < i + 16u && j < len; j++)
            printf(" %02X", buf[j]);
        printf("\n");
    }
    bench_ok("n read %06lXh %lu bytes (%lu us)", (unsigned long)addr, (unsigned long)len, (unsigned long)us);
}

/* n speed [MB]: read MB (default 4) from address 0 in 4 KB steps, timed without the checksum */
static void cmd_speed(int argc, char **argv)
{
    static uint8_t buf[4096];
    uint32_t mb = 4u;
    if (argc > 2 && (!ru_args_u32(argv[2], &mb) || mb == 0u)) {
        bench_fail("n speed [MB] (1..16)");
        return;
    }
    if (!need_nor("n speed"))
        return;
    if (mb > nd.size >> 20)
        mb = nd.size >> 20;
    const uint32_t total = mb << 20;
    print_timing();
    const uint32_t x0 = ru_ns_xfers, st0 = ru_ns_rx_stalls;
    ru_ns_irq_us_max = 0;
    uint32_t us = 0, sum = 0;
    for (uint32_t a = 0; a < total; a += sizeof buf) {
        const uint32_t t0 = time_us_32();
        int rc = ru_nd_read(&nd, a, buf, sizeof buf);
        us += time_us_32() - t0;
        if (rc) {
            bench_fail("n speed: read %06lXh: %s", (unsigned long)a, ru_nd_err_name(rc));
            return;
        }
        for (uint32_t i = 0; i < sizeof buf; i += 64u)
            sum = (sum << 5 | sum >> 27) ^ buf[i];
    }
    const uint32_t kbps = ru_nd_kbps(total, us);
    printf("%lu transactions, RX FIFO stalls %lu, longest read with interrupts off %lu us, checksum %08lX\n",
           (unsigned long)(ru_ns_xfers - x0), (unsigned long)(ru_ns_rx_stalls - st0), (unsigned long)ru_ns_irq_us_max,
           (unsigned long)sum);
    bench_ok("n speed %lu MB in %lu ms = %lu KB/s (%lu.%02lu MB/s) %s", (unsigned long)mb, (unsigned long)(us / 1000u),
             (unsigned long)kbps, (unsigned long)(kbps / 1024u), (unsigned long)(kbps * 100u / 1024u % 100u),
             ru_nd_mode_name(nd.mode));
}

/* ---- n bus: PSRAM and NOR alternating on the shared bus; the NOR is only read ---- */

#define BUS_PS_SIZE (1u << 20)
#define BUS_NOR_LEN (128u * 1024u)
#define BUS_NOR_CHUNK 512u

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, uint32_t n)
{
    static const uint32_t t[16] = {0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u,
                                   0x4DB26158u, 0x5005713Cu, 0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
                                   0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu};
    for (uint32_t i = 0; i < n; i++) {
        crc ^= p[i];
        crc = (crc >> 4) ^ t[crc & 15u];
        crc = (crc >> 4) ^ t[crc & 15u];
    }
    return crc;
}

typedef struct {
    uint32_t size, burst, pos, seed_cur, seed_new, steps;
    ru_psram_scan_t scan;
    bool failed;
} ps_walk_t;

static ps_walk_t walk;
static uint32_t seed_next = 0x50AC0000u;

/* one burst: read-check against seed_cur (below pos: already rewritten, checked at the end), rewrite with seed_new */
static void walk_step(ps_walk_t *w)
{
    uint8_t buf[RU_PSRAM_MAX_XFER];
    if (w->failed)
        return;
    if (!ru_pp_qpi_read(w->pos, buf, w->burst)) {
        w->failed = true;
        return;
    }
    w->scan.seed = w->seed_cur;
    ru_psram_scan_check(&w->scan, w->pos, buf, w->burst);
    ru_psram_scan_t s;
    ru_psram_scan_init(&s, w->seed_new);
    ru_psram_scan_fill(&s, buf, w->pos, w->burst);
    if (!ru_pp_qpi_write(w->pos, buf, w->burst)) {
        w->failed = true;
        return;
    }
    w->steps++;
    w->pos += w->burst;
    if (w->pos >= w->size) {
        w->pos = 0;
        w->seed_cur = w->seed_new;
        w->seed_new = seed_next++;
    }
}

/* the whole region: fill with seed, or read-check (bytes below pos hold seed_new) */
static bool ps_region(ps_walk_t *w, bool fill, uint32_t seed)
{
    uint8_t buf[RU_PSRAM_MAX_XFER];
    ru_psram_scan_t s;
    ru_psram_scan_init(&s, seed);
    for (uint32_t a = 0; a < w->size; a += w->burst) {
        if (fill) {
            ru_psram_scan_fill(&s, buf, a, w->burst);
            if (!ru_pp_qpi_write(a, buf, w->burst))
                return false;
        } else {
            if (!ru_pp_qpi_read(a, buf, w->burst))
                return false;
            w->scan.seed = a < w->pos ? w->seed_new : w->seed_cur;
            ru_psram_scan_check(&w->scan, a, buf, w->burst);
        }
    }
    ru_pp_qpi_sync();
    return true;
}

/* CRC-32 of BUS_NOR_LEN from address 0, read at the normal level's timing of the current clock (U2: the reference of
 * n bus - a timing that reads consistently wrong data must not become its own reference); the timing and the driver's
 * interrupt-off budget are restored afterwards. false = no operating point / read failed (*rc). */
static bool bus_reference(uint32_t *crc_out, int *rc)
{
    unsigned n0, d0, len, n, d;
    bool by0, by;
    const unsigned wr0 = ru_ns_get_wr_period();
    ru_ns_get_timing(&n0, &d0, &by0, &len);
    const uint16_t rcm0 = nd.read_clocks_max;
    if (!bench_nor_normal_timing(&n, &d, &by) || !ru_ns_set_timing(n, n, d, by))
        return false;
    nd.read_clocks_max = (uint16_t)ru_ns_read_clocks_max();
    uint8_t buf[BUS_NOR_CHUNK];
    uint32_t crc = 0xFFFFFFFFu;
    *rc = RU_ND_OK;
    for (uint32_t a = 0; a < BUS_NOR_LEN && *rc == RU_ND_OK; a += sizeof buf) {
        *rc = ru_nd_read(&nd, a, buf, sizeof buf);
        crc = crc32_update(crc, buf, sizeof buf);
    }
    (void)ru_ns_set_timing(wr0, n0, d0, by0);
    nd.read_clocks_max = rcm0;
    *crc_out = ~crc;
    printf("n bus: reference CRC %08lX (normal timing N %u d %u %s)\n", (unsigned long)*crc_out, n, d,
           by ? "bypass" : "on");
    return *rc == RU_ND_OK;
}

/* n bus [passes]: each pass reads BUS_NOR_LEN from address 0 in 512-byte pieces with a PSRAM burst (read-check +
 * rewrite) after every piece; every pass's NOR CRC-32 must equal the reference read once at the normal timing
 * (bus_reference; "reference mismatch" = FAIL). PSRAM bytes and NOR bytes both checked. */
static void cmd_bus(int argc, char **argv)
{
    uint32_t passes = 100u;
    if (argc > 2 && (!ru_args_u32(argv[2], &passes) || passes == 0u)) {
        bench_fail("n bus [passes]");
        return;
    }
    if (!need_nor("n bus") || !bench_qpi_up())
        return;
    uint32_t crc_ref = 0;
    int ref_rc = RU_ND_OK;
    if (!bus_reference(&crc_ref, &ref_rc)) {
        bench_fail("n bus: reference read at normal timing failed (%s)", ref_rc ? ru_nd_err_name(ref_rc) : "no plan");
        return;
    }
    memset(&walk, 0, sizeof walk);
    walk.size = BUS_PS_SIZE;
    walk.burst = bench_qpi_burst();
    walk.seed_cur = seed_next++;
    walk.seed_new = seed_next++;
    ru_psram_scan_init(&walk.scan, walk.seed_cur);
    const uint32_t h0 = ru_bus_handovers, st0 = ru_ns_rx_stalls, t0 = to_ms_since_boot(get_absolute_time());
    ru_ns_irq_us_max = 0;
    printf("n bus: %lu passes; NOR read %lu KB from 0 (CRC-32 compared), PSRAM %lu KB walk (burst %lu, read-check + "
           "rewrite) between the NOR reads\n",
           (unsigned long)passes, (unsigned long)(BUS_NOR_LEN >> 10), (unsigned long)(BUS_PS_SIZE >> 10),
           (unsigned long)walk.burst);
    if (!ps_region(&walk, true, walk.seed_cur)) {
        bench_fail("n bus: PSRAM transfer refused");
        return;
    }
    uint8_t buf[BUS_NOR_CHUNK];
    uint32_t nor_errors = 0, done = 0;
    int rc = RU_ND_OK;
    for (uint32_t p = 0; p < passes && rc == RU_ND_OK && !walk.failed; p++) {
        uint32_t crc = 0xFFFFFFFFu;
        for (uint32_t a = 0; a < BUS_NOR_LEN && rc == RU_ND_OK; a += sizeof buf) {
            rc = ru_nd_read(&nd, a, buf, sizeof buf);
            crc = crc32_update(crc, buf, sizeof buf);
            walk_step(&walk);
        }
        crc = ~crc;
        if (rc != RU_ND_OK)
            break;
        if (crc != crc_ref)
            nor_errors++;
        done++;
        if (p % 10u == 9u) {
            printf("bus pass %lu: NOR CRC %08lX (%s), PSRAM wrong bytes %lu\n", (unsigned long)(p + 1u),
                   (unsigned long)crc, crc == crc_ref ? "= reference" : "REFERENCE MISMATCH", (unsigned long)walk.scan.errors);
            fflush(stdout);
        }
    }
    const bool walked = !walk.failed && ps_region(&walk, false, 0u);
    if (walk.scan.errors) {
        char dsc[160];
        ru_psram_scan_describe(&walk.scan, dsc, sizeof dsc);
        printf("PSRAM: %s\n", dsc);
    }
    const bool ok = rc == RU_ND_OK && walked && nor_errors == 0u && walk.scan.errors == 0u;
    char msg[240];
    snprintf(msg, sizeof msg,
             "n bus %lu passes, NOR reference CRC %08lX, %lu CRC errors%s, PSRAM %lu KB checked %lu errors, %lu "
             "hand-overs, %lu RX stalls, irq-off max %lu us, %lu s%s%s",
             (unsigned long)done, (unsigned long)crc_ref, (unsigned long)nor_errors,
             nor_errors ? " (reference mismatch)" : "",
             (unsigned long)(walk.scan.bytes >> 10), (unsigned long)walk.scan.errors,
             (unsigned long)(ru_bus_handovers - h0), (unsigned long)(ru_ns_rx_stalls - st0),
             (unsigned long)ru_ns_irq_us_max, (unsigned long)((to_ms_since_boot(get_absolute_time()) - t0) / 1000u),
             rc ? ", stopped: " : walked ? "" : ", PSRAM transfer refused", rc ? ru_nd_err_name(rc) : "");
    if (ok)
        bench_ok("%s", msg);
    else
        bench_fail("%s", msg);
}

/* ---- n wtest: DESTRUCTIVE ---- */

/* n wtest yes <sector>: erases the 4 KB sector (in the last 1 MB), programs 16 pages of pattern, reads back */
static void cmd_wtest(int argc, char **argv)
{
    static uint8_t buf[RU_ND_PAGE];
    uint32_t sector;
    if (argc < 3 || strcmp(argv[2], "yes") != 0) {
        bench_fail("destructive, needs \"n wtest yes <sector>\"");
        return;
    }
    if (argc < 4 || !ru_args_u32(argv[3], &sector)) {
        bench_fail("n wtest yes <sector> (4 KB sector number in the last 1 MB, n id shows the size)");
        return;
    }
    if (!need_nor("n wtest"))
        return;
    if (sector < last_mb_first() || sector >= nd.size / RU_ND_SECTOR) {
        bench_fail("n wtest: sector %lu outside %lu..%lu (only the last 1 MB)", (unsigned long)sector,
                   (unsigned long)last_mb_first(), (unsigned long)(nd.size / RU_ND_SECTOR - 1u));
        return;
    }
    const uint32_t addr = sector * RU_ND_SECTOR, seed = 0x57E57u;
    nd.polls = 0;
    nd.max_prog_us = 0;
    uint32_t t0 = time_us_32();
    int rc = ru_nd_erase_sector(&nd, addr);
    const uint32_t us_erase = time_us_32() - t0;
    uint32_t us_prog = 0, wrong = 0, blank = 0;
    for (uint32_t a = 0; a < RU_ND_SECTOR && rc == RU_ND_OK; a += sizeof buf) {
        rc = ru_nd_read(&nd, addr + a, buf, sizeof buf);
        for (uint32_t i = 0; i < sizeof buf && rc == RU_ND_OK; i++)
            blank += buf[i] != 0xFFu;
    }
    for (uint32_t a = 0; a < RU_ND_SECTOR && rc == RU_ND_OK; a += RU_ND_PAGE) {
        for (uint32_t i = 0; i < RU_ND_PAGE; i++)
            buf[i] = ru_nd_pattern(addr + a + i, seed);
        t0 = time_us_32();
        rc = ru_nd_program(&nd, addr + a, buf, RU_ND_PAGE);
        us_prog += time_us_32() - t0;
    }
    for (uint32_t a = 0; a < RU_ND_SECTOR && rc == RU_ND_OK; a += RU_ND_PAGE) {
        rc = ru_nd_read(&nd, addr + a, buf, RU_ND_PAGE);
        for (uint32_t i = 0; i < RU_ND_PAGE && rc == RU_ND_OK; i++)
            wrong += buf[i] != ru_nd_pattern(addr + a + i, seed);
    }
    if (rc) {
        bench_fail("n wtest sector %lu (%06lXh): %s", (unsigned long)sector, (unsigned long)addr, ru_nd_err_name(rc));
        return;
    }
    printf("erase 4 KB %lu.%03lu ms, 16 pages program %lu us (%lu us/page, longest %lu us), %lu non-blank after erase\n",
           (unsigned long)(us_erase / 1000u), (unsigned long)(us_erase % 1000u), (unsigned long)us_prog,
           (unsigned long)(us_prog / 16u), (unsigned long)nd.max_prog_us, (unsigned long)blank);
    if (wrong == 0u && blank == 0u)
        bench_ok("n wtest sector %lu (%06lXh): 0 wrong bytes", (unsigned long)sector, (unsigned long)addr);
    else
        bench_fail("n wtest sector %lu (%06lXh): %lu wrong bytes, %lu non-blank", (unsigned long)sector,
                   (unsigned long)addr, (unsigned long)wrong, (unsigned long)blank);
}

/* ---- U3 task 1: erase timings, asynchronous erase, re-programming, SFDP ---- */

typedef struct {
    uint32_t n, min, max;
    uint64_t sum;
} stat_t;

static void stat_add(stat_t *s, uint32_t v)
{
    if (s->n == 0u || v < s->min)
        s->min = v;
    if (v > s->max)
        s->max = v;
    s->sum += v;
    s->n++;
}

static uint32_t stat_avg(const stat_t *s)
{
    return s->n ? (uint32_t)(s->sum / s->n) : 0u;
}

static void stat_print_ms(const char *what, const stat_t *s)
{
    const uint32_t avg = stat_avg(s);
    printf("%s: %lu x, min %lu.%03lu avg %lu.%03lu max %lu.%03lu ms\n", what, (unsigned long)s->n,
           (unsigned long)(s->min / 1000u), (unsigned long)(s->min % 1000u), (unsigned long)(avg / 1000u),
           (unsigned long)(avg % 1000u), (unsigned long)(s->max / 1000u), (unsigned long)(s->max % 1000u));
}

/* the argument check shared by the destructive U3 commands: "n <cmd> yes <sector> ..."; false = message printed */
static bool wr_args(int argc, char **argv, const char *usage, uint32_t *sector)
{
    if (argc < 3 || strcmp(argv[2], "yes") != 0) {
        bench_fail("destructive, needs \"%s\"", usage);
        return false;
    }
    if (argc < 4 || !ru_args_u32(argv[3], sector)) {
        bench_fail("%s (4 KB sector number in the last 1 MB, n id shows the size)", usage);
        return false;
    }
    if (!need_nor(argv[1]))
        return false;
    if (*sector < last_mb_first() || *sector >= nd.size / RU_ND_SECTOR) {
        bench_fail("%s: sector %lu outside %lu..%lu (only the last 1 MB)", argv[1], (unsigned long)*sector,
                   (unsigned long)last_mb_first(), (unsigned long)(nd.size / RU_ND_SECTOR - 1u));
        return false;
    }
    return true;
}

/* reads len bytes at addr and counts the bytes that are not 'want' */
static int count_not(uint32_t addr, uint32_t len, uint8_t want, uint32_t *bad)
{
    static uint8_t buf[RU_ND_PAGE];
    int rc = RU_ND_OK;
    for (uint32_t a = 0; a < len && rc == RU_ND_OK; a += sizeof buf) {
        rc = ru_nd_read(&nd, addr + a, buf, sizeof buf);
        for (uint32_t i = 0; i < sizeof buf && rc == RU_ND_OK; i++)
            *bad += buf[i] != want;
    }
    return rc;
}

/* n etest yes <sector> [count]: erase timing. count (default 64, 1..256) 4 KB sectors from <sector>, each with one
 * programmed page first (20h, synchronous = command + BUSY wait), then 4 blocks of 64 KB (D8h) starting at the first
 * 64 KB boundary >= <sector>, and the page program times of all those pages. */
static void cmd_etest(int argc, char **argv)
{
    static uint8_t page[RU_ND_PAGE];
    uint32_t sector, count = 64u;
    if (!wr_args(argc, argv, "n etest yes <sector> [count]", &sector))
        return;
    if (argc > 4 && (!ru_args_u32(argv[4], &count) || count == 0u || count > 256u)) {
        bench_fail("n etest yes <sector> [count] (count 1..256)");
        return;
    }
    const uint32_t bsec = (sector + 15u) & ~15u; /* first 64 KB boundary, in sectors */
    if (sector + count > nd.size / RU_ND_SECTOR || bsec + 64u > nd.size / RU_ND_SECTOR) {
        bench_fail("n etest: %lu sectors from %lu and 4 blocks from %lu exceed the chip", (unsigned long)count,
                   (unsigned long)sector, (unsigned long)bsec);
        return;
    }
    memset(page, 0x00, sizeof page); /* all cells programmed: the erase has something to do */
    stat_t se = {0}, be = {0}, pp = {0};
    uint32_t bad = 0;
    int rc = RU_ND_OK;
    for (uint32_t i = 0; i < count && rc == RU_ND_OK; i++) {
        const uint32_t addr = (sector + i) * RU_ND_SECTOR;
        uint32_t t0 = time_us_32();
        rc = ru_nd_program(&nd, addr, page, sizeof page);
        stat_add(&pp, time_us_32() - t0);
        if (rc)
            break;
        t0 = time_us_32();
        rc = ru_nd_erase_sector(&nd, addr);
        stat_add(&se, time_us_32() - t0);
        if (rc == RU_ND_OK)
            rc = count_not(addr, RU_ND_SECTOR, 0xFFu, &bad);
    }
    for (uint32_t i = 0; i < 4u && rc == RU_ND_OK; i++) {
        const uint32_t addr = (bsec + 16u * i) * RU_ND_SECTOR;
        uint32_t t0 = time_us_32();
        rc = ru_nd_program(&nd, addr, page, sizeof page);
        stat_add(&pp, time_us_32() - t0);
        if (rc == RU_ND_OK) {
            t0 = time_us_32();
            rc = ru_nd_program(&nd, addr + RU_ND_BLOCK64 - RU_ND_PAGE, page, sizeof page);
            stat_add(&pp, time_us_32() - t0);
        }
        if (rc)
            break;
        t0 = time_us_32();
        rc = ru_nd_erase_block64(&nd, addr);
        stat_add(&be, time_us_32() - t0);
        if (rc == RU_ND_OK)
            rc = count_not(addr, RU_ND_BLOCK64, 0xFFu, &bad);
    }
    if (rc) {
        bench_fail("n etest: %s", ru_nd_err_name(rc));
        return;
    }
    stat_print_ms("erase 4 KB (20h)", &se);
    stat_print_ms("erase 64 KB (D8h)", &be);
    printf("page program 256 B: %lu x, min %lu avg %lu max %lu us\n", (unsigned long)pp.n, (unsigned long)pp.min,
           (unsigned long)stat_avg(&pp), (unsigned long)pp.max);
    printf("level %s, NOR %s\n", bench_nor_level_name(), ru_nd_mode_name(nd.mode));
    if (bad == 0u)
        bench_ok("n etest 20h x%lu min/avg/max %lu/%lu/%lu us, D8h x%lu min/avg/max %lu/%lu/%lu us, page program "
                 "avg/max %lu/%lu us, 0 non-blank",
                 (unsigned long)se.n, (unsigned long)se.min, (unsigned long)stat_avg(&se), (unsigned long)se.max,
                 (unsigned long)be.n, (unsigned long)be.min, (unsigned long)stat_avg(&be), (unsigned long)be.max,
                 (unsigned long)stat_avg(&pp), (unsigned long)pp.max);
    else
        bench_fail("n etest: %lu non-blank bytes after erase", (unsigned long)bad);
}

/* n async yes <sector> [64]: the asynchronous erase of ru_nd_erase_start (20h, or D8h with "64": <sector> must be a
 * multiple of 16). The PSRAM walk of n bus (burst read-check + rewrite of 1 MB) runs during the erase while
 * ru_nd_busy is polled once per walk step; afterwards the erased area must be FFh and the PSRAM walk error free. */
static void cmd_async(int argc, char **argv)
{
    static uint8_t page[RU_ND_PAGE];
    uint32_t sector;
    if (!wr_args(argc, argv, "n async yes <sector> [64]", &sector))
        return;
    const bool b64 = argc > 4 && strcmp(argv[4], "64") == 0;
    if ((argc > 4 && !b64) || (b64 && sector % 16u != 0u)) {
        bench_fail("n async yes <sector> [64] (64 needs a multiple of 16)");
        return;
    }
    if (!bench_qpi_up())
        return;
    const uint32_t len = b64 ? RU_ND_BLOCK64 : RU_ND_SECTOR, addr = sector * RU_ND_SECTOR;
    if (addr + len > nd.size) {
        bench_fail("n async: beyond the chip");
        return;
    }
    memset(page, 0x00, sizeof page);
    int rc = ru_nd_program(&nd, addr, page, sizeof page);
    if (rc == RU_ND_OK)
        rc = ru_nd_program(&nd, addr + len - RU_ND_PAGE, page, sizeof page);
    memset(&walk, 0, sizeof walk);
    walk.size = BUS_PS_SIZE;
    walk.burst = bench_qpi_burst();
    walk.seed_cur = seed_next++;
    walk.seed_new = seed_next++;
    ru_psram_scan_init(&walk.scan, walk.seed_cur);
    if (rc != RU_ND_OK || !ps_region(&walk, true, walk.seed_cur)) {
        bench_fail("n async: setup failed (%s)", rc ? ru_nd_err_name(rc) : "PSRAM transfer refused");
        return;
    }
    const uint32_t h0 = ru_bus_handovers;
    const uint32_t t_start = time_us_32();
    rc = ru_nd_erase_start(&nd, addr, b64);
    const uint32_t us_start = time_us_32() - t_start; /* the command itself, no waiting */
    uint32_t steps = 0, polls = 0, us_step_max = 0, us_busy_max = 0;
    bool busy = rc == RU_ND_OK;
    bool timed_out = false;
    /* always poll until the erase is over (also after a PSRAM walk failure): the chip must not stay busy. The PSRAM
     * walk runs only while it is healthy; the whole wait is bounded by 3 s (D8h max 2 s). */
    while (busy && rc == RU_ND_OK) {
        uint32_t t0 = time_us_32(), d;
        if (!walk.failed) {
            walk_step(&walk); /* PSRAM transfers on the shared bus while the NOR erases */
            steps++;
            d = time_us_32() - t0;
            if (d > us_step_max)
                us_step_max = d;
        } else {
            sleep_us(100u);
        }
        t0 = time_us_32();
        rc = ru_nd_busy(&nd, &busy);
        d = time_us_32() - t0;
        if (d > us_busy_max)
            us_busy_max = d;
        polls++;
        if (busy && time_us_32() - t_start > 3000000u) {
            timed_out = true;
            break;
        }
    }
    const uint32_t us_erase = time_us_32() - t_start;
    uint32_t bad = 0;
    if (timed_out)
        rc = RU_ND_ERR_TIMEOUT;
    if (rc == RU_ND_OK)
        rc = count_not(addr, len, 0xFFu, &bad);
    const bool walked = !walk.failed && ps_region(&walk, false, 0u);
    printf("erase %s started in %lu us, busy for %lu.%03lu ms; %lu PSRAM walk steps (%lu KB read-checked + rewritten), "
           "%lu BUSY polls (longest %lu us), longest walk step %lu us, %lu hand-overs\n",
           b64 ? "64 KB" : "4 KB", (unsigned long)us_start, (unsigned long)(us_erase / 1000u),
           (unsigned long)(us_erase % 1000u), (unsigned long)steps, (unsigned long)(walk.scan.bytes >> 10),
           (unsigned long)polls, (unsigned long)us_busy_max, (unsigned long)us_step_max,
           (unsigned long)(ru_bus_handovers - h0));
    if (walk.scan.errors) {
        char dsc[160];
        ru_psram_scan_describe(&walk.scan, dsc, sizeof dsc);
        printf("PSRAM: %s\n", dsc);
    }
    if (rc == RU_ND_OK && walked && bad == 0u && walk.scan.errors == 0u)
        bench_ok("n async %s sector %lu: erase %lu.%03lu ms, %lu PSRAM steps meanwhile, 0 PSRAM errors, 0 non-blank",
                 b64 ? "D8h" : "20h", (unsigned long)sector, (unsigned long)(us_erase / 1000u),
                 (unsigned long)(us_erase % 1000u), (unsigned long)steps);
    else
        bench_fail("n async sector %lu: %s%s, %lu PSRAM errors, %lu non-blank", (unsigned long)sector,
                   rc ? ru_nd_err_name(rc) : "", walked ? "" : " PSRAM transfer refused", (unsigned long)walk.scan.errors,
                   (unsigned long)bad);
}

/* n reprog yes <sector>: programs an already programmed page again (a known risk: the journal's "done" byte):
 *   erase; page 0 <- A5 55 + FF...; then byte 255 <- 00 (second programming of the page), byte 16 <- 00 (third),
 *   byte 32 <- 0F then F3 (AND: 03); read back and compare the whole page against the expectation. */
static void cmd_reprog(int argc, char **argv)
{
    static uint8_t page[RU_ND_PAGE], want[RU_ND_PAGE], got[RU_ND_PAGE];
    uint32_t sector;
    if (!wr_args(argc, argv, "n reprog yes <sector>", &sector))
        return;
    const uint32_t addr = sector * RU_ND_SECTOR;
    static const uint8_t z = 0x00u, m1 = 0x0Fu, m2 = 0xF3u;
    memset(page, 0xFF, sizeof page);
    page[0] = 0xA5u;
    page[1] = 0x55u;
    memcpy(want, page, sizeof want);
    want[255] = 0x00u;
    want[16] = 0x00u;
    want[32] = 0x03u;
    int rc = ru_nd_erase_sector(&nd, addr);
    if (rc == RU_ND_OK)
        rc = ru_nd_program(&nd, addr, page, sizeof page);
    if (rc == RU_ND_OK)
        rc = ru_nd_program(&nd, addr + 255u, &z, 1u);
    bool after2 = false;
    if (rc == RU_ND_OK) {
        rc = ru_nd_read(&nd, addr, got, sizeof got);
        after2 = rc == RU_ND_OK && got[0] == 0xA5u && got[1] == 0x55u && got[255] == 0x00u && got[16] == 0xFFu;
    }
    if (rc == RU_ND_OK)
        rc = ru_nd_program(&nd, addr + 16u, &z, 1u);
    if (rc == RU_ND_OK)
        rc = ru_nd_program(&nd, addr + 32u, &m1, 1u);
    if (rc == RU_ND_OK)
        rc = ru_nd_program(&nd, addr + 32u, &m2, 1u);
    if (rc == RU_ND_OK)
        rc = ru_nd_read(&nd, addr, got, sizeof got);
    uint32_t wrong = 0, first_bad = 0;
    for (uint32_t i = 0; rc == RU_ND_OK && i < sizeof got; i++)
        if (got[i] != want[i] && wrong++ == 0u)
            first_bad = i;
    if (rc) {
        bench_fail("n reprog sector %lu: %s", (unsigned long)sector, ru_nd_err_name(rc));
        return;
    }
    printf("after the 2nd programming (byte 255): %s; final bytes 0..2 %02X %02X %02X, 16 %02X, 32 %02X, 255 %02X\n",
           after2 ? "page kept" : "WRONG", got[0], got[1], got[2], got[16], got[32], got[255]);
    if (wrong == 0u && after2)
        bench_ok("n reprog sector %lu: page programmed 5 times, 0 wrong bytes (1->0 only, AND semantics)",
                 (unsigned long)sector);
    else
        bench_fail("n reprog sector %lu: %lu wrong bytes (first at %lu: %02X want %02X)", (unsigned long)sector,
                   (unsigned long)wrong, (unsigned long)first_bad, got[first_bad], want[first_bad]);
}

/* n sfdp: reads the SFDP area (5Ah; read only) and decodes header, parameter headers and from the first (JEDEC basic)
 * table: density (DWORD 2) and the erase types (DWORDs 8, 9). Leaves QPI for it and re-initialises afterwards. */
static void cmd_sfdp(void)
{
    static uint8_t b[RU_ND_SFDP_SIZE];
    if (!need_nor("n sfdp"))
        return;
    int rc = ru_nd_exit_qpi(&nd);
    if (rc == RU_ND_OK)
        rc = ru_nd_read_sfdp(&nd, 0u, b, sizeof b);
    if (rc != RU_ND_OK) {
        (void)nor_init();
        bench_fail("n sfdp: %s", ru_nd_err_name(rc));
        return;
    }
    printf("SFDP bytes 0..15:");
    for (unsigned i = 0; i < 16u; i++)
        printf(" %02X", b[i]);
    printf("\n");
    if (memcmp(b, "SFDP", 4u) != 0) {
        (void)nor_init();
        bench_fail("n sfdp: no SFDP signature (%02X %02X %02X %02X)", b[0], b[1], b[2], b[3]);
        return;
    }
    const unsigned nph = b[6] + 1u;
    printf("SFDP %u.%u, %u parameter header(s)\n", b[5], b[4], nph);
    uint32_t ptr0 = 0, len0 = 0;
    for (unsigned i = 0; i < nph && 8u + 8u * i + 8u <= sizeof b; i++) {
        const uint8_t *h = b + 8u + 8u * i; /* LSB ID, rev minor, rev major, length, ptr[3], MSB ID */
        const uint32_t ptr = h[4] | (uint32_t)h[5] << 8 | (uint32_t)h[6] << 16;
        printf("header %u: ID %02X%02X rev %u.%u length %u DWORDs at %06lXh\n", i, h[7], h[0], h[2], h[1], h[3],
               (unsigned long)ptr);
        if (i == 0u) {
            ptr0 = ptr;
            len0 = h[3];
        }
    }
    bool decoded = false;
    if (ptr0 != 0u && len0 >= 9u && ptr0 + 4u * len0 <= sizeof b) {
        const uint8_t *t = b + ptr0;
        const uint32_t dens = t[4] | (uint32_t)t[5] << 8 | (uint32_t)t[6] << 16 | (uint32_t)t[7] << 24;
        if (dens & 0x80000000u)
            printf("density 2^%lu bits\n", (unsigned long)(dens & 0x7FFFFFFFu));
        else
            printf("density %lu bits = %lu KB\n", (unsigned long)(dens + 1u), (unsigned long)((dens + 1u) >> 13));
        printf("erase type 1: 2^%u bytes opcode %02X, type 2: 2^%u opcode %02X, type 3: 2^%u opcode %02X, type 4: "
               "2^%u opcode %02X\n",
               t[28], t[29], t[30], t[31], t[32], t[33], t[34], t[35]);
        decoded = true;
    }
    rc = nor_init(); /* back to the normal mode (QPI detection included) */
    if (rc != RU_ND_OK) {
        bench_fail("n sfdp: re-init: %s", ru_nd_err_name(rc));
        return;
    }
    bench_ok("n sfdp %u.%u, %u header(s)%s, mode %s", b[5], b[4], nph, decoded ? ", basic table decoded" : "",
             ru_nd_mode_name(nd.mode));
}

/* after a timing change: the driver's interrupt-off budget follows the new period */
static void timing_changed(void)
{
    if (nd.bus.xfer != NULL)
        nd.read_clocks_max = (uint16_t)ru_ns_read_clocks_max();
    print_timing();
}

/* n safe | n normal: the NOR timing of the clock plan's safe / normal level (U2) */
static void cmd_level(ru_qspi_level_t level)
{
    if (!bench_nor_set_level(level)) {
        bench_fail("n %s: no operating point / not buildable", level == RU_QSPI_SAFE ? "safe" : "normal");
        return;
    }
    timing_changed();
    unsigned n, d, len;
    bool by;
    ru_ns_get_timing(&n, &d, &by, &len);
    bench_ok("n %s (NOR N %u d %u %s)", bench_nor_level_name(), n, d, by ? "bypass" : "on");
}

/* n use N d [on|bypass] | n use default: NOR read = write period N, sample slot d (window check of a level's sample
 * with n bus / n speed); default = the plan of the current level */
static void cmd_use(int argc, char **argv)
{
    if (argc > 2 && strcmp(argv[2], "default") == 0) {
        if (!bench_nor_apply_plan()) {
            bench_fail("n use default: plan timing not buildable");
            return;
        }
        timing_changed();
        bench_ok("n use default (%s)", bench_nor_level_name());
        return;
    }
    uint32_t n, d;
    bool by = argc > 4 && strcmp(argv[4], "bypass") == 0;
    if (argc < 4 || !ru_args_u32(argv[2], &n) || !ru_args_u32(argv[3], &d) ||
        (argc > 4 && !by && strcmp(argv[4], "on") != 0)) {
        bench_fail("n use N d [on|bypass] | n use default");
        return;
    }
    if (!ru_ns_set_timing(n, n, d, by)) {
        bench_fail("n use: N %lu d %lu not buildable (N 4..32, d < 2N)", (unsigned long)n, (unsigned long)d);
        return;
    }
    timing_changed();
    bench_ok("n use N %lu d %lu %s", (unsigned long)n, (unsigned long)d, by ? "bypass" : "on");
}

static void cmd_n(int argc, char **argv)
{
    const char *a = argc > 1 ? argv[1] : "";
    if (strcmp(a, "id") == 0)
        cmd_id();
    else if (strcmp(a, "read") == 0)
        cmd_read(argc, argv);
    else if (strcmp(a, "speed") == 0)
        cmd_speed(argc, argv);
    else if (strcmp(a, "bus") == 0)
        cmd_bus(argc, argv);
    else if (strcmp(a, "wtest") == 0)
        cmd_wtest(argc, argv);
    else if (strcmp(a, "etest") == 0)
        cmd_etest(argc, argv);
    else if (strcmp(a, "async") == 0)
        cmd_async(argc, argv);
    else if (strcmp(a, "reprog") == 0)
        cmd_reprog(argc, argv);
    else if (strcmp(a, "sfdp") == 0)
        cmd_sfdp();
    else if (strcmp(a, "safe") == 0)
        cmd_level(RU_QSPI_SAFE);
    else if (strcmp(a, "normal") == 0)
        cmd_level(RU_QSPI_NORMAL);
    else if (strcmp(a, "use") == 0)
        cmd_use(argc, argv);
    else if (argc == 1)
        bench_ok("n: id | read <addr> [len] | speed [MB] | bus [passes] (read only) | sfdp (read only) | wtest|etest|async|reprog yes <sector> (DESTRUCTIVE) "
                 "| safe | normal | use N d [on|bypass] | use default");
    else
        bench_fail("unknown n command %s (n = list)", a);
}

void bench_nor_init(void)
{
    static const bench_cmd_t cmds[] = {
        {"n", cmd_n, "NOR: id, read, speed, bus, safe/normal/use (read only); sfdp (read only); wtest/etest/async/reprog yes <sector> destroy"},
    };
    bench_register(cmds, 1);
}
