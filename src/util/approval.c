#include "approval.h"

#include <stdlib.h>
#include <string.h>

#include "core/error.h"
#include "platform/platform.h"

/* Her bekleyen istek, isteyen iş parçacığının yığınında yaşar ve karar
 * verilene/zaman aşımına dek çift yönlü listede durur. Bellek ayırma yok. */
typedef struct entry {
    ld_approval_req_t info;
    int               shown;    /* arayüze verildi mi */
    int               decided;  /* 1 → decision geçerli */
    int               decision;
    struct entry     *prev, *next;
} entry_t;

struct ld_approval {
    ld_mutex_t *lock;
    ld_cond_t  *have_request; /* arayüzü uyandırır */
    ld_cond_t  *have_answer;  /* işçileri uyandırır (broadcast) */
    entry_t    *head, *tail;
    uint64_t    next_id;
    int         cancelled;
};

ld_approval_t *ld_approval_create(void)
{
    ld_approval_t *a = calloc(1, sizeof *a);
    if (!a)
        return NULL;
    a->lock         = ld_mutex_create();
    a->have_request = ld_cond_create();
    a->have_answer  = ld_cond_create();
    a->next_id      = 1;
    if (!a->lock || !a->have_request || !a->have_answer) {
        ld_approval_destroy(a);
        return NULL;
    }
    return a;
}

void ld_approval_destroy(ld_approval_t *a)
{
    if (!a)
        return;
    ld_cond_destroy(a->have_answer);
    ld_cond_destroy(a->have_request);
    ld_mutex_destroy(a->lock);
    free(a);
}

static void unlink_entry(ld_approval_t *a, entry_t *e)
{
    if (e->prev) e->prev->next = e->next; else a->head = e->next;
    if (e->next) e->next->prev = e->prev; else a->tail = e->prev;
    e->prev = e->next = NULL;
}

static entry_t *find(ld_approval_t *a, uint64_t id)
{
    for (entry_t *e = a->head; e; e = e->next)
        if (e->info.id == id)
            return e;
    return NULL;
}

int ld_approval_request(ld_approval_t *a, const ld_approval_req_t *info, int timeout_ms)
{
    entry_t e;
    memset(&e, 0, sizeof e);
    e.info = *info;

    ld_mutex_lock(a->lock);
    if (a->cancelled) {
        ld_mutex_unlock(a->lock);
        return 0;
    }
    e.info.id = a->next_id++;
    e.prev    = a->tail;
    if (a->tail) a->tail->next = &e; else a->head = &e;
    a->tail = &e;
    ld_cond_signal(a->have_request);

    uint64_t deadline = ld_time_ms() + (uint64_t)(timeout_ms < 0 ? 0 : timeout_ms);
    while (!e.decided && !a->cancelled) {
        int left = -1;
        if (timeout_ms >= 0) {
            uint64_t now = ld_time_ms();
            if (now >= deadline)
                break;
            left = (int)(deadline - now);
        }
        ld_cond_wait(a->have_answer, a->lock, left);
    }
    int accept = e.decided && e.decision && !a->cancelled;
    unlink_entry(a, &e); /* e yığından düşmeden önce listeden çıkmalı */
    ld_mutex_unlock(a->lock);
    return accept;
}

int ld_approval_next(ld_approval_t *a, ld_approval_req_t *out, int timeout_ms)
{
    ld_mutex_lock(a->lock);
    uint64_t deadline = ld_time_ms() + (uint64_t)(timeout_ms < 0 ? 0 : timeout_ms);
    for (;;) {
        if (a->cancelled) {
            ld_mutex_unlock(a->lock);
            return LD_ERR_CLOSED;
        }
        for (entry_t *e = a->head; e; e = e->next) {
            if (!e->shown && !e->decided) {
                e->shown = 1;
                *out     = e->info;
                ld_mutex_unlock(a->lock);
                return LD_OK;
            }
        }
        int left = -1;
        if (timeout_ms >= 0) {
            uint64_t now = ld_time_ms();
            if (now >= deadline) {
                ld_mutex_unlock(a->lock);
                return LD_ERR_TIMEOUT;
            }
            left = (int)(deadline - now);
        }
        ld_cond_wait(a->have_request, a->lock, left);
    }
}

int ld_approval_is_pending(ld_approval_t *a, uint64_t id)
{
    ld_mutex_lock(a->lock);
    entry_t *e = find(a, id);
    int pending = e && !e->decided && !a->cancelled;
    ld_mutex_unlock(a->lock);
    return pending;
}

int ld_approval_answer(ld_approval_t *a, uint64_t id, int accept)
{
    ld_mutex_lock(a->lock);
    entry_t *e = find(a, id);
    int r = LD_ERR_NOTFOUND;
    if (e && !e->decided && !a->cancelled) {
        e->decided  = 1;
        e->decision = accept ? 1 : 0;
        ld_cond_broadcast(a->have_answer);
        r = LD_OK;
    }
    ld_mutex_unlock(a->lock);
    return r;
}

void ld_approval_cancel_all(ld_approval_t *a)
{
    ld_mutex_lock(a->lock);
    a->cancelled = 1;
    ld_cond_broadcast(a->have_answer);
    ld_cond_broadcast(a->have_request);
    ld_mutex_unlock(a->lock);
}
