# Yaka kartı ↔ example.com paneli sözleşmesi (2026-12-23)

Kart (Pulsar e-kağıt yaka kartı, `pulsar-epaper`) bilgilerini panelden çeker. Bu belge iki tarafın ortak sözleşmesidir; bir taraf
değişirse burası güncellenir.

## Genel

- Panel adresi: `https://example.com` (kartta NVS `kart/panel_url`, değiştirilebilir).
- Panelin genel kuralı: bütün `POST/PUT/PATCH/DELETE` isteklerinde `X-Requested-With: iot-panel` başlığı ZORUNLU.
  Kart da bu başlığı gönderir.
- Hatalar: `{ "error": { "code": "...", "message": "..." } }`.
- `device_key`: kartın Wi-Fi STA MAC adresi, küçük harf, ayraçsız 12 onaltılık (ör. `f85b1b8b6870`).
- Kart anahtarı (token): 32 rastgele bayt, 64 onaltılık. Panel yalnız SHA-256 özetini saklar; düz hâli karta yalnız bir
  kez (eşleme sonunda) verilir. Hiçbir insan anahtarı görmez, taşımaz ya da yazmaz.

## Fotoğraf biçimi

224 × 280 piksel, piksel başına 2 bit (0 siyah, 1 koyu gri, 2 açık gri, 3 beyaz), satır satır, bayt içinde soldan sağa
(en soldaki piksel en yüksek iki bit). Satır 56 bayt, toplam **15 680 bayt**. Dönüşüm (ortadan doldurarak kırp → gri →
Floyd-Steinberg 4 ton) `pulsar-epaper/src/sayfa.html` ve `tools/foto_hazirla.py` ile aynıdır.

## Profil alanları

`ad, sirket, unvan, tel, eposta, web, etkinlik, alt, yer, qr` — hepsi metin.
- Her biri en çok 128 karakter; `qr` en çok 256 karakter ve boş ya da `http://` / `https://` ile başlamalı.
- `qr` doluysa kartın QR'ı bu adresi açar; boşsa kart ad/şirket/unvan/tel/eposta/web'den vCard üretir.
- Eşlemede varsayılan profil: bütün alanlar boş.

## Eşleme (anahtar insana görünmeden)

1. Kartta anahtar yoksa (ya da kullanıcı yeniden eşleme isterse):
   `POST /api/badge/pair/start` gövde `{ "device_key": "f85b1b8b6870", "firmware": "pulsar-epaper 2026-12-23" }`
   → `200 { "code": "483920", "poll_secret": "<64 hex>", "expires_in": 600 }`.
   Kart `code`'u e-kağıtta gösterir. Aynı `device_key` için yeni istek eski bekleyen eşlemeyi geçersiz kılar.
   Aynı `device_key`'den 10 sn'de en çok bir istek (fazlası 429).
2. Panelde kullanıcı (kuruluşta düzenleyici ve üstü) "Kartı eşle" der:
   `POST /api/badges/pair` `{ "organization_id": "...", "code": "483920", "name": "Resepsiyon yaka kartı" }`
   → `201 { badge }`. Kod yoksa / süresi dolduysa 404 `kod_gecersiz`. `device_key` başka bir kuruluşun cihazıysa
   409 `baska_kurulusta`. Kullanıcı başına 15 dk'da 10 yanlış koddan sonra 429.
   Cihaz yoksa `devices`'a `kind = 'badge'` olarak eklenir; `badges` satırı açılır.
3. Kart 5 sn'de bir sorar: `POST /api/badge/pair/poll` `{ "device_key": "...", "poll_secret": "..." }`
   → `200 { "status": "bekliyor" }` ya da `200 { "status": "eslesti", "token": "<64 hex>" }` (anahtar yalnız bu
   cevapta; bekleyen eşleme silinir). Eşleme yoksa / süresi dolduysa 404; `poll_secret` yanlışsa 403.
   Yeniden eşlemede eski anahtar geçersiz olur.

## Kartın uçları (oturum yok, `Authorization: Bearer <token>`)

| | |
|---|---|
| `GET /api/badge/profile?since=<sürüm>` | `200 { "changed": false, "version": 7, "shared": false }` ya da `200 { "changed": true, "version": 7, "shared": false, "profile": {...}, "photo": true }`. `shared` (2026-12-25) her cevapta gelir: kart ortak kart mı. `since` yoksa her zaman `changed: true`. Anahtar geçersizse 401. `devices.last_seen_at` ve `badges.last_fetch_at` güncellenir |
| `GET /api/badge/photo` | `200 application/octet-stream`, tam 15 680 bayt. Fotoğraf yoksa 404 |
| `POST /api/badge/shown` | `{ "version": 7 }` → 204. Kartın ekranında görünen sürüm (`shown_version`, `shown_at`) |
| `GET /api/badge/wearers?since=<etag>` | Ortak kart (2026-12-25). `{ shared, changed: false, etag }` ya da `{ shared, changed: true, etag, wearers: [ { id, ble, version, profile, photo } ] }`. Yalnız kartın kuruluşundaki, Bluetooth adresi bilinen saatler (en çok 64). `ble`: 12 onaltılık adres ya da 6 onaltılık son 3 bayt (saatin `nar-xxxxxx` kimliğinden: Wi-Fi MAC + 2). `etag` 16 onaltılık; liste boşsa `0000000000000000` |
| `GET /api/badge/wearers/:watchId/photo` | Saat sahibinin fotoğrafı, tam 15 680 bayt. Yoksa 404 |
| `POST /api/badge/wearer` | `{ "watch_id": "<uuid>" }` ya da `{ "watch_id": null }` → 204. Kartı şu an takan (saatin sahibi). Kart ortak değilse ve `watch_id` doluysa 400, saat başka kuruluşunsa 404 |
| `POST /api/badge/steps` | Adım (göç 013). `{ "boot": "<8-16 küçük onaltılık>", "count": <tamsayı> }` → 200 `{ today, day }`. `count`: kartın bu açılıştan beri saydığı adım (32 bit; sensörün 16 bitlik sayacı kartta genişletilir), `boot`: kartın her açılışta rastgele ürettiği kimlik. Panel farkı bugünün (İstanbul günü, gece yarısı sıfırlanır) toplamına ekler; yeni `boot` ya da geri giden sayaçta `count`un kendisini ekler, 100 000'den büyük farkı eklemez. Kart her eşitlemede gönderir; `today` kart yeniden çizilince pilin altında "Bugün N adım" olarak görünür (ortak kartta başkasının bilgisi görünürken yazılmaz) |

## Panelin uçları (oturum gerekir)

| | |
|---|---|
| `GET /api/badges?organization_id=` | İzleyici ve üstü. `{ "badges": [ { device_id, device_key, name, profile, version, has_photo, shown_version, shown_at, last_fetch_at, updated_at } ] }` |
| `POST /api/badges/pair` | Yukarıda |
| `PUT /api/badges/:deviceId` | Düzenleyici. `{ "profile": {...} }` (verilen alanlar değişir) → sürüm +1, `{ badge }` |
| `PUT /api/badges/:deviceId/photo` | Düzenleyici. Ham gövde `application/octet-stream`, tam 15 680 bayt → sürüm +1 |
| `DELETE /api/badges/:deviceId/photo` | Düzenleyici. Fotoğrafı kaldırır → sürüm +1 |
| `GET /api/badges/:deviceId/photo` | İzleyici ve üstü. Ham 15 680 bayt (panelde önizleme) |
| `DELETE /api/badges/:deviceId` | Kuruluş yöneticisi. Kartı ve cihaz kaydını siler; kartın anahtarı geçersiz olur |
| `PUT /api/badges/:deviceId` `{ "shared": true }` | Düzenleyici. Ortak kart aç/kapat (sürüm değişmez). Kapatınca takan bilgisi silinir. Listede `shared`, `wearer: { device_id, name, device_key, ad }`, `wearer_at` gelir |
| `GET /api/badges?organization_id=` (adım) | Her kartta ayrıca `steps_today` (bugünkü adım) ve `steps_at` (son adım bildirimi; hiç yoksa `null`). Sayfada ad altında "Bugün: N adım" |
| `GET /api/badges/wearers?organization_id=` | İzleyici ve üstü. Kuruluşun saatleri ve kartta görünecek bilgileri: `{ watches: [...], limit: 64 }` |
| `PUT /api/badges/wearers/:watchId` | Düzenleyici. `{ profile?, ble_addr? }`; değişince saatin sürümü +1 |
| `GET/PUT/DELETE /api/badges/wearers/:watchId/photo` | Saat sahibinin fotoğrafı (kartın fotoğrafıyla aynı biçim) |
| `DELETE /api/badges/wearers/:watchId` | Düzenleyici. Saatin kart bilgilerini siler; bu saati takan kartlarda takan bilgisi de silinir |

## Kartın davranışı

- Eşleşmiş kart: BOOT tuşuna kısa basınca ve 30 dk'da bir (derin uykudan zamanlayıcıyla) uyanır, kayıtlı Wi-Fi'ye
  bağlanır, `GET /api/badge/profile?since=<ekrandaki sürüm>` sorar. `changed` ise profili ve fotoğrafı alır, NVS'e ve
  `foto` bölümüne yazar, ekranı yeniler, `POST /api/badge/shown`. Sonra Wi-Fi kapanır, kart uyur.
- İnternet yoksa (giriş sayfası, ağ yok) ekrana dokunmaz, bir sonraki uyanışta yeniden dener.
- Eşleşmiş kartta yerel kurulum sayfası da çalışır; panelde sürüm değişince paneldeki bilgiler yerelin üstüne yazılır.
- USB gücündeyken panele 30 sn'de bir, pilde 30 dk'da bir bakılır.

## Ortak kart (2026-12-25)

- Panelde "Ortak kart" açılınca kart, her eşitlemede saat listesini (`/api/badge/wearers?since=<etag>`) alır ve
  `saatler` flash bölümünde saklar (64 yuva × 20 KB). Kişi değişimi için internet gerekmez.
- Kart saatlerin Bluetooth yayınını ("NarRTOS Watch") yalnız dinler: yayın yapmaz, bağlanmaz. Saatin yazılımında
  değişiklik yok. Saat bir telefona bağlıyken yayın yapmaz; o saat görülmez.
- Tarama: BOOT kısa basış (önce tarama, sonra panel eşitlemesi) ve 5 dk'da bir. 1 sn'lik dilimler; aynı saat üst üste
  3 dilim en güçlü, eşiğin (varsayılan -70 dBm, tahmin) üstünde ve ikinciden en az 5 dB önde olursa kişi değişir.
  Hiç saat görülmezse ekrandaki kişi kalır.
- Saat sahibinin boş bıraktığı üst bant alanları (etkinlik, alt başlık, yer) kartın kendi bilgisinden gelir.
- Kişi değişince bir sonraki eşitlemede `POST /api/badge/wearer` gönderilir; panelde "Takan: …" görünür.
- Konsol: `takan durum | liste | tara [ms] | esik <dBm> | birak`.
