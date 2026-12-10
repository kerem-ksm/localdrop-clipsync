/*
 * test_clipsync.c — ClipSync uçtan uca (loopback): iki düğüm, her biri
 * kendi sunucusu + motoru + DOSYA arka ucu ("pano" = metin dosyası).
 *
 *  - A'da değişiklik → B'ye ulaşır; B'de değişiklik → A'ya ulaşır
 *  - toplam gönderim sayısı değişiklik sayısına eşit (ping-pong yok)
 *  - 1 MiB üstü içerik gönderilmez
 *  - pano senkronu kapalı bir alıcı paketi ERROR REJECTED ile reddeder
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "clipboard/clipsync.h"
#include "core/error.h"
#include "core/sha256.h"
#include "net/server.h"
#include "platform/platform.h"
#include "test_util.h"

static char g_tmp[1024] = "./test_tmp";

typedef struct {
    ld_identity_t      id;
    ld_clip_backend_t  backend;
    ld_server_t       *srv;
    ld_clipsync_t     *eng;
    char               path[1200];
    char               dir[1200];
    ld_mutex_t        *lock;
    int                sent, applied, skipped, failed;
} node_t;

static void on_event(void *user, ld_clipsync_event_t ev, const char *peer, size_t n,
                     const char *detail)
{
    (void)peer; (void)n; (void)detail;
    node_t *nd = user;
    ld_mutex_lock(nd->lock);
    if (ev == LD_CLIPEV_SENT) nd->sent++;
    else if (ev == LD_CLIPEV_APPLIED) nd->applied++;
    else if (ev == LD_CLIPEV_SKIPPED) nd->skipped++;
    else if (ev == LD_CLIPEV_SEND_FAILED) nd->failed++;
    ld_mutex_unlock(nd->lock);
}

static int counter(node_t *nd, int *field)
{
    ld_mutex_lock(nd->lock);
    int v = *field;
    ld_mutex_unlock(nd->lock);
    return v;
}

static void write_text(const char *path, const char *txt, size_t len)
{
    char tmp[1300];
    snprintf(tmp, sizeof tmp, "%s.w", path);
    ld_file_remove(tmp);
    ld_file_t *f;
    if (ld_file_create_excl(tmp, &f) != LD_OK)
        return;
    ld_file_write_all(f, txt, len);
    ld_file_close(f);
    ld_file_remove(path);
    ld_file_rename_noreplace(tmp, path);
}

/* path içeriği txt olana dek bekle (en çok ms). */
static int wait_text(node_t *nd, const char *txt, int ms)
{
    uint64_t until = ld_time_ms() + (uint64_t)ms;
    while (ld_time_ms() < until) {
        char *got = NULL;
        size_t n = 0;
        if (nd->backend.get(nd->backend.ctx, &got, &n, 1u << 21) == LD_OK) {
            int ok = n == strlen(txt) && !memcmp(got, txt, n);
            free(got);
            if (ok)
                return 1;
        }
        ld_sleep_ms(20);
    }
    return 0;
}

static int node_start(node_t *nd, const char *name, uint8_t idbyte)
{
    memset(&nd->id, 0, sizeof nd->id);
    memset(nd->id.device_id, idbyte, 16);
    snprintf(nd->id.name, sizeof nd->id.name, "%s", name);
    nd->lock = ld_mutex_create();
    snprintf(nd->path, sizeof nd->path, "%s/clip_%s.txt", g_tmp, name);
    snprintf(nd->dir, sizeof nd->dir, "%s/clip_dl_%s", g_tmp, name);
    ld_mkdir(nd->dir);
    ld_file_remove(nd->path);
    return ld_clip_backend_file(&nd->backend, nd->path) == LD_OK;
}

/* Motor önce başlar (sunucunun clip_user'ı ona işaret eder), sonra sunucu.
 * peer[0] = karşı taraf, peer[1].port = kendi dinleme portu. */
static int node_run(node_t *nd, ld_clip_peer_t *peer)
{
    ld_clipsync_config_t cc;
    memset(&cc, 0, sizeof cc);
    cc.self         = &nd->id;
    cc.backend      = nd->backend;
    cc.static_peers = peer;
    cc.n_static     = 1;
    cc.poll_ms      = 50;
    cc.on_event     = on_event;
    cc.user         = nd;
    if (ld_clipsync_start(&cc, &nd->eng) != LD_OK)
        return 0;

    ld_server_config_t sc;
    memset(&sc, 0, sizeof sc);
    sc.bind_ip        = "127.0.0.1";
    sc.port           = peer[1].port; /* kendi portu: dizinin ikinci öğesi */
    sc.workers        = 2;
    sc.recv.self      = &nd->id;
    sc.recv.dir       = nd->dir;
    sc.recv.on_clip   = ld_clipsync_on_packet;
    sc.recv.clip_user = nd->eng;
    return ld_server_start(&sc, &nd->srv) == LD_OK;
}

static void node_stop(node_t *nd)
{
    ld_server_stop(nd->srv);  /* önce gelenler: motor hâlâ geçerliyken */
    ld_clipsync_stop(nd->eng);
    ld_clip_backend_free(&nd->backend);
    ld_mutex_destroy(nd->lock);
}

/* Boş bir port bul (dinle, portu al, kapat). */
static uint16_t free_port(void)
{
    uint16_t p = 0;
    ld_socket_t s = ld_tcp_listen("127.0.0.1", 0, 1, &p);
    ld_sock_close(s);
    return p;
}

static void test_two_nodes(void)
{
    static node_t a, b;
    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    CHECK(node_start(&a, "A", 0xA0));
    CHECK(node_start(&b, "B", 0xB0));

    /* Başlangıç içeriği yayınlanmamalı. */
    write_text(a.path, "baslangic", 9);

    ld_clip_peer_t pa[2], pb[2]; /* [0] = karşı taraf, [1] = kendi port */
    uint16_t port_a = free_port(), port_b = free_port();
    snprintf(pa[0].ip, sizeof pa[0].ip, "127.0.0.1"); pa[0].port = port_b; pa[1].port = port_a;
    snprintf(pb[0].ip, sizeof pb[0].ip, "127.0.0.1"); pb[0].port = port_a; pb[1].port = port_b;
    CHECK(node_run(&a, pa));
    CHECK(node_run(&b, pb));
    ld_sleep_ms(300);
    CHECK_EQ_INT(counter(&a, &a.sent), 0);

    /* A → B (Türkçe + çok satırlı; CRLF dosyada LF olarak taşınır) */
    const char *t1 = "Merhaba B!\r\nikinci satır ğüşiöç";
    write_text(a.path, t1, strlen(t1));
    CHECK(wait_text(&b, "Merhaba B!\nikinci satır ğüşiöç", 3000));

    /* B → A */
    ld_sleep_ms(200); /* hız sınırının dışına çık */
    write_text(b.path, "cevap", 5);
    CHECK(wait_text(&a, "cevap", 3000));

    /* Sessizlik: 1 sn boyunca yeni gönderim olmamalı (ping-pong yok). */
    ld_sleep_ms(1000);
    CHECK_EQ_INT(counter(&a, &a.sent), 1);
    CHECK_EQ_INT(counter(&b, &b.sent), 1);
    CHECK_EQ_INT(counter(&a, &a.applied), 1);
    CHECK_EQ_INT(counter(&b, &b.applied), 1);
    CHECK_EQ_INT(counter(&a, &a.failed), 0);

    /* 1 MiB üstü: gönderilmez, karşı taraf eski içeriği korur. */
    size_t big = LD_CLIP_MAX_BYTES + 10;
    char *buf = malloc(big);
    memset(buf, 'z', big);
    write_text(a.path, buf, big);
    free(buf);
    ld_sleep_ms(500);
    CHECK_EQ_INT(counter(&a, &a.sent), 1);
    CHECK(counter(&a, &a.skipped) >= 1);
    CHECK(wait_text(&b, "cevap", 100));

    node_stop(&a);
    node_stop(&b);
}

static void test_receiver_without_clip_rejects(void)
{
    ld_identity_t srv_id, cli_id;
    memset(&srv_id, 0, sizeof srv_id);
    memset(&cli_id, 0, sizeof cli_id);
    memset(srv_id.device_id, 0x11, 16);
    memset(cli_id.device_id, 0x22, 16);
    strcpy(srv_id.name, "pano-kapali");
    strcpy(cli_id.name, "gonderen");
    char dir[1200];
    snprintf(dir, sizeof dir, "%s/clip_dl_off", g_tmp);
    ld_mkdir(dir);

    ld_server_config_t sc;
    memset(&sc, 0, sizeof sc);
    sc.bind_ip   = "127.0.0.1";
    sc.workers   = 1;
    sc.recv.self = &srv_id;
    sc.recv.dir  = dir;
    ld_server_t *srv = NULL;
    CHECK_EQ_INT(ld_server_start(&sc, &srv), LD_OK);
    if (!srv)
        return;

    ld_clipboard_t m;
    memset(&m, 0, sizeof m);
    m.clip_id = 9;
    memcpy(m.origin_id, cli_id.device_id, 16);
    m.format   = LD_CLIP_FMT_TEXT_UTF8;
    m.data     = (const uint8_t *)"selam";
    m.data_len = 5;
    ld_sha256(m.data, m.data_len, m.sha256);

    ld_clip_send_opts_t o;
    memset(&o, 0, sizeof o);
    o.self = &cli_id;
    o.ip   = "127.0.0.1";
    o.port = ld_server_port(srv);
    ld_transfer_result_t res;
    CHECK_EQ_INT(ld_transfer_send_clip(&o, &m, &res), LD_ERR_REMOTE);
    CHECK_EQ_INT(res.remote_code, LD_E_REJECTED);
    ld_server_stop(srv);
}

int main(int argc, char **argv)
{
    char **uargv = ld_argv_utf8(argc, argv);
    if (uargv && argc > 1)
        snprintf(g_tmp, sizeof g_tmp, "%s", uargv[1]);
    ld_argv_free(argc, uargv);
    if (ld_net_init() != LD_OK)
        return 1;
    ld_mkdir(g_tmp);

    RUN(test_two_nodes);
    RUN(test_receiver_without_clip_rejects);

    ld_net_shutdown();
    return TEST_EXIT();
}
