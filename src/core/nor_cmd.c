/* nor_cmd.c - see rp2atu/nordrv/nor_cmd.h. */
#include "rp2atu/nordrv/nor_cmd.h"

#include <stdio.h>
#include <string.h>

int ru_nd_status_describe(uint8_t sr1, uint8_t sr2, uint8_t sr3, char *buf, size_t n)
{
    return snprintf(buf, n,
                    "SR1 %02Xh SR2 %02Xh SR3 %02Xh (BUSY %u WEL %u protect %02Xh SRP %u%u CMP %u SUS %u WPS %u DRV %u)",
                    sr1, sr2, sr3, sr1 & RU_ND_SR1_BUSY ? 1u : 0u, sr1 & RU_ND_SR1_WEL ? 1u : 0u,
                    (unsigned)(sr1 & RU_ND_SR1_PROTECT) >> 2, sr2 & RU_ND_SR2_SRP1 ? 1u : 0u,
                    sr1 & RU_ND_SR1_SRP0 ? 1u : 0u, sr2 & RU_ND_SR2_CMP ? 1u : 0u, sr2 & RU_ND_SR2_SUS ? 1u : 0u,
                    sr3 & RU_ND_SR3_WPS ? 1u : 0u, (unsigned)(sr3 >> 5) & 3u);
}

/* ---- ID table ---- */

typedef struct {
    uint8_t mf, type;
    const char *name;
} id_entry_t;

/* Capacity = 2^(third byte) bytes for all of these. */
static const id_entry_t ids[] = {
    {0xEFu, 0x40u, "W25Qxx"},
    {0xEFu, 0x70u, "W25QxxJV-IM/JW"},
    {0xC8u, 0x40u, "GD25Qxx"},
    {0xC2u, 0x20u, "MX25Lxx"},
    {0x20u, 0xBAu, "N25Qxx"},
    {0x01u, 0x60u, "S25FLxx"},
};

ru_nd_chip_t ru_nd_id_lookup(const uint8_t id[3])
{
    ru_nd_chip_t c;
    memset(&c, 0, sizeof c);
    c.name = "unknown";
    const bool blank = (id[0] == 0x00u && id[1] == 0x00u && id[2] == 0x00u) ||
                       (id[0] == 0xFFu && id[1] == 0xFFu && id[2] == 0xFFu);
    if (blank || id[0] == 0x00u || id[0] == 0xFFu || id[2] < 0x10u || id[2] > 0x20u)
        return c;
    c.valid = true;
    c.full_size = id[2] >= 0x20u ? 0u : 1u << id[2]; /* 0 = 4 GB and more: not representable */
    c.size = id[2] >= 0x18u ? RU_ND_MAX_SIZE : c.full_size;
    for (size_t i = 0; i < sizeof ids / sizeof ids[0]; i++) {
        if (ids[i].mf == id[0] && ids[i].type == id[1]) {
            c.known = true;
            c.name = ids[i].name;
            break;
        }
    }
    return c;
}

/* ---- transactions ---- */

uint32_t ru_nd_hdr(const ru_nd_xfer_t *x, uint8_t hdr[RU_ND_HDR_MAX])
{
    uint32_t n = 0u;
    hdr[n++] = x->cmd;
    for (unsigned i = x->addr_bytes; i > 0u && n < RU_ND_HDR_MAX; i--)
        hdr[n++] = (uint8_t)(x->addr >> (8u * (i - 1u)));
    for (unsigned i = 0; i < x->dummy && n < RU_ND_HDR_MAX; i++)
        hdr[n++] = 0xFFu;
    return n;
}

bool ru_nd_xfer_ok(const ru_nd_xfer_t *x)
{
    if ((x->addr_bytes != 0u && x->addr_bytes != 3u) || x->dummy > 1u)
        return false;
    if ((x->n_out && x->n_in) || (x->n_out && !x->out) || (x->n_in && !x->in))
        return false;
    const uint32_t hdr = 1u + x->addr_bytes + x->dummy;
    return hdr + x->n_out <= RU_ND_MAX_WRITE && x->n_in <= RU_ND_MAX_IN;
}

void ru_nd_clocks(const ru_nd_xfer_t *x, uint32_t *wr, uint32_t *rd)
{
    *wr = 8u * (1u + x->addr_bytes + x->dummy + x->n_out);
    *rd = 8u * x->n_in;
}
