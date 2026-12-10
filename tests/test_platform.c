/*
 * test_platform.c — PAL: loopback TCP, kısmi okuma/yazma, dosya işlemleri.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/error.h"
#include "platform/platform.h"
#include "test_util.h"

/* Geçici dizin: argv[1] (CTest verir), yoksa çalışma dizini. */
static const char *g_tmpdir = "./test_tmp";
#define LD_TEST_TMPDIR g_tmpdir

typedef struct {
    ld_socket_t ls;
    size_t      total;
    int         ok;
} echo_ctx_t;

/* Sunucu: bağlantıyı kabul et, gelen her şeyi küçük parçalarla geri yolla. */
static void echo_server(void *p)
{
    echo_ctx_t *c = p;
    char ip[LD_IP_STRLEN];
    ld_socket_t s = ld_tcp_accept(c->ls, ip, NULL);
    if (s == LD_INVALID_SOCKET)
        return;
    unsigned char buf[777]; /* bilerek tuhaf boyut: kısmi okuma */
    size_t got = 0;
    while (got < c->total) {
        long n = ld_sock_recv(s, buf, sizeof buf);
        if (n <= 0)
            break;
        size_t off = 0;
        while (off < (size_t)n) {
            long w = ld_sock_send(s, buf + off, (size_t)n - off);
            if (w < 0)
                goto out;
            off += (size_t)w;
        }
        got += (size_t)n;
    }
    c->ok = got == c->total;
out:
    ld_sock_close(s);
}

static void test_tcp_loopback(void)
{
    uint16_t port = 0;
    ld_socket_t ls = ld_tcp_listen(NULL, 0, 4, &port);
    CHECK(ls != LD_INVALID_SOCKET);
    CHECK(port != 0);
    if (ls == LD_INVALID_SOCKET)
        return;

    const size_t total = 3u * 1024u * 1024u + 17u;
    unsigned char *out = malloc(total), *in = malloc(total);
    CHECK(out && in);
    if (!out || !in) { free(out); free(in); ld_sock_close(ls); return; }
    for (size_t i = 0; i < total; i++)
        out[i] = (unsigned char)(i * 31u + (i >> 13));

    echo_ctx_t ctx = { ls, total, 0 };
    ld_thread_t *th = NULL;
    CHECK_EQ_INT(ld_thread_start(&th, echo_server, &ctx), LD_OK);

    ld_socket_t s = ld_tcp_connect("127.0.0.1", port, 3000, NULL);
    CHECK(s != LD_INVALID_SOCKET);

    /* Gönderme ve okuma iç içe: aksi halde iki tarafın tamponları dolup
     * kilitlenir. sendv'yi iki parçalı iovec ile kullan. */
    size_t sent = 0, recvd = 0;
    while (s != LD_INVALID_SOCKET && recvd < total) {
        if (sent < total && ld_sock_wait(s, 1, 0) == 1) {
            size_t n = total - sent < 50000 ? total - sent : 50000;
            ld_iovec_t iov[2] = { { out + sent, n / 2 }, { out + sent + n / 2, n - n / 2 } };
            long w = ld_sock_sendv(s, iov, 2);
            if (w < 0) break;
            sent += (size_t)w;
        }
        if (ld_sock_wait(s, 0, 10) == 1) {
            long r = ld_sock_recv(s, in + recvd, total - recvd);
            if (r <= 0) break;
            recvd += (size_t)r;
        }
    }
    CHECK_EQ_INT(recvd, total);
    CHECK(recvd == total && memcmp(in, out, total) == 0);

    ld_sock_close(s);
    ld_thread_join(th);
    CHECK(ctx.ok);
    ld_sock_close(ls);
    free(out);
    free(in);
}

static void test_connect_refused(void)
{
    /* Dinlenmeyen bir port: bağlantı başarısız ya da zaman aşımı olmalı. */
    uint16_t port = 0;
    ld_socket_t ls = ld_tcp_listen(NULL, 0, 1, &port);
    ld_sock_close(ls); /* portu serbest bırak */
    ld_socket_t s = ld_tcp_connect("127.0.0.1", port, 3000, NULL);
    CHECK(s == LD_INVALID_SOCKET);
    ld_sock_close(s);
    CHECK(ld_tcp_connect("not-an-ip", 1, 100, NULL) == LD_INVALID_SOCKET);
}

static void test_iface_binding(void)
{
    CHECK(ld_ipv4_valid("192.168.1.10"));
    CHECK(!ld_ipv4_valid("192.168.1"));
    CHECK(!ld_ipv4_valid("bir-ad"));
    CHECK(!ld_ipv4_valid(NULL));

    ld_iface_t list[32];
    int n = ld_net_list_ifaces(list, 32);
    CHECK(n >= 1);
    int has_lo = 0;
    for (int i = 0; i < n; i++)
        if (strcmp(list[i].ip, "127.0.0.1") == 0)
            has_lo = 1;
    CHECK(has_lo);

    /* Yalnız 127.0.0.1'e bağlı dinleyici + o adresten giden bağlantı. */
    uint16_t port = 0;
    ld_socket_t ls = ld_tcp_listen("127.0.0.1", 0, 1, &port);
    CHECK(ls != LD_INVALID_SOCKET);
    ld_socket_t c = ld_tcp_connect("127.0.0.1", port, 3000, "127.0.0.1");
    CHECK(c != LD_INVALID_SOCKET);
    char ip[LD_IP_STRLEN] = "";
    ld_socket_t a = ld_tcp_accept(ls, ip, NULL);
    CHECK(a != LD_INVALID_SOCKET);
    CHECK(strcmp(ip, "127.0.0.1") == 0);
    ld_sock_close(a);
    ld_sock_close(c);
    ld_sock_close(ls);

    CHECK(ld_tcp_listen("10.255.255.254", 0, 1, NULL) == LD_INVALID_SOCKET); /* yerel değil */
    CHECK(ld_udp_multicast_open("239.255.42.99", 47912, "bozuk") == LD_INVALID_SOCKET);
}

static void test_files(void)
{
    char dir[512], a[600], b[600];
    snprintf(dir, sizeof dir, "%s/plat_ğüş", LD_TEST_TMPDIR);
    CHECK_EQ_INT(ld_mkdir(LD_TEST_TMPDIR), LD_OK);
    CHECK_EQ_INT(ld_mkdir(dir), LD_OK);
    CHECK_EQ_INT(ld_mkdir(dir), LD_OK); /* tekrar: hata değil */
    snprintf(a, sizeof a, "%s/a ç.bin", dir);
    snprintf(b, sizeof b, "%s/b ç.bin", dir);
    ld_file_remove(a);
    ld_file_remove(b);

    ld_file_t *f = NULL;
    CHECK_EQ_INT(ld_file_create_excl(a, &f), LD_OK);
    CHECK_EQ_INT(ld_file_write_all(f, "merhaba", 7), LD_OK);
    CHECK_EQ_INT(ld_file_sync(f), LD_OK);
    ld_file_close(f);

    CHECK_EQ_INT(ld_file_create_excl(a, &f), LD_ERR_EXISTS);
    CHECK(ld_path_exists(a));

    uint64_t size = 0;
    int64_t mtime = 0;
    CHECK_EQ_INT(ld_file_open_read(a, &f, &size, &mtime), LD_OK);
    CHECK(size == 7);
    CHECK(mtime > 1600000000); /* 2020 sonrası */
    char buf[16];
    CHECK_EQ_INT(ld_file_read(f, buf, sizeof buf), 7);
    CHECK_EQ_INT(ld_file_read(f, buf, sizeof buf), 0); /* EOF */
    ld_file_close(f);

    CHECK_EQ_INT(ld_file_rename_noreplace(a, b), LD_OK);
    CHECK(!ld_path_exists(a) && ld_path_exists(b));

    /* Hedef varken yeniden adlandırma üzerine yazmamalı. */
    CHECK_EQ_INT(ld_file_create_excl(a, &f), LD_OK);
    ld_file_close(f);
    CHECK_EQ_INT(ld_file_rename_noreplace(a, b), LD_ERR_EXISTS);

    uint64_t freeb = 0;
    CHECK_EQ_INT(ld_disk_free(dir, &freeb), LD_OK);
    CHECK(freeb > 0);

    CHECK_EQ_INT(ld_file_open_read(dir, &f, &size, &mtime) == LD_OK, 0); /* dizin */
    CHECK_EQ_INT(ld_file_remove(a), LD_OK);
    CHECK_EQ_INT(ld_file_remove(b), LD_OK);
    CHECK_EQ_INT(ld_file_remove(b), LD_ERR_NOTFOUND);
}

static void test_misc(void)
{
    uint8_t r1[16] = { 0 }, r2[16] = { 0 };
    CHECK_EQ_INT(ld_random_bytes(r1, sizeof r1), LD_OK);
    CHECK_EQ_INT(ld_random_bytes(r2, sizeof r2), LD_OK);
    CHECK(memcmp(r1, r2, 16) != 0);

    uint64_t t0 = ld_time_ms();
    ld_sleep_ms(50);
    uint64_t dt = ld_time_ms() - t0;
    CHECK(dt >= 40 && dt < 1000);

    char host[256];
    CHECK_EQ_INT(ld_hostname(host, sizeof host), LD_OK);
    CHECK(host[0] != '\0');

    ld_mutex_t *m = ld_mutex_create();
    CHECK(m != NULL);
    ld_mutex_lock(m);
    ld_mutex_unlock(m);
    ld_mutex_destroy(m);
}

int main(int argc, char **argv)
{
    char **uargv = ld_argv_utf8(argc, argv);
    if (uargv && argc > 1)
        g_tmpdir = uargv[1];
    if (ld_net_init() != LD_OK) {
        fprintf(stderr, "ld_net_init başarısız\n");
        return 1;
    }
    RUN(test_tcp_loopback);
    RUN(test_connect_refused);
    RUN(test_iface_binding);
    RUN(test_files);
    RUN(test_misc);
    ld_net_shutdown();
    int rc = TEST_EXIT();
    ld_argv_free(argc, uargv);
    return rc;
}
