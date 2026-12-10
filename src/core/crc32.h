/*
 * crc32.h — CRC-32/ISO-HDLC (zlib/Ethernet ile aynı).
 *
 * Zincirlenebilir API (zlib tarzı):
 *     uint32_t c = 0;
 *     c = ld_crc32_update(c, part1, n1);
 *     c = ld_crc32_update(c, part2, n2);   // c == CRC32(part1 || part2)
 */
#ifndef LD_CORE_CRC32_H
#define LD_CORE_CRC32_H

#include <stddef.h>
#include <stdint.h>

uint32_t ld_crc32_update(uint32_t crc, const void *data, size_t len);

static inline uint32_t ld_crc32(const void *data, size_t len)
{
    return ld_crc32_update(0u, data, len);
}

#endif /* LD_CORE_CRC32_H */
