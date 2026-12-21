/* cga.h - IBM CGA register state and status timing: 6845 CRTC (3D4h/3D5h, R0-R17), mode control 3D8h, color
 * select 3D9h, status 3DAh. Host-
 * testable C11, no globals: all state lives in the caller's cga_t. No rendering - the video side reads the registers.
 *
 * Port decoding (as on the real card): 3D0h/3D2h/3D4h/3D6h = CRTC index (write-only, reads FFh), 3D1h/3D3h/
 * 3D5h/3D7h = CRTC data, 3D8h mode, 3D9h color (both write-only, reads FFh), 3DAh status (read-only), 3DBh/3DCh
 * light pen latch clear/set (writes ignored, no light pen), everything else reads FFh and ignores writes.
 *
 * CRTC: the index register has 5 bits. R0-R15 are stored masked to the MC6845 register widths; R16/R17 (light
 * pen) are read-only and always 00h; indices 18-31 select nothing. Through 3D5h only R14-R17 are readable; every
 * other register reads 00h (resolved point - a real 6845 differs by type/vendor: the MC6845 returns 00h, other
 * variants return FFh or even the register contents). cga_crtc_reg() always returns the stored value.
 *
 * Status 3DAh: bit 0 = 1 while the display is inactive (horizontal blanking/retrace or outside the visible lines),
 * bit 3 = 1 during vertical retrace, bits 1/2 (light pen) = 0, bits 4-7 = 1 (not driven on the card, read as 1;
 * programs only test bits 0 and 3).
 *
 * Timing: a frame position counter in pixel clocks (pixel clock = 3 x CPU clock, 912 per line, 262 lines). The
 * visible window and the vertical retrace are FIXED (documented limit): 640 pixel clocks x 200 lines, vsync
 * lines 224-239 - the BIOS values for every CGA mode (80 columns: R0 = 113, R1 = 80, 8 pixels per character;
 * 40 columns and graphics: R0 = 56, R1 = 40, 16 pixels per character; R4 = 31, R6 = 25, R7 = 28, R9 = 7, i.e.
 * 32 rows x 8 = 256 + R5 = 6 lines; MC6845 vsync width fixed at 16 lines). Reprogrammed timing registers (tweaked
 * modes, R9 changes) do not change the status timing. Frame position 0 = first visible pixel of line 0.
 *
 * Granularity: the 3DAh status is only as accurate as the caller's cga_advance() calls. The
 * caller must advance to the exact current CPU cycle before every 3DAh read; advancing once per slice can freeze
 * the horizontal position (e.g. slices that are a multiple of 304 cycles = one line) and hang display-enable loops.
 */
#ifndef RP2ATU_CGA_H
#define RP2ATU_CGA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CGA_CRTC_REGS 18u
#define CGA_PIXELS_PER_LINE 912u
#define CGA_LINES_PER_FRAME 262u
#define CGA_VISIBLE_PIXELS 640u
#define CGA_VISIBLE_LINES 200u
#define CGA_VSYNC_START 224u /* R7 = 28 character rows x 8 scan lines */
#define CGA_VSYNC_LINES 16u  /* MC6845 fixed vsync width */

typedef struct cga {
    uint8_t crtc[CGA_CRTC_REGS]; /* R0-R17 (R16/R17 always 0) */
    uint8_t index;               /* CRTC address register, 5 bits */
    uint8_t mode;                /* 3D8h */
    uint8_t color;               /* 3D9h */
    uint32_t pos;                /* frame position in pixel clocks, 0 .. 912*262-1 */
} cga_t;

void cga_init(cga_t *v);
uint8_t cga_read(cga_t *v, uint16_t port); /* 3D0h-3DFh, other ports read FFh */
void cga_write(cga_t *v, uint16_t port, uint8_t val);
void cga_advance(cga_t *v, uint32_t cpu_cycles); /* O(1) */
uint8_t cga_crtc_reg(const cga_t *v, unsigned idx); /* stored value, 0 for idx >= 18 */
uint8_t cga_mode(const cga_t *v);                   /* 3D8h */
uint8_t cga_color(const cga_t *v);                  /* 3D9h */

/* One line "vram crc=XXXXXXXX mode=XX color=XX start=XXXX" (shared by the host script command `vram` and
 * the board console): CRC-32 (crc32.h) over the CGA_VRAM_BYTES of vram, mode = 3D8h, color = 3D9h, start = R12:R13.
 * Returns the length without the terminator, or -1 if the line does not fit into len bytes. */
#define CGA_VRAM_BYTES 16384u
int cga_vram_summary(const cga_t *v, const uint8_t *vram, char *buf, size_t len);

#endif
