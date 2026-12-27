/* Açıklama: panel.h */
#include "panel.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "kart.h"
#include "takan.h"
#include "imu.h"
#include "esp_random.h"

/* Sunucu adresi: kendi panelinizin adresini yazın (README > Server connection). Kartta `panel url <adres>` ile de değişir. */
#define URL_VARSAYILAN "https://example.com"
#define SURUM_YAZI     "pulsar-epaper 2026-12-25"
#define SAAT_GOVDE     32768          /* saat listesi cevabı için en çok; boş belleğe göre küçülür (günlüğe yazılır) */

/* ── NVS ─────────────────────────────────────────────────────────────────── */

static void nvs_oku(const char *k, char *b, size_t n, const char *vars)
{
    snprintf(b, n, "%s", vars);
    nvs_handle_t h;
    if (nvs_open("kart", NVS_READONLY, &h) == ESP_OK) { size_t m = n; nvs_get_str(h, k, b, &m); nvs_close(h); }
}

static void nvs_yaz(const char *k, const char *v)
{
    nvs_handle_t h;
    if (nvs_open("kart", NVS_READWRITE, &h) != ESP_OK) return;
    if (v) nvs_set_str(h, k, v); else nvs_erase_key(h, k);
    nvs_commit(h);
    nvs_close(h);
}

static uint32_t surum_oku(void)
{
    uint32_t v = 0; nvs_handle_t h;
    if (nvs_open("kart", NVS_READONLY, &h) == ESP_OK) { nvs_get_u32(h, "panel_surum", &v); nvs_close(h); }
    return v;
}

static void surum_yaz(uint32_t v)
{
    nvs_handle_t h;
    if (nvs_open("kart", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u32(h, "panel_surum", v); nvs_commit(h); nvs_close(h); }
}

bool panel_eslesik(void) { char t[72]; nvs_oku("panel_tok", t, sizeof t, ""); return strlen(t) == 64; }
void panel_unut(void)    { nvs_yaz("panel_tok", NULL); surum_yaz(0); printf("[panel] anahtar silindi\n"); }

void panel_durum_yaz(void)
{
    char url[96];
    nvs_oku("panel_url", url, sizeof url, URL_VARSAYILAN);
    printf("[panel] durum url=%s eslesik=%d ekrandaki_surum=%lu\n", url, panel_eslesik(), (unsigned long)surum_oku());
}

static void cihaz_anahtari(char out[13])
{
    uint8_t m[6];
    esp_read_mac(m, ESP_MAC_WIFI_STA);
    snprintf(out, 13, "%02x%02x%02x%02x%02x%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}

/* ── HTTP ────────────────────────────────────────────────────────────────── */

/* Cevap gövdesi. 2026-12-25: Bluetooth açıkken boş bellek az; güvenli bağlantı da gelen her parça için ~16 KB ister.
 * Bu yüzden büyük tampon bağlantıdan ÖNCE ayrılmaz:
 *  - tembel: tampon ilk veri gelince cevabın boyu kadar (en çok azami) ayrılır; işi bitince çağıran serbest bırakır.
 *  - bolum: gövde küçük parçalar hâlinde doğrudan flash'a yazılır (fotoğraflar; önceden silinmiş olmalı). */
typedef struct {
    char *veri; int n, azami; bool tembel;
    const esp_partition_t *bolum; uint32_t ofs; esp_err_t yaz_hata;
} govde_t;

static esp_err_t http_olay(esp_http_client_event_t *e)
{
    govde_t *g = e->user_data;
    if (e->event_id != HTTP_EVENT_ON_DATA || !g) return ESP_OK;
    int k = e->data_len;
    if (g->n + k > g->azami) k = g->azami - g->n;
    if (k <= 0) { g->n = g->azami; return ESP_OK; }        /* fazlası: n == azami → çağıran "çok büyük" der */
    if (g->bolum) {
        if (g->yaz_hata == ESP_OK) g->yaz_hata = esp_partition_write(g->bolum, g->ofs + g->n, e->data, k);
        g->n += k;
        return ESP_OK;
    }
    if (!g->veri && g->tembel) {
        int boy = (int)esp_http_client_get_content_length(e->client);
        int n = boy > 0 && boy < g->azami ? boy : g->azami;
        /* +1: tam boyda gelen cevap "çok büyük" (n == azami) sayılmasın; +1: sondaki sıfır */
        g->veri = malloc(n + 2);
        if (!g->veri) { printf("[panel] cevap icin bellek yok (%d bayt)\n", n + 2); g->tembel = false; return ESP_OK; }
        g->azami = n + 1;
        if (g->n + k > g->azami) k = g->azami - g->n;
    }
    if (g->veri) { memcpy(g->veri + g->n, e->data, k); g->n += k; }
    return ESP_OK;
}

/* İstek: yol (ör. "/api/badge/profile?since=3"), isteğe bağlı JSON gövde, isteğe bağlı Bearer.
 * Cevap gövdesi g'ye; dönüş HTTP kodu (bağlantı hatasında -1). */
static int istek(const char *yol, const char *json, bool yetkili, govde_t *g)
{
    char url[192], tok[72];
    nvs_oku("panel_url", url, 96, URL_VARSAYILAN);
    strncat(url, yol, sizeof url - strlen(url) - 1);
    esp_http_client_config_t c = {
        .url = url,
        .method = json ? HTTP_METHOD_POST : HTTP_METHOD_GET,
        .timeout_ms = 15000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = http_olay,
        .user_data = g,
        .buffer_size = 2048,
    };
    esp_http_client_handle_t h = esp_http_client_init(&c);
    if (!h) return -1;
    if (yetkili) {
        char bas[80];
        nvs_oku("panel_tok", tok, sizeof tok, "");
        snprintf(bas, sizeof bas, "Bearer %s", tok);
        esp_http_client_set_header(h, "Authorization", bas);
        memset(tok, 0, sizeof tok);
        memset(bas, 0, sizeof bas);
    }
    if (json) {
        esp_http_client_set_header(h, "Content-Type", "application/json");
        esp_http_client_set_header(h, "X-Requested-With", "iot-panel");
        esp_http_client_set_post_field(h, json, strlen(json));
    }
    esp_err_t r = ESP_FAIL;
    for (int deneme = 0; deneme < 3; deneme++) {          /* zayıf sinyalde TLS el sıkışması kopabiliyor */
        if (g) { g->n = 0; g->yaz_hata = ESP_OK; }
        r = esp_http_client_perform(h);
        if (r == ESP_OK) break;
        printf("[panel] deneme %d basarisiz (%s) bos bellek=%u en buyuk parca=%u\n", deneme + 1, esp_err_to_name(r),
               (unsigned)esp_get_free_heap_size(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
    int kod = r == ESP_OK ? esp_http_client_get_status_code(h) : -1;
    if (r != ESP_OK) printf("[panel] baglanti hatasi %s (%s)\n", esp_err_to_name(r), yol);
    esp_http_client_cleanup(h);
    if (g && g->veri && g->n < g->azami) g->veri[g->n] = 0;
    return kod;
}

static const char *js(cJSON *o, const char *k)
{
    cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

/* ── eşleme ──────────────────────────────────────────────────────────────── */

esp_err_t panel_esle(void)
{
    char anahtar[13], json[160], sir[72] = "", kod[8] = "";
    cihaz_anahtari(anahtar);
    govde_t g = { .veri = malloc(1024), .azami = 1023 };
    if (!g.veri) return ESP_ERR_NO_MEM;

    snprintf(json, sizeof json, "{\"device_key\":\"%s\",\"firmware\":\"%s\"}", anahtar, SURUM_YAZI);
    int h = istek("/api/badge/pair/start", json, false, &g);
    cJSON *j = h == 200 ? cJSON_Parse(g.veri) : NULL;
    if (j) {
        snprintf(kod, sizeof kod, "%s", js(j, "code") ? js(j, "code") : "");
        snprintf(sir, sizeof sir, "%s", js(j, "poll_secret") ? js(j, "poll_secret") : "");
        cJSON_Delete(j);
    }
    if (strlen(kod) != 6 || strlen(sir) != 64) {
        printf("[panel] esleme baslatilamadi kod=%d\n", h);
        free(g.veri);
        return ESP_ERR_NOT_FOUND;                       /* ekran değişmedi */
    }
    printf("[panel] esleme kodu ekranda (10 dk gecerli)\n");
    kart_eslesme_goster(kod);

    esp_err_t son = ESP_ERR_TIMEOUT;
    snprintf(json, sizeof json, "{\"device_key\":\"%s\",\"poll_secret\":\"%s\"}", anahtar, sir);
    int64_t t0 = esp_timer_get_time();
    while ((esp_timer_get_time() - t0) < 600LL * 1000000) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        h = istek("/api/badge/pair/poll", json, false, &g);
        if (h == 429) { vTaskDelay(pdMS_TO_TICKS(10000)); continue; }
        if (h == 404 || h == 403) { printf("[panel] esleme gecersiz (%d)\n", h); son = ESP_FAIL; break; }
        if (h != 200) continue;
        j = cJSON_Parse(g.veri);
        const char *st = j ? js(j, "status") : NULL, *tok = j ? js(j, "token") : NULL;
        if (st && !strcmp(st, "eslesti") && tok && strlen(tok) == 64) {
            nvs_yaz("panel_tok", tok);
            surum_yaz(0);
            printf("[panel] ESLESTI (anahtar saklandi)\n");
            son = ESP_OK;
        }
        if (j) cJSON_Delete(j);
        if (son == ESP_OK) break;
    }
    memset(json, 0, sizeof json); memset(sir, 0, sizeof sir);
    memset(g.veri, 0, g.azami);
    free(g.veri);
    return son;
}

/* ── eşitleme ────────────────────────────────────────────────────────────── */

static const char *ALAN[] = { "ad", "sirket", "unvan", "tel", "eposta", "web", "etkinlik", "alt", "yer", "qr" };

/* Panel profil nesnesi → kart_profil_t (saat sahipleri için; kartın kendi profili kart_alan_yaz ile yazılır). */
static void profil_doldur(kart_profil_t *p, cJSON *o)
{
#define AL(k) do { const char *v = o ? js(o, #k) : NULL; snprintf(p->k, sizeof p->k, "%s", v ? v : ""); } while (0)
    AL(ad); AL(sirket); AL(unvan); AL(tel); AL(eposta); AL(web); AL(etkinlik); AL(alt); AL(yer); AL(qr);
#undef AL
}

/* Fotoğrafı doğrudan flash'a (silinmiş alana) indirir. */
static esp_err_t foto_indir(const char *yol, const esp_partition_t *b, uint32_t ofs)
{
    govde_t f = { .azami = FOTO_BOYUT + 1, .bolum = b, .ofs = ofs };
    int h = istek(yol, NULL, true, &f);
    if (h == 200 && f.n == FOTO_BOYUT && f.yaz_hata == ESP_OK) return ESP_OK;
    printf("[panel] fotograf alinamadi kod=%d bayt=%d yazma=%s (%s)\n", h, f.n, esp_err_to_name(f.yaz_hata), yol);
    return ESP_FAIL;
}

static esp_err_t saat_foto_al(const char *id, const esp_partition_t *b, uint32_t ofs)
{
    char yol[96];
    snprintf(yol, sizeof yol, "/api/badge/wearers/%s/photo", id);
    return foto_indir(yol, b, ofs);
}

/* Ortak kart: saat sahiplerinin listesini (değiştiyse) alır ve kartın hafızasına yazar. Döner: ekrandaki kişi değişti. */
static bool saatler_esitle(void)
{
    char yol[64];
    const char *e = takan_etag();
    if (e[0]) snprintf(yol, sizeof yol, "/api/badge/wearers?since=%s", e);
    else snprintf(yol, sizeof yol, "/api/badge/wearers");
    govde_t g = { .azami = SAAT_GOVDE, .tembel = true };
    int h = istek(yol, NULL, true, &g);
    if (h != 200 || !g.veri || g.n >= g.azami) {
        printf("[panel] saat listesi alinamadi kod=%d bayt=%d%s\n", h, g.n, g.n >= g.azami ? " (cok buyuk)" : "");
        free(g.veri);
        return false;
    }
    cJSON *j = cJSON_Parse(g.veri);
    free(g.veri);
    if (!j) { printf("[panel] saat listesi okunamadi\n"); return false; }
    if (!cJSON_IsTrue(cJSON_GetObjectItem(j, "changed"))) {
        printf("[panel] saat listesi degismedi (%d saat)\n", takan_sayi());
        cJSON_Delete(j);
        return false;
    }
    char etag[17];
    snprintf(etag, sizeof etag, "%s", js(j, "etag") ? js(j, "etag") : "");
    takan_saat_t *s = malloc(sizeof *s);
    if (!s) { cJSON_Delete(j); return false; }
    takan_liste_basla();
    cJSON *w;
    cJSON_ArrayForEach(w, cJSON_GetObjectItem(j, "wearers")) {
        const char *id = js(w, "id"), *ble = js(w, "ble");
        cJSON *v = cJSON_GetObjectItem(w, "version");
        if (!id || strlen(id) != 36 || !ble || (strlen(ble) != 6 && strlen(ble) != 12) || !cJSON_IsNumber(v)) continue;
        memset(s, 0, sizeof *s);
        snprintf(s->id, sizeof s->id, "%s", id);
        snprintf(s->ble, sizeof s->ble, "%s", ble);
        s->surum = (uint32_t)v->valuedouble;
        s->foto = cJSON_IsTrue(cJSON_GetObjectItem(w, "photo"));
        profil_doldur(&s->profil, cJSON_GetObjectItem(w, "profile"));
        takan_liste_ekle(s, saat_foto_al);
    }
    free(s);
    cJSON_Delete(j);
    return takan_liste_bitir(etag);
}

/* Adım (göç 013): kart açılıştan beri saydığını (32 bit) ve açılış kimliğini gönderir; panel bugünün (İstanbul günü)
 * toplamını tutar ve döndürür. Sensörün sayacı 16 bittir: taşma burada 32 bite genişletilir. Sensör yeniden kurulursa
 * (imu baslat) sayaç sıfırdan başlar: toplam aynen devam eder, yalnız fark yeni sayaçtan alınır. */
static void adim_bildir(void)
{
    static char acilis[9];
    static uint32_t toplam, nesil;
    static uint16_t son;
    if (!imu_hazir()) return;
    imu_adim_t a;
    if (imu_adim(&a) != ESP_OK) return;
    if (!acilis[0]) snprintf(acilis, sizeof acilis, "%08lx", (unsigned long)esp_random());
    if (nesil != imu_nesil()) { nesil = imu_nesil(); toplam += a.adim; }
    else toplam += (uint16_t)(a.adim - son);
    son = a.adim;
    char json[64];
    snprintf(json, sizeof json, "{\"boot\":\"%s\",\"count\":%lu}", acilis, (unsigned long)toplam);
    govde_t g = { .azami = 255, .tembel = true };
    int h = istek("/api/badge/steps", json, true, &g);
    cJSON *j = h == 200 && g.veri ? cJSON_Parse(g.veri) : NULL;
    free(g.veri);
    cJSON *t = j ? cJSON_GetObjectItem(j, "today") : NULL;
    if (cJSON_IsNumber(t)) kart_adim_ayarla((int)t->valuedouble);
    printf("[panel] adim bildirildi kod=%d sayac=%lu bugun=%d\n", h, (unsigned long)toplam, cJSON_IsNumber(t) ? (int)t->valuedouble : -1);
    cJSON_Delete(j);
}

esp_err_t panel_esitle(bool zorla)
{
    if (!panel_eslesik()) { printf("[panel] eslesik degil\n"); return ESP_ERR_INVALID_STATE; }
    uint32_t eski = surum_oku();
    char yol[64];
    if (zorla || eski == 0) snprintf(yol, sizeof yol, "/api/badge/profile");
    else snprintf(yol, sizeof yol, "/api/badge/profile?since=%lu", (unsigned long)eski);

    govde_t g = { .azami = 4095, .tembel = true };
    int h = istek(yol, NULL, true, &g);
    if (h == 401) { printf("[panel] anahtar gecersiz (401): kart panelden silinmis olabilir\n"); panel_unut(); free(g.veri); return ESP_FAIL; }
    if (h != 200 || !g.veri) { printf("[panel] profil alinamadi kod=%d\n", h); free(g.veri); return ESP_FAIL; }
    cJSON *j = cJSON_Parse(g.veri);
    free(g.veri);
    if (!j) return ESP_FAIL;
    cJSON *ver = cJSON_GetObjectItem(j, "version");
    uint32_t surum = cJSON_IsNumber(ver) ? (uint32_t)ver->valuedouble : 0;
    bool ortak = cJSON_IsTrue(cJSON_GetObjectItem(j, "shared"));    /* 2026-12-25: ortak kart */
    bool degisti = cJSON_IsTrue(cJSON_GetObjectItem(j, "changed"));
    bool foto = false;
    if (degisti) {
        cJSON *p = cJSON_GetObjectItem(j, "profile");
        for (size_t i = 0; i < sizeof ALAN / sizeof ALAN[0]; i++) {
            const char *v = p ? js(p, ALAN[i]) : NULL;
            kart_alan_yaz(ALAN[i], v ? v : "");
        }
        foto = cJSON_IsTrue(cJSON_GetObjectItem(j, "photo"));
    } else {
        printf("[panel] degisiklik yok (surum %lu)\n", (unsigned long)surum);
    }
    cJSON_Delete(j);

    esp_err_t r = ESP_OK;
    if (degisti) {
        if (foto) {                                             /* doğrudan flash'a (bellekte 15 KB'lık tampon yok) */
            const esp_partition_t *b = kart_foto_sil();
            r = b ? foto_indir("/api/badge/photo", b, 0) : ESP_ERR_NOT_FOUND;
            kart_foto_var(r == ESP_OK);
        } else {
            kart_foto_yaz(NULL, 0);
        }
        if (r != ESP_OK) return r;
        kart_kaydet();
        takan_yenile();
        printf("[panel] yeni surum %lu alindi\n", (unsigned long)surum);
    }

    /* Ortak kart: saat listesi ve "şu an kim takıyor" bildirimi */
    takan_ortak_ayarla(ortak);
    if (ortak) saatler_esitle();
    char b[80];
    if (takan_bildirim(b, sizeof b)) {
        h = istek("/api/badge/wearer", b, true, NULL);
        if (h == 204 || h == 400 || h == 404) takan_bildirildi();          /* 400/404: artık bildirilemez, bırak */
        printf("[panel] takan bildirildi kod=%d\n", h);
    }

    adim_bildir();                                              /* ekrana çizilecekse güncel sayı olsun */

    /* Ekrandaki görüntü eskidiyse (kendi profili, seçili kişi ya da ortak kart değişti) kart basılır. */
    if (!kart_cizim_guncel()) {
        printf("[panel] kart basiliyor\n");
        r = kart_goster();
    }
    if (degisti && r == ESP_OK) {
        surum_yaz(surum);
        char json[40];
        snprintf(json, sizeof json, "{\"version\":%lu}", (unsigned long)surum);
        h = istek("/api/badge/shown", json, true, NULL);
        printf("[panel] ekrandaki surum bildirildi kod=%d\n", h);
    }
    return r;
}
