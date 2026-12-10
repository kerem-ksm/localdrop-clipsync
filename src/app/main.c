/*
 * main.c — LocalDrop komut satırı arayüzü.
 *
 *   localdrop listen [--name AD] [--port P] [--dir KLASÖR] [--yes]
 *   localdrop peers  [--wait SN]
 *   localdrop send   <dosya> --to <ad | ip[:port]>
 */
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/error.h"
#include "core/protocol.h"
#include "core/sha256.h"
#include "net/discovery.h"
#include "net/transfer.h"
#include "platform/platform.h"

static volatile sig_atomic_t g_stop = 0;
static const char *g_iface = NULL; /* --iface: yerel IPv4 adresi */

static void on_sigint(int sig)
{
    (void)sig;
    g_stop = 1;
}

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

/* ---- listen ---------------------------------------------------------- */

typedef struct {
    int        auto_yes;
    progress_t prog;
} listen_ctx_t;

static void on_peer(void *user, ld_peer_event_t ev, const ld_peer_t *p)
{
    (void)user;
    const char *what = ev == LD_PEER_JOINED  ? "+ katıldı"
                     : ev == LD_PEER_UPDATED ? "~ güncellendi"
                     : ev == LD_PEER_LEFT    ? "- ayrıldı"
                                             : "- zaman aşımı";
    printf("[keşif] %s: %s (%s:%u)\n", what, p->name, p->ip, p->tcp_port);
    fflush(stdout);
}

static int on_accept(void *user, const char *peer, const char *ip, const ld_file_meta_t *m)
{
    listen_ctx_t *c = user;
    char sz[32];
    human_size(m->file_size, sz, sizeof sz);
    printf("\n[gelen] %s (%s) → \"%s\" (%s)\n", peer, ip, m->name, sz);
    if (c->auto_yes) {
        printf("  otomatik kabul (--yes)\n");
    } else {
        printf("  Kabul edilsin mi? [e/H]: ");
        fflush(stdout);
        char line[16];
        if (!fgets(line, sizeof line, stdin) || (line[0] != 'e' && line[0] != 'E' &&
                                                  line[0] != 'y' && line[0] != 'Y')) {
            printf("  reddedildi\n");
            return 0;
        }
    }
    c->prog.start_ms = c->prog.last_ms = ld_time_ms();
    return 1;
}

static void on_done(void *user, const ld_transfer_result_t *r)
{
    (void)user;
    if (r->status == LD_OK) {
        char hex[65];
        ld_sha256_hex(r->sha256, hex);
        printf("  ✓ kaydedildi: %s\n    SHA-256: %s\n", r->saved_path, hex);
    } else if (!(r->status == LD_ERR_REMOTE && r->remote_code == LD_E_REJECTED)) {
        print_result_error(r);
    }
    fflush(stdout);
}

static int cmd_listen(const char *name, uint16_t port, const char *dir, int auto_yes)
{
    if (ld_mkdir(dir) != LD_OK) {
        fprintf(stderr, "İndirme klasörü oluşturulamadı: %s\n", dir);
        return 1;
    }
    uint16_t bound = 0;
    ld_socket_t ls = ld_tcp_listen(g_iface, port, 8, &bound);
    if (ls == LD_INVALID_SOCKET) {
        fprintf(stderr, "TCP %u portu dinlenemiyor (kullanımda olabilir; --port deneyin)\n", port);
        return 1;
    }

    ld_identity_t self;
    make_identity(&self, name, bound);

    ld_discovery_config_t dc;
    memset(&dc, 0, sizeof dc);
    memcpy(dc.device_id, self.device_id, LD_DEVICE_ID_SIZE);
    strcpy(dc.name, self.name);
    dc.tcp_port = bound;
    dc.caps     = LD_CAP_FILE;
    dc.on_event = on_peer;
    dc.iface    = g_iface;
    ld_discovery_t *disc = NULL;
    if (ld_discovery_start(&dc, &disc) != LD_OK)
        fprintf(stderr, "Uyarı: multicast keşif başlatılamadı; yalnız IP ile ulaşılabilir.\n");

    printf("LocalDrop dinliyor: \"%s\"  TCP %u  →  %s\n", self.name, bound, dir);
    printf("Keşif: %s:%u  arayüz: %s   (çıkmak için Ctrl+C)\n", LD_DISCOVERY_GROUP,
           LD_DISCOVERY_PORT, g_iface ? g_iface : "varsayılan");
    fflush(stdout);

    listen_ctx_t ctx = { auto_yes, { 0, 0 } };
    ld_recv_opts_t ro;
    memset(&ro, 0, sizeof ro);
    ro.self     = &self;
    ro.dir      = dir;
    ro.accept   = on_accept;
    ro.progress = on_progress;
    ro.on_done  = on_done;
    ro.user     = &ctx;
    ctx.prog.start_ms = ld_time_ms();

    while (!g_stop) {
        int w = ld_sock_wait(ls, 0, 500);
        if (w <= 0)
            continue;
        char ip[LD_IP_STRLEN];
        ld_socket_t s = ld_tcp_accept(ls, ip, NULL);
        if (s == LD_INVALID_SOCKET)
            continue;
        /* ro.user'daki ilerleme sayacı on_accept'te sıfırlanır. */
        int r = ld_transfer_serve_conn(s, ip, &ro);
        if (r != LD_OK)
            printf("[bağlantı] %s: %s\n", ip, ld_strerror(r));
    }

    printf("\nKapatılıyor…\n");
    ld_discovery_stop(disc); /* BYE gönderir */
    ld_sock_close(ls);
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
    while (!g_stop && ld_time_ms() < until)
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
        while (!g_stop && ld_time_ms() < until &&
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
           "  localdrop listen [--name AD] [--port P] [--dir KLASÖR] [--yes]\n"
           "      Gelen dosyaları kabul et ve ağda görünür ol.\n"
           "      Varsayılan: --port %u --dir ./received, her dosya için onay sorulur.\n"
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
    const char *name = NULL, *dir = "received", *to = NULL, *file = NULL;
    long port = LD_DEFAULT_TCP_PORT, wait_s = 3;
    int yes = 0;

    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        int has_val = i + 1 < argc;
        if (!strcmp(a, "--name") && has_val)       name = argv[++i];
        else if (!strcmp(a, "--dir") && has_val)   dir = argv[++i];
        else if (!strcmp(a, "--to") && has_val)    to = argv[++i];
        else if (!strcmp(a, "--iface") && has_val) g_iface = argv[++i];
        else if (!strcmp(a, "--port") && has_val)  port = strtol(argv[++i], NULL, 10);
        else if (!strcmp(a, "--wait") && has_val)  wait_s = strtol(argv[++i], NULL, 10);
        else if (!strcmp(a, "--yes") || !strcmp(a, "-y")) yes = 1;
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
    if (wait_s < 1 || wait_s > 600)
        wait_s = 3;
    if (g_iface && !ld_ipv4_valid(g_iface)) {
        fprintf(stderr, "--iface bir IPv4 adresi olmalı (localdrop ifaces ile listeleyin)\n");
        return 1;
    }

    if (!strcmp(cmd, "ifaces"))
        return cmd_ifaces();
    if (!strcmp(cmd, "listen"))
        return cmd_listen(name, (uint16_t)port, dir, yes);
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
    signal(SIGINT, on_sigint);

    int rc = run(argc, uargv);

    ld_net_shutdown();
    ld_argv_free(argc, uargv);
    return rc;
}
