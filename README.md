# LocalDrop & ClipSync

Aynı yerel ağdaki (LAN) cihazlar arasında **internet bağlantısı olmadan** dosya
aktarımı ve pano (clipboard) senkronizasyonu yapan, C11 ile yazılmış yüksek
performanslı bir uygulama.

> Durum: Aşama 2 tamamlandı — multicast keşif ve doğrulamalı dosya aktarımı
> çalışıyor. Pano senkronizasyonu Aşama 3'te.

## Hızlı başlangıç

```sh
cmake -S . -B build            # Windows/MinGW: -G "MinGW Makefiles"
cmake --build build
ctest --test-dir build

./build/localdrop listen --name masaustu        # alıcı
./build/localdrop peers                         # ağdaki cihazlar
./build/localdrop send dosya.pdf --to masaustu  # gönderici
```

Ayrıntılı test senaryoları: [docs/TESTING.md](docs/TESTING.md)

## Klasör yapısı

```
.
├── CMakeLists.txt          Derleme sistemi (CMake ≥ 3.16)
├── include/localdrop/      Genel (public) başlık dosyaları
├── src/
│   ├── app/                main(), CLI (listen / peers / send)
│   ├── core/               Bayt sırası, CRC32, SHA-256, LDCS paket kodlayıcı
│   ├── net/                conn (çerçeveleme), discovery (UDP multicast),
│   │                       transfer (TCP dosya aktarımı)
│   ├── clipboard/          Platformdan bağımsız pano mantığı (Aşama 3)
│   └── platform/           Platform soyutlama katmanı (PAL)
│       ├── win32/          Winsock2, Win32 API
│       ├── posix/          Linux + macOS ortak POSIX kodu
│       ├── macos/          NSPasteboard vb. (Aşama 3)
│       └── linux/          X11 / Wayland panosu (Aşama 3)
├── tests/                  Birim ve entegrasyon testleri (CTest)
└── docs/
    ├── PROTOCOL.md         İkili ağ protokolü belirtimi (LDCS v1)
    ├── ARCHITECTURE.md     Platform soyutlama katmanı tasarımı
    └── TESTING.md          Test rehberi
```
