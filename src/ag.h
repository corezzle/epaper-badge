/* Wi-Fi istemci (internete çıkış) ve ortak ağ hazırlığı. 2026-12-23.
 * Teknopark misafir ağı gibi giriş sayfalı (captive portal) ağları tanımak için bağlantı denetimi yapar:
 * http://connectivitycheck.gstatic.com/generate_204 → 204 ise internet açık, 30x/200 ise giriş sayfası var.
 * Kimlik bilgisi (TC, SMS kodu) karta girilmez; giriş sayfası varsa bunu yalnız bildirir. */
#pragma once
#include <stdbool.h>
#include "esp_err.h"

void      ag_hazirla(void);
void      ag_guc_en_yuksek(void);                   /* 20 dBm, güç tasarrufu kapalı (esp_wifi_start sonrası) */                         /* netif + olay döngüsü + AP/STA arayüzleri (bir kez) */
esp_err_t ag_tara(void);                            /* çevredeki ağları listeler */
void ag_iptal_ayarla(bool (*f)(void));   /* bağlanırken 200 ms'de bir çağrılır; true: vazgeç (tuşa basıldı) */
bool ag_iptal_istendi(void);
esp_err_t ag_baglan(const char *ssid, const char *sifre);   /* bağlanır, IP alır, internet denetimi yapar */
void      ag_kes(void);
bool      ag_bagli(void);
bool      ag_internet_acik(void);                   /* bağlı ve son denetim 204 */
esp_err_t ag_internet_denetle(void);                /* [wifi] internet ... satırı basar; ESP_OK = 204 */

/* Kayıtlı istemci ağı (NVS kart/ag_ssid, ag_sifre). Varsayılan "Teknopark Istanbul" (açık, giriş sayfalı). */
void      ag_kayitli(char ssid[33], char sifre[65]);
void      ag_kaydet(const char *ssid, const char *sifre);   /* yeni birincil; eskisi yedeğe */
bool      ag_kayitli_n(int i, char ssid[33], char sifre[65]);   /* 0 birincil, 1 yedek */

/* Misafir ağı girişi: kart kayıtlı ağa bağlanır VE kendi Wi-Fi'sini açar (AP+STA, NAT). Telefon kartın Wi-Fi'sine
 * bağlanınca giriş sayfası telefonda açılır; kullanıcı TC/SMS'i kendisi girer, izin kartın MAC'ine verilir.
 * Kart giriş bilgisi görmez ve saklamaz. */
esp_err_t ag_misafir_baslat(char ap_ssid[33], char ap_sifre[16], char sta_ssid[33]);
void      ag_misafir_durdur(void);
bool      ag_misafir_acik(void);
