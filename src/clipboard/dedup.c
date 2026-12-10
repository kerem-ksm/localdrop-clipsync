#include "dedup.h"

#include <string.h>

#include "core/sha256.h"

void ld_clip_dedup_init(ld_clip_dedup_t *d, const uint8_t self_id[LD_DEVICE_ID_SIZE],
                        uint64_t first_clip_id)
{
    memset(d, 0, sizeof *d);
    memcpy(d->self_id, self_id, LD_DEVICE_ID_SIZE);
    d->next_clip_id = first_clip_id ? first_clip_id : 1;
}

static int seen(const ld_clip_dedup_t *d, const uint8_t origin[LD_DEVICE_ID_SIZE], uint64_t id)
{
    for (size_t i = 0; i < d->recent_n; i++)
        if (d->recent[i].clip_id == id && !memcmp(d->recent[i].origin, origin, LD_DEVICE_ID_SIZE))
            return 1;
    return 0;
}

static void remember(ld_clip_dedup_t *d, const uint8_t origin[LD_DEVICE_ID_SIZE], uint64_t id)
{
    memcpy(d->recent[d->recent_pos].origin, origin, LD_DEVICE_ID_SIZE);
    d->recent[d->recent_pos].clip_id = id;
    d->recent_pos = (d->recent_pos + 1) % LD_CLIP_RECENT;
    if (d->recent_n < LD_CLIP_RECENT)
        d->recent_n++;
}

static void mark_synced(ld_clip_dedup_t *d, const uint8_t hash[32], uint64_t now_ms)
{
    memcpy(d->last_hash, hash, 32);
    d->has_last = 1;
    d->last_ms  = now_ms;
}

ld_clip_verdict_t ld_clip_dedup_local(ld_clip_dedup_t *d, const uint8_t *data, size_t len,
                                      uint64_t now_ms, ld_clipboard_t *out)
{
    if (len == 0)
        return LD_CLIP_SKIP_EMPTY;
    if (len > LD_CLIP_MAX_BYTES)
        return LD_CLIP_SKIP_TOOBIG;
    if (!ld_utf8_valid(data, len) || memchr(data, 0, len))
        return LD_CLIP_DROP_FORMAT; /* karşı taraf zaten reddederdi */

    uint8_t h[32];
    ld_sha256(data, len, h);
    if (d->has_last && !memcmp(h, d->last_hash, 32))
        return LD_CLIP_SKIP_SAME;
    /* İçerik farklı ama çok yakın zamanda yayın yaptık: durumu DEĞİŞTİRMEDEN
     * reddet; bir sonraki yoklama aynı içeriği yeniden sunar. */
    if (d->last_send_ms && now_ms - d->last_send_ms < LD_CLIP_MIN_INTERVAL_MS)
        return LD_CLIP_SKIP_RATE;

    memset(out, 0, sizeof *out);
    out->clip_id = d->next_clip_id++;
    memcpy(out->origin_id, d->self_id, LD_DEVICE_ID_SIZE);
    out->format = LD_CLIP_FMT_TEXT_UTF8;
    memcpy(out->sha256, h, 32);
    out->data     = data;
    out->data_len = len;

    mark_synced(d, h, now_ms);
    d->last_send_ms = now_ms;
    remember(d, d->self_id, out->clip_id);
    return LD_CLIP_SEND;
}

ld_clip_verdict_t ld_clip_dedup_remote(ld_clip_dedup_t *d, const ld_clipboard_t *m,
                                       uint64_t now_ms)
{
    if (!memcmp(m->origin_id, d->self_id, LD_DEVICE_ID_SIZE))
        return LD_CLIP_DROP_SELF;
    if (seen(d, m->origin_id, m->clip_id))
        return LD_CLIP_DROP_DUP;
    if (m->format != LD_CLIP_FMT_TEXT_UTF8)
        return LD_CLIP_DROP_FORMAT;
    if (m->data_len == 0)
        return LD_CLIP_SKIP_EMPTY;
    if (m->data_len > LD_CLIP_MAX_BYTES)
        return LD_CLIP_SKIP_TOOBIG;

    uint8_t h[32];
    ld_sha256(m->data, m->data_len, h);
    if (memcmp(h, m->sha256, 32) != 0)
        return LD_CLIP_DROP_BADHASH;
    if (!ld_utf8_valid(m->data, m->data_len) || memchr(m->data, 0, m->data_len))
        return LD_CLIP_DROP_FORMAT;

    remember(d, m->origin_id, m->clip_id); /* aynı paket tekrar gelirse DUP */
    if (d->has_last && !memcmp(h, d->last_hash, 32))
        return LD_CLIP_SKIP_SAME; /* zaten bizde: yazmaya gerek yok */

    mark_synced(d, h, now_ms);
    return LD_CLIP_APPLY;
}

const char *ld_clip_verdict_str(ld_clip_verdict_t v)
{
    switch (v) {
    case LD_CLIP_SEND:         return "gönder/uygula";
    case LD_CLIP_SKIP_EMPTY:   return "boş";
    case LD_CLIP_SKIP_SAME:    return "değişmedi";
    case LD_CLIP_SKIP_TOOBIG:  return "1 MiB sınırını aşıyor";
    case LD_CLIP_SKIP_RATE:    return "çok sık";
    case LD_CLIP_DROP_SELF:    return "kendi paketimiz";
    case LD_CLIP_DROP_DUP:     return "yinelenen paket";
    case LD_CLIP_DROP_BADHASH: return "SHA-256 uyuşmuyor";
    case LD_CLIP_DROP_FORMAT:  return "desteklenmeyen biçim / geçersiz UTF-8";
    }
    return "?";
}
