/* bench_nor.c - bench command group `n`: the optional NOR (CS2 GP7) on the shared 1-bit SPI bus.
 *   n id | n read <addr> [len] | n speed [MB] | n bus [passes] | n sfdp | n margin [N...]   read only
 *   n use N d [on|bypass] | n use default                     the bus timing (shared with p use)
 *   n wtest yes <sector> | n etest yes <sector> [count] | n async yes <sector> [64] | n reprog yes <sector> |
 *   n wtest1 yes <sector>                                      write tests: only sectors behind C:
 *                                                              (hdd_nor_range_behind), refused before any bus access
 * Which chips count as supported comes from the firmware's own policy (ru_nor_id_reason, rp2atu/nor_policy.h): no NOR
 * (ID 00 00 00 / FF FF FF) is no fault, a chip C: cannot use is one (red LED 2x at the start).
 * The NOR holds drive C: - nothing here writes a sector of C: (the write tests refuse them), and nothing writes a
 * status register. The references of n bus, n margin and n wtest1 are read bit-banged (about 1 MHz, independent of the bus
 * timing under test). */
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
#include "rp2atu/port/spi_bus.h"
#include "rp2atu/args.h"
#include "rp2atu/hdd_nor.h"
#include "rp2atu/nor_policy.h"
#include "rp2atu/nordrv/nor_dev.h"
#include "rp2atu/nordrv/nor_ptest.h"
#include "rp2atu/psram/psram_cmd.h"
#include "rp2atu/psram/psram_scan.h"
#include "rp2atu/psram/spi_prog.h"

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

static void bus_text(char *b, size_t n)
{
    ru_bus_cfg_t c;
    bench_bus_cfg(&c);
    bench_bus_text(&c, b, (unsigned)n);
}

static void print_timing(void)
{
    char t[64];
    bus_text(t, sizeof t);
    printf("bus %s, NOR read budget %lu SCK clocks (%u us with interrupts off), write budget %lu bytes (%u us)\n", t,
           (unsigned long)ru_ns_read_clocks_max(), RU_NS_IRQ_BUDGET_US, (unsigned long)ru_ns_write_bytes_max(),
           RU_NS_WRITE_BUDGET_US);
}

void bench_nor_timing_changed(void)
{
    if (nd.bus.xfer != NULL)
        ru_ns_budget(&nd);
}

/* the driver on the PIO bus: reset + ID; never writes */
static int nor_init(void)
{
    ru_ns_attach(&nd);
    nd_rc = ru_nd_init(&nd);
    return nd_rc;
}

/* the same chip over the bit-banged bus (a copy of the driver state; read only here) */
static ru_nd_dev_t bb_dev(void)
{
    ru_nd_dev_t b = nd;
    b.bus = ru_ns_bus_bb();
    b.read_clocks_max = 0u; /* interrupts stay on */
    return b;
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

bool bench_nor_start_check(void)
{
    const int rc = nor_init();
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
    const ru_nor_read_t rd = ru_ns_read_check(&nd);
    char t[64];
    bus_text(t, sizeof t);
    if (rd == RU_NOR_READ_COMPARE_BAD) {
        printf("nor FAILED: %02X%02X%02X %lu MB, bus %s: read check failed (the firmware leaves C: off)\n", nd.id[0],
               nd.id[1], nd.id[2], (unsigned long)(nd.size >> 20), t);
        return false;
    }
    printf("nor %02X%02X%02X %lu MB, bus %s, read check ok (%s)\n", nd.id[0], nd.id[1], nd.id[2],
           (unsigned long)(nd.size >> 20), t, rd == RU_NOR_READ_SFDP ? "SFDP + compare" : "compare");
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

/* n id: bit-banged reset + ID, then the init over the PIO bus (reset, ID), status */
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
    const int rc = nor_init();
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
    print_sr();
    if (memcmp(id_bb, nd.id, 3u) != 0) {
        bench_fail("n id %02X%02X%02X (bit-banged %02X%02X%02X differs)", nd.id[0], nd.id[1], nd.id[2], id_bb[0],
                   id_bb[1], id_bb[2]);
        return;
    }
    bench_ok("n id %02X%02X%02X %s, %lu MB", nd.id[0], nd.id[1], nd.id[2], nd.chip.name, (unsigned long)(nd.size >> 20));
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
    const uint32_t t0 = time_us_32();
    const int rc = ru_nd_read(&nd, addr, buf, len);
    const uint32_t us = time_us_32() - t0;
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
    const uint32_t x0 = ru_ns_xfers, st0 = ru_bus_rx_stalls;
    ru_ns_irq_us_max = 0;
    uint32_t us = 0, sum = 0;
    for (uint32_t a = 0; a < total; a += sizeof buf) {
        const uint32_t t0 = time_us_32();
        const int rc = ru_nd_read(&nd, a, buf, sizeof buf);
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
           (unsigned long)(ru_ns_xfers - x0), (unsigned long)(ru_bus_rx_stalls - st0), (unsigned long)ru_ns_irq_us_max,
           (unsigned long)sum);
    bench_ok("n speed %lu MB in %lu ms = %lu KB/s (%lu.%02lu MB/s)", (unsigned long)mb, (unsigned long)(us / 1000u),
             (unsigned long)kbps, (unsigned long)(kbps / 1024u), (unsigned long)(kbps * 100u / 1024u % 100u));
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
    if (!bench_ps_read(w->pos, buf, w->burst)) {
        w->failed = true;
        return;
    }
    w->scan.seed = w->seed_cur;
    ru_psram_scan_check(&w->scan, w->pos, buf, w->burst);
    ru_psram_scan_t s;
    ru_psram_scan_init(&s, w->seed_new);
    ru_psram_scan_fill(&s, buf, w->pos, w->burst);
    if (!bench_ps_write(w->pos, buf, w->burst)) {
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
            if (!bench_ps_write(a, buf, w->burst))
                return false;
        } else {
            if (!bench_ps_read(a, buf, w->burst))
                return false;
            w->scan.seed = a < w->pos ? w->seed_new : w->seed_cur;
            ru_psram_scan_check(&w->scan, a, buf, w->burst);
        }
    }
    return true;
}

/* PSRAM up (ID, bus) and the walk over BUS_PS_SIZE filled; false = FAIL line printed */
static bool walk_start(const char *cmd)
{
    if (!bench_psram_up(cmd))
        return false;
    memset(&walk, 0, sizeof walk);
    walk.size = BUS_PS_SIZE;
    walk.burst = bench_psram_burst();
    walk.seed_cur = seed_next++;
    walk.seed_new = seed_next++;
    ru_psram_scan_init(&walk.scan, walk.seed_cur);
    if (walk.burst == 0u || !ps_region(&walk, true, walk.seed_cur)) {
        bench_fail("%s: PSRAM transfer refused", cmd);
        return false;
    }
    return true;
}

/* CRC-32 of len bytes from addr over driver d */
static int crc_read(ru_nd_dev_t *d, uint32_t addr, uint32_t len, uint32_t *crc_out)
{
    static uint8_t buf[BUS_NOR_CHUNK];
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t a = 0; a < len; a += sizeof buf) {
        const int rc = ru_nd_read(d, addr + a, buf, sizeof buf);
        if (rc != RU_ND_OK)
            return rc;
        crc = crc32_update(crc, buf, sizeof buf);
    }
    *crc_out = ~crc;
    return RU_ND_OK;
}

/* n bus [passes]: each pass reads BUS_NOR_LEN from address 0 in 512-byte pieces with a PSRAM burst (read-check +
 * rewrite) after every piece; every pass's NOR CRC-32 must equal the bit-banged reference. PSRAM bytes and NOR bytes
 * both checked. */
static void cmd_bus(int argc, char **argv)
{
    uint32_t passes = 100u;
    if (argc > 2 && (!ru_args_u32(argv[2], &passes) || passes == 0u)) {
        bench_fail("n bus [passes]");
        return;
    }
    if (!need_nor("n bus"))
        return;
    uint32_t crc_ref = 0;
    ru_nd_dev_t bb = bb_dev();
    int rc = crc_read(&bb, 0u, BUS_NOR_LEN, &crc_ref);
    if (rc != RU_ND_OK) {
        bench_fail("n bus: bit-banged reference read: %s", ru_nd_err_name(rc));
        return;
    }
    printf("n bus: reference CRC %08lX (bit-banged)\n", (unsigned long)crc_ref);
    if (!walk_start("n bus"))
        return;
    char t[64];
    bus_text(t, sizeof t);
    const uint32_t st0 = ru_bus_rx_stalls, t0 = to_ms_since_boot(get_absolute_time());
    ru_ns_irq_us_max = 0;
    printf("n bus %s: %lu passes; NOR read %lu KB from 0 (CRC-32 compared), PSRAM %lu KB walk (burst %lu, read-check + "
           "rewrite) between the NOR reads\n",
           t, (unsigned long)passes, (unsigned long)(BUS_NOR_LEN >> 10), (unsigned long)(BUS_PS_SIZE >> 10),
           (unsigned long)walk.burst);
    uint8_t buf[BUS_NOR_CHUNK];
    uint32_t nor_errors = 0, done = 0;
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
                   (unsigned long)crc, crc == crc_ref ? "= reference" : "REFERENCE MISMATCH",
                   (unsigned long)walk.scan.errors);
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
             "n bus %lu passes, NOR reference CRC %08lX, %lu CRC errors%s, PSRAM %lu KB checked %lu errors, %lu RX "
             "stalls, irq-off max %lu us, %lu s%s%s",
             (unsigned long)done, (unsigned long)crc_ref, (unsigned long)nor_errors,
             nor_errors ? " (reference mismatch)" : "", (unsigned long)(walk.scan.bytes >> 10),
             (unsigned long)walk.scan.errors, (unsigned long)(ru_bus_rx_stalls - st0), (unsigned long)ru_ns_irq_us_max,
             (unsigned long)((to_ms_since_boot(get_absolute_time()) - t0) / 1000u), rc ? ", stopped: " : walked ? "" : ", PSRAM transfer refused",
             rc ? ru_nd_err_name(rc) : "");
    if (ok)
        bench_ok("%s", msg);
    else
        bench_fail("%s", msg);
}

/* ---- the write tests: only sectors behind C: ---- */

/* true if the count sectors from sector all lie behind C: (hdd_nor_range_behind); else the refusal is printed */
static bool behind_ok(const char *cmd, uint32_t sector, uint32_t count)
{
    const uint32_t first = hdd_nor_first_sector_behind(nd.id[2]), last = nd.size / RU_ND_SECTOR - 1u;
    if (first == 0u) {
        bench_fail("%s: no C: layout for this chip (ID %02X %02X %02X) - refused", cmd, nd.id[0], nd.id[1], nd.id[2]);
        return false;
    }
    if (hdd_nor_range_behind(nd.id[2], sector, count) && sector + count - 1u <= last)
        return true;
    if (count == 1u)
        bench_fail("%s: sector %lu refused - only sectors behind C: (%lu..%lu on this chip)", cmd, (unsigned long)sector,
                   (unsigned long)first, (unsigned long)last);
    else
        bench_fail("%s: sectors %lu..%lu refused - only sectors behind C: (%lu..%lu on this chip)", cmd,
                   (unsigned long)sector, (unsigned long)(sector + count - 1u), (unsigned long)first,
                   (unsigned long)last);
    return false;
}

/* a whole page program (command + address + 256 bytes in one transaction) fits the write budget at the bench timing;
 * else nothing is written */
static bool budget_ok(const char *cmd)
{
    const uint32_t max = ru_ns_write_bytes_max();
    if (max >= 4u + RU_ND_PAGE)
        return true;
    bench_fail("%s: write budget at this timing: %lu bytes < %u - n use default; nothing written", cmd,
               (unsigned long)max, 4u + RU_ND_PAGE);
    return false;
}

/* "n <cmd> yes <sector> ..." with a NOR that came up; false = message printed (no bus access) */
static bool wr_args(int argc, char **argv, const char *usage, uint32_t *sector)
{
    if (argc < 3 || strcmp(argv[2], "yes") != 0) {
        bench_fail("destructive, needs \"%s\"", usage);
        return false;
    }
    if (argc < 4 || !ru_args_u32(argv[3], sector)) {
        bench_fail("%s (4 KB sector number, sectors behind C: only; n id shows the size)", usage);
        return false;
    }
    return need_nor(argv[1]);
}

/* ---- n wtest ---- */

/* n wtest yes <sector>: erases the 4 KB sector (behind C:), programs 16 pages of pattern, reads back */
static void cmd_wtest(int argc, char **argv)
{
    static uint8_t buf[RU_ND_PAGE];
    uint32_t sector;
    if (!wr_args(argc, argv, "n wtest yes <sector>", &sector) || !behind_ok("n wtest", sector, 1u) ||
        !budget_ok("n wtest"))
        return;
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

/* ---- erase timings, asynchronous erase, re-programming, SFDP ---- */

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

/* n etest yes <sector> [count]: erase timing. count (default 16) 4 KB sectors from <sector> - all behind C: - each
 * with one programmed page first (20h, synchronous = command + BUSY wait), then up to 4 blocks of 64 KB (D8h) from the
 * first 64 KB boundary >= <sector>, only blocks wholly behind C: (16 MB and 4 MB: 2, 8 MB: none), and the page program
 * times of all those pages. */
static void cmd_etest(int argc, char **argv)
{
    static uint8_t page[RU_ND_PAGE];
    uint32_t sector, count = 16u;
    if (!wr_args(argc, argv, "n etest yes <sector> [count]", &sector))
        return;
    if (argc > 4 && (!ru_args_u32(argv[4], &count) || count == 0u || count > 256u)) {
        bench_fail("n etest yes <sector> [count] (count 1..256, sectors behind C: only)");
        return;
    }
    if (!behind_ok("n etest", sector, count) || !budget_ok("n etest"))
        return;
    const uint32_t bsec = (sector + 15u) & ~15u; /* first 64 KB boundary, in sectors */
    unsigned blocks = 0u;
    while (blocks < 4u && hdd_nor_range_behind(nd.id[2], bsec + 16u * blocks, 16u) &&
           (bsec + 16u * blocks + 16u) * RU_ND_SECTOR <= nd.size)
        blocks++;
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
    for (uint32_t i = 0; i < blocks && rc == RU_ND_OK; i++) {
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
        bench_fail("n async yes <sector> [64] (64 needs a multiple of 16; sectors behind C: only)");
        return;
    }
    if (!behind_ok("n async", sector, b64 ? 16u : 1u) || !budget_ok("n async"))
        return;
    const uint32_t len = b64 ? RU_ND_BLOCK64 : RU_ND_SECTOR, addr = sector * RU_ND_SECTOR;
    if (!walk_start("n async"))
        return;
    memset(page, 0x00, sizeof page);
    int rc = ru_nd_program(&nd, addr, page, sizeof page);
    if (rc == RU_ND_OK)
        rc = ru_nd_program(&nd, addr + len - RU_ND_PAGE, page, sizeof page);
    if (rc != RU_ND_OK) {
        bench_fail("n async: setup failed (%s)", ru_nd_err_name(rc));
        return;
    }
    const uint32_t x0 = ru_bus_xfers;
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
           "%lu BUSY polls (longest %lu us), longest walk step %lu us, %lu bus transactions\n",
           b64 ? "64 KB" : "4 KB", (unsigned long)us_start, (unsigned long)(us_erase / 1000u),
           (unsigned long)(us_erase % 1000u), (unsigned long)steps, (unsigned long)(walk.scan.bytes >> 10),
           (unsigned long)polls, (unsigned long)us_busy_max, (unsigned long)us_step_max,
           (unsigned long)(ru_bus_xfers - x0));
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
    if (!wr_args(argc, argv, "n reprog yes <sector>", &sector) || !behind_ok("n reprog", sector, 1u) ||
        !budget_ok("n reprog"))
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
 * table: density (DWORD 2) and the erase types (DWORDs 8, 9). */
static void cmd_sfdp(void)
{
    static uint8_t b[RU_ND_SFDP_SIZE];
    if (!need_nor("n sfdp"))
        return;
    const int rc = ru_nd_read_sfdp(&nd, 0u, b, sizeof b);
    if (rc != RU_ND_OK) {
        bench_fail("n sfdp: %s", ru_nd_err_name(rc));
        return;
    }
    printf("SFDP bytes 0..15:");
    for (unsigned i = 0; i < 16u; i++)
        printf(" %02X", b[i]);
    printf("\n");
    if (memcmp(b, "SFDP", 4u) != 0) {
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
    bench_ok("n sfdp %u.%u, %u header(s)%s", b[5], b[4], nph, decoded ? ", basic table decoded" : "");
}

/* ---- the reference window: n margin, n wtest1 ---- */

/* per-KB CRCs of 64 KB from the start of C:'s data area (boot sector, FATs, root directory - read only); at least
 * REF_MIN_KB of them must hold data (not only FFh/00h), else a read check there proves nothing and the command fails */
#define REF_BASE HDD_NOR_DATA_BASE
#define REF_KB 64u
#define REF_MIN_KB 48u
static uint32_t ref_base = REF_BASE; /* the 64 KB window found by ref_take */

/* per-KB CRCs of the window over driver d; *content = KB that are not only FFh/00h */
static int ref_kb(ru_nd_dev_t *d, uint32_t crcs[REF_KB], uint32_t *content)
{
    static uint8_t buf[1024];
    *content = 0u;
    for (uint32_t k = 0; k < REF_KB; k++) {
        const int rc = ru_nd_read(d, ref_base + k * 1024u, buf, sizeof buf);
        if (rc != RU_ND_OK)
            return rc;
        crcs[k] = ~crc32_update(0xFFFFFFFFu, buf, sizeof buf);
        *content += !ru_spi_bytes_uniform(buf, sizeof buf);
    }
    return RU_ND_OK;
}

/* The reference: the first 64 KB window of C:'s data area (from 11000h, in 64 KB steps, read over the PIO bus) that
 * holds enough data, then its per-KB CRCs read bit-banged (independent of the bus timing). false = FAIL line printed. */
static bool ref_take(const char *cmd, uint32_t crcs[REF_KB])
{
    const uint32_t end = hdd_nor_first_sector_behind(nd.id[2]) * RU_ND_SECTOR;
    uint32_t content = 0;
    int rc = RU_ND_OK;
    for (ref_base = REF_BASE; ref_base + REF_KB * 1024u <= end; ref_base += REF_KB * 1024u) {
        rc = ref_kb(&nd, crcs, &content);
        if (rc != RU_ND_OK || content >= REF_MIN_KB)
            break;
    }
    if (ref_base + REF_KB * 1024u > end)
        ref_base = REF_BASE; /* none found: report the first window */
    if (rc == RU_ND_OK) {
        ru_nd_dev_t bb = bb_dev();
        rc = ref_kb(&bb, crcs, &content);
    }
    if (rc != RU_ND_OK) {
        bench_fail("%s: reference read: %s", cmd, ru_nd_err_name(rc));
        return false;
    }
    printf("reference %06lXh..%06lXh (bit-banged): %lu of %u KB hold data (not only FFh/00h)\n", (unsigned long)ref_base,
           (unsigned long)(ref_base + REF_KB * 1024u - 1u), (unsigned long)content, REF_KB);
    if (content < REF_MIN_KB) {
        bench_fail("%s: only %lu KB of the reference area hold data (need %u) - a read check there proves nothing",
                   cmd, (unsigned long)content, REF_MIN_KB);
        return false;
    }
    return true;
}

/* KB of the window whose CRC over the PIO bus differs from ref (0xFFFFFFFF = read failed) */
static uint32_t ref_bad_kb(const uint32_t ref[REF_KB])
{
    static uint32_t got[REF_KB];
    uint32_t content, bad = 0;
    if (ref_kb(&nd, got, &content) != RU_ND_OK)
        return 0xFFFFFFFFu;
    for (uint32_t k = 0; k < REF_KB; k++)
        bad += got[k] != ref[k];
    return bad;
}

static void win_text(uint32_t cycles, char *b, size_t n)
{
    const uint32_t ns = (uint32_t)((uint64_t)cycles * 1000000000u / clock_get_hz(clk_sys));
    snprintf(b, n, "%lu.%02lu us", (unsigned long)(ns / 1000u), (unsigned long)(ns / 10u % 100u));
}

/* n margin [N...]: per N, synchroniser setting and sample slot d the 64 KB reference window over the PIO bus; KB whose
 * CRC differs from the bit-banged reference ('s' = RX FIFO stalls) and the widest error-free window per row. The
 * bench timing is restored afterwards. */
static void cmd_margin(int argc, char **argv)
{
    static const unsigned def[] = {8u, 7u, 6u, 5u, 4u};
    static uint32_t ref[REF_KB];
    unsigned ns[16], nn = 0;
    for (int i = 2; i < argc && nn < 16u; i++) {
        uint32_t v;
        if (!ru_args_u32(argv[i], &v) || v < RU_SPI_PROG_PERIOD_MIN || v > RU_SPI_PROG_PERIOD_MAX) {
            bench_fail("n margin [N...]: N %s not in %u..%u", argv[i], RU_SPI_PROG_PERIOD_MIN, RU_SPI_PROG_PERIOD_MAX);
            return;
        }
        ns[nn++] = v;
    }
    if (nn == 0u)
        for (unsigned k = 0; k < sizeof def / sizeof def[0]; k++)
            ns[nn++] = def[k];
    if (!need_nor("n margin") || !ref_take("n margin", ref))
        return;
    ru_bus_cfg_t keep, c;
    bench_bus_cfg(&keep);
    const uint32_t sys = clock_get_hz(clk_sys), t0 = to_ms_since_boot(get_absolute_time());
    bool ok = true, all = true;
    bench_tick_start();
    ru_ns_rd_cycles_max = 0u;
    printf("NOR read margin: %u KB from %06lXh per slot, compared per KB with the bit-banged read; per slot d: wrong KB "
           "('s' = RX FIFO stalls)\n",
           REF_KB, (unsigned long)ref_base);
    for (unsigned k = 0; k < nn && ok; k++) {
        for (unsigned sy = 0; sy < 2u && ok; sy++) {
            uint32_t err[2u * RU_SPI_PROG_PERIOD_MAX];
            printf("N %2u (%lu.%02lu MHz) sync %-6s:", ns[k], (unsigned long)(sys / ns[k] / 1000000u),
                   (unsigned long)(sys / ns[k] / 10000u % 100u), sy ? "bypass" : "on");
            for (unsigned d = 0; d < 2u * ns[k]; d++) {
                c.period = ns[k];
                c.sample = d;
                c.sync_bypass = sy != 0u;
                if (!bench_bus_use(&c)) {
                    err[d] = 0xFFFFFFFFu;
                    printf(" -");
                    continue;
                }
                const uint32_t st0 = ru_bus_rx_stalls;
                err[d] = ref_bad_kb(ref);
                if (err[d] == 0xFFFFFFFFu) {
                    ok = false;
                    break;
                }
                printf(" %lu%s", (unsigned long)err[d], ru_bus_rx_stalls != st0 ? "s" : "");
            }
            if (!ok)
                break;
            unsigned first, len;
            ru_spi_prog_window(err, 2u * ns[k], &first, &len);
            if (len == 0u) {
                printf("  -> no window\n");
                all = false;
            } else {
                printf("  -> window d %u..%u (%u)\n", first, first + len - 1u, len);
            }
        }
    }
    char sv[24];
    win_text(ru_ns_rd_cycles_max, sv, sizeof sv);
    bench_tick_stop();
    (void)bench_bus_use(&keep);
    const uint32_t ms = to_ms_since_boot(get_absolute_time()) - t0;
    if (!ok)
        bench_fail("n margin: read failed");
    else if (all)
        bench_ok("n margin %u KB (%lu ms), read window max %s", REF_KB, (unsigned long)ms, sv);
    else
        bench_fail("n margin %u KB: a row without a window (%lu ms), read window max %s", REF_KB, (unsigned long)ms, sv);
}

/* status registers 1..3 (read only); false = a read failed */
static bool read_sr3(uint8_t sr[3])
{
    for (unsigned i = 0; i < 3u; i++)
        if (ru_nd_read_sr(&nd, i + 1u, &sr[i]) != RU_ND_OK)
            return false;
    return true;
}

/* n wtest1 yes <sector>: DESTRUCTIVE for that sector only, which must lie behind C: (hdd_nor_sector_behind).
 * Order: SR1-SR3; the reference window (64 KB of C: data, read only) bit-banged, then over the PIO bus at the bench
 * timing - no write if one KB differs; erase; blank check; 16 pages of 256 bytes, each one 260-byte transaction
 * (driver: WREN, 02h + address + 256 bytes, BUSY poll = tPP); read back; at the end SR1-SR3 again - any change is
 * reported. */
static void cmd_wtest1(int argc, char **argv)
{
    static uint8_t page[RU_ND_PAGE], buf[RU_ND_SECTOR];
    static uint32_t ref[REF_KB];
    uint32_t sector;
    if (!wr_args(argc, argv, "n wtest1 yes <sector>", &sector) || !behind_ok("n wtest1", sector, 1u) ||
        !budget_ok("n wtest1"))
        return;
    const uint32_t addr = sector * RU_ND_SECTOR, seed = 0x5171Eu;
    uint8_t sr0[3], sr1[3];
    if (!read_sr3(sr0)) {
        bench_fail("n wtest1: status registers not readable - nothing written");
        return;
    }
    printf("status registers before: SR1 %02X SR2 %02X SR3 %02X\n", sr0[0], sr0[1], sr0[2]);
    if (!ref_take("n wtest1", ref))
        return;
    char nm[64], sv[24];
    bus_text(nm, sizeof nm);
    const uint32_t bad_kb = ref_bad_kb(ref);
    if (bad_kb != 0u || !nd.ready) {
        bench_fail("n wtest1 %s: path check failed (%lu of %u KB differ from the bit-banged read) - nothing written", nm,
                   (unsigned long)(bad_kb == 0xFFFFFFFFu ? REF_KB : bad_kb), REF_KB);
        return;
    }
    bench_tick_start();
    ru_ns_wr_cycles_max = 0u;
    nd.max_prog_us = 0u;
    uint32_t t0 = time_us_32();
    int rc = ru_nd_erase_sector(&nd, addr);
    const uint32_t us_erase = time_us_32() - t0;
    uint32_t blank = 0, wrong = 0, tpp_min = 0xFFFFFFFFu, tpp_max = 0, tpp_sum = 0, progs = 0;
    if (rc == RU_ND_OK)
        rc = ru_nd_read(&nd, addr, buf, sizeof buf);
    for (uint32_t i = 0; rc == RU_ND_OK && i < sizeof buf; i++)
        blank += buf[i] != 0xFFu;
    for (uint32_t a = 0; rc == RU_ND_OK && a < RU_ND_SECTOR; a += RU_ND_PAGE) {
        for (uint32_t i = 0; i < RU_ND_PAGE; i++)
            page[i] = ru_nd_pattern(addr + a + i, seed);
        t0 = time_us_32();
        rc = ru_nd_program(&nd, addr + a, page, RU_ND_PAGE); /* one transaction: 4 + 256 bytes */
        const uint32_t us = time_us_32() - t0;
        if (rc != RU_ND_OK)
            break;
        progs++;
        tpp_sum += us;
        tpp_min = us < tpp_min ? us : tpp_min;
        tpp_max = us > tpp_max ? us : tpp_max;
    }
    if (rc == RU_ND_OK)
        rc = ru_nd_read(&nd, addr, buf, sizeof buf);
    for (uint32_t i = 0; rc == RU_ND_OK && i < sizeof buf; i++)
        wrong += buf[i] != ru_nd_pattern(addr + i, seed);
    win_text(ru_ns_wr_cycles_max, sv, sizeof sv);
    bench_tick_stop();
    const bool sr_read = read_sr3(sr1);
    if (!sr_read || memcmp(sr0, sr1, sizeof sr0) != 0) {
        printf("!!! STATUS REGISTERS CHANGED: before SR1 %02X SR2 %02X SR3 %02X, after SR1 %02X SR2 %02X SR3 %02X%s - "
               "check write protection (BP/SRP bits) before using C:\n",
               sr0[0], sr0[1], sr0[2], sr1[0], sr1[1], sr1[2], sr_read ? "" : " (after: read failed)");
        bench_fail("n wtest1 %s sector %lu: STATUS REGISTERS CHANGED (SR1 %02X->%02X SR2 %02X->%02X SR3 %02X->%02X)",
                   nm, (unsigned long)sector, sr0[0], sr1[0], sr0[1], sr1[1], sr0[2], sr1[2]);
        return;
    }
    printf("status registers after: unchanged\n");
    if (rc != RU_ND_OK) {
        bench_fail("n wtest1 %s sector %lu: %s after %lu pages", nm, (unsigned long)sector, ru_nd_err_name(rc),
                   (unsigned long)progs);
        return;
    }
    printf("erase 4 KB %lu.%03lu ms, %lu non-blank after erase; 16 pages of 256 B, one 260-byte transaction each: page "
           "program (WREN + 02h + BUSY wait) min %lu avg %lu max %lu us\n",
           (unsigned long)(us_erase / 1000u), (unsigned long)(us_erase % 1000u), (unsigned long)blank,
           (unsigned long)tpp_min, (unsigned long)(tpp_sum / 16u), (unsigned long)tpp_max);
    if (wrong == 0u && blank == 0u)
        bench_ok("n wtest1 %s sector %lu (%06lXh): 0 wrong bytes, page program avg %lu us, write window max %s", nm,
                 (unsigned long)sector, (unsigned long)addr, (unsigned long)(tpp_sum / 16u), sv);
    else
        bench_fail("n wtest1 %s sector %lu (%06lXh): %lu wrong bytes, %lu non-blank, write window max %s", nm,
                   (unsigned long)sector, (unsigned long)addr, (unsigned long)wrong, (unsigned long)blank, sv);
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
    else if (strcmp(a, "sfdp") == 0)
        cmd_sfdp();
    else if (strcmp(a, "margin") == 0)
        cmd_margin(argc, argv);
    else if (strcmp(a, "use") == 0)
        bench_cmd_use("n use", argv + 2, (unsigned)(argc - 2));
    else if (strcmp(a, "wtest") == 0)
        cmd_wtest(argc, argv);
    else if (strcmp(a, "etest") == 0)
        cmd_etest(argc, argv);
    else if (strcmp(a, "async") == 0)
        cmd_async(argc, argv);
    else if (strcmp(a, "reprog") == 0)
        cmd_reprog(argc, argv);
    else if (strcmp(a, "wtest1") == 0)
        cmd_wtest1(argc, argv);
    else if (argc == 1)
        bench_ok("n: id | read <addr> [len] | speed [MB] | bus [passes] | sfdp | margin [N...] (read only) | "
                 "use N d [on|bypass] | use default | wtest|etest|async|reprog|wtest1 yes <sector> (write tests, "
                 "sectors behind C: only)");
    else
        bench_fail("unknown n command %s (n = list)", a);
}

void bench_nor_init(void)
{
    static const bench_cmd_t cmds[] = {
        {"n", cmd_n, "NOR: id, read, speed, bus, sfdp, margin (read only); use; wtest/etest/async/reprog/wtest1 yes <sector> (write tests, sectors behind C: only)"},
    };
    bench_register(cmds, 1);
}
