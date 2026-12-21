/* psram_qpi.c - QPI path of the PSRAM; see psram_port.h.
 * The program (rp2atu/psram/psram_prog.h) runs on pio0 at clkdiv 1: out SIO0-3 (GP3-6), in SIO0-3, set pindirs
 * SIO0-3, side-set either SCK + CS (2 bits from GP1: value bit 0 = CS GP1, bit 1 = SCK GP2; CS high on the idle
 * instruction 0) or SCK alone (1 bit at GP2) with CS by software. Out/in shift left, autopull/autopush 8 bits: the
 * transaction protocol of psram_cmd.h (header [write nibbles - 1, read nibbles, command, address], then data).
 * Transfers run from RAM with interrupts off (tCEM, and an RX FIFO left full stalls the SM).
 * The state machine is shared with the NOR (qspi_bus.h). qpi_on = the chip is in QPI mode and prog_ins/cur hold
 * its program; loaded = that program is in the state machine (the bus belongs to the PSRAM). A transfer takes the bus
 * back first (before its interrupt-off window). */
#include <string.h>

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/systick.h"
#include "hardware/sync.h"
#include "rp2atu/psram/psram_cmd.h"
#include "rp2atu/psram/psram_prog.h"
#include "pico/stdlib.h"
#include "rp2atu/port/psram_port.h"
#include "rp2atu/port/qspi_bus.h"

static PIO const pio = RU_BUS_PIO;
static uint sm;
static bool qpi_on, loaded, cs_prog;
static ru_pp_qpi_cfg_t cur;
static uint offset;
static uint16_t prog_ins[RU_PSRAM_PROG_MAX];
static pio_program_t prog = {.instructions = prog_ins, .length = 0, .origin = -1};
static uint32_t max_burst;
bool ru_pp_qpi_measure;
uint32_t ru_pp_qpi_cycles;

#define SIO_MASK (0xFu << RU_PP_PIN_SIO0)

bool ru_pp_qpi_active(void)
{
    return qpi_on;
}

/* the program and timing of the next load */
static void set_prog(const ru_psram_prog_t *p, const ru_pp_qpi_cfg_t *cfg)
{
    memcpy(prog_ins, p->ins, p->len * sizeof prog_ins[0]);
    prog.length = p->len;
    cur = *cfg;
    cs_prog = cfg->cs_in_program;
}

/* prog_ins with cur into the bus state machine (the bus is free: owner GPIO) */
static void pio_load(void)
{
    const ru_pp_qpi_cfg_t *cfg = &cur;
    sm = ru_bus_sm();
    offset = pio_add_program(pio, &prog);

    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, offset, offset + prog.length - 1u);
    if (cs_prog) {
        sm_config_set_sideset(&c, 2, false, false);
        sm_config_set_sideset_pins(&c, RU_PP_PIN_CS);
    } else {
        sm_config_set_sideset(&c, 1, false, false);
        sm_config_set_sideset_pins(&c, RU_PP_PIN_SCK);
    }
    sm_config_set_out_pins(&c, RU_PP_PIN_SIO0, 4);
    sm_config_set_in_pins(&c, RU_PP_PIN_SIO0);
    sm_config_set_set_pins(&c, RU_PP_PIN_SIO0, 4);
    sm_config_set_out_shift(&c, false, true, 8);
    sm_config_set_in_shift(&c, false, true, 8);
    sm_config_set_clkdiv_int_frac(&c, 1u, 0u);
    pio_sm_init(pio, sm, offset, &c);

    const uint32_t side_mask = (1u << RU_PP_PIN_SCK) | (cs_prog ? 1u << RU_PP_PIN_CS : 0u);
    /* levels and directions while the pins still belong to SIO: CS high, SCK low, SIO inputs */
    pio_sm_set_pins_with_mask(pio, sm, cs_prog ? 1u << RU_PP_PIN_CS : 0u, side_mask);
    pio_sm_set_pindirs_with_mask(pio, sm, side_mask, side_mask | SIO_MASK);
    for (unsigned i = 0; i < 4u; i++)
        pio_gpio_init(pio, RU_PP_PIN_SIO0 + i);
    pio_gpio_init(pio, RU_PP_PIN_SCK);
    if (cs_prog)
        pio_gpio_init(pio, RU_PP_PIN_CS);
    if (cfg->sync_bypass)
        hw_set_bits(&pio->input_sync_bypass, SIO_MASK);
    else
        hw_clear_bits(&pio->input_sync_bypass, SIO_MASK);
    ru_pp_pads_apply(); /* pio_gpio_init does not keep the pads */
    pio->fdebug = 1u << (PIO_FDEBUG_RXSTALL_LSB + sm);
    pio_sm_set_enabled(pio, sm, true);
    loaded = true;
}

static void wait_idle(void);

/* the program out of the state machine; CS1 stays high as a SIO output */
static void pio_unload(void)
{
    wait_idle();
    pio_sm_set_enabled(pio, sm, false);
    pio_remove_program(pio, &prog, offset);
    hw_clear_bits(&pio->input_sync_bypass, SIO_MASK);
    if (cs_prog) {
        sio_hw->gpio_set = 1u << RU_PP_PIN_CS;
        sio_hw->gpio_oe_set = 1u << RU_PP_PIN_CS;
        gpio_set_function(RU_PP_PIN_CS, GPIO_FUNC_SIO);
    }
    loaded = false;
}

void ru_pp_qpi_park(void)
{
    if (loaded)
        pio_unload();
}

bool ru_pp_qpi_unpark(void)
{
    if (!qpi_on)
        return false;
    if (!loaded)
        pio_load();
    return true;
}

bool ru_pp_qpi_begin(const ru_pp_qpi_cfg_t *cfg, ru_pp_qpi_info_t *info)
{
    ru_psram_prog_params_t pp = {cfg->wr_period, cfg->rd_period, cfg->sample,
                                 cfg->cs_in_program, cfg->cs_high};
    ru_psram_prog_t t;
    const uint32_t sys = clock_get_hz(clk_sys);
    uint32_t burst = ru_psram_max_burst_periods(sys, cfg->wr_period, cfg->rd_period);
    if (!ru_psram_prog_build(&pp, &t) || burst < 32u)
        return false;
    uint32_t hz;
    bool id_ok = ru_pp_read_id(0u, info->id, &hz);
    info->prog_len = t.len;
    info->sck_hz = sys / cfg->rd_period;
    info->burst = burst;
    if (!id_ok)
        return false;
    ru_pp_bb_enter_qpi();
    set_prog(&t, cfg);
    max_burst = burst;
    qpi_on = true;
    ru_bus_take(RU_BUS_PSRAM);
    return true;
}

/* FIFO access with plain register pointers, always inlined: at -Og the SDK helpers stay out-of-line functions in flash,
 * and a call per byte made a 64-byte read take 18 us with CS low (tCEM 8 us; bench p speed). psram_qpi.c is also built
 * with -O2 (CMakeLists.txt). */
#define TX_FULL(sm_) (1u << (PIO_FSTAT_TXFULL_LSB + (sm_)))
#define RX_EMPTY(sm_) (1u << (PIO_FSTAT_RXEMPTY_LSB + (sm_)))

static inline __attribute__((always_inline)) void tx8(uint8_t b)
{
    while (pio->fstat & TX_FULL(sm))
        ;
    *(volatile uint8_t *)&pio->txf[sm] = b;
}

static inline __attribute__((always_inline)) uint8_t rx8(void)
{
    while (pio->fstat & RX_EMPTY(sm))
        ;
    return (uint8_t)pio->rxf[sm];
}

/* waits until the SM stalls on the next header byte with an empty TX FIFO (= CS high in the 2-bit layout) */
static void __not_in_flash_func(wait_idle)(void)
{
    const uint32_t stall = 1u << (PIO_FDEBUG_TXSTALL_LSB + sm);
    while ((pio->fstat & (1u << (PIO_FSTAT_TXEMPTY_LSB + sm))) == 0u)
        ;
    pio->fdebug = stall;
    while ((pio->fdebug & stall) == 0u)
        tight_loop_contents();
}

bool __not_in_flash_func(ru_pp_qpi_read)(uint32_t addr, uint8_t *dst, uint32_t n)
{
    uint8_t hdr[RU_PSRAM_HDR_LEN];
    if (!qpi_on || n > max_burst || !ru_psram_read_hdr(hdr, addr, n))
        return false;
    if (ru_bus_owner != RU_BUS_PSRAM)
        ru_bus_take(RU_BUS_PSRAM); /* hand-over before CS goes low (outside the interrupt-off window) */
    uint32_t irq = save_and_disable_interrupts();
    const uint32_t c0 = systick_hw->cvr;
    if (!cs_prog)
        sio_hw->gpio_clr = 1u << RU_PP_PIN_CS;
    for (unsigned i = 0; i < RU_PSRAM_HDR_LEN; i++)
        tx8(hdr[i]);
    for (unsigned i = 0; i < RU_PSRAM_WAIT_BYTES; i++)
        (void)rx8();
    for (uint32_t i = 0; i < n; i++)
        dst[i] = rx8();
    if (!cs_prog)
        sio_hw->gpio_set = 1u << RU_PP_PIN_CS;
    ru_pp_qpi_cycles = (c0 - systick_hw->cvr) & 0x00FFFFFFu;
    restore_interrupts(irq);
    return true;
}

bool __not_in_flash_func(ru_pp_qpi_write)(uint32_t addr, const uint8_t *src, uint32_t n)
{
    uint8_t hdr[RU_PSRAM_HDR_LEN];
    if (!qpi_on || n > max_burst || !ru_psram_write_hdr(hdr, addr, n))
        return false;
    if (ru_bus_owner != RU_BUS_PSRAM)
        ru_bus_take(RU_BUS_PSRAM);
    uint32_t irq = save_and_disable_interrupts(); /* keeps the CS low time short (tCEM) */
    const uint32_t c0 = systick_hw->cvr;
    if (!cs_prog)
        sio_hw->gpio_clr = 1u << RU_PP_PIN_CS;
    for (unsigned i = 0; i < RU_PSRAM_HDR_LEN; i++)
        tx8(hdr[i]);
    for (uint32_t i = 0; i < n; i++)
        tx8(src[i]);
    if (!cs_prog || ru_pp_qpi_measure)
        wait_idle();
    if (!cs_prog)
        sio_hw->gpio_set = 1u << RU_PP_PIN_CS;
    ru_pp_qpi_cycles = (c0 - systick_hw->cvr) & 0x00FFFFFFu;
    /* 2-bit layout: the SM raises CS itself; the next transaction queues behind this one */
    restore_interrupts(irq);
    return true;
}

void ru_pp_qpi_sync(void)
{
    if (loaded)
        wait_idle();
}

bool ru_pp_qpi_rx_stalled(void)
{
    if (!loaded)
        return false;
    const uint32_t bit = 1u << (PIO_FDEBUG_RXSTALL_LSB + sm);
    bool s = (pio->fdebug & bit) != 0u;
    pio->fdebug = bit;
    return s;
}

void ru_pp_qpi_end(void)
{
    if (!qpi_on)
        return;
    ru_bus_take(RU_BUS_GPIO); /* unloads the program (or the NOR's) */
    qpi_on = false;
    ru_pp_pins_gpio(); /* pins back to SIO, QPI exit */
}

/* Another program on the running QPI path (the chip stays in QPI mode, its contents stay): bench timing sweeps.
 * false (old program still running): not active, not buildable, or burst < 32 at these periods. */
bool ru_pp_qpi_reload(const ru_pp_qpi_cfg_t *cfg, ru_pp_qpi_info_t *info)
{
    ru_psram_prog_params_t pp = {cfg->wr_period, cfg->rd_period, cfg->sample, cfg->cs_in_program, cfg->cs_high};
    ru_psram_prog_t t;
    const uint32_t sys = clock_get_hz(clk_sys);
    uint32_t burst = ru_psram_max_burst_periods(sys, cfg->wr_period, cfg->rd_period);
    if (!qpi_on || cfg->cs_in_program != cs_prog || !ru_psram_prog_build(&pp, &t) || burst < 32u)
        return false;
    const bool was = loaded;
    if (was)
        pio_unload();
    set_prog(&t, cfg);
    if (was)
        pio_load();
    max_burst = burst;
    info->prog_len = t.len;
    info->sck_hz = sys / cfg->rd_period;
    info->burst = burst;
    return true;
}
