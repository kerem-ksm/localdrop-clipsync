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
| `queue`     | Sınırlı MPMC kuyruk: FIFO, zaman aşımları, close ile uyanma, 4×4 üretici/tüketici |
| `approval`  | Onay aracısı: 6 eşzamanlı istek tek tek ve FIFO, doğru yanıt eşleşmesi, zaman aşımı, geç yanıt, cancel_all |
| `server`    | İşçi havuzu: bariyerle N aktarımın gerçekten eşzamanlı olduğu kanıtı; aktarım ortasında durdurma < 2 sn, `.ldpart` silinir |
| `clip_dedup`| CLIPBOARD kodeki; boş/aynı/1 MiB/UTF-8/hız filtreleri; iki düğümlü ping-pong simülasyonu (çakışma dahil) |
| `clipsync`  | İki düğüm (loopback, dosya arka ucu): iki yön, değişiklik başına tam bir gönderim, 1 MiB üstü gönderilmez, kapalı alıcı REJECTED |
| `shutdown`  | Gerçek `localdrop listen` süreci + gerçek Ctrl+C (Windows konsol olayı / POSIX SIGINT): 0 koduyla çıkış, ERROR CANCELLED, `.ldpart` yok, BYE |
| `clipboard` | Gerçek sistem panosu — **isteğe bağlı**: `LD_TEST_CLIPBOARD=1` ile çalışır, aksi halde atlanır; önceki metni geri yükler |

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

## 3. Aşama 3: tek bilgisayarda eşzamanlı aktarım ve ClipSync

### 3.1 Eşzamanlı aktarım (onay istemleri karışmadan)

Terminal 1 — alıcı (onaylı, 4 işçi):

```powershell
.\build\localdrop.exe listen --name masaustu --dir .\gelen
```

Terminal 2 ve 3 — aynı anda iki büyük dosya gönderin:

```powershell
.\build\localdrop.exe send .\buyuk1.bin --to 127.0.0.1
.\build\localdrop.exe send .\buyuk2.bin --to 127.0.0.1
```

Beklenen: Terminal 1'de `[onay #1]` ve `[onay #2]` istemleri **sırayla**
gelir; her `e` yanıtı doğru dosyaya gider. Kabulden sonra iki aktarım
**aynı anda** ilerler (her biri adıyla etiketli `[buyuk1.bin] 45.0% …`
satırları). Test dosyası oluşturmak için:
`fsutil file createnew buyuk1.bin 500000000` (sıfır dolu, 500 MB).

Betikli onay da çalışır (yanıtlar istem sırasıyla tüketilir):
`"e`ne`nh" | .\build\localdrop.exe listen` — ya da onaysız: `--yes`.

### 3.2 ClipSync — sistem panosu ↔ dosya

Tek makinede iki örnek aynı sistem panosunu paylaşamaz; bu yüzden ikinci
örnek bir metin dosyasını "pano" olarak kullanır:

```powershell
# Terminal 1: gerçek Windows panosu
.\build\localdrop.exe sync-clip --name pano-A --port 47801 --yes
# Terminal 2: dosya "panosu"
.\build\localdrop.exe sync-clip --name pano-B --port 47802 --yes --clip-file .\b-pano.txt
```

1. Birkaç saniye içinde iki tarafta da `[keşif] + katıldı` görünür.
2. Herhangi bir uygulamada bir metin kopyalayın (Ctrl+C) → Terminal 1:
   `[pano] → pano-B`, Terminal 2: `[pano] ← pano-A … panoya yazıldı`;
   `type .\b-pano.txt` kopyaladığınız metni gösterir.
3. `Set-Content .\b-pano.txt "B'den merhaba ğüş" -NoNewline -Encoding utf8` → Terminal 1'de
   `[pano] ← pano-B`; Ctrl+V ile yapıştırın.
4. **Ping-pong yok:** her değişiklikte tam olarak bir `→` ve bir `←`
   satırı görülür, ardından trafik durur.
5. Aynı metni yeniden kopyalamak veya boş içerik hiçbir şey göndermez;
   1 MiB'tan büyük metin `[pano] gönderilmedi: 1 MiB sınırını aşıyor` verir.

İki dosya arka ucuyla tamamen panosuz deneme de mümkündür (her ikisine
`--clip-file` verin). Farklı bilgisayarlar arasında `--clip-file`
kullanmayın; ikisi de gerçek panoyu kullanır.

### 3.3 Temiz kapanış

Bir aktarım sürerken alıcı terminalinde **Ctrl+C**'ye basın. Beklenen:
`Kapatılıyor…`, ardından `Temiz kapandı (BYE gönderildi).`; gönderende
`karşı taraf hata bildirdi: CANCELLED`; indirme klasöründe `.ldpart`
kalmaz; diğer örnekte hemen `[keşif] - ayrıldı` (zaman aşımı değil).

### 3.4 Çoklu ağ arayüzü

```powershell
.\build\localdrop.exe ifaces
.\build\localdrop.exe listen --iface 192.168.1.115
.\build\localdrop.exe send dosya.pdf --to masaustu --iface 192.168.1.115
```

## 4. Bilinen sınırlamalar

- Yalnız düz metin senkronize edilir (resim/HTML biçimleri protokolde
  ayrılmış, uygulanmadı). Pano değişiklikleri Windows'ta sıra numarası,
  Linux/macOS'ta içerik yoklamasıyla (300 ms) algılanır.
- İki cihazda aynı anda farklı metin kopyalanırsa içerikler yer
  değiştirebilir (son yazan kazanır); döngü oluşmaz.
- Pano senkronu kimlik doğrulamasızdır: aynı LAN'daki her `sync-clip`
  örneği panonuza yazabilir (eşleştirme v2'de).
- `device_id` her çalıştırmada yeniden üretilir (kalıcı yapılandırma
  sonraki aşamada).
- POSIX kodu bu makinede derlenmedi; Linux/macOS derlemesi ve ASan
  çalıştırması henüz doğrulanmadı.
