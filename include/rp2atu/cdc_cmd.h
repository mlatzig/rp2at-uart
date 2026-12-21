/* cdc_cmd.h - the USB CDC command console of rp2atu, pure part (new module of rp2at-uart, U4 remote work; core 1 runs
 * it in term_core1.c, interactive build only). Host-testable C11, no globals.
 *
 * Line assembly (ru_cdc_line_*): printable ASCII (20h-7Eh) collects into the line, CR or LF ends it, every other byte
 * is ignored; empty lines (CR LF, blank) are not reported. A line longer than RU_CDC_LINE_MAX is dropped as a whole
 * (RU_CDC_LINE_TOO_LONG at its end).
 *
 * Commands (ru_cdc_cmd_parse; the command word is case-insensitive, leading/trailing blanks ignored):
 *   screen        the current 80x25 text screen (core 1 prints the begin line, 25 rows, the end line)
 *   reset         as Ctrl+] b (flush C:/B:, machine reset; refused during a USB hand-over)
 *   setup         as Ctrl+] s (the same restart; the next POST opens the BIOS setup at once)
 *   rtc           (U6a) the battery clock: core 1 only sets a request; core 0 writes a pending set, reads the DS3231
 *                 again and answers "RP2ATU: rtc <rtclock_describe>" plus the counters line on the console
 *   keys <text>   types text as if it came from the terminal: everything after "keys " (blanks included), plain
 *                 characters plus the key names of term_keys.h ({ENTER} {F2} ...). The result (keys/nkeys) is the
 *                 terminal byte stream for term_in, with a 00h mark after each {ESC} and at the end: the receiver
 *                 calls term_in_flush there, so {ESC} is the Esc key at once (not Alt + the next character).
 *   help, ?       the command list (ru_cdc_help_line)
 * Errors (unknown word, arguments where none belong, unknown key name, nothing to type) give RU_CDC_ERROR with the
 * reply line in msg. Every reply line starts with "RP2ATU: ". */
#ifndef RP2ATU_CDC_CMD_H
#define RP2ATU_CDC_CMD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rp2atu/cga_card.h"

#define RU_CDC_LINE_MAX 200u
/* worst expansion of a "keys" text: {F1} = 4 characters -> 5 bytes, plus the final flush mark */
#define RU_CDC_KEYS_MAX (RU_CDC_LINE_MAX * 5u / 4u + 1u)
#define RU_CDC_ROW_MAX (80u * 3u) /* one screen row in UTF-8: at most 80 three-byte characters, no line end */

typedef struct {
    char buf[RU_CDC_LINE_MAX + 1u]; /* the line (NUL-terminated) once RU_CDC_LINE_READY */
    uint16_t len;
    bool overflow; /* the current line is too long: dropped at its end */
    bool done;     /* buf holds a reported line: the next byte starts a new one */
} ru_cdc_line_t;

typedef enum { RU_CDC_LINE_MORE, RU_CDC_LINE_READY, RU_CDC_LINE_TOO_LONG } ru_cdc_line_res_t;

void ru_cdc_line_init(ru_cdc_line_t *l);
/* One received byte. READY: l->buf holds a non-empty line until the next call. */
ru_cdc_line_res_t ru_cdc_line_byte(ru_cdc_line_t *l, uint8_t b);

typedef enum {
    RU_CDC_EMPTY,
    RU_CDC_HELP,
    RU_CDC_SCREEN,
    RU_CDC_RESET,
    RU_CDC_SETUP,
    RU_CDC_KEYS,
    RU_CDC_ERROR,
    RU_CDC_RTC /* appended (U6a) */
} ru_cdc_kind_t;

typedef struct {
    ru_cdc_kind_t kind;
    uint8_t keys[RU_CDC_KEYS_MAX]; /* RU_CDC_KEYS: terminal bytes, 00h = flush mark */
    uint16_t nkeys;
    char msg[96];                  /* RU_CDC_ERROR: the reply line (no line end) */
} ru_cdc_cmd_t;

void ru_cdc_cmd_parse(const char *line, ru_cdc_cmd_t *c);

/* Line i of the help text (no line end), NULL after the last. */
const char *ru_cdc_help_line(unsigned i);

/* The screen's begin line (no line end): "RP2ATU: screen begin 80x25 cursor row R col C" (0-based), or "... cursor
 * hidden (row R col C)". */
void ru_cdc_screen_begin(const ru_text_snap_t *s, char *out, size_t cap);
/* Row `row` of the snapshot as UTF-8 (CP437 -> Unicode as vt_out: ru_cp437_utf8, 00h cells blank), trailing blanks
 * trimmed, no line end, no NUL; out must hold RU_CDC_ROW_MAX bytes. Returns the length. */
unsigned ru_cdc_screen_row(const ru_text_snap_t *s, unsigned row, char *out);

#endif
