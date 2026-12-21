#include "rp2atu/psram/psram_cmd.h"

static bool range_ok(uint32_t addr, uint32_t len)
{
    if (len == 0u || len > RU_PSRAM_MAX_XFER || addr >= RU_PSRAM_SIZE || len > RU_PSRAM_SIZE - addr)
        return false;
    return (addr / RU_PSRAM_PAGE) == ((addr + len - 1u) / RU_PSRAM_PAGE);
}

static void put_cmd(uint8_t hdr[RU_PSRAM_HDR_LEN], uint8_t cmd, uint32_t addr)
{
    hdr[2] = cmd;
    hdr[3] = (uint8_t)(addr >> 16);
    hdr[4] = (uint8_t)(addr >> 8);
    hdr[5] = (uint8_t)addr;
}

bool ru_psram_read_hdr(uint8_t hdr[RU_PSRAM_HDR_LEN], uint32_t addr, uint32_t len)
{
    if (!range_ok(addr, len))
        return false;
    hdr[0] = 8u - 1u;                                     /* command + 24-bit address */
    hdr[1] = (uint8_t)(2u * RU_PSRAM_WAIT_BYTES + 2u * len); /* wait clocks + data */
    put_cmd(hdr, RU_PSRAM_CMD_READ, addr);
    return true;
}

bool ru_psram_write_hdr(uint8_t hdr[RU_PSRAM_HDR_LEN], uint32_t addr, uint32_t len)
{
    if (!range_ok(addr, len))
        return false;
    hdr[0] = (uint8_t)(8u + 2u * len - 1u);
    hdr[1] = 0u;
    put_cmd(hdr, RU_PSRAM_CMD_WRITE, addr);
    return true;
}

uint32_t ru_psram_max_burst(uint32_t sck_hz)
{
    uint64_t clocks = (uint64_t)sck_hz * RU_PSRAM_TCEM_BUDGET_NS / 1000000000u;
    uint64_t fixed = 8u + 2u * RU_PSRAM_WAIT_BYTES;
    if (clocks < fixed + 2u)
        return 0u;
    uint64_t n = (clocks - fixed) / 2u;
    return n > RU_PSRAM_MAX_XFER ? RU_PSRAM_MAX_XFER : (uint32_t)n;
}

uint32_t ru_psram_max_burst_periods(uint32_t sys_hz, unsigned wr_period, unsigned rd_period)
{
    uint64_t clocks = (uint64_t)sys_hz * RU_PSRAM_TCEM_BUDGET_NS / 1000000000u;
    uint64_t rd_fixed =
        8u * (uint64_t)wr_period + 2u * RU_PSRAM_WAIT_BYTES * (uint64_t)rd_period + RU_PSRAM_XFER_OVERHEAD_CLOCKS;
    uint64_t wr_fixed = 8u * (uint64_t)wr_period + RU_PSRAM_XFER_OVERHEAD_CLOCKS;
    if (clocks < rd_fixed + 2u * rd_period || clocks < wr_fixed + 2u * wr_period)
        return 0u;
    uint64_t n_rd = (clocks - rd_fixed) / (2u * rd_period), n_wr = (clocks - wr_fixed) / (2u * wr_period);
    uint64_t n = n_rd < n_wr ? n_rd : n_wr;
    return n > RU_PSRAM_MAX_XFER ? RU_PSRAM_MAX_XFER : (uint32_t)n;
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

uint32_t ru_psram_cs_high_clocks(uint32_t sys_hz)
{
    uint64_t n = ((uint64_t)sys_hz * RU_PSRAM_TCPH_NS + 999999999u) / 1000000000u;
    return n == 0u ? 1u : (uint32_t)n;
}
