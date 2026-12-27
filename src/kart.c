/* Açıklama: kart.h */
#include "kart.h"
#include "pmic.h"
#include "iz.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "esp_log.h"
#include "esp_check.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "lvgl.h"
#include "epd_ssd1677.h"
#include "yazi/ttf_fonts.h"

static const char *TAG = "kart";

static kart_profil_t s_p;
static uint32_t s_surum, s_cizilen;
static int  s_yon;
static bool s_gri_ters;
static const esp_partition_t *s_foto_bolum;

/* Ekrana çizilen kişi (2026-12-25, ortak kart): varsayılan kartın kendi profili (s_p, foto bölümü 0. bayt).
 * Ortak kartta takan saatin sahibi seçilince takan.c başka bir profil ve fotoğraf yeri verir. Damga, ekrandaki
 * görüntünün hangi içerik olduğunu söyler: kendi profili için s_surum, kişi için takan.c'nin verdiği (üst bit 1). */
static const kart_profil_t *s_g = &s_p;
static const esp_partition_t *s_g_bolum;
static uint32_t s_g_ofs, s_g_damga;
static uint32_t damga(void) { return s_g == &s_p ? s_surum : s_g_damga; }

static lv_display_t *s_disp;
static uint8_t s_lvbuf[KART_W * 32] __attribute__((aligned(4)));   /* LVGL şerit tamponu (L8) */
static uint8_t s_gri[EPD_BOYUT * 2];                                /* panel karesi, 2 bit/piksel */

/* ── profil ──────────────────────────────────────────────────────────────── */

typedef struct { const char *anahtar; size_t ofs; const char *varsayilan; } alan_t;
#define A(k, v) { #k, offsetof(kart_profil_t, k), v }
static const alan_t ALANLAR[] = {
    A(ad, ""), A(sirket, ""), A(unvan, ""), A(tel, ""), A(eposta, ""), A(web, ""),
    A(etkinlik, "HASAT 2026"),
    A(alt, "Türkiye'nin Teknoloji Hasadı"),
    A(yer, "Teknopark İstanbul"),
    A(qr, ""),
};
#define ALAN_SAYISI (sizeof ALANLAR / sizeof ALANLAR[0])

static char *alan_ptr(const alan_t *a) { return (char *)&s_p + a->ofs; }

static void profil_yukle(void)
{
    nvs_handle_t h;
    bool acik = nvs_open("kart", NVS_READONLY, &h) == ESP_OK;
    for (size_t i = 0; i < ALAN_SAYISI; i++) {
        size_t n = KART_ALAN_MAX;
        char *p = alan_ptr(&ALANLAR[i]);
        if (!acik || nvs_get_str(h, ALANLAR[i].anahtar, p, &n) != ESP_OK)
            snprintf(p, KART_ALAN_MAX, "%s", ALANLAR[i].varsayilan);
    }
    uint8_t u8 = 0;
    if (acik) {
        if (nvs_get_u8(h, "foto", &u8) == ESP_OK) s_p.foto = u8;
        nvs_get_u32(h, "surum", &s_surum);
        nvs_get_u32(h, "cizilen", &s_cizilen);
        if (nvs_get_u8(h, "yon", &u8) == ESP_OK) s_yon = u8;
        if (nvs_get_u8(h, "griters", &u8) == ESP_OK) s_gri_ters = u8;
        nvs_close(h);
    }
}

static esp_err_t nvs_u8(const char *k, uint8_t v)
{
    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open("kart", NVS_READWRITE, &h), TAG, "nvs");
    esp_err_t r = nvs_set_u8(h, k, v);
    if (r == ESP_OK) r = nvs_commit(h);
    nvs_close(h);
    return r;
}

static esp_err_t nvs_u32(const char *k, uint32_t v)
{
    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open("kart", NVS_READWRITE, &h), TAG, "nvs");
    esp_err_t r = nvs_set_u32(h, k, v);
    if (r == ESP_OK) r = nvs_commit(h);
    nvs_close(h);
    return r;
}

esp_err_t kart_kaydet(void)
{
    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open("kart", NVS_READWRITE, &h), TAG, "nvs");
    esp_err_t r = ESP_OK;
    for (size_t i = 0; i < ALAN_SAYISI && r == ESP_OK; i++)
        r = nvs_set_str(h, ALANLAR[i].anahtar, alan_ptr(&ALANLAR[i]));
    if (r == ESP_OK) r = nvs_set_u8(h, "foto", s_p.foto);
    if (r == ESP_OK) r = nvs_set_u32(h, "surum", ++s_surum);
    if (r == ESP_OK) r = nvs_commit(h);
    nvs_close(h);
    return r;
}

esp_err_t kart_alan_yaz(const char *anahtar, const char *deger)
{
    for (size_t i = 0; i < ALAN_SAYISI; i++)
        if (!strcmp(anahtar, ALANLAR[i].anahtar)) {
            snprintf(alan_ptr(&ALANLAR[i]), KART_ALAN_MAX, "%s", deger);
            return ESP_OK;
        }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t kart_foto_yaz(const uint8_t *veri, size_t n)
{
    ESP_RETURN_ON_FALSE(s_foto_bolum, ESP_ERR_NOT_FOUND, TAG, "foto bölümü yok");
    if (n == 0) { s_p.foto = false; return ESP_OK; }
    ESP_RETURN_ON_FALSE(n == FOTO_BOYUT, ESP_ERR_INVALID_SIZE, TAG, "foto %u bayt, beklenen %d", (unsigned)n, FOTO_BOYUT);
    ESP_RETURN_ON_ERROR(esp_partition_erase_range(s_foto_bolum, 0, 0x4000), TAG, "silme");
    ESP_RETURN_ON_ERROR(esp_partition_write(s_foto_bolum, 0, veri, n), TAG, "yazma");
    s_p.foto = true;
    return ESP_OK;
}

/* Panelden akışla indirme (2026-12-25): önce bölüm silinir, veri doğrudan yazılır, sonra var/yok işaretlenir. */
const esp_partition_t *kart_foto_sil(void)
{
    if (!s_foto_bolum || esp_partition_erase_range(s_foto_bolum, 0, 0x4000) != ESP_OK) return NULL;
    s_p.foto = false;
    return s_foto_bolum;
}
void kart_foto_var(bool var) { s_p.foto = var; }

kart_profil_t *kart_profil(void)     { return &s_p; }
bool kart_profil_var(void)           { return s_p.ad[0] != 0; }
bool kart_cizim_guncel(void)         { return damga() == s_cizilen; }

void kart_kisi_ayarla(const kart_profil_t *p, const esp_partition_t *foto_bolum, uint32_t foto_ofs, uint32_t dmg)
{
    if (!p) { s_g = &s_p; s_g_bolum = NULL; s_g_ofs = 0; s_g_damga = 0; return; }
    s_g = p; s_g_bolum = foto_bolum; s_g_ofs = foto_ofs; s_g_damga = dmg | 0x80000000u;
}
void kart_cizim_gecersiz(void)       { s_cizilen = 0; nvs_u32("cizilen", 0); }   /* açılışta kart yeniden çizilsin */
int  kart_yon(void)                  { return s_yon; }
bool kart_gri_ters(void)             { return s_gri_ters; }
void kart_yon_ayarla(int yon)        { s_yon = yon ? 1 : 0; nvs_u8("yon", s_yon); }
void kart_gri_ters_ayarla(bool t)    { s_gri_ters = t; nvs_u8("griters", t); }

/* ── metin yardımcıları ──────────────────────────────────────────────────── */

void kart_tr_buyuk(const char *g, char *c, size_t n)
{
    size_t o = 0;
    const unsigned char *s = (const unsigned char *)g;
    while (*s && o + 3 < n) {
        if (*s == 'i')                       { c[o++] = 0xC4; c[o++] = 0xB0; s++; }          /* i → İ */
        else if (*s >= 'a' && *s <= 'z')     { c[o++] = (char)(*s - 32); s++; }
        else if (s[0] == 0xC4 && s[1] == 0xB1) { c[o++] = 'I'; s += 2; }                     /* ı → I */
        else if (s[0] == 0xC3 && (s[1] == 0xA7 || s[1] == 0xB6 || s[1] == 0xBC ||
                                  s[1] == 0xA2 || s[1] == 0xAE || s[1] == 0xBB)) {           /* ç ö ü â î û */
            c[o++] = (char)0xC3; c[o++] = (char)(s[1] - 0x20); s += 2;
        }
        else if ((s[0] == 0xC4 || s[0] == 0xC5) && s[1] == 0x9F) {                         /* ğ ş */
            c[o++] = (char)s[0]; c[o++] = (char)0x9E; s += 2;
        }
        else c[o++] = (char)*s++;
    }
    c[o] = 0;
}

/* vCard değerinde , ; \\ kaçışlanır */
static int vc_kacis(char *b, size_t n, int o, const char *v)
{
    for (; *v && o + 3 < (int)n; v++) {
        if (*v == ',' || *v == ';' || *v == '\\') b[o++] = '\\';
        b[o++] = *v;
    }
    b[o] = 0;
    return o;
}

static int vc_ekle(char *b, size_t n, int o, const char *on, const char *v)
{
    if (!v[0] || o >= (int)n - 8) return o;
    o += snprintf(b + o, n - o, "%s", on);
    o = vc_kacis(b, n, o, v);
    o += snprintf(b + o, n - o, "\r\n");
    return o;
}

static int vcard_yap(const kart_profil_t *g, char *b, size_t n)
{
    /* Soyad = son kelime */
    char ad[KART_ALAN_MAX], soyad[KART_ALAN_MAX] = "";
    snprintf(ad, sizeof ad, "%s", g->ad);
    char *bosluk = strrchr(ad, ' ');
    if (bosluk) { snprintf(soyad, sizeof soyad, "%s", bosluk + 1); *bosluk = 0; }

    int o = snprintf(b, n, "BEGIN:VCARD\r\nVERSION:3.0\r\nN:");
    o = vc_kacis(b, n, o, soyad[0] ? soyad : ad);
    o += snprintf(b + o, n - o, ";");
    if (soyad[0]) o = vc_kacis(b, n, o, ad);
    o += snprintf(b + o, n - o, ";;;\r\n");
    o = vc_ekle(b, n, o, "FN:", g->ad);
    o = vc_ekle(b, n, o, "ORG:", g->sirket);
    o = vc_ekle(b, n, o, "TITLE:", g->unvan);
    o = vc_ekle(b, n, o, "TEL;TYPE=CELL:", g->tel);
    o = vc_ekle(b, n, o, "EMAIL:", g->eposta);
    o = vc_ekle(b, n, o, "URL:", g->web);
    o += snprintf(b + o, n - o, "END:VCARD\r\n");
    return o;
}

int kart_vcard(char *b, size_t n) { return vcard_yap(&s_p, b, n); }

/* ── LVGL → 2 bitlik panel karesi ───────────────────────────────────────── */

static inline void gri_yaz(int lx, int ly, uint8_t g)
{
    if (lx < 0 || ly < 0 || lx >= KART_W || ly >= KART_H) return;
    int px, py;
    /* 2026-12-23: panelin kaynak (X) yönü RAM sırasının tersi; ilk eşleme dikeyde aynalı çıktı (fotoğraf).
     * yon 0: FPC kuyruğu üstte, düz okunur. yon 1: 180° (FPC altta). */
    if (s_yon == 0) { px = EPD_W - 1 - ly;  py = EPD_H - 1 - lx; }
    else            { px = ly;              py = lx; }
    if (s_gri_ters) g = 3 - g;
    uint8_t *b = &s_gri[py * (EPD_SATIR * 2) + (px >> 2)];
    int sh = 6 - 2 * (px & 3);
    *b = (uint8_t)((*b & ~(3 << sh)) | (g << sh));
}

static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    int w = lv_area_get_width(a);
    uint32_t stride = lv_draw_buf_width_to_stride(w, LV_COLOR_FORMAT_L8);
    for (int y = a->y1; y <= a->y2; y++) {
        const uint8_t *s = px + (y - a->y1) * stride;
        for (int x = a->x1; x <= a->x2; x++)
            gri_yaz(x, y, (uint8_t)((s[x - a->x1] * 3 + 127) / 255));
    }
    lv_display_flush_ready(d);
}

static uint32_t tik(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

esp_err_t kart_baslat(void)
{
    esp_err_t r = nvs_flash_init();
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        r = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(r, TAG, "nvs_flash_init");
    s_foto_bolum = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "foto");
    if (!s_foto_bolum) ESP_LOGW(TAG, "foto bölümü yok (bölüm tablosu eski?)");
    profil_yukle();

    lv_init();
    lv_tick_set_cb(tik);
    s_disp = lv_display_create(KART_W, KART_H);
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_L8);
    lv_display_set_buffers(s_disp, s_lvbuf, NULL, sizeof s_lvbuf, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(s_disp, flush);
    ESP_LOGI(TAG, "profil: ad='%s' foto=%d surum=%lu cizilen=%lu yon=%d griters=%d", s_p.ad, s_p.foto,
             (unsigned long)s_surum, (unsigned long)s_cizilen, s_yon, s_gri_ters);
    return ESP_OK;
}

/* ── çizim yardımcıları ──────────────────────────────────────────────────── */

#define YAZI_MAX 12
static lv_font_t *s_yazilar[YAZI_MAX];
static int s_yazi_n;

static lv_font_t *yazi(bool kalin, int px)
{
    lv_font_t *f = lv_tiny_ttf_create_data_ex(kalin ? ttf_nar_semibold : ttf_nar_medium,
                                              kalin ? ttf_nar_semibold_size : ttf_nar_medium_size,
                                              px, LV_FONT_KERNING_NONE, 8);
    if (f && s_yazi_n < YAZI_MAX) s_yazilar[s_yazi_n++] = f;
    return f;
}

/* Metni tek satırda gen genişliğine sığdıran yazı tipi (bas px'ten başlar, en az min px). */
static lv_font_t *sigdir(const char *t, bool kalin, int bas, int min, int gen)
{
    lv_font_t *f = lv_tiny_ttf_create_data_ex(kalin ? ttf_nar_semibold : ttf_nar_medium,
                                              kalin ? ttf_nar_semibold_size : ttf_nar_medium_size,
                                              bas, LV_FONT_KERNING_NONE, 8);
    lv_point_t s;
    lv_text_get_size(&s, t, f, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_tiny_ttf_destroy(f);
    int px = bas;
    if (s.x > gen) px = bas * gen / s.x;
    if (px < min) px = min;
    return yazi(kalin, px);
}

static void yazilari_birak(void)
{
    for (int i = 0; i < s_yazi_n; i++) lv_tiny_ttf_destroy(s_yazilar[i]);
    s_yazi_n = 0;
}

static lv_obj_t *etiket(lv_obj_t *p, const char *t, const lv_font_t *f, bool beyaz,
                        int x, int y, int w, lv_text_align_t hiza)
{
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, w);
    lv_label_set_text(l, t);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, beyaz ? lv_color_white() : lv_color_black(), 0);
    lv_obj_set_style_text_align(l, hiza, 0);
    lv_obj_set_pos(l, x, y);
    return l;
}

static lv_obj_t *kutu(lv_obj_t *p, int x, int y, int w, int h, uint8_t gri, int kenar)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    if (gri != 0xFF || kenar == 0) {
        lv_obj_set_style_bg_color(o, lv_color_make(gri, gri, gri), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    }
    if (kenar) {
        lv_obj_set_style_border_width(o, kenar, 0);
        lv_obj_set_style_border_color(o, lv_color_black(), 0);
        lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    }
    return o;
}

static lv_obj_t *ekran_hazirla(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    return scr;
}

static lv_obj_t *qr(lv_obj_t *p, const char *veri, int x, int y, int boy)
{
    lv_obj_t *q = lv_qrcode_create(p);
    lv_qrcode_set_size(q, boy);
    lv_qrcode_set_dark_color(q, lv_color_black());
    lv_qrcode_set_light_color(q, lv_color_white());
    if (lv_qrcode_update(q, veri, strlen(veri)) != LV_RESULT_OK)
        ESP_LOGW(TAG, "QR üretilemedi (%u bayt)", (unsigned)strlen(veri));
    lv_obj_set_pos(q, x, y);
    return q;
}

static esp_err_t bas(void)
{
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(s_disp);
    return ESP_OK;
}

static esp_err_t panele_gonder(void)
{
    iz("cizim basladi");
    esp_err_t r = epd_uyandir(EPD_KIP_GRI4);
    if (r == ESP_OK) r = epd_gri4_goster(s_gri);
    epd_uyu();
    iz("cizim bitti");
    return r;
}

static void ekran_bitir(void)
{
    lv_obj_clean(lv_screen_active());
    yazilari_birak();
}

/* ── yaka kartı ──────────────────────────────────────────────────────────── */

#define FX 128      /* fotoğraf sol üst */
#define FY 140

/* Pil göstergesi: çerçeveli pil simgesi + "%85" (şarjda "· şarj", pil yoksa "USB"). */
static int s_pil_cizilen = -1;
static bool s_kapali;                   /* kapanırken çizim: pilin yanında "Kapalı" */
int kart_pil_cizilen(void) { return s_pil_cizilen; }
static int s_pil_durum = -1;
static int s_adim_bugun = -1;           /* panelin son bildirdiği bugünkü adım */
static int s_adim_cizilen = -1;         /* son tam çizimde ekrana konan; pil köşesi yenilenince aynısı yazılır */
void kart_adim_ayarla(int bugun) { s_adim_bugun = bugun; }
int kart_pil_durum_cizilen(void) { return s_pil_durum; }

int kart_pil_durumu(void)
{
    pmic_pil_t p;
    if (pmic_pil(&p) != ESP_OK) return -1;
    return !p.var ? 0 : p.sarj ? 2 : 1;
}

int kart_pil_yuzde(void)
{
    pmic_pil_t p;
    if (pmic_pil(&p) != ESP_OK || !p.var) return -1;
    int y = p.yuzde;
    if (y == 0 && p.mv > 3500) y = (p.mv - 3300) * 100 / 900;   /* gösterge henüz hesaplamadıysa gerilimden */
    return y < 0 ? 0 : y > 100 ? 100 : y;
}

static void pil_ciz(lv_obj_t *scr, int x, int y)
{
    pmic_pil_t p;
    if (pmic_pil(&p) != ESP_OK) { s_pil_cizilen = s_pil_durum = -1; return; }
    char m[24];
    int yz = kart_pil_yuzde();
    kutu(scr, x, y, 44, 22, 0xFF, 3);                       /* gövde */
    kutu(scr, x + 44, y + 6, 4, 10, 0x00, 0);               /* uç */
    if (yz >= 0) {
        int w = 34 * yz / 100;                              /* iç boşluk 44-2*3-2*2 = 34 */
        if (w > 0) kutu(scr, x + 5, y + 5, w, 12, 0x00, 0);
        snprintf(m, sizeof m, s_kapali ? "%%%d · Kapalı" : p.sarj ? "%%%d · şarjda" : "%%%d", yz);
    } else {
        snprintf(m, sizeof m, "USB");
    }
    etiket(scr, m, yazi(true, 24), false, x + 58, y - 4, 180, LV_TEXT_ALIGN_LEFT);
    if (s_kapali) etiket(scr, "Açmak için güç tuşuna 1 sn bas", yazi(false, 15), false, x, y + 26, 236, LV_TEXT_ALIGN_LEFT);
    else if (s_adim_cizilen >= 0) {
        char a[32];
        int n = s_adim_cizilen;
        if (n >= 1000000) snprintf(a, sizeof a, "Bugün %d.%03d.%03d adım", n / 1000000, n / 1000 % 1000, n % 1000);
        else if (n >= 1000) snprintf(a, sizeof a, "Bugün %d.%03d adım", n / 1000, n % 1000);
        else snprintf(a, sizeof a, "Bugün %d adım", n);
        etiket(scr, a, yazi(true, 24), false, x, y + 28, 236, LV_TEXT_ALIGN_LEFT);   /* pil yüzdesiyle aynı boy */
    }
    s_pil_cizilen = yz;
    s_pil_durum = !p.var ? 0 : p.sarj ? 2 : 1;
}

#define PIL_X   16
#define PIL_Y   742                     /* 2026-12-25: adım yazısına yer açmak için 10 px yukarı (eski 752) */
#define PB_W    256                     /* yenilenen köşe (mantıksal): x 0-255, y 736-799; QR x=264'te başlar */
#define PB_Y    736                     /* 8'in katı: panelin bayt sınırı */
#define PB_H    (KART_H - PB_Y)

esp_err_t kart_pil_yenile(void)
{
    if (!kart_cizim_guncel()) return ESP_ERR_INVALID_STATE;     /* ekranda başka bir şey var */
    static uint8_t b[PB_H / 8 * PB_W];
    lv_obj_t *scr = ekran_hazirla();
    pil_ciz(scr, PIL_X, PIL_Y);
    bas();                                                      /* s_gri: yalnız pil, gerisi beyaz */
    ekran_bitir();
    int px0 = s_yon == 0 ? 0 : PB_Y, py0 = s_yon == 0 ? EPD_H - PB_W : 0;
    memset(b, 0, sizeof b);
    for (int y = 0; y < PB_W; y++)
        for (int x = 0; x < PB_H; x++) {
            int px = px0 + x;
            uint8_t g = (s_gri[(py0 + y) * (EPD_SATIR * 2) + (px >> 2)] >> (6 - 2 * (px & 3))) & 3;
            if (s_gri_ters) g = 3 - g;
            if (g >= 2) b[y * (PB_H / 8) + (x >> 3)] |= 0x80 >> (x & 7);
        }
    int64_t t0 = esp_timer_get_time();
    esp_err_t r = epd_bolge_yenile(b, px0, py0, PB_H, PB_W);
    epd_uyu();
    if (r != ESP_OK) s_pil_durum = -1;
    printf("[kart] pil kosesi %s durum=%d yuzde=%d sure=%lld ms\n", r == ESP_OK ? "TAMAM" : esp_err_to_name(r),
           s_pil_durum, s_pil_cizilen, (esp_timer_get_time() - t0) / 1000);
    return r;
}

esp_err_t kart_goster(void)
{
    int64_t t0 = esp_timer_get_time();
    char buf[3 * KART_ALAN_MAX];
    const kart_profil_t *g = s_g;                       /* kendi profili ya da takan saatin sahibi */
    lv_obj_t *scr = ekran_hazirla();

    /* Üst bant: etkinlik */
    kutu(scr, 0, 0, KART_W, 124, 0x00, 0);
    kart_tr_buyuk(g->etkinlik, buf, sizeof buf);
    etiket(scr, buf, sigdir(buf, true, 54, 28, 448), true, 16, 4, 448, LV_TEXT_ALIGN_CENTER);
    kart_tr_buyuk(g->alt, buf, sizeof buf);
    etiket(scr, buf, sigdir(buf, true, 20, 14, 448), true, 16, 70, 448, LV_TEXT_ALIGN_CENTER);
    etiket(scr, g->yer, yazi(false, 18), true, 16, 96, 448, LV_TEXT_ALIGN_CENTER);

    /* Fotoğraf çerçevesi (fotoğraf çizimden sonra piksel piksel konur) */
    if (g->foto) {
        kutu(scr, FX - 2, FY - 2, FOTO_W + 4, FOTO_H + 4, 0xFF, 2);
    } else {
        kutu(scr, FX - 2, FY - 2, FOTO_W + 4, FOTO_H + 4, 0xD0, 2);
        char bas_harf[8] = "";                          /* baş harfler */
        const char *s = g->ad;
        int o = 0;
        for (int yeni = 1; *s && o < 5; s++) {
            if (*s == ' ') { yeni = 1; continue; }
            if (yeni) {
                int n = ((unsigned char)*s >= 0xC0) ? 2 : 1;
                memcpy(bas_harf + o, s, n); o += n; yeni = 0;
                s += n - 1;
            }
        }
        bas_harf[o] = 0;
        kart_tr_buyuk(bas_harf, buf, sizeof buf);
        etiket(scr, buf[0] ? buf : "?", yazi(true, 110), false, FX, FY + 70, FOTO_W, LV_TEXT_ALIGN_CENTER);
    }

    /* Ad, şirket, unvan */
    kart_tr_buyuk(g->ad[0] ? g->ad : "Ad Soyad", buf, sizeof buf);
    lv_obj_t *l_ad = etiket(scr, buf, sigdir(buf, true, 50, 30, 456), false, 12, FY + FOTO_H + 8, 456, LV_TEXT_ALIGN_CENTER);
    lv_obj_update_layout(scr);
    int y = lv_obj_get_y(l_ad) + lv_obj_get_height(l_ad) - 4;
    if (g->sirket[0]) {
        lv_obj_t *l = etiket(scr, g->sirket, sigdir(g->sirket, false, 30, 20, 456), false, 12, y, 456, LV_TEXT_ALIGN_CENTER);
        lv_obj_update_layout(scr);
        y = lv_obj_get_y(l) + lv_obj_get_height(l) - 4;
    }
    if (g->unvan[0])
        etiket(scr, g->unvan, sigdir(g->unvan, false, 26, 18, 456), false, 12, y, 456, LV_TEXT_ALIGN_CENTER);

    /* Alt bölüm: ayraç, "Tara, kartımı kaydet", QR (vCard) */
    kutu(scr, 16, 574, 448, 2, 0x80, 0);
    lv_obj_t *l_tara = etiket(scr, g->qr[0] ? "Tara,\nkartvizitimi\naç" : "Tara,\nkartımı\nkaydet",
                              yazi(true, 30), false, 16, 600, 236, LV_TEXT_ALIGN_LEFT);
    lv_obj_set_style_text_line_space(l_tara, -4, 0);
    s_adim_cizilen = g == &s_p ? s_adim_bugun : -1;           /* adım: yalnız kartın kendi profili (göç 013) */
    pil_ciz(scr, PIL_X, PIL_Y);                               /* alt yazı kaldırıldı (2026-12-24): yerinde pil */
    char *vc = malloc(768);
    if (vc) {
        if (g->qr[0]) snprintf(vc, 768, "%s", g->qr);     /* bağlantı (ör. dijital kartvizit) */
        else vcard_yap(g, vc, 768);                         /* yoksa rehbere kaydedilen kişi kartı */
        qr(scr, vc, 264, 586, 200);
    }

    bas();
    free(vc);
    ekran_bitir();

    /* Fotoğraf: 2 bitlik veri doğrudan panel karesine */
    const esp_partition_t *fb = g == &s_p ? s_foto_bolum : s_g_bolum;
    uint32_t fofs = g == &s_p ? 0 : s_g_ofs;
    if (g->foto && fb) {
        uint8_t *f = malloc(FOTO_BOYUT);
        if (f && esp_partition_read(fb, fofs, f, FOTO_BOYUT) == ESP_OK)
            for (int fy = 0; fy < FOTO_H; fy++)
                for (int fx = 0; fx < FOTO_W; fx++) {
                    int i = fy * FOTO_W + fx;
                    gri_yaz(FX + fx, FY + fy, (f[i >> 2] >> (6 - 2 * (i & 3))) & 3);
                }
        free(f);
    }

    int64_t t1 = esp_timer_get_time();
    esp_err_t r = panele_gonder();
    if (r == ESP_OK) { s_cizilen = damga(); nvs_u32("cizilen", s_cizilen); }
    printf("[kart] goster %s cizim=%lld ms panel=%lld ms heap=%u\n", r == ESP_OK ? "TAMAM" : esp_err_to_name(r),
           (t1 - t0) / 1000, (esp_timer_get_time() - t1) / 1000, (unsigned)esp_get_free_heap_size());
    return r;
}

/* Kapanmadan önce: kartvizit aynen, pilin yanında küçük "Kapalı". Açılışta normal kart yeniden çizilir. */
esp_err_t kart_goster_kapali(void)
{
    s_kapali = true;
    esp_err_t r = kart_goster();
    s_kapali = false;
    kart_cizim_gecersiz();
    return r;
}

esp_err_t kart_kurulum_goster(const char *ssid, const char *sifre)
{
    kart_cizim_gecersiz();
    char buf[160];
    lv_obj_t *scr = ekran_hazirla();
    kutu(scr, 0, 0, KART_W, 120, 0x00, 0);
    etiket(scr, "Kart kurulumu", yazi(true, 50), true, 16, 12, 448, LV_TEXT_ALIGN_CENTER);
    etiket(scr, "Bilgilerini telefondan yükle", yazi(false, 22), true, 16, 80, 448, LV_TEXT_ALIGN_CENTER);

    snprintf(buf, sizeof buf, "WIFI:T:WPA;S:%s;P:%s;;", ssid, sifre);
    qr(scr, buf, 90, 150, 300);

    lv_font_t *f = yazi(false, 26);
    etiket(scr, "1. Telefonun kamerasıyla QR'ı okut,\n    Wi-Fi'ye bağlan.\n"
                "2. Açılan sayfada bilgilerini gir.\n"
                "    Açılmazsa: 192.168.4.1", f, false, 20, 476, 440, LV_TEXT_ALIGN_LEFT);
    lv_font_t *fk = yazi(true, 30);
    snprintf(buf, sizeof buf, "Ağ: %s", ssid);
    etiket(scr, buf, fk, false, 20, 640, 440, LV_TEXT_ALIGN_LEFT);
    snprintf(buf, sizeof buf, "Şifre: %s", sifre);
    etiket(scr, buf, fk, false, 20, 680, 440, LV_TEXT_ALIGN_LEFT);
    etiket(scr, "10 dakika sonra kapanır. Tuşa basınca iptal.", yazi(false, 20), false, 20, 750, 440, LV_TEXT_ALIGN_LEFT);

    bas();
    ekran_bitir();
    esp_err_t r = panele_gonder();
    printf("[kart] kurulum ekrani %s ag=%s\n", r == ESP_OK ? "TAMAM" : esp_err_to_name(r), ssid);
    return r;
}

esp_err_t kart_misafir_goster(const char *ssid, const char *sifre, const char *ust_ag)
{
    kart_cizim_gecersiz();
    char buf[160];
    lv_obj_t *scr = ekran_hazirla();
    kutu(scr, 0, 0, KART_W, 120, 0x00, 0);
    etiket(scr, "İnternet girişi", yazi(true, 50), true, 16, 12, 448, LV_TEXT_ALIGN_CENTER);
    snprintf(buf, sizeof buf, "%s misafir ağı", ust_ag);
    etiket(scr, buf, sigdir(buf, false, 22, 14, 448), true, 16, 80, 448, LV_TEXT_ALIGN_CENTER);

    snprintf(buf, sizeof buf, "WIFI:T:WPA;S:%s;P:%s;;", ssid, sifre);
    qr(scr, buf, 90, 150, 300);

    etiket(scr, "1. QR'ı telefonla okut, kartın\n    Wi-Fi'sine bağlan.\n"
                "2. Açılan giriş sayfasında kendi\n    bilgilerinle giriş yap.\n"
                "3. Kart interneti görünce kapanır.", yazi(false, 25), false, 20, 466, 440, LV_TEXT_ALIGN_LEFT);
    lv_font_t *fk = yazi(true, 28);
    snprintf(buf, sizeof buf, "Ağ: %s", ssid);
    etiket(scr, buf, fk, false, 20, 664, 440, LV_TEXT_ALIGN_LEFT);
    snprintf(buf, sizeof buf, "Şifre: %s", sifre);
    etiket(scr, buf, fk, false, 20, 702, 440, LV_TEXT_ALIGN_LEFT);
    etiket(scr, "10 dakika sonra kapanır. Tuşa basınca iptal.", yazi(false, 20), false, 20, 756, 440, LV_TEXT_ALIGN_LEFT);

    bas();
    ekran_bitir();
    esp_err_t r = panele_gonder();
    printf("[kart] misafir ekrani %s ag=%s\n", r == ESP_OK ? "TAMAM" : esp_err_to_name(r), ssid);
    return r;
}

esp_err_t kart_eslesme_goster(const char *kod)
{
    kart_cizim_gecersiz();
    lv_obj_t *scr = ekran_hazirla();
    kutu(scr, 0, 0, KART_W, 120, 0x00, 0);
    etiket(scr, "Panele bağla", yazi(true, 50), true, 16, 12, 448, LV_TEXT_ALIGN_CENTER);
    etiket(scr, "example.com", yazi(false, 24), true, 16, 80, 448, LV_TEXT_ALIGN_CENTER);
    etiket(scr, "Eşleme kodu", yazi(false, 30), false, 16, 190, 448, LV_TEXT_ALIGN_CENTER);
    char k[16];
    snprintf(k, sizeof k, "%.3s %.3s", kod, kod + 3);
    etiket(scr, k, yazi(true, 104), false, 0, 240, KART_W, LV_TEXT_ALIGN_CENTER);
    kutu(scr, 16, 410, 448, 2, 0x80, 0);
    etiket(scr, "1. example.com'da oturum aç.\n"
                "2. Yaka kartları > Kartı eşle.\n"
                "3. Bu kodu yaz, kartına bir ad ver.\n\n"
                "Kart onayı görünce bilgilerini\npanelden alıp ekrana basar.", yazi(false, 26), false, 20, 436, 440, LV_TEXT_ALIGN_LEFT);
    etiket(scr, "Kod 10 dakika geçerlidir.", yazi(false, 20), false, 20, 756, 440, LV_TEXT_ALIGN_LEFT);
    bas();
    ekran_bitir();
    esp_err_t r = panele_gonder();
    printf("[kart] eslesme ekrani %s\n", r == ESP_OK ? "TAMAM" : esp_err_to_name(r));
    return r;
}

/* Düşme ekranı (2026-12-25): siyah zemin, beyaz büyük "FALL DETECTED". Kartvizit eskidi sayılır (açılışta yeniden çizilir). */
esp_err_t kart_dusme_goster(void)
{
    kart_cizim_gecersiz();
    lv_obj_t *scr = ekran_hazirla();
    kutu(scr, 0, 0, KART_W, KART_H, 0x00, 0);
    lv_obj_t *l = etiket(scr, "FALL\nDETECTED", sigdir("DETECTED", true, 110, 60, 440), true, 20, 0, 440, LV_TEXT_ALIGN_CENTER);
    lv_obj_update_layout(scr);
    lv_obj_set_y(l, (KART_H - lv_obj_get_height(l)) / 2);
    bas();
    ekran_bitir();
    esp_err_t r = panele_gonder();
    printf("[kart] dusme ekrani %s\n", r == ESP_OK ? "TAMAM" : esp_err_to_name(r));
    return r;
}

esp_err_t kart_durum_goster(const char *baslik, const char *metin)
{
    kart_cizim_gecersiz();
    lv_obj_t *scr = ekran_hazirla();
    kutu(scr, 0, 0, KART_W, 120, 0x00, 0);
    etiket(scr, baslik, sigdir(baslik, true, 50, 28, 448), true, 16, 28, 448, LV_TEXT_ALIGN_CENTER);
    etiket(scr, metin, yazi(false, 28), false, 24, 180, 432, LV_TEXT_ALIGN_LEFT);
    bas();
    ekran_bitir();
    esp_err_t r = panele_gonder();
    printf("[kart] durum ekrani '%s' %s\n", baslik, r == ESP_OK ? "TAMAM" : esp_err_to_name(r));
    return r;
}
