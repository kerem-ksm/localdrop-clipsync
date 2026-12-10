/*
 * protocol.h — LDCS v1 paket kodlama/çözme (bkz. docs/PROTOCOL.md).
 *
 * Bu modül saf C'dir: soket, dosya veya bellek ayırma kullanmaz. Tüm
 * kodlayıcılar çağıranın verdiği tampona yazar ve yazılan bayt sayısını
 * döndürür; tüm çözücüler girdi uzunluğunu doğrular.
 */
#ifndef LD_CORE_PROTOCOL_H
#define LD_CORE_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

#include "sha256.h"

/* ---- Sabitler -------------------------------------------------------- */

#define LD_MAGIC              0x4C444353u  /* "LDCS" */
#define LD_VERSION            1u
#define LD_HEADER_SIZE        24u
#define LD_MAX_PAYLOAD        (8u * 1024u * 1024u)
#define LD_MAX_UDP_PAYLOAD    512u

#define LD_CHUNK_MIN          (4u * 1024u)
#define LD_CHUNK_DEFAULT      (64u * 1024u)
#define LD_CHUNK_MAX          (4u * 1024u * 1024u)

#define LD_MAX_NAME           1024u
#define LD_MAX_DEVICE_NAME    63u
#define LD_MAX_ERROR_MSG      256u
#define LD_DEVICE_ID_SIZE     16u

#define LD_DISCOVERY_GROUP    "239.255.42.99"
#define LD_DISCOVERY_PORT     47800u
#define LD_DEFAULT_TCP_PORT   47801u

/* Paket tipleri */
enum {
    LD_PKT_DISCOVERY  = 0x01,
    LD_PKT_FILE_META  = 0x02,
    LD_PKT_FILE_CHUNK = 0x03,
    LD_PKT_CLIPBOARD  = 0x04,
    LD_PKT_FILE_END   = 0x05,
    LD_PKT_ACK        = 0x10,
    LD_PKT_ERROR      = 0x11
};

/* Başlık bayrakları */
enum {
    LD_FLAG_COMPRESSED = 1u << 1,
    LD_FLAG_ENCRYPTED  = 1u << 2
};

/* DISCOVERY türleri ve yetenekleri */
enum { LD_DISC_ANNOUNCE = 1, LD_DISC_QUERY = 2, LD_DISC_BYE = 4 };
enum { LD_CAP_FILE = 1u << 0, LD_CAP_CLIP_TEXT = 1u << 1, LD_CAP_CLIP_IMAGE = 1u << 2 };

/* ERROR kodları */
enum {
    LD_E_REJECTED      = 1,
    LD_E_NO_SPACE      = 2,
    LD_E_HASH_MISMATCH = 3,
    LD_E_BAD_NAME      = 4,
    LD_E_IO_ERROR      = 5,
    LD_E_PROTOCOL      = 6,
    LD_E_TOO_LARGE     = 7,
    LD_E_BUSY          = 8,
    LD_E_CANCELLED     = 9
};

const char *ld_error_code_name(uint16_t code);

/* ---- Başlık ---------------------------------------------------------- */

typedef struct {
    uint8_t  version;
    uint8_t  type;
    uint16_t flags;
    uint32_t seq;
    uint32_t payload_len;
    uint32_t payload_crc;
} ld_header_t;

/* out'a 24 bayt yazar; magic ve header_crc burada doldurulur. */
void ld_header_encode(uint8_t out[LD_HEADER_SIZE], const ld_header_t *h);

/* magic, header_crc, version, payload_len (≤ max_payload) ve desteklenmeyen
 * bayrakları doğrular. Başarıda LD_OK, aksi halde LD_ERR_PROTO. */
int ld_header_decode(const uint8_t in[LD_HEADER_SIZE], uint32_t max_payload,
                     ld_header_t *h);

/* ---- DISCOVERY ------------------------------------------------------- */

#define LD_DISCOVERY_FIXED 21u

typedef struct {
    uint8_t  kind;
    uint8_t  caps;
    uint16_t tcp_port;
    uint8_t  device_id[LD_DEVICE_ID_SIZE];
    uint8_t  name_len;
    char     name[LD_MAX_DEVICE_NAME + 1]; /* NUL ile sonlandırılmış */
} ld_discovery_msg_t;

size_t ld_discovery_encode(uint8_t *out, size_t cap, const ld_discovery_msg_t *m);
int    ld_discovery_decode(const uint8_t *in, size_t len, ld_discovery_msg_t *m);

/* ---- FILE_META ------------------------------------------------------- */

#define LD_FILE_META_FIXED 34u

typedef struct {
    uint64_t transfer_id;
    uint64_t file_size;
    uint32_t chunk_size;
    uint32_t chunk_count;
    int64_t  mtime;
    uint16_t name_len;
    char     name[LD_MAX_NAME + 1]; /* NUL ile sonlandırılmış */
} ld_file_meta_t;

size_t ld_file_meta_encode(uint8_t *out, size_t cap, const ld_file_meta_t *m);
/* Uzunluk, chunk_size aralığı ve chunk_count tutarlılığını doğrular.
 * Dosya adının güvenliğini DOĞRULAMAZ: bkz. ld_filename_is_safe(). */
int    ld_file_meta_decode(const uint8_t *in, size_t len, ld_file_meta_t *m);

/* ⌈file_size / chunk_size⌉; sonuç 2^32'yi aşarsa UINT32_MAX döner
 * (çağıran bunu hata olarak ele almalıdır). */
uint32_t ld_chunk_count(uint64_t file_size, uint32_t chunk_size);

/* ---- FILE_CHUNK ------------------------------------------------------ */

#define LD_FILE_CHUNK_FIXED 16u

/* Yalnız 16 baytlık ön eki yazar; veri ayrı bir iovec olarak gönderilir
 * (kopyasız). */
void ld_file_chunk_encode_prefix(uint8_t out[LD_FILE_CHUNK_FIXED],
                                 uint64_t transfer_id, uint32_t chunk_index);
int  ld_file_chunk_decode(const uint8_t *in, size_t len, uint64_t *transfer_id,
                          uint32_t *chunk_index, const uint8_t **data,
                          size_t *data_len);

/* ---- FILE_END -------------------------------------------------------- */

#define LD_FILE_END_SIZE 48u

typedef struct {
    uint64_t transfer_id;
    uint64_t total_bytes;
    uint8_t  sha256[LD_SHA256_SIZE];
} ld_file_end_t;

size_t ld_file_end_encode(uint8_t *out, size_t cap, const ld_file_end_t *m);
int    ld_file_end_decode(const uint8_t *in, size_t len, ld_file_end_t *m);

/* ---- ACK ------------------------------------------------------------- */

#define LD_ACK_SIZE 16u

typedef struct {
    uint64_t transfer_id;
    uint8_t  acked_type;
    uint32_t acked_seq;
} ld_ack_t;

size_t ld_ack_encode(uint8_t *out, size_t cap, const ld_ack_t *m);
int    ld_ack_decode(const uint8_t *in, size_t len, ld_ack_t *m);

/* ---- ERROR ----------------------------------------------------------- */

#define LD_ERROR_FIXED 14u

typedef struct {
    uint64_t transfer_id;
    uint8_t  ref_type;
    uint16_t code;
    uint16_t msg_len;
    char     msg[LD_MAX_ERROR_MSG + 1]; /* NUL ile sonlandırılmış */
} ld_error_msg_t;

size_t ld_error_encode(uint8_t *out, size_t cap, const ld_error_msg_t *m);
int    ld_error_decode(const uint8_t *in, size_t len, ld_error_msg_t *m);

/* ---- CLIPBOARD (PROTOCOL.md §4.7) ------------------------------------ */

#define LD_CLIPBOARD_FIXED 60u

enum { LD_CLIP_FMT_TEXT_UTF8 = 1, LD_CLIP_FMT_IMAGE_PNG = 2, LD_CLIP_FMT_HTML_UTF8 = 3 };

typedef struct {
    uint64_t       clip_id;
    uint8_t        origin_id[LD_DEVICE_ID_SIZE];
    uint8_t        format;
    uint8_t        sha256[LD_SHA256_SIZE];
    const uint8_t *data;     /* decode: girdinin içine işaret eder (kopya yok) */
    size_t         data_len;
} ld_clipboard_t;

/* Yalnız 60 baytlık sabit kısmı yazar; data ikinci parça olarak gönderilir
 * (ld_conn_send'in a||b biçimi). LD_CLIPBOARD_FIXED veya 0 (cap yetersiz). */
size_t ld_clipboard_encode_prefix(uint8_t *out, size_t cap, const ld_clipboard_t *m);
/* reserved ≠ 0 veya bilinmeyen format → LD_ERR_PROTO. SHA-256'yı DOĞRULAMAZ
 * (bkz. clipboard/dedup.c). */
int    ld_clipboard_decode(const uint8_t *in, size_t len, ld_clipboard_t *m);

/* ---- Yardımcılar ----------------------------------------------------- */

/* PROTOCOL.md §4.2: v1'de yalnız tek bileşenli, güvenli dosya adları. */
int ld_filename_is_safe(const char *name, size_t len);

/* Yoldaki son bileşeni döndürür ('/' ve '\\' ayırıcı kabul edilir). */
const char *ld_path_basename(const char *path);

/* Geçerli UTF-8 mi? (aşırı uzun kodlamalar ve vekil (surrogate) reddedilir) */
int ld_utf8_valid(const uint8_t *s, size_t len);

#endif /* LD_CORE_PROTOCOL_H */
