#ifndef RP2ATU_SETTINGS_H
#define RP2ATU_SETTINGS_H

/* Persistent settings of the BIOS setup page (rp2at-uart U2). Pure data and (de)serialisation, no flash access.
 * Block layout (little-endian):
 *   "R2AU" (4), version (1), length = number of field bytes (1), field bytes, CRC-32 over header + fields (4).
 * Decoding is tolerant: a shorter block leaves the missing fields at their defaults, a longer one has its unknown
 * bytes ignored, an out-of-range value falls back to the default of that field.
 * `fields` tells how many known field bytes a valid block carried. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SETTINGS_MAGIC "R2AU"
#define SETTINGS_VERSION 1u
#define SETTINGS_HEADER_BYTES 6u /* magic (4), version, length */
#define SETTINGS_CRC_BYTES 4u

/* Field index = byte position behind the header. New fields only at the end; a dropped field keeps its index as a
 * reserved byte (info label NULL). */
enum {
    SETTINGS_BOOT_ORDER = 0,
    SETTINGS_HARD_DISK = 1,
    SETTINGS_NUMLOCK = 2, /* reserved (was "NumLock at Start"; NumLock is always on) */
    SETTINGS_SPEAKER_LED = 3,
    SETTINGS_FIELD_COUNT
};
#define SETTINGS_BOOT_A_C 0u
#define SETTINGS_BOOT_C_A 1u
#define SETTINGS_BOOT_A_ONLY 2u
#define SETTINGS_HDD_AUTO 0u
#define SETTINGS_HDD_OFF 1u
#define SETTINGS_SPEAKER_LED_ON 0u
#define SETTINGS_SPEAKER_LED_OFF 1u

typedef struct {
    const char *label;        /* "Boot Order"; NULL = reserved byte */
    const char *const *names; /* count value names */
    uint8_t count;
    uint8_t def;
    const char *help; /* setup page help column, English, word-wrapped by the page */
} settings_field_info_t;

typedef struct {
    uint8_t v[SETTINGS_FIELD_COUNT];
    uint8_t fields; /* known field bytes the decoded block carried (0 = defaults only); not compared, not encoded */
} settings_t;

typedef enum {
    SETTINGS_LOAD_OK,
    SETTINGS_LOAD_EMPTY,   /* erased sector (FF FF FF FF) or too short for a header */
    SETTINGS_LOAD_FOREIGN, /* another magic */
    SETTINGS_LOAD_BAD_VERSION,
    SETTINGS_LOAD_BAD_CRC /* CRC mismatch or the block is cut off before its CRC */
} settings_load_t;

const settings_field_info_t *settings_field(unsigned field); /* NULL for field >= SETTINGS_FIELD_COUNT */
void settings_defaults(settings_t *s);
uint8_t settings_get(const settings_t *s, unsigned field);
const char *settings_value_name(const settings_t *s, unsigned field);
void settings_step(settings_t *s, unsigned field, int dir); /* +1/-1, wrapping; reserved fields untouched */
bool settings_equal(const settings_t *a, const settings_t *b);
size_t settings_block_size(void);                          /* 6 + SETTINGS_FIELD_COUNT + 4 = 14 */
size_t settings_encode(const settings_t *s, uint8_t *out); /* out: >= settings_block_size() bytes; returns it */
/* Always fills s (defaults where the block says nothing valid); the result tells why. */
settings_load_t settings_decode(const uint8_t *blk, size_t avail, settings_t *s);
const char *settings_load_name(settings_load_t r); /* "ok", "empty", "foreign", "bad version", "bad crc" */
bool settings_hdd_auto(const settings_t *s);       /* Hard Disk C: Auto */
bool settings_speaker_led(const settings_t *s);  /* On: speaker tones flash the status LED */
bool settings_has(const settings_t *s, unsigned field); /* the loaded block carried this field */

#endif
