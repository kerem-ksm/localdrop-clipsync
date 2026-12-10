/*
 * approval.h — Thread-safe kullanıcı onay aracısı (broker).
 *
 * Sorun: eşzamanlı çalışan işçi iş parçacıklarının hepsi aynı anda stdin'den
 * "Kabul edilsin mi?" diye sorarsa istemler ve yanıtlar karışır.
 *
 * Çözüm: işçiler ld_approval_request() ile isteği kuyruğa koyar ve kendi
 * kararını bekler. Tek bir arayüz iş parçacığı (ana iş parçacığı)
 * ld_approval_next() ile istekleri FIFO sırasıyla, TEK TEK alır, kullanıcıya
 * sorar ve ld_approval_answer() ile yanıtlar. Böylece aynı anda ekranda
 * yalnız bir istem olur ve her yanıt doğru isteğe (id) gider.
 *
 * Zaman aşımına uğrayan istek reddedilmiş sayılır; geç gelen yanıt
 * LD_ERR_NOTFOUND döner. Kapanışta ld_approval_cancel_all() bekleyen ve
 * gelecek tüm istekleri reddeder.
 */
#ifndef LD_UTIL_APPROVAL_H
#define LD_UTIL_APPROVAL_H

#include <stdint.h>

typedef struct {
    uint64_t id;          /* ld_approval_request tarafından atanır */
    char     peer[64];
    char     ip[46];
    char     file[1025];
    uint64_t size;
} ld_approval_req_t;

typedef struct ld_approval ld_approval_t;

ld_approval_t *ld_approval_create(void);
/* Tüm istekler bitmiş olmalıdır (önce cancel_all + işçileri join). */
void ld_approval_destroy(ld_approval_t *a);

/* İşçi tarafı: bloklar. 1 = kabul, 0 = ret / zaman aşımı / iptal. */
int ld_approval_request(ld_approval_t *a, const ld_approval_req_t *info, int timeout_ms);

/* Arayüz tarafı: henüz gösterilmemiş en eski isteği kopyalar.
 * LD_OK, LD_ERR_TIMEOUT veya LD_ERR_CLOSED (iptal edildi). */
int ld_approval_next(ld_approval_t *a, ld_approval_req_t *out, int timeout_ms);

/* İstek hâlâ bekliyor mu? (kullanıcı düşünürken zaman aşımı olmuş olabilir) */
int ld_approval_is_pending(ld_approval_t *a, uint64_t id);

/* LD_OK veya LD_ERR_NOTFOUND (zaman aşımı/iptal sonrası geç yanıt). */
int ld_approval_answer(ld_approval_t *a, uint64_t id, int accept);

void ld_approval_cancel_all(ld_approval_t *a);

#endif /* LD_UTIL_APPROVAL_H */
