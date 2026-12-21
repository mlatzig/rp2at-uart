/* U2 task 3: rows for CGA, QSPI level and PSRAM clock, NOR flash from the board info; no stick/serial/speaker/
 * keyboard/build rows; U5 task 3 the row "Floppy B:".
 * bios_sysconf.c - the box "System Configuration" before the boot (behaviour: bios.h "System Configuration").
 * One table per column: a label and a function that formats the value
 * from the real state (machine, CMOS, BDA, settings, the platform's board info). Drawn straight into the text screen
 * (mode 3, page 0), row by row, without a page buffer.
 *
 * Layout (box column = screen column - BOX_X; box 76 wide, screen columns 2-77, rows from 0):
 *   row 0 top frame, row 1 title (centred), row 2 separator with the divider at box column 37, rows 3 .. 2 + n the
 *   value rows (left: label at 2, ':' at 16, value at 18-35; right: label at 39, ':' at 53, value at 55-73 - a blank
 *   column before the divider and the right frame; longer values are cut), row 3 + n the bottom frame, the cursor at
 *   row 4 + n, column 0 (lower by one line per NOR note: "not supported (EF 40 19)", "read check failed", "QE bit set
 *   (one-time)", per C: note, U3 task 4: erase interrupted, incompatible format, incomplete upload, and the B: note,
 *   U5 task 3: incompatible format). 6 rows on each side (U6a: the right column got "RTC"; bottom frame row 9, cursor row 10).
 * Floppy B: (U5 task 3): "720 KB (flash)" (attached, size from the medium), "incompatible" (a B: of another
 * format, not attached; note "B: incompatible format - not attached" under the box), "not attached" (the
 * firmware image overlaps the B: region or a flash error; note "B: not attached - firmware image overlaps B:" resp.
 * "B: not attached - flash error"), "None".
 * Hard Disk C: (U3 task 4): "15.75 MB" (attached, size in MiB), "15.75 MB (empty)" (blank chip), "incomplete
 * upload", "incompatible format", "erase interrupted", "Off", "none (no NOR)", "not supported". Boot Order: the setting,
 * "(no C:)" behind an order with C: only when there is no C: to boot from.
 * RTC (U6a task 2; the label is 3 characters because "Real-Time Clock" does not fit the label column):
 * "DS3231" (valid time), "DS3231 invalid" (OSF, invalid registers, read error; note "RTC: time invalid - set it with
 * DATE and TIME" under the box), "None" (no chip / no platform hook); the state comes from bios_platform_t.rtc_state. */
#include <stdio.h>
#include <string.h>

#include "rp2atu/bios_internal.h"

#define BOX_X 2u
#define BOX_W 76u
#define BOX_DIV 37u
#define ROW_FIRST 3u
#define COL_L 2u
#define COLON_L 16u
#define WIDTH_L 18u
#define COL_R 39u
#define COLON_R 53u
#define WIDTH_R 19u

#define ATTR_BOX 0x07u /* the whole box light grey, like the DOS text below it */

/* CP437 box drawing */
#define DBL_H 0xCDu
#define DBL_V 0xBAu
#define DBL_TL 0xC9u
#define DBL_TR 0xBBu
#define DBL_BL 0xC8u
#define DBL_BR 0xBCu
#define DBL_LT 0xCCu   /* left T */
#define DBL_RT 0xB9u   /* right T */
#define DIV_TOP 0xD1u  /* double horizontal, single down */
#define DIV_V 0xB3u
#define DIV_BOT 0xCFu  /* double horizontal, single up */

#define CMOS_EXT_LO 0x30u
#define CMOS_EXT_HI 0x31u

static const char title[] = "RP2AT-UART System Configuration";

typedef struct {
    const char *label;
    void (*value)(bios_t *b, char *out, size_t n);
} sysconf_row_t;

/* ---- values ---- */

static void val_cpu(bios_t *b, char *out, size_t n) { (void)b; snprintf(out, n, "80286"); }
static void val_display(bios_t *b, char *out, size_t n) { (void)b; snprintf(out, n, "CGA (text only)"); }

static void val_base(bios_t *b, char *out, size_t n)
{
    snprintf(out, n, "%u KB", (unsigned)bios_bda16(b, BDA_MEMORY_KB));
}

static void val_ext(bios_t *b, char *out, size_t n)
{
    unsigned kb = (unsigned)bios_cmos_rd(b, CMOS_EXT_LO) | (unsigned)bios_cmos_rd(b, CMOS_EXT_HI) << 8;
    snprintf(out, n, "%u KB", kb);
}

/* "1440 KB (flash)": the medium's size and the platform's source; no medium "None" */
static void val_floppy_a(bios_t *b, char *out, size_t n)
{
    const blockdev_t *bd = machine_drive(b->m, 0u);
    uint16_t cyl;
    uint8_t heads, spt;
    bool wp;
    if (bd == NULL || bd->geometry == NULL || !bd->geometry(bd->ctx, &cyl, &heads, &spt, &wp)) {
        snprintf(out, n, "None");
        return;
    }
    unsigned long kb = (unsigned long)cyl * heads * spt / 2u;
    if (b->plat.floppy_src != NULL)
        snprintf(out, n, "%lu KB (%s)", kb, b->plat.floppy_src);
    else
        snprintf(out, n, "%lu KB", kb);
}

/* "720 KB (flash)": drive B: in the program flash (U5 task 3); "incompatible", "None" */
static void val_floppy_b(bios_t *b, char *out, size_t n)
{
    const blockdev_t *bd = machine_drive(b->m, 1u);
    uint16_t cyl;
    uint8_t heads, spt;
    bool wp;
    switch (bios_fdb_state(b)) {
    case BIOS_FDB_READY:
        if (bd != NULL && bd->geometry != NULL && bd->geometry(bd->ctx, &cyl, &heads, &spt, &wp)) {
            snprintf(out, n, "%lu KB (flash)", (unsigned long)cyl * heads * spt / 2u);
            return;
        }
        break;
    case BIOS_FDB_INCOMPATIBLE:
        snprintf(out, n, "incompatible");
        return;
    case BIOS_FDB_OVERLAP:
    case BIOS_FDB_FAILED:
        snprintf(out, n, "not attached");
        return;
    default:
        break;
    }
    snprintf(out, n, "None");
}

/* "15.75 MB" (MiB, two decimals, rounded) of the attached C:; false without one */
static bool hdd_size(bios_t *b, char *out, size_t n)
{
    const blockdev_t *bd = machine_hdd(b->m);
    uint16_t cyl;
    uint8_t heads, spt;
    bool wp;
    if (bd == NULL || bd->geometry == NULL || !bd->geometry(bd->ctx, &cyl, &heads, &spt, &wp))
        return false;
    unsigned long hundredths = (unsigned long)(((uint64_t)cyl * heads * spt * 512u * 100u + 0x80000u) >> 20);
    snprintf(out, n, "%lu.%02lu MB", hundredths / 100u, hundredths % 100u);
    return true;
}

static void val_hdd(bios_t *b, char *out, size_t n)
{
    char size[16];
    switch (bios_hdd_state(b)) {
    case BIOS_HDD_UNSUPPORTED: snprintf(out, n, "not supported"); break;
    case BIOS_HDD_OFF: snprintf(out, n, "Off"); break;
    case BIOS_HDD_INCOMPLETE: snprintf(out, n, "incomplete upload"); break;
    case BIOS_HDD_INCOMPATIBLE: snprintf(out, n, "incompatible format"); break;
    case BIOS_HDD_ERASE_PENDING: snprintf(out, n, "erase interrupted"); break;
    case BIOS_HDD_EMPTY:
    case BIOS_HDD_READY:
        if (hdd_size(b, size, sizeof size))
            snprintf(out, n, "%s%s", size, bios_hdd_state(b) == BIOS_HDD_EMPTY ? " (empty)" : "");
        else /* a platform state without an attached C: (e.g. erased in the setup): attached after a restart */
            snprintf(out, n, "Auto (restart)");
        break;
    default: snprintf(out, n, "none (no NOR)"); break;
    }
}

/* the setting; "(no C:)" behind an order with C: when there is no C: to boot from */
static void val_boot(bios_t *b, char *out, size_t n)
{
    const bool with_c = settings_get(&b->settings, SETTINGS_BOOT_ORDER) != SETTINGS_BOOT_A_ONLY;
    snprintf(out, n, "%s%s", settings_value_name(&b->settings, SETTINGS_BOOT_ORDER),
             with_c && bios_hdd_count(b) == 0u ? " (no C:)" : "");
}

static void val_qspi(bios_t *b, char *out, size_t n)
{
    const ru_board_info_t *bi = b->plat.board;
    if (bi == NULL)
        snprintf(out, n, "-");
    else if (bi->qspi_level == RU_QSPI_SAFE)
        snprintf(out, n, "%s", bi->qspi_fallback ? "Safe (auto)" : "Safe");
    else
        snprintf(out, n, "Normal");
}

static void val_psram(bios_t *b, char *out, size_t n)
{
    const ru_board_info_t *bi = b->plat.board;
    if (bi == NULL || bi->psram_sck_khz == 0u)
        snprintf(out, n, "-");
    else
        snprintf(out, n, "%lu.%02lu MHz", (unsigned long)(bi->psram_sck_khz / 1000u),
                 (unsigned long)(bi->psram_sck_khz / 10u % 100u));
}

/* "W25Q128 16 MB QPI" (Winbond EFh 40h/70h; the last word = the mode: SPI 1-1-1, QUAD 1-4-4, QPI 4-4-4), else "xxxxxx"
 * (JEDEC ID) and the size from the capacity code; "not found", "not supported" (A: only), "read check failed", "init
 * failed". The SCK is in the start line only (the value column holds 19 characters). */
static void val_nor(bios_t *b, char *out, size_t n)
{
    const ru_board_info_t *bi = b->plat.board;
    if (bi == NULL) {
        snprintf(out, n, "-");
        return;
    }
    if (!bi->nor_present) {
        snprintf(out, n, "not found");
        return;
    }
    if (!bi->nor_supported) {
        snprintf(out, n, "%s", ru_nor_reason_name(bi->nor_reason == RU_NOR_REASON_OK ? RU_NOR_REASON_UNSUPPORTED
                                                                                      : bi->nor_reason));
        return;
    }
    const uint8_t *id = bi->nor_jedec;
    const uint32_t size = bi->nor_size_bytes;
    char name[16];
    if (id[0] == 0xEFu && (id[1] == 0x40u || id[1] == 0x70u) && size >= 0x40000u)
        snprintf(name, sizeof name, "W25Q%lu", (unsigned long)(size / 0x20000u)); /* Mbit */
    else
        snprintf(name, sizeof name, "%02X%02X%02X", id[0], id[1], id[2]);
    char sz[24];
    if (size >= 0x100000u)
        snprintf(sz, sizeof sz, " %lu MB", (unsigned long)(size >> 20));
    else if (size != 0u)
        snprintf(sz, sizeof sz, " %lu KB", (unsigned long)(size >> 10));
    else
        sz[0] = 0;
    const char *mode = bi->nor_qpi_ok ? "QPI" : bi->nor_mode == RU_ND_MODE_QUAD ? "QUAD" : "SPI";
    snprintf(out, n, "%s%s %s", name, sz, mode);
}

static uint8_t rtc_state(bios_t *b)
{
    return b->plat.rtc_state != NULL ? b->plat.rtc_state(b->plat.ctx) : BIOS_RTC_NONE;
}

/* "DS3231", "DS3231 invalid", "None" (the rtclock_box_name values) */
static void val_rtc(bios_t *b, char *out, size_t n)
{
    switch (rtc_state(b)) {
    case BIOS_RTC_OK: snprintf(out, n, "DS3231"); break;
    case BIOS_RTC_INVALID: snprintf(out, n, "DS3231 invalid"); break;
    default: snprintf(out, n, "None"); break;
    }
}

static const sysconf_row_t left[] = {
    {"Processor", val_cpu},
    {"Base Memory", val_base},
    {"Ext. Memory", val_ext},
    {"Display", val_display},
    {"Floppy A:", val_floppy_a},
    {"Floppy B:", val_floppy_b},
};

static const sysconf_row_t right[] = {
    {"Hard Disk C:", val_hdd},
    {"Boot Order", val_boot},
    {"QSPI Speed", val_qspi},
    {"PSRAM Clock", val_psram},
    {"NOR Flash", val_nor},
    {"RTC", val_rtc},
};

#define N_LEFT (sizeof left / sizeof left[0])
#define N_RIGHT (sizeof right / sizeof right[0])

/* ---- drawing ---- */

/* one character at box column col of screen row row */
static void put_char(bios_t *b, unsigned row, unsigned col, uint8_t ch, uint8_t attr)
{
    const char s[2] = {(char)ch, '\0'};
    bios_text_put(b, row, BOX_X + col, s, attr);
}

/* a horizontal frame line: left, double lines, mid at the divider (0 = none), right */
static void frame_line(bios_t *b, unsigned row, uint8_t l, uint8_t mid, uint8_t r)
{
    char s[BOX_W + 1u];
    memset(s, (char)DBL_H, BOX_W);
    s[0] = (char)l;
    s[BOX_W - 1u] = (char)r;
    if (mid != 0u)
        s[BOX_DIV] = (char)mid;
    s[BOX_W] = '\0';
    bios_text_put(b, row, BOX_X, s, ATTR_BOX);
}

/* "label<pad>: value" of one column; label at box column col, ':' at colon, the value two columns later */
static void put_item(bios_t *b, unsigned row, unsigned col, unsigned colon, unsigned width, const sysconf_row_t *r)
{
    char v[WIDTH_R + 8u];
    bios_text_put(b, row, BOX_X + col, r->label, ATTR_BOX);
    put_char(b, row, colon, ':', ATTR_BOX);
    r->value(b, v, sizeof v);
    v[width] = '\0'; /* longer values are cut */
    bios_text_put(b, row, BOX_X + colon + 2u, v, ATTR_BOX);
}

void bios_sysconf_show(bios_t *b)
{
    unsigned n = N_LEFT > N_RIGHT ? (unsigned)N_LEFT : (unsigned)N_RIGHT;
    bios_video_set_mode(b, 3u); /* clears the screen */
    frame_line(b, 0u, DBL_TL, 0u, DBL_TR);
    put_char(b, 1u, 0u, DBL_V, ATTR_BOX);
    bios_text_put(b, 1u, BOX_X + (BOX_W - (unsigned)(sizeof title - 1u)) / 2u, title, ATTR_BOX);
    put_char(b, 1u, BOX_W - 1u, DBL_V, ATTR_BOX);
    frame_line(b, 2u, DBL_LT, DIV_TOP, DBL_RT);
    for (unsigned i = 0; i < n; i++) {
        unsigned row = ROW_FIRST + i;
        put_char(b, row, 0u, DBL_V, ATTR_BOX);
        put_char(b, row, BOX_DIV, DIV_V, ATTR_BOX);
        put_char(b, row, BOX_W - 1u, DBL_V, ATTR_BOX);
        if (i < N_LEFT)
            put_item(b, row, COL_L, COLON_L, WIDTH_L, &left[i]);
        if (i < N_RIGHT)
            put_item(b, row, COL_R, COLON_R, WIDTH_R, &right[i]);
    }
    frame_line(b, ROW_FIRST + n, DBL_BL, DIV_BOT, DBL_BR);
    unsigned row = ROW_FIRST + n + 1u;
    const ru_board_info_t *bi = b->plat.board;
    if (bi != NULL) { /* notes on the NOR, one line each (the box's value column is too narrow for them) */
        char note[BOX_W];
        if (bi->nor_present && !bi->nor_supported) {
            if (bi->nor_reason == RU_NOR_REASON_READ_CHECK)
                snprintf(note, sizeof note, "NOR: read check failed (C: off)");
            else if (bi->nor_reason == RU_NOR_REASON_INIT)
                snprintf(note, sizeof note, "NOR: init failed (C: off)");
            else
                snprintf(note, sizeof note, "NOR: not supported (%02X %02X %02X)", bi->nor_jedec[0], bi->nor_jedec[1],
                         bi->nor_jedec[2]);
            bios_text_put(b, row++, 0u, note, ATTR_BOX);
        }
        if (bi->nor_qe_written)
            bios_text_put(b, row++, 0u, "NOR: QE bit set (one-time)", ATTR_BOX);
        else if (bi->nor_qe_blocked)
            bios_text_put(b, row++, 0u, "NOR: QE bit missing (not written)", ATTR_BOX);
    }
    switch (bios_hdd_state(b)) { /* U3 task 4: notes on C: */
    case BIOS_HDD_ERASE_PENDING:
        bios_text_put(b, row++, 0u, "C: erase interrupted - use Setup, Erase C:", ATTR_BOX);
        break;
    case BIOS_HDD_INCOMPATIBLE:
        bios_text_put(b, row++, 0u, "C: incompatible format - use Setup, Erase C:", ATTR_BOX);
        break;
    case BIOS_HDD_INCOMPLETE:
        bios_text_put(b, row++, 0u, "C: incomplete upload - use Setup, Erase C:", ATTR_BOX);
        break;
    default:
        break;
    }
    switch (bios_fdb_state(b)) { /* U5 task 3: notes on B: */
    case BIOS_FDB_INCOMPATIBLE:
        bios_text_put(b, row++, 0u, "B: incompatible format - not attached", ATTR_BOX);
        break;
    case BIOS_FDB_OVERLAP:
        bios_text_put(b, row++, 0u, "B: not attached - firmware image overlaps B:", ATTR_BOX);
        break;
    case BIOS_FDB_FAILED:
        bios_text_put(b, row++, 0u, "B: not attached - flash error", ATTR_BOX);
        break;
    default:
        break;
    }
    if (rtc_state(b) == BIOS_RTC_INVALID) /* U6a task 2: the clock was stopped (battery) or never set */
        bios_text_put(b, row++, 0u, "RTC: time invalid - set it with DATE and TIME", ATTR_BOX);
    bios_video_set_cursor(b, row, 0u);
}
