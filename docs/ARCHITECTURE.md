# Mimari: Platform Soyutlama Katmanı (PAL)

## 1. Amaç

Uygulama mantığı (`src/core`, `src/net`, `src/clipboard`, `src/app`)
**hiçbir** işletim sistemi başlığını (`<winsock2.h>`, `<sys/socket.h>`,
`<pthread.h>`, `<windows.h>` …) doğrudan içermez. Tüm OS bağımlılıkları
`src/platform/` altında, tek bir arayüzün arkasında toplanır.

```
 ┌─────────────────────────────────────────────┐
 │ app/  (CLI, yapılandırma)                   │
 ├───────────────┬───────────────┬─────────────┤
 │ net/          │ clipboard/    │ core/       │  ← platformdan bağımsız
 │ discovery,    │ yankı önleme, │ protokol,   │
 │ transfer      │ normalizasyon │ crc32,sha256│
 ├───────────────┴───────────────┴─────────────┤
 │ platform/platform.h  (ld_* arayüzü)         │
 ├──────────────┬──────────────┬───────────────┤
 │ win32/       │ posix/       │ macos/ linux/ │  ← CMake ile seçilir
 │ Winsock2,    │ BSD soket,   │ NSPasteboard, │
 │ Win32 API    │ pthread      │ X11/Wayland   │
 └──────────────┴──────────────┴───────────────┘
```

## 2. Temel karar: `#ifdef` yığını değil, dosya düzeyinde seçim

- Arayüz tek bir başlıkta: `src/platform/platform.h`.
- Her platformun uygulaması ayrı `.c` dosyalarında; **CMake** hangi
  dosyaların derleneceğini seçer (`WIN32` → `win32/*.c`, aksi halde
  `posix/*.c` + `macos/` veya `linux/`).
- `#ifdef _WIN32` yalnız `platform.h` içinde, birkaç **tip tanımı** için
  kullanılır. Böylece her platform kodu kendi dosyasında temiz ve
  okunabilir kalır; yeni platform eklemek = yeni klasör.

```c
/* platform.h — yalnızca tipler koşullu */
#ifdef _WIN32
  typedef uintptr_t ld_socket_t;          /* SOCKET ile aynı genişlik */
  #define LD_INVALID_SOCKET ((ld_socket_t)~(uintptr_t)0)
#else
  typedef int ld_socket_t;
  #define LD_INVALID_SOCKET (-1)
#endif
```

`<winsock2.h>`'yi başlıkta açığa çıkarmamak için `SOCKET` yerine aynı
genişlikte `uintptr_t` kullanılır; `windows.h` sadece `win32/*.c` içinde
include edilir (makro kirliliği — `min`, `max`, `ERROR` — dışarı sızmaz).

## 3. Farklılıklar ve çözümleri

| Konu | Windows (Winsock2 / Win32) | POSIX (Linux / macOS) | PAL fonksiyonu |
|------|----------------------------|------------------------|----------------|
| Ağ başlatma | `WSAStartup(2.2)` / `WSACleanup` zorunlu | Gerekmez (no-op) | `ld_net_init()`, `ld_net_shutdown()` |
| Soket tipi | `SOCKET` (işaretsiz), hata `INVALID_SOCKET` | `int`, hata `-1` | `ld_socket_t`, `LD_INVALID_SOCKET` |
| Kapatma | `closesocket()` | `close()` | `ld_sock_close()` |
| Hata kodu | `WSAGetLastError()` (`WSAEWOULDBLOCK`…) | `errno` (`EAGAIN`, `EWOULDBLOCK`…) | `ld_sock_last_error()` → ortak `ld_err_t` enum'u |
| Bloklamayan mod | `ioctlsocket(FIONBIO)` | `fcntl(O_NONBLOCK)` | `ld_sock_set_nonblocking()` |
| Olay bekleme | `WSAPoll` (veya ileride IOCP) | `poll` (ileride `epoll`/`kqueue`) | `ld_poll()` |
| Scatter-gather gönderim | `WSASend(WSABUF[])` | `writev` / `sendmsg` | `ld_sock_sendv()` |
| `SIGPIPE` | Yok | Linux: `MSG_NOSIGNAL`; macOS: `SO_NOSIGPIPE` | `ld_sock_send*` içinde gizli |
| Broadcast | `setsockopt(SO_BROADCAST)` (`char*` argüman) | `SO_BROADCAST` (`int*`) | `ld_sock_enable_broadcast()` |
| Ağ arayüzleri | `GetAdaptersAddresses` | `getifaddrs` | `ld_net_list_broadcast_addrs()` |
| İş parçacığı | `CreateThread` / `_beginthreadex` | `pthread_create` | `ld_thread_*` |
| Kilit | `SRWLOCK` | `pthread_mutex_t` | `ld_mutex_*` |
| Koşul değişkeni | `CONDITION_VARIABLE` | `pthread_cond_t` | `ld_cond_*` |
| Atomikler | C11 `<stdatomic.h>` (MSVC ≥ 17.5 `/experimental:c11atomics`) veya `Interlocked*` | C11 `<stdatomic.h>` | `ld_atomic_*` (ince sarmalayıcı) |
| Monoton zaman | `QueryPerformanceCounter` | `clock_gettime(CLOCK_MONOTONIC)` | `ld_time_monotonic_ns()` |
| Dosya yolları | UTF-16; UTF-8 → `MultiByteToWideChar` → `_wfopen`, `CreateFileW` | UTF-8 doğrudan | `ld_file_open()` (her zaman UTF-8 alır) |
| 64 bit dosya ofseti | `_fseeki64` / `SetFilePointerEx` | `fseeko` + `_FILE_OFFSET_BITS=64` | `ld_file_seek()` |
| Atomik yeniden adlandırma | `MoveFileExW(MOVEFILE_REPLACE_EXISTING)` | `rename()` | `ld_file_rename()` |
| Güvenli rastgele | `BCryptGenRandom` | `getrandom()` (Linux) / `arc4random_buf` (macOS) | `ld_random_bytes()` (device_id, transfer_id) |
| Bayt sırası | — | `htobe64` taşınabilir değil | Platformdan bağımsız `ld_put/get_u16/32/64be()` (core/, PAL gerekmez) |

## 4. Pano (clipboard) — en çok farklılaşan alan

Uygulanan arayüz (`platform.h`; yalnız UTF-8 düz metin, satır sonları LF):

```c
int         ld_clip_get_text(char **out, size_t *len, size_t max); /* free() */
int         ld_clip_set_text(const char *utf8, size_t len);
uint64_t    ld_clip_sequence(void); /* değişim sayacı; yoksa 0 */
const char *ld_clip_backend(void);  /* "win32", "xclip", ... ya da NULL */
```

| Platform | Okuma / yazma | Değişiklik algılama |
|----------|---------------|---------------------|
| **Windows** | `CF_UNICODETEXT`, UTF-16 ↔ UTF-8, CRLF ↔ LF. Yazarken kısa ömürlü bir `HWND_MESSAGE` sahibi pencere (gecikmeli oluşturma yok → pencere yok edilince veri kalır; pompalanmayan pencere başka uygulamaları kilitlemez) | `GetClipboardSequenceNumber` — sayaç değişmedikçe içerik okunmaz |
| **macOS** | `pbpaste` / `pbcopy` | İçerik yoklama + SHA-256 karşılaştırma |
| **Linux / Wayland** | `wl-paste --no-newline` / `wl-copy` (`WAYLAND_DISPLAY` varsa) | İçerik yoklama |
| **Linux / X11** | `xclip -selection clipboard`, yoksa `xsel -b` (`DISPLAY` varsa) | İçerik yoklama |

Araç yoksa `LD_ERR_NOTSUP` döner; `--clip-file DOSYA` ile bir metin dosyası
pano yerine kullanılabilir. Olay tabanlı izleme (`AddClipboardFormatListener`,
XFixes, `wlr-data-control`) ve `NSPasteboard` yerel uygulaması sonraki
aşamaya bırakıldı: Windows'ta sıra numarası yoklaması zaten ucuzdur.

### ClipSync motoru (`src/clipboard/`)

- `dedup.c` — saf mantık (G/Ç, saat, kilit yok): son senkronize içeriğin
  SHA-256 + zaman damgası ve son 64 `(origin_id, clip_id)` halkası. Boş,
  değişmemiş, > 1 MiB, geçersiz UTF-8 ve çok sık (< 150 ms) yerel
  değişiklikleri; kendi, yinelenen ve hash'i tutmayan uzak paketleri eler.
- `clipsync.c` — izleyici iş parçacığı (300 ms) + gelen paket işleyicisi.
  Yerel "oku + karar" ve uzak "karar + yaz" **aynı kilit** altında: aksi
  halde izleyici, uygulanmak üzere olan metinden önceki eski içeriği
  değişiklik sanıp geri gönderebilirdi.

## 4b. Eşzamanlılık ve kapanış

```
 ana iş parçacığı (arayüz)      onay istemleri TEK TEK (ld_approval)
   ▲ satırlar                        ▲ istek / karar
 stdin okuyucu (detached)      işçi × N ── ld_transfer_serve_conn
                                  ▲ pop
 kabul iş parçacığı ── push ──▶ [ld_queue, sınırlı]
 keşif iş parçacığı (UDP)      ClipSync izleyicisi
```

- `ld_queue` — sınırlı MPMC halka tampon (mutex + 2 koşul değişkeni,
  zaman aşımlı push/pop, `close` tüm bekleyenleri uyandırır).
- `ld_approval` — işçiler kendi kararlarını bekler (110 sn); arayüz FIFO
  sırasıyla tek istem gösterir; geç yanıt `NOTFOUND`, kapanışta `cancel_all`.
- Konsol çıktısı tek bir kilitle bütün satırlar halinde basılır; eşzamanlı
  aktarımlar `\r` yerine ~2 sn'de bir adıyla etiketli ilerleme satırı yazar.
- İptal: `ld_conn_t` bir iptal kancası taşır ve beklemeleri 200 ms'lik
  dilimlerle yoklar. Windows'ta başka iş parçacığından `shutdown()`,
  `select()`'te bekleyeni **uyandırmaz** (ölçüldü: 30 sn) — bu yüzden
  asıl mekanizma kancadır.
- Ctrl+C: Windows `SetConsoleCtrlHandler`, POSIX `sigaction`
  (SIGINT/SIGTERM, `SA_RESTART` yok). İşleyici yalnız bayrak kaldırır;
  ana iş parçacığı başlatma sırasının tersiyle durdurur: onaylar → sunucu
  (aktarımlara `ERROR CANCELLED`, `.ldpart` silinir) → ClipSync → keşif
  (`BYE`). Pencere kapatma olayında işleyici `ld_shutdown_done`'u bekler.

## 5. Derleme sistemi entegrasyonu

Platform dosyaları dosya düzeyinde seçilir (koşullu derleme yerine):

```cmake
if(WIN32)
    add_library(ld_platform STATIC src/platform/win32/net.c
        src/platform/win32/sys.c src/platform/win32/file.c src/platform/win32/clip.c)
    target_link_libraries(ld_platform PUBLIC ws2_32 iphlpapi bcrypt shell32 user32)
else()
    find_package(Threads REQUIRED)
    add_library(ld_platform STATIC src/platform/posix/net.c
        src/platform/posix/sys.c src/platform/posix/file.c src/platform/posix/clip.c)
    target_link_libraries(ld_platform PUBLIC Threads::Threads)
endif()
# ld_core → ld_platform → ld_util (queue, approval) → ld_net → ld_clipboard → localdrop
```

## 6. Test stratejisi

- `core/` (protokol, CRC32, SHA-256) saf C'dir → tüm platformlarda
  aynı birim testleri; PROTOCOL.md §6 test vektörü + NIST SHA-256 vektörleri.
- PAL ağ fonksiyonları `127.0.0.1` üzerinde loopback testleriyle doğrulanır.
- Kuyruk, onay aracısı ve dedup saf birim testleriyle; işçi havuzu bir
  bariyerle (N aktarım aynı anda accept'te buluşmadan ilerleyemez),
  ClipSync iki dosya arka uçlu düğümle, kapanış gerçek bir Ctrl+C ile sınanır.
- Gerçek pano testi kullanıcının panosunu değiştirdiği için isteğe bağlıdır
  (`LD_TEST_CLIPBOARD=1`), önceki metni geri yükler.
- CI hedefi: GitHub Actions matrisi — `windows-latest` (MSVC),
  `ubuntu-latest` (GCC + ASan/UBSan), `macos-latest` (Clang).
