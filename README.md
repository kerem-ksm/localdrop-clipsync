# LocalDrop & ClipSync

Aynı yerel ağdaki (LAN) cihazlar arasında **internet bağlantısı olmadan** dosya
aktarımı ve pano (clipboard) senkronizasyonu yapan, C11 ile yazılmış yüksek
performanslı bir uygulama.

> Durum: iskelet aşaması — henüz uygulama kodu yok.

## Klasör yapısı

```
.
├── CMakeLists.txt          Derleme sistemi (CMake ≥ 3.16)
├── include/localdrop/      Genel (public) başlık dosyaları
├── src/
│   ├── app/                main(), CLI
│   ├── core/               Protokol kodlama/çözme, CRC32, SHA-256
│   ├── net/                Keşif (UDP) ve aktarım (TCP)
│   ├── clipboard/          Platformdan bağımsız pano mantığı
│   └── platform/           Platform soyutlama katmanı (PAL)
│       ├── win32/          Winsock2, Win32 API
│       ├── posix/          Linux + macOS ortak POSIX kodu
│       ├── macos/          NSPasteboard vb.
│       └── linux/          X11 / Wayland panosu
├── tests/                  Birim testleri (CTest)
└── docs/
    ├── PROTOCOL.md         İkili ağ protokolü belirtimi
    └── ARCHITECTURE.md     Platform soyutlama katmanı tasarımı
```

## Derleme (planlanan)

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build
```
