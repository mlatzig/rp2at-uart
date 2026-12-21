/* pcprof.c - core-0 PC sampling profiler (rp2at-uart U1 task 3), see pcprof.h. */
#include "rp2atu/port/pcprof.h"

#include "hardware/structs/systick.h"
#include "pico.h"

#define RAM_BASE 0x20000000u
#define RAM_SPAN 0x10000u  /* the RAM code lies in the first 64 KB */
#define RAM_SHIFT 3u
#define FLASH_BASE 0x10000000u
#define FLASH_SPAN 0x20000u /* program code (the floppy image behind it is data) */
#define FLASH_SHIFT 4u

static uint16_t ram_hist[RAM_SPAN >> RAM_SHIFT];
static uint16_t flash_hist[FLASH_SPAN >> FLASH_SHIFT];
static volatile uint32_t n_total, n_other, n_sat;
static volatile bool running;

/* frame = the exception stack frame (r0-r3, r12, lr, pc, xpsr) */
void __not_in_flash_func(ru_pcprof_hit)(const uint32_t *frame)
{
    if (!running)
        return;
    uint32_t pc = frame[6];
    uint16_t *b = NULL;
    if (pc - RAM_BASE < RAM_SPAN)
        b = &ram_hist[(pc - RAM_BASE) >> RAM_SHIFT];
    else if (pc - FLASH_BASE < FLASH_SPAN)
        b = &flash_hist[(pc - FLASH_BASE) >> FLASH_SHIFT];
    n_total++;
    if (b == NULL)
        n_other++;
    else if (*b != 0xFFFFu)
        (*b)++;
    else
        n_sat++;
}

/* SysTick: core 0 runs on MSP (thread and handler mode), so MSP points at the stacked frame on entry */
void __attribute__((naked)) __not_in_flash_func(isr_systick)(void)
{
    __asm volatile("mrs r0, msp\n"
                   "ldr r1, =ru_pcprof_hit\n"
                   "bx r1\n"
                   ".ltorg\n");
}

void ru_pcprof_start(uint32_t sys_hz, uint32_t rate_hz)
{
    running = true;
    systick_hw->csr = 0u;
    systick_hw->rvr = sys_hz / rate_hz - 1u;
    systick_hw->cvr = 0u;
    systick_hw->csr = 7u; /* processor clock, interrupt, enable */
}

void ru_pcprof_stop(void)
{
    systick_hw->csr = 0u;
    running = false;
}

static void dump(void (*out)(const char *fmt, ...), const uint16_t *h, uint32_t n, uint32_t base, uint32_t shift)
{
    for (uint32_t i = 0; i < n; i++)
        if (h[i] != 0u)
            out("PROF %08lx %u\r\n", (unsigned long)(base + (i << shift)), (unsigned)h[i]);
}

void ru_pcprof_dump(void (*out)(const char *fmt, ...))
{
    out("PROF begin total %lu other %lu saturated %lu\r\n", (unsigned long)n_total, (unsigned long)n_other,
        (unsigned long)n_sat);
    dump(out, ram_hist, RAM_SPAN >> RAM_SHIFT, RAM_BASE, RAM_SHIFT);
    dump(out, flash_hist, FLASH_SPAN >> FLASH_SHIFT, FLASH_BASE, FLASH_SHIFT);
    out("PROF end\r\n");
}
