/*
 * discovery.h — IPv4 UDP multicast ile eş keşfi (PROTOCOL.md §4.1).
 *
 * Arka planda bir iş parçacığı:
 *   - başlangıçta QUERY, ardından her announce_ms'de ANNOUNCE gönderir,
 *   - QUERY alınca hemen ANNOUNCE gönderir,
 *   - ANNOUNCE ile eşleri ekler/günceller, BYE ile çıkarır,
 *   - timeout_ms boyunca duyulmayan eşleri düşürür,
 *   - durdurulurken BYE gönderir.
 * Eş listesi mutex ile korunur; ld_discovery_peers() anlık kopyasını verir.
 */
#ifndef LD_NET_DISCOVERY_H
#define LD_NET_DISCOVERY_H

#include <stddef.h>
#include <stdint.h>

#include "core/protocol.h"
#include "platform/platform.h"

#define LD_MAX_PEERS 64

typedef struct {
    uint8_t  device_id[LD_DEVICE_ID_SIZE];
    char     name[LD_MAX_DEVICE_NAME + 1];
    char     ip[LD_IP_STRLEN];
    uint16_t tcp_port;
    uint8_t  caps;
    uint64_t last_seen_ms;
} ld_peer_t;

typedef enum {
    LD_PEER_JOINED  = 1,
    LD_PEER_UPDATED = 2, /* ad/IP/port değişti */
    LD_PEER_LEFT    = 3, /* BYE alındı */
    LD_PEER_TIMEOUT = 4  /* zaman aşımıyla düştü */
} ld_peer_event_t;

/* Keşif iş parçacığından, hiçbir kilit tutulmadan çağrılır. */
typedef void (*ld_peer_event_fn)(void *user, ld_peer_event_t ev, const ld_peer_t *peer);

typedef struct {
    uint8_t     device_id[LD_DEVICE_ID_SIZE];
    char        name[LD_MAX_DEVICE_NAME + 1];
    uint16_t    tcp_port;
    uint8_t     caps;
    int         passive;     /* 1: yalnız dinle + QUERY; ANNOUNCE/BYE yok */
    int         no_bye;      /* test kancası: durdururken BYE gönderme */
    const char *group;       /* NULL → LD_DISCOVERY_GROUP */
    const char *iface;       /* NULL → varsayılan arayüz; aksi halde yerel IPv4 */
    uint16_t    port;        /* 0 → LD_DISCOVERY_PORT */
    uint32_t    announce_ms; /* 0 → 2000 */
    uint32_t    timeout_ms;  /* 0 → 6000 */
    ld_peer_event_fn on_event;
    void       *user;
} ld_discovery_config_t;

typedef struct ld_discovery ld_discovery_t;

int    ld_discovery_start(const ld_discovery_config_t *cfg, ld_discovery_t **out);
void   ld_discovery_stop(ld_discovery_t *d); /* BYE, join, free */
size_t ld_discovery_peers(ld_discovery_t *d, ld_peer_t *out, size_t max);
/* Ada göre (büyük/küçük harf duyarsız tam eşleşme) eş arar. */
int    ld_discovery_find(ld_discovery_t *d, const char *name, ld_peer_t *out);

#endif /* LD_NET_DISCOVERY_H */
