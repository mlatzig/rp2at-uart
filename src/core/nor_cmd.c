/* nor_cmd.c - see rp2atu/nordrv/nor_cmd.h. */
#include "rp2atu/nordrv/nor_cmd.h"

#include <stdio.h>
#include <string.h>

int ru_nd_status_describe(uint8_t sr1, uint8_t sr2, uint8_t sr3, char *buf, size_t n)
{
    return snprintf(buf, n,
                    "SR1 %02Xh SR2 %02Xh SR3 %02Xh (BUSY %u WEL %u protect %02Xh SRP %u%u QE %u CMP %u SUS %u WPS %u "
                    "DRV %u)",
                    sr1, sr2, sr3, sr1 & RU_ND_SR1_BUSY ? 1u : 0u, sr1 & RU_ND_SR1_WEL ? 1u : 0u,
                    (unsigned)(sr1 & RU_ND_SR1_PROTECT) >> 2, sr2 & RU_ND_SR2_SRP1 ? 1u : 0u,
                    sr1 & RU_ND_SR1_SRP0 ? 1u : 0u, sr2 & RU_ND_SR2_QE ? 1u : 0u, sr2 & RU_ND_SR2_CMP ? 1u : 0u,
                    sr2 & RU_ND_SR2_SUS ? 1u : 0u, sr3 & RU_ND_SR3_WPS ? 1u : 0u, (unsigned)(sr3 >> 5) & 3u);
}

/* ---- ID table ---- */

typedef struct {
    uint8_t mf, type;
    bool qpi_id, qpi_capable;
    const char *name;
} id_entry_t;

/* Capacity = 2^(third byte) bytes for all of these. */
static const id_entry_t ids[] = {
    {0xEFu, 0x40u, false, true, "W25Qxx (JV/FV SPI ID)"}, /* JV: no QPI, FV: QPI - checked at run time */
    {0xEFu, 0x60u, true, true, "W25QxxFV (QPI ID)"},
    {0xEFu, 0x70u, false, true, "W25QxxJV-IM/JW"},
    {0xC8u, 0x40u, false, true, "GD25Qxx"},
    {0xC2u, 0x20u, false, true, "MX25Lxx"},
    {0x20u, 0xBAu, false, false, "N25Qxx"},
    {0x01u, 0x60u, false, false, "S25FLxx"},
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
            c.qpi_id = ids[i].qpi_id;
            c.qpi_capable = ids[i].qpi_capable;
            c.name = ids[i].name;
            break;
        }
    }
    return c;
}

/* ---- transaction encoding ---- */

static bool lanes_ok(unsigned l)
{
    return l == 1u || l == 4u;
}

static uint32_t clocks_per_byte(unsigned lanes)
{
    return lanes == 4u ? 2u : 8u;
}

uint32_t ru_nd_max_in(unsigned data_lanes, unsigned dummy)
{
    if (!lanes_ok(data_lanes) || (dummy & 1u) != 0u || dummy >= RU_ND_SEG_MAX_IN)
        return 0u;
    return (RU_ND_SEG_MAX_IN - dummy) / clocks_per_byte(data_lanes);
}

uint32_t ru_nd_max_out(unsigned data_lanes)
{
    return data_lanes == 4u ? RU_ND_PAGE : data_lanes == 1u ? 32u : 0u;
}

void ru_nd_clocks(const ru_nd_xfer_t *x, uint32_t *wr, uint32_t *rd)
{
    uint32_t w = clocks_per_byte(x->cmd_lanes);
    w += (x->addr_bytes + (x->has_mode ? 1u : 0u)) * clocks_per_byte(x->addr_lanes);
    w += x->n_out * clocks_per_byte(x->data_lanes);
    *wr = w;
    *rd = x->n_in ? x->dummy + x->n_in * clocks_per_byte(x->data_lanes) : 0u;
}

/* nibble stream writer */
typedef struct {
    uint8_t *tx;
    uint32_t cap, len; /* bytes */
    uint32_t nib;      /* nibbles of the current segment's data written */
    bool ok;
} enc_t;

static void put_byte(enc_t *e, uint8_t b)
{
    if (e->len >= e->cap) {
        e->ok = false;
        return;
    }
    e->tx[e->len++] = b;
}

static void put_nibble(enc_t *e, uint8_t v)
{
    if ((e->nib & 1u) == 0u)
        put_byte(e, (uint8_t)(v << 4));
    else if (e->ok)
        e->tx[e->len - 1u] |= (uint8_t)(v & 0xFu);
    e->nib++;
}

typedef struct {
    enc_t e;
    uint32_t left;     /* write nibbles still to emit in total */
    uint32_t seg_left; /* of the current segment */
    uint32_t rd;       /* read nibbles of the last segment */
} stream_t;

static void seg_begin(stream_t *s)
{
    uint32_t w = s->left > RU_ND_SEG_MAX_OUT ? RU_ND_SEG_MAX_OUT : s->left;
    bool last = s->left <= RU_ND_SEG_MAX_OUT;
    put_byte(&s->e, (uint8_t)(w - 1u));
    put_byte(&s->e, (uint8_t)(last ? s->rd : 0u));
    s->seg_left = w;
    s->e.nib = 0u;
}

static void emit(stream_t *s, uint8_t nibble)
{
    if (s->seg_left == 0u)
        seg_begin(s);
    put_nibble(&s->e, nibble);
    s->seg_left--;
    s->left--;
}

static void emit_byte(stream_t *s, uint8_t b, unsigned lanes)
{
    if (lanes == 4u) {
        emit(s, (uint8_t)(b >> 4));
        emit(s, (uint8_t)(b & 0xFu));
        return;
    }
    for (int i = 7; i >= 0; i--)
        emit(s, (uint8_t)(0xEu | ((b >> i) & 1u))); /* DI = bit, DO/WP/HOLD high */
}

bool ru_nd_encode(const ru_nd_xfer_t *x, uint8_t *tx, uint32_t cap, uint32_t *tx_len, uint32_t *rx_len)
{
    if (!lanes_ok(x->cmd_lanes) || !lanes_ok(x->data_lanes) ||
        ((x->addr_bytes || x->has_mode) && !lanes_ok(x->addr_lanes)) || (x->addr_bytes != 0u && x->addr_bytes != 3u))
        return false;
    if ((x->n_out && x->n_in) || (x->dummy && !x->n_in) || (x->n_out && !x->out) || (x->n_in && !x->in))
        return false;
    if (x->n_out > ru_nd_max_out(x->data_lanes) || (x->n_in && x->n_in > ru_nd_max_in(x->data_lanes, x->dummy)))
        return false;
    uint32_t wr, rd;
    ru_nd_clocks(x, &wr, &rd);
    if ((wr & 1u) != 0u || (rd & 1u) != 0u || rd > RU_ND_SEG_MAX_IN)
        return false;
    stream_t s;
    memset(&s, 0, sizeof s);
    s.e.tx = tx;
    s.e.cap = cap;
    s.e.ok = true;
    s.left = wr;
    s.rd = rd;
    emit_byte(&s, x->cmd, x->cmd_lanes);
    for (unsigned i = x->addr_bytes; i > 0u; i--)
        emit_byte(&s, (uint8_t)(x->addr >> (8u * (i - 1u))), x->addr_lanes);
    if (x->has_mode)
        emit_byte(&s, x->mode, x->addr_lanes);
    for (uint32_t i = 0; i < x->n_out; i++)
        emit_byte(&s, x->out[i], x->data_lanes);
    if (!s.e.ok || s.left != 0u)
        return false;
    *tx_len = s.e.len;
    *rx_len = rd / 2u;
    return true;
}

bool ru_nd_patch_addr(const ru_nd_xfer_t *x, uint8_t *tx)
{
    if (x->addr_bytes != 3u || !lanes_ok(x->cmd_lanes) || !lanes_ok(x->addr_lanes))
        return false;
    const uint32_t first = clocks_per_byte(x->cmd_lanes), n = 3u * clocks_per_byte(x->addr_lanes);
    if (first + n > RU_ND_SEG_MAX_OUT)
        return false;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t v;
        if (x->addr_lanes == 4u)
            v = (uint8_t)((x->addr >> (20u - 4u * i)) & 0xFu);
        else
            v = (uint8_t)(0xEu | ((x->addr >> (23u - i)) & 1u));
        const uint32_t k = first + i, at = 2u + k / 2u; /* nibble k of the first segment's data */
        tx[at] = (k & 1u) ? (uint8_t)((tx[at] & 0xF0u) | v) : (uint8_t)((tx[at] & 0x0Fu) | (uint8_t)(v << 4));
    }
    return true;
}

void ru_nd_decode(const ru_nd_xfer_t *x, const uint8_t *rx)
{
    uint32_t k = x->dummy; /* nibble index */
    if (x->data_lanes == 4u && (k & 1u) == 0u) {
        memcpy(x->in, rx + k / 2u, x->n_in); /* quad data on a byte boundary: the bytes as they came */
        return;
    }
    for (uint32_t i = 0; i < x->n_in; i++) {
        uint8_t b = 0u;
        if (x->data_lanes == 4u) {
            for (unsigned j = 0; j < 2u; j++, k++)
                b = (uint8_t)(b << 4 | ((rx[k / 2u] >> ((k & 1u) ? 0u : 4u)) & 0xFu));
        } else {
            for (unsigned j = 0; j < 8u; j++, k++)
                b = (uint8_t)(b << 1 | ((rx[k / 2u] >> ((k & 1u) ? 1u : 5u)) & 1u)); /* IO1 */
        }
        x->in[i] = b;
    }
}
