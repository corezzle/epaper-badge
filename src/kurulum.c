/* Açıklama: kurulum.h */
#include "kurulum.h"

#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "cJSON.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "kart.h"
#include "ag.h"

static const char *TAG = "kurulum";

extern const char sayfa_html_start[] asm("_binary_sayfa_html_start");
extern const char sayfa_html_end[]   asm("_binary_sayfa_html_end");

static httpd_handle_t s_http;
static volatile bool  s_acik, s_bitti, s_dns_calis;
static TaskHandle_t   s_dns_gorev;
static int            s_dns_soket = -1;

/* ── DNS: her soruya 192.168.4.1 (telefon "giriş sayfası" açar) ──────────── */

static void dns_gorev(void *arg)
{
    s_dns_soket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (s_dns_soket < 0 || bind(s_dns_soket, (struct sockaddr *)&a, sizeof a) < 0) {
        ESP_LOGE(TAG, "DNS soketi açılamadı");
        goto son;
    }
    struct timeval tv = { .tv_sec = 1 };
    setsockopt(s_dns_soket, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    uint8_t b[512];
    while (s_dns_calis) {
        struct sockaddr_in k; socklen_t kl = sizeof k;
        int n = recvfrom(s_dns_soket, b, sizeof b - 16, 0, (struct sockaddr *)&k, &kl);
        if (n < 12) continue;
        if ((b[2] & 0x80) || b[4] != 0 || b[5] != 1) continue;     /* yalnız tek soruluk sorgu */
        int q = 12;
        while (q < n && b[q]) q += b[q] + 1;                       /* QNAME sonu */
        q += 5;                                                    /* 0 + QTYPE + QCLASS */
        if (q > n) continue;
        b[2] = 0x81; b[3] = 0x80;                                  /* yanıt, özyineleme var, hata yok */
        b[6] = 0; b[7] = 1;                                        /* 1 cevap */
        b[8] = b[9] = b[10] = b[11] = 0;
        const uint8_t cevap[] = { 0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 168, 4, 1 };
        memcpy(b + q, cevap, sizeof cevap);
        sendto(s_dns_soket, b, q + sizeof cevap, 0, (struct sockaddr *)&k, kl);
    }
son:
    if (s_dns_soket >= 0) { close(s_dns_soket); s_dns_soket = -1; }
    s_dns_gorev = NULL;
    vTaskDelete(NULL);
}

/* ── HTTP ────────────────────────────────────────────────────────────────── */

static esp_err_t govde_oku(httpd_req_t *req, char *buf, size_t azami, size_t *n)
{
    if (req->content_len > azami) return ESP_ERR_INVALID_SIZE;
    size_t al = 0;
    while (al < req->content_len) {
        int r = httpd_req_recv(req, buf + al, req->content_len - al);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) return ESP_FAIL;
        al += r;
    }
    *n = al;
    return ESP_OK;
}

static esp_err_t h_sayfa(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, sayfa_html_start, sayfa_html_end - sayfa_html_start);
}

static const char *ALAN[] = { "ad", "sirket", "unvan", "tel", "eposta", "web", "etkinlik", "alt", "yer", "qr" };
#define ALAN_N (int)(sizeof ALAN / sizeof ALAN[0])

static esp_err_t h_profil_al(httpd_req_t *req)
{
    kart_profil_t *p = kart_profil();
    cJSON *j = cJSON_CreateObject();
    const char *deger[] = { p->ad, p->sirket, p->unvan, p->tel, p->eposta, p->web, p->etkinlik, p->alt, p->yer, p->qr };
    for (int i = 0; i < ALAN_N; i++) cJSON_AddStringToObject(j, ALAN[i], deger[i]);
    cJSON_AddBoolToObject(j, "foto", p->foto);
    char ss[33], sf[65];
    ag_kayitli(ss, sf);
    cJSON_AddStringToObject(j, "wifi_ag", ss);            /* şifre gönderilmez */
    memset(sf, 0, sizeof sf);
    cJSON_AddNumberToObject(j, "foto_w", FOTO_W);
    cJSON_AddNumberToObject(j, "foto_h", FOTO_H);
    char *s = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    httpd_resp_set_type(req, "application/json");
    esp_err_t r = httpd_resp_sendstr(req, s ? s : "{}");
    free(s);
    return r;
}

static esp_err_t h_profil_yaz(httpd_req_t *req)
{
    char *buf = malloc(2048);
    size_t n = 0;
    if (!buf || govde_oku(req, buf, 2047, &n) != ESP_OK) {
        free(buf);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "govde");
    }
    buf[n] = 0;
    cJSON *j = cJSON_Parse(buf);
    free(buf);
    if (!j) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "json");
    for (int i = 0; i < ALAN_N; i++) {
        cJSON *v = cJSON_GetObjectItem(j, ALAN[i]);
        if (cJSON_IsString(v)) kart_alan_yaz(ALAN[i], v->valuestring);
    }
    cJSON_Delete(j);
    esp_err_t r = kart_kaydet();
    ESP_LOGI(TAG, "profil kaydedildi: %s", esp_err_to_name(r));
    return r == ESP_OK ? httpd_resp_sendstr(req, "ok") : httpd_resp_send_500(req);
}

static esp_err_t h_foto(httpd_req_t *req)
{
    if (req->content_len == 0) {
        kart_foto_yaz(NULL, 0);
        kart_kaydet();
        return httpd_resp_sendstr(req, "kaldirildi");
    }
    if (req->content_len != FOTO_BOYUT) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "boyut");
    uint8_t *buf = malloc(FOTO_BOYUT);
    size_t n = 0;
    esp_err_t r = buf ? govde_oku(req, (char *)buf, FOTO_BOYUT, &n) : ESP_ERR_NO_MEM;
    if (r == ESP_OK) r = kart_foto_yaz(buf, n);
    if (r == ESP_OK) r = kart_kaydet();
    free(buf);
    ESP_LOGI(TAG, "foto %u bayt: %s", (unsigned)n, esp_err_to_name(r));
    return r == ESP_OK ? httpd_resp_sendstr(req, "ok") : httpd_resp_send_500(req);
}

/* Wi-Fi ağı: kullanıcı kendi telefonundan girer. Şifre yalnız NVS'e yazılır, günlüğe ve cevaba girmez. */
static esp_err_t h_wifi(httpd_req_t *req)
{
    char buf[256];
    size_t n = 0;
    if (govde_oku(req, buf, sizeof buf - 1, &n) != ESP_OK) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "govde");
    buf[n] = 0;
    cJSON *j = cJSON_Parse(buf);
    memset(buf, 0, sizeof buf);
    cJSON *ss = j ? cJSON_GetObjectItem(j, "ag") : NULL, *sf = j ? cJSON_GetObjectItem(j, "sifre") : NULL;
    bool ok = cJSON_IsString(ss) && strlen(ss->valuestring) >= 1 && strlen(ss->valuestring) <= 32 &&
              (!sf || (cJSON_IsString(sf) && (strlen(sf->valuestring) == 0 || (strlen(sf->valuestring) >= 8 && strlen(sf->valuestring) <= 63))));
    if (ok) ag_kaydet(ss->valuestring, sf ? sf->valuestring : "");
    if (ok) ESP_LOGI(TAG, "wifi agi kaydedildi: %s", ss->valuestring);
    if (j) { if (cJSON_IsString(sf)) memset(sf->valuestring, 0, strlen(sf->valuestring)); cJSON_Delete(j); }
    return ok ? httpd_resp_sendstr(req, "ok") : httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "ag adi 1-32, sifre bos ya da 8-63");
}

static esp_err_t h_bitti(httpd_req_t *req)
{
    httpd_resp_sendstr(req, "ok");
    s_bitti = true;
    return ESP_OK;
}

/* Diğer her adres (telefonların bağlantı denetimleri dahil) sayfaya yönlenir. */
static esp_err_t h_yonlendir(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t http_baslat(void)
{
    httpd_config_t c = HTTPD_DEFAULT_CONFIG();
    c.uri_match_fn = httpd_uri_match_wildcard;
    c.stack_size = 8192;
    c.max_uri_handlers = 8;
    c.lru_purge_enable = true;
    ESP_RETURN_ON_ERROR(httpd_start(&s_http, &c), TAG, "httpd");
    const httpd_uri_t u[] = {
        { .uri = "/",       .method = HTTP_GET,  .handler = h_sayfa },
        { .uri = "/profil", .method = HTTP_GET,  .handler = h_profil_al },
        { .uri = "/profil", .method = HTTP_POST, .handler = h_profil_yaz },
        { .uri = "/foto",   .method = HTTP_POST, .handler = h_foto },
        { .uri = "/bitti",  .method = HTTP_POST, .handler = h_bitti },
        { .uri = "/wifi",   .method = HTTP_POST, .handler = h_wifi },
        { .uri = "/*",      .method = HTTP_GET,  .handler = h_yonlendir },
    };
    for (size_t i = 0; i < sizeof u / sizeof u[0]; i++) httpd_register_uri_handler(s_http, &u[i]);
    return ESP_OK;
}

/* ── Wi-Fi erişim noktası ────────────────────────────────────────────────── */

esp_err_t kurulum_baslat(char ssid[33], char sifre[16])
{
    if (s_acik) return ESP_OK;
    ag_kes();                 /* istemci bağlantısı açıksa kapat (Wi-Fi tek kipte) */
    ag_hazirla();
    wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&ic), TAG, "wifi_init");

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(ssid, 33, "NAR-Kart-%02X%02X", mac[4], mac[5]);
    snprintf(sifre, 16, "%08lu", (unsigned long)(esp_random() % 100000000UL));

    wifi_config_t ap = { 0 };
    strncpy((char *)ap.ap.ssid, ssid, sizeof ap.ap.ssid);
    ap.ap.ssid_len = strlen(ssid);
    strncpy((char *)ap.ap.password, sifre, sizeof ap.ap.password);
    ap.ap.channel = 6;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap.ap.max_connection = 2;
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_AP), TAG, "mod");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &ap), TAG, "ayar");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "başlat");
    ag_guc_en_yuksek();

    ESP_RETURN_ON_ERROR(http_baslat(), TAG, "http");
    s_dns_calis = true;
    xTaskCreate(dns_gorev, "dns", 3072, NULL, 4, &s_dns_gorev);

    s_bitti = false;
    s_acik = true;
    ESP_LOGI(TAG, "açık: ağ %s, http://192.168.4.1", ssid);
    return ESP_OK;
}

void kurulum_durdur(void)
{
    if (!s_acik) return;
    s_dns_calis = false;
    for (int i = 0; i < 30 && s_dns_gorev; i++) vTaskDelay(pdMS_TO_TICKS(100));   /* recvfrom 1 sn zaman aşımı */
    if (s_http) { httpd_stop(s_http); s_http = NULL; }
    esp_wifi_stop();
    esp_wifi_deinit();
    s_acik = false;
    ESP_LOGI(TAG, "kapandı");
}

bool kurulum_acik(void)  { return s_acik; }
bool kurulum_bitti(void) { return s_bitti; }
