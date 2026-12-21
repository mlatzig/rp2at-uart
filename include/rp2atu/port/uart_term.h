/* uart_term.h - the terminal line of rp2atu: UART0 (GP12 TX / GP13 RX -> board CH340C -> PuTTY), 921 600 baud 8N1,
 * no flow control. Core 1 only (uart_term_init installs the RX interrupt on the calling core).
 *
 * TX: one DMA channel from the caller's buffer (paced by the UART's TX DREQ); the caller starts a transfer only when
 * the previous one is done (uart_term_tx_busy) and keeps the buffer untouched until then.
 * RX: the UART RX / RX-timeout interrupt moves every byte from the 32-byte FIFO into a 1 KB ring (spsc.h: producer =
 * the interrupt, consumer = core 1's loop); a full ring drops the byte (rp2atu_uart_rx_drops), the UART's overrun flag
 * (OE: FIFO full before the interrupt came) counts rp2atu_uart_rx_overruns, framing/parity/break rp2atu_uart_rx_errors. */
#ifndef RP2ATU_PORT_UART_TERM_H
#define RP2ATU_PORT_UART_TERM_H

#include <stdbool.h>
#include <stdint.h>

#define UART_TERM_BAUD 921600u
#define UART_TERM_PIN_TX 12u
#define UART_TERM_PIN_RX 13u
#define UART_TERM_RX_RING 1024u /* power of two */

/* SWD-readable counters */
extern volatile uint32_t rp2atu_uart_rx_bytes, rp2atu_uart_rx_drops, rp2atu_uart_rx_overruns, rp2atu_uart_rx_errors;
extern volatile uint32_t rp2atu_uart_tx_bytes;
/* the baud rate the divider really gives (uart_set_baudrate) */
extern volatile uint32_t rp2atu_uart_baud_actual;

/* UART0 + pins, DMA channel, RX interrupt on this core. clk_peri must already have its final value (board_clock_set). */
void uart_term_init(void);
/* a TX transfer is still running (the FIFO may hold up to 32 more bytes after it ends) */
bool uart_term_tx_busy(void);
/* Starts the DMA transfer of buf[0..n-1] (n > 0, not busy). */
void uart_term_tx_start(const uint8_t *buf, uint32_t n);
/* one received byte; false = none */
bool uart_term_rx_byte(uint8_t *b);

#endif
