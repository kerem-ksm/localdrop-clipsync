/*
 * test_core.c — bytes, CRC32, SHA-256 ve protokol kodlayıcı testleri.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "core/bytes.h"
#include "core/crc32.h"
#include "core/error.h"
#include "core/protocol.h"
#include "core/sha256.h"
#include "test_util.h"

static void test_bytes(void)
{
    uint8_t b[8];
    ld_put_u16be(b, 0xBAB9);
    CHECK(b[0] == 0xBA && b[1] == 0xB9);
    CHECK_EQ_INT(ld_get_u16be(b), 0xBAB9);

    ld_put_u32be(b, 0x4C444353u);
    CHECK_MEM(b, "LDCS", 4);
    CHECK(ld_get_u32be(b) == 0x4C444353u);

    ld_put_u64be(b, 0x0102030405060708ull);
    static const uint8_t e64[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    CHECK_MEM(b, e64, 8);
    CHECK(ld_get_u64be(b) == 0x0102030405060708ull);

    /* Hizalanmamış adres. */
    uint8_t u[9] = { 0 };
    ld_put_u64be(u + 1, 0xFFEEDDCCBBAA9988ull);
    CHECK(ld_get_u64be(u + 1) == 0xFFEEDDCCBBAA9988ull);
}

static void test_crc32(void)
{
    CHECK(ld_crc32("123456789", 9) == 0xCBF43926u);
    CHECK(ld_crc32("", 0) == 0x00000000u);

    /* Zincirleme == tek seferde. */
    uint32_t c = ld_crc32_update(0, "1234", 4);
    c = ld_crc32_update(c, "56789", 5);
    CHECK(c == 0xCBF43926u);
}

static void sha_hex(const void *d, size_t n, char out[65])
{
    uint8_t dg[32];
    ld_sha256(d, n, dg);
    ld_sha256_hex(dg, out);
}

static void test_sha256(void)
{
    char hx[65];

    sha_hex("", 0, hx);
    CHECK(strcmp(hx, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);

    sha_hex("abc", 3, hx);
    CHECK(strcmp(hx, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);

    const char *m448 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    sha_hex(m448, strlen(m448), hx);
    CHECK(strcmp(hx, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1") == 0);

    /* 1.000.000 × 'a', düzensiz parçalarla artımlı besleme. */
    char *buf = malloc(1000000);
    CHECK(buf != NULL);
    if (!buf) return;
    memset(buf, 'a', 1000000);
    ld_sha256_ctx c;
    ld_sha256_init(&c);
    size_t off = 0, step = 1;
    while (off < 1000000) {
        size_t n = step < 1000000 - off ? step : 1000000 - off;
        ld_sha256_update(&c, buf + off, n);
        off += n;
        step = step * 3 + 7; /* 1, 10, 37, … blok sınırlarını çaprazlar */
        if (step > 70000) step = 63;
    }
    uint8_t dg[32];
    ld_sha256_final(&c, dg);
    ld_sha256_hex(dg, hx);
    CHECK(strcmp(hx, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0") == 0);
    free(buf);

    /* 55, 56, 63, 64 bayt: dolgu sınır durumları — tek seferlik ile
     * baytbayt besleme aynı olmalı. */
    uint8_t data[130];
    for (int i = 0; i < 130; i++) data[i] = (uint8_t)i;
    size_t lens[] = { 55, 56, 63, 64, 65, 119, 120, 128 };
    for (size_t k = 0; k < sizeof lens / sizeof lens[0]; k++) {
        uint8_t a[32], b[32];
        ld_sha256(data, lens[k], a);
        ld_sha256_init(&c);
        for (size_t i = 0; i < lens[k]; i++) ld_sha256_update(&c, data + i, 1);
        ld_sha256_final(&c, b);
        CHECK_MEM(a, b, 32);
    }
}

/* PROTOCOL.md §6 test vektörü */
static void test_protocol_vector(void)
{
    static const uint8_t expect_hdr[24] = {
        0x4C, 0x44, 0x43, 0x53, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x17, 0xB4, 0x8E, 0x2E, 0x92, 0xAD, 0x13, 0xF8, 0x5D,
    };
    static const uint8_t expect_payload[23] = {
        0x01, 0x03, 0xBA, 0xB9, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
        0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x02, 0x70, 0x63,
    };

    ld_discovery_msg_t m;
    memset(&m, 0, sizeof m);
    m.kind = LD_DISC_ANNOUNCE;
    m.caps = LD_CAP_FILE | LD_CAP_CLIP_TEXT;
    m.tcp_port = 47801;
    for (int i = 0; i < 16; i++) m.device_id[i] = (uint8_t)i;
    m.name_len = 2;
    memcpy(m.name, "pc", 3);

    uint8_t payload[64];
    size_t n = ld_discovery_encode(payload, sizeof payload, &m);
    CHECK_EQ_INT(n, 23);
    CHECK_MEM(payload, expect_payload, 23);

    ld_header_t h = { LD_VERSION, LD_PKT_DISCOVERY, 0, 0, (uint32_t)n, ld_crc32(payload, n) };
    uint8_t hdr[24];
    ld_header_encode(hdr, &h);
    CHECK_MEM(hdr, expect_hdr, 24);

    ld_header_t d;
    CHECK_EQ_INT(ld_header_decode(expect_hdr, LD_MAX_PAYLOAD, &d), LD_OK);
    CHECK_EQ_INT(d.type, LD_PKT_DISCOVERY);
    CHECK_EQ_INT(d.payload_len, 23);

    ld_discovery_msg_t m2;
    CHECK_EQ_INT(ld_discovery_decode(expect_payload, 23, &m2), LD_OK);
    CHECK_EQ_INT(m2.tcp_port, 47801);
    CHECK(strcmp(m2.name, "pc") == 0);
    CHECK_MEM(m2.device_id, m.device_id, 16);
}

static void test_header_rejects(void)
{
    ld_header_t h = { LD_VERSION, LD_PKT_ACK, 0, 7, 16, 0x12345678u };
    uint8_t hdr[24], bad[24];
    ld_header_t d;
    ld_header_encode(hdr, &h);
    CHECK_EQ_INT(ld_header_decode(hdr, LD_MAX_PAYLOAD, &d), LD_OK);

    /* Herhangi bir bit çevrilirse başlık reddedilmeli. */
    int all_rejected = 1;
    for (int byte = 0; byte < 24; byte++)
        for (int bit = 0; bit < 8; bit++) {
            memcpy(bad, hdr, 24);
            bad[byte] ^= (uint8_t)(1u << bit);
            if (ld_header_decode(bad, LD_MAX_PAYLOAD, &d) == LD_OK)
                all_rejected = 0;
        }
    CHECK(all_rejected);

    /* Uzunluk sınırı. */
    h.payload_len = LD_MAX_PAYLOAD + 1;
    ld_header_encode(hdr, &h);
    CHECK_EQ_INT(ld_header_decode(hdr, LD_MAX_PAYLOAD, &d), LD_ERR_PROTO);

    /* Yanlış sürüm (CRC'si geçerli olsa da). */
    h.payload_len = 0;
    h.version = 2;
    ld_header_encode(hdr, &h);
    CHECK_EQ_INT(ld_header_decode(hdr, LD_MAX_PAYLOAD, &d), LD_ERR_PROTO);

    /* Desteklenmeyen bayrak. */
    h.version = LD_VERSION;
    h.flags = LD_FLAG_COMPRESSED;
    ld_header_encode(hdr, &h);
    CHECK_EQ_INT(ld_header_decode(hdr, LD_MAX_PAYLOAD, &d), LD_ERR_PROTO);
}

static void test_file_meta(void)
{
    ld_file_meta_t m, r;
    memset(&m, 0, sizeof m);
    m.transfer_id = 0x1122334455667788ull;
    m.file_size   = 1000000;
    m.chunk_size  = LD_CHUNK_DEFAULT;
    m.chunk_count = ld_chunk_count(m.file_size, m.chunk_size);
    m.mtime       = -5;
    strcpy(m.name, "rapor ş.pdf");
    m.name_len = (uint16_t)strlen(m.name);

    uint8_t buf[LD_FILE_META_FIXED + LD_MAX_NAME];
    size_t n = ld_file_meta_encode(buf, sizeof buf, &m);
    CHECK_EQ_INT(n, LD_FILE_META_FIXED + m.name_len);
    CHECK_EQ_INT(ld_file_meta_decode(buf, n, &r), LD_OK);
    CHECK(r.transfer_id == m.transfer_id);
    CHECK(r.file_size == m.file_size);
    CHECK_EQ_INT(r.chunk_count, 16); /* 1e6 / 65536 = 15.26 → 16 */
    CHECK_EQ_INT(r.mtime, -5);
    CHECK(strcmp(r.name, m.name) == 0);

    /* Kesik payload. */
    CHECK_EQ_INT(ld_file_meta_decode(buf, n - 1, &r), LD_ERR_PROTO);
    /* Tutarsız chunk_count. */
    ld_put_u32be(buf + 20, 15);
    CHECK_EQ_INT(ld_file_meta_decode(buf, n, &r), LD_ERR_PROTO);
    /* Aralık dışı chunk_size. */
    m.chunk_size = 100;
    m.chunk_count = ld_chunk_count(m.file_size, 100);
    n = ld_file_meta_encode(buf, sizeof buf, &m);
    CHECK_EQ_INT(ld_file_meta_decode(buf, n, &r), LD_ERR_PROTO);

    CHECK_EQ_INT(ld_chunk_count(0, LD_CHUNK_DEFAULT), 0);
    CHECK_EQ_INT(ld_chunk_count(65536, 65536), 1);
    CHECK_EQ_INT(ld_chunk_count(65537, 65536), 2);
}

static void test_small_packets(void)
{
    uint8_t buf[512];

    /* FILE_CHUNK */
    uint8_t pkt[LD_FILE_CHUNK_FIXED + 3];
    ld_file_chunk_encode_prefix(pkt, 42, 7);
    memcpy(pkt + LD_FILE_CHUNK_FIXED, "xyz", 3);
    uint64_t tid; uint32_t idx; const uint8_t *data; size_t dlen;
    CHECK_EQ_INT(ld_file_chunk_decode(pkt, sizeof pkt, &tid, &idx, &data, &dlen), LD_OK);
    CHECK(tid == 42 && idx == 7 && dlen == 3 && memcmp(data, "xyz", 3) == 0);
    pkt[15] = 1; /* reserved != 0 */
    CHECK_EQ_INT(ld_file_chunk_decode(pkt, sizeof pkt, &tid, &idx, &data, &dlen), LD_ERR_PROTO);

    /* FILE_END */
    ld_file_end_t e = { 9, 123, { 0 } }, e2;
    for (int i = 0; i < 32; i++) e.sha256[i] = (uint8_t)(0xA0 + i);
    CHECK_EQ_INT(ld_file_end_encode(buf, sizeof buf, &e), LD_FILE_END_SIZE);
    CHECK_EQ_INT(ld_file_end_decode(buf, LD_FILE_END_SIZE, &e2), LD_OK);
    CHECK(e2.transfer_id == 9 && e2.total_bytes == 123);
    CHECK_MEM(e2.sha256, e.sha256, 32);
    CHECK_EQ_INT(ld_file_end_decode(buf, LD_FILE_END_SIZE - 1, &e2), LD_ERR_PROTO);

    /* ACK */
    ld_ack_t a = { 77, LD_PKT_FILE_END, 0xDEADBEEFu }, a2;
    CHECK_EQ_INT(ld_ack_encode(buf, sizeof buf, &a), LD_ACK_SIZE);
    CHECK_EQ_INT(ld_ack_decode(buf, LD_ACK_SIZE, &a2), LD_OK);
    CHECK(a2.transfer_id == 77 && a2.acked_type == LD_PKT_FILE_END && a2.acked_seq == 0xDEADBEEFu);

    /* ERROR */
    ld_error_msg_t er, er2;
    memset(&er, 0, sizeof er);
    er.transfer_id = 5;
    er.ref_type = LD_PKT_FILE_END;
    er.code = LD_E_HASH_MISMATCH;
    strcpy(er.msg, "hash tutmadı");
    er.msg_len = (uint16_t)strlen(er.msg);
    size_t n = ld_error_encode(buf, sizeof buf, &er);
    CHECK_EQ_INT(n, LD_ERROR_FIXED + er.msg_len);
    CHECK_EQ_INT(ld_error_decode(buf, n, &er2), LD_OK);
    CHECK(er2.code == LD_E_HASH_MISMATCH && strcmp(er2.msg, er.msg) == 0);
    ld_put_u16be(buf + 12, 9999); /* msg_len payload'dan büyük */
    CHECK_EQ_INT(ld_error_decode(buf, n, &er2), LD_ERR_PROTO);
}

static void test_filenames(void)
{
#define SAFE(s)   CHECK(ld_filename_is_safe((s), strlen(s)) == 1)
#define UNSAFE(s) CHECK(ld_filename_is_safe((s), strlen(s)) == 0)
    SAFE("rapor.pdf");
    SAFE("çiçek ğüşıöÇ.txt");
    SAFE(".bashrc");
    SAFE("COM10.txt");
    SAFE("console.log");
    UNSAFE("");
    UNSAFE(".");
    UNSAFE("..");
    UNSAFE("../etc/passwd");
    UNSAFE("a/b");
    UNSAFE("a\\b");
    UNSAFE("C:x");
    UNSAFE("/abs");
    UNSAFE("con");
    UNSAFE("CON.txt");
    UNSAFE("lpt1");
    UNSAFE("Com3.log");
    UNSAFE("trailing.");
    UNSAFE("trailing ");
    UNSAFE("tab\tname");
    UNSAFE("q?.txt");
    UNSAFE("\xC0\xAF");          /* aşırı uzun '/' */
    UNSAFE("\xED\xA0\x80");      /* vekil */
    UNSAFE("\xE2\x82");          /* kesik dizi */
    CHECK(ld_filename_is_safe("a\0b", 3) == 0);
#undef SAFE
#undef UNSAFE

    CHECK(strcmp(ld_path_basename("C:\\dir\\f.txt"), "f.txt") == 0);
    CHECK(strcmp(ld_path_basename("/a/b/c"), "c") == 0);
    CHECK(strcmp(ld_path_basename("plain"), "plain") == 0);
}

int main(void)
{
    RUN(test_bytes);
    RUN(test_crc32);
    RUN(test_sha256);
    RUN(test_protocol_vector);
    RUN(test_header_rejects);
    RUN(test_file_meta);
    RUN(test_small_packets);
    RUN(test_filenames);
    return TEST_EXIT();
}
