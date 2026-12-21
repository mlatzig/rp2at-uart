/* NOR driver core (rp2atu/nordrv/): transaction encoding, ID table, status decoding, and the driver logic plus
 * pattern test against a clock-level chip model of a W25Q128 (FV with QPI, JV without) with fault injection. */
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
 * Works on the encoded byte stream of one transaction like the chip on the bus: the segments are unpacked into
 * clocks (write nibbles, then read clocks), the chip decodes command/address/data in its current framing (SPI: IO0
 * per clock, QPI: nibbles), answers in the read clocks (SPI: IO1, other lines released = 1; quad: nibbles) and
 * executes write-type commands only if CS rises after exactly their clocks. */

#define MODEL_SIZE (16u << 20)
#define MAX_CLK 2048u

typedef struct {
    uint8_t *mem;
    bool fv;              /* QPI capable (38h) */
    bool reset_keeps_qpi; /* 66h/99h in QPI mode leaves the chip in QPI */
    bool qpi_m_in_dummy;  /* QPI EBh: M7-0 counted within the read-parameter dummy clocks (W25Q128FV, measured) */
    bool qpi;
    uint8_t sr1, sr2, sr3; /* sr1 without BUSY/WEL */
    bool wel, reset_en;
    unsigned qpi_dummy; /* read-parameter dummy clocks; power-on/reset value 2 (P5-4 = 00b, datasheet) */
    uint64_t now, busy_until;
    /* faults */
    bool stuck_busy, ignore_wren, no_wrsr2, no_sfdp;
    bool hang_ops; /* every program/erase/status write never ends (BUSY stays set) */
    bool flip;
    uint32_t flip_addr;
    uint8_t flip_mask;
    bool stuck0;
    uint32_t stuck0_addr; /* a byte that never erases */
    /* statistics / rule checks */
    unsigned sr2_writes, wraps, ignored_busy, hold_violations, bad_stream, programs, erases, resets, xfers;
} chip_t;

static chip_t chip;

static void chip_init(bool fv)
{
    static uint8_t *mem;
    if (!mem)
        mem = malloc(MODEL_SIZE);
    TEST_ASSERT_NOT_NULL(mem);
    memset(&chip, 0, sizeof chip);
    chip.mem = mem;
    memset(mem, 0xFF, MODEL_SIZE);
    chip.fv = fv;
    chip.qpi_m_in_dummy = true;
    chip.qpi_dummy = 2u;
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

static uint8_t clk_out[MAX_CLK];
static unsigned n_out, n_rd;

/* reads a byte from the write clocks at *pos in the given framing; false = not enough clocks */
static bool get_byte(unsigned *pos, unsigned lanes, uint8_t *v)
{
    unsigned c = lanes == 4u ? 2u : 8u;
    if (*pos + c > n_out)
        return false;
    uint8_t b = 0;
    for (unsigned i = 0; i < c; i++) {
        uint8_t nib = clk_out[*pos + i];
        if (lanes == 4u) {
            b = (uint8_t)(b << 4 | nib);
        } else {
            b = (uint8_t)(b << 1 | (nib & 1u));
            if ((chip.sr2 & RU_ND_SR2_QE) == 0u && (nib & 0xCu) != 0xCu)
                chip.hold_violations++; /* /WP or /HOLD low during a 1-bit clock */
        }
    }
    *pos += c;
    *v = b;
    return true;
}

static bool get_addr(unsigned *pos, unsigned lanes, uint32_t *a)
{
    uint8_t b[3];
    for (unsigned i = 0; i < 3u; i++)
        if (!get_byte(pos, lanes, &b[i]))
            return false;
    *a = (uint32_t)b[0] << 16 | (uint32_t)b[1] << 8 | b[2];
    return true;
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

static void drive(uint8_t *rd, unsigned start, unsigned lanes, src_fn f, uint32_t base)
{
    for (unsigned j = 0; j < n_rd; j++) {
        unsigned c = n_out + j;
        if (c < start)
            continue;
        unsigned k = c - start;
        uint8_t nib;
        if (lanes == 4u) {
            uint8_t b = f(base, k / 2u);
            nib = (uint8_t)((k & 1u) ? b & 0xFu : b >> 4);
        } else {
            uint8_t b = f(base, k / 8u);
            nib = (uint8_t)(0xDu | (((b >> (7u - k % 8u)) & 1u) << 1));
        }
        rd[j] = nib;
    }
}

static void start_op(uint64_t us)
{
    chip.busy_until = chip.now + us;
    chip.wel = false;
    if (chip.hang_ops)
        chip.stuck_busy = true;
}

static void do_program(uint32_t addr, unsigned pos, unsigned lanes)
{
    unsigned c = lanes == 4u ? 2u : 8u;
    if ((n_out - pos) % c != 0u || n_rd != 0u || n_out == pos)
        return; /* CS not at a byte boundary: ignored */
    if (!chip.wel)
        return;
    uint32_t page = addr & ~0xFFu & (MODEL_SIZE - 1u);
    unsigned off = addr & 0xFFu, i = 0;
    uint8_t v;
    while (get_byte(&pos, lanes, &v)) {
        if (off + i >= 256u)
            chip.wraps++;
        chip.mem[page + ((off + i) & 0xFFu)] &= v;
        i++;
    }
    chip.programs++;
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

static void chip_xfer(const uint8_t *tx, uint32_t ntx, uint8_t *rx, uint32_t nrx)
{
    uint8_t rd[256];
    chip.xfers++;
    chip.now += 1u;
    n_out = n_rd = 0;
    uint32_t p = 0;
    while (p < ntx) {
        if (p + 2u > ntx) {
            chip.bad_stream++;
            return;
        }
        unsigned w = tx[p] + 1u, r = tx[p + 1u];
        p += 2u;
        if ((w & 1u) || (r & 1u) || p + w / 2u > ntx || n_rd != 0u || n_out + w > MAX_CLK) {
            chip.bad_stream++;
            return;
        }
        for (unsigned i = 0; i < w; i++)
            clk_out[n_out++] = (uint8_t)((tx[p + i / 2u] >> ((i & 1u) ? 0u : 4u)) & 0xFu);
        p += w / 2u;
        n_rd = r;
        if (r && p != ntx) {
            chip.bad_stream++; /* a read must end the transaction */
            return;
        }
    }
    if (nrx != n_rd / 2u) {
        chip.bad_stream++;
        return;
    }
    memset(rd, 0xF, sizeof rd);
    const unsigned cl = chip.qpi ? 4u : 1u;
    unsigned pos = 0;
    uint8_t cmd;
    const bool was_reset_en = chip.reset_en;
    chip.reset_en = false;
    if (get_byte(&pos, cl, &cmd)) {
        const unsigned total = n_out + n_rd;
        const bool exact = total == pos;
        uint32_t addr = 0;
        uint8_t v, v2;
        const bool reads_status = cmd == RU_ND_CMD_RDSR1 || cmd == RU_ND_CMD_RDSR2 || cmd == RU_ND_CMD_RDSR3;
        if (chip_busy() && !reads_status && cmd != RU_ND_CMD_RESET_EN && cmd != RU_ND_CMD_RESET) {
            chip.ignored_busy++;
        } else {
            switch (cmd) {
            case RU_ND_CMD_RDID:
                id_bytes[0] = 0xEFu;
                id_bytes[1] = chip.qpi ? 0x60u : 0x40u;
                id_bytes[2] = 0x18u;
                drive(rd, pos, cl, src_id, 0u);
                break;
            case RU_ND_CMD_RDSR1:
            case RU_ND_CMD_RDSR2:
            case RU_ND_CMD_RDSR3:
                src_sr_val = cmd == RU_ND_CMD_RDSR1 ? sr1_now() : cmd == RU_ND_CMD_RDSR2 ? chip.sr2 : chip.sr3;
                drive(rd, pos, cl, src_sr, 0u);
                break;
            case RU_ND_CMD_WREN:
                if (exact && !chip.ignore_wren)
                    chip.wel = true;
                break;
            case 0x04u:
                if (exact)
                    chip.wel = false;
                break;
            case RU_ND_CMD_WRSR1:
                if (chip.wel && get_byte(&pos, cl, &v) && n_rd == 0u) {
                    bool two = get_byte(&pos, cl, &v2);
                    if (pos != n_out)
                        break;
                    chip.sr1 = v & 0xFCu;
                    if (two) {
                        chip.sr2 = v2 & 0x7Bu;
                        chip.sr2_writes++;
                    }
                    start_op(10000u);
                }
                break;
            case RU_ND_CMD_WRSR2:
                if (chip.no_wrsr2)
                    break;
                if (chip.wel && get_byte(&pos, cl, &v) && pos == n_out && n_rd == 0u) {
                    chip.sr2 = v & 0x7Bu;
                    chip.sr2_writes++;
                    start_op(10000u);
                }
                break;
            case RU_ND_CMD_WRSR3:
                if (chip.wel && get_byte(&pos, cl, &v) && pos == n_out && n_rd == 0u) {
                    chip.sr3 = v;
                    start_op(10000u);
                }
                break;
            case RU_ND_CMD_FAST_READ:
                if (!chip.qpi && get_addr(&pos, 1u, &addr))
                    drive(rd, pos + 8u, 1u, src_mem, addr);
                break;
            case RU_ND_CMD_SFDP:
                if (!chip.qpi && !chip.no_sfdp && get_addr(&pos, 1u, &addr))
                    drive(rd, pos + 8u, 1u, src_sfdp, addr);
                break;
            case RU_ND_CMD_QIO_READ:
                if (!chip.qpi && !(chip.sr2 & RU_ND_SR2_QE))
                    break;
                if (get_addr(&pos, 4u, &addr) && get_byte(&pos, 4u, &v)) {
                    unsigned dummy = chip.qpi ? chip.qpi_dummy - (chip.qpi_m_in_dummy ? 2u : 0u) : 4u;
                    drive(rd, pos + dummy, 4u, src_mem, addr);
                }
                break;
            case RU_ND_CMD_PP:
                if (get_addr(&pos, cl, &addr))
                    do_program(addr, pos, cl);
                break;
            case RU_ND_CMD_QPP:
                if (!chip.qpi && (chip.sr2 & RU_ND_SR2_QE) && get_addr(&pos, 1u, &addr))
                    do_program(addr, pos, 4u);
                break;
            case RU_ND_CMD_SE:
                if (get_addr(&pos, cl, &addr) && pos == total)
                    do_erase(addr, RU_ND_SECTOR, 45000u);
                break;
            case RU_ND_CMD_BE64:
                if (get_addr(&pos, cl, &addr) && pos == total)
                    do_erase(addr, RU_ND_BLOCK64, 150000u);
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
                    chip.qpi_dummy = 2u;
                    if (!chip.reset_keeps_qpi)
                        chip.qpi = false;
                }
                break;
            case RU_ND_CMD_QPI_ENTER:
                if (exact && !chip.qpi && chip.fv && (chip.sr2 & RU_ND_SR2_QE))
                    chip.qpi = true;
                break;
            case RU_ND_CMD_QPI_EXIT:
                if (exact && chip.qpi)
                    chip.qpi = false;
                break;
            case RU_ND_CMD_READ_PARAMS:
                if (chip.qpi && get_byte(&pos, 4u, &v) && pos == total)
                    chip.qpi_dummy = 2u * (((v >> 4) & 3u) + 1u);
                break;
            default:
                break;
            }
        }
    }
    for (uint32_t i = 0; i < nrx; i++)
        rx[i] = (uint8_t)(rd[2u * i] << 4 | (rd[2u * i + 1u] & 0xFu));
}

/* ---- bus ---- */

static unsigned refused;
static uint32_t max_read_clocks; /* longest read transaction (write + read clocks) */

static bool bus_xfer(void *ctx, const ru_nd_xfer_t *x)
{
    (void)ctx;
    uint8_t tx[RU_ND_TX_MAX], rx[RU_ND_RX_MAX];
    uint32_t nt, nr, wr, rd;
    if (!ru_nd_encode(x, tx, sizeof tx, &nt, &nr)) {
        refused++;
        return false;
    }
    ru_nd_clocks(x, &wr, &rd);
    if (rd > 0u && wr + rd > max_read_clocks)
        max_read_clocks = wr + rd;
    chip_xfer(tx, nt, rx, nr);
    ru_nd_decode(x, rx);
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

static void dev_up(bool fv, bool set_qe, bool try_qpi)
{
    chip_init(fv);
    refused = 0;
    max_read_clocks = 0;
    ru_nd_bus_t b = {NULL, bus_xfer, bus_now, bus_wait};
    ru_nd_attach(&dev, &b);
    ru_nd_init_opts_t o = {set_qe, try_qpi};
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_init(&dev, &o));
}

/* ---- encoding ---- */

static void test_encode_wren_spi(void)
{
    ru_nd_xfer_t x = {0};
    x.cmd = RU_ND_CMD_WREN;
    x.cmd_lanes = x.addr_lanes = x.data_lanes = 1u;
    uint8_t tx[16];
    uint32_t nt, nr;
    TEST_ASSERT_TRUE(ru_nd_encode(&x, tx, sizeof tx, &nt, &nr));
    /* 06h = 0000 0110: nibbles E E E E E F F E, header [8 - 1, 0] */
    const uint8_t want[] = {7u, 0u, 0xEEu, 0xEEu, 0xEFu, 0xFEu};
    TEST_ASSERT_EQUAL_UINT32(sizeof want, nt);
    TEST_ASSERT_EQUAL_UINT32(0u, nr);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(want, tx, sizeof want);
}

static void test_encode_qpi_status(void)
{
    uint8_t v = 0;
    ru_nd_xfer_t x = {0};
    x.cmd = RU_ND_CMD_RDSR1;
    x.cmd_lanes = x.addr_lanes = x.data_lanes = 4u;
    x.in = &v;
    x.n_in = 1u;
    uint8_t tx[16];
    uint32_t nt, nr;
    TEST_ASSERT_TRUE(ru_nd_encode(&x, tx, sizeof tx, &nt, &nr));
    const uint8_t want[] = {1u, 2u, 0x05u};
    TEST_ASSERT_EQUAL_UINT32(3u, nt);
    TEST_ASSERT_EQUAL_UINT32(1u, nr);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(want, tx, 3u);
    const uint8_t rx = 0xA5u;
    ru_nd_decode(&x, &rx);
    TEST_ASSERT_EQUAL_HEX8(0xA5u, v);
}

static void test_encode_quad_read_and_page_program(void)
{
    uint8_t buf[256];
    ru_nd_xfer_t x = {0};
    x.cmd = RU_ND_CMD_QIO_READ;
    x.cmd_lanes = 1u;
    x.addr_lanes = x.data_lanes = 4u;
    x.addr_bytes = 3u;
    x.addr = 0x123456u;
    x.has_mode = true;
    x.mode = 0xFFu;
    x.dummy = 4u;
    x.in = buf;
    x.n_in = 125u;
    uint8_t tx[RU_ND_TX_MAX];
    uint32_t nt, nr;
    TEST_ASSERT_TRUE(ru_nd_encode(&x, tx, sizeof tx, &nt, &nr));
    /* EBh 8 clocks + address 6 + M 2 = 16 write nibbles, read 4 + 250 */
    TEST_ASSERT_EQUAL_UINT32(2u + 8u, nt);
    TEST_ASSERT_EQUAL_UINT32(127u, nr);
    TEST_ASSERT_EQUAL_UINT8(15u, tx[0]);
    TEST_ASSERT_EQUAL_UINT8(254u, tx[1]);
    TEST_ASSERT_EQUAL_HEX8(0x12u, tx[6]);
    TEST_ASSERT_EQUAL_HEX8(0x34u, tx[7]);
    TEST_ASSERT_EQUAL_HEX8(0x56u, tx[8]);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, tx[9]);
    x.n_in = 126u;
    TEST_ASSERT_FALSE(ru_nd_encode(&x, tx, sizeof tx, &nt, &nr)); /* > RU_ND_SEG_MAX_IN */

    /* 32h 1-1-4 page: 8 + 24 + 512 = 544 nibbles = segments 256 + 256 + 32 */
    for (unsigned i = 0; i < 256u; i++)
        buf[i] = (uint8_t)i;
    memset(&x, 0, sizeof x);
    x.cmd = RU_ND_CMD_QPP;
    x.cmd_lanes = x.addr_lanes = 1u;
    x.data_lanes = 4u;
    x.addr_bytes = 3u;
    x.out = buf;
    x.n_out = 256u;
    TEST_ASSERT_TRUE(ru_nd_encode(&x, tx, sizeof tx, &nt, &nr));
    TEST_ASSERT_EQUAL_UINT32(278u, nt);
    TEST_ASSERT_EQUAL_UINT32(0u, nr);
    TEST_ASSERT_EQUAL_UINT8(255u, tx[0]);
    TEST_ASSERT_EQUAL_UINT8(0u, tx[1]);
    TEST_ASSERT_EQUAL_UINT8(255u, tx[130]);
    TEST_ASSERT_EQUAL_UINT8(0u, tx[131]);
    TEST_ASSERT_EQUAL_UINT8(31u, tx[260]);
    TEST_ASSERT_EQUAL_UINT8(0u, tx[261]);
    /* data byte 0 starts after 32 command/address nibbles = 16 bytes into the first segment */
    TEST_ASSERT_EQUAL_HEX8(0x00u, tx[2 + 16]);
    TEST_ASSERT_EQUAL_HEX8(0x01u, tx[2 + 17]);
    TEST_ASSERT_EQUAL_HEX8(0x70u, tx[132 + 0]); /* byte 112 = 70h: (256 - 32) / 2 = 112 bytes in segment 1 */
    TEST_ASSERT_EQUAL_HEX8(0xFFu, tx[277]);
    TEST_ASSERT_FALSE(ru_nd_encode(&x, tx, 277u, &nt, &nr)); /* capacity */
}

static void test_encode_rejects(void)
{
    uint8_t b[4], tx[64];
    uint32_t nt, nr;
    ru_nd_xfer_t x = {0};
    x.cmd = 0x03u;
    x.cmd_lanes = 2u;
    x.addr_lanes = x.data_lanes = 1u;
    TEST_ASSERT_FALSE(ru_nd_encode(&x, tx, sizeof tx, &nt, &nr)); /* lanes */
    x.cmd_lanes = 1u;
    x.out = b;
    x.n_out = 1u;
    x.in = b;
    x.n_in = 1u;
    TEST_ASSERT_FALSE(ru_nd_encode(&x, tx, sizeof tx, &nt, &nr)); /* in and out */
    x.n_out = 0u;
    x.dummy = 3u;
    TEST_ASSERT_FALSE(ru_nd_encode(&x, tx, sizeof tx, &nt, &nr)); /* odd dummy */
    x.dummy = 0u;
    x.n_in = 32u;
    TEST_ASSERT_FALSE(ru_nd_encode(&x, tx, sizeof tx, &nt, &nr)); /* 256 read clocks */
    x.n_in = 0u;
    x.addr_bytes = 2u;
    TEST_ASSERT_FALSE(ru_nd_encode(&x, tx, sizeof tx, &nt, &nr));
    /* a 4-bit command with one nibble only cannot exist; 1-bit out data beyond ru_nd_max_out */
    x.addr_bytes = 0u;
    x.n_out = 33u;
    x.n_in = 0u;
    x.in = NULL;
    TEST_ASSERT_FALSE(ru_nd_encode(&x, tx, sizeof tx, &nt, &nr));
}

static void test_patch_addr_equals_encode(void)
{
    /* QPI EBh, 1-4-4 EBh, 1-1-4 6Bh, 1-1-1 0Bh reads and a QPI page program: patching the address of an encoded
     * transaction gives exactly the bytes of encoding it with that address */
    static const uint8_t cmd[5] = {RU_ND_CMD_QIO_READ, RU_ND_CMD_QIO_READ, RU_ND_CMD_QOUT_READ, RU_ND_CMD_FAST_READ,
                                   RU_ND_CMD_PP};
    static const uint8_t cl[5] = {4u, 1u, 1u, 1u, 4u}, al[5] = {4u, 4u, 1u, 1u, 4u}, dl[5] = {4u, 4u, 4u, 1u, 4u};
    static const uint8_t dummy[5] = {4u, 4u, 8u, 8u, 0u};
    static const uint32_t addrs[4] = {0x000000u, 0xFFFFFFu, 0x123456u, 0xA5C30Fu};
    uint8_t in[8], out[16] = {1, 2, 3};
    for (unsigned m = 0; m < 5u; m++) {
        for (unsigned i = 0; i < 4u; i++) {
            ru_nd_xfer_t x = {0};
            x.cmd = cmd[m];
            x.cmd_lanes = cl[m];
            x.addr_lanes = al[m];
            x.data_lanes = dl[m];
            x.addr_bytes = 3u;
            x.has_mode = cmd[m] == RU_ND_CMD_QIO_READ;
            x.mode = RU_ND_MODE_BYTE;
            x.dummy = dummy[m];
            if (cmd[m] == RU_ND_CMD_PP) {
                x.out = out;
                x.n_out = sizeof out;
            } else {
                x.in = in;
                x.n_in = sizeof in;
            }
            uint8_t a[RU_ND_TX_MAX], b[RU_ND_TX_MAX];
            uint32_t na, nb, ra, rb;
            x.addr = addrs[(i + 1u) % 4u];
            TEST_ASSERT_TRUE(ru_nd_encode(&x, a, sizeof a, &na, &ra));
            x.addr = addrs[i];
            TEST_ASSERT_TRUE(ru_nd_encode(&x, b, sizeof b, &nb, &rb));
            TEST_ASSERT_TRUE(ru_nd_patch_addr(&x, a));
            TEST_ASSERT_EQUAL_UINT32(nb, na);
            TEST_ASSERT_EQUAL_UINT8_ARRAY(b, a, nb);
        }
    }
    ru_nd_xfer_t x = {0};
    x.cmd = RU_ND_CMD_RDID;
    x.cmd_lanes = x.data_lanes = 1u;
    uint8_t t[4] = {0};
    TEST_ASSERT_FALSE(ru_nd_patch_addr(&x, t)); /* no address */
}

static void test_decode_one_bit(void)
{
    /* 9Fh 1-bit, 1 byte in: 8 read nibbles, the bit on IO1, the others released (1) */
    uint8_t v = 0;
    ru_nd_xfer_t x = {0};
    x.cmd = RU_ND_CMD_RDID;
    x.cmd_lanes = x.addr_lanes = x.data_lanes = 1u;
    x.in = &v;
    x.n_in = 1u;
    const uint8_t rx[4] = {0xFDu, 0xDFu, 0xDDu, 0xFFu}; /* bits 1 0 0 1 0 0 1 1 */
    ru_nd_decode(&x, rx);
    TEST_ASSERT_EQUAL_HEX8(0x93u, v);
}

static void test_limits(void)
{
    TEST_ASSERT_EQUAL_UINT32(125u, ru_nd_max_in(4u, 4u));
    TEST_ASSERT_EQUAL_UINT32(126u, ru_nd_max_in(4u, 2u));
    TEST_ASSERT_EQUAL_UINT32(30u, ru_nd_max_in(1u, 8u));
    TEST_ASSERT_EQUAL_UINT32(31u, ru_nd_max_in(1u, 0u));
    TEST_ASSERT_EQUAL_UINT32(0u, ru_nd_max_in(4u, 3u));
    TEST_ASSERT_EQUAL_UINT32(0u, ru_nd_max_in(2u, 0u));
    TEST_ASSERT_EQUAL_UINT32(256u, ru_nd_max_out(4u));
    TEST_ASSERT_EQUAL_UINT32(32u, ru_nd_max_out(1u));
}

/* ---- ID table, status ---- */

static void test_id_table(void)
{
    const uint8_t w128[3] = {0xEFu, 0x40u, 0x18u}, w128q[3] = {0xEFu, 0x60u, 0x18u}, w256[3] = {0xEFu, 0x40u, 0x19u},
                  ff[3] = {0xFFu, 0xFFu, 0xFFu}, zero[3] = {0}, other[3] = {0x9Du, 0x60u, 0x17u},
                  bad[3] = {0xEFu, 0x40u, 0x08u};
    ru_nd_chip_t c = ru_nd_id_lookup(w128);
    TEST_ASSERT_TRUE(c.valid);
    TEST_ASSERT_TRUE(c.known);
    TEST_ASSERT_TRUE(c.qpi_capable);
    TEST_ASSERT_FALSE(c.qpi_id);
    TEST_ASSERT_EQUAL_UINT32(16u << 20, c.size);
    c = ru_nd_id_lookup(w128q);
    TEST_ASSERT_TRUE(c.qpi_id);
    c = ru_nd_id_lookup(w256);
    TEST_ASSERT_EQUAL_UINT32(16u << 20, c.size); /* 3-byte addresses */
    TEST_ASSERT_EQUAL_UINT32(32u << 20, c.full_size);
    TEST_ASSERT_FALSE(ru_nd_id_lookup(ff).valid);
    TEST_ASSERT_FALSE(ru_nd_id_lookup(zero).valid);
    TEST_ASSERT_FALSE(ru_nd_id_lookup(bad).valid);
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
    TEST_ASSERT_EQUAL_STRING("SR1 03h SR2 02h SR3 60h (BUSY 1 WEL 1 protect 00h SRP 00 QE 1 CMP 0 SUS 0 WPS 0 DRV 3)", b);
    ru_nd_status_describe(0x9Cu, 0x41u, 0x04u, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("SR1 9Ch SR2 41h SR3 04h (BUSY 0 WEL 0 protect 07h SRP 11 QE 0 CMP 1 SUS 0 WPS 1 DRV 0)", b);
}

/* ---- driver against the model ---- */

static void test_init_fv_sets_qe_once_and_enters_qpi(void)
{
    dev_up(true, true, true);
    TEST_ASSERT_EQUAL_INT(RU_ND_MODE_QPI, dev.mode);
    TEST_ASSERT_TRUE(chip.qpi);
    TEST_ASSERT_TRUE(dev.qe_written);
    TEST_ASSERT_EQUAL_UINT(1u, chip.sr2_writes);
    TEST_ASSERT_EQUAL_HEX8(0x60u, dev.qpi_idv[1]);
    TEST_ASSERT_EQUAL_UINT32(16u << 20, dev.size);
    TEST_ASSERT_EQUAL_UINT(6u, chip.qpi_dummy); /* read parameters set */
    TEST_ASSERT_EQUAL_UINT(0u, chip.hold_violations);
    TEST_ASSERT_EQUAL_UINT(0u, chip.bad_stream);
    TEST_ASSERT_EQUAL_UINT(0u, refused);
    /* a second init (chip still in QPI, QE stored): recovery, no second status write */
    ru_nd_init_opts_t o = {true, true};
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_init(&dev, &o));
    TEST_ASSERT_FALSE(dev.qe_written);
    TEST_ASSERT_EQUAL_UINT(1u, chip.sr2_writes);
    TEST_ASSERT_EQUAL_INT(RU_ND_MODE_QPI, dev.mode);
}

static void test_qpi_unverified_on_blank_chip(void)
{
    dev_up(true, true, true); /* blank chip: no usable reference anywhere */
    TEST_ASSERT_EQUAL_INT(RU_ND_MODE_QPI, dev.mode);
    TEST_ASSERT_FALSE(dev.qpi_verified);
}

static void fill_ref(uint32_t addr)
{
    for (unsigned i = 0; i < 256u; i++)
        chip.mem[addr + i] = (uint8_t)(i * 7u + 1u);
}

static void test_qpi_reference_found_later_on_the_chip(void)
{
    /* the only written area is at 1 MB: the check uses it and is verified */
    chip_init(true);
    fill_ref(1u << 20);
    ru_nd_bus_t b = {NULL, bus_xfer, bus_now, bus_wait};
    ru_nd_attach(&dev, &b);
    ru_nd_init_opts_t o = {true, true};
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_init(&dev, &o));
    TEST_ASSERT_EQUAL_INT(RU_ND_MODE_QPI, dev.mode);
    TEST_ASSERT_TRUE(dev.qpi_verified);
    TEST_ASSERT_EQUAL_HEX32(1u << 20, dev.qpi_ref_addr);
    /* the wrong dummy convention is caught there too (a blank start of the chip once hid it) */
    chip_init(true);
    chip.qpi_m_in_dummy = false;
    fill_ref((16u << 20) - 256u);
    ru_nd_attach(&dev, &b);
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_init(&dev, &o));
    TEST_ASSERT_EQUAL_INT(RU_ND_MODE_QUAD, dev.mode);
    TEST_ASSERT_FALSE(chip.qpi);
    /* a periodic area (AA 55 ...) is no reference: unverified, not falsely verified */
    chip_init(true);
    for (unsigned i = 0; i < 256u; i++)
        chip.mem[i] = (uint8_t)(i & 1u ? 0x55u : 0xAAu);
    ru_nd_attach(&dev, &b);
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_init(&dev, &o));
    TEST_ASSERT_EQUAL_INT(RU_ND_MODE_QPI, dev.mode);
    TEST_ASSERT_FALSE(dev.qpi_verified);
}

static void test_ref_usable(void)
{
    uint8_t b[64];
    memset(b, 0xFF, sizeof b);
    TEST_ASSERT_FALSE(ru_nd_ref_usable(b, sizeof b));
    memset(b, 0x12, sizeof b); /* period 2 nibbles */
    TEST_ASSERT_FALSE(ru_nd_ref_usable(b, sizeof b));
    for (unsigned i = 0; i < sizeof b; i++)
        b[i] = (uint8_t)(i % 3u == 0u ? 0x31u : i % 3u == 1u ? 0x41u : 0x59u); /* period 6 nibbles */
    TEST_ASSERT_FALSE(ru_nd_ref_usable(b, sizeof b));
    for (unsigned i = 0; i < sizeof b; i++)
        b[i] = (uint8_t)(i % 5u * 0x23u); /* period 10 nibbles: beyond the shifts checked */
    TEST_ASSERT_TRUE(ru_nd_ref_usable(b, sizeof b));
    for (unsigned i = 0; i < sizeof b; i++)
        b[i] = ru_nd_pattern(i, 3u);
    TEST_ASSERT_TRUE(ru_nd_ref_usable(b, sizeof b));
    TEST_ASSERT_FALSE(ru_nd_ref_usable(b, 15u)); /* too short */
    memset(b, 0xFF, 32u); /* one nibble breaks the periodicity */
    b[7] = 0xFEu;
    TEST_ASSERT_TRUE(ru_nd_ref_usable(b, 32u));
}

static void test_read_chunk_bounded_by_clocks(void)
{
    dev_up(true, true, true);
    ru_nd_xfer_t t;
    ru_nd_read_xfer(&dev, &t);
    /* QPI EBh: 2 + 6 + 2 write clocks, 4 dummies, 2 clocks per byte */
    TEST_ASSERT_EQUAL_UINT32(125u, ru_nd_read_chunk(&t, 0u));
    TEST_ASSERT_EQUAL_UINT32(43u, ru_nd_read_chunk(&t, 100u));
    TEST_ASSERT_EQUAL_UINT32(125u, ru_nd_read_chunk(&t, 1000u));
    TEST_ASSERT_EQUAL_UINT32(1u, ru_nd_read_chunk(&t, 5u));
    uint8_t w[1000], r[1000];
    for (unsigned i = 0; i < sizeof w; i++)
        w[i] = (uint8_t)(i * 13u + 5u);
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_program(&dev, 0x3000u, w, sizeof w));
    dev.read_clocks_max = 100u;
    max_read_clocks = 0;
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read(&dev, 0x3000u, r, sizeof r));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(w, r, sizeof w);
    TEST_ASSERT_TRUE(max_read_clocks <= 100u);
    TEST_ASSERT_TRUE(max_read_clocks >= 98u);
    /* 1-4-4: 8 + 6 + 2 write clocks, 4 dummies */
    dev_up(false, true, true);
    ru_nd_read_xfer(&dev, &t);
    TEST_ASSERT_EQUAL_UINT32(40u, ru_nd_read_chunk(&t, 100u));
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_program(&dev, 0x3000u, w, sizeof w));
    dev.read_clocks_max = 100u;
    max_read_clocks = 0;
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read(&dev, 0x3000u, r, sizeof r));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(w, r, sizeof w);
    TEST_ASSERT_TRUE(max_read_clocks <= 100u);
    /* 1-1-1 0Bh: 8 + 24 write clocks, 8 dummies, 8 clocks per byte */
    dev_up(false, false, false);
    ru_nd_read_xfer(&dev, &t);
    TEST_ASSERT_EQUAL_UINT32(7u, ru_nd_read_chunk(&t, 100u));
}

static void test_init_jv_stays_quad(void)
{
    dev_up(false, true, true);
    TEST_ASSERT_EQUAL_INT(RU_ND_MODE_QUAD, dev.mode);
    TEST_ASSERT_FALSE(chip.qpi);
    TEST_ASSERT_EQUAL_HEX8(0xEFu, dev.id[0]);
    uint8_t id[3];
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read_id(&dev, id)); /* the failed detection left SPI framing working */
    TEST_ASSERT_EQUAL_HEX8(0x40u, id[1]);
}

static void test_qpi_rejected_when_reads_differ(void)
{
    /* a chip that does not count M7-0 within the dummy clocks: QPI reads come out shifted, the reference catches it */
    chip_init(true);
    chip.qpi_m_in_dummy = false;
    for (unsigned i = 0; i < 256u; i++)
        chip.mem[i] = (uint8_t)(i * 7u + 1u);
    ru_nd_bus_t b = {NULL, bus_xfer, bus_now, bus_wait};
    ru_nd_attach(&dev, &b);
    ru_nd_init_opts_t o = {true, true};
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_init(&dev, &o));
    TEST_ASSERT_EQUAL_INT(RU_ND_MODE_QUAD, dev.mode);
    TEST_ASSERT_FALSE(chip.qpi);
    uint8_t r[16];
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read(&dev, 0u, r, sizeof r));
    TEST_ASSERT_EQUAL_HEX8(8u, r[1]);
}

static void test_recover_from_any_mode(void)
{
    for (unsigned keep = 0; keep < 2u; keep++) {
        dev_up(true, true, true);
        chip.reset_keeps_qpi = keep != 0u;
        TEST_ASSERT_TRUE(chip.qpi);
        TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_recover(&dev));
        TEST_ASSERT_FALSE(chip.qpi);
        TEST_ASSERT_EQUAL_INT(RU_ND_MODE_SPI, dev.mode);
        uint8_t id[3];
        TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read_id(&dev, id));
        TEST_ASSERT_EQUAL_HEX8(0x40u, id[1]);
        TEST_ASSERT_TRUE(chip.resets >= 1u);
    }
    /* from SPI mode with WEL set and a busy operation: reset clears both */
    dev_up(false, true, false);
    chip.wel = true;
    chip.busy_until = chip.now + 1000000u;
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_recover(&dev));
    TEST_ASSERT_FALSE(chip.wel);
    TEST_ASSERT_FALSE(chip_busy());
}

static void check_program_read(ru_nd_mode_t want_mode, bool fv, bool qe)
{
    dev_up(fv, qe, fv);
    TEST_ASSERT_EQUAL_INT(want_mode, dev.mode);
    uint8_t w[700], r[700];
    for (unsigned i = 0; i < sizeof w; i++)
        w[i] = (uint8_t)(i ^ 0x5Au);
    /* starts 16 bytes before a page end, covers two page ends */
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_program(&dev, 0x10F0u, w, sizeof w));
    TEST_ASSERT_EQUAL_UINT(0u, chip.wraps);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(w, chip.mem + 0x10F0u, sizeof w);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, chip.mem[0x10EFu]);
    TEST_ASSERT_EQUAL_HEX8(0xFFu, chip.mem[0x10F0u + sizeof w]);
    memset(r, 0, sizeof r);
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read(&dev, 0x10F0u, r, sizeof r));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(w, r, sizeof w);
    TEST_ASSERT_EQUAL_UINT(0u, chip.ignored_busy); /* nothing sent while BUSY */
    TEST_ASSERT_EQUAL_UINT(0u, chip.hold_violations);
    TEST_ASSERT_EQUAL_UINT(0u, chip.bad_stream);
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
}

static void test_program_read_all_modes(void)
{
    check_program_read(RU_ND_MODE_QPI, true, true);
    check_program_read(RU_ND_MODE_QUAD, false, true);
    check_program_read(RU_ND_MODE_SPI, false, false);
}

static void test_busy_timeout(void)
{
    dev_up(true, true, true);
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
    dev_up(true, true, true);
    chip.ignore_wren = true;
    const uint8_t w[4] = {0, 0, 0, 0};
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_WEL, ru_nd_program(&dev, 0x100u, w, sizeof w));
    TEST_ASSERT_EQUAL_HEX8(0xFFu, chip.mem[0x100u]);
    TEST_ASSERT_EQUAL_UINT(0u, chip.programs);
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_WEL, ru_nd_erase_block64(&dev, 0u));
    TEST_ASSERT_EQUAL_UINT(0u, chip.erases);
}

static void test_qe_fallback_and_failure(void)
{
    /* no 31h: SR2 through the second byte of 01h */
    chip_init(false);
    chip.no_wrsr2 = true;
    ru_nd_bus_t b = {NULL, bus_xfer, bus_now, bus_wait};
    ru_nd_attach(&dev, &b);
    ru_nd_init_opts_t o = {true, false};
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_init(&dev, &o));
    TEST_ASSERT_EQUAL_INT(RU_ND_MODE_QUAD, dev.mode);
    TEST_ASSERT_TRUE(chip.sr2 & RU_ND_SR2_QE);
    /* QE never latches */
    chip_init(false);
    chip.no_wrsr2 = true;
    chip.ignore_wren = true;
    ru_nd_attach(&dev, &b);
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_WEL, ru_nd_init(&dev, &o));
    TEST_ASSERT_FALSE(dev.ready);
}

static bool no_chip_xfer(void *ctx, const ru_nd_xfer_t *x)
{
    (void)ctx;
    if (x->n_in)
        memset(x->in, 0xFF, x->n_in); /* released lines with pull-ups */
    return true;
}

static void test_no_chip(void)
{
    chip_init(false);
    ru_nd_bus_t b = {NULL, no_chip_xfer, bus_now, bus_wait};
    ru_nd_attach(&dev, &b);
    ru_nd_init_opts_t o = {true, true};
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_ID, ru_nd_init(&dev, &o));
    TEST_ASSERT_FALSE(dev.ready);
    uint8_t r[1];
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_NONE, ru_nd_read(&dev, 0u, r, 1u));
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
    dev_up(true, true, true);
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
    chip_init(true);
    ru_nd_bus_t b = {NULL, bus_xfer, bus_now, bus_wait};
    ru_nd_attach(&dev, &b);
    TEST_ASSERT_NULL(ru_nd_nor_bind(&p, &dev));         /* not initialised */
    TEST_ASSERT_NULL(ru_nd_nor_bind(&p, NULL));
    dev_up(true, true, true);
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
    dev_up(true, true, true);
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
    ru_nd_init_opts_t o = {true, true};
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_ID, ru_nd_init(&dev, &o));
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
    dev_up(true, true, true);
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

/* U3 Task 3a: asynchronous erase through the port - erase_start returns at once, busy() polls, the next access after
 * a started erase waits for BUSY clear (never reads a busy chip) */
static void test_port_erase_start_and_busy(void)
{
    ru_nd_nor_t p;
    dev_up(true, true, true);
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
    for (int fv = 0; fv < 2; fv++) {
        dev_up(fv != 0, true, false); /* SPI/QUAD framing: 5Ah is 1-bit either way */
        memset(b, 0, sizeof b);
        TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read_sfdp(&dev, 0u, b, 8u));
        TEST_ASSERT_EQUAL_HEX8(0x53u, b[0]);
        TEST_ASSERT_EQUAL_HEX8(0x46u, b[1]);
        TEST_ASSERT_EQUAL_HEX8(0x44u, b[2]);
        TEST_ASSERT_EQUAL_HEX8(0x50u, b[3]);
        /* the whole area in chunks, and an unaligned part must agree */
        TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read_sfdp(&dev, 0u, b, sizeof b));
        uint8_t c[40];
        TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read_sfdp(&dev, 13u, c, sizeof c));
        TEST_ASSERT_EQUAL_UINT8_ARRAY(b + 13, c, sizeof c);
        TEST_ASSERT_EQUAL_HEX8((uint8_t)(100u * 3u + 1u), b[100]);
        TEST_ASSERT_EQUAL_INT(RU_ND_ERR_RANGE, ru_nd_read_sfdp(&dev, RU_ND_SFDP_SIZE - 1u, c, 2u));
        TEST_ASSERT_EQUAL_INT(RU_ND_ERR_RANGE, ru_nd_read_sfdp(&dev, RU_ND_SFDP_SIZE, c, 1u));
        TEST_ASSERT_EQUAL_UINT(0u, refused);
        TEST_ASSERT_EQUAL_UINT(0u, chip.bad_stream);
    }
    /* a chip without SFDP answers with all-ones (the model leaves the lines high) */
    dev_up(false, true, false);
    chip.no_sfdp = true;
    memset(b, 0, sizeof b);
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read_sfdp(&dev, 0u, b, sizeof b));
    for (unsigned i = 0; i < sizeof b; i++)
        TEST_ASSERT_EQUAL_HEX8(0xFFu, b[i]);
    /* a tiny interrupt-off budget (smaller than one transaction's fixed clocks) still terminates: 1 byte per chunk */
    dev_up(false, true, false);
    dev.read_clocks_max = 1u;
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read_sfdp(&dev, 0u, b, 8u));
    TEST_ASSERT_EQUAL_HEX8(0x53u, b[0]);
    TEST_ASSERT_EQUAL_HEX8(0x50u, b[3]);
    TEST_ASSERT_EQUAL_INT(RU_ND_OK, ru_nd_read(&dev, 0u, b, 3u));
    dev_up(false, true, false);
    chip.no_sfdp = true;
    /* not in QPI mode */
    dev_up(true, true, true);
    TEST_ASSERT_EQUAL_INT(RU_ND_MODE_QPI, dev.mode);
    TEST_ASSERT_EQUAL_INT(RU_ND_ERR_BUS, ru_nd_read_sfdp(&dev, 0u, b, 4u));
}

static void test_erase_start_and_busy(void)
{
    const ru_nd_mode_t modes[3] = {RU_ND_MODE_QPI, RU_ND_MODE_QUAD, RU_ND_MODE_SPI};
    for (int m = 0; m < 3; m++) {
        dev_up(m == 0, m != 2, m == 0);
        TEST_ASSERT_EQUAL_INT(modes[m], dev.mode);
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
        TEST_ASSERT_EQUAL_UINT(0u, chip.bad_stream);
        TEST_ASSERT_EQUAL_UINT(0u, refused);
    }
    dev_up(false, true, false);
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
    for (int m = 0; m < 3; m++) {
        dev_up(m == 0, m != 2, m == 0);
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
    }
}

void run_nor_drv_tests(void)
{
    UnitySetTestFile(__FILE__);
    RUN_TEST(test_encode_wren_spi);
    RUN_TEST(test_encode_qpi_status);
    RUN_TEST(test_encode_quad_read_and_page_program);
    RUN_TEST(test_encode_rejects);
    RUN_TEST(test_patch_addr_equals_encode);
    RUN_TEST(test_decode_one_bit);
    RUN_TEST(test_limits);
    RUN_TEST(test_id_table);
    RUN_TEST(test_status_describe);
    RUN_TEST(test_init_fv_sets_qe_once_and_enters_qpi);
    RUN_TEST(test_qpi_unverified_on_blank_chip);
    RUN_TEST(test_qpi_reference_found_later_on_the_chip);
    RUN_TEST(test_ref_usable);
    RUN_TEST(test_read_chunk_bounded_by_clocks);
    RUN_TEST(test_init_jv_stays_quad);
    RUN_TEST(test_qpi_rejected_when_reads_differ);
    RUN_TEST(test_recover_from_any_mode);
    RUN_TEST(test_program_read_all_modes);
    RUN_TEST(test_busy_timeout);
    RUN_TEST(test_wel_fault);
    RUN_TEST(test_qe_fallback_and_failure);
    RUN_TEST(test_no_chip);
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
