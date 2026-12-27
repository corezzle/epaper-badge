/* Açıklama: ag.h */
#include "ag.h"

#include <stdio.h>
#include <string.h>
#include "esp_check.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "nvs.h"
#include "dhcpserver/dhcpserver.h"

static const char *TAG = "ag";
static EventGroupHandle_t s_olay;
#define BIT_IP    BIT0
#define BIT_KOPTU BIT1
static bool s_sta_acik, s_misafir;
static esp_netif_t *s_ap, *s_sta;
static bool s_internet;          /* son denetim 204 mü */
static char s_konum[700];      /* giriş sayfası yönlendirme adresi */

/* En yüksek gönderim gücü (birim 0,25 dBm: 80 = 20 dBm) + güç tasarrufu kapalı. Kullanıcı isteği 2026-12-23:
 * kart zayıf sinyalde (-83..-86 dBm) bağlanmakta zorlanıyor. Alma duyarlılığını değiştirmez. */
void ag_guc_en_yuksek(void)
{
    esp_wifi_set_ps(WIFI_PS_NONE);
    esp_wifi_set_max_tx_power(80);
    int8_t g = 0;
    esp_wifi_get_max_tx_power(&g);
    printf("[wifi] gonderim gucu %.2f dBm, guc tasarrufu kapali\n", g / 4.0);
}

static void olay(void *arg, esp_event_base_t taban, int32_t id, void *veri)
{
    if (taban == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = veri;
        printf("[wifi] koptu neden=%d\n", d->reason);
        xEventGroupSetBits(s_olay, BIT_KOPTU);
        xEventGroupClearBits(s_olay, BIT_IP);
    } else if (taban == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = veri;
        printf("[wifi] ip " IPSTR " ag gecidi " IPSTR "\n", IP2STR(&e->ip_info.ip), IP2STR(&e->ip_info.gw));
        xEventGroupSetBits(s_olay, BIT_IP);
    }
}

void ag_hazirla(void)
{
    static bool hazir;
    if (hazir) return;
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_ap = esp_netif_create_default_wifi_ap();
    s_sta = esp_netif_create_default_wifi_sta();
    s_olay = xEventGroupCreate();
    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, olay, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, olay, NULL);
    hazir = true;
}

static esp_err_t sta_baslat(void)
{
    if (s_sta_acik) return ESP_OK;
    ag_hazirla();
    wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&ic), TAG, "wifi_init");
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "mod");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start");
    ag_guc_en_yuksek();
    s_sta_acik = true;
    return ESP_OK;
}

void ag_kes(void)
{
    if (!s_sta_acik) return;
    if (s_misafir) { esp_netif_napt_disable(s_ap); s_misafir = false; }
    esp_wifi_disconnect();
    esp_wifi_stop();
    esp_wifi_deinit();
    s_sta_acik = false;
    xEventGroupClearBits(s_olay, BIT_IP | BIT_KOPTU);
    printf("[wifi] kapandi\n");
}

bool ag_bagli(void) { return s_sta_acik && (xEventGroupGetBits(s_olay) & BIT_IP); }

static const char *yetki(wifi_auth_mode_t a)
{
    switch (a) {
    case WIFI_AUTH_OPEN: return "acik";
    case WIFI_AUTH_OWE: return "OWE";
    case WIFI_AUTH_WEP: return "WEP";
    case WIFI_AUTH_WPA_PSK: case WIFI_AUTH_WPA2_PSK: case WIFI_AUTH_WPA_WPA2_PSK: return "WPA2-sifre";
    case WIFI_AUTH_WPA3_PSK: case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA3-sifre";
    case WIFI_AUTH_WPA2_ENTERPRISE: case WIFI_AUTH_WPA3_ENTERPRISE: return "kurumsal(kullanici adi)";
    default: return "diger";
    }
}

esp_err_t ag_tara(void)
{
    bool kendim = !s_sta_acik;
    ESP_RETURN_ON_ERROR(sta_baslat(), TAG, "sta");
    wifi_scan_config_t sc = { .show_hidden = false };
    esp_err_t r = esp_wifi_scan_start(&sc, true);
    uint16_t n = 0;
    esp_wifi_scan_get_ap_num(&n);
    static wifi_ap_record_t ap[24];
    uint16_t m = n > 24 ? 24 : n;
    if (r == ESP_OK) esp_wifi_scan_get_ap_records(&m, ap);
    printf("[wifi] tarama %s, %u ag\n", esp_err_to_name(r), n);
    for (int i = 0; i < m; i++)
        printf("[wifi]   %-32s kanal=%2d %4d dBm %s\n", (char *)ap[i].ssid, ap[i].primary, ap[i].rssi, yetki(ap[i].authmode));
    if (kendim) ag_kes();
    return r;
}

static esp_err_t http_olay(esp_http_client_event_t *e)
{
    if (e->event_id == HTTP_EVENT_ON_HEADER && !strcasecmp(e->header_key, "Location"))
        snprintf(s_konum, sizeof s_konum, "%s", e->header_value);
    return ESP_OK;
}

esp_err_t ag_internet_denetle(void)
{
    s_internet = false;
    if (!ag_bagli()) { printf("[wifi] internet denetimi: bagli degil\n"); return ESP_ERR_INVALID_STATE; }
    s_konum[0] = 0;
    esp_http_client_config_t c = {
        .url = "http://connectivitycheck.gstatic.com/generate_204",
        .disable_auto_redirect = true,
        .timeout_ms = 8000,
        .event_handler = http_olay,
        .buffer_size = 1536,            /* uzun Location başlığı (giriş sayfası adresi) */
        .buffer_size_tx = 1024,
    };
    esp_http_client_handle_t h = esp_http_client_init(&c);
    esp_err_t r = esp_http_client_perform(h);
    int kod = r == ESP_OK ? esp_http_client_get_status_code(h) : -1;
    esp_http_client_cleanup(h);
    s_internet = (r == ESP_OK && kod == 204);
    if (r != ESP_OK)      printf("[wifi] internet YOK (%s)\n", esp_err_to_name(r));
    else if (kod == 204)  printf("[wifi] internet ACIK (204)\n");
    else                  printf("[wifi] internet GIRIS SAYFASI VAR kod=%d yonlendirme=%s\n", kod, s_konum[0] ? s_konum : "-");
    return (r == ESP_OK && kod == 204) ? ESP_OK : ESP_FAIL;
}

static bool (*s_iptal)(void);
void ag_iptal_ayarla(bool (*f)(void)) { s_iptal = f; }
bool ag_iptal_istendi(void) { return s_iptal && s_iptal(); }

esp_err_t ag_baglan(const char *ssid, const char *sifre)
{
    ESP_RETURN_ON_ERROR(sta_baslat(), TAG, "sta");
    esp_wifi_disconnect();
    wifi_config_t w = { 0 };
    snprintf((char *)w.sta.ssid, sizeof w.sta.ssid, "%s", ssid);
    snprintf((char *)w.sta.password, sizeof w.sta.password, "%s", sifre ? sifre : "");
    w.sta.threshold.authmode = (sifre && sifre[0]) ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &w), TAG, "ayar");
    xEventGroupClearBits(s_olay, BIT_IP | BIT_KOPTU);
    ESP_RETURN_ON_ERROR(esp_wifi_connect(), TAG, "connect");
    EventBits_t b = 0;
    for (int i = 0; i < 100 && !(b & BIT_IP); i++) {          /* 20 sn, 200 ms'de bir tuşa bakılır */
        b = xEventGroupWaitBits(s_olay, BIT_IP, pdFALSE, pdFALSE, pdMS_TO_TICKS(200));
        if (!(b & BIT_IP) && ag_iptal_istendi()) { printf("[wifi] iptal (tus)\n"); return ESP_ERR_INVALID_STATE; }
    }
    if (!(b & BIT_IP)) { printf("[wifi] baglanamadi: %s (20 sn)\n", ssid); return ESP_ERR_TIMEOUT; }
    uint8_t mac[6];
    esp_wifi_get_mac(WIFI_IF_STA, mac);
    printf("[wifi] bagli: %s, kart MAC %02x:%02x:%02x:%02x:%02x:%02x\n", ssid, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    ag_internet_denetle();
    return ESP_OK;
}

/* ── kayıtlı ağ ve misafir girişi ───────────────────────────────────────── */

void ag_kayitli(char ssid[33], char sifre[65]) { ag_kayitli_n(0, ssid, sifre); }

/* 0: birincil (son kaydedilen), 1: yedek (bir önceki). Yedek yoksa ssid boş döner. */
bool ag_kayitli_n(int i, char ssid[33], char sifre[65])
{
    snprintf(ssid, 33, "%s", i == 0 ? "Teknopark Istanbul" : "");
    sifre[0] = 0;
    nvs_handle_t h;
    if (nvs_open("kart", NVS_READONLY, &h) == ESP_OK) {
        size_t n = 33; nvs_get_str(h, i == 0 ? "ag_ssid" : "ag_ssid2", ssid, &n);
        n = 65; nvs_get_str(h, i == 0 ? "ag_sifre" : "ag_sifre2", sifre, &n);
        nvs_close(h);
    }
    return ssid[0] != 0;
}

void ag_kaydet(const char *ssid, const char *sifre)
{
    /* yeni ağ birincil olur; eski birincil (farklıysa) yedeğe geçer */
    char es[33], ep[65];
    ag_kayitli_n(0, es, ep);
    nvs_handle_t h;
    if (nvs_open("kart", NVS_READWRITE, &h) != ESP_OK) return;
    if (es[0] && strcmp(es, ssid)) { nvs_set_str(h, "ag_ssid2", es); nvs_set_str(h, "ag_sifre2", ep); }
    memset(ep, 0, sizeof ep);
    nvs_set_str(h, "ag_ssid", ssid);
    nvs_set_str(h, "ag_sifre", sifre ? sifre : "");
    nvs_commit(h);
    nvs_close(h);
}

bool ag_misafir_acik(void) { return s_misafir; }

esp_err_t ag_misafir_baslat(char ap_ssid[33], char ap_sifre[16], char sta_ssid[33])
{
    char sifre[65];
    ag_kayitli(sta_ssid, sifre);
    ag_kes();
    ag_hazirla();
    wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&ic), TAG, "wifi_init");
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_APSTA), TAG, "mod");

    wifi_config_t w = { 0 };
    snprintf((char *)w.sta.ssid, sizeof w.sta.ssid, "%s", sta_ssid);
    memcpy(w.sta.password, sifre, strnlen(sifre, sizeof w.sta.password));
    w.sta.threshold.authmode = sifre[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &w), TAG, "sta ayar");

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(ap_ssid, 33, "NAR-Kart-%02X%02X", mac[4], mac[5]);
    snprintf(ap_sifre, 16, "%08lu", (unsigned long)(esp_random() % 100000000UL));
    wifi_config_t ap = { 0 };
    snprintf((char *)ap.ap.ssid, sizeof ap.ap.ssid, "%s", ap_ssid);
    ap.ap.ssid_len = strlen(ap_ssid);
    snprintf((char *)ap.ap.password, sizeof ap.ap.password, "%s", ap_sifre);
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap.ap.max_connection = 2;
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &ap), TAG, "ap ayar");

    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start");
    ag_guc_en_yuksek();
    s_sta_acik = true;
    xEventGroupClearBits(s_olay, BIT_IP | BIT_KOPTU);
    esp_wifi_connect();
    EventBits_t b = xEventGroupWaitBits(s_olay, BIT_IP, pdFALSE, pdFALSE, pdMS_TO_TICKS(20000));
    if (!(b & BIT_IP)) { printf("[wifi] misafir: %s agina baglanamadi\n", sta_ssid); ag_kes(); return ESP_ERR_TIMEOUT; }

    /* Telefona üst ağın DNS'i verilir (giriş sayfasının adı çözülsün), sonra NAT açılır */
    esp_netif_dns_info_t dns;
    esp_netif_get_dns_info(s_sta, ESP_NETIF_DNS_MAIN, &dns);
    esp_netif_dhcps_stop(s_ap);
    dhcps_offer_t teklif = OFFER_DNS;
    esp_netif_dhcps_option(s_ap, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &teklif, sizeof teklif);
    esp_netif_set_dns_info(s_ap, ESP_NETIF_DNS_MAIN, &dns);
    esp_netif_dhcps_start(s_ap);
    ESP_RETURN_ON_ERROR(esp_netif_napt_enable(s_ap), TAG, "napt");
    s_misafir = true;
    printf("[wifi] misafir acik: ust ag %s, kart agi %s, dns " IPSTR "\n", sta_ssid, ap_ssid, IP2STR(&dns.ip.u_addr.ip4));
    return ESP_OK;
}

void ag_misafir_durdur(void)
{
    if (!s_misafir) return;
    ag_kes();
    printf("[wifi] misafir kapandi\n");
}

bool ag_internet_acik(void) { return ag_bagli() && s_internet; }
