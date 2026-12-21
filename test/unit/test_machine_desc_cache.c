/* test/unit/test_machine_desc_cache.c - the machine's guest memory writers (machine_poke8/16, machine_copy_in) keep
 * the CPU's descriptor cache right. GDT at 80000h in conventional RAM, selector 10h, set up through the CPU fields as
 * after LGDT (+ cpu_desc_cache_flush). */
#include <string.h>

#include "rp2atu/cpu.h"
#include "rp2atu/cpu_internal.h"
#include "rp2atu/machine.h"
#include "test_cga_card_helper.h"
#include "test_suites.h"
#include "unity.h"

static uint8_t ram[MACHINE_RAM_SIZE];
static uint8_t rom[MACHINE_ROM_SIZE];
static machine_t m;

static void setup_gdt(void)
{
    memset(ram, 0, sizeof ram);
    memset(rom, 0xFF, sizeof rom);
    machine_config_t cfg = {0u, test_cga_card()};
    machine_mem_t mem = {ram, rom, NULL};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    static const uint8_t d10[8] = {0xFF, 0xFF, 0x00, 0x00, 0x07, 0x93, 0x00, 0x00}; /* data 70000h */
    memcpy(&ram[0x80010u], d10, sizeof d10);
    m.cpu.gdtr_base = 0x80000u;
    m.cpu.gdtr_limit = 0x0017u;
    cpu_desc_cache_flush(&m.cpu);
    cpu_desc_t d;
    TEST_ASSERT_TRUE(cpu_286_fetch_desc(&m.cpu, 0x10u, &d));
    TEST_ASSERT_TRUE(cpu_286_fetch_desc(&m.cpu, 0x10u, &d)); /* cached now */
    TEST_ASSERT_EQUAL_UINT32(1u, m.cpu.dc.stats.hits);
}

static uint32_t base_10(void)
{
    cpu_desc_t d;
    TEST_ASSERT_TRUE(cpu_286_fetch_desc(&m.cpu, 0x10u, &d));
    return cpu_desc_base(&d);
}

static void test_poke8(void)
{
    setup_gdt();
    machine_poke8(&m, 0x80014u, 0x06u);
    TEST_ASSERT_EQUAL_HEX32(0x060000u, base_10());
}

static void test_poke16(void)
{
    setup_gdt();
    machine_poke16(&m, 0x80013u, 0x0500u); /* base 15..8 = 00, base 23..16 = 05 */
    TEST_ASSERT_EQUAL_HEX32(0x050000u, base_10());
}

static void test_copy_in(void)
{
    setup_gdt();
    static const uint8_t d10[8] = {0xFF, 0xFF, 0x00, 0x80, 0x04, 0x93, 0x00, 0x00}; /* data 48000h */
    machine_copy_in(&m, 0x80010u, d10, sizeof d10);
    TEST_ASSERT_EQUAL_HEX32(0x048000u, base_10());
}

void run_machine_desc_cache_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_poke8);
    RUN_TEST(test_poke16);
    RUN_TEST(test_copy_in);
}
