/*
 * queue.h — Sınırlı kapasiteli, thread-safe FIFO kuyruk (void* öğeler).
 *
 * Birden çok üretici / birden çok tüketici. Mutex + iki koşul değişkeni
 * (not_empty, not_full) ile bloklayan, zaman aşımlı push/pop.
 *
 * Kapatma (close) semantiği — temiz kapanış için:
 *   - Kapatıldıktan sonra push → LD_ERR_CLOSED.
 *   - pop, kuyrukta kalan öğeleri boşaltmaya devam eder; kuyruk boş ve
 *     kapalıysa LD_ERR_CLOSED döner.
 *   - close, bekleyen tüm üretici ve tüketicileri uyandırır.
 * Kuyruk öğelerin sahibi değildir: destroy öğeleri serbest bırakmaz;
 * çağıran önce ld_queue_pop ile boşaltmalıdır.
 */
#ifndef LD_UTIL_QUEUE_H
#define LD_UTIL_QUEUE_H

#include <stddef.h>

typedef struct ld_queue ld_queue_t;

ld_queue_t *ld_queue_create(size_t capacity);
void        ld_queue_destroy(ld_queue_t *q);

/* timeout_ms: 0 → bloklamadan dene, <0 → sonsuz bekle.
 * LD_OK, LD_ERR_TIMEOUT (dolu/boş) veya LD_ERR_CLOSED. */
int ld_queue_push(ld_queue_t *q, void *item, int timeout_ms);
int ld_queue_pop(ld_queue_t *q, void **item, int timeout_ms);

void   ld_queue_close(ld_queue_t *q);
size_t ld_queue_size(ld_queue_t *q);
int    ld_queue_is_closed(ld_queue_t *q);

#endif /* LD_UTIL_QUEUE_H */
