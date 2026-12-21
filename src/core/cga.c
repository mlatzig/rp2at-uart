/* cga.c - IBM CGA register state and status timing. See cga.h. */
#include "rp2atu/cga.h"

#include <stdio.h>
#include <string.h>

#include "rp2atu/crc32.h"
#include "rp2atu/hot.h"

#define CGA_FRAME_PIXELS (CGA_PIXELS_PER_LINE * CGA_LINES_PER_FRAME)

/* MC6845 register widths (implemented bits) for R0-R17. R16/R17 are read-only (light pen) and never written. */
static const uint8_t crtc_mask[CGA_CRTC_REGS] = {
    0xFFu, /* R0  horizontal total */
    0xFFu, /* R1  horizontal displayed */
    0xFFu, /* R2  hsync position */
    0xFFu, /* R3  sync widths */
    0x7Fu, /* R4  vertical total */
    0x1Fu, /* R5  vertical total adjust */
    0x7Fu, /* R6  vertical displayed */
    0x7Fu, /* R7  vsync position */
    0x03u, /* R8  interlace mode */
    0x1Fu, /* R9  max scan line address */
    0x7Fu, /* R10 cursor start (bits 5/6 blink mode) */
    0x1Fu, /* R11 cursor end */
    0x3Fu, /* R12 start address high */
    0xFFu, /* R13 start address low */
    0x3Fu, /* R14 cursor address high */
    0xFFu, /* R15 cursor address low */
    0x00u, /* R16 light pen high (read-only) */
    0x00u, /* R17 light pen low (read-only) */
};

void cga_init(cga_t *v)
{
    memset(v, 0, sizeof(*v));
}

static uint8_t cga_status(const cga_t *v)
{
    uint32_t line = v->pos / CGA_PIXELS_PER_LINE;
    uint32_t h = v->pos % CGA_PIXELS_PER_LINE;
    uint8_t s = 0xF0u; /* bits 4-7 not driven: read 1; bits 1/2 light pen: 0 */
    if (h >= CGA_VISIBLE_PIXELS || line >= CGA_VISIBLE_LINES) {
        s |= 0x01u;
    }
    if (line >= CGA_VSYNC_START && line < CGA_VSYNC_START + CGA_VSYNC_LINES) {
        s |= 0x08u;
    }
    return s;
}

uint8_t cga_read(cga_t *v, uint16_t port)
{
    if (port >= 0x3D0u && port <= 0x3D7u) {
        if ((port & 1u) == 0u) {
            return 0xFFu; /* index register is write-only */
        }
        return (v->index >= 14u && v->index < CGA_CRTC_REGS) ? v->crtc[v->index] : 0x00u;
    }
    if (port == 0x3DAu) {
        return cga_status(v);
    }
    return 0xFFu; /* 3D8h/3D9h write-only, 3DBh-3DFh and foreign ports */
}

void cga_write(cga_t *v, uint16_t port, uint8_t val)
{
    if (port >= 0x3D0u && port <= 0x3D7u) {
        if ((port & 1u) == 0u) {
            v->index = (uint8_t)(val & 0x1Fu);
        } else if (v->index < CGA_CRTC_REGS) {
            v->crtc[v->index] = (uint8_t)(val & crtc_mask[v->index]);
        }
        return;
    }
    if (port == 0x3D8u) {
        v->mode = val;
    } else if (port == 0x3D9u) {
        v->color = val;
    }
}

void cga_advance(cga_t *v, uint32_t cpu_cycles)
{
    /* Reduce first: (cycles mod F) * 3 < 3F fits easily in 32 bits, and 3 * cycles == 3 * (cycles mod F) mod F. */
    uint32_t px = (cpu_cycles % CGA_FRAME_PIXELS) * 3u;
    v->pos = (v->pos + px) % CGA_FRAME_PIXELS;
}

TERM_HOT uint8_t cga_crtc_reg(const cga_t *v, unsigned idx)
{
    return idx < CGA_CRTC_REGS ? v->crtc[idx] : 0x00u;
}

TERM_HOT uint8_t cga_mode(const cga_t *v)
{
    return v->mode;
}

uint8_t cga_color(const cga_t *v)
{
    return v->color;
}

int cga_vram_summary(const cga_t *v, const uint8_t *vram, char *buf, size_t len)
{
    unsigned start = ((unsigned)v->crtc[12] << 8) | v->crtc[13];
    int n = snprintf(buf, len, "vram crc=%08lX mode=%02X color=%02X start=%04X",
                     (unsigned long)crc32_update(0u, vram, CGA_VRAM_BYTES), (unsigned)v->mode, (unsigned)v->color,
                     start);
    return n < 0 || (size_t)n >= len ? -1 : n;
}
