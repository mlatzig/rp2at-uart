/* System clock switching 200 / 252 MHz on the RP2040-Zero. */
#include "rp2atu/port/board_clock.h"

#include "hardware/adc.h"
#include "hardware/clocks.h"
#include "hardware/structs/ssi.h"
#include "hardware/vreg.h"
#include "pico/stdlib.h"
#include "rp2atu/port/psram_port.h"
#include "rp2atu/port/qspi_bus.h"
#include "rp2atu/psram/clock_plan.h"
#include "rp2atu/port/ws2812.h"

#define MAX_HOOKS 4u
#define FLASH_SCK_MAX_HZ 133000000u /* flash datasheet limit (W25Q) */

/* core voltage per operating point (index = ru_clock_plan_point_index): 200 MHz keeps the 1.15 V the bench has always
 * run with; 252 MHz also at 1.15 V */
static const enum vreg_voltage point_vreg[RU_CLOCK_PLAN_POINTS] = {VREG_VOLTAGE_1_15, VREG_VOLTAGE_1_15};

static void (*hooks[MAX_HOOKS])(void);
static unsigned n_hooks;

void board_clock_add_hook(void (*fn)(void))
{
    if (n_hooks < MAX_HOOKS)
        hooks[n_hooks++] = fn;
}

uint32_t board_clock_khz(void)
{
    return clock_get_hz(clk_sys) / 1000u;
}

unsigned board_clock_vreg_mv(void)
{
    unsigned v = (unsigned)vreg_get_voltage();
    return v <= 15u ? 550u + 50u * v : 0u;
}

uint32_t board_clock_flash_hz(unsigned *div)
{
    unsigned d = (unsigned)ssi_hw->baudr;
    if (div)
        *div = d;
    return d ? clock_get_hz(clk_sys) / d : 0u;
}

bool board_clock_set(uint32_t khz)
{
    int pt = ru_clock_plan_point_index(khz);
    if (pt < 0)
        return false;
    if (khz == board_clock_khz())
        return true; /* nothing to do; no PSRAM reset */
    unsigned div = (unsigned)ssi_hw->baudr;
    if (div == 0u || (uint64_t)khz * 1000u / div > FLASH_SCK_MAX_HZ)
        return false; /* the boot2 divider would put the flash above its limit; changing it is not supported */
    int cur = ru_clock_plan_point_index(board_clock_khz());
    bool going_up = cur < 0 || pt > cur;

    /* park the shared QSPI bus: QPI path off (chip back in SPI mode), nobody drives the state machine */
    if (ru_pp_qpi_active())
        ru_pp_qpi_end();
    ru_bus_take(RU_BUS_GPIO);

    enum vreg_voltage want = point_vreg[pt];
    if (going_up) {
        vreg_set_voltage(want);
        busy_wait_us(1000);
    }
    if (board_clock_khz() != khz)
        set_sys_clock_khz(khz, true);
    clock_configure_undivided(clk_peri, 0, CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLKSRC_PLL_SYS, clock_get_hz(clk_sys));
    ws2812_clock_changed();
    if (!going_up) {
        vreg_set_voltage(want);
        busy_wait_us(1000);
    }
    for (unsigned i = 0; i < n_hooks; i++)
        hooks[i]();
    return true;
}

int32_t board_temp_cdeg(void)
{
    adc_init();
    adc_set_temp_sensor_enabled(true);
    adc_select_input(4);
    uint32_t sum = 0;
    for (int i = 0; i < 16; i++)
        sum += adc_read();
    adc_set_temp_sensor_enabled(false);
    int64_t uv = (int64_t)sum * 3300000 / (4096 * 16); /* 3.3 V reference, microvolts */
    /* datasheet: T = 27 - (V - 0.706) / 0.001721 */
    return (int32_t)(2700 - (uv - 706000) * 100 / 1721);
}
