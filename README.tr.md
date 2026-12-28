# epaper-badge

[English](README.md) | **Türkçe**

<p align="center">
  <img src="docs/badge.jpg" alt="HASAT 2026, Teknopark İstanbul'da e-kağıt yaka kartı" width="360">
</p>

ESP32-S3 SiP kartı (NAR-ESP32S3-DK) ve Good Display GDEY0397T81P paneli (3,97", 800×480, SSD1677,
4 gri tonu) üzerine kurulu bir e-kağıt yaka kartının yazılımı.

Yaka kartı bir kişi kartı gösterir (etkinlik bandı, fotoğraf, ad, şirket, unvan ve vCard QR kodu),
içeriğini Wi-Fi üzerinden bir web panelinden çeker, karttaki hareket sensörüyle günlük adımları sayar
ve bir düşmeden sonra tam ekran **FALL DETECTED** (düşme algılandı) mesajı gösterir.

> **Kullanmadan önce:** bu depodaki sunucu adresi bir yer tutucudur (`https://example.com`).
> Yaka kartı, siz onu kendi panelinize yönlendirene kadar eşitleme yapamaz. Bkz. [Sunucu bağlantısı](#sunucu-bağlantısı).

> ⚠️ **Mühendislik örneği.** Burada anlatılan donanım mühendislik örneği (engineering sample) aşamasındadır.
> Seri üretimde yeni bir donanım sürümü kullanılacak; pin atamaları ve güç ayarları değişebilir.

## Nereden alınır

Corezzle kartları ve kitleri **[Corezzle Shop](https://shop.corezzle.com)** üzerinden satın alınabilir.

## Özellikler

- 4 gri tonlu, fotoğraflı (224×280) dikey 480×800 kişi kartı.
- Yaka kartının kendi Wi-Fi erişim noktası üzerinden kurulum: ekrandaki QR kodunu telefonla okutun,
  formu doldurun, yaka kartı kendini yeniden çizer.
- HTTPS üzerinden panel eşitlemesi: 6 haneli kodla eşleştirme, profil ve fotoğraf indirme, durum raporları.
- Ortak yaka kartı kipi: yaka kartı yakındaki saatlerin Bluetooth yayınlarını dinler ve onu takan
  kişinin kartını gösterir (yalnız dinler; hiçbir zaman bağlanmaz ya da yayın yapmaz).
- ICM-42670-P adım sayarından günlük adım sayısı; panele gönderilir ve pil seviyesinin altında gösterilir.
- Düşme gösterimi: sensörden serbest düşüş olayı, ardından 2 saniyelik hareketsizlik denetimi; böylece
  yaka kartını elle sallamak bunu tetiklemez. Mesaj 8 saniye sonra ya da kısa bir tuş basışıyla kalkar.
- AXP2101 güç çipinden pil seviyesi; son etkinlikten 60 sn sonra hafif uyku.

## Donanım

| Parça | Notlar |
|---|---|
| Kart | ESP32-S3 SiP, 32 MB flash, AXP2101 PMIC, ICM-42670-P IMU (I2C 0x68) |
| Panel | DESPI-C02 adaptörü üzerinden Good Display GDEY0397T81P (RESE anahtarı 0,47 Ω konumunda) |

Bağlantı (DESPI-C02 → kart):

| DESPI-C02 | GPIO |
|---|---|
| 3.3V | 3V3 |
| GND | GND |
| SDI | GPIO4 |
| SCK | GPIO5 |
| CS | GPIO6 |
| D/C | GPIO7 |
| RES | GPIO43 |
| BUSY | GPIO44 |

Pinler `platformio.ini` içinde (`build_flags`) ayarlanır. Kart beslenirken panel kablosunu takıp
çıkarmayın.

Diğer pinler:

| GPIO | Bağlı olduğu yer |
|---|---|
| 0 | BOOT tuşu, düşük seviyede etkin (yaka kartını uykudan da uyandırır) |
| 14 / 15 | I2C SCL / SDA: PMIC (`0x34`) ve ICM-42670-P hareket sensörü (`0x68`) |
| 19 / 20 | USB D− / D+ (konsol ve yükleme) |
| 21 | Hareket sensörü INT1 |
| 33–37 | Octal PSRAM kullanır; boşta değil |

Güç tuşu bir GPIO'ya değil PMIC'e (PWRON) bağlıdır; yazılım onu I2C üzerinden okur.

### Güç (PMIC)

Kartta I2C üzerinde (adres `0x34`, SDA GPIO15, SCL GPIO14) **X-Powers AXP2101** güç yönetim çipi var.
Mühendislik örneklerinde çipin lineer şarjlı sürümü (Chip ID `0x47`) bulunur: LDO çıkışları kapalı başlar
ve kayıtları güç kesilince silinir; bu yüzden yazılım ihtiyaç duyduğu ayarları her açılışta yeniden yazar.

| Çıkış | Beslediği | Bu yazılımın ayarı |
|---|---|---|
| DCDC1 | VCC3V3: ESP32-S3, flash ve PSRAM | PMIC'in açılış hâli |
| ALDO1 | A3V3: dokunmatik denetleyici, RTC ve I2C pull-up dirençleri | PMIC'in açılış hâli |
| ALDO2 | Kart pinine çıkar (saatte ekran beslemesi) | PMIC'in açılış hâli |
| ALDO3 | Titreşim motoru | PMIC'in açılış hâli |
| ALDO4 | Hareket sensörünün I/O beslemesi (VDDIO) | 3,3 V, hareket sensörü için |
| DCDC2, DCDC3, DCDC4, BLDO1, BLDO2, DLDO1, DLDO2 | Bağlı değil | — |
| DCDC5 | Kullanılmaz: çıkışı VSYS düğümüne bağlı, kapalı kalmalı | — |

Diğer ayarlar (`src/pmic.c`):

- Pil gerilimi ölçümü, pil algılama ve yakıt göstergesi (pil yüzdesi) açılır. Şarj ayarları değiştirilmez.
- PMIC'in kendi uzun basışla kapatma özelliği (REG `0x22` bit 1) kapatılır; bunun yerine güç tuşu 10 saniye
  basılı tutulunca yaka kartı yazılımdan kapanır.
- PMIC'in PWROK çıkışı ESP32-S3'ün reset hattını (CHIP_PU) sürer. PMIC kesme hattı bağlı değil; yazılım
  çipi düzenli aralıklarla okur.
- TS pininde 10 kΩ termistör var.

## Derleme ve yükleme

Gereksinim: [PlatformIO](https://platformio.org/). ESP-IDF çatısı kendiliğinden kurulur,
LVGL 9.2.2 PlatformIO kayıt deposundan indirilir.

```bash
pio run -e pulsar_epaper
```

PlatformIO ile yükleme:

```bash
pio run -e pulsar_epaper -t upload
```

ya da 256 KB'lık parçalarla yazan ve USB kopmasından sonra kaldığı yerden devam eden betikle:

```bash
NAR_ENV=pulsar_epaper NAR_PORT=/dev/cu.usbmodemXXXX zsh tools/nar_yukle.sh
```

Bölüm tablosunda özel bölümler var (`partitions.csv`), bu yüzden ilk yükleme tam yükleme olmalıdır.

## Sunucu bağlantısı

Yaka kartı bir web paneliyle **HTTPS (REST/JSON)** üzerinden konuşur. Bu yazılımda MQTT bağlantısı yoktur.
Kendi sunucunuzu kullanmak için:

1. **Sunucu adresi**: `src/panel.c` içindeki varsayılanı değiştirin:

   ```c
   #define URL_VARSAYILAN "https://example.com"
   ```

   ya da çalışırken USB konsolundan ayarlayın (NVS'e yazılır, yeniden başlatmada korunur):

   ```
   panel url https://your-panel.example.org
   ```

2. **Eşleştirme ekranı yazısı**: eşleştirme ekranında görünen adres `src/kart.c` içindedir
   (`kart_eslesme_goster`). Oradaki `example.com`'u kendi panelinizin adresiyle değiştirin.

3. **Sunucu API'si**: paneliniz [`docs/panel-api.md`](docs/panel-api.md) içinde anlatılan uç noktaları
   karşılamalıdır: eşleştirme (`/api/badge/pair/start`, `/api/badge/pair/poll`),
   profil ve fotoğraf (`/api/badge/profile`, `/api/badge/photo`), gösterim raporları (`/api/badge/shown`),
   ortak yaka kartını takanlar (`/api/badge/wearers`, `/api/badge/wearer`) ve günlük adımlar (`/api/badge/steps`).
   Her `POST` isteği `X-Requested-With: iot-panel` başlığını taşımalıdır.

4. **TLS**: yaka kartı ESP-IDF sertifika paketini kullanır, bu yüzden herkese açık bir sertifika
   otoritesinden sertifikası olan sunucu değişiklik gerekmeden çalışır.

5. **Wi-Fi**: ağ adı ve şifresi yaka kartının kurulum sayfasında girilir, hiçbir zaman kaynak koda yazılmaz.

## USB konsolu (115200)

İşe yarar bazı komutlar; tam liste için `help` yazın.

| Komut | Ne yapar |
|---|---|
| `kart bilgi` | Profil ve ekran durumu |
| `kart goster` | Kartı yeniden çizer |
| `panel durum \| esle \| esitle \| unut \| url <adres>` | Panel durumu, eşleştirme, eşitleme, unutma, sunucu adresi |
| `wifi tara` | Wi-Fi ağlarını tarar |
| `imu adim` | Adım sayar |
| `imu dusme <cm>` | Düşme eşiği (varsayılan 30 cm, yeniden başlatmaya kadar) |
| `uyku` / `uyku iz` | Uyku durumu / kalıcı olay günlüğü |
| `epd durum` | Panel sürücüsü durumu |

## Tuşlar

| Basış | İşlem |
|---|---|
| Kısa (BOOT ya da güç) | Panelle eşitle |
| 5 sn basılı tut (BOOT ya da güç) | Wi-Fi kurulum ekranı |
| Güç, 10 sn basılı tut | Kapat |

## Durum

Bu bir geliştirme yazılımıdır. Az sayıda kartta denendi; pil ömrü ve akım tüketimi ölçülmedi.
Kullanım sorumluluğu size aittir.

## Lisans

Apache License 2.0. Bkz. [LICENSE](LICENSE) ve [NOTICE](NOTICE).
`src/yazi` içindeki yazı tipleri SIL Open Font License 1.1 lisanslı Google Sans Flex'tir (bkz. `src/yazi/OFL.txt`).
