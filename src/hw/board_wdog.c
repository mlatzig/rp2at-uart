/* board_wdog.c - hardware watchdog + breadcrumbs (U5 task 6); see board_wdog.h. */
#include "rp2atu/port/board_wdog.h"

#include <stdarg.h>
#include <string.h>

#include "hardware/irq.h"
#include "hardware/regs/addressmap.h"
#include "hardware/structs/psm.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/timer.h"
#include "hardware/structs/watchdog.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "pico.h"
#include "pico/bootrom.h"

/* the SDK's scratch[4] value of watchdog_enable (hardware_watchdog/watchdog.c): watchdog_enable_caused_reboot() is
 * true only with it - the crash reset below sets it as well, so its record survives */
#define WD_NON_REBOOT_MAGIC 0x6ab73121u
#if PICO_RP2040
#define WD_XFACTOR 2u /* RP2040-E1: the counter decrements twice per tick (as the SDK) */
#else
#define WD_XFACTOR 1u
#endif
#define CORE1_STACK_PATTERN 0xC1A5C1A5u

ru_crumbs_t __uninitialized_ram(rp2atu_crumbs);

static ru_crumbs_t last;
static bool have_last;
static volatile bool started;
static ru_wd_t wd;
static uint32_t wd_load;

extern char __flash_binary_end;
extern uint32_t __StackOneBottom, __StackOneTop; /* SDK linker script: core 1's stack (SCRATCH_X) */

void board_wdog_boot(void)
{
    have_last = watchdog_enable_caused_reboot() && ru_crumbs_valid(&rp2atu_crumbs);
    if (have_last)
        memcpy(&last, (const void *)&rp2atu_crumbs, sizeof last);
    ru_crumbs_init(&rp2atu_crumbs);
}

/* a panic format string: only an address inside this firmware's flash image */
static const char *fmt_text(uint32_t addr)
{
    if (addr < XIP_BASE || addr >= (uint32_t)(uintptr_t)&__flash_binary_end)
        return NULL;
    return (const char *)(uintptr_t)addr;
}

bool board_wdog_last(char *buf, size_t size)
{
    if (!have_last)
        return false;
    (void)ru_crumbs_format(&last, buf, size, fmt_text);
    return true;
}

const ru_crumbs_t *board_wdog_last_rec(void)
{
    return have_last ? &last : NULL;
}

void board_wdog_start(void)
{
    ru_wd_init(&wd, BOARD_WDOG_CORE1_LIMIT_US, rp2atu_crumbs.c1_beat, timer_hw->timerawl);
    uint32_t load = BOARD_WDOG_TIMEOUT_MS * 1000u * WD_XFACTOR;
    wd_load = load > WATCHDOG_LOAD_BITS ? WATCHDOG_LOAD_BITS : load;
    watchdog_enable(BOARD_WDOG_TIMEOUT_MS, true);
    started = true;
}

/* an intentional watchdog reboot (F10 restart): the feed stops first, otherwise rp2atu_wd_poll() would keep reloading the
 * counter and the reboot would never happen */
void board_wdog_reboot(uint32_t delay_ms)
{
    started = false;
    watchdog_reboot(0u, 0u, delay_ms);
}

/* all RAM (also called from clock_us32 on the INT 13h path): the decision is inline, the feed is the
 * register write of watchdog_update() with the same load value */
void __not_in_flash_func(rp2atu_wd_poll)(void)
{
    if (!started)
        return;
    const uint32_t now = timer_hw->timerawl;
    rp2atu_crumbs.t_us = now;
    if (ru_wd_check(&wd, rp2atu_crumbs.c1_beat, now))
        watchdog_hw->load = wd_load;
}

void __not_in_flash_func(rp2atu_wd_core1_alive)(void)
{
    if (started)
        ru_wd_alive(&wd, timer_hw->timerawl);
    rp2atu_wd_poll();
}

static void __not_in_flash_func(usb_irq_count)(void)
{
    rp2atu_crumbs.usb_irqs = rp2atu_crumbs.usb_irqs + 1u;
}

void board_wdog_usb_irq_count_install(void)
{
    /* runs before TinyUSB's own shared handler (highest order priority); counts only */
    irq_add_shared_handler(USBCTRL_IRQ, usb_irq_count, PICO_SHARED_IRQ_HANDLER_HIGHEST_ORDER_PRIORITY);
}

/* ---- crashes ---- */

/* the record of the first crash, then an immediate chip reset through the watchdog (register writes only, RAM: usable
 * from a fault handler and with XIP in any state); never returns */
static void __attribute__((noreturn)) __not_in_flash_func(crash)(uint8_t kind, uint32_t a, uint32_t b, uint8_t ipsr)
{
    (void)save_and_disable_interrupts();
    if (rp2atu_crumbs.crash_kind == RU_CRASH_NONE) {
        rp2atu_crumbs.crash_core = (uint8_t)(sio_hw->cpuid & 1u);
        rp2atu_crumbs.crash_a = a;
        rp2atu_crumbs.crash_b = b;
        rp2atu_crumbs.crash_ipsr = ipsr;
        rp2atu_crumbs.crash_kind = kind;
    }
    hw_clear_bits(&watchdog_hw->ctrl, WATCHDOG_CTRL_ENABLE_BITS);
    hw_set_bits(&psm_hw->wdsel, PSM_WDSEL_BITS & ~(PSM_WDSEL_ROSC_BITS | PSM_WDSEL_XOSC_BITS));
    watchdog_hw->scratch[4] = WD_NON_REBOOT_MAGIC;
    watchdog_hw->ctrl = WATCHDOG_CTRL_TRIGGER_BITS;
    for (;;)
        __asm volatile("" ::: "memory");
}

/* -Wl,--wrap=panic (CMakeLists.txt): every SDK/TinyUSB panic and hard_assert ends here - format address + first
 * argument into the record, reset. Nothing is printed (stdio_usb from an interrupt could hang). */
void __attribute__((noreturn)) __wrap_panic(const char *fmt, ...);
void __attribute__((noreturn)) __wrap_panic(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const uint32_t arg = va_arg(ap, uint32_t); /* whatever the first argument is (none: a stale register value) */
    va_end(ap);
    crash(RU_CRASH_PANIC, (uint32_t)(uintptr_t)fmt, arg, 0u);
}

/* HardFault on either core (overrides crt0's weak isr_hardfault): the exception frame of the faulting context (MSP or
 * PSP by EXC_RETURN bit 2) to hardfault_c */
void __attribute__((used, noreturn)) __not_in_flash_func(hardfault_c)(const uint32_t *frame, uint32_t xpsr)
{
    crash(RU_CRASH_HARDFAULT, frame[6], frame[5], (uint8_t)(xpsr & 0x3Fu)); /* stacked PC, LR; exception number */
}

void __attribute__((naked, noreturn)) __not_in_flash_func(isr_hardfault)(void)
{
    __asm volatile("movs r0, #4\n"
                   "mov r1, lr\n"
                   "tst r0, r1\n"
                   "beq 1f\n"
                   "mrs r0, psp\n"
                   "b 2f\n"
                   "1:\n"
                   "mrs r0, msp\n"
                   "2:\n"
                   "ldr r1, [r0, #28]\n" /* stacked xPSR: the exception number the fault interrupted */
                   "ldr r2, =hardfault_c\n"
                   "bx r2\n");
}

/* ---- core-1 stack high-water mark ---- */

void board_wdog_core1_stack_fill(void)
{
    for (uint32_t *p = &__StackOneBottom; p < &__StackOneTop; p++)
        *p = CORE1_STACK_PATTERN;
}

uint32_t board_wdog_core1_stack_max(void)
{
    const uint32_t *p = &__StackOneBottom;
    while (p < &__StackOneTop && *p == CORE1_STACK_PATTERN)
        p++;
    return (uint32_t)((const char *)&__StackOneTop - (const char *)p);
}

uint32_t board_wdog_core1_stack_size(void)
{
    return (uint32_t)((const char *)&__StackOneTop - (const char *)&__StackOneBottom);
}

/* BOOTSEL entry (pico_usb_reset: picotool -f, 1200 baud): the watchdog off first */
void __real_rom_reset_usb_boot_extra(int usb_activity_gpio_pin, uint32_t disable_interface_mask,
                                     bool usb_activity_gpio_pin_active_low) __attribute__((noreturn));
void __attribute__((noreturn)) __wrap_rom_reset_usb_boot_extra(int usb_activity_gpio_pin,
                                                               uint32_t disable_interface_mask,
                                                               bool usb_activity_gpio_pin_active_low);
void __attribute__((noreturn)) __wrap_rom_reset_usb_boot_extra(int usb_activity_gpio_pin,
                                                               uint32_t disable_interface_mask,
                                                               bool usb_activity_gpio_pin_active_low)
{
    started = false; /* no feed after this point (the ROM re-arms the watchdog for its reset) */
    watchdog_disable();
    __real_rom_reset_usb_boot_extra(usb_activity_gpio_pin, disable_interface_mask, usb_activity_gpio_pin_active_low);
}
