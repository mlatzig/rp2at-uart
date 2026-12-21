/* CGA card; no settings/box (H1 task 3).
 * test/unit/test_bios_disk.c - INT 13h (diskette services), INT 19h (bootstrap), the boot sector
 * test programs of tools/mktestprogs.py, and the keyboard/ROM-table fixes (key release, Alt+keypad, INT 1Eh).
 *
 * INT 13h tests boot the machine without a drive (INT 19h then waits for a key after "Boot failed"), attach a RAM
 * image and call INT 13h through a tiny program at 0000:0100 ("INT 13h / CLI / HLT"). Boot tests pack a generated
 * boot sector into a small RAM floppy image, attach it before the reset and let the real BIOS boot it. The machine is
 * the AT with the CGA text card (no extended memory); text is read through the card (machine_peek8 at B8000h).
 * (An asynchronous-drive variant of these tests went with the asynchronous drive jobs.) */
#include <string.h>

#include "rp2atu/bios.h"
#include "rp2atu/bios_rom.h"
#include "rp2atu/hdd_cache.h"
#include "rp2atu/led.h"
#include "rp2atu/machine.h"
#include "test_cachebus.h"
#include "test_cga_card_helper.h"
#include "test_suites.h"
#include "testprogs.h"
#include "unity.h"

#define CPU_HZ 4772727u
#define PROG 0x0100u
#define PROG_END (PROG + 4u)
#define IDLE 0x0110u

#define SIZE_160K 163840u
#define SIZE_360K 368640u
#define SIZE_720K 737280u
#define SIZE_1200K 1228800u
#define SIZE_1440K 1474560u
#define SIZE_2880K 2949120u

static uint8_t ram[MACHINE_RAM_SIZE];  /* RAM array, or the simulated PSRAM behind the cache bus */
static uint8_t image[SIZE_2880K];
static machine_t m;
static bios_t bios;
static blockdev_t bd;
static blockdev_ram_t bd_state;
static bool on_cache;       /* run_bios_disk_cache_tests: the machine on the cache bus (test_cachebus.h) */
static test_cachebus_t cb;
/* Drive 0 = bd. */
static void attach0(void)
{
    machine_attach_drive(&m, 0, &bd);
}

static uint16_t rd16(uint32_t a) { return machine_peek16(&m, a); }
static void wr16(uint32_t a, uint16_t v) { machine_poke16(&m, a, v); }
static uint8_t bda8(uint32_t off) { return machine_peek8(&m, BIOS_BDA + off); }
/* Byte off of the B8000h window as a program reads it (through the card). */
static uint8_t vram_at(uint32_t off) { return machine_peek8(&m, 0xB8000u + off); }
/* Guest RAM through the machine's bus (works on both buses). */
static void fill_ram(uint32_t a, uint8_t v, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        machine_poke8(&m, a + i, v);
}
static uint8_t ah(void) { return (uint8_t)(m.cpu.r[REG_AX] >> 8); }
static uint8_t al(void) { return (uint8_t)m.cpu.r[REG_AX]; }
static bool cf(void) { return (m.cpu.flags & FLAG_CF) != 0u; }

/* Image byte pattern: depends on the LBA and the offset, so a wrong sector is always detected. */
static uint8_t pat(uint32_t lba, uint32_t i) { return (uint8_t)(lba * 13u + i * 7u + (lba >> 8) + 1u); }
static void fill_image(uint32_t size)
{
    for (uint32_t lba = 0; lba < size / 512u; lba++)
        for (uint32_t i = 0; i < 512u; i++)
            image[lba * 512u + i] = pat(lba, i);
}

static void power_on(void)
{
    memset(ram, 0, sizeof ram);
    if (on_cache) {
        test_cachebus_machine_init(&cb, &m, ram, rp2at_bios_rom);
    } else {
        machine_config_t cfg = {0u, test_cga_card()};
        machine_mem_t mem = {ram, rp2at_bios_rom, NULL};
        TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    }
    bios_init(&bios, &m);
    /* the POST turns NumLock on; the keyboard tests here expect the flags of a POST without it (set after the POST) */
}

/* Boot without a drive; afterwards attach a RAM image of the given size (filled with pat()) as drive 0. The
 * equipment word then reports two drives, as the POST does with A: and B: in the CMOS (INT 13h AH=08h DL). */
static void boot_then_attach(uint32_t size)
{
    power_on();
    machine_run(&m, 50000u);
    machine_poke8(&m, BIOS_BDA + BDA_KB_FLAGS, 0u);
    wr16(BIOS_BDA + BDA_EQUIPMENT, 0x0041u);
    fill_image(size);
    blockdev_ram_init(&bd, &bd_state, image, size);
    attach0();
}

static bool prog_done(void) { return m.cpu.halted && m.cpu.sreg[SEG_CS] == 0u && m.cpu.ip == PROG_END; }

static void call_int(uint8_t vec)
{
    static const uint8_t idle[] = {0xFB, 0xF4, 0xEB, 0xFD}; /* STI; HLT; JMP $-3 */
    machine_poke8(&m, PROG, 0xCD);
    machine_poke8(&m, PROG + 1u, vec);
    machine_poke8(&m, PROG + 2u, 0xFA); /* CLI */
    machine_poke8(&m, PROG + 3u, 0xF4); /* HLT */
    machine_copy_in(&m, IDLE, idle, sizeof idle);
    cpu_set_sreg(&m.cpu, SEG_CS, 0u);
    m.cpu.ip = PROG;
    cpu_set_sreg(&m.cpu, SEG_SS, 0u);
    m.cpu.r[REG_SP] = 0x7000u;
    m.cpu.halted = false;
    m.cpu.attn = true;
    uint32_t done = 0u;
    while (!prog_done() && done < 4000000u)
        done += machine_run(&m, 500u);
    TEST_ASSERT_TRUE_MESSAGE(prog_done(), "BIOS call did not return");
    m.cpu.ip = IDLE;
    m.cpu.flags |= FLAG_IF;
    m.cpu.halted = false;
    m.cpu.attn = true;
}

/* INT 13h with the given registers; CF is set before the call so a missing clear shows. */
static void int13(uint16_t ax, uint16_t cx, uint16_t dx, uint16_t es, uint16_t bx)
{
    m.cpu.r[REG_AX] = ax;
    m.cpu.r[REG_CX] = cx;
    m.cpu.r[REG_DX] = dx;
    m.cpu.r[REG_BX] = bx;
    cpu_set_sreg(&m.cpu, SEG_ES, es);
    m.cpu.flags |= FLAG_CF;
    call_int(0x13);
}

static uint32_t lin(uint16_t seg, uint16_t off) { return ((uint32_t)seg << 4) + off; }

static bool screen_contains(const char *text)
{
    size_t n = strlen(text);
    for (unsigned row = 0; row < 25u; row++) {
        char line[81];
        for (unsigned col = 0; col < 80u; col++)
            line[col] = (char)vram_at((row * 80u + col) * 2u);
        line[80] = '\0';
        for (unsigned col = 0; col + n <= 80u; col++)
            if (memcmp(&line[col], text, n) == 0)
                return true;
    }
    return false;
}

static unsigned rows_containing(const char *text)
{
    size_t n = strlen(text);
    unsigned rows = 0;
    for (unsigned row = 0; row < 25u; row++) {
        for (unsigned col = 0; col + n <= 80u; col++) {
            bool match = true;
            for (size_t i = 0; i < n && match; i++)
                match = vram_at((row * 80u + col + i) * 2u) == (uint8_t)text[i];
            if (match) {
                rows++;
                break;
            }
        }
    }
    return rows;
}

static void keys(const uint8_t *codes, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        TEST_ASSERT_TRUE(machine_key(&m, codes[i]));
        machine_run(&m, 5000u);
    }
}
static void tap(uint8_t make)
{
    uint8_t c[2] = {make, (uint8_t)(make | 0x80u)};
    keys(c, 2);
}

static uint16_t read_key(void)
{
    m.cpu.r[REG_AX] = 0x0000u;
    call_int(0x16);
    return m.cpu.r[REG_AX];
}

static bool key_available(void)
{
    m.cpu.r[REG_AX] = 0x0100u;
    call_int(0x16);
    return (m.cpu.flags & FLAG_ZF) == 0u;
}

/* ---- INT 13h: read / write ---- */

static void test_int13_read(void)
{
    boot_then_attach(SIZE_360K);
    fill_ram(0x10200, 0xEE, 5u * 512u);
    int13(0x0204u, 0x0103u, 0x0100u, 0x1000u, 0x0200u); /* 4 sectors from C1 H1 S3 to 1000:0200 */
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
    TEST_ASSERT_EQUAL_UINT8(4u, al());
    TEST_ASSERT_EQUAL_HEX8(0x00u, bda8(BDA_DISK_STATUS));
    uint32_t lba0 = (1u * 2u + 1u) * 9u + 2u;
    for (uint32_t s = 0; s < 4u; s++)
        for (uint32_t i = 0; i < 512u; i++)
            TEST_ASSERT_EQUAL_HEX8(pat(lba0 + s, i), machine_peek8(&m, 0x10200u + s * 512u + i));
    TEST_ASSERT_EQUAL_HEX8(0xEEu, machine_peek8(&m, 0x10200u + 4u * 512u));  /* nothing beyond the count */

    /* the last sector of the medium, and a 1.44M geometry */
    int13(0x0201u, 0x2709u, 0x0100u, 0x0000u, 0x0600u);       /* C39 H1 S9 */
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(pat(719u, 0), machine_peek8(&m, 0x0600));
    TEST_ASSERT_EQUAL_HEX8(pat(719u, 511u), machine_peek8(&m, 0x07FF));
    fill_image(SIZE_1440K);
    blockdev_ram_init(&bd, &bd_state, image, SIZE_1440K);
    attach0();
    int13(0x0201u, 0x4F12u, 0x0100u, 0x0000u, 0x0600u);       /* C79 H1 S18 = LBA 2879 */
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(pat(2879u, 0), machine_peek8(&m, 0x0600));
    TEST_ASSERT_EQUAL_HEX8(pat(2879u, 100u), machine_peek8(&m, 0x0600 + 100));
}

/* U2 task 3: an INT 13h read on A: shows as LED DRIVE, then OFF after the minimum visible time (led.h) */
static ru_led_state_t led_seq[16];
static unsigned led_n;
static void led_hook(void *ctx, ru_led_state_t s)
{
    (void)ctx;
    if (led_n < 16u)
        led_seq[led_n++] = s;
}

static void test_int13_read_led(void)
{
    boot_then_attach(SIZE_1440K);
    ru_led_reset();
    led_n = 0;
    ru_led_bind(led_hook, NULL);                           /* once at once: OFF */
    int13(0x0201u, 0x0001u, 0x0000u, 0x0000u, 0x0600u);    /* 1 sector, C0 H0 S1 */
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_INT(RU_LED_DRIVE, ru_led_state());   /* still visible after the end */
    ru_led_tick(1000u);
    TEST_ASSERT_EQUAL_INT(RU_LED_DRIVE, ru_led_state());
    ru_led_tick(1000u + RU_LED_DRIVE_MIN_MS);
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, ru_led_state());
    TEST_ASSERT_EQUAL_UINT(3u, led_n);                     /* OFF, DRIVE, OFF - one DRIVE per transfer */
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, led_seq[0]);
    TEST_ASSERT_EQUAL_INT(RU_LED_DRIVE, led_seq[1]);
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, led_seq[2]);
    ru_led_reset();
}

static void test_int13_write(void)
{
    boot_then_attach(SIZE_360K);
    for (uint32_t i = 0; i < 1024u; i++)
        machine_poke8(&m, 0x3000u + i, (uint8_t)(i ^ 0x5Au));
    int13(0x0302u, 0x0505u, 0x0000u, 0x0300u, 0x0000u);       /* 2 sectors to C5 H0 S5 from 0300:0000 */
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
    TEST_ASSERT_EQUAL_UINT8(2u, al());
    uint32_t lba = 5u * 2u * 9u + 4u;
    uint8_t written[1024];
    machine_copy_out(&m, 0x3000u, written, sizeof written);
    TEST_ASSERT_EQUAL_MEMORY(written, &image[lba * 512u], 1024u);
    TEST_ASSERT_EQUAL_HEX8(pat(lba + 2u, 0), image[(lba + 2u) * 512u]); /* next sector untouched */
    TEST_ASSERT_EQUAL_HEX8(pat(lba - 1u, 511u), image[lba * 512u - 1u]);

    /* write-protected: 03h, AL = 0, nothing written */
    bd_state.write_protected = true;
    int13(0x0301u, 0x0001u, 0x0000u, 0x0000u, 0x3000u);
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x03u, ah());
    TEST_ASSERT_EQUAL_UINT8(0u, al());
    TEST_ASSERT_EQUAL_HEX8(0x03u, bda8(BDA_DISK_STATUS));
    TEST_ASSERT_EQUAL_HEX8(pat(0, 0), image[0]);
    /* reading still works */
    int13(0x0201u, 0x0001u, 0x0000u, 0x0000u, 0x0600u);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(pat(0, 1u), machine_peek8(&m, 0x0601));
}

/* ---- INT 13h: errors and status ---- */

static void expect_error(uint8_t status, uint8_t transferred)
{
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(status, ah());
    TEST_ASSERT_EQUAL_UINT8(transferred, al());
    TEST_ASSERT_EQUAL_HEX8(status, bda8(BDA_DISK_STATUS));
}

static void test_int13_errors(void)
{
    boot_then_attach(SIZE_360K);
    fill_ram(0x2000, 0xEE, 2048u);
    int13(0x0201u, 0x0000u, 0x0000u, 0x0000u, 0x2000u);       /* sector 0 */
    expect_error(0x04u, 0u);
    int13(0x0201u, 0x000Au, 0x0000u, 0x0000u, 0x2000u);       /* sector 10 > 9 */
    expect_error(0x04u, 0u);
    int13(0x0201u, 0x0001u, 0x0200u, 0x0000u, 0x2000u);       /* head 2 */
    expect_error(0x04u, 0u);
    int13(0x0201u, 0x2801u, 0x0000u, 0x0000u, 0x2000u);       /* cylinder 40 */
    expect_error(0x04u, 0u);
    int13(0x0200u, 0x0001u, 0x0000u, 0x0000u, 0x2000u);       /* AL = 0 */
    expect_error(0x01u, 0u);
    TEST_ASSERT_EQUAL_HEX8(0xEEu, machine_peek8(&m, 0x2000));
    int13(0x0201u, 0x0001u, 0x0001u, 0x0000u, 0x2000u);       /* drive 1: no medium */
    expect_error(0x80u, 0u);
    int13(0x0201u, 0x0001u, 0x0002u, 0x0000u, 0x2000u);       /* drive 2: not installed */
    expect_error(0x80u, 0u);
    int13(0x0501u, 0x0001u, 0x0000u, 0x0000u, 0x2000u);       /* AH=05h (format): the RAM drive cannot (U5: 03h) */
    expect_error(0x03u, 1u);                                  /* AL untouched */
    TEST_ASSERT_EQUAL_HEX8(0xEEu, machine_peek8(&m, 0x2000));

    /* AH=01h returns the last status without changing it; AH=00h resets it */
    int13(0x0201u, 0x000Au, 0x0000u, 0x0000u, 0x2000u);
    int13(0x0100u, 0, 0x0000u, 0, 0);
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x04u, ah());
    TEST_ASSERT_EQUAL_HEX8(0x04u, al());
    TEST_ASSERT_EQUAL_HEX8(0x04u, bda8(BDA_DISK_STATUS));
    int13(0x0000u, 0, 0x0000u, 0, 0);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
    TEST_ASSERT_EQUAL_HEX8(0x00u, bda8(BDA_DISK_STATUS));
    int13(0x0100u, 0, 0x0000u, 0, 0);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());

    /* hard disk numbers: no fixed disk BIOS -> 01h, 40:41h untouched */
    int13(0x0201u, 0x0001u, 0x0080u, 0x0000u, 0x2000u);
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x01u, ah());
    TEST_ASSERT_EQUAL_HEX8(0x00u, bda8(BDA_DISK_STATUS));
    int13(0x0800u, 0, 0x0080u, 0, 0);
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x01u, ah());
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.r[REG_DX]); /* no hard disk */
    int13(0x1500u, 0, 0x0080u, 0, 0);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());                      /* no such drive */
    TEST_ASSERT_EQUAL_HEX8(0xEEu, machine_peek8(&m, 0x2000));
}

/* U5 task 3: drive B: on its cache - a blockdev around a 720K RAM image whose writes may answer HDD_CACHE_RETRY and
 * that accepts AH=05h (counted, nothing written) */
typedef struct {
    blockdev_t inner;
    unsigned retry_writes;   /* the next retry_writes writes answer HDD_CACHE_RETRY */
    unsigned retry_on_write; /* the write with this number (after the increment) answers RETRY once */
    unsigned writes, formats;
    uint16_t fmt_cyl;
    uint8_t fmt_head;
} bdrv_t;

static bdrv_t bdrv;
static blockdev_ram_t bdrv_state;
static uint8_t image_b[SIZE_720K];

static int bdrv_read(void *ctx, uint32_t lba, uint32_t n, uint8_t *buf)
{
    bdrv_t *f = ctx;
    return f->inner.read(f->inner.ctx, lba, n, buf);
}
static int bdrv_write(void *ctx, uint32_t lba, uint32_t n, const uint8_t *buf)
{
    bdrv_t *f = ctx;
    f->writes++;
    if (f->retry_on_write != 0u && f->writes == f->retry_on_write) {
        f->retry_on_write = 0u;
        return HDD_CACHE_RETRY;
    }
    if (f->retry_writes > 0u) {
        f->retry_writes--;
        return HDD_CACHE_RETRY;
    }
    return f->inner.write(f->inner.ctx, lba, n, buf);
}
static bool bdrv_geometry(void *ctx, uint16_t *cyl, uint8_t *heads, uint8_t *spt, bool *wp)
{
    bdrv_t *f = ctx;
    return f->inner.geometry(f->inner.ctx, cyl, heads, spt, wp);
}
static bool bdrv_take_changed(void *ctx)
{
    bdrv_t *f = ctx;
    return f->inner.take_changed(f->inner.ctx);
}
static int bdrv_format(void *ctx, uint16_t cyl, uint8_t head)
{
    bdrv_t *f = ctx;
    f->formats++;
    f->fmt_cyl = cyl;
    f->fmt_head = head;
    return BLOCKDEV_OK;
}

/* A: = 360K RAM image (no AH=05h), B: = bdrv over a zeroed 720K image */
static void attach_bdrv(void)
{
    boot_then_attach(SIZE_360K);
    memset(image_b, 0, sizeof image_b);
    memset(&bdrv, 0, sizeof bdrv);
    blockdev_ram_init(&bdrv.inner, &bdrv_state, image_b, sizeof image_b);
    blockdev_t b = {bdrv_read, bdrv_write, bdrv_geometry, bdrv_take_changed, &bdrv, bdrv_format};
    machine_attach_drive(&m, 1, &b);
}

/* HDD_CACHE_RETRY on a floppy write never reaches the guest: the stub calls again and the call resumes behind the
 * sectors already written (bios_t.fd_resume); AL, CF, 40:41h as for a call that went through at once */
static void test_int13_floppy_retry(void)
{
    attach_bdrv();
    for (unsigned i = 0; i < 1536u; i++)
        machine_poke8(&m, 0x3000u + i, (uint8_t)(0x5Au ^ i));
    machine_poke8(&m, BIOS_BDA + BDA_DISK_STATUS, 0x77u);
    bdrv.retry_writes = 3u;
    int13(0x0303u, 0x0101u, 0x0001u, 0x0000u, 0x3000u);       /* B: cylinder 1, head 0, sectors 1-3 */
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
    TEST_ASSERT_EQUAL_UINT8(3u, al());
    TEST_ASSERT_EQUAL_HEX8(0x00u, bda8(BDA_DISK_STATUS));
    TEST_ASSERT_EQUAL_UINT32(3u, bios.fd_retries);
    TEST_ASSERT_EQUAL_UINT(6u, bdrv.writes); /* 3 refused + 3 written */
    TEST_ASSERT_EQUAL_HEX8((uint8_t)(0x5Au ^ 1100u), image_b[18u * 512u + 1100u]);
    TEST_ASSERT_FALSE(bios.fd_resume.valid);
    /* refused in the middle (the 2nd of 3 sectors): the repetition resumes there - 1 written + 1 refused + 2 written */
    bdrv.writes = 0u;
    bdrv.retry_on_write = 2u;
    int13(0x0303u, 0x0201u, 0x0101u, 0x0000u, 0x3000u);       /* cylinder 2, head 1 */
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_UINT8(3u, al());
    TEST_ASSERT_EQUAL_UINT(4u, bdrv.writes);
    TEST_ASSERT_EQUAL_UINT32(4u, bios.fd_retries);
    TEST_ASSERT_EQUAL_HEX8((uint8_t)(0x5Au ^ 1300u), image_b[(2u * 2u + 1u) * 9u * 512u + 1300u]);
    /* with the timer and the keyboard masked at the PIC the stub must not wait for an interrupt */
    m.cpu.bus.out8(m.cpu.bus.ctx, 0x21u, 0xFFu);
    bdrv.retry_writes = 2u;
    int13(0x0301u, 0x0005u, 0x0001u, 0x0000u, 0x3000u);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_UINT8(1u, al());
    TEST_ASSERT_EQUAL_UINT32(6u, bios.fd_retries);
    m.cpu.bus.out8(m.cpu.bus.ctx, 0x21u, 0xF8u);
    /* a write past the end of the track still ends with 04h after the sectors that fit */
    int13(0x0303u, 0x0008u, 0x0001u, 0x0000u, 0x3000u);       /* sectors 8, 9, (10) */
    expect_error(0x04u, 2u);
    TEST_ASSERT_FALSE(bios.fd_resume.valid);
}

/* AH=05h: accepted on B: (the blockdev's format_track, nothing written), 03h on A: (no format_track) and on a
 * write-protected B:, 04h beyond the medium, 80h without a medium */
static void test_int13_format_track(void)
{
    attach_bdrv();
    image_b[0] = 0xABu;
    int13(0x0509u, 0x4F00u, 0x0101u, 0x0000u, 0x3000u);       /* B: cylinder 79, head 1 */
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
    TEST_ASSERT_EQUAL_HEX8(0x00u, bda8(BDA_DISK_STATUS));
    TEST_ASSERT_EQUAL_UINT(1u, bdrv.formats);
    TEST_ASSERT_EQUAL_UINT16(79u, bdrv.fmt_cyl);
    TEST_ASSERT_EQUAL_UINT8(1u, bdrv.fmt_head);
    TEST_ASSERT_EQUAL_UINT(0u, bdrv.writes);
    TEST_ASSERT_EQUAL_HEX8(0xABu, image_b[0]);
    int13(0x0509u, 0x5000u, 0x0001u, 0x0000u, 0x3000u);       /* cylinder 80 */
    expect_error(0x04u, 9u);
    int13(0x0509u, 0x0000u, 0x0201u, 0x0000u, 0x3000u);       /* head 2 */
    expect_error(0x04u, 9u);
    TEST_ASSERT_EQUAL_UINT(1u, bdrv.formats);
    int13(0x0509u, 0x0000u, 0x0000u, 0x0000u, 0x3000u);       /* A: */
    expect_error(0x03u, 9u);
    int13(0x0509u, 0x0000u, 0x0002u, 0x0000u, 0x3000u);       /* drive 2: no medium */
    expect_error(0x80u, 9u);
    bdrv_state.write_protected = true;
    int13(0x0509u, 0x0000u, 0x0001u, 0x0000u, 0x3000u);
    expect_error(0x03u, 9u);
    TEST_ASSERT_EQUAL_UINT(1u, bdrv.formats);
}

/* IBM BIOS behaviour: a count running past the last sector of the track transfers up to the end of the track (same
 * head, no multi-track), then fails with 04h; AL = sectors transferred. */
static void test_int13_end_of_track(void)
{
    boot_then_attach(SIZE_360K);
    fill_ram(0x2000, 0xEE, 2048u);
    int13(0x0203u, 0x0008u, 0x0000u, 0x0000u, 0x2000u);       /* sectors 8, 9, (10) */
    expect_error(0x04u, 2u);
    TEST_ASSERT_EQUAL_HEX8(pat(7u, 0), machine_peek8(&m, 0x2000));
    TEST_ASSERT_EQUAL_HEX8(pat(8u, 511u), machine_peek8(&m, 0x23FF));
    TEST_ASSERT_EQUAL_HEX8(0xEEu, machine_peek8(&m, 0x2400));               /* head 1 sector 1 not read */
    int13(0x0201u, 0x0009u, 0x0000u, 0x0000u, 0x2000u);       /* exactly the last one is fine */
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_UINT8(1u, al());
    /* the same for writes: the image only changes up to the end of the track */
    int13(0x0302u, 0x0009u, 0x0000u, 0x0000u, 0x2000u);
    expect_error(0x04u, 1u);
    TEST_ASSERT_EQUAL_HEX8(pat(9u, 0), image[9u * 512u]);
}

/* 64 KB DMA boundary: 09h with AL = 0 before any data moves; a transfer ending exactly on the boundary is fine. */
static void test_int13_dma_boundary(void)
{
    boot_then_attach(SIZE_360K);
    fill_ram(0xF000, 0xEE, 0x2000u);
    int13(0x0202u, 0x0001u, 0x0000u, 0x0000u, 0xFE00u);       /* FE00h + 1024 crosses 10000h */
    expect_error(0x09u, 0u);
    TEST_ASSERT_EQUAL_HEX8(0xEEu, machine_peek8(&m, 0xFE00));
    TEST_ASSERT_EQUAL_HEX8(0xEEu, machine_peek8(&m, 0x10000));
    /* the physical address counts, not BX */
    int13(0x0201u, 0x0001u, 0x0000u, 0x1FF0u, 0x0F01u);       /* 20E01h-21000h: inside one 64 KB page */
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(pat(0, 0), machine_peek8(&m, lin(0x1FF0u, 0x0F01u)));
    machine_poke8(&m, 0x1FF10, 0xEE);
    int13(0x0201u, 0x0001u, 0x0000u, 0x1FF1u, 0x0000u);       /* 1FF10h + 512 crosses 20000h, BX = 0 */
    expect_error(0x09u, 0u);
    TEST_ASSERT_EQUAL_HEX8(0xEEu, machine_peek8(&m, 0x1FF10));
    /* write as well */
    int13(0x0301u, 0x0001u, 0x0000u, 0x0000u, 0xFF00u);
    expect_error(0x09u, 0u);
    TEST_ASSERT_EQUAL_HEX8(pat(0, 0), image[0]);
    /* ending exactly at 10000h is allowed */
    int13(0x0202u, 0x0001u, 0x0000u, 0x0000u, 0xFC00u);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_UINT8(2u, al());
    TEST_ASSERT_EQUAL_HEX8(pat(1u, 511u), machine_peek8(&m, 0xFFFF));
    TEST_ASSERT_EQUAL_HEX8(0xEEu, machine_peek8(&m, 0x10000));
}

static void test_int13_verify(void)
{
    boot_then_attach(SIZE_360K);
    fill_ram(0x2000, 0xEE, 512u);
    int13(0x0403u, 0x0101u, 0x0100u, 0x0000u, 0x2000u);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
    TEST_ASSERT_EQUAL_UINT8(3u, al());
    TEST_ASSERT_EQUAL_HEX8(0xEEu, machine_peek8(&m, 0x2000));               /* no data transfer */
    int13(0x0401u, 0x000Au, 0x0000u, 0x0000u, 0x2000u);
    expect_error(0x04u, 0u);
    int13(0x0401u, 0x0001u, 0x0001u, 0x0000u, 0x2000u);
    expect_error(0x80u, 0u);
    /* verify does no DMA: no boundary check */
    int13(0x0402u, 0x0001u, 0x0000u, 0x0000u, 0xFF00u);
    TEST_ASSERT_FALSE(cf());
}

/* ---- INT 13h: parameters, type, change line ---- */

static void check_params(uint32_t size, uint8_t type, uint8_t max_cyl, uint8_t spt, uint16_t dpt)
{
    fill_image(size);
    blockdev_ram_init(&bd, &bd_state, image, size);
    attach0();
    m.cpu.r[REG_DI] = 0x1234u;
    int13(0x0800u, 0xFFFFu, 0x0000u, 0x1111u, 0xFFFFu);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(type, m.cpu.r[REG_BX]);
    TEST_ASSERT_EQUAL_HEX16((uint16_t)(max_cyl << 8 | spt), m.cpu.r[REG_CX]);
    TEST_ASSERT_EQUAL_HEX16(0x0102u, m.cpu.r[REG_DX]);        /* max head 1, 2 drives */
    TEST_ASSERT_EQUAL_HEX16(0xF000u, m.cpu.sreg[SEG_ES]);
    TEST_ASSERT_EQUAL_HEX16(dpt, m.cpu.r[REG_DI]);
    /* the table matches the geometry (512-byte sectors, EOT = sectors per track) */
    TEST_ASSERT_EQUAL_HEX8(0x02u, rp2at_bios_rom[dpt + 3u]);
    TEST_ASSERT_EQUAL_HEX8(spt, rp2at_bios_rom[dpt + 4u]);
    TEST_ASSERT_EQUAL_HEX8(0xF6u, rp2at_bios_rom[dpt + 8u]);
}

static void test_int13_parameters(void)
{
    boot_then_attach(SIZE_360K);
    check_params(SIZE_360K, 1u, 39u, 9u, BIOS_OFF_DISKETTE_PARMS);
    check_params(SIZE_1200K, 2u, 79u, 15u, BIOS_OFF_DPT_1200K);
    check_params(SIZE_720K, 3u, 79u, 9u, BIOS_OFF_DPT_720K);
    check_params(SIZE_1440K, 4u, 79u, 18u, BIOS_OFF_DPT_1440K);
    check_params(SIZE_2880K, 5u, 79u, 36u, BIOS_OFF_DPT_2880K);
    /* drive without a medium (and a drive that is not installed): no type, zeros, CF = 0 */
    for (uint16_t dl = 1u; dl <= 2u; dl++) {
        m.cpu.r[REG_DI] = 0x1234u;
        int13(0x0800u, 0xFFFFu, dl, 0x1111u, 0xFFFFu);
        TEST_ASSERT_FALSE(cf());
        TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.r[REG_AX]);
        TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.r[REG_BX]);
        TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.r[REG_CX]);
        TEST_ASSERT_EQUAL_HEX16(0x0002u, m.cpu.r[REG_DX]);
        TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.sreg[SEG_ES]);
        TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.r[REG_DI]);
    }
    /* one drive in the equipment word -> DL = 1 */
    wr16(BIOS_BDA + BDA_EQUIPMENT, 0x0001u);
    int13(0x0800u, 0, 0x0000u, 0, 0);
    TEST_ASSERT_EQUAL_HEX8(0x01u, (uint8_t)m.cpu.r[REG_DX]);
}

static void test_int13_type_and_change(void)
{
    boot_then_attach(SIZE_360K);
    int13(0x1500u, 0, 0x0000u, 0, 0);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x02u, ah());                      /* floppy with change line */
    int13(0x1500u, 0, 0x0001u, 0, 0);                         /* installed, empty: still a drive */
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x02u, ah());
    int13(0x1500u, 0, 0x0002u, 0, 0);                         /* not installed */
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());

    /* change line: set once after insertion (the RAM backend starts "changed"), then clear */
    int13(0x1600u, 0, 0x0000u, 0, 0);
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x06u, ah());
    TEST_ASSERT_EQUAL_HEX8(0x06u, bda8(BDA_DISK_STATUS));
    int13(0x1600u, 0, 0x0000u, 0, 0);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
    /* reads do not consume the change line */
    bd_state.changed = true;
    int13(0x0201u, 0x0001u, 0x0000u, 0x0000u, 0x2000u);
    TEST_ASSERT_FALSE(cf());
    int13(0x1600u, 0, 0x0000u, 0, 0);
    TEST_ASSERT_EQUAL_HEX8(0x06u, ah());
    /* no medium: timeout */
    int13(0x1600u, 0, 0x0001u, 0, 0);
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x80u, ah());
}

/* ---- INT 19h and the boot sector test programs ---- */

/* Packs a boot sector (and optionally the disk test pattern as sector 2) into a 160K RAM image, attaches it as A:
 * and powers on. */
static void boot_image(const uint8_t *sector)
{
    memset(image, 0, SIZE_160K);
    memcpy(image, sector, 512u);
    for (uint32_t i = 0; i < 512u; i++)
        image[512u + i] = (uint8_t)(TESTPROG_PATTERN_FIRST + i * TESTPROG_PATTERN_STEP);
    power_on();
    blockdev_ram_init(&bd, &bd_state, image, SIZE_160K);
    machine_attach_drive(&m, 0, &bd);
}

static void run_cycles(uint32_t cycles)
{
    uint32_t done = 0u;
    while (done < cycles)
        done += machine_run(&m, 10000u);
}

/* Registers at the boot sector entry, as the IBM BIOS leaves them after its INT 13h read. */
static void test_int19_boot_registers(void)
{
    static uint8_t sector[512];
    memset(sector, 0, sizeof sector);
    sector[0] = 0xF4; /* HLT (no CLI: IF must be 1, checked below) */
    boot_image(sector);
    run_cycles(40000u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x7C01u, m.cpu.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0001u, m.cpu.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX16(0x7C00u, m.cpu.r[REG_BX]);
    TEST_ASSERT_EQUAL_HEX16(0x0001u, m.cpu.r[REG_CX]);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.r[REG_DX]);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.sreg[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.sreg[SEG_ES]);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.sreg[SEG_SS]);
    TEST_ASSERT_EQUAL_HEX16(0x7BFAu, m.cpu.r[REG_SP]);         /* INT 19h frame of the reset code */
    TEST_ASSERT_TRUE((m.cpu.flags & FLAG_IF) != 0u);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x00u, bda8(BDA_DISK_STATUS));
    TEST_ASSERT_TRUE(screen_contains("Booting from A:"));
    TEST_ASSERT_EQUAL_UINT32(0u, bios.ignored);
}

/* No medium: message, wait for a key, retry; works once a disk is inserted. No 55AAh signature needed. */
static void test_int19_retry_after_key(void)
{
    power_on();
    run_cycles(40000u);
    TEST_ASSERT_TRUE(screen_contains("Boot failed - press a key to retry"));
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(0xF000u, m.cpu.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX8(0x80u, bda8(BDA_DISK_STATUS));
    run_cycles(1000000u);                                     /* timer ticks do not retry */
    TEST_ASSERT_EQUAL_UINT(1u, rows_containing("Boot failed"));
    TEST_ASSERT_FALSE(screen_contains("BOOT OK"));

    memset(image, 0, SIZE_160K);
    memcpy(image, testprog_boot_ok, 510u);                    /* without the signature */
    blockdev_ram_init(&bd, &bd_state, image, SIZE_160K);
    machine_attach_drive(&m, 0, &bd);
    run_cycles(100000u);
    TEST_ASSERT_FALSE(screen_contains("BOOT OK"));            /* still waiting for the key */
    tap(0x39);                                                /* space */
    run_cycles(100000u);
    TEST_ASSERT_TRUE(screen_contains("BOOT OK"));
    TEST_ASSERT_EQUAL_UINT(2u, rows_containing(" from A:"));
    TEST_ASSERT_EQUAL_HEX8(0x00u, bda8(BDA_DISK_STATUS));
}

/* A blockdev around the RAM image whose first fail_reads reads fail with status (e.g. 06h, the first access after a
 * media change); counts every read. */
typedef struct {
    blockdev_t inner;
    unsigned fail_reads;
    int status;
    unsigned reads;
} flaky_t;

static flaky_t flaky;

static int flaky_read(void *ctx, uint32_t lba, uint32_t n, uint8_t *buf)
{
    flaky_t *f = ctx;
    f->reads++;
    if (f->fail_reads > 0u) {
        f->fail_reads--;
        return f->status;
    }
    return f->inner.read(f->inner.ctx, lba, n, buf);
}
static int flaky_write(void *ctx, uint32_t lba, uint32_t n, const uint8_t *buf)
{
    flaky_t *f = ctx;
    return f->inner.write(f->inner.ctx, lba, n, buf);
}
static bool flaky_geometry(void *ctx, uint16_t *cyl, uint8_t *heads, uint8_t *spt, bool *wp)
{
    flaky_t *f = ctx;
    return f->inner.geometry(f->inner.ctx, cyl, heads, spt, wp);
}
static bool flaky_take_changed(void *ctx)
{
    flaky_t *f = ctx;
    return f->inner.take_changed(f->inner.ctx);
}

/* Boot image testprog_boot_ok on drive 0 behind a flaky blockdev failing the first fail_reads reads. */
static void boot_flaky(unsigned fail_reads, int status)
{
    static blockdev_t fbd;
    memset(image, 0, SIZE_160K);
    memcpy(image, testprog_boot_ok, 510u);
    power_on();
    blockdev_ram_init(&flaky.inner, &bd_state, image, SIZE_160K);
    flaky.fail_reads = fail_reads;
    flaky.status = status;
    flaky.reads = 0u;
    fbd = (blockdev_t){flaky_read, flaky_write, flaky_geometry, flaky_take_changed, &flaky, NULL};
    machine_attach_drive(&m, 0, &fbd);
    run_cycles(100000u);
}

/* Like a real PC BIOS, INT 19h resets the drive and retries a failed boot read (4 tries in all, as the IBM XT
 * BIOS): a "media changed" (06h) on the first access after a disk swap must not end in "Boot failed". */
static void test_int19_retries_failed_read(void)
{
    boot_flaky(1u, 0x06);                                     /* first access after a media change */
    TEST_ASSERT_TRUE(screen_contains("BOOT OK"));
    TEST_ASSERT_FALSE(screen_contains("Boot failed"));
    TEST_ASSERT_EQUAL_UINT(2u, flaky.reads);
    TEST_ASSERT_EQUAL_UINT(1u, rows_containing(" from A:")); /* row 11, "BOOT OK" on row 12 below it */

    boot_flaky(3u, 0x80);                                     /* three failures: the fourth try boots */
    TEST_ASSERT_TRUE(screen_contains("BOOT OK"));
    TEST_ASSERT_FALSE(screen_contains("Boot failed"));
    TEST_ASSERT_EQUAL_UINT(4u, flaky.reads);
    TEST_ASSERT_EQUAL_HEX8(0x00u, bda8(BDA_DISK_STATUS));
}

/* Four failed tries: "Boot failed", the last status in 40:41h, no fifth read until a key is pressed. */
static void test_int19_gives_up_after_four_tries(void)
{
    boot_flaky(4u, 0x06);
    TEST_ASSERT_TRUE(screen_contains("Boot failed - press a key to retry"));
    TEST_ASSERT_FALSE(screen_contains("BOOT OK"));
    TEST_ASSERT_EQUAL_UINT(4u, flaky.reads);
    TEST_ASSERT_EQUAL_HEX8(0x06u, bda8(BDA_DISK_STATUS));
    run_cycles(1000000u);
    TEST_ASSERT_EQUAL_UINT(4u, flaky.reads);
    tap(0x39);                                                /* space: the next round boots */
    run_cycles(100000u);
    TEST_ASSERT_TRUE(screen_contains("BOOT OK"));
    TEST_ASSERT_EQUAL_UINT(5u, flaky.reads);
}

/* INT 19h calls the boot wait hook before its first read - a medium the hook brings (e.g. a removable medium
 * coming up late) boots at once; the hook runs again at every boot attempt (after "press a key"). */
static unsigned boot_wait_calls;
static unsigned boot_wait_reads_before; /* flaky.reads when the hook ran last */
static bool boot_wait_attach;           /* the hook attaches the flaky drive (first call only) */
static blockdev_t boot_wait_bd;

static void boot_wait_hook(void *ctx)
{
    (void)ctx;
    boot_wait_calls++;
    boot_wait_reads_before = flaky.reads;
    if (boot_wait_attach) {
        boot_wait_attach = false;
        machine_attach_drive(&m, 0, &boot_wait_bd);
    }
}

static void test_int19_boot_wait_hook(void)
{
    memset(image, 0, SIZE_160K);
    memcpy(image, testprog_boot_ok, 510u);
    power_on();                                               /* no drive at power-on */
    blockdev_ram_init(&flaky.inner, &bd_state, image, SIZE_160K);
    flaky.fail_reads = 0u;
    flaky.reads = 0u;
    boot_wait_bd = (blockdev_t){flaky_read, flaky_write, flaky_geometry, flaky_take_changed, &flaky, NULL};
    boot_wait_calls = 0u;
    boot_wait_reads_before = 99u;
    boot_wait_attach = true;
    machine_set_boot_wait_hook(&m, boot_wait_hook, NULL);
    run_cycles(100000u);
    TEST_ASSERT_EQUAL_UINT(1u, boot_wait_calls);
    TEST_ASSERT_EQUAL_UINT(0u, boot_wait_reads_before);       /* before the boot read */
    TEST_ASSERT_TRUE(screen_contains("BOOT OK"));
    TEST_ASSERT_FALSE(screen_contains("Boot failed"));
    TEST_ASSERT_EQUAL_UINT(1u, flaky.reads);

    /* without a medium: the hook runs at each attempt, also after the key */
    power_on();
    machine_set_boot_wait_hook(&m, boot_wait_hook, NULL);
    boot_wait_calls = 0u;
    run_cycles(40000u);
    TEST_ASSERT_TRUE(screen_contains("Boot failed - press a key to retry"));
    TEST_ASSERT_EQUAL_UINT(1u, boot_wait_calls);
    tap(0x39);
    run_cycles(100000u);
    TEST_ASSERT_EQUAL_UINT(2u, boot_wait_calls);
    machine_set_boot_wait_hook(&m, NULL, NULL);
}

/* (a) BOOT OK straight into video memory, row 12, attribute 1Fh. */
static void test_prog_boot_ok(void)
{
    boot_image(testprog_boot_ok);
    run_cycles(100000u);
    static const char text[] = "BOOT OK";
    for (unsigned i = 0; i < 7u; i++) {
        TEST_ASSERT_EQUAL_HEX8((uint8_t)text[i], vram_at(12u * 160u + i * 2u));
        TEST_ASSERT_EQUAL_HEX8(0x1Fu, vram_at(12u * 160u + i * 2u + 1u));
    }
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.sreg[SEG_CS]);
}

/* (b) timer IRQs counted for one second (measured by the program with PIT channel 2): 18 or 19 at 18.2 Hz. */
static void test_prog_timer(void)
{
    boot_image(testprog_timer);
    uint64_t start = machine_cycles(&m);
    while (!screen_contains("IRQ ") && machine_cycles(&m) - start < 2u * CPU_HZ)
        machine_run(&m, 10000u);
    run_cycles(50000u); /* let it print the number */
    uint64_t elapsed = machine_cycles(&m) - start;
    TEST_ASSERT_TRUE_MESSAGE(screen_contains("IRQ 18") || screen_contains("IRQ 19"), "IRQ count not 18/19");
    TEST_ASSERT_TRUE(elapsed > CPU_HZ * 99u / 100u);         /* the program really waited one second */
    TEST_ASSERT_TRUE(elapsed < CPU_HZ * 105u / 100u);
    TEST_ASSERT_EQUAL_HEX16(BIOS_OFF_INT08, rd16(0x20));      /* vector restored */
    TEST_ASSERT_EQUAL_HEX16(0xF000u, rd16(0x22));
}

/* (c) INT 13h from a boot sector: sector 2 compared with the pattern; a wrong pattern and a read error. */
static void test_prog_disk(void)
{
    boot_image(testprog_disk);
    run_cycles(150000u);
    TEST_ASSERT_TRUE(screen_contains("DISK OK"));
    TEST_ASSERT_EQUAL_HEX8(TESTPROG_PATTERN_FIRST, machine_peek8(&m, 0x8000));

    boot_image(testprog_disk);
    image[512u + 300u] ^= 0x01u;
    run_cycles(150000u);
    TEST_ASSERT_TRUE(screen_contains("DISK BAD"));

    /* a read error: the medium is removed once the boot sector runs -> 80h */
    boot_image(testprog_disk);
    /* single steps: the 286 gets from the entry to the INT 13h within a few dozen cycles */
    for (uint32_t t = 0; t < 100000u && !(m.cpu.sreg[SEG_CS] == 0u && m.cpu.ip >= 0x7C00u && m.cpu.ip < 0x7E00u);)
        t += machine_run(&m, 1u);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.sreg[SEG_CS]);      /* in the boot sector, before its INT 13h */
    TEST_ASSERT_FALSE(screen_contains("DISK"));
    machine_attach_drive(&m, 0, NULL);
    run_cycles(150000u);
    TEST_ASSERT_TRUE(screen_contains("DISK ERR"));
    TEST_ASSERT_EQUAL_HEX8(0x80u, bda8(BDA_DISK_STATUS));
}

/* (e) machine test: the usual CPU detection (PUSH SP, FLAGS bits 12-15, AAD base) on the machine - the 286
 * is recognised as such. Also boots the BIOS and runs INT 10h on it. */
static void test_prog_cpuid(void)
{
    boot_image(testprog_cpuid);
    run_cycles(150000u);
    TEST_ASSERT_TRUE(screen_contains("CPU 286"));
    TEST_ASSERT_EQUAL_UINT(1u, rows_containing("CPU "));
    TEST_ASSERT_TRUE(m.cpu.halted);
}

/* (d) INT 16h from a boot sector: waits, then shows the ASCII code. */
static void test_prog_key(void)
{
    boot_image(testprog_key);
    run_cycles(150000u);
    TEST_ASSERT_TRUE(screen_contains("PRESS A KEY"));
    TEST_ASSERT_FALSE(screen_contains("KEY="));
    TEST_ASSERT_TRUE(m.cpu.halted);                           /* waiting in INT 16h */
    tap(0x1E);                                                /* 'a' */
    run_cycles(50000u);
    TEST_ASSERT_TRUE(screen_contains("KEY=61h"));

    boot_image(testprog_key);
    run_cycles(150000u);
    static const uint8_t shift_z[] = {0x2A, 0x2C, 0xAC, 0xAA};
    keys(shift_z, sizeof shift_z);
    run_cycles(50000u);
    TEST_ASSERT_TRUE(screen_contains("KEY=5Ah"));
}

/* ---- keyboard and ROM-table fixes ---- */

/* releasing Caps/Num/Scroll while Ctrl is held clears the "held" bit in 40:18h, so the next press toggles. */
static void test_kbd_toggle_release_with_ctrl(void)
{
    static const struct {
        uint8_t sc;
        uint8_t flag;
        uint8_t held;
    } t[] = {{0x3A, KB_CAPS, 0x40u}, {0x45, KB_NUM, 0x20u}, {0x46, KB_SCROLL, 0x10u}};
    boot_then_attach(SIZE_360K);
    call_int(0x11); /* leave the INT 19h key wait for the idle loop */
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        uint8_t seq[] = {t[i].sc, 0x1D, (uint8_t)(t[i].sc | 0x80u), 0x9D}; /* press, Ctrl down, release, Ctrl up */
        keys(seq, sizeof seq);
        TEST_ASSERT_EQUAL_HEX8(t[i].flag, bda8(BDA_KB_FLAGS) & t[i].flag);
        TEST_ASSERT_EQUAL_HEX8(0u, bda8(BDA_KB_FLAGS2) & t[i].held);
        tap(t[i].sc);                                         /* toggles back off */
        TEST_ASSERT_EQUAL_HEX8(0u, bda8(BDA_KB_FLAGS) & t[i].flag);
    }
    TEST_ASSERT_FALSE(key_available());
}

/* an Alt+keypad entry is discarded when another key is pressed in between. */
static void test_kbd_alt_keypad_discarded(void)
{
    boot_then_attach(SIZE_360K);
    call_int(0x11);
    static const uint8_t seq[] = {0x38, 0x4D, 0xCD, 0x1E, 0x9E, 0x4C, 0xCC, 0xB8}; /* Alt, kp6, A, kp5, Alt up */
    keys(seq, sizeof seq);
    TEST_ASSERT_EQUAL_HEX16(0x1E00u, read_key());             /* Alt+A */
    TEST_ASSERT_EQUAL_HEX16(0x0005u, read_key());             /* 5, not 65 */
    TEST_ASSERT_FALSE(key_available());
    /* releases of other keys do not discard it */
    static const uint8_t seq2[] = {0x38, 0x4D, 0xCD, 0x9E, 0x4C, 0xCC, 0xB8};
    keys(seq2, sizeof seq2);
    TEST_ASSERT_EQUAL_HEX16(0x0041u, read_key());
}

/* Alt+keypad entry as typed by term_in: Alt, the digits of 132 (keypad 1, 3, 2), Alt up -> character 84h, scan code 0. */
static void test_kbd_alt_keypad_132(void)
{
    boot_then_attach(SIZE_360K);
    call_int(0x11); /* moves the CPU from the boot-retry key wait to the idle loop */
    static const uint8_t seq[] = {0x38, 0x4F, 0xCF, 0x51, 0xD1, 0x50, 0xD0, 0xB8};
    keys(seq, sizeof seq);
    m.cpu.r[REG_AX] = 0x0000u; /* INT 16h AH=00h */
    call_int(0x16);
    TEST_ASSERT_EQUAL_HEX16(0x0084u, m.cpu.r[REG_AX]);
    TEST_ASSERT_FALSE(key_available());
}

/* No hard disk (drive 80h) and no serial port. */
static void test_no_hdd_no_serial(void)
{
    boot_then_attach(SIZE_360K);
    int13(0x0100u, 0x0000u, 0x0080u, 0x0000u, 0x0000u); /* INT 13h AH=01h, DL=80h */
    TEST_ASSERT_TRUE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x01u, ah());
    m.cpu.r[REG_AX] = 0x0000u; /* INT 14h AH=00h, DX=0 */
    m.cpu.r[REG_DX] = 0x0000u;
    call_int(0x14);
    TEST_ASSERT_EQUAL_HEX8(0x80u, ah());
}

/* INT 1Eh points at the XT table, EOT 9 = the 360K geometry INT 13h reports. */
static void test_rom_diskette_parameter_table(void)
{
    static const uint8_t xt[11] = {0xCF, 0x02, 0x25, 0x02, 0x09, 0x2A, 0xFF, 0x50, 0xF6, 0x19, 0x04};
    TEST_ASSERT_EQUAL_HEX16(0xEFC7u, BIOS_OFF_DISKETTE_PARMS);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(xt, &rp2at_bios_rom[BIOS_OFF_DISKETTE_PARMS], 11);
    TEST_ASSERT_EQUAL_HEX32(0xF000u << 16 | BIOS_OFF_DISKETTE_PARMS, rp2at_bios_ivt[0x1E]);
    boot_then_attach(SIZE_360K);
    TEST_ASSERT_EQUAL_HEX16(BIOS_OFF_DISKETTE_PARMS, rd16(0x1Eu * 4u));
    TEST_ASSERT_EQUAL_HEX16(0xF000u, rd16(0x1Eu * 4u + 2u));
}

static void run_int13(void)
{
    RUN_TEST(test_int13_read);
    RUN_TEST(test_int13_write);
    RUN_TEST(test_int13_errors);
    RUN_TEST(test_int13_end_of_track);
    RUN_TEST(test_int13_dma_boundary);
    RUN_TEST(test_int13_verify);
    RUN_TEST(test_int13_parameters);
    RUN_TEST(test_int13_type_and_change);
    RUN_TEST(test_int13_read_led);
    RUN_TEST(test_int13_floppy_retry);
    RUN_TEST(test_int13_format_track);
}

static void run_all(void)
{
    run_int13();
    RUN_TEST(test_int19_boot_registers);
    RUN_TEST(test_int19_retry_after_key);
    RUN_TEST(test_int19_retries_failed_read);
    RUN_TEST(test_int19_gives_up_after_four_tries);
    RUN_TEST(test_int19_boot_wait_hook);
    RUN_TEST(test_prog_boot_ok);
    RUN_TEST(test_prog_timer);
    RUN_TEST(test_prog_disk);
    RUN_TEST(test_prog_key);
    RUN_TEST(test_prog_cpuid);
    RUN_TEST(test_kbd_toggle_release_with_ctrl);
    RUN_TEST(test_kbd_alt_keypad_discarded);
    RUN_TEST(test_kbd_alt_keypad_132);
    RUN_TEST(test_no_hdd_no_serial);
    RUN_TEST(test_rom_diskette_parameter_table);
}

void run_bios_disk_tests(void)
{
    UnitySetTestFile(__FILE__);
    on_cache = false;
    run_all();
}

/* The same tests with guest RAM behind the 4 KB cache (test_cachebus.h). */
void run_bios_disk_cache_tests(void)
{
    UnitySetTestFile(__FILE__ " (cache bus)");
    on_cache = true;
    run_all();
    on_cache = false;
}
