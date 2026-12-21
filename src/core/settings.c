/* default Boot Order C:, A: since U3 task 4 */
/* settings.c - field table, defaults and the R2AU flash block (settings.h). */
#include "rp2atu/settings.h"

#include <string.h>

#include "rp2atu/crc32.h"

static const char *const boot_names[] = {"A:, C:", "C:, A:", "A: only"};
static const char *const hdd_names[] = {"Auto", "Off"};
static const char *const speaker_led_names[] = {"On", "Off"};

#define N(a) ((uint8_t)(sizeof(a) / sizeof((a)[0])))

static const settings_field_info_t fields[SETTINGS_FIELD_COUNT] = {
    /* U3 task 4: default C:, A: (design decision) - an empty or missing C: falls back to A:; a stored block keeps its
     * value */
    [SETTINGS_BOOT_ORDER] = {"Boot Order", boot_names, N(boot_names), SETTINGS_BOOT_C_A,
                             "Which drives the BIOS tries, in this order. A drive that does not boot passes on to "
                             "the next."},
    [SETTINGS_HARD_DISK] = {"Hard Disk C:", hdd_names, N(hdd_names), SETTINGS_HDD_AUTO,
                            "Auto: use the NOR flash as C: when present. Off: no C:."},
    [SETTINGS_NUMLOCK] = {NULL, NULL, 0, 0, NULL}, /* reserved: NumLock is always on at the POST */
    [SETTINGS_SPEAKER_LED] = {"Speaker LED", speaker_led_names, N(speaker_led_names), SETTINGS_SPEAKER_LED_ON,
                              "The PC speaker is not played as sound. On: tones show as a white flash of the "
                              "status LED."},
};

const settings_field_info_t *settings_field(unsigned field)
{
    return field < SETTINGS_FIELD_COUNT ? &fields[field] : NULL;
}

void settings_defaults(settings_t *s)
{
    for (unsigned i = 0; i < SETTINGS_FIELD_COUNT; i++)
        s->v[i] = fields[i].label ? fields[i].def : 0;
    s->fields = 0;
}

uint8_t settings_get(const settings_t *s, unsigned field)
{
    return field < SETTINGS_FIELD_COUNT ? s->v[field] : 0;
}

const char *settings_value_name(const settings_t *s, unsigned field)
{
    if (field >= SETTINGS_FIELD_COUNT || !fields[field].label)
        return "";
    uint8_t v = s->v[field];
    return fields[field].names[v < fields[field].count ? v : fields[field].def];
}

void settings_step(settings_t *s, unsigned field, int dir)
{
    if (field >= SETTINGS_FIELD_COUNT || !fields[field].label)
        return;
    int n = fields[field].count;
    int v = (int)s->v[field] + (dir < 0 ? -1 : 1);
    s->v[field] = (uint8_t)((v + n) % n);
}

bool settings_equal(const settings_t *a, const settings_t *b)
{
    return memcmp(a->v, b->v, sizeof a->v) == 0;
}

size_t settings_block_size(void)
{
    return SETTINGS_HEADER_BYTES + SETTINGS_FIELD_COUNT + SETTINGS_CRC_BYTES;
}

size_t settings_encode(const settings_t *s, uint8_t *out)
{
    memcpy(out, SETTINGS_MAGIC, 4);
    out[4] = SETTINGS_VERSION;
    out[5] = SETTINGS_FIELD_COUNT;
    for (unsigned i = 0; i < SETTINGS_FIELD_COUNT; i++)
        out[SETTINGS_HEADER_BYTES + i] = fields[i].label ? s->v[i] : 0u; /* reserved bytes are always 0 */
    size_t covered = SETTINGS_HEADER_BYTES + SETTINGS_FIELD_COUNT;
    uint32_t crc = crc32_update(0, out, covered);
    for (unsigned i = 0; i < 4; i++)
        out[covered + i] = (uint8_t)(crc >> (8 * i));
    return covered + SETTINGS_CRC_BYTES;
}

settings_load_t settings_decode(const uint8_t *blk, size_t avail, settings_t *s)
{
    settings_defaults(s);
    if (avail < 4 || (blk[0] == 0xFF && blk[1] == 0xFF && blk[2] == 0xFF && blk[3] == 0xFF))
        return SETTINGS_LOAD_EMPTY;
    if (memcmp(blk, SETTINGS_MAGIC, 4) != 0)
        return SETTINGS_LOAD_FOREIGN;
    if (avail < SETTINGS_HEADER_BYTES)
        return SETTINGS_LOAD_BAD_CRC;
    if (blk[4] != SETTINGS_VERSION)
        return SETTINGS_LOAD_BAD_VERSION;
    size_t len = blk[5];
    size_t covered = SETTINGS_HEADER_BYTES + len;
    if (avail < covered + SETTINGS_CRC_BYTES)
        return SETTINGS_LOAD_BAD_CRC;
    uint32_t want = (uint32_t)blk[covered] | ((uint32_t)blk[covered + 1] << 8) | ((uint32_t)blk[covered + 2] << 16) |
                    ((uint32_t)blk[covered + 3] << 24);
    if (crc32_update(0, blk, covered) != want)
        return SETTINGS_LOAD_BAD_CRC;
    for (unsigned i = 0; i < SETTINGS_FIELD_COUNT && i < len; i++) {
        uint8_t v = blk[SETTINGS_HEADER_BYTES + i];
        if (fields[i].label && v < fields[i].count)
            s->v[i] = v;
    }
    s->fields = (uint8_t)(len < SETTINGS_FIELD_COUNT ? len : SETTINGS_FIELD_COUNT);
    return SETTINGS_LOAD_OK;
}

const char *settings_load_name(settings_load_t r)
{
    switch (r) {
    case SETTINGS_LOAD_OK: return "ok";
    case SETTINGS_LOAD_EMPTY: return "empty";
    case SETTINGS_LOAD_FOREIGN: return "foreign";
    case SETTINGS_LOAD_BAD_VERSION: return "bad version";
    case SETTINGS_LOAD_BAD_CRC: return "bad crc";
    }
    return "?";
}

bool settings_hdd_auto(const settings_t *s)
{
    return s->v[SETTINGS_HARD_DISK] == SETTINGS_HDD_AUTO;
}

bool settings_speaker_led(const settings_t *s)
{
    return s->v[SETTINGS_SPEAKER_LED] == SETTINGS_SPEAKER_LED_ON;
}

bool settings_has(const settings_t *s, unsigned field)
{
    return field < s->fields;
}
