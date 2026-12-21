/* kbc8042.h - 8042 keyboard controller of the AT, with the keyboard behind it. Host-testable C11, no globals: all
 * state lives in the caller's kbc8042_t. The machine has it on ports 60h/64h (machine.h).
 *
 * Port 64h read (status):
 *   bit 0  OBF - out_buf holds a byte not yet read from 60h
 *   bit 1  IBF - always 0 (every write is processed at once)
 *   bit 2  SYS - mirrors cmd_byte bit 2
 *   bit 3  A2  - 1 = the last write went to 64h (command), 0 = to 60h (data)
 *   bit 4  keyboard inhibit switch - always 1 (IBM AT: 1 = keyboard NOT inhibited, the keylock is open)
 *   bits 5-7 (AUXB, timeout, parity) - always 0
 * Port 60h read: out_buf; clears OBF if it was set, and the next queued byte (if any may be delivered) moves into
 * out_buf at once. A read with OBF clear returns the last byte again and changes nothing.
 *
 * Controller commands (write 64h; a command waiting for its data byte is replaced by a new command):
 *   20h      out_buf = cmd_byte
 *   60h      next 60h write -> cmd_byte (bit 0 IRQ1 enable, bit 2 SYS, bit 4 keyboard disabled, bit 6 translate)
 *   AAh      self-test -> 55h          ABh  keyboard interface test -> 00h
 *   ADh      cmd_byte bit 4 = 1 (keyboard disabled)   AEh  cmd_byte bit 4 = 0
 *   D0h      out_buf = out_port
 *   D1h      next 60h write -> out_port (bit 1 = A20); bit 0 = 0 there pulses the reset line: reset_pulse is set and
 *            out_port bit 0 reads 1 again (the line is released after the pulse)
 *   F0h-FFh  pulse output port bits 0-3 for every 0 bit of the low nibble: bit 0 = 0 (e.g. FEh) sets reset_pulse
 *   anything else is ignored.
 * Controller replies (20h, AAh, ABh, D0h) go straight to out_buf if it is empty, else they queue in front of all
 * scancodes (behind earlier replies), so a pending scancode is read first and nothing is lost.
 *
 * Keyboard (write 60h with no controller command waiting) - replies queue like controller replies:
 *   FFh reset   -> FAh AAh (pending scancodes are flushed, scanning on)
 *   F5h         -> FAh (pending scancodes flushed, scanning off: kbc8042_key drops codes)
 *   F4h         -> FAh (scanning on)          F6h -> FAh
 *   F2h ID      -> FAh ABh 41h with translation (cmd_byte bit 6, as a real 8042 passes the MF2 ID 83h through its
 *                  set 2 -> set 1 table), FAh ABh 83h without
 *   EDh LEDs, F3h typematic -> FAh, the data byte that follows (kbd_pending) -> FAh; the F3h byte is kept in
 *                  typematic (the firmware's USB keyboard source repeats keys with it); FFh and F6h restore 2Bh
 *   EEh echo    -> EEh
 *   anything else -> FEh (resend)
 *
 * Scancodes (kbc8042_key): the caller sends set 1 (the USB keyboard source and the host runner's test channel), which
 * the 8042 passes on as "translated set 1" whatever cmd_byte bit 6 says (no set 2 emulation). While the
 * keyboard is disabled (cmd_byte bit 4) scancodes wait in the queue; replies are delivered regardless.
 *
 * IRQ1: kbc8042_irq1() = OBF and cmd_byte bit 0 - a LEVEL; the 8259 is edge-triggered, so the caller forwards it
 * after every port access and every kbc8042_key, and after a 60h read that consumed a byte it must drive the line
 * low once before forwarding the new level (the next byte can be in out_buf at once - see machine.c).
 *
 * Power-up (kbc8042_init): cmd_byte 45h, out_port CFh (reset line released, A20 on), status 14h (SYS, not
 * inhibited), queue empty, scanning on.
 */
#ifndef RP2ATU_KBC8042_H
#define RP2ATU_KBC8042_H

#include <stdbool.h>
#include <stdint.h>

#define KBC8042_QUEUE_LEN 16u

#define KBC8042_ST_OBF 0x01u
#define KBC8042_ST_SYS 0x04u
#define KBC8042_ST_A2 0x08u
#define KBC8042_ST_UNINHIBITED 0x10u

#define KBC8042_CMD_IRQ1 0x01u
#define KBC8042_CMD_SYS 0x04u
#define KBC8042_CMD_KBD_OFF 0x10u
#define KBC8042_CMD_TRANSLATE 0x40u
#define KBC8042_CMD_DEFAULT 0x45u

#define KBC8042_TYPEMATIC_DEFAULT 0x2Bu /* 500 ms, 10.9 per second */

#define KBC8042_OUT_RESET 0x01u /* 0 = CPU held in reset */
#define KBC8042_OUT_A20 0x02u
#define KBC8042_OUT_DEFAULT 0xCFu

typedef struct {
    uint8_t status;        /* 64h read: bit0 OBF, bit1 IBF (always 0 here), bit2 SYS, bit3 A2 (last write 64h),
                            * bit4 inhibit switch (1 = not inhibited), bit5 AUXB (0) */
    uint8_t out_buf;
    uint8_t cmd_byte;      /* 20h/60h: bit0 IRQ1 enable, bit2 SYS, bit4 kbd disabled, bit6 translate (default 45h) */
    uint8_t out_port;      /* D0h/D1h: bit0 reset line (0 = reset), bit1 A20 */
    uint8_t pending_cmd;   /* controller command awaiting a data byte (60h, D1h, ...), 0 = none */
    uint8_t kbd_pending;   /* keyboard command awaiting a data byte (EDh, F3h), 0 = none */
    uint8_t q[16]; uint8_t q_head, q_count;   /* scancodes and replies queued behind out_buf */
    bool reset_pulse;      /* set by FEh or D1h with bit0 = 0, cleared by the machine */
    uint8_t q_replies;     /* the first q_replies queue entries are replies (delivered even with the keyboard
                            * disabled) */
    bool scan_off;         /* keyboard scanning disabled (F5h); kbc8042_key drops codes */
    bool hold;             /* a queued reply waits for its transfer time (kbc8042_hold_next_reply/_release) */
    uint8_t typematic;     /* data byte of the last F3h (bits 6..0), KBC8042_TYPEMATIC_DEFAULT after reset/F6h */
} kbc8042_t;

void kbc8042_init(kbc8042_t *k);
uint8_t kbc8042_read(kbc8042_t *k, uint8_t port_lsb);   /* 0 = 60h, 4 = 64h */
void kbc8042_write(kbc8042_t *k, uint8_t port_lsb, uint8_t v);
bool kbc8042_key(kbc8042_t *k, uint8_t scancode_set1);  /* host keyboard (already translated set 1) */
bool kbc8042_irq1(const kbc8042_t *k);
bool kbc8042_a20(const kbc8042_t *k);
bool kbc8042_take_reset(kbc8042_t *k);
/* Reply pacing: a keyboard sends about one byte per millisecond, so a multi-byte reply (F2h: FAh ABh 41h, FFh: FAh
 * AAh) must not follow the byte read at once - MS-DOS KEYB reads the ID one byte per INT 09h and loses it when the
 * handlers nest. Called before a 60h read: if a reply is queued behind the output buffer, it is held until
 * kbc8042_release (the machine calls it 1 ms later; BIOS code that polls calls it directly). */
void kbc8042_hold_next_reply(kbc8042_t *k);
void kbc8042_release(kbc8042_t *k);

#endif
