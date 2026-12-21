/* Bench group c: system clock, core voltage, temperature. */
#include <stdio.h>
#include <string.h>

#include "rp2atu/port/bench.h"
#include "rp2atu/port/board_clock.h"
#include "pico/stdlib.h"
#include "rp2atu/args.h"

static void print_state(void)
{
    unsigned div;
    uint32_t fl = board_clock_flash_hz(&div);
    int32_t t = board_temp_cdeg();
    printf("clk_sys %lu kHz, core %u.%02u V, flash SCK %lu.%lu MHz = sys/%u, chip %ld.%02ld C\n",
           (unsigned long)board_clock_khz(), board_clock_vreg_mv() / 1000u, board_clock_vreg_mv() % 1000u / 10u,
           (unsigned long)(fl / 1000000u), (unsigned long)(fl / 100000u % 10u), div, (long)(t / 100),
           (long)(t < 0 ? -t : t) % 100);
}

static void cmd_c(int argc, char **argv)
{
    if (argc == 1) {
        print_state();
        bench_ok("c");
        return;
    }
    if (strcmp(argv[1], "temp") == 0) {
        uint32_t s = 10;
        if (argc > 2 && (!ru_args_u32(argv[2], &s) || s < 1 || s > 3600)) {
            bench_fail("usage: c temp [seconds 1..3600]");
            return;
        }
        for (uint32_t i = 0; i < s; i++) {
            int32_t t = board_temp_cdeg();
            printf("t %lu s: %ld.%02ld C\n", (unsigned long)i, (long)(t / 100), (long)(t < 0 ? -t : t) % 100);
            fflush(stdout);
            sleep_ms(1000);
        }
        bench_ok("c temp %lu s", (unsigned long)s);
        return;
    }
    uint32_t mhz;
    if (argc != 2 || !ru_args_u32(argv[1], &mhz) || (mhz != 200 && mhz != 252)) {
        bench_fail("usage: c | c 200|252 | c temp [s]");
        return;
    }
    printf("switching to %lu MHz\n", (unsigned long)mhz);
    fflush(stdout);
    if (!board_clock_set(mhz * 1000u)) {
        bench_fail("c %lu: refused (not an operating point or flash SCK above its limit)", (unsigned long)mhz);
        return;
    }
    print_state();
    bench_ok("c %lu", (unsigned long)mhz);
}

void bench_clock_register(void)
{
    static const bench_cmd_t cmds[] = {
        {"c", cmd_c, "clock: (state) | 200|252 (switch) | temp [s] (chip temperature, 1/s)"},
    };
    bench_register(cmds, 1);
}
