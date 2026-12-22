/* NOR driver core (rp2atu/nordrv/): byte transactions, ID table, status decoding, and the driver logic plus pattern
 * test against a byte-level chip model of a W25Q128 in 1-bit SPI with fault injection. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rp2atu/nordrv/nor_cmd.h"
#include "rp2atu/nordrv/nor_dev.h"
#include "rp2atu/nordrv/nor_ptest.h"
#include "rp2atu/nordrv/nor_port.h"
#include "rp2atu/led.h"
#include "unity.h"

/* ---- chip model ----
 * Works on the bytes of one transaction like the chip on the bus: the write bytes (header and out data), then the
 * read bytes. The chip decodes command, address and dummy bytes from the write bytes; a read byte at wire position k
 * (write bytes first) carries data byte k - need, where need is the number of bytes the command expects in front of
 * its data (a missing dummy byte shifts the data, read positions before the data are FFh = released line). Write-type
 * commands run only if CS rises after exactly their bytes and nothing was read. */

#define MODEL_SIZE (16u << 20)

typedef struct {
    uint8_t *mem;
    uint8_t sr1, sr2, sr3; /* sr1 without BUSY/WEL */
    bool wel, reset_en;
    uint64_t now, busy_until;
    /* faults */
    bool stuck_busy, ignore_wren, no_sfdp;
    bool hang_ops; /* every program/erase never ends (BUSY stays set) */
    bool foreign;  /* the chip ignores every 1-bit command and drives garbage (left in a mode of another firmware) */
    bool flip;
    uint32_t flip_addr;
    uint8_t flip_mask;
    bool stuck0;
    uint32_t stuck0_addr; /* a byte that never erases */
    /* statistics / rule checks */
    unsigned wraps, ignored_busy, programs, erases, resets, xfers;
    unsigned write_cmds;     /* transactions whose command writes the chip (WREN, status writes, program, erase) */
    unsigned sr_writes;      /* of them status register writes (01h, 31h, 11h): never sent by the driver */
    unsigned max_prog_bytes; /* longest page program */
    unsigned prog_per_page[16]; /* programming cycles of pages 0..15 of sector 3 (3000h..3FFFh) */
    uint8_t cmd_log[16];
    unsigned n_cmd;
} chip_t;

static chip_t chip;

static void chip_init(void)
{
    static uint8_t *mem;
    if (!mem)
        mem = malloc(MODEL_SIZE);
    TEST_ASSERT_NOT_NULL(mem);
    memset(&chip, 0, sizeof chip);
    chip.mem = mem;
    memset(mem, 0xFF, MODEL_SIZE);
    chip.sr3 = 0x60u;
}

static bool chip_busy(void)
{
    return chip.stuck_busy || chip.now < chip.busy_until;
}

static uint8_t sr1_now(void)
{
    return (uint8_t)(chip.sr1 | (chip_busy() ? RU_ND_SR1_BUSY : 0u) | (chip.wel ? RU_ND_SR1_WEL : 0u));
}

static uint32_t get_addr(const uint8_t *tx)
{
    return (uint32_t)tx[1] << 16 | (uint32_t)tx[2] << 8 | tx[3];
}

/* output: data source per byte index */
typedef uint8_t (*src_fn)(uint32_t base, uint32_t i);
static uint8_t src_mem(uint32_t base, uint32_t i)
{
    uint32_t a = (base + i) % MODEL_SIZE;
    uint8_t v = chip.mem[a];
    if (chip.flip && a == chip.flip_addr)
        v ^= chip.flip_mask;
    return v;
}
static uint8_t id_bytes[3];
static uint8_t src_id(uint32_t base, uint32_t i)
{
    (void)base;
    return i < 3u ? id_bytes[i] : 0u;
}
static uint8_t src_sr_val;
static uint8_t src_sr(uint32_t base, uint32_t i)
{
    (void)base;
    (void)i;
    return src_sr_val;
}

/* SFDP area of the model (5Ah): signature, version, one parameter header, then a recognisable pattern */
static uint8_t src_sfdp(uint32_t base, uint32_t i)
{
    static const uint8_t head[8] = {0x53u, 0x46u, 0x44u, 0x50u, 0x06u, 0x01u, 0x00u, 0xFFu};
    uint32_t a = (base + i) & 0xFFu;
    return a < sizeof head ? head[a] : (uint8_t)(a * 3u + 1u);
}

/* the read bytes: data byte k - need at wire position k = ntx + j */
static void drive(uint8_t *rx, uint32_t ntx, uint32_t nrx, uint32_t need, src_fn f, uint32_t base)
{
    for (uint32_t j = 0; j < nrx; j++) {
        uint32_t k = ntx + j;
        rx[j] = k < need ? 0xFFu : f(base, k - need);
    }
}

static void start_op(uint64_t us)
{
    chip.busy_until = chip.now + us;
    chip.wel = false;
    if (chip.hang_ops)
        chip.stuck_busy = true;
}

static void do_program(uint32_t addr, const uint8_t *data, uint32_t n)
{
    if (!chip.wel || n == 0u)
        return;
    uint32_t page = addr & ~0xFFu & (MODEL_SIZE - 1u);
    unsigned off = addr & 0xFFu;
    for (uint32_t i = 0; i < n; i++) {
        if (off + i >= 256u)
            chip.wraps++;
        chip.mem[page + ((off + i) & 0xFFu)] &= data[i];
    }
    chip.programs++;
    if (n > chip.max_prog_bytes)
        chip.max_prog_bytes = n;
    if (page >= 0x3000u && page < 0x4000u)
        chip.prog_per_page[(page - 0x3000u) >> 8]++;
    start_op(700u);
}

static void do_erase(uint32_t addr, uint32_t size, uint64_t us)
{
    if (!chip.wel)
        return;
    uint32_t base = (addr & (MODEL_SIZE - 1u)) & ~(size - 1u);
    memset(chip.mem + base, 0xFF, size);
    if (chip.stuck0 && chip.stuck0_addr >= base && chip.stuck0_addr < base + size)
        chip.mem[chip.stuck0_addr] = 0x00u;
    chip.erases++;
    start_op(us);
}

static bool is_write_cmd(uint8_t c)
{
    return c == RU_ND_CMD_WREN || c == 0x01u || c == 0x31u || c == 0x11u || c == RU_ND_CMD_PP ||
           c == RU_ND_CMD_SE || c == RU_ND_CMD_BE64 || c == RU_ND_CMD_CE;
}

static void chip_xfer(const uint8_t *tx, uint32_t ntx, uint8_t *rx, uint32_t nrx)
{
    chip.xfers++;
    chip.now += 1u;
    memset(rx, 0xFF, nrx);
    if (ntx == 0u)
        return;
    const uint8_t cmd = tx[0];
    if (chip.n_cmd < sizeof chip.cmd_log)
        chip.cmd_log[chip.n_cmd++] = cmd;
    if (is_write_cmd(cmd))
        chip.write_cmds++;
    if (cmd == 0x01u || cmd == 0x31u || cmd == 0x11u)
        chip.sr_writes++;
    if (chip.foreign) {
        memset(rx, 0x88u, nrx);
        return;
    }
    const bool was_reset_en = chip.reset_en;
    chip.reset_en = false;
    const bool exact = ntx == 1u && nrx == 0u;
    const bool reads_status = cmd == RU_ND_CMD_RDSR1 || cmd == RU_ND_CMD_RDSR2 || cmd == RU_ND_CMD_RDSR3;
    if (chip_busy() && !reads_status && cmd != RU_ND_CMD_RESET_EN && cmd != RU_ND_CMD_RESET) {
        chip.ignored_busy++;
        return;
    }
    switch (cmd) {
    case RU_ND_CMD_RDID:
        id_bytes[0] = 0xEFu;
        id_bytes[1] = 0x40u;
        id_bytes[2] = 0x18u;
        drive(rx, ntx, nrx, 1u, src_id, 0u);
        break;
    case RU_ND_CMD_RDSR1:
    case RU_ND_CMD_RDSR2:
    case RU_ND_CMD_RDSR3:
        src_sr_val = cmd == RU_ND_CMD_RDSR1 ? sr1_now() : cmd == RU_ND_CMD_RDSR2 ? chip.sr2 : chip.sr3;
        drive(rx, ntx, nrx, 1u, src_sr, 0u);
        break;
    case RU_ND_CMD_WREN:
        if (exact && !chip.ignore_wren)
            chip.wel = true;
        break;
    case RU_ND_CMD_FAST_READ:
        if (ntx >= 4u)
            drive(rx, ntx, nrx, 5u, src_mem, get_addr(tx));
        break;
    case RU_ND_CMD_SFDP:
        if (!chip.no_sfdp && ntx >= 4u)
            drive(rx, ntx, nrx, 5u, src_sfdp, get_addr(tx));
        break;
    case RU_ND_CMD_PP:
        if (ntx > 4u && nrx == 0u)
            do_program(get_addr(tx), tx + 4, ntx - 4u);
        break;
    case RU_ND_CMD_SE:
        if (ntx == 4u && nrx == 0u)
            do_erase(get_addr(tx), RU_ND_SECTOR, 45000u);
        break;
    case RU_ND_CMD_BE64:
        if (ntx == 4u && nrx == 0u)
            do_erase(get_addr(tx), RU_ND_BLOCK64, 150000u);
        break;
    case RU_ND_CMD_CE:
        if (exact)
            do_erase(0u, MODEL_SIZE, 2000000u);
        break;
    case RU_ND_CMD_RESET_EN:
        if (exact)
            chip.reset_en = true;
        break;
    case RU_ND_CMD_RESET:
        if (exact && was_reset_en) {
            chip.resets++;
            chip.wel = false;
            chip.busy_until = chip.now;
        }
        break;
    default:
        break;
    }
}

/* ---- bus ---- */

static unsigned refused;
static uint32_t max_read_clocks; /* longest read transaction (write + read clocks) */

static bool bus_xfer(void *ctx, const ru_nd_xfer_t *x)
{
    (void)ctx;
    static uint8_t tx[RU_ND_MAX_WRITE], rx[RU_ND_MAX_IN];
    uint32_t wr, rd;
    if (!ru_nd_xfer_ok(x)) {
        refused++;
        return false;
    }
    uint32_t nt = ru_nd_hdr(x, tx);
    if (x->n_out)
        memcpy(tx + nt, x->out, x->n_out);
    nt += x->n_out;
    ru_nd_clocks(x, &wr, &rd);
    if (rd > 0u && wr + rd > max_read_clocks)
        max_read_clocks = wr + rd;
    chip_xfer(tx, nt, rx, x->n_in);
    if (x->n_in)
        memcpy(x->in, rx, x->n_in);
    return true;
}

static uint32_t bus_now(void *ctx)
{
    (void)ctx;
    return (uint32_t)chip.now;
}

static void bus_wait(void *ctx, uint32_t us)
{
    (void)ctx;
    chip.now += us;
}

static ru_nd_dev_t dev;

static void dev_up(void)
{
    chip_init();
    refused = 0;
    max_read_clocks = 0;
    ru_nd_bus_t b = {NULL, bus_xfer, bus_now, bus_wait};
    ru_nd_attach(&dev, &b);
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_init(&dev));
}

/* ---- transactions ---- */

static void test_hdr_and_clocks(void)
{
    uint8_t h[RU_ND_HDR_MAX], v[4];
    uint32_t wr, rd;
    ru_nd_xfer_t x = {0};
    x.cmd = RU_ND_CMD_WREN;
    TEST_ASSERT_EQUAL_UINT32(1u, ru_nd_hdr(&x, h));
    TEST_ASSERT_EQUAL_HEX8(0x06u, h[0]);
    ru_nd_clocks(&x, &wr, &rd);
    TEST_ASSERT_EQUAL_UINT32(8u, wr);
    TEST_ASSERT_EQUAL_UINT32(0u, rd);
    /* 0Bh: command, address MSB first, one dummy byte */
    x.cmd = RU_ND_CMD_FAST_READ;
    x.addr_bytes = 3u;
    x.addr = 0x123456u;
    x.dummy = 1u;
    x.in = v;
    x.n_in = 4u;
    const uint8_t want[5] = {0x0Bu, 0x12u, 0x34u, 0x56u, 0xFFu};
    TEST_ASSERT_EQUAL_UINT32(5u, ru_nd_hdr(&x, h));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(want, h, 5);
    ru_nd_clocks(&x, &wr, &rd);
    TEST_ASSERT_EQUAL_UINT32(40u, wr);
    TEST_ASSERT_EQUAL_UINT32(32u, rd);
    TEST_ASSERT_TRUE(ru_nd_xfer_ok(&x));
    /* a page program: 4 header bytes + 256 data bytes in one transaction */
    static uint8_t page[RU_ND_PAGE];
    ru_nd_xfer_t p = {0};
    p.cmd = RU_ND_CMD_PP;
    p.addr_bytes = 3u;
    p.out = page;
    p.n_out = RU_ND_PAGE;
    TEST_ASSERT_TRUE(ru_nd_xfer_ok(&p));
    TEST_ASSERT_EQUAL_UINT32(RU_ND_PAGE, RU_ND_MAX_OUT);
    ru_nd_clocks(&p, &wr, &rd);
    TEST_ASSERT_EQUAL_UINT32(8u * 260u, wr);
    TEST_ASSERT_EQUAL_UINT32(0u, rd);
}

static void test_xfer_rejects(void)
{
    static uint8_t b[RU_ND_MAX_IN + 1u];
    ru_nd_xfer_t x = {0};
    x.cmd = 0x03u;
    TEST_ASSERT_TRUE(ru_nd_xfer_ok(&x));
    x.out = b;
    x.n_out = 1u;
    x.in = b;
    x.n_in = 1u;
    TEST_ASSERT_FALSE(ru_nd_xfer_ok(&x)); /* in and out */
    x.n_out = 0u;
    x.dummy = 2u;
    TEST_ASSERT_FALSE(ru_nd_xfer_ok(&x)); /* more than one dummy byte */
    x.dummy = 0u;
    x.addr_bytes = 2u;
    TEST_ASSERT_FALSE(ru_nd_xfer_ok(&x));
    x.addr_bytes = 3u;
    x.n_in = RU_ND_MAX_IN;
    TEST_ASSERT_TRUE(ru_nd_xfer_ok(&x));
    x.n_in = RU_ND_MAX_IN + 1u;
    TEST_ASSERT_FALSE(ru_nd_xfer_ok(&x)); /* too many read bytes */
    x.n_in = 0u;
    x.in = NULL;
    x.out = b;
    x.n_out = RU_ND_MAX_OUT + 1u;
    TEST_ASSERT_FALSE(ru_nd_xfer_ok(&x)); /* header + out beyond the write limit */
    x.n_out = 4u;
    x.out = NULL;
    TEST_ASSERT_FALSE(ru_nd_xfer_ok(&x)); /* no buffer */
    x.n_out = 0u;
    x.n_in = 4u;
    TEST_ASSERT_FALSE(ru_nd_xfer_ok(&x));
}

/* ---- ID table, status ---- */

static void test_id_table(void)
{
    const uint8_t w128[3] = {0xEFu, 0x40u, 0x18u}, w256[3] = {0xEFu, 0x40u, 0x19u}, ff[3] = {0xFFu, 0xFFu, 0xFFu},
                  zero[3] = {0}, other[3] = {0x9Du, 0x60u, 0x17u}, bad[3] = {0xEFu, 0x40u, 0x08u},
                  garbage[3] = {0x88u, 0x88u, 0x88u};
    ru_nd_chip_t c = ru_nd_id_lookup(w128);
    TEST_ASSERT_TRUE(c.valid);
    TEST_ASSERT_TRUE(c.known);
    TEST_ASSERT_EQUAL_STRING("W25Qxx", c.name);
    TEST_ASSERT_EQUAL_UINT32(16u << 20, c.size);
    c = ru_nd_id_lookup(w256);
    TEST_ASSERT_EQUAL_UINT32(16u << 20, c.size); /* 3-byte addresses */
    TEST_ASSERT_EQUAL_UINT32(32u << 20, c.full_size);
    TEST_ASSERT_FALSE(ru_nd_id_lookup(ff).valid);
    TEST_ASSERT_FALSE(ru_nd_id_lookup(zero).valid);
    TEST_ASSERT_FALSE(ru_nd_id_lookup(bad).valid);
    TEST_ASSERT_FALSE(ru_nd_id_lookup(garbage).valid);
    c = ru_nd_id_lookup(other);
    TEST_ASSERT_TRUE(c.valid);
    TEST_ASSERT_FALSE(c.known);
    TEST_ASSERT_EQUAL_UINT32(8u << 20, c.size);
    TEST_ASSERT_EQUAL_STRING("unknown", c.name);
}

static void test_status_describe(void)
{
    char b[160];
    ru_nd_status_describe(0x03u, 0x02u, 0x60u, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("SR1 03h SR2 02h SR3 60h (BUSY 1 WEL 1 protect 00h SRP 00 CMP 0 SUS 0 WPS 0 DRV 3)", b);
    ru_nd_status_describe(0x9Cu, 0x41u, 0x04u, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("SR1 9Ch SR2 41h SR3 04h (BUSY 0 WEL 0 protect 07h SRP 11 CMP 1 SUS 0 WPS 1 DRV 0)", b);
}

/* ---- driver against the model ---- */

static void test_init(void)
{
    dev_up();
    TEST_ASSERT_TRUE(dev.ready);
    TEST_ASSERT_EQUAL_HEX8(0xEFu, dev.id[0]);
    TEST_ASSERT_EQUAL_HEX8(0x40u, dev.id[1]);
    TEST_ASSERT_EQUAL_UINT32(16u << 20, dev.size);
    TEST_ASSERT_EQUAL_UINT(0u, refused);
    /* nothing but reset, release power-down and the ID: no status register is ever written */
    TEST_ASSERT_EQUAL_UINT(0u, chip.write_cmds);
    TEST_ASSERT_EQUAL_UINT(0u, chip.sr_writes);
    const uint8_t want[4] = {RU_ND_CMD_RESET_EN, RU_ND_CMD_RESET, RU_ND_CMD_RELEASE_PD, RU_ND_CMD_RDID};
    TEST_ASSERT_EQUAL_UINT(4u, chip.n_cmd);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(want, chip.cmd_log, 4);
    TEST_ASSERT_EQUAL_UINT(1u, chip.resets);
}

static void test_read_chunk_bounded_by_clocks(void)
{
    dev_up();
    ru_nd_xfer_t t;
    ru_nd_read_xfer(&dev, &t);
    TEST_ASSERT_EQUAL_HEX8(RU_ND_CMD_FAST_READ, t.cmd);
    TEST_ASSERT_EQUAL_UINT8(3u, t.addr_bytes);
    TEST_ASSERT_EQUAL_UINT8(1u, t.dummy);
    /* 0Bh: 40 header clocks, 8 per byte */
    TEST_ASSERT_EQUAL_UINT32(RU_ND_MAX_IN, ru_nd_read_chunk(&t, 0u));
    TEST_ASSERT_EQUAL_UINT32(7u, ru_nd_read_chunk(&t, 100u));
    TEST_ASSERT_EQUAL_UINT32(0u, ru_nd_read_chunk(&t, 5u));  /* not even the header fits */
    TEST_ASSERT_EQUAL_UINT32(0u, ru_nd_read_chunk(&t, 47u)); /* header, but no data byte */
    TEST_ASSERT_EQUAL_UINT32(1u, ru_nd_read_chunk(&t, 48u));
    TEST_ASSERT_EQUAL_UINT32(RU_ND_MAX_IN, ru_nd_read_chunk(&t, 100000u));
    uint8_t w[1000], r[1000];
    for (unsigned i = 0; i < sizeof w; i++)
        w[i] = (uint8_t)(i * 13u + 5u);
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_program(&dev, 0x3000u, w, sizeof w));
    /* no limit: one transaction */
    unsigned x0 = chip.xfers;
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read(&dev, 0x3000u, r, sizeof r));
    TEST_ASSERT_EQUAL_UINT(x0 + 1u, chip.xfers);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(w, r, sizeof w);
    /* the interrupt-off budget of the port: chunks of 7 bytes */
    dev.read_clocks_max = 100u;
    max_read_clocks = 0;
    memset(r, 0, sizeof r);
    x0 = chip.xfers;
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read(&dev, 0x3000u, r, sizeof r));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(w, r, sizeof w);
    TEST_ASSERT_EQUAL_UINT(x0 + (sizeof r + 6u) / 7u, chip.xfers);
    TEST_ASSERT_TRUE(max_read_clocks <= 100u);
    TEST_ASSERT_EQUAL_UINT32(96u, max_read_clocks);
    /* a read longer than one transaction carries */
    static uint8_t big[3000], bigr[3000];
    for (unsigned i = 0; i < sizeof big; i++)
        big[i] = (uint8_t)(i * 7u + 1u);
    dev.read_clocks_max = 0u;
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_program(&dev, 0x8000u, big, sizeof big));
    x0 = chip.xfers;
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read(&dev, 0x8000u, bigr, sizeof bigr));
    TEST_ASSERT_EQUAL_UINT(x0 + 3u, chip.xfers);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(big, bigr, sizeof big);
}

static void test_recover(void)
{
    /* from a busy operation with WEL set: the reset clears both */
    dev_up();
    chip.wel = true;
    chip.busy_until = chip.now + 1000000u;
    chip.n_cmd = 0u;
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_recover(&dev));
    TEST_ASSERT_FALSE(chip.wel);
    TEST_ASSERT_FALSE(chip_busy());
    const uint8_t want[3] = {RU_ND_CMD_RESET_EN, RU_ND_CMD_RESET, RU_ND_CMD_RELEASE_PD};
    TEST_ASSERT_EQUAL_UINT(3u, chip.n_cmd);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(want, chip.cmd_log, 3);
    uint8_t id[3];
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read_id(&dev, id));
    TEST_ASSERT_EQUAL_HEX8(0x40u, id[1]);
}

/* A whole page goes out in one transaction: one programming cycle per page (a split program would cost one tPP per
 * part). */
static void test_page_program_one_transaction(void)
{
    dev_up();
    static uint8_t w[4096], r[4096];
    for (unsigned i = 0; i < sizeof w; i++)
        w[i] = (uint8_t)(i * 31u + 7u);
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_program(&dev, 0x3000u, w, sizeof w));
    TEST_ASSERT_EQUAL_UINT(16u, chip.programs);
    for (unsigned p = 0; p < 16u; p++)
        TEST_ASSERT_EQUAL_UINT_MESSAGE(1u, chip.prog_per_page[p], "programming cycles per page");
    TEST_ASSERT_EQUAL_UINT(RU_ND_PAGE, chip.max_prog_bytes);
    TEST_ASSERT_EQUAL_UINT(0u, chip.wraps);
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read(&dev, 0x3000u, r, sizeof r));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(w, r, sizeof w);
    TEST_ASSERT_EQUAL_UINT(0u, refused);
}

static void test_program_read_erase(void)
{
    dev_up();
    uint8_t w[700], r[700];
    for (unsigned i = 0; i < sizeof w; i++)
        w[i] = (uint8_t)(i ^ 0x5Au);
    /* starts 16 bytes before a page end, covers two page ends: 16 + 256 + 256 + 172 */
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_program(&dev, 0x10F0u, w, sizeof w));
    TEST_ASSERT_EQUAL_UINT(4u, chip.programs);
    TEST_ASSERT_EQUAL_UINT(0u, chip.wraps);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(w, chip.mem + 0x10F0u, sizeof w);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, chip.mem[0x10EFu]);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, chip.mem[0x10F0u + sizeof w]);
    memset(r, 0, sizeof r);
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read(&dev, 0x10F0u, r, sizeof r));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(w, r, sizeof w);
    TEST_ASSERT_EQUAL_UINT(0u, chip.ignored_busy); /* nothing sent while BUSY */
    TEST_ASSERT_TRUE(dev.polls > 0u);
    TEST_ASSERT_TRUE(dev.max_prog_us >= 700u);
    /* the last byte of the chip, then refused past the end */
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read(&dev, (16u << 20) - 1u, r, 1u));
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_RANGE, ru_nd_read(&dev, (16u << 20) - 1u, r, 2u));
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_RANGE, ru_nd_program(&dev, 16u << 20, w, 1u));
    /* erase */
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_program(&dev, 0x2000u, w, 4u));
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_erase_sector(&dev, 0x1000u));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, chip.mem[0x10F0u]);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, chip.mem[0x10F0u + sizeof w - 1u]);
    TEST_ASSERT_EQUAL_HEX8(w[0], chip.mem[0x2000u]);
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_RANGE, ru_nd_erase_sector(&dev, 0x1001u));
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_RANGE, ru_nd_erase_block64(&dev, 0x1000u));
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_erase_block64(&dev, 0u));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, chip.mem[0x2000u]);
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_program(&dev, 0x20000u, w, 4u));
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_erase_chip(&dev));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, chip.mem[0x20000u]);
    TEST_ASSERT_EQUAL_UINT(0u, refused);
    TEST_ASSERT_TRUE(chip.write_cmds > 0u);
    TEST_ASSERT_EQUAL_UINT(0u, chip.sr_writes); /* programs and erases never touch a status register */
}

static void test_busy_timeout(void)
{
    dev_up();
    chip.hang_ops = true;
    const uint8_t w[4] = {1, 2, 3, 4};
    uint64_t t0 = chip.now;
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_TIMEOUT, ru_nd_program(&dev, 0u, w, sizeof w));
    TEST_ASSERT_TRUE(chip.now - t0 >= RU_ND_TMO_PP_US);
    TEST_ASSERT_TRUE(chip.now - t0 < RU_ND_TMO_PP_US + 1000u);
    TEST_ASSERT_TRUE(dev.last_wait_us > RU_ND_TMO_PP_US);
    t0 = chip.now;
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_TIMEOUT, ru_nd_wait_ready(&dev, 5000u));
    TEST_ASSERT_TRUE(chip.now - t0 >= 5000u);
    /* still busy: WREN is ignored while busy -> RU_ND_ERR_BUSY before anything is sent */
    unsigned erases = chip.erases;
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_BUSY, ru_nd_erase_sector(&dev, 0u));
    TEST_ASSERT_EQUAL_UINT(erases, chip.erases);
    chip.hang_ops = false;
    chip.stuck_busy = false;
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_erase_sector(&dev, 0u));
}

static void test_wel_fault(void)
{
    dev_up();
    chip.ignore_wren = true;
    const uint8_t w[4] = {0, 0, 0, 0};
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_WEL, ru_nd_program(&dev, 0x100u, w, sizeof w));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, chip.mem[0x100u]);
    TEST_ASSERT_EQUAL_UINT(0u, chip.programs);
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_WEL, ru_nd_erase_block64(&dev, 0u));
    TEST_ASSERT_EQUAL_UINT(0u, chip.erases);
}

static bool no_chip_xfer(void *ctx, const ru_nd_xfer_t *x)
{
    (void)ctx;
    if (x->n_in)
        memset(x->in, 0xFF, x->n_in); /* released line with pull-up */
    return true;
}

static void test_no_chip(void)
{
    chip_init();
    ru_nd_bus_t b = {NULL, no_chip_xfer, bus_now, bus_wait};
    ru_nd_attach(&dev, &b);
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_ID, ru_nd_init(&dev));
    TEST_ASSERT_FALSE(dev.ready);
    uint8_t r[1];
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_NONE, ru_nd_read(&dev, 0u, r, 1u));
}

/* A chip still in a mode of another firmware (no power cycle after an update) answers the 1-bit ID with garbage:
 * "not found", and nothing that writes is ever sent (its data stays untouched). */
static void test_implausible_id_writes_nothing(void)
{
    chip_init();
    chip.foreign = true;
    memset(chip.mem, 0x5A, 0x10000u);
    ru_nd_bus_t b = {NULL, bus_xfer, bus_now, bus_wait};
    ru_nd_attach(&dev, &b);
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_ID, ru_nd_init(&dev));
    TEST_ASSERT_FALSE(dev.ready);
    TEST_ASSERT_EQUAL_HEX8(0x88u, dev.id[0]);
    TEST_ASSERT_EQUAL_UINT(0u, chip.write_cmds);
    /* the driver refuses every data command while not ready - still nothing written */
    const uint8_t w[4] = {0, 0, 0, 0};
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_NONE, ru_nd_program(&dev, 0u, w, sizeof w));
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_NONE, ru_nd_erase_sector(&dev, 0u));
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_NONE, ru_nd_erase_block64(&dev, 0u));
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_NONE, ru_nd_erase_chip(&dev));
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_NONE, ru_nd_erase_start(&dev, 0u, false));
    TEST_ASSERT_EQUAL_UINT(0u, chip.write_cmds);
    TEST_ASSERT_EQUAL_HEX8(0x5Au, chip.mem[0]);
    TEST_ASSERT_EQUAL_HEX8(0x5Au, chip.mem[0xFFFFu]);
    /* after a power cycle (the chip answers in 1-bit again) the same driver comes up */
    chip.foreign = false;
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_init(&dev));
    TEST_ASSERT_TRUE(dev.ready);
    TEST_ASSERT_EQUAL_UINT(0u, chip.write_cmds);
}

/* ---- pattern test ---- */

static unsigned progress_calls;
static void progress(void *ctx, const char *step, uint32_t done, uint32_t len)
{
    (void)ctx;
    (void)step;
    TEST_ASSERT_TRUE(done <= len);
    progress_calls++;
}

static void test_ptest_clean_and_faults(void)
{
    dev_up();
    ru_nd_ptest_cfg_t c = {0x30000u, 0x24000u, 7u, progress, NULL}; /* blocks and sectors mixed */
    ru_nd_ptest_result_t r;
    char d[160];
    memset(chip.mem + 0x30000u, 0x00, 0x24000u); /* the erase must bring it back */
    progress_calls = 0;
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_ptest_run(&dev, &c, &r));
    TEST_ASSERT_EQUAL_UINT32(0u, r.errors);
    TEST_ASSERT_EQUAL_UINT32(0u, r.blank_errors);
    TEST_ASSERT_TRUE(progress_calls > 4u);
    TEST_ASSERT_TRUE(r.us_erase > 0u && r.us_prog > 0u && r.us_verify > 0u);
    TEST_ASSERT_EQUAL_HEX8(ru_nd_pattern(0x30000u + 77u, 7u), chip.mem[0x30000u + 77u]);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, chip.mem[0x30000u + 0x24000u]);
    TEST_ASSERT_EQUAL_UINT(0u, chip.wraps);
    ru_nd_ptest_describe(&r, d, sizeof d);
    TEST_ASSERT_EQUAL_STRING("0 errors", d);
    /* 1 x 64 KB + 4 x 4 KB at 30000h..53FFFh: blocks at 30000h/40000h, then 50000h..53FFFh as sectors */
    TEST_ASSERT_EQUAL_UINT(2u + 4u, chip.erases);

    /* a flipped bit on read */
    chip.flip = true;
    chip.flip_addr = 0x31234u;
    chip.flip_mask = 0x10u;
    c.seed = 8u;
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_ptest_run(&dev, &c, &r));
    TEST_ASSERT_EQUAL_UINT32(1u, r.errors);
    TEST_ASSERT_EQUAL_UINT32(1u, r.blank_errors); /* FFh ^ 10h after the erase */
    TEST_ASSERT_EQUAL_UINT32(0x31234u, r.first_addr);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, r.want);
    TEST_ASSERT_EQUAL_HEX8(0xEFu, r.got);
    ru_nd_ptest_describe(&r, d, sizeof d);
    TEST_ASSERT_EQUAL_STRING("1 errors (+1 not blank), first at 031234h (want FFh, got EFh)", d);
    chip.flip = false;

    /* a cell that does not erase */
    chip.stuck0 = true;
    chip.stuck0_addr = 0x52001u;
    c.seed = 9u;
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_ptest_run(&dev, &c, &r));
    TEST_ASSERT_EQUAL_UINT32(1u, r.blank_errors);
    TEST_ASSERT_EQUAL_UINT32(ru_nd_pattern(0x52001u, 9u) == 0u ? 0u : 1u, r.errors);
    TEST_ASSERT_EQUAL_UINT32(0x52001u, r.first_addr);
    chip.stuck0 = false;

    /* BUSY never clears: the step and address of the failure */
    chip.hang_ops = true;
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_TIMEOUT, ru_nd_ptest_run(&dev, &c, &r));
    TEST_ASSERT_EQUAL_STRING("erase", r.failed_step);
    ru_nd_ptest_describe(&r, d, sizeof d);
    TEST_ASSERT_EQUAL_STRING("erase at 030000h: BUSY timeout", d);
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_BUSY, ru_nd_ptest_run(&dev, &c, &r));
    chip.hang_ops = false;
    chip.stuck_busy = false;

    /* range */
    c.addr = 0x1000u;
    c.len = 0x800u;
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_RANGE, ru_nd_ptest_run(&dev, &c, &r));
    c.len = 16u << 20;
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_RANGE, ru_nd_ptest_run(&dev, &c, &r));
    TEST_ASSERT_EQUAL_UINT(0u, chip.sr_writes);
}

static void test_pattern_and_kbps(void)
{
    /* differs between neighbours and between seeds */
    unsigned same = 0;
    for (uint32_t a = 0; a < 4096u; a++)
        same += ru_nd_pattern(a, 1u) == ru_nd_pattern(a, 2u);
    TEST_ASSERT_TRUE(same < 64u);
    TEST_ASSERT_TRUE(ru_nd_pattern(0x10000u, 1u) != ru_nd_pattern(0x0u, 1u) ||
                     ru_nd_pattern(0x10001u, 1u) != ru_nd_pattern(0x1u, 1u));
    TEST_ASSERT_EQUAL_UINT32(1000u, ru_nd_kbps(1024000u, 1000000u));
    TEST_ASSERT_EQUAL_UINT32(0u, ru_nd_kbps(1u, 0u));
    TEST_ASSERT_EQUAL_UINT32(16000u, ru_nd_kbps(16u << 20, 1024000u));
}

/* ---- the NOR port over the driver (nor_port.h) ---- */

static void test_port_bind_rules_and_stats(void)
{
    ru_nd_nor_t p;
    chip_init();
    ru_nd_bus_t b = {NULL, bus_xfer, bus_now, bus_wait};
    ru_nd_attach(&dev, &b);
    TEST_ASSERT_NULL(ru_nd_nor_bind(&p, &dev));         /* not initialised */
    TEST_ASSERT_NULL(ru_nd_nor_bind(&p, NULL));
    dev_up();
    ru_nor_t *n = ru_nd_nor_bind(&p, &dev);
    TEST_ASSERT_NOT_NULL(n);
    TEST_ASSERT_EQUAL_UINT32(16u << 20, n->size);
    uint8_t w[600], r[600];
    for (unsigned i = 0; i < sizeof w; i++)
        w[i] = (uint8_t)(i * 7u + 3u);
    /* erase 4 KB, a program across two page ends (split, no wrap), read back */
    memset(chip.mem + 0x3000u, 0x00, 0x1001u);          /* one byte of the next sector too: stays */
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_erase(n, 0x3000u));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, chip.mem[0x3000u]);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, chip.mem[0x3FFFu]);
    TEST_ASSERT_EQUAL_HEX8(0x00u, chip.mem[0x4000u]);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_prog(n, 0x30F0u, w, sizeof w));
    TEST_ASSERT_EQUAL_UINT(0u, chip.wraps);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_read(n, 0x30F0u, r, sizeof r));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(w, r, sizeof w);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_sync(n));
    TEST_ASSERT_EQUAL_UINT32(1u, p.st.erases);
    TEST_ASSERT_EQUAL_UINT32(1u, p.st.progs);
    TEST_ASSERT_EQUAL_UINT32(1u, p.st.reads);
    TEST_ASSERT_EQUAL_UINT32(1u, p.st.syncs);
    TEST_ASSERT_EQUAL_UINT64(sizeof w, p.st.prog_bytes);
    TEST_ASSERT_EQUAL_UINT64(sizeof r, p.st.read_bytes);
    TEST_ASSERT_TRUE(p.st.erase_us >= 45000u);           /* the model's sector erase */
    TEST_ASSERT_TRUE(p.st.prog_us >= 3u * 700u);         /* three pages */
    TEST_ASSERT_EQUAL_UINT32(0u, p.errors);
    /* rules: nothing is sent */
    unsigned x0 = chip.xfers;
    TEST_ASSERT_EQUAL_INT(RU_NOR_EINVAL, ru_nor_erase(n, 0x3100u));
    TEST_ASSERT_EQUAL_INT(RU_NOR_EINVAL, ru_nor_erase(n, 16u << 20));
    TEST_ASSERT_EQUAL_INT(RU_NOR_EINVAL, ru_nor_read(n, (16u << 20) - 1u, r, 2u));
    TEST_ASSERT_EQUAL_INT(RU_NOR_EINVAL, ru_nor_read(n, 0xFFFFFFFFu, r, 2u));
    TEST_ASSERT_EQUAL_INT(RU_NOR_EINVAL, ru_nor_prog(n, (16u << 20) - 4u, w, 8u));
    TEST_ASSERT_EQUAL_UINT(x0, chip.xfers);
    TEST_ASSERT_EQUAL_UINT32(5u, p.errors);
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_RANGE, p.last_rc);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_read(n, (16u << 20) - 1u, r, 1u));
    ru_nd_nor_reset_stats(&p);
    TEST_ASSERT_EQUAL_UINT32(0u, p.errors);
    TEST_ASSERT_EQUAL_UINT32(0u, p.st.reads);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nd_nor_err(RU_ND_OK));
    TEST_ASSERT_EQUAL_INT(RU_NOR_EINVAL, ru_nd_nor_err(RU_ND_ERR_RANGE));
    TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nd_nor_err(RU_ND_ERR_WEL));
}

static void test_port_chip_errors_are_eio(void)
{
    ru_nd_nor_t p;
    dev_up();
    ru_nor_t *n = ru_nd_nor_bind(&p, &dev);
    TEST_ASSERT_NOT_NULL(n);
    const uint8_t w[4] = {1, 2, 3, 4};
    /* BUSY never clears: time limit, then the chip ignores WREN while busy */
    chip.hang_ops = true;
    uint64_t t0 = chip.now;
    TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_erase(n, 0x8000u));
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_TIMEOUT, p.last_rc);
    TEST_ASSERT_TRUE(chip.now - t0 >= RU_ND_TMO_SE_US);
    TEST_ASSERT_TRUE(chip.now - t0 < RU_ND_TMO_SE_US + 1000u);
    TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_sync(n));
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_TIMEOUT, p.last_rc);
    TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_prog(n, 0x9000u, w, sizeof w));
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_TIMEOUT, p.last_rc);   /* the wait for BUSY in front of the program */
    TEST_ASSERT_EQUAL_UINT32(3u, p.errors);
    /* no read of a chip that is still busy - it would come back as garbage with RU_NOR_OK */
    uint8_t rb[4];
    t0 = chip.now;
    TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_read(n, 0x8000u, rb, sizeof rb));
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_TIMEOUT, p.last_rc);
    TEST_ASSERT_TRUE(chip.now - t0 >= RU_ND_TMO_SE_US);
    TEST_ASSERT_EQUAL_INT(1, p.busy_suspect);
    chip.hang_ops = false;
    chip.stuck_busy = false;
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_read(n, 0x8000u, rb, sizeof rb));
    TEST_ASSERT_EQUAL_INT(0, p.busy_suspect);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_sync(n));
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_prog(n, 0x9000u, w, sizeof w));
    /* WEL does not latch */
    chip.ignore_wren = true;
    TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_prog(n, 0x9100u, w, sizeof w));
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_WEL, p.last_rc);
    chip.ignore_wren = false;
    /* the driver is initialised again and fails: the binding follows it */
    ru_nd_bus_t nb = {NULL, no_chip_xfer, bus_now, bus_wait};
    ru_nd_attach(&dev, &nb);
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_ID, ru_nd_init(&dev));
    uint8_t r[4];
    TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_read(n, 0u, r, sizeof r));
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_NONE, p.last_rc);
    TEST_ASSERT_EQUAL_INT(RU_NOR_EIO, ru_nor_sync(n));
}

/* The flash LED through the port - every read a READ, every program/erase/sync a WRITE access;
 * after the calls the LED is off (safe) */
static unsigned led_n[RU_LED_STATES];
static ru_led_state_t led_last;

static void led_hook(void *ctx, ru_led_state_t s)
{
    (void)ctx;
    led_n[s]++;
    led_last = s;
}

static void test_port_led(void)
{
    ru_nd_nor_t p;
    dev_up();
    ru_nor_t *n = ru_nd_nor_bind(&p, &dev);
    TEST_ASSERT_NOT_NULL(n);
    memset(led_n, 0, sizeof led_n);
    ru_led_reset();
    ru_led_bind(led_hook, NULL);
    uint8_t r[8];
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_read(n, 0u, r, sizeof r));
    TEST_ASSERT_EQUAL_UINT(1u, led_n[RU_LED_READ]);
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, led_last);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_erase(n, 0x10000u));
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_prog(n, 0x10000u, r, sizeof r));
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_sync(n));
    TEST_ASSERT_EQUAL_UINT(3u, led_n[RU_LED_WRITE]);
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, led_last);
    /* a range error sends nothing and shows nothing */
    TEST_ASSERT_EQUAL_INT(RU_NOR_EINVAL, ru_nor_erase(n, 0x10001u));
    TEST_ASSERT_EQUAL_UINT(3u, led_n[RU_LED_WRITE]);
    TEST_ASSERT_EQUAL_INT(RU_LED_OFF, ru_led_state());
    ru_led_bind(NULL, NULL);
}

/* Asynchronous erase through the port - erase_start returns at once, busy() polls, the next access after
 * a started erase waits for BUSY clear (never reads a busy chip) */
static void test_port_erase_start_and_busy(void)
{
    ru_nd_nor_t p;
    dev_up();
    ru_nor_t *n = ru_nd_nor_bind(&p, &dev);
    TEST_ASSERT_NOT_NULL(n);
    const uint8_t w[4] = {1, 2, 3, 4};
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_prog(n, 0x5000u, w, sizeof w));
    TEST_ASSERT_EQUAL_INT(0, ru_nor_busy(n));
    uint64_t t0 = chip.now;
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_erase_start(n, 0x5000u, RU_NOR_BLOCK));
    TEST_ASSERT_TRUE(chip.now - t0 < 100u);              /* no wait */
    TEST_ASSERT_EQUAL_INT(1, ru_nor_busy(n));
    unsigned polls = 0;
    while (ru_nor_busy(n) == 1 && polls < 1000u) {
        chip.now += 1000u;
        polls++;
    }
    TEST_ASSERT_TRUE(polls >= 43u && polls <= 46u);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, chip.mem[0x5000u]);
    TEST_ASSERT_EQUAL_UINT32(1u, p.st.erases);
    /* an access right after a start waits for the erase (busy_suspect), it never reads garbage */
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_prog(n, 0x6000u, w, sizeof w));
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_erase_start(n, 0x6000u, RU_NOR_BLOCK));
    uint8_t r[4];
    t0 = chip.now;
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_read(n, 0x6000u, r, sizeof r));
    TEST_ASSERT_TRUE(chip.now - t0 >= 40000u);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, r[0]);
    /* 64 KB block, and a second start while busy waits for the first */
    memset(chip.mem + 0x20000u, 0x00, 0x10000u);
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_erase_start(n, 0x20000u, RU_NOR_BLOCK64));
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_erase_start(n, 0x7000u, RU_NOR_BLOCK));
    TEST_ASSERT_EQUAL_INT(RU_NOR_OK, ru_nor_sync(n));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, chip.mem[0x2FFFFu]);
    TEST_ASSERT_EQUAL_UINT(0u, chip.ignored_busy);
    TEST_ASSERT_EQUAL_UINT32(0u, p.errors);
    /* rules: size and alignment, nothing sent */
    unsigned x0 = chip.xfers;
    TEST_ASSERT_EQUAL_INT(RU_NOR_EINVAL, ru_nor_erase_start(n, 0x1000u, RU_NOR_BLOCK64));
    TEST_ASSERT_EQUAL_INT(RU_NOR_EINVAL, ru_nor_erase_start(n, 0x1100u, RU_NOR_BLOCK));
    TEST_ASSERT_EQUAL_INT(RU_NOR_EINVAL, ru_nor_erase_start(n, 0x1000u, 512u));
    TEST_ASSERT_EQUAL_INT(RU_NOR_EINVAL, ru_nor_erase_start(n, 16u << 20, RU_NOR_BLOCK));
    TEST_ASSERT_EQUAL_UINT(x0, chip.xfers);
}

static void test_sfdp_read(void)
{
    uint8_t b[RU_ND_SFDP_SIZE];
    dev_up();
    memset(b, 0, sizeof b);
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read_sfdp(&dev, 0u, b, 8u));
    TEST_ASSERT_EQUAL_HEX8(0x53u, b[0]);
    TEST_ASSERT_EQUAL_HEX8(0x46u, b[1]);
    TEST_ASSERT_EQUAL_HEX8(0x44u, b[2]);
    TEST_ASSERT_EQUAL_HEX8(0x50u, b[3]);
    /* the whole area, and an unaligned part must agree */
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read_sfdp(&dev, 0u, b, sizeof b));
    uint8_t c[40];
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read_sfdp(&dev, 13u, c, sizeof c));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(b + 13, c, sizeof c);
    TEST_ASSERT_EQUAL_HEX8((uint8_t)(100u * 3u + 1u), b[100]);
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_RANGE, ru_nd_read_sfdp(&dev, RU_ND_SFDP_SIZE - 1u, c, 2u));
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_RANGE, ru_nd_read_sfdp(&dev, RU_ND_SFDP_SIZE, c, 1u));
    TEST_ASSERT_EQUAL_UINT(0u, refused);
    /* a chip without SFDP answers with all-ones (the model leaves the line high) */
    dev_up();
    chip.no_sfdp = true;
    memset(b, 0, sizeof b);
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read_sfdp(&dev, 0u, b, sizeof b));
    for (unsigned i = 0; i < sizeof b; i++)
        TEST_ASSERT_EQUAL_HEX8(0xFFu, b[i]);
    /* an interrupt-off budget without room for one data byte: refused, nothing sent (never over the budget) */
    dev_up();
    dev.read_clocks_max = 47u;
    unsigned x0 = chip.xfers;
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_BUS, ru_nd_read_sfdp(&dev, 0u, b, 8u));
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_BUS, ru_nd_read(&dev, 0u, b, 3u));
    TEST_ASSERT_EQUAL_UINT(x0, chip.xfers);
    /* the smallest budget that fits: one byte per transaction */
    dev.read_clocks_max = 48u;
    max_read_clocks = 0;
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read_sfdp(&dev, 0u, b, 8u));
    TEST_ASSERT_EQUAL_HEX8(0x53u, b[0]);
    TEST_ASSERT_EQUAL_HEX8(0x50u, b[3]);
    TEST_ASSERT_EQUAL_UINT(x0 + 8u, chip.xfers);
    TEST_ASSERT_EQUAL_UINT32(48u, max_read_clocks);
}

static void test_erase_start_and_busy(void)
{
    {
        dev_up();
        const uint8_t w[4] = {1, 2, 3, 4};
        TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_program(&dev, 0x5000u, w, sizeof w));
        TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_program(&dev, 0x6000u, w, sizeof w));
        bool busy = false;
        TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_busy(&dev, &busy));
        TEST_ASSERT_FALSE(busy);
        const uint64_t t0 = chip.now;
        TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_erase_start(&dev, 0x5000u, false));
        TEST_ASSERT_TRUE(chip.now - t0 < 100u); /* returned without waiting */
        TEST_ASSERT_EQUAL_UINT(1u, chip.erases);
        TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_busy(&dev, &busy));
        TEST_ASSERT_TRUE(busy);
        /* a second start while busy: refused by the WEL check, nothing sent to the chip as an erase */
        TEST_ASSERT_EQUAL_INT(RU_ND_ERR_BUSY, ru_nd_erase_start(&dev, 0x6000u, false));
        TEST_ASSERT_EQUAL_UINT(1u, chip.erases);
        TEST_ASSERT_EQUAL_HEX8(1u, chip.mem[0x6000u]);
        unsigned polls = 0;
        while (busy && polls < 100000u) {
            chip.now += 1000u; /* the caller does other work between the polls */
            TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_busy(&dev, &busy));
            polls++;
        }
        TEST_ASSERT_FALSE(busy);
        TEST_ASSERT_TRUE(polls >= 44u && polls <= 46u); /* 45 ms in 1 ms steps */
        TEST_ASSERT_EQUAL_HEX8(0xFFu, chip.mem[0x5000u]);
        /* 64 KB block */
        TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_erase_start(&dev, 0u, true));
        TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_wait_ready(&dev, RU_ND_TMO_BE64_US));
        TEST_ASSERT_EQUAL_HEX8(0xFFu, chip.mem[0x6000u]);
        TEST_ASSERT_EQUAL_UINT(2u, chip.erases);
        TEST_ASSERT_EQUAL_UINT(1u, chip.ignored_busy); /* only the refused WREN of the second start */
        TEST_ASSERT_EQUAL_UINT(0u, refused);
    }
    dev_up();
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_RANGE, ru_nd_erase_start(&dev, 0x1001u, false));
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_RANGE, ru_nd_erase_start(&dev, 0x1000u, true));
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_RANGE, ru_nd_erase_start(&dev, 16u << 20, false));
    TEST_ASSERT_EQUAL_UINT(0u, chip.erases);
    ru_nd_dev_t none;
    ru_nd_bus_t b = {NULL, bus_xfer, bus_now, bus_wait};
    ru_nd_attach(&none, &b);
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_NONE, ru_nd_erase_start(&none, 0u, false));
}

static void test_reprogram_page_one_to_zero(void)
{
    {
        dev_up();
        uint8_t page[16], r[16];
        memset(page, 0xFF, sizeof page);
        page[0] = 0xA5u; /* a record header written once */
        TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_program(&dev, 0x3000u, page, sizeof page));
        /* second programming of the same page: only the "done" byte FFh -> 00h, others unchanged (FFh = no change) */
        static const uint8_t done = 0x00u;
        TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_program(&dev, 0x3000u + 15u, &done, 1u));
        TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read(&dev, 0x3000u, r, sizeof r));
        TEST_ASSERT_EQUAL_HEX8(0xA5u, r[0]);
        TEST_ASSERT_EQUAL_HEX8(0xFFu, r[14]);
        TEST_ASSERT_EQUAL_HEX8(0x00u, r[15]);
        /* AND semantics for 1 -> 0 only; a bit cannot go back up */
        static const uint8_t m1 = 0x0Fu, m2 = 0xF3u;
        TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_program(&dev, 0x3000u + 4u, &m1, 1u));
        TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_program(&dev, 0x3000u + 4u, &m2, 1u));
        TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read(&dev, 0x3000u + 4u, r, 1u));
        TEST_ASSERT_EQUAL_HEX8(0x03u, r[0]);
        TEST_ASSERT_EQUAL_UINT(0u, chip.wraps);
        TEST_ASSERT_EQUAL_UINT(0u, chip.ignored_busy);
        TEST_ASSERT_EQUAL_UINT(0u, chip.sr_writes);
    }
}

void run_nor_drv_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_hdr_and_clocks);
    RUN_TEST(test_xfer_rejects);
    RUN_TEST(test_id_table);
    RUN_TEST(test_status_describe);
    RUN_TEST(test_init);
    RUN_TEST(test_read_chunk_bounded_by_clocks);
    RUN_TEST(test_recover);
    RUN_TEST(test_page_program_one_transaction);
    RUN_TEST(test_program_read_erase);
    RUN_TEST(test_busy_timeout);
    RUN_TEST(test_wel_fault);
    RUN_TEST(test_no_chip);
    RUN_TEST(test_implausible_id_writes_nothing);
    RUN_TEST(test_sfdp_read);
    RUN_TEST(test_erase_start_and_busy);
    RUN_TEST(test_reprogram_page_one_to_zero);
    RUN_TEST(test_ptest_clean_and_faults);
    RUN_TEST(test_pattern_and_kbps);
    RUN_TEST(test_port_bind_rules_and_stats);
    RUN_TEST(test_port_chip_errors_are_eio);
    RUN_TEST(test_port_led);
    RUN_TEST(test_port_erase_start_and_busy);
}
