/* Bench group f: program-flash measurements for U5 (drive B: in the program flash).
 *
 * All writes stay in the test area BF_BASE .. BF_END (1C0000h - 1FEFFFh, 63 sectors): above every current firmware
 * image (rp2atu_test with the 1.44 MB test floppy ends at about 1A4000h) and below the settings sector (1FF000h,
 * never touched). Writing commands need the word `yes`.
 *
 * Every flash operation runs through flash_safe_execute as the firmware's settings_flash.c (and later bflash.c) does:
 * core 0 with interrupts off, core 1 parked in the SDK's lockout handler. The first f command launches a core-1
 * "victim" loop (in RAM) that registers for the lockout and records the longest gap between two of its passes - the
 * time core 1 stood still; it is stopped again (multicore_reset_core1) at the end of every f command, so later
 * PSRAM/NOR timing commands run without it. Per operation the bench reports
 *   inner  the flash ROM call alone (timer read in the RAM callback),
 *   outer  the whole flash_safe_execute call (lockout entry + call + exit),
 *   c1     the longest core-1 gap during the operation (= lockout cost on core 1). */
#include <stdio.h>
#include <string.h>

#include "hardware/flash.h"
#include "hardware/structs/timer.h"
#include "pico/flash.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"
#include "pico/unique_id.h"
#include "rp2atu/args.h"
#include "rp2atu/flash_layout.h"
#include "rp2atu/port/bench.h"

#define BF_BASE 0x1C0000u
#define BF_END (PICO_FLASH_SIZE_BYTES - FLASH_SECTOR_SIZE) /* the settings sector stays untouched */
#define BF_SECTORS ((BF_END - BF_BASE) / FLASH_SECTOR_SIZE)
#define BF_SAFE_TIMEOUT_MS 500u

_Static_assert(BF_BASE % FLASH_SECTOR_SIZE == 0u && BF_END > BF_BASE, "test area");
/* the test area lies inside the B: region (13F000h-1FEFFFh): `f` destroys drive B: once it exists */
_Static_assert(BF_BASE >= 0x13F000u, "test area above every firmware image (B: base)");

extern char __flash_binary_end;

/* ---- core-1 victim ---- */

static volatile uint32_t c1_gap_max, c1_loops;
static volatile bool c1_clear, c1_started;

static void __not_in_flash_func(core1_victim)(void)
{
    multicore_lockout_victim_init();
    c1_started = true;
    uint32_t last = timer_hw->timerawl;
    for (;;) {
        uint32_t t = timer_hw->timerawl;
        if (c1_clear) {
            c1_clear = false;
            c1_gap_max = 0;
            last = t;
        }
        uint32_t g = t - last;
        if (g > c1_gap_max)
            c1_gap_max = g;
        last = t;
        c1_loops++;
    }
}

static void c1_stop(void)
{
    if (!c1_started)
        return;
    multicore_reset_core1();
    c1_started = false;
}

static void c1_ensure(void)
{
    if (c1_started)
        return;
    multicore_launch_core1(core1_victim);
    while (!c1_started)
        tight_loop_contents();
    sleep_ms(2);
}

/* clears the core-1 maximum and waits until the victim saw it (one pass) */
static void c1_reset_max(void)
{
    c1_clear = true;
    uint32_t t0 = time_us_32();
    while (c1_clear && time_us_32() - t0 < 1000u)
        tight_loop_contents();
}

/* ---- operations inside flash_safe_execute (RAM, interrupts off, core 1 parked) ---- */

typedef enum { OP_ERASE, OP_PROG, OP_CMD } op_kind_t;

typedef struct {
    op_kind_t kind;
    uint32_t off, len;
    const uint8_t *data;
    uint8_t *rx;
    uint32_t t_in0, t_in1;
} op_ctx_t;

static void __not_in_flash_func(op_run)(void *param)
{
    op_ctx_t *c = param;
    c->t_in0 = timer_hw->timerawl;
    if (c->kind == OP_ERASE)
        flash_range_erase(c->off, c->len);
    else if (c->kind == OP_PROG)
        flash_range_program(c->off, c->data, c->len);
    else
        flash_do_cmd_cs(c->data, c->rx, c->len, 0);
    c->t_in1 = timer_hw->timerawl;
}

typedef struct {
    uint32_t n, sum, min, max;
} stat_t;

static void stat_init(stat_t *s)
{
    memset(s, 0, sizeof *s);
    s->min = UINT32_MAX;
}

static void stat_add(stat_t *s, uint32_t v)
{
    s->n++;
    s->sum += v;
    if (v < s->min)
        s->min = v;
    if (v > s->max)
        s->max = v;
}

static void stat_print(const char *name, const stat_t *s)
{
    if (s->n == 0u)
        return;
    printf("  %-6s min %6lu  mean %6lu  max %6lu us  (n %lu)\n", name, (unsigned long)s->min,
           (unsigned long)(s->sum / s->n), (unsigned long)s->max, (unsigned long)s->n);
}

typedef struct {
    stat_t inner, outer, over, c1;
} op_stats_t;

static void op_stats_init(op_stats_t *st)
{
    stat_init(&st->inner);
    stat_init(&st->outer);
    stat_init(&st->over);
    stat_init(&st->c1);
}

static void op_stats_print(const op_stats_t *st)
{
    stat_print("inner", &st->inner);
    stat_print("outer", &st->outer);
    stat_print("lock", &st->over); /* outer - inner: lockout entry/exit + call overhead */
    stat_print("c1", &st->c1);
}

/* runs one operation; false = flash_safe_execute refused (printed) */
static bool op_exec(op_ctx_t *c, op_stats_t *st)
{
    c1_reset_max();
    uint32_t t0 = time_us_32();
    int rc = flash_safe_execute(op_run, c, BF_SAFE_TIMEOUT_MS);
    uint32_t t1 = time_us_32();
    if (rc != PICO_OK) {
        bench_fail("flash_safe_execute returned %d", rc);
        return false;
    }
    sleep_us(200); /* let the victim run a few passes after its release */
    if (st) {
        uint32_t inner = c->t_in1 - c->t_in0, outer = t1 - t0;
        stat_add(&st->inner, inner);
        stat_add(&st->outer, outer);
        stat_add(&st->over, outer - inner);
        stat_add(&st->c1, c1_gap_max);
    }
    return true;
}

static bool op_erase(uint32_t off, op_stats_t *st)
{
    op_ctx_t c = {.kind = OP_ERASE, .off = off, .len = FLASH_SECTOR_SIZE};
    return op_exec(&c, st);
}

static bool op_prog(uint32_t off, const uint8_t *page, op_stats_t *st)
{
    op_ctx_t c = {.kind = OP_PROG, .off = off, .len = FLASH_PAGE_SIZE, .data = page};
    return op_exec(&c, st);
}

static const uint8_t *xip(uint32_t off)
{
    return (const uint8_t *)(XIP_BASE + off);
}

static bool all_ff(uint32_t off, uint32_t len)
{
    const uint8_t *p = xip(off);
    for (uint32_t i = 0; i < len; i++)
        if (p[i] != 0xFFu)
            return false;
    return true;
}

static bool area_ok(void)
{
    uint32_t img_end = (uint32_t)((uintptr_t)&__flash_binary_end - XIP_BASE);
    if (img_end > BF_BASE) {
        bench_fail("bench image ends at %06lXh, inside the test area %06Xh", (unsigned long)img_end, BF_BASE);
        return false;
    }
    return true;
}

static bool need_yes(int argc, char **argv, const char *usage)
{
    if (argc < 3 || strcmp(argv[2], "yes") != 0) {
        bench_fail("usage: %s (writes the test area %06Xh-%06lXh)", usage, BF_BASE, (unsigned long)(BF_END - 1u));
        return false;
    }
    return area_ok();
}

/* ---- commands ---- */

static void cmd_id(void)
{
    c1_ensure();
    uint8_t tx[4] = {0x9F, 0, 0, 0}, rx[4] = {0};
    op_ctx_t c = {.kind = OP_CMD, .len = 4, .data = tx, .rx = rx};
    op_stats_t st;
    op_stats_init(&st);
    if (!op_exec(&c, &st))
        return;
    pico_unique_board_id_t id; /* cached at start-up (flash_get_unique_id would run with interrupts on) */
    pico_get_unique_board_id(&id);
    const uint8_t *uid = id.id;
    uint32_t img_end = (uint32_t)((uintptr_t)&__flash_binary_end - XIP_BASE);
    printf("JEDEC ID %02X %02X %02X (capacity 2^%u B), unique id %02X%02X%02X%02X%02X%02X%02X%02X\n", rx[1], rx[2],
           rx[3], rx[3], uid[0], uid[1], uid[2], uid[3], uid[4], uid[5], uid[6], uid[7]);
    printf("test area %06Xh-%06lXh (%u sectors), bench image ends %06lXh, settings sector %06lXh untouched\n", BF_BASE,
           (unsigned long)(BF_END - 1u), (unsigned)BF_SECTORS, (unsigned long)img_end, (unsigned long)BF_END);
    op_stats_print(&st);
    bench_ok("f id %02X %02X %02X", rx[1], rx[2], rx[3]);
}

/* f etest yes [n]: erase n sectors (4 KB each) of the test area, one flash_safe_execute per sector */
static void cmd_etest(int argc, char **argv)
{
    if (!need_yes(argc, argv, "f etest yes [n 1..63]"))
        return;
    uint32_t n = 32;
    if (argc > 3 && (!ru_args_u32(argv[3], &n) || n < 1u || n > BF_SECTORS)) {
        bench_fail("f etest: n 1..%u", (unsigned)BF_SECTORS);
        return;
    }
    c1_ensure();
    /* program one byte per sector first, so every erase has something to erase (an erased sector erases as fast) */
    static uint8_t page[FLASH_PAGE_SIZE];
    memset(page, 0xFF, sizeof page);
    page[0] = 0x00;
    uint32_t pre = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t off = BF_BASE + i * FLASH_SECTOR_SIZE;
        if (xip(off)[0] == 0xFFu) {
            if (!op_prog(off, page, NULL))
                return;
            pre++;
        }
    }
    op_stats_t st;
    op_stats_init(&st);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t off = BF_BASE + i * FLASH_SECTOR_SIZE;
        if (!op_erase(off, &st))
            return;
        if (!all_ff(off, FLASH_SECTOR_SIZE))
            bad++;
    }
    printf("erase 4 KB x %lu at %06Xh (%lu sectors pre-programmed with one byte):\n", (unsigned long)n, BF_BASE,
           (unsigned long)pre);
    op_stats_print(&st);
    if (bad != 0u) {
        bench_fail("f etest: %lu sectors not blank after the erase", (unsigned long)bad);
        return;
    }
    bench_ok("f etest %lu sectors, erase mean %lu max %lu us, core 1 parked max %lu us", (unsigned long)n,
             (unsigned long)(st.inner.sum / st.inner.n), (unsigned long)st.inner.max, (unsigned long)st.c1.max);
}

static uint8_t pattern(uint32_t page, uint32_t i)
{
    return (uint8_t)(0x5Au ^ (page * 29u) ^ (i * 7u) ^ (i >> 3));
}

/* f prog yes [n]: erase the first test sector, program n pages (256 B), verify */
static void cmd_prog(int argc, char **argv)
{
    if (!need_yes(argc, argv, "f prog yes [n 1..16]"))
        return;
    uint32_t n = 16;
    if (argc > 3 && (!ru_args_u32(argv[3], &n) || n < 1u || n > FLASH_SECTOR_SIZE / FLASH_PAGE_SIZE)) {
        bench_fail("f prog: n 1..16");
        return;
    }
    c1_ensure();
    op_stats_t se, sp;
    op_stats_init(&se);
    op_stats_init(&sp);
    if (!op_erase(BF_BASE, &se))
        return;
    static uint8_t page[FLASH_PAGE_SIZE];
    uint32_t bad = 0;
    for (uint32_t p = 0; p < n; p++) {
        for (uint32_t i = 0; i < FLASH_PAGE_SIZE; i++)
            page[i] = pattern(p, i);
        uint32_t off = BF_BASE + p * FLASH_PAGE_SIZE;
        if (!op_prog(off, page, &sp))
            return;
        if (memcmp(xip(off), page, FLASH_PAGE_SIZE) != 0)
            bad++;
    }
    printf("erase 4 KB at %06Xh:\n", BF_BASE);
    op_stats_print(&se);
    printf("program %lu pages of 256 B:\n", (unsigned long)n);
    op_stats_print(&sp);
    if (bad != 0u) {
        bench_fail("f prog: %lu pages differ after programming", (unsigned long)bad);
        return;
    }
    bench_ok("f prog %lu pages, page mean %lu max %lu us, core 1 parked max %lu us", (unsigned long)n,
             (unsigned long)(sp.inner.sum / sp.inner.n), (unsigned long)sp.inner.max, (unsigned long)sp.c1.max);
}

/* f reprog yes: the hdd_nor record / done-byte pattern on one page of the second test sector:
 *   1. eight 32-B records programmed one after another into the same page (each time a full page, FFh elsewhere);
 *      byte 31 of each record stays FFh (its "done" byte), byte 30 of record 0 is F0h
 *   2. the done byte of every record programmed to 00h (one page program each, FFh elsewhere)
 *   3. byte 30 of record 0 programmed again from F0h to 30h (a 1 -> 0 change of an already programmed byte)
 *   4. records 0..7 programmed again with their unchanged contents (re-programming identical data)
 * After every step the whole page is compared with the expected image. */
static void cmd_reprog(int argc, char **argv)
{
    if (!need_yes(argc, argv, "f reprog yes"))
        return;
    c1_ensure();
    const uint32_t off = BF_BASE + FLASH_SECTOR_SIZE;
    static uint8_t page[FLASH_PAGE_SIZE], expect[FLASH_PAGE_SIZE];
    op_stats_t se, s1, s2, s3, s4;
    op_stats_init(&se);
    op_stats_init(&s1);
    op_stats_init(&s2);
    op_stats_init(&s3);
    op_stats_init(&s4);
    if (!op_erase(off, &se))
        return;
    memset(expect, 0xFF, sizeof expect);
    uint32_t programs = 0, bad = 0;
    int first_bad_step = 0;
#define CHECK(step)                                                                                                    \
    do {                                                                                                               \
        if (memcmp(xip(off), expect, FLASH_PAGE_SIZE) != 0) {                                                          \
            bad++;                                                                                                     \
            if (first_bad_step == 0)                                                                                   \
                first_bad_step = (step);                                                                               \
        }                                                                                                              \
    } while (0)
    /* 1 */
    for (uint32_t r = 0; r < 8u; r++) {
        memset(page, 0xFF, sizeof page);
        for (uint32_t j = 0; j < 31u; j++)
            page[r * 32u + j] = pattern(r, j) == 0xFFu ? 0x00u : pattern(r, j);
        if (r == 0u)
            page[30] = 0xF0u;
        memcpy(expect + r * 32u, page + r * 32u, 32u);
        if (!op_prog(off, page, &s1))
            return;
        programs++;
        CHECK(1);
    }
    /* 2 */
    for (uint32_t r = 0; r < 8u; r++) {
        memset(page, 0xFF, sizeof page);
        page[r * 32u + 31u] = 0x00u;
        expect[r * 32u + 31u] = 0x00u;
        if (!op_prog(off, page, &s2))
            return;
        programs++;
        CHECK(2);
    }
    /* 3 */
    memset(page, 0xFF, sizeof page);
    page[30] = 0x30u;
    expect[30] = 0x30u;
    if (!op_prog(off, page, &s3))
        return;
    programs++;
    CHECK(3);
    /* 4 */
    for (uint32_t r = 0; r < 8u; r++) {
        memset(page, 0xFF, sizeof page);
        memcpy(page + r * 32u, expect + r * 32u, 32u);
        if (!op_prog(off, page, &s4))
            return;
        programs++;
        CHECK(4);
    }
#undef CHECK
    printf("re-program test, page %06lXh, %lu page programs on the same page:\n", (unsigned long)off,
           (unsigned long)programs);
    printf(" erase:\n");
    op_stats_print(&se);
    printf(" 1 records (8 x 32 B):\n");
    op_stats_print(&s1);
    printf(" 2 done bytes (8 x 1 B):\n");
    op_stats_print(&s2);
    printf(" 3 F0h -> 30h:\n");
    op_stats_print(&s3);
    printf(" 4 records again (identical data):\n");
    op_stats_print(&s4);
    if (bad != 0u) {
        const uint8_t *p = xip(off);
        for (uint32_t i = 0; i < FLASH_PAGE_SIZE; i++)
            if (p[i] != expect[i]) {
                printf("first difference at +%lu: read %02X expected %02X\n", (unsigned long)i, p[i], expect[i]);
                break;
            }
        bench_fail("f reprog: %lu checks failed (first in step %d)", (unsigned long)bad, first_bad_step);
        return;
    }
    bench_ok("f reprog: %lu programs on one page, all checks ok (record mean %lu us, byte mean %lu us)",
             (unsigned long)programs, (unsigned long)(s1.inner.sum / s1.inner.n),
             (unsigned long)(s2.inner.sum / s2.inner.n));
}

/* f clean yes: erase the whole test area (leaves no test data behind) and the B: header sector, so drive B: is blank
 * again and the next rp2atu start prepares it afresh (the writing `f` commands leave a half-destroyed B: otherwise) */
static void cmd_clean(int argc, char **argv)
{
    if (!need_yes(argc, argv, "f clean yes"))
        return;
    c1_ensure();
    uint32_t erased = 0;
    if (!all_ff(RP2ATU_FLASH_B_BASE, FLASH_SECTOR_SIZE)) {
        if (!op_erase(RP2ATU_FLASH_B_BASE, NULL))
            return;
        erased++;
    }
    for (uint32_t i = 0; i < BF_SECTORS; i++) {
        uint32_t off = BF_BASE + i * FLASH_SECTOR_SIZE;
        if (all_ff(off, FLASH_SECTOR_SIZE))
            continue;
        if (!op_erase(off, NULL))
            return;
        erased++;
    }
    bench_ok("f clean: %lu sectors erased (test area of %u sectors + B: header), blank", (unsigned long)erased,
             (unsigned)BF_SECTORS);
}

static void cmd_f(int argc, char **argv)
{
    if (argc < 2) {
        bench_fail("usage: f id | f etest yes [n] | f prog yes [n] | f reprog yes | f clean yes");
        return;
    }
    if (strcmp(argv[1], "id") == 0)
        cmd_id();
    else if (strcmp(argv[1], "etest") == 0)
        cmd_etest(argc, argv);
    else if (strcmp(argv[1], "prog") == 0)
        cmd_prog(argc, argv);
    else if (strcmp(argv[1], "reprog") == 0)
        cmd_reprog(argc, argv);
    else if (strcmp(argv[1], "clean") == 0)
        cmd_clean(argc, argv);
    else
        bench_fail("f: unknown subcommand %s", argv[1]);
    c1_stop();
}

void bench_flash_register(void)
{
    static const bench_cmd_t cmds[] = {
        {"f", cmd_f,
         "program flash (test area 1C0000h-1FEFFFh): id | etest yes [n] | prog yes [n] | reprog yes | clean yes (also blanks B:)"},
    };
    bench_register(cmds, 1);
}
