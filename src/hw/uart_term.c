/* uart_term.c - the terminal line (UART0 921 600 8N1, TX by DMA, RX by interrupt into a ring); see uart_term.h.
 * UART set-up as the bench's command group `u` (bench_uart.c). */
#include "rp2atu/port/uart_term.h"

#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/uart.h"
#include "pico/platform.h"
#include "rp2atu/spsc.h"

#define DR_FE (1u << 8)
#define DR_PE (1u << 9)
#define DR_BE (1u << 10)
#define DR_OE (1u << 11)

volatile uint32_t rp2atu_uart_rx_bytes, rp2atu_uart_rx_drops, rp2atu_uart_rx_overruns, rp2atu_uart_rx_errors;
volatile uint32_t rp2atu_uart_tx_bytes;
volatile uint32_t rp2atu_uart_baud_actual;

static uint8_t rx_buf[UART_TERM_RX_RING];
static ru_spsc_t rx_ring;
static int tx_ch = -1;
static dma_channel_config tx_cfg;

/* RX / RX timeout: empty the FIFO into the ring. In RAM: at 921 600 baud the 32-byte FIFO fills in 0.35 ms. */
static void __not_in_flash_func(uart_term_irq)(void)
{
    uart_hw_t *hw = uart_get_hw(uart0);
    while (!(hw->fr & UART_UARTFR_RXFE_BITS)) {
        uint32_t dr = hw->dr;
        if (dr & DR_OE)
            rp2atu_uart_rx_overruns++;
        if (dr & (DR_FE | DR_PE | DR_BE)) {
            rp2atu_uart_rx_errors++;
            continue; /* a broken byte is no key */
        }
        rp2atu_uart_rx_bytes++;
        if (!ru_spsc_push(&rx_ring, (uint8_t)dr))
            rp2atu_uart_rx_drops++;
    }
}

void uart_term_init(void)
{
    (void)ru_spsc_init(&rx_ring, rx_buf, UART_TERM_RX_RING);
    uart_init(uart0, UART_TERM_BAUD);
    rp2atu_uart_baud_actual = uart_set_baudrate(uart0, UART_TERM_BAUD);
    uart_set_format(uart0, 8, 1, UART_PARITY_NONE);
    uart_set_hw_flow(uart0, false, false);
    uart_set_fifo_enabled(uart0, true);
    gpio_set_function(UART_TERM_PIN_TX, GPIO_FUNC_UART);
    gpio_set_function(UART_TERM_PIN_RX, GPIO_FUNC_UART);
    while (uart_is_readable(uart0))
        (void)uart_get_hw(uart0)->dr;
    uart_get_hw(uart0)->rsr = 0; /* clears OE/BE/PE/FE */

    tx_ch = dma_claim_unused_channel(true);
    tx_cfg = dma_channel_get_default_config((uint)tx_ch);
    channel_config_set_transfer_data_size(&tx_cfg, DMA_SIZE_8);
    channel_config_set_read_increment(&tx_cfg, true);
    channel_config_set_write_increment(&tx_cfg, false);
    channel_config_set_dreq(&tx_cfg, uart_get_dreq(uart0, true));

    irq_set_exclusive_handler(UART0_IRQ, uart_term_irq);
    irq_set_priority(UART0_IRQ, PICO_HIGHEST_IRQ_PRIORITY); /* before USB: the FIFO fills in 0.35 ms */
    irq_set_enabled(UART0_IRQ, true);    /* on the calling core (core 1) */
    uart_set_irqs_enabled(uart0, true, false); /* RX (4 bytes in the FIFO) + RX timeout; no TX interrupt */
}

bool uart_term_tx_busy(void)
{
    return dma_channel_is_busy((uint)tx_ch);
}

void uart_term_tx_start(const uint8_t *buf, uint32_t n)
{
    rp2atu_uart_tx_bytes += n;
    dma_channel_configure((uint)tx_ch, &tx_cfg, &uart_get_hw(uart0)->dr, buf, n, true);
}

bool uart_term_rx_byte(uint8_t *b)
{
    return ru_spsc_pop(&rx_ring, b);
}
