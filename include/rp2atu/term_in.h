/* term_in.h - terminal byte stream -> keys (rp2at-uart H1; the terminal input of the UART console). US layout (keyname.h); output as set-1 scancodes through a
 * key_sink_fn. Host-testable C11, no globals.
 *
 * Bytes:
 *   20h-7Eh          the character's key (Shift around it if needed)
 *   01h-1Ah          Ctrl+letter, except 08h (Backspace), 09h (Tab), 0Dh (Enter); 0Ah ignored; 7Fh Backspace
 *   1Bh (ESC)        starts a sequence; alone = Esc key once TERM_IN_ESC_TIMEOUT_US passed without a follow-up byte
 *                    (term_in_poll, or the next byte arriving later). ESC + anything but "[" / "O" within the timeout
 *                    = Esc key, then that byte as usual (ESC ESC: the first Esc at once, the second waits).
 *   ESC + 20h-7Eh    (not "[" / "O") within the timeout: Alt+key (Alt make, key with Shift if needed, Alt break).
 *                    Alt+"[" and Alt+"O" cannot be sent: they are taken as the start of a CSI / SS3 sequence.
 *   1Dh (Ctrl+])     runner command prefix: next byte r/b/s/q -> cmd callback, 1Dh -> a real Ctrl+] key (1Dh) to
 *                    the guest, anything else -> ignored (both bytes). The prefix has no timeout: it waits for the next byte.
 *   80h-FFh          UTF-8 (PuTTY "Translation: UTF-8"): 2-4 byte sequences are decoded and mapped to CP437
 *                    (ru_cp437_from_unicode); a character that is not a plain ASCII key (umlauts, box drawing, ...) is
 *                    typed as an Alt+keypad entry: Alt make, the keypad digits of the decimal code (no leading
 *                    zeros), Alt break - at most 8 scancodes. Characters without a CP437 code, invalid or overlong
 *                    sequences are dropped; a sequence interrupted by ESC or a control byte is dropped and the
 *                    byte is processed as usual.
 *   ESC [ Z          Shift+Tab (Shift held, see below)
 *   ESC O A/B/C/D    Ctrl+Up/Down/Right/Left (PuTTY's default with Ctrl; Ctrl held, see below)
 *   ESC [ ... final  CSI (PuTTY and xterm-style terminals; phase T), m = xterm modifier parameter:
 *                      ESC [ A-D, ESC [ 1 ; m A-D      arrows
 *                      ESC [ H / F, ESC [ 1 ; m H / F  Home / End
 *                      ESC [ E, ESC [ 1 ; m E          keypad 5 (4Ch, xterm "Begin")
 *                      ESC [ n ~, ESC [ n ; m ~        n = 1/4 Home/End, 2 Ins, 3 Del, 5/6 PgUp/PgDn, 11-14 F1-F4 (PuTTY),
 *                                                      15 17 18 19 20 21 23 24 F5-F12
 *                      ESC [ 1 ; m P-S                 F1-F4 (xterm with modifiers)
 *                    m = 1 + bits (1 Shift, 2 Alt, 4 Ctrl), 2..8; a larger m (meta bits of some terminals) counts as
 *                    (m - 1) & 7; m = 1, 0 or missing = no modifier. Letter finals (A-F, H) take no parameter, "1" or
 *                    "1 ; m" (an empty first parameter counts as 1); any other first parameter drops the sequence.
 *                    Dropped: unknown key numbers, more than two parameters, non-numeric parameters (ESC [ ? ...,
 *                    ESC [ < ... mouse reports, intermediate bytes),
 *                    P-S without "1 ; m", Z with parameters. ESC [ 3 ; 7 ~ (Ctrl+Alt+Del) is a real warm boot.
 *   ESC O x          SS3: P/Q/R/S F1-F4, H/F Home/End (an ESC or control byte inside CSI/SS3 ends the sequence and is
 *                    processed as usual: ESC [ 1 ESC [ A = Up)
 *
 *   1Ch/1Eh/1Fh      Ctrl+\ (key 2Bh), Ctrl+^ (key 07h '6'), Ctrl+_ (key 0Ch '-'); each as Ctrl make, key, key break, Ctrl break
 *   anything else (00h, invalid UTF-8, unknown or malformed sequences, a sequence interrupted by the timeout - the
 *   timeout counts from its last byte) is dropped.
 *
 * Held modifiers (phase T): a CSI/SS3 key with modifiers (and PuTTY's ESC O A-D, ESC [ Z) sends the modifiers'
 * make codes (order Ctrl 1Dh, Alt 38h, Shift 2Ah) before the key and leaves them down while further keys with the same
 * set follow - autorepeated Shift+arrows look like a held Shift, as on a real keyboard (programs that read the shift
 * state when they fetch the key, e.g. EDIT, see every arrow shifted). A key with another set makes/breaks only the
 * difference. They are let go (breaks in reverse order: Shift AAh, Alt B8h, Ctrl 9Dh) before any other input - a plain
 * character, a control byte, an Esc key, ESC + character (Alt+key), a UTF-8 character, Ctrl+] - and on
 * TERM_IN_MOD_RELEASE_US without a byte (term_in_poll), on term_in_flush and term_in_reset. An unknown or unfinished
 * sequence does not let go. One term_in_byte / term_in_poll call emits at most TERM_IN_MAX_CODES codes. */
#ifndef RP2ATU_TERM_IN_H
#define RP2ATU_TERM_IN_H

#include <stdbool.h>
#include <stdint.h>

#include "rp2atu/keyname.h"

#define TERM_IN_ESC_TIMEOUT_US 50000u
#define TERM_IN_PARAM_MAX 8u   /* CSI parameter bytes kept; longer sequences are dropped */
#define TERM_IN_MOD_RELEASE_US 150000u /* held modifiers are let go this long after the last byte */
#define TERM_IN_MAX_CODES 10u  /* bound of codes per call (core 1 keeps 12 slots free): H1 an Esc + an Alt+keypad
                                * entry; T e.g. 3 breaks + Esc + Ctrl+\ = 9, a modifier change + E0h key <= 3 + 4 */
#define TERM_IN_MOD_SHIFT 1u   /* mods_held bits = xterm modifier parameter - 1 */
#define TERM_IN_MOD_ALT 2u
#define TERM_IN_MOD_CTRL 4u

/* Runner command (second byte after Ctrl+]): c is 'r' (redraw), 'b' (reset), 's' (reset into the BIOS setup) or 'q'
 * (quit). */
typedef void (*term_in_cmd_fn)(void *ctx, char c);

typedef enum { TERM_IN_NORMAL, TERM_IN_ESC, TERM_IN_CSI, TERM_IN_SS3, TERM_IN_CMD } term_in_state_t;

typedef struct {
    key_sink_fn sink;
    void *ctx;
    term_in_state_t state;
    uint64_t last_us;                 /* time of the sequence's last byte */
    uint8_t param[TERM_IN_PARAM_MAX]; /* CSI parameter/intermediate bytes */
    uint8_t nparam;
    bool bad;                         /* CSI too long: drop at the final byte */
    term_in_cmd_fn cmd;               /* runner command callback (Ctrl+] r/b/s/q), may be NULL */
    void *cmd_ctx;
    uint8_t utf_need;                 /* UTF-8 continuation bytes still expected */
    uint32_t utf_cp, utf_min;         /* code point so far / smallest value for the sequence length (overlong check) */
    uint8_t mods_held;                /* modifiers down (TERM_IN_MOD_*), phase T */
    uint64_t mods_us;                 /* time of the last byte while modifiers are held */
} term_in_t;

void term_in_init(term_in_t *t, key_sink_fn sink, void *ctx);
/* Sets the runner command callback; with none set, Ctrl+] r/b/s/q are ignored. */
void term_in_set_cmd(term_in_t *t, term_in_cmd_fn cmd, void *ctx);
void term_in_byte(term_in_t *t, uint8_t b, uint64_t now_us);
/* Fires the pending lone ESC (or drops an unfinished sequence) once the timeout has passed; lets held modifiers go
 * TERM_IN_MOD_RELEASE_US after the last byte (before a pending Esc: at most 3 breaks + the Esc = 5 codes). */
void term_in_poll(term_in_t *t, uint64_t now_us);
/* At once, without waiting for the timeout: held modifiers are let go, a pending lone ESC becomes the Esc key, an
 * unfinished CSI/SS3 sequence is dropped; back to the normal state. */
void term_in_flush(term_in_t *t);
/* Back to the normal state without any key: everything pending (ESC, CSI/SS3, UTF-8, Ctrl+] prefix) is discarded;
 * held modifiers are let go (their break codes are the only output). For a new terminal client. */
void term_in_reset(term_in_t *t);

#endif
