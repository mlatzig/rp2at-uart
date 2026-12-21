/* U2 task 3: no disk tools; Esc continues the boot (no restart); the restart and the store go through the platform
 * (bios_platform_t save/restart).
 * bios_setup.c - the BIOS setup page (behaviour: bios.h "Setup page"); the fields come from the settings table (settings.h). Runs inside the POST wait loop's callback
 * (BIOS_FN_POSTW, bios_post.c): one call of bios_setup_round per round, between them the CPU waits for the next
 * interrupt. Draws straight into the text screen (mode 3, page 0), row by row, without a page buffer (the Pico's
 * core-0 stack).
 * U3 task 4: a second action "Erase C: (whole NOR)" below "Load Defaults", shown only when the platform has
 * the erase hooks and a NOR that is supported (bios_hdd_state not NONE / UNSUPPORTED). Enter asks "All data on C: will
 * be lost. Erase? (Y/N)"; Y starts the erase (bios_platform_t.hdd_erase_begin: a store job that the main loop steps),
 * any other key cancels ("Erase cancelled"). While it runs every round shows "Erasing C: NN% - please wait" (from
 * hdd_erase_progress) and drops the keys; the page stays live (the POST wait loop: interrupts, key gate). At 100 %:
 * "C: erased - F10 restarts", E9 "[setup] C: erased" - from then on Esc is dropped (the platform attaches
 * C: at the start, so only a restart boots with the new C:); a failure: "Erase failed (error XXh)", E9 "[setup]
 * erase failed". Deliberately simple (design decision): no extra power-loss handling - the store itself treats an
 * interrupted erase as EA_PENDING (read-only empty C:, box "erase interrupted - use Setup").
 * U5 task 5: two more actions "USB: B: to PC" (the platform's usb_export hooks and an available B:)
 * and "USB: C: to PC" (hooks, available and C: READY - not Off, empty, incompatible, ...), in this order below "Erase
 * C:"; which actions exist is fixed when the page opens (the frame does not change size). Enter hands the drive over
 * (usb_export_begin; refused: "B: cannot be connected now", the page stays) and turns the page into a status page in
 * the same style: "USB drive" (B: / C:), "Status" (the export's text, e.g. "B: is connected to the PC"), "Read by the
 * PC" / "Written by PC" in KB, a hint row, below the frame the export's key row ("Esc Disconnect", "Y Disconnect  N
 * Back"). Every round shows the platform's status again; Esc, Y and N go to usb_export_key, every other key is dropped
 * (no F10, no Esc to the boot). E9 "[setup] USB: B: to PC" at the start and "[setup] usb: <state>" on every change of
 * the state (prepare, connecting, wait host, exported, confirm, saving, failed, restart). When the export says
 * RESTART (or is OFF again) the page asks for the restart (E9 "[setup] USB done, restarting") and drops the keys; the
 * platform's restart path ends the export (every hand-over ends with a cold restart, no settings are saved). With
 * unsaved edits on the page Enter on a USB action only says "Press F10 to save the changes first" (the
 * restart would drop them). After "Erase C:" completed, the USB actions only say "C: erased - press F10 to restart
 * first" (only F10 leaves the page). */
#include <string.h>

#include "rp2atu/bios_internal.h"

/* setup_state */
#define SETUP_RUNNING 0u
#define SETUP_RESTART 1u /* restart requested: hold the live CF until the platform resets */
#define SETUP_CONFIRM 2u /* "Erase C:" asked (Y/N) */
#define SETUP_ERASING 3u /* the erase runs (keys dropped) */
#define SETUP_USB 4u     /* U5 task 5: the hand-over runs, the status page */

/* actions (bios_t.setup_actions) */
#define SETUP_ACT_DEFAULTS 0u
#define SETUP_ACT_ERASE 1u
#define SETUP_ACT_USB_B 2u
#define SETUP_ACT_USB_C 3u

/* layout */
#define X0 5u
#define COL_LABEL (X0 + 2u)
#define COL_VALUE (X0 + 22u)
#define COL_DIV (X0 + 43u)   /* divider between the item and the help pane */
#define COL_RIGHT (X0 + 69u) /* right frame */
#define COL_HELP (X0 + 45u)
#define HELP_WIDTH 23u
#define ROW_TITLE 1u
#define ROW_TOP 3u
#define ROW_FIRST 4u
#define TEXT_ROWS 25u
#define TEXT_COLS 80u
#define VALUE_WIDTH 14u

#define ATTR_NORMAL 0x1Fu
#define ATTR_YELLOW 0x1Eu
#define ATTR_BAR 0x71u

/* CP437 box drawing */
#define BOX_H 0xC4u
#define BOX_V 0xB3u
#define BOX_TL 0xDAu
#define BOX_TR 0xBFu
#define BOX_BL 0xC0u
#define BOX_BR 0xD9u
#define BOX_T_DOWN 0xC2u
#define BOX_T_UP 0xC1u

/* key words */
#define SC_UP 0x48u
#define SC_DOWN 0x50u
#define SC_LEFT 0x4Bu
#define SC_RIGHT 0x4Du
#define KEY_SPACE 0x3920u
#define KEY_ENTER 0x1C0Du
#define KEY_ENTER_PAD 0xE00Du
#define KEY_F10 0x4400u
#define KEY_ESC 0x011Bu

#define CMOS_SHUTDOWN 0x0Fu

static const char title[] = "RP2AT-UART BIOS Setup";
static const char text_defaults[] = "Load Defaults";
static const char help_defaults[] = "Sets every item to its default. F10 saves.";
static const char text_erase[] = "Erase C: (whole NOR)";
static const char help_erase[] =
    "Erases the whole NOR flash: all data on C: is lost. Takes about a minute for 16 MB.";
static const char text_usb_b[] = "USB: B: to PC";
static const char help_usb_b[] =
    "Connects drive B: to the PC as a USB drive. Eject it on the PC to return; the system restarts.";
static const char text_usb_c[] = "USB: C: to PC";
static const char help_usb_c[] =
    "Connects the hard disk C: to the PC as a USB drive. Eject it on the PC to return; the system restarts.";
static const char text_keys[] =
    "\x18\x19 Select  \x1b\x1a/Space Change  Enter Run  F10 Save & Restart  Esc Discard & Boot";

/* ---- rows: the visible fields (label != NULL) in table order, then the actions ---- */

static unsigned field_rows(void)
{
    unsigned n = 0;
    for (unsigned f = 0; f < SETTINGS_FIELD_COUNT; f++)
        if (settings_field(f)->label != NULL)
            n++;
    return n;
}

/* U3 task 4: "Erase C:" only with the platform's hooks and a supported NOR */
static bool erase_shown(bios_t *b)
{
    if (b->plat.hdd_erase_begin == NULL || b->plat.hdd_erase_progress == NULL)
        return false;
    uint8_t st = bios_hdd_state(b);
    return st != BIOS_HDD_NONE && st != BIOS_HDD_UNSUPPORTED;
}

/* U5 task 5: the USB actions (all four hooks; C: also READY) */
static bool usb_hooks(const bios_t *b)
{
    return b->plat.usb_export_available != NULL && b->plat.usb_export_begin != NULL &&
           b->plat.usb_export_status != NULL && b->plat.usb_export_key != NULL;
}

static bool usb_shown(bios_t *b, char drive)
{
    if (!usb_hooks(b) || !b->plat.usb_export_available(b->plat.ctx, drive))
        return false;
    return drive != 'C' || bios_hdd_state(b) == BIOS_HDD_READY;
}

/* the actions of this page, fixed at the open */
static void collect_actions(bios_t *b)
{
    unsigned n = 0;
    b->setup_actions[n++] = SETUP_ACT_DEFAULTS;
    if (erase_shown(b))
        b->setup_actions[n++] = SETUP_ACT_ERASE;
    if (usb_shown(b, 'B'))
        b->setup_actions[n++] = SETUP_ACT_USB_B;
    if (usb_shown(b, 'C'))
        b->setup_actions[n++] = SETUP_ACT_USB_C;
    b->setup_n_actions = (uint8_t)n;
}

static unsigned action_rows(bios_t *b) { return b->setup_n_actions; }
static unsigned row_count(bios_t *b) { return field_rows() + action_rows(b); }
/* the action of a row (SETUP_ACT_*), 0xFF for a field row */
static unsigned action_of(bios_t *b, unsigned sel)
{
    if (sel < field_rows() || sel - field_rows() >= b->setup_n_actions)
        return 0xFFu;
    return b->setup_actions[sel - field_rows()];
}
static unsigned row_sep(void) { return ROW_FIRST + field_rows(); }
static unsigned row_bottom(bios_t *b) { return ROW_FIRST + field_rows() + 1u + action_rows(b); }
static unsigned screen_row(unsigned sel) { return sel < field_rows() ? ROW_FIRST + sel : ROW_FIRST + sel + 1u; }

/* the settings field of a field row (SETTINGS_FIELD_COUNT for the action) */
static unsigned field_of(unsigned sel)
{
    for (unsigned f = 0; f < SETTINGS_FIELD_COUNT; f++)
        if (settings_field(f)->label != NULL && sel-- == 0u)
            return f;
    return SETTINGS_FIELD_COUNT;
}

/* ---- drawing ---- */

static void put_char(bios_t *b, unsigned row, unsigned col, uint8_t ch, uint8_t attr)
{
    const char s[2] = {(char)ch, '\0'};
    bios_text_put(b, row, col, s, attr);
}

/* n copies of ch from col on */
static void put_run(bios_t *b, unsigned row, unsigned col, unsigned n, uint8_t ch, uint8_t attr)
{
    char s[TEXT_COLS + 1u];
    if (n > TEXT_COLS)
        n = TEXT_COLS;
    memset(s, (char)ch, n);
    s[n] = '\0';
    bios_text_put(b, row, col, s, attr);
}

/* a horizontal frame line: left, H to the divider, mid, H to the right, right */
static void frame_line(bios_t *b, unsigned row, uint8_t left, uint8_t mid, uint8_t right)
{
    put_char(b, row, X0, left, ATTR_NORMAL);
    put_run(b, row, X0 + 1u, COL_DIV - X0 - 1u, BOX_H, ATTR_NORMAL);
    put_char(b, row, COL_DIV, mid, ATTR_NORMAL);
    put_run(b, row, COL_DIV + 1u, COL_RIGHT - COL_DIV - 1u, BOX_H, ATTR_NORMAL);
    put_char(b, row, COL_RIGHT, right, ATTR_NORMAL);
}

/* one item row of the left pane (bar or blank background, label and value) */
static void draw_item(bios_t *b, unsigned sel)
{
    bool on = sel == b->setup_sel;
    unsigned row = screen_row(sel);
    put_run(b, row, X0 + 1u, COL_DIV - X0 - 1u, ' ', on ? ATTR_BAR : ATTR_NORMAL);
    unsigned f = field_of(sel);
    if (f < SETTINGS_FIELD_COUNT) {
        char value[VALUE_WIDTH + 3u];
        const char *name = settings_value_name(&b->setup_edit, f);
        size_t n = strlen(name);
        if (n > VALUE_WIDTH)
            n = VALUE_WIDTH;
        memset(value, ' ', sizeof value);
        value[0] = '[';
        memcpy(value + 1, name, n);
        value[VALUE_WIDTH + 1u] = ']';
        value[VALUE_WIDTH + 2u] = '\0';
        bios_text_put(b, row, COL_LABEL, settings_field(f)->label, on ? ATTR_BAR : ATTR_NORMAL);
        bios_text_put(b, row, COL_VALUE, value, on ? ATTR_BAR : ATTR_YELLOW);
    } else {
        static const char *const texts[] = {text_defaults, text_erase, text_usb_b, text_usb_c};
        unsigned a = action_of(b, sel);
        bios_text_put(b, row, COL_LABEL, a < 4u ? texts[a] : "", on ? ATTR_BAR : ATTR_NORMAL);
    }
}

/* the help pane: greedy word wrap on HELP_WIDTH columns, rows ROW_FIRST + 1 .. bottom - 1 (longer text is cut) */
static void draw_help(bios_t *b)
{
    static const char *const helps[] = {help_defaults, help_erase, help_usb_b, help_usb_c};
    unsigned f = field_of(b->setup_sel);
    unsigned a = action_of(b, b->setup_sel);
    const char *p = f < SETTINGS_FIELD_COUNT ? settings_field(f)->help : a < 4u ? helps[a] : "";
    if (p == NULL)
        p = "";
    for (unsigned row = ROW_FIRST + 1u; row < row_bottom(b); row++) {
        char line[HELP_WIDTH + 1u];
        unsigned n = 0;
        while (*p == ' ')
            p++;
        while (*p != '\0') {
            size_t w = strcspn(p, " ");
            if (n != 0u && n + 1u + w > HELP_WIDTH)
                break;
            if (n != 0u)
                line[n++] = ' ';
            if (w > HELP_WIDTH - n) /* a word longer than the pane: split it */
                w = HELP_WIDTH - n;
            memcpy(line + n, p, w);
            n += (unsigned)w;
            p += w;
            while (*p == ' ')
                p++;
        }
        memset(line + n, ' ', HELP_WIDTH - n);
        line[HELP_WIDTH] = '\0';
        bios_text_put(b, row, COL_HELP, line, ATTR_NORMAL);
    }
}

static void draw_items(bios_t *b)
{
    for (unsigned sel = 0; sel < row_count(b); sel++)
        draw_item(b, sel);
    draw_help(b);
}

static void status(bios_t *b, const char *text)
{
    unsigned row = row_bottom(b) + 3u;
    bios_post_put_text(b, row, "", ATTR_NORMAL);
    bios_text_put(b, row, X0, text, ATTR_YELLOW);
}

static void draw_page(bios_t *b)
{
    for (unsigned row = 0; row < TEXT_ROWS; row++)
        bios_post_put_text(b, row, "", ATTR_NORMAL);
    bios_text_put(b, ROW_TITLE, (TEXT_COLS - (unsigned)(sizeof title - 1u)) / 2u, title, ATTR_YELLOW);
    frame_line(b, ROW_TOP, BOX_TL, BOX_T_DOWN, BOX_TR);
    for (unsigned row = ROW_FIRST; row < row_bottom(b); row++) {
        put_char(b, row, X0, BOX_V, ATTR_NORMAL);
        put_char(b, row, COL_DIV, BOX_V, ATTR_NORMAL);
        put_char(b, row, COL_RIGHT, BOX_V, ATTR_NORMAL);
    }
    put_run(b, row_sep(), X0 + 1u, COL_DIV - X0 - 1u, BOX_H, ATTR_NORMAL);
    frame_line(b, row_bottom(b), BOX_BL, BOX_T_UP, BOX_BR);
    bios_text_put(b, ROW_FIRST, COL_HELP, "Item help:", ATTR_YELLOW);
    bios_text_put(b, row_bottom(b) + 1u, 2u, text_keys, ATTR_NORMAL);
    draw_items(b);
    bios_video_set_cursor(b, TEXT_ROWS, 0u); /* below the last row: no cursor on the page */
}

/* ---- actions ---- */

/* Cold restart through the 8042 (the reset happens after this callback). */
static void restart_8042(bios_t *b)
{
    bios_out(b, 0x70u, CMOS_SHUTDOWN);
    bios_out(b, 0x71u, 0x00u);
    bios_set_bda16(b, BDA_RESET_FLAG, 0x0000u);
    bios_out(b, 0x64u, 0xFEu);
}

static void restart(bios_t *b, const char *text, const char *e9)
{
    status(b, text);
    bios_e9_line(b, "setup", e9);
    b->setup_state = SETUP_RESTART;
    if (b->plat.restart != NULL)
        b->plat.restart(b->plat.ctx);
    else
        restart_8042(b);
}

static void save(bios_t *b)
{
    if (b->setup_save_failed)
        return; /* F10 again right after a failed save (auto-repeat): no second erase until another key */
    if (settings_equal(&b->setup_edit, &b->settings)) {
        restart(b, "No changes - restarting", "unchanged, restarting");
        return;
    }
    if (b->plat.save != NULL && !b->plat.save(b->plat.ctx, &b->setup_edit)) {
        b->setup_save_failed = true;
        status(b, "Saving failed - nothing changed");
        bios_e9_line(b, "setup", "save failed");
        return;
    }
    b->settings = b->setup_edit; /* stored: the next POST and boot use them (also after an 8042 restart) */
    restart(b, "Settings saved - restarting", "saved, restarting");
}

/* Esc: nothing stored, the boot goes on (the box clears the page) */
static void discard(bios_t *b)
{
    bios_e9_line(b, "setup", "discarded");
    b->post_phase = BIOS_POST_NONE;
}

/* a cursor key: scancode in the high byte, 00h (or E0h, the grey keys) in the low byte */
static bool is_cursor(uint16_t key, uint8_t scan)
{
    return (key >> 8) == scan && ((key & 0xFFu) == 0x00u || (key & 0xFFu) == 0xE0u);
}

static void move(bios_t *b, int dir)
{
    unsigned n = row_count(b);
    b->setup_sel = (uint8_t)((b->setup_sel + (dir > 0 ? 1u : n - 1u)) % n);
    draw_items(b);
}

static void change(bios_t *b, int dir)
{
    unsigned f = field_of(b->setup_sel);
    if (f >= SETTINGS_FIELD_COUNT)
        return; /* the action row */
    settings_step(&b->setup_edit, f, dir);
    draw_item(b, b->setup_sel);
}

static void usb_begin(bios_t *b, char drive);

static void enter(bios_t *b)
{
    unsigned a = action_of(b, b->setup_sel);
    switch (a) {
    case SETUP_ACT_DEFAULTS:
        settings_defaults(&b->setup_edit);
        draw_items(b);
        status(b, "Defaults loaded - F10 saves them");
        break;
    case SETUP_ACT_ERASE:
        b->setup_state = SETUP_CONFIRM;
        status(b, "All data on C: will be lost. Erase? (Y/N)");
        break;
    case SETUP_ACT_USB_B:
    case SETUP_ACT_USB_C:
        if (b->setup_erased) /* after "Erase C:" only F10 leaves the page (say so) */
            status(b, "C: erased - press F10 to restart first");
        else
            usb_begin(b, a == SETUP_ACT_USB_B ? 'B' : 'C');
        break;
    default:
        break;
    }
}

/* "Erase failed (error XXh)" */
static void erase_failed(bios_t *b, int code)
{
    static const char hex[] = "0123456789ABCDEF";
    char text[] = "Erase failed (error XXh)";
    unsigned v = (unsigned)(code < 0 ? -code : code) & 0xFFu;
    text[20] = hex[v >> 4];
    text[21] = hex[v & 0xFu];
    b->setup_state = SETUP_RUNNING;
    status(b, text);
    bios_e9_line(b, "setup", "erase failed");
}

/* the confirmation's answer: Y starts the erase, anything else cancels */
static void confirm(bios_t *b, uint16_t key)
{
    uint8_t ch = (uint8_t)key;
    if (ch != 'y' && ch != 'Y') {
        b->setup_state = SETUP_RUNNING;
        status(b, "Erase cancelled");
        return;
    }
    bios_e9_line(b, "setup", "erasing C:");
    int rc = b->plat.hdd_erase_begin(b->plat.ctx);
    if (rc != 0) {
        erase_failed(b, rc);
        return;
    }
    b->setup_state = SETUP_ERASING;
    b->setup_erase_pct = -1;
}

/* one round of the running erase: the progress, the end */
static void erase_round(bios_t *b)
{
    int pct = b->plat.hdd_erase_progress(b->plat.ctx);
    if (pct < 0) {
        erase_failed(b, pct);
        return;
    }
    if (pct >= 100) {
        b->setup_state = SETUP_RUNNING;
        b->setup_erased = true;
        status(b, "C: erased - F10 restarts");
        bios_e9_line(b, "setup", "C: erased");
        return;
    }
    if (pct != b->setup_erase_pct) {
        char text[] = "Erasing C: NN% - please wait";
        b->setup_erase_pct = (int8_t)pct;
        text[11] = pct >= 10 ? (char)('0' + pct / 10) : ' ';
        text[12] = (char)('0' + pct % 10);
        status(b, text);
    }
}

/* ---- U5 task 5: the USB hand-over's status page ---- */

#define USB_ROW_DRIVE (ROW_FIRST)
#define USB_ROW_STATUS (ROW_FIRST + 2u)
#define USB_ROW_READ (ROW_FIRST + 3u)
#define USB_ROW_WRITTEN (ROW_FIRST + 4u)
#define USB_ROW_HINT (ROW_FIRST + 6u)
#define USB_ROW_BOTTOM (ROW_FIRST + 7u)
#define USB_COL_VALUE (COL_LABEL + 16u)
#define USB_VALUE_WIDTH (COL_RIGHT - USB_COL_VALUE)

/* text at col, padded with blanks (or cut) to width - no blank-then-write flicker on the terminal */
static void put_padded(bios_t *b, unsigned row, unsigned col, const char *text, unsigned width, uint8_t attr)
{
    char s[TEXT_COLS + 1u];
    size_t n = strlen(text);
    if (width > TEXT_COLS)
        width = TEXT_COLS;
    if (n > width)
        n = width;
    memcpy(s, text, n);
    memset(s + n, ' ', width - n);
    s[width] = '\0';
    bios_text_put(b, row, col, s, attr);
}

/* "<n> KB" */
static void kb_text(char out[16], uint32_t kb)
{
    char tmp[12];
    unsigned n = 0;
    do {
        tmp[n++] = (char)('0' + kb % 10u);
        kb /= 10u;
    } while (kb != 0u);
    unsigned i = 0;
    while (n > 0u)
        out[i++] = tmp[--n];
    memcpy(out + i, " KB", 4u);
}

/* E9 "[setup] usb: <state>"; the names are indexed by the RU_USBX_* states of usb_export.h (OFF = 0 ... RESTART = 8,
 * in that order) */
static void usb_e9_state(bios_t *b, uint8_t state)
{
    _Static_assert(RU_USBX_OFF == 0u && RU_USBX_PREPARE == 1u && RU_USBX_REENUM == 2u && RU_USBX_WAIT_HOST == 3u &&
                       RU_USBX_EXPORTED == 4u && RU_USBX_CONFIRM == 5u && RU_USBX_SAVING == 6u &&
                       RU_USBX_FAILED == 7u && RU_USBX_RESTART == 8u,
                   "usb_e9_state: the names follow the RU_USBX_* states");
    static const char *const names[RU_USBX_RESTART + 1u] = {"usb: off",     "usb: prepare", "usb: connecting",
                                        "usb: wait host", "usb: exported", "usb: confirm",
                                        "usb: saving",  "usb: failed",  "usb: restart"};
    bios_e9_line(b, "setup", state < sizeof names / sizeof names[0] ? names[state] : "usb: ?");
}

static void draw_usb_page(bios_t *b)
{
    for (unsigned row = 0; row < TEXT_ROWS; row++)
        bios_post_put_text(b, row, "", ATTR_NORMAL);
    bios_text_put(b, ROW_TITLE, (TEXT_COLS - (unsigned)(sizeof title - 1u)) / 2u, title, ATTR_YELLOW);
    frame_line(b, ROW_TOP, BOX_TL, BOX_H, BOX_TR);
    for (unsigned row = ROW_FIRST; row < USB_ROW_BOTTOM; row++) {
        put_char(b, row, X0, BOX_V, ATTR_NORMAL);
        put_char(b, row, COL_RIGHT, BOX_V, ATTR_NORMAL);
    }
    frame_line(b, USB_ROW_BOTTOM, BOX_BL, BOX_H, BOX_BR);
    bios_text_put(b, USB_ROW_DRIVE, COL_LABEL, "USB drive     :", ATTR_NORMAL);
    bios_text_put(b, USB_ROW_DRIVE, USB_COL_VALUE,
                  b->setup_usb_drive == 'B' ? "B: (720 KB floppy, flash)" : "C: (hard disk)", ATTR_YELLOW);
    bios_text_put(b, USB_ROW_STATUS, COL_LABEL, "Status        :", ATTR_NORMAL);
    bios_text_put(b, USB_ROW_READ, COL_LABEL, "Read by the PC:", ATTR_NORMAL);
    bios_text_put(b, USB_ROW_WRITTEN, COL_LABEL, "Written by PC :", ATTR_NORMAL);
    bios_text_put(b, USB_ROW_HINT, COL_LABEL, "Eject the drive on the PC to end; the system then restarts.",
                  ATTR_NORMAL);
    bios_video_set_cursor(b, TEXT_ROWS, 0u);
}

/* the export's current status on the page; true = it is over (RESTART, or OFF again) */
static bool usb_show(bios_t *b)
{
    ru_usbx_status_t st;
    char kb[16];
    b->plat.usb_export_status(b->plat.ctx, &st);
    if (st.state != b->setup_usb_state) {
        b->setup_usb_state = st.state;
        usb_e9_state(b, st.state);
    }
    put_padded(b, USB_ROW_STATUS, USB_COL_VALUE, st.text, USB_VALUE_WIDTH, ATTR_YELLOW);
    kb_text(kb, st.kb_read);
    put_padded(b, USB_ROW_READ, USB_COL_VALUE, kb, USB_VALUE_WIDTH, ATTR_YELLOW);
    kb_text(kb, st.kb_written);
    put_padded(b, USB_ROW_WRITTEN, USB_COL_VALUE, kb, USB_VALUE_WIDTH, ATTR_YELLOW);
    put_padded(b, USB_ROW_BOTTOM + 1u, 2u, st.keys != NULL ? st.keys : "", TEXT_COLS - 4u, ATTR_NORMAL);
    return st.state == RU_USBX_RESTART || st.state == RU_USBX_OFF;
}

static void usb_begin(bios_t *b, char drive)
{
    if (!settings_equal(&b->setup_edit, &b->settings)) {
        /* a hand-over ends with a restart that saves nothing - never lose the edits silently */
        status(b, "Press F10 to save the changes first");
        return;
    }
    if (!b->plat.usb_export_begin(b->plat.ctx, drive)) {
        status(b, drive == 'B' ? "B: cannot be connected now" : "C: cannot be connected now");
        return;
    }
    bios_e9_line(b, "setup", drive == 'B' ? "USB: B: to PC" : "USB: C: to PC");
    b->setup_state = SETUP_USB;
    b->setup_usb_drive = drive;
    b->setup_usb_state = 0xFFu;
    draw_usb_page(b);
    (void)usb_show(b);
}

/* one round of the hand-over: keys to the export, the status, the restart at its end */
static void usb_round(bios_t *b)
{
    uint16_t key;
    while ((key = bios_post_pop_key(b)) != 0u) {
        uint8_t ch = (uint8_t)key;
        if (key == KEY_ESC)
            b->plat.usb_export_key(b->plat.ctx, RU_USBX_KEY_ESC);
        else if (ch == 'y' || ch == 'Y')
            b->plat.usb_export_key(b->plat.ctx, RU_USBX_KEY_YES);
        else if (ch == 'n' || ch == 'N')
            b->plat.usb_export_key(b->plat.ctx, RU_USBX_KEY_NO);
        /* every other key is dropped */
    }
    if (!usb_show(b))
        return;
    bios_e9_line(b, "setup", "USB done, restarting");
    b->setup_state = SETUP_RESTART;
    if (b->plat.restart != NULL)
        b->plat.restart(b->plat.ctx);
    else
        restart_8042(b);
}

/* ---- the page ---- */

void bios_setup_open(bios_t *b)
{
    b->setup_edit = b->settings;
    b->setup_sel = 0u;
    b->setup_state = SETUP_RUNNING;
    b->setup_save_failed = false;
    b->setup_erase_pct = -1;
    b->setup_erased = false;
    b->post_phase = BIOS_POST_SETUP;
    collect_actions(b);
    draw_page(b);
}

void bios_setup_round(bios_t *b)
{
    uint16_t key;
    if (b->setup_state == SETUP_USB) {
        usb_round(b);
        return;
    }
    if (b->setup_state == SETUP_ERASING) {
        while (bios_post_pop_key(b) != 0u) /* the erase runs: keys are dropped */
            ;
        erase_round(b);
        return;
    }
    if (b->setup_state == SETUP_CONFIRM) {
        if ((key = bios_post_pop_key(b)) != 0u)
            confirm(b, key);
        return;
    }
    if (b->setup_state != SETUP_RUNNING) {
        while (bios_post_pop_key(b) != 0u) /* waiting for the restart: keys are dropped */
            ;
        return;
    }
    while (b->post_phase == BIOS_POST_SETUP && b->setup_state == SETUP_RUNNING &&
           (key = bios_post_pop_key(b)) != 0u) {
        if (key != KEY_F10)
            b->setup_save_failed = false;
        if (is_cursor(key, SC_UP))
            move(b, -1);
        else if (is_cursor(key, SC_DOWN))
            move(b, 1);
        else if (is_cursor(key, SC_LEFT))
            change(b, -1);
        else if (is_cursor(key, SC_RIGHT) || key == KEY_SPACE)
            change(b, 1);
        else if (key == KEY_ENTER || key == KEY_ENTER_PAD)
            enter(b);
        else if (key == KEY_F10)
            save(b);
        else if (key == KEY_ESC && !b->setup_erased) /* after "Erase C:" only F10 */
            discard(b);
        /* every other key is dropped */
    }
}
