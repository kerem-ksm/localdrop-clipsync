/*
 * test_approval.c — Onay aracısı: eşzamanlı istekler tek tek ve FIFO
 * sırasıyla arayüze gelir, her yanıt doğru isteğe gider; zaman aşımı ve
 * iptal (kapanış) davranışı.
 */
#include <stdio.h>
#include <string.h>

#include "core/error.h"
#include "platform/platform.h"
#include "test_util.h"
#include "util/approval.h"

#define N_REQ 6

typedef struct {
    ld_approval_t *a;
    char           file[32];
    int            timeout_ms;
    int            result;
} requester_t;

static void requester(void *arg)
{
    requester_t *r = arg;
    ld_approval_req_t info;
    memset(&info, 0, sizeof info);
    snprintf(info.peer, sizeof info.peer, "eş");
    snprintf(info.file, sizeof info.file, "%s", r->file);
    info.size = 42;
    r->result = ld_approval_request(r->a, &info, r->timeout_ms);
}

static void test_concurrent_requests_serialized(void)
{
    ld_approval_t *a = ld_approval_create();
    requester_t req[N_REQ];
    ld_thread_t *th[N_REQ];

    for (int i = 0; i < N_REQ; i++) {
        req[i].a = a;
        /* çift indeksler kabul edilecek, tekler reddedilecek */
        snprintf(req[i].file, sizeof req[i].file, "dosya%d.%s", i, i % 2 ? "red" : "ok");
        req[i].timeout_ms = 10000;
        req[i].result     = -1;
        ld_thread_start(&th[i], requester, &req[i]);
    }

    /* Arayüz: her istek tam bir kez görünmeli; id'ler artan (FIFO) gelmeli. */
    int seen = 0, fifo_ok = 1, dup = 0;
    uint64_t last_id = 0;
    char shown[N_REQ][32];
    while (seen < N_REQ) {
        ld_approval_req_t r;
        int rc = ld_approval_next(a, &r, 3000);
        CHECK_EQ_INT(rc, LD_OK);
        if (rc != LD_OK)
            break;
        if (r.id <= last_id)
            fifo_ok = 0;
        last_id = r.id;
        for (int k = 0; k < seen; k++)
            if (!strcmp(shown[k], r.file))
                dup = 1;
        snprintf(shown[seen], sizeof shown[seen], "%.31s", r.file);
        CHECK(ld_approval_is_pending(a, r.id));
        int accept = strstr(r.file, ".ok") != NULL;
        CHECK_EQ_INT(ld_approval_answer(a, r.id, accept), LD_OK);
        CHECK_EQ_INT(ld_approval_answer(a, r.id, 1), LD_ERR_NOTFOUND); /* ikinci yanıt */
        seen++;
    }
    CHECK(fifo_ok);
    CHECK(!dup);

    for (int i = 0; i < N_REQ; i++) {
        ld_thread_join(th[i]);
        CHECK_EQ_INT(req[i].result, i % 2 ? 0 : 1);
    }
    /* Hepsi yanıtlandı: gösterilecek istek kalmamalı. */
    ld_approval_req_t r;
    CHECK_EQ_INT(ld_approval_next(a, &r, 0), LD_ERR_TIMEOUT);
    ld_approval_destroy(a);
}

static void test_timeout_and_late_answer(void)
{
    ld_approval_t *a = ld_approval_create();
    requester_t req = { a, "yavaş.bin", 150, -1 };
    ld_thread_t *th;
    ld_thread_start(&th, requester, &req);

    ld_approval_req_t r;
    CHECK_EQ_INT(ld_approval_next(a, &r, 2000), LD_OK);
    uint64_t t0 = ld_time_ms();
    ld_thread_join(th); /* kullanıcı yanıt vermeden zaman aşımı */
    CHECK(ld_time_ms() - t0 < 2000);
    CHECK_EQ_INT(req.result, 0);
    CHECK(!ld_approval_is_pending(a, r.id));
    CHECK_EQ_INT(ld_approval_answer(a, r.id, 1), LD_ERR_NOTFOUND);
    ld_approval_destroy(a);
}

static void test_cancel_all(void)
{
    ld_approval_t *a = ld_approval_create();
    requester_t req[3];
    ld_thread_t *th[3];
    for (int i = 0; i < 3; i++) {
        req[i].a = a;
        snprintf(req[i].file, sizeof req[i].file, "f%d", i);
        req[i].timeout_ms = -1; /* sonsuz: yalnız iptal kurtarabilir */
        req[i].result     = -1;
        ld_thread_start(&th[i], requester, &req[i]);
    }
    ld_sleep_ms(100);
    uint64_t t0 = ld_time_ms();
    ld_approval_cancel_all(a);
    for (int i = 0; i < 3; i++) {
        ld_thread_join(th[i]);
        CHECK_EQ_INT(req[i].result, 0);
    }
    CHECK(ld_time_ms() - t0 < 1000);

    /* İptal sonrası: arayüz CLOSED görür, yeni istekler hemen reddedilir. */
    ld_approval_req_t r;
    CHECK_EQ_INT(ld_approval_next(a, &r, 1000), LD_ERR_CLOSED);
    requester_t late = { a, "geç", -1, -1 };
    requester(&late);
    CHECK_EQ_INT(late.result, 0);
    ld_approval_destroy(a);
}

int main(void)
{
    RUN(test_concurrent_requests_serialized);
    RUN(test_timeout_and_late_answer);
    RUN(test_cancel_all);
    return TEST_EXIT();
}
