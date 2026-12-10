/*
 * test_server.c — Eşzamanlı alıcı (işçi havuzu) testleri.
 *
 * 1) Eşzamanlılık kanıtı: N gönderici aynı anda bağlanır; alıcının accept
 *    geri çağrısı bir bariyerdir — N aktarımın HEPSİ aynı anda accept
 *    aşamasına gelmeden hiçbiri devam edemez. Sıralı bir sunucuda bu
 *    imkânsızdır (zaman aşımı → test başarısız).
 * 2) Temiz durdurma: aktarım ortasında ld_server_stop() hızlı döner,
 *    yarım kalan .ldpart dosyası silinir.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/error.h"
#include "core/sha256.h"
#include "net/conn.h"
#include "net/server.h"
#include "platform/platform.h"
#include "test_util.h"

#define N_SEND 3

static char g_tmp[1024] = "./test_tmp";
static char g_src[1200], g_dst[1200];
static ld_identity_t g_srv_id, g_cli_id;

/* ---- Bariyerli accept ------------------------------------------------ */

typedef struct {
    ld_mutex_t *lock;
    ld_cond_t  *cv;
    int         arrived;
    int         target;
    int         max_active; /* aynı anda accept'te bulunan en çok aktarım */
    int         barrier_ok;
    int         done_ok;
} barrier_t;

static int barrier_accept(void *user, const char *peer, const char *ip, const ld_file_meta_t *m)
{
    (void)peer; (void)ip; (void)m;
    barrier_t *b = user;
    ld_mutex_lock(b->lock);
    b->arrived++;
    if (b->arrived > b->max_active)
        b->max_active = b->arrived;
    ld_cond_broadcast(b->cv);
    uint64_t deadline = ld_time_ms() + 5000;
    while (b->arrived < b->target && ld_time_ms() < deadline)
        ld_cond_wait(b->cv, b->lock, 100);
    int ok = b->arrived >= b->target;
    if (!ok)
        b->barrier_ok = 0;
    ld_mutex_unlock(b->lock);
    return ok;
}

static void barrier_done(void *user, const ld_transfer_result_t *r)
{
    barrier_t *b = user;
    ld_mutex_lock(b->lock);
    if (r->status == LD_OK)
        b->done_ok++;
    ld_mutex_unlock(b->lock);
}

/* ---- Gönderici iş parçacıkları --------------------------------------- */

typedef struct {
    uint16_t             port;
    char                 path[1400];
    int                  result;
    ld_transfer_result_t res;
} sender_t;

static void sender_main(void *arg)
{
    sender_t *s = arg;
    ld_send_opts_t o;
    memset(&o, 0, sizeof o);
    o.self       = &g_cli_id;
    o.ip         = "127.0.0.1";
    o.port       = s->port;
    o.path       = s->path;
    o.timeout_ms = 10000;
    s->result    = ld_transfer_send_file(&o, &s->res);
}

static int write_random(const char *path, size_t size, uint32_t seed, uint8_t sha[32])
{
    ld_file_remove(path);
    ld_file_t *f;
    if (ld_file_create_excl(path, &f) != LD_OK)
        return LD_ERR_IO;
    static uint8_t buf[65536];
    ld_sha256_ctx c;
    ld_sha256_init(&c);
    uint32_t x = seed | 1u;
    size_t left = size;
    while (left) {
        size_t n = left < sizeof buf ? left : sizeof buf;
        for (size_t i = 0; i < n; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; buf[i] = (uint8_t)x; }
        ld_file_write_all(f, buf, n);
        ld_sha256_update(&c, buf, n);
        left -= n;
    }
    ld_sha256_final(&c, sha);
    ld_file_close(f);
    return LD_OK;
}

static void test_concurrent_transfers(void)
{
    barrier_t b;
    memset(&b, 0, sizeof b);
    b.lock = ld_mutex_create();
    b.cv   = ld_cond_create();
    b.target = N_SEND;
    b.barrier_ok = 1;

    ld_server_config_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.bind_ip          = "127.0.0.1";
    cfg.workers          = N_SEND;
    cfg.recv.self        = &g_srv_id;
    cfg.recv.dir         = g_dst;
    cfg.recv.timeout_ms  = 10000;
    cfg.recv.accept      = barrier_accept;
    cfg.recv.on_done     = barrier_done;
    cfg.recv.user        = &b;

    ld_server_t *srv = NULL;
    CHECK_EQ_INT(ld_server_start(&cfg, &srv), LD_OK);
    if (!srv)
        return;

    sender_t snd[N_SEND];
    uint8_t sha[N_SEND][32];
    ld_thread_t *th[N_SEND];
    for (int i = 0; i < N_SEND; i++) {
        char name[64];
        snprintf(name, sizeof name, "eszamanli_%d.bin", i);
        snprintf(snd[i].path, sizeof snd[i].path, "%s/%s", g_src, name);
        char dst[1400];
        snprintf(dst, sizeof dst, "%s/%s", g_dst, name);
        ld_file_remove(dst);
        CHECK_EQ_INT(write_random(snd[i].path, 2u * 1024u * 1024u + (size_t)i * 777u,
                                  (uint32_t)(i + 1) * 2654435761u, sha[i]), LD_OK);
        snd[i].port   = ld_server_port(srv);
        snd[i].result = 12345;
    }
    for (int i = 0; i < N_SEND; i++)
        ld_thread_start(&th[i], sender_main, &snd[i]);
    for (int i = 0; i < N_SEND; i++)
        ld_thread_join(th[i]);

    CHECK(b.barrier_ok);
    CHECK_EQ_INT(b.max_active, N_SEND);
    for (int i = 0; i < N_SEND; i++) {
        CHECK_EQ_INT(snd[i].result, LD_OK);
        CHECK_MEM(snd[i].res.sha256, sha[i], 32);
    }

    ld_server_stop(srv);
    CHECK_EQ_INT(b.done_ok, N_SEND); /* stop, on_done'ların bitmesini bekler */
    ld_cond_destroy(b.cv);
    ld_mutex_destroy(b.lock);
}

/* ---- Aktarım ortasında durdurma -------------------------------------- */

static void count_done(void *user, const ld_transfer_result_t *r)
{
    (void)r;
    (*(int *)user)++;
}

static void test_stop_mid_transfer(void)
{
    int done = 0;
    ld_server_config_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.bind_ip         = "127.0.0.1";
    cfg.workers         = 2;
    cfg.recv.self       = &g_srv_id;
    cfg.recv.dir        = g_dst;
    cfg.recv.timeout_ms = 30000; /* uzun: stop'un shutdown ile kestiğini kanıtlar */
    cfg.recv.on_done    = count_done;
    cfg.recv.user       = &done;

    char part[1400];
    snprintf(part, sizeof part, "%s/yarim.bin.ldpart", g_dst);
    ld_file_remove(part);

    ld_server_t *srv = NULL;
    CHECK_EQ_INT(ld_server_start(&cfg, &srv), LD_OK);
    if (!srv)
        return;

    /* Ham gönderici: META + bir parça gönderip susar. */
    ld_conn_t c;
    ld_conn_init(&c, ld_tcp_connect("127.0.0.1", ld_server_port(srv), 3000, NULL), 5000);
    CHECK(c.s != LD_INVALID_SOCKET);
    ld_discovery_msg_t m;
    memset(&m, 0, sizeof m);
    m.kind = LD_DISC_ANNOUNCE;
    m.name_len = 1;
    m.name[0] = 'x';
    uint8_t buf[LD_FILE_META_FIXED + 64];
    size_t n = ld_discovery_encode(buf, sizeof buf, &m);
    ld_conn_send(&c, LD_PKT_DISCOVERY, buf, n, NULL, 0, NULL);
    ld_header_t h;
    const uint8_t *p;
    CHECK_EQ_INT(ld_conn_recv(&c, &h, &p, 5000), LD_OK);

    ld_file_meta_t meta;
    memset(&meta, 0, sizeof meta);
    meta.transfer_id = 5;
    meta.file_size   = 10u * 65536u;
    meta.chunk_size  = 65536;
    meta.chunk_count = 10;
    strcpy(meta.name, "yarim.bin");
    meta.name_len = 9;
    n = ld_file_meta_encode(buf, sizeof buf, &meta);
    ld_conn_send(&c, LD_PKT_FILE_META, buf, n, NULL, 0, NULL);
    CHECK_EQ_INT(ld_conn_recv(&c, &h, &p, 5000), LD_OK);
    CHECK_EQ_INT(h.type, LD_PKT_ACK);
    static uint8_t chunk[65536];
    uint8_t pre[LD_FILE_CHUNK_FIXED];
    ld_file_chunk_encode_prefix(pre, 5, 0);
    ld_conn_send(&c, LD_PKT_FILE_CHUNK, pre, sizeof pre, chunk, sizeof chunk, NULL);

    /* Alıcı .ldpart'a yazıyor ve bir sonraki parçayı bekliyor. */
    uint64_t until = ld_time_ms() + 2000;
    while ((!ld_path_exists(part) || ld_server_active(srv) != 1) && ld_time_ms() < until)
        ld_sleep_ms(10);
    CHECK(ld_path_exists(part));
    CHECK_EQ_INT(ld_server_active(srv), 1);

    uint64_t t0 = ld_time_ms();
    ld_server_stop(srv);
    uint64_t dt = ld_time_ms() - t0;
    fprintf(stderr, "  stop süresi: %llu ms\n", (unsigned long long)dt);
    CHECK(dt < 2000); /* 30 sn'lik okuma zaman aşımını beklemedi */
    CHECK(!ld_path_exists(part));
    CHECK_EQ_INT(done, 1);

    ld_conn_close(&c);
}

int main(int argc, char **argv)
{
    char **uargv = ld_argv_utf8(argc, argv);
    if (uargv && argc > 1)
        snprintf(g_tmp, sizeof g_tmp, "%s", uargv[1]);
    ld_argv_free(argc, uargv);
    if (ld_net_init() != LD_OK)
        return 1;

    snprintf(g_src, sizeof g_src, "%s/srv_src", g_tmp);
    snprintf(g_dst, sizeof g_dst, "%s/srv_dst", g_tmp);
    ld_mkdir(g_tmp);
    ld_mkdir(g_src);
    ld_mkdir(g_dst);

    memset(&g_srv_id, 0, sizeof g_srv_id);
    memset(g_srv_id.device_id, 0x33, 16);
    strcpy(g_srv_id.name, "havuz");
    g_srv_id.tcp_port = 1;
    memset(&g_cli_id, 0, sizeof g_cli_id);
    memset(g_cli_id.device_id, 0x44, 16);
    strcpy(g_cli_id.name, "gonderen");

    RUN(test_concurrent_transfers);
    RUN(test_stop_mid_transfer);

    ld_net_shutdown();
    return TEST_EXIT();
}
