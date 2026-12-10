/*
 * server.h — Eşzamanlı alıcı: kabul (accept) iş parçacığı + sabit boyutlu
 * işçi havuzu (worker pool).
 *
 *   acceptor ──push(job)──▶ [ld_queue, sınırlı] ──pop──▶ worker × N
 *                                                         └─ ld_transfer_serve_conn
 *
 * - Aynı anda en fazla N bağlantıya hizmet edilir; fazlası kuyrukta, kuyruk
 *   da doluysa işletim sisteminin listen backlog'unda bekler (geri basınç).
 * - ld_server_stop(): yeni bağlantı kabulünü durdurur, kuyruktaki işleri
 *   hizmet vermeden kapatır, etkin soketlere shutdown uygular (bloklanmış
 *   recv/send hemen döner; alıcı .ldpart'ı temizler) ve tüm iş
 *   parçacıklarını join eder.
 */
#ifndef LD_NET_SERVER_H
#define LD_NET_SERVER_H

#include <stdint.h>

#include "net/transfer.h"

#define LD_SERVER_DEFAULT_WORKERS 4
#define LD_SERVER_MAX_WORKERS     32

typedef struct {
    const char    *bind_ip;   /* NULL → tüm arayüzler */
    uint16_t       port;      /* 0 → OS seçer */
    int            workers;   /* 0 → LD_SERVER_DEFAULT_WORKERS */
    int            queue_len; /* 0 → 2 × workers */
    ld_recv_opts_t recv;      /* işçiler arasında paylaşılır: callback'ler thread-safe olmalı */
} ld_server_config_t;

typedef struct ld_server ld_server_t;

int      ld_server_start(const ld_server_config_t *cfg, ld_server_t **out);
uint16_t ld_server_port(const ld_server_t *s);
int      ld_server_active(ld_server_t *s); /* hizmet verilen bağlantı sayısı */
void     ld_server_stop(ld_server_t *s);   /* join + free; NULL güvenli */

#endif /* LD_NET_SERVER_H */
