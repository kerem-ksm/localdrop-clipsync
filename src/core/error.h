/*
 * error.h — Ortak dönüş kodları. 0 başarı, negatif değerler hata.
 */
#ifndef LD_CORE_ERROR_H
#define LD_CORE_ERROR_H

typedef enum {
    LD_OK            =  0,
    LD_ERR_IO        = -1,  /* soket/dosya G/Ç hatası            */
    LD_ERR_CLOSED    = -2,  /* karşı taraf bağlantıyı kapattı      */
    LD_ERR_TIMEOUT   = -3,  /* zaman aşımı                        */
    LD_ERR_PROTO     = -4,  /* bozuk/beklenmeyen paket            */
    LD_ERR_NOMEM     = -5,  /* bellek ayrılamadı                  */
    LD_ERR_REMOTE    = -6,  /* karşı taraf ERROR paketi gönderdi   */
    LD_ERR_ARG       = -7,  /* geçersiz argüman                   */
    LD_ERR_HASH      = -8,  /* SHA-256 uyuşmazlığı                */
    LD_ERR_NOSPACE   = -9,  /* diskte yer yok                     */
    LD_ERR_EXISTS    = -10, /* dosya zaten var                    */
    LD_ERR_NOTFOUND  = -11, /* bulunamadı (dosya, eş …)           */
    LD_ERR_CANCELLED = -12, /* yerel iptal (kapanış)              */
    LD_ERR_TOOBIG    = -13, /* boyut sınırı aşıldı                */
    LD_ERR_NOTSUP    = -14  /* bu platformda desteklenmiyor       */
} ld_err_t;

static inline const char *ld_strerror(int err)
{
    switch (err) {
    case LD_OK:           return "başarılı";
    case LD_ERR_IO:       return "G/Ç hatası";
    case LD_ERR_CLOSED:   return "bağlantı kapandı";
    case LD_ERR_TIMEOUT:  return "zaman aşımı";
    case LD_ERR_PROTO:    return "protokol hatası";
    case LD_ERR_NOMEM:    return "bellek yetersiz";
    case LD_ERR_REMOTE:   return "karşı taraf hata bildirdi";
    case LD_ERR_ARG:      return "geçersiz argüman";
    case LD_ERR_HASH:     return "SHA-256 uyuşmazlığı";
    case LD_ERR_NOSPACE:  return "diskte yer yok";
    case LD_ERR_EXISTS:   return "dosya zaten var";
    case LD_ERR_NOTFOUND: return "bulunamadı";
    case LD_ERR_CANCELLED: return "iptal edildi";
    case LD_ERR_TOOBIG:   return "boyut sınırı aşıldı";
    case LD_ERR_NOTSUP:   return "desteklenmiyor";
    default:              return "bilinmeyen hata";
    }
}

#endif /* LD_CORE_ERROR_H */
