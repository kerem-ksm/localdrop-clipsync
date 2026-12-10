#include "queue.h"

#include <stdlib.h>

#include "core/error.h"
#include "platform/platform.h"

struct ld_queue {
    ld_mutex_t *lock;
    ld_cond_t  *not_empty;
    ld_cond_t  *not_full;
    void      **ring;
    size_t      cap, head, count;
    int         closed;
};

ld_queue_t *ld_queue_create(size_t capacity)
{
    if (capacity == 0)
        return NULL;
    ld_queue_t *q = calloc(1, sizeof *q);
    if (!q)
        return NULL;
    q->ring      = calloc(capacity, sizeof *q->ring);
    q->lock      = ld_mutex_create();
    q->not_empty = ld_cond_create();
    q->not_full  = ld_cond_create();
    q->cap       = capacity;
    if (!q->ring || !q->lock || !q->not_empty || !q->not_full) {
        ld_queue_destroy(q);
        return NULL;
    }
    return q;
}

void ld_queue_destroy(ld_queue_t *q)
{
    if (!q)
        return;
    ld_cond_destroy(q->not_full);
    ld_cond_destroy(q->not_empty);
    ld_mutex_destroy(q->lock);
    free(q->ring);
    free(q);
}

/* Kilit tutulurken koşul doğru olana, kuyruk kapanana veya süre dolana dek
 * bekler. Sahte uyanmalara ve kısmi beklemelere karşı mutlak son tarih
 * (deadline) kullanır. */
static int wait_until(ld_queue_t *q, ld_cond_t *cv, int (*ready)(const ld_queue_t *),
                      int timeout_ms)
{
    uint64_t deadline = timeout_ms > 0 ? ld_time_ms() + (uint64_t)timeout_ms : 0;
    while (!ready(q) && !q->closed) {
        if (timeout_ms == 0)
            return LD_ERR_TIMEOUT;
        int left = -1;
        if (timeout_ms > 0) {
            uint64_t now = ld_time_ms();
            if (now >= deadline)
                return LD_ERR_TIMEOUT;
            left = (int)(deadline - now);
        }
        ld_cond_wait(cv, q->lock, left);
    }
    return LD_OK;
}

static int has_space(const ld_queue_t *q) { return q->count < q->cap; }
static int has_item(const ld_queue_t *q) { return q->count > 0; }

int ld_queue_push(ld_queue_t *q, void *item, int timeout_ms)
{
    ld_mutex_lock(q->lock);
    int r = wait_until(q, q->not_full, has_space, timeout_ms);
    if (r == LD_OK && q->closed)
        r = LD_ERR_CLOSED;
    if (r == LD_OK) {
        q->ring[(q->head + q->count) % q->cap] = item;
        q->count++;
        ld_cond_signal(q->not_empty);
    }
    ld_mutex_unlock(q->lock);
    return r;
}

int ld_queue_pop(ld_queue_t *q, void **item, int timeout_ms)
{
    ld_mutex_lock(q->lock);
    int r = wait_until(q, q->not_empty, has_item, timeout_ms);
    if (r == LD_OK && q->count == 0)
        r = LD_ERR_CLOSED; /* kapalı ve boş */
    if (r == LD_OK) {
        *item   = q->ring[q->head];
        q->head = (q->head + 1) % q->cap;
        q->count--;
        ld_cond_signal(q->not_full);
    }
    ld_mutex_unlock(q->lock);
    return r;
}

void ld_queue_close(ld_queue_t *q)
{
    ld_mutex_lock(q->lock);
    q->closed = 1;
    ld_cond_broadcast(q->not_empty);
    ld_cond_broadcast(q->not_full);
    ld_mutex_unlock(q->lock);
}

size_t ld_queue_size(ld_queue_t *q)
{
    ld_mutex_lock(q->lock);
    size_t n = q->count;
    ld_mutex_unlock(q->lock);
    return n;
}

int ld_queue_is_closed(ld_queue_t *q)
{
    ld_mutex_lock(q->lock);
    int c = q->closed;
    ld_mutex_unlock(q->lock);
    return c;
}
