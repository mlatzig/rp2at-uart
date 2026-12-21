/* test/unit/test_machine.c - the machine (rp2atu/machine.h - the AT with the CGA text card) and
 * the block device RAM backend (rp2atu/blockdev.h); no COM1/COM2/mouse/EGA tests, no speaker_attach (speaker.h is not
 * part of this project). The AT-only parts (extended memory, A20, 8042, CMOS, slave PIC, CPU
 * reset paths) are in test_machine_at.c.
 *
 * The machine tests run small 8086 programs (raw bytes below) from RAM at 0000:0100. The test ROM holds only the
 * reset jump at F000:FFF0 (JMP FAR 0000:0100; the 286 starts at FFFFF0h, the ROM alias) plus a byte pattern for the
 * memory map checks. No extended memory. */
#include <string.h>

#include "rp2atu/blockdev.h"
#include "rp2atu/cga_card.h"
#include "rp2atu/cpu_internal.h"
#include "rp2atu/machine.h"
#include "test_cga_card_helper.h"
#include "test_suites.h"
#include "unity.h"

static uint8_t ram[MACHINE_RAM_SIZE];
static uint8_t rom[MACHINE_ROM_SIZE];
static machine_t m;

#define CODE_ORG 0x0100u
#define RESULT 0x0500u   /* results of the test programs: words/bytes at 0000:0500.. */

/* Nominal CPU clock (4.77 MHz = 14.31818 MHz / 3), cycles per second. */
#define CPU_HZ 4772727u

static uint16_t rd16_ram(uint32_t a) { return (uint16_t)(ram[a] | (ram[a + 1u] << 8)); }

static void set_ivt(uint8_t vector, uint16_t off)
{
    ram[vector * 4u + 0u] = (uint8_t)off;
    ram[vector * 4u + 1u] = (uint8_t)(off >> 8);
    ram[vector * 4u + 2u] = 0u;
    ram[vector * 4u + 3u] = 0u;
}

/* Fresh machine (AT + CGA card, no extended memory) with code at 0000:0100. */
static void setup(const uint8_t *code, size_t n)
{
    memset(ram, 0, sizeof ram);
    for (uint32_t i = 0; i < sizeof rom; i++)
        rom[i] = (uint8_t)(i * 7u + 3u);
    static const uint8_t reset_jump[] = {0xEA, 0x00, 0x01, 0x00, 0x00}; /* JMP FAR 0000:0100 */
    memcpy(&rom[0xFFF0], reset_jump, sizeof reset_jump);
    if (code != NULL)
        memcpy(&ram[CODE_ORG], code, n);
    machine_config_t cfg = {0u, test_cga_card()};
    machine_mem_t mem = {ram, rom, NULL};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
}

static uint8_t bus_rd8(uint32_t a) { return m.cpu.bus.read8(m.cpu.bus.ctx, a); }
static void bus_wr8(uint32_t a, uint8_t v) { m.cpu.bus.write8(m.cpu.bus.ctx, a, v); }
static uint16_t bus_rd16(uint32_t a) { return m.cpu.bus.read16(m.cpu.bus.ctx, a); }
static void bus_wr16(uint32_t a, uint16_t v) { m.cpu.bus.write16(m.cpu.bus.ctx, a, v); }
static uint8_t io_in(uint16_t p) { return m.cpu.bus.in8(m.cpu.bus.ctx, p); }
static void io_out(uint16_t p, uint8_t v) { m.cpu.bus.out8(m.cpu.bus.ctx, p, v); }

/* ---- reset, memory map ---- */

static void test_machine_reset_vector_runs_program(void)
{
    static const uint8_t code[] = {0xB0, 0x42, 0xA2, 0x00, 0x05, 0xF4}; /* MOV AL,42h; MOV [0500h],AL; HLT */
    setup(code, sizeof code);
    TEST_ASSERT_EQUAL_HEX16(0xF000u, m.cpu.sreg[SEG_CS]); /* the 286's reset entry FFFFF0h */
    TEST_ASSERT_EQUAL_HEX16(0xFFF0u, m.cpu.ip);
    machine_run(&m, 1000u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX8(0x42u, ram[RESULT]);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.sreg[SEG_CS]);
}

static void test_machine_memory_map(void)
{
    setup(NULL, 0);
    /* RAM 00000h-9FFFFh */
    bus_wr8(0x00000u, 0x11u);
    bus_wr8(0x9FFFFu, 0x22u);
    TEST_ASSERT_EQUAL_HEX8(0x11u, ram[0]);
    TEST_ASSERT_EQUAL_HEX8(0x22u, ram[0x9FFFF]);
    TEST_ASSERT_EQUAL_HEX8(0x22u, bus_rd8(0x9FFFFu));
    /* open bus (A0000h-AFFFFh below the card, C0000h-EFFFFh above it): reads FFh, writes vanish */
    static const uint32_t open[] = {0xA0000u, 0xAFFFFu, 0xC0000u, 0xC4000u, 0xD1234u, 0xEFFFFu};
    for (size_t i = 0; i < sizeof open / sizeof open[0]; i++) {
        bus_wr8(open[i], 0x00u);
        bus_wr16(open[i], 0x0000u);
        TEST_ASSERT_EQUAL_HEX8(0xFFu, bus_rd8(open[i]));
    }
    TEST_ASSERT_EQUAL_HEX16(0xFFFFu, bus_rd16(0xA0000u));
    TEST_ASSERT_EQUAL_HEX16(0xFFFFu, bus_rd16(0xD1234u));
    /* ROM F0000h-FFFFFh, write-protected */
    TEST_ASSERT_EQUAL_HEX8(rom[0], bus_rd8(0xF0000u));
    TEST_ASSERT_EQUAL_HEX8(rom[0x8000], bus_rd8(0xF8000u));
    uint8_t before = rom[0x1234];
    bus_wr8(0xF1234u, (uint8_t)~before);
    bus_wr16(0xF1234u, 0x0000u);
    TEST_ASSERT_EQUAL_HEX8(before, rom[0x1234]);
    TEST_ASSERT_EQUAL_HEX8(before, bus_rd8(0xF1234u));
    /* 16-bit accesses inside and across regions */
    bus_wr16(0x01000u, 0xBEEFu);
    TEST_ASSERT_EQUAL_HEX8(0xEFu, ram[0x1000]);
    TEST_ASSERT_EQUAL_HEX8(0xBEu, ram[0x1001]);
    TEST_ASSERT_EQUAL_HEX16(0xBEEFu, bus_rd16(0x01000u));
    TEST_ASSERT_EQUAL_HEX16(0xFF22u, bus_rd16(0x9FFFFu)); /* RAM low byte, open bus (A0000h) high byte */
    bus_wr16(0x9FFFFu, 0x1234u);
    TEST_ASSERT_EQUAL_HEX8(0x34u, ram[0x9FFFF]);
    TEST_ASSERT_EQUAL_HEX16(0xFF00u, bus_rd16(0xBFFFFu)); /* the card's last byte (00h), then open bus */
    /* A20 on after reset: a word at FFFFFh takes its high byte from 100000h (no extended memory: open bus) */
    TEST_ASSERT_EQUAL_HEX16((uint16_t)(0xFF00u | rom[0xFFFF]), bus_rd16(0xFFFFFu));
    TEST_ASSERT_EQUAL_HEX16((uint16_t)(rom[0] << 8 | 0xFFu), bus_rd16(0xEFFFFu));
}

/* The same through the CPU: write RAM via 9000h, read it back via 8FF0h:0110h, write the ROM. */
static void test_machine_memory_map_from_cpu(void)
{
    static const uint8_t code[] = {
        0xB8, 0x00, 0x90, 0x8E, 0xC0,             /* MOV AX,9000h; MOV ES,AX */
        0x26, 0xC6, 0x06, 0x10, 0x00, 0x5A,       /* MOV BYTE ES:[0010h],5Ah */
        0xB8, 0xF0, 0x8F, 0x8E, 0xD8,             /* MOV AX,8FF0h; MOV DS,AX */
        0xA0, 0x10, 0x01,                         /* MOV AL,[0110h] (= 90010h) */
        0xB9, 0x00, 0xF0, 0x8E, 0xC1,             /* MOV CX,F000h; MOV ES,CX */
        0x26, 0xA2, 0x00, 0x00,                   /* MOV ES:[0000h],AL (ROM: ignored) */
        0x26, 0x8A, 0x26, 0x00, 0x00,             /* MOV AH,ES:[0000h] */
        0x31, 0xDB, 0x8E, 0xDB,                   /* XOR BX,BX; MOV DS,BX */
        0xA3, 0x00, 0x05,                         /* MOV [0500h],AX */
        0xF4,                                     /* HLT */
    };
    setup(code, sizeof code);
    machine_run(&m, 2000u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX8(0x5Au, ram[0x90010]);
    TEST_ASSERT_EQUAL_HEX8(0x5Au, ram[RESULT]);
    TEST_ASSERT_EQUAL_HEX8(rom[0], ram[RESULT + 1u]);
}

/* ---- code window ---- */

static void test_machine_fetch_window_regions(void)
{
    setup(NULL, 0);
    const uint8_t *(*fw)(void *, uint32_t, uint32_t *) = m.cpu.bus.fetch_window;
    void *ctx = m.cpu.bus.ctx;
    TEST_ASSERT_NOT_NULL(fw);
    uint32_t avail = 0;
    TEST_ASSERT_EQUAL_PTR(&ram[0x100], fw(ctx, 0x100u, &avail));
    TEST_ASSERT_EQUAL_UINT32(MACHINE_RAM_SIZE - 0x100u, avail);
    TEST_ASSERT_EQUAL_PTR(&ram[0x9FFFF], fw(ctx, 0x9FFFFu, &avail));
    TEST_ASSERT_EQUAL_UINT32(1u, avail);
    TEST_ASSERT_EQUAL_PTR(&rom[0], fw(ctx, 0xF0000u, &avail));
    TEST_ASSERT_EQUAL_UINT32(0x10000u, avail);
    TEST_ASSERT_EQUAL_PTR(&rom[0xFFF0], fw(ctx, 0xFFFF0u, &avail));
    TEST_ASSERT_EQUAL_UINT32(0x10u, avail); /* not past FFFFFh */
    static const uint32_t open[] = {0xA0000u, 0xB7FFFu, 0xB8000u, 0xC0000u, 0xEFFFFu, 0x100000u};
    for (size_t i = 0; i < sizeof open / sizeof open[0]; i++) {
        avail = 123u;
        const uint8_t *p = fw(ctx, open[i], &avail);
        TEST_ASSERT_TRUE(p == NULL || avail == 0u);
    }

    /* window_gen: bumped by machine_invalidate_windows and machine_reset */
    TEST_ASSERT_EQUAL_PTR(&m.window_gen, m.cpu.bus.window_gen);
    uint32_t g = m.window_gen;
    machine_invalidate_windows(&m);
    TEST_ASSERT_NOT_EQUAL(g, m.window_gen);
    g = m.window_gen;
    machine_reset(&m);
    TEST_ASSERT_NOT_EQUAL(g, m.window_gen);
}

/* Self-modifying code: a loop rewrites the immediate of an instruction it already executed (the window is held
 * across instructions), then an instruction rewrites the immediate of the very next one. */
static void test_machine_fetch_window_self_modifying_code(void)
{
    static const uint8_t code[] = {
        0x31, 0xDB,                         /* 0100 XOR BX,BX */
        0xB9, 0x02, 0x00,                   /* 0102 MOV CX,2 */
        0xB0, 0x11,                         /* 0105 MOV AL,11h (imm at 0106h) */
        0x88, 0x87, 0x00, 0x05,             /* 0107 MOV [BX+0500h],AL */
        0x43,                               /* 010B INC BX */
        0xC6, 0x06, 0x06, 0x01, 0x22,       /* 010C MOV BYTE [0106h],22h */
        0xE2, 0xF2,                         /* 0111 LOOP 0105 */
        0xC6, 0x06, 0x19, 0x01, 0x33,       /* 0113 MOV BYTE [0119h],33h */
        0xB0, 0x00,                         /* 0118 MOV AL,0 (imm at 0119h) */
        0xA2, 0x02, 0x05,                   /* 011A MOV [0502h],AL */
        0xF4,                               /* 011D HLT */
    };
    setup(code, sizeof code);
    machine_run(&m, 2000u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX8(0x11u, ram[RESULT + 0u]);
    TEST_ASSERT_EQUAL_HEX8(0x22u, ram[RESULT + 1u]);
    TEST_ASSERT_EQUAL_HEX8(0x33u, ram[RESULT + 2u]);
}

/* A write that bypasses the CPU (BIOS module, disk transfer, test) into running code is seen as well. */
static void test_machine_fetch_window_sees_external_writes(void)
{
    static const uint8_t code[] = {
        0xB0, 0x00,             /* 0100 MOV AL,0 (imm at 0101h) */
        0xA2, 0x00, 0x05,       /* 0102 MOV [0500h],AL */
        0xEB, 0xF9,             /* 0105 JMP 0100 */
    };
    setup(code, sizeof code);
    machine_run(&m, 1000u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, ram[RESULT]);
    ram[CODE_ORG + 1u] = 0x55u;
    machine_run(&m, 1000u);
    TEST_ASSERT_EQUAL_HEX8(0x55u, ram[RESULT]);
    /* also through the machine's dispatch (BIOS-style access) */
    machine_poke8(&m, CODE_ORG + 1u, 0x66u);
    machine_run(&m, 1000u);
    TEST_ASSERT_EQUAL_HEX8(0x66u, ram[RESULT]);
}

/* ---- ports ---- */

static int hook_calls;
static void *hook_ctx_seen;
static machine_t *hook_m_seen;
static uint64_t hook_cycles;
static void bios_hook(void *ctx, machine_t *mm)
{
    hook_calls++;
    hook_ctx_seen = ctx;
    hook_m_seen = mm;
    hook_cycles = machine_cycles(mm);
    mm->cpu.r[REG_BX] = 0x4321u; /* like a BIOS function returning a value in a register */
}

static void test_machine_port_dispatch(void)
{
    setup(NULL, 0);
    /* PIC */
    TEST_ASSERT_EQUAL_HEX8(0xFFu, io_in(0x21u));
    io_out(0x21u, 0xA5u);
    TEST_ASSERT_EQUAL_HEX8(0xA5u, io_in(0x21u));
    TEST_ASSERT_EQUAL_HEX8(0xA5u, m.pic.imr);
    /* PIT: channel 2, mode 2, lo/hi */
    io_out(0x43u, 0xB4u);
    io_out(0x42u, 0x34u);
    io_out(0x42u, 0x12u);
    TEST_ASSERT_EQUAL_UINT32(0x1234u, m.pit.ch[2].reload);
    TEST_ASSERT_EQUAL_UINT8(2u, m.pit.ch[2].mode);
    /* 61h: bits 0-3 read back (the rest: test_machine_at.c test_at_port61); 8042 status; no PPI at 62h/63h */
    io_out(0x61u, 0x4Au);
    TEST_ASSERT_EQUAL_HEX8(0x0Au, io_in(0x61u) & 0xCFu);
    TEST_ASSERT_EQUAL_HEX8(0x14u, io_in(0x64u));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, io_in(0x62u));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, io_in(0x63u));
    /* video card (CRTC at 3D4h/3D5h) */
    io_out(0x3D4u, 0x0Eu);
    io_out(0x3D5u, 0x12u);
    TEST_ASSERT_EQUAL_HEX8(0x12u, io_in(0x3D5u));
    TEST_ASSERT_EQUAL_HEX8(0x12u, cga_crtc_reg(&test_cga_state()->crtc, 0x0Eu));
    /* unknown ports (no COM ports in rp2at-uart: 2F8h and 3F8h read FFh too) */
    static const uint16_t unknown[] = {0x10u, 0x22u, 0x3Fu, 0x44u, 0x65u, 0x90u, 0x200u, 0x2F8u, 0x300u, 0x378u,
                                       0x3AFu, 0x3E0u, 0x3F0u, 0x3F7u, 0x3F8u, 0x3FFu, 0xFFFFu};
    for (size_t i = 0; i < sizeof unknown / sizeof unknown[0]; i++) {
        io_out(unknown[i], 0x00u);
        TEST_ASSERT_EQUAL_HEX8(0xFFu, io_in(unknown[i]));
    }
    /* 16-bit port accesses: two byte accesses */
    TEST_ASSERT_EQUAL_HEX16(0xFFA5u, m.cpu.bus.in16(m.cpu.bus.ctx, 0x21u));
    m.cpu.bus.out16(m.cpu.bus.ctx, 0x3D4u, 0x340Fu); /* R15 = 34h, the BIOS cursor idiom */
    TEST_ASSERT_EQUAL_HEX8(0x34u, cga_crtc_reg(&test_cga_state()->crtc, 15u));
}

/* The DMA stub (page registers 81h-8Fh: test_machine_at.c test_at_dma_page_registers). */
static void test_machine_dma_stub(void)
{
    setup(NULL, 0);
    static const uint16_t zero[] = {0x02u, 0x07u, 0x08u, 0x0Fu, 0x80u};
    for (size_t i = 0; i < sizeof zero / sizeof zero[0]; i++) {
        io_out(zero[i], 0x5Au);
        TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(zero[i]));
    }
    /* channel 0 address/count: a running refresh, the value changes from read to read */
    uint8_t a0 = io_in(0x00u);
    uint8_t a1 = io_in(0x00u);
    TEST_ASSERT_NOT_EQUAL(a0, a1);
    uint8_t c0 = io_in(0x01u);
    uint8_t c1 = io_in(0x01u);
    TEST_ASSERT_NOT_EQUAL(c0, c1);
    TEST_ASSERT_FALSE(m.cpu.nmi_pending);
}

static void test_machine_bios_port(void)
{
    setup(NULL, 0);
    hook_calls = 0;
    io_out(MACHINE_BIOS_PORT, 0x13u); /* no hook: ignored */
    TEST_ASSERT_EQUAL_INT(0, hook_calls);
    int token = 7;
    machine_set_bios(&m, bios_hook, &token);
    io_out(MACHINE_BIOS_PORT, 0x13u);
    TEST_ASSERT_EQUAL_INT(1, hook_calls);
    TEST_ASSERT_EQUAL_PTR(&token, hook_ctx_seen);
    TEST_ASSERT_EQUAL_PTR(&m, hook_m_seen);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, io_in(MACHINE_BIOS_PORT));
    TEST_ASSERT_EQUAL_INT(1, hook_calls);
    io_out(0xEFu, 0x00u); /* neighbours do nothing */
    io_out(0xEDu, 0x00u);
    TEST_ASSERT_EQUAL_INT(1, hook_calls);
}

/* OUT EEh from a program: the hook runs mid-slice and sees the exact cycle count (devices synced first). */
static void test_machine_bios_hook_sees_exact_time(void)
{
    static const uint8_t code[] = {
        0xB9, 0x14, 0x00,   /* MOV CX,20 */
        0xE2, 0xFE,         /* LOOP $ */
        0xE6, 0xEE,         /* OUT EEh,AL */
        0x89, 0x1E, 0x00, 0x05, /* MOV [0500h],BX */
        0xF4,               /* HLT */
    };
    setup(code, sizeof code);
    hook_calls = 0;
    machine_set_bios(&m, bios_hook, NULL);
    uint32_t ran = machine_run(&m, 900u); /* one slice: the PIT is idle, so the slice is the whole budget */
    TEST_ASSERT_EQUAL_INT(1, hook_calls);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(0x4321u, rd16_ram(RESULT));
    /* exactly the cycles before the OUT: reset far jump + MOV CX + 20 LOOPs - inside the slice, not its end */
    uint32_t expect = cpu_cycles_lookup(0xEA, false) + cpu_cycles_lookup(0xB9, false) +
                      20u * cpu_cycles_lookup(0xE2, false);
    TEST_ASSERT_EQUAL_UINT64(expect, hook_cycles);
    TEST_ASSERT_TRUE(hook_cycles < ran);
    TEST_ASSERT_EQUAL_UINT64(ran, machine_cycles(&m));
}

/* PIT channel 2: gate from 61h bit 0, output on 61h bit 5. */
static void test_machine_pit_gate2_and_out2(void)
{
    static const uint8_t code[] = {0xEB, 0xFE}; /* JMP $ */
    setup(code, sizeof code);
    io_out(0x61u, 0x00u);
    TEST_ASSERT_FALSE(m.pit.ch[2].gate);
    io_out(0x43u, 0xB0u); /* channel 2, mode 0, lo/hi */
    io_out(0x42u, 0x0Au);
    io_out(0x42u, 0x00u);
    machine_run(&m, 400u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x61u) & 0x20u); /* gate low: still counting from 10, OUT low */
    io_out(0x61u, 0x01u);
    TEST_ASSERT_TRUE(m.pit.ch[2].gate);
    machine_run(&m, 100u); /* 25 PIT ticks > 11 */
    TEST_ASSERT_EQUAL_HEX8(0x20u, io_in(0x61u) & 0x20u);
}

static void test_machine_reset_resets_devices(void)
{
    static const uint8_t code[] = {0xEB, 0xFE};
    setup(code, sizeof code);
    machine_run(&m, 500u);
    io_out(0x21u, 0x00u);
    io_out(0x61u, 0x4Bu);
    io_out(0x3D8u, 0x29u);
    io_out(0x43u, 0x36u);
    uint64_t t = machine_cycles(&m);
    blockdev_t bd;
    blockdev_ram_t st;
    static uint8_t img[512];
    blockdev_ram_init(&bd, &st, img, sizeof img);
    machine_attach_drive(&m, 0, &bd);
    machine_set_bios(&m, bios_hook, NULL);
    machine_reset(&m);
    TEST_ASSERT_EQUAL_HEX16(0xF000u, m.cpu.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX16(0xFFF0u, m.cpu.ip);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, io_in(0x21u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x61u) & 0x0Fu);
    TEST_ASSERT_FALSE(m.pit.ch[2].gate);
    TEST_ASSERT_EQUAL_HEX8(0x00u, cga_mode(&test_cga_state()->crtc));
    TEST_ASSERT_EQUAL_UINT8(0u, m.pit.ch[0].mode); /* was mode 3 */
    TEST_ASSERT_EQUAL_UINT64(t, machine_cycles(&m));
    TEST_ASSERT_NOT_NULL(machine_drive(&m, 0));
    hook_calls = 0;
    io_out(MACHINE_BIOS_PORT, 0u);
    TEST_ASSERT_EQUAL_INT(1, hook_calls);
}

static void test_machine_run_budget_and_idle_halt(void)
{
    static const uint8_t code[] = {0xFA, 0xF4}; /* CLI; HLT */
    setup(code, sizeof code);
    TEST_ASSERT_EQUAL_UINT32(0u, machine_run(&m, 0u));
    TEST_ASSERT_EQUAL_UINT64(0u, machine_cycles(&m));
    uint32_t ran = machine_run(&m, 100000u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_TRUE(ran >= 100000u);
    TEST_ASSERT_TRUE(ran < 100000u + 200u);
    TEST_ASSERT_EQUAL_UINT64(ran, machine_cycles(&m));
    /* halted time still advances the devices */
    io_out(0x43u, 0xB0u); /* PIT channel 2 counting (mode 0, gate on) */
    io_out(0x42u, 0x00u);
    io_out(0x42u, 0x10u);
    io_out(0x61u, 0x01u);
    machine_run(&m, 100u); /* let the count load */
    uint64_t t = machine_device_time(&m);
    uint32_t ce = m.pit.ch[2].ce;
    machine_run(&m, 1000u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_TRUE(machine_device_time(&m) >= t + 1000u);
    TEST_ASSERT_NOT_EQUAL(ce, m.pit.ch[2].ce);
}

static void test_machine_drives(void)
{
    setup(NULL, 0);
    TEST_ASSERT_NULL(machine_drive(&m, 0));
    TEST_ASSERT_NULL(machine_drive(&m, 1));
    TEST_ASSERT_NULL(machine_drive(&m, 2));
    static uint8_t img[2048];
    blockdev_ram_t st;
    blockdev_t bd;
    blockdev_ram_init(&bd, &st, img, sizeof img);
    machine_attach_drive(&m, 1, &bd);
    machine_attach_drive(&m, MACHINE_DRIVES, &bd); /* ignored */
    TEST_ASSERT_NULL(machine_drive(&m, 0));
    const blockdev_t *d = machine_drive(&m, 1);
    TEST_ASSERT_NOT_NULL(d);
    TEST_ASSERT_EQUAL_PTR(&st, d->ctx);
    TEST_ASSERT_TRUE(d->read == bd.read);
    machine_attach_drive(&m, 1, NULL);
    TEST_ASSERT_NULL(machine_drive(&m, 1));
}

/* ---- interrupts ---- */

/* Master PIC init (single mode, the slave left alone: ICW1 13h, ICW2 08h, ICW4 09h), then OCW1 = imr; SS:SP =
 * 0000:7C00. */
#define PIC_INIT(imr)                                                                                    \
    0xBC, 0x00, 0x7C, 0xB0, 0x13, 0xE6, 0x20, 0xB0, 0x08, 0xE6, 0x21, 0xB0, 0x09, 0xE6, 0x21, 0xB0, (imr), \
        0xE6, 0x21

/* INT 08h handler at 0000:0200: INC WORD [0500h]; EOI; IRET. */
static void install_timer_handler(void)
{
    static const uint8_t h[] = {0xFF, 0x06, 0x00, 0x05, 0xB0, 0x20, 0xE6, 0x20, 0xCF};
    memcpy(&ram[0x0200], h, sizeof h);
    set_ivt(0x08u, 0x0200u);
}

/* Timer IRQ: PIT channel 0, mode 3, divisor d; the IRQ0 handler counts. Returns the count after `cycles`. */
static uint16_t timer_count(uint16_t d, bool use_hlt, uint32_t cycles)
{
    const uint8_t code[] = {
        PIC_INIT(0xFE),
        0xB0, 0x36, 0xE6, 0x43,                                 /* channel 0, lo/hi, mode 3, binary */
        0xB0, (uint8_t)d, 0xE6, 0x40, 0xB0, (uint8_t)(d >> 8), 0xE6, 0x40,
        0xFB,                                                   /* STI */
        use_hlt ? 0xF4 : 0x90, 0xEB, 0xFD,                      /* HLT (or NOP); JMP back */
    };
    setup(code, sizeof code);
    install_timer_handler();
    uint32_t done = 0;
    while (done < cycles) {
        uint32_t step = cycles - done < 1000000u ? cycles - done : 1000000u;
        done += machine_run(&m, step);
    }
    TEST_ASSERT_TRUE(machine_cycles(&m) >= cycles);
    return rd16_ram(RESULT);
}

/* Expected count: the control word itself raises OUT0 (low after reset -> high in mode 3) = one edge, then one
 * rising edge per period of d PIT ticks (65536 for d = 0) - 18.2065 Hz at the BIOS divisor. */
static uint32_t expected_ticks(uint16_t d, uint32_t cycles)
{
    uint32_t period = d == 0u ? 65536u : d;
    return 1u + (cycles / 4u) / period;
}

static void test_machine_timer_irq_bios_rate_hlt(void)
{
    uint32_t cycles = 5u * CPU_HZ; /* 5 s: 91.03 periods of 18.2065 Hz */
    uint16_t n = timer_count(0u, true, cycles);
    TEST_ASSERT_EQUAL_UINT32(92u, expected_ticks(0u, cycles));
    TEST_ASSERT_UINT_WITHIN(1u, expected_ticks(0u, cycles), n);
}

static void test_machine_timer_irq_bios_rate_busy(void)
{
    uint32_t cycles = 5u * CPU_HZ;
    uint16_t n = timer_count(0u, false, cycles);
    TEST_ASSERT_UINT_WITHIN(1u, expected_ticks(0u, cycles), n);
}

static void test_machine_timer_irq_1khz(void)
{
    uint16_t n = timer_count(1193u, true, CPU_HZ);
    TEST_ASSERT_EQUAL_UINT16(1001u, n); /* 1193181 / 1193 = 1000.15 periods + the control word edge */
    n = timer_count(1193u, false, CPU_HZ);
    TEST_ASSERT_EQUAL_UINT16(1001u, n);
}

/* The PIT reprogrammed in the middle of a slice (the slice length was computed while channel 0 was idle): the
 * channel-0 edge that falls inside the rest of that slice must still reach the PIC, even though OUT0 is back high
 * when the slice ends (mode 2: low for one tick per period). The advance is split at every edge for this. */
static void test_machine_pit_edge_inside_slice_after_reprogramming(void)
{
    static const uint8_t code[] = {
        PIC_INIT(0xFE),
        0xB0, 0x34, 0xE6, 0x43, 0xB0, 0xC8, 0xE6, 0x40, 0xB0, 0x00, 0xE6, 0x40, /* channel 0, mode 2, divisor 200 */
        0xFB, 0xEB, 0xFE,                                                       /* STI; JMP $ (no more I/O) */
    };
    setup(code, sizeof code);
    install_timer_handler();
    /* One slice of 1000 cycles = 250 PIT ticks: the control word edge is taken right after STI (count 1); the first
     * period ends ~200 ticks after the load, inside this slice; the second one only ~400 ticks after it. */
    uint32_t ran = machine_run(&m, 1000u);
    TEST_ASSERT_TRUE(ran >= 1000u && ran < 1050u); /* one slice (+ the overshoot of its last instruction) */
    TEST_ASSERT_EQUAL_UINT16(1u, rd16_ram(RESULT));
    TEST_ASSERT_TRUE((m.pic.irr & 0x01u) != 0u); /* the in-slice edge is pending */
    machine_run(&m, 100u);
    TEST_ASSERT_EQUAL_UINT16(2u, rd16_ram(RESULT));
}

/* Keyboard: INT 09h handler at 0000:0300 as on the AT - read 60h (the 8042 needs no acknowledge), store, EOI. */
static void install_keyboard_handler(void)
{
    static const uint8_t h[] = {
        0xE4, 0x60,                 /* IN AL,60h */
        0x8B, 0x1E, 0x02, 0x05,     /* MOV BX,[0502h] */
        0x88, 0x87, 0x10, 0x05,     /* MOV [BX+0510h],AL */
        0xFF, 0x06, 0x02, 0x05,     /* INC WORD [0502h] */
        0xB0, 0x20, 0xE6, 0x20,     /* EOI */
        0xCF,                       /* IRET */
    };
    memcpy(&ram[0x0300], h, sizeof h);
    set_ivt(0x09u, 0x0300u);
}

/* Two codes queued at once: the second is in the 8042's output buffer right after the 60h read that takes the first
 * (the machine drives IRQ1 low in between, so it gets its own edge); both must arrive. */
static void test_machine_keyboard_irq1_two_keys(void)
{
    static const uint8_t code[] = {
        PIC_INIT(0xFD),
        0xFB, 0xF4, 0xEB, 0xFD,     /* STI; HLT; JMP back */
    };
    setup(code, sizeof code);
    install_keyboard_handler();
    machine_run(&m, 5000u);
    TEST_ASSERT_EQUAL_UINT16(0u, rd16_ram(0x0502u));

    TEST_ASSERT_TRUE(machine_key(&m, 0x1Eu)); /* 'A' make */
    TEST_ASSERT_TRUE(machine_key(&m, 0x9Eu)); /* 'A' break */
    machine_run(&m, 5000u);
    TEST_ASSERT_EQUAL_UINT16(2u, rd16_ram(0x0502u));
    TEST_ASSERT_EQUAL_HEX8(0x1Eu, ram[0x0510]);
    TEST_ASSERT_EQUAL_HEX8(0x9Eu, ram[0x0511]);

    /* one more, later */
    machine_run(&m, 3000u);
    TEST_ASSERT_TRUE(machine_key(&m, 0x1Cu));
    machine_run(&m, 3000u);
    TEST_ASSERT_EQUAL_UINT16(3u, rd16_ram(0x0502u));
    TEST_ASSERT_EQUAL_HEX8(0x1Cu, ram[0x0512]);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX8(0x00u, m.pic.isr); /* every IRQ1 was EOIed */
}

/* Timer and keyboard together (PIC priority + EOI from both handlers). */
static void test_machine_timer_and_keyboard(void)
{
    static const uint8_t code[] = {
        PIC_INIT(0xFC),
        0xB0, 0x36, 0xE6, 0x43, 0xB0, 0xA9, 0xE6, 0x40, 0xB0, 0x04, 0xE6, 0x40, /* divisor 04A9h = 1193 */
        0xFB, 0xF4, 0xEB, 0xFD,
    };
    setup(code, sizeof code);
    install_timer_handler();
    install_keyboard_handler();
    for (int i = 0; i < 8; i++) {
        machine_run(&m, 10000u);
        TEST_ASSERT_TRUE(machine_key(&m, (uint8_t)(0x10u + i)));
    }
    machine_run(&m, 10000u);
    TEST_ASSERT_EQUAL_UINT16(8u, rd16_ram(0x0502u));
    for (int i = 0; i < 8; i++)
        TEST_ASSERT_EQUAL_HEX8(0x10u + i, ram[0x0510 + i]);
    uint16_t ticks = rd16_ram(RESULT);
    TEST_ASSERT_UINT_WITHIN(2u, expected_ticks(1193u, 90000u), ticks);
}

/* ---- CGA status timing through the CPU ---- */

/* CGA visible lines (cga.h: 912 x 262 pixel clocks, 640 x 200 visible). */
#define CGA_VISIBLE_LINES_EXPECTED 200u

/* Waits for the start and the end of vertical retrace, then counts display-enable periods
 * (3DAh bit 0 1 -> 0) until the next vertical retrace: 200 visible lines. Only works if every 3DAh read sees the
 * exact current cycle (the card advances the model to the device time per access). With pit_prefix, PIT channel 0 runs
 * (IRQ masked) at a half period of 912 CPU cycles = 3 lines, so every slice ends on an edge after a multiple of 304
 * cycles - slice-granular status would freeze the horizontal phase and hang. */
static uint16_t cga_count_lines(bool pit_prefix)
{
    const uint8_t prefix[] = {
        0xB0, 0x36, 0xE6, 0x43, 0xB0, 0xC8, 0xE6, 0x40, 0xB0, 0x01, 0xE6, 0x40, /* channel 0 mode 3 divisor 456 */
    };
    static const uint8_t body[] = {
        0xBA, 0xDA, 0x03,           /* 00 MOV DX,3DAh */
        0xEC, 0xA8, 0x08, 0x74, 0xFB, /* 03 w1: IN AL,DX; TEST AL,8; JZ w1 */
        0xEC, 0xA8, 0x08, 0x75, 0xFB, /* 08 w2: IN AL,DX; TEST AL,8; JNZ w2 */
        0x31, 0xC9,                 /* 0D XOR CX,CX */
        0xEC, 0xA8, 0x08, 0x75, 0x0C, /* 0F l: IN AL,DX; TEST AL,8; JNZ done */
        0xA8, 0x01, 0x75, 0xF7,     /* 14 TEST AL,1; JNZ l */
        0x41,                       /* 18 INC CX */
        0xEC, 0xA8, 0x01, 0x74, 0xFB, /* 19 e: IN AL,DX; TEST AL,1; JZ e */
        0xEB, 0xEF,                 /* 1E JMP l */
        0x89, 0x0E, 0x00, 0x05,     /* 20 done: MOV [0500h],CX */
        0xF4,                       /* 24 HLT */
    };
    uint8_t code[sizeof prefix + sizeof body];
    size_t n = 0;
    if (pit_prefix) {
        memcpy(code, prefix, sizeof prefix);
        n = sizeof prefix;
    }
    memcpy(&code[n], body, sizeof body);
    n += sizeof body;
    setup(code, n);
    ram[RESULT] = 0xEEu;
    machine_run(&m, 300000u); /* up to ~2 frames of waiting + 1 frame of counting (79648 cycles per frame) */
    TEST_ASSERT_TRUE(m.cpu.halted);
    return rd16_ram(RESULT);
}

static void test_machine_cga_status_synced_on_io(void)
{
    TEST_ASSERT_EQUAL_UINT16(CGA_VISIBLE_LINES_EXPECTED, cga_count_lines(false));
}

static void test_machine_cga_status_synced_with_line_multiple_slices(void)
{
    TEST_ASSERT_EQUAL_UINT16(CGA_VISIBLE_LINES_EXPECTED, cga_count_lines(true));
}

/* PIT latch read from a program: two latched reads in a row differ by the elapsed PIT ticks, not by 0 (which a
 * slice-granular sync would give). */
static void test_machine_pit_latch_synced_on_io(void)
{
    static const uint8_t code[] = {
        0xB0, 0x34, 0xE6, 0x43, 0xB0, 0x00, 0xE6, 0x40, 0xE6, 0x40, /* channel 0 mode 2, divisor 0 (65536) */
        0xB9, 0x05, 0x00, 0xE2, 0xFE,                               /* MOV CX,5; LOOP $ (let it load) */
        0xB0, 0x00, 0xE6, 0x43, 0xE4, 0x40, 0x88, 0xC4, 0xE4, 0x40, /* latch; IN AL,40h; MOV AH,AL; IN AL,40h */
        0xA3, 0x00, 0x05,                                           /* MOV [0500h],AX (lo/hi swapped) */
        0xB9, 0x0A, 0x00, 0xE2, 0xFE,                               /* MOV CX,10; LOOP $ */
        0xB0, 0x00, 0xE6, 0x43, 0xE4, 0x40, 0x88, 0xC4, 0xE4, 0x40,
        0xA3, 0x02, 0x05,
        0xF4,
    };
    setup(code, sizeof code);
    machine_run(&m, 900u); /* a single slice (no edge within ~65536 ticks) */
    TEST_ASSERT_TRUE(m.cpu.halted);
    uint16_t w0 = rd16_ram(RESULT), w1 = rd16_ram(RESULT + 2u);
    uint16_t v0 = (uint16_t)((w0 << 8) | (w0 >> 8)), v1 = (uint16_t)((w1 << 8) | (w1 >> 8));
    TEST_ASSERT_TRUE(v0 > v1);
    /* between the two latch commands: OUT 43h, IN, MOV AH,AL, IN, MOV [],AX, MOV CX, 10 LOOPs, MOV AL */
    uint32_t dt = cpu_cycles_lookup(0xE6, false) + 2u * cpu_cycles_lookup(0xE4, false) +
                  cpu_cycles_lookup(0x88, false) + cpu_cycles_lookup(0xA3, false) + cpu_cycles_lookup(0xB9, false) +
                  10u * cpu_cycles_lookup(0xE2, false) + cpu_cycles_lookup(0xB0, false);
    TEST_ASSERT_TRUE(dt / 4u >= 10u);
    TEST_ASSERT_UINT_WITHIN(1u, dt / 4u, (unsigned)(v0 - v1));
}

/* ---- the CGA text card as the video card (machine.h "Video card", cga_card.h) ---- */

/* membus over the RAM array (machine_init_bus with the card) */
static uint8_t tb_rd8(void *ctx, uint32_t a)
{
    (void)ctx;
    return a < MACHINE_RAM_SIZE ? ram[a] : 0xEEu; /* the machine never passes anything else */
}
static void tb_wr8(void *ctx, uint32_t a, uint8_t v)
{
    (void)ctx;
    if (a < MACHINE_RAM_SIZE)
        ram[a] = v;
}
static uint16_t tb_rd16(void *ctx, uint32_t a) { return (uint16_t)(tb_rd8(ctx, a) | tb_rd8(ctx, a + 1u) << 8); }
static void tb_wr16(void *ctx, uint32_t a, uint16_t v)
{
    tb_wr8(ctx, a, (uint8_t)v);
    tb_wr8(ctx, a + 1u, (uint8_t)(v >> 8));
}

/* As setup (arrays), or over the bus above. */
static void setup_card(const uint8_t *code, size_t n, bool on_bus)
{
    setup(code, n); /* fills ram/rom; the machine is built again below */
    if (on_bus) {
        machine_config_t cfg = {0u, test_cga_card()};
        machine_membus_t bus = {tb_rd8, tb_wr8, tb_rd16, tb_wr16, NULL, NULL, NULL, NULL};
        TEST_ASSERT_TRUE(machine_init_bus(&m, &cfg, &bus, rom));
    }
}

/* The card is required; one without hooks is refused. */
static void test_machine_cga_config(void)
{
    setup(NULL, 0);
    const machine_video_t *card = m.video;
    TEST_ASSERT_NOT_NULL(card);
    machine_mem_t mem = {ram, rom, NULL};
    machine_config_t no_card = {0u, NULL};
    TEST_ASSERT_FALSE(machine_init(&m, &no_card, &mem));
    machine_video_t raw;
    memset(&raw, 0, sizeof raw); /* no hooks */
    machine_config_t unprepared = {0u, &raw};
    TEST_ASSERT_FALSE(machine_init(&m, &unprepared, &mem));
    TEST_ASSERT_EQUAL_PTR(card, m.video); /* refused: the machine is untouched */
    setup_card(NULL, 0, false);
    TEST_ASSERT_EQUAL_PTR(m.config.video, m.video);
    TEST_ASSERT_EQUAL_HEX8(0x00u, cga_mode(&test_cga_state()->crtc)); /* power-on after machine_reset */
}

static void test_machine_cga_memory_window(void)
{
    setup_card(NULL, 0, false);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, bus_rd8(0xAFFFFu)); /* below the card: open bus */
    bus_wr8(0xB8010u, 0x5Au);
    TEST_ASSERT_EQUAL_HEX8(0x5Au, test_cga_text(0x10u));
    TEST_ASSERT_EQUAL_HEX8(0x5Au, bus_rd8(0xB8010u));
    TEST_ASSERT_EQUAL_HEX8(0x5Au, bus_rd8(0xBC010u)); /* mirror at BC000h */
    bus_wr8(0xBFFFFu, 0x77u);
    TEST_ASSERT_EQUAL_HEX8(0x77u, test_cga_text(0x3FFFu));
    /* the MDA window shows the first 4 KB, mirrored */
    TEST_ASSERT_EQUAL_HEX8(0x5Au, bus_rd8(0xB0010u));
    bus_wr8(0xB1020u, 0x33u);
    TEST_ASSERT_EQUAL_HEX8(0x33u, test_cga_text(0x20u));
    TEST_ASSERT_EQUAL_HEX8(0x33u, bus_rd8(0xB8020u));
    /* open bus above the card, writes vanish */
    bus_wr8(0xC0000u, 0x11u);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, bus_rd8(0xC0000u));
    /* a word across the RAM/open bus boundary and across the card's end: two byte accesses */
    bus_wr16(0x9FFFFu, 0xAB12u);
    TEST_ASSERT_EQUAL_HEX8(0x12u, ram[0x9FFFF]);
    TEST_ASSERT_EQUAL_HEX16(0xFF12u, bus_rd16(0x9FFFFu));
    bus_wr16(0xBFFFFu, 0xCD34u);
    TEST_ASSERT_EQUAL_HEX8(0x34u, test_cga_text(0x3FFFu));
    TEST_ASSERT_EQUAL_HEX16(0xFF34u, bus_rd16(0xBFFFFu));
    /* a word inside the card is one logical access: low byte first */
    bus_wr16(0xB8100u, 0x4142u);
    TEST_ASSERT_EQUAL_HEX8(0x42u, test_cga_text(0x100u));
    TEST_ASSERT_EQUAL_HEX8(0x41u, test_cga_text(0x101u));
    TEST_ASSERT_EQUAL_HEX16(0x4142u, bus_rd16(0xB8100u));
    /* no code window into the card; RAM and ROM keep theirs */
    uint32_t avail = 99u;
    TEST_ASSERT_NULL(m.cpu.bus.fetch_window(&m, 0xB8000u, &avail));
    TEST_ASSERT_EQUAL_UINT32(0u, avail);
    avail = 99u;
    TEST_ASSERT_NULL(m.cpu.bus.fetch_window(&m, 0xB0000u, &avail));
    TEST_ASSERT_EQUAL_UINT32(0u, avail);
    TEST_ASSERT_EQUAL_PTR(&ram[0x9FFFF], m.cpu.bus.fetch_window(&m, 0x9FFFFu, &avail));
    TEST_ASSERT_EQUAL_UINT32(1u, avail);
    TEST_ASSERT_EQUAL_PTR(&rom[0], m.cpu.bus.fetch_window(&m, 0xF0000u, &avail));
    /* the rest of the memory map as before */
    bus_wr8(0x500u, 0x99u);
    TEST_ASSERT_EQUAL_HEX8(0x99u, ram[0x500]);
    TEST_ASSERT_EQUAL_HEX8(rom[0x1234], bus_rd8(0xF1234u));
}

static void test_machine_cga_peek_poke_copy(void)
{
    setup_card(NULL, 0, false);
    uint32_t w = test_cga_state()->writes;
    machine_poke8(&m, 0xB8001u, 0xC3u);
    TEST_ASSERT_EQUAL_HEX8(0xC3u, test_cga_text(1u));
    TEST_ASSERT_EQUAL_HEX8(0xC3u, machine_peek8(&m, 0xB8001u));
    machine_poke16(&m, 0xB8100u, 0x1234u);
    TEST_ASSERT_EQUAL_HEX16(0x1234u, machine_peek16(&m, 0xB8100u));
    static const uint8_t text[4] = {1, 2, 3, 4};
    machine_copy_in(&m, 0xB8200u, text, sizeof text);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(text, &test_cga_state()->vram[0x200], sizeof text);
    uint8_t back[4];
    machine_copy_out(&m, 0xB8200u, back, sizeof back);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(text, back, sizeof back);
    TEST_ASSERT_EQUAL_UINT32(w + 1u + 2u + 4u, test_cga_state()->writes); /* every VRAM write counts */
    machine_poke8(&m, 0x600u, 0x42u); /* RAM untouched by the card */
    TEST_ASSERT_EQUAL_HEX8(0x42u, ram[0x600]);
    TEST_ASSERT_EQUAL_UINT32(w + 7u, test_cga_state()->writes);
}

static void test_machine_cga_ports(void)
{
    setup_card(NULL, 0, false);
    io_out(0x3D4u, 0x0Cu);
    io_out(0x3D5u, 0x12u);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, io_in(0x3D4u));
    io_out(0x3D4u, 0x0Eu);
    io_out(0x3D5u, 0x12u);
    TEST_ASSERT_EQUAL_HEX8(0x12u, io_in(0x3D5u));
    TEST_ASSERT_EQUAL_HEX8(0x12u, cga_crtc_reg(&test_cga_state()->crtc, 0x0Eu));
    io_out(0x3D8u, 0x29u);
    io_out(0x3D9u, 0x30u);
    TEST_ASSERT_EQUAL_HEX8(0x29u, cga_mode(&test_cga_state()->crtc));
    TEST_ASSERT_EQUAL_HEX8(0x30u, cga_color(&test_cga_state()->crtc));
    /* a 16-bit OUT is index + data */
    m.cpu.bus.out16(&m, 0x3D4u, 0x340Fu);
    TEST_ASSERT_EQUAL_HEX8(0x34u, cga_crtc_reg(&test_cga_state()->crtc, 15u));
    /* everything else still reaches the machine */
    io_out(0x21u, 0xA5u);
    TEST_ASSERT_EQUAL_HEX8(0xA5u, io_in(0x21u));
    /* machine_reset: the card at power-on, its memory kept */
    test_cga_state()->vram[5] = 0x66u;
    machine_reset(&m);
    TEST_ASSERT_EQUAL_HEX8(0x00u, cga_mode(&test_cga_state()->crtc));
    TEST_ASSERT_EQUAL_HEX8(0x00u, cga_crtc_reg(&test_cga_state()->crtc, 0x0Eu));
    TEST_ASSERT_EQUAL_HEX8(0x66u, test_cga_text(5u));
}

/* A program writes through the CPU (MOV to B800h, REP STOSW); the machine over a bus gets the same routing. */
static void test_machine_cga_cpu_and_bus(void)
{
    static const uint8_t code[] = {
        0xB8, 0x00, 0xB8, 0x8E, 0xC0,             /* MOV AX,B800h; MOV ES,AX */
        0x31, 0xFF, 0xB8, 0x41, 0x1F, 0xB9, 0x10, 0x00, /* XOR DI,DI; MOV AX,1F41h; MOV CX,16 */
        0xFC, 0xF3, 0xAB,                         /* CLD; REP STOSW */
        0xF4,
    };
    for (int variant = 0; variant < 2; variant++) {
        setup_card(code, sizeof code, variant == 1);
        machine_run(&m, 5000u);
        TEST_ASSERT_TRUE(m.cpu.halted);
        for (unsigned i = 0; i < 16u; i++) {
            TEST_ASSERT_EQUAL_HEX8(0x41u, test_cga_text(2u * i));
            TEST_ASSERT_EQUAL_HEX8(0x1Fu, test_cga_text(2u * i + 1u));
        }
        TEST_ASSERT_EQUAL_HEX8(0x00u, test_cga_text(32u));
    }
}

/* ---- blockdev RAM backend ---- */

static void test_blockdev_ram_read_write(void)
{
    static uint8_t img[4u * BLOCKDEV_SECTOR_SIZE];
    for (uint32_t i = 0; i < sizeof img; i++)
        img[i] = (uint8_t)(i / BLOCKDEV_SECTOR_SIZE + 1u);
    blockdev_ram_t st;
    blockdev_t bd;
    blockdev_ram_init(&bd, &st, img, sizeof img);
    TEST_ASSERT_EQUAL_PTR(&st, bd.ctx);
    uint8_t buf[2u * BLOCKDEV_SECTOR_SIZE];
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, bd.read(bd.ctx, 1u, 2u, buf));
    TEST_ASSERT_EQUAL_HEX8(2u, buf[0]);
    TEST_ASSERT_EQUAL_HEX8(3u, buf[sizeof buf - 1u]);
    memset(buf, 0xC3, sizeof buf);
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, bd.write(bd.ctx, 3u, 1u, buf));
    TEST_ASSERT_EQUAL_HEX8(0xC3u, img[3u * BLOCKDEV_SECTOR_SIZE]);
    TEST_ASSERT_EQUAL_HEX8(3u, img[3u * BLOCKDEV_SECTOR_SIZE - 1u]);
    /* range errors: nothing transferred */
    memset(buf, 0x00, sizeof buf);
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_SECTOR_NOT_FOUND, bd.read(bd.ctx, 3u, 2u, buf));
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_SECTOR_NOT_FOUND, bd.read(bd.ctx, 4u, 1u, buf));
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_SECTOR_NOT_FOUND, bd.read(bd.ctx, 0xFFFFFFFFu, 2u, buf));
    TEST_ASSERT_EQUAL_HEX8(0x00u, buf[0]);
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_SECTOR_NOT_FOUND, bd.write(bd.ctx, 4u, 1u, buf));
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, bd.read(bd.ctx, 0u, 0u, buf));
    /* write protection */
    st.write_protected = true;
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_WRITE_PROTECTED, bd.write(bd.ctx, 0u, 1u, buf));
    TEST_ASSERT_EQUAL_HEX8(1u, img[0]);
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_OK, bd.read(bd.ctx, 0u, 1u, buf));
    /* change line: set once after init */
    TEST_ASSERT_TRUE(bd.take_changed(bd.ctx));
    TEST_ASSERT_FALSE(bd.take_changed(bd.ctx));
    st.changed = true;
    TEST_ASSERT_TRUE(bd.take_changed(bd.ctx));
    /* no medium */
    st.image = NULL;
    TEST_ASSERT_EQUAL_INT(BLOCKDEV_ERR_NO_MEDIA, bd.read(bd.ctx, 0u, 1u, buf));
}

static void test_blockdev_floppy_geometry(void)
{
    static const struct {
        uint32_t size;
        uint16_t cyl;
        uint8_t heads, spt;
    } fmt[] = {
        {163840u, 40u, 1u, 8u},  {184320u, 40u, 1u, 9u},  {327680u, 40u, 2u, 8u},   {368640u, 40u, 2u, 9u},
        {737280u, 80u, 2u, 9u},  {1228800u, 80u, 2u, 15u}, {1474560u, 80u, 2u, 18u}, {2949120u, 80u, 2u, 36u},
    };
    for (size_t i = 0; i < sizeof fmt / sizeof fmt[0]; i++) {
        uint16_t cyl = 0;
        uint8_t heads = 0, spt = 0;
        TEST_ASSERT_TRUE(blockdev_floppy_geometry(fmt[i].size, &cyl, &heads, &spt));
        TEST_ASSERT_EQUAL_UINT16(fmt[i].cyl, cyl);
        TEST_ASSERT_EQUAL_UINT8(fmt[i].heads, heads);
        TEST_ASSERT_EQUAL_UINT8(fmt[i].spt, spt);
    }
    uint16_t cyl = 7;
    uint8_t heads = 7, spt = 7;
    TEST_ASSERT_FALSE(blockdev_floppy_geometry(1000000u, &cyl, &heads, &spt));
    TEST_ASSERT_EQUAL_UINT16(7u, cyl);

    /* through the RAM backend */
    static uint8_t img[368640u];
    blockdev_ram_t st;
    blockdev_t bd;
    blockdev_ram_init(&bd, &st, img, sizeof img);
    bool wp = true;
    TEST_ASSERT_TRUE(bd.geometry(bd.ctx, &cyl, &heads, &spt, &wp));
    TEST_ASSERT_EQUAL_UINT16(40u, cyl);
    TEST_ASSERT_EQUAL_UINT8(2u, heads);
    TEST_ASSERT_EQUAL_UINT8(9u, spt);
    TEST_ASSERT_FALSE(wp);
    st.write_protected = true;
    TEST_ASSERT_TRUE(bd.geometry(bd.ctx, &cyl, &heads, &spt, &wp));
    TEST_ASSERT_TRUE(wp);
    blockdev_ram_init(&bd, &st, img, 2048u);
    TEST_ASSERT_FALSE(bd.geometry(bd.ctx, &cyl, &heads, &spt, &wp));
}

/* A cpu_request_exit (here from the BIOS hook) ends cpu_run early without the CPU being halted;
 * machine_run must not take the rest of the slice as idle time but go on executing. */
static void exit_hook(void *ctx, machine_t *mm)
{
    (void)ctx;
    cpu_request_exit(&mm->cpu);
}

static void test_machine_run_exit_request_is_not_idle(void)
{
    static const uint8_t code[] = {
        0xE6, 0xEE,       /* OUT EEh,AL - the hook requests an exit */
        0xB8, 0x34, 0x12, /* MOV AX,1234h */
        0xA3, 0x00, 0x05, /* MOV [0500h],AX */
        0xF4,             /* HLT */
    };
    setup(code, sizeof code);
    machine_set_bios(&m, exit_hook, NULL);
    machine_run(&m, 200u);
    TEST_ASSERT_EQUAL_HEX16(0x1234u, rd16_ram(RESULT));
    TEST_ASSERT_TRUE(m.cpu.halted);
}

static unsigned spk_calls;

static void spk_hook(void *ctx, machine_t *mm)
{
    TEST_ASSERT_TRUE(ctx == &spk_calls);
    TEST_ASSERT_TRUE(mm == &m);
    spk_calls++;
}

/* The speaker hook after writes to 42h, to 43h with a channel-2 control word (not a latch) and to 61h, and at
 * machine_reset - not for channels 0/1 and not for reads. */
static void test_machine_speaker_hook_ports(void)
{
    setup(NULL, 0);
    spk_calls = 0;
    machine_set_speaker_hook(&m, spk_hook, &spk_calls);
    io_out(0x43u, 0x36u); /* channel 0 */
    io_out(0x40u, 0x00u);
    io_out(0x40u, 0x00u);
    io_out(0x43u, 0x76u); /* channel 1 */
    io_out(0x41u, 0x12u);
    io_out(0x43u, 0x80u); /* latch channel 2: changes nothing */
    TEST_ASSERT_EQUAL_UINT(0u, spk_calls);
    io_out(0x43u, 0xB6u);
    TEST_ASSERT_EQUAL_UINT(1u, spk_calls);
    io_out(0x42u, 0x33u);
    io_out(0x42u, 0x05u);
    TEST_ASSERT_EQUAL_UINT(3u, spk_calls);
    io_out(0x61u, 0x03u);
    TEST_ASSERT_EQUAL_UINT(4u, spk_calls);
    (void)io_in(0x61u);
    (void)io_in(0x42u);
    TEST_ASSERT_EQUAL_UINT(4u, spk_calls);
    machine_reset(&m);
    TEST_ASSERT_EQUAL_UINT(5u, spk_calls); /* kept, and told about port 61h = 0 */
    machine_set_speaker_hook(&m, NULL, NULL);
    io_out(0x61u, 0x03u);
    TEST_ASSERT_EQUAL_UINT(5u, spk_calls);
}

void run_machine_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_machine_reset_vector_runs_program);
    RUN_TEST(test_machine_memory_map);
    RUN_TEST(test_machine_memory_map_from_cpu);
    RUN_TEST(test_machine_fetch_window_regions);
    RUN_TEST(test_machine_fetch_window_self_modifying_code);
    RUN_TEST(test_machine_fetch_window_sees_external_writes);
    RUN_TEST(test_machine_port_dispatch);
    RUN_TEST(test_machine_dma_stub);
    RUN_TEST(test_machine_bios_port);
    RUN_TEST(test_machine_bios_hook_sees_exact_time);
    RUN_TEST(test_machine_pit_gate2_and_out2);
    RUN_TEST(test_machine_reset_resets_devices);
    RUN_TEST(test_machine_run_budget_and_idle_halt);
    RUN_TEST(test_machine_run_exit_request_is_not_idle);
    RUN_TEST(test_machine_drives);
    RUN_TEST(test_machine_timer_irq_bios_rate_hlt);
    RUN_TEST(test_machine_timer_irq_bios_rate_busy);
    RUN_TEST(test_machine_timer_irq_1khz);
    RUN_TEST(test_machine_pit_edge_inside_slice_after_reprogramming);
    RUN_TEST(test_machine_keyboard_irq1_two_keys);
    RUN_TEST(test_machine_timer_and_keyboard);
    RUN_TEST(test_machine_cga_status_synced_on_io);
    RUN_TEST(test_machine_cga_status_synced_with_line_multiple_slices);
    RUN_TEST(test_machine_pit_latch_synced_on_io);
    RUN_TEST(test_blockdev_ram_read_write);
    RUN_TEST(test_blockdev_floppy_geometry);
    RUN_TEST(test_machine_cga_config);
    RUN_TEST(test_machine_cga_memory_window);
    RUN_TEST(test_machine_cga_peek_poke_copy);
    RUN_TEST(test_machine_cga_ports);
    RUN_TEST(test_machine_cga_cpu_and_bus);
    RUN_TEST(test_machine_speaker_hook_ports);
}
