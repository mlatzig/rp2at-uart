/* term_core1.c - core 1 of rp2atu: terminal over UART0 (vt_out / term_in) and the USB CDC console; see term_core1.h. */
#include "rp2atu/port/term_core1.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "hardware/sync.h"
#include "pico/multicore.h"
#include "pico/stdio.h"
#include "pico/stdio_usb.h"
#include "pico/stdlib.h"
#include "pico/time.h"
#include "rp2atu/cdc_cmd.h"
#include "rp2atu/key_gate.h"
#include "rp2atu/term_in.h"
#include "rp2atu/vt_out.h"
#include "rp2atu/port/board_wdog.h"
#include "rp2atu/port/uart_term.h"
#include "rp2atu/port/usb_msc_glue.h"
#include "tusb.h"

volatile uint32_t rp2atu_term_key_drops, rp2atu_term_steps, rp2atu_term_snapshots, rp2atu_term_rx_discarded;
volatile uint32_t rp2atu_term_redraws_on_input, rp2atu_term_key_stalls;
volatile uint32_t rp2atu_cdc_cmds, rp2atu_cdc_replies_dropped;

static term_core1_link_t lk;
static ru_vt_out_t vt;
static term_in_t term;
static ru_text_snap_t snap;
static uint8_t txbuf[TERM_CORE1_BUDGET_CAP];
static bool dirty;
static ru_key_gate_t gate;

#ifndef RP2ATU_WD_TEST
#define RP2ATU_WD_TEST 0
#endif
#if RP2ATU_WD_TEST
/* build option RP2ATU_WD_TEST only: Ctrl+] w = core 1 stalls (interrupts off, forever), Ctrl+] W =
 * core 0 stalls (term_core1_link_t.stall_core0), Ctrl+] p = panic, Ctrl+] h = HardFault (both on core 1),
 * Ctrl+] d = USB disconnect without masking the USB interrupt (the old path). term_in drops the unknown letter
 * after Ctrl+] itself. */
static bool after_1d;

static void wd_test_key(uint8_t b)
{
    if (after_1d) {
        if (b == 'w') {
            RP2ATU_C1_AT(RU_C1_STALL_TEST);
            __asm volatile("cpsid i" ::: "memory");
            for (;;)
                __asm volatile("" ::: "memory");
        } else if (b == 'W') {
            *lk.stall_core0 = 1u;
        } else if (b == 'd') {
            usb_msc_glue_debug_disconnect();
        } else if (b == 'p') { /* the panic record (core 1) */
            panic("WD test panic %d", 42);
        } else if (b == 'h') { /* the HardFault record (core 1): BX to an even address = ARM state = fault.
                                * (An unaligned volatile read does not work: GCC splits a constant misaligned access
                                * into byte loads, so it never faulted.) */
            __asm volatile("ldr r0, =0x20000000\n"
                           "bx r0\n" ::: "r0", "memory");
        }
    }
    after_1d = b == 0x1Du && !after_1d;
}
#endif

static void key_sink(void *ctx, uint8_t code)
{
    (void)ctx;
    if (!ru_spsc_push(lk.keys, code))
        rp2atu_term_key_drops++;
}

static void term_cmd(void *ctx, char c)
{
    (void)ctx;
    if (c == 'r') {
        ru_vt_out_invalidate(&vt);
        dirty = true;
    } else if (c == 'b') {
        *lk.reset_req = TERM_CORE1_RESET;
    } else if (c == 's') {
        *lk.reset_req = TERM_CORE1_RESET_SETUP;
    }
    /* 'q': no quitting on the board */
}

_Static_assert(TERM_IN_MAX_CODES <= TERM_CORE1_KEY_ROOM, "one term_in call must fit the key room");
static inline bool key_gate_open(uint64_t now);

/* ---- the CDC command console (interactive build; term_core1.h, cdc_cmd.h) ---- */

static ru_cdc_line_t cdc_line;
static ru_cdc_cmd_t cdc_cmd;
static term_in_t cdc_term;                    /* "keys": its own byte-stream state, the same key sink */
static uint8_t cdc_keys[TERM_CORE1_CDC_KEYS]; /* "keys" bytes not yet given to cdc_term: [keys_pos, keys_len) */
static uint16_t cdc_keys_pos, cdc_keys_len;
static uint8_t cdc_rx[64];                    /* received bytes not yet assembled: [rx_pos, rx_len) */
static uint8_t cdc_rx_pos, cdc_rx_len;
static char cdc_out[TERM_CORE1_CDC_OUT];      /* reply bytes not yet in the TX FIFO: [out_pos, out_len) */
static uint16_t cdc_out_pos, cdc_out_len;
static ru_text_snap_t cdc_snap;               /* "screen": the snapshot its rows come from */
static enum { CDC_STREAM_NONE, CDC_STREAM_SCREEN, CDC_STREAM_HELP } cdc_stream;
static unsigned cdc_stream_i;                 /* next screen row (25 = the end line) / help line */
static uint64_t cdc_progress_us;              /* last time a reply byte went into the TX FIFO */
static bool con_line_start = true;            /* the console bytes handed to the CDC so far end with a line end */

static bool cdc_reply_pending(void)
{
    return cdc_out_pos != cdc_out_len || cdc_stream != CDC_STREAM_NONE;
}

/* appends text + CR LF if it fits */
static bool cdc_put_line(const char *s, size_t n)
{
    if (cdc_out_pos != 0u) { /* keep the pending bytes at the start */
        memmove(cdc_out, cdc_out + cdc_out_pos, cdc_out_len - cdc_out_pos);
        cdc_out_len = (uint16_t)(cdc_out_len - cdc_out_pos);
        cdc_out_pos = 0u;
    }
    if (n + 2u > sizeof cdc_out - cdc_out_len)
        return false;
    memcpy(cdc_out + cdc_out_len, s, n);
    cdc_out[cdc_out_len + n] = '\r';
    cdc_out[cdc_out_len + n + 1u] = '\n';
    cdc_out_len = (uint16_t)(cdc_out_len + n + 2u);
    return true;
}

static void cdc_reply(const char *s)
{
    (void)cdc_put_line(s, strlen(s)); /* single lines are short: the buffer is empty when a command runs */
}

/* the streamed replies ("screen" rows, "help" lines): as many lines as fit */
static void cdc_fill(void)
{
    char row[RU_CDC_ROW_MAX];
    while (cdc_stream == CDC_STREAM_SCREEN) {
        if (cdc_stream_i == RU_CGA_ROWS) {
            if (cdc_put_line("RP2ATU: screen end", 18u))
                cdc_stream = CDC_STREAM_NONE;
            return;
        }
        if (sizeof cdc_out - (cdc_out_len - cdc_out_pos) < sizeof row + 2u)
            return;
        const unsigned n = ru_cdc_screen_row(&cdc_snap, cdc_stream_i, row);
        if (!cdc_put_line(row, n))
            return;
        cdc_stream_i++;
    }
    while (cdc_stream == CDC_STREAM_HELP) {
        const char *l = ru_cdc_help_line(cdc_stream_i);
        if (l == NULL) {
            cdc_stream = CDC_STREAM_NONE;
            return;
        }
        if (!cdc_put_line(l, strlen(l)))
            return;
        cdc_stream_i++;
    }
}

static void cdc_drop_reply(void)
{
    cdc_out_pos = cdc_out_len = 0u;
    cdc_stream = CDC_STREAM_NONE;
}

/* reply bytes -> TX FIFO, only what fits now (never waits); true = something happened */
static bool cdc_pump(uint64_t now)
{
    if (!cdc_reply_pending())
        return false;
    if (!tud_cdc_connected()) { /* no terminal (DTR off): nobody reads the reply */
        cdc_drop_reply();
        rp2atu_cdc_replies_dropped++;
        return true;
    }
    cdc_fill();
    uint32_t n = cdc_out_len - cdc_out_pos;
    const uint32_t room = tud_cdc_write_available();
    if (n > room)
        n = room;
    if (n != 0u) {
        cdc_out_pos = (uint16_t)(cdc_out_pos + tud_cdc_write(cdc_out + cdc_out_pos, n));
        cdc_progress_us = now;
    }
    (void)tud_cdc_write_flush();
    if (cdc_out_pos == cdc_out_len)
        cdc_out_pos = cdc_out_len = 0u;
    if (cdc_reply_pending() && now - cdc_progress_us >= TERM_CORE1_CDC_STALL_US) {
        cdc_drop_reply(); /* the terminal does not read: give core 0's console back its way out */
        rp2atu_cdc_replies_dropped++;
    }
    return n != 0u;
}

static void cdc_exec(uint64_t now)
{
    char line[96];
    rp2atu_cdc_cmds++;
    cdc_progress_us = now;
    switch (cdc_cmd.kind) {
    case RU_CDC_EMPTY:
        break;
    case RU_CDC_HELP:
        cdc_stream = CDC_STREAM_HELP;
        cdc_stream_i = 0u;
        break;
    case RU_CDC_SCREEN:
        ru_cga_card_snapshot(lk.card, &cdc_snap);
        ru_cdc_screen_begin(&cdc_snap, line, sizeof line);
        cdc_reply(line);
        cdc_stream = CDC_STREAM_SCREEN;
        cdc_stream_i = 0u;
        break;
    case RU_CDC_RESET:
        term_cmd(NULL, 'b');
        cdc_reply("RP2ATU: reset requested (as Ctrl+] b)");
        break;
    case RU_CDC_SETUP:
        term_cmd(NULL, 's');
        cdc_reply("RP2ATU: restart into the BIOS setup requested (as Ctrl+] s)");
        break;
    case RU_CDC_RTC:
        /* U6a: core 0 owns I2C and rtclock - only the request; its answer comes through the console ring */
        if (lk.rtc_req != NULL)
            *lk.rtc_req = 1u;
        else
            cdc_reply("RP2ATU: rtc: not available");
        break;
    case RU_CDC_KEYS: {
        if (cdc_keys_pos != 0u) {
            memmove(cdc_keys, cdc_keys + cdc_keys_pos, cdc_keys_len - cdc_keys_pos);
            cdc_keys_len = (uint16_t)(cdc_keys_len - cdc_keys_pos);
            cdc_keys_pos = 0u;
        }
        if (cdc_cmd.nkeys > sizeof cdc_keys - cdc_keys_len) {
            snprintf(line, sizeof line, "RP2ATU: keys refused - %u bytes of earlier keys still waiting",
                     (unsigned)cdc_keys_len);
        } else {
            memcpy(cdc_keys + cdc_keys_len, cdc_cmd.keys, cdc_cmd.nkeys);
            cdc_keys_len = (uint16_t)(cdc_keys_len + cdc_cmd.nkeys);
            snprintf(line, sizeof line, "RP2ATU: keys queued (%u bytes)", (unsigned)cdc_cmd.nkeys);
        }
        cdc_reply(line);
        break;
    }
    case RU_CDC_ERROR:
        cdc_reply(cdc_cmd.msg);
        break;
    }
}

/* received bytes -> lines -> commands; stops at the first command with a reply (the rest waits for the next pass) */
static bool cdc_input(uint64_t now)
{
    bool work = false;
    while (!cdc_reply_pending()) {
        if (cdc_rx_pos == cdc_rx_len) {
            if (tud_cdc_available() == 0u)
                break;
            cdc_rx_len = (uint8_t)tud_cdc_read(cdc_rx, sizeof cdc_rx);
            cdc_rx_pos = 0u;
            if (cdc_rx_len == 0u)
                break;
        }
        work = true;
        const ru_cdc_line_res_t r = ru_cdc_line_byte(&cdc_line, cdc_rx[cdc_rx_pos++]);
        if (r == RU_CDC_LINE_READY) {
            ru_cdc_cmd_parse(cdc_line.buf, &cdc_cmd);
            cdc_exec(now);
        } else if (r == RU_CDC_LINE_TOO_LONG) {
            cdc_progress_us = now;
            cdc_reply("RP2ATU: line too long (at most 200 characters)");
        }
    }
    return work;
}

/* "keys" bytes -> cdc_term while the key gate is open (as UART bytes); 00h = term_in_flush ({ESC} / end of a text) */
static bool cdc_keys_feed(uint64_t now)
{
    bool work = false;
    while (cdc_keys_pos != cdc_keys_len && key_gate_open(now)) {
        const uint8_t b = cdc_keys[cdc_keys_pos++];
        if (b == 0u) {
            /* end of a "keys" text: as the runner's --keys-at - held modifiers stay down until term_in_poll lets
             * them go (150 ms), so two Shift+arrow commands in a row are one held Shift, as from a terminal */
            if (cdc_term.mods_held == 0u || cdc_term.state != TERM_IN_NORMAL)
                term_in_flush(&cdc_term);
        } else
            term_in_byte(&cdc_term, b, now);
        work = true;
    }
    if (cdc_keys_pos == cdc_keys_len)
        cdc_keys_pos = cdc_keys_len = 0u;
    return work;
}

/* backpressure gate of the key input (see key_gate.h) */
static inline bool key_gate_open(uint64_t now)
{
    return ru_key_gate_open(&gate, ru_spsc_free(lk.keys), lk.keys->tail, now, TERM_CORE1_KEY_ROOM,
                            TERM_CORE1_KEY_STALL_US);
}

/* console ring -> USB CDC (stdio_usb drops while no terminal has DTR set); returns the bytes taken */
static uint32_t con_drain(void)
{
    const uint8_t *p;
    uint32_t n, total = 0;
    while ((n = ru_spsc_peek(lk.con, &p)) != 0u) {
        stdio_put_string((const char *)p, (int)n, false, false);
        con_line_start = p[n - 1u] == '\n';
        ru_spsc_consume(lk.con, n);
        total += n;
    }
    rp2atu_con_out_bytes += total;
    return total;
}

static void core1_main(void)
{
    /* U2: core 0 writes the settings sector through flash_safe_execute, which parks this core in the SDK's lockout
     * handler (in RAM, interrupts off) - it must be registered before anything else runs here */
    multicore_lockout_victim_init();
    /* the SDK's default alarm pool (timer IRQ) on this core: stdio_usb asserts it runs on the pool's core */
    alarm_pool_init_default();
    /* U5: the application owns TinyUSB (composite CDC + reset + MSC, usb_desc.c): init here, on this core (USB
     * interrupt on core 1), before stdio_init_all; stdio_usb then only uses the CDC (no own init / IRQ task) */
    tusb_init();
    board_wdog_usb_irq_count_install(); /* USB interrupts counted in the breadcrumbs */
    stdio_init_all();
    uart_term_init();

    ru_vt_out_init(&vt);
    ru_vt_out_invalidate(&vt); /* PuTTY gets the full screen from the first frame */
    dirty = true;
    term_in_init(&term, key_sink, NULL);
    term_in_set_cmd(&term, term_cmd, NULL);
    ru_cdc_line_init(&cdc_line);
    term_in_init(&cdc_term, key_sink, NULL);
    term_in_set_cmd(&cdc_term, term_cmd, NULL);

    const volatile uint32_t *writes = (const volatile uint32_t *)&lk.card->writes;
    uint32_t last_writes = *writes;
    uint8_t last_hint = lk.card->hint_seq;
    uint64_t t0 = time_us_64();
    uint64_t last_step = t0;
    uint64_t last_rx = t0;
    ru_key_gate_init(&gate, lk.keys->tail, t0);
    bool ready = !lk.test_mode;
    if (ready)
        *lk.con_ready = 1u;

    for (;;) {
        board_wdog_beat(); /* core 0 feeds the watchdog only while this moves */
        RP2ATU_C1_AT(RU_C1_TUD);
        /* USB device task in thread mode, every pass (U5): MSC callbacks may wait for core 0 later, which must
         * not block the UART RX or flash_safe_execute's lockout interrupt */
        tud_task();
        RP2ATU_C1_AT(RU_C1_GLUE);
        usb_msc_glue_poll();
        RP2ATU_C1_AT(RU_C1_CON);

        uint64_t now = time_us_64();
        bool work = tud_task_event_ready();

        /* console. Test build: hold the start lines until the CDC terminal set DTR (a serial reader after flash-usb:
         * re-enumeration + port open take a few seconds), at most TERM_CORE1_CDC_WAIT_MS_TEST, then give the terminal
         * TERM_CORE1_CDC_SETTLE_MS for its first read. */
        if (!ready && (stdio_usb_connected() || now - t0 >= (uint64_t)TERM_CORE1_CDC_WAIT_MS_TEST * 1000u)) {
            sleep_ms(TERM_CORE1_CDC_SETTLE_MS);
            ready = true;
            *lk.con_ready = 1u;
            now = time_us_64();
        }
        /* nothing into the CDC while the re-enumeration has the pull-up off: stdio_usb would wait 500 ms per write
         * for a host that is gone (the ring holds the bytes meanwhile). Interactive: the command console's reply
         * first - the console ring waits while one is pending, a new command is read only at a console line start */
        if (ready && !usb_msc_glue_offline()) {
            if (!lk.test_mode && cdc_pump(now))
                work = true;
            if ((lk.test_mode || !cdc_reply_pending()) && con_drain() != 0u)
                work = true;
            if (!lk.test_mode && con_line_start && cdc_input(now))
                work = true;
            if (!lk.test_mode && cdc_pump(now)) /* a fresh reply out at once */
                work = true;
        }

        /* input */
        RP2ATU_C1_AT(RU_C1_INPUT);
        uint8_t b;
        if (lk.test_mode) {
            /* the test build takes no keys and no Ctrl+] commands: received bytes are only counted */
            while (uart_term_rx_byte(&b)) {
                rp2atu_term_rx_discarded++;
                work = true;
            }
        } else {
            /* a byte goes to term_in only while the key ring has room for all codes it can make
             * (TERM_IN_MAX_CODES = 10 <= TERM_CORE1_KEY_ROOM: a pending Esc + an Alt+keypad entry; phase T: held
             * modifiers let go + Esc + a Ctrl key) - or while core 0 has not taken a code for TERM_CORE1_KEY_STALL_US with the
             * ring short of room (hung guest): then the bytes go on, key_sink drops (and counts) what does not fit,
             * and Ctrl+] r/b stay reachable (key_gate.h) */
            bool was_stalled = gate.stalled;
            while (key_gate_open(now) && uart_term_rx_byte(&b)) {
                /* first byte after >= TERM_CORE1_RX_IDLE_US of silence: a terminal opened later (or reconnected)
                 * gets the full picture */
                if (now - last_rx >= TERM_CORE1_RX_IDLE_US) {
                    ru_vt_out_invalidate(&vt);
                    rp2atu_term_redraws_on_input++;
                }
                last_rx = now;
#if RP2ATU_WD_TEST
                wd_test_key(b);
#endif
                term_in_byte(&term, b, now);
                dirty = true;
                work = true;
            }
            /* term_in_poll may let held modifiers go and emit the pending Esc (<= 3 + 2 codes, phase T): only with
             * real room in the key ring (TERM_CORE1_KEY_ROOM = 12 >= 8) - not merely an open gate: a stalled gate
             * lets bytes through, but the release codes of held modifiers must not be dropped (stuck Shift); else
             * the poll waits a pass */
            if (ru_spsc_free(lk.keys) >= TERM_CORE1_KEY_ROOM)
                term_in_poll(&term, now);
            /* the CDC console's "keys", behind the UART bytes of this pass */
            if (ru_spsc_free(lk.keys) >= TERM_CORE1_KEY_ROOM && cdc_term.mods_held != 0u)
                term_in_poll(&cdc_term, now); /* held modifiers of the CDC "keys" path go after TERM_IN_MOD_RELEASE_US */
            if (cdc_keys_feed(now))
                work = dirty = true;
            if (gate.stalled && !was_stalled)
                rp2atu_term_key_stalls++;
        }

        /* screen */
        RP2ATU_C1_AT(RU_C1_SCREEN);
        uint32_t w = *writes;
        uint8_t h = lk.card->hint_seq;
        if (w != last_writes || h != last_hint) {
            last_writes = w; /* read before the snapshot: a later change is seen on the next pass */
            last_hint = h;
            dirty = true;
        }
        uint32_t wait_us = TERM_CORE1_IDLE_US;
        if (dirty && !uart_term_tx_busy()) {
            uint64_t el = now - last_step;
            if (el >= TERM_CORE1_STEP_MIN_US) {
                uint32_t e = el > 20000u ? 20000u : (uint32_t)el;
                uint32_t budget = e * TERM_CORE1_LINE_NUM / TERM_CORE1_LINE_DEN;
                if (budget > TERM_CORE1_BUDGET_CAP)
                    budget = TERM_CORE1_BUDGET_CAP;
                ru_cga_card_snapshot(lk.card, &snap);
                rp2atu_term_snapshots++;
                size_t n = ru_vt_out_step(&vt, &snap, txbuf, budget);
                last_step = now;
                if (n != 0u) {
                    rp2atu_term_steps++;
                    uart_term_tx_start(txbuf, (uint32_t)n); /* stays dirty: the pass may continue */
                } else {
                    dirty = false; /* settled (budget >= RU_VT_OUT_MIN_BUDGET, so 0 means nothing to do) */
                }
                work = true;
            } else {
                wait_us = TERM_CORE1_STEP_MIN_US - (uint32_t)el; /* step pacing */
            }
        }

        /* Idle: wait for an event instead of spinning (XIP/bus share with core 0). Wakes: the UART RX and USB
         * interrupts (enabled on this core), core 0's __sev() after a console push, or the timeout - at most
         * TERM_CORE1_IDLE_US, which also paces the end of a TX DMA transfer (no DMA interrupt), the card's change
         * counter and term_in's Esc timeout. */
        if (!work) {
            RP2ATU_C1_AT(RU_C1_IDLE);
            (void)best_effort_wfe_or_timeout(make_timeout_time_us(wait_us));
        }
    }
}

void term_core1_launch(const term_core1_link_t *link)
{
    lk = *link;
    multicore_launch_core1(core1_main);
}
