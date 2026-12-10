/*
 * sha256.h — FIPS 180-4 SHA-256, artımlı (streaming) API.
 *
 *     ld_sha256_ctx c;
 *     ld_sha256_init(&c);
 *     ld_sha256_update(&c, buf, n);   // istenildiği kadar
 *     ld_sha256_final(&c, digest);    // 32 bayt
 */
#ifndef LD_CORE_SHA256_H
#define LD_CORE_SHA256_H

#include <stddef.h>
#include <stdint.h>

#define LD_SHA256_SIZE 32

typedef struct {
    uint32_t state[8];
    uint64_t total_len;   /* işlenen toplam bayt */
    uint8_t  block[64];
    size_t   block_len;   /* block[] içindeki bekleyen bayt */
} ld_sha256_ctx;

void ld_sha256_init(ld_sha256_ctx *c);
void ld_sha256_update(ld_sha256_ctx *c, const void *data, size_t len);
void ld_sha256_final(ld_sha256_ctx *c, uint8_t out[LD_SHA256_SIZE]);

/* Tek çağrılık yardımcı. */
void ld_sha256(const void *data, size_t len, uint8_t out[LD_SHA256_SIZE]);

/* 32 baytı 64 karakterlik küçük harf hex'e çevirir (out en az 65 bayt). */
void ld_sha256_hex(const uint8_t digest[LD_SHA256_SIZE], char out[65]);

#endif /* LD_CORE_SHA256_H */
