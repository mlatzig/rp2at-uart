#ifndef RP2ATU_CRC32_H
#define RP2ATU_CRC32_H

#include <stddef.h>
#include <stdint.h>

/* CRC-32 (IEEE 802.3), identical to zlib crc32() and java.util.zip.CRC32. Start with crc = 0; the result
 * of one call can be passed as crc to the next to continue over further chunks. */
uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t len);

#endif
