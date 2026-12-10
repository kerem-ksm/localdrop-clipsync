# LocalDrop & ClipSync — İkili Ağ Protokolü (LDCS v1)

| Alan            | Değer                                              |
|-----------------|----------------------------------------------------|
| Protokol adı    | LDCS (LocalDrop ClipSync)                          |
| Sürüm           | 1                                                  |
| Bayt sırası     | **Big-endian** (ağ bayt sırası)                    |
| Keşif           | UDP **IPv4 multicast** `239.255.42.99:47800`, TTL 1 |
| Veri aktarımı   | TCP, port **47801** (varsayılan, yapılandırılabilir) |
| Metin kodlaması | UTF-8, NUL sonlandırıcı **yok**                    |

Bu belgedeki "MUST / SHOULD / MAY" ifadeleri RFC 2119 anlamındadır
(ZORUNLU / ÖNERİLİR / İSTEĞE BAĞLI).

---

## 1. Tasarım ilkeleri

1. **Sabit boyutlu başlık + değişken payload.** Alıcı önce tam 24 bayt okur,
   başlığı doğrular, ancak ondan sonra payload için bellek ayırır.
2. **Hiçbir zaman `struct` dökümü yok.** Paketler alan alan, açık
   `ld_put_u32be()` / `ld_get_u32be()` yardımcılarıyla serileştirilir.
   Böylece hizalama (padding), endianness ve `#pragma pack` farkları
   derleyiciler arasında sorun çıkarmaz ve strict-aliasing UB oluşmaz.
3. **Önce doğrula, sonra güven.** Her uzunluk alanı üst sınırlarla
   karşılaştırılır; doğrulanmamış bir uzunlukla asla `malloc` yapılmaz.
4. **Katmanlı bütünlük:** paket düzeyinde CRC32 (hızlı, bozulma/çerçeve
   hatası tespiti) + içerik düzeyinde SHA-256 (uçtan uca dosya/pano bütünlüğü).
5. **Tek geçiş (single-pass).** Gönderen dosyayı yalnız bir kez okur; SHA-256
   parçalar okunurken artımlı güncellenir ve en sonda `FILE_END` ile gönderilir.
   Aktarım sıfır başlangıç gecikmesiyle başlar.
6. **Tek protokol, iki taşıma.** Aynı başlık biçimi hem UDP keşfinde hem
   TCP aktarımında kullanılır; tek bir ayrıştırıcı (parser) yeterlidir.

---

## 2. Paket başlığı (24 bayt)

```
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                     Magic = 0x4C444353 ("LDCS")               |  0
+---------------+---------------+-------------------------------+
|   Version     |     Type      |             Flags             |  4
+---------------+---------------+-------------------------------+
|                        Sequence Number                        |  8
+---------------------------------------------------------------+
|                        Payload Length                         | 12
+---------------------------------------------------------------+
|                     Payload CRC32                             | 16
+---------------------------------------------------------------+
|                     Header CRC32                              | 20
+---------------------------------------------------------------+
|                    Payload (Payload Length bayt) ...          | 24
```

| Ofset | Boyut | Alan          | Açıklama |
|------:|------:|---------------|----------|
| 0     | 4     | `magic`       | `0x4C 0x44 0x43 0x53` = ASCII `"LDCS"`. Eşleşmezse paket MUST reddedilir. |
| 4     | 1     | `version`     | `0x01`. Bilinmeyen sürüm → bağlantı kapatılır. |
| 5     | 1     | `type`        | Paket tipi (bkz. §3). |
| 6     | 2     | `flags`       | Bit alanı (bkz. §2.1). |
| 8     | 4     | `seq`         | Bağlantı ve yön başına 0'dan başlayıp 1 artan sayaç (UDP'de gönderici başına). `ACK` bu değere atıf yapar. 2³²'de sarar. |
| 12    | 4     | `payload_len` | Başlıktan sonraki bayt sayısı. `0 ≤ payload_len ≤ LD_MAX_PAYLOAD`. |
| 16    | 4     | `payload_crc` | Payload'un CRC32'si. `payload_len == 0` ise `0x00000000`. |
| 20    | 4     | `header_crc`  | Bayt 0–19'un CRC32'si. Uzunluk alanını korur; bozuk bir `payload_len` yüzünden dev bellek ayırmayı engeller. |

### 2.1 Flags

| Bit | Ad              | Anlamı |
|----:|-----------------|--------|
| 0   | —               | Ayrılmış (aktarımın sonu artık `FILE_END` ile bildirilir). |
| 1   | `COMPRESSED`    | Ayrılmış (v1'de MUST 0). Gelecekte LZ4/zstd payload sıkıştırma. |
| 2   | `ENCRYPTED`     | Ayrılmış (v1'de MUST 0). Gelecekte şifreli oturum. |
| 3–15| —               | Ayrılmış. Gönderen MUST 0 yazar; alıcı yok sayar. |

v1 alıcısı `COMPRESSED` veya `ENCRYPTED` bitini görürse paketi reddeder
(anlayamadığı veriyi yanlış yorumlamamak için).

### 2.2 CRC32 tanımı

- Algoritma: **CRC-32/ISO-HDLC** (Ethernet, zlib, PNG ile aynı).
- Polinom `0x04C11DB7` (yansıtılmış: `0xEDB88320`), başlangıç `0xFFFFFFFF`,
  giriş/çıkış yansıtılmış, son XOR `0xFFFFFFFF`.
- Test vektörü: `CRC32("123456789") = 0xCBF43926`.
- Uygulama: 256 girdili tablo (ilk sürüm); performans gerekirse
  slicing-by-8 veya PCLMULQDQ tabanlı katlama. (SSE4.2 `crc32` komutu
  **CRC-32C** hesapladığı için kullanılamaz.)

### 2.3 Neden hem CRC32 hem SHA-256?

| Mekanizma | Kapsam | Amaç | Maliyet |
|-----------|--------|------|---------|
| `header_crc` | Her paket başlığı | Bozuk uzunluk/tip alanlarını ayrıştırmadan önce yakalamak | ~0 |
| `payload_crc` | Her paket payload'u | Taşıma/çerçeveleme/bellek hatalarını parça düzeyinde yakalamak (TCP'nin 16 bit sağlama toplamı zayıftır) | Çok düşük |
| `sha256` (FILE_END) | Tüm dosya | Uçtan uca bütünlük: disk yazma hatası, parça karışması, eksik parça | Orta (tek geçiş, artımlı) |
| `sha256` (CLIPBOARD) | Pano içeriği | Bütünlük + **yankı (echo) döngüsünü önleme** için içerik kimliği | Düşük |

> ⚠️ CRC32 ve SHA-256 burada **kimlik doğrulama sağlamaz**: ağdaki bir
> saldırgan veriyi değiştirip özetleri yeniden hesaplayabilir. Güvenlik için
> bkz. §9.

---

## 3. Paket tipleri

| Kod    | Ad           | Taşıma | Yön            |
|-------:|--------------|--------|----------------|
| `0x01` | `DISCOVERY`  | UDP + TCP | Her iki yön |
| `0x02` | `FILE_META`  | TCP    | Gönderen → alıcı |
| `0x03` | `FILE_CHUNK` | TCP    | Gönderen → alıcı |
| `0x04` | `CLIPBOARD`  | TCP    | Her iki yön |
| `0x05` | `FILE_END`   | TCP    | Gönderen → alıcı |
| `0x10` | `ACK`        | TCP    | Her iki yön (v1'de alıcı → gönderen) |
| `0x11` | `ERROR`      | TCP    | Her iki yön |
| `0x06`–`0x0F`, `0x12`–`0x7F` | ayrılmış | — | Gelecek protokol mesajları |
| `0x80`–`0xFF` | deneysel | — | Geliştirme sırasında serbest kullanım |

Bilinmeyen bir `type` alan alıcı: UDP'de paketi sessizce atar; TCP'de
payload'u okuyup atlar (başlık doğrulandıysa çerçeve hâlâ senkron).

### 3.1 Sınırlar

| Sabit                 | Değer      | Açıklama |
|-----------------------|-----------:|----------|
| `LD_HEADER_SIZE`      | 24         | |
| `LD_MAX_PAYLOAD`      | 8 MiB      | Her paket için kesin üst sınır. |
| `LD_MAX_UDP_PAYLOAD`  | 512        | Tek datagram, parçalanmasız (MTU 1500 içinde). |
| `LD_CHUNK_MIN`        | 4 KiB      | |
| `LD_CHUNK_DEFAULT`    | **64 KiB** | v1 göndericisinin kullandığı boyut; bellek kullanımı sabit ve küçüktür. |
| `LD_CHUNK_MAX`        | 4 MiB      | Alıcı bu aralıktaki her değeri kabul etmelidir. |
| `LD_MAX_NAME`         | 1024 bayt  | Dosya yolu (UTF-8). |
| `LD_MAX_DEVICE_NAME`  | 63 bayt    | |
| `LD_MAX_ERROR_MSG`    | 256 bayt   | |
| `LD_MAX_CLIPBOARD`    | 8 MiB − 60 | `LD_MAX_PAYLOAD` − CLIPBOARD sabit alanları. |

---

## 4. Payload biçimleri

### 4.1 `DISCOVERY` (0x01)

| Ofset | Boyut | Alan        | Açıklama |
|------:|------:|-------------|----------|
| 0     | 1     | `kind`      | `1`=ANNOUNCE, `2`=QUERY, `3`=ayrılmış, `4`=BYE |
| 1     | 1     | `caps`      | Yetenekler: bit0 FILE, bit1 CLIP_TEXT, bit2 CLIP_IMAGE |
| 2     | 2     | `tcp_port`  | Bu cihazın dinlediği TCP portu |
| 4     | 16    | `device_id` | 128 bit rastgele kimlik (UUIDv4 biçiminde) |
| 20    | 1     | `name_len`  | `0..63` |
| 21    | n     | `name`      | Cihaz adı, UTF-8 |

Toplam: `21 + name_len` bayt.

**Davranış:**
- Tüm keşif trafiği IPv4 multicast grubu **`239.255.42.99:47800`**'e
  gönderilir (organizasyon-yerel kapsam, RFC 2365). `IP_MULTICAST_TTL = 1`
  (yönlendiriciyi geçmez), `IP_MULTICAST_LOOP = 1` (aynı makinedeki diğer
  örnekler de duyar).
- Alıcı soket portu `SO_REUSEADDR` (macOS/BSD'de ek olarak `SO_REUSEPORT`)
  ile bağlar; böylece aynı makinede birden fazla örnek çalışabilir.
- Başlangıçta 1 adet `QUERY`, ardından her **2 sn**'de bir `ANNOUNCE`
  gönderilir.
- `QUERY` alan her eş, hemen gruba bir `ANNOUNCE` gönderir. (Unicast yanıt
  kullanılmaz: aynı makinede aynı portu paylaşan örneklerden yalnız biri
  unicast datagramı alırdı.)
- **6 sn** (3 duyuru periyodu) boyunca duyulmayan eş listeden düşer.
  Kapanışta `BYE` gönderilir; alan eş onu hemen listeden çıkarır.
- Kendi `device_id`'sine sahip paketler yok sayılır (multicast loopback).
- UDP'nin kaynak IP'si + `tcp_port` → eşin TCP uç noktası.
- `device_id` v1'de süreç başlangıcında rastgele üretilir (kalıcı saklama
  Aşama 3'te yapılandırma dosyasıyla gelecek).
- **TCP el sıkışması:** TCP bağlantısı kurulunca her iki taraf ilk paket
  olarak `DISCOVERY(kind=ANNOUNCE)` gönderir. Böylece ayrı bir HELLO tipine
  gerek kalmadan sürüm ve kimlik doğrulanır. İlk paketi `DISCOVERY` olmayan
  bağlantı kapatılır.

### 4.2 `FILE_META` (0x02)

Bir dosya aktarımını başlatır. Göndericinin bu noktada dosya özetini
bilmesi gerekmez.

| Ofset | Boyut | Alan          | Açıklama |
|------:|------:|---------------|----------|
| 0     | 8     | `transfer_id` | Gönderen tarafından rastgele üretilen 64 bit kimlik |
| 8     | 8     | `file_size`   | Bayt cinsinden toplam boyut |
| 16    | 4     | `chunk_size`  | `LD_CHUNK_MIN..LD_CHUNK_MAX` (v1 göndericisi: 64 KiB) |
| 20    | 4     | `chunk_count` | `⌈file_size / chunk_size⌉` (boş dosyada 0) — alıcı yeniden hesaplayıp karşılaştırır |
| 24    | 8     | `mtime`       | Son değiştirme zamanı, Unix epoch saniye (signed) |
| 32    | 2     | `name_len`    | `1..LD_MAX_NAME` |
| 34    | n     | `name`        | Göreli yol, UTF-8, ayırıcı `/` |

Toplam: `34 + name_len` bayt.

**Dosya adı güvenliği (alıcı MUST uygular):**
- Mutlak yol (`/…`, `C:\…`, `\\…`) → ret (`ERROR BAD_NAME`).
- Herhangi bir bileşen `..` veya `.` ise → ret.
- `\`, NUL, kontrol karakterleri, Windows'ta `<>:"|?*` → ret.
- Windows ayrılmış adları (`CON`, `NUL`, `COM1`…) → ret.
- v1 yalnız tek bileşenli adları (alt dizinsiz) kabul eder; dizin
  aktarımı ileride.
- Hedef zaten varsa üzerine yazılmaz: `ad (1).ext` biçiminde yeni ad.
- Veri önce `ad.ext.ldpart` geçici dosyasına yazılır; SHA-256 doğrulanınca
  atomik olarak yeniden adlandırılır (`rename` / `MoveFileExW`).

### 4.3 `FILE_CHUNK` (0x03)

| Ofset | Boyut | Alan          | Açıklama |
|------:|------:|---------------|----------|
| 0     | 8     | `transfer_id` | Eşleşen `FILE_META` kimliği |
| 8     | 4     | `chunk_index` | `0..chunk_count-1` |
| 12    | 4     | `reserved`    | MUST 0 |
| 16    | m     | `data`        | `m = payload_len − 16` |

**Kurallar:**
- Dosyadaki ofset: `chunk_index × chunk_size` (64 bit aritmetikle).
- Son parça hariç her parçada `m == chunk_size` MUST; son parçada
  `m == file_size − (chunk_count−1) × chunk_size`.
- v1'de parçalar tek bir TCP akışında **sıralı** gönderilir; alıcı
  sıra dışı `chunk_index` görürse `ERROR PROTOCOL` ile aktarımı iptal eder.
  (İndeks alanı, ileride paralel aktarım ve kaldığı yerden devam için.)

### 4.4 `FILE_END` (0x05)

Son parçadan hemen sonra gönderilir.

| Ofset | Boyut | Alan          | Açıklama |
|------:|------:|---------------|----------|
| 0     | 8     | `transfer_id` | Eşleşen `FILE_META` kimliği |
| 8     | 8     | `total_bytes` | Gönderilen toplam veri baytı (MUST `file_size`'a eşit) |
| 16    | 32    | `sha256`      | Gönderilen tüm baytların SHA-256 özeti (artımlı hesaplanır) |

Toplam: 48 bayt.

Alıcı: tüm parçaların alındığını ve `total_bytes == file_size` olduğunu
kontrol eder, kendi artımlı SHA-256'sını karşılaştırır. Eşleşirse
`.ldpart` dosyasını kalıcı ada taşır ve `ACK` gönderir; eşleşmezse
`.ldpart`'ı siler ve `ERROR HASH_MISMATCH` gönderir.

### 4.5 `ACK` (0x10)

| Ofset | Boyut | Alan          | Açıklama |
|------:|------:|---------------|----------|
| 0     | 8     | `transfer_id` | İlgili aktarım (aktarım dışı ise 0) |
| 8     | 1     | `acked_type`  | Onaylanan paketin tipi (`FILE_META` veya `FILE_END`) |
| 9     | 3     | `reserved`    | MUST 0 |
| 12    | 4     | `acked_seq`   | Onaylanan paketin başlıktaki `seq` değeri |

Toplam: 16 bayt.

### 4.6 `ERROR` (0x11)

| Ofset | Boyut | Alan          | Açıklama |
|------:|------:|---------------|----------|
| 0     | 8     | `transfer_id` | İlgili aktarım (aktarım dışı ise 0) |
| 8     | 1     | `ref_type`    | Hataya yol açan paketin tipi (bilinmiyorsa 0) |
| 9     | 1     | `reserved`    | MUST 0 |
| 10    | 2     | `code`        | Hata kodu (aşağıda) |
| 12    | 2     | `msg_len`     | `0..LD_MAX_ERROR_MSG` |
| 14    | n     | `msg`         | İnsan tarafından okunabilir açıklama, UTF-8 (isteğe bağlı) |

Toplam: `14 + msg_len` bayt.

| Kod | Ad              | Anlamı |
|----:|-----------------|--------|
| 1   | `REJECTED`      | Kullanıcı/politika aktarımı reddetti |
| 2   | `NO_SPACE`      | Hedefte yeterli disk alanı yok |
| 3   | `HASH_MISMATCH` | `FILE_END` SHA-256'sı alınan veriyle uyuşmuyor |
| 4   | `BAD_NAME`      | Dosya adı güvenlik kurallarını ihlal ediyor |
| 5   | `IO_ERROR`      | Okuma/yazma hatası |
| 6   | `PROTOCOL`      | Beklenmeyen/bozuk paket, sıra dışı parça vb. |
| 7   | `TOO_LARGE`     | Boyut sınırı aşıldı |
| 8   | `BUSY`          | Alıcı şu an yeni aktarım kabul edemiyor |
| 9   | `CANCELLED`     | Taraflardan biri aktarımı iptal etti |

`ERROR` alındığında ilgili aktarım her iki tarafta sonlanır; alıcı
`.ldpart` dosyasını siler. Bağlantı açık kalabilir (v1 göndericisi
yine de bağlantıyı kapatır).

### 4.7 `CLIPBOARD` (0x04)

| Ofset | Boyut | Alan        | Açıklama |
|------:|------:|-------------|----------|
| 0     | 8     | `clip_id`   | Kaynak cihazda monoton artan sayaç |
| 8     | 16    | `origin_id` | İçeriği ilk kopyalayan cihazın `device_id`'si |
| 24    | 1     | `format`    | `1`=TEXT_UTF8, `2`=IMAGE_PNG (ayrılmış), `3`=HTML_UTF8 (ayrılmış) |
| 25    | 3     | `reserved`  | MUST 0 |
| 28    | 32    | `sha256`    | `data`'nın SHA-256 özeti |
| 60    | k     | `data`      | `k = payload_len − 60` |

**Yankı döngüsü önleme (kritik):** A cihazı B'ye pano gönderir → B kendi
panosuna yazar → B'nin pano izleyicisi "değişiklik" görür → A'ya geri
gönderir → sonsuz döngü. Önlem:
1. `origin_id == kendi device_id` olan paket yok sayılır.
2. Alıcı panoya yazmadan önce `sha256`'yı `last_applied_hash` olarak saklar;
   yerel izleyici aynı özete sahip bir değişiklik bildirirse yayınlamaz.
3. Aynı `(origin_id, clip_id)` ikinci kez gelirse yok sayılır.

**Metin normalizasyonu:** Hatta satır sonları `LF` (`\n`) olarak taşınır;
Windows tarafı okurken `CRLF→LF`, yazarken `LF→CRLF` dönüşümü yapar.
`data` geçerli UTF-8 olmalıdır (alıcı doğrular).

**Taşıma (v1):** Pano paketleri dosya aktarımıyla aynı TCP portuna, kısa
ömürlü bir bağlantıyla gider:

```
 Gönderen                                   Alıcı
     |--- DISCOVERY(ANNOUNCE) ------------->  |
     |  <------------- DISCOVERY(ANNOUNCE) ---|   el sıkışma
     |--- CLIPBOARD (seq=k) ---------------->  |   dedup + SHA-256 + UTF-8 doğrulama
     |  <---------- ACK(CLIPBOARD, k) -------|   transfer_id = clip_id
     |        veya ERROR REJECTED / TOO_LARGE / HASH_MISMATCH / PROTOCOL
```

- Yalnız DISCOVERY'de `caps & CLIP_TEXT` bildiren eşlere gönderilir.
- `ERROR` bağlantıyı bozmaz; aynı bağlantıda başka paket gönderilebilir.
- Yinelenen, kendi kaynaklı veya zaten güncel içerik **ACK** alır (zararsız).
- **Uygulama politikası:** metin en çok **1 MiB** (`LD_CLIP_MAX_BYTES`).
  Daha büyüğü gönderilmez; gelirse `ERROR TOO_LARGE`. Boş ya da son
  senkronize içerikle aynı (SHA-256) metin gönderilmez. Yerel yayınlar
  arasında en az 150 ms bulunur (pano yöneticisi çalkantısına karşı).
- Başlangıçta panoda bulunan içerik yayınlanmaz; yalnız **değişiklikler**.
- Bilinen sınır: iki cihazda aynı anda farklı metin kopyalanırsa içerikler
  yer değiştirebilir (son yazan kazanır); döngü oluşmaz (bkz. testler).

---

## 5. Dosya aktarım akışı

```
 Gönderen (S)                                   Alıcı (R)
     |  TCP connect                                 |
     |--- DISCOVERY(ANNOUNCE) ------------------->  |
     |  <------------------- DISCOVERY(ANNOUNCE) ---|   el sıkışma
     |--- FILE_META (seq=k) ---------------------> |   ad/boyut doğrulama,
     |                                              |   .ldpart açılır
     |  <------------- ACK(FILE_META, k)  ---------|   (veya ERROR REJECTED /
     |                                              |    NO_SPACE / BAD_NAME → son)
     |--- FILE_CHUNK #0 -------------------------> |   SHA-256 artımlı güncellenir
     |--- FILE_CHUNK #1 -------------------------> |
     |          ...  (her chunk okunurken          |
     |                gönderen de SHA-256 günceller)|
     |--- FILE_CHUNK #n-1 -----------------------> |
     |--- FILE_END (seq=m, sha256) --------------> |   hash karşılaştırılır
     |  <------------- ACK(FILE_END, m) ----------|   .ldpart → kalıcı ad
     |                                              |   (veya ERROR HASH_MISMATCH)
     |  close                                       |
```

- Parçalar akış hâlinde, ACK beklemeden gönderilir (TCP akış kontrolü
  yeterlidir; parça başına ACK gecikmeyi öldürür).
- Alıcı aktarım sırasında bir hata yaşarsa (ör. disk doldu) **istediği
  anda** `ERROR` gönderebilir. Gönderen her parçadan önce soketi 0 zaman
  aşımlı `poll` ile kontrol eder; gelen `ERROR`'u görünce gönderimi keser.
- Gönderen `ACK(FILE_META)` için en fazla **120 sn** (alıcıdaki kullanıcının
  onay vermesi için), son `ACK(FILE_END)` için en fazla **30 sn** bekler
  (alıcının fsync süresi dahil). Diğer tüm okuma/yazma beklemeleri 30 sn'lik
  boşta kalma (idle) zaman aşımına tabidir.
- Alıcı bağlantıları **eşzamanlı** işler: sabit boyutlu bir işçi havuzu
  (varsayılan 4, `--workers N`) ve sınırlı bir iş kuyruğu. Havuz ve kuyruk
  doluysa yeni bağlantılar işletim sisteminin kabul kuyruğunda bekler.
  Kullanıcı onayları tek bir arayüz iş parçacığında sırayla sorulur (110 sn,
  gönderenin 120 sn'lik beklemesinin altında).
- Alıcı kapanırken (Ctrl+C) yarım aktarımlara `ERROR CANCELLED` gönderir,
  `.ldpart` dosyalarını siler ve keşifte `BYE` yayınlar.
- Bellek kullanımı her iki tarafta sabittir: bir chunk tamponu + bir
  paket tamponu; dosya boyutundan bağımsızdır.

---

## 6. Örnek paket (test vektörü)

`DISCOVERY / ANNOUNCE`, caps = FILE|CLIP_TEXT, tcp_port = 47801,
device_id = `00 01 … 0F`, name = `"pc"`, seq = 0:

```
Başlık (24 bayt):
4C 44 43 53   magic "LDCS"
01            version 1
01            type DISCOVERY
00 00         flags
00 00 00 00   seq 0
00 00 00 17   payload_len 23
B4 8E 2E 92   payload_crc
AD 13 F8 5D   header_crc  (bayt 0..19 üzerinden)

Payload (23 bayt):
01            kind ANNOUNCE
03            caps FILE|CLIP_TEXT
BA B9         tcp_port 47801
00 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F   device_id
02            name_len
70 63         "pc"
```

Bu vektör `tests/` altında birim testi olarak kullanılır.

---

## 7. Alıcı ayrıştırma algoritması

```
loop:
    read_exact(sock, hdr, 24)              # kısmi okuma döngüsüyle
    if hdr.magic != "LDCS"           -> PROTO_ERR_MAGIC     (bağlantıyı kapat)
    if crc32(hdr[0..19]) != hdr_crc  -> PROTO_ERR_HDR_CRC   (bağlantıyı kapat)
    if hdr.version != 1              -> PROTO_ERR_VERSION   (bağlantıyı kapat)
    if hdr.payload_len > LD_MAX_PAYLOAD -> PROTO_ERR_TOO_BIG (bağlantıyı kapat)
    read_exact(sock, buf, payload_len)     # buf: önceden ayrılmış, yeniden kullanılır
    if crc32(buf) != hdr.payload_crc -> PROTO_ERR_CRC       (ERROR PROTOCOL, kapat)
    dispatch(hdr.type, buf)                # tipe özel uzunluk/alan doğrulaması
```

TCP bir bayt akışıdır; başlık doğrulaması başarısız olursa akış içinde
güvenilir yeniden senkronizasyon mümkün değildir, bu yüzden bağlantı
kapatılır ve gerekirse yeniden kurulur.

**Performans notları:**
- Alıcı tamponu bağlantı başına bir kez ayrılır (gerektiğinde büyür,
  `LD_MAX_PAYLOAD` ile sınırlı); paket başına `malloc` yapılmaz.
- Gönderimde başlık + payload tek çağrıda yollanır (`writev` / `WSASend`
  scatter-gather) — fazladan kopya ve küçük paket gecikmesi olmaz.
- `TCP_NODELAY` yalnız pano bağlantısında; dosya aktarımında Nagle açık
  kalabilir. Soket tamponları (`SO_SNDBUF`/`SO_RCVBUF`) ≥ 1 MiB önerilir.
- SHA-256 ve CRC32 veri okunurken/yazılırken akış hâlinde güncellenir;
  dosya hiçbir tarafta ikinci kez okunmaz.

---

## 8. Sürümleme ve uyumluluk

- `version` alanı yalnız **uyumsuz** değişikliklerde artırılır.
- Yeni paket tipleri ve ayrılmış bayrak bitleri uyumlu genişlemedir.
- Payload sonuna yeni alan eklemek uyumlu olabilir: alıcılar beklenen
  minimum uzunluğu kontrol eder, fazlasını yok sayar (`name` gibi değişken
  alanların uzunluğu açıkça kodlandığı için güvenlidir).

---

## 9. Güvenlik (v1 kapsamı ve sınırları)

v1 **şifresiz ve kimlik doğrulamasızdır**; yalnızca güvenilen ev/ofis
ağları için tasarlanmıştır. Buna rağmen alıcı tarafta şu savunmalar
ZORUNLUDUR:

- Tüm uzunluk alanlarının üst sınır kontrolü (bellek tüketme DoS'u).
- Yol geçişi (path traversal) korumasıyla dosya adı temizleme (§4.2).
- Gelen dosyalar yalnız yapılandırılmış indirme klasörüne yazılır.
- Kullanıcı onayı olmadan dosya kabul edilmez (yapılandırılabilir).
- Panoya yalnız eşleştirilmiş/izin verilmiş `device_id`'lerden yazılır.

---

## 10. v1 kararları (onaylandı)

| # | Konu | Karar |
|---|------|-------|
| 1 | Dosya SHA-256'sının yeri | `FILE_META`'dan çıkarıldı; artımlı hesaplanıp `FILE_END (0x05)` ile gönderilir → tek geçiş, sıfır başlangıç gecikmesi. |
| 2 | Onay/hata bildirimi | `ACK (0x10)` ve `ERROR (0x11)` v1'e eklendi; akış §5'te. |
| 3 | Keşif | Yalnız IPv4 multicast `239.255.42.99:47800`. |

## 11. Future Work (v2)

- **IPv6 keşif ve aktarım:** link-local multicast (`ff02::…`), `AF_INET6`
  soketleri, kapsam kimliği (scope id) yönetimi. v1'de kapsam dışı.
- **Şifreleme ve eşleştirme:** PIN/QR ile eşleştirme + Noise_XX veya
  TLS 1.3 PSK; `ENCRYPTED` bayrağı bu amaçla ayrıldı.
- **Kaldığı yerden devam:** `chunk_index` + `.ldpart` üzerinden.
- **Paralel aktarım:** birden fazla TCP bağlantısında sıra dışı parçalar.
- **Sıkıştırma:** `COMPRESSED` bayrağı ile parça bazında LZ4/zstd.
- **Dizin aktarımı:** çok bileşenli göreli yollar.
