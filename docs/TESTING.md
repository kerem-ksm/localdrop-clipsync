# Test Rehberi

## 1. Derleme ve otomatik testler

Gereksinimler: CMake ≥ 3.16 ve bir C11 derleyicisi (Windows'ta MinGW-w64
GCC veya MSVC; Linux'ta GCC/Clang; macOS'ta Xcode Clang).

```powershell
cmake -S . -B build -G "MinGW Makefiles" -DLD_WARNINGS_AS_ERRORS=ON
cmake --build build -j 8
ctest --test-dir build --output-on-failure
```

Linux/macOS'ta `-G` vermeyin. Linux'ta bellek hataları için:
`cmake -S . -B build-asan -DLD_ENABLE_SANITIZERS=ON` (ASan + UBSan).

| Test        | Kapsam |
|-------------|--------|
| `core`      | Bayt sırası, CRC32 ve NIST SHA-256 vektörleri, PROTOCOL.md §6 örnek paketi, bit çevirme ile başlık reddi, kesik payload, dosya adı güvenliği |
| `platform`  | 3 MiB loopback echo (kısmi okuma/yazma, sendv), reddedilen bağlantı, UTF-8 yollar, özel oluşturma, üzerine yazmayan yeniden adlandırma |
| `discovery` | Aynı süreçte iki örnek: katılma, BYE ile anında düşme, zaman aşımıyla düşme, pasif QUERY. Multicast yoksa **atlanır** |
| `transfer`  | Çok parçalı / tam kat / boş dosya, ad çakışması, ret; ham paketlerle yanlış SHA-256, sıra dışı parça, `../` adları |

## 2. Tek bilgisayarda iki terminal ile elle test

Her iki terminali de proje klasöründe açın. (Derleyici yeni kurulduysa
PATH güncellemesi için **yeni** bir terminal açın.)

### Terminal 1 — alıcı

```powershell
.\build\localdrop.exe listen --name masaustu --dir .\received
```

Beklenen çıktı:

```
LocalDrop dinliyor: "masaustu"  TCP 47801  →  .\received
Keşif: 239.255.42.99:47800   (çıkmak için Ctrl+C)
```

İlk çalıştırmada Windows Güvenlik Duvarı izin isteyebilir: **Özel ağlar**
için izin verin (başka cihazlardan gelen bağlantılar için gerekli).

### Terminal 2 — gönderici

1. Eşleri listeleyin (Terminal 1'deki "masaustu" görünmeli):

   ```powershell
   .\build\localdrop.exe peers
   ```

2. Test dosyası oluşturun (100 MiB rastgele veri):

   ```powershell
   $b = New-Object byte[] (100MB); (New-Object Random).NextBytes($b); [IO.File]::WriteAllBytes("$PWD\deneme.bin", $b)
   ```

3. Cihaz adıyla gönderin:

   ```powershell
   .\build\localdrop.exe send .\deneme.bin --to masaustu
   ```

   Terminal 1 onay sorar: `e` yazıp Enter'a basın. Her iki tarafta da
   ilerleme ve aynı SHA-256 görünmelidir.

4. Bağımsız doğrulama:

   ```powershell
   Get-FileHash .\deneme.bin, .\received\deneme.bin -Algorithm SHA256
   ```

### Denenecek senaryolar

| Senaryo | Nasıl | Beklenen |
|---------|-------|----------|
| Ad çakışması | Aynı dosyayı ikinci kez gönderin | `received\deneme (1).bin` oluşur, eskisi korunur |
| Ret | Onay sorusuna `h` yazın | Gönderen: `REJECTED — alıcı reddetti`; `.ldpart` kalmaz |
| IP ile gönderim | `--to 127.0.0.1:47801` | Keşif olmadan doğrudan bağlanır |
| Kapalı port | `--to 127.0.0.1:47999` | `adresine bağlanılamadı`, çıkış kodu 1 |
| Düzgün ayrılma | Terminal 1'de Ctrl+C, hemen `peers` | Liste boş (BYE) |
| Zaman aşımı | İkinci bir alıcıyı (`--name b --port 47802`) pencereyi kapatarak sonlandırın | Diğer alıcıda ~6 sn sonra `- zaman aşımı: b` |
| Yarıda kesme | Büyük dosya gönderirken Terminal 2'de Ctrl+C | Alıcıda hata mesajı; `received\*.ldpart` silinmiş olmalı |

Aynı makinede ikinci bir alıcı çalıştırmak için farklı bir TCP portu
verin: `--port 47802`. Keşif portu (UDP 47800) paylaşılabilir.

## 3. Bilinen sınırlamalar (v1)

- Alıcı bağlantıları sırayla işler; eşzamanlı ikinci gönderim, ilki
  bitene kadar bekler.
- Keşif soketi varsayılan ağ arayüzündeki multicast grubuna katılır;
  birden fazla ağ bağdaştırıcısı olan makinelerde (VPN, Hyper-V, VirtualBox)
  yanlış arayüz seçilebilir. Bu durumda `--to ip[:port]` kullanın.
- `device_id` her çalıştırmada yeniden üretilir (kalıcı yapılandırma
  sonraki aşamada).
