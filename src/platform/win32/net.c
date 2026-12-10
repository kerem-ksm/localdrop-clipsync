/*
 * win32/net.c — Winsock2 soket uygulaması.
 */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "core/error.h"
#include "platform/platform.h"
#include "win32_util.h"

#define SOCK(s) ((SOCKET)(s))

/* ip NULL ise INADDR_ANY. Geçersiz adres → 0. */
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
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0 ? LD_OK : LD_ERR_IO;
}

void ld_net_shutdown(void) { WSACleanup(); }

int ld_sock_last_error(void) { return WSAGetLastError(); }

void ld_sock_shutdown(ld_socket_t s)
{
    if (s != LD_INVALID_SOCKET)
        shutdown(SOCK(s), SD_BOTH);
}

void ld_sock_close(ld_socket_t s)
{
    if (s != LD_INVALID_SOCKET)
        closesocket(SOCK(s));
}

static int set_nonblocking(SOCKET s, int on)
{
    u_long mode = on ? 1u : 0u;
    /* FIONBIO işaretsiz bir sabittir; API ise long bekler (bilinçli cast). */
    return ioctlsocket(s, (long)FIONBIO, &mode) == 0 ? LD_OK : LD_ERR_IO;
}

static void addr_to_str(const struct sockaddr_in *a, char ip[LD_IP_STRLEN])
{
    if (!inet_ntop(AF_INET, &a->sin_addr, ip, LD_IP_STRLEN))
        strcpy(ip, "?");
}

/* ---- TCP ------------------------------------------------------------- */

ld_socket_t ld_tcp_listen(const char *bind_ip, uint16_t port, int backlog,
                          uint16_t *bound_port)
{
    struct in_addr bip;
    if (!parse_ip_or_any(bind_ip, &bip))
        return LD_INVALID_SOCKET;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
        return LD_INVALID_SOCKET;

    /* Windows'ta SO_REUSEADDR başka bir sürecin portu çalmasına izin verir;
     * bunun yerine SO_EXCLUSIVEADDRUSE kullanılır. */
    BOOL excl = TRUE;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&excl, sizeof excl);

    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr   = bip;
    a.sin_port   = htons(port);
    if (bind(s, (struct sockaddr *)&a, sizeof a) != 0 || listen(s, backlog) != 0) {
        closesocket(s);
        return LD_INVALID_SOCKET;
    }
    if (bound_port) {
        int len = sizeof a;
        if (getsockname(s, (struct sockaddr *)&a, &len) == 0)
            *bound_port = ntohs(a.sin_port);
    }
    return (ld_socket_t)s;
}

ld_socket_t ld_tcp_accept(ld_socket_t ls, char ip[LD_IP_STRLEN], uint16_t *port)
{
    struct sockaddr_in a;
    int len = sizeof a;
    SOCKET s = accept(SOCK(ls), (struct sockaddr *)&a, &len);
    if (s == INVALID_SOCKET)
        return LD_INVALID_SOCKET;
    if (ip)
        addr_to_str(&a, ip);
    if (port)
        *port = ntohs(a.sin_port);
    return (ld_socket_t)s;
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

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
        return LD_INVALID_SOCKET;

    if (local_ip) {
        /* Kaynak adresi sabitle: yönlendirme bu arayüzden çıkar. */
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
        if (WSAGetLastError() != WSAEWOULDBLOCK)
            goto fail;
        /* Windows'ta başarısız connect yazılabilirlik değil "exception"
         * kümesinde raporlanır; bu yüzden burada select kullanılır. */
        fd_set wf, ef;
        FD_ZERO(&wf); FD_ZERO(&ef);
        FD_SET(s, &wf); FD_SET(s, &ef);
        struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
        int r = select(0, NULL, &wf, &ef, timeout_ms < 0 ? NULL : &tv);
        if (r <= 0 || FD_ISSET(s, &ef))
            goto fail;
        int err = 0, elen = sizeof err;
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&err, &elen) != 0 || err != 0)
            goto fail;
    }
    if (set_nonblocking(s, 0) != LD_OK)
        goto fail;

    int buf = 1 << 20; /* 1 MiB soket tamponları */
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, (const char *)&buf, sizeof buf);
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *)&buf, sizeof buf);
    return (ld_socket_t)s;

fail:
    closesocket(s);
    return LD_INVALID_SOCKET;
}

/* ---- UDP multicast --------------------------------------------------- */

ld_socket_t ld_udp_multicast_open(const char *group, uint16_t port,
                                  const char *iface_ip)
{
    struct in_addr grp, ifa;
    if (inet_pton(AF_INET, group, &grp) != 1 || !parse_ip_or_any(iface_ip, &ifa))
        return LD_INVALID_SOCKET;

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET)
        return LD_INVALID_SOCKET;

    /* Aynı makinede birden fazla örneğin aynı porta bağlanabilmesi için. */
    BOOL on = TRUE;
    if (setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&on, sizeof on) != 0)
        goto fail;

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
    if (setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, (const char *)&mreq, sizeof mreq) != 0)
        goto fail;
    /* Giden multicast için arayüz; verilmezse yönlendirme tablosu seçer. */
    if (iface_ip &&
        setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, (const char *)&ifa, sizeof ifa) != 0)
        goto fail;

    DWORD ttl = 1, loop = 1; /* Windows bu seçenekler için DWORD bekler */
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, (const char *)&ttl, sizeof ttl);
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_LOOP, (const char *)&loop, sizeof loop);
    return (ld_socket_t)s;

fail:
    closesocket(s);
    return LD_INVALID_SOCKET;
}

int ld_udp_sendto(ld_socket_t s, const void *buf, size_t len, const char *ip,
                  uint16_t port)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port   = htons(port);
    if (len > INT_MAX || inet_pton(AF_INET, ip, &a.sin_addr) != 1)
        return LD_ERR_ARG;
    int r = sendto(SOCK(s), (const char *)buf, (int)len, 0, (struct sockaddr *)&a, sizeof a);
    return r == (int)len ? LD_OK : LD_ERR_IO;
}

long ld_udp_recvfrom(ld_socket_t s, void *buf, size_t cap, char ip[LD_IP_STRLEN])
{
    struct sockaddr_in a;
    int alen = sizeof a;
    int r = recvfrom(SOCK(s), (char *)buf, cap > INT_MAX ? INT_MAX : (int)cap, 0,
                     (struct sockaddr *)&a, &alen);
    if (r == SOCKET_ERROR) {
        /* Datagram tampondan büyükse kesilir; paketi düşür, hata sayma. */
        if (WSAGetLastError() == WSAEMSGSIZE)
            return 0;
        return LD_ERR_IO;
    }
    if (ip)
        addr_to_str(&a, ip);
    return r;
}

/* ---- Genel ----------------------------------------------------------- */

long ld_sock_send(ld_socket_t s, const void *buf, size_t len)
{
    int n = len > INT_MAX ? INT_MAX : (int)len;
    int r = send(SOCK(s), (const char *)buf, n, 0);
    if (r == SOCKET_ERROR) {
        int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK || e == WSAEINTR)
            return 0;
        return (e == WSAECONNRESET || e == WSAECONNABORTED) ? LD_ERR_CLOSED : LD_ERR_IO;
    }
    return r;
}

long ld_sock_sendv(ld_socket_t s, const ld_iovec_t *iov, int iovcnt)
{
    WSABUF bufs[8];
    if (iovcnt <= 0 || iovcnt > 8)
        return LD_ERR_ARG;
    for (int i = 0; i < iovcnt; i++) {
        if (iov[i].len > ULONG_MAX)
            return LD_ERR_ARG;
        bufs[i].buf = (CHAR *)iov[i].base;
        bufs[i].len = (ULONG)iov[i].len;
    }
    DWORD sent = 0;
    if (WSASend(SOCK(s), bufs, (DWORD)iovcnt, &sent, 0, NULL, NULL) == SOCKET_ERROR) {
        int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK || e == WSAEINTR)
            return 0;
        return (e == WSAECONNRESET || e == WSAECONNABORTED) ? LD_ERR_CLOSED : LD_ERR_IO;
    }
    return (long)sent;
}

long ld_sock_recv(ld_socket_t s, void *buf, size_t len)
{
    int n = len > INT_MAX ? INT_MAX : (int)len;
    int r = recv(SOCK(s), (char *)buf, n, 0);
    if (r == SOCKET_ERROR) {
        int e = WSAGetLastError();
        if (e == WSAECONNRESET || e == WSAECONNABORTED)
            return LD_ERR_CLOSED;
        return LD_ERR_IO;
    }
    return r;
}

int ld_sock_wait(ld_socket_t s, int want_write, int timeout_ms)
{
    /* Tek soket için select; WSAPoll'un eski Windows sürümlerindeki
     * hatalarından kaçınır. */
    fd_set fs, ef;
    FD_ZERO(&fs); FD_ZERO(&ef);
    FD_SET(SOCK(s), &fs);
    FD_SET(SOCK(s), &ef);
    struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    int r = select(0, want_write ? NULL : &fs, want_write ? &fs : NULL, &ef,
                   timeout_ms < 0 ? NULL : &tv);
    if (r == SOCKET_ERROR)
        return LD_ERR_IO;
    if (r == 0)
        return 0;
    /* Hata durumunu da "hazır" say: sonraki recv/send hatayı raporlar. */
    return 1;
}

/* ---- Arayüzler ------------------------------------------------------- */

int ld_net_list_ifaces(ld_iface_t *out, int max)
{
    ULONG size = 16 * 1024;
    IP_ADAPTER_ADDRESSES *list = NULL;
    ULONG rc = ERROR_BUFFER_OVERFLOW;
    /* Tampon yetmezse gereken boyut size'a yazılır; birkaç kez dene. */
    for (int attempt = 0; attempt < 3 && rc == ERROR_BUFFER_OVERFLOW; attempt++) {
        free(list);
        list = malloc(size);
        if (!list)
            return LD_ERR_NOMEM;
        rc = GetAdaptersAddresses(AF_INET,
                                  GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                                      GAA_FLAG_SKIP_DNS_SERVER,
                                  NULL, list, &size);
    }
    if (rc != NO_ERROR) {
        free(list);
        return LD_ERR_IO;
    }

    int n = 0;
    for (IP_ADAPTER_ADDRESSES *a = list; a && n < max; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp)
            continue;
        for (IP_ADAPTER_UNICAST_ADDRESS *u = a->FirstUnicastAddress; u && n < max; u = u->Next) {
            if (u->Address.lpSockaddr->sa_family != AF_INET)
                continue;
            struct sockaddr_in *sin = (struct sockaddr_in *)(void *)u->Address.lpSockaddr;
            ld_iface_t *f = &out[n];
            memset(f, 0, sizeof *f);
            if (!inet_ntop(AF_INET, &sin->sin_addr, f->ip, sizeof f->ip))
                continue;
            char *nm = ld_win_to_utf8(a->FriendlyName);
            if (nm) {
                size_t l = strlen(nm);
                if (l >= sizeof f->name)
                    l = sizeof f->name - 1;
                memcpy(f->name, nm, l);
                free(nm);
            }
            f->is_loopback = a->IfType == IF_TYPE_SOFTWARE_LOOPBACK;
            n++;
        }
    }
    free(list);
    return n;
}
