#ifndef RP2ATU_PORT_BOARD_CLOCK_H
#define RP2ATU_PORT_BOARD_CLOCK_H

/* System clock of the RP2040-Zero board: the two operating points of ru_clock_plan (200 and 252 MHz) and the chip
 * temperature. USB runs from pll_usb and is not touched by a change, so the CDC console survives it. */

#include <stdbool.h>
#include <stdint.h>

/* Switches clk_sys to khz (200000 or 252000; false = refused, nothing changed): core voltage up before a faster
 * clock / down after a slower one, flash SCK limit check, PLL, clk_peri = clk_sys, WS2812 divider, then the hooks.
 * khz == board_clock_khz() answers true without doing anything.
 * The SPI bus is stopped first (spi_bus.h ru_bus_stop; a hook sets it up again), the PSRAM contents count as lost. The
 * firmware sets the clock once at start-up, before the PSRAM is used (a clock setting takes effect after a restart);
 * `c 200|252` at run time is a bench tool only. */
bool board_clock_set(uint32_t khz);
uint32_t board_clock_khz(void);
/* core voltage in mV as the regulator reports it (0 = unknown code) */
unsigned board_clock_vreg_mv(void);
/* XIP flash SCK in Hz (clk_sys / SSI baud divider; 0 = divider unset) and the divider */
uint32_t board_clock_flash_hz(unsigned *div);
/* A module that depends on clk_sys (UART baud, SPI bus timing) registers a hook; it runs after every board_clock_set
 * with the bus stopped (up to 4 hooks, called in registration order). */
void board_clock_add_hook(void (*fn)(void));
/* chip temperature (ADC input 4), centi-degrees C */
int32_t board_temp_cdeg(void);

#endif
