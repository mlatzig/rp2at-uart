/* cp437.h - CP437 <-> Unicode tables (new module of rp2at-uart, U0). */
#ifndef RP2ATU_CP437_H
#define RP2ATU_CP437_H

#include <stdint.h>

/* UTF-8 encoding of CP437 code c (0..255) into out (1..3 bytes, no terminator); returns the length.
   0x00 -> ' ' (blank cell), 0x01..0x1F and 0x7F -> the CP437 graphic glyphs */
unsigned ru_cp437_utf8(uint8_t c, char out[3]);

/* Reverse mapping: CP437 code for a Unicode code point (0x20..0x7E map to themselves; the glyph codes 01h..1Fh and 7Fh
   map from their Unicode glyphs, e.g. U+263A -> 01h); -1 if the code page has none. */
int ru_cp437_from_unicode(uint32_t cp);

#endif
