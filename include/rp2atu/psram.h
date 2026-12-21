#ifndef RP2ATU_PSRAM_H
#define RP2ATU_PSRAM_H

#include <stdint.h>

/* PSRAM port: a flat byte memory outside the SRAM that the caller uses as backing store.
 * The board: the APS6404L (8 MB) over PIO-QPI on the bus shared with the NOR.
 *
 * Rules for every port:
 *   - read/write: any byte range [addr, addr + n) inside [0, size), n >= 0 (n 0 = nothing, RU_PSRAM_OK); no alignment,
 *     no page rule for the caller - the port splits a range into the chip's transactions itself;
 *   - a written byte reads back as written until it is written again (no erase, no wear); the contents after the
 *     start are undefined (the board's self test leaves its patterns);
 *   - calls only from the caller's one context (the board: core 0 thread mode - the bus hand-over with the NOR,
 *     qspi_bus.h; never from an interrupt handler or core 1);
 *   - a call is synchronous: after a write returns, a read of the same range from anywhere sees the new bytes.
 * Every function returns RU_PSRAM_OK or a negative RU_PSRAM_E*. A port without a PSRAM passes no ru_psram_t
 * (NULL). */

#define RU_PSRAM_OK 0
#define RU_PSRAM_EIO (-1)     /* the device refused or failed a transfer */
#define RU_PSRAM_EINVAL (-2)  /* out of range (addr + n beyond size, or the sum overflows) or dst/src NULL with n > 0 */

typedef struct ru_psram {
    int (*read)(void *ctx, uint32_t addr, void *dst, uint32_t n);
    int (*write)(void *ctx, uint32_t addr, const void *src, uint32_t n);
    uint32_t size;            /* bytes */
    void *ctx;                /* passed to read/write */
} ru_psram_t;

static inline int ru_psram_read(const ru_psram_t *p, uint32_t addr, void *dst, uint32_t n)
{
    return p->read(p->ctx, addr, dst, n);
}
static inline int ru_psram_write(const ru_psram_t *p, uint32_t addr, const void *src, uint32_t n)
{
    return p->write(p->ctx, addr, src, n);
}

/* 1 if [addr, addr + n) lies inside [0, size) (no overflow). */
static inline int ru_psram_in_range(uint32_t size, uint32_t addr, uint32_t n)
{
    return addr <= size && n <= size - addr;
}

#endif
