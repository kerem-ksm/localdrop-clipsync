/*
 * dedup.h — ClipSync döngü (ping-pong) önleme ve filtreleme. Saf mantık:
 * G/Ç, saat veya kilit yok (zaman çağırandan gelir) → birim testi kolay.
 *
 * Tutulan durum:
 *   last_hash / last_ms : en son senkronize edilen (gönderilen YA DA panoya
 *                         uygulanan) içeriğin SHA-256'sı ve zaman damgası
 *   recent[]            : son görülen (origin_id, clip_id) çiftleri (halka)
 *
 * Döngü neden oluşmaz: A metni gönderir → B uygular ve last_hash'i ÖNCE
 * günceller → B'nin izleyicisi "değişiklik" görür ama hash == last_hash →
 * gönderilmez. Ayrıca kendi origin_id'li paketler ve aynı (origin, clip_id)
 * ikinci kez gelirse düşürülür.
 */
#ifndef LD_CLIPBOARD_DEDUP_H
#define LD_CLIPBOARD_DEDUP_H

#include <stddef.h>
#include <stdint.h>

#include "core/protocol.h"

#define LD_CLIP_MAX_BYTES       (1u << 20) /* uygulama politikası: 1 MiB */
#define LD_CLIP_MIN_INTERVAL_MS 150u       /* yayınlar arası en kısa süre */
#define LD_CLIP_RECENT          64

typedef enum {
    LD_CLIP_SEND = 0,     /* yerel: yayınla */
    LD_CLIP_APPLY = 0,    /* uzak: panoya yaz */
    LD_CLIP_SKIP_EMPTY,   /* boş içerik */
    LD_CLIP_SKIP_SAME,    /* son senkronize içerikle aynı (yankı dahil) */
    LD_CLIP_SKIP_TOOBIG,  /* > LD_CLIP_MAX_BYTES */
    LD_CLIP_SKIP_RATE,    /* çok sık; çağıran sonraki yoklamada yeniden dener */
    LD_CLIP_DROP_SELF,    /* origin_id == kendimiz */
    LD_CLIP_DROP_DUP,     /* (origin_id, clip_id) zaten görüldü */
    LD_CLIP_DROP_BADHASH, /* sha256 veriyle uyuşmuyor */
    LD_CLIP_DROP_FORMAT,  /* metin değil ya da geçersiz UTF-8 / NUL içeriyor */
} ld_clip_verdict_t;

typedef struct {
    uint8_t  self_id[LD_DEVICE_ID_SIZE];
    uint8_t  last_hash[32];
    int      has_last;
    uint64_t last_ms;      /* son senkronizasyon anı */
    uint64_t last_send_ms; /* son yerel yayın anı (hız sınırı) */
    uint64_t next_clip_id;
    struct {
        uint8_t  origin[LD_DEVICE_ID_SIZE];
        uint64_t clip_id;
    } recent[LD_CLIP_RECENT];
    size_t recent_n, recent_pos;
} ld_clip_dedup_t;

void ld_clip_dedup_init(ld_clip_dedup_t *d, const uint8_t self_id[LD_DEVICE_ID_SIZE],
                        uint64_t first_clip_id);

/* Yerel pano değişikliği. SEND ise *out doldurulur (clip_id, origin_id,
 * format, sha256, data) ve durum "gönderildi" olarak güncellenir. */
ld_clip_verdict_t ld_clip_dedup_local(ld_clip_dedup_t *d, const uint8_t *data, size_t len,
                                      uint64_t now_ms, ld_clipboard_t *out);

/* Gelen CLIPBOARD paketi. APPLY ise durum "uygulandı" olarak güncellenir:
 * çağıran panoya yazmadan ÖNCE bu fonksiyonu (aynı kilit altında) çağırmalı. */
ld_clip_verdict_t ld_clip_dedup_remote(ld_clip_dedup_t *d, const ld_clipboard_t *m,
                                       uint64_t now_ms);

const char *ld_clip_verdict_str(ld_clip_verdict_t v);

#endif /* LD_CLIPBOARD_DEDUP_H */
