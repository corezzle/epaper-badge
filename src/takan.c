/* Açıklama: takan.h */
#include "takan.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "host/ble_hs.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"

static const char *TAG = "takan";

#define SAAT_ADI        "NarRTOS Watch"     /* saatin Bluetooth yayınındaki ad (saat yazılımı: ble_service.cpp) */
#define YUVA_BOYUT      0x5000              /* 4 KB başlık + profil, 16 KB fotoğraf */
#define FOTO_OFS        0x1000
#define IMZA            0x54414153u         /* "SAAT" */
#define DILIM_MS        1000
#define GEREKEN_DILIM   3                   /* aynı saat üst üste bu kadar dilim en yakın olmalı */
#define MARJ_DB         5                   /* en yakın saat ikinciden en az bu kadar güçlü olmalı */
#define ESIK_VARSAYILAN (-70)               /* dBm; TAHMİN, sahada "takan esik" ile ayarlanır */
#define NVS_AD          "takan"

/* Flash yuvası (her saat için bir tane). crc: surum'dan sona kadar. Önce fotoğraf, en son başlık yazılır:
 * yazım yarıda kalırsa başlık bozuk/boş kalır ve yuva boş sayılır. */
typedef struct {
    uint32_t imza;
    uint32_t crc;
    uint32_t surum;
    char id[37];
    char ble[13];
    uint8_t foto;
    uint8_t bos[3];
    kart_profil_t profil;
} yuva_t;
_Static_assert(sizeof(yuva_t) <= FOTO_OFS, "yuva başlığı 4 KB'ye sığmalı");

typedef struct { bool dolu, goruldu; uint32_t surum; char id[37]; char ble[13]; char ad[20]; } dizin_t;   /* ad: yalnız günlük için, kısaltılmış */

static const esp_partition_t *s_bolum;
static dizin_t s_dizin[TAKAN_EN_COK];
static int s_aktif = -1;
static bool s_ortak, s_bildir, s_liste_hata, s_liste_degisti;
static char s_etag[17];
static int8_t s_esik = ESIK_VARSAYILAN;
static kart_profil_t s_kisi;                /* çizilen kişi (boş bant alanları kartın kendi profilinden) */

static int64_t ms(void) { return esp_timer_get_time() / 1000; }

/* ── NVS ─────────────────────────────────────────────────────────────────── */

static void nvs_str(const char *k, const char *v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_AD, NVS_READWRITE, &h) != ESP_OK) return;
    if (v) nvs_set_str(h, k, v); else nvs_erase_key(h, k);
    nvs_commit(h);
    nvs_close(h);
}

static void nvs_u8(const char *k, uint8_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_AD, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, k, v);
    nvs_commit(h);
    nvs_close(h);
}

/* ── yuvalar ─────────────────────────────────────────────────────────────── */

static uint32_t yuva_crc(const yuva_t *y)
{
    return esp_rom_crc32_le(0, (const uint8_t *)&y->surum, sizeof(yuva_t) - offsetof(yuva_t, surum));
}

static bool yuva_oku(int i, yuva_t *y)
{
    if (!s_bolum || esp_partition_read(s_bolum, (size_t)i * YUVA_BOYUT, y, sizeof *y) != ESP_OK) return false;
    return y->imza == IMZA && y->crc == yuva_crc(y) && y->id[36] == 0 && y->ble[12] == 0;
}

static void dizin_doldur(int i, const yuva_t *y)
{
    dizin_t *d = &s_dizin[i];
    d->dolu = true;
    d->surum = y->surum;
    memcpy(d->id, y->id, sizeof d->id);
    memcpy(d->ble, y->ble, sizeof d->ble);
    strlcpy(d->ad, y->profil.ad, sizeof d->ad);          /* yalnız günlük için, kısaltılabilir */
}

static int bul(const char *id)
{
    for (int i = 0; i < TAKAN_EN_COK; i++)
        if (s_dizin[i].dolu && !strcmp(s_dizin[i].id, id)) return i;
    return -1;
}

static uint32_t fnv(const void *v, size_t n, uint32_t h)
{
    const uint8_t *p = v;
    while (n--) { h ^= *p++; h *= 16777619u; }
    return h;
}

/* Seçili kişiyi kart çizimine bildirir. Ekrandakiyle aynı içerik aynı damgayı verir (kart_cizim_guncel). */
static void kisi_hazirla(void)
{
    if (!s_ortak || s_aktif < 0) { kart_kisi_ayarla(NULL, NULL, 0, 0); return; }
    yuva_t *y = malloc(sizeof *y);
    if (!y || !yuva_oku(s_aktif, y)) {
        ESP_LOGW(TAG, "secili yuva okunamadi (%d)", s_aktif);
        free(y);
        s_aktif = -1;
        kart_kisi_ayarla(NULL, NULL, 0, 0);
        return;
    }
    s_kisi = y->profil;
    s_kisi.foto = y->foto;
    /* Üst bant (etkinlik / alt başlık / yer) saat sahibinde boşsa kartın kendi değeri kalır (ör. şirket adı). */
    const kart_profil_t *k = kart_profil();
    if (!s_kisi.etkinlik[0]) memcpy(s_kisi.etkinlik, k->etkinlik, sizeof s_kisi.etkinlik);
    if (!s_kisi.alt[0])      memcpy(s_kisi.alt, k->alt, sizeof s_kisi.alt);
    if (!s_kisi.yer[0])      memcpy(s_kisi.yer, k->yer, sizeof s_kisi.yer);
    uint32_t d = fnv(&s_kisi, sizeof s_kisi, 2166136261u);
    d = fnv(&y->surum, sizeof y->surum, d);
    kart_kisi_ayarla(&s_kisi, s_bolum, (uint32_t)s_aktif * YUVA_BOYUT + FOTO_OFS, d);
    free(y);
}

static void aktif_sec(int i)
{
    s_aktif = i;
    nvs_str("aktif", i >= 0 ? s_dizin[i].id : NULL);
    s_bildir = true;
    nvs_u8("bildir", 1);
    kisi_hazirla();
}

/* ── genel ───────────────────────────────────────────────────────────────── */

esp_err_t takan_baslat(void)
{
    s_bolum = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x41, "saatler");
    if (!s_bolum) ESP_LOGW(TAG, "saatler bolumu yok (bolum tablosu eski?): ortak kart calismaz");
    char aktif[40] = "";
    nvs_handle_t h;
    if (nvs_open(NVS_AD, NVS_READONLY, &h) == ESP_OK) {
        uint8_t u = 0; int8_t e; size_t n;
        if (nvs_get_u8(h, "ortak", &u) == ESP_OK) s_ortak = u;
        if (nvs_get_u8(h, "bildir", &u) == ESP_OK) s_bildir = u;
        if (nvs_get_i8(h, "esik", &e) == ESP_OK) s_esik = e;
        n = sizeof s_etag; if (nvs_get_str(h, "etag", s_etag, &n) != ESP_OK) s_etag[0] = 0;
        n = sizeof aktif; nvs_get_str(h, "aktif", aktif, &n);
        nvs_close(h);
    }
    yuva_t *y = malloc(sizeof *y);
    if (!y) return ESP_ERR_NO_MEM;
    for (int i = 0; i < TAKAN_EN_COK; i++) {
        memset(&s_dizin[i], 0, sizeof s_dizin[i]);
        if (yuva_oku(i, y)) dizin_doldur(i, y);
    }
    free(y);
    s_aktif = aktif[0] ? bul(aktif) : -1;
    kisi_hazirla();
    printf("[takan] ortak=%d saat=%d secili=%s esik=%d dBm\n", s_ortak, takan_sayi(),
           s_aktif >= 0 ? s_dizin[s_aktif].ad : "-", s_esik);
    return ESP_OK;
}

bool takan_ortak(void)  { return s_ortak; }
bool takan_aktif(void)  { return s_ortak && s_aktif >= 0; }
const char *takan_etag(void) { return s_etag; }

int takan_sayi(void)
{
    int n = 0;
    for (int i = 0; i < TAKAN_EN_COK; i++) n += s_dizin[i].dolu;
    return n;
}

bool takan_ortak_ayarla(bool ortak)
{
    if (ortak == s_ortak) return false;
    s_ortak = ortak;
    nvs_u8("ortak", ortak);
    printf("[takan] ortak kart %s\n", ortak ? "ACILDI" : "KAPANDI");
    if (ortak) return false;
    bool vardi = s_aktif >= 0;
    s_aktif = -1;
    nvs_str("aktif", NULL);
    s_bildir = false;                       /* panel kapatırken takanı kendisi temizler */
    nvs_u8("bildir", 0);
    kisi_hazirla();
    return vardi;
}

/* ── liste eşitlemesi ────────────────────────────────────────────────────── */

void takan_liste_basla(void)
{
    s_liste_hata = s_liste_degisti = false;
    for (int i = 0; i < TAKAN_EN_COK; i++) s_dizin[i].goruldu = false;
}

esp_err_t takan_liste_ekle(const takan_saat_t *s, takan_foto_al_t foto_al)
{
    if (!s_bolum) { s_liste_hata = true; return ESP_ERR_NOT_FOUND; }
    int i = bul(s->id);
    if (i >= 0 && s_dizin[i].surum == s->surum && !strcmp(s_dizin[i].ble, s->ble)) {
        s_dizin[i].goruldu = true;          /* değişmemiş */
        return ESP_OK;
    }
    if (i < 0)
        for (int j = 0; j < TAKAN_EN_COK && i < 0; j++)
            if (!s_dizin[j].dolu && !s_dizin[j].goruldu) i = j;
    if (i < 0) { ESP_LOGW(TAG, "yer yok (en cok %d saat)", TAKAN_EN_COK); s_liste_hata = true; return ESP_ERR_NO_MEM; }

    /* Yuva silinir, fotoğraf doğrudan flash'a iner (bellekte 15 KB'lık tampon yok), başlık en son yazılır.
     * İndirme olmazsa yuva boş kalır; etag saklanmadığı için bir sonraki eşitlemede yeniden denenir. */
    size_t ofs = (size_t)i * YUVA_BOYUT;
    if (i == s_aktif) s_liste_degisti = true;
    memset(&s_dizin[i], 0, sizeof s_dizin[i]);
    esp_err_t r = esp_partition_erase_range(s_bolum, ofs, YUVA_BOYUT);
    if (r == ESP_OK && s->foto) r = foto_al(s->id, s_bolum, ofs + FOTO_OFS);
    if (r != ESP_OK) { ESP_LOGW(TAG, "yuva %d: %s", i, esp_err_to_name(r)); s_liste_hata = true; return r; }
    yuva_t *y = calloc(1, sizeof *y);
    if (!y) { s_liste_hata = true; return ESP_ERR_NO_MEM; }
    y->imza = IMZA;
    y->surum = s->surum;
    snprintf(y->id, sizeof y->id, "%s", s->id);
    snprintf(y->ble, sizeof y->ble, "%s", s->ble);
    y->foto = s->foto;
    y->profil = s->profil;
    y->profil.foto = y->foto;
    y->crc = yuva_crc(y);

    r = esp_partition_write(s_bolum, ofs, y, sizeof *y);
    if (r != ESP_OK) {
        ESP_LOGE(TAG, "yuva %d yazilamadi: %s", i, esp_err_to_name(r));
        s_liste_hata = true;
        free(y);
        return r;
    }
    dizin_doldur(i, y);
    s_dizin[i].goruldu = true;
    printf("[takan] saat %s ble=%s surum=%lu ad='%s' foto=%d (yuva %d)\n", y->id, y->ble, (unsigned long)y->surum,
           y->profil.ad, y->foto, i);
    free(y);
    return ESP_OK;
}

bool takan_liste_bitir(const char *etag)
{
    if (!s_liste_hata) {
        for (int i = 0; i < TAKAN_EN_COK; i++) {
            if (!s_dizin[i].dolu || s_dizin[i].goruldu) continue;
            printf("[takan] saat listeden cikti: %s '%s'\n", s_dizin[i].id, s_dizin[i].ad);
            if (s_bolum) esp_partition_erase_range(s_bolum, (size_t)i * YUVA_BOYUT, FOTO_OFS);
            memset(&s_dizin[i], 0, sizeof s_dizin[i]);
            if (i == s_aktif) {
                s_aktif = -1;
                nvs_str("aktif", NULL);
                s_bildir = true;            /* panele "artık kimse" */
                nvs_u8("bildir", 1);
                s_liste_degisti = true;
            }
        }
        snprintf(s_etag, sizeof s_etag, "%s", etag ? etag : "");
        nvs_str("etag", s_etag);
    } else {
        printf("[takan] liste eksik alindi: bir sonraki eşitlemede yeniden denenecek\n");
    }
    if (s_liste_degisti) kisi_hazirla();
    printf("[takan] liste: %d saat\n", takan_sayi());
    return s_liste_degisti;
}

/* ── Bluetooth tarama (yalnız dinleme) ───────────────────────────────────── */

typedef struct { uint8_t a[6]; int8_t rssi; } ornek_t;
static QueueHandle_t s_ornekler;
static SemaphoreHandle_t s_hazir;

static void ble_eszamanlandi(void) { xSemaphoreGive(s_hazir); }

static void ble_gorevi(void *arg)
{
    nimble_port_run();                      /* nimble_port_stop ile döner */
    nimble_port_freertos_deinit();
}

static int kesif(struct ble_gap_event *e, void *arg)
{
    if (e->type != BLE_GAP_EVENT_DISC) return 0;
    struct ble_hs_adv_fields f;
    if (ble_hs_adv_parse_fields(&f, e->disc.data, e->disc.length_data) != 0) return 0;
    if (!f.name || f.name_len != sizeof SAAT_ADI - 1 || memcmp(f.name, SAAT_ADI, f.name_len)) return 0;
    ornek_t o;
    memcpy(o.a, e->disc.addr.val, 6);
    o.rssi = e->disc.rssi;
    xQueueSend(s_ornekler, &o, 0);
    return 0;
}

static void ble_kapat(void)
{
    if (nimble_port_stop() == 0) nimble_port_deinit();
}

static esp_err_t ble_ac(void)
{
    if (!s_hazir) s_hazir = xSemaphoreCreateBinary();
    if (!s_ornekler) s_ornekler = xQueueCreate(96, sizeof(ornek_t));
    if (!s_hazir || !s_ornekler) return ESP_ERR_NO_MEM;
    xQueueReset(s_ornekler);
    xSemaphoreTake(s_hazir, 0);
    esp_err_t r = nimble_port_init();
    if (r != ESP_OK) return r;
    ble_hs_cfg.sync_cb = ble_eszamanlandi;
    nimble_port_freertos_init(ble_gorevi);
    if (xSemaphoreTake(s_hazir, pdMS_TO_TICKS(3000)) != pdTRUE) { ble_kapat(); return ESP_ERR_TIMEOUT; }
    return ESP_OK;
}

/* Adres (NimBLE: val[0] en düşük bayt) → listedeki yuva; yoksa -1. Liste adresi 12 ya da 6 (son 3 bayt) onaltılık. */
static int eslestir(const uint8_t a[6], char hex[13])
{
    snprintf(hex, 13, "%02x%02x%02x%02x%02x%02x", a[5], a[4], a[3], a[2], a[1], a[0]);
    for (int i = 0; i < TAKAN_EN_COK; i++) {
        const dizin_t *d = &s_dizin[i];
        if (!d->dolu) continue;
        size_t n = strlen(d->ble);
        if ((n == 12 && !strcmp(d->ble, hex)) || (n == 6 && !strcmp(d->ble, hex + 6))) return i;
    }
    return -1;
}

bool takan_tara(int sure_ms)
{
    if (!s_ortak) { printf("[takan] ortak kart degil: tarama yok\n"); return false; }
    if (!takan_sayi()) { printf("[takan] listede saat yok: tarama yok\n"); return false; }
    int64_t t0 = ms();
    esp_err_t r = ble_ac();
    if (r != ESP_OK) { printf("[takan] bluetooth acilamadi: %s\n", esp_err_to_name(r)); return false; }
    struct ble_gap_disc_params dp = { .itvl = 48, .window = 48, .passive = 1, .filter_duplicates = 0 };  /* 30 ms, sürekli */
    int rc = ble_gap_disc(BLE_OWN_ADDR_PUBLIC, sure_ms + 200, &dp, kesif, NULL);
    if (rc != 0) { printf("[takan] tarama baslatilamadi rc=%d\n", rc); ble_kapat(); return false; }

    static int16_t en[TAKAN_EN_COK];
    char yabanci[6][13]; int yn = 0;
    int onceki = -1, ardisik = 0, karar = -1, dilim = 0, ornek = 0;
    for (int i = 0; i < TAKAN_EN_COK; i++) en[i] = INT16_MIN;
    int64_t dilim_son = ms() + DILIM_MS, bitis = ms() + sure_ms;
    for (;;) {
        int64_t t = ms();
        if (t >= dilim_son) {
            int b = -1, b2 = -1;
            for (int i = 0; i < TAKAN_EN_COK; i++) {
                if (en[i] == INT16_MIN) continue;
                if (b < 0 || en[i] > en[b]) { b2 = b; b = i; }
                else if (b2 < 0 || en[i] > en[b2]) b2 = i;
            }
            int aday = (b >= 0 && en[b] >= s_esik && (b2 < 0 || en[b] - en[b2] >= MARJ_DB)) ? b : -1;
            ardisik = aday >= 0 ? (aday == onceki ? ardisik + 1 : 1) : 0;
            onceki = aday;
            dilim++;
            if (b >= 0)
                printf("[takan] dilim %d: en yakin %s '%s' %d dBm, ikinci %d dBm%s (%d/%d)\n", dilim, s_dizin[b].ble, s_dizin[b].ad,
                       en[b], b2 >= 0 ? en[b2] : 0, aday >= 0 ? "" : en[b] < s_esik ? " ESIGIN ALTINDA" : " FARK AZ",
                       ardisik, GEREKEN_DILIM);
            else printf("[takan] dilim %d: listedeki saat gorulmedi\n", dilim);
            for (int i = 0; i < TAKAN_EN_COK; i++) en[i] = INT16_MIN;
            dilim_son += DILIM_MS;
            if (ardisik >= GEREKEN_DILIM) { karar = aday; break; }
        }
        if (t >= bitis) break;
        ornek_t o;
        if (xQueueReceive(s_ornekler, &o, pdMS_TO_TICKS(40)) != pdTRUE) continue;
        ornek++;
        char hex[13];
        int i = eslestir(o.a, hex);
        if (i >= 0) { if (o.rssi > en[i]) en[i] = o.rssi; continue; }
        bool yazildi = false;
        for (int k = 0; k < yn; k++) if (!strcmp(yabanci[k], hex)) yazildi = true;
        if (!yazildi && yn < 6) {
            memcpy(yabanci[yn++], hex, 13);
            printf("[takan] listede olmayan saat %s %d dBm (panelde Bluetooth adresi olarak girilebilir)\n", hex, o.rssi);
        }
    }
    ble_gap_disc_cancel();
    ble_kapat();
    printf("[takan] tarama bitti %lld ms, %d yayin\n", ms() - t0, ornek);

    if (karar < 0) { printf("[takan] karar yok: ekrandaki kisi kaliyor\n"); return false; }
    if (karar == s_aktif) { printf("[takan] ayni kisi: '%s'\n", s_dizin[karar].ad); return false; }
    printf("[takan] KISI DEGISTI: '%s' (%s)\n", s_dizin[karar].ad, s_dizin[karar].ble);
    aktif_sec(karar);
    return true;
}

void takan_yenile(void) { if (s_aktif >= 0) kisi_hazirla(); }

bool takan_birak(void)
{
    if (s_aktif < 0) return false;
    aktif_sec(-1);
    return true;
}

/* ── panele bildirim ─────────────────────────────────────────────────────── */

bool takan_bildirim(char *json, int n)
{
    if (!s_bildir || !s_ortak) return false;
    if (s_aktif >= 0) snprintf(json, n, "{\"watch_id\":\"%s\"}", s_dizin[s_aktif].id);
    else snprintf(json, n, "{\"watch_id\":null}");
    return true;
}

void takan_bildirildi(void) { s_bildir = false; nvs_u8("bildir", 0); }

/* ── konsol ──────────────────────────────────────────────────────────────── */

int takan_komut(int argc, char **argv)
{
    const char *a = argc > 1 ? argv[1] : "durum";
    if (!strcmp(a, "durum")) {
        printf("[takan] durum ortak=%d saat=%d secili='%s' esik=%d dBm marj=%d dB dilim=%dx%d ms etag=%s bildirilecek=%d bolum=%d\n",
               s_ortak, takan_sayi(), s_aktif >= 0 ? s_dizin[s_aktif].ad : "-", s_esik, MARJ_DB, GEREKEN_DILIM, DILIM_MS,
               s_etag[0] ? s_etag : "-", s_bildir, s_bolum != NULL);
    } else if (!strcmp(a, "liste")) {
        for (int i = 0; i < TAKAN_EN_COK; i++)
            if (s_dizin[i].dolu)
                printf("[takan] %2d %s ble=%s surum=%lu ad='%s'%s\n", i, s_dizin[i].id, s_dizin[i].ble,
                       (unsigned long)s_dizin[i].surum, s_dizin[i].ad, i == s_aktif ? " (SECILI)" : "");
        printf("[takan] liste %d saat\n", takan_sayi());
    } else if (!strcmp(a, "esik") && argc > 2) {
        int e = atoi(argv[2]);
        if (e > -20 || e < -110) { printf("[takan] esik -110 ile -20 dBm arasinda olmali\n"); return 1; }
        s_esik = (int8_t)e;
        nvs_handle_t h;
        if (nvs_open(NVS_AD, NVS_READWRITE, &h) == ESP_OK) { nvs_set_i8(h, "esik", s_esik); nvs_commit(h); nvs_close(h); }
        printf("[takan] esik %d dBm\n", s_esik);
    } else {
        printf("kullanım: takan durum | liste | tara [ms] | esik <dBm> | birak\n");
        return 1;
    }
    return 0;
}
