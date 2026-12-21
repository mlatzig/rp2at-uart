/* kbc8042.c - 8042 keyboard controller of the AT with the keyboard behind it. See kbc8042.h. */
#include "rp2atu/kbc8042.h"

#include <string.h>

#include "rp2atu/hot.h"

#define KBD_ACK 0xFAu
#define KBD_RESEND 0xFEu
#define KBD_SELFTEST_OK 0xAAu
#define KBD_ECHO 0xEEu

static bool obf(const kbc8042_t *k) { return (k->status & KBC8042_ST_OBF) != 0u; }

/* OBF, SYS (from cmd_byte) and the fixed bits; A2 is kept. */
static void set_status(kbc8042_t *k, bool full)
{
    k->status = (uint8_t)((k->status & KBC8042_ST_A2) | KBC8042_ST_UNINHIBITED | (k->cmd_byte & KBC8042_CMD_SYS) |
                          (full ? KBC8042_ST_OBF : 0u));
}

/* Moves the queue head into the empty output buffer: replies always, scancodes only with the keyboard enabled. */
static void pump(kbc8042_t *k)
{
    if (obf(k) || k->q_count == 0u || k->hold)
        return;
    if (k->q_replies == 0u && (k->cmd_byte & KBC8042_CMD_KBD_OFF) != 0u)
        return;
    k->out_buf = k->q[k->q_head];
    k->q_head = (uint8_t)((k->q_head + 1u) % KBC8042_QUEUE_LEN);
    k->q_count--;
    if (k->q_replies != 0u)
        k->q_replies--;
    set_status(k, true);
}

/* A reply (controller or keyboard): straight into the empty output buffer, else queued behind earlier replies and in
 * front of all scancodes. Dropped if the queue is full. */
static void reply(kbc8042_t *k, uint8_t v)
{
    if (!obf(k) && k->q_count == 0u) {
        k->out_buf = v;
        set_status(k, true);
        return;
    }
    if (k->q_count >= KBC8042_QUEUE_LEN)
        return;
    /* shift the scancodes behind the replies one place up */
    for (unsigned i = k->q_count; i > k->q_replies; i--)
        k->q[(k->q_head + i) % KBC8042_QUEUE_LEN] = k->q[(k->q_head + i - 1u) % KBC8042_QUEUE_LEN];
    k->q[(k->q_head + k->q_replies) % KBC8042_QUEUE_LEN] = v;
    k->q_count++;
    k->q_replies++;
    pump(k);
}

/* Drops the queued scancodes (the keyboard's buffer), keeps queued replies. */
static void flush_scancodes(kbc8042_t *k)
{
    k->q_count = k->q_replies;
}

void kbc8042_init(kbc8042_t *k)
{
    memset(k, 0, sizeof *k);
    k->cmd_byte = KBC8042_CMD_DEFAULT;
    k->out_port = KBC8042_OUT_DEFAULT;
    k->typematic = KBC8042_TYPEMATIC_DEFAULT;
    set_status(k, false);
}

DEV_HOT uint8_t kbc8042_read(kbc8042_t *k, uint8_t port_lsb)
{
    if (port_lsb == 4u)
        return k->status;
    if (port_lsb != 0u)
        return 0xFFu;
    uint8_t v = k->out_buf;
    if (obf(k)) {
        set_status(k, false);
        pump(k);
    }
    return v;
}

void kbc8042_hold_next_reply(kbc8042_t *k)
{
    if (obf(k) && k->q_replies != 0u)
        k->hold = true;
}

void kbc8042_release(kbc8042_t *k)
{
    k->hold = false;
    pump(k);
}

/* Data byte for the keyboard (60h write with no controller command waiting). */
static void keyboard_write(kbc8042_t *k, uint8_t v)
{
    if (k->kbd_pending != 0u) {
        if (k->kbd_pending == 0xF3u)
            k->typematic = (uint8_t)(v & 0x7Fu);
        k->kbd_pending = 0u; /* LED or typematic byte */
        reply(k, KBD_ACK);
        return;
    }
    switch (v) {
    case 0xFFu: /* reset */
        flush_scancodes(k);
        k->scan_off = false;
        k->typematic = KBC8042_TYPEMATIC_DEFAULT;
        reply(k, KBD_ACK);
        reply(k, KBD_SELFTEST_OK);
        break;
    case 0xF5u: /* default and disable */
        flush_scancodes(k);
        k->scan_off = true;
        reply(k, KBD_ACK);
        break;
    case 0xF4u: /* enable */
        k->scan_off = false;
        reply(k, KBD_ACK);
        break;
    case 0xF6u: /* set default */
        k->typematic = KBC8042_TYPEMATIC_DEFAULT;
        reply(k, KBD_ACK);
        break;
    case 0xF2u: /* read ID (MF2: ABh 83h; the second byte goes through the 8042's translation like a scancode) */
        reply(k, KBD_ACK);
        reply(k, 0xABu);
        reply(k, (k->cmd_byte & KBC8042_CMD_TRANSLATE) != 0u ? 0x41u : 0x83u);
        break;
    case 0xEDu: /* LEDs */
    case 0xF3u: /* typematic rate/delay */
        k->kbd_pending = v;
        reply(k, KBD_ACK);
        break;
    case 0xEEu:
        reply(k, KBD_ECHO);
        break;
    default:
        reply(k, KBD_RESEND);
        break;
    }
}

/* Output port write (D1h data): bit 0 = 0 pulses the reset line, which is released again afterwards. */
static void write_out_port(kbc8042_t *k, uint8_t v)
{
    if ((v & KBC8042_OUT_RESET) == 0u)
        k->reset_pulse = true;
    k->out_port = (uint8_t)(v | KBC8042_OUT_RESET);
}

static void controller_cmd(kbc8042_t *k, uint8_t c)
{
    k->pending_cmd = 0u;
    switch (c) {
    case 0x20u:
        reply(k, k->cmd_byte);
        break;
    case 0x60u:
    case 0xD1u:
        k->pending_cmd = c;
        break;
    case 0xAAu:
        reply(k, 0x55u);
        break;
    case 0xABu:
        reply(k, 0x00u);
        break;
    case 0xADu:
        k->cmd_byte = (uint8_t)(k->cmd_byte | KBC8042_CMD_KBD_OFF);
        break;
    case 0xAEu:
        k->cmd_byte = (uint8_t)(k->cmd_byte & ~KBC8042_CMD_KBD_OFF);
        pump(k);
        break;
    case 0xD0u:
        reply(k, k->out_port);
        break;
    default:
        if ((c & 0xF0u) == 0xF0u && (c & KBC8042_OUT_RESET) == 0u)
            k->reset_pulse = true; /* F0h-FEh: pulse output port bit 0 (bits 1-3: nothing wired that matters) */
        break;
    }
}

void kbc8042_write(kbc8042_t *k, uint8_t port_lsb, uint8_t v)
{
    if (port_lsb == 4u) {
        k->status = (uint8_t)(k->status | KBC8042_ST_A2);
        controller_cmd(k, v);
        return;
    }
    if (port_lsb != 0u)
        return;
    k->status = (uint8_t)(k->status & ~KBC8042_ST_A2);
    uint8_t c = k->pending_cmd;
    k->pending_cmd = 0u;
    if (c == 0x60u) {
        k->cmd_byte = v;
        set_status(k, obf(k));
        pump(k); /* bit 4 may have enabled the keyboard */
    } else if (c == 0xD1u) {
        write_out_port(k, v);
    } else {
        keyboard_write(k, v);
    }
}

bool kbc8042_key(kbc8042_t *k, uint8_t scancode_set1)
{
    if (k->scan_off)
        return true; /* the keyboard is not scanning: the key is lost, as on a real keyboard */
    if (k->q_count >= KBC8042_QUEUE_LEN)
        return false;
    k->q[(k->q_head + k->q_count) % KBC8042_QUEUE_LEN] = scancode_set1;
    k->q_count++;
    pump(k); /* stays queued while out_buf is full or the keyboard is disabled */
    return true;
}

DEV_HOT bool kbc8042_irq1(const kbc8042_t *k)
{
    return obf(k) && (k->cmd_byte & KBC8042_CMD_IRQ1) != 0u;
}

DEV_HOT bool kbc8042_a20(const kbc8042_t *k)
{
    return (k->out_port & KBC8042_OUT_A20) != 0u;
}

DEV_HOT bool kbc8042_take_reset(kbc8042_t *k)
{
    bool r = k->reset_pulse;
    k->reset_pulse = false;
    return r;
}
