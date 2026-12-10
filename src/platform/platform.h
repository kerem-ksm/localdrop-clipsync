/*
 * platform.h — Platform Soyutlama Katmanı (PAL), bkz. docs/ARCHITECTURE.md.
 *
 * Bu başlık hiçbir OS başlığı içermez. Uygulamalar:
 *   src/platform/win32/{net,sys,file}.c   (Winsock2 + Win32)
 *   src/platform/posix/{net,sys,file}.c   (Linux + macOS)
 * CMake hangisinin derleneceğini seçer.
 *
 * Kurallar:
 *   - Tüm yollar ve metinler UTF-8'dir (Windows'ta içeride UTF-16'ya çevrilir).
 *   - int döndüren fonksiyonlar LD_OK (0) veya negatif ld_err_t döndürür.
 */
#ifndef LD_PLATFORM_H
#define LD_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
typedef uintptr_t ld_socket_t; /* SOCKET ile aynı genişlik */
#define LD_INVALID_SOCKET ((ld_socket_t)~(uintptr_t)0)
#else
typedef int ld_socket_t;
#define LD_INVALID_SOCKET (-1)
#endif

#define LD_IP_STRLEN 46 /* INET6_ADDRSTRLEN */

/* ---- Ağ: başlatma ---------------------------------------------------- */

int  ld_net_init(void);      /* Windows: WSAStartup; POSIX: SIGPIPE yok sayılır */
void ld_net_shutdown(void);

/* ---- TCP ------------------------------------------------------------- */

/* bind_ip == NULL → tüm arayüzler (INADDR_ANY).
 * port == 0 → işletim sistemi seçer; seçilen port bound_port'a yazılır. */
ld_socket_t ld_tcp_listen(const char *bind_ip, uint16_t port, int backlog,
                          uint16_t *bound_port);
ld_socket_t ld_tcp_accept(ld_socket_t ls, char ip[LD_IP_STRLEN], uint16_t *port);
/* Zaman aşımlı bağlantı; dönen soket bloklayan moddadır.
 * local_ip != NULL → giden bağlantı bu arayüz adresinden yapılır. */
ld_socket_t ld_tcp_connect(const char *ip, uint16_t port, int timeout_ms,
                           const char *local_ip);

/* ---- UDP multicast --------------------------------------------------- */

/* group:port'a bağlanır (SO_REUSEADDR), gruba katılır, TTL=1, LOOP=1.
 * iface_ip != NULL → gruba bu arayüzde katılır ve bu arayüzden gönderir
 * (IP_ADD_MEMBERSHIP.imr_interface + IP_MULTICAST_IF). */
ld_socket_t ld_udp_multicast_open(const char *group, uint16_t port,
                                  const char *iface_ip);

/* ---- Arayüzler ------------------------------------------------------- */

typedef struct {
    char ip[LD_IP_STRLEN];
    char name[64]; /* UTF-8, kısaltılmış olabilir */
    int  is_loopback;
} ld_iface_t;

/* Etkin IPv4 arayüzlerini listeler; bulunan sayıyı döndürür (<0 hata). */
int ld_net_list_ifaces(ld_iface_t *out, int max);
/* Geçerli bir IPv4 noktalı-ondalık adres mi? */
int ld_ipv4_valid(const char *ip);
int  ld_udp_sendto(ld_socket_t s, const void *buf, size_t len,
                   const char *ip, uint16_t port);
/* >=0: alınan bayt; <0: hata. Çağırmadan önce ld_sock_wait ile bekleyin. */
long ld_udp_recvfrom(ld_socket_t s, void *buf, size_t cap, char ip[LD_IP_STRLEN]);

/* ---- Genel soket işlemleri ------------------------------------------- */

typedef struct {
    const void *base;
    size_t      len;
} ld_iovec_t;

/* Tek bir sistem çağrısı: KISMİ yazabilir. >=0 yazılan bayt, <0 hata. */
long ld_sock_send(ld_socket_t s, const void *buf, size_t len);
long ld_sock_sendv(ld_socket_t s, const ld_iovec_t *iov, int iovcnt);
/* Tek bir sistem çağrısı: KISMİ okuyabilir. >0 bayt, 0 = karşı taraf
 * kapattı, <0 hata. */
long ld_sock_recv(ld_socket_t s, void *buf, size_t len);
/* 1 = hazır, 0 = zaman aşımı, <0 = hata. timeout_ms < 0 → sonsuz. */
int  ld_sock_wait(ld_socket_t s, int want_write, int timeout_ms);
void ld_sock_close(ld_socket_t s);
/* Her iki yönü kapatır (shutdown); başka bir iş parçacığında bu sokette
 * bloklanmış recv/send/wait çağrılarını hemen döndürür. Soketi serbest
 * bırakmaz: ld_sock_close yine gerekir. */
void ld_sock_shutdown(ld_socket_t s);
int  ld_sock_last_error(void); /* ham OS hata kodu (yalnız günlük için) */

/* ---- Zaman, rastgelelik, sistem -------------------------------------- */

uint64_t ld_time_ms(void);     /* monoton saat */
void     ld_sleep_ms(uint32_t ms);
int      ld_random_bytes(void *buf, size_t len); /* kriptografik */
int      ld_hostname(char *buf, size_t cap);     /* UTF-8 */

/* Konsolu UTF-8'e ayarlar (Windows); POSIX'te no-op. */
void ld_console_init(void);
/* UTF-8 argv kopyası (Windows'ta GetCommandLineW'den). ld_argv_free ile
 * serbest bırakılır. Hata durumunda NULL. */
char **ld_argv_utf8(int argc, char **argv);
void   ld_argv_free(int argc, char **argv);

/* ---- İş parçacıkları ------------------------------------------------- */

typedef struct ld_thread ld_thread_t;
typedef struct ld_mutex  ld_mutex_t;

int  ld_thread_start(ld_thread_t **out, void (*fn)(void *), void *arg);
void ld_thread_join(ld_thread_t *t); /* bekler ve serbest bırakır */

/* join edilemeyecek iş parçacıkları için (ör. iptal edilemeyen bloklayan
 * konsol okuması). İş parçacığı süreç sonlanana dek çalışabilir. */
void ld_thread_detach(ld_thread_t *t);

ld_mutex_t *ld_mutex_create(void);
void ld_mutex_destroy(ld_mutex_t *m);
void ld_mutex_lock(ld_mutex_t *m);
void ld_mutex_unlock(ld_mutex_t *m);

/* Koşul değişkeni (Windows: CONDITION_VARIABLE, POSIX: pthread_cond_t).
 * ld_cond_wait: m kilitliyken çağrılır; dönüşte yine kilitlidir.
 * timeout_ms < 0 → sonsuz. LD_OK (uyandırıldı ya da sahte uyanma) veya
 * LD_ERR_TIMEOUT. Çağıran koşulu her zaman bir döngüde yeniden denetlemelidir. */
typedef struct ld_cond ld_cond_t;
ld_cond_t *ld_cond_create(void);
void ld_cond_destroy(ld_cond_t *c);
int  ld_cond_wait(ld_cond_t *c, ld_mutex_t *m, int timeout_ms);
void ld_cond_signal(ld_cond_t *c);
void ld_cond_broadcast(ld_cond_t *c);

/* ---- Dosya sistemi (UTF-8 yollar) ------------------------------------ */

typedef struct ld_file ld_file_t;

int  ld_file_open_read(const char *path, ld_file_t **out, uint64_t *size,
                       int64_t *mtime);
/* Yalnız dosya yoksa oluşturur; varsa LD_ERR_EXISTS. */
int  ld_file_create_excl(const char *path, ld_file_t **out);
/* >=0 okunan bayt (0 = EOF), <0 hata. Tek çağrı kısmi okuyabilir. */
long ld_file_read(ld_file_t *f, void *buf, size_t len);
/* Tamamını yazar; LD_OK, LD_ERR_NOSPACE veya LD_ERR_IO. */
int  ld_file_write_all(ld_file_t *f, const void *buf, size_t len);
int  ld_file_sync(ld_file_t *f);
void ld_file_close(ld_file_t *f);

int ld_file_remove(const char *path);
/* Hedef varsa üzerine yazmaz: LD_ERR_EXISTS. */
int ld_file_rename_noreplace(const char *from, const char *to);
int ld_path_exists(const char *path);  /* 1/0 */
int ld_mkdir(const char *path);        /* zaten varsa LD_OK */
int ld_disk_free(const char *dir, uint64_t *bytes);



/* ---- Temiz kapanış (Ctrl+C) ------------------------------------------ */
/*
 * ld_shutdown_install: Windows'ta SetConsoleCtrlHandler (Ctrl+C, Ctrl+Break,
 *   konsol penceresini kapatma, oturum kapatma), POSIX'te SIGINT/SIGTERM için
 *   sigaction (SA_RESTART YOK: bloklayan çağrılar EINTR ile döner).
 *   İşleyici yalnız bir bayrak kaldırır; asıl temizlik ana iş parçacığında.
 * ld_shutdown_requested: bayrak (her iş parçacığından okunabilir).
 * ld_shutdown_request: programatik istek (testler, iç hatalar).
 * ld_shutdown_done: temizlik bitti. Windows'ta pencere kapatma olayında
 *   işletim sistemi işleyici döner dönmez süreci sonlandırır; işleyici bu
 *   çağrıyı (en çok ~4 sn) bekler, böylece BYE gönderilebilir.
 */
int  ld_shutdown_install(void);
int  ld_shutdown_requested(void);
void ld_shutdown_request(void);
void ld_shutdown_done(void);

/* ---- Pano (yalnız UTF-8 düz metin) ----------------------------------- */
/*
 * Satır sonları her zaman LF ('\n') olarak normalize edilir: Windows'ta
 * okurken CRLF → LF, yazarken LF → CRLF dönüştürülür. Böylece aynı metin
 * her platformda aynı SHA-256'yı üretir (döngü önleme buna dayanır).
 *
 * ld_clip_get_text: *out malloc ile ayrılır, NUL ile biter (*len NUL hariç).
 *   LD_OK, LD_ERR_NOTFOUND (panoda metin yok), LD_ERR_TOOBIG (> max bayt),
 *   LD_ERR_NOTSUP (araç/destek yok), LD_ERR_IO (pano meşgul vb.).
 * ld_clip_set_text: LD_OK, LD_ERR_NOTSUP veya LD_ERR_IO.
 * ld_clip_sequence: içerik her değiştiğinde artan sayaç (Windows:
 *   GetClipboardSequenceNumber). Desteklenmiyorsa 0 → çağıran içeriği
 *   yoklayıp hash ile karşılaştırmalıdır.
 * ld_clip_backend: insan için okunur arka uç adı ("win32", "wl-clipboard",
 *   "xclip", "xsel", "pbcopy") ya da destek yoksa NULL.
 */
int         ld_clip_get_text(char **out, size_t *len, size_t max);
int         ld_clip_set_text(const char *utf8, size_t len);
uint64_t    ld_clip_sequence(void);
const char *ld_clip_backend(void);

#endif /* LD_PLATFORM_H */
