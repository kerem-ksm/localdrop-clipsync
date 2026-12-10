/*
 * transfer.h — TCP dosya aktarım motoru (PROTOCOL.md §5).
 *
 *   S → R  DISCOVERY(ANNOUNCE)      el sıkışma (iki yönlü)
 *   S → R  FILE_META
 *   R → S  ACK(FILE_META) | ERROR(REJECTED/NO_SPACE/BAD_NAME/…)
 *   S → R  FILE_CHUNK × n           64 KiB, ACK beklemeden akış hâlinde
 *   S → R  FILE_END (SHA-256)
 *   R → S  ACK(FILE_END) | ERROR(HASH_MISMATCH/…)
 *
 * Bellek kullanımı dosya boyutundan bağımsızdır: gönderende bir chunk
 * tamponu, alıcıda bağlantının yeniden kullanılan paket tamponu.
 * Her iki taraf SHA-256'yı veri akarken artımlı hesaplar (tek geçiş).
 */
#ifndef LD_NET_TRANSFER_H
#define LD_NET_TRANSFER_H

#include <stdint.h>

#include "core/protocol.h"
#include "net/conn.h"
#include "platform/platform.h"

#define LD_MAX_PATH 2048

typedef struct {
    uint8_t  device_id[LD_DEVICE_ID_SIZE];
    char     name[LD_MAX_DEVICE_NAME + 1];
    uint16_t tcp_port; /* dinlenen port (gönderen için 0 olabilir) */
} ld_identity_t;

typedef void (*ld_progress_fn)(void *user, uint64_t done, uint64_t total);

typedef struct {
    int      status;      /* LD_OK veya ld_err_t */
    uint16_t remote_code; /* status == LD_ERR_REMOTE ise karşının ERROR kodu */
    char     remote_msg[LD_MAX_ERROR_MSG + 1];
    char     peer_name[LD_MAX_DEVICE_NAME + 1];
    char     file_name[LD_MAX_NAME + 1];
    char     saved_path[LD_MAX_PATH]; /* alıcı: son dosya yolu */
    uint64_t bytes;
    uint8_t  sha256[LD_SHA256_SIZE];
} ld_transfer_result_t;

/* ---- Gönderen -------------------------------------------------------- */

typedef struct {
    const ld_identity_t *self;
    const char *ip;
    uint16_t    port;
    const char *path;              /* UTF-8 */
    const char *local_ip;          /* NULL → varsayılan; --iface ile kaynak adres */
    uint32_t    chunk_size;        /* 0 → LD_CHUNK_DEFAULT (64 KiB) */
    int         timeout_ms;        /* boşta kalma; 0 → 30000 */
    int         accept_timeout_ms; /* ACK(FILE_META) için; 0 → 120000 (kullanıcı onayı) */
    ld_progress_fn progress;
    void       *user;
    ld_cancel_t cancel;            /* ör. Ctrl+C ile gönderimi kes */
} ld_send_opts_t;

int ld_transfer_send_file(const ld_send_opts_t *o, ld_transfer_result_t *res);

/* ---- Alıcı ----------------------------------------------------------- */

/* 1 döndürürse kabul edilir. NULL ise her aktarım kabul edilir. */
typedef int (*ld_accept_fn)(void *user, const char *peer_name, const char *peer_ip,
                            const ld_file_meta_t *meta);
typedef void (*ld_done_fn)(void *user, const ld_transfer_result_t *res);
/* Gelen CLIPBOARD paketi (çözülmüş, SHA doğrulanmamış). 0 → ACK; aksi halde
 * dönen LD_E_* koduyla ERROR yanıtlanır. NULL ise pano reddedilir. */
typedef uint16_t (*ld_clip_fn)(void *user, const char *peer_name, const char *peer_ip,
                               const ld_clipboard_t *m);

typedef struct {
    const ld_identity_t *self;
    const char  *dir;        /* indirme klasörü (var olmalı) */
    int          timeout_ms; /* 0 → 30000 */
    ld_accept_fn accept;
    ld_progress_fn progress;
    ld_done_fn   on_done;    /* her aktarım sonunda (başarılı/başarısız) */
    ld_clip_fn   on_clip;    /* ClipSync kapalıysa NULL */
    void        *user;
    void        *clip_user;  /* on_clip'in user argümanı */
    ld_cancel_t  cancel;     /* sunucu durdurulurken etkin aktarımları keser */
} ld_recv_opts_t;

/* ---- Pano gönderimi -------------------------------------------------- */

typedef struct {
    const ld_identity_t *self;
    const char *ip;
    uint16_t    port;
    const char *local_ip;   /* --iface */
    int         timeout_ms; /* 0 → 5000 */
    ld_cancel_t cancel;
} ld_clip_send_opts_t;

/* Kısa ömürlü bağlantı: connect → el sıkışma → CLIPBOARD → ACK/ERROR. */
int ld_transfer_send_clip(const ld_clip_send_opts_t *o, const ld_clipboard_t *m,
                          ld_transfer_result_t *res);

/* Kabul edilmiş tek bir bağlantıya hizmet eder: el sıkışma, ardından karşı
 * taraf bağlantıyı kapatana dek FILE_META'larla başlayan aktarımlar.
 * Soketi KAPATMAZ (sahibi çağırandır; bkz. server.c'deki kapanış sırası).
 * Karşı taraf düzgün kapattıysa LD_OK.
 * Callback'ler bu fonksiyonu çağıran iş parçacığında çalışır; birden çok
 * işçi aynı opts ile eşzamanlı çağırabilir → callback'ler thread-safe olmalı. */
int ld_transfer_serve_conn(ld_socket_t s, const char *peer_ip, const ld_recv_opts_t *o);

#endif /* LD_NET_TRANSFER_H */
