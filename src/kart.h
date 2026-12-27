/* Etkinlik yaka kartı: profil (NVS), fotoğraf (flash bölümü), LVGL ile 4 gri çizim. 2026-12-23.
 *
 * Ekran mantıksal olarak DİKEY 480x800; fiziksel panel 800x480 (kart_yon ile 90°/270°).
 * Fotoğraf 224x280, piksel başına 2 bit (0 siyah … 3 beyaz), bayt içinde soldan sağa, satır 56 bayt. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_partition.h"

#define KART_W      480
#define KART_H      800
#define FOTO_W      224
#define FOTO_H      280
#define FOTO_BOYUT  (FOTO_W * FOTO_H / 4)      /* 15 680 bayt */
#define KART_ALAN_MAX 128

typedef struct {
    char ad[KART_ALAN_MAX];        /* "Faddale Demir" (ekranda Türkçe büyük harfle) */
    char sirket[KART_ALAN_MAX];
    char unvan[KART_ALAN_MAX];
    char tel[KART_ALAN_MAX];
    char eposta[KART_ALAN_MAX];
    char web[KART_ALAN_MAX];
    char etkinlik[KART_ALAN_MAX];  /* "HASAT 2026" */
    char alt[KART_ALAN_MAX];       /* "Türkiye'nin Teknoloji Hasadı" */
    char yer[KART_ALAN_MAX];       /* "Teknopark İstanbul" */
    char qr[KART_ALAN_MAX];        /* QR bağlantısı; boşsa QR = vCard */
    bool foto;
} kart_profil_t;

esp_err_t kart_baslat(void);                 /* NVS + foto bölümü + LVGL */
kart_profil_t *kart_profil(void);
bool      kart_profil_var(void);             /* en az ad girilmiş mi */
esp_err_t kart_kaydet(void);                 /* profili NVS'e yazar, sürümü artırır */
esp_err_t kart_alan_yaz(const char *anahtar, const char *deger);   /* tek alan (konsol / web) */
esp_err_t kart_foto_yaz(const uint8_t *veri, size_t n);            /* n == 0: fotoğrafı kaldır */
const esp_partition_t *kart_foto_sil(void);   /* akışla indirme: fotoğraf alanını siler (NULL: hata) */
void      kart_foto_var(bool var);            /* akış bitince: fotoğraf yazıldı mı */
bool      kart_cizim_guncel(void);           /* ekrandaki görüntü son kayıtla aynı mı */

/* Ortak kart (2026-12-25): ekrana kimin bilgisi çizilsin. p NULL: kartın kendi profili. Değilse p ve fotoğrafı
 * foto_bolum içinde foto_ofs'ta (p->foto ise). damga: içeriği ayırt eden sayı (aynı kişi + aynı sürüm = aynı damga);
 * kart_cizim_guncel ekrandakinin bu damga olup olmadığına bakar. kart_goster her zaman seçili kişiyi çizer. */
void      kart_kisi_ayarla(const kart_profil_t *p, const esp_partition_t *foto_bolum, uint32_t foto_ofs, uint32_t damga);
void      kart_cizim_gecersiz(void);         /* ekranda başka bir şey kaldı: açılışta yeniden çiz */

/* vCard 3.0 metni (QR içeriği). Döner: uzunluk. */
int kart_vcard(char *buf, size_t n);

/* Yaka kartını çizer ve panele basar (4 gri, ~3 sn). Ana görevden çağrılmalı (LVGL). */
esp_err_t kart_goster(void);
esp_err_t kart_dusme_goster(void);           /* tam ekran "FALL DETECTED"; sonra kart_goster ile kartvizite dönülür */
esp_err_t kart_goster_kapali(void);          /* kapanırken: pilin yanında "Kapalı" */
int kart_pil_yuzde(void);                    /* -1: pil yok */
int kart_pil_durumu(void);                   /* 0: pil yok, 1: pil, 2: şarjda, -1: okunamadı */
int kart_pil_durum_cizilen(void);            /* ekrandaki durum, -1: bilinmiyor (açılış) */
esp_err_t kart_pil_yenile(void);             /* yalnız pil köşesini yeniler (~1 sn); ekranda kartvizit yoksa hata */
int kart_pil_cizilen(void);                  /* ekrandaki pil yüzdesi, -1: yok */
/* Bugünkü adım (panelden, göç 013). Yalnız kart yeniden çizilince ekrana geçer (pilin altında küçük yazı);
 * ortak kartta başkasının bilgisi görünürken yazılmaz. -1: bilinmiyor (yazılmaz). */
void kart_adim_ayarla(int bugun);

/* Kurulum ekranı: Wi-Fi'ye bağlanma QR'ı, ağ adı, şifre, adres. */
esp_err_t kart_kurulum_goster(const char *ssid, const char *sifre);

/* Basit durum ekranı: başlık + açıklama (ör. "Panele bağlanıyor"). */
esp_err_t kart_durum_goster(const char *baslik, const char *metin);

/* Panele eşleme ekranı: 6 haneli kod + nereye yazılacağı. */
esp_err_t kart_eslesme_goster(const char *kod);

/* Misafir ağı girişi ekranı: kartın Wi-Fi QR'ı + adımlar. */
esp_err_t kart_misafir_goster(const char *ssid, const char *sifre, const char *ust_ag);

/* Panel takılış ayarları (NVS'te saklanır). */
void kart_yon_ayarla(int yon);               /* 0: 90°, 1: 270° */
void kart_gri_ters_ayarla(bool ters);        /* 4 gri ton sırası panelde terse çıkarsa */
int  kart_yon(void);
bool kart_gri_ters(void);

/* UTF-8 Türkçe büyük harf (i→İ, ı→I, ç→Ç …). */
void kart_tr_buyuk(const char *gir, char *cik, size_t n);
