#include "discovery.h"

#include <stdlib.h>
#include <string.h>

#include "core/crc32.h"
#include "core/error.h"

#define DEFAULT_ANNOUNCE_MS 2000u
#define DEFAULT_TIMEOUT_MS  6000u
#define MAX_WAIT_MS         200   /* durdurma ve süre dolumu kontrol sıklığı */
#define MAX_EVENTS          (LD_MAX_PEERS + 1)

struct ld_discovery {
    ld_discovery_config_t cfg;
    char           group[LD_IP_STRLEN];
    char           iface[LD_IP_STRLEN]; /* boş → varsayılan */
    ld_socket_t    sock;
    ld_thread_t   *thread;
    ld_mutex_t    *lock;     /* peers, npeers, stop */
    ld_peer_t      peers[LD_MAX_PEERS];
    size_t         npeers;
    int            stop;
    uint32_t       tx_seq;   /* yalnız keşif iş parçacığı kullanır */
};

typedef struct {
    ld_peer_event_t ev;
    ld_peer_t       peer;
} pending_event_t;

/* ---- Gönderme -------------------------------------------------------- */

static void send_msg(ld_discovery_t *d, uint8_t kind)
{
    ld_discovery_msg_t m;
    memset(&m, 0, sizeof m);
    m.kind     = kind;
    m.caps     = d->cfg.caps;
    m.tcp_port = d->cfg.tcp_port;
    memcpy(m.device_id, d->cfg.device_id, LD_DEVICE_ID_SIZE);
    m.name_len = (uint8_t)strlen(d->cfg.name);
    memcpy(m.name, d->cfg.name, m.name_len);

    uint8_t pkt[LD_HEADER_SIZE + LD_DISCOVERY_FIXED + LD_MAX_DEVICE_NAME];
    size_t n = ld_discovery_encode(pkt + LD_HEADER_SIZE, sizeof pkt - LD_HEADER_SIZE, &m);
    if (n == 0)
        return;

    ld_header_t h = { LD_VERSION, LD_PKT_DISCOVERY, 0, d->tx_seq++, (uint32_t)n,
                      ld_crc32(pkt + LD_HEADER_SIZE, n) };
    ld_header_encode(pkt, &h);
    /* Hata (ör. ağ yok) yok sayılır: bir sonraki periyotta yeniden denenir. */
    (void)ld_udp_sendto(d->sock, pkt, LD_HEADER_SIZE + n, d->group, d->cfg.port);
}

/* ---- Alma ------------------------------------------------------------ */

static ld_peer_t *find_peer(ld_discovery_t *d, const uint8_t id[LD_DEVICE_ID_SIZE])
{
    for (size_t i = 0; i < d->npeers; i++)
        if (memcmp(d->peers[i].device_id, id, LD_DEVICE_ID_SIZE) == 0)
            return &d->peers[i];
    return NULL;
}

static void remove_peer(ld_discovery_t *d, ld_peer_t *p)
{
    size_t idx = (size_t)(p - d->peers);
    d->peers[idx] = d->peers[d->npeers - 1]; /* sıra önemsiz: son ile değiştir */
    d->npeers--;
}

/* Kilit altında çağrılır; tetiklenen olayı ev'e yazar. 1 = olay var. */
static int handle_msg(ld_discovery_t *d, const ld_discovery_msg_t *m, const char *ip,
                      uint64_t now, int *announce_now, pending_event_t *ev)
{
    if (memcmp(m->device_id, d->cfg.device_id, LD_DEVICE_ID_SIZE) == 0)
        return 0; /* kendi paketimiz (multicast loopback) */

    ld_peer_t *p = find_peer(d, m->device_id);

    switch (m->kind) {
    case LD_DISC_QUERY:
        if (!d->cfg.passive)
            *announce_now = 1;
        return 0;

    case LD_DISC_BYE:
        if (!p)
            return 0;
        ev->ev   = LD_PEER_LEFT;
        ev->peer = *p;
        remove_peer(d, p);
        return 1;

    case LD_DISC_ANNOUNCE:
        if (m->tcp_port == 0)
            return 0;
        if (!p) {
            if (d->npeers >= LD_MAX_PEERS)
                return 0;
            p = &d->peers[d->npeers++];
            memset(p, 0, sizeof *p);
            memcpy(p->device_id, m->device_id, LD_DEVICE_ID_SIZE);
            ev->ev = LD_PEER_JOINED;
        } else if (p->tcp_port != m->tcp_port || strcmp(p->ip, ip) != 0 ||
                   strcmp(p->name, m->name) != 0 || p->caps != m->caps) {
            ev->ev = LD_PEER_UPDATED;
        } else {
            p->last_seen_ms = now;
            return 0;
        }
        memcpy(p->name, m->name, (size_t)m->name_len + 1);
        strncpy(p->ip, ip, LD_IP_STRLEN - 1);
        p->ip[LD_IP_STRLEN - 1] = '\0';
        p->tcp_port     = m->tcp_port;
        p->caps         = m->caps;
        p->last_seen_ms = now;
        ev->peer        = *p;
        return 1;

    default:
        return 0;
    }
}

/* Bir datagramı oku ve doğrula; geçersizse sessizce at. */
static int read_datagram(ld_discovery_t *d, ld_discovery_msg_t *m, char ip[LD_IP_STRLEN])
{
    uint8_t pkt[LD_HEADER_SIZE + LD_MAX_UDP_PAYLOAD];
    long n = ld_udp_recvfrom(d->sock, pkt, sizeof pkt, ip);
    if (n < (long)LD_HEADER_SIZE)
        return 0;

    ld_header_t h;
    if (ld_header_decode(pkt, LD_MAX_UDP_PAYLOAD, &h) != LD_OK)
        return 0;
    if (h.type != LD_PKT_DISCOVERY || (size_t)n != LD_HEADER_SIZE + h.payload_len)
        return 0;
    if (ld_crc32(pkt + LD_HEADER_SIZE, h.payload_len) != h.payload_crc)
        return 0;
    return ld_discovery_decode(pkt + LD_HEADER_SIZE, h.payload_len, m) == LD_OK;
}

static void emit(ld_discovery_t *d, const pending_event_t *ev, size_t n)
{
    if (!d->cfg.on_event)
        return;
    for (size_t i = 0; i < n; i++)
        d->cfg.on_event(d->cfg.user, ev[i].ev, &ev[i].peer);
}

/* ---- İş parçacığı ---------------------------------------------------- */

static void discovery_thread(void *arg)
{
    ld_discovery_t *d = arg;
    pending_event_t events[MAX_EVENTS];

    send_msg(d, LD_DISC_QUERY);
    uint64_t next_announce = ld_time_ms(); /* hemen ilk ANNOUNCE */

    for (;;) {
        ld_mutex_lock(d->lock);
        int stop = d->stop;
        ld_mutex_unlock(d->lock);
        if (stop)
            break;

        uint64_t now = ld_time_ms();
        if (!d->cfg.passive && now >= next_announce) {
            send_msg(d, LD_DISC_ANNOUNCE);
            next_announce = now + d->cfg.announce_ms;
        }

        int wait = MAX_WAIT_MS;
        if (!d->cfg.passive && next_announce - now < (uint64_t)wait)
            wait = (int)(next_announce - now);

        int announce_now = 0;
        size_t nev = 0;

        if (ld_sock_wait(d->sock, 0, wait) == 1) {
            ld_discovery_msg_t m;
            char ip[LD_IP_STRLEN];
            if (read_datagram(d, &m, ip)) {
                now = ld_time_ms();
                ld_mutex_lock(d->lock);
                if (handle_msg(d, &m, ip, now, &announce_now, &events[nev]))
                    nev++;
                ld_mutex_unlock(d->lock);
            }
        }

        /* Zaman aşımına uğrayan eşleri düşür. */
        now = ld_time_ms();
        ld_mutex_lock(d->lock);
        for (size_t i = 0; i < d->npeers && nev < MAX_EVENTS;) {
            if (now - d->peers[i].last_seen_ms > d->cfg.timeout_ms) {
                events[nev].ev   = LD_PEER_TIMEOUT;
                events[nev].peer = d->peers[i];
                nev++;
                remove_peer(d, &d->peers[i]); /* i yerinde kalır: son eleman taşındı */
            } else {
                i++;
            }
        }
        ld_mutex_unlock(d->lock);

        emit(d, events, nev);

        if (announce_now) {
            send_msg(d, LD_DISC_ANNOUNCE);
            next_announce = ld_time_ms() + d->cfg.announce_ms;
        }
    }

    if (!d->cfg.passive && !d->cfg.no_bye)
        send_msg(d, LD_DISC_BYE);
}

/* ---- Genel API ------------------------------------------------------- */

int ld_discovery_start(const ld_discovery_config_t *cfg, ld_discovery_t **out)
{
    if (!cfg || !out || strlen(cfg->name) > LD_MAX_DEVICE_NAME)
        return LD_ERR_ARG;
    if (!cfg->passive && cfg->tcp_port == 0)
        return LD_ERR_ARG;

    ld_discovery_t *d = calloc(1, sizeof *d);
    if (!d)
        return LD_ERR_NOMEM;
    d->cfg = *cfg;
    if (!d->cfg.port)        d->cfg.port = LD_DISCOVERY_PORT;
    if (!d->cfg.announce_ms) d->cfg.announce_ms = DEFAULT_ANNOUNCE_MS;
    if (!d->cfg.timeout_ms)  d->cfg.timeout_ms = DEFAULT_TIMEOUT_MS;
    strncpy(d->group, cfg->group ? cfg->group : LD_DISCOVERY_GROUP, LD_IP_STRLEN - 1);
    d->cfg.group = d->group; /* çağıranın dizgisine bağımlı kalma */
    if (cfg->iface)
        strncpy(d->iface, cfg->iface, LD_IP_STRLEN - 1);
    d->cfg.iface = d->iface[0] ? d->iface : NULL;

    d->lock = ld_mutex_create();
    if (!d->lock) {
        free(d);
        return LD_ERR_NOMEM;
    }
    d->sock = ld_udp_multicast_open(d->group, d->cfg.port, d->cfg.iface);
    if (d->sock == LD_INVALID_SOCKET) {
        ld_mutex_destroy(d->lock);
        free(d);
        return LD_ERR_IO;
    }
    int r = ld_thread_start(&d->thread, discovery_thread, d);
    if (r != LD_OK) {
        ld_sock_close(d->sock);
        ld_mutex_destroy(d->lock);
        free(d);
        return r;
    }
    *out = d;
    return LD_OK;
}

void ld_discovery_stop(ld_discovery_t *d)
{
    if (!d)
        return;
    ld_mutex_lock(d->lock);
    d->stop = 1;
    ld_mutex_unlock(d->lock);
    ld_thread_join(d->thread); /* en fazla MAX_WAIT_MS içinde döner */
    ld_sock_close(d->sock);
    ld_mutex_destroy(d->lock);
    free(d);
}

size_t ld_discovery_peers(ld_discovery_t *d, ld_peer_t *out, size_t max)
{
    ld_mutex_lock(d->lock);
    size_t n = d->npeers < max ? d->npeers : max;
    memcpy(out, d->peers, n * sizeof *out);
    ld_mutex_unlock(d->lock);
    return n;
}

static int ascii_icase_eq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb)
            return 0;
    }
    return *a == *b;
}

int ld_discovery_find(ld_discovery_t *d, const char *name, ld_peer_t *out)
{
    int found = LD_ERR_NOTFOUND;
    ld_mutex_lock(d->lock);
    for (size_t i = 0; i < d->npeers; i++)
        if (ascii_icase_eq(d->peers[i].name, name)) {
            *out  = d->peers[i];
            found = LD_OK;
            break;
        }
    ld_mutex_unlock(d->lock);
    return found;
}
