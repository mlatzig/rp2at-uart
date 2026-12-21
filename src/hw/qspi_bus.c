/* qspi_bus.c - hand-over of the shared QSPI bus between PSRAM and NOR; see qspi_bus.h. */
#include "rp2atu/port/qspi_bus.h"

#include "rp2atu/port/nor_spi.h"
#include "pico/platform.h"
#include "rp2atu/port/psram_port.h"

volatile uint8_t ru_bus_owner = RU_BUS_GPIO;
uint32_t ru_bus_handovers;
volatile uint32_t ru_bus_violations;
static int bus_sm = -1;

uint ru_bus_sm(void)
{
    if (bus_sm < 0)
        bus_sm = pio_claim_unused_sm(RU_BUS_PIO, true);
    return (uint)bus_sm;
}

void ru_bus_take(ru_bus_dev_t dev)
{
    if (get_core_num() != 0u || __get_current_exception() != 0u) {
        /* single-context contract (qspi_bus.h): fail loudly instead of corrupting both chips */
        ru_bus_violations++;
        panic("qspi bus: ru_bus_take from core %u / exception %u (core 0 thread mode only)", get_core_num(),
              __get_current_exception());
    }
    if (ru_bus_owner == (uint8_t)dev)
        return;
    if (ru_bus_owner == RU_BUS_PSRAM)
        ru_pp_qpi_park();
    else if (ru_bus_owner == RU_BUS_NOR)
        ru_ns_park();
    ru_bus_owner = RU_BUS_GPIO;
    ru_bus_handovers++;
    if (dev == RU_BUS_PSRAM) {
        if (ru_pp_qpi_unpark())
            ru_bus_owner = RU_BUS_PSRAM;
    } else if (dev == RU_BUS_NOR) {
        ru_ns_unpark();
        ru_bus_owner = RU_BUS_NOR;
    }
}
