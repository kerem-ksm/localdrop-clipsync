/*
 * clipsync.h — Pano senkronizasyon motoru.
 *
 *   izleyici iş parçacığı ── poll_ms ──▶ backend.get ─▶ dedup_local ─▶ eşlere CLIPBOARD
 *   sunucu işçisi (gelen) ──▶ ld_clipsync_on_packet ─▶ dedup_remote ─▶ backend.set
 *
 * Yerel okuma+karar ve uzak karar+yazma AYNI kilit altında yapılır: aksi
 * halde izleyici, uygulanmak üzere olan içerikten önceki eski metni
 * "değişiklik" sanıp geri gönderebilirdi.
 *
 * Arka uç soyutlaması sayesinde tek makinede test mümkündür: bir örnek
 * sistem panosunu, diğeri bir metin dosyasını "pano" olarak kullanır.
 */
#ifndef LD_CLIPBOARD_CLIPSYNC_H
#define LD_CLIPBOARD_CLIPSYNC_H

#include <stddef.h>
#include <stdint.h>

#include "clipboard/dedup.h"
#include "net/discovery.h"
#include "net/transfer.h"

typedef struct {
    const char *name;
    int      (*get)(void *ctx, char **out, size_t *len, size_t max); /* ld_clip_get_text anlamı */
    int      (*set)(void *ctx, const char *txt, size_t len);
    uint64_t (*sequence)(void *ctx); /* 0 → desteklenmiyor, her yoklamada oku */
    void      *ctx;
} ld_clip_backend_t;

/* Sistem panosu (platform katmanı). */
void ld_clip_backend_system(ld_clip_backend_t *b);
/* Bir UTF-8 metin dosyası "pano" gibi davranır (test / tek makine). */
int  ld_clip_backend_file(ld_clip_backend_t *b, const char *path);
void ld_clip_backend_free(ld_clip_backend_t *b);

typedef enum {
    LD_CLIPEV_SENT = 1,   /* yerel değişiklik bir eşe iletildi */
    LD_CLIPEV_SEND_FAILED,
    LD_CLIPEV_APPLIED,    /* uzaktan gelen içerik panoya yazıldı */
    LD_CLIPEV_DROPPED,    /* uzak paket reddedildi (detail = neden) */
    LD_CLIPEV_SKIPPED,    /* yerel değişiklik gönderilmedi (ör. 1 MiB üstü) */
} ld_clipsync_event_t;

typedef void (*ld_clipsync_event_fn)(void *user, ld_clipsync_event_t ev, const char *peer,
                                     size_t bytes, const char *detail);

typedef struct {
    char     ip[LD_IP_STRLEN];
    uint16_t port;
} ld_clip_peer_t;

typedef struct {
    const ld_identity_t *self;
    ld_clip_backend_t    backend;
    ld_discovery_t      *disc;          /* CLIP_TEXT yetenekli eşler buradan */
    const ld_clip_peer_t *static_peers; /* disc NULL ise (testler) */
    int                  n_static;
    const char          *local_ip;      /* --iface */
    int                  poll_ms;       /* 0 → 300 */
    ld_clipsync_event_fn on_event;      /* farklı iş parçacıklarından çağrılır */
    void                *user;
} ld_clipsync_config_t;

typedef struct ld_clipsync ld_clipsync_t;

int  ld_clipsync_start(const ld_clipsync_config_t *cfg, ld_clipsync_t **out);
void ld_clipsync_stop(ld_clipsync_t *e); /* join + free; NULL güvenli */

/* ld_recv_opts_t.on_clip olarak verilir (clip_user = motor). Thread-safe. */
uint16_t ld_clipsync_on_packet(void *engine, const char *peer_name, const char *peer_ip,
                               const ld_clipboard_t *m);

#endif /* LD_CLIPBOARD_CLIPSYNC_H */
