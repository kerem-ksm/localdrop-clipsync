/*
 * test_discovery.c — Aynı süreçte birden fazla keşif örneği ile multicast
 * keşif, BYE ve zaman aşımı testleri.
 *
 * Çalışan bir localdrop ile çakışmamak için ayrı bir port (47911) kullanır.
 * Makinede multicast yönlendirmesi yoksa (ör. hiç ağ arayüzü yok) test
 * atlanır (çıkış kodu 77).
 */
#include <stdio.h>
#include <string.h>

#include "core/error.h"
#include "net/discovery.h"
#include "platform/platform.h"
#include "test_util.h"

#define TEST_PORT 47911

typedef struct {
    ld_mutex_t *lock;
    int joined, left, timed_out;
    char last_name[64];
} counters_t;

static void on_event(void *user, ld_peer_event_t ev, const ld_peer_t *peer)
{
    counters_t *c = user;
    ld_mutex_lock(c->lock);
    switch (ev) {
    case LD_PEER_JOINED:  c->joined++; break;
    case LD_PEER_LEFT:    c->left++; break;
    case LD_PEER_TIMEOUT: c->timed_out++; break;
    default: break;
    }
    strncpy(c->last_name, peer->name, sizeof c->last_name - 1);
    ld_mutex_unlock(c->lock);
}

static int get(counters_t *c, const int *field)
{
    ld_mutex_lock(c->lock);
    int v = *field;
    ld_mutex_unlock(c->lock);
    return v;
}

/* cond doğru olana dek en fazla ms bekle. */
#define WAIT_UNTIL(cond, ms)                                                 \
    do {                                                                     \
        uint64_t until_ = ld_time_ms() + (ms);                               \
        while (!(cond) && ld_time_ms() < until_)                             \
            ld_sleep_ms(20);                                                 \
    } while (0)

static void make_cfg(ld_discovery_config_t *cfg, uint8_t id, const char *name,
                     uint16_t tcp_port, counters_t *c)
{
    memset(cfg, 0, sizeof *cfg);
    memset(cfg->device_id, id, sizeof cfg->device_id);
    strcpy(cfg->name, name);
    cfg->tcp_port    = tcp_port;
    cfg->caps        = LD_CAP_FILE;
    cfg->port        = TEST_PORT;
    cfg->announce_ms = 300;
    cfg->timeout_ms  = 1200;
    cfg->on_event    = on_event;
    cfg->user        = c;
}

static int g_skip = 0;

static void test_join_and_bye(void)
{
    counters_t ca = { ld_mutex_create(), 0, 0, 0, "" };
    counters_t cb = { ld_mutex_create(), 0, 0, 0, "" };
    ld_discovery_config_t cfg;
    ld_discovery_t *a = NULL, *b = NULL;

    make_cfg(&cfg, 0xAA, "alfa", 50001, &ca);
    if (ld_discovery_start(&cfg, &a) != LD_OK) {
        g_skip = 1;
        goto out;
    }
    make_cfg(&cfg, 0xBB, "beta", 50002, &cb);
    CHECK_EQ_INT(ld_discovery_start(&cfg, &b), LD_OK);

    WAIT_UNTIL(get(&ca, &ca.joined) && get(&cb, &cb.joined), 3000);
    if (!get(&ca, &ca.joined) && !get(&cb, &cb.joined)) {
        fprintf(stderr, "  multicast paketi hiç ulaşmadı; test atlanıyor\n");
        g_skip = 1;
        goto out;
    }
    CHECK_EQ_INT(get(&ca, &ca.joined), 1);
    CHECK_EQ_INT(get(&cb, &cb.joined), 1);

    ld_peer_t peers[LD_MAX_PEERS];
    size_t n = ld_discovery_peers(a, peers, LD_MAX_PEERS);
    CHECK_EQ_INT(n, 1);
    if (n == 1) {
        CHECK(strcmp(peers[0].name, "beta") == 0);
        CHECK_EQ_INT(peers[0].tcp_port, 50002);
        CHECK(peers[0].ip[0] != '\0');
    }
    ld_peer_t p;
    CHECK_EQ_INT(ld_discovery_find(a, "BETA", &p), LD_OK);
    CHECK_EQ_INT(ld_discovery_find(a, "gamma", &p), LD_ERR_NOTFOUND);

    /* Tekrarlanan ANNOUNCE'lar yeni JOINED üretmemeli. */
    ld_sleep_ms(800);
    CHECK_EQ_INT(get(&ca, &ca.joined), 1);

    /* B düzgün kapanır → A, BYE ile hemen (zaman aşımını beklemeden) düşürür. */
    ld_discovery_stop(b);
    b = NULL;
    WAIT_UNTIL(get(&ca, &ca.left) == 1, 1000);
    CHECK_EQ_INT(get(&ca, &ca.left), 1);
    CHECK_EQ_INT(get(&ca, &ca.timed_out), 0);
    CHECK_EQ_INT(ld_discovery_peers(a, peers, LD_MAX_PEERS), 0);

out:
    ld_discovery_stop(b);
    ld_discovery_stop(a);
    ld_mutex_destroy(ca.lock);
    ld_mutex_destroy(cb.lock);
}

static void test_timeout(void)
{
    if (g_skip)
        return;
    counters_t ca = { ld_mutex_create(), 0, 0, 0, "" };
    counters_t cb = { ld_mutex_create(), 0, 0, 0, "" };
    ld_discovery_config_t cfg;
    ld_discovery_t *a = NULL, *b = NULL;

    make_cfg(&cfg, 0xA1, "a1", 50011, &ca);
    CHECK_EQ_INT(ld_discovery_start(&cfg, &a), LD_OK);
    make_cfg(&cfg, 0xB1, "b1", 50012, &cb);
    cfg.no_bye = 1; /* çökmüş/ağdan kopmuş cihazı taklit et */
    CHECK_EQ_INT(ld_discovery_start(&cfg, &b), LD_OK);

    WAIT_UNTIL(get(&ca, &ca.joined) == 1, 3000);
    CHECK_EQ_INT(get(&ca, &ca.joined), 1);

    uint64_t t0 = ld_time_ms();
    ld_discovery_stop(b);
    b = NULL;
    WAIT_UNTIL(get(&ca, &ca.timed_out) == 1, 3000);
    uint64_t dt = ld_time_ms() - t0;
    CHECK_EQ_INT(get(&ca, &ca.timed_out), 1);
    CHECK_EQ_INT(get(&ca, &ca.left), 0);
    CHECK(dt >= 800 && dt < 2500); /* timeout_ms = 1200 civarı */

    ld_discovery_stop(a);
    ld_mutex_destroy(ca.lock);
    ld_mutex_destroy(cb.lock);
}

static void test_passive_query(void)
{
    if (g_skip)
        return;
    counters_t ca = { ld_mutex_create(), 0, 0, 0, "" };
    counters_t cp = { ld_mutex_create(), 0, 0, 0, "" };
    ld_discovery_config_t cfg;
    ld_discovery_t *a = NULL, *p = NULL;

    make_cfg(&cfg, 0xA2, "sunucu", 50021, &ca);
    cfg.announce_ms = 5000; /* periyodik duyuru yavaş … */
    CHECK_EQ_INT(ld_discovery_start(&cfg, &a), LD_OK);
    ld_sleep_ms(300);       /* … ilk duyuru geçtikten sonra */

    make_cfg(&cfg, 0xC2, "pasif", 0, &cp);
    cfg.passive = 1;
    uint64_t t0 = ld_time_ms();
    CHECK_EQ_INT(ld_discovery_start(&cfg, &p), LD_OK);

    /* … pasif örneğin QUERY'si anında ANNOUNCE tetiklemeli. */
    WAIT_UNTIL(get(&cp, &cp.joined) == 1, 2000);
    CHECK_EQ_INT(get(&cp, &cp.joined), 1);
    CHECK(ld_time_ms() - t0 < 1500);
    /* Pasif örnek kendini duyurmaz. */
    CHECK_EQ_INT(get(&ca, &ca.joined), 0);

    ld_discovery_stop(p);
    ld_discovery_stop(a);
    ld_mutex_destroy(ca.lock);
    ld_mutex_destroy(cp.lock);
}

int main(void)
{
    if (ld_net_init() != LD_OK)
        return 1;
    RUN(test_join_and_bye);
    RUN(test_timeout);
    RUN(test_passive_query);
    ld_net_shutdown();
    if (g_skip && g_test_failures == 0) {
        printf("ATLANDI: multicast kullanılamıyor\n");
        return TEST_SKIP_CODE;
    }
    return TEST_EXIT();
}
