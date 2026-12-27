/* Ortak yaka kartı: kartı kim takıyorsa onun bilgisi görünür; kişi kolundaki saatten tanınır (2026-12-25).
 *
 *  - Panel kartı "ortak kart" yaparsa (profil cevabında shared), kart saat sahiplerinin listesini (/api/badge/wearers)
 *    internet varken indirir ve "saatler" flash bölümünde saklar (en çok 64 saat; profil + fotoğraf). Kişi değişimi
 *    için internet gerekmez.
 *  - Saatler Bluetooth'ta "NarRTOS Watch" adıyla yayın yapar (saat yazılımına dokunulmadı). Kart yalnız DİNLER:
 *    yayın yapmaz, bağlanmaz. Bluetooth yalnız tarama süresince açılır, sonra tamamen kapanır.
 *  - Karar kuralı: tarama 1 sn'lik dilimlere bölünür; her dilimde listedeki en güçlü saat, eşikten (varsayılan
 *    -70 dBm, TAHMİN: sahada ayarlanacak) güçlü ve ikinciden en az marj kadar (5 dB) önde ise dilimin adayıdır.
 *    Aynı saat üst üste 3 dilim aday olursa kişi o saatin sahibi olur. Hiç saat görülmezse ekrandaki kişi kalır.
 *  - Seçilen kişi NVS'te saklanır (yeniden açılışta aynı kişi); panele "şu an bu saat takıyor" bir sonraki
 *    eşitlemede bildirilir (POST /api/badge/wearer).
 * Bütün işlevler ana görevden çağrılır (LVGL ve flash yazımı oradan). */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "kart.h"

#define TAKAN_EN_COK   64

/* Panelden gelen bir saat (liste eşitlemesinde tek tek verilir). */
typedef struct {
    char id[37];                   /* saatin panel kimliği (uuid) */
    char ble[13];                  /* Bluetooth adresi: 12 onaltılık ya da son 3 bayt (6 onaltılık), küçük harf */
    uint32_t surum;
    bool foto;
    kart_profil_t profil;          /* profil.foto kullanılmaz */
} takan_saat_t;

/* Fotoğrafı panelden indirir: id'nin fotoğrafını (FOTO_BOYUT) silinmiş flash alanına (b, ofs) doğrudan yazar. */
typedef esp_err_t (*takan_foto_al_t)(const char *id, const esp_partition_t *b, uint32_t ofs);

esp_err_t takan_baslat(void);              /* bölüm + NVS; seçili kişiyi kart çizimine bildirir (kart_baslat'tan sonra) */
bool      takan_ortak(void);               /* panel bu kartı ortak kart yaptı mı */
bool      takan_ortak_ayarla(bool ortak);  /* döner: ekrandaki kişi değişti (kart yeniden çizilmeli) */
bool      takan_aktif(void);               /* ekranda bir saat sahibinin bilgisi seçili */
int       takan_sayi(void);                /* saklı saat sayısı */

/* Liste eşitlemesi: basla → her saat için ekle → bitir. bitir listede olmayan saatleri siler ve etag'i saklar.
 * bitir döner: ekrandaki kişi değişti ya da silindi (kart yeniden çizilmeli). */
const char *takan_etag(void);              /* "" = liste hiç alınmadı */
void      takan_liste_basla(void);
esp_err_t takan_liste_ekle(const takan_saat_t *s, takan_foto_al_t foto_al);
bool      takan_liste_bitir(const char *etag);

/* Tarama: en çok sure_ms dinler; karar çıkınca erken biter. Döner: ekrandaki kişi değişti (kart yeniden
 * çizilmeli). Ortak kart değilse ya da listede saat yoksa hiçbir şey yapmaz. */
bool      takan_tara(int sure_ms);
bool      takan_birak(void);
void      takan_yenile(void);              /* kartın kendi profili değişti: seçili kişinin boş bant alanları yenilensin */               /* seçili kişiyi bırakır (kartın kendi profili); döner: değişti */

/* Panele bildirim: bekleyen bir kişi değişimi varsa JSON gövdesini yazar ({"watch_id":"…"} ya da null), true döner. */
bool      takan_bildirim(char *json, int n);
void      takan_bildirildi(void);

/* Konsol: takan durum | liste | tara [ms] | esik <dBm> | birak */
int       takan_komut(int argc, char **argv);
