/* test/unit/test_machine_at.c - machine configuration (machine_init / machine_init_bus),
 * the AT memory map above 1 MB (extended memory, ROM alias at FF0000h, open bus), the A20 gate (cpu_set_a20_policy,
 * machine_set_a20, port 92h) and the 286 reset entry at FFFFF0h;
 * the 8042 on ports 60h/64h, port 61h of the AT, A20 through the 8042;
 * the CMOS/RTC on ports 70h/71h, NMI mask, clock and periodic event from the device time;
 * the slave PIC on A0h/A1h cascaded on IRQ 2 (IRQ 8 = RTC), the DMA page registers, the CPU reset paths
 * (triple fault, 8042 pulse, port 92h bit 0) with memory and devices kept, the ROM alias at EF0000h.
 *
 * The machine is always this AT (with the CGA text card); the BIOS boot test runs on it.
 *
 * The test ROM holds the reset jump at F000:FFF0 (JMP FAR 0000:0100) plus a byte pattern; programs run from RAM at
 * 0000:0100 as in test_machine.c. */
#include <string.h>

#include "rp2atu/bios.h"
#include "rp2atu/bios_rom.h"
#include "rp2atu/cpu_internal.h"
#include "rp2atu/machine.h"
#include "test_cga_card_helper.h"
#include "test_suites.h"
#include "testprogs.h"
#include "unity.h"

#define EXT_DEFAULT_SIZE MACHINE_AT_EXT_DEFAULT
#define CODE_ORG 0x0100u

static uint8_t ram[MACHINE_RAM_SIZE];
static uint8_t rom[MACHINE_ROM_SIZE];
static uint8_t ext[MACHINE_AT_EXT_MAX];   /* large enough for the maximum (host only) */
static machine_t m;

static void fill_rom(void)
{
    for (uint32_t i = 0; i < sizeof rom; i++)
        rom[i] = (uint8_t)(i * 7u + 3u);
    static const uint8_t reset_jump[] = {0xEA, 0x00, 0x01, 0x00, 0x00}; /* JMP FAR 0000:0100 */
    memcpy(&rom[0xFFF0], reset_jump, sizeof reset_jump);
}

static void clear_mem(const uint8_t *code, size_t n)
{
    memset(ram, 0, sizeof ram);
    memset(ext, 0, sizeof ext);
    fill_rom();
    if (code != NULL)
        memcpy(&ram[CODE_ORG], code, n);
}

static bool init_cfg(uint32_t ext_size)
{
    machine_config_t cfg = {ext_size, test_cga_card()};
    machine_mem_t mem = {ram, rom, ext};
    return machine_init(&m, &cfg, &mem);
}

/* AT with the default 6 MB extended memory, 286, code at 0000:0100. */
static void setup_at(const uint8_t *code, size_t n)
{
    clear_mem(code, n);
    TEST_ASSERT_TRUE(init_cfg(EXT_DEFAULT_SIZE));
}

static uint8_t bus_rd8(uint32_t a) { return m.cpu.bus.read8(m.cpu.bus.ctx, a); }
static void bus_wr8(uint32_t a, uint8_t v) { m.cpu.bus.write8(m.cpu.bus.ctx, a, v); }
static uint16_t bus_rd16(uint32_t a) { return m.cpu.bus.read16(m.cpu.bus.ctx, a); }
static void bus_wr16(uint32_t a, uint16_t v) { m.cpu.bus.write16(m.cpu.bus.ctx, a, v); }
static uint8_t io_in(uint16_t p) { return m.cpu.bus.in8(m.cpu.bus.ctx, p); }
static void io_out(uint16_t p, uint8_t v) { m.cpu.bus.out8(m.cpu.bus.ctx, p, v); }

/* ---- CPU: A20 policy ---- */

static uint8_t flat[0x800000];   /* 8 MB flat test memory (CPU-level and bus-backend tests) */
static uint8_t f_rd8(void *ctx, uint32_t a) { (void)ctx; return flat[a & 0x7FFFFFu]; }
static void f_wr8(void *ctx, uint32_t a, uint8_t v) { (void)ctx; flat[a & 0x7FFFFFu] = v; }
static uint16_t f_rd16(void *ctx, uint32_t a) { return (uint16_t)(f_rd8(ctx, a) | (f_rd8(ctx, a + 1u) << 8)); }
static void f_wr16(void *ctx, uint32_t a, uint16_t v)
{
    f_wr8(ctx, a, (uint8_t)v);
    f_wr8(ctx, a + 1u, (uint8_t)(v >> 8));
}
static uint8_t f_in8(void *ctx, uint16_t p) { (void)ctx; (void)p; return 0xFFu; }
static void f_out8(void *ctx, uint16_t p, uint8_t v) { (void)ctx; (void)p; (void)v; }
static uint16_t f_in16(void *ctx, uint16_t p) { (void)ctx; (void)p; return 0xFFFFu; }
static void f_out16(void *ctx, uint16_t p, uint16_t v) { (void)ctx; (void)p; (void)v; }
static uint8_t f_inta(void *ctx) { (void)ctx; return 0x08u; }

/* Default policy (no cpu_set_a20_policy): 286 off = 1 MB wrap, on = 24 bits. An AT
 * policy clears only bit 20 when off; changing the policy re-applies the current A20 state and drops the window. */
static void test_cpu_a20_policy(void)
{
    static cpu_t c;
    const cpu_bus_t bus = {NULL, f_rd8, f_wr8, f_rd16, f_wr16, f_in8, f_out8, f_in16, f_out16, f_inta, NULL, NULL};
    cpu_init(&c, &bus);
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFu, c.addr_mask);
    cpu_set_a20(&c, true);
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFFu, c.addr_mask);
    cpu_set_a20(&c, false);
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFu, c.addr_mask);

    cpu_set_a20_policy(&c, 0xEFFFFFu, 0xFFFFFFu);
    TEST_ASSERT_EQUAL_HEX32(0xEFFFFFu, c.addr_mask);   /* off stays off, now with the AT mask */
    c.win_len = 5u;
    cpu_set_a20(&c, true);
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFFu, c.addr_mask);
    TEST_ASSERT_EQUAL_UINT32(0u, c.win_len);
    c.win_len = 5u;
    cpu_set_a20_policy(&c, 0xEFFFFFu, 0xFFFFFFu);
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFFu, c.addr_mask);   /* on stays on */
    TEST_ASSERT_EQUAL_UINT32(0u, c.win_len);
    cpu_set_a20(&c, false);
    TEST_ASSERT_EQUAL_HEX32(0xEFFFFFu, c.addr_mask);
    /* the A20 state survives cpu_reset (an external gate on the AT) */
    cpu_reset(&c);
    TEST_ASSERT_EQUAL_HEX32(0xEFFFFFu, c.addr_mask);
}

/* ---- configuration ---- */

/* Unsupported combinations are refused and leave the machine untouched. */
static void test_config_rejects(void)
{
    clear_mem(NULL, 0);
    memset(&m, 0xA5, sizeof m);
    TEST_ASSERT_FALSE(init_cfg(EXT_DEFAULT_SIZE + 0x8000u));          /* not a multiple of 64 KB */
    TEST_ASSERT_FALSE(init_cfg(MACHINE_AT_EXT_MAX + 0x10000u)); /* would cover the ROM alias */
    machine_config_t cfg = {EXT_DEFAULT_SIZE, test_cga_card()};
    machine_mem_t no_ext = {ram, rom, NULL};
    TEST_ASSERT_FALSE(machine_init(&m, &cfg, &no_ext));                          /* ext_size without ext */
    machine_config_t no_card = {EXT_DEFAULT_SIZE, NULL};
    machine_mem_t mem = {ram, rom, ext};
    TEST_ASSERT_FALSE(machine_init(&m, &no_card, &mem));                         /* no video card */
    const uint8_t *p = (const uint8_t *)&m;
    for (size_t i = 0; i < sizeof m; i++)
        if (p[i] != 0xA5u)
            TEST_FAIL_MESSAGE("machine_t changed by a refused configuration");
    /* boundaries that are fine: no extended memory at all, and the maximum */
    TEST_ASSERT_TRUE(init_cfg(0u));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, bus_rd8(0x100000u));
    TEST_ASSERT_EQUAL_UINT32(0xEF0000u, MACHINE_AT_EXT_MAX);   /* 15 MB - 64 KB: FF0000h-FFFFFFh is the ROM alias */
    TEST_ASSERT_EQUAL_UINT32(MACHINE_AT_EXT_DEFAULT, 6u << 20);
    /* the maximum: extended memory up to FEFFFFh, the reset entry FFFFF0h still reads the ROM alias */
    fill_rom();
    ram[CODE_ORG] = 0xF4u;   /* HLT */
    TEST_ASSERT_TRUE(init_cfg(MACHINE_AT_EXT_MAX));
    TEST_ASSERT_EQUAL_HEX32(0xFF0000u, m.ext_end);
    bus_wr8(0xFEFFFFu, 0x5Au);
    TEST_ASSERT_EQUAL_HEX8(0x5Au, ext[MACHINE_AT_EXT_MAX - 1u]);
    TEST_ASSERT_EQUAL_HEX8(0x5Au, bus_rd8(0xFEFFFFu));
    TEST_ASSERT_EQUAL_HEX8(rom[0x0000u], bus_rd8(0xFF0000u));
    TEST_ASSERT_EQUAL_HEX8(rom[0xFFF0u], bus_rd8(0xFFFFF0u));
    bus_wr8(0xFFFFF0u, (uint8_t)~rom[0xFFF0u]);
    TEST_ASSERT_EQUAL_HEX8(rom[0xFFF0u], bus_rd8(0xFFFFF0u));
    uint32_t avail = 0u;
    TEST_ASSERT_TRUE(m.cpu.bus.fetch_window(m.cpu.bus.ctx, 0xFFFFF0u, &avail) == &rom[0xFFF0u]);
    machine_run(&m, 200u);   /* reset entry FFFFF0h -> JMP FAR 0000:0100 -> HLT */
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(CODE_ORG + 1u, m.cpu.ip);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.sreg[SEG_CS]);
}

/* ---- AT memory map ---- */

static void test_at_extended_memory(void)
{
    setup_at(NULL, 0);
    TEST_ASSERT_EQUAL_UINT32(EXT_DEFAULT_SIZE, m.config.ext_size);
    bus_wr8(0x100000u, 0x11u);
    bus_wr8(0x6FFFFFu, 0x22u);
    TEST_ASSERT_EQUAL_HEX8(0x11u, ext[0]);
    TEST_ASSERT_EQUAL_HEX8(0x22u, ext[EXT_DEFAULT_SIZE - 1u]);
    TEST_ASSERT_EQUAL_HEX8(0x11u, bus_rd8(0x100000u));
    TEST_ASSERT_EQUAL_HEX8(0x22u, bus_rd8(0x6FFFFFu));
    TEST_ASSERT_EQUAL_HEX8(0x00u, ram[0]);   /* no wrap at 1 MB on the bus */
    bus_wr16(0x200000u, 0xBEEFu);
    TEST_ASSERT_EQUAL_HEX16(0xBEEFu, bus_rd16(0x200000u));
    TEST_ASSERT_EQUAL_HEX8(0xEFu, ext[0x100000u]);
    /* word across the end of extended memory: the high byte is open bus */
    TEST_ASSERT_EQUAL_HEX16(0xFF22u, bus_rd16(0x6FFFFFu));
    /* word across 1 MB with A20 on (reset state): low byte ROM, high byte extended memory */
    TEST_ASSERT_TRUE(machine_a20(&m));
    TEST_ASSERT_EQUAL_HEX16((uint16_t)(0x1100u | rom[0xFFFFu]), bus_rd16(0xFFFFFu));
    /* above the extended memory: open bus, writes ignored */
    TEST_ASSERT_EQUAL_HEX8(0xFFu, bus_rd8(0x700000u));
    TEST_ASSERT_EQUAL_HEX16(0xFFFFu, bus_rd16(0x700000u));
    bus_wr8(0x700000u, 0x33u);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, bus_rd8(0x700000u));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, bus_rd8(0xEEFFFFu));
    TEST_ASSERT_EQUAL_HEX8(rom[0xFFF0u], bus_rd8(0xEFFFF0u));   /* ROM alias EF0000h */
    /* below 1 MB: open bus between the card's ROM (16 KB) and the system ROM */
    TEST_ASSERT_EQUAL_HEX8(0xFFu, bus_rd8(0xC4000u));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, bus_rd8(0xEFFFFu));
    /* host/BIOS access: 24-bit addresses, copies through extended memory */
    machine_poke8(&m, 0x300000u, 0x55u);
    TEST_ASSERT_EQUAL_HEX8(0x55u, ext[0x200000u]);
    TEST_ASSERT_EQUAL_HEX8(0x55u, machine_peek8(&m, 0x300000u));
    machine_poke16(&m, 0x123456u, 0xCAFEu);
    TEST_ASSERT_EQUAL_HEX16(0xCAFEu, machine_peek16(&m, 0x123456u));
    static const uint8_t src[4] = {1, 2, 3, 4};
    uint8_t dst[4] = {0};
    machine_copy_in(&m, 0x150000u, src, sizeof src);
    machine_copy_out(&m, 0x150000u, dst, sizeof dst);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(src, dst, sizeof src);
    TEST_ASSERT_EQUAL_HEX8(3u, ext[0x50002u]);
    /* across the end of the extended memory: the tail is lost (open bus) */
    machine_copy_in(&m, 0x6FFFFEu, src, sizeof src);
    machine_copy_out(&m, 0x6FFFFEu, dst, sizeof dst);
    static const uint8_t tail[4] = {1, 2, 0xFF, 0xFF};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(tail, dst, sizeof dst);
}

/* The ROM is visible at F0000h-FFFFFh and at FF0000h-FFFFFFh (read-only). */
static void test_at_rom_alias(void)
{
    setup_at(NULL, 0);
    TEST_ASSERT_EQUAL_HEX8(rom[0], bus_rd8(0xFF0000u));
    TEST_ASSERT_EQUAL_HEX8(rom[0xFFF0u], bus_rd8(0xFFFFF0u));
    TEST_ASSERT_EQUAL_HEX8(bus_rd8(0xFFFF0u), bus_rd8(0xFFFFF0u));   /* = F000:FFF0 */
    TEST_ASSERT_EQUAL_HEX16((uint16_t)(rom[0x1234u] | (rom[0x1235u] << 8)), bus_rd16(0xFF1234u));
    bus_wr8(0xFF1000u, (uint8_t)~rom[0x1000u]);
    TEST_ASSERT_EQUAL_HEX8(rom[0x1000u], bus_rd8(0xFF1000u));
    TEST_ASSERT_EQUAL_HEX8(rom[0x1000u], machine_peek8(&m, 0xFF1000u));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, bus_rd8(0xFEFFFFu));
    /* the ROM once more at EF0000h-EFFFFFh (= FF0000h with A20 off, the CPU reset entry EFFFF0h), as long as
     * no extended memory lies there */
    TEST_ASSERT_EQUAL_HEX8(rom[0x0000u], bus_rd8(0xEF0000u));
    TEST_ASSERT_EQUAL_HEX8(rom[0xFFF0u], bus_rd8(0xEFFFF0u));
    TEST_ASSERT_EQUAL_HEX16((uint16_t)(rom[0x1234u] | (rom[0x1235u] << 8)), bus_rd16(0xEF1234u));
    bus_wr8(0xEF1000u, (uint8_t)~rom[0x1000u]);
    TEST_ASSERT_EQUAL_HEX8(rom[0x1000u], bus_rd8(0xEF1000u));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, bus_rd8(0xEEFFFFu));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, bus_rd8(0xF00000u));
    uint32_t avail = 0u;
    TEST_ASSERT_TRUE(m.cpu.bus.fetch_window(m.cpu.bus.ctx, 0xEFFFF0u, &avail) == &rom[0xFFF0u]);
    TEST_ASSERT_EQUAL_UINT32(0x10u, avail);
    TEST_ASSERT_TRUE(m.cpu.bus.fetch_window(m.cpu.bus.ctx, 0xEF0000u, &avail) == &rom[0u]);
    TEST_ASSERT_EQUAL_UINT32(0x10000u, avail);
    TEST_ASSERT_NULL(m.cpu.bus.fetch_window(m.cpu.bus.ctx, 0xF00000u, &avail));
    /* with the maximum extended memory EF0000h-EFFFFFh is RAM */
    clear_mem(NULL, 0);
    TEST_ASSERT_TRUE(init_cfg(MACHINE_AT_EXT_MAX));
    bus_wr8(0xEFFFF0u, 0x5Au);
    TEST_ASSERT_EQUAL_HEX8(0x5Au, bus_rd8(0xEFFFF0u));
    TEST_ASSERT_EQUAL_HEX8(rom[0xFFF0u], bus_rd8(0xFFFFF0u));
}

/* ---- reset entry, A20, port 92h ---- */

/* The 286 starts as on a real AT: CS = F000h with base FF0000h, IP = FFF0h - the first instruction comes from FFFFF0h
 * (the ROM alias), the far jump there reloads CS with a real-mode base. */
static void test_at_reset_entry(void)
{
    static const uint8_t prog[] = {0xF4};   /* HLT */
    setup_at(prog, sizeof prog);
    TEST_ASSERT_EQUAL_HEX16(0xF000u, m.cpu.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX32(0xFF0000u, cpu_seg_base(&m.cpu, SEG_CS));
    TEST_ASSERT_EQUAL_HEX16(0xFFF0u, m.cpu.ip);
    TEST_ASSERT_EQUAL_HEX32(0xFFFFF0u, cpu_linear(&m.cpu, SEG_CS, m.cpu.ip));
    rom[0xFFF0u] = 0xF4u;   /* HLT right at FFFFF0h: the CPU stops at FFFFF1h, i.e. F000:FFF1 with base FF0000h */
    machine_reset(&m);
    machine_run(&m, 100u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(0xFFF1u, m.cpu.ip);
    TEST_ASSERT_EQUAL_HEX32(0xFF0000u, cpu_seg_base(&m.cpu, SEG_CS));
    fill_rom();   /* reset jump again: JMP FAR 0000:0100 -> HLT */
    machine_reset(&m);
    machine_run(&m, 200u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, m.cpu.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX32(0x00000u, cpu_seg_base(&m.cpu, SEG_CS));
    TEST_ASSERT_EQUAL_HEX16(CODE_ORG + 1u, m.cpu.ip);
}

/* Writes 5Ah to FFFF:0010 = linear 100000h, then HLT. */
static const uint8_t a20_prog[] = {
    0xB8, 0xFF, 0xFF,             /* MOV AX,FFFFh */
    0x8E, 0xD8,                   /* MOV DS,AX */
    0xC6, 0x06, 0x10, 0x00, 0x5A, /* MOV BYTE [0010h],5Ah */
    0xF4,                         /* HLT */
};

static void test_at_a20_gate(void)
{
    setup_at(a20_prog, sizeof a20_prog);
    /* after reset A20 is on (the 8042's output port powers up with the A20 bit set), port 92h reads 0 */
    TEST_ASSERT_TRUE(machine_a20(&m));
    TEST_ASSERT_EQUAL_HEX8(MACHINE_A20_KBC, m.a20_sources);
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFFu, m.cpu.addr_mask);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x92u));
    machine_run(&m, 300u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX8(0x5Au, ext[0]);   /* A20 on: 100000h is extended memory */
    TEST_ASSERT_EQUAL_HEX8(0x00u, ram[0]);

    /* A20 off: 100000h mirrors 000000h */
    setup_at(a20_prog, sizeof a20_prog);
    machine_set_a20(&m, MACHINE_A20_KBC, false);
    TEST_ASSERT_FALSE(machine_a20(&m));
    TEST_ASSERT_EQUAL_HEX32(0xEFFFFFu, m.cpu.addr_mask);
    /* the reset entry must not depend on A20 here: jump to the program by hand */
    cpu_set_sreg(&m.cpu, SEG_CS, 0x0000u);
    m.cpu.ip = CODE_ORG;
    machine_run(&m, 300u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX8(0x5Au, ram[0]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, ext[0]);

    /* sources are ORed: either one switches A20 on */
    machine_set_a20(&m, MACHINE_A20_PORT92, true);
    TEST_ASSERT_TRUE(machine_a20(&m));
    machine_set_a20(&m, MACHINE_A20_KBC, true);
    machine_set_a20(&m, MACHINE_A20_PORT92, false);
    TEST_ASSERT_TRUE(machine_a20(&m));
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFFu, m.cpu.addr_mask);
    machine_set_a20(&m, MACHINE_A20_KBC, false);
    TEST_ASSERT_FALSE(machine_a20(&m));
    TEST_ASSERT_EQUAL_HEX32(0xEFFFFFu, m.cpu.addr_mask);

    /* A20 off on the bus side: a word at FFFFFh wraps to 000000h for its high byte */
    ram[0] = 0x77u;
    TEST_ASSERT_EQUAL_HEX16((uint16_t)(0x7700u | rom[0xFFFFu]), bus_rd16(0xFFFFFu));
}

/* Port 92h: bit 1 = A20 (read back), bit 0 = fast reset (stored here; machine_cpu_reset is tested separately). */
static void test_at_port92(void)
{
    setup_at(NULL, 0);
    machine_set_a20(&m, MACHINE_A20_KBC, false);
    io_out(0x92u, 0x02u);
    TEST_ASSERT_EQUAL_HEX8(0x02u, io_in(0x92u) & 0x02u);
    TEST_ASSERT_TRUE(machine_a20(&m));
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFFu, m.cpu.addr_mask);
    io_out(0x92u, 0x00u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x92u) & 0x02u);
    TEST_ASSERT_FALSE(machine_a20(&m));
    TEST_ASSERT_EQUAL_HEX32(0xEFFFFFu, m.cpu.addr_mask);
    /* bit 0 is stored (its 0 -> 1 edge resets the CPU: test_at_port92_reset) */
    io_out(0x92u, 0x01u);
    TEST_ASSERT_EQUAL_HEX8(0x01u, io_in(0x92u) & 0x01u);
    /* machine_reset: port 92h back to 0, A20 back to the 8042's power-up state (on) */
    io_out(0x92u, 0x02u);
    machine_reset(&m);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x92u));
    TEST_ASSERT_TRUE(machine_a20(&m));
    TEST_ASSERT_EQUAL_HEX8(MACHINE_A20_KBC, m.a20_sources);
}

/* Code runs from extended memory (code window into ext): JMP FAR FFFF:0010 -> 100000h with A20 on. */
static void test_at_code_in_extended_memory(void)
{
    static const uint8_t prog[] = {0xEA, 0x10, 0x00, 0xFF, 0xFF};   /* JMP FAR FFFF:0010 */
    static const uint8_t ext_code[] = {0xB0, 0x42, 0xA2, 0x00, 0x06, 0xF4}; /* MOV AL,42h; MOV [0600h],AL; HLT */
    setup_at(prog, sizeof prog);
    memcpy(ext, ext_code, sizeof ext_code);
    machine_run(&m, 300u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX8(0x42u, ram[0x600u]);   /* DS = 0 after reset: 0000:0600 */
    /* fetch window into extended memory: clipped at the end of the extended memory and at the next 1 MB boundary */
    uint32_t avail = 0u;
    const uint8_t *p = m.cpu.bus.fetch_window(m.cpu.bus.ctx, 0x100000u, &avail);
    TEST_ASSERT_TRUE(p == &ext[0]);
    TEST_ASSERT_EQUAL_UINT32(0x100000u, avail);
    p = m.cpu.bus.fetch_window(m.cpu.bus.ctx, 0x6FFFF0u, &avail);
    TEST_ASSERT_TRUE(p == &ext[0x5FFFF0u]);
    TEST_ASSERT_EQUAL_UINT32(0x10u, avail);
    p = m.cpu.bus.fetch_window(m.cpu.bus.ctx, 0xFFFFF0u, &avail);
    TEST_ASSERT_TRUE(p == &rom[0xFFF0u]);
    TEST_ASSERT_EQUAL_UINT32(0x10u, avail);
    p = m.cpu.bus.fetch_window(m.cpu.bus.ctx, 0x700000u, &avail);
    TEST_ASSERT_NULL(p);
    TEST_ASSERT_EQUAL_UINT32(0u, avail);
}

/* ---- bus backend ---- */

static uint8_t fb_rd8(void *ctx, uint32_t a) { return f_rd8(ctx, a); }
static void fb_wr8(void *ctx, uint32_t a, uint8_t v) { f_wr8(ctx, a, v); }
static uint16_t fb_rd16(void *ctx, uint32_t a) { return f_rd16(ctx, a); }
static void fb_wr16(void *ctx, uint32_t a, uint16_t v) { f_wr16(ctx, a, v); }
static const uint8_t *fb_window(void *ctx, uint32_t lin, uint32_t *avail)
{
    (void)ctx;
    *avail = (uint32_t)sizeof flat - lin;
    return &flat[lin];
}

/* machine_init_bus: RAM and the extended memory go to the bus at their linear addresses, the ROM (both aliases), the
 * video card and the open bus stay with the machine. */
static void test_at_bus_backend(void)
{
    memset(flat, 0, sizeof flat);
    fill_rom();
    flat[CODE_ORG] = 0xF4u;
    machine_membus_t bus = {fb_rd8, fb_wr8, fb_rd16, fb_wr16, fb_window, NULL, NULL, NULL};
    machine_config_t cfg = {EXT_DEFAULT_SIZE, test_cga_card()};
    machine_config_t bad = {EXT_DEFAULT_SIZE + 0x8000u, cfg.video};
    machine_config_t no_card = {EXT_DEFAULT_SIZE, NULL};
    TEST_ASSERT_FALSE(machine_init_bus(&m, &bad, &bus, rom));
    TEST_ASSERT_FALSE(machine_init_bus(&m, &no_card, &bus, rom));
    TEST_ASSERT_TRUE(machine_init_bus(&m, &cfg, &bus, rom));
    bus_wr8(0x100000u, 0x11u);
    bus_wr16(0x6FFFFEu, 0x2233u);
    TEST_ASSERT_EQUAL_HEX8(0x11u, flat[0x100000u]);
    TEST_ASSERT_EQUAL_HEX8(0x33u, flat[0x6FFFFEu]);
    TEST_ASSERT_EQUAL_HEX8(0x22u, flat[0x6FFFFFu]);
    TEST_ASSERT_EQUAL_HEX16(0x2233u, bus_rd16(0x6FFFFEu));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, bus_rd8(0x700000u));
    TEST_ASSERT_EQUAL_HEX8(rom[0xFFF0u], bus_rd8(0xFFFFF0u));
    flat[0xB8001u] = 0x00u;
    bus_wr8(0xB8001u, 0x66u);                       /* the card's range: never the bus */
    TEST_ASSERT_EQUAL_HEX8(0x00u, flat[0xB8001u]);
    bus_wr8(0x9FFFFu, 0x67u);
    TEST_ASSERT_EQUAL_HEX8(0x67u, flat[0x9FFFFu]);
    machine_poke8(&m, 0x250000u, 0x77u);
    TEST_ASSERT_EQUAL_HEX8(0x77u, flat[0x250000u]);
    uint32_t avail = 0u;
    const uint8_t *p = m.cpu.bus.fetch_window(m.cpu.bus.ctx, 0x1FFFF8u, &avail);
    TEST_ASSERT_TRUE(p == &flat[0x1FFFF8u]);
    TEST_ASSERT_EQUAL_UINT32(8u, avail);   /* clipped at the 1 MB boundary */
    /* reset entry at FFFFF0h, jump to 0000:0100, HLT */
    machine_run(&m, 200u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(CODE_ORG + 1u, m.cpu.ip);
}

/* ---- 8042 ---- */

static bool irq1_requested(void) { return (m.pic.irr & 0x02u) != 0u; }

/* machine_key goes to the 8042: the code appears at port 60h with OBF and IRQ 1; reading 60h acknowledges, and a
 * second queued code raises a fresh IRQ 1 edge although it is in the output buffer at once. */
static void test_at_key_to_8042(void)
{
    static const uint8_t prog[] = {0xF4};   /* HLT (interrupts off): lets device time pass for the keyboard reset */
    setup_at(prog, sizeof prog);
    TEST_ASSERT_EQUAL_HEX8(0x14u, io_in(0x64u));
    TEST_ASSERT_FALSE(irq1_requested());
    TEST_ASSERT_TRUE(machine_key(&m, 0x1Eu));
    TEST_ASSERT_TRUE(machine_key(&m, 0x9Eu));
    TEST_ASSERT_EQUAL_HEX8(0x01u, io_in(0x64u) & 0x01u);
    TEST_ASSERT_TRUE(irq1_requested());
    m.pic.irr = 0u;   /* as if the interrupt had been taken */
    TEST_ASSERT_EQUAL_HEX8(0x1Eu, io_in(0x60u));
    TEST_ASSERT_TRUE(irq1_requested());   /* new edge for the second code */
    m.pic.irr = 0u;
    TEST_ASSERT_EQUAL_HEX8(0x9Eu, io_in(0x60u));
    TEST_ASSERT_FALSE(irq1_requested());
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x64u) & 0x01u);
    TEST_ASSERT_EQUAL_UINT(KBC8042_QUEUE_LEN, machine_key_space(&m));
    /* IRQ 1 only with command byte bit 0 */
    io_out(0x64u, 0x60u);
    io_out(0x60u, 0x44u);
    TEST_ASSERT_TRUE(machine_key(&m, 0x1Eu));
    TEST_ASSERT_FALSE(irq1_requested());
    io_out(0x64u, 0x60u);
    io_out(0x60u, 0x45u);
    TEST_ASSERT_TRUE(irq1_requested());
    /* controller and keyboard commands through the ports */
    TEST_ASSERT_EQUAL_HEX8(0x1Eu, io_in(0x60u));
    io_out(0x64u, 0xAAu);
    TEST_ASSERT_EQUAL_HEX8(0x55u, io_in(0x60u));
    io_out(0x60u, 0xFFu);
    TEST_ASSERT_EQUAL_HEX8(0xFAu, io_in(0x60u));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);   /* the second reply byte 1 ms later (test_at_reply_pacing) */
    TEST_ASSERT_EQUAL_HEX8(0xAAu, io_in(0x60u));
    /* the PPI ports are gone on the AT: 62h/63h open bus, 61h bit 7 does not touch the keyboard */
    TEST_ASSERT_EQUAL_HEX8(0xFFu, io_in(0x62u));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, io_in(0x63u));
    TEST_ASSERT_TRUE(machine_key(&m, 0x2Cu));
    io_out(0x61u, 0x80u);
    io_out(0x61u, 0x00u);
    TEST_ASSERT_EQUAL_HEX8(0x01u, io_in(0x64u) & 0x01u);
    TEST_ASSERT_EQUAL_HEX8(0x2Cu, io_in(0x60u));
}

/* A key press reaches the guest as an interrupt: IRQ 1 -> INT 09h handler reads port 60h. */
static void test_at_key_interrupt(void)
{
    static const uint8_t prog[] = {
        0xB0, 0xFD,       /* MOV AL,FDh */
        0xE6, 0x21,       /* OUT 21h,AL   ; unmask IRQ 1 only */
        0xFB,             /* STI */
        0xF4,             /* HLT */
        0xEB, 0xFD,       /* JMP $-1 (back to HLT) */
    };
    static const uint8_t isr[] = {
        0xE4, 0x60,       /* IN AL,60h */
        0xA2, 0x00, 0x06, /* MOV [0600h],AL */
        0xB0, 0x20,       /* MOV AL,20h */
        0xE6, 0x20,       /* OUT 20h,AL ; EOI */
        0xCF,             /* IRET */
    };
    setup_at(prog, sizeof prog);
    memcpy(&ram[0x0200u], isr, sizeof isr);
    ram[0x09u * 4u + 0u] = 0x00u;   /* INT 09h -> 0000:0200 */
    ram[0x09u * 4u + 1u] = 0x02u;
    /* ICW1-4: vector base 08h */
    io_out(0x20u, 0x13u);
    io_out(0x21u, 0x08u);
    io_out(0x21u, 0x01u);
    machine_run(&m, 300u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_TRUE(machine_key(&m, 0x1Cu));
    machine_run(&m, 300u);
    TEST_ASSERT_EQUAL_HEX8(0x1Cu, ram[0x600u]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x64u) & 0x01u);
    TEST_ASSERT_TRUE(machine_key(&m, 0x9Cu));
    machine_run(&m, 300u);
    TEST_ASSERT_EQUAL_HEX8(0x9Cu, ram[0x600u]);
}

/* Port 61h on the AT: bit 4 toggles on every read (refresh), bits 0/1 gate/speaker, bits 6/7 read 0. */
static void test_at_port61(void)
{
    setup_at(NULL, 0);
    uint8_t a = io_in(0x61u);
    uint8_t b = io_in(0x61u);
    TEST_ASSERT_EQUAL_HEX8(0x10u, (uint8_t)((a ^ b) & 0x10u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, a & 0x03u);
    io_out(0x61u, 0x03u);
    TEST_ASSERT_EQUAL_HEX8(0x03u, io_in(0x61u) & 0x0Fu);
    TEST_ASSERT_TRUE(m.pit.ch[2].gate);
    io_out(0x61u, 0xC0u);
    TEST_ASSERT_FALSE(m.pit.ch[2].gate);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x61u) & 0xC3u);
}

/* A20 through the 8042 output port (D1h), ORed with port 92h; machine_reset brings the 8042 back to power-up. */
static void test_at_kbc_a20(void)
{
    setup_at(NULL, 0);
    TEST_ASSERT_TRUE(machine_a20(&m));
    io_out(0x64u, 0xD1u);
    io_out(0x60u, 0xDDu);
    TEST_ASSERT_FALSE(machine_a20(&m));
    TEST_ASSERT_EQUAL_HEX8(0x00u, m.a20_sources);
    TEST_ASSERT_EQUAL_HEX32(0xEFFFFFu, m.cpu.addr_mask);
    io_out(0x92u, 0x02u);
    TEST_ASSERT_TRUE(machine_a20(&m));
    io_out(0x92u, 0x00u);
    TEST_ASSERT_FALSE(machine_a20(&m));
    io_out(0x64u, 0xD0u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x60u) & 0x02u);
    io_out(0x64u, 0xD1u);
    io_out(0x60u, 0xDFu);
    TEST_ASSERT_TRUE(machine_a20(&m));
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFFu, m.cpu.addr_mask);
    /* the reset pulse is flagged in the 8042; the machine takes it after the CPU slice (test_at_kbc_reset) */
    io_out(0x64u, 0xFEu);
    TEST_ASSERT_TRUE(kbc8042_take_reset(&m.kbc));
    /* machine_reset: 8042 at power-up, A20 on, queue empty */
    io_out(0x64u, 0xD1u);
    io_out(0x60u, 0xDDu);
    TEST_ASSERT_TRUE(machine_key(&m, 0x1Eu));
    machine_reset(&m);
    TEST_ASSERT_TRUE(machine_a20(&m));
    TEST_ASSERT_TRUE(kbc8042_a20(&m.kbc));
    TEST_ASSERT_EQUAL_HEX8(0x14u, io_in(0x64u));
    TEST_ASSERT_EQUAL_HEX8(0x45u, m.kbc.cmd_byte);
}

/* Key delay on the AT: one code at a time into the 8042, the next 1 ms after the acknowledge (60h read). */
static void test_at_key_delay(void)
{
    static const uint8_t prog[] = {0xF4};   /* HLT (interrupts off) */
    setup_at(prog, sizeof prog);
    machine_run(&m, 200u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    machine_set_key_delay(&m, true);
    TEST_ASSERT_EQUAL_UINT(MACHINE_KEY_QUEUE_LEN, machine_key_space(&m));
    TEST_ASSERT_TRUE(machine_key(&m, 0x1Eu));
    TEST_ASSERT_TRUE(machine_key(&m, 0x9Eu));
    TEST_ASSERT_EQUAL_HEX8(0x01u, io_in(0x64u) & 0x01u);
    TEST_ASSERT_EQUAL_UINT(1u, m.kq_count);
    TEST_ASSERT_EQUAL_HEX8(0x1Eu, io_in(0x60u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x64u) & 0x01u);   /* not yet: 1 ms after the acknowledge */
    TEST_ASSERT_TRUE(machine_cycles_to_event(&m) <= MACHINE_KEY_DELAY_CYCLES);
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
    TEST_ASSERT_EQUAL_HEX8(0x01u, io_in(0x64u) & 0x01u);
    TEST_ASSERT_EQUAL_HEX8(0x9Eu, io_in(0x60u));
    TEST_ASSERT_EQUAL_UINT(0u, m.kq_count);
    /* the keyboard disabled (ADh): codes stay in the delay queue */
    io_out(0x64u, 0xADu);
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
    TEST_ASSERT_TRUE(machine_key(&m, 0x2Cu));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x64u) & 0x01u);
    TEST_ASSERT_EQUAL_UINT(1u, m.kq_count);
    io_out(0x64u, 0xAEu);
    TEST_ASSERT_EQUAL_HEX8(0x01u, io_in(0x64u) & 0x01u);
    TEST_ASSERT_EQUAL_HEX8(0x2Cu, io_in(0x60u));
    /* switching the delay off hands queued codes to the 8042 */
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
    io_out(0x64u, 0xADu);
    TEST_ASSERT_TRUE(machine_key(&m, 0x10u));
    TEST_ASSERT_TRUE(machine_key(&m, 0x11u));
    machine_set_key_delay(&m, false);
    TEST_ASSERT_EQUAL_UINT(0u, m.kq_count);
    TEST_ASSERT_EQUAL_UINT(KBC8042_QUEUE_LEN - 2u, machine_key_space(&m));
    io_out(0x64u, 0xAEu);
    TEST_ASSERT_EQUAL_HEX8(0x10u, io_in(0x60u));
    TEST_ASSERT_EQUAL_HEX8(0x11u, io_in(0x60u));
}

/* Alt/Ctrl hold: the code after an Alt or Ctrl press and an Alt or Ctrl release wait MACHINE_KEY_MOD_HOLD_CYCLES longer,
 * so a program polling the shift state sees the modifier down around the key (FreeDOS EDIT, Alt+F from the terminal);
 * other codes keep 1 ms. */
static void test_at_key_mod_hold(void)
{
    static const uint8_t prog[] = {0xF4};   /* HLT (interrupts off) */
    setup_at(prog, sizeof prog);
    machine_run(&m, 200u);
    machine_set_key_delay(&m, true);
    static const uint8_t alt_f[] = {0x38u, 0x21u, 0xA1u, 0xB8u};
    for (unsigned i = 0; i < sizeof alt_f; i++)
        TEST_ASSERT_TRUE(machine_key(&m, alt_f[i]));
    TEST_ASSERT_EQUAL_HEX8(0x38u, io_in(0x60u));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x64u) & 0x01u);   /* F not yet: Alt is held */
    TEST_ASSERT_TRUE(machine_cycles_to_event(&m) <= MACHINE_KEY_MOD_HOLD_CYCLES);
    TEST_ASSERT_TRUE(machine_cycles_to_event(&m) > MACHINE_KEY_MOD_HOLD_CYCLES - MACHINE_KEY_DELAY_CYCLES - 20u);
    machine_run(&m, MACHINE_KEY_MOD_HOLD_CYCLES);
    TEST_ASSERT_EQUAL_HEX8(0x01u, io_in(0x64u) & 0x01u);
    TEST_ASSERT_EQUAL_HEX8(0x21u, io_in(0x60u));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);         /* the key's release 1 ms later */
    TEST_ASSERT_EQUAL_HEX8(0xA1u, io_in(0x60u));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x64u) & 0x01u);   /* Alt release not yet: held again */
    machine_run(&m, MACHINE_KEY_MOD_HOLD_CYCLES);
    TEST_ASSERT_EQUAL_HEX8(0xB8u, io_in(0x60u));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
    /* Ctrl likewise */
    TEST_ASSERT_TRUE(machine_key(&m, 0x1Du));
    TEST_ASSERT_TRUE(machine_key(&m, 0x2Eu));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
    TEST_ASSERT_EQUAL_HEX8(0x1Du, io_in(0x60u));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x64u) & 0x01u);
    machine_run(&m, MACHINE_KEY_MOD_HOLD_CYCLES);
    TEST_ASSERT_EQUAL_HEX8(0x2Eu, io_in(0x60u));
}

/* A backlog (autorepeated Ctrl+Y: more than MACHINE_KEY_MOD_HOLD_QUEUE codes queued) is not held: 1 ms per code. */
static void test_at_key_mod_backlog(void)
{
    static const uint8_t prog[] = {0xF4};   /* HLT (interrupts off) */
    setup_at(prog, sizeof prog);
    machine_run(&m, 200u);
    machine_set_key_delay(&m, true);
    static const uint8_t ctrl_y[] = {0x1Du, 0x15u, 0x95u, 0x9Du};
    for (unsigned n = 0; n < 3u; n++)
        for (unsigned i = 0; i < sizeof ctrl_y; i++)
            TEST_ASSERT_TRUE(machine_key(&m, ctrl_y[i]));
    for (unsigned n = 0; n < 2u; n++) {      /* the first two combinations: 1 ms apart, no hold */
        for (unsigned i = 0; i < sizeof ctrl_y; i++) {
            TEST_ASSERT_EQUAL_HEX8(0x01u, io_in(0x64u) & 0x01u);
            TEST_ASSERT_EQUAL_HEX8(ctrl_y[i], io_in(0x60u));
            machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
        }
    }
    /* the last combination is alone again (4 codes queued): held as usual */
    TEST_ASSERT_EQUAL_HEX8(0x1Du, io_in(0x60u));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x64u) & 0x01u);
    machine_run(&m, MACHINE_KEY_MOD_HOLD_CYCLES);
    TEST_ASSERT_EQUAL_HEX8(0x15u, io_in(0x60u));
}

/* Paste flow control: while the BIOS keyboard buffer is full, queued codes wait (at most 1 s). */
static void test_at_key_buffer_full(void)
{
    static const uint8_t prog[] = {0xF4};   /* HLT (interrupts off) */
    setup_at(prog, sizeof prog);
    machine_run(&m, 200u);
    machine_set_key_delay(&m, true);
    machine_poke16(&m, 0x41Au, 0x20u);       /* head 20h, tail 1Eh: tail + 2 meets head = full */
    machine_poke16(&m, 0x41Cu, 0x1Eu);
    TEST_ASSERT_TRUE(machine_key(&m, 0x1Eu));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES * 50u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x64u) & 0x01u);   /* held */
    machine_poke16(&m, 0x41Au, 0x1Eu);       /* the guest fetched its keys: empty */
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES);
    TEST_ASSERT_EQUAL_HEX8(0x1Eu, io_in(0x60u));
    /* wrap: tail at the last slot (3Ch), head at the first (1Eh) = full; a program that never empties it: 1 s */
    machine_poke16(&m, 0x41Au, 0x1Eu);
    machine_poke16(&m, 0x41Cu, 0x3Cu);
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
    TEST_ASSERT_TRUE(machine_key(&m, 0x9Eu));   /* a break code stores nothing: not held */
    machine_run(&m, 10u);
    TEST_ASSERT_EQUAL_HEX8(0x9Eu, io_in(0x60u));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
    TEST_ASSERT_TRUE(machine_key(&m, 0x30u));
    machine_run(&m, MACHINE_KEY_FULL_WAIT_CYCLES / 2u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x64u) & 0x01u);
    machine_run(&m, MACHINE_KEY_FULL_WAIT_CYCLES / 2u + MACHINE_KEY_DELAY_CYCLES);
    TEST_ASSERT_EQUAL_HEX8(0x30u, io_in(0x60u));
    /* the queue ran empty: the next paste into the still full buffer gets its own wait */
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
    TEST_ASSERT_TRUE(machine_key(&m, 0x2Eu));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES * 50u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x64u) & 0x01u);
    /* reset clears the queue and the wait */
    machine_reset(&m);
    TEST_ASSERT_EQUAL_UINT(0u, m.kq_count);
    TEST_ASSERT_EQUAL_UINT64(0u, m.kq_full_since);
    TEST_ASSERT_EQUAL_HEX8(0u, m.kq_last);
}

/* Shift release hold (phase T): a Shift release waits while the newest unfetched BIOS key is a navigation key
 * (AL = E0h, or AL = 00h with scan 47h-53h), at most MACHINE_KEY_BREAK_WAIT_CYCLES (500 ms); nothing else is held. */
static void bios_buf_one(uint16_t key)
{
    machine_poke16(&m, 0x41Au, 0x1Eu); /* one key: head 1Eh, tail 20h */
    machine_poke16(&m, 0x41Cu, 0x20u);
    machine_poke16(&m, 0x41Eu, key);
}

static void test_at_key_break_hold(void)
{
    static const uint8_t prog[] = {0xF4};
    setup_at(prog, sizeof prog);
    machine_run(&m, 200u);
    machine_set_key_delay(&m, true);
    /* Shift+Right stored (4DE0), not fetched: the Shift release waits */
    bios_buf_one(0x4DE0u);
    TEST_ASSERT_TRUE(machine_key(&m, 0xAAu));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES * 50u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x64u) & 0x01u);
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES * 400u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x64u) & 0x01u);   /* still held at 450 ms */
    machine_poke16(&m, 0x41Au, 0x20u);                      /* fetched: empty */
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES);
    TEST_ASSERT_EQUAL_HEX8(0xAAu, io_in(0x60u));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
    /* keypad key with AL = 0 (scan 47h..53h) holds the right Shift release too */
    bios_buf_one(0x4700u);
    TEST_ASSERT_TRUE(machine_key(&m, 0xB6u));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES * 50u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x64u) & 0x01u);
    machine_poke16(&m, 0x41Au, 0x20u);
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES);
    TEST_ASSERT_EQUAL_HEX8(0xB6u, io_in(0x60u));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
    /* an uppercase letter ("A" = 1E41h) is not held, nor an empty buffer */
    bios_buf_one(0x1E41u);
    TEST_ASSERT_TRUE(machine_key(&m, 0xAAu));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES);
    TEST_ASSERT_EQUAL_HEX8(0xAAu, io_in(0x60u));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
    bios_buf_one(0x4DE0u);
    machine_poke16(&m, 0x41Au, 0x20u);
    TEST_ASSERT_TRUE(machine_key(&m, 0xAAu));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES);
    TEST_ASSERT_EQUAL_HEX8(0xAAu, io_in(0x60u));
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
    /* Ctrl, Alt and the E0h-prefixed Ctrl/Alt releases are never held, even behind a navigation key */
    bios_buf_one(0x4DE0u);
    static const uint8_t other[] = {0x9Du, 0xB8u, 0xE0u, 0x9Du, 0xE0u, 0xB8u};
    for (unsigned i = 0; i < sizeof other; i++) {
        TEST_ASSERT_TRUE(machine_key(&m, other[i]));
        machine_run(&m, MACHINE_KEY_MOD_HOLD_CYCLES + MACHINE_KEY_DELAY_CYCLES);
        TEST_ASSERT_EQUAL_HEX8(other[i], io_in(0x60u));
    }
    /* a program that never fetches: the Shift release goes after 500 ms (and not before) */
    bios_buf_one(0x50E0u);
    TEST_ASSERT_TRUE(machine_key(&m, 0xAAu));
    machine_run(&m, MACHINE_KEY_BREAK_WAIT_CYCLES - MACHINE_KEY_DELAY_CYCLES * 10u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x64u) & 0x01u);
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES * 12u);
    TEST_ASSERT_EQUAL_HEX8(0xAAu, io_in(0x60u));
    machine_reset(&m);
    TEST_ASSERT_EQUAL_UINT64(0u, m.kq_brk_since);
}

/* Reply pacing (AT + KEYB GR fix): the keyboard's reply bytes come 1 ms apart, as on the wire. MS-DOS KEYB sends F2h
 * from its INT 09h handler setup and reads FAh ABh 41h one per interrupt; with the three bytes back to back the
 * handlers nested, KEYB missed the MF2 ID and chose its layout without AltGr. */
static void test_at_reply_pacing(void)
{
    static const uint8_t prog[] = {0xF4};   /* HLT (interrupts off) */
    setup_at(prog, sizeof prog);
    machine_run(&m, 200u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    io_out(0x60u, 0xF2u);
    TEST_ASSERT_EQUAL_HEX8(0x01u, io_in(0x64u) & 0x01u);
    TEST_ASSERT_TRUE(irq1_requested());
    m.pic.irr = 0u;
    TEST_ASSERT_EQUAL_HEX8(0xFAu, io_in(0x60u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x64u) & 0x01u);   /* ABh not yet */
    TEST_ASSERT_FALSE(irq1_requested());
    TEST_ASSERT_TRUE(machine_cycles_to_event(&m) <= MACHINE_KEY_DELAY_CYCLES);
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES / 2u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x64u) & 0x01u);
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES / 2u + 10u);
    TEST_ASSERT_EQUAL_HEX8(0x01u, io_in(0x64u) & 0x01u);
    TEST_ASSERT_TRUE(irq1_requested());                     /* its own IRQ 1 edge */
    m.pic.irr = 0u;
    TEST_ASSERT_EQUAL_HEX8(0xABu, io_in(0x60u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x64u) & 0x01u);
    machine_run(&m, MACHINE_KEY_DELAY_CYCLES + 10u);
    TEST_ASSERT_TRUE(irq1_requested());
    TEST_ASSERT_EQUAL_HEX8(0x41u, io_in(0x60u));
    TEST_ASSERT_FALSE(m.kbc.hold);
    /* a single-byte reply holds nothing: a key behind it follows the normal key path */
    io_out(0x60u, 0xF4u);
    TEST_ASSERT_TRUE(machine_key(&m, 0x1Eu));
    TEST_ASSERT_EQUAL_HEX8(0xFAu, io_in(0x60u));
    TEST_ASSERT_FALSE(m.kbc.hold);
    TEST_ASSERT_EQUAL_HEX8(0x1Eu, io_in(0x60u));
}

/* ---- CMOS/RTC on ports 70h/71h ---- */

static uint8_t cmos_rd(uint8_t r)
{
    io_out(0x70u, r);
    return io_in(0x71u);
}

/* Ports 70h/71h reach the CMOS; contents from the configuration; NMI mask = 70h bit 7 (not A0h); the CMOS survives
 * machine_reset (battery). */
static void test_at_cmos_ports(void)
{
    setup_at(NULL, 0);
    TEST_ASSERT_TRUE(machine_nmi_enabled(&m));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, io_in(0x70u));
    TEST_ASSERT_EQUAL_HEX8(0x26u, cmos_rd(0x0Au));
    TEST_ASSERT_EQUAL_HEX8(0x02u, cmos_rd(0x0Bu));
    TEST_ASSERT_EQUAL_HEX8(MACHINE_AT_FLOPPY_TYPES, cmos_rd(0x10u));
    TEST_ASSERT_EQUAL_HEX8(0x61u, cmos_rd(0x14u));   /* two floppies, CGA 80x25 colour */
    TEST_ASSERT_EQUAL_HEX8(0x80u, cmos_rd(0x15u));   /* 640 KB */
    TEST_ASSERT_EQUAL_HEX8(0x02u, cmos_rd(0x16u));
    TEST_ASSERT_EQUAL_HEX8(0x00u, cmos_rd(0x17u));   /* 6144 KB = 1800h */
    TEST_ASSERT_EQUAL_HEX8(0x18u, cmos_rd(0x18u));
    TEST_ASSERT_EQUAL_HEX8(0x18u, cmos_rd(0x31u));
    /* default clock 1990-01-01 00:00:00 */
    TEST_ASSERT_EQUAL_HEX8(0x90u, cmos_rd(0x09u));
    TEST_ASSERT_EQUAL_HEX8(0x19u, cmos_rd(0x32u));
    TEST_ASSERT_EQUAL_HEX8(0x01u, cmos_rd(0x08u));
    /* NMI mask from 70h bit 7; A0h is not the NMI mask on the AT */
    io_out(0x70u, 0x8Fu);
    TEST_ASSERT_FALSE(machine_nmi_enabled(&m));
    io_out(0x71u, 0x0Au);
    io_out(0xA1u, 0xFFu);   /* the slave PIC's mask, not an NMI mask */
    TEST_ASSERT_FALSE(machine_nmi_enabled(&m));
    io_out(0x70u, 0x0Fu);
    TEST_ASSERT_TRUE(machine_nmi_enabled(&m));
    TEST_ASSERT_EQUAL_HEX8(0x0Au, io_in(0x71u));
    machine_reset(&m);
    TEST_ASSERT_EQUAL_HEX8(0x0Au, cmos_rd(0x0Fu));   /* shutdown byte kept */
}

/* The clock follows the machine's device time; machine_set_rtc sets it. */
static void test_at_cmos_clock_runs(void)
{
    static const uint8_t prog[] = {0xEB, 0xFE};   /* JMP $ */
    setup_at(prog, sizeof prog);
    cmos_time_t t = {2026, 10, 27, 23, 59, 59};
    machine_set_rtc(&m, &t);
    TEST_ASSERT_EQUAL_HEX8(0x59u, cmos_rd(0x00u));
    TEST_ASSERT_EQUAL_HEX8(0x20u, cmos_rd(0x32u));
    machine_run(&m, CMOS_SECOND_CYCLES - 2000u);
    TEST_ASSERT_EQUAL_HEX8(0x59u, cmos_rd(0x00u));
    machine_run(&m, 2000u);
    TEST_ASSERT_TRUE(machine_device_time(&m) >= CMOS_SECOND_CYCLES);
    TEST_ASSERT_EQUAL_HEX8(0x00u, cmos_rd(0x00u));
    TEST_ASSERT_EQUAL_HEX8(0x28u, cmos_rd(0x07u));
}

static uint64_t ext_now;
static uint64_t ext_time(void *ctx) { (void)ctx; return ext_now; }

/* Periodic interrupt with PIE: the next CMOS event is a machine event, slices end there and irq8 rises on time (the
 * slave PIC takes it); external time drives the CMOS through the device sync. */
static void test_at_cmos_periodic_event(void)
{
    static const uint8_t prog[] = {0xEB, 0xFE};   /* JMP $ */
    setup_at(prog, sizeof prog);
    TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, machine_cycles_to_event(&m));   /* PIT idle, CMOS interrupts off */
    io_out(0x70u, 0x0Bu);
    io_out(0x71u, 0x42u);   /* PIE, rate 6 = 1024 Hz */
    uint64_t due = m.cmos.next_periodic;
    TEST_ASSERT_EQUAL_UINT64(due - machine_device_time(&m), machine_cycles_to_event(&m));
    machine_run(&m, (uint32_t)(due - machine_device_time(&m)) - 50u);
    TEST_ASSERT_FALSE(m.cmos.irq8);
    while (!m.cmos.irq8)
        machine_run(&m, (uint32_t)machine_cycles_to_event(&m));
    TEST_ASSERT_TRUE(machine_device_time(&m) >= due);
    TEST_ASSERT_TRUE(machine_device_time(&m) < due + 30u);   /* at most one instruction late */
    TEST_ASSERT_EQUAL_HEX8(0xC0u, cmos_rd(0x0Cu));
    TEST_ASSERT_FALSE(m.cmos.irq8);
    /* external time */
    ext_now = machine_device_time(&m);
    machine_set_time_source(&m, ext_time, NULL);
    due = m.cmos.next_periodic;
    ext_now = due;
    machine_sync_devices(&m);
    TEST_ASSERT_TRUE(m.cmos.irq8);
    machine_set_time_source(&m, NULL, NULL);
}

/* ---- slave PIC, DMA page registers, CPU reset ---- */

/* Both PICs initialised as the AT BIOS does: master 11h/08h/04h/01h, slave 11h/70h/02h/01h, then the masks. */
static void init_pics(uint8_t master_imr, uint8_t slave_imr)
{
    io_out(0x20u, 0x11u);
    io_out(0x21u, 0x08u);
    io_out(0x21u, 0x04u);
    io_out(0x21u, 0x01u);
    io_out(0xA0u, 0x11u);
    io_out(0xA1u, 0x70u);
    io_out(0xA1u, 0x02u);
    io_out(0xA1u, 0x01u);
    io_out(0x21u, master_imr);
    io_out(0xA1u, slave_imr);
}

/* Runs (CPU in JMP $ with IF = 0) until the RTC's periodic interrupt raised irq8. */
static void run_until_irq8(void)
{
    for (int i = 0; i < 100 && !m.cmos.irq8; i++)
        machine_run(&m, (uint32_t)machine_cycles_to_event(&m));
    TEST_ASSERT_TRUE(m.cmos.irq8);
}

/* Ports A0h/A1h are the slave PIC on the AT; IRQ 8 (RTC) reaches the master's IRQ 2, the INTA answers with the slave's
 * vector 70h; EOI to both; masking on either chip. */
static void test_at_slave_pic(void)
{
    static const uint8_t prog[] = {0xEB, 0xFE};   /* JMP $ (IF = 0 after reset) */
    setup_at(prog, sizeof prog);
    init_pics(0x00u, 0x00u);
    TEST_ASSERT_EQUAL_HEX8(0x70u, m.pic2.vector_base);
    TEST_ASSERT_FALSE(m.pic2.single);
    TEST_ASSERT_EQUAL_INT(PIC_INIT_READY, m.pic2.init_state);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0xA1u));
    io_out(0xA1u, 0xA5u);
    TEST_ASSERT_EQUAL_HEX8(0xA5u, io_in(0xA1u));
    TEST_ASSERT_EQUAL_HEX8(0xA5u, m.pic2.imr);
    TEST_ASSERT_EQUAL_HEX8(0x00u, m.pic.imr);   /* the master is untouched */
    io_out(0xA1u, 0x00u);
    /* periodic interrupt -> irq8 -> slave IRR 0 -> master IRR 2 -> INTR */
    io_out(0x70u, 0x0Bu);
    io_out(0x71u, 0x42u);   /* PIE, rate 6 */
    run_until_irq8();
    TEST_ASSERT_EQUAL_HEX8(0x01u, m.pic2.irr);
    TEST_ASSERT_EQUAL_HEX8(0x04u, m.pic.irr & 0x04u);
    TEST_ASSERT_TRUE(m.cpu.intr);
    uint8_t vec = m.cpu.bus.inta(m.cpu.bus.ctx);
    TEST_ASSERT_EQUAL_HEX8(0x70u, vec);
    TEST_ASSERT_EQUAL_HEX8(0x04u, m.pic.isr);
    TEST_ASSERT_EQUAL_HEX8(0x01u, m.pic2.isr);
    TEST_ASSERT_FALSE(m.cpu.intr);
    io_out(0xA0u, 0x0Bu);   /* OCW3: read ISR */
    TEST_ASSERT_EQUAL_HEX8(0x01u, io_in(0xA0u));
    io_out(0xA0u, 0x20u);   /* EOI slave */
    io_out(0x20u, 0x20u);   /* EOI master */
    TEST_ASSERT_EQUAL_HEX8(0x00u, m.pic.isr);
    TEST_ASSERT_EQUAL_HEX8(0x00u, m.pic2.isr);
    TEST_ASSERT_EQUAL_HEX8(0xC0u, cmos_rd(0x0Cu));   /* reading C drops irq8 */
    TEST_ASSERT_FALSE(m.cmos.irq8);
    TEST_ASSERT_FALSE(m.cpu.intr);
    /* masked on the slave: the request stays in the slave's IRR, the master sees nothing */
    io_out(0xA1u, 0x01u);
    run_until_irq8();
    TEST_ASSERT_EQUAL_HEX8(0x01u, m.pic2.irr);
    TEST_ASSERT_EQUAL_HEX8(0x00u, m.pic.irr & 0x04u);
    TEST_ASSERT_FALSE(m.cpu.intr);
    io_out(0xA1u, 0x00u);   /* unmasked: the slave output rises */
    TEST_ASSERT_EQUAL_HEX8(0x04u, m.pic.irr & 0x04u);
    TEST_ASSERT_TRUE(m.cpu.intr);
    /* masked on the master */
    io_out(0x21u, 0x04u);
    TEST_ASSERT_FALSE(m.cpu.intr);
    io_out(0x21u, 0x00u);
    TEST_ASSERT_TRUE(m.cpu.intr);
    /* a request withdrawn before the INTA (register C read): the slave's output falls, nothing is pending */
    (void)cmos_rd(0x0Cu);
    TEST_ASSERT_FALSE(m.cpu.intr);
    TEST_ASSERT_EQUAL_HEX8(0x00u, m.pic2.irr);
    TEST_ASSERT_EQUAL_HEX8(0x00u, m.pic.irr & 0x04u);
    /* machine_reset initialises the slave as well */
    machine_reset(&m);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, m.pic2.imr);
    TEST_ASSERT_TRUE(m.pic2.single);
}

/* The guest sees IRQ 8 as INT 70h: handler counts, reads register C, EOI to slave and master. */
static void test_at_rtc_interrupt_int70(void)
{
    static const uint8_t prog[] = {
        0xFB,             /* STI */
        0xF4,             /* HLT */
        0xEB, 0xFD,       /* JMP $-1 (back to HLT) */
    };
    static const uint8_t isr[] = {
        0xFE, 0x06, 0x00, 0x06, /* INC BYTE [0600h] */
        0xB0, 0x0C,             /* MOV AL,0Ch */
        0xE6, 0x70,             /* OUT 70h,AL */
        0xE4, 0x71,             /* IN AL,71h */
        0xB0, 0x20,             /* MOV AL,20h */
        0xE6, 0xA0,             /* OUT A0h,AL ; EOI slave */
        0xE6, 0x20,             /* OUT 20h,AL ; EOI master */
        0xCF,                   /* IRET */
    };
    setup_at(prog, sizeof prog);
    memcpy(&ram[0x0200u], isr, sizeof isr);
    ram[0x70u * 4u + 0u] = 0x00u;   /* INT 70h -> 0000:0200 */
    ram[0x70u * 4u + 1u] = 0x02u;
    init_pics(0xFBu, 0xFEu);   /* only IRQ 2 on the master, only IRQ 8 on the slave */
    io_out(0x70u, 0x0Bu);
    io_out(0x71u, 0x42u);      /* PIE, 1024 Hz */
    machine_run(&m, 10u * (CMOS_SECOND_CYCLES / 1000u));   /* 10 ms: about 10 interrupts */
    TEST_ASSERT_TRUE(ram[0x600u] >= 9u && ram[0x600u] <= 11u);
    TEST_ASSERT_EQUAL_HEX8(0x00u, m.pic.isr);
    TEST_ASSERT_EQUAL_HEX8(0x00u, m.pic2.isr);
    /* masked on the slave: no more interrupts */
    io_out(0xA1u, 0xFFu);
    uint8_t n = ram[0x600u];
    machine_run(&m, 10u * (CMOS_SECOND_CYCLES / 1000u));
    TEST_ASSERT_EQUAL_UINT8(n, ram[0x600u]);
    /* masked on the master (IRQ 2) */
    io_out(0xA1u, 0xFEu);
    io_out(0x21u, 0xFFu);
    machine_run(&m, 10u * (CMOS_SECOND_CYCLES / 1000u));
    TEST_ASSERT_EQUAL_UINT8(n, ram[0x600u]);
    io_out(0x21u, 0xFBu);
    machine_run(&m, 10u * (CMOS_SECOND_CYCLES / 1000u));
    TEST_ASSERT_TRUE(ram[0x600u] > n);
}

/* DMA page registers 81h-8Fh hold what was written; 80h stays the DMA stub (00h). */
static void test_at_dma_page_registers(void)
{
    setup_at(NULL, 0);
    for (uint16_t p = 0x81u; p <= 0x8Fu; p++)
        io_out(p, (uint8_t)(p ^ 0x5Au));
    for (uint16_t p = 0x81u; p <= 0x8Fu; p++)
        TEST_ASSERT_EQUAL_HEX8((uint8_t)(p ^ 0x5Au), io_in(p));
    TEST_ASSERT_EQUAL_HEX8(0x81u ^ 0x5Au, m.dma_page[1]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x80u));   /* 80h: the DMA stub */
    machine_reset(&m);
    TEST_ASSERT_EQUAL_HEX8(0x00u, io_in(0x87u));
}

/* AT with the ROM's reset entry replaced by HLT (so a CPU reset stops at F000:FFF1, base FF0000h) and the CPU started
 * at 0000:0100 by hand; marks in RAM, extended memory, CMOS shutdown byte and the device state that must survive a
 * CPU reset. */
static void setup_reset_test(const uint8_t *code, size_t n)
{
    setup_at(code, n);
    rom[0xFFF0u] = 0xF4u;   /* HLT at the reset entry */
    cpu_set_sreg(&m.cpu, SEG_CS, 0x0000u);
    m.cpu.ip = CODE_ORG;
    machine_invalidate_windows(&m);
    ram[0x0700u] = 0xA5u;
    ext[0x1234u] = 0x5Au;
    io_out(0x70u, 0x0Fu);
    io_out(0x71u, 0x0Au);   /* shutdown byte */
    io_out(0x70u, 0x00u);
    init_pics(0xBCu, 0xFEu);
    io_out(0x8Fu, 0x33u);
}

/* After a CPU reset: the CPU at the reset entry (halted on the HLT there), real mode, everything else kept. */
static void check_cpu_reset_kept_state(void)
{
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_FALSE(m.cpu.shutdown);
    TEST_ASSERT_EQUAL_HEX16(0xF000u, m.cpu.sreg[SEG_CS]);
    TEST_ASSERT_EQUAL_HEX32(0xFF0000u, cpu_seg_base(&m.cpu, SEG_CS));
    TEST_ASSERT_EQUAL_HEX16(0xFFF1u, m.cpu.ip);
    TEST_ASSERT_EQUAL_HEX16(CPU_286_MSW_RESET, m.cpu.msw);
    TEST_ASSERT_EQUAL_HEX8(0xA5u, ram[0x0700u]);
    TEST_ASSERT_EQUAL_HEX8(0x5Au, ext[0x1234u]);
    TEST_ASSERT_EQUAL_HEX8(0xA5u, machine_peek8(&m, 0x0700u));
    TEST_ASSERT_EQUAL_HEX8(0x5Au, machine_peek8(&m, 0x101234u));
    TEST_ASSERT_EQUAL_HEX8(0x0Au, cmos_rd(0x0Fu));
    TEST_ASSERT_EQUAL_HEX8(0xBCu, m.pic.imr);
    TEST_ASSERT_EQUAL_HEX8(0x08u, m.pic.vector_base);
    TEST_ASSERT_EQUAL_HEX8(0xFEu, m.pic2.imr);
    TEST_ASSERT_EQUAL_HEX8(0x70u, m.pic2.vector_base);
    TEST_ASSERT_EQUAL_HEX8(0x33u, io_in(0x8Fu));
}

/* Triple fault: protected mode with an empty IDT, INT 20h -> #GP -> double fault -> shutdown -> CPU reset. */
static const uint8_t triple_fault_prog[] = {
    0x0F, 0x01, 0x1E, 0x00, 0x02, /* LIDT [0200h]   ; limit 0, base 0 (RAM is clear) */
    0xB8, 0x01, 0x00,             /* MOV AX,1 */
    0x0F, 0x01, 0xF0,             /* LMSW AX        ; PE = 1 */
    0xCD, 0x20,                   /* INT 20h */
    0xEB, 0xFE,                   /* JMP $ (not reached) */
};

static void test_at_triple_fault_resets_cpu(void)
{
    setup_reset_test(triple_fault_prog, sizeof triple_fault_prog);
    TEST_ASSERT_TRUE(machine_a20(&m));
    machine_run(&m, 2000u);
    check_cpu_reset_kept_state();
    TEST_ASSERT_TRUE(machine_a20(&m));   /* A20 stays as it was */
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFFu, m.cpu.addr_mask);
    /* with A20 off the reset entry is EFFFF0h: the ROM alias there */
    setup_reset_test(triple_fault_prog, sizeof triple_fault_prog);
    machine_set_a20(&m, MACHINE_A20_KBC, false);
    machine_run(&m, 2000u);
    check_cpu_reset_kept_state();
    TEST_ASSERT_FALSE(machine_a20(&m));
    TEST_ASSERT_EQUAL_HEX32(0xEFFFFFu, m.cpu.addr_mask);
    /* external-time mode takes the reset as well */
    setup_reset_test(triple_fault_prog, sizeof triple_fault_prog);
    ext_now = machine_device_time(&m);
    machine_set_time_source(&m, ext_time, NULL);
    machine_run_cpu(&m, 2000u);
    machine_run_cpu(&m, 2000u);
    machine_set_time_source(&m, NULL, NULL);
    check_cpu_reset_kept_state();
}

/* 8042 command FEh pulses the reset line: CPU reset, A20 (from the 8042's output port) and the 8042 itself kept. */
static void test_at_kbc_reset(void)
{
    static const uint8_t prog[] = {
        0xB0, 0xFE,       /* MOV AL,FEh */
        0xE6, 0x64,       /* OUT 64h,AL */
        0xEB, 0xFE,       /* JMP $ */
    };
    setup_reset_test(prog, sizeof prog);
    io_out(0x64u, 0xD1u);
    io_out(0x60u, 0xDDu);   /* A20 off through the 8042 (bit 0 = 1: no reset) */
    io_out(0x64u, 0x60u);
    io_out(0x60u, 0x47u);   /* command byte */
    TEST_ASSERT_FALSE(machine_a20(&m));
    machine_run(&m, 500u);
    check_cpu_reset_kept_state();
    TEST_ASSERT_FALSE(machine_a20(&m));
    TEST_ASSERT_EQUAL_HEX8(0x47u, m.kbc.cmd_byte);
    TEST_ASSERT_FALSE(kbc8042_take_reset(&m.kbc));   /* taken by the machine */
    /* D1h with bit 0 = 0 pulses as well */
    static const uint8_t prog_d1[] = {
        0xB0, 0xD1,       /* MOV AL,D1h */
        0xE6, 0x64,       /* OUT 64h,AL */
        0xB0, 0xDE,       /* MOV AL,DEh   ; bit 0 = 0, A20 on */
        0xE6, 0x60,       /* OUT 60h,AL */
        0xEB, 0xFE,       /* JMP $ */
    };
    setup_reset_test(prog_d1, sizeof prog_d1);
    machine_run(&m, 500u);
    check_cpu_reset_kept_state();
    TEST_ASSERT_TRUE(machine_a20(&m));
}

/* Port 92h bit 0: a 0 -> 1 edge resets the CPU; the value written is kept (bit 1 = A20 included). */
static void test_at_port92_reset(void)
{
    static const uint8_t prog[] = {
        0xE4, 0x92,       /* IN AL,92h */
        0x0C, 0x01,       /* OR AL,1 */
        0xE6, 0x92,       /* OUT 92h,AL */
        0xEB, 0xFE,       /* JMP $ */
    };
    setup_reset_test(prog, sizeof prog);
    io_out(0x92u, 0x02u);
    machine_set_a20(&m, MACHINE_A20_KBC, false);
    machine_run(&m, 500u);
    check_cpu_reset_kept_state();
    TEST_ASSERT_EQUAL_HEX8(0x03u, io_in(0x92u));
    TEST_ASSERT_TRUE(machine_a20(&m));   /* from port 92h bit 1 */
    /* no edge: writing bit 0 = 1 again does nothing */
    cpu_set_sreg(&m.cpu, SEG_CS, 0x0000u);
    m.cpu.ip = CODE_ORG + 6u;   /* JMP $ */
    m.cpu.halted = false;
    m.cpu.attn = true;
    machine_invalidate_windows(&m);
    io_out(0x92u, 0x03u);
    machine_run(&m, 500u);
    TEST_ASSERT_FALSE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(CODE_ORG + 6u, m.cpu.ip);
    /* 0, then 1: reset */
    io_out(0x92u, 0x02u);
    io_out(0x92u, 0x03u);
    machine_run(&m, 500u);
    check_cpu_reset_kept_state();
}

/* machine_cpu_reset directly: the CPU at FFFFF0h, memory and devices kept. */
static void test_machine_cpu_reset(void)
{
    static const uint8_t prog[] = {0xF4};   /* HLT */
    setup_reset_test(prog, sizeof prog);
    machine_run(&m, 100u);
    TEST_ASSERT_EQUAL_HEX16(CODE_ORG + 1u, m.cpu.ip);
    machine_cpu_reset(&m);
    TEST_ASSERT_FALSE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX32(0xFFFFF0u, cpu_linear(&m.cpu, SEG_CS, m.cpu.ip));
    machine_run(&m, 100u);
    check_cpu_reset_kept_state();
}

/* ---- the whole machine: BIOS, drive, CGA text card (H1 task 3) ---- */

/* The boot sector test program (tools/mktestprogs.py, testprog_boot_ok) on A: boots on the AT with the real BIOS ROM
 * and writes "BOOT OK" (white on blue) to row 12 of the text screen, which is the CGA card's text memory
 * (character, attribute pairs at B8000h). */
static uint8_t boot_image[1474560u];

static void test_at_boots_testprog_to_cga_text(void)
{
    static machine_t bm;
    static bios_t bb;
    memset(ram, 0, sizeof ram);
    memset(boot_image, 0, sizeof boot_image);
    memcpy(boot_image, testprog_boot_ok, 512u);
    machine_config_t cfg = {EXT_DEFAULT_SIZE, test_cga_card()};
    machine_mem_t mem = {ram, rp2at_bios_rom, ext};
    TEST_ASSERT_TRUE(machine_init(&bm, &cfg, &mem));
    blockdev_ram_t st;
    blockdev_t bd;
    blockdev_ram_init(&bd, &st, boot_image, sizeof boot_image);
    machine_attach_drive(&bm, 0u, &bd);
    bios_init(&bb, &bm);
    machine_run(&bm, 2000000u);
    TEST_ASSERT_TRUE(bm.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(0x0000u, bm.cpu.sreg[SEG_CS]);   /* halted in the boot sector's own loop */
    static const char msg[] = "BOOT OK";
    const uint32_t row12 = 12u * 160u;
    for (unsigned i = 0; i < sizeof msg - 1u; i++) {
        TEST_ASSERT_EQUAL_HEX8((uint8_t)msg[i], test_cga_text(row12 + i * 2u));
        TEST_ASSERT_EQUAL_HEX8(0x1Fu, test_cga_text(row12 + i * 2u + 1u));
    }
    /* the same through the CPU's view of B800h, and the card's snapshot */
    TEST_ASSERT_EQUAL_HEX16(0x1F00u | 'B', machine_peek16(&bm, 0xB8000u + row12));
    TEST_ASSERT_EQUAL_HEX8(3u, machine_peek8(&bm, BIOS_BDA + BDA_VIDEO_MODE));
    ru_text_snap_t snap;
    ru_cga_card_snapshot(test_cga_state(), &snap);
    TEST_ASSERT_EQUAL_UINT8('B', snap.ch[12][0]);
    TEST_ASSERT_EQUAL_UINT8(0x1Fu, snap.at[12][0]);
    TEST_ASSERT_EQUAL_UINT8('K', snap.ch[12][6]);
}

/* ---- debug port E9h ---- */

static uint8_t dbg_buf[16];
static unsigned dbg_len;
static void dbg_fn(void *ctx, uint8_t ch)
{
    TEST_ASSERT_TRUE(ctx == &dbg_len);
    if (dbg_len < sizeof dbg_buf)
        dbg_buf[dbg_len++] = ch;
}

/* MOV AL,'A'; OUT E9h,AL; IN AL,E9h; OUT E9h,AL; MOV AX,4342h; OUT E9h,AX (low byte); HLT */
static const uint8_t e9_prog[] = {0xB0, 'A', 0xE6, 0xE9, 0xE4, 0xE9, 0xE6, 0xE9, 0xB8, 0x42, 0x43, 0xE7, 0xE9, 0xF4};

static void test_at_debug_port(void)
{
    setup_at(e9_prog, sizeof e9_prog);
    dbg_len = 0u;
    machine_set_debug_port(&m, dbg_fn, &dbg_len);
    machine_run(&m, 400u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_UINT(3u, dbg_len);
    TEST_ASSERT_EQUAL_HEX8('A', dbg_buf[0]);
    TEST_ASSERT_EQUAL_HEX8(0xE9u, dbg_buf[1]);
    TEST_ASSERT_EQUAL_HEX8('B', dbg_buf[2]);
}

/* Without a callback the bytes are dropped (IN still answers E9h). */
static void test_at_debug_port_none(void)
{
    setup_at(e9_prog, sizeof e9_prog);
    machine_run(&m, 400u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    TEST_ASSERT_EQUAL_HEX16(0x4342u, m.cpu.r[REG_AX]);
    TEST_ASSERT_EQUAL_HEX8(0xE9u, io_in(0xE9u));
}

void run_machine_at_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_cpu_a20_policy);
    RUN_TEST(test_config_rejects);
    RUN_TEST(test_at_extended_memory);
    RUN_TEST(test_at_rom_alias);
    RUN_TEST(test_at_reset_entry);
    RUN_TEST(test_at_a20_gate);
    RUN_TEST(test_at_port92);
    RUN_TEST(test_at_code_in_extended_memory);
    RUN_TEST(test_at_bus_backend);
    RUN_TEST(test_at_key_to_8042);
    RUN_TEST(test_at_key_interrupt);
    RUN_TEST(test_at_port61);
    RUN_TEST(test_at_kbc_a20);
    RUN_TEST(test_at_key_delay);
    RUN_TEST(test_at_key_mod_hold);
    RUN_TEST(test_at_key_mod_backlog);
    RUN_TEST(test_at_key_buffer_full);
    RUN_TEST(test_at_key_break_hold);
    RUN_TEST(test_at_reply_pacing);
    RUN_TEST(test_at_cmos_ports);
    RUN_TEST(test_at_cmos_clock_runs);
    RUN_TEST(test_at_cmos_periodic_event);
    RUN_TEST(test_at_slave_pic);
    RUN_TEST(test_at_rtc_interrupt_int70);
    RUN_TEST(test_at_dma_page_registers);
    RUN_TEST(test_at_triple_fault_resets_cpu);
    RUN_TEST(test_at_kbc_reset);
    RUN_TEST(test_at_port92_reset);
    RUN_TEST(test_machine_cpu_reset);
    RUN_TEST(test_at_boots_testprog_to_cga_text);
    RUN_TEST(test_at_debug_port);
    RUN_TEST(test_at_debug_port_none);
}
