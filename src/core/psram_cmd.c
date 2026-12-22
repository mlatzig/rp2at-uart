/* psram_cmd.c - see rp2atu/psram/psram_cmd.h. */
#include "rp2atu/psram/psram_cmd.h"

#include "rp2atu/psram/spi_prog.h"

static bool range_ok(uint32_t addr, uint32_t len)
{
    if (len == 0u || len > RU_PSRAM_MAX_XFER || addr >= RU_PSRAM_SIZE || len > RU_PSRAM_SIZE - addr)
        return false;
    return (addr / RU_PSRAM_PAGE) == ((addr + len - 1u) / RU_PSRAM_PAGE);
}

bool ru_psram_spi_hdr(uint8_t hdr[4], uint8_t cmd, uint32_t addr)
{
    if (addr >= RU_PSRAM_SIZE)
        return false;
    hdr[0] = cmd;
    hdr[1] = (uint8_t)(addr >> 16);
    hdr[2] = (uint8_t)(addr >> 8);
    hdr[3] = (uint8_t)addr;
    return true;
}

bool ru_psram_read_hdr(uint8_t hdr[RU_PSRAM_READ_HDR_LEN], uint32_t addr, uint32_t len)
{
    if (!range_ok(addr, len))
        return false;
    (void)ru_psram_spi_hdr(hdr, RU_PSRAM_CMD_FAST_READ, addr);
    hdr[4] = 0u; /* dummy byte: 8 dummy clocks */
    return true;
}

bool ru_psram_write_hdr(uint8_t hdr[RU_PSRAM_WRITE_HDR_LEN], uint32_t addr, uint32_t len)
{
    if (!range_ok(addr, len))
        return false;
    (void)ru_psram_spi_hdr(hdr, RU_PSRAM_CMD_WRITE, addr);
    return true;
}

uint32_t ru_psram_pow2_burst(uint32_t burst)
{
    if (burst == 0u)
        return 0u;
    uint32_t b = 1u;
    while (b * 2u <= burst && b * 2u <= RU_PSRAM_MAX_XFER)
        b *= 2u;
    return b;
}

uint32_t ru_psram_spi_burst(uint32_t sys_hz, unsigned period)
{
    const uint32_t per_byte = 8u * period;
    const uint32_t rd = ru_spi_max_payload(sys_hz, per_byte, RU_PSRAM_READ_HDR_LEN, RU_PSRAM_TCEM_BUDGET_NS);
    const uint32_t wr = ru_spi_max_payload(sys_hz, per_byte, RU_PSRAM_WRITE_HDR_LEN, RU_PSRAM_TCEM_BUDGET_NS);
    return ru_psram_pow2_burst(rd < wr ? rd : wr);
}

bool ru_psram_burst_ok(uint32_t burst)
{
    return burst >= RU_PSRAM_MIN_BURST && burst <= RU_PSRAM_MAX_XFER && (burst & (burst - 1u)) == 0u;
}

uint32_t ru_psram_line_xfers(uint32_t line, uint32_t burst)
{
    if (!ru_psram_burst_ok(burst))
        return 0u;
    return line > burst ? line / burst : 1u;
}

uint8_t ru_psram_pattern(uint32_t addr, uint32_t seed)
{
    uint32_t x = addr * 0x9E3779B1u ^ seed * 0x85EBCA6Bu;
    x ^= x >> 15;
    x *= 0x2C1B3C6Du;
    x ^= x >> 12;
    return (uint8_t)(x ^ (x >> 8) ^ (x >> 16) ^ (x >> 24));
}

bool ru_psram_id_ok(uint8_t mf, uint8_t kgd)
{
    return mf == RU_PSRAM_ID_MF && kgd == RU_PSRAM_ID_KGD_GOOD;
}

uint32_t ru_psram_cs_high_clocks(uint32_t sys_hz)
{
    uint64_t n = ((uint64_t)sys_hz * RU_PSRAM_TCPH_NS + 999999999u) / 1000000000u;
    return n == 0u ? 1u : (uint32_t)n;
}
