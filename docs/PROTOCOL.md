# LocalDrop & ClipSync — İkili Ağ Protokolü (LDCS v1)

| Alan            | Değer                                  |
|-----------------|----------------------------------------|
| Protokol adı    | LDCS (LocalDrop ClipSync)              |
| Sürüm           | 1 (taslak)                             |
| Bayt sırası     | **Big-endian** (ağ bayt sırası)        |
| Keşif           | UDP, port **47800** (broadcast)        |
| Veri aktarımı   | TCP, port **47801** (varsayılan)       |
| Metin kodlaması | UTF-8, NUL sonlandırıcı **yok**        |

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
5. **Tek protokol, iki taşıma.** Aynı başlık biçimi hem UDP keşfinde hem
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
| 8     | 4     | `seq`         | Bağlantı başına 0'dan başlayıp 1 artan sayaç (UDP'de gönderici başına). Tekrar/kayıp tespiti ve hata ayıklama için. 2³²'de sarar (wrap). |
| 12    | 4     | `payload_len` | Başlıktan sonraki bayt sayısı. `0 ≤ payload_len ≤ LD_MAX_PAYLOAD`. |
| 16    | 4     | `payload_crc` | Payload'un CRC32'si. `payload_len == 0` ise `0x00000000`. |
| 20    | 4     | `header_crc`  | Bayt 0–19'un CRC32'si. Uzunluk alanını korur; bozuk bir `payload_len` yüzünden dev bellek ayırmayı engeller. |

### 2.1 Flags

| Bit | Ad              | Anlamı |
|----:|-----------------|--------|
| 0   | `LAST_CHUNK`    | Yalnız `FILE_CHUNK`: aktarımın son parçası. |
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
  slicing-by-8 veya donanım (SSE4.2 `crc32` komutu **CRC-32C** içindir,
  bu yüzden kullanılamaz; PCLMULQDQ tabanlı katlama kullanılabilir).

### 2.3 Neden hem CRC32 hem SHA-256?

| Mekanizma | Kapsam | Amaç | Maliyet |
|-----------|--------|------|---------|
| `header_crc` | Her paket başlığı | Bozuk uzunluk/tip alanlarını ayrıştırmadan önce yakalamak | ~0 |
| `payload_crc` | Her paket payload'u | Taşıma/çerçeveleme/bellek hatalarını parça düzeyinde yakalamak (TCP'nin 16 bit sağlama toplamı zayıftır) | Çok düşük |
| `sha256` (FILE_META) | Tüm dosya | Uçtan uca bütünlük: disk yazma hatası, parça karışması, eksik parça | Orta (tek geçiş) |
| `sha256` (CLIPBOARD) | Pano içeriği | Bütünlük + **yankı (echo) döngüsünü önleme** için içerik kimliği | Düşük |

> ⚠️ CRC32 ve SHA-256 burada **kimlik doğrulama sağlamaz**: ağdaki bir
> saldırgan veriyi değiştirip özetleri yeniden hesaplayabilir. Güvenlik için
> bkz. §8.

---

## 3. Paket tipleri

| Kod    | Ad           | Taşıma | Yön            |
|-------:|--------------|--------|----------------|
| `0x01` | `DISCOVERY`  | UDP + TCP | Her iki yön |
| `0x02` | `FILE_META`  | TCP    | Gönderen → alıcı |
| `0x03` | `FILE_CHUNK` | TCP    | Gönderen → alıcı |
| `0x04` | `CLIPBOARD`  | TCP    | Her iki yön |
| `0x05`–`0x7F` | ayrılmış | — | Gelecek protokol mesajları |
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
| `LD_CHUNK_DEFAULT`    | 1 MiB      | Hız/bellek dengesi; ayarlanabilir. |
| `LD_CHUNK_MAX`        | 4 MiB      | |
| `LD_MAX_NAME`         | 1024 bayt  | Dosya yolu (UTF-8). |
| `LD_MAX_DEVICE_NAME`  | 63 bayt    | |
| `LD_MAX_CLIPBOARD`    | 8 MiB − 60 | `LD_MAX_PAYLOAD` − CLIPBOARD sabit alanları. |

---

## 4. Payload biçimleri

### 4.1 `DISCOVERY` (0x01)

| Ofset | Boyut | Alan        | Açıklama |
|------:|------:|-------------|----------|
| 0     | 1     | `kind`      | `1`=ANNOUNCE, `2`=QUERY, `3`=REPLY, `4`=BYE |
| 1     | 1     | `caps`      | Yetenekler: bit0 FILE, bit1 CLIP_TEXT, bit2 CLIP_IMAGE |
| 2     | 2     | `tcp_port`  | Bu cihazın dinlediği TCP portu |
| 4     | 16    | `device_id` | Kurulumda rastgele üretilip saklanan 128 bit kimlik (UUIDv4) |
| 20    | 1     | `name_len`  | `0..63` |
| 21    | n     | `name`      | Cihaz adı, UTF-8 |

Toplam: `21 + name_len` bayt.

**Davranış:**
- Başlangıçta 1 adet `QUERY`, ardından her **5 sn**'de bir `ANNOUNCE`
  broadcast edilir (`255.255.255.255` + her arayüzün yönlendirilmiş
  broadcast adresi, örn. `192.168.1.255`).
- `QUERY` alan her eş, sorgulayana **unicast** `REPLY` döner.
- **15 sn** boyunca duyulmayan eş listeden düşer. Kapanışta `BYE` gönderilir.
- Kendi `device_id`'sine sahip paketler yok sayılır (broadcast geri dönüşü).
- UDP'nin kaynak IP'si + `tcp_port` → eşin TCP uç noktası.
- **TCP el sıkışması:** TCP bağlantısı kurulunca her iki taraf ilk paket
  olarak `DISCOVERY(kind=ANNOUNCE)` gönderir. Böylece ayrı bir HELLO tipine
  gerek kalmadan sürüm ve kimlik doğrulanır. İlk paketi `DISCOVERY` olmayan
  bağlantı kapatılır.

### 4.2 `FILE_META` (0x02)

Bir dosya aktarımını başlatır.

| Ofset | Boyut | Alan          | Açıklama |
|------:|------:|---------------|----------|
| 0     | 8     | `transfer_id` | Gönderen tarafından rastgele üretilen 64 bit kimlik |
| 8     | 8     | `file_size`   | Bayt cinsinden toplam boyut |
| 16    | 4     | `chunk_size`  | `LD_CHUNK_MIN..LD_CHUNK_MAX` |
| 20    | 4     | `chunk_count` | `⌈file_size / chunk_size⌉` (boş dosyada 0) — alıcı yeniden hesaplayıp karşılaştırır |
| 24    | 8     | `mtime`       | Son değiştirme zamanı, Unix epoch saniye (signed) |
| 32    | 32    | `sha256`      | Tüm dosya içeriğinin SHA-256 özeti |
| 64    | 2     | `name_len`    | `1..LD_MAX_NAME` |
| 66    | n     | `name`        | Göreli yol, UTF-8, ayırıcı `/` |

Toplam: `66 + name_len` bayt.

**Dosya adı güvenliği (alıcı MUST uygular):**
- Mutlak yol (`/…`, `C:\…`, `\\…`) → ret.
- Herhangi bir bileşen `..` veya `.` ise → ret.
- `\`, NUL, kontrol karakterleri, Windows'ta `<>:"|?*` → ret ya da `_` ile değiştirme.
- Windows ayrılmış adları (`CON`, `NUL`, `COM1`…) → yeniden adlandırma.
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
- Son parçada `LAST_CHUNK` bayrağı MUST set edilir.
- v1'de parçalar tek bir TCP akışında **sıralı** gönderilir; alıcı
  sıra dışı `chunk_index` görürse aktarımı iptal eder. (Ofset alanı, ileride
  çoklu bağlantılı paralel aktarım ve kaldığı yerden devam için tasarlandı.)
- `LAST_CHUNK` alındığında alıcı biriktirdiği SHA-256'yı `FILE_META.sha256`
  ile karşılaştırır; uyuşmazsa `.ldpart` silinir.

### 4.4 `CLIPBOARD` (0x04)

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

---

## 5. Örnek paket (test vektörü)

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

Bu vektör `tests/` altında birim testi olarak kullanılacaktır.

---

## 6. Alıcı ayrıştırma algoritması

```
loop:
    read_exact(sock, hdr, 24)              # kısmi okuma döngüsüyle
    if hdr.magic != "LDCS"           -> PROTO_ERR_MAGIC     (bağlantıyı kapat)
    if crc32(hdr[0..19]) != hdr_crc  -> PROTO_ERR_HDR_CRC   (bağlantıyı kapat)
    if hdr.version != 1              -> PROTO_ERR_VERSION   (bağlantıyı kapat)
    if hdr.payload_len > LD_MAX_PAYLOAD -> PROTO_ERR_TOO_BIG (bağlantıyı kapat)
    read_exact(sock, buf, payload_len)     # buf: önceden ayrılmış, yeniden kullanılır
    if crc32(buf) != hdr.payload_crc -> PROTO_ERR_CRC       (aktarımı iptal et)
    dispatch(hdr.type, buf)                # tipe özel uzunluk/alan doğrulaması
```

TCP bir bayt akışıdır; başlık doğrulaması başarısız olursa akış içinde
güvenilir yeniden senkronizasyon mümkün değildir, bu yüzden bağlantı
kapatılır ve gerekirse yeniden kurulur.

**Performans notları:**
- Alıcı tamponu bağlantı başına bir kez `LD_MAX_PAYLOAD` boyutunda (veya
  ihtiyaç kadar büyüyen) ayrılır; paket başına `malloc` yapılmaz.
- Gönderimde başlık + payload tek çağrıda yollanır (`writev` / `WSASend`
  scatter-gather) — fazladan kopya ve küçük paket gecikmesi olmaz.
- `TCP_NODELAY` yalnız pano bağlantısında; dosya aktarımında Nagle açık
  kalabilir. Soket tamponları (`SO_SNDBUF`/`SO_RCVBUF`) ≥ 1 MiB önerilir.
- SHA-256 ve CRC32 veri okunurken akış hâlinde (streaming) güncellenir;
  dosya ikinci kez okunmaz (alıcıda).

---

## 7. Sürümleme ve uyumluluk

- `version` alanı yalnız **uyumsuz** değişikliklerde artırılır.
- Yeni paket tipleri ve ayrılmış bayrak bitleri uyumlu genişlemedir.
- Payload sonuna yeni alan eklemek uyumlu olabilir: alıcılar beklenen
  minimum uzunluğu kontrol eder, fazlasını yok sayar (`name` gibi değişken
  alanların uzunluğu açıkça kodlandığı için güvenlidir).

---

## 8. Güvenlik (v1 kapsamı ve sınırları)

v1 **şifresiz ve kimlik doğrulamasızdır**; yalnızca güvenilen ev/ofis
ağları için tasarlanmıştır. Buna rağmen alıcı tarafta şu savunmalar
ZORUNLUDUR:

- Tüm uzunluk alanlarının üst sınır kontrolü (bellek tüketme DoS'u).
- Yol geçişi (path traversal) korumasıyla dosya adı temizleme (§4.2).
- Gelen dosyalar yalnız yapılandırılmış indirme klasörüne yazılır.
- Kullanıcı onayı olmadan dosya kabul edilmez (yapılandırılabilir).
- Panoya yalnız eşleştirilmiş/izin verilmiş `device_id`'lerden yazılır.

**v2 için önerilen yol:** PIN/QR ile eşleştirme + Noise_XX (ör. libsodium
tabanlı) veya TLS 1.3 PSK ile oturum şifrelemesi. `ENCRYPTED` bayrağı bu
amaçla ayrılmıştır.

---

## 9. Onayınıza sunulan açık sorular

1. **Dosya SHA-256'sının yeri:** Şu an `FILE_META` içinde; bu, göndericinin
   dosyayı göndermeden önce bir kez baştan sona okumasını gerektirir
   (çok büyük dosyalarda başlama gecikmesi). Alternatif: özeti son
   parçadan sonra ayrı bir `FILE_END (0x05)` paketiyle göndermek →
   tek geçiş, ama ek paket tipi.
2. **ACK / ERROR paketleri:** Alıcının "kabul/ret", "hash uyuşmadı" gibi
   durumları göndericiye bildirmesi için `0x10 ACK` ve `0x11 ERROR`
   tiplerini v1'e eklemeyi öneriyorum (aksi halde gönderici sonucu bilemez).
3. **Keşif yöntemi:** Yalnız IPv4 broadcast mı, yoksa ek olarak
   IPv4 multicast (`239.255.76.68`) / IPv6 da mı?
