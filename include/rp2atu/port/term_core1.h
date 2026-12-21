/* term_core1.h - core 1 of rp2atu: the terminal (UART0 -> CH340C -> PuTTY) and the USB CDC console.
 *
 * Core rules: core 0 owns the machine, the card, the BIOS and the QSPI
 * bus; core 1 only READS the card (ru_cga_card_snapshot, tearing accepted - the next pass repairs it) and never writes
 * guest state. Everything else crosses the cores through the objects in term_core1_link_t:
 *   keys      core 1 -> core 0, set-1 scancodes from term_in; core 0 feeds machine_key only while
 *             machine_key_space >= 12; core 1 hands a received byte to term_in - and calls term_in_poll, which may
 *             emit a pending Esc - only while the ring has >= 12 free slots (one byte makes at most 10 codes: a
 *             pending Esc + an Alt+keypad entry), so no key is dropped (would count in rp2atu_term_key_drops).
 *             Exception (key_gate.h): if the ring stays short of room for TERM_CORE1_KEY_STALL_US (1 s) while core 0
 *             takes no code (hung guest), core 1 reads on and drops the codes that do not fit (counted), so the RX
 *             ring cannot fill and Ctrl+] r/b still arrive; every stall counts in rp2atu_term_key_stalls.
 *   con       core 0 -> core 1, console bytes (start lines, port E9h, statistics) for the USB CDC; core 0 __sev()s
 *             after a push to wake core 1.
 *   reset_req Ctrl+] b / CDC "reset": core 1 sets TERM_CORE1_RESET, Ctrl+] s / CDC "setup" TERM_CORE1_RESET_SETUP;
 *             core 0 clears it and resets the machine (flush C:/B:, new rt time base, as at start; refused during a USB
 *             hand-over); RESET_SETUP also calls bios_request_setup, so the POST opens the setup page at once.
 *   rtc_req   (U6a) CDC "rtc": core 1 sets it (no reply of its own - core 1 never touches I2C or rtclock); core 0
 *             clears it in the main loop, writes a pending set, reads the DS3231 again and prints "RP2ATU: rtc ..."
 *             (rtclock_describe) and the counters line through the console ring.
 *   con_ready core 1 sets it once the console is drained (interactive: at once; test build: once the CDC terminal set
 *             DTR - at most TERM_CORE1_CDC_WAIT_MS_TEST after the start - plus TERM_CORE1_CDC_SETTLE_MS); core 0 of
 *             the test build waits for it before the machine's power-on.
 *
 * Test build: received UART bytes are discarded and counted (rp2atu_term_rx_discarded) - no guest keys and no Ctrl+]
 * commands. Interactive: the first byte after TERM_CORE1_RX_IDLE_US (60 s) without input also triggers a full redraw,
 * so a PuTTY opened after the start gets the whole picture on its first key.
 *
 * Core 1 runs tusb_init + stdio_init_all (USB CDC / TinyUSB interrupts on core 1) after creating the SDK's default
 * alarm pool there (the firmware builds with PICO_RUNTIME_SKIP_INIT_DEFAULT_ALARM_POOL; stdio_usb must run on the
 * pool's core). U5: the application owns TinyUSB (composite CDC + reset + MSC, usb_desc.c / tusb_config.h); every
 * pass of the loop calls tud_task() in thread mode (no SDK background task) and usb_msc_glue_poll(). That
 * tud_task() runs without the stdio_usb mutex: an SDK panic printing on core 0 may now run tud_task concurrently
 * with core 1 (part of the accepted "panic prints from the wrong core" risk below).
 * Core 0 therefore never uses sleep_ms / alarms / stdio after the launch. (Accepted: an SDK panic / hard_assert on
 * core 0 would still printf from the wrong core.)
 *
 * Idle: with nothing to do the loop waits in WFE (best_effort_wfe_or_timeout, at most TERM_CORE1_IDLE_US = 1 ms):
 * the UART RX / USB interrupts and core 0's __sev() wake it at once; the timeout covers the TX DMA end (no DMA
 * interrupt), the step pacing, the card's change counter and term_in's Esc timeout.
 *
 * Screen: every pass ru_vt_out_step(snapshot) writes at most `budget` bytes into the TX buffer, sent by DMA; a step
 * runs only when the previous DMA transfer is done, at least TERM_CORE1_STEP_MIN_US after the previous step, and only
 * while something is pending (card change counter or hint sequence moved, input arrived, invalidate, or the previous
 * step still produced output). budget = what the line carries in the time since the previous step (92 160 B/s),
 * capped at TERM_CORE1_BUDGET_CAP (1843 B = 20 ms): never more than ~20 ms of output is queued, typing stays
 * responsive. Ctrl+] r = full redraw, Ctrl+] q is ignored (no quitting on the board).
 *
 * CDC command console (interactive build only; cdc_cmd.h): core 1 reads the CDC's received bytes (tud_cdc_read, never
 * waits) into lines - screen / reset / setup / keys <text> / help. Replies go straight into the CDC's TX FIFO
 * (tud_cdc_write, only as much as fits per pass), at most TERM_CORE1_CDC_OUT bytes queued; "screen" takes one card
 * snapshot and formats its 25 rows one by one as room appears. While a reply is pending, the console ring (con) is not
 * drained and no further command is read, so lines never interleave; without DTR (no terminal) a reply is dropped, and
 * one that makes no progress for TERM_CORE1_CDC_STALL_US is dropped too. "keys" bytes wait in a TERM_CORE1_CDC_KEYS
 * buffer and go through their own term_in instance into the same key ring under the same key gate as the UART bytes
 * (a 00h mark = term_in_flush). "rtc" only sets rtc_req; the answer comes from core 0 through the console ring. */
#ifndef RP2ATU_PORT_TERM_CORE1_H
#define RP2ATU_PORT_TERM_CORE1_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/cga_card.h"
#include "rp2atu/spsc.h"

#define TERM_CORE1_KEY_RING 256u     /* scancodes, power of two */
#define TERM_CORE1_CON_RING 2048u    /* console bytes, power of two */
#define TERM_CORE1_KEY_ROOM 12u      /* free slots needed before a received byte goes to term_in / codes to the machine */
#define TERM_CORE1_KEY_STALL_US 1000000u /* key ring short of room this long with core 0 not reading: stop holding back */
#define TERM_CORE1_BUDGET_CAP 1843u  /* 921 600 baud x 20 ms / 10 bits */
#define TERM_CORE1_LINE_NUM 1152u    /* line rate 92 160 B/s = 1152 / 12 500 bytes per us */
#define TERM_CORE1_LINE_DEN 12500u
#define TERM_CORE1_STEP_MIN_US 1000u /* at most one snapshot + diff per ms */
#define TERM_CORE1_CDC_WAIT_MS_TEST 10000u /* test build: longest wait for DTR before the start lines */
#define TERM_CORE1_CDC_SETTLE_MS 50u      /* after DTR: the terminal's first read */
#define TERM_CORE1_RX_IDLE_US 60000000u   /* interactive: first byte after this much silence = full redraw (a terminal
                                             * opened later; 2 s redrew the screen on every typing pause) */
#define TERM_CORE1_IDLE_US 1000u          /* longest idle wait (WFE) of the loop */
#define TERM_CORE1_CDC_OUT 512u           /* CDC console: reply bytes queued on core 1 */
#define TERM_CORE1_CDC_KEYS 512u          /* CDC console: "keys" bytes waiting for the key gate */
#define TERM_CORE1_CDC_STALL_US 500000u   /* CDC console: a reply without progress this long is dropped */

/* term_core1_link_t.reset_req values */
#define TERM_CORE1_RESET 1u       /* Ctrl+] b, CDC "reset" */
#define TERM_CORE1_RESET_SETUP 2u /* Ctrl+] s, CDC "setup": the restart opens the BIOS setup */

typedef struct {
    const ru_cga_card_t *card;
    ru_spsc_t *keys;
    ru_spsc_t *con;
    volatile uint8_t *reset_req;
    volatile uint8_t *con_ready;
    bool test_mode;
    volatile uint8_t *stall_core0; /* RP2ATU_WD_TEST: Ctrl+] W sets it, core 0 then stalls (watchdog test) */
    volatile uint8_t *rtc_req;     /* appended (U6a): CDC "rtc" sets it; core 0 clears it and answers on the console */
} term_core1_link_t;

/* SWD-readable counters of core 1 */
extern volatile uint32_t rp2atu_term_key_drops, rp2atu_term_steps, rp2atu_term_snapshots;
/* test build: UART bytes received and discarded (no keys, no Ctrl+] commands); interactive: full redraws triggered by
 * the first byte after TERM_CORE1_RX_IDLE_US without input */
extern volatile uint32_t rp2atu_term_rx_discarded, rp2atu_term_redraws_on_input;
/* interactive: times the key gate opened because core 0 stopped taking keys (key_gate.h) */
extern volatile uint32_t rp2atu_term_key_stalls;
/* interactive: CDC console commands executed, replies dropped (no DTR, or no progress for TERM_CORE1_CDC_STALL_US) */
extern volatile uint32_t rp2atu_cdc_cmds, rp2atu_cdc_replies_dropped;
/* bytes core 1 handed to the CDC (defined in main_rp2atu.c next to rp2atu_exit_code) */
extern volatile uint32_t rp2atu_con_out_bytes;

/* Launches core 1 with this link (copied). Call once from core 0. */
void term_core1_launch(const term_core1_link_t *link);

#endif
