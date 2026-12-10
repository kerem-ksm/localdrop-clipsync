#include "transfer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/error.h"
#include "core/sha256.h"
#include "net/conn.h"

#define DEFAULT_TIMEOUT_MS        30000
#define DEFAULT_ACCEPT_TIMEOUT_MS 120000
#define CONNECT_TIMEOUT_MS        5000
#define DISK_MARGIN               (1024u * 1024u) /* 1 MiB güvenlik payı */

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap)
        n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* ---- Ortak: el sıkışma ----------------------------------------------- */

static int handshake(ld_conn_t *c, const ld_identity_t *self, char peer_name[LD_MAX_DEVICE_NAME + 1])
{
    ld_discovery_msg_t m;
    memset(&m, 0, sizeof m);
    m.kind     = LD_DISC_ANNOUNCE;
    m.caps     = LD_CAP_FILE;
    m.tcp_port = self->tcp_port;
    memcpy(m.device_id, self->device_id, LD_DEVICE_ID_SIZE);
    m.name_len = (uint8_t)strlen(self->name);
    memcpy(m.name, self->name, m.name_len);

    uint8_t buf[LD_DISCOVERY_FIXED + LD_MAX_DEVICE_NAME];
    size_t n = ld_discovery_encode(buf, sizeof buf, &m);
    int r = ld_conn_send(c, LD_PKT_DISCOVERY, buf, n, NULL, 0, NULL);
    if (r != LD_OK)
        return r;

    ld_header_t h;
    const uint8_t *p;
    r = ld_conn_recv(c, &h, &p, c->timeout_ms);
    if (r != LD_OK)
        return r;
    if (h.type != LD_PKT_DISCOVERY || ld_discovery_decode(p, h.payload_len, &m) != LD_OK ||
        m.kind != LD_DISC_ANNOUNCE)
        return LD_ERR_PROTO;
    copy_str(peer_name, LD_MAX_DEVICE_NAME + 1, m.name);
    return LD_OK;
}

/* Karşıdan gelen ERROR paketini sonuca işler. */
static int take_remote_error(const uint8_t *p, size_t len, ld_transfer_result_t *res)
{
    ld_error_msg_t e;
    if (ld_error_decode(p, len, &e) != LD_OK)
        return LD_ERR_PROTO;
    res->remote_code = e.code;
    copy_str(res->remote_msg, sizeof res->remote_msg, e.msg);
    return LD_ERR_REMOTE;
}

/* ---- Gönderen -------------------------------------------------------- */

/* ACK(acked_type, seq) veya ERROR bekler. */
static int wait_reply(ld_conn_t *c, uint8_t acked_type, uint32_t seq, uint64_t tid,
                      int timeout_ms, ld_transfer_result_t *res)
{
    ld_header_t h;
    const uint8_t *p;
    int r = ld_conn_recv(c, &h, &p, timeout_ms);
    if (r != LD_OK)
        return r;
    if (h.type == LD_PKT_ERROR)
        return take_remote_error(p, h.payload_len, res);
    if (h.type != LD_PKT_ACK)
        return LD_ERR_PROTO;
    ld_ack_t a;
    if (ld_ack_decode(p, h.payload_len, &a) != LD_OK || a.transfer_id != tid ||
        a.acked_type != acked_type || a.acked_seq != seq)
        return LD_ERR_PROTO;
    return LD_OK;
}

/* Gönderim başarısız olduysa (karşı taraf kapattıysa) muhtemelen önce bir
 * ERROR göndermiştir: nedenini kullanıcıya gösterebilmek için kısaca dene. */
/* Yerel iptalde (Ctrl+C / sunucu durdurma) karşı tarafa nedenini bildir.
 * İptal kancası kapatılarak ve kısa zaman aşımıyla, en iyi çaba (best effort). */
static void notify_cancel(ld_conn_t *c, uint64_t tid, uint8_t ref_type)
{
    if (c->s == LD_INVALID_SOCKET)
        return;
    ld_cancel_t saved = c->cancel;
    int saved_tmo     = c->timeout_ms;
    c->cancel.fn  = NULL;
    c->timeout_ms = 1000;
    ld_conn_send_error(c, tid, ref_type, LD_E_CANCELLED, "karşı taraf kapanıyor");
    c->cancel     = saved;
    c->timeout_ms = saved_tmo;
}

static int explain_send_failure(ld_conn_t *c, int err, ld_transfer_result_t *res)
{
    if (err == LD_ERR_CANCELLED)
        return err;
    ld_header_t h;
    const uint8_t *p;
    if (ld_conn_recv(c, &h, &p, 500) == LD_OK && h.type == LD_PKT_ERROR)
        return take_remote_error(p, h.payload_len, res);
    return err;
}

/* Dosyadan tam olarak len bayt oku (kısmi okuma döngüsü). */
static int read_full(ld_file_t *f, uint8_t *buf, size_t len)
{
    while (len > 0) {
        long n = ld_file_read(f, buf, len);
        if (n < 0)
            return LD_ERR_IO;
        if (n == 0)
            return LD_ERR_IO; /* beklenmedik EOF: dosya küçüldü */
        buf += n;
        len -= (size_t)n;
    }
    return LD_OK;
}

int ld_transfer_send_file(const ld_send_opts_t *o, ld_transfer_result_t *res)
{
    memset(res, 0, sizeof *res);
    const int timeout   = o->timeout_ms ? o->timeout_ms : DEFAULT_TIMEOUT_MS;
    const int acc_tmo   = o->accept_timeout_ms ? o->accept_timeout_ms : DEFAULT_ACCEPT_TIMEOUT_MS;
    const uint32_t csz  = o->chunk_size ? o->chunk_size : LD_CHUNK_DEFAULT;

    ld_file_t *f   = NULL;
    uint8_t   *buf = NULL;
    ld_conn_t  c;
    ld_conn_init(&c, LD_INVALID_SOCKET, timeout);
    c.cancel = o->cancel;
    uint64_t tid = 0; /* done: etiketinde güvenle kullanılabilir */
    int r;

    /* Yerel doğrulamalar ağa çıkmadan önce. */
    const char *base = ld_path_basename(o->path);
    copy_str(res->file_name, sizeof res->file_name, base);
    if (csz < LD_CHUNK_MIN || csz > LD_CHUNK_MAX || !ld_filename_is_safe(base, strlen(base))) {
        r = LD_ERR_ARG;
        goto done;
    }

    ld_file_meta_t meta;
    memset(&meta, 0, sizeof meta);
    r = ld_file_open_read(o->path, &f, &meta.file_size, &meta.mtime);
    if (r != LD_OK)
        goto done;

    meta.chunk_size  = csz;
    meta.chunk_count = ld_chunk_count(meta.file_size, csz);
    meta.name_len    = (uint16_t)strlen(base);
    memcpy(meta.name, base, meta.name_len);
    if (meta.chunk_count == UINT32_MAX) {
        r = LD_ERR_ARG;
        goto done;
    }
    if ((r = ld_random_bytes(&meta.transfer_id, sizeof meta.transfer_id)) != LD_OK)
        goto done;
    tid = meta.transfer_id;

    buf = malloc(csz);
    if (!buf) {
        r = LD_ERR_NOMEM;
        goto done;
    }

    c.s = ld_tcp_connect(o->ip, o->port, CONNECT_TIMEOUT_MS, o->local_ip);
    if (c.s == LD_INVALID_SOCKET) {
        r = LD_ERR_IO;
        goto done;
    }
    if ((r = handshake(&c, o->self, res->peer_name)) != LD_OK)
        goto done;

    /* FILE_META → ACK | ERROR */
    uint8_t mbuf[LD_FILE_META_FIXED + LD_MAX_NAME];
    size_t mlen = ld_file_meta_encode(mbuf, sizeof mbuf, &meta);
    uint32_t seq;
    if ((r = ld_conn_send(&c, LD_PKT_FILE_META, mbuf, mlen, NULL, 0, &seq)) != LD_OK)
        goto done;
    if ((r = wait_reply(&c, LD_PKT_FILE_META, seq, meta.transfer_id, acc_tmo, res)) != LD_OK)
        goto done;

    /* FILE_CHUNK × n — okurken SHA-256 artımlı güncellenir (tek geçiş). */
    ld_sha256_ctx sha;
    ld_sha256_init(&sha);
    uint64_t left = meta.file_size;
    for (uint32_t idx = 0; idx < meta.chunk_count; idx++) {
        /* Alıcı aktarım ortasında ERROR göndermiş mi? (ör. disk doldu) */
        int rd = ld_conn_readable(&c);
        if (rd == 1) {
            ld_header_t h;
            const uint8_t *p;
            r = ld_conn_recv(&c, &h, &p, timeout);
            if (r == LD_OK)
                r = h.type == LD_PKT_ERROR ? take_remote_error(p, h.payload_len, res)
                                           : LD_ERR_PROTO;
            goto done;
        } else if (rd < 0) {
            r = LD_ERR_IO;
            goto done;
        }

        size_t n = left < csz ? (size_t)left : csz;
        if (read_full(f, buf, n) != LD_OK) {
            ld_conn_send_error(&c, meta.transfer_id, LD_PKT_FILE_CHUNK, LD_E_CANCELLED,
                               "kaynak dosya okunamadı veya değişti");
            r = LD_ERR_IO;
            goto done;
        }
        ld_sha256_update(&sha, buf, n);

        uint8_t prefix[LD_FILE_CHUNK_FIXED];
        ld_file_chunk_encode_prefix(prefix, meta.transfer_id, idx);
        r = ld_conn_send(&c, LD_PKT_FILE_CHUNK, prefix, sizeof prefix, buf, n, NULL);
        if (r != LD_OK) {
            r = explain_send_failure(&c, r, res);
            goto done;
        }
        left -= n;
        res->bytes += n;
        if (o->progress)
            o->progress(o->user, res->bytes, meta.file_size);
    }

    /* FILE_END → ACK | ERROR(HASH_MISMATCH) */
    ld_file_end_t end;
    end.transfer_id = meta.transfer_id;
    end.total_bytes = res->bytes;
    ld_sha256_final(&sha, end.sha256);
    memcpy(res->sha256, end.sha256, LD_SHA256_SIZE);

    uint8_t ebuf[LD_FILE_END_SIZE];
    ld_file_end_encode(ebuf, sizeof ebuf, &end);
    if ((r = ld_conn_send(&c, LD_PKT_FILE_END, ebuf, sizeof ebuf, NULL, 0, &seq)) != LD_OK) {
        r = explain_send_failure(&c, r, res);
        goto done;
    }
    r = wait_reply(&c, LD_PKT_FILE_END, seq, meta.transfer_id, timeout, res);

done:
    if (r == LD_ERR_CANCELLED)
        notify_cancel(&c, tid, LD_PKT_FILE_CHUNK);
    res->status = r;
    ld_conn_close(&c);
    free(buf);
    ld_file_close(f);
    return r;
}

/* ---- Alıcı ----------------------------------------------------------- */

/* "ad.ext" → "ad (k).ext"; nokta yoksa veya ad noktayla başlıyorsa sona ekler. */
static int make_candidate(char *out, size_t cap, const char *dir, const char *name, int k)
{
    int n;
    if (k == 0) {
        n = snprintf(out, cap, "%s/%s", dir, name);
    } else {
        const char *dot = strrchr(name, '.');
        if (!dot || dot == name)
            n = snprintf(out, cap, "%s/%s (%d)", dir, name, k);
        else
            n = snprintf(out, cap, "%s/%.*s (%d)%s", dir, (int)(dot - name), name, k, dot);
    }
    return (n > 0 && (size_t)n < cap) ? LD_OK : LD_ERR_ARG;
}

/* Hem son adı hem .ldpart adı boş olan ilk adayı seçer ve .ldpart'ı
 * özel (exclusive) olarak oluşturur. */
static int open_unique(const char *dir, const char *name, char final[LD_MAX_PATH],
                       char part[LD_MAX_PATH], ld_file_t **f)
{
    for (int k = 0; k < 1000; k++) {
        if (make_candidate(final, LD_MAX_PATH, dir, name, k) != LD_OK)
            return LD_ERR_ARG;
        int n = snprintf(part, LD_MAX_PATH, "%s.ldpart", final);
        if (n <= 0 || (size_t)n >= LD_MAX_PATH)
            return LD_ERR_ARG;
        if (ld_path_exists(final))
            continue;
        int r = ld_file_create_excl(part, f);
        if (r == LD_OK)
            return LD_OK;
        if (r != LD_ERR_EXISTS)
            return r;
    }
    return LD_ERR_EXISTS;
}

static uint16_t err_to_code(int r)
{
    switch (r) {
    case LD_ERR_NOSPACE: return LD_E_NO_SPACE;
    case LD_ERR_ARG:     return LD_E_BAD_NAME;
    case LD_ERR_PROTO:   return LD_E_PROTOCOL;
    default:             return LD_E_IO_ERROR;
    }
}

/*
 * Tek bir aktarımı (FILE_META alındıktan sonra) yürütür.
 * Dönüş: LD_OK → bağlantı kullanılabilir durumda, bir sonraki META
 * beklenebilir; negatif → bağlantı kapatılmalı.
 */
static int receive_one(ld_conn_t *c, const ld_header_t *mh, const uint8_t *mp,
                       const char *peer_name, const char *peer_ip,
                       const ld_recv_opts_t *o)
{
    ld_transfer_result_t res;
    memset(&res, 0, sizeof res);
    copy_str(res.peer_name, sizeof res.peer_name, peer_name);

    ld_file_t *f = NULL;
    char final[LD_MAX_PATH], part[LD_MAX_PATH];
    part[0] = '\0';
    int keep_conn = 1; /* hata sonrası bağlantı senkron kaldı mı? */
    int r;

    ld_file_meta_t meta;
    if (ld_file_meta_decode(mp, mh->payload_len, &meta) != LD_OK) {
        ld_conn_send_error(c, 0, LD_PKT_FILE_META, LD_E_PROTOCOL, "geçersiz FILE_META");
        r = LD_ERR_PROTO;
        goto fail;
    }
    copy_str(res.file_name, sizeof res.file_name, meta.name);

    if (!ld_filename_is_safe(meta.name, meta.name_len)) {
        ld_conn_send_error(c, meta.transfer_id, LD_PKT_FILE_META, LD_E_BAD_NAME,
                           "güvensiz dosya adı");
        r = LD_ERR_ARG;
        goto fail;
    }

    uint64_t free_bytes = 0;
    if (ld_disk_free(o->dir, &free_bytes) == LD_OK &&
        (meta.file_size > free_bytes || free_bytes - meta.file_size < DISK_MARGIN)) {
        ld_conn_send_error(c, meta.transfer_id, LD_PKT_FILE_META, LD_E_NO_SPACE,
                           "hedefte yeterli disk alanı yok");
        r = LD_ERR_NOSPACE;
        goto fail;
    }

    if (o->accept && !o->accept(o->user, peer_name, peer_ip, &meta)) {
        ld_conn_send_error(c, meta.transfer_id, LD_PKT_FILE_META, LD_E_REJECTED,
                           "alıcı reddetti");
        res.remote_code = LD_E_REJECTED;
        r = LD_ERR_REMOTE;
        goto fail;
    }

    r = open_unique(o->dir, meta.name, final, part, &f);
    if (r != LD_OK) {
        part[0] = '\0'; /* oluşturulmadı: silinecek bir şey yok */
        ld_conn_send_error(c, meta.transfer_id, LD_PKT_FILE_META, err_to_code(r),
                           "hedef dosya oluşturulamadı");
        goto fail;
    }

    if ((r = ld_conn_send_ack(c, meta.transfer_id, LD_PKT_FILE_META, mh->seq)) != LD_OK) {
        keep_conn = 0;
        goto fail;
    }

    ld_sha256_ctx sha;
    ld_sha256_init(&sha);
    uint32_t expect_idx = 0;
    uint64_t received   = 0;

    for (;;) {
        ld_header_t h;
        const uint8_t *p;
        r = ld_conn_recv(c, &h, &p, c->timeout_ms);
        if (r != LD_OK) {
            keep_conn = 0;
            goto fail;
        }

        if (h.type == LD_PKT_FILE_CHUNK) {
            uint64_t tid;
            uint32_t idx;
            const uint8_t *data;
            size_t dlen;
            uint64_t want = meta.file_size - received;
            if (want > meta.chunk_size)
                want = meta.chunk_size;
            if (ld_file_chunk_decode(p, h.payload_len, &tid, &idx, &data, &dlen) != LD_OK ||
                tid != meta.transfer_id || idx != expect_idx || idx >= meta.chunk_count ||
                dlen != want) {
                ld_conn_send_error(c, meta.transfer_id, LD_PKT_FILE_CHUNK, LD_E_PROTOCOL,
                                   "beklenmeyen veya bozuk parça");
                r = LD_ERR_PROTO;
                keep_conn = 0;
                goto fail;
            }
            r = ld_file_write_all(f, data, dlen);
            if (r != LD_OK) {
                ld_conn_send_error(c, meta.transfer_id, LD_PKT_FILE_CHUNK, err_to_code(r),
                                   "diske yazılamadı");
                keep_conn = 0; /* gönderen akışı sürdürüyor; senkron değil */
                goto fail;
            }
            ld_sha256_update(&sha, data, dlen);
            received += dlen;
            expect_idx++;
            res.bytes = received;
            if (o->progress)
                o->progress(o->user, received, meta.file_size);
            continue;
        }

        if (h.type == LD_PKT_FILE_END) {
            ld_file_end_t end;
            if (ld_file_end_decode(p, h.payload_len, &end) != LD_OK ||
                end.transfer_id != meta.transfer_id || expect_idx != meta.chunk_count ||
                received != meta.file_size || end.total_bytes != meta.file_size) {
                ld_conn_send_error(c, meta.transfer_id, LD_PKT_FILE_END, LD_E_PROTOCOL,
                                   "eksik veri veya tutarsız FILE_END");
                r = LD_ERR_PROTO;
                goto fail;
            }
            ld_sha256_final(&sha, res.sha256);
            if (memcmp(res.sha256, end.sha256, LD_SHA256_SIZE) != 0) {
                ld_conn_send_error(c, meta.transfer_id, LD_PKT_FILE_END, LD_E_HASH_MISMATCH,
                                   "SHA-256 uyuşmuyor");
                r = LD_ERR_HASH;
                goto fail;
            }
            if ((r = ld_file_sync(f)) != LD_OK) {
                ld_conn_send_error(c, meta.transfer_id, LD_PKT_FILE_END, LD_E_IO_ERROR,
                                   "diske yazılamadı");
                goto fail;
            }
            ld_file_close(f);
            f = NULL;
            if ((r = ld_file_rename_noreplace(part, final)) != LD_OK) {
                ld_conn_send_error(c, meta.transfer_id, LD_PKT_FILE_END, LD_E_IO_ERROR,
                                   "dosya yerine taşınamadı");
                goto fail;
            }
            part[0] = '\0'; /* artık geçici dosya yok */
            copy_str(res.saved_path, sizeof res.saved_path, final);
            r = ld_conn_send_ack(c, meta.transfer_id, LD_PKT_FILE_END, h.seq);
            res.status = r;
            if (o->on_done)
                o->on_done(o->user, &res);
            return r;
        }

        if (h.type == LD_PKT_ERROR) {
            r = take_remote_error(p, h.payload_len, &res); /* gönderen iptal etti */
            goto fail;
        }

        ld_conn_send_error(c, meta.transfer_id, h.type, LD_E_PROTOCOL, "beklenmeyen paket");
        r = LD_ERR_PROTO;
        keep_conn = 0;
        goto fail;
    }

fail:
    if (r == LD_ERR_CANCELLED)
        notify_cancel(c, meta.transfer_id, LD_PKT_FILE_CHUNK);
    ld_file_close(f);
    if (part[0])
        ld_file_remove(part);
    res.status = r;
    if (o->on_done)
        o->on_done(o->user, &res);
    return keep_conn ? LD_OK : r;
}

/* ---- Pano ------------------------------------------------------------ */

static int handle_clip(ld_conn_t *c, const ld_header_t *h, const uint8_t *p,
                       const char *peer_name, const char *peer_ip, const ld_recv_opts_t *o)
{
    ld_clipboard_t m;
    if (ld_clipboard_decode(p, h->payload_len, &m) != LD_OK) {
        ld_conn_send_error(c, 0, LD_PKT_CLIPBOARD, LD_E_PROTOCOL, "bozuk CLIPBOARD");
        return LD_ERR_PROTO;
    }
    uint16_t code = o->on_clip ? o->on_clip(o->clip_user, peer_name, peer_ip, &m) : LD_E_REJECTED;
    if (code == 0)
        return ld_conn_send_ack(c, m.clip_id, LD_PKT_CLIPBOARD, h->seq);
    const char *msg = code == LD_E_REJECTED  ? "pano senkronu kapalı"
                    : code == LD_E_TOO_LARGE ? "pano içeriği 1 MiB sınırını aşıyor"
                                             : "pano içeriği reddedildi";
    /* Reddetmek bağlantıyı bozmaz: sonraki paketler işlenmeye devam eder. */
    return ld_conn_send_error(c, m.clip_id, LD_PKT_CLIPBOARD, code, msg);
}

int ld_transfer_send_clip(const ld_clip_send_opts_t *o, const ld_clipboard_t *m,
                          ld_transfer_result_t *res)
{
    memset(res, 0, sizeof *res);
    const int timeout = o->timeout_ms ? o->timeout_ms : 5000;
    ld_conn_t c;
    ld_conn_init(&c, ld_tcp_connect(o->ip, o->port, timeout, o->local_ip), timeout);
    c.cancel = o->cancel;

    int r = LD_ERR_IO;
    if (c.s != LD_INVALID_SOCKET && (r = handshake(&c, o->self, res->peer_name)) == LD_OK) {
        uint8_t pre[LD_CLIPBOARD_FIXED];
        ld_clipboard_encode_prefix(pre, sizeof pre, m);
        uint32_t seq;
        r = ld_conn_send(&c, LD_PKT_CLIPBOARD, pre, sizeof pre, m->data, m->data_len, &seq);
        if (r == LD_OK)
            r = wait_reply(&c, LD_PKT_CLIPBOARD, seq, m->clip_id, timeout, res);
        else
            r = explain_send_failure(&c, r, res);
    }
    res->bytes  = m->data_len;
    res->status = r;
    ld_conn_close(&c);
    return r;
}

int ld_transfer_serve_conn(ld_socket_t s, const char *peer_ip, const ld_recv_opts_t *o)
{
    ld_conn_t c;
    ld_conn_init(&c, s, o->timeout_ms ? o->timeout_ms : DEFAULT_TIMEOUT_MS);
    c.cancel = o->cancel;
    char peer_name[LD_MAX_DEVICE_NAME + 1] = "";

    int r = handshake(&c, o->self, peer_name);
    while (r == LD_OK) {
        ld_header_t h;
        const uint8_t *p;
        r = ld_conn_recv(&c, &h, &p, c.timeout_ms);
        if (r == LD_ERR_CLOSED) {
            r = LD_OK; /* gönderen işini bitirip kapattı */
            break;
        }
        if (r != LD_OK)
            break;
        if (h.type == LD_PKT_CLIPBOARD) {
            r = handle_clip(&c, &h, p, peer_name, peer_ip, o);
            continue;
        }
        if (h.type != LD_PKT_FILE_META) {
            ld_conn_send_error(&c, 0, h.type, LD_E_PROTOCOL, "FILE_META bekleniyordu");
            r = LD_ERR_PROTO;
            break;
        }
        r = receive_one(&c, &h, p, peer_name, peer_ip, o);
    }
    c.s = LD_INVALID_SOCKET; /* soket çağıranındır: yalnız tamponu bırak */
    ld_conn_close(&c);
    return r;
}
