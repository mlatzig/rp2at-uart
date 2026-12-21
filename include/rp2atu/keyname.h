/* keyname.h - key names and ASCII characters -> set-1 scancode sequences (the test channel's "key" command and the
 * terminal pass-through). US layout;
 * the guest translates through its own keyboard driver (e.g. KEYB GR). Host-testable C11, no globals.
 *
 * Codes go out as single bytes in set 1 (make, break = make | 80h), extended keys with their E0h prefix as a separate
 * byte before both make and break - exactly what machine_key() takes. Modifiers are the left Ctrl (1Dh), left Alt
 * (38h) and left Shift (2Ah). */
#ifndef RP2ATU_KEYNAME_H
#define RP2ATU_KEYNAME_H

#include <stdbool.h>
#include <stdint.h>

/* Set-1 scancode sequence sink (make and break codes, E0h prefixes included), e.g. machine_key. */
typedef void (*key_sink_fn)(void *ctx, uint8_t code);

/* name: "esc", "f1".."f12", "enter", "tab", "bksp", "up", "down", "left", "right", "home", "end", "pgup", "pgdn",
 * "ins", "del", "space" (case-insensitive), or a single printable ASCII character (literal: "A" = Shift+a, "+" = the
 * plus key); each optionally preceded by modifiers "ctrl+", "alt+", "shift+" (case-insensitive, any order, each at
 * most once). Emits the modifiers' makes in the given order, the key's make+break (a shifted character brings its own
 * Shift around it), then the modifiers' breaks in reverse order. false = unknown name (nothing emitted). */
bool keyname_send(const char *name, key_sink_fn sink, void *ctx);

/* One printable ASCII character (20h-7Eh) as a key press (make+break, Shift around it if the US layout needs it).
 * false = not printable (nothing emitted). */
bool keyname_send_char(uint8_t ch, key_sink_fn sink, void *ctx);

/* One key press (make+break) of key = set-1 make code, | KEYNAME_EXT for an E0h-prefixed key. */
#define KEYNAME_EXT 0x100u
void keyname_press(uint16_t key, key_sink_fn sink, void *ctx);

#endif
