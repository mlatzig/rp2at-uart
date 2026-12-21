#ifndef RP2ATU_NOR_H
#define RP2ATU_NOR_H

#include <stdint.h>

/* NOR flash port: the serial NOR of the board (a W25Q128-class chip, 16 MB) as the medium of a storage driver
 * (C: in hdd_nor.h). Geometry fixed: erase block RU_NOR_BLOCK (4 KB sector erase), program page RU_NOR_PAGE (256 B).
 *
 * The rules of NOR, which every user of the port must follow and the host model (sim_nor.h) checks:
 *   - read: any byte range inside the chip;
 *   - prog: inside one page (it may start anywhere in the page, but must not cross its end - the chip would wrap
 *     around to the start of the page), and only 1 -> 0: programming ANDs the data into the cells, a 0 bit never
 *     becomes 1 again without an erase. The board port (nordrv/nor_port.h) splits a range across page ends itself and
 *     accepts it; the host model rejects it (RU_NOR_EINVAL, a counted violation) - the rule for callers stays "inside
 *     one page" (the caller splits), so code tested on the host never relies on the board's leniency;
 *   - erase: exactly one whole block (address aligned to RU_NOR_BLOCK), all bytes become 0xFF; waits until done;
 *   - erase_start (U3): starts the erase of one 4 KB sector (size RU_NOR_BLOCK) or one 64 KB block (size
 *     RU_NOR_BLOCK64), address aligned to size, and returns without waiting. The chip is busy until busy() reports 0;
 *     callers that must not block (the C: step machine, hdd_nor.h) poll busy() and issue nothing else meanwhile. Any
 *     other call while busy waits for the end of the erase first (board port: BUSY poll before every access; the host
 *     model sim_nor.h counts it as a busy violation, so host-tested code never relies on it);
 *   - busy (U3): one status read: 1 = a program/erase is still running, 0 = ready, or a negative RU_NOR_E*;
 *   - sync: everything programmed/erased so far is durable (board: the chip's busy bit is clear; host: the image
 *     file is flushed).
 * Every function returns RU_NOR_OK or a negative RU_NOR_E*. A port without a NOR has no
 * ru_nor_t at all (NULL). */

#define RU_NOR_BLOCK 4096u
#define RU_NOR_PAGE 256u
#define RU_NOR_BLOCK64 65536u /* the large erase unit of erase_start (D8h) */
#define RU_NOR_DEFAULT_SIZE (16u * 1024u * 1024u)

#define RU_NOR_OK 0
#define RU_NOR_EIO (-1)      /* the device failed (or, in the host model, the power is cut - sim_nor.h) */
#define RU_NOR_EINVAL (-2)   /* a request against the rules above (out of range, crossing a page, unaligned erase) */

typedef struct ru_nor ru_nor_t;
struct ru_nor {
    uint32_t size;           /* bytes, a non-zero multiple of RU_NOR_BLOCK */
    int (*read)(ru_nor_t *n, uint32_t addr, void *buf, uint32_t len);
    int (*prog)(ru_nor_t *n, uint32_t addr, const void *buf, uint32_t len);
    int (*erase)(ru_nor_t *n, uint32_t addr);
    int (*sync)(ru_nor_t *n);
    int (*erase_start)(ru_nor_t *n, uint32_t addr, uint32_t size);
    int (*busy)(ru_nor_t *n);
};

static inline int ru_nor_read(ru_nor_t *n, uint32_t addr, void *buf, uint32_t len)
{
    return n->read(n, addr, buf, len);
}
static inline int ru_nor_prog(ru_nor_t *n, uint32_t addr, const void *buf, uint32_t len)
{
    return n->prog(n, addr, buf, len);
}
static inline int ru_nor_erase(ru_nor_t *n, uint32_t addr) { return n->erase(n, addr); }
static inline int ru_nor_sync(ru_nor_t *n) { return n->sync(n); }
static inline int ru_nor_erase_start(ru_nor_t *n, uint32_t addr, uint32_t size)
{
    return n->erase_start(n, addr, size);
}
static inline int ru_nor_busy(ru_nor_t *n) { return n->busy(n); }

#endif
