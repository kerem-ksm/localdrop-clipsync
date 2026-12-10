#include "conn.h"

#include <stdlib.h>
#include <string.h>

#include "core/crc32.h"
#include "core/error.h"

#define MAX_IOV  4
#define SLICE_MS 200 /* iptal kancası en geç bu aralıkla denetlenir */

/* Soket hazır olana, boşta kalma süresi dolana veya iptal edilene dek bekler.
 * Not: Windows'ta başka bir iş parçacığından yapılan shutdown(), select()'te
 * bekleyeni uyandırmaz; bu yüzden iptal, dilimli bekleme ile yoklanır. */
static int wait_ready(ld_socket_t s, int want_write, int timeout_ms, const ld_cancel_t *cx)
{
    const int has_cancel = cx && cx->fn;
    uint64_t deadline = timeout_ms >= 0 ? ld_time_ms() + (uint64_t)timeout_ms : 0;
    for (;;) {
        if (has_cancel && cx->fn(cx->ctx))
            return LD_ERR_CANCELLED;
        int slice = has_cancel ? SLICE_MS : timeout_ms;
        if (timeout_ms >= 0) {
            uint64_t now = ld_time_ms();
            if (now >= deadline)
                return LD_ERR_TIMEOUT;
            uint64_t left = deadline - now;
            if (slice < 0 || left < (uint64_t)slice)
                slice = (int)left;
        }
        int w = ld_sock_wait(s, want_write, slice);
        if (w < 0)
            return LD_ERR_IO;
        if (w == 1)
            return LD_OK;
    }
}

int ld_send_all(ld_socket_t s, const ld_iovec_t *iov_in, int iovcnt, int timeout_ms,
                const ld_cancel_t *cancel)
{
    if (iovcnt <= 0 || iovcnt > MAX_IOV)
        return LD_ERR_ARG;

    /* Çağıranın dizisini değiştirmemek için yerel kopya. */
    ld_iovec_t iov[MAX_IOV];
    int first = 0;
    for (int i = 0; i < iovcnt; i++)
        iov[i] = iov_in[i];

    for (;;) {
        /* Boş parçaları atla. */
        while (first < iovcnt && iov[first].len == 0)
            first++;
        if (first == iovcnt)
            return LD_OK;

        int w = wait_ready(s, 1, timeout_ms, cancel);
        if (w != LD_OK)
            return w;

        long n = ld_sock_sendv(s, iov + first, iovcnt - first);
        if (n < 0)
            return (int)n;

        /* Kısmi yazma: gönderilen bayt kadar iovec'leri ilerlet. */
        size_t left = (size_t)n;
        while (left > 0 && first < iovcnt) {
            if (left >= iov[first].len) {
                left -= iov[first].len;
                iov[first].len = 0;
                first++;
            } else {
                iov[first].base = (const uint8_t *)iov[first].base + left;
                iov[first].len -= left;
                left = 0;
            }
        }
    }
}

int ld_recv_all(ld_socket_t s, void *buf, size_t len, int timeout_ms,
                const ld_cancel_t *cancel)
{
    uint8_t *p = (uint8_t *)buf;
    while (len > 0) {
        int w = wait_ready(s, 0, timeout_ms, cancel);
        if (w != LD_OK)
            return w;
        long n = ld_sock_recv(s, p, len);
        if (n == 0)
            return LD_ERR_CLOSED;
        if (n < 0)
            return (int)n;
        p += n;
        len -= (size_t)n;
    }
    return LD_OK;
}

void ld_conn_init(ld_conn_t *c, ld_socket_t s, int timeout_ms)
{
    memset(c, 0, sizeof *c);
    c->s          = s;
    c->timeout_ms = timeout_ms;
}

void ld_conn_close(ld_conn_t *c)
{
    if (c->s != LD_INVALID_SOCKET)
        ld_sock_close(c->s);
    c->s = LD_INVALID_SOCKET;
    free(c->buf);
    c->buf = NULL;
    c->cap = 0;
}

int ld_conn_send(ld_conn_t *c, uint8_t type, const void *a, size_t alen,
                 const void *b, size_t blen, uint32_t *seq_out)
{
    if (alen + blen > LD_MAX_PAYLOAD || (alen && !a) || (blen && !b))
        return LD_ERR_ARG;

    uint32_t crc = 0;
    if (alen) crc = ld_crc32_update(crc, a, alen);
    if (blen) crc = ld_crc32_update(crc, b, blen);

    ld_header_t h;
    h.version     = LD_VERSION;
    h.type        = type;
    h.flags       = 0;
    h.seq         = c->tx_seq;
    h.payload_len = (uint32_t)(alen + blen);
    h.payload_crc = crc;

    uint8_t hdr[LD_HEADER_SIZE];
    ld_header_encode(hdr, &h);

    ld_iovec_t iov[3] = { { hdr, sizeof hdr }, { a, alen }, { b, blen } };
    int r = ld_send_all(c->s, iov, 3, c->timeout_ms, &c->cancel);
    if (r == LD_OK) {
        if (seq_out)
            *seq_out = c->tx_seq;
        c->tx_seq++;
    }
    return r;
}

int ld_conn_recv(ld_conn_t *c, ld_header_t *h, const uint8_t **payload, int timeout_ms)
{
    uint8_t hdr[LD_HEADER_SIZE];
    int r = ld_recv_all(c->s, hdr, sizeof hdr, timeout_ms, &c->cancel);
    if (r != LD_OK)
        return r;
    /* Uzunluk, bellek ayırmadan ÖNCE doğrulanır (header CRC + üst sınır). */
    r = ld_header_decode(hdr, LD_MAX_PAYLOAD, h);
    if (r != LD_OK)
        return r;

    if (h->payload_len > c->cap) {
        size_t ncap = c->cap ? c->cap : 4096;
        while (ncap < h->payload_len)
            ncap *= 2;
        if (ncap > LD_MAX_PAYLOAD)
            ncap = LD_MAX_PAYLOAD;
        uint8_t *nb = realloc(c->buf, ncap);
        if (!nb)
            return LD_ERR_NOMEM; /* eski tampon c->buf'ta kalır, sızıntı yok */
        c->buf = nb;
        c->cap = ncap;
    }

    if (h->payload_len) {
        r = ld_recv_all(c->s, c->buf, h->payload_len, c->timeout_ms, &c->cancel);
        if (r != LD_OK)
            return r;
    }
    if (ld_crc32(c->buf, h->payload_len) != h->payload_crc)
        return LD_ERR_PROTO;

    *payload = c->buf;
    return LD_OK;
}

int ld_conn_readable(ld_conn_t *c)
{
    return ld_sock_wait(c->s, 0, 0);
}

int ld_conn_send_ack(ld_conn_t *c, uint64_t transfer_id, uint8_t acked_type,
                     uint32_t acked_seq)
{
    ld_ack_t a = { transfer_id, acked_type, acked_seq };
    uint8_t buf[LD_ACK_SIZE];
    size_t n = ld_ack_encode(buf, sizeof buf, &a);
    return ld_conn_send(c, LD_PKT_ACK, buf, n, NULL, 0, NULL);
}

int ld_conn_send_error(ld_conn_t *c, uint64_t transfer_id, uint8_t ref_type,
                       uint16_t code, const char *msg)
{
    ld_error_msg_t e;
    memset(&e, 0, sizeof e);
    e.transfer_id = transfer_id;
    e.ref_type    = ref_type;
    e.code        = code;
    if (msg) {
        size_t n = strlen(msg);
        if (n > LD_MAX_ERROR_MSG)
            n = LD_MAX_ERROR_MSG;
        memcpy(e.msg, msg, n);
        e.msg_len = (uint16_t)n;
    }
    uint8_t buf[LD_ERROR_FIXED + LD_MAX_ERROR_MSG];
    size_t n = ld_error_encode(buf, sizeof buf, &e);
    return ld_conn_send(c, LD_PKT_ERROR, buf, n, NULL, 0, NULL);
}
