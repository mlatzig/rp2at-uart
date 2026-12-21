/* term_keys.h - key names of the terminal input (new module of rp2at-uart, U4 remote work): "{F2}" -> the bytes PuTTY
 * sends for that key (term_in.h understands all of them). Shared by the host runner's --keys-at and the USB CDC
 * console's "keys" command (cdc_cmd.h). Host-testable C11, no globals.
 *
 * Names (case-insensitive, with the braces): {ENTER} CR, {ESC} 1Bh, {TAB} 09h, {BKSP} 7Fh, {UP} {DOWN} {RIGHT} {LEFT}
 * ESC [ A/B/C/D, {HOME} {INS} {DEL} {END} {PGUP} {PGDN} ESC [ 1~ .. 6~, {F1}..{F12} ESC [ 11~ 12~ 13~ 14~ 15~ 17~ 18~
 * 19~ 20~ 21~ 23~ 24~ (PuTTY's default "ESC [n~" function keys).
 *
 * Modifier prefixes (phase T): {SHIFT+UP}, {CTRL+F5}, {CTRL+ALT+DEL}, ... = any of SHIFT+ CTRL+ ALT+ (each once,
 * any order, case-insensitive) before an arrow, {HOME} {END} {INS} {DEL} {PGUP} {PGDN} or {F1}..{F12}: the xterm
 * sequence with m = 1 + Shift 1 + Alt 2 + Ctrl 4: ESC [ 1 ; m A-D / H / F (arrows, Home, End), ESC [ n ; m ~ (n = 2 3 5 6
 * and 15 17 18 19 20 21 23 24 for F5-F12), ESC [ 1 ; m P-S (F1-F4); {CTRL+ALT+DEL} = ESC [ 3 ; 7 ~. {SHIFT+TAB} =
 * ESC [ Z. {ALT+<c>} = ESC c for one printable character c (not "[" and "O"; they would start a CSI / SS3
 * sequence). Anything else with a prefix (a prefix twice, {CTRL+ENTER}, {SHIFT+x}) is unknown. */
#ifndef RP2ATU_TERM_KEYS_H
#define RP2ATU_TERM_KEYS_H

#include <stddef.h>

/* p points at a '{': the byte sequence of the key name there (NUL-terminated) and *name_len = the name's length with
 * both braces; NULL (and *name_len untouched) if p holds no known name. A modified name is built in a static buffer:
 * the result is valid until the next call (callers consume it at once; one caller at a time). */
const char *ru_term_key_seq(const char *p, size_t *name_len);

#endif
