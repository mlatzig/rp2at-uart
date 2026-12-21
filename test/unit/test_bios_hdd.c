/* U3 task 4: CGA card, the default boot
 * order C:, A:, no AH=14h; new: the HDD_CACHE_RETRY loop of INT 13h, INT 18h, C: on the real NOR store (sim_nor +
 * hdd_nor + hdd_cache) for the three chip sizes, the box states, the POST's sync request.
 * test/unit/test_bios_hdd.c - the hard disk C: in the BIOS (src/core/bios_hdd.c, bios_disk.c INT 19h/18h): INT 13h
 * DL = 80h (CHS functions, the LBA extensions 41h/42h/43h/48h), the hard disk count in 40:75h and the CMOS type 47 of
 * the POST, the machine's hard disk slot and the boot order.
 *
 * C: is a small RAM image (3 x 16 x 63 sectors) behind a test blockdev that can fail reads/writes with a given status
 * or answer HDD_CACHE_RETRY, or the real store on a simulated NOR. INT 13h is called by "INT 13h / CLI / HLT" at
 * 0000:0100 after a power-on that ends in the INT 19h key wait (C: without a bootable MBR, A: empty). */
#include <string.h>

#include "rp2atu/bios.h"
#include "rp2atu/bios_rom.h"
#include "rp2atu/cmos.h"
#include "rp2atu/hdd_cache.h"
#include "rp2atu/hdd_nor.h"
#include "rp2atu/machine.h"
#include "rp2atu/settings.h"
#include "rp2atu/sim_nor.h"
#include "test_cga_card_helper.h"
#include "test_suites.h"
#include "testprogs.h"
#include "unity.h"

#define PROG 0x0100u
#define PROG_END (PROG + 4u)
#define IDLE 0x0110u
#define PKT 0x0500u
#define BUF 0x2000u
#define SIZE_160K 163840u
#define CPU_HZ 4772727u

#define C_CYL 3u
#define HEADS 16u
#define SPT 63u
#define C_SECTORS (C_CYL * HEADS * SPT)

typedef struct {
    uint8_t *img;
    uint16_t cyl;
    uint8_t heads, spt;
    uint32_t sectors;
    unsigned fail_reads;  /* the next fail_reads reads fail with fail_status */
    unsigned fail_writes; /* the next fail_writes writes fail with fail_status */
    int fail_status;
    unsigned retry_writes; /* the next retry_writes writes answer HDD_CACHE_RETRY */
    unsigned retry_on_write; /* the write call with this number (writes after the increment) answers RETRY once */
    unsigned reads, writes;
} test_hdd_t;

static uint8_t ram[MACHINE_RAM_SIZE];
static uint8_t img_c[C_SECTORS * 512u];
static uint8_t floppy[SIZE_160K];
static machine_t m;
static bios_t bios;
static test_hdd_t hc;
static blockdev_t bd_c, bd_a;
static blockdev_ram_t st_a;
static settings_t order; /* the settings of the next power-on (default: C:, A:) */
static unsigned sync_requests;

static int hdd_read(void *ctx, uint32_t lba, uint32_t n, uint8_t *buf)
{
    test_hdd_t *h = ctx;
    h->reads++;
    if (h->fail_reads > 0u) {
        h->fail_reads--;
        return h->fail_status;
    }
    if (lba > h->sectors || n > h->sectors - lba)
        return BLOCKDEV_ERR_SECTOR_NOT_FOUND;
    memcpy(buf, h->img + lba * 512u, n * 512u);
    return BLOCKDEV_OK;
}

static int hdd_write(void *ctx, uint32_t lba, uint32_t n, const uint8_t *buf)
{
    test_hdd_t *h = ctx;
    h->writes++;
    if (h->retry_on_write != 0u && h->writes == h->retry_on_write) {
        h->retry_on_write = 0u;
        return HDD_CACHE_RETRY;
    }
    if (h->retry_writes > 0u) {
        h->retry_writes--;
        return HDD_CACHE_RETRY;
    }
    if (h->fail_writes > 0u) {
        h->fail_writes--;
        return h->fail_status;
    }
    if (lba > h->sectors || n > h->sectors - lba)
        return BLOCKDEV_ERR_SECTOR_NOT_FOUND;
    memcpy(h->img + lba * 512u, buf, n * 512u);
    return BLOCKDEV_OK;
}

static bool hdd_geometry(void *ctx, uint16_t *cyl, uint8_t *heads, uint8_t *spt, bool *wp)
{
    test_hdd_t *h = ctx;
    *cyl = h->cyl;
    *heads = h->heads;
    *spt = h->spt;
    *wp = false;
    return true;
}

static bool hdd_take_changed(void *ctx)
{
    (void)ctx;
    return false;
}

/* sector pattern of C: */
static uint8_t pat(uint32_t lba, uint32_t i) { return (uint8_t)(lba * 3u + i * 7u + 1u); }

static void make_c(void)
{
    for (uint32_t s = 0; s < C_SECTORS; s++)
        for (uint32_t i = 0; i < 512u; i++)
            img_c[s * 512u + i] = pat(s, i);
    memset(&hc, 0, sizeof hc);
    hc.img = img_c;
    hc.cyl = C_CYL;
    hc.heads = HEADS;
    hc.spt = SPT;
    hc.sectors = C_SECTORS;
    bd_c = (blockdev_t){hdd_read, hdd_write, hdd_geometry, hdd_take_changed, &hc, NULL};
}

static bool prog_done(void) { return m.cpu.halted && m.cpu.sreg[SEG_CS] == 0u && m.cpu.ip == PROG_END; }

static void idle(void)
{
    static const uint8_t idle_loop[] = {0xFB, 0xF4, 0xEB, 0xFD};
    machine_copy_in(&m, IDLE, idle_loop, sizeof idle_loop);
    cpu_set_sreg(&m.cpu, SEG_CS, 0u);
    m.cpu.ip = IDLE;
    m.cpu.flags |= FLAG_IF;
    m.cpu.halted = false;
    m.cpu.attn = true;
}

static void run_cycles(uint32_t cycles)
{
    uint32_t done = 0u;
    while (done < cycles)
        done += machine_run(&m, 10000u);
}

static bool screen_contains(const char *text)
{
    size_t n = strlen(text);
    for (uint32_t row = 0; row < 25u; row++) {
        char line[81];
        for (uint32_t col = 0; col < 80u; col++)
            line[col] = (char)test_cga_text((row * 80u + col) * 2u);
        line[80] = '\0';
        for (uint32_t col = 0; col + n <= 80u; col++)
            if (memcmp(line + col, text, n) == 0)
                return true;
    }
    return false;
}

#define WITH_C 0x01u
#define WITH_A 0x02u       /* A: with a 160K medium (floppy[]) */
#define WITH_A_EMPTY 0x04u /* A: attached without a medium */

static bool no_geometry(void *ctx, uint16_t *cyl, uint8_t *heads, uint8_t *spt, bool *wp)
{
    (void)ctx, (void)cyl, (void)heads, (void)spt, (void)wp;
    return false;
}

static void count_sync(void *ctx)
{
    (void)ctx;
    sync_requests++;
}

/* The AT with the drives in what and the settings `order`, powered on and run until the boot is over (no idle()). The
 * platform only counts the POST's sync requests. */
static void power_on_run(unsigned what, uint32_t cycles)
{
    memset(ram, 0, sizeof ram);
    machine_config_t cfg = {0u, test_cga_card()};
    machine_mem_t mem = {ram, rp2at_bios_rom, NULL};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    if (what & WITH_C)
        machine_attach_hdd(&m, &bd_c);
    if (what & (WITH_A | WITH_A_EMPTY)) {
        blockdev_ram_init(&bd_a, &st_a, floppy, SIZE_160K);
        if (what & WITH_A_EMPTY)
            bd_a.geometry = no_geometry;
        machine_attach_drive(&m, 0, &bd_a);
    }
    bios_init(&bios, &m);
    bios_set_settings(&bios, &order);
    const bios_platform_t plat = {.hdd_sync_request = count_sync};
    bios_set_platform(&bios, &plat);
    sync_requests = 0u;
    run_cycles(cycles);
}

/* C: with the pattern (no 55AAh: not bootable), A: empty: the boot ends in the key wait, CPU idle. */
static void power_on(unsigned what)
{
    make_c();
    power_on_run(what, 80000u);
    idle();
}

/* the main loop's hook between machine runs of int13() (the real cache's ticks), NULL = none */
static hdd_cache_t *tick_cache;
static uint64_t tick_now;

/* INT 13h with AX, BX, CX, DX, ES = 0, DS:SI = 0000:PKT; CF set before the call. */
static void int13(uint16_t ax, uint16_t bx, uint16_t cx, uint16_t dx)
{
    static const uint8_t prog[] = {0xCD, 0x13, 0xFA, 0xF4};
    machine_copy_in(&m, PROG, prog, sizeof prog);
    m.cpu.r[REG_AX] = ax;
    m.cpu.r[REG_BX] = bx;
    m.cpu.r[REG_CX] = cx;
    m.cpu.r[REG_DX] = dx;
    m.cpu.r[REG_SI] = PKT;
    m.cpu.r[REG_DI] = 0x1234u;
    cpu_set_sreg(&m.cpu, SEG_DS, 0u);
    cpu_set_sreg(&m.cpu, SEG_ES, 0u);
    m.cpu.flags |= FLAG_CF;
    cpu_set_sreg(&m.cpu, SEG_CS, 0u);
    m.cpu.ip = PROG;
    cpu_set_sreg(&m.cpu, SEG_SS, 0u);
    m.cpu.r[REG_SP] = 0x7000u;
    m.cpu.halted = false;
    m.cpu.attn = true;
    uint32_t done = 0u;
    while (!prog_done() && done < 40000000u) {
        uint32_t n = machine_run(&m, 500u);
        done += n;
        if (tick_cache != NULL) {
            tick_now += (uint64_t)n * 1000000u / CPU_HZ + 1u;
            hdd_cache_tick(tick_cache, tick_now);
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(prog_done(), "BIOS call did not return");
    uint16_t flags = m.cpu.flags;
    idle();
    m.cpu.flags = (uint16_t)((m.cpu.flags & ~FLAG_CF) | (flags & FLAG_CF));
}

static uint8_t ah(void) { return (uint8_t)(m.cpu.r[REG_AX] >> 8); }
static uint8_t al(void) { return (uint8_t)m.cpu.r[REG_AX]; }
static bool cf(void) { return (m.cpu.flags & FLAG_CF) != 0u; }
static uint8_t bda8(uint32_t off) { return machine_peek8(&m, 0x400u + off); }

/* CX/DX for cylinder, head, sector of drive 80h */
static uint16_t chs_cx(uint16_t cyl, uint8_t sector)
{
    return (uint16_t)((cyl & 0xFFu) << 8 | ((cyl >> 2) & 0xC0u) | sector);
}
static uint16_t chs_dx(uint8_t head) { return (uint16_t)(head << 8 | 0x80u); }

static void packet(uint16_t count, uint16_t off, uint16_t seg, uint32_t lba)
{
    machine_poke16(&m, PKT, 0x0010u);
    machine_poke16(&m, PKT + 2u, count);
    machine_poke16(&m, PKT + 4u, off);
    machine_poke16(&m, PKT + 6u, seg);
    machine_poke16(&m, PKT + 8u, (uint16_t)lba);
    machine_poke16(&m, PKT + 10u, (uint16_t)(lba >> 16));
    machine_poke16(&m, PKT + 12u, 0u);
    machine_poke16(&m, PKT + 14u, 0u);
}

static void set_up(void)
{
    settings_defaults(&order);
    tick_cache = NULL;
    tick_now = 0u;
}

/* ---- slot, POST ---- */

static void test_machine_hdd_slot(void)
{
    make_c();
    machine_config_t cfg = {0u, test_cga_card()};
    machine_mem_t mem = {ram, rp2at_bios_rom, NULL};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    TEST_ASSERT_NULL(machine_hdd(&m));
    machine_attach_hdd(&m, &bd_c);
    const blockdev_t *bd = machine_hdd(&m);
    TEST_ASSERT_NOT_NULL(bd);
    TEST_ASSERT_EQUAL_PTR(&hc, bd->ctx);
    machine_reset(&m);
    TEST_ASSERT_NOT_NULL(machine_hdd(&m)); /* kept by the reset */
    machine_attach_hdd(&m, NULL);
    TEST_ASSERT_NULL(machine_hdd(&m));
}

static void test_post_count_and_cmos(void)
{
    set_up();
    power_on(WITH_C);
    TEST_ASSERT_EQUAL_HEX8(1u, bda8(0x75u));
    TEST_ASSERT_EQUAL_HEX8(0u, bda8(0x74u));
    const uint8_t *r = m.cmos.reg;
    TEST_ASSERT_EQUAL_HEX8(0xF0u, r[CMOS_HDD_TYPES]);
    TEST_ASSERT_EQUAL_UINT8(47u, r[CMOS_HDD_C_TYPE]);
    TEST_ASSERT_EQUAL_UINT8(C_CYL, r[0x1B]);
    TEST_ASSERT_EQUAL_UINT8(0u, r[0x1C]);
    TEST_ASSERT_EQUAL_UINT8(HEADS, r[0x1D]);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, r[0x1E]);
    TEST_ASSERT_EQUAL_HEX8(0x08u, r[0x20]);
    TEST_ASSERT_EQUAL_UINT8(SPT, r[0x23]);
    unsigned sum = 0u;
    for (unsigned i = 0x10u; i <= 0x2Du; i++)
        sum += r[i];
    TEST_ASSERT_EQUAL_HEX16(sum, (uint16_t)(r[0x2E] << 8 | r[0x2F]));
    TEST_ASSERT_EQUAL_UINT(1u, sync_requests); /* every cold POST asks the platform to sync C: */
    /* without C: nothing */
    power_on(0u);
    TEST_ASSERT_EQUAL_HEX8(0u, bda8(0x75u));
    TEST_ASSERT_EQUAL_HEX8(0u, m.cmos.reg[CMOS_HDD_TYPES]);
    TEST_ASSERT_EQUAL_UINT8(0u, m.cmos.reg[CMOS_HDD_C_TYPE]);
    TEST_ASSERT_EQUAL_UINT8(0u, m.cmos.reg[0x1B]);
}

static void test_cmos_set_hdd(void)
{
    cmos_t c;
    const cmos_time_t t = {2026u, 11u, 15u, 12u, 0u, 0u};
    cmos_init(&c, &t, 640u, 0u, 0x40u);
    c.reg[CMOS_HDD_TYPES] = 0x05u; /* the low nibble (D:) is kept */
    cmos_set_hdd(&c, 32u, 16u, 63u);
    TEST_ASSERT_EQUAL_HEX8(0xF5u, c.reg[CMOS_HDD_TYPES]);
    TEST_ASSERT_EQUAL_UINT8(47u, c.reg[0x19]);
    TEST_ASSERT_EQUAL_UINT8(32u, c.reg[0x1B]);
    TEST_ASSERT_EQUAL_UINT8(0u, c.reg[0x1C]);
    TEST_ASSERT_EQUAL_UINT8(16u, c.reg[0x1D]);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, c.reg[0x1E]);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, c.reg[0x1F]);
    TEST_ASSERT_EQUAL_HEX8(0x08u, c.reg[0x20]);
    TEST_ASSERT_EQUAL_UINT8(32u, c.reg[0x21]);
    TEST_ASSERT_EQUAL_UINT8(0u, c.reg[0x22]);
    TEST_ASSERT_EQUAL_UINT8(63u, c.reg[0x23]);
    cmos_set_hdd(&c, 1000u, 4u, 17u);
    TEST_ASSERT_EQUAL_UINT8(0xE8u, c.reg[0x1B]);
    TEST_ASSERT_EQUAL_UINT8(0x03u, c.reg[0x1C]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, c.reg[0x20]); /* 8 heads or fewer */
    cmos_set_hdd(&c, 0u, 0u, 0u);
    TEST_ASSERT_EQUAL_HEX8(0x05u, c.reg[CMOS_HDD_TYPES]);
    TEST_ASSERT_EQUAL_UINT8(0u, c.reg[0x19]);
    for (unsigned i = 0x1Bu; i <= 0x23u; i++)
        TEST_ASSERT_EQUAL_UINT8(0u, c.reg[i]);
    unsigned sum = 0u;
    for (unsigned i = 0x10u; i <= 0x2Du; i++)
        sum += c.reg[i];
    TEST_ASSERT_EQUAL_HEX16(sum, (uint16_t)(c.reg[0x2E] << 8 | c.reg[0x2F]));
}

/* ---- CHS functions ---- */

static void test_hdd_read(void)
{
    set_up();
    power_on(WITH_C);
    hc.reads = 0u;
    /* cylinder 1, head 15, sector 62: 3 sectors run on across the head and the cylinder (62, 63, then 2/0/1) */
    uint32_t lba = (1u * HEADS + 15u) * SPT + 61u;
    int13(0x0203u, BUF, chs_cx(1u, 62u), chs_dx(15u));
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0u, ah());
    TEST_ASSERT_EQUAL_UINT8(3u, al());
    TEST_ASSERT_EQUAL_HEX8(0u, bda8(0x74u));
    for (uint32_t s = 0; s < 3u; s++)
        for (uint32_t i = 0; i < 512u; i += 97u)
            TEST_ASSERT_EQUAL_HEX8(pat(lba + s, i), machine_peek8(&m, BUF + s * 512u + i));
    TEST_ASSERT_EQUAL_UINT(3u, hc.reads);
    /* AH=01h: the last status, 40:74h unchanged; the floppy status 40:41h is not touched by hard disk calls */
    machine_poke8(&m, 0x441u, 0x5Au);
    int13(0x0100u, 0u, 0u, 0x0080u);
    TEST_ASSERT_EQUAL_HEX8(0u, ah());
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x5Au, bda8(0x41u));
}

static void test_hdd_write_verify(void)
{
    set_up();
    power_on(WITH_C);
    for (unsigned i = 0; i < 1024u; i++)
        machine_poke8(&m, BUF + i, (uint8_t)(0xC3u ^ i));
    int13(0x0302u, BUF, chs_cx(2u, 5u), chs_dx(3u));
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_UINT8(2u, al());
    uint32_t lba = (2u * HEADS + 3u) * SPT + 4u;
    TEST_ASSERT_EQUAL_HEX8(0xC3u, img_c[lba * 512u]);
    TEST_ASSERT_EQUAL_HEX8((uint8_t)(0xC3u ^ 600u), img_c[lba * 512u + 600u]);
    /* verify reads without storing */
    hc.reads = 0u;
    memset(ram + 0x3000u, 0xEE, 512u);
    int13(0x0401u, 0x3000u, chs_cx(0u, 1u), chs_dx(0u));
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_UINT8(1u, al());
    TEST_ASSERT_EQUAL_UINT(1u, hc.reads);
    TEST_ASSERT_EQUAL_HEX8(0xEEu, machine_peek8(&m, 0x3000u));
}

static void test_hdd_errors(void)
{
    set_up();
    power_on(WITH_C);
    int13(0x0200u, BUF, chs_cx(0u, 1u), chs_dx(0u)); /* AL = 0 */
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x01u, ah());
    TEST_ASSERT_EQUAL_HEX8(0x01u, bda8(0x74u));
    int13(0x0201u, BUF, chs_cx(C_CYL, 1u), chs_dx(0u)); /* cylinder beyond */
    TEST_ASSERT_EQUAL_HEX8(0x04u, ah());
    int13(0x0201u, BUF, chs_cx(0u, 1u), chs_dx(HEADS)); /* head beyond */
    TEST_ASSERT_EQUAL_HEX8(0x04u, ah());
    int13(0x0201u, BUF, chs_cx(0u, 0u), chs_dx(0u)); /* sector 0 */
    TEST_ASSERT_EQUAL_HEX8(0x04u, ah());
    int13(0x0201u, BUF, chs_cx(0u, SPT + 1u), chs_dx(0u));
    TEST_ASSERT_EQUAL_HEX8(0x04u, ah());
    TEST_ASSERT_EQUAL_UINT8(0u, al());
    /* AH=01h returns it, CF = 1 */
    int13(0x0100u, 0u, 0u, 0x0080u);
    TEST_ASSERT_EQUAL_HEX8(0x04u, ah());
    TEST_ASSERT_EQUAL_HEX8(0x04u, al());
    TEST_ASSERT_TRUE(cf());
    /* past the last sector of the disk: up to it, then 04h */
    int13(0x0203u, BUF, chs_cx(C_CYL - 1u, SPT - 1u), chs_dx(HEADS - 1u));
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x04u, ah());
    TEST_ASSERT_EQUAL_UINT8(2u, al());
    /* a blockdev error stops the transfer with its status, AL = sectors done */
    hc.fail_status = 0x10;
    hc.fail_reads = 1u;
    int13(0x0202u, BUF, chs_cx(0u, 1u), chs_dx(0u));
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x10u, ah());
    TEST_ASSERT_EQUAL_UINT8(0u, al());
    hc.fail_writes = 1u;
    hc.fail_status = 0xCC;
    int13(0x0302u, BUF, chs_cx(0u, 1u), chs_dx(0u));
    TEST_ASSERT_EQUAL_HEX8(0xCCu, ah());
    TEST_ASSERT_EQUAL_HEX8(0xCCu, bda8(0x74u));
    /* reset: status 0 */
    int13(0x0000u, 0u, 0u, 0x0080u);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0u, ah());
    TEST_ASSERT_EQUAL_HEX8(0u, bda8(0x74u));
    /* unknown functions (05h format, 14h diagnostic - not in rp2at-uart) */
    int13(0x0500u, 0u, 0u, 0x0080u);
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x01u, ah());
    int13(0x1400u, 0u, 0u, 0x0080u);
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x01u, ah());
}

/* HDD_CACHE_RETRY never reaches the guest: the stub calls again (STI / JMP, no HLT) and the call resumes behind the
 * sectors already written (bios_t.hdd_resume); AL, CF, 40:74h as for a call that went through at once */
static void test_hdd_write_retry(void)
{
    set_up();
    power_on(WITH_C);
    for (unsigned i = 0; i < 1536u; i++)
        machine_poke8(&m, BUF + i, (uint8_t)(0x5Au ^ i));
    machine_poke8(&m, 0x474u, 0x77u);
    hc.retry_writes = 3u;
    hc.writes = 0u;
    int13(0x0303u, BUF, chs_cx(1u, 1u), chs_dx(0u));
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
    TEST_ASSERT_EQUAL_UINT8(3u, al());
    TEST_ASSERT_EQUAL_HEX8(0x00u, bda8(0x74u));
    TEST_ASSERT_EQUAL_UINT32(3u, bios.hdd_retries);
    TEST_ASSERT_EQUAL_UINT(6u, hc.writes); /* 3 refused + 3 written */
    uint32_t lba = (1u * HEADS) * SPT;
    TEST_ASSERT_EQUAL_HEX8((uint8_t)(0x5Au ^ 1100u), img_c[lba * 512u + 1100u]);
    /* the extended write too: the packet's count stays until the call is done */
    hc.retry_writes = 2u;
    packet(2u, BUF, 0u, 77u);
    int13(0x4300u, 0u, 0u, 0x0080u);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_UINT16(2u, machine_peek16(&m, PKT + 2u));
    TEST_ASSERT_EQUAL_UINT32(5u, bios.hdd_retries);
    TEST_ASSERT_EQUAL_HEX8((uint8_t)(0x5Au ^ 600u), img_c[77u * 512u + 600u]);
    /* refused in the middle (the 2nd of 3 sectors): the repetition resumes there - 1 written + 1 refused + 2 written */
    hc.writes = 0u;
    hc.retry_on_write = 2u;
    int13(0x0303u, BUF, chs_cx(2u, 1u), chs_dx(0u));
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_UINT8(3u, al());
    TEST_ASSERT_EQUAL_UINT(4u, hc.writes);
    TEST_ASSERT_EQUAL_UINT32(6u, bios.hdd_retries);
    TEST_ASSERT_EQUAL_HEX8((uint8_t)(0x5Au ^ 1300u), img_c[(2u * HEADS * SPT) * 512u + 1300u]);
    TEST_ASSERT_FALSE(bios.hdd_resume.valid);
    /* with the timer and the keyboard masked at the PIC the stub must not wait for an interrupt */
    m.cpu.bus.out8(m.cpu.bus.ctx, 0x21u, 0xFFu);
    hc.retry_writes = 3u;
    int13(0x0301u, BUF, chs_cx(1u, 5u), chs_dx(0u));
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_UINT8(1u, al());
    TEST_ASSERT_EQUAL_UINT32(9u, bios.hdd_retries);
    m.cpu.bus.out8(m.cpu.bus.ctx, 0x21u, 0xF8u);
    /* floppy calls never leave the live CF set (A: absent: 80h, returned at once) */
    int13(0x0201u, BUF, 0x0001u, 0x0000u);
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x80u, ah());
}

static void test_hdd_parameters(void)
{
    set_up();
    power_on(WITH_C);
    int13(0x0800u, 0x5555u, 0u, 0x0080u);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(chs_cx(C_CYL - 1u, SPT), m.cpu.r[REG_CX]);
    TEST_ASSERT_EQUAL_HEX16((HEADS - 1u) << 8 | 1u, m.cpu.r[REG_DX]);
    TEST_ASSERT_EQUAL_HEX16(0x5555u, m.cpu.r[REG_BX]);
    TEST_ASSERT_EQUAL_HEX16(0x1234u, m.cpu.r[REG_DI]);
    /* 81h: no such drive */
    int13(0x0800u, 0u, 0xFFFFu, 0x0081u);
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x01u, ah());
    TEST_ASSERT_EQUAL_HEX16(0u, m.cpu.r[REG_CX]);
    TEST_ASSERT_EQUAL_HEX16(1u, m.cpu.r[REG_DX]);
    int13(0x0201u, BUF, chs_cx(0u, 1u), 0x0081u);
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x01u, ah());
    int13(0x1500u, 0u, 0u, 0x0081u); /* type: no drive */
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
}

static void test_hdd_seek_ready_type(void)
{
    set_up();
    power_on(WITH_C);
    int13(0x0C00u, 0u, chs_cx(2u, 1u), chs_dx(15u));
    TEST_ASSERT_FALSE(cf());
    int13(0x0C00u, 0u, chs_cx(C_CYL, 1u), chs_dx(0u));
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x40u, ah());
    int13(0x1000u, 0u, 0u, 0x0080u);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
    int13(0x1500u, 0u, 0u, 0x0080u);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x03u, ah());
    TEST_ASSERT_EQUAL_HEX16(0u, m.cpu.r[REG_CX]);
    TEST_ASSERT_EQUAL_HEX16(C_SECTORS, m.cpu.r[REG_DX]);
    static const uint16_t ok_fns[] = {0x0900u, 0x0D00u, 0x1100u};
    for (unsigned i = 0; i < sizeof ok_fns / sizeof ok_fns[0]; i++) {
        int13(ok_fns[i], 0u, 0u, 0x0080u);
        TEST_ASSERT_FALSE(cf());
        TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
    }
}

/* ---- the LBA extensions ---- */

static void test_hdd_lba_extensions(void)
{
    set_up();
    power_on(WITH_C);
    int13(0x4100u, 0x55AAu, 0u, 0x0080u);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX16(0xAA55u, m.cpu.r[REG_BX]);
    TEST_ASSERT_EQUAL_HEX8(0x21u, ah());
    TEST_ASSERT_EQUAL_HEX16(0x0001u, m.cpu.r[REG_CX]);
    int13(0x4100u, 0x1234u, 0u, 0x0080u); /* wrong signature */
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x01u, ah());
    /* 48h */
    machine_poke16(&m, PKT, 0x001Au);
    int13(0x4800u, 0u, 0u, 0x0080u);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX16(0x001Au, machine_peek16(&m, PKT));
    TEST_ASSERT_EQUAL_HEX16(0x0002u, machine_peek16(&m, PKT + 2u)); /* CHS information valid */
    TEST_ASSERT_EQUAL_UINT16(C_CYL, machine_peek16(&m, PKT + 4u));
    TEST_ASSERT_EQUAL_UINT16(HEADS, machine_peek16(&m, PKT + 8u));
    TEST_ASSERT_EQUAL_UINT16(SPT, machine_peek16(&m, PKT + 12u));
    TEST_ASSERT_EQUAL_UINT16(C_SECTORS, machine_peek16(&m, PKT + 16u));
    TEST_ASSERT_EQUAL_UINT16(0u, machine_peek16(&m, PKT + 18u));
    TEST_ASSERT_EQUAL_UINT16(512u, machine_peek16(&m, PKT + 24u));
    /* 42h: 2 sectors from LBA 1000 into 3000:0010 */
    packet(2u, 0x0010u, 0x3000u, 1000u);
    int13(0x4200u, 0u, 0u, 0x0080u);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0u, ah());
    TEST_ASSERT_EQUAL_UINT16(2u, machine_peek16(&m, PKT + 2u));
    TEST_ASSERT_EQUAL_HEX8(pat(1000u, 0u), machine_peek8(&m, 0x30010u));
    TEST_ASSERT_EQUAL_HEX8(pat(1001u, 511u), machine_peek8(&m, 0x30010u + 1023u));
    /* 47h extended seek (subset 1): ok inside the disk, 04h beyond */
    packet(0u, 0u, 0u, C_SECTORS - 1u);
    int13(0x4700u, 0u, 0u, 0x0080u);
    TEST_ASSERT_FALSE(cf());
    packet(0u, 0u, 0u, C_SECTORS);
    int13(0x4700u, 0u, 0u, 0x0080u);
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x04u, ah());
    /* 43h writes */
    for (unsigned i = 0; i < 512u; i++)
        machine_poke8(&m, BUF + i, (uint8_t)(i ^ 0x77u));
    packet(1u, BUF, 0u, 7u);
    int13(0x4300u, 0u, 0u, 0x0080u);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8((uint8_t)(100u ^ 0x77u), img_c[7u * 512u + 100u]);
    TEST_ASSERT_EQUAL_HEX8(0u, bda8(0x74u));
    /* beyond the disk: 04h, the sectors done in the packet */
    packet(3u, BUF, 0u, C_SECTORS - 1u);
    int13(0x4200u, 0u, 0u, 0x0080u);
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x04u, ah());
    TEST_ASSERT_EQUAL_UINT16(1u, machine_peek16(&m, PKT + 2u));
    TEST_ASSERT_EQUAL_HEX8(0x04u, bda8(0x74u));
    /* an LBA >= 2^32: 04h, nothing done */
    packet(1u, BUF, 0u, 0u);
    machine_poke16(&m, PKT + 12u, 1u);
    int13(0x4300u, 0u, 0u, 0x0080u);
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x04u, ah());
    TEST_ASSERT_EQUAL_UINT16(0u, machine_peek16(&m, PKT + 2u));
    TEST_ASSERT_EQUAL_HEX8((uint8_t)(100u ^ 0x77u), img_c[7u * 512u + 100u]);
    TEST_ASSERT_EQUAL_HEX8(pat(0u, 100u), img_c[100u]);
    /* a packet shorter than 10h: 01h */
    packet(1u, BUF, 0u, 0u);
    machine_poke16(&m, PKT, 0x000Fu);
    int13(0x4200u, 0u, 0u, 0x0080u);
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x01u, ah());
    TEST_ASSERT_EQUAL_UINT16(0u, machine_peek16(&m, PKT + 2u));
    /* a blockdev error */
    hc.fail_reads = 1u;
    hc.fail_status = 0x10;
    packet(4u, BUF, 0u, 0u);
    int13(0x4200u, 0u, 0u, 0x0080u);
    TEST_ASSERT_EQUAL_HEX8(0x10u, ah());
    TEST_ASSERT_EQUAL_UINT16(0u, machine_peek16(&m, PKT + 2u));
    /* no such drive */
    int13(0x4100u, 0x55AAu, 0u, 0x0081u);
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x01u, ah());
}

/* Without C: the hard disk numbers answer as a BIOS without hard disks (the U2 behaviour). */
static void test_no_hard_disk(void)
{
    set_up();
    power_on(0u);
    int13(0x0000u, 0u, 0u, 0x0080u);
    TEST_ASSERT_FALSE(cf());
    int13(0x0800u, 0u, 0xFFFFu, 0x0080u);
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x01u, ah());
    TEST_ASSERT_EQUAL_HEX16(0u, m.cpu.r[REG_CX]);
    TEST_ASSERT_EQUAL_HEX16(0u, m.cpu.r[REG_DX]);
    int13(0x1500u, 0u, 0u, 0x0080u);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
    int13(0x0201u, BUF, chs_cx(0u, 1u), chs_dx(0u));
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x01u, ah());
    int13(0x4100u, 0x55AAu, 0u, 0x0080u);
    TEST_ASSERT_TRUE(cf());
}

/* ---- INT 19h / INT 18h ---- */

/* The MBR of C: = sector (with 55AAh). */
static void mbr(const uint8_t *code, size_t n)
{
    make_c();
    memset(img_c, 0, 512u);
    memcpy(img_c, code, n);
    img_c[510] = 0x55;
    img_c[511] = 0xAA;
}

static void test_boot_from_c_registers(void)
{
    static const uint8_t hlt[] = {0xF4};
    set_up();
    mbr(hlt, sizeof hlt);
    power_on_run(WITH_C, 80000u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x7C01u, m.cpu.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0080u, m.cpu.r[REG_DX]);
    TEST_ASSERT_EQUAL_HEX16(0x7C00u, m.cpu.r[REG_BX]);
    TEST_ASSERT_EQUAL_HEX16(0x0001u, m.cpu.r[REG_CX]);
    TEST_ASSERT_EQUAL_HEX16(0x0001u, m.cpu.r[REG_AX]);
    TEST_ASSERT_TRUE((m.cpu.flags & FLAG_IF) != 0u);
    TEST_ASSERT_EQUAL_HEX8(0x55u, machine_peek8(&m, 0x7DFEu));
    TEST_ASSERT_TRUE(screen_contains("Booting from C:"));
    TEST_ASSERT_FALSE(screen_contains("Booting from A:"));
    TEST_ASSERT_EQUAL_HEX8(0u, bda8(0x74u));
}

/* the default order C:, A: boots C: even with a medium in A: */
static void test_boot_default_prefers_c(void)
{
    static const uint8_t hlt[] = {0xF4};
    set_up();
    mbr(hlt, sizeof hlt);
    memset(floppy, 0, sizeof floppy);
    floppy[0] = 0xF4;
    power_on_run(WITH_C | WITH_A, 80000u);
    TEST_ASSERT_EQUAL_HEX16(0x7C01u, m.cpu.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0080u, m.cpu.r[REG_DX]);
    TEST_ASSERT_TRUE(screen_contains("Booting from C:"));
    TEST_ASSERT_FALSE(screen_contains("Booting from A:"));
}

/* "A:, C:": A: with a medium goes first */
static void test_boot_a_c_prefers_floppy(void)
{
    set_up();
    order.v[SETTINGS_BOOT_ORDER] = SETTINGS_BOOT_A_C;
    mbr(testprog_boot_ok, 510u);
    memset(floppy, 0, sizeof floppy);
    floppy[0] = 0xF4; /* HLT */
    power_on_run(WITH_C | WITH_A, 80000u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(0x7C01u, m.cpu.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.r[REG_DX]);
    TEST_ASSERT_TRUE(screen_contains("Booting from A:"));
    TEST_ASSERT_FALSE(screen_contains("Booting from C:"));
}

/* testprog_boot_ok as the MBR, A: attached without a medium: C: boots ("A:, C:": the empty A: is skipped) */
static void test_boot_from_c_with_empty_a(void)
{
    set_up();
    order.v[SETTINGS_BOOT_ORDER] = SETTINGS_BOOT_A_C;
    mbr(testprog_boot_ok, 510u);
    power_on_run(WITH_C | WITH_A_EMPTY, 200000u);
    TEST_ASSERT_TRUE(screen_contains("BOOT OK"));
    TEST_ASSERT_FALSE(screen_contains(" from A:")); /* A: without a medium is skipped */
}

/* A: has a medium, but its reads fail: after the retries the boot goes on to C: ("A:, C:") */
static int failing_read(void *ctx, uint32_t lba, uint32_t n, uint8_t *buf)
{
    (void)ctx, (void)lba, (void)n, (void)buf;
    return 0x80;
}

static void test_boot_floppy_error_falls_back_to_c(void)
{
    static const uint8_t hlt[] = {0xF4};
    set_up();
    order.v[SETTINGS_BOOT_ORDER] = SETTINGS_BOOT_A_C;
    mbr(hlt, sizeof hlt);
    memset(&bd_a, 0, sizeof bd_a);
    memset(ram, 0, sizeof ram);
    machine_config_t cfg = {0u, test_cga_card()};
    machine_mem_t mem = {ram, rp2at_bios_rom, NULL};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    machine_attach_hdd(&m, &bd_c);
    blockdev_ram_init(&bd_a, &st_a, floppy, SIZE_160K);
    bd_a.read = failing_read;
    machine_attach_drive(&m, 0, &bd_a);
    bios_init(&bios, &m);
    bios_set_settings(&bios, &order);
    run_cycles(80000u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(0x7C01u, m.cpu.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0080u, m.cpu.r[REG_DX]);
    TEST_ASSERT_TRUE(screen_contains("Booting from A:"));
    TEST_ASSERT_TRUE(screen_contains("Booting from C:"));
    TEST_ASSERT_EQUAL_HEX8(0x80u, bda8(0x41u)); /* the floppy status of the last try */
}

/* An MBR without 55AAh (an empty C: reads 00h) does not boot: with the default order the boot falls back to A: */
static void test_boot_no_signature_falls_back_to_a(void)
{
    static const uint8_t hlt[] = {0xF4};
    set_up();
    mbr(hlt, sizeof hlt);
    img_c[510] = 0u;
    memset(floppy, 0, sizeof floppy);
    floppy[0] = 0xF4;
    power_on_run(WITH_C | WITH_A, 80000u);
    TEST_ASSERT_TRUE(screen_contains("Booting from C:"));
    TEST_ASSERT_TRUE(screen_contains("No boot sector on C:"));
    TEST_ASSERT_TRUE(screen_contains("Booting from A:"));
    TEST_ASSERT_EQUAL_HEX16(0x7C01u, m.cpu.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.r[REG_DX]);
    /* without A: (none attached): the retry message */
    mbr(hlt, sizeof hlt);
    img_c[510] = 0u;
    power_on_run(WITH_C, 80000u);
    TEST_ASSERT_TRUE(screen_contains("Boot failed - press a key to retry"));
    TEST_ASSERT_EQUAL_HEX16(0xF000u, m.cpu.sreg[SEG_CS]);
}

/* A failed MBR read is retried after a reset (4 tries in all, as for A:). */
static void test_boot_c_retries(void)
{
    static const uint8_t hlt[] = {0xF4};
    set_up();
    mbr(hlt, sizeof hlt);
    hc.fail_reads = 3u;
    hc.fail_status = 0x10;
    power_on_run(WITH_C, 80000u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(0x7C01u, m.cpu.ip);
    TEST_ASSERT_EQUAL_UINT(4u, hc.reads);
    /* four failures: no boot, the status of the last try in 40:74h */
    mbr(hlt, sizeof hlt);
    hc.fail_reads = 4u;
    hc.fail_status = 0x10;
    power_on_run(WITH_C, 80000u);
    TEST_ASSERT_TRUE(screen_contains("Boot failed - press a key to retry"));
    TEST_ASSERT_EQUAL_HEX8(0x10u, bda8(0x74u));
}

/* INT 18h from the MBR (e.g. no active partition): the next device of the order - here A: */
static void test_int18_from_mbr_boots_a(void)
{
    static const uint8_t give_up[] = {0xCD, 0x18, 0xF4}; /* INT 18h; HLT (never reached) */
    set_up();
    mbr(give_up, sizeof give_up);
    memset(floppy, 0, sizeof floppy);
    floppy[0] = 0xF4;
    power_on_run(WITH_C | WITH_A, 120000u);
    TEST_ASSERT_TRUE(screen_contains("Booting from C:"));
    TEST_ASSERT_TRUE(screen_contains("Booting from A:"));
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x7C01u, m.cpu.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.r[REG_DX]);
    TEST_ASSERT_EQUAL_HEX32((uint32_t)BIOS_ROM_SEG << 16 | BIOS_OFF_INT18, machine_peek16(&m, 0x18u * 4u) |
                            (uint32_t)machine_peek16(&m, 0x18u * 4u + 2u) << 16);
}

/* INT 18h with no device left: the retry message; a key then starts the order over (C: is read again) */
static void test_int18_last_device_retries_order(void)
{
    static const uint8_t give_up[] = {0xCD, 0x18, 0xF4};
    set_up();
    mbr(give_up, sizeof give_up);
    power_on_run(WITH_C, 120000u); /* C:, A: without A: */
    TEST_ASSERT_TRUE(screen_contains("Boot failed - press a key to retry"));
    TEST_ASSERT_EQUAL_UINT(1u, hc.reads);
    TEST_ASSERT_TRUE(machine_key(&m, 0x1Cu));
    run_cycles(20000u);
    TEST_ASSERT_TRUE(machine_key(&m, 0x9Cu));
    run_cycles(100000u);
    TEST_ASSERT_EQUAL_UINT(2u, hc.reads);
    TEST_ASSERT_EQUAL_HEX16(0xF000u, m.cpu.sreg[SEG_CS]); /* waiting for the next key again */
    /* "A:, C:": A:'s boot sector gives up with INT 18h - C: boots */
    static const uint8_t hlt[] = {0xF4};
    set_up();
    order.v[SETTINGS_BOOT_ORDER] = SETTINGS_BOOT_A_C;
    mbr(hlt, sizeof hlt);
    memset(floppy, 0, sizeof floppy);
    floppy[0] = 0xCD;
    floppy[1] = 0x18;
    power_on_run(WITH_C | WITH_A, 120000u);
    TEST_ASSERT_EQUAL_HEX16(0x7C01u, m.cpu.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0080u, m.cpu.r[REG_DX]);
}

/* ---- C: on the real store (sim_nor + hdd_nor + hdd_cache) ---- */

#define NOR_MAX (16u << 20)
static uint8_t nor_mem[NOR_MAX];
static uint8_t line_mem[16u * HDD_CACHE_LINE];
static sim_nor_t nor;
static hdd_nor_t store;
static hdd_cache_t cache;
static bool store_present;

static uint8_t store_state(void *ctx)
{
    (void)ctx;
    return bios_hdd_state_of(store_present ? &store : NULL, true, settings_hdd_auto(&order));
}

/* a blank chip of the code's size, the store opened, a cache of `lines` lines, C: attached (if the state allows it) */
static void power_on_store(uint8_t code, uint32_t lines, unsigned what)
{
    hdd_nor_geom_t g;
    TEST_ASSERT_TRUE(hdd_nor_geometry(code, &g));
    TEST_ASSERT_TRUE(sim_nor_init(&nor, nor_mem, g.chip_size, true));
    TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_open(&store, sim_nor_port(&nor), code));
    hdd_cache_store_t st;
    hdd_cache_store_ram(&st, line_mem, lines);
    TEST_ASSERT_TRUE(hdd_cache_init(&cache, &store, &st));
    store_present = true;
    memset(ram, 0, sizeof ram);
    machine_config_t cfg = {0u, test_cga_card()};
    machine_mem_t mem = {ram, rp2at_bios_rom, NULL};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    if (bios_hdd_attachable(store_state(NULL))) {
        blockdev_t bd;
        hdd_cache_blockdev(&cache, &bd);
        machine_attach_hdd(&m, &bd);
    }
    if (what & WITH_A) {
        blockdev_ram_init(&bd_a, &st_a, floppy, SIZE_160K);
        machine_attach_drive(&m, 0, &bd_a);
    }
    bios_init(&bios, &m);
    bios_set_settings(&bios, &order);
    const bios_platform_t plat = {.hdd_state = store_state};
    bios_set_platform(&bios, &plat);
    run_cycles(150000u);
}

/* the geometry of each chip size through INT 13h, the CMOS and the box; a blank chip is not written by the boot */
static void test_store_geometry_per_chip(void)
{
    static const struct {
        uint8_t code;
        uint16_t cyl;
        uint8_t spt;
        const char *box;
    } chips[] = {
        {0x18u, 32u, 63u, "Hard Disk C:  : 15.75 MB (empty)"},
        {0x17u, 16u, 63u, "Hard Disk C:  : 7.88 MB (empty)"},
        {0x16u, 15u, 32u, "Hard Disk C:  : 3.75 MB (empty)"},
    };
    for (unsigned i = 0; i < sizeof chips / sizeof chips[0]; i++) {
        set_up();
        memset(floppy, 0, sizeof floppy);
        floppy[0] = 0xF4;
        power_on_store(chips[i].code, 16u, WITH_A);
        TEST_ASSERT_TRUE(screen_contains(chips[i].box));
        TEST_ASSERT_TRUE(screen_contains("Boot Order    : C:, A:"));
        TEST_ASSERT_FALSE(screen_contains("(no C:)"));
        TEST_ASSERT_TRUE(screen_contains("No boot sector on C:")); /* reads 00h */
        TEST_ASSERT_TRUE(screen_contains("Booting from A:"));
        TEST_ASSERT_EQUAL_UINT(0u, nor.stats.progs);               /* blank/foreign chip: nothing written without a write wish */
        TEST_ASSERT_EQUAL_UINT(0u, nor.stats.erases + nor.stats.erase_starts);
        const uint8_t *r = m.cmos.reg;
        TEST_ASSERT_EQUAL_UINT8(47u, r[CMOS_HDD_C_TYPE]);
        TEST_ASSERT_EQUAL_UINT8(chips[i].cyl, r[0x1B]);
        TEST_ASSERT_EQUAL_UINT8(16u, r[0x1D]);
        TEST_ASSERT_EQUAL_UINT8(chips[i].spt, r[0x23]);
        idle();
        int13(0x0800u, 0u, 0u, 0x0080u);
        TEST_ASSERT_FALSE(cf());
        TEST_ASSERT_EQUAL_HEX16(chs_cx((uint16_t)(chips[i].cyl - 1u), chips[i].spt), m.cpu.r[REG_CX]);
        TEST_ASSERT_EQUAL_HEX16(0x0F01u, m.cpu.r[REG_DX]);
        int13(0x1500u, 0u, 0u, 0x0080u);
        TEST_ASSERT_EQUAL_HEX8(0x03u, ah());
        TEST_ASSERT_EQUAL_UINT32((uint32_t)chips[i].cyl * 16u * chips[i].spt,
                                 (uint32_t)m.cpu.r[REG_CX] << 16 | m.cpu.r[REG_DX]);
    }
}

/* a write of 64 sectors (8 homes) into a 4-line cache: refused with RETRY at the 5th home, the stub waits while the
 * ticks write lines back, the call completes; nothing of it lost (the whole C: after a flush) */
static void test_store_write_retry_through_ticks(void)
{
    set_up();
    power_on_store(0x16u, 4u, 0u);
    idle();
    for (unsigned i = 0; i < 64u * 512u; i++)
        machine_poke8(&m, 0x10000u + i, (uint8_t)(i * 11u + (i >> 9)));
    tick_cache = &cache;
    /* ES:BX = 1000:0000, LBA 16 = cylinder 0, head 0, sector 17 (15 x 16 x 32) */
    static const uint8_t prog[] = {0xCD, 0x13, 0xFA, 0xF4};
    machine_copy_in(&m, PROG, prog, sizeof prog);
    m.cpu.r[REG_AX] = 0x0340u;
    m.cpu.r[REG_BX] = 0u;
    m.cpu.r[REG_CX] = 0x0011u;
    m.cpu.r[REG_DX] = 0x0080u;
    cpu_set_sreg(&m.cpu, SEG_ES, 0x1000u);
    cpu_set_sreg(&m.cpu, SEG_CS, 0u);
    m.cpu.ip = PROG;
    cpu_set_sreg(&m.cpu, SEG_SS, 0u);
    m.cpu.r[REG_SP] = 0x7000u;
    m.cpu.halted = false;
    m.cpu.attn = true;
    uint32_t done = 0u;
    while (!prog_done() && done < 400000000u) {
        uint32_t n = machine_run(&m, 500u);
        done += n;
        tick_now += (uint64_t)n * 1000000u / CPU_HZ + 1u;
        hdd_cache_tick(&cache, tick_now);
    }
    TEST_ASSERT_TRUE(prog_done());
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0u, ah());
    TEST_ASSERT_EQUAL_UINT8(64u, al());
    TEST_ASSERT_TRUE(bios.hdd_retries > 0u);
    TEST_ASSERT_EQUAL_INT(0, hdd_cache_flush(&cache));
    uint8_t sec[512];
    for (uint32_t s = 0; s < 64u; s++) {
        TEST_ASSERT_EQUAL_INT(HDD_NOR_OK, hdd_nor_read(&store, 16u + s, 1u, sec));
        for (uint32_t i = 0; i < 512u; i += 37u)
            TEST_ASSERT_EQUAL_HEX8((uint8_t)((s * 512u + i) * 11u + s), sec[i]);
    }
    TEST_ASSERT_EQUAL_UINT(0u, nor.stats.busy_violations);
}

/* the box states of C: (bios_hdd_state_of) */
static void test_state_of(void)
{
    TEST_ASSERT_EQUAL_UINT8(BIOS_HDD_NONE, bios_hdd_state_of(NULL, false, true));
    TEST_ASSERT_EQUAL_UINT8(BIOS_HDD_UNSUPPORTED, bios_hdd_state_of(NULL, true, true));
    hdd_nor_t h;
    memset(&h, 0, sizeof h);
    h.state = HDD_NOR_BLANK;
    TEST_ASSERT_EQUAL_UINT8(BIOS_HDD_EMPTY, bios_hdd_state_of(&h, true, true));
    TEST_ASSERT_EQUAL_UINT8(BIOS_HDD_OFF, bios_hdd_state_of(&h, true, false));
    h.state = HDD_NOR_READY;
    TEST_ASSERT_EQUAL_UINT8(BIOS_HDD_READY, bios_hdd_state_of(&h, true, true));
    h.upload_incomplete = true;
    TEST_ASSERT_EQUAL_UINT8(BIOS_HDD_INCOMPLETE, bios_hdd_state_of(&h, true, true));
    h.state = HDD_NOR_INCOMPATIBLE;
    TEST_ASSERT_EQUAL_UINT8(BIOS_HDD_INCOMPATIBLE, bios_hdd_state_of(&h, true, true));
    h.state = HDD_NOR_EA_PENDING;
    TEST_ASSERT_EQUAL_UINT8(BIOS_HDD_ERASE_PENDING, bios_hdd_state_of(&h, true, true));
    h.state = HDD_NOR_UNSUPPORTED;
    TEST_ASSERT_EQUAL_UINT8(BIOS_HDD_UNSUPPORTED, bios_hdd_state_of(&h, true, false));
    TEST_ASSERT_TRUE(bios_hdd_attachable(BIOS_HDD_EMPTY));
    TEST_ASSERT_TRUE(bios_hdd_attachable(BIOS_HDD_READY));
    TEST_ASSERT_TRUE(bios_hdd_attachable(BIOS_HDD_ERASE_PENDING));
    TEST_ASSERT_FALSE(bios_hdd_attachable(BIOS_HDD_INCOMPLETE));
    TEST_ASSERT_FALSE(bios_hdd_attachable(BIOS_HDD_INCOMPATIBLE));
    TEST_ASSERT_FALSE(bios_hdd_attachable(BIOS_HDD_OFF));
    TEST_ASSERT_FALSE(bios_hdd_attachable(BIOS_HDD_NONE));
    TEST_ASSERT_FALSE(bios_hdd_attachable(BIOS_HDD_UNSUPPORTED));
}

/* box texts from the platform state (no C: attached for the non-attachable states) */
static uint8_t fake_state;
static uint8_t get_fake_state(void *ctx)
{
    (void)ctx;
    return fake_state;
}

static void test_box_hdd_texts(void)
{
    static const struct {
        uint8_t state;
        const char *text;
        const char *note;
    } rows[] = {
        {BIOS_HDD_NONE, "Hard Disk C:  : none (no NOR)", NULL},
        {BIOS_HDD_UNSUPPORTED, "Hard Disk C:  : not supported", NULL},
        {BIOS_HDD_OFF, "Hard Disk C:  : Off", NULL},
        {BIOS_HDD_INCOMPLETE, "Hard Disk C:  : incomplete upload", "C: incomplete upload - use Setup, Erase C:"},
        {BIOS_HDD_INCOMPATIBLE, "Hard Disk C:  : incompatible format", "C: incompatible format - use Setup, Erase C:"},
        {BIOS_HDD_ERASE_PENDING, "Hard Disk C:  : erase interrupted", "C: erase interrupted - use Setup, Erase C:"},
    };
    for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        set_up();
        fake_state = rows[i].state;
        make_c();
        memset(ram, 0, sizeof ram);
        machine_config_t cfg = {0u, test_cga_card()};
        machine_mem_t mem = {ram, rp2at_bios_rom, NULL};
        TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
        if (rows[i].state == BIOS_HDD_ERASE_PENDING)
            machine_attach_hdd(&m, &bd_c);
        bios_init(&bios, &m);
        bios_set_settings(&bios, &order);
        const bios_platform_t plat = {.hdd_state = get_fake_state};
        bios_set_platform(&bios, &plat);
        run_cycles(80000u);
        TEST_ASSERT_TRUE_MESSAGE(screen_contains(rows[i].text), rows[i].text);
        if (rows[i].note != NULL)
            TEST_ASSERT_TRUE_MESSAGE(screen_contains(rows[i].note), rows[i].note);
        TEST_ASSERT_EQUAL(rows[i].state != BIOS_HDD_ERASE_PENDING, screen_contains("(no C:)"));
    }
    /* READY with C: attached: the size (3 x 16 x 63 sectors = 1.48 MB), no "(empty)" */
    set_up();
    fake_state = BIOS_HDD_READY;
    make_c();
    memset(ram, 0, sizeof ram);
    machine_config_t cfg = {0u, test_cga_card()};
    machine_mem_t mem = {ram, rp2at_bios_rom, NULL};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    machine_attach_hdd(&m, &bd_c);
    bios_init(&bios, &m);
    const bios_platform_t plat = {.hdd_state = get_fake_state};
    bios_set_platform(&bios, &plat);
    run_cycles(80000u);
    TEST_ASSERT_TRUE(screen_contains("Hard Disk C:  : 1.48 MB"));
    TEST_ASSERT_FALSE(screen_contains("(empty)"));
}

/* the restart note: the last text row */
static void test_save_note(void)
{
    set_up();
    power_on(0u);
    bios_hdd_save_note(&bios, "Saving C: ...");
    TEST_ASSERT_EQUAL_HEX8('S', test_cga_text(24u * 160u));
    TEST_ASSERT_EQUAL_HEX8(0x07u, test_cga_text(24u * 160u + 1u));
    TEST_ASSERT_TRUE(screen_contains("Saving C: ..."));
}

void run_bios_hdd_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_machine_hdd_slot);
    RUN_TEST(test_post_count_and_cmos);
    RUN_TEST(test_cmos_set_hdd);
    RUN_TEST(test_hdd_read);
    RUN_TEST(test_hdd_write_verify);
    RUN_TEST(test_hdd_errors);
    RUN_TEST(test_hdd_write_retry);
    RUN_TEST(test_hdd_parameters);
    RUN_TEST(test_hdd_seek_ready_type);
    RUN_TEST(test_hdd_lba_extensions);
    RUN_TEST(test_no_hard_disk);
    RUN_TEST(test_boot_from_c_registers);
    RUN_TEST(test_boot_default_prefers_c);
    RUN_TEST(test_boot_a_c_prefers_floppy);
    RUN_TEST(test_boot_from_c_with_empty_a);
    RUN_TEST(test_boot_floppy_error_falls_back_to_c);
    RUN_TEST(test_boot_no_signature_falls_back_to_a);
    RUN_TEST(test_boot_c_retries);
    RUN_TEST(test_int18_from_mbr_boots_a);
    RUN_TEST(test_int18_last_device_retries_order);
    RUN_TEST(test_store_geometry_per_chip);
    RUN_TEST(test_store_write_retry_through_ticks);
    RUN_TEST(test_state_of);
    RUN_TEST(test_box_hdd_texts);
    RUN_TEST(test_save_note);
}
