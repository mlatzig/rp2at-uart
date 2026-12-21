/* test/unit/test_rt.c - the real-time coupling rt (rp2atu/rt.h, AT only) driven by a simulated
 * wall clock. The machine-level external-time and key-delay tests live in test_machine_at.c.
 *
 * Simulated clock: now_us = base_us + (machine_cycles - c0) * 1e6 / cpu_hz - i.e. a CPU running at cpu_hz in wall
 * time; the wait hook moves base_us forward (time passes without CPU cycles, as during a HLT wait or a block). */
#include <stdio.h>
#include <string.h>

#include "rp2atu/bios.h"
#include "rp2atu/bios_rom.h"
#include "rp2atu/cpu_internal.h"
#include "rp2atu/machine.h"
#include "rp2atu/rt.h"
#include "test_cga_card_helper.h"
#include "test_suites.h"
#include "unity.h"

static uint8_t ram[MACHINE_RAM_SIZE];
static uint8_t rom[MACHINE_ROM_SIZE];
static machine_t m;
static rt_t rt;

#define CODE_ORG 0x0100u
#define RESULT 0x0500u
#define CPU_HZ 4772727u
#define AT_HZ 6000000u        /* turbo off: nominal AT clock */

typedef struct {
    machine_t *m;
    uint64_t base_us;
    uint64_t hz;
    uint64_t c0;
    uint32_t waits;
} simclock_t;
static simclock_t sim;

static uint64_t sim_now(void *ctx)
{
    simclock_t *s = ctx;
    return s->base_us + (machine_cycles(s->m) - s->c0) * 1000000u / s->hz;
}

static void sim_wait(void *ctx, uint64_t until)
{
    simclock_t *s = ctx;
    uint64_t now = sim_now(s);
    if (until > now)
        s->base_us += until - now;
    s->waits++;
}

static uint16_t rd16_ram(uint32_t a) { return (uint16_t)(ram[a] | (ram[a + 1u] << 8)); }

static void set_ivt(uint8_t vector, uint16_t off)
{
    ram[vector * 4u + 0u] = (uint8_t)off;
    ram[vector * 4u + 1u] = (uint8_t)(off >> 8);
    ram[vector * 4u + 2u] = 0u;
    ram[vector * 4u + 3u] = 0u;
}

static void setup(const uint8_t *code, size_t n)
{
    memset(ram, 0, sizeof ram);
    memset(rom, 0xF4, sizeof rom);
    static const uint8_t reset_jump[] = {0xEA, 0x00, 0x01, 0x00, 0x00}; /* JMP FAR 0000:0100 */
    memcpy(&rom[0xFFF0], reset_jump, sizeof reset_jump);
    if (code != NULL)
        memcpy(&ram[CODE_ORG], code, n);
    machine_config_t cfg = {0u, test_cga_card()};
    machine_mem_t mem = {ram, rom, NULL};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
}

/* Machine in real-time mode with a simulated CPU of cpu_hz. */
static void setup_rt(const uint8_t *code, size_t n, uint64_t cpu_hz)
{
    setup(code, n);
    memset(&sim, 0, sizeof sim);
    sim.m = &m;
    sim.base_us = 1000000u; /* not 0: the epoch must not matter */
    sim.hz = cpu_hz;
    sim.c0 = machine_cycles(&m);
    rt_init(&rt, &m, sim_now, &sim);
    rt_set_wait(&rt, sim_wait);
}

/* Runs rt steps until the simulated wall clock has advanced by us; returns the number of steps. */
static uint32_t run_wall(uint64_t us, uint32_t max_cycles)
{
    uint64_t end = sim_now(&sim) + us;
    uint32_t steps = 0;
    while (sim_now(&sim) < end) {
        rt_step(&rt, max_cycles);
        steps++;
    }
    return steps;
}

/* PIC init as the BIOS does for a single master (ICW1 13h, ICW2 08h, ICW4 09h), then OCW1 = imr; SS:SP = 0000:7C00. */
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

/* BIOS rate (PIT channel 0 mode 3, divisor 0), timer handler counting; HLT or busy main loop. */
static void timer_program(bool use_hlt, uint8_t *code, size_t *n)
{
    const uint8_t c[] = {
        PIC_INIT(0xFE),
        0xB0, 0x36, 0xE6, 0x43,                         /* channel 0, lo/hi, mode 3, binary */
        0xB0, 0x00, 0xE6, 0x40, 0xB0, 0x00, 0xE6, 0x40, /* divisor 0 = 65536 */
        0xFB,                                           /* STI */
        use_hlt ? 0xF4 : 0x90, 0xEB, 0xFD,              /* HLT (or NOP); JMP back */
    };
    memcpy(code, c, sizeof c);
    *n = sizeof c;
}

/* 18.2065 Hz plus the edge of the control word itself (see test_machine.c). */
static uint32_t expected_ticks_us(uint64_t us)
{
    uint64_t pit_ticks = us * 1193182u / 1000000u;
    return (uint32_t)(1u + pit_ticks / 65536u);
}

static uint16_t timer_count_rt(uint64_t cpu_hz, bool use_hlt, uint64_t us)
{
    uint8_t code[64];
    size_t n;
    timer_program(use_hlt, code, &n);
    setup_rt(code, n, cpu_hz);
    install_timer_handler();
    run_wall(us, 1000u);
    return rd16_ram(RESULT);
}

#define KBD_BUF 0x0520u
#define KBD_PTR 0x0510u
#define MAX_EV 16
static uint64_t ev_time[MAX_EV];
static uint8_t ev_val[MAX_EV];
static int ev_n;

/* Hook at OUT EEh: records the device time and AL (a scancode = handler entry, 00h = right after the ack). */
static void kbd_hook(void *ctx, machine_t *mm)
{
    (void)ctx;
    if (ev_n < MAX_EV) {
        ev_time[ev_n] = machine_device_time(mm);
        ev_val[ev_n] = (uint8_t)mm->cpu.r[REG_AX];
        ev_n++;
    }
}

/* INT 09h handler at 0000:0300: reads 60h (the 8042 acknowledge), reports it, stores it, reports 00h, EOI. */
static void install_kbd_handler(void)
{
    static const uint8_t h[] = {
        0x50, 0x53,             /* PUSH AX; PUSH BX */
        0xE4, 0x60,             /* IN AL,60h (empties the 8042's output buffer: the 1 ms to the next code start) */
        0xE6, 0xEE,             /* OUT EEh,AL (hook: handler entry) */
        0x8B, 0x1E, 0x10, 0x05, /* MOV BX,[0510h] */
        0x88, 0x07,             /* MOV [BX],AL */
        0xFF, 0x06, 0x10, 0x05, /* INC WORD [0510h] */
        0xB0, 0x00,             /* MOV AL,0 */
        0xE6, 0xEE,             /* OUT EEh,AL (hook: after the read) */
        0xB0, 0x20, 0xE6, 0x20, /* EOI */
        0x5B, 0x58, 0xCF,       /* POP BX; POP AX; IRET */
    };
    memcpy(&ram[0x0300], h, sizeof h);
    set_ivt(0x09u, 0x0300u);
    ram[KBD_PTR] = (uint8_t)KBD_BUF;
    ram[KBD_PTR + 1u] = (uint8_t)(KBD_BUF >> 8);
    ev_n = 0;
    machine_set_bios(&m, kbd_hook, NULL);
}

/* IRQ1 only; STI; HLT loop. */
static const uint8_t kbd_main[] = {
    PIC_INIT(0xFD),
    0xFB, 0xF4, 0xEB, 0xFD, /* STI; HLT; JMP back */
};

/* Checks the handler's record: 1Eh, 9Eh arrived in order, the second latched at least 1 ms after the read of the
 * first (and not much later than that: max_late device cycles). */
static void check_key_gaps(uint64_t max_late)
{
    TEST_ASSERT_EQUAL_HEX8(0x1Eu, ram[KBD_BUF + 0u]);
    TEST_ASSERT_EQUAL_HEX8(0x9Eu, ram[KBD_BUF + 1u]);
    TEST_ASSERT_EQUAL_HEX16(KBD_BUF + 2u, rd16_ram(KBD_PTR));
    TEST_ASSERT_EQUAL_INT(4, ev_n);
    static const uint8_t want[] = {0x1Eu, 0x00u, 0x9Eu, 0x00u};
    for (int i = 0; i < 4; i++)
        TEST_ASSERT_EQUAL_HEX8(want[i], ev_val[i]);
    uint64_t ack = ev_time[1]; /* recorded a few cycles after the 60h read itself: conservative */
    uint64_t latched = ev_time[2];
    TEST_ASSERT_TRUE(latched > ack);
    TEST_ASSERT_TRUE_MESSAGE(latched - ack >= MACHINE_KEY_DELAY_CYCLES, "next code earlier than 1 ms");
    TEST_ASSERT_TRUE_MESSAGE(latched - ack <= MACHINE_KEY_DELAY_CYCLES + max_late, "next code too late");
}

static void test_key_delay_real_time(void)
{
    setup_rt(kbd_main, sizeof kbd_main, 10u * CPU_HZ);
    install_kbd_handler();
    machine_set_key_delay(&m, true);
    run_wall(200u, 1000u); /* PIC set up, CPU in the HLT loop */
    TEST_ASSERT_EQUAL_INT(0, ev_n);
    machine_key(&m, 0x1Eu);
    machine_key(&m, 0x9Eu);
    run_wall(5000u, 1000u);
    check_key_gaps(2000u);
}

/* ---- rt: timer rate independent of the CPU speed ---- */

static void test_rt_timer_rate_nominal_cpu(void)
{
    uint64_t us = 5000000u;
    TEST_ASSERT_UINT_WITHIN(1u, expected_ticks_us(us), timer_count_rt(CPU_HZ, false, us));
    TEST_ASSERT_UINT_WITHIN(1u, expected_ticks_us(us), timer_count_rt(CPU_HZ, true, us));
}

static void test_rt_timer_rate_fast_cpu(void)
{
    uint64_t us = 5000000u;
    TEST_ASSERT_EQUAL_UINT32(92u, expected_ticks_us(us));
    TEST_ASSERT_UINT_WITHIN(1u, expected_ticks_us(us), timer_count_rt(10u * CPU_HZ, false, us));
    TEST_ASSERT_TRUE(machine_cycles(&m) > 40u * CPU_HZ); /* turbo: the CPU ran free, ~10x */
    TEST_ASSERT_UINT_WITHIN(1u, expected_ticks_us(us), timer_count_rt(10u * CPU_HZ, true, us));
}

static void test_rt_timer_rate_slow_cpu(void)
{
    uint64_t us = 5000000u;
    TEST_ASSERT_UINT_WITHIN(1u, expected_ticks_us(us), timer_count_rt(1000000u, false, us));
    TEST_ASSERT_TRUE(machine_cycles(&m) < 6u * 1000000u);
    TEST_ASSERT_UINT_WITHIN(1u, expected_ticks_us(us), timer_count_rt(1000000u, true, us));
}

/* Device time tracks the wall clock: after 2 s, about 2 s of device cycles, whatever the CPU did. */
static void test_rt_device_time_follows_wall(void)
{
    uint8_t code[64];
    size_t n;
    timer_program(false, code, &n);
    setup_rt(code, n, 7u * CPU_HZ);
    uint64_t d0 = machine_device_time(&m);
    run_wall(2000000u, 1000u);
    uint64_t d = machine_device_time(&m) - d0;
    TEST_ASSERT_UINT64_WITHIN(2u * CPU_HZ / 1000u, 2u * (uint64_t)CPU_HZ, d); /* within 1 ms */
}

/* ---- rt: turbo off ---- */

/* Turbo off holds the nominal 6 MHz of the IBM 5170 (6 / 4.7727 CPU cycles per device cycle):
 * the CPU budget per wall-clock second is 6 000 000 +- 0.1 %, the devices still follow the wall clock. */
static void test_rt_turbo_off_at_holds_6_mhz(void)
{
    uint8_t code[64];
    size_t n;
    timer_program(false, code, &n);
    setup_rt(code, n, 50000000u); /* a CPU much faster than the AT */
    install_timer_handler();
    rt_set_turbo(&rt, false);
    run_wall(500000u, 1000u); /* settle */
    uint64_t c0 = machine_cycles(&m);
    uint64_t t0 = sim_now(&sim);
    run_wall(2000000u, 1000u);
    uint64_t dc = machine_cycles(&m) - c0;
    uint64_t dt = sim_now(&sim) - t0;
    uint64_t hz = dc * 1000000u / dt;
    TEST_ASSERT_UINT64_WITHIN(6000u, 6000000u, hz); /* 6 MHz +- 0.1 % */
    rt_stats_t st;
    rt_stats(&rt, &st);
    TEST_ASSERT_UINT32_WITHIN(6000u, 6000000u, st.cycles_per_s);
    TEST_ASSERT_UINT_WITHIN(1u, expected_ticks_us(2500000u), rd16_ram(RESULT)); /* 18.2 Hz by the wall clock */
    /* turbo on: the CPU runs free again */
    rt_set_turbo(&rt, true);
    c0 = machine_cycles(&m);
    run_wall(1000000u, 1000u);
    TEST_ASSERT_TRUE(machine_cycles(&m) - c0 > 40000000u);
}

/* Turbo off with HLT: halted time is not made up afterwards by a sprint. */
static void test_rt_turbo_off_hlt_no_sprint(void)
{
    uint8_t code[64];
    size_t n;
    timer_program(true, code, &n);
    setup_rt(code, n, 50000000u);
    install_timer_handler();
    rt_set_turbo(&rt, false);
    run_wall(1000000u, 1000u);
    /* mostly halted: far fewer cycles than 6 M, and the timer is exact */
    TEST_ASSERT_TRUE(machine_cycles(&m) < CPU_HZ / 4u);
    TEST_ASSERT_UINT_WITHIN(1u, expected_ticks_us(1000000u), rd16_ram(RESULT));
}

/* ---- rt: HLT does not spin ---- */

static void test_rt_hlt_waits_for_next_event(void)
{
    uint8_t code[64];
    size_t n;
    timer_program(true, code, &n);
    setup_rt(code, n, 10u * CPU_HZ);
    install_timer_handler();
    uint32_t steps = run_wall(1000000u, 1000u);
    rt_stats_t st;
    rt_stats(&rt, &st);
    TEST_ASSERT_TRUE(st.halt_waits > 30u);
    /* about one step per PIT edge (36/s) plus one per halt-wait limit (1 ms) - not a spin */
    TEST_ASSERT_TRUE_MESSAGE(steps <= 1200u, "HLT spins");
    TEST_ASSERT_UINT_WITHIN(1u, expected_ticks_us(1000000u), rd16_ram(RESULT));
}

static void test_rt_cli_hlt_waits_at_most_1ms(void)
{
    static const uint8_t code[] = {0xFA, 0xF4}; /* CLI; HLT */
    setup_rt(code, sizeof code, CPU_HZ);
    uint64_t t0 = sim_now(&sim);
    rt_step(&rt, 1000u); /* runs into the HLT */
    rt_step(&rt, 1000u);
    uint64_t dt = sim_now(&sim) - t0;
    TEST_ASSERT_TRUE(dt <= 2u * RT_HALT_WAIT_MAX_US + 100u);
    TEST_ASSERT_TRUE(dt >= RT_HALT_WAIT_MAX_US);
}

/* ---- rt: catch-up after a block ---- */

static uint64_t block_us;
static int block_calls;
/* BIOS hook standing in for a blocking INT 13h: the wall clock jumps by block_us, then rt_after_block. */
static void block_hook(void *ctx, machine_t *mm)
{
    (void)ctx;
    (void)mm;
    block_calls++;
    sim.base_us += block_us;
    rt_after_block(&rt);
}

/* Timer program that does one OUT EEh (the "INT 13h") after about 0.5 s of busy looping, then loops forever. */
static uint16_t timer_with_block(uint64_t cpu_hz, uint64_t blk, uint64_t total_us)
{
    const uint8_t code[] = {
        PIC_INIT(0xFE),
        0xB0, 0x36, 0xE6, 0x43,
        0xB0, 0x00, 0xE6, 0x40, 0xB0, 0x00, 0xE6, 0x40,
        0xFB,
        0x83, 0x3E, 0x00, 0x05, 0x09,       /* wait: CMP WORD [0500h],9 */
        0x72, 0xF9,                         /* JB wait */
        0xE6, 0xEE,                         /* OUT EEh,AL - the block */
        0xEB, 0xFE,                         /* JMP $ */
    };
    setup_rt(code, sizeof code, cpu_hz);
    install_timer_handler();
    block_us = blk;
    block_calls = 0;
    machine_set_bios(&m, block_hook, NULL);
    run_wall(total_us, 1000u);
    TEST_ASSERT_EQUAL_INT(1, block_calls);
    return rd16_ram(RESULT);
}

static void test_rt_catch_up_short_block_loses_nothing(void)
{
    uint64_t total = 3000000u;
    uint16_t n = timer_with_block(4u * CPU_HZ, 600000u, total); /* 0.6 s block inside 3 s */
    TEST_ASSERT_UINT_WITHIN(1u, expected_ticks_us(total), n);
    rt_stats_t st;
    rt_stats(&rt, &st);
    TEST_ASSERT_EQUAL_UINT32(0u, st.drops);
    TEST_ASSERT_EQUAL_UINT32(1u, st.blocks);
}

static void test_rt_catch_up_long_block_capped_at_1s(void)
{
    uint64_t total = 5000000u;
    uint16_t n = timer_with_block(4u * CPU_HZ, 3000000u, total); /* 3 s block: 2 s dropped */
    rt_stats_t st;
    rt_stats(&rt, &st);
    TEST_ASSERT_EQUAL_UINT32(1u, st.drops);
    TEST_ASSERT_UINT64_WITHIN(1000u, 2000000u, st.dropped_us);
    TEST_ASSERT_UINT_WITHIN(1u, expected_ticks_us(total - 2000000u), n);
    /* afterwards the devices are level with the wall clock again (minus the dropped time) */
    uint64_t wall_dev = (sim_now(&sim) - 1000000u - 2000000u) * 105u / 22u;
    TEST_ASSERT_UINT64_WITHIN(CPU_HZ / 1000u, wall_dev, machine_device_time(&m));
}

/* Back-to-back blocks (board: TRKREAD reading 160 tracks lost about 60 % of the timer ticks): a guest
 * that blocks again right after every block (100 ms each, i.e. ~2 ticks) keeps all its ticks - the slice ends at the
 * block and the backlog is replayed with small budgets before the guest's own code runs on (rt.h, decision 3).
 * Before, the guest ran on with full budgets, reached the next block before the backlog was serviced, and the
 * backlog grew to the 1 s cap (drops). */
static void back_to_back_check(int min_blocks)
{
    rt_stats_t st;
    rt_stats(&rt, &st);
    TEST_ASSERT_EQUAL_UINT32(0u, st.drops);
    TEST_ASSERT_TRUE(block_calls >= min_blocks);
    /* every PIT period of the device time got its tick, and the devices lag the wall clock by at most one block (the
     * backlog of the last block may still be in replay) */
    uint64_t dev_us = machine_device_time(&m) * 22u / 105u;
    TEST_ASSERT_UINT_WITHIN(1u, expected_ticks_us(dev_us), rd16_ram(RESULT));
    uint64_t wall_us = sim_now(&sim) - 1000000u;
    TEST_ASSERT_TRUE(wall_us >= dev_us);
    TEST_ASSERT_TRUE(wall_us - dev_us <= block_us + 1000u);
}

static void test_rt_catch_up_back_to_back_blocks_keep_ticks(void)
{
    const uint8_t code[] = {
        PIC_INIT(0xFE),
        0xB0, 0x36, 0xE6, 0x43,
        0xB0, 0x00, 0xE6, 0x40, 0xB0, 0x00, 0xE6, 0x40,
        0xFB,
        0xE6, 0xEE,                         /* again: OUT EEh,AL - a 100 ms block */
        0xEB, 0xFC,                         /* JMP again */
    };
    setup_rt(code, sizeof code, 4u * CPU_HZ);
    install_timer_handler();
    block_us = 100000u;
    block_calls = 0;
    machine_set_bios(&m, block_hook, NULL);
    run_wall(3000000u, 1000u);
    back_to_back_check(25);
}

/* The same with larger slices (the firmware's slice size). */
static void test_rt_catch_up_back_to_back_blocks_large_slices(void)
{
    const uint8_t code[] = {
        PIC_INIT(0xFE),
        0xB0, 0x36, 0xE6, 0x43,
        0xB0, 0x00, 0xE6, 0x40, 0xB0, 0x00, 0xE6, 0x40,
        0xFB,
        0xE6, 0xEE,
        0xEB, 0xFC,
    };
    setup_rt(code, sizeof code, 4u * CPU_HZ);
    install_timer_handler();
    block_us = 100000u;
    block_calls = 0;
    machine_set_bios(&m, block_hook, NULL);
    run_wall(3000000u, 8000u);
    back_to_back_check(25);
}

/* The catch-up hands the guest every tick separately: a backlog of 0.9 s (16 ticks) is serviced one by one (the
 * counter rises by 16, not by 1) right after the block. */
static void test_rt_catch_up_delivers_ticks_one_by_one(void)
{
    const uint8_t code[] = {
        PIC_INIT(0xFE),
        0xB0, 0x36, 0xE6, 0x43,
        0xB0, 0x00, 0xE6, 0x40, 0xB0, 0x00, 0xE6, 0x40,
        0xFB,
        0xEB, 0xFE,
    };
    setup_rt(code, sizeof code, 4u * CPU_HZ);
    install_timer_handler();
    run_wall(100000u, 1000u);
    uint16_t before = rd16_ram(RESULT);
    TEST_ASSERT_UINT_WITHIN(1u, expected_ticks_us(100000u), before);
    sim.base_us += 900000u; /* blocked outside a slice, just under the cap */
    rt_after_block(&rt);
    /* catch-up runs at CPU speed: 50 ms of wall time are plenty for 16 ticks at ~1000 cycles each */
    run_wall(50000u, 1000u);
    uint16_t after = rd16_ram(RESULT);
    TEST_ASSERT_UINT_WITHIN(1u, expected_ticks_us(1050000u), after); /* merged ticks would give ~before + 1 */
    TEST_ASSERT_TRUE((uint32_t)(after - before) >= 15u);
    rt_stats_t st;
    rt_stats(&rt, &st);
    TEST_ASSERT_EQUAL_UINT32(0u, st.drops);
}

/* ---- rt: catch-up with a long INT 1Ch handler ---- */

static bios_t bios;

/* Real BIOS (its INT 08h does STI, counts 40:6Ch, calls INT 1Ch and only then sends the EOI), booted in cycle mode to
 * its INT 19h key wait (HLT with IF = 1), then switched to real time. INT 1Ch: a LOOP-based delay of ~15 000 cycles by the core's
 * cycle table (LOOP = 5 cycles), i.e. ~15 slices of 1000 cycles - far longer than the 2 slices per tick catch-up used to grant. */
static void boot_bios_rt(uint64_t cpu_hz, bool long_1ch)
{
    memset(ram, 0, sizeof ram);
    machine_config_t cfg = {0u, test_cga_card()};
    machine_mem_t mem = {ram, rp2at_bios_rom, NULL};
    TEST_ASSERT_TRUE(machine_init(&m, &cfg, &mem));
    bios_init(&bios, &m);
    for (unsigned i = 0; i < 100u && !m.cpu.halted; i++) /* POST up to the "Boot failed" key wait (HLT, IF = 1) */
        machine_run(&m, 100000u);
    TEST_ASSERT_TRUE(m.cpu.halted);
    if (long_1ch) {
        static const uint8_t h[] = {0x51, 0xB9, 0xB8, 0x0B, 0xE2, 0xFE, 0x59, 0xCF}; /* PUSH CX; MOV CX,3000; LOOP $;
                                                                                      * POP CX; IRET */
        memcpy(&ram[0x0600], h, sizeof h);
        set_ivt(0x1Cu, 0x0600u);
    }
    memset(&sim, 0, sizeof sim);
    sim.m = &m;
    sim.base_us = 1000000u;
    sim.hz = cpu_hz;
    sim.c0 = machine_cycles(&m);
    rt_init(&rt, &m, sim_now, &sim);
    rt_set_wait(&rt, sim_wait);
}

static uint16_t bda_ticks(void) { return rd16_ram(BIOS_BDA + 0x6Cu); }

/* PIT channel 0 rising edges (BIOS divisor 65536, 262144 device cycles per period) between two device times. */
static uint32_t periods_between(uint64_t d0, uint64_t d1)
{
    return (uint32_t)(d1 / 262144u - d0 / 262144u);
}

static void test_rt_catch_up_long_int1c_handler_keeps_bda_ticks(void)
{
    boot_bios_rt(4u * CPU_HZ, true);
    run_wall(300000u, 1000u);
    uint16_t t0 = bda_ticks();
    uint64_t d0 = machine_device_time(&m);
    TEST_ASSERT_TRUE(t0 >= 4u); /* the clock runs in normal operation */
    sim.base_us += 900000u;     /* a 0.9 s block (below the cap) */
    rt_after_block(&rt);
    run_wall(500000u, 1000u);
    uint16_t t1 = bda_ticks();
    uint64_t d1 = machine_device_time(&m);
    rt_stats_t st;
    rt_stats(&rt, &st);
    TEST_ASSERT_EQUAL_UINT32(0u, st.drops);
    TEST_ASSERT_EQUAL_UINT32(0u, st.ticks_forced);
    TEST_ASSERT_UINT_WITHIN(1u, periods_between(d0, d1), (uint32_t)(uint16_t)(t1 - t0));
    TEST_ASSERT_TRUE(periods_between(d0, d1) >= 25u); /* 1.4 s of device time */
}

/* The same with a block beyond the cap: BDA ticks = elapsed PIT periods, which exclude the dropped time. */
static void test_rt_catch_up_long_handler_with_cap(void)
{
    boot_bios_rt(4u * CPU_HZ, true);
    run_wall(300000u, 1000u);
    uint16_t t0 = bda_ticks();
    uint64_t d0 = machine_device_time(&m);
    uint64_t w0 = sim_now(&sim);
    sim.base_us += 2500000u; /* 2.5 s block: 1.5 s dropped */
    rt_after_block(&rt);
    run_wall(500000u, 1000u);
    uint16_t t1 = bda_ticks();
    uint64_t d1 = machine_device_time(&m);
    rt_stats_t st;
    rt_stats(&rt, &st);
    TEST_ASSERT_EQUAL_UINT32(1u, st.drops);
    TEST_ASSERT_UINT64_WITHIN(1000u, 1500000u, st.dropped_us);
    TEST_ASSERT_UINT_WITHIN(1u, periods_between(d0, d1), (uint32_t)(uint16_t)(t1 - t0));
    /* elapsed wall time minus the dropped time, in periods (18.2 Hz) */
    uint64_t dev_wall = (sim_now(&sim) - w0 - st.dropped_us) * 105u / 22u;
    TEST_ASSERT_UINT_WITHIN(1u, (uint32_t)(dev_wall / 262144u), (uint32_t)(uint16_t)(t1 - t0));
}

/* A guest that never sends an EOI must not stall the catch-up: each held edge is delivered after the hold limit and
 * counted; the devices still catch up with the wall clock. */
static void test_rt_catch_up_hold_is_bounded(void)
{
    const uint8_t code[] = {
        PIC_INIT(0xFE),
        0xB0, 0x36, 0xE6, 0x43,
        0xB0, 0x00, 0xE6, 0x40, 0xB0, 0x00, 0xE6, 0x40,
        0xFB,
        0xEB, 0xFE,
    };
    setup_rt(code, sizeof code, 4u * CPU_HZ);
    static const uint8_t h[] = {0xFF, 0x06, 0x00, 0x05, 0xFB, 0xCF}; /* INC WORD [0500h]; STI; IRET - no EOI */
    memcpy(&ram[0x0200], h, sizeof h);
    set_ivt(0x08u, 0x0200u);
    run_wall(100000u, 1000u);
    sim.base_us += 900000u;
    rt_after_block(&rt);
    run_wall(1000000u, 1000u);
    rt_stats_t st;
    rt_stats(&rt, &st);
    TEST_ASSERT_TRUE(st.ticks_forced >= 10u);
    uint64_t wall_dev = (sim_now(&sim) - 1000000u) * 105u / 22u;
    TEST_ASSERT_UINT64_WITHIN(CPU_HZ / 1000u, wall_dev, machine_device_time(&m));
}

/* ---- rt: statistics, rate estimate, throttle lead ---- */

/* Turbo off at an idle (HLT) guest: executed cycles per second are low, "while running" reads 6 MHz. */
static void test_rt_stats_turbo_off_idle(void)
{
    uint8_t code[64];
    size_t n;
    timer_program(true, code, &n);
    setup_rt(code, n, 50000000u);
    install_timer_handler();
    rt_set_turbo(&rt, false);
    run_wall(2100000u, 1000u);
    rt_stats_t st;
    rt_stats(&rt, &st);
    TEST_ASSERT_TRUE(st.cycles_per_s < AT_HZ / 20u);
    /* +- 5 %: each short wake-up (~15 us) is throttled to whole microseconds, a few % of rounding at idle */
    TEST_ASSERT_UINT32_WITHIN(AT_HZ / 20u, AT_HZ, st.run_cycles_per_s);
    TEST_ASSERT_TRUE(st.busy_permille < 50u);
    /* busy guest, turbo off: all three agree on 6 MHz, busy ~100 % */
    timer_program(false, code, &n);
    setup_rt(code, n, 50000000u);
    install_timer_handler();
    rt_set_turbo(&rt, false);
    run_wall(2100000u, 1000u);
    rt_stats(&rt, &st);
    TEST_ASSERT_UINT32_WITHIN(AT_HZ / 100u, AT_HZ, st.cycles_per_s);
    TEST_ASSERT_UINT32_WITHIN(AT_HZ / 100u, AT_HZ, st.run_cycles_per_s);
    TEST_ASSERT_TRUE(st.busy_permille >= 990u);
}

/* A slice with a block in it is left out of the rate estimate: right after the block it still reads ~4x. */
static void test_rt_rate_estimate_ignores_block(void)
{
    const uint8_t code[] = {
        PIC_INIT(0xFE),
        0xB0, 0x36, 0xE6, 0x43,
        0xB0, 0x00, 0xE6, 0x40, 0xB0, 0x00, 0xE6, 0x40,
        0xFB,
        0x83, 0x3E, 0x00, 0x05, 0x03,       /* wait: CMP WORD [0500h],3 */
        0x72, 0xF9,                         /* JB wait */
        0xE6, 0xEE,                         /* OUT EEh,AL - the block */
        0xEB, 0xFE,                         /* JMP $ */
    };
    setup_rt(code, sizeof code, 4u * CPU_HZ);
    install_timer_handler();
    block_us = 300000u;
    block_calls = 0;
    machine_set_bios(&m, block_hook, NULL);
    while (block_calls == 0)
        rt_step(&rt, 1000u);
    rt_stats_t st;
    rt_stats(&rt, &st);
    TEST_ASSERT_UINT32_WITHIN(RT_RATE_ONE, 4u * RT_RATE_ONE, st.rate_q16);
    run_wall(5000u, 1000u);
    rt_stats(&rt, &st);
    TEST_ASSERT_UINT32_WITHIN(RT_RATE_ONE, 4u * RT_RATE_ONE, st.rate_q16);
}

/* A wait hook that returns early (only 10 us pass per call, as with constant input traffic). */
static void early_wait(void *ctx, uint64_t until)
{
    simclock_t *s = ctx;
    uint64_t now = sim_now(s);
    if (until > now)
        s->base_us += until - now < 10u ? until - now : 10u;
    s->waits++;
}

static void test_rt_turbo_off_lead_bounded_with_early_wait(void)
{
    uint8_t code[64];
    size_t n;
    timer_program(false, code, &n);
    setup_rt(code, n, 50000000u);
    install_timer_handler();
    rt_set_wait(&rt, early_wait);
    rt_set_turbo(&rt, false);
    uint64_t c0 = machine_cycles(&m);
    uint64_t t0 = sim_now(&sim);
    uint64_t max_lead = 0;
    while (sim_now(&sim) < t0 + 500000u) {
        rt_step(&rt, 1000u);
        uint64_t due = t0 + (machine_cycles(&m) - c0) * 1000000u / AT_HZ;
        uint64_t now = sim_now(&sim);
        if (due > now && due - now > max_lead)
            max_lead = due - now;
    }
    TEST_ASSERT_TRUE_MESSAGE(max_lead <= RT_THROTTLE_LEAD_US + 300u, "CPU lead not bounded");
    uint64_t hz = (machine_cycles(&m) - c0) * 1000000u / (sim_now(&sim) - t0);
    TEST_ASSERT_UINT64_WITHIN(AT_HZ / 50u, AT_HZ, hz);
}

/* ---- catch-up with an INT 1Ch handler that polls the CGA status before the EOI ---- */

/* vpoll: waits for the start of the vertical retrace (3DAh bit 3: 0 -> 1), up to one frame (~80 000 cycles). */
static const uint8_t vpoll_1ch[] = {
    0x50, 0x52, 0xBA, 0xDA, 0x03, /* PUSH AX; PUSH DX; MOV DX,3DAh */
    0xEC, 0xA8, 0x08, 0x75, 0xFB, /* w1: IN AL,DX; TEST AL,8; JNZ w1 */
    0xEC, 0xA8, 0x08, 0x74, 0xFB, /* w2: IN AL,DX; TEST AL,8; JZ w2 */
    0x5A, 0x58, 0xCF,             /* POP DX; POP AX; IRET */
};
/* hpoll8: 8 snow-avoidance waits (3DAh bit 0: wait while 1, then while 0). */
static const uint8_t hpoll8_1ch[] = {
    0x50, 0x51, 0x52, 0xBA, 0xDA, 0x03, 0xB9, 0x08, 0x00, /* PUSH AX/CX/DX; MOV DX,3DAh; MOV CX,8 */
    0xEC, 0xA8, 0x01, 0x75, 0xFB,                         /* w1: IN AL,DX; TEST AL,1; JNZ w1 */
    0xEC, 0xA8, 0x01, 0x74, 0xFB,                         /* w2: IN AL,DX; TEST AL,1; JZ w2 */
    0xE2, 0xF4,                                           /* LOOP w1 */
    0x5A, 0x59, 0x58, 0xCF,                               /* POP DX/CX/AX; IRET */
};

/* Real BIOS, the given INT 1Ch handler, a 0.9 s block after 0.3 s, then run until total_us of wall time. The BDA tick
 * count must reach >= 98 % of the PIT periods of the elapsed wall time minus the dropped time, and catch-up must be
 * complete at the end. */
static void poll_scenario(const uint8_t *h, size_t hn, uint64_t cpu_hz, bool turbo, uint64_t total_us)
{
    boot_bios_rt(cpu_hz, false);
    memcpy(&ram[0x0600], h, hn);
    set_ivt(0x1Cu, 0x0600u);
    rt_set_turbo(&rt, turbo);
    uint64_t w0 = sim_now(&sim);
    uint16_t t0 = bda_ticks();
    run_wall(300000u, 1000u);
    sim.base_us += 900000u;
    rt_after_block(&rt);
    run_wall(total_us - 300000u - 900000u, 1000u);
    uint16_t ticks = (uint16_t)(bda_ticks() - t0);
    rt_stats_t st;
    rt_stats(&rt, &st);
    uint64_t dev_wall = (sim_now(&sim) - w0 - st.dropped_us) * 105u / 22u;
    uint32_t periods = (uint32_t)(dev_wall / 262144u);
    char msg[96];
    snprintf(msg, sizeof msg, "BDA ticks %u of %u periods, forced %u", (unsigned)ticks, (unsigned)periods,
             (unsigned)st.ticks_forced);
    TEST_ASSERT_TRUE_MESSAGE((uint32_t)ticks * 100u >= periods * 98u, msg);
    TEST_ASSERT_TRUE_MESSAGE(ticks <= periods + 1u, msg);
    uint64_t wall = rt.dev0 + (sim_now(&sim) - 1000000u - st.dropped_us) * 105u / 22u;
    TEST_ASSERT_UINT64_WITHIN_MESSAGE(CPU_HZ / 1000u, wall, machine_device_time(&m), "catch-up not complete");
}

static void test_rt_catch_up_vpoll_turbo_on(void)
{
    poll_scenario(vpoll_1ch, sizeof vpoll_1ch, 4u * CPU_HZ, true, 2000000u);
}

static void test_rt_catch_up_hpoll8_turbo_on(void)
{
    poll_scenario(hpoll8_1ch, sizeof hpoll8_1ch, 4u * CPU_HZ, true, 2000000u);
    poll_scenario(hpoll8_1ch, sizeof hpoll8_1ch, 12u * CPU_HZ / 10u, true, 10000000u);
}

static void test_rt_catch_up_vpoll_turbo_off_30s(void)
{
    poll_scenario(vpoll_1ch, sizeof vpoll_1ch, 4u * CPU_HZ, false, 30000000u);
}

static void test_rt_catch_up_hpoll8_turbo_off(void)
{
    poll_scenario(hpoll8_1ch, sizeof hpoll8_1ch, 4u * CPU_HZ, false, 10000000u);
}

/* ---- rt: catch-up must not nest a timer handler that runs on after its EOI ---- */

/* Windows 3.x standard mode (DOSX) reflects IRQ0 through a mode switch and unwinds for ~10 000 cycles after the EOI
 * with IF = 1; after a 1.2 s stall of the board's main loop the catch-up handed it the next tick right at each EOI,
 * the reflections nested until DOSX crashed. Stand-in: an INT 08h handler that counts its nesting depth (DEPTH, the
 * maximum in MAX_DEPTH), counts the ticks (RESULT) and loops ~16 000 cycles with IF = 1 - after the EOI (early) or
 * half before and half after it (late, like the BIOS INT 08h calling INT 1Ch). At 4.77 MHz the handler takes ~3 ms of a
 * 55 ms tick period, so on real hardware it never nests. */
#define DEPTH 0x0502u
#define MAX_DEPTH 0x0504u

static void install_unwinding_handler(bool late_eoi)
{
    static const uint8_t head[] = {
        0x50, 0x51,             /* PUSH AX; PUSH CX */
        0xFF, 0x06, 0x02, 0x05, /* INC WORD [DEPTH] */
        0xA1, 0x02, 0x05,       /* MOV AX,[DEPTH] */
        0x3B, 0x06, 0x04, 0x05, /* CMP AX,[MAX_DEPTH] */
        0x76, 0x03,             /* JBE +3 */
        0xA3, 0x04, 0x05,       /* MOV [MAX_DEPTH],AX */
        0xFF, 0x06, 0x00, 0x05, /* INC WORD [RESULT] */
    };
    static const uint8_t eoi[] = {0xB0, 0x20, 0xE6, 0x20};             /* MOV AL,20h; OUT 20h,AL */
    static const uint8_t sti[] = {0xFB};                               /* STI */
    static const uint8_t loop_full[] = {0xB9, 0xD0, 0x07, 0xE2, 0xFE}; /* MOV CX,2000; LOOP $ */
    static const uint8_t loop_half[] = {0xB9, 0xE8, 0x03, 0xE2, 0xFE}; /* MOV CX,1000; LOOP $ */
    static const uint8_t tail[] = {
        0xFF, 0x0E, 0x02, 0x05, /* DEC WORD [DEPTH] */
        0x59, 0x58, 0xCF,       /* POP CX; POP AX; IRET */
    };
    uint8_t h[64];
    size_t n = 0;
#define PUT(a) (memcpy(&h[n], (a), sizeof(a)), n += sizeof(a))
    PUT(head);
    if (late_eoi) {
        PUT(sti);
        PUT(loop_half);
        PUT(eoi);
        PUT(loop_half);
    } else {
        PUT(eoi);
        PUT(sti);
        PUT(loop_full);
    }
    PUT(tail);
#undef PUT
    memcpy(&ram[0x0700], h, n);
    set_ivt(0x08u, 0x0700u);
}

/* The catch-up has finished: the devices are level with the wall clock (sim epoch 1 s, nothing dropped), not merely
 * consistent with themselves. */
static void caught_up_check(void)
{
    uint64_t dev_us = machine_device_time(&m) * 22u / 105u;
    uint64_t wall_us = sim_now(&sim) - 1000000u;
    TEST_ASSERT_TRUE(wall_us >= dev_us);
    TEST_ASSERT_TRUE(wall_us - dev_us <= 2000u);
}

/* PIT channel 0 in mode pit_cw (34h = mode 2 as Windows sets it, 36h = mode 3 as the BIOS), 300 ms normal running, then
 * a 0.9 s stall of the caller's loop (as_block: reported through rt_after_block), 700 ms more. */
static void unwinding_case(uint8_t pit_cw, bool late_eoi, bool as_block, uint16_t max_depth)
{
    const uint8_t code[] = {
        PIC_INIT(0xFE),
        0xB0, pit_cw, 0xE6, 0x43,
        0xB0, 0x00, 0xE6, 0x40, 0xB0, 0x00, 0xE6, 0x40,
        0xFB,
        0xEB, 0xFE,
    };
    setup_rt(code, sizeof code, CPU_HZ);
    install_unwinding_handler(late_eoi);
    run_wall(300000u, 4000u);
    TEST_ASSERT_EQUAL_UINT16(1u, rd16_ram(MAX_DEPTH)); /* normal running: no nesting */
    sim.base_us += 900000u;
    if (as_block)
        rt_after_block(&rt);
    run_wall(700000u, 4000u);
    rt_stats_t st;
    rt_stats(&rt, &st);
    TEST_ASSERT_TRUE(rd16_ram(MAX_DEPTH) <= max_depth);
    TEST_ASSERT_EQUAL_UINT32(0u, st.drops);
    TEST_ASSERT_EQUAL_UINT32(0u, st.ticks_forced);
    /* every PIT period got its tick (merged or lost ticks would show here) */
    TEST_ASSERT_UINT_WITHIN(1u, expected_ticks_us(machine_device_time(&m) * 22u / 105u), rd16_ram(RESULT));
    caught_up_check();
}

static void test_rt_catch_up_no_nesting_mode2_stall(void) { unwinding_case(0x34, false, false, 1u); }
static void test_rt_catch_up_no_nesting_mode3_stall(void) { unwinding_case(0x36, false, false, 1u); }
/* After a stall the gap lets every handler unwind before the next tick: depth 1. After a block the first
 * RT_BLOCK_FREE_TICKS ticks come without the gap, each may arrive while the previous one unwinds: depth up to that. */
static void test_rt_catch_up_no_nesting_mode2_block(void)
{
    unwinding_case(0x34, false, true, (uint16_t)RT_BLOCK_FREE_TICKS);
}
static void test_rt_catch_up_no_nesting_mode3_block(void)
{
    unwinding_case(0x36, false, true, (uint16_t)RT_BLOCK_FREE_TICKS);
}
/* Late EOI in PIT mode 2: the falling edge precedes the rising one by one PIT clock - the hold of the edge while
 * IRQ0 is in service is bounded in guest cycles, so no tick is forced (a distance-based hold forced 8 of them and
 * lost 8). */
static void test_rt_catch_up_late_eoi_mode2(void)
{
    unwinding_case(0x34, true, false, 1u);
}

/* A guest idling in HLT (DOS prompt: STI; HLT) with the unwinding handler: a halted CPU runs no cycles, so the EOI gap
 * must end there - otherwise every catch-up tick spins RT_HOLD_MAX_STEPS steps with the device time frozen. */
static void test_rt_catch_up_hlt_idle_no_spin(void)
{
    const uint8_t code[] = {
        PIC_INIT(0xFE),
        0xB0, 0x34, 0xE6, 0x43,
        0xB0, 0x00, 0xE6, 0x40, 0xB0, 0x00, 0xE6, 0x40,
        0xFB,
        0xF4, 0xEB, 0xFD, /* HLT; JMP back */
    };
    setup_rt(code, sizeof code, CPU_HZ);
    install_unwinding_handler(false);
    run_wall(300000u, 4000u);
    sim.base_us += 900000u; /* 16 ticks behind */
    uint32_t steps = run_wall(200000u, 4000u);
    rt_stats_t st;
    rt_stats(&rt, &st);
    TEST_ASSERT_TRUE(steps <= 1000u); /* ~200 halt waits + a few steps per tick (spinning: > 16 000) */
    TEST_ASSERT_EQUAL_UINT32(0u, st.drops);
    TEST_ASSERT_EQUAL_UINT32(0u, st.gaps_cut);
    TEST_ASSERT_EQUAL_UINT16(1u, rd16_ram(MAX_DEPTH));
    TEST_ASSERT_UINT_WITHIN(1u, expected_ticks_us(machine_device_time(&m) * 22u / 105u), rd16_ram(RESULT));
    caught_up_check();
}

/* A fast timer (divisor 1193 = 1 kHz, a game or a PC-speaker player): the EOI gap and the hold bound follow the PIT
 * period, so after a stall the catch-up finishes - with fixed 30 000 / 329 000 cycles it would deliver ~130 ticks/s,
 * fall behind for good and drop time at the cap again and again. */
static void fast_timer_case(uint8_t pit_cw, uint32_t stall_us)
{
    const uint8_t code[] = {
        PIC_INIT(0xFE),
        0xB0, pit_cw, 0xE6, 0x43,
        0xB0, 0xA9, 0xE6, 0x40, 0xB0, 0x04, 0xE6, 0x40, /* divisor 04A9h = 1193 */
        0xFB,
        0xEB, 0xFE,
    };
    setup_rt(code, sizeof code, CPU_HZ);
    install_timer_handler();
    run_wall(300000u, 4000u);
    sim.base_us += stall_us;
    run_wall(2000000u, 4000u);
    rt_stats_t st;
    rt_stats(&rt, &st);
    TEST_ASSERT_EQUAL_UINT32(0u, st.drops);
    TEST_ASSERT_EQUAL_UINT32(0u, st.ticks_forced);
    uint64_t pit_ticks = machine_device_time(&m) / 4u;
    TEST_ASSERT_UINT_WITHIN(2u, 1u + pit_ticks / 1193u, rd16_ram(RESULT));
    caught_up_check();
}

static void test_rt_catch_up_fast_timer_mode2(void) { fast_timer_case(0x34, 50000u); }
static void test_rt_catch_up_fast_timer_mode3(void) { fast_timer_case(0x36, 50000u); }
static void test_rt_catch_up_fast_timer_long_stall(void) { fast_timer_case(0x34, 900000u); }

void run_rt_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_key_delay_real_time);
    RUN_TEST(test_rt_timer_rate_nominal_cpu);
    RUN_TEST(test_rt_timer_rate_fast_cpu);
    RUN_TEST(test_rt_timer_rate_slow_cpu);
    RUN_TEST(test_rt_device_time_follows_wall);
    RUN_TEST(test_rt_turbo_off_at_holds_6_mhz);
    RUN_TEST(test_rt_turbo_off_hlt_no_sprint);
    RUN_TEST(test_rt_hlt_waits_for_next_event);
    RUN_TEST(test_rt_cli_hlt_waits_at_most_1ms);
    RUN_TEST(test_rt_catch_up_short_block_loses_nothing);
    RUN_TEST(test_rt_catch_up_long_block_capped_at_1s);
    RUN_TEST(test_rt_catch_up_back_to_back_blocks_keep_ticks);
    RUN_TEST(test_rt_catch_up_back_to_back_blocks_large_slices);
    RUN_TEST(test_rt_catch_up_delivers_ticks_one_by_one);
    RUN_TEST(test_rt_catch_up_long_int1c_handler_keeps_bda_ticks);
    RUN_TEST(test_rt_catch_up_long_handler_with_cap);
    RUN_TEST(test_rt_catch_up_hold_is_bounded);
    RUN_TEST(test_rt_stats_turbo_off_idle);
    RUN_TEST(test_rt_rate_estimate_ignores_block);
    RUN_TEST(test_rt_turbo_off_lead_bounded_with_early_wait);
    RUN_TEST(test_rt_catch_up_vpoll_turbo_on);
    RUN_TEST(test_rt_catch_up_hpoll8_turbo_on);
    RUN_TEST(test_rt_catch_up_vpoll_turbo_off_30s);
    RUN_TEST(test_rt_catch_up_hpoll8_turbo_off);
    RUN_TEST(test_rt_catch_up_no_nesting_mode2_stall);
    RUN_TEST(test_rt_catch_up_no_nesting_mode3_stall);
    RUN_TEST(test_rt_catch_up_no_nesting_mode2_block);
    RUN_TEST(test_rt_catch_up_no_nesting_mode3_block);
    RUN_TEST(test_rt_catch_up_late_eoi_mode2);
    RUN_TEST(test_rt_catch_up_hlt_idle_no_spin);
    RUN_TEST(test_rt_catch_up_fast_timer_mode2);
    RUN_TEST(test_rt_catch_up_fast_timer_mode3);
    RUN_TEST(test_rt_catch_up_fast_timer_long_stall);
}
