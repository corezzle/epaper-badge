/* GDEY0397T81P (3,97", 800x480, SSD1677) sürücüsü, Pulsar için. 2026-12-23.
 *
 * Komut dizileri Good Display'in resmî örneğinden (A32-GDEY0397T81P-FP4G-20260810, Display_EPD_W21.cpp)
 * birebir alındı; yalnız SPI/GPIO katmanı ESP-IDF'e taşındı. Örnekte olmayan tek ek: BUSY beklemesinde zaman aşımı.
 *
 * Bellek düzeni: 800 piksel yatay (SSD1677 "X", kaynak hatları) × 480 satır (gate). Satır başına 100 bayt,
 * bayt içinde en soldaki piksel en yüksek bit. Bit 1 = beyaz, 0 = siyah. Toplam 48 000 bayt.
 *
 * Panel ömrü (Good Display notu): her yenilemeden sonra panel uykuya alınmalı (epd_uyu). Kısmi yenilemeden
 * sonra yaklaşık 5 seferde bir tam yenileme yapılmalı, yoksa önceki görüntülerin izi kalır.
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#define EPD_W       800
#define EPD_H       480
#define EPD_SATIR   (EPD_W / 8)            /* 100 bayt */
#define EPD_BOYUT   (EPD_SATIR * EPD_H)    /* 48 000 bayt */

typedef enum {
    EPD_KIP_TAM = 0,   /* tam yenileme, ~3 sn, iz bırakmaz */
    EPD_KIP_HIZLI,     /* hızlı yenileme, ~1,5 sn */
    EPD_KIP_GRI4,      /* 4 gri ton, ~3 sn */
} epd_kip_t;

/* GPIO ve SPI veri yolunu bir kez kurar. Panele komut göndermez. */
esp_err_t epd_baslat(void);

/* Donanım reseti + seçilen kipin kurulum dizisi. Uykudan çıkarmak için de bu çağrılır. */
esp_err_t epd_uyandir(epd_kip_t kip);

/* Tam kare gösterir (kip: son epd_uyandir). Eski görüntü belleğine beyaz yazılır. */
esp_err_t epd_goster(const uint8_t *kare);

/* Kısmi yenileme için temel görüntü: iki belleğe de aynı kare yazılır, tam yenileme yapılır.
 * epd_kismi'den önce şart (Good Display: "silmeyin, kısmi yenileme kararsızlaşır"). */
esp_err_t epd_temel(const uint8_t *kare);

/* Karenin (x, y, w, h) penceresini kısmi yenilemeyle gösterir (~0,3 sn). x ve w 8'in katına yuvarlanır.
 * epd_temel çağrılmadan ya da uykudan sonra ESP_ERR_INVALID_STATE döner. */
esp_err_t epd_kismi(const uint8_t *kare, int x, int y, int w, int h);

/* Ekranın yalnız bir bölgesini yeniler; panel uykudayken ve ekranda 4 gri kart varken de çalışır (temel istemez).
 * Bölge önce beyaza sürülür (eski içerik bilinmese de iz kalmasın), sonra yeni içerik basılır. Dışarısı iki bellekte
 * de aynı (beyaz) yazıldığı için sürülmez, görüntüsü korunur. x0 ve w 8'in katı; veri: h satır, satır başı w/8 bayt. */
esp_err_t epd_bolge_yenile(const uint8_t *veri1, int x0, int y0, int w, int h);

/* 4 gri ton: piksel başına 2 bit (0 siyah … 3 beyaz), bayt içinde soldan sağa, satır 200 bayt (96 000 bayt).
 * Önce epd_uyandir(EPD_KIP_GRI4). */
esp_err_t epd_gri4_goster(const uint8_t *kare2bit);

/* Derin uyku (≤ 1 µA). Sonra her işlem epd_uyandir ister. */
esp_err_t epd_uyu(void);

/* Hat denetimi: donanım reseti + yazılım reseti (0x12) gönderir, BUSY'nin yükselip düşmesini ölçer.
 * yuksek_ms: BUSY'nin yüksek kaldığı süre. Panel/kablo yoksa BUSY hiç oynamaz. */
esp_err_t epd_hat_denetle(int *busy_once, int *yuksek_ms, int *toplam_ms);

void     epd_pinleri_tut(void);     /* derin uyku öncesi RES/CS yüksek tutulur */
int      epd_busy(void);            /* BUSY hattının anlık seviyesi */
uint32_t epd_son_sure_ms(void);     /* son yenilemede BUSY bekleme süresi */
int      epd_kismi_sayisi(void);    /* son tam yenilemeden beri kısmi yenileme sayısı */
bool     epd_uyuyor(void);
