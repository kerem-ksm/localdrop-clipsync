/*
 * main.c — LocalDrop komut satırı arayüzü.
 *
 *   localdrop listen [--name AD] [--port P] [--dir KLASÖR] [--yes] [--workers N] [--clip]
 *   localdrop sync-clip   (= listen --clip)
 *   localdrop peers  [--wait SN]
 *   localdrop send   <dosya> --to <ad | ip[:port]>
 */
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "clipboard/clipsync.h"
#include "core/error.h"
#include "core/protocol.h"
#include "core/sha256.h"
#include "net/discovery.h"
#include "net/server.h"
#include "net/transfer.h"
#include "platform/platform.h"
#include "util/approval.h"
#include "util/queue.h"

static const char *g_iface = NULL; /* --iface: yerel IPv4 adresi */

/* ---- Yardımcılar ----------------------------------------------------- */

static void human_size(uint64_t b, char *out, size_t cap)
{
    const char *u[] = { "B", "KiB", "MiB", "GiB", "TiB" };
    double v = (double)b;
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; i++; }
    if (i == 0) snprintf(out, cap, "%" PRIu64 " B", b);
    else        snprintf(out, cap, "%.1f %s", v, u[i]);
}

static void make_identity(ld_identity_t *id, const char *name, uint16_t port)
{
    memset(id, 0, sizeof *id);
    ld_random_bytes(id->device_id, sizeof id->device_id);
    id->device_id[6] = (uint8_t)((id->device_id[6] & 0x0F) | 0x40); /* UUIDv4 */
    id->device_id[8] = (uint8_t)((id->device_id[8] & 0x3F) | 0x80);

    char host[256] = "localdrop";
    if (name)
        snprintf(host, sizeof host, "%s", name);
    else
        ld_hostname(host, sizeof host);
    size_t n = strlen(host);
    if (n > LD_MAX_DEVICE_NAME) {
        n = LD_MAX_DEVICE_NAME;
        /* UTF-8 karakterin ortasından kesme */
        while (n > 0 && ((unsigned char)host[n] & 0xC0) == 0x80)
            n--;
    }
    memcpy(id->name, host, n);
    id->name[n] = '\0';
    id->tcp_port = port;
}

typedef struct {
    uint64_t start_ms, last_ms;
} progress_t;

static void on_progress(void *user, uint64_t done, uint64_t total)
{
    progress_t *p = user;
    uint64_t now = ld_time_ms();
    if (done != total && now - p->last_ms < 250)
        return;
    p->last_ms = now;
    double secs = (double)(now - p->start_ms) / 1000.0;
    double mbps = secs > 0 ? (double)done / (1024.0 * 1024.0) / secs : 0.0;
    double pct  = total ? 100.0 * (double)done / (double)total : 100.0;
    char a[32], b[32];
    human_size(done, a, sizeof a);
    human_size(total, b, sizeof b);
    printf("\r  %5.1f%%  %s / %s  %.1f MiB/s   ", pct, a, b, mbps);
    if (done == total)
        printf("\n");
    fflush(stdout);
}

static void print_result_error(const ld_transfer_result_t *r)
{
    if (r->status == LD_ERR_REMOTE)
        printf("  ✗ karşı taraf hata bildirdi: %s%s%s\n", ld_error_code_name(r->remote_code),
               r->remote_msg[0] ? " — " : "", r->remote_msg);
    else
        printf("  ✗ hata: %s\n", ld_strerror(r->status));
}

/* ---- Thread-safe konsol çıktısı ------------------------------------- */

/* Eşzamanlı işçiler aynı anda yazdığında satırlar birbirine girmesin diye
 * her çıktı tek bir kilit altında, bütün satırlar halinde basılır. */
static ld_mutex_t *g_log = NULL;

#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
static void log_line(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    if (g_log)
        ld_mutex_lock(g_log);
    vprintf(fmt, ap);
    fflush(stdout);
    if (g_log)
        ld_mutex_unlock(g_log);
    va_end(ap);
}

/* ---- listen ---------------------------------------------------------- */

#define APPROVAL_TIMEOUT_MS 110000 /* gönderenin 120 sn'lik ACK süresinin altında */

typedef struct {
    int            auto_yes;
    ld_approval_t *approval;
} listen_ctx_t;

/* Her aktarım tek bir işçi iş parçacığında baştan sona yürür; bu yüzden
 * aktarım başına durum (ad, hız ölçümü) iş parçacığına yerel tutulabilir. */
typedef struct {
    char     name[LD_MAX_NAME + 1];
    uint64_t start_ms, last_ms;
} recv_track_t;
static _Thread_local recv_track_t t_recv;

static void on_peer(void *user, ld_peer_event_t ev, const ld_peer_t *p)
{
    (void)user;
    const char *what = ev == LD_PEER_JOINED  ? "+ katıldı"
                     : ev == LD_PEER_UPDATED ? "~ güncellendi"
                     : ev == LD_PEER_LEFT    ? "- ayrıldı"
                                             : "- zaman aşımı";
    log_line("[keşif] %s: %s (%s:%u)\n", what, p->name, p->ip, p->tcp_port);
}

/* İşçi iş parçacığında çalışır. stdin'e asla dokunmaz: kararı onay
 * aracısından (ana iş parçacığı) bekler. */
static int on_accept(void *user, const char *peer, const char *ip, const ld_file_meta_t *m)
{
    listen_ctx_t *c = user;
    char sz[32];
    human_size(m->file_size, sz, sizeof sz);
    snprintf(t_recv.name, sizeof t_recv.name, "%s", m->name);
    int ok = 1;
    if (c->auto_yes) {
        log_line("[gelen] %s (%s) → \"%s\" (%s) — otomatik kabul (--yes)\n", peer, ip, m->name, sz);
    } else {
        ld_approval_req_t req;
        memset(&req, 0, sizeof req);
        snprintf(req.peer, sizeof req.peer, "%s", peer);
        snprintf(req.ip, sizeof req.ip, "%s", ip);
        snprintf(req.file, sizeof req.file, "%s", m->name);
        req.size = m->file_size;
        ok = ld_approval_request(c->approval, &req, APPROVAL_TIMEOUT_MS);
        if (!ok)
            log_line("  ✗ reddedildi: %s\n", m->name);
    }
    t_recv.start_ms = t_recv.last_ms = ld_time_ms();
    return ok;
}

/* Eşzamanlı aktarımlarda '\r' ile tek satır güncellemek çakışır: her
 * aktarım ~2 sn'de bir, adıyla etiketli tam bir satır basar. */
static void on_recv_progress(void *user, uint64_t done, uint64_t total)
{
    (void)user;
    uint64_t now = ld_time_ms();
    if (done == total || now - t_recv.last_ms < 2000)
        return;
    t_recv.last_ms = now;
    double secs = (double)(now - t_recv.start_ms) / 1000.0;
    double mbps = secs > 0 ? (double)done / (1024.0 * 1024.0) / secs : 0.0;
    char a[32], b[32];
    human_size(done, a, sizeof a);
    human_size(total, b, sizeof b);
    log_line("  [%s] %5.1f%%  %s / %s  %.1f MiB/s\n", t_recv.name,
             total ? 100.0 * (double)done / (double)total : 100.0, a, b, mbps);
}

static void on_done(void *user, const ld_transfer_result_t *r)
{
    (void)user;
    if (r->status == LD_OK) {
        char hex[65], sz[32];
        ld_sha256_hex(r->sha256, hex);
        human_size(r->bytes, sz, sizeof sz);
        double secs = (double)(ld_time_ms() - t_recv.start_ms) / 1000.0;
        log_line("  ✓ kaydedildi: %s (%s, %.2f sn)\n    SHA-256: %s\n", r->saved_path, sz, secs, hex);
    } else if (r->status == LD_ERR_REMOTE) {
        if (r->remote_code != LD_E_REJECTED)
            log_line("  ✗ %s: karşı taraf hata bildirdi: %s%s%s\n", r->file_name,
                     ld_error_code_name(r->remote_code), r->remote_msg[0] ? " — " : "",
                     r->remote_msg);
    } else {
        log_line("  ✗ %s: %s\n", r->file_name, ld_strerror(r->status));
    }
}

/* stdin okuyucu: fgets bloklar ve taşınabilir biçimde kesilemez; bu yüzden
 * ayrı (detached) bir iş parçacığında satırları kuyruğa aktarır. Ana
 * iş parçacığı kuyruktan zaman aşımıyla okur ve Ctrl+C'yi kaçırmaz.
 * Kuyruk bilerek hiç yok edilmez: okuyucu süreç sonuna dek fgets'te
 * kalabilir (işletim sistemi süreç çıkışında temizler). */
static void stdin_reader(void *arg)
{
    ld_queue_t *q = arg;
    char buf[256];
    while (fgets(buf, sizeof buf, stdin)) {
        size_t n = strlen(buf) + 1;
        char *s = malloc(n);
        if (!s)
            continue;
        memcpy(s, buf, n);
        if (ld_queue_push(q, s, -1) != LD_OK) {
            free(s);
            break;
        }
    }
    ld_queue_close(q); /* EOF: bundan sonraki istemler reddedilir */
}

static int is_yes(const char *s)
{
    return s[0] == 'e' || s[0] == 'E' || s[0] == 'y' || s[0] == 'Y';
}

static int shutdown_cancelled(void *ctx)
{
    (void)ctx;
    return ld_shutdown_requested();
}

/* Ana (arayüz) iş parçacığı: onay isteklerini TEK TEK gösterir. */
static void approval_ui_loop(ld_approval_t *appr, ld_queue_t *lines)
{
    while (!ld_shutdown_requested()) {
        ld_approval_req_t q;
        if (ld_approval_next(appr, &q, 200) != LD_OK)
            continue;

        /* Not: önceden yazılmış satırlar bilerek atılmaz; yanıtlar istem
         * sırasıyla tüketilir (ör. printf 'e\nh\n' | localdrop listen). */
        if (!lines || (ld_queue_is_closed(lines) && ld_queue_size(lines) == 0)) {
            ld_approval_answer(appr, q.id, 0);
            log_line("[onay] stdin kapalı, \"%s\" reddedildi (--yes kullanın)\n", q.file);
            continue;
        }

        char sz[32];
        human_size(q.size, sz, sizeof sz);
        log_line("\n[onay #%" PRIu64 "] %s (%s) → \"%s\" (%s)\n  Kabul edilsin mi? [e/H]: ",
                 q.id, q.peer, q.ip, q.file, sz);

        int answered = 0, accept = 0;
        while (!ld_shutdown_requested() && ld_approval_is_pending(appr, q.id)) {
            void *ln;
            int pr = ld_queue_pop(lines, &ln, 200);
            if (pr == LD_ERR_TIMEOUT)
                continue;
            if (pr == LD_OK) {
                accept = is_yes(ln);
                free(ln);
                answered = 1;
            }
            break; /* yanıt geldi ya da stdin kapandı */
        }
        if (ld_shutdown_requested())
            break;
        if (!answered) {
            if (ld_approval_is_pending(appr, q.id))
                ld_approval_answer(appr, q.id, 0); /* stdin kapandı */
            else
                log_line("\n  onay süresi doldu: \"%s\" reddedildi\n", q.file);
        } else if (ld_approval_answer(appr, q.id, accept) != LD_OK) {
            log_line("  (geç yanıt: \"%s\" için onay süresi dolmuştu)\n", q.file);
        } else {
            log_line("  %s: %s\n", accept ? "kabul edildi" : "reddedildi", q.file);
        }
    }
}

/* ---- ClipSync olayları ----------------------------------------------- */

static void on_clip_event(void *user, ld_clipsync_event_t ev, const char *peer, size_t n,
                          const char *detail)
{
    (void)user;
    char sz[32];
    human_size(n, sz, sizeof sz);
    switch (ev) {
    case LD_CLIPEV_SENT:        log_line("[pano] → %s (%s)\n", peer, sz); break;
    case LD_CLIPEV_SEND_FAILED: log_line("[pano] ✗ %s: %s\n", peer, detail); break;
    case LD_CLIPEV_APPLIED:     log_line("[pano] ← %s (%s) panoya yazıldı\n", peer, sz); break;
    case LD_CLIPEV_DROPPED:     log_line("[pano] ✗ %s paketi reddedildi: %s\n", peer, detail); break;
    case LD_CLIPEV_SKIPPED:     log_line("[pano] gönderilmedi: %s\n", detail); break;
    }
}

typedef struct {
    const char *name;
    uint16_t    port;
    const char *dir;
    int         auto_yes;
    int         workers;
    int         clip;      /* --clip / sync-clip */
    const char *clip_file; /* --clip-file: sistem panosu yerine dosya */
} listen_opts_t;

static int cmd_listen(const listen_opts_t *lo)
{
    if (ld_mkdir(lo->dir) != LD_OK) {
        fprintf(stderr, "İndirme klasörü oluşturulamadı: %s\n", lo->dir);
        return 1;
    }

    ld_clip_backend_t backend;
    memset(&backend, 0, sizeof backend);
    if (lo->clip) {
        if (lo->clip_file) {
            if (ld_clip_backend_file(&backend, lo->clip_file) != LD_OK)
                return 1;
        } else {
            ld_clip_backend_system(&backend);
            if (!backend.name) {
                fprintf(stderr, "Pano erişimi yok: xclip, xsel veya wl-clipboard kurun "
                                "(ya da --clip-file DOSYA kullanın).\n");
                return 1;
            }
        }
    }

    ld_identity_t self;
    make_identity(&self, lo->name, lo->port); /* port ≥ 1: bağlanan port bununla aynı */

    listen_ctx_t ctx = { lo->auto_yes, ld_approval_create() };
    g_log = ld_mutex_create();
    if (!ctx.approval || !g_log) {
        fprintf(stderr, "Bellek yetersiz\n");
        ld_approval_destroy(ctx.approval);
        ld_clip_backend_free(&backend);
        return 1;
    }

    /* Sıra: keşif → pano motoru (eş listesini keşiften alır) → sunucu
     * (gelen CLIPBOARD'ları motora verir). Kapanış bunun tersidir. */
    ld_discovery_config_t dc;
    memset(&dc, 0, sizeof dc);
    memcpy(dc.device_id, self.device_id, LD_DEVICE_ID_SIZE);
    strcpy(dc.name, self.name);
    dc.tcp_port = lo->port;
    dc.caps     = LD_CAP_FILE | (lo->clip ? LD_CAP_CLIP_TEXT : 0u);
    dc.on_event = on_peer;
    dc.iface    = g_iface;
    ld_discovery_t *disc = NULL;
    if (ld_discovery_start(&dc, &disc) != LD_OK)
        fprintf(stderr, "Uyarı: multicast keşif başlatılamadı; yalnız IP ile ulaşılabilir.\n");

    ld_clipsync_t *clip = NULL;
    if (lo->clip) {
        ld_clipsync_config_t cc;
        memset(&cc, 0, sizeof cc);
        cc.self     = &self;
        cc.backend  = backend;
        cc.disc     = disc;
        cc.local_ip = g_iface;
        cc.on_event = on_clip_event;
        if (!disc || ld_clipsync_start(&cc, &clip) != LD_OK) {
            fprintf(stderr, "Pano senkronu başlatılamadı (keşif gerekli).\n");
            ld_discovery_stop(disc);
            ld_approval_destroy(ctx.approval);
            ld_clip_backend_free(&backend);
            return 1;
        }
    }

    ld_server_config_t sc;
    memset(&sc, 0, sizeof sc);
    sc.bind_ip        = g_iface;
    sc.port           = lo->port;
    sc.workers        = lo->workers;
    sc.recv.self      = &self;
    sc.recv.dir       = lo->dir;
    sc.recv.accept    = on_accept;
    sc.recv.progress  = on_recv_progress;
    sc.recv.on_done   = on_done;
    sc.recv.user      = &ctx;
    sc.recv.cancel.fn = shutdown_cancelled;
    if (clip) {
        sc.recv.on_clip   = ld_clipsync_on_packet;
        sc.recv.clip_user = clip;
    }

    ld_server_t *srv = NULL;
    if (ld_server_start(&sc, &srv) != LD_OK) {
        fprintf(stderr, "TCP %u portu dinlenemiyor (kullanımda olabilir; --port deneyin)\n",
                lo->port);
        ld_clipsync_stop(clip);
        ld_discovery_stop(disc);
        ld_approval_destroy(ctx.approval);
        ld_clip_backend_free(&backend);
        return 1;
    }

    log_line("LocalDrop dinliyor: \"%s\"  TCP %u  →  %s  (%d eşzamanlı aktarım)\n", self.name,
             ld_server_port(srv), lo->dir, lo->workers ? lo->workers : LD_SERVER_DEFAULT_WORKERS);
    log_line("Keşif: %s:%u  arayüz: %s   (çıkmak için Ctrl+C)\n", LD_DISCOVERY_GROUP,
             LD_DISCOVERY_PORT, g_iface ? g_iface : "varsayılan");
    if (clip)
        log_line("ClipSync açık: %s%s%s (metin, en çok 1 MiB)\n", backend.name,
                 lo->clip_file ? " → " : "", lo->clip_file ? lo->clip_file : "");

    ld_queue_t *lines = NULL;
    if (!lo->auto_yes) {
        ld_thread_t *rt = NULL;
        lines = ld_queue_create(16);
        if (lines && ld_thread_start(&rt, stdin_reader, lines) == LD_OK)
            ld_thread_detach(rt);
        else
            lines = NULL; /* (bilerek sızdırılır; bkz. stdin_reader) */
    }

    approval_ui_loop(ctx.approval, lines);
    while (!ld_shutdown_requested()) /* --yes: arayüz döngüsü yalnız beklemek içindir */
        ld_sleep_ms(200);

    log_line("\nKapatılıyor…\n");
    ld_approval_cancel_all(ctx.approval); /* onay bekleyen işçiler serbest */
    ld_server_stop(srv);                  /* etkin aktarımlar kesilir, .ldpart silinir */
    ld_clipsync_stop(clip);               /* izleyici durur (gelenler artık yok) */
    ld_discovery_stop(disc);              /* BYE gönderir */
    ld_approval_destroy(ctx.approval);
    ld_clip_backend_free(&backend);
    log_line("Temiz kapandı (BYE gönderildi).\n");
    return 0;
}

/* ---- peers ----------------------------------------------------------- */

static ld_discovery_t *start_passive(void)
{
    ld_discovery_config_t dc;
    memset(&dc, 0, sizeof dc);
    ld_random_bytes(dc.device_id, sizeof dc.device_id);
    strcpy(dc.name, "localdrop-cli");
    dc.passive = 1;
    dc.iface   = g_iface;
    ld_discovery_t *d = NULL;
    if (ld_discovery_start(&dc, &d) != LD_OK) {
        fprintf(stderr, "Multicast keşif başlatılamadı.\n");
        return NULL;
    }
    return d;
}

static int cmd_peers(int wait_s)
{
    ld_discovery_t *d = start_passive();
    if (!d)
        return 1;
    printf("%d sn boyunca eşler aranıyor…\n", wait_s);
    fflush(stdout);
    uint64_t until = ld_time_ms() + (uint64_t)wait_s * 1000u;
    while (!ld_shutdown_requested() && ld_time_ms() < until)
        ld_sleep_ms(100);

    ld_peer_t peers[LD_MAX_PEERS];
    size_t n = ld_discovery_peers(d, peers, LD_MAX_PEERS);
    ld_discovery_stop(d);

    if (n == 0) {
        printf("Hiç eş bulunamadı.\n");
        return 0;
    }
    printf("%-24s %-16s %s\n", "AD", "IP", "PORT");
    for (size_t i = 0; i < n; i++)
        printf("%-24s %-16s %u\n", peers[i].name, peers[i].ip, peers[i].tcp_port);
    return 0;
}

/* ---- send ------------------------------------------------------------ */

/* "a.b.c.d" veya "a.b.c.d:port" mu? */
static int parse_ip_port(const char *s, char ip[LD_IP_STRLEN], uint16_t *port)
{
    unsigned a, b, c, d, p = LD_DEFAULT_TCP_PORT;
    char tail;
    int n = sscanf(s, "%3u.%3u.%3u.%3u:%5u%c", &a, &b, &c, &d, &p, &tail);
    if ((n != 4 && n != 5) || a > 255 || b > 255 || c > 255 || d > 255 || p == 0 || p > 65535)
        return 0;
    if (n == 4 && strchr(s, ':'))
        return 0;
    snprintf(ip, LD_IP_STRLEN, "%u.%u.%u.%u", a, b, c, d);
    *port = (uint16_t)p;
    return 1;
}

static int cmd_send(const char *path, const char *to)
{
    char ip[LD_IP_STRLEN];
    uint16_t port;

    if (!parse_ip_port(to, ip, &port)) {
        printf("\"%s\" ağda aranıyor…\n", to);
        fflush(stdout);
        ld_discovery_t *d = start_passive();
        if (!d)
            return 1;
        ld_peer_t peer;
        int found = LD_ERR_NOTFOUND;
        uint64_t until = ld_time_ms() + 4000;
        while (!ld_shutdown_requested() && ld_time_ms() < until &&
               (found = ld_discovery_find(d, to, &peer)) != LD_OK)
            ld_sleep_ms(50);
        ld_discovery_stop(d);
        if (found != LD_OK) {
            fprintf(stderr, "\"%s\" adlı eş bulunamadı (localdrop peers ile listeleyin).\n", to);
            return 1;
        }
        snprintf(ip, sizeof ip, "%s", peer.ip);
        port = peer.tcp_port;
    }

    ld_identity_t self;
    make_identity(&self, NULL, 0);

    progress_t prog = { ld_time_ms(), 0 };
    ld_send_opts_t so;
    memset(&so, 0, sizeof so);
    so.self     = &self;
    so.ip       = ip;
    so.port     = port;
    so.path     = path;
    so.local_ip = g_iface;
    so.progress = on_progress;
    so.cancel.fn = shutdown_cancelled; /* Ctrl+C: alıcıya ERROR CANCELLED */
    so.user     = &prog;

    printf("Gönderiliyor: %s → %s:%u (onay bekleniyor…)\n", ld_path_basename(path), ip, port);
    fflush(stdout);
    ld_transfer_result_t r;
    int rc = ld_transfer_send_file(&so, &r);
    if (rc == LD_OK) {
        char hex[65], sz[32];
        ld_sha256_hex(r.sha256, hex);
        human_size(r.bytes, sz, sizeof sz);
        double secs = (double)(ld_time_ms() - prog.start_ms) / 1000.0;
        printf("  ✓ %s, %s tarafından doğrulandı (%.2f sn)\n    SHA-256: %s\n", sz,
               r.peer_name, secs, hex);
        return 0;
    }
    if (rc == LD_ERR_ARG)
        fprintf(stderr, "  ✗ dosya adı veya argüman geçersiz: %s\n", path);
    else if (rc == LD_ERR_NOTFOUND)
        fprintf(stderr, "  ✗ dosya bulunamadı: %s\n", path);
    else if (rc == LD_ERR_IO && r.peer_name[0] == '\0')
        fprintf(stderr, "  ✗ %s:%u adresine bağlanılamadı\n", ip, port);
    else
        print_result_error(&r);
    return 1;
}

/* ---- main ------------------------------------------------------------ */

static void usage(void)
{
    printf("LocalDrop & ClipSync — yerel ağda dosya aktarımı\n\n"
           "Kullanım:\n"
           "  localdrop listen [--name AD] [--port P] [--dir KLASÖR] [--yes] [--workers N]\n"
           "                   [--clip] [--clip-file DOSYA]\n"
           "      Gelen dosyaları kabul et ve ağda görünür ol.\n"
           "      Varsayılan: --port %u --dir ./received, her dosya için onay sorulur.\n"
           "      Aktarımlar eşzamanlı işlenir (varsayılan 4 işçi); onay istemleri sırayla sorulur.\n"
           "      --clip            Pano metnini ağdaki eşlerle senkronize et (ClipSync).\n"
           "      --clip-file DOSYA Sistem panosu yerine bir metin dosyasını pano say (test).\n"
           "  localdrop sync-clip [listen seçenekleri]\n"
           "      listen --clip ile aynı.\n"
           "  localdrop peers [--wait SN]\n"
           "      Ağdaki aktif cihazları listele (varsayılan 3 sn).\n"
           "  localdrop send <dosya> --to <ad | ip[:port]>\n"
           "      Dosyayı bir cihaza gönder.\n"
           "  localdrop ifaces\n"
           "      IPv4 ağ arayüzlerini listele.\n\n"
           "Ortak seçenek:\n"
           "  --iface IP   Keşif ve TCP için kullanılacak yerel arayüz adresi\n"
           "               (VPN / Hyper-V / VirtualBox olan makinelerde).\n",
           LD_DEFAULT_TCP_PORT);
}

static int cmd_ifaces(void)
{
    ld_iface_t list[32];
    int n = ld_net_list_ifaces(list, 32);
    if (n < 0) {
        fprintf(stderr, "Arayüzler okunamadı\n");
        return 1;
    }
    printf("%-16s %s\n", "IP", "ARAYÜZ");
    for (int i = 0; i < n; i++)
        printf("%-16s %s%s\n", list[i].ip, list[i].name, list[i].is_loopback ? " (loopback)" : "");
    return 0;
}

static int run(int argc, char **argv)
{
    if (argc < 2 || !strcmp(argv[1], "help") || !strcmp(argv[1], "--help") ||
        !strcmp(argv[1], "-h")) {
        usage();
        return argc < 2 ? 1 : 0;
    }

    const char *cmd = argv[1];
    const char *name = NULL, *dir = "received", *to = NULL, *file = NULL, *clip_file = NULL;
    int clip = 0;
    long port = LD_DEFAULT_TCP_PORT, wait_s = 3;
    int yes = 0;
    long workers = 0;

    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        int has_val = i + 1 < argc;
        if (!strcmp(a, "--name") && has_val)       name = argv[++i];
        else if (!strcmp(a, "--dir") && has_val)   dir = argv[++i];
        else if (!strcmp(a, "--to") && has_val)    to = argv[++i];
        else if (!strcmp(a, "--iface") && has_val) g_iface = argv[++i];
        else if (!strcmp(a, "--port") && has_val)  port = strtol(argv[++i], NULL, 10);
        else if (!strcmp(a, "--wait") && has_val)  wait_s = strtol(argv[++i], NULL, 10);
        else if (!strcmp(a, "--workers") && has_val) workers = strtol(argv[++i], NULL, 10);
        else if (!strcmp(a, "--yes") || !strcmp(a, "-y")) yes = 1;
        else if (!strcmp(a, "--clip"))             clip = 1;
        else if (!strcmp(a, "--clip-file") && has_val) { clip_file = argv[++i]; clip = 1; }
        else if (a[0] != '-' && !file)             file = a;
        else {
            fprintf(stderr, "Bilinmeyen argüman: %s\n\n", a);
            usage();
            return 1;
        }
    }
    if (port < 1 || port > 65535) {
        fprintf(stderr, "Geçersiz port\n");
        return 1;
    }
    if (workers < 0 || workers > LD_SERVER_MAX_WORKERS) {
        fprintf(stderr, "--workers 1..%d olmalı\n", LD_SERVER_MAX_WORKERS);
        return 1;
    }
    if (wait_s < 1 || wait_s > 600)
        wait_s = 3;
    if (g_iface && !ld_ipv4_valid(g_iface)) {
        fprintf(stderr, "--iface bir IPv4 adresi olmalı (localdrop ifaces ile listeleyin)\n");
        return 1;
    }

    if (!strcmp(cmd, "ifaces"))
        return cmd_ifaces();
    if (!strcmp(cmd, "listen") || !strcmp(cmd, "sync-clip")) {
        listen_opts_t lo = { name, (uint16_t)port, dir, yes, (int)workers,
                             clip || !strcmp(cmd, "sync-clip"), clip_file };
        return cmd_listen(&lo);
    }
    if (!strcmp(cmd, "peers"))
        return cmd_peers((int)wait_s);
    if (!strcmp(cmd, "send")) {
        if (!file || !to) {
            fprintf(stderr, "send için <dosya> ve --to gerekli\n\n");
            usage();
            return 1;
        }
        return cmd_send(file, to);
    }
    fprintf(stderr, "Bilinmeyen komut: %s\n\n", cmd);
    usage();
    return 1;
}

int main(int argc, char **argv)
{
    ld_console_init();
    char **uargv = ld_argv_utf8(argc, argv);
    if (!uargv) {
        fprintf(stderr, "Argümanlar okunamadı\n");
        return 1;
    }
    if (ld_net_init() != LD_OK) {
        fprintf(stderr, "Ağ alt sistemi başlatılamadı\n");
        ld_argv_free(argc, uargv);
        return 1;
    }
    if (ld_shutdown_install() != LD_OK)
        fprintf(stderr, "Uyarı: Ctrl+C işleyicisi kurulamadı\n");

    int rc = run(argc, uargv);

    ld_net_shutdown();
    ld_argv_free(argc, uargv);
    ld_shutdown_done(); /* Windows: pencere kapatma işleyicisi artık dönebilir */
    return rc;
}
