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

Ortak arayüz:

```c
typedef void (*ld_clip_changed_fn)(void *user);
int  ld_clip_open(ld_clip_changed_fn on_change, void *user); /* izlemeyi başlat */
int  ld_clip_get_text(char **utf8, size_t *len);             /* çağıran free() eder */
int  ld_clip_set_text(const char *utf8, size_t len);
void ld_clip_close(void);
```

| Platform | Okuma / yazma | Değişiklik bildirimi |
|----------|---------------|----------------------|
| **Windows** | `OpenClipboard` + `GetClipboardData(CF_UNICODETEXT)` / `SetClipboardData`; UTF-16 ↔ UTF-8 | `AddClipboardFormatListener` + gizli mesaj penceresi (`HWND_MESSAGE`) ayrı bir thread'de — olay tabanlı, yoklama yok |
| **macOS** | `NSPasteboard` (küçük bir `.m` dosyası, `-framework AppKit`) | `changeCount` değerinin ~250 ms'de bir yoklanması (macOS olay API'si sunmaz) |
| **Linux / X11** | Xlib `CLIPBOARD` seçimi; sahiplik için görünmez pencere | XFixes `XFixesSelectSelectionInput` olayları |
| **Linux / Wayland** | `wlr-data-control` protokolü; yoksa `wl-paste --watch` / `wl-copy` alt süreci | `wl-paste --watch` veya protokol olayı |

Linux'ta X11/Wayland ayrımı çalışma zamanında `WAYLAND_DISPLAY` /
`DISPLAY` ortam değişkenleriyle yapılır; ilk sürümde komut satırı
araçlarına (`xclip`, `wl-clipboard`) düşen bir yedek uygulama
(fallback) kabul edilebilir.

## 5. Derleme sistemi entegrasyonu

```cmake
add_library(ld_platform STATIC)
if(WIN32)
    target_sources(ld_platform PRIVATE
        src/platform/win32/net.c src/platform/win32/thread.c
        src/platform/win32/file.c src/platform/win32/clipboard.c)
    target_link_libraries(ld_platform PUBLIC ws2_32 iphlpapi bcrypt user32)
else()
    find_package(Threads REQUIRED)
    target_sources(ld_platform PRIVATE
        src/platform/posix/net.c src/platform/posix/thread.c
        src/platform/posix/file.c)
    target_link_libraries(ld_platform PUBLIC Threads::Threads)
    if(APPLE)
        enable_language(OBJC)
        target_sources(ld_platform PRIVATE src/platform/macos/clipboard.m)
        target_link_libraries(ld_platform PUBLIC "-framework AppKit")
    else()
        target_sources(ld_platform PRIVATE src/platform/linux/clipboard.c)
    endif()
endif()
```

## 6. Test stratejisi

- `core/` (protokol, CRC32, SHA-256) saf C'dir → tüm platformlarda
  aynı birim testleri; PROTOCOL.md §5 test vektörü + NIST SHA-256 vektörleri.
- PAL ağ fonksiyonları `127.0.0.1` üzerinde loopback testleriyle doğrulanır.
- Pano testleri ortam gerektirdiği için ayrı (isteğe bağlı) hedefte.
- CI hedefi: GitHub Actions matrisi — `windows-latest` (MSVC),
  `ubuntu-latest` (GCC + ASan/UBSan), `macos-latest` (Clang).
