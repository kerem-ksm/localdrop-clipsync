#include "protocol.h"

#include <string.h>

#include "bytes.h"
#include "crc32.h"
#include "error.h"

const char *ld_error_code_name(uint16_t code)
{
    switch (code) {
    case LD_E_REJECTED:      return "REJECTED";
    case LD_E_NO_SPACE:      return "NO_SPACE";
    case LD_E_HASH_MISMATCH: return "HASH_MISMATCH";
    case LD_E_BAD_NAME:      return "BAD_NAME";
    case LD_E_IO_ERROR:      return "IO_ERROR";
    case LD_E_PROTOCOL:      return "PROTOCOL";
    case LD_E_TOO_LARGE:     return "TOO_LARGE";
    case LD_E_BUSY:          return "BUSY";
    case LD_E_CANCELLED:     return "CANCELLED";
    default:                 return "UNKNOWN";
    }
}

/* ---- Başlık ---------------------------------------------------------- */

void ld_header_encode(uint8_t out[LD_HEADER_SIZE], const ld_header_t *h)
{
    ld_put_u32be(out + 0, LD_MAGIC);
    ld_put_u8(out + 4, h->version);
    ld_put_u8(out + 5, h->type);
    ld_put_u16be(out + 6, h->flags);
    ld_put_u32be(out + 8, h->seq);
    ld_put_u32be(out + 12, h->payload_len);
    ld_put_u32be(out + 16, h->payload_crc);
    ld_put_u32be(out + 20, ld_crc32(out, 20));
}

int ld_header_decode(const uint8_t in[LD_HEADER_SIZE], uint32_t max_payload,
                     ld_header_t *h)
{
    if (ld_get_u32be(in) != LD_MAGIC)
        return LD_ERR_PROTO;
    if (ld_get_u32be(in + 20) != ld_crc32(in, 20))
        return LD_ERR_PROTO;

    h->version     = ld_get_u8(in + 4);
    h->type        = ld_get_u8(in + 5);
    h->flags       = ld_get_u16be(in + 6);
    h->seq         = ld_get_u32be(in + 8);
    h->payload_len = ld_get_u32be(in + 12);
    h->payload_crc = ld_get_u32be(in + 16);

    if (h->version != LD_VERSION)
        return LD_ERR_PROTO;
    if (h->payload_len > max_payload)
        return LD_ERR_PROTO;
    if (h->flags & (LD_FLAG_COMPRESSED | LD_FLAG_ENCRYPTED))
        return LD_ERR_PROTO;
    return LD_OK;
}

/* ---- DISCOVERY ------------------------------------------------------- */

size_t ld_discovery_encode(uint8_t *out, size_t cap, const ld_discovery_msg_t *m)
{
    size_t n = m->name_len;
    if (n > LD_MAX_DEVICE_NAME || cap < LD_DISCOVERY_FIXED + n)
        return 0;
    ld_put_u8(out + 0, m->kind);
    ld_put_u8(out + 1, m->caps);
    ld_put_u16be(out + 2, m->tcp_port);
    memcpy(out + 4, m->device_id, LD_DEVICE_ID_SIZE);
    ld_put_u8(out + 20, (uint8_t)n);
    memcpy(out + 21, m->name, n);
    return LD_DISCOVERY_FIXED + n;
}

int ld_discovery_decode(const uint8_t *in, size_t len, ld_discovery_msg_t *m)
{
    if (len < LD_DISCOVERY_FIXED)
        return LD_ERR_PROTO;
    m->kind     = ld_get_u8(in + 0);
    m->caps     = ld_get_u8(in + 1);
    m->tcp_port = ld_get_u16be(in + 2);
    memcpy(m->device_id, in + 4, LD_DEVICE_ID_SIZE);
    m->name_len = ld_get_u8(in + 20);

    if (m->kind != LD_DISC_ANNOUNCE && m->kind != LD_DISC_QUERY && m->kind != LD_DISC_BYE)
        return LD_ERR_PROTO;
    if (m->name_len > LD_MAX_DEVICE_NAME || len < LD_DISCOVERY_FIXED + m->name_len)
        return LD_ERR_PROTO;
    if (!ld_utf8_valid(in + 21, m->name_len))
        return LD_ERR_PROTO;
    for (size_t i = 0; i < m->name_len; i++)
        if (in[21 + i] < 0x20 || in[21 + i] == 0x7F)
            return LD_ERR_PROTO;

    memcpy(m->name, in + 21, m->name_len);
    m->name[m->name_len] = '\0';
    return LD_OK;
}

/* ---- FILE_META ------------------------------------------------------- */

uint32_t ld_chunk_count(uint64_t file_size, uint32_t chunk_size)
{
    if (chunk_size == 0)
        return UINT32_MAX;
    uint64_t n = file_size / chunk_size + (file_size % chunk_size ? 1u : 0u);
    return n >= UINT32_MAX ? UINT32_MAX : (uint32_t)n;
}

size_t ld_file_meta_encode(uint8_t *out, size_t cap, const ld_file_meta_t *m)
{
    size_t n = m->name_len;
    if (n == 0 || n > LD_MAX_NAME || cap < LD_FILE_META_FIXED + n)
        return 0;
    ld_put_u64be(out + 0, m->transfer_id);
    ld_put_u64be(out + 8, m->file_size);
    ld_put_u32be(out + 16, m->chunk_size);
    ld_put_u32be(out + 20, m->chunk_count);
    ld_put_u64be(out + 24, (uint64_t)m->mtime);
    ld_put_u16be(out + 32, (uint16_t)n);
    memcpy(out + 34, m->name, n);
    return LD_FILE_META_FIXED + n;
}

int ld_file_meta_decode(const uint8_t *in, size_t len, ld_file_meta_t *m)
{
    if (len < LD_FILE_META_FIXED)
        return LD_ERR_PROTO;
    m->transfer_id = ld_get_u64be(in + 0);
    m->file_size   = ld_get_u64be(in + 8);
    m->chunk_size  = ld_get_u32be(in + 16);
    m->chunk_count = ld_get_u32be(in + 20);
    m->mtime       = (int64_t)ld_get_u64be(in + 24);
    m->name_len    = ld_get_u16be(in + 32);

    if (m->chunk_size < LD_CHUNK_MIN || m->chunk_size > LD_CHUNK_MAX)
        return LD_ERR_PROTO;
    uint32_t expect = ld_chunk_count(m->file_size, m->chunk_size);
    if (expect == UINT32_MAX || expect != m->chunk_count)
        return LD_ERR_PROTO;
    if (m->name_len == 0 || m->name_len > LD_MAX_NAME ||
        len < LD_FILE_META_FIXED + (size_t)m->name_len)
        return LD_ERR_PROTO;

    memcpy(m->name, in + 34, m->name_len);
    m->name[m->name_len] = '\0';
    return LD_OK;
}

/* ---- FILE_CHUNK ------------------------------------------------------ */

void ld_file_chunk_encode_prefix(uint8_t out[LD_FILE_CHUNK_FIXED],
                                 uint64_t transfer_id, uint32_t chunk_index)
{
    ld_put_u64be(out + 0, transfer_id);
    ld_put_u32be(out + 8, chunk_index);
    ld_put_u32be(out + 12, 0);
}

int ld_file_chunk_decode(const uint8_t *in, size_t len, uint64_t *transfer_id,
                         uint32_t *chunk_index, const uint8_t **data,
                         size_t *data_len)
{
    if (len < LD_FILE_CHUNK_FIXED)
        return LD_ERR_PROTO;
    *transfer_id = ld_get_u64be(in + 0);
    *chunk_index = ld_get_u32be(in + 8);
    if (ld_get_u32be(in + 12) != 0)
        return LD_ERR_PROTO;
    *data     = in + LD_FILE_CHUNK_FIXED;
    *data_len = len - LD_FILE_CHUNK_FIXED;
    return LD_OK;
}

/* ---- FILE_END -------------------------------------------------------- */

size_t ld_file_end_encode(uint8_t *out, size_t cap, const ld_file_end_t *m)
{
    if (cap < LD_FILE_END_SIZE)
        return 0;
    ld_put_u64be(out + 0, m->transfer_id);
    ld_put_u64be(out + 8, m->total_bytes);
    memcpy(out + 16, m->sha256, LD_SHA256_SIZE);
    return LD_FILE_END_SIZE;
}

int ld_file_end_decode(const uint8_t *in, size_t len, ld_file_end_t *m)
{
    if (len < LD_FILE_END_SIZE)
        return LD_ERR_PROTO;
    m->transfer_id = ld_get_u64be(in + 0);
    m->total_bytes = ld_get_u64be(in + 8);
    memcpy(m->sha256, in + 16, LD_SHA256_SIZE);
    return LD_OK;
}

/* ---- ACK ------------------------------------------------------------- */

size_t ld_ack_encode(uint8_t *out, size_t cap, const ld_ack_t *m)
{
    if (cap < LD_ACK_SIZE)
        return 0;
    ld_put_u64be(out + 0, m->transfer_id);
    ld_put_u8(out + 8, m->acked_type);
    out[9] = out[10] = out[11] = 0;
    ld_put_u32be(out + 12, m->acked_seq);
    return LD_ACK_SIZE;
}

int ld_ack_decode(const uint8_t *in, size_t len, ld_ack_t *m)
{
    if (len < LD_ACK_SIZE)
        return LD_ERR_PROTO;
    m->transfer_id = ld_get_u64be(in + 0);
    m->acked_type  = ld_get_u8(in + 8);
    m->acked_seq   = ld_get_u32be(in + 12);
    return LD_OK;
}

/* ---- ERROR ----------------------------------------------------------- */

size_t ld_error_encode(uint8_t *out, size_t cap, const ld_error_msg_t *m)
{
    size_t n = m->msg_len;
    if (n > LD_MAX_ERROR_MSG || cap < LD_ERROR_FIXED + n)
        return 0;
    ld_put_u64be(out + 0, m->transfer_id);
    ld_put_u8(out + 8, m->ref_type);
    ld_put_u8(out + 9, 0);
    ld_put_u16be(out + 10, m->code);
    ld_put_u16be(out + 12, (uint16_t)n);
    memcpy(out + 14, m->msg, n);
    return LD_ERROR_FIXED + n;
}

int ld_error_decode(const uint8_t *in, size_t len, ld_error_msg_t *m)
{
    if (len < LD_ERROR_FIXED)
        return LD_ERR_PROTO;
    m->transfer_id = ld_get_u64be(in + 0);
    m->ref_type    = ld_get_u8(in + 8);
    m->code        = ld_get_u16be(in + 10);
    m->msg_len     = ld_get_u16be(in + 12);
    if (m->msg_len > LD_MAX_ERROR_MSG || len < LD_ERROR_FIXED + (size_t)m->msg_len)
        return LD_ERR_PROTO;
    memcpy(m->msg, in + 14, m->msg_len);
    m->msg[m->msg_len] = '\0';
    return LD_OK;
}

/* ---- Yardımcılar ----------------------------------------------------- */

int ld_utf8_valid(const uint8_t *s, size_t len)
{
    size_t i = 0;
    while (i < len) {
        uint8_t c = s[i];
        if (c < 0x80) { i++; continue; }

        size_t   n;
        uint32_t cp;
        if ((c & 0xE0) == 0xC0)      { n = 1; cp = c & 0x1Fu; }
        else if ((c & 0xF0) == 0xE0) { n = 2; cp = c & 0x0Fu; }
        else if ((c & 0xF8) == 0xF0) { n = 3; cp = c & 0x07u; }
        else return 0;

        if (n >= len - i) /* devam baytları için yer yok (i < len garanti) */
            return 0;
        for (size_t k = 1; k <= n; k++) {
            if ((s[i + k] & 0xC0) != 0x80)
                return 0;
            cp = (cp << 6) | (s[i + k] & 0x3Fu);
        }
        /* Aşırı uzun kodlama, vekil aralığı ve U+10FFFF üstü reddedilir. */
        if ((n == 1 && cp < 0x80) || (n == 2 && cp < 0x800) ||
            (n == 3 && cp < 0x10000) || cp > 0x10FFFF ||
            (cp >= 0xD800 && cp <= 0xDFFF))
            return 0;
        i += n + 1;
    }
    return 1;
}

static int ascii_ieq(const char *a, size_t alen, const char *b)
{
    size_t blen = strlen(b);
    if (alen != blen)
        return 0;
    for (size_t i = 0; i < alen; i++) {
        char ca = a[i], cb = b[i];
        if (ca >= 'a' && ca <= 'z') ca = (char)(ca - 'a' + 'A');
        if (cb >= 'a' && cb <= 'z') cb = (char)(cb - 'a' + 'A');
        if (ca != cb)
            return 0;
    }
    return 1;
}

static int is_windows_reserved(const char *name, size_t len)
{
    /* Uzantı dahil ayrılmıştır: "CON.txt" de geçersizdir. */
    size_t stem = 0;
    while (stem < len && name[stem] != '.')
        stem++;

    static const char *const fixed[] = { "CON", "PRN", "AUX", "NUL" };
    for (size_t i = 0; i < sizeof fixed / sizeof fixed[0]; i++)
        if (ascii_ieq(name, stem, fixed[i]))
            return 1;

    if (stem == 4 && name[3] >= '1' && name[3] <= '9' &&
        (ascii_ieq(name, 3, "COM") || ascii_ieq(name, 3, "LPT")))
        return 1;
    return 0;
}

int ld_filename_is_safe(const char *name, size_t len)
{
    if (len == 0 || len > LD_MAX_NAME)
        return 0;
    if (!ld_utf8_valid((const uint8_t *)name, len))
        return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c == 0x7F)
            return 0;
        if (strchr("/\\<>:\"|?*", (int)c) != NULL)
            return 0;
    }
    if ((len == 1 && name[0] == '.') || (len == 2 && name[0] == '.' && name[1] == '.'))
        return 0;
    /* Windows sondaki nokta/boşluğu sessizce siler → "a." ile "a" çakışır. */
    if (name[len - 1] == '.' || name[len - 1] == ' ')
        return 0;
    if (is_windows_reserved(name, len))
        return 0;
    return 1;
}

const char *ld_path_basename(const char *path)
{
    const char *base = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\')
            base = p + 1;
    return base;
}

/* ---- CLIPBOARD ------------------------------------------------------- */

size_t ld_clipboard_encode_prefix(uint8_t *out, size_t cap, const ld_clipboard_t *m)
{
    if (cap < LD_CLIPBOARD_FIXED)
        return 0;
    ld_put_u64be(out + 0, m->clip_id);
    memcpy(out + 8, m->origin_id, LD_DEVICE_ID_SIZE);
    out[24] = m->format;
    out[25] = out[26] = out[27] = 0;
    memcpy(out + 28, m->sha256, LD_SHA256_SIZE);
    return LD_CLIPBOARD_FIXED;
}

int ld_clipboard_decode(const uint8_t *in, size_t len, ld_clipboard_t *m)
{
    if (len < LD_CLIPBOARD_FIXED)
        return LD_ERR_PROTO;
    if (in[25] || in[26] || in[27])
        return LD_ERR_PROTO;
    if (in[24] < LD_CLIP_FMT_TEXT_UTF8 || in[24] > LD_CLIP_FMT_HTML_UTF8)
        return LD_ERR_PROTO;
    m->clip_id = ld_get_u64be(in + 0);
    memcpy(m->origin_id, in + 8, LD_DEVICE_ID_SIZE);
    m->format = in[24];
    memcpy(m->sha256, in + 28, LD_SHA256_SIZE);
    m->data     = in + LD_CLIPBOARD_FIXED;
    m->data_len = len - LD_CLIPBOARD_FIXED;
    return LD_OK;
}
