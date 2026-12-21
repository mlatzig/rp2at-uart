/* CGA text only (H1 task 3).
 * bios_video.c - INT 10h of the BIOS (CGA text card, see bios.h). Works on the card's video RAM, the BDA video
 * variables (40:49h-66h) and the card's registers (written through the machine's port dispatch), so programs that read
 * the hardware or the BDA directly see the same state: cursor = CRTC R14/R15, page start = R12/R13, cursor shape =
 * R10/R11. Modes: 2/3 (80x25 colour text at B8000h, CRTC 3D4h/3D5h, parameters from the ROM's INT 1Dh table) and 7
 * (80x25 monochrome text at B0000h, CRTC 3B4h/3B5h, 3B8h = 29h, the MDA parameters below). Modes 0, 1, 4, 5, 6 and
 * everything above 7 are not set: no change of the BDA, the card records it as hint_mode/hint_seq (the terminal
 * shows "graphics mode N not supported") and the call returns normally. AH=10h-12h/1Ah (EGA/VGA) and 0Ch/0Dh (pixels)
 * do nothing (AL and the registers stay as the caller had them), so programs see a plain CGA. */
#include <stddef.h>
#include <string.h>

#include "rp2atu/bios_internal.h"
#include "rp2atu/bios_rom.h"
#include "rp2atu/cga_card.h"

#define ROWS 25u
#define COL_INDEX 0x3D4u
#define COL_MODE 0x3D8u
#define COL_COLOR 0x3D9u
#define MDA_INDEX 0x3B4u
#define MDA_MODE 0x3B8u
#define MDA_BASE RU_CGA_MDA_BASE
#define MDA_SIZE 4096u

/* The MDA's 6845 values R0-R15 (80x25 text, 9x14 cells; the CGA's INT 1Dh table has no mode 7 entry, see bios.h). */
static const uint8_t mda_crtc[16] = {0x61u, 0x50u, 0x52u, 0x0Fu, 0x19u, 0x06u, 0x19u, 0x19u,
                                     0x02u, 0x0Du, 0x0Bu, 0x0Cu, 0x00u, 0x00u, 0x00u, 0x00u};
#define MDA_MODE_BYTE 0x29u

static uint8_t mode_of(const bios_t *b) { return bios_bda8(b, BDA_VIDEO_MODE); }
static bool is_mono(const bios_t *b) { return mode_of(b) == 7u; }
static unsigned cols_of(const bios_t *b) { return bios_bda16(b, BDA_VIDEO_COLUMNS); }
static uint8_t active_page(const bios_t *b) { return bios_bda8(b, BDA_VIDEO_PAGE); }
static uint8_t rom8(const bios_t *b, uint32_t off) { return b->m->mem.rom[off]; }

/* Text video RAM of the active mode, wrapped (mode 7: 4 KB at B0000h, else 16 KB at B8000h), through the machine's
 * memory dispatch (the card). */
static uint32_t vram_base(const bios_t *b) { return is_mono(b) ? MDA_BASE : RU_CGA_COL_BASE; }
static uint32_t vram_mask(const bios_t *b) { return (is_mono(b) ? MDA_SIZE : RU_CGA_VRAM_SIZE) - 1u; }

static uint8_t vram_rd(bios_t *b, uint32_t off)
{
    return machine_peek8(b->m, vram_base(b) + (off & vram_mask(b)));
}
static void vram_wr(bios_t *b, uint32_t off, uint8_t v)
{
    machine_poke8(b->m, vram_base(b) + (off & vram_mask(b)), v);
}

/* CRTC register through the port pair of the BDA's mode (3B4h/3B5h in mode 7). */
static void crtc_write(bios_t *b, uint8_t reg, uint8_t v)
{
    uint16_t idx = is_mono(b) ? MDA_INDEX : COL_INDEX;
    bios_out(b, idx, reg);
    bios_out(b, (uint16_t)(idx + 1u), v);
}

static unsigned page_count(const bios_t *b)
{
    unsigned size = bios_bda16(b, BDA_VIDEO_PAGE_SIZE);
    if (size == 0u)
        return 1u;
    unsigned n = (vram_mask(b) + 1u) / size;
    return n > 8u ? 8u : (n == 0u ? 1u : n);
}

static uint8_t clamp_page(const bios_t *b, uint8_t page) { return (uint8_t)(page % page_count(b)); }

static uint32_t page_base(const bios_t *b, uint8_t page)
{
    return (uint32_t)page * bios_bda16(b, BDA_VIDEO_PAGE_SIZE);
}

/* Video RAM offset of a text cell. */
static uint32_t cell_off(const bios_t *b, uint8_t page, unsigned row, unsigned col)
{
    return page_base(b, page) + (row * cols_of(b) + col) * 2u;
}

static uint16_t get_cursor(const bios_t *b, uint8_t page) { return bios_bda16(b, BDA_CURSOR_POS + page * 2u); }

/* CRTC R14/R15 from the active page's cursor (character address = page start / 2 + row * cols + col). */
static void sync_crtc_cursor(bios_t *b)
{
    uint8_t page = active_page(b);
    uint16_t pos = get_cursor(b, page);
    uint32_t addr = page_base(b, page) / 2u + (uint32_t)(pos >> 8) * cols_of(b) + (pos & 0xFFu);
    crtc_write(b, 14u, (uint8_t)(addr >> 8));
    crtc_write(b, 15u, (uint8_t)addr);
}

static void set_cursor(bios_t *b, uint8_t page, unsigned row, unsigned col)
{
    bios_set_bda16(b, BDA_CURSOR_POS + page * 2u, (uint16_t)(row << 8 | col));
    if (page == active_page(b))
        sync_crtc_cursor(b);
}

void bios_video_set_cursor(bios_t *b, unsigned row, unsigned col)
{
    set_cursor(b, 0u, row, col);
}

/* ---- mode set ---- */

/* Modes 2/3 (colour) and 7 (monochrome); the card records the refused mode for the terminal hint (no BDA change). */
void bios_video_set_mode(bios_t *b, uint8_t mode)
{
    mode &= 0x7Fu; /* bit 7 = keep the memory: ignored, the memory is cleared as on the CGA */
    ru_cga_card_t *card = b->card;
    if (card != NULL) {
        card->hint_mode = (mode != 2u && mode != 3u && mode != 7u) ? mode : 0xFFu;
        card->hint_seq = (uint8_t)(card->hint_seq + 1u);
    }
    if (mode != 2u && mode != 3u && mode != 7u)
        return;
    bool mono = mode == 7u;
    uint8_t mode_set = mono ? MDA_MODE_BYTE : rom8(b, BIOS_OFF_VIDEO_MODE_SET + mode);
    uint16_t regen = mono ? (uint16_t)MDA_SIZE
                          : (uint16_t)(rom8(b, BIOS_OFF_VIDEO_REGEN_LEN + 2u) |
                                       (uint16_t)(rom8(b, BIOS_OFF_VIDEO_REGEN_LEN + 3u) << 8));
    uint32_t parms = BIOS_OFF_VIDEO_PARMS + 16u; /* INT 1Dh: the 80x25 colour table */
    uint8_t palette = 0x30u;

    if (mono)
        bios_out(b, MDA_MODE, 0x00u); /* video off while reprogramming */
    else
        bios_out(b, COL_MODE, (uint8_t)(mode_set & 0x37u));
    /* the BDA names the mode the CRTC accesses below belong to (crtc_write picks the port pair from it) */
    bios_set_bda8(b, BDA_VIDEO_MODE, mode);
    for (uint8_t r = 0; r < 16u; r++)
        crtc_write(b, r, mono ? mda_crtc[r] : rom8(b, parms + r));
    uint32_t base = mono ? MDA_BASE : RU_CGA_COL_BASE;
    uint32_t size = mono ? MDA_SIZE : RU_CGA_VRAM_SIZE;
    for (uint32_t i = 0; i < size; i += 2u)
        machine_poke16(b->m, base + i, 0x0720u);
    if (mono) {
        bios_out(b, MDA_MODE, mode_set);
    } else {
        bios_out(b, COL_COLOR, palette);
        bios_out(b, COL_MODE, mode_set);
    }

    bios_set_bda8(b, BDA_VIDEO_MODE, mode);
    bios_set_bda16(b, BDA_VIDEO_COLUMNS, 80u);
    bios_set_bda16(b, BDA_VIDEO_PAGE_SIZE, regen);
    bios_set_bda16(b, BDA_VIDEO_PAGE_START, 0u);
    for (unsigned p = 0; p < 8u; p++)
        bios_set_bda16(b, BDA_CURSOR_POS + p * 2u, 0u);
    uint8_t r10 = mono ? mda_crtc[10] : rom8(b, parms + 10u);
    uint8_t r11 = mono ? mda_crtc[11] : rom8(b, parms + 11u);
    bios_set_bda16(b, BDA_CURSOR_SHAPE, (uint16_t)(r10 << 8 | r11));
    bios_set_bda8(b, BDA_VIDEO_PAGE, 0u);
    bios_set_bda16(b, BDA_CRTC_BASE, mono ? MDA_INDEX : COL_INDEX);
    bios_set_bda8(b, BDA_CRT_MODE_SET, mode_set);
    bios_set_bda8(b, BDA_CRT_PALETTE, mono ? 0u : palette);
    /* EGA/VGA fields that programs read without checking for an EGA (FreeDOS V-tools: 40:84h = rows - 1) */
    bios_set_bda8(b, BDA_VIDEO_ROWS, 24u);
    bios_set_bda16(b, BDA_VIDEO_CHAR_HEIGHT, mono ? 14u : 8u);
}

/* ---- scrolling ---- */

static void text_copy_row(bios_t *b, uint8_t page, unsigned dst, unsigned src, unsigned c0, unsigned c1)
{
    for (unsigned c = c0; c <= c1; c++) {
        uint32_t d = cell_off(b, page, dst, c);
        uint32_t s = cell_off(b, page, src, c);
        vram_wr(b, d, vram_rd(b, s));
        vram_wr(b, d + 1u, vram_rd(b, s + 1u));
    }
}

static void text_fill_row(bios_t *b, uint8_t page, unsigned row, unsigned c0, unsigned c1, uint8_t attr)
{
    for (unsigned c = c0; c <= c1; c++) {
        uint32_t d = cell_off(b, page, row, c);
        vram_wr(b, d, 0x20u);
        vram_wr(b, d + 1u, attr);
    }
}

/* Scrolls the window r0..r1 x c0..c1 of a page up or down by n lines (n = 0 or more than the height: clear),
 * filling with blanks of attribute attr. */
static void scroll(bios_t *b, uint8_t page, bool up, unsigned n, uint8_t attr, unsigned r0, unsigned c0,
                   unsigned r1, unsigned c1)
{
    unsigned cols = cols_of(b);
    if (r1 >= ROWS)
        r1 = ROWS - 1u;
    if (c1 >= cols)
        c1 = cols - 1u;
    if (r0 > r1 || c0 > c1)
        return;
    unsigned h = r1 - r0 + 1u;
    if (n == 0u || n > h)
        n = h;
    for (unsigned i = 0; i < h; i++) {
        unsigned row = up ? r0 + i : r1 - i;
        bool copy = i + n < h;
        unsigned src = up ? row + n : row - n;
        if (copy)
            text_copy_row(b, page, row, src, c0, c1);
        else
            text_fill_row(b, page, row, c0, c1, attr);
    }
}

/* ---- characters ---- */

/* Teletype on a page: BEL, BS, CR, LF; other characters are written (with attr unless attr < 0) and advance the
 * cursor with line wrap; past the last line the page scrolls up, the new line takes the attribute of the cell at
 * the cursor. */
static void tty(bios_t *b, uint8_t page, uint8_t ch, int attr)
{
    uint16_t pos = get_cursor(b, page);
    unsigned row = pos >> 8;
    unsigned col = pos & 0xFFu;
    unsigned cols = cols_of(b);
    switch (ch) {
    case 0x07u:
        bios_beep(b); /* bell: the short beep (bios.h "POST beep") */
        return;
    case 0x08u:
        if (col > 0u)
            col--;
        break;
    case 0x0Du:
        col = 0u;
        break;
    case 0x0Au:
        row++;
        break;
    default: {
        uint32_t o = cell_off(b, page, row, col);
        vram_wr(b, o, ch);
        if (attr >= 0)
            vram_wr(b, o + 1u, (uint8_t)attr);
        if (++col >= cols) {
            col = 0u;
            row++;
        }
        break;
    }
    }
    if (row >= ROWS) {
        row = ROWS - 1u;
        uint8_t fill = vram_rd(b, cell_off(b, page, row, col < cols ? col : 0u) + 1u);
        scroll(b, page, true, 1u, fill, 0u, 0u, ROWS - 1u, cols - 1u);
    }
    set_cursor(b, page, row, col);
}

void bios_video_puts(bios_t *b, const char *s)
{
    while (*s != '\0')
        tty(b, active_page(b), (uint8_t)*s++, -1);
}

/* AH=09h/0Ah: CX copies at the cursor of page BH, cursor unchanged. */
static void write_chars(bios_t *b, bool with_attr)
{
    cpu_t *c = &b->m->cpu;
    uint8_t page = clamp_page(b, (uint8_t)(c->r[REG_BX] >> 8));
    uint16_t pos = get_cursor(b, page);
    uint32_t o = cell_off(b, page, pos >> 8, pos & 0xFFu);
    for (uint16_t n = c->r[REG_CX]; n != 0u; n--, o += 2u) {
        vram_wr(b, o, bios_al(b));
        if (with_attr)
            vram_wr(b, o + 1u, (uint8_t)c->r[REG_BX]);
    }
}

/* AH=13h: string ES:BP, CX characters, at DH/DL of page BH; AL bit 0 = leave the cursor behind the string, bit 1 =
 * string holds character/attribute pairs (else attribute BL). CR/LF/BS/BEL act as in teletype. */
static void write_string(bios_t *b)
{
    cpu_t *c = &b->m->cpu;
    uint8_t flags = bios_al(b);
    uint8_t page = clamp_page(b, (uint8_t)(c->r[REG_BX] >> 8));
    uint16_t saved = get_cursor(b, page);
    uint16_t seg = c->sreg[SEG_ES];
    uint16_t off = c->r[REG_BP];
    set_cursor(b, page, c->r[REG_DX] >> 8, c->r[REG_DX] & 0xFFu);
    for (uint16_t n = c->r[REG_CX]; n != 0u; n--) {
        uint8_t ch = bios_rd8(b, seg, off++);
        int attr = (uint8_t)c->r[REG_BX];
        if ((flags & 2u) != 0u)
            attr = bios_rd8(b, seg, off++);
        if (ch == 0x07u || ch == 0x08u || ch == 0x0Au || ch == 0x0Du)
            attr = -1;
        tty(b, page, ch, attr);
    }
    if ((flags & 1u) == 0u)
        set_cursor(b, page, saved >> 8, saved & 0xFFu);
}

/* ---- INT 10h ---- */

static void select_page(bios_t *b, uint8_t page)
{
    page = clamp_page(b, page);
    uint32_t start = page_base(b, page);
    bios_set_bda8(b, BDA_VIDEO_PAGE, page);
    bios_set_bda16(b, BDA_VIDEO_PAGE_START, (uint16_t)start);
    crtc_write(b, 12u, (uint8_t)((start / 2u) >> 8));
    crtc_write(b, 13u, (uint8_t)(start / 2u));
    sync_crtc_cursor(b);
}

/* AH=0Bh: BH=00h background/border colour (BL low 5 bits), BH=01h palette select (BL bit 0) - register 3D9h. */
static void set_palette(bios_t *b)
{
    cpu_t *c = &b->m->cpu;
    uint8_t v = bios_bda8(b, BDA_CRT_PALETTE);
    uint8_t bl = (uint8_t)c->r[REG_BX];
    if ((c->r[REG_BX] >> 8) == 0u)
        v = (uint8_t)((v & 0xE0u) | (bl & 0x1Fu));
    else
        v = (uint8_t)((v & 0xDFu) | ((bl & 1u) << 5));
    bios_set_bda8(b, BDA_CRT_PALETTE, v);
    bios_out(b, COL_COLOR, v);
}

void bios_int10(bios_t *b)
{
    cpu_t *c = &b->m->cpu;
    uint8_t bh = (uint8_t)(c->r[REG_BX] >> 8);
    switch (bios_ah(b)) {
    case 0x00u:
        bios_video_set_mode(b, bios_al(b));
        break;
    case 0x01u:
        bios_set_bda16(b, BDA_CURSOR_SHAPE, c->r[REG_CX]);
        crtc_write(b, 10u, (uint8_t)(c->r[REG_CX] >> 8));
        crtc_write(b, 11u, (uint8_t)c->r[REG_CX]);
        break;
    case 0x02u:
        set_cursor(b, clamp_page(b, bh), c->r[REG_DX] >> 8, c->r[REG_DX] & 0xFFu);
        break;
    case 0x03u:
        c->r[REG_DX] = get_cursor(b, clamp_page(b, bh));
        c->r[REG_CX] = bios_bda16(b, BDA_CURSOR_SHAPE);
        break;
    case 0x04u:
        bios_set_ah(b, 0u); /* no light pen */
        break;
    case 0x05u:
        select_page(b, bios_al(b));
        break;
    case 0x06u:
    case 0x07u:
        scroll(b, active_page(b), bios_ah(b) == 0x06u, bios_al(b), bh, c->r[REG_CX] >> 8, c->r[REG_CX] & 0xFFu,
               c->r[REG_DX] >> 8, c->r[REG_DX] & 0xFFu);
        break;
    case 0x08u: {
        uint8_t page = clamp_page(b, bh);
        uint16_t pos = get_cursor(b, page);
        uint32_t o = cell_off(b, page, pos >> 8, pos & 0xFFu);
        c->r[REG_AX] = (uint16_t)(vram_rd(b, o) | (uint16_t)(vram_rd(b, o + 1u) << 8));
        break;
    }
    case 0x09u:
        write_chars(b, true);
        break;
    case 0x0Au:
        write_chars(b, false);
        break;
    case 0x0Bu:
        set_palette(b);
        break;
    case 0x0Eu: /* teletype; text ignores BL */
        tty(b, active_page(b), bios_al(b), -1);
        break;
    case 0x0Fu:
        c->r[REG_AX] = (uint16_t)(cols_of(b) << 8 | mode_of(b));
        c->r[REG_BX] = (uint16_t)((c->r[REG_BX] & 0x00FFu) | (uint16_t)(active_page(b) << 8));
        break;
    case 0x13u:
        write_string(b);
        break;
    default: /* 0Ch/0Dh pixels, 10h-12h/1Ah EGA/VGA: not present, registers untouched */
        break;
    }
}
