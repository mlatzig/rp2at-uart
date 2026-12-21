/* cga_card.c - the CGA text card as the machine's video card: bus and port wrappers, reset, text snapshot. See
 * cga_card.h. */
#include "rp2atu/cga_card.h"

#include <stddef.h>
#include <string.h>

#include "rp2atu/hot.h"

static inline ru_cga_card_t *card_of(void *ctx)
{
    /* the video hook is the card's first member */
    return (ru_cga_card_t *)(void *)(uintptr_t)((machine_t *)ctx)->video;
}

/* The card's addresses B0000h-BFFFFh: outside the core's fast ranges (RAM below A0000h, extended memory), so no
 * cpu_set_fastmem is needed. */
static inline bool in_card(uint32_t a) { return a - RU_CGA_MDA_BASE < RU_CGA_END - RU_CGA_MDA_BASE; }
static inline bool mda_port(uint16_t p) { return p >= 0x3B0u && p <= 0x3BFu; }
static inline bool cga_port(uint16_t p) { return p >= 0x3D0u && p <= 0x3DFu; }
static inline bool card_port(uint16_t p) { return mda_port(p) || cga_port(p); }

static inline uint32_t vram_off(uint32_t a)
{
    return a < RU_CGA_COL_BASE ? (a & 0x0FFFu) : (a & (RU_CGA_VRAM_SIZE - 1u));
}

/* ---- memory ---- */

DEV_HOT static uint8_t cga_rd8(void *ctx, uint32_t a)
{
    ru_cga_card_t *c = card_of(ctx);
    return in_card(a) ? c->vram[vram_off(a)] : c->inner.read8(ctx, a);
}

DEV_HOT static void cga_wr8(void *ctx, uint32_t a, uint8_t v)
{
    ru_cga_card_t *c = card_of(ctx);
    if (in_card(a)) {
        c->vram[vram_off(a)] = v;
        c->writes++;
    } else {
        c->inner.write8(ctx, a, v);
    }
}

DEV_HOT static uint16_t cga_rd16(void *ctx, uint32_t a)
{
    ru_cga_card_t *c = card_of(ctx);
    if (!in_card(a) && !in_card(a + 1u))
        return c->inner.read16(ctx, a);
    uint8_t lo = cga_rd8(ctx, a);
    return (uint16_t)(lo | (cga_rd8(ctx, (a + 1u) & ((machine_t *)ctx)->cpu.addr_mask) << 8));
}

DEV_HOT static void cga_wr16(void *ctx, uint32_t a, uint16_t v)
{
    ru_cga_card_t *c = card_of(ctx);
    if (!in_card(a) && !in_card(a + 1u)) {
        c->inner.write16(ctx, a, v);
        return;
    }
    cga_wr8(ctx, a, (uint8_t)v);
    cga_wr8(ctx, (a + 1u) & ((machine_t *)ctx)->cpu.addr_mask, (uint8_t)(v >> 8));
}

/* No code window into the card; the machine windows never reach into B0000h-BFFFFh (RAM ends at A0000h, the ROM
 * starts at F0000h). */
DEV_HOT static const uint8_t *cga_fetch_window(void *ctx, uint32_t lin, uint32_t *avail)
{
    ru_cga_card_t *c = card_of(ctx);
    if (in_card(lin) || c->inner.fetch_window == NULL) {
        *avail = 0u;
        return NULL;
    }
    return c->inner.fetch_window(ctx, lin, avail);
}

/* ---- ports ---- */

/* Devices to the time of the access, then the model to the device time. */
DEV_HOT static void card_sync(machine_t *m, ru_cga_card_t *c)
{
    machine_io_sync(m);
    uint64_t now = machine_device_time(m);
    while (now > c->synced) {
        uint64_t d = now - c->synced;
        uint32_t step = d > 0x40000000u ? 0x40000000u : (uint32_t)d;
        cga_advance(&c->crtc, step);
        c->synced += step;
    }
}

static uint8_t port_read(ru_cga_card_t *c, uint16_t port)
{
    if (cga_port(port))
        return cga_read(&c->crtc, port);
    if (port <= 0x3B7u)
        return cga_read(&c->crtc, (uint16_t)(port + 0x20u)); /* the same 6845: 3B4h/3B5h = 3D4h/3D5h */
    if (port == 0x3BAu)
        return (uint8_t)(0xF0u | (cga_read(&c->crtc, 0x3DAu) & 0x01u)); /* MDA status */
    return 0xFFu; /* 3B8h write-only, 3B9h/3BBh-3BFh nothing */
}

static void port_write(ru_cga_card_t *c, uint16_t port, uint8_t v)
{
    if (cga_port(port)) {
        cga_write(&c->crtc, port, v);
        if (port == 0x3D8u)
            c->mono = 0u; /* a CGA mode set */
        return;
    }
    if (port <= 0x3B7u) {
        cga_write(&c->crtc, (uint16_t)(port + 0x20u), v);
        return;
    }
    if (port == 0x3B8u) {
        c->mda_mode = v;
        if ((v & 0x01u) != 0u)
            c->mono = 1u; /* mode 7 */
    }
}

DEV_HOT static uint8_t cga_in8(void *ctx, uint16_t port)
{
    ru_cga_card_t *c = card_of(ctx);
    if (!card_port(port))
        return c->inner.in8(ctx, port);
    card_sync(ctx, c);
    return port_read(c, port);
}

DEV_HOT static void cga_out8(void *ctx, uint16_t port, uint8_t v)
{
    ru_cga_card_t *c = card_of(ctx);
    if (!card_port(port)) {
        c->inner.out8(ctx, port, v);
        return;
    }
    card_sync(ctx, c);
    port_write(c, port, v);
    c->writes++; /* CRTC / mode / colour register write */
}

/* A 16-bit access touching a card port is split into bytes; any other goes to the wrapped callbacks as it came. */
DEV_HOT static uint16_t cga_in16(void *ctx, uint16_t port)
{
    if (!card_port(port) && !card_port((uint16_t)(port + 1u)))
        return card_of(ctx)->inner.in16(ctx, port);
    uint8_t lo = cga_in8(ctx, port);
    return (uint16_t)(lo | (cga_in8(ctx, (uint16_t)(port + 1u)) << 8));
}

DEV_HOT static void cga_out16(void *ctx, uint16_t port, uint16_t v)
{
    if (!card_port(port) && !card_port((uint16_t)(port + 1u))) {
        card_of(ctx)->inner.out16(ctx, port, v);
        return;
    }
    cga_out8(ctx, port, (uint8_t)v);
    cga_out8(ctx, (uint16_t)(port + 1u), (uint8_t)(v >> 8));
}

/* ---- hooks ---- */

static void card_attach(machine_t *m, cpu_bus_t *bus)
{
    ru_cga_card_t *c = card_of(m);
    c->inner = *bus;
    bus->read8 = cga_rd8;
    bus->write8 = cga_wr8;
    bus->read16 = cga_rd16;
    bus->write16 = cga_wr16;
    bus->fetch_window = cga_fetch_window;
    bus->in8 = cga_in8;
    bus->out8 = cga_out8;
    bus->in16 = cga_in16;
    bus->out16 = cga_out16;
    c->synced = machine_device_time(m);
}

/* Power-on registers; the VRAM contents are kept (as on the real card). */
static void card_reset(machine_t *m)
{
    ru_cga_card_t *c = card_of(m);
    cga_init(&c->crtc);
    c->mda_mode = 0u;
    c->mono = 0u;
    c->synced = machine_device_time(m);
}

void ru_cga_card_init(ru_cga_card_t *c)
{
    memset(c, 0, sizeof *c);
    cga_init(&c->crtc);
    c->video.attach = card_attach;
    c->video.reset = card_reset;
}

const machine_video_t *ru_cga_card_video(ru_cga_card_t *c)
{
    return &c->video;
}

/* ---- text snapshot ---- */

TERM_HOT void ru_cga_card_snapshot(const ru_cga_card_t *c, ru_text_snap_t *s)
{
    memset(s, 0, sizeof *s);
    bool mono = c->mono != 0u;
    uint32_t mask = mono ? 0x7FFu : 0x1FFFu; /* in cells (2 bytes): 4 KB resp. 16 KB */
    uint32_t start = (((uint32_t)cga_crtc_reg(&c->crtc, 12) << 8) | cga_crtc_reg(&c->crtc, 13)) & mask;
    for (unsigned r = 0; r < RU_CGA_ROWS; r++) {
        for (unsigned col = 0; col < RU_CGA_COLS; col++) {
            uint32_t cell = (start + r * RU_CGA_COLS + col) & mask;
            s->ch[r][col] = c->vram[cell * 2u];
            s->at[r][col] = c->vram[cell * 2u + 1u];
        }
    }
    uint8_t r10 = cga_crtc_reg(&c->crtc, 10), r11 = cga_crtc_reg(&c->crtc, 11);
    uint32_t cur = (((uint32_t)cga_crtc_reg(&c->crtc, 14) << 8) | cga_crtc_reg(&c->crtc, 15)) & mask;
    uint32_t rel = (cur - start) & mask;
    bool hidden = (r10 & 0x60u) == 0x20u || (r10 & 0x1Fu) > (r11 & 0x1Fu);
    if (rel < RU_CGA_COLS * RU_CGA_ROWS) {
        s->cur_row = (uint8_t)(rel / RU_CGA_COLS);
        s->cur_col = (uint8_t)(rel % RU_CGA_COLS);
        s->cur_visible = hidden ? 0u : 1u;
    }
    s->blink = (uint8_t)(((mono ? c->mda_mode : cga_mode(&c->crtc)) >> 5) & 1u);
    s->mono = mono ? 1u : 0u;
    s->cols = RU_CGA_COLS;
    s->hint_seq = c->hint_seq;
    s->hint_mode = c->hint_mode;
}
