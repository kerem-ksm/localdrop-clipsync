# LocalDrop & ClipSync

Aynı yerel ağdaki (LAN) cihazlar arasında **internet bağlantısı olmadan** dosya
aktarımı ve pano (clipboard) senkronizasyonu yapan, C11 ile yazılmış yüksek
performanslı bir uygulama.

> Durum: Aşama 3 tamamlandı — multicast keşif, eşzamanlı ve doğrulamalı
> dosya aktarımı, metin pano senkronizasyonu (ClipSync), `--iface` ve
> Ctrl+C ile temiz kapanış çalışıyor.

## Hızlı başlangıç

```sh
cmake -S . -B build            # Windows/MinGW: -G "MinGW Makefiles"
cmake --build build
ctest --test-dir build

./build/localdrop listen --name masaustu        # alıcı
./build/localdrop peers                         # ağdaki cihazlar
./build/localdrop send dosya.pdf --to masaustu  # gönderici
./build/localdrop sync-clip --name masaustu     # pano senkronu (+ dosya alıcısı)
./build/localdrop ifaces                        # ağ arayüzleri (--iface için)
```

Ayrıntılı test senaryoları: [docs/TESTING.md](docs/TESTING.md)

## Klasör yapısı

```
.
├── CMakeLists.txt          Derleme sistemi (CMake ≥ 3.16)
├── include/localdrop/      Genel (public) başlık dosyaları
├── src/
│   ├── app/                main(), CLI (listen / sync-clip / peers / send / ifaces)
│   ├── core/               Bayt sırası, CRC32, SHA-256, LDCS paket kodlayıcı
│   ├── net/                conn (çerçeveleme), discovery (UDP multicast),
│   │                       transfer (TCP dosya + pano), server (işçi havuzu)
│   ├── util/               queue (sınırlı MPMC kuyruk), approval (onay aracısı)
│   ├── clipboard/          dedup (döngü önleme), clipsync (motor)
│   └── platform/           Platform soyutlama katmanı (PAL)
│       ├── win32/          Winsock2, Win32 API
│       ├── posix/          Linux + macOS ortak POSIX kodu
│       ├── macos/          (ayrılmış: yerel NSPasteboard)
│       └── linux/          (ayrılmış: yerel X11 / Wayland panosu)
├── tests/                  Birim ve entegrasyon testleri (CTest)
└── docs/
    ├── PROTOCOL.md         İkili ağ protokolü belirtimi (LDCS v1)
    ├── ARCHITECTURE.md     Platform soyutlama katmanı tasarımı
    └── TESTING.md          Test rehberi
```
