#include "clipsync.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/error.h"
#include "platform/platform.h"

#define DEFAULT_POLL_MS 300
#define SEND_TIMEOUT_MS 3000

/* ---- Arka uçlar ------------------------------------------------------ */

static int sys_get(void *ctx, char **out, size_t *len, size_t max)
{
    (void)ctx;
    return ld_clip_get_text(out, len, max);
}
static int sys_set(void *ctx, const char *t, size_t n)
{
    (void)ctx;
    return ld_clip_set_text(t, n);
}
static uint64_t sys_seq(void *ctx)
{
    (void)ctx;
    return ld_clip_sequence();
}

void ld_clip_backend_system(ld_clip_backend_t *b)
{
    memset(b, 0, sizeof *b);
    b->name     = ld_clip_backend();
    b->get      = sys_get;
    b->set      = sys_set;
    b->sequence = sys_seq;
}

static int file_get(void *ctx, char **out, size_t *len, size_t max)
{
    *out = NULL;
    *len = 0;
    ld_file_t *f;
    uint64_t size;
    if (ld_file_open_read(ctx, &f, &size, NULL) != LD_OK)
        return LD_ERR_NOTFOUND;
    if (size > max) {
        ld_file_close(f);
        return LD_ERR_TOOBIG;
    }
    char *buf = malloc((size_t)size + 1);
    size_t n = 0;
    int r = buf ? LD_OK : LD_ERR_NOMEM;
    while (r == LD_OK && n < size) {
        long got = ld_file_read(f, buf + n, (size_t)size - n);
        if (got <= 0)
            break; /* dosya bu arada kısaldı: okunanla yetin */
        n += (size_t)got;
    }
    ld_file_close(f);
    if (r != LD_OK)
        return r;
    size_t i0 = 0; /* UTF-8 BOM'u at (ör. PowerShell 5.1 Set-Content -Encoding utf8) */
    if (n >= 3 && (uint8_t)buf[0] == 0xEF && (uint8_t)buf[1] == 0xBB && (uint8_t)buf[2] == 0xBF)
        i0 = 3;
    size_t j = 0; /* CRLF → LF: sistem panosuyla aynı normalizasyon */
    for (size_t i = i0; i < n; i++) {
        if (buf[i] == '\r' && i + 1 < n && buf[i + 1] == '\n')
            continue;
        buf[j++] = buf[i];
    }
    buf[j] = '\0';
    *out = buf;
    *len = j;
    return LD_OK;
}

/* Geçici dosyaya yaz, sonra yerine koy: okuyan taraf yarım içerik görmez. */
static int file_set(void *ctx, const char *t, size_t n)
{
    const char *path = ctx;
    char tmp[LD_MAX_PATH];
    if ((size_t)snprintf(tmp, sizeof tmp, "%s.tmp", path) >= sizeof tmp)
        return LD_ERR_ARG;
    ld_file_remove(tmp);
    ld_file_t *f;
    int r = ld_file_create_excl(tmp, &f);
    if (r != LD_OK)
        return r;
    r = ld_file_write_all(f, t, n);
    ld_file_close(f);
    if (r == LD_OK) {
        ld_file_remove(path);
        r = ld_file_rename_noreplace(tmp, path);
    }
    if (r != LD_OK)
        ld_file_remove(tmp);
    return r;
}

static uint64_t file_seq(void *ctx)
{
    (void)ctx;
    return 0;
}

int ld_clip_backend_file(ld_clip_backend_t *b, const char *path)
{
    memset(b, 0, sizeof *b);
    size_t n = strlen(path) + 1;
    char *p = malloc(n);
    if (!p)
        return LD_ERR_NOMEM;
    memcpy(p, path, n);
    b->name     = "dosya";
    b->get      = file_get;
    b->set      = file_set;
    b->sequence = file_seq;
    b->ctx      = p;
    return LD_OK;
}

void ld_clip_backend_free(ld_clip_backend_t *b)
{
    if (b && b->get == file_get) {
        free(b->ctx);
        b->ctx = NULL;
    }
}

/* ---- Motor ----------------------------------------------------------- */

struct ld_clipsync {
    ld_clipsync_config_t cfg;
    ld_clip_dedup_t      dedup;   /* lock altında */
    ld_mutex_t          *lock;    /* dedup + pano okuma/yazma */
    ld_mutex_t          *stop_lock;
    ld_cond_t           *stop_cv;
    int                  stop;
    ld_thread_t         *watcher;
};

static int stopping(void *ctx)
{
    ld_clipsync_t *e = ctx;
    ld_mutex_lock(e->stop_lock);
    int v = e->stop;
    ld_mutex_unlock(e->stop_lock);
    return v;
}

static void emit(ld_clipsync_t *e, ld_clipsync_event_t ev, const char *peer, size_t n,
                 const char *detail)
{
    if (e->cfg.on_event)
        e->cfg.on_event(e->cfg.user, ev, peer, n, detail);
}

static void send_one(ld_clipsync_t *e, const char *ip, uint16_t port, const char *label,
                     const ld_clipboard_t *m)
{
    ld_clip_send_opts_t o;
    memset(&o, 0, sizeof o);
    o.self       = e->cfg.self;
    o.ip         = ip;
    o.port       = port;
    o.local_ip   = e->cfg.local_ip;
    o.timeout_ms = SEND_TIMEOUT_MS;
    o.cancel.fn  = stopping;
    o.cancel.ctx = e;
    ld_transfer_result_t res;
    int r = ld_transfer_send_clip(&o, m, &res);
    const char *who = res.peer_name[0] ? res.peer_name : label;
    if (r == LD_OK)
        emit(e, LD_CLIPEV_SENT, who, m->data_len, NULL);
    else
        emit(e, LD_CLIPEV_SEND_FAILED, who, m->data_len,
             r == LD_ERR_REMOTE ? ld_error_code_name(res.remote_code) : ld_strerror(r));
}

static void broadcast(ld_clipsync_t *e, const ld_clipboard_t *m)
{
    if (e->cfg.disc) {
        ld_peer_t peers[LD_MAX_PEERS];
        size_t n = ld_discovery_peers(e->cfg.disc, peers, LD_MAX_PEERS);
        for (size_t i = 0; i < n && !stopping(e); i++)
            if (peers[i].caps & LD_CAP_CLIP_TEXT)
                send_one(e, peers[i].ip, peers[i].tcp_port, peers[i].name, m);
    } else {
        for (int i = 0; i < e->cfg.n_static && !stopping(e); i++) {
            char label[64];
            snprintf(label, sizeof label, "%s:%u", e->cfg.static_peers[i].ip,
                     e->cfg.static_peers[i].port);
            send_one(e, e->cfg.static_peers[i].ip, e->cfg.static_peers[i].port, label, m);
        }
    }
}

static void watcher_main(void *arg)
{
    ld_clipsync_t *e = arg;
    const ld_clip_backend_t *b = &e->cfg.backend;
    const int poll = e->cfg.poll_ms > 0 ? e->cfg.poll_ms : DEFAULT_POLL_MS;
    uint64_t last_seq = 0;
    int first = 1, warned_big = 0;

    for (;;) {
        ld_mutex_lock(e->stop_lock);
        if (!e->stop && !first)
            ld_cond_wait(e->stop_cv, e->stop_lock, poll);
        int stop = e->stop;
        ld_mutex_unlock(e->stop_lock);
        if (stop)
            break;

        uint64_t seq = b->sequence(b->ctx);
        if (!first && seq != 0 && seq == last_seq)
            continue; /* Windows: sayaç değişmedi → içeriği okumaya gerek yok */

        char *txt = NULL;
        size_t len = 0;
        ld_clipboard_t m;
        ld_clip_verdict_t v = LD_CLIP_SKIP_EMPTY;

        ld_mutex_lock(e->lock);
        int r = b->get(b->ctx, &txt, &len, LD_CLIP_MAX_BYTES);
        if (r == LD_OK)
            v = ld_clip_dedup_local(&e->dedup, (const uint8_t *)txt, len, ld_time_ms(), &m);
        else if (r == LD_ERR_TOOBIG)
            v = LD_CLIP_SKIP_TOOBIG;
        ld_mutex_unlock(e->lock);

        if (v != LD_CLIP_SKIP_RATE && r != LD_ERR_IO)
            last_seq = seq; /* meşgul pano / hız sınırı: sonra yeniden dene */
        if (v == LD_CLIP_SKIP_TOOBIG) {
            if (!warned_big)
                emit(e, LD_CLIPEV_SKIPPED, NULL, 0, ld_clip_verdict_str(v));
            warned_big = 1;
        } else if (v == LD_CLIP_SEND) {
            warned_big = 0;
            /* Başlangıçtaki içerik yalnız "senkronize" sayılır, yayınlanmaz:
             * yalnız DEĞİŞİKLİKLER gönderilir. */
            if (!first)
                broadcast(e, &m);
        }
        free(txt);
        first = 0;
    }
}

uint16_t ld_clipsync_on_packet(void *engine, const char *peer_name, const char *peer_ip,
                               const ld_clipboard_t *m)
{
    (void)peer_ip;
    ld_clipsync_t *e = engine;
    const ld_clip_backend_t *b = &e->cfg.backend;

    ld_mutex_lock(e->lock);
    ld_clip_verdict_t v = ld_clip_dedup_remote(&e->dedup, m, ld_time_ms());
    int r = LD_OK;
    if (v == LD_CLIP_APPLY)
        r = b->set(b->ctx, (const char *)m->data, m->data_len);
    ld_mutex_unlock(e->lock);

    switch (v) {
    case LD_CLIP_APPLY:
        if (r != LD_OK) {
            emit(e, LD_CLIPEV_DROPPED, peer_name, m->data_len, "panoya yazılamadı");
            return LD_E_IO_ERROR;
        }
        emit(e, LD_CLIPEV_APPLIED, peer_name, m->data_len, NULL);
        return 0;
    case LD_CLIP_SKIP_SAME:
    case LD_CLIP_DROP_DUP:
    case LD_CLIP_DROP_SELF:
    case LD_CLIP_SKIP_EMPTY:
    case LD_CLIP_SKIP_RATE:
        return 0; /* zararsız: zaten güncel */
    case LD_CLIP_SKIP_TOOBIG:
        emit(e, LD_CLIPEV_DROPPED, peer_name, m->data_len, ld_clip_verdict_str(v));
        return LD_E_TOO_LARGE;
    case LD_CLIP_DROP_BADHASH:
        emit(e, LD_CLIPEV_DROPPED, peer_name, m->data_len, ld_clip_verdict_str(v));
        return LD_E_HASH_MISMATCH;
    case LD_CLIP_DROP_FORMAT:
        emit(e, LD_CLIPEV_DROPPED, peer_name, m->data_len, ld_clip_verdict_str(v));
        return LD_E_PROTOCOL;
    }
    return LD_E_PROTOCOL;
}

static void destroy(ld_clipsync_t *e)
{
    ld_cond_destroy(e->stop_cv);
    ld_mutex_destroy(e->stop_lock);
    ld_mutex_destroy(e->lock);
    free(e);
}

int ld_clipsync_start(const ld_clipsync_config_t *cfg, ld_clipsync_t **out)
{
    if (!cfg || !out || !cfg->self || !cfg->backend.get || !cfg->backend.set ||
        !cfg->backend.sequence)
        return LD_ERR_ARG;
    ld_clipsync_t *e = calloc(1, sizeof *e);
    if (!e)
        return LD_ERR_NOMEM;
    e->cfg       = *cfg;
    e->lock      = ld_mutex_create();
    e->stop_lock = ld_mutex_create();
    e->stop_cv   = ld_cond_create();
    if (!e->lock || !e->stop_lock || !e->stop_cv) {
        destroy(e);
        return LD_ERR_NOMEM;
    }
    uint64_t first_id;
    ld_random_bytes(&first_id, sizeof first_id);
    ld_clip_dedup_init(&e->dedup, cfg->self->device_id, (first_id >> 1) | 1u);
    if (ld_thread_start(&e->watcher, watcher_main, e) != LD_OK) {
        destroy(e);
        return LD_ERR_IO;
    }
    *out = e;
    return LD_OK;
}

void ld_clipsync_stop(ld_clipsync_t *e)
{
    if (!e)
        return;
    ld_mutex_lock(e->stop_lock);
    e->stop = 1;
    ld_cond_broadcast(e->stop_cv);
    ld_mutex_unlock(e->stop_lock);
    ld_thread_join(e->watcher);
    destroy(e);
}
