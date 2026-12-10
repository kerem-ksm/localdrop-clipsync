/*
 * test_queue.c — Thread-safe sınırlı kuyruk: FIFO, kapasite, zaman aşımı,
 * kapatma semantiği ve çok üretici / çok tüketici yük testi.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "core/error.h"
#include "platform/platform.h"
#include "test_util.h"
#include "util/queue.h"

#define ITEM(n) ((void *)(uintptr_t)(n))
#define VAL(p)  ((uintptr_t)(p))

static void test_fifo_and_capacity(void)
{
    ld_queue_t *q = ld_queue_create(3);
    CHECK(q != NULL);
    CHECK(ld_queue_create(0) == NULL);

    CHECK_EQ_INT(ld_queue_push(q, ITEM(1), 0), LD_OK);
    CHECK_EQ_INT(ld_queue_push(q, ITEM(2), 0), LD_OK);
    CHECK_EQ_INT(ld_queue_push(q, ITEM(3), 0), LD_OK);
    CHECK_EQ_INT(ld_queue_push(q, ITEM(4), 0), LD_ERR_TIMEOUT); /* dolu */
    CHECK_EQ_INT(ld_queue_size(q), 3);

    void *v = NULL;
    CHECK_EQ_INT(ld_queue_pop(q, &v, 0), LD_OK);
    CHECK_EQ_INT(VAL(v), 1);
    /* Halka sarması: baş indeks ilerlemişken yeniden doldur. */
    CHECK_EQ_INT(ld_queue_push(q, ITEM(4), 0), LD_OK);
    for (uintptr_t want = 2; want <= 4; want++) {
        CHECK_EQ_INT(ld_queue_pop(q, &v, 0), LD_OK);
        CHECK_EQ_INT(VAL(v), want);
    }
    CHECK_EQ_INT(ld_queue_pop(q, &v, 0), LD_ERR_TIMEOUT); /* boş */
    ld_queue_destroy(q);
}

static void test_timeouts(void)
{
    ld_queue_t *q = ld_queue_create(1);
    void *v;
    uint64_t t0 = ld_time_ms();
    CHECK_EQ_INT(ld_queue_pop(q, &v, 150), LD_ERR_TIMEOUT);
    uint64_t dt = ld_time_ms() - t0;
    CHECK(dt >= 140 && dt < 1000);

    CHECK_EQ_INT(ld_queue_push(q, ITEM(9), 0), LD_OK);
    t0 = ld_time_ms();
    CHECK_EQ_INT(ld_queue_push(q, ITEM(10), 150), LD_ERR_TIMEOUT);
    dt = ld_time_ms() - t0;
    CHECK(dt >= 140 && dt < 1000);
    ld_queue_destroy(q);
}

/* ---- Kapatma --------------------------------------------------------- */

typedef struct {
    ld_queue_t *q;
    int         result;
    uint64_t    waited_ms;
} blocker_t;

static void blocked_pop(void *arg)
{
    blocker_t *b = arg;
    void *v;
    uint64_t t0 = ld_time_ms();
    b->result    = ld_queue_pop(b->q, &v, -1); /* sonsuz bekle */
    b->waited_ms = ld_time_ms() - t0;
}

static void blocked_push(void *arg)
{
    blocker_t *b = arg;
    uint64_t t0 = ld_time_ms();
    b->result    = ld_queue_push(b->q, ITEM(1), -1);
    b->waited_ms = ld_time_ms() - t0;
}

static void test_close_wakes_waiters(void)
{
    /* Boş kuyrukta sonsuz bekleyen tüketiciler close ile uyanmalı. */
    ld_queue_t *q = ld_queue_create(2);
    blocker_t b[3];
    ld_thread_t *th[3];
    for (int i = 0; i < 3; i++) {
        b[i].q = q;
        b[i].result = 12345;
        CHECK_EQ_INT(ld_thread_start(&th[i], blocked_pop, &b[i]), LD_OK);
    }
    ld_sleep_ms(100);
    ld_queue_close(q);
    for (int i = 0; i < 3; i++) {
        ld_thread_join(th[i]);
        CHECK_EQ_INT(b[i].result, LD_ERR_CLOSED);
        CHECK(b[i].waited_ms < 2000);
    }
    ld_queue_destroy(q);

    /* Dolu kuyrukta bekleyen üretici de uyanmalı. */
    q = ld_queue_create(1);
    CHECK_EQ_INT(ld_queue_push(q, ITEM(1), 0), LD_OK);
    blocker_t p = { q, 12345, 0 };
    ld_thread_t *pt;
    CHECK_EQ_INT(ld_thread_start(&pt, blocked_push, &p), LD_OK);
    ld_sleep_ms(100);
    ld_queue_close(q);
    ld_thread_join(pt);
    CHECK_EQ_INT(p.result, LD_ERR_CLOSED);
    ld_queue_destroy(q);
}

static void test_close_drains(void)
{
    ld_queue_t *q = ld_queue_create(4);
    ld_queue_push(q, ITEM(1), 0);
    ld_queue_push(q, ITEM(2), 0);
    ld_queue_close(q);
    CHECK(ld_queue_is_closed(q));
    CHECK_EQ_INT(ld_queue_push(q, ITEM(3), 0), LD_ERR_CLOSED);

    void *v;
    CHECK_EQ_INT(ld_queue_pop(q, &v, -1), LD_OK); /* kalanlar teslim edilir */
    CHECK_EQ_INT(VAL(v), 1);
    CHECK_EQ_INT(ld_queue_pop(q, &v, -1), LD_OK);
    CHECK_EQ_INT(VAL(v), 2);
    CHECK_EQ_INT(ld_queue_pop(q, &v, -1), LD_ERR_CLOSED);
    ld_queue_destroy(q);
}

/* ---- Çok üretici / çok tüketici -------------------------------------- */

#define PRODUCERS 4
#define CONSUMERS 4
#define PER_PROD  20000

typedef struct {
    ld_queue_t *q;
    int         id;
    uint64_t    sum;
    uint32_t    count;
    uint32_t    last_seen[PRODUCERS]; /* üretici başına sıra kontrolü */
    int         order_ok;
} worker_t;

static void producer(void *arg)
{
    worker_t *w = arg;
    for (uint32_t i = 1; i <= PER_PROD; i++) {
        /* Öğe = üretici kimliği (üst bitler) | sıra numarası */
        uintptr_t item = ((uintptr_t)w->id << 24) | i;
        while (ld_queue_push(w->q, ITEM(item), 100) == LD_ERR_TIMEOUT) {
        }
    }
}

static void consumer(void *arg)
{
    worker_t *w = arg;
    w->order_ok = 1;
    void *v;
    while (ld_queue_pop(w->q, &v, -1) == LD_OK) {
        uintptr_t item = VAL(v);
        uint32_t prod  = (uint32_t)(item >> 24);
        uint32_t seq   = (uint32_t)(item & 0xFFFFFFu);
        /* Tek bir tüketicinin gördüğü, aynı üreticiye ait öğeler artan
         * sırada olmalı (FIFO). */
        if (prod >= PRODUCERS || seq <= w->last_seen[prod])
            w->order_ok = 0;
        else
            w->last_seen[prod] = seq;
        w->sum += item;
        w->count++;
    }
}

static void test_mpmc_stress(void)
{
    ld_queue_t *q = ld_queue_create(16); /* küçük: sık sık dolar/boşalır */
    worker_t prod[PRODUCERS], cons[CONSUMERS];
    ld_thread_t *pt[PRODUCERS], *ct[CONSUMERS];
    memset(prod, 0, sizeof prod);
    memset(cons, 0, sizeof cons);

    for (int i = 0; i < CONSUMERS; i++) {
        cons[i].q = q;
        ld_thread_start(&ct[i], consumer, &cons[i]);
    }
    for (int i = 0; i < PRODUCERS; i++) {
        prod[i].q  = q;
        prod[i].id = i;
        ld_thread_start(&pt[i], producer, &prod[i]);
    }
    for (int i = 0; i < PRODUCERS; i++)
        ld_thread_join(pt[i]);
    ld_queue_close(q); /* tüketiciler kalanları boşaltıp çıkar */

    uint64_t sum = 0, count = 0;
    int order_ok = 1;
    for (int i = 0; i < CONSUMERS; i++) {
        ld_thread_join(ct[i]);
        sum += cons[i].sum;
        count += cons[i].count;
        order_ok &= cons[i].order_ok;
    }

    uint64_t expect = 0;
    for (uint64_t p = 0; p < PRODUCERS; p++)
        for (uint64_t i = 1; i <= PER_PROD; i++)
            expect += (p << 24) | i;

    CHECK_EQ_INT(count, (uint64_t)PRODUCERS * PER_PROD); /* kayıp/çift yok */
    CHECK(sum == expect);
    CHECK(order_ok);
    CHECK_EQ_INT(ld_queue_size(q), 0);
    ld_queue_destroy(q);
}

int main(void)
{
    RUN(test_fifo_and_capacity);
    RUN(test_timeouts);
    RUN(test_close_wakes_waiters);
    RUN(test_close_drains);
    RUN(test_mpmc_stress);
    return TEST_EXIT();
}
