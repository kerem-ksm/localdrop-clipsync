/*
 * bytes.h — Big-endian (ağ bayt sırası) serileştirme yardımcıları.
 *
 * htonl/ntohl yerine bayt kaydırma kullanılır: hizalanmamış adreslerde
 * güvenlidir, strict-aliasing ihlali yoktur, 64 bit için de taşınabilirdir
 * (htobe64 her platformda yoktur) ve hem little hem big-endian makinede
 * aynı sonucu verir.
 */
#ifndef LD_CORE_BYTES_H
#define LD_CORE_BYTES_H

#include <stdint.h>

static inline void ld_put_u8(uint8_t *p, uint8_t v) { p[0] = v; }

static inline void ld_put_u16be(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v);
}

static inline void ld_put_u32be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v);
}

static inline void ld_put_u64be(uint8_t *p, uint64_t v)
{
    ld_put_u32be(p, (uint32_t)(v >> 32));
    ld_put_u32be(p + 4, (uint32_t)v);
}

static inline uint8_t ld_get_u8(const uint8_t *p) { return p[0]; }

static inline uint16_t ld_get_u16be(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t ld_get_u32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline uint64_t ld_get_u64be(const uint8_t *p)
{
    return ((uint64_t)ld_get_u32be(p) << 32) | (uint64_t)ld_get_u32be(p + 4);
}

#endif /* LD_CORE_BYTES_H */
