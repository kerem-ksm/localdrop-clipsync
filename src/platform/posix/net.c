/*
 * posix/net.c — BSD soketleri (Linux + macOS).
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE /* glibc: getifaddrs, IFF_* */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>

#include "core/error.h"
#include "platform/platform.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0 /* macOS: SIGPIPE, ld_net_init'te yok sayılır */
#endif

static int parse_ip_or_any(const char *ip, struct in_addr *out)
{
    if (!ip) {
        out->s_addr = htonl(INADDR_ANY);
        return 1;
    }
    return inet_pton(AF_INET, ip, out) == 1;
}

int ld_ipv4_valid(const char *ip)
{
    struct in_addr a;
    return ip && inet_pton(AF_INET, ip, &a) == 1;
}

int ld_net_init(void)
{
    /* Kapanmış bir sokete yazmak süreci öldürmesin; hata EPIPE olarak döner. */
    signal(SIGPIPE, SIG_IGN);
    return LD_OK;
}

void ld_net_shutdown(void) {}

int ld_sock_last_error(void) { return errno; }

void ld_sock_shutdown(ld_socket_t s)
{
    if (s != LD_INVALID_SOCKET)
        shutdown(s, SHUT_RDWR);
}

void ld_sock_close(ld_socket_t s)
{
    if (s != LD_INVALID_SOCKET)
        close(s);
}

static int set_nonblocking(int s, int on)
{
    int fl = fcntl(s, F_GETFL, 0);
    if (fl < 0)
        return LD_ERR_IO;
    fl = on ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK);
    return fcntl(s, F_SETFL, fl) == 0 ? LD_OK : LD_ERR_IO;
}

static void set_cloexec(int s) { fcntl(s, F_SETFD, FD_CLOEXEC); }

static void addr_to_str(const struct sockaddr_in *a, char ip[LD_IP_STRLEN])
{
    if (!inet_ntop(AF_INET, &a->sin_addr, ip, LD_IP_STRLEN))
        strcpy(ip, "?");
}

static int wait_fd(int s, short events, int timeout_ms)
{
    struct pollfd p = { s, events, 0 };
    for (;;) {
        int r = poll(&p, 1, timeout_ms);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0)
            return LD_ERR_IO;
        return r > 0 ? 1 : 0;
    }
}

/* ---- TCP ------------------------------------------------------------- */

ld_socket_t ld_tcp_listen(const char *bind_ip, uint16_t port, int backlog,
                          uint16_t *bound_port)
{
    struct in_addr bip;
    if (!parse_ip_or_any(bind_ip, &bip))
        return LD_INVALID_SOCKET;
    int s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s < 0)
        return LD_INVALID_SOCKET;
    set_cloexec(s);

    /* POSIX'te SO_REUSEADDR yalnız TIME_WAIT'teki portu yeniden kullanır. */
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);

    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr   = bip;
    a.sin_port   = htons(port);
    if (bind(s, (struct sockaddr *)&a, sizeof a) != 0 || listen(s, backlog) != 0) {
        close(s);
        return LD_INVALID_SOCKET;
    }
    if (bound_port) {
        socklen_t len = sizeof a;
        if (getsockname(s, (struct sockaddr *)&a, &len) == 0)
            *bound_port = ntohs(a.sin_port);
    }
    return s;
}

ld_socket_t ld_tcp_accept(ld_socket_t ls, char ip[LD_IP_STRLEN], uint16_t *port)
{
    struct sockaddr_in a;
    socklen_t len = sizeof a;
    int s;
    do {
        s = accept(ls, (struct sockaddr *)&a, &len);
    } while (s < 0 && errno == EINTR);
    if (s < 0)
        return LD_INVALID_SOCKET;
    set_cloexec(s);
#ifdef SO_NOSIGPIPE
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
    if (ip)
        addr_to_str(&a, ip);
    if (port)
        *port = ntohs(a.sin_port);
    return s;
}

ld_socket_t ld_tcp_connect(const char *ip, uint16_t port, int timeout_ms,
                           const char *local_ip)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port   = htons(port);
    if (inet_pton(AF_INET, ip, &a.sin_addr) != 1)
        return LD_INVALID_SOCKET;

    int s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s < 0)
        return LD_INVALID_SOCKET;
    set_cloexec(s);
#ifdef SO_NOSIGPIPE
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif

    if (local_ip) {
        struct sockaddr_in la;
        memset(&la, 0, sizeof la);
        la.sin_family = AF_INET;
        if (inet_pton(AF_INET, local_ip, &la.sin_addr) != 1 ||
            bind(s, (struct sockaddr *)&la, sizeof la) != 0)
            goto fail;
    }

    if (set_nonblocking(s, 1) != LD_OK)
        goto fail;
    if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) {
        if (errno != EINPROGRESS && errno != EINTR)
            goto fail;
        if (wait_fd(s, POLLOUT, timeout_ms) != 1)
            goto fail;
        int err = 0;
        socklen_t elen = sizeof err;
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &elen) != 0 || err != 0)
            goto fail;
    }
    if (set_nonblocking(s, 0) != LD_OK)
        goto fail;

    int buf = 1 << 20;
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, &buf, sizeof buf);
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, &buf, sizeof buf);
    return s;

fail:
    close(s);
    return LD_INVALID_SOCKET;
}

/* ---- UDP multicast --------------------------------------------------- */

ld_socket_t ld_udp_multicast_open(const char *group, uint16_t port,
                                  const char *iface_ip)
{
    struct in_addr grp, ifa;
    if (inet_pton(AF_INET, group, &grp) != 1 || !parse_ip_or_any(iface_ip, &ifa))
        return LD_INVALID_SOCKET;

    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0)
        return LD_INVALID_SOCKET;
    set_cloexec(s);

    int on = 1;
    if (setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on) != 0)
        goto fail;
#if defined(__APPLE__) || defined(__FreeBSD__)
    /* BSD türevlerinde aynı UDP portunu paylaşmak için gerekli. */
    if (setsockopt(s, SOL_SOCKET, SO_REUSEPORT, &on, sizeof on) != 0)
        goto fail;
#endif

    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family      = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port        = htons(port);
    if (bind(s, (struct sockaddr *)&a, sizeof a) != 0)
        goto fail;

    struct ip_mreq mreq;
    mreq.imr_multiaddr = grp;
    mreq.imr_interface = ifa;
    if (setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof mreq) != 0)
        goto fail;
    if (iface_ip && setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, &ifa, sizeof ifa) != 0)
        goto fail;

    /* BSD/macOS u_char bekler; Linux her ikisini de kabul eder. */
    unsigned char ttl = 1, loop = 1;
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof loop);
    return s;

fail:
    close(s);
    return LD_INVALID_SOCKET;
}

int ld_udp_sendto(ld_socket_t s, const void *buf, size_t len, const char *ip,
                  uint16_t port)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port   = htons(port);
    if (inet_pton(AF_INET, ip, &a.sin_addr) != 1)
        return LD_ERR_ARG;
    ssize_t r;
    do {
        r = sendto(s, buf, len, 0, (struct sockaddr *)&a, sizeof a);
    } while (r < 0 && errno == EINTR);
    return r == (ssize_t)len ? LD_OK : LD_ERR_IO;
}

long ld_udp_recvfrom(ld_socket_t s, void *buf, size_t cap, char ip[LD_IP_STRLEN])
{
    struct sockaddr_in a;
    socklen_t alen = sizeof a;
    ssize_t r;
    do {
        r = recvfrom(s, buf, cap, 0, (struct sockaddr *)&a, &alen);
    } while (r < 0 && errno == EINTR);
    if (r < 0)
        return LD_ERR_IO;
    if (ip)
        addr_to_str(&a, ip);
    return (long)r;
}

/* ---- Genel ----------------------------------------------------------- */

static long map_send_err(void)
{
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
        return 0;
    if (errno == EPIPE || errno == ECONNRESET)
        return LD_ERR_CLOSED;
    return LD_ERR_IO;
}

long ld_sock_send(ld_socket_t s, const void *buf, size_t len)
{
    ssize_t r = send(s, buf, len, MSG_NOSIGNAL);
    return r < 0 ? map_send_err() : (long)r;
}

long ld_sock_sendv(ld_socket_t s, const ld_iovec_t *iov, int iovcnt)
{
    struct iovec v[8];
    if (iovcnt <= 0 || iovcnt > 8)
        return LD_ERR_ARG;
    for (int i = 0; i < iovcnt; i++) {
        v[i].iov_base = (void *)(uintptr_t)iov[i].base;
        v[i].iov_len  = iov[i].len;
    }
    struct msghdr mh;
    memset(&mh, 0, sizeof mh);
    mh.msg_iov    = v;
    /* Linux/glibc: size_t, macOS: int → alanın kendi tipine dönüştür
     * (-Wsign-conversion / -Wconversion her iki platformda da temiz kalsın). */
    mh.msg_iovlen = (__typeof__(mh.msg_iovlen))iovcnt;
    ssize_t r = sendmsg(s, &mh, MSG_NOSIGNAL);
    return r < 0 ? map_send_err() : (long)r;
}

long ld_sock_recv(ld_socket_t s, void *buf, size_t len)
{
    ssize_t r;
    do {
        r = recv(s, buf, len, 0);
    } while (r < 0 && errno == EINTR);
    if (r < 0)
        return errno == ECONNRESET ? LD_ERR_CLOSED : LD_ERR_IO;
    return (long)r;
}

int ld_sock_wait(ld_socket_t s, int want_write, int timeout_ms)
{
    return wait_fd(s, (short)(want_write ? POLLOUT : POLLIN), timeout_ms);
}

/* ---- Arayüzler ------------------------------------------------------- */

int ld_net_list_ifaces(ld_iface_t *out, int max)
{
    struct ifaddrs *list = NULL;
    if (getifaddrs(&list) != 0)
        return LD_ERR_IO;
    int n = 0;
    for (struct ifaddrs *a = list; a && n < max; a = a->ifa_next) {
        if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !(a->ifa_flags & IFF_UP))
            continue;
        ld_iface_t *f = &out[n];
        memset(f, 0, sizeof *f);
        const struct sockaddr_in *sin = (const struct sockaddr_in *)(const void *)a->ifa_addr;
        if (!inet_ntop(AF_INET, &sin->sin_addr, f->ip, sizeof f->ip))
            continue;
        strncpy(f->name, a->ifa_name, sizeof f->name - 1);
        f->is_loopback = (a->ifa_flags & IFF_LOOPBACK) != 0;
        n++;
    }
    freeifaddrs(list);
    return n;
}
