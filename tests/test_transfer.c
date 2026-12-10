/*
 * test_transfer.c — Loopback üzerinde uçtan uca dosya aktarımı.
 *
 * Gerçek gönderici ile: çok parçalı dosya, boş dosya, ad çakışması, ret.
 * Ham paketlerle (kötü niyetli/bozuk gönderici): yanlış SHA-256, sıra dışı
 * parça, güvensiz dosya adı.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/error.h"
#include "core/protocol.h"
#include "core/sha256.h"
#include "net/conn.h"
#include "net/transfer.h"
#include "platform/platform.h"
#include "test_util.h"

static char g_tmp[1024] = "./test_tmp";
static char g_src[1200], g_dst[1200];

static ld_identity_t g_srv_id, g_cli_id;

/* ---- Yardımcılar ----------------------------------------------------- */

static void path_join(char *out, size_t cap, const char *dir, const char *name)
{
    snprintf(out, cap, "%s/%s", dir, name);
}

static int write_file(const char *path, const uint8_t *data, size_t len)
{
    ld_file_remove(path);
    ld_file_t *f;
    int r = ld_file_create_excl(path, &f);
    if (r != LD_OK)
        return r;
    r = ld_file_write_all(f, data, len);
    ld_file_close(f);
    return r;
}

/* Dosyayı belleğe oku (testler için küçük dosyalar). */
static uint8_t *read_file(const char *path, size_t *len)
{
    ld_file_t *f;
    uint64_t size;
    int64_t mt;
    if (ld_file_open_read(path, &f, &size, &mt) != LD_OK)
        return NULL;
    uint8_t *buf = malloc(size ? (size_t)size : 1);
    size_t got = 0;
    while (buf && got < size) {
        long n = ld_file_read(f, buf + got, (size_t)size - got);
        if (n <= 0) { free(buf); buf = NULL; break; }
        got += (size_t)n;
    }
    ld_file_close(f);
    *len = got;
    return buf;
}

static void rm_dst(const char *name)
{
    char p[1400];
    path_join(p, sizeof p, g_dst, name);
    ld_file_remove(p);
    strcat(p, ".ldpart");
    ld_file_remove(p);
}

static int dst_exists(const char *name)
{
    char p[1400];
    path_join(p, sizeof p, g_dst, name);
    return ld_path_exists(p);
}

/* ---- Sunucu iş parçacığı --------------------------------------------- */

typedef struct {
    ld_socket_t ls;
    int         accept_answer;  /* accept geri çağrısının cevabı */
    int         serve_result;
    ld_transfer_result_t last;  /* son on_done */
    int         done_count;
} server_t;

static int srv_accept(void *user, const char *peer, const char *ip, const ld_file_meta_t *m)
{
    (void)peer; (void)ip; (void)m;
    return ((server_t *)user)->accept_answer;
}

static void srv_done(void *user, const ld_transfer_result_t *res)
{
    server_t *s = user;
    s->last = *res;
    s->done_count++;
}

/* Tek bir bağlantıya hizmet et ve çık. */
static void server_once(void *arg)
{
    server_t *s = arg;
    char ip[LD_IP_STRLEN];
    if (ld_sock_wait(s->ls, 0, 10000) != 1) {
        s->serve_result = LD_ERR_TIMEOUT;
        return;
    }
    ld_socket_t c = ld_tcp_accept(s->ls, ip, NULL);
    if (c == LD_INVALID_SOCKET) {
        s->serve_result = LD_ERR_IO;
        return;
    }
    ld_recv_opts_t o;
    memset(&o, 0, sizeof o);
    o.self       = &g_srv_id;
    o.dir        = g_dst;
    o.timeout_ms = 5000;
    o.accept     = srv_accept;
    o.on_done    = srv_done;
    o.user       = s;
    s->serve_result = ld_transfer_serve_conn(c, ip, &o);
    ld_sock_close(c);
}

typedef struct {
    server_t     srv;
    ld_thread_t *th;
    uint16_t     port;
} harness_t;

static int start_server(harness_t *h, int accept_answer)
{
    memset(h, 0, sizeof *h);
    h->srv.ls = ld_tcp_listen(NULL, 0, 4, &h->port);
    h->srv.accept_answer = accept_answer;
    h->srv.serve_result  = 12345;
    if (h->srv.ls == LD_INVALID_SOCKET)
        return LD_ERR_IO;
    return ld_thread_start(&h->th, server_once, &h->srv);
}

static void stop_server(harness_t *h)
{
    ld_thread_join(h->th);
    ld_sock_close(h->srv.ls);
}

static int send_path(harness_t *h, const char *path, ld_transfer_result_t *res)
{
    ld_send_opts_t o;
    memset(&o, 0, sizeof o);
    o.self       = &g_cli_id;
    o.ip         = "127.0.0.1";
    o.port       = h->port;
    o.path       = path;
    o.timeout_ms = 5000;
    return ld_transfer_send_file(&o, res);
}

/* ---- Gerçek gönderici ile ------------------------------------------- */

static void roundtrip(const char *name, size_t size, const char *expect_saved_name)
{
    uint8_t *data = malloc(size ? size : 1);
    CHECK(data != NULL);
    if (!data) return;
    uint32_t x = 2463534242u;
    for (size_t i = 0; i < size; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; data[i] = (uint8_t)x; }

    char src[1400];
    path_join(src, sizeof src, g_src, name);
    CHECK_EQ_INT(write_file(src, data, size), LD_OK);

    harness_t h;
    CHECK_EQ_INT(start_server(&h, 1), LD_OK);
    ld_transfer_result_t res;
    int r = send_path(&h, src, &res);
    stop_server(&h);

    CHECK_EQ_INT(r, LD_OK);
    CHECK_EQ_INT(h.srv.serve_result, LD_OK);
    CHECK_EQ_INT(h.srv.done_count, 1);
    CHECK_EQ_INT(h.srv.last.status, LD_OK);
    CHECK(res.bytes == size);
    CHECK(strcmp(res.peer_name, "sunucu") == 0);
    CHECK(strcmp(h.srv.last.peer_name, "istemci") == 0);

    uint8_t expect_sha[32];
    ld_sha256(data, size, expect_sha);
    CHECK_MEM(res.sha256, expect_sha, 32);
    CHECK_MEM(h.srv.last.sha256, expect_sha, 32);

    CHECK(dst_exists(expect_saved_name));
    char saved[1400];
    path_join(saved, sizeof saved, g_dst, expect_saved_name);
    CHECK(strcmp(h.srv.last.saved_path, saved) == 0);
    size_t got_len = 0;
    uint8_t *got = read_file(saved, &got_len);
    CHECK(got != NULL);
    CHECK(got_len == size);
    CHECK(got && got_len == size && memcmp(got, data, size) == 0);

    char part[1500];
    snprintf(part, sizeof part, "%s.ldpart", saved);
    CHECK(!ld_path_exists(part));

    free(got);
    free(data);
}

static void test_multichunk(void)
{
    rm_dst("büyük dosya.bin");
    /* 64 KiB'ın katı olmayan, ~3.2 MiB: 50 parça, son parça kısa. */
    roundtrip("büyük dosya.bin", 50u * 65536u + 4321u, "büyük dosya.bin");
}

static void test_exact_multiple_and_collision(void)
{
    rm_dst("tam.bin");
    rm_dst("tam (1).bin");
    roundtrip("tam.bin", 4u * 65536u, "tam.bin");
    /* Aynı ad tekrar → üzerine yazılmaz, "tam (1).bin" olur. */
    roundtrip("tam.bin", 1000, "tam (1).bin");
}

static void test_empty_file(void)
{
    rm_dst("bos.txt");
    roundtrip("bos.txt", 0, "bos.txt");
}

static void test_rejected(void)
{
    rm_dst("ret.bin");
    char src[1400];
    path_join(src, sizeof src, g_src, "ret.bin");
    CHECK_EQ_INT(write_file(src, (const uint8_t *)"abc", 3), LD_OK);

    harness_t h;
    CHECK_EQ_INT(start_server(&h, 0), LD_OK);
    ld_transfer_result_t res;
    int r = send_path(&h, src, &res);
    stop_server(&h);

    CHECK_EQ_INT(r, LD_ERR_REMOTE);
    CHECK_EQ_INT(res.remote_code, LD_E_REJECTED);
    CHECK_EQ_INT(h.srv.serve_result, LD_OK);
    CHECK(!dst_exists("ret.bin"));
    CHECK(!dst_exists("ret.bin.ldpart"));
}

static void test_missing_source(void)
{
    ld_transfer_result_t res;
    ld_send_opts_t o;
    memset(&o, 0, sizeof o);
    o.self = &g_cli_id;
    o.ip   = "127.0.0.1";
    o.port = 1;
    o.path = "yok/boyle-bir-dosya.bin";
    CHECK_EQ_INT(ld_transfer_send_file(&o, &res), LD_ERR_NOTFOUND);
}

/* ---- Ham paketlerle (bozuk gönderici) -------------------------------- */

static int raw_connect(harness_t *h, ld_conn_t *c)
{
    ld_conn_init(c, ld_tcp_connect("127.0.0.1", h->port, 3000, NULL), 5000);
    if (c->s == LD_INVALID_SOCKET)
        return LD_ERR_IO;

    ld_discovery_msg_t m;
    memset(&m, 0, sizeof m);
    m.kind = LD_DISC_ANNOUNCE;
    memcpy(m.device_id, g_cli_id.device_id, 16);
    m.name_len = 3;
    memcpy(m.name, "ham", 3);
    uint8_t buf[128];
    size_t n = ld_discovery_encode(buf, sizeof buf, &m);
    int r = ld_conn_send(c, LD_PKT_DISCOVERY, buf, n, NULL, 0, NULL);
    if (r != LD_OK)
        return r;
    ld_header_t hd;
    const uint8_t *p;
    r = ld_conn_recv(c, &hd, &p, 5000);
    return (r == LD_OK && hd.type == LD_PKT_DISCOVERY) ? LD_OK : LD_ERR_PROTO;
}

static int raw_meta(ld_conn_t *c, uint64_t tid, const char *name, uint64_t size,
                    uint16_t *err_code)
{
    ld_file_meta_t m;
    memset(&m, 0, sizeof m);
    m.transfer_id = tid;
    m.file_size   = size;
    m.chunk_size  = LD_CHUNK_DEFAULT;
    m.chunk_count = ld_chunk_count(size, LD_CHUNK_DEFAULT);
    m.name_len    = (uint16_t)strlen(name);
    memcpy(m.name, name, m.name_len);
    uint8_t buf[LD_FILE_META_FIXED + LD_MAX_NAME];
    size_t n = ld_file_meta_encode(buf, sizeof buf, &m);
    int r = ld_conn_send(c, LD_PKT_FILE_META, buf, n, NULL, 0, NULL);
    if (r != LD_OK)
        return r;
    ld_header_t h;
    const uint8_t *p;
    r = ld_conn_recv(c, &h, &p, 5000);
    if (r != LD_OK)
        return r;
    if (h.type == LD_PKT_ERROR) {
        ld_error_msg_t e;
        ld_error_decode(p, h.payload_len, &e);
        *err_code = e.code;
        return LD_ERR_REMOTE;
    }
    return h.type == LD_PKT_ACK ? LD_OK : LD_ERR_PROTO;
}

static int raw_chunk(ld_conn_t *c, uint64_t tid, uint32_t idx, const void *d, size_t n)
{
    uint8_t pre[LD_FILE_CHUNK_FIXED];
    ld_file_chunk_encode_prefix(pre, tid, idx);
    return ld_conn_send(c, LD_PKT_FILE_CHUNK, pre, sizeof pre, d, n, NULL);
}

static uint16_t expect_error(ld_conn_t *c)
{
    ld_header_t h;
    const uint8_t *p;
    if (ld_conn_recv(c, &h, &p, 5000) != LD_OK || h.type != LD_PKT_ERROR)
        return 0;
    ld_error_msg_t e;
    return ld_error_decode(p, h.payload_len, &e) == LD_OK ? e.code : 0;
}

static void test_hash_mismatch(void)
{
    rm_dst("hash.bin");
    harness_t h;
    CHECK_EQ_INT(start_server(&h, 1), LD_OK);
    ld_conn_t c;
    CHECK_EQ_INT(raw_connect(&h, &c), LD_OK);

    uint16_t code = 0;
    CHECK_EQ_INT(raw_meta(&c, 99, "hash.bin", 5, &code), LD_OK);
    CHECK_EQ_INT(raw_chunk(&c, 99, 0, "hello", 5), LD_OK);

    ld_file_end_t end = { 99, 5, { 0 } }; /* sıfır özet: kesinlikle yanlış */
    uint8_t eb[LD_FILE_END_SIZE];
    ld_file_end_encode(eb, sizeof eb, &end);
    CHECK_EQ_INT(ld_conn_send(&c, LD_PKT_FILE_END, eb, sizeof eb, NULL, 0, NULL), LD_OK);
    CHECK_EQ_INT(expect_error(&c), LD_E_HASH_MISMATCH);
    ld_conn_close(&c);
    stop_server(&h);

    CHECK_EQ_INT(h.srv.last.status, LD_ERR_HASH);
    CHECK(!dst_exists("hash.bin"));
    CHECK(!dst_exists("hash.bin.ldpart")); /* geçici dosya temizlendi */
}

static void test_out_of_order(void)
{
    rm_dst("sira.bin");
    harness_t h;
    CHECK_EQ_INT(start_server(&h, 1), LD_OK);
    ld_conn_t c;
    CHECK_EQ_INT(raw_connect(&h, &c), LD_OK);

    static uint8_t blk[65536];
    uint16_t code = 0;
    CHECK_EQ_INT(raw_meta(&c, 7, "sira.bin", sizeof blk * 2, &code), LD_OK);
    CHECK_EQ_INT(raw_chunk(&c, 7, 1, blk, sizeof blk), LD_OK); /* 0 yerine 1 */
    CHECK_EQ_INT(expect_error(&c), LD_E_PROTOCOL);
    ld_conn_close(&c);
    stop_server(&h);

    CHECK_EQ_INT(h.srv.serve_result, LD_ERR_PROTO);
    CHECK(!dst_exists("sira.bin"));
    CHECK(!dst_exists("sira.bin.ldpart"));
}

static void test_bad_names(void)
{
    harness_t h;
    CHECK_EQ_INT(start_server(&h, 1), LD_OK);
    ld_conn_t c;
    CHECK_EQ_INT(raw_connect(&h, &c), LD_OK);

    const char *bad[] = { "../kacis.txt", "alt/dizin.txt", "CON", "x:y" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        uint16_t code = 0;
        CHECK_EQ_INT(raw_meta(&c, 100 + i, bad[i], 1, &code), LD_ERR_REMOTE);
        CHECK_EQ_INT(code, LD_E_BAD_NAME);
    }
    /* Ret sonrası bağlantı hâlâ kullanılabilir olmalı. */
    rm_dst("sonra.txt");
    uint16_t code = 0;
    CHECK_EQ_INT(raw_meta(&c, 200, "sonra.txt", 0, &code), LD_OK);
    uint8_t digest[32], eb[LD_FILE_END_SIZE];
    ld_sha256("", 0, digest);
    ld_file_end_t end = { 200, 0, { 0 } };
    memcpy(end.sha256, digest, 32);
    ld_file_end_encode(eb, sizeof eb, &end);
    CHECK_EQ_INT(ld_conn_send(&c, LD_PKT_FILE_END, eb, sizeof eb, NULL, 0, NULL), LD_OK);
    ld_header_t hd;
    const uint8_t *p;
    CHECK_EQ_INT(ld_conn_recv(&c, &hd, &p, 5000), LD_OK);
    CHECK_EQ_INT(hd.type, LD_PKT_ACK);

    ld_conn_close(&c);
    stop_server(&h);
    CHECK_EQ_INT(h.srv.serve_result, LD_OK);
    CHECK(dst_exists("sonra.txt"));
}

int main(int argc, char **argv)
{
    char **uargv = ld_argv_utf8(argc, argv);
    if (uargv && argc > 1)
        snprintf(g_tmp, sizeof g_tmp, "%s", uargv[1]);
    ld_argv_free(argc, uargv);

    if (ld_net_init() != LD_OK)
        return 1;

    snprintf(g_src, sizeof g_src, "%s/xfer_src", g_tmp);
    snprintf(g_dst, sizeof g_dst, "%s/xfer_dst", g_tmp);
    ld_mkdir(g_tmp);
    ld_mkdir(g_src);
    ld_mkdir(g_dst);

    memset(&g_srv_id, 0, sizeof g_srv_id);
    memset(g_srv_id.device_id, 0x11, 16);
    strcpy(g_srv_id.name, "sunucu");
    g_srv_id.tcp_port = 1;
    memset(&g_cli_id, 0, sizeof g_cli_id);
    memset(g_cli_id.device_id, 0x22, 16);
    strcpy(g_cli_id.name, "istemci");

    RUN(test_multichunk);
    RUN(test_exact_multiple_and_collision);
    RUN(test_empty_file);
    RUN(test_rejected);
    RUN(test_missing_source);
    RUN(test_hash_mismatch);
    RUN(test_out_of_order);
    RUN(test_bad_names);

    ld_net_shutdown();
    return TEST_EXIT();
}
