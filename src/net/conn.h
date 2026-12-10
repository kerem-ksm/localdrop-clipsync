/*
 * conn.h — TCP üzerinde LDCS çerçeveleme (framing).
 *
 * - Kısmi yazma: ld_send_all, sendv'nin döndürdüğü bayt sayısına göre
 *   iovec dizisini ilerleterek tamamı gidene kadar döner.
 * - Kısmi okuma: ld_recv_all, istenen bayt sayısı dolana kadar döner.
 * - Zaman aşımı "boşta kalma" süresidir: her bekleme için ayrı uygulanır,
 *   böylece büyük aktarımlar toplam süreye takılmaz.
 * - Alım tamponu bağlantı başına bir kez ayrılır ve yalnız gerektiğinde
 *   büyür (üst sınır LD_MAX_PAYLOAD); paket başına malloc yoktur.
 */
#ifndef LD_NET_CONN_H
#define LD_NET_CONN_H

#include <stddef.h>
#include <stdint.h>

#include "core/protocol.h"
#include "platform/platform.h"

/* İptal kancası: fn(ctx) != 0 dönerse bekleyen G/Ç LD_ERR_CANCELLED ile
 * biter. fn NULL ise iptal yoktur. En geç ~200 ms'de bir yoklanır. */
typedef struct {
    int (*fn)(void *ctx);
    void *ctx;
} ld_cancel_t;

typedef struct {
    ld_socket_t s;
    uint32_t    tx_seq;
    uint8_t    *buf;
    size_t      cap;
    int         timeout_ms;
    ld_cancel_t cancel;
} ld_conn_t;

int ld_send_all(ld_socket_t s, const ld_iovec_t *iov, int iovcnt, int timeout_ms,
                const ld_cancel_t *cancel);
int ld_recv_all(ld_socket_t s, void *buf, size_t len, int timeout_ms,
                const ld_cancel_t *cancel);

void ld_conn_init(ld_conn_t *c, ld_socket_t s, int timeout_ms);
/* Soketi kapatır ve tamponu serbest bırakır. Birden çok kez çağrılabilir. */
void ld_conn_close(ld_conn_t *c);

/* payload = a || b (b NULL olabilir). Başlık + a + b tek sendv ile gider;
 * CRC iki parça üzerinden zincirlenerek hesaplanır (kopya yok). */
int ld_conn_send(ld_conn_t *c, uint8_t type, const void *a, size_t alen,
                 const void *b, size_t blen, uint32_t *seq_out);

/* Bir paket okur ve doğrular (başlık + payload CRC). *payload, bir sonraki
 * ld_conn_recv çağrısına kadar geçerlidir. */
int ld_conn_recv(ld_conn_t *c, ld_header_t *h, const uint8_t **payload,
                 int timeout_ms);

/* Okunacak veri var mı? 1/0, <0 hata. Bloklamaz. */
int ld_conn_readable(ld_conn_t *c);

int ld_conn_send_ack(ld_conn_t *c, uint64_t transfer_id, uint8_t acked_type,
                     uint32_t acked_seq);
int ld_conn_send_error(ld_conn_t *c, uint64_t transfer_id, uint8_t ref_type,
                       uint16_t code, const char *msg);

#endif /* LD_NET_CONN_H */
