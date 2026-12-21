/* Without disk tools or halt (H1 task 3; setup hint and POST beep since U2 task 3).
 * bios_post.c - the POST window after the POST with the setup hint (bios.h "POST window"), the beep (bios.h "POST
 * beep"), the text helpers of the POST and the E9h line. The ROM's POST wait loop: tools/mkbios.py. Without a platform
 * (or when its post_wait says no) the window opens and closes at once and CS:IP stays untouched, so the reset path goes
 * on to INT 19h. DEL/F2 in the window open the setup page (bios_setup.c), which then runs in the same wait loop. */
#include <string.h>

#include "rp2atu/bios_internal.h"
#include "rp2atu/bios_rom.h"
#include "rp2atu/pit.h"

#define TEXT_COLS 80u
#define SC_DEL 0x53u
#define SC_F2 0x3Cu
#define HINT_ROW 24u
#define HINT_ATTR 0x07u
#define HINT_TEXT "Press DEL or F2 for Setup"

/* device time (nominal CPU cycles, 105/22 MHz) of us microseconds, rounded up */
static uint64_t us_to_device(uint32_t us)
{
    return ((uint64_t)us * 105u + 21u) / 22u;
}

/* ---- screen (text mode 3, page 0 at B800:0000) ---- */

void bios_post_put_text(bios_t *b, unsigned row, const char *text, uint8_t attr)
{
    uint8_t cells[TEXT_COLS * 2u];
    for (unsigned i = 0; i < TEXT_COLS; i++) {
        cells[i * 2u] = ' ';
        cells[i * 2u + 1u] = attr;
    }
    for (unsigned i = 0; text[i] != '\0' && i < TEXT_COLS; i++)
        cells[i * 2u] = (uint8_t)text[i];
    machine_copy_in(b->m, BIOS_TEXT_VRAM + row * TEXT_COLS * 2u, cells, TEXT_COLS * 2u);
}

void bios_text_put(bios_t *b, unsigned row, unsigned col, const char *text, uint8_t attr)
{
    uint8_t cells[TEXT_COLS * 2u];
    unsigned n = 0;
    for (; text[n] != '\0' && col + n < TEXT_COLS; n++) {
        cells[n * 2u] = (uint8_t)text[n];
        cells[n * 2u + 1u] = attr;
    }
    if (n != 0u)
        machine_copy_in(b->m, BIOS_TEXT_VRAM + (row * TEXT_COLS + col) * 2u, cells, n * 2u);
}

/* ---- port E9h ---- */

static void e9_str(bios_t *b, const char *s)
{
    for (; *s != '\0'; s++)
        bios_out(b, 0xE9u, (uint8_t)*s);
}

void bios_e9_line(bios_t *b, const char *tag, const char *text)
{
    bios_out(b, 0xE9u, '[');
    e9_str(b, tag);
    e9_str(b, "] ");
    e9_str(b, text);
    e9_str(b, "\r\n");
}

/* ---- keyboard buffer (40:1Ah head, 40:1Ch tail, words 40:1Eh..40:3Dh) ---- */

static uint16_t next_slot(uint16_t p)
{
    p = (uint16_t)(p + 2u);
    return p >= BDA_KB_BUFFER_END ? (uint16_t)BDA_KB_BUFFER : p;
}

static void kbd_flush(bios_t *b)
{
    bios_set_bda16(b, BDA_KB_HEAD, bios_bda16(b, BDA_KB_TAIL));
}

/* DEL (5300h, grey Del 53E0h, keypad '.' with NumLock 532Eh) or F2 (3C00h) anywhere in the buffer */
static bool setup_key_typed(bios_t *b)
{
    uint16_t tail = bios_bda16(b, BDA_KB_TAIL);
    for (uint16_t p = bios_bda16(b, BDA_KB_HEAD); p != tail; p = next_slot(p)) {
        uint8_t scan = (uint8_t)(bios_bda16(b, p) >> 8);
        if (scan == SC_DEL || scan == SC_F2)
            return true;
    }
    return false;
}

uint16_t bios_post_pop_key(bios_t *b)
{
    uint16_t head = bios_bda16(b, BDA_KB_HEAD);
    if (head == bios_bda16(b, BDA_KB_TAIL))
        return 0u;
    uint16_t key = bios_bda16(b, head);
    bios_set_bda16(b, BDA_KB_HEAD, next_slot(head));
    return key;
}

/* ---- the beep (BEL added in U2 task 3) ---- */

void bios_beep(bios_t *b)
{
    uint64_t until = machine_device_time(b->m) + us_to_device(BIOS_BEEP_US);
    if (b->beep_on) { /* no stacking: a BEL during a beep only moves its end */
        b->beep_until = until;
        return;
    }
    bios_out(b, 0x43u, 0xB6u); /* channel 2, lo/hi, mode 3, binary */
    bios_out(b, 0x42u, (uint8_t)BIOS_BEEP_COUNT);
    bios_out(b, 0x42u, (uint8_t)(BIOS_BEEP_COUNT >> 8));
    bios_out(b, 0x61u, (uint8_t)((bios_in(b, 0x61u) & 0x0Fu) | 0x03u));
    b->beep_on = true;
    b->beep_until = until;
    b->beeps++;
}

/* gate and data off - only if channel 2 still plays the beep (a program's own tone stays); channel 2 stays in mode 3
 * with the beep's count (as the IBM BIOS leaves it) */
void bios_beep_end(bios_t *b)
{
    if (!b->beep_on)
        return;
    b->beep_on = false;
    const pit_t *t = &b->m->pit;
    if (pit_mode(t, 2u) == 3u && pit_reload(t, 2u) == BIOS_BEEP_COUNT)
        bios_out(b, 0x61u, (uint8_t)(bios_in(b, 0x61u) & 0x0Cu));
}

void bios_beep_check(bios_t *b)
{
    if (b->beep_on && machine_device_time(b->m) >= b->beep_until)
        bios_beep_end(b);
}

/* ---- phases ---- */

void bios_request_setup(bios_t *b)
{
    b->setup_req = true;
}

void bios_post_begin(bios_t *b)
{
    cpu_t *c = &b->m->cpu;
    const bool setup_now = b->setup_req; /* one-shot: consumed by this POST, window or not */
    b->setup_req = false;
    b->post_phase = BIOS_POST_NONE;
    bios_beep(b);
    machine_post_window(b->m, true);
    if (b->plat.post_wait == NULL || !b->plat.post_wait(b->plat.ctx)) {
        machine_post_window(b->m, false); /* no wait wanted: open and close at once */
        return;
    }
    bios_post_put_text(b, HINT_ROW, HINT_TEXT, HINT_ATTR);
    b->post_until = machine_device_time(b->m) + us_to_device(BIOS_POST_WINDOW_US);
    b->post_phase = BIOS_POST_WINDOW;
    b->post_setup_now = setup_now;
    cpu_set_sreg(c, SEG_CS, BIOS_ROM_SEG);
    c->ip = BIOS_OFF_POST_LOOP;
}

/* the window ends (timeout or DEL/F2): hint row cleared, window hook told */
static void window_end(bios_t *b)
{
    bios_post_put_text(b, HINT_ROW, "", HINT_ATTR);
    b->post_phase = BIOS_POST_NONE;
    machine_post_window(b->m, false);
}

void bios_post_wait(bios_t *b)
{
    cpu_t *c = &b->m->cpu;
    c->flags &= (uint16_t)~FLAG_CF; /* live CF: 0 = boot (INT 19h), 1 = wait for the next interrupt */
    if (b->post_phase == BIOS_POST_WINDOW) {
        if (b->post_setup_now || setup_key_typed(b)) {
            b->post_setup_now = false;
            kbd_flush(b); /* the keys typed so far are dropped */
            window_end(b);
            bios_setup_open(b);
        } else if (machine_device_time(b->m) >= b->post_until) {
            window_end(b);
        }
    } else if (b->post_phase == BIOS_POST_SETUP) {
        bios_setup_round(b);
    }
    if (b->post_phase != BIOS_POST_NONE)
        c->flags |= FLAG_CF;
}
