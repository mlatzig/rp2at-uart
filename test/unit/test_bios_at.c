/* CGA card; no serial/graphics/box (H1 task 3).
 * test/unit/test_bios_at.c - the AT BIOS -
 * ROM image from tools/mkbios.py --at plus src/core/bios_at.c, executed on the 286 in an AT test machine (6 MB
 * extended memory, RTC 2026-10-27 12:00:00, the CGA text card; text read from its VRAM, test_cga_text).
 *
 * As in test_bios.c, BIOS calls are made by "INT nn / CLI / HLT" at 0000:0100 after the boot, with an idle loop
 * "STI / HLT / JMP" at 0000:0110 in between. Without a drive the boot ends in the INT 19h key wait; with drives the
 * boot sector is testprog_boot_ok (halts in an STI/HLT loop). */
#include <stdio.h>
#include <string.h>

#include "rp2atu/bios.h"
#include "rp2atu/bios_rom.h"
#include "rp2atu/cpu_internal.h"
#include "rp2atu/machine.h"
#include "pm_roundtrip.h"
#include "test_cga_card_helper.h"
#include "test_suites.h"
#include "testprogs.h"
#include "unity.h"

#define CPU_HZ 4772727u
#define PROG 0x0100u
#define PROG_END (PROG + 4u)
#define IDLE 0x0110u
#define SIZE_720K 737280u
#define SIZE_1440K 1474560u
#define EXT_SIZE MACHINE_AT_EXT_DEFAULT
#define DRIVE_A 1u
#define DRIVE_B 2u

static uint8_t ram[MACHINE_RAM_SIZE];
static uint8_t ext[EXT_SIZE];
static uint8_t image_a[SIZE_1440K];
static uint8_t image_b[SIZE_720K];
static machine_t m;
static bios_t bios;
static blockdev_t bd_a, bd_b;
static blockdev_ram_t st_a, st_b;
static const cmos_time_t rtc_start = {2026u, 10u, 27u, 12u, 0u, 0u};
static uint32_t ext_cfg = EXT_SIZE; /* extended memory of the machine under test (power_on) */

static uint8_t rd8(uint32_t a) { return machine_peek8(&m, a); }
static uint16_t rd16(uint32_t a) { return machine_peek16(&m, a); }
static void wr16(uint32_t a, uint16_t v) { machine_poke16(&m, a, v); }
static uint16_t bda16(uint32_t off) { return rd16(BIOS_BDA + off); }
static uint8_t bda8(uint32_t off) { return machine_peek8(&m, BIOS_BDA + off); }
static uint8_t io_in(uint16_t p) { return m.cpu.bus.in8(m.cpu.bus.ctx, p); }
static void io_out(uint16_t p, uint8_t v) { m.cpu.bus.out8(m.cpu.bus.ctx, p, v); }
static uint8_t cmos(uint8_t reg)
{
    io_out(0x70u, reg);
    return io_in(0x71u);
}
static uint8_t ah(void) { return (uint8_t)(m.cpu.r[REG_AX] >> 8); }
static bool cf(void) { return (m.cpu.flags & FLAG_CF) != 0u; }
static bool zf(void) { return (m.cpu.flags & FLAG_ZF) != 0u; }

static bool screen_contains(const char *text)
{
    size_t n = strlen(text);
    for (unsigned row = 0; row < 25u; row++)
        for (unsigned col = 0; col + n <= 80u; col++) {
            bool match = true;
            for (size_t i = 0; i < n && match; i++)
                match = test_cga_text((row * 80u + col + i) * 2u) == (uint8_t)text[i];
            if (match)
                return true;
        }
    return false;
}

/* AT machine at power-on with the given drives (DRIVE_A/DRIVE_B: RAM images as they are in image_a/image_b). */
static void power_on(unsigned drives)
{
    memset(ram, 0, sizeof ram);
    memset(ext, 0, sizeof ext);
    machine_config_t cfg = {ext_cfg, test_cga_card()};
    machine_mem_t mem = {ram, rp2at_bios_rom, ext};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    machine_set_rtc(&m, &rtc_start);
    if (drives & DRIVE_A) {
        blockdev_ram_init(&bd_a, &st_a, image_a, sizeof image_a);
        machine_attach_drive(&m, 0u, &bd_a);
    }
    if (drives & DRIVE_B) {
        blockdev_ram_init(&bd_b, &st_b, image_b, sizeof image_b);
        machine_attach_drive(&m, 1u, &bd_b);
    }
    bios_init(&bios, &m);
}

static void idle(void)
{
    static const uint8_t idle_loop[] = {0xFB, 0xF4, 0xEB, 0xFD}; /* STI; HLT; JMP $-3 */
    machine_copy_in(&m, IDLE, idle_loop, sizeof idle_loop);
    cpu_set_sreg(&m.cpu, SEG_CS, 0u);
    m.cpu.ip = IDLE;
    m.cpu.flags |= FLAG_IF;
    m.cpu.halted = false;
    m.cpu.attn = true;
}

/* Boots (POST, INT 19h) and leaves the CPU in the idle loop. */
static void boot(unsigned drives)
{
    if (drives & DRIVE_A) {
        memset(image_a, 0, sizeof image_a);
        memcpy(image_a, testprog_boot_ok, 512u);
    }
    if (drives & DRIVE_B)
        memset(image_b, 0, sizeof image_b);
    power_on(drives);
    machine_run(&m, 50000u);
    TEST_ASSERT_TRUE_MESSAGE(screen_contains("Booting from A:"), "INT 19h not reached");
    TEST_ASSERT_TRUE(m.cpu.halted);
    idle();
}

static bool prog_done(void) { return m.cpu.halted && m.cpu.sreg[SEG_CS] == 0u && m.cpu.ip == PROG_END; }

static void start_int(uint8_t vec)
{
    static const uint8_t tail[] = {0xFA, 0xF4}; /* CLI; HLT */
    machine_poke8(&m, PROG, 0xCDu);
    machine_poke8(&m, PROG + 1u, vec);
    machine_copy_in(&m, PROG + 2u, tail, sizeof tail);
    cpu_set_sreg(&m.cpu, SEG_CS, 0u);
    m.cpu.ip = PROG;
    cpu_set_sreg(&m.cpu, SEG_SS, 0u);
    m.cpu.r[REG_SP] = 0x7000u;
    m.cpu.halted = false;
    m.cpu.attn = true;
}

static void call_int(uint8_t vec)
{
    start_int(vec);
    uint32_t done = 0u;
    while (!prog_done() && done < 2000000u)
        done += machine_run(&m, 500u);
    TEST_ASSERT_TRUE_MESSAGE(prog_done(), "BIOS call did not return");
    idle();
}

static void regs(uint16_t ax, uint16_t bx, uint16_t cx, uint16_t dx)
{
    m.cpu.r[REG_AX] = ax;
    m.cpu.r[REG_BX] = bx;
    m.cpu.r[REG_CX] = cx;
    m.cpu.r[REG_DX] = dx;
}

/* ---- ROM ---- */

static void test_at_rom_layout(void)
{
    const uint8_t *rom = rp2at_bios_rom;
    TEST_ASSERT_EQUAL_HEX8(0xFCu, rom[0xFFFE]);               /* model byte AT */
    uint8_t sum = 0u;
    for (uint32_t i = 0; i < MACHINE_ROM_SIZE; i++)
        sum = (uint8_t)(sum + rom[i]);
    TEST_ASSERT_EQUAL_HEX8(0u, sum);
    TEST_ASSERT_EQUAL_HEX8(0xEAu, rom[0xFFF0]);
    TEST_ASSERT_EQUAL_HEX16(BIOS_OFF_RESET, (uint16_t)(rom[0xFFF1] | rom[0xFFF2] << 8));
    /* every callback exactly once, sorted, pointing at OUT EEh,AL */
    bool seen[BIOS_FN_COUNT] = {false};
    for (unsigned i = 0; i < BIOS_ROM_ENTRY_COUNT; i++) {
        const bios_rom_entry_t *e = &rp2at_bios_entries[i];
        TEST_ASSERT_EQUAL_HEX8(0xE6u, rom[e->off]);
        TEST_ASSERT_EQUAL_HEX8(0xEEu, rom[e->off + 1u]);
        TEST_ASSERT_FALSE(seen[e->fn]);
        seen[e->fn] = true;
        if (i > 0u)
            TEST_ASSERT_TRUE(rp2at_bios_entries[i - 1].off < e->off);
    }
    TEST_ASSERT_EQUAL_UINT(BIOS_FN_COUNT, BIOS_ROM_ENTRY_COUNT);
    /* the IBM entry points */
    TEST_ASSERT_EQUAL_HEX16(0xEC59u, BIOS_OFF_INT13);
    TEST_ASSERT_EQUAL_HEX16(0xE82Eu, BIOS_OFF_INT16);
    TEST_ASSERT_EQUAL_HEX16(0xE987u, BIOS_OFF_INT09);
    TEST_ASSERT_EQUAL_HEX16(0xF859u, BIOS_OFF_INT15);
    TEST_ASSERT_EQUAL_HEX16(0xE6F2u, BIOS_OFF_INT19);
    TEST_ASSERT_EQUAL_HEX16(0xE6F5u, BIOS_OFF_CONFIG_TABLE);
    TEST_ASSERT_EQUAL_HEX32(0xF000u << 16 | BIOS_OFF_INT70, rp2at_bios_ivt[0x70]);
    TEST_ASSERT_EQUAL_HEX32(0xF000u << 16 | BIOS_OFF_INT71, rp2at_bios_ivt[0x71]);
    TEST_ASSERT_EQUAL_HEX32(0xF000u << 16 | BIOS_OFF_INT75, rp2at_bios_ivt[0x75]);
    TEST_ASSERT_EQUAL_HEX32(0xF000u << 16 | BIOS_OFF_EOI_SLAVE, rp2at_bios_ivt[0x72]);
    TEST_ASSERT_EQUAL_HEX32(0xF000u << 16 | BIOS_OFF_EOI_MASTER, rp2at_bios_ivt[0x0A]);
    TEST_ASSERT_EQUAL_HEX32(0xF000u << 16 | BIOS_OFF_DISKETTE_PARMS, rp2at_bios_ivt[0x1E]);
    TEST_ASSERT_EQUAL_HEX32(0xF000u << 16 | BIOS_OFF_DUMMY_IRET, rp2at_bios_ivt[0x1C]);
}

/* ---- POST ---- */

static void test_at_post_results(void)
{
    boot(0u);
    /* U2: the box "System Configuration" replaced the POST banner before INT 19h */
    TEST_ASSERT_TRUE(screen_contains("RP2AT-UART System Configuration"));
    TEST_ASSERT_TRUE(screen_contains("Base Memory   : 640 KB"));
    TEST_ASSERT_TRUE(screen_contains("Ext. Memory   : 6144 KB"));
    TEST_ASSERT_EQUAL_HEX16(640u, bda16(BDA_MEMORY_KB));
    TEST_ASSERT_EQUAL_HEX16(0x0020u, bda16(BDA_EQUIPMENT));       /* 80x25 colour, no drive, no serial ports */
    TEST_ASSERT_EQUAL_HEX16(0u, bda16(0x00u));                    /* 40:00h/02h: no COM ports */
    TEST_ASSERT_EQUAL_HEX16(0u, bda16(0x02u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, cmos(CMOS_FLOPPY));
    /* both PICs: vectors 08h/70h, cascade on IR2, masks */
    TEST_ASSERT_EQUAL_HEX8(0x08u, m.pic.vector_base);
    TEST_ASSERT_EQUAL_HEX8(0x70u, m.pic2.vector_base);
    TEST_ASSERT_EQUAL_HEX8(0x04u, m.pic_icw3);
    TEST_ASSERT_EQUAL_HEX8(0x02u, m.pic2_icw3);
    TEST_ASSERT_EQUAL_HEX8(0xF8u, m.pic.imr);
    TEST_ASSERT_EQUAL_HEX8(0xFEu, m.pic2.imr);
    /* 8042: self-test passed, command byte, keyboard reset answered AAh; A20 off */
    TEST_ASSERT_EQUAL_HEX8(KBC8042_CMD_DEFAULT, m.kbc.cmd_byte);
    TEST_ASSERT_EQUAL_HEX8(0xAAu, bios.kbd_reset);
    TEST_ASSERT_FALSE(machine_a20(&m));
    TEST_ASSERT_EQUAL_HEX8(0x00u, m.port92);
    /* RTC interrupts off, shutdown byte cleared */
    TEST_ASSERT_EQUAL_HEX8(CMOS_B_24H, cmos(CMOS_REG_B));
    TEST_ASSERT_EQUAL_HEX8(0x00u, cmos(CMOS_SHUTDOWN));
    /* tick count from the RTC: 12:00:00 = 786520 ticks, plus the few ticks since */
    uint32_t ticks = bda16(BDA_TICKS) | (uint32_t)bda16(BDA_TICKS + 2u) << 16;
    TEST_ASSERT_TRUE(ticks >= 786520u && ticks < 786520u + 5u);
    /* INT 11h/12h */
    call_int(0x12);
    TEST_ASSERT_EQUAL_HEX16(640u, m.cpu.r[REG_AX]);
    call_int(0x11);
    TEST_ASSERT_EQUAL_HEX16(0x0020u, m.cpu.r[REG_AX]); /* 80x25 colour, no drive, no serial ports */
    /* the timer runs on the AT's master PIC */
    machine_run(&m, 2u * 65536u * 4u);
    uint32_t later = bda16(BDA_TICKS) | (uint32_t)bda16(BDA_TICKS + 2u) << 16;
    TEST_ASSERT_TRUE(later >= ticks + 1u);
}

/* CMOS 10h follows the attached drives (1.44 MB in A:, 720 KB in B:), the equipment word follows CMOS 10h. */
static void test_at_post_equipment_from_cmos(void)
{
    boot(DRIVE_A | DRIVE_B);
    TEST_ASSERT_TRUE(screen_contains("BOOT OK"));
    TEST_ASSERT_EQUAL_HEX8(0x43u, cmos(CMOS_FLOPPY));
    TEST_ASSERT_EQUAL_HEX16(0x0061u, bda16(BDA_EQUIPMENT));       /* 2 drives, 80x25 colour */
    TEST_ASSERT_EQUAL_HEX8(0x61u, cmos(CMOS_EQUIPMENT));
    unsigned sum = 0u;
    for (uint8_t r = 0x10u; r <= 0x2Du; r++)
        sum += cmos(r);
    TEST_ASSERT_EQUAL_HEX16(sum, (uint16_t)(cmos(CMOS_CHECKSUM_HI) << 8 | cmos(CMOS_CHECKSUM_LO)));
    boot(DRIVE_A);
    TEST_ASSERT_EQUAL_HEX8(0x40u, cmos(CMOS_FLOPPY));
    TEST_ASSERT_EQUAL_HEX16(0x0021u, bda16(BDA_EQUIPMENT));       /* 1 drive, 80x25 colour */
}

/* The POST turns NumLock on: 40:17h bit 5 is set right after the first boot (and the equipment video bits are 10b). */
static void test_at_post_numlock_on(void)
{
    boot(DRIVE_A);
    TEST_ASSERT_EQUAL_HEX8(KB_NUM, bda8(BDA_KB_FLAGS) & KB_NUM);
    TEST_ASSERT_EQUAL_HEX16(0x0020u, bda16(BDA_EQUIPMENT) & 0x0030u);
}

/* The extended memory 0..6 MB (config): POST banner, CMOS 17h/18h = 30h/31h, INT 15h AH=88h. */
static void test_at_ext_memory_0_to_6_mb(void)
{
    for (uint32_t mb = 0u; mb <= 6u; mb++) {
        char msg[40];
        snprintf(msg, sizeof msg, "%u MB", (unsigned)mb);
        ext_cfg = mb << 20;
        boot(0u);
        char banner[48];
        snprintf(banner, sizeof banner, "Ext. Memory   : %u KB", (unsigned)(mb * 1024u)); /* U2: the box */
        TEST_ASSERT_TRUE_MESSAGE(screen_contains(banner), msg);
        TEST_ASSERT_EQUAL_HEX8_MESSAGE((uint8_t)(mb * 1024u), cmos(0x17u), msg);
        TEST_ASSERT_EQUAL_HEX8_MESSAGE((uint8_t)(mb * 1024u >> 8), cmos(0x18u), msg);
        TEST_ASSERT_EQUAL_HEX8_MESSAGE((uint8_t)(mb * 1024u), cmos(0x30u), msg);
        TEST_ASSERT_EQUAL_HEX8_MESSAGE((uint8_t)(mb * 1024u >> 8), cmos(0x31u), msg);
        regs(0x8800u, 0u, 0u, 0u);
        m.cpu.flags |= FLAG_CF;
        call_int(0x15);
        TEST_ASSERT_EQUAL_HEX16_MESSAGE((uint16_t)(mb * 1024u), m.cpu.r[REG_AX], msg);
        TEST_ASSERT_FALSE_MESSAGE(cf(), msg);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(0x100000u + (mb << 20), m.ext_end, msg);
    }
    ext_cfg = EXT_SIZE;
}

/* ---- INT 15h ---- */

static void test_at_int15_88_c0(void)
{
    boot(0u);
    regs(0x8800u, 0u, 0u, 0u);
    m.cpu.flags |= FLAG_CF;
    call_int(0x15);
    TEST_ASSERT_EQUAL_HEX16(6144u, m.cpu.r[REG_AX]);
    TEST_ASSERT_FALSE(cf());
    regs(0xC000u, 0u, 0u, 0u);
    m.cpu.flags |= FLAG_CF;
    call_int(0x15);
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX16(0xF000u, m.cpu.sreg[SEG_ES]);
    TEST_ASSERT_EQUAL_HEX16(0xE6F5u, m.cpu.r[REG_BX]);
    static const uint8_t table[] = {0x08, 0x00, 0xFC, 0x01, 0x00, 0x70, 0x00, 0x00, 0x00, 0x00};
    for (unsigned i = 0; i < sizeof table; i++)
        TEST_ASSERT_EQUAL_HEX8(table[i], rd8(0xFE6F5u + i));
    /* not supported */
    regs(0x9100u, 0u, 0u, 0u);
    call_int(0x15);
    TEST_ASSERT_EQUAL_HEX8(0x86u, ah());
    TEST_ASSERT_TRUE(cf());
}

#define GDT 0x0800u

static void put_desc(unsigned idx, uint32_t base, uint16_t limit, uint8_t rights)
{
    uint32_t a = GDT + idx * 8u;
    wr16(a, limit);
    wr16(a + 2u, (uint16_t)base);
    machine_poke8(&m, a + 4u, (uint8_t)(base >> 16));
    machine_poke8(&m, a + 5u, rights);
    wr16(a + 6u, 0u);
}

static void block_move(uint32_t src, uint32_t dst, uint16_t words)
{
    put_desc(2u, src, 0xFFFFu, 0x93u);
    put_desc(3u, dst, 0xFFFFu, 0x93u);
    regs(0x8700u, 0u, words, 0u);
    cpu_set_sreg(&m.cpu, SEG_ES, 0u);
    m.cpu.r[REG_SI] = GDT;
    m.cpu.flags |= FLAG_CF;
    call_int(0x15);
}

static void test_at_int15_87_block_move(void)
{
    boot(0u);
    for (uint32_t i = 0; i < 0x200u; i++)
        machine_poke8(&m, 0x20000u + i, (uint8_t)(i * 3u + 1u));
    block_move(0x20000u, 0x200000u, 0x100u);                      /* 512 bytes up to 2 MB */
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_TRUE(zf());
    for (uint32_t i = 0; i < 0x200u; i++)
        TEST_ASSERT_EQUAL_HEX8((uint8_t)(i * 3u + 1u), ext[0x100000u + i]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, ext[0x100200u]);
    TEST_ASSERT_FALSE(machine_a20(&m));                              /* A20 untouched */
    /* and back down, 64 KB at once (CX = 8000h), from extended memory into conventional memory */
    for (uint32_t i = 0; i < 0x10000u; i++)
        ext[0x80000u + i] = (uint8_t)(i ^ (i >> 8));
    block_move(0x180000u, 0x30000u, 0x8000u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
    for (uint32_t i = 0; i < 0x10000u; i += 0x101u)
        TEST_ASSERT_EQUAL_HEX8((uint8_t)(i ^ (i >> 8)), ram[0x30000u + i]);
    /* overlapping upwards by one word: REP MOVSW semantics (the first word repeats) */
    wr16(0x40000u, 0x1111u);
    wr16(0x40002u, 0x2222u);
    wr16(0x40004u, 0x3333u);
    block_move(0x40000u, 0x40002u, 2u);
    TEST_ASSERT_EQUAL_HEX16(0x1111u, rd16(0x40002u));
    TEST_ASSERT_EQUAL_HEX16(0x1111u, rd16(0x40004u));
    /* errors: CX > 8000h, a read-only target, a source limit below the length */
    block_move(0x20000u, 0x200000u, 0x8001u);
    TEST_ASSERT_EQUAL_HEX8(0x02u, ah());
    TEST_ASSERT_TRUE(cf());
    put_desc(2u, 0x20000u, 0xFFFFu, 0x93u);
    put_desc(3u, 0x200000u, 0xFFFFu, 0x91u);
    regs(0x8700u, 0u, 1u, 0u);
    m.cpu.r[REG_SI] = GDT;
    call_int(0x15);
    TEST_ASSERT_EQUAL_HEX8(0x02u, ah());
    TEST_ASSERT_TRUE(cf());
    put_desc(2u, 0x20000u, 0x00FFu, 0x93u);
    put_desc(3u, 0x200000u, 0xFFFFu, 0x93u);
    regs(0x8700u, 0u, 0x81u, 0u);                                 /* 258 bytes > limit 255 + 1 */
    m.cpu.r[REG_SI] = GDT;
    call_int(0x15);
    TEST_ASSERT_EQUAL_HEX8(0x02u, ah());
    TEST_ASSERT_TRUE(cf());
}

static void test_at_int15_86_wait(void)
{
    boot(0u);
    regs(0x8600u, 0u, 0x0000u, 10000u);                           /* 10 ms */
    m.cpu.flags |= FLAG_CF;
    uint64_t t0 = machine_device_time(&m);
    call_int(0x15);
    uint64_t waited = machine_device_time(&m) - t0;
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_TRUE(waited >= 47727u);
    TEST_ASSERT_TRUE(waited < 47727u + 2000u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd8(BIOS_BDA + 0xA0u));            /* no wait running */
}

/* A second 86h while one runs (here from a timer hook inside the waiting loop) returns CF = 1 at once and does not
 * disturb the outer wait; a wait that was left (the loop abandoned) does not block the next call once its time is up. */
static void test_at_int15_86_busy_and_abandoned(void)
{
    boot(0u);
    /* INT 1Ch hook (CS = 0; INT 08h calls it with DS = 40h): once (counter 0000:0500h), MOV AH,86h / CX:DX = 1000 us
     * / INT 15h, store the returned FLAGS at 0000:0502h */
    static const uint8_t hook[] = {
        0x2E, 0x83, 0x3E, 0x00, 0x05, 0x00, /* CMP WORD CS:[0500h],0 */
        0x75, 0x1A,                         /* JNZ done */
        0x2E, 0xFF, 0x06, 0x00, 0x05,       /* INC WORD CS:[0500h] */
        0x50, 0x51, 0x52,                   /* PUSH AX, CX, DX */
        0xB4, 0x86, 0x31, 0xC9,             /* MOV AH,86h; XOR CX,CX */
        0xBA, 0xE8, 0x03,                   /* MOV DX,1000 */
        0xCD, 0x15,                         /* INT 15h */
        0x9C, 0x2E, 0x8F, 0x06, 0x02, 0x05, /* PUSHF; POP WORD CS:[0502h] */
        0x5A, 0x59, 0x58,                   /* POP DX, CX, AX */
        0xCF,                               /* done: IRET */
    };
    machine_copy_in(&m, 0x0300u, hook, sizeof hook);
    wr16(0x0500u, 0u);
    wr16(0x0502u, 0u);
    wr16(0x1Cu * 4u, 0x0300u);
    wr16(0x1Cu * 4u + 2u, 0x0000u);
    regs(0x8600u, 0u, 0x0001u, 0x86A0u);                          /* 100 ms: several timer ticks */
    uint64_t t0 = machine_device_time(&m);
    call_int(0x15);
    uint64_t waited = machine_device_time(&m) - t0;
    TEST_ASSERT_EQUAL_HEX16(1u, rd16(0x0500u));                    /* the hook ran (inside the wait) */
    TEST_ASSERT_TRUE((rd16(0x0502u) & FLAG_CF) != 0u);              /* inner call: busy */
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_TRUE(waited >= 477273u);                           /* outer wait: its own 100 ms ... */
    TEST_ASSERT_TRUE(waited < 477273u + 2000u);                    /* ... not restarted */
    wr16(0x1Cu * 4u, BIOS_OFF_DUMMY_IRET);
    wr16(0x1Cu * 4u + 2u, 0xF000u);
    /* abandoned: one round of a 1 ms wait, then the loop is left */
    regs(0x8600u, 0u, 0u, 1000u);
    start_int(0x15);
    machine_run(&m, 60u);
    TEST_ASSERT_EQUAL_HEX8(0x01u, rd8(BIOS_BDA + 0xA0u));            /* running */
    idle();
    regs(0x8600u, 0u, 0u, 1000u);                                  /* before its end: busy */
    call_int(0x15);
    TEST_ASSERT_TRUE(cf());
    machine_run(&m, 10000u);                                       /* > 1 ms later: the next call works */
    regs(0x8600u, 0u, 0u, 1000u);
    t0 = machine_device_time(&m);
    call_int(0x15);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_TRUE(machine_device_time(&m) - t0 >= 4773u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd8(BIOS_BDA + 0xA0u));
}

/* AH=83h: the flag byte gets bit 7 after the interval (through the RTC periodic interrupt and INT 70h), PIE is off
 * again; a second 83h while one runs is refused; AL = 01h cancels; another AL is an error. */
static void test_at_int15_83_event_wait(void)
{
    boot(0u);
    machine_poke8(&m, 0x0600u, 0x01u);
    regs(0x8300u, 0x0600u, 0x0000u, 20000u);                       /* 20 ms, flag at 0000:0600 */
    cpu_set_sreg(&m.cpu, SEG_ES, 0u);
    m.cpu.flags |= FLAG_CF;
    uint64_t t0 = machine_device_time(&m);
    call_int(0x15);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_TRUE((cmos(CMOS_REG_B) & CMOS_B_PIE) != 0u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, (uint8_t)(m.pic2.imr & 0x01u));
    TEST_ASSERT_EQUAL_HEX16(0x0600u, bda16(0x98u));
    TEST_ASSERT_EQUAL_HEX16(20000u, bda16(0x9Cu));
    regs(0x8300u, 0x0700u, 0u, 1000u);                             /* busy */
    call_int(0x15);
    TEST_ASSERT_TRUE(cf());
    while (rd8(0x0600u) == 0x01u && machine_device_time(&m) - t0 < CPU_HZ)
        machine_run(&m, 500u);
    uint64_t took = machine_device_time(&m) - t0;
    TEST_ASSERT_EQUAL_HEX8(0x81u, rd8(0x0600u));                   /* bit 7 set, the rest kept */
    TEST_ASSERT_TRUE(took >= 95455u);                              /* 20 ms ... */
    TEST_ASSERT_TRUE(took < 95455u + 6000u);                       /* ... plus at most ~1 ms (1024 Hz) */
    TEST_ASSERT_EQUAL_HEX8(0x00u, (uint8_t)(cmos(CMOS_REG_B) & CMOS_B_PIE));
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd8(BIOS_BDA + 0xA0u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, m.pic2.isr);
    /* start and cancel: the flag stays untouched, the next start works at once */
    machine_poke8(&m, 0x0601u, 0x00u);
    regs(0x8300u, 0x0601u, 0x0000u, 5000u);
    call_int(0x15);
    TEST_ASSERT_FALSE(cf());
    regs(0x8301u, 0u, 0u, 0u);
    m.cpu.flags |= FLAG_CF;
    call_int(0x15);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x00u, (uint8_t)(cmos(CMOS_REG_B) & CMOS_B_PIE));
    machine_run(&m, 50000u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd8(0x0601u));
    regs(0x8300u, 0x0601u, 0x0000u, 1000u);
    call_int(0x15);
    TEST_ASSERT_FALSE(cf());
    regs(0x8301u, 0u, 0u, 0u);
    call_int(0x15);
    regs(0x8302u, 0u, 0u, 0u);                                     /* AL = 02h: error */
    call_int(0x15);
    TEST_ASSERT_TRUE(cf());
}

/* AH=89h: GDT at 0000:0800 (descriptor 1 = the GDT, 2 = an IDT at 0000:0C00, 3-5 = DS/ES/SS at 0, 6 = CS at 0); the
 * caller continues in protected mode at CS = 30h behind its INT 15h. */
static void test_at_int15_89_protected_mode(void)
{
    boot(0u);
    put_desc(1u, GDT, 0x3Fu, 0x93u);
    put_desc(2u, 0x0C00u, 0x07FFu, 0x93u);
    put_desc(3u, 0u, 0xFFFFu, 0x93u);
    put_desc(4u, 0u, 0xFFFFu, 0x93u);
    put_desc(5u, 0u, 0xFFFFu, 0x93u);
    put_desc(6u, 0u, 0xFFFFu, 0x9Bu);
    put_desc(7u, 0u, 0u, 0u);
    regs(0x8900u, 0x2028u, 0u, 0u);
    cpu_set_sreg(&m.cpu, SEG_ES, 0u);
    m.cpu.r[REG_SI] = GDT;
    start_int(0x15);
    for (int i = 0; i < 100 && !m.cpu.halted; i++)
        machine_run(&m, 500u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_TRUE((m.cpu.msw & CPU_MSW_PE) != 0u);
    TEST_ASSERT_EQUAL_HEX16(0x30u, m.cpu.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(PROG_END, m.cpu.ip);
    TEST_ASSERT_EQUAL_HEX16(0x18u, m.cpu.sreg[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX16(0x20u, m.cpu.sreg[SEG_ES]);
    TEST_ASSERT_EQUAL_HEX16(0x28u, m.cpu.sreg[SEG_SS]);
    TEST_ASSERT_EQUAL_HEX16(0x7000u, m.cpu.r[REG_SP]);               /* the INT frame is gone */
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX32(GDT, m.cpu.gdtr_base);
    TEST_ASSERT_EQUAL_HEX16(0x3Fu, m.cpu.gdtr_limit);
    TEST_ASSERT_EQUAL_HEX32(0x0C00u, m.cpu.idtr_base);
    TEST_ASSERT_EQUAL_HEX8(0x20u, m.pic.vector_base);
    TEST_ASSERT_EQUAL_HEX8(0x28u, m.pic2.vector_base);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, m.pic.imr);                        /* all masked (IBM AT BIOS) */
    TEST_ASSERT_EQUAL_HEX8(0xFFu, m.pic2.imr);
    TEST_ASSERT_TRUE(machine_a20(&m));
    TEST_ASSERT_EQUAL_HEX8(0x9Bu, rd8(GDT + 0x38u + 5u));             /* BIOS CS filled in */
}

/* to_protected_mode sets GDTR directly, so it must empty the descriptor cache. The cache is filled from a second
 * table at 1000h (selector 18h = base 0) under the caller's GDTR value; A20 is on before, so the 8042 write of the call
 * changes nothing (no flush from cpu_set_a20). DS must come from the caller's GDT (base 12340h), not from the cache. */
static void test_at_int15_89_flushes_desc_cache(void)
{
    boot(0u);
    put_desc(1u, GDT, 0x3Fu, 0x93u);
    put_desc(2u, 0x0C00u, 0x07FFu, 0x93u);
    put_desc(3u, 0x12340u, 0xFFFFu, 0x93u);
    put_desc(4u, 0u, 0xFFFFu, 0x93u);
    put_desc(5u, 0u, 0xFFFFu, 0x93u);
    put_desc(6u, 0u, 0xFFFFu, 0x9Bu);
    put_desc(7u, 0u, 0u, 0u);
    static const uint8_t other_18[8] = {0xFF, 0xFF, 0x00, 0x00, 0x00, 0x93, 0x00, 0x00}; /* base 0 */
    machine_copy_in(&m, 0x1000u + 0x18u, other_18, sizeof other_18);
    io_out(0x64u, 0xD1u); /* A20 on through the 8042 output port, as the call will set it */
    io_out(0x60u, 0xDFu);
    TEST_ASSERT_TRUE(machine_a20(&m));
    const uint32_t gdtr_base = m.cpu.gdtr_base;
    const uint16_t gdtr_limit = m.cpu.gdtr_limit;
    m.cpu.gdtr_base = 0x1000u;
    m.cpu.gdtr_limit = 0x3Fu;
    cpu_desc_cache_flush(&m.cpu);
    cpu_desc_t d;
    TEST_ASSERT_TRUE(cpu_286_fetch_desc(&m.cpu, 0x18u, &d));
    TEST_ASSERT_TRUE(cpu_286_fetch_desc(&m.cpu, 0x18u, &d)); /* cached now */
    TEST_ASSERT_EQUAL_HEX32(0u, cpu_desc_base(&d));
    m.cpu.gdtr_base = gdtr_base;
    m.cpu.gdtr_limit = gdtr_limit;
    regs(0x8900u, 0x2028u, 0u, 0u);
    cpu_set_sreg(&m.cpu, SEG_ES, 0u);
    m.cpu.r[REG_SI] = GDT;
    start_int(0x15);
    for (int i = 0; i < 100 && !m.cpu.halted; i++)
        machine_run(&m, 500u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_TRUE((m.cpu.msw & CPU_MSW_PE) != 0u);
    TEST_ASSERT_EQUAL_HEX16(0x18u, m.cpu.sreg[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX32(0x12340u, m.cpu.seg_base[SEG_DS]);
}

/* ---- INT 1Ah, INT 70h ---- */

static void test_at_int1a_rtc(void)
{
    boot(0u);
    regs(0x0200u, 0u, 0u, 0u);
    m.cpu.flags |= FLAG_CF;
    call_int(0x1A);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX16(0x1200u, m.cpu.r[REG_CX]);               /* 12:00 (BCD) */
    TEST_ASSERT_EQUAL_HEX8(cmos(0x00u), (uint8_t)(m.cpu.r[REG_DX] >> 8));
    TEST_ASSERT_EQUAL_HEX8(0x00u, (uint8_t)m.cpu.r[REG_DX]);
    regs(0x0400u, 0u, 0u, 0u);
    m.cpu.flags |= FLAG_CF;
    call_int(0x1A);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX16(0x2026u, m.cpu.r[REG_CX]);
    TEST_ASSERT_EQUAL_HEX16(0x1027u, m.cpu.r[REG_DX]);
    /* set time 23:59:58 and date 1999-12-31, read back through the CMOS */
    regs(0x0300u, 0u, 0x2359u, 0x5800u);
    call_int(0x1A);
    regs(0x0500u, 0u, 0x1999u, 0x1231u);
    call_int(0x1A);
    TEST_ASSERT_FALSE(cf());
    cmos_time_t t;
    cmos_get_time(&m.cmos, &t);
    TEST_ASSERT_EQUAL_UINT(1999u, t.year);
    TEST_ASSERT_EQUAL_UINT(12u, t.month);
    TEST_ASSERT_EQUAL_UINT(31u, t.day);
    TEST_ASSERT_EQUAL_UINT(23u, t.hour);
    TEST_ASSERT_EQUAL_UINT(59u, t.min);
    TEST_ASSERT_EQUAL_UINT(58u, t.sec);
    TEST_ASSERT_EQUAL_HEX8(0x00u, (uint8_t)(cmos(CMOS_REG_B) & CMOS_B_SET));
    /* 00h/01h stay the tick count */
    regs(0x0000u, 0u, 0u, 0u);
    call_int(0x1A);
    TEST_ASSERT_EQUAL_HEX16(bda16(BDA_TICKS + 2u), m.cpu.r[REG_CX]);
}

/* INT 1Ah AH=06h: the alarm fires once through IRQ 8 -> INT 70h -> INT 4Ah; a second alarm is refused; 07h cancels. */
static void test_at_alarm_int70(void)
{
    boot(0u);
    static const uint8_t handler[] = {0xFF, 0x06, 0x00, 0x05, 0xCF}; /* INC WORD [0500h]; IRET */
    machine_copy_in(&m, 0x0300u, handler, sizeof handler);
    wr16(0x4Au * 4u, 0x0300u);
    wr16(0x4Au * 4u + 2u, 0x0000u);
    wr16(0x0500u, 0u);
    uint8_t sec = cmos(0x00u);                                     /* BCD, < 30h this soon after 12:00:00 */
    uint8_t alarm = (uint8_t)(sec + 2u);
    if ((alarm & 0x0Fu) > 9u)
        alarm = (uint8_t)(alarm + 6u);
    regs(0x0600u, 0u, 0xFFFFu, (uint16_t)(alarm << 8));            /* any hour, any minute */
    m.cpu.flags |= FLAG_CF;
    call_int(0x1A);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_TRUE((cmos(CMOS_REG_B) & CMOS_B_AIE) != 0u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, (uint8_t)(m.pic2.imr & 0x01u));   /* IRQ 8 unmasked */
    TEST_ASSERT_EQUAL_HEX8(0x00u, (uint8_t)(m.pic.imr & 0x04u));    /* cascade unmasked */
    regs(0x0600u, 0u, 0xFFFFu, 0u);
    call_int(0x1A);
    TEST_ASSERT_TRUE(cf());                                        /* already set */
    for (int i = 0; i < 4; i++)
        machine_run(&m, CPU_HZ);
    TEST_ASSERT_EQUAL_HEX16(1u, rd16(0x0500u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, m.pic.isr);
    TEST_ASSERT_EQUAL_HEX8(0x00u, m.pic2.isr);
    regs(0x0700u, 0u, 0u, 0u);
    call_int(0x1A);
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX8(0x00u, (uint8_t)(cmos(CMOS_REG_B) & CMOS_B_AIE));
}

/* ---- resume after a CPU reset ---- */

static void resume_setup(uint8_t shutdown)
{
    boot(0u);
    static const uint8_t prog[] = {0xB8, 0x34, 0x12, 0xF4}; /* MOV AX,1234h; HLT */
    machine_copy_in(&m, 0x0200u, prog, sizeof prog);
    wr16(BIOS_BDA + BDA_RESUME_PTR, 0x0200u);
    wr16(BIOS_BDA + BDA_RESUME_PTR + 2u, 0x0000u);
    machine_poke8(&m, BIOS_BDA + 0xF0u, 0xA5u);                     /* must survive: no POST */
    io_out(0x70u, CMOS_SHUTDOWN);
    io_out(0x71u, shutdown);
    m.pic.isr = 0x01u;                                             /* as if inside the timer interrupt */
    m.pic2.isr = 0x01u;
    io_out(MACHINE_PORT92, 0x01u);                                 /* fast reset: bit 0 stays 1 ... */
    for (int i = 0; i < 20 && !(m.cpu.halted && m.cpu.sreg[SEG_CS] == 0u && m.cpu.ip == 0x0204u); i++)
        machine_run(&m, 500u);
}

static void test_at_resume_05(void)
{
    resume_setup(0x05u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0204u, m.cpu.ip);
    TEST_ASSERT_EQUAL_HEX16(0x1234u, m.cpu.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX8(0xA5u, rd8(BIOS_BDA + 0xF0u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, m.pic.isr);                      /* EOI to both */
    TEST_ASSERT_EQUAL_HEX8(0x00u, m.pic2.isr);
    TEST_ASSERT_EQUAL_HEX8(0x00u, cmos(CMOS_SHUTDOWN));
    TEST_ASSERT_EQUAL_HEX8(0x00u, (uint8_t)(io_in(MACHINE_PORT92) & 0x01u)); /* ... until the BIOS clears it */
    TEST_ASSERT_FALSE((m.cpu.flags & FLAG_IF) != 0u);
}

/* 0Ah: the same jump without the EOI; machine_cpu_reset directly (the triple-fault path). */
static void test_at_resume_0a(void)
{
    boot(0u);
    static const uint8_t prog[] = {0xB8, 0x34, 0x12, 0xF4};
    machine_copy_in(&m, 0x0200u, prog, sizeof prog);
    wr16(BIOS_BDA + BDA_RESUME_PTR, 0x0200u);
    wr16(BIOS_BDA + BDA_RESUME_PTR + 2u, 0x0000u);
    io_out(0x70u, CMOS_SHUTDOWN);
    io_out(0x71u, 0x0Au);
    m.pic.isr = 0x01u;
    machine_cpu_reset(&m);
    for (int i = 0; i < 20 && !m.cpu.halted; i++)
        machine_run(&m, 500u);
    TEST_ASSERT_EQUAL_HEX16(0x0204u, m.cpu.ip);
    TEST_ASSERT_EQUAL_HEX16(0x1234u, m.cpu.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX8(0x01u, m.pic.isr);                      /* no EOI */
    TEST_ASSERT_EQUAL_HEX8(0x00u, cmos(CMOS_SHUTDOWN));
}

/* 09h: the block-move return of the IBM AT - 40:67h = the caller's SS:SP, on that stack DS, ES, the
 * PUSHA frame and an INT frame (IP, CS, FLAGS); POP DS, POP ES, POPA, IRET, no EOI. Windows 3.x DOSX leaves the
 * protected mode this way. */
static void test_at_resume_09(void)
{
    boot(0u);
    static const uint8_t prog[] = {0xF4}; /* HLT */
    machine_copy_in(&m, 0x0300u, prog, sizeof prog);
    /* stack at 0050:0100 (linear 600h): DS ES | DI SI BP SP BX DX CX AX | IP CS FLAGS */
    static const uint16_t frame[] = {0x1111u, 0x2222u, 0x0D1Du, 0x0515u, 0x0B0Bu, 0xFFFFu, 0x0B0Cu, 0x0D0Du,
                                     0x0C0Cu, 0x0A0Au, 0x0300u, 0x0000u, 0x0002u};
    for (unsigned i = 0; i < sizeof frame / sizeof frame[0]; i++)
        wr16(0x0600u + 2u * i, frame[i]);
    wr16(BIOS_BDA + BDA_RESUME_PTR, 0x0100u);
    wr16(BIOS_BDA + BDA_RESUME_PTR + 2u, 0x0050u);
    io_out(0x70u, CMOS_SHUTDOWN);
    io_out(0x71u, 0x09u);
    m.pic.isr = 0x01u;
    machine_cpu_reset(&m);
    for (int i = 0; i < 20 && !m.cpu.halted; i++)
        machine_run(&m, 500u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0x0301u, m.cpu.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0050u, m.cpu.sreg[SEG_SS]);
    TEST_ASSERT_EQUAL_HEX16(0x011Au, m.cpu.r[REG_SP]);             /* 13 words popped */
    TEST_ASSERT_EQUAL_HEX16(0x1111u, m.cpu.sreg[SEG_DS]);
    TEST_ASSERT_EQUAL_HEX16(0x2222u, m.cpu.sreg[SEG_ES]);
    TEST_ASSERT_EQUAL_HEX16(0x0D1Du, m.cpu.r[REG_DI]);
    TEST_ASSERT_EQUAL_HEX16(0x0515u, m.cpu.r[REG_SI]);
    TEST_ASSERT_EQUAL_HEX16(0x0B0Bu, m.cpu.r[REG_BP]);
    TEST_ASSERT_EQUAL_HEX16(0x0B0Cu, m.cpu.r[REG_BX]);
    TEST_ASSERT_EQUAL_HEX16(0x0D0Du, m.cpu.r[REG_DX]);
    TEST_ASSERT_EQUAL_HEX16(0x0C0Cu, m.cpu.r[REG_CX]);
    TEST_ASSERT_EQUAL_HEX16(0x0A0Au, m.cpu.r[REG_AX]);
    TEST_ASSERT_FALSE((m.cpu.flags & FLAG_IF) != 0u);              /* FLAGS from the frame */
    TEST_ASSERT_EQUAL_HEX8(0x01u, m.pic.isr);                      /* no EOI */
    TEST_ASSERT_EQUAL_HEX8(0x00u, cmos(CMOS_SHUTDOWN));
}

/* Shutdown byte 0: a CPU reset is a cold start (POST again, the BDA rebuilt). */
static void test_at_reset_cold(void)
{
    boot(0u);
    machine_poke8(&m, BIOS_BDA + 0xF0u, 0xA5u);
    for (uint32_t i = 0; i < RU_CGA_VRAM_SIZE; i++)
        test_cga_state()->vram[i] = 0u;
    machine_cpu_reset(&m);
    machine_run(&m, 50000u);
    TEST_ASSERT_TRUE(screen_contains("RP2AT-UART System Configuration")); /* the box of the new boot */
    TEST_ASSERT_EQUAL_HEX8(0x00u, rd8(BIOS_BDA + 0xF0u));
}

/* ---- keyboard, diskette ---- */

static uint16_t read_key(void)
{
    regs(0x0000u, 0u, 0u, 0u);
    call_int(0x16);
    return m.cpu.r[REG_AX];
}

static void test_at_keyboard_8042(void)
{
    boot(0u);
    TEST_ASSERT_TRUE(machine_key(&m, 0x1Eu));
    machine_run(&m, 20000u);
    TEST_ASSERT_TRUE(machine_key(&m, 0x9Eu));
    machine_run(&m, 20000u);
    TEST_ASSERT_EQUAL_HEX16(0x1E61u, read_key());                  /* 'a' */
    /* keyboard command EDh (LEDs) + data: two FAh replies through IRQ 1 -> 40:97h bit 4, no key */
    io_out(0x60u, 0xEDu);
    machine_run(&m, 20000u);
    io_out(0x60u, 0x02u);
    machine_run(&m, 20000u);
    TEST_ASSERT_EQUAL_HEX8(0x10u, (uint8_t)(rd8(BIOS_BDA + BDA_KB_LEDS) & 0x30u));
    TEST_ASSERT_EQUAL_HEX16(bda16(BDA_KB_HEAD), bda16(BDA_KB_TAIL));
}

static void test_at_int13_media_type(void)
{
    boot(DRIVE_A);
    regs(0x1800u, 0u, 0x4F12u, 0x0000u);                           /* 80 cylinders, 18 sectors */
    m.cpu.flags |= FLAG_CF;
    call_int(0x13);
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX16(0xF000u, m.cpu.sreg[SEG_ES]);
    TEST_ASSERT_EQUAL_HEX16(BIOS_OFF_DPT_1440K, m.cpu.r[REG_DI]);
    regs(0x1800u, 0u, 0x4F24u, 0x0000u);                           /* 80 cylinders, 36 sectors (2.88M) */
    m.cpu.flags |= FLAG_CF;
    call_int(0x13);
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
    TEST_ASSERT_FALSE(cf());
    TEST_ASSERT_EQUAL_HEX16(BIOS_OFF_DPT_2880K, m.cpu.r[REG_DI]);
    regs(0x1800u, 0u, 0x4F0Au, 0x0000u);                           /* 10 sectors: not supported */
    call_int(0x13);
    TEST_ASSERT_EQUAL_HEX8(0x0Cu, ah());
    TEST_ASSERT_TRUE(cf());
    regs(0x1704u, 0u, 0u, 0x0000u);
    m.cpu.flags |= FLAG_CF;
    call_int(0x13);
    TEST_ASSERT_EQUAL_HEX8(0x00u, ah());
    TEST_ASSERT_FALSE(cf());
    regs(0x1500u, 0u, 0u, 0x0000u);
    call_int(0x13);
    TEST_ASSERT_EQUAL_HEX8(0x02u, ah());                           /* with change line */
}

/* ---- protected-mode round trip from a boot floppy (as the ctest at_pm_roundtrip) ---- */

static void test_at_boot_pm_roundtrip(void)
{
    TEST_ASSERT_TRUE(sizeof pm_roundtrip <= TESTPROG_PM_SECTORS * 512u);
    memset(image_a, 0, sizeof image_a);
    memcpy(image_a, testprog_pm_loader, 512u);
    memcpy(&image_a[512], pm_roundtrip, sizeof pm_roundtrip);
    power_on(DRIVE_A);
    for (int i = 0; i < 400 && rd16(PM_ROUNDTRIP_DONE) == 0u; i++)
        machine_run(&m, 1000u);
    TEST_ASSERT_FALSE(screen_contains("LOAD ERR"));
    TEST_ASSERT_EQUAL_HEX16(1u, rd16(PM_ROUNDTRIP_DONE));
    TEST_ASSERT_EQUAL_HEX16(0x1234u, rd16(PM_ROUNDTRIP_RES_HI));
    TEST_ASSERT_EQUAL_HEX8(0x34u, ext[0]);                          /* really above 1 MB: A20 on */
    TEST_ASSERT_EQUAL_HEX16(1u, rd16(PM_ROUNDTRIP_MARK_CG));
    TEST_ASSERT_EQUAL_HEX16(1u, rd16(PM_ROUNDTRIP_MARK_INT));
    TEST_ASSERT_EQUAL_HEX16(0x0010u, rd16(PM_ROUNDTRIP_MARK_GP));
    TEST_ASSERT_EQUAL_HEX16(1u, rd16(PM_ROUNDTRIP_MARK_TASK));
    TEST_ASSERT_TRUE(screen_contains("PM OK"));
}

void run_bios_at_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_at_rom_layout);
    RUN_TEST(test_at_post_results);
    RUN_TEST(test_at_post_equipment_from_cmos);
    RUN_TEST(test_at_post_numlock_on);
    RUN_TEST(test_at_int15_88_c0);
    RUN_TEST(test_at_int15_87_block_move);
    RUN_TEST(test_at_int15_86_wait);
    RUN_TEST(test_at_int15_86_busy_and_abandoned);
    RUN_TEST(test_at_int15_83_event_wait);
    RUN_TEST(test_at_int15_89_protected_mode);
    RUN_TEST(test_at_int15_89_flushes_desc_cache);
    RUN_TEST(test_at_int1a_rtc);
    RUN_TEST(test_at_alarm_int70);
    RUN_TEST(test_at_resume_05);
    RUN_TEST(test_at_resume_0a);
    RUN_TEST(test_at_resume_09);
    RUN_TEST(test_at_reset_cold);
    RUN_TEST(test_at_keyboard_8042);
    RUN_TEST(test_at_int13_media_type);
    RUN_TEST(test_at_boot_pm_roundtrip);
    RUN_TEST(test_at_ext_memory_0_to_6_mb);
}
