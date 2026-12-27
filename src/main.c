/* Pulsar e-kağıt yaka kartı (2026-12-23).
 *
 * Akış:
 *  - Açılış: profil yoksa kurulum kipi; varsa ve ekrandaki görüntü eskiyse kart yeniden çizilir.
 *  - BOOT ya da güç tuşu UZUN basış: kurulum (Wi-Fi ayar) ekranı; KISA basış: panelden güncelleme. Wi-Fi ekranındayken
 *    herhangi bir basış kartvizite döner ve güncelleme çeker. Güç tuşu 10 sn: ekrana "Kapandı", kart kapanır. 2026-12-24.
 *  - Güç tuşu (PMIC PWRON) aynı işi yapar ve pil kartta gösterilir: yalnız PMIC I2C'de bulunursa (68:70'te bulunamadı).
 *  - Boşta: PMIC varsa HAFİF uyku (güç tuşu yoklanır), yoksa derin uyku.
 *  - BOOT tuşu (GPIO0) 3 sn basılı: kurulum kipi (kartın Wi-Fi'si + web sayfası). Kurulumdayken kısa basış: iptal.
 *  - Sayfadan "Kaydet ve karta bas" → Wi-Fi kapanır, kart çizilir. 10 dk işlem olmazsa kurulum kendiliğinden kapanır.
 *  - USB konsol: "kart ..." ve "epd ..." komutları. Her komut "[kart]" / "[epd]" satırıyla biter.
 *  - Ortak kart (2026-12-25, takan.c): panel kartı ortak kart yaptıysa kısa basış önce saatleri tarar (kişi değiştiyse
 *    ekran hemen değişir), sonra panelden güncelleme çeker. Ayrıca 5 dk'da bir kendiliğinden tarar (hafif uykudan
 *    uyanıp tarar, yeniden uyur). Konsol: "takan durum|liste|tara [ms]|esik <dBm>|birak".
 * LVGL yalnız bu (ana) görevden çağrılır; konsol komutları istek bırakır. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "driver/usb_serial_jtag.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "nvs.h"
#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "epd_ssd1677.h"
#include "cizim.h"
#include "kart.h"
#include "kurulum.h"
#include "ag.h"
#include "panel.h"
#include "pmic.h"
#include "imu.h"
#include "iz.h"
#include "takan.h"

#define TUS_GPIO          0
#define TUS_UZUN_MS       5000      /* bırakınca: kurulum (Wi-Fi ekranı); güç tuşu için de aynı */
#define TUS_KAPAT_MS      10000     /* güç tuşu basılı: ekrana "Kapandı" yaz, kartı kapat */
#define MISAFIR_DENETIM_MS 10000
#define KURULUM_AZAMI_MS  (10 * 60 * 1000)
#define UYANIK_MS         60000     /* son işlemden sonra uykuya kadar */
#define DUSME_GOSTER_MS   8000      /* "FALL DETECTED" ekranda kalma süresi (2026-12-25: 5-10 sn istendi) */
#define UYKU_YOKLAMA_MS   300       /* hafif uykuda güç tuşu yoklama aralığı */
#define PIL_ESIK          10        /* ekrandaki pil yüzdesi bu kadar değişince kart yeniden çizilir */
#define PANEL_ARALIK_US   (30ULL * 60 * 1000000)   /* eşleşmiş kart 30 dk'da bir panele bakar */
#define PANEL_USB_MS      30000     /* USB gücündeyken (şarj) panele 30 sn'de bir bakılır */
#define TARAMA_ARALIK_MS  (5 * 60 * 1000)   /* ortak kart: saatler 5 dk'da bir taranır */
#define TARAMA_MS         5000      /* zamanlı tarama en çok (karar çıkınca erken biter) */
#define TUS_TARAMA_MS     4500      /* kısa basışta tarama en çok */

static const char *TAG = "pulsar";

enum { IST_YOK = 0, IST_GOSTER, IST_KURULUM, IST_IPTAL, IST_MISAFIR, IST_PANEL_ESLE, IST_PANEL_ESITLE, IST_PANEL_ZORLA, IST_GUC_TUSU, IST_GUC_UZUN,
       IST_TARA, IST_TUS_TARA, IST_BIRAK };
static volatile int s_istek;
static uint8_t *s_kare;                 /* epd test komutları için 1 bit kare (gerekince ayrılır) */
static uint8_t *s_foto_tampon;          /* kart fotohex ile USB'den gelen fotoğraf */
static volatile int64_t s_etkinlik;     /* son işlem (komut, tuş, çizim) zamanı, ms */
static bool s_uyku_acik = true;         /* NVS kart/uyku; geliştirmede "uyku kapali" */
static volatile bool s_uyku_hemen;
static bool s_zamanli;                  /* zamanlayıcıyla uyandı: eşitle, hemen uyu */
static volatile bool s_tus_kesti;       /* güncelleme sırasında tuşa basıldı */
static int64_t s_tarama_son;            /* ortak kart: son saat taraması, ms */
static volatile int s_tara_ms = TARAMA_MS;
static bool s_zamanli_tarama;           /* uykudan tarama için uyandı: taradıktan sonra hemen uyu */

static int64_t simdi_ms(void) { return esp_timer_get_time() / 1000; }

/* ── epd test komutları (önceki sürümden) ───────────────────────────────── */

static bool kare_hazir(void)
{
    if (!s_kare) s_kare = heap_caps_malloc(EPD_BOYUT, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    return s_kare != NULL;
}

static void ozet(const char *is, esp_err_t r, int64_t t0)
{
    printf("[epd] %s %s toplam=%lld ms busy=%lu ms kismi=%d\n", is, r == ESP_OK ? "TAMAM" : esp_err_to_name(r),
           simdi_ms() - t0, (unsigned long)epd_son_sure_ms(), epd_kismi_sayisi());
}

static esp_err_t tam_goster(epd_kip_t kip)
{
    esp_err_t r = epd_uyandir(kip);
    if (r == ESP_OK) r = epd_goster(s_kare);
    epd_uyu();
    return r;
}

static void desen_ciz(int n)
{
    switch (n) {
    case 1:  cizim_dama(s_kare, 40); break;
    case 2:  cizim_seritler(s_kare, 8); break;
    default: cizim_yon_deseni(s_kare); break;
    }
}

static esp_err_t sayac(int n)
{
    const int X = 160, Y = 150, W = 480, H = 180;
    esp_err_t r = epd_uyandir(EPD_KIP_TAM);
    if (r != ESP_OK) return r;
    cizim_temizle(s_kare, false);
    cizim_cerceve(s_kare, 0, 0, EPD_W, EPD_H, 4);
    cizim_metin7(s_kare, X, Y, H - 20, "0000");
    r = epd_temel(s_kare);
    for (int i = 1; r == ESP_OK && i <= n; i++) {
        char s[8];
        snprintf(s, sizeof s, "%04d", i % 10000);
        cizim_kutu(s_kare, X, Y, W, H, false);
        cizim_metin7(s_kare, X, Y, H - 20, s);
        if (epd_kismi_sayisi() >= 5) {
            r = epd_uyandir(EPD_KIP_TAM);
            if (r == ESP_OK) r = epd_temel(s_kare);
            printf("[epd] sayac %d tam yenileme busy=%lu ms\n", i, (unsigned long)epd_son_sure_ms());
        } else {
            r = epd_kismi(s_kare, X, Y, W, H);
            printf("[epd] sayac %d kismi busy=%lu ms\n", i, (unsigned long)epd_son_sure_ms());
        }
    }
    epd_uyu();
    return r;
}

static int cmd_epd(int argc, char **argv)
{
    s_etkinlik = simdi_ms();
    const char *a = argc > 1 ? argv[1] : "durum";
    int n = argc > 2 ? atoi(argv[2]) : 0;
    int64_t t0 = simdi_ms();
    esp_err_t r = ESP_OK;

    if (kurulum_acik() && strcmp(a, "durum")) { printf("[epd] kurulum açıkken test yapılmaz\n"); return 1; }
    if (strcmp(a, "durum") && strcmp(a, "hat") && strcmp(a, "uyu") && strcmp(a, "gri") && !kare_hazir()) {
        printf("[epd] bellek yok\n"); return 1;
    }
    if (!strcmp(a, "durum")) {
        printf("[epd] durum busy=%d uyku=%d son_busy=%lu ms kismi=%d heap=%u\n", epd_busy(), epd_uyuyor(),
               (unsigned long)epd_son_sure_ms(), epd_kismi_sayisi(), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        return 0;
    } else if (!strcmp(a, "hat")) {
        int once, yuksek, toplam;
        r = epd_hat_denetle(&once, &yuksek, &toplam);
        printf("[epd] hat %s busy_once=%d busy_yuksek=%d ms gozlem=%d ms\n",
               r == ESP_OK ? "TAMAM" : "TEPKI YOK (kablo/RESE/panel)", once, yuksek, toplam);
        return 0;
    } else if (!strcmp(a, "beyaz") || !strcmp(a, "siyah")) {
        cizim_temizle(s_kare, a[0] == 's');
        r = tam_goster(EPD_KIP_TAM);
    } else if (!strcmp(a, "desen")) {
        desen_ciz(n); r = tam_goster(EPD_KIP_TAM);
    } else if (!strcmp(a, "hizli")) {
        desen_ciz(n); r = tam_goster(EPD_KIP_HIZLI);
    } else if (!strcmp(a, "gri")) {
        uint8_t *k2 = heap_caps_malloc(EPD_BOYUT * 2, MALLOC_CAP_INTERNAL);
        if (!k2) { printf("[epd] gri bellek yok\n"); return 1; }
        cizim_gri4_seritler(k2);
        r = epd_uyandir(EPD_KIP_GRI4);
        if (r == ESP_OK) r = epd_gri4_goster(k2);
        epd_uyu();
        free(k2);
    } else if (!strcmp(a, "sayac")) {
        r = sayac(n > 0 ? n : 10);
    } else if (!strcmp(a, "uyu")) {
        r = epd_uyu();
    } else {
        printf("kullanım: epd durum|hat|beyaz|siyah|desen [0-2]|hizli [0-2]|gri|sayac [n]|uyu\n");
        return 1;
    }
    ozet(a, r, t0);
    return r == ESP_OK ? 0 : 1;
}

/* ── kart komutları ─────────────────────────────────────────────────────── */

static int cmd_kart(int argc, char **argv)
{
    s_etkinlik = simdi_ms();
    const char *a = argc > 1 ? argv[1] : "bilgi";
    kart_profil_t *p = kart_profil();

    if (!strcmp(a, "bilgi")) {
        char vc[768];
        int n = kart_vcard(vc, sizeof vc);
        printf("[kart] bilgi ad='%s' sirket='%s' unvan='%s' etkinlik='%s' alt='%s' yer='%s' qr='%s' foto=%d guncel=%d yon=%d griters=%d vcard=%d bayt kurulum=%d\n",
               p->ad, p->sirket, p->unvan, p->etkinlik, p->alt, p->yer, p->qr, p->foto, kart_cizim_guncel(),
               kart_yon(), kart_gri_ters(), n, kurulum_acik());
    } else if (!strcmp(a, "alan") && argc >= 4) {
        if (kart_alan_yaz(argv[2], argv[3]) != ESP_OK) { printf("[kart] alan bilinmiyor: %s\n", argv[2]); return 1; }
        kart_kaydet();
        printf("[kart] alan %s='%s' kaydedildi (gostermek icin: kart goster)\n", argv[2], argv[3]);
    } else if (!strcmp(a, "alanx") && argc >= 4) {
        /* Türkçe harf: konsol 7 bit dışını düşürüyor → değer UTF-8 onaltılık (ör. 45 6d 69 6e) */
        char deger[KART_ALAN_MAX]; int n = 0;
        for (const char *h = argv[3]; h[0] && h[1] && n < KART_ALAN_MAX - 1; h += 2) {
            unsigned v; if (sscanf(h, "%2x", &v) != 1) break; deger[n++] = (char)v;
        }
        deger[n] = 0;
        if (kart_alan_yaz(argv[2], deger) != ESP_OK) { printf("[kart] alan bilinmiyor: %s\n", argv[2]); return 1; }
        kart_kaydet();
        printf("[kart] alan %s='%s' kaydedildi\n", argv[2], deger);
    } else if (!strcmp(a, "fotohex") && argc >= 4) {
        /* USB'den fotoğraf: kart fotohex <bayt_ofseti> <onaltılık>, sonra kart fotobitir */
        static uint8_t *tampon;
        if (!tampon) tampon = malloc(FOTO_BOYUT);
        int ofs = atoi(argv[2]), n = 0;
        if (!tampon || ofs < 0) { printf("[kart] fotohex HATA\n"); return 1; }
        for (const char *h = argv[3]; h[0] && h[1] && ofs + n < FOTO_BOYUT; h += 2) {
            unsigned v; if (sscanf(h, "%2x", &v) != 1) break; tampon[ofs + n++] = (uint8_t)v;
        }
        printf("[kart] fotohex %d +%d\n", ofs, n);
        s_foto_tampon = tampon;
    } else if (!strcmp(a, "fotobitir")) {
        esp_err_t r = s_foto_tampon ? kart_foto_yaz(s_foto_tampon, FOTO_BOYUT) : ESP_ERR_INVALID_STATE;
        if (r == ESP_OK) r = kart_kaydet();
        printf("[kart] fotobitir %s\n", esp_err_to_name(r));
    } else if (!strcmp(a, "goster")) {
        s_istek = IST_GOSTER;   printf("[kart] goster istendi\n");
    } else if (!strcmp(a, "kurulum")) {
        s_istek = IST_KURULUM;  printf("[kart] kurulum istendi\n");
    } else if (!strcmp(a, "iptal")) {
        s_istek = IST_IPTAL;    printf("[kart] iptal istendi\n");
    } else if (!strcmp(a, "yon") && argc >= 3) {
        kart_yon_ayarla(atoi(argv[2]) == 270);
        kart_kaydet();                                  /* sürüm artar → yeniden çizilecek */
        printf("[kart] yon %s (kart goster ile uygula)\n", kart_yon() ? "270" : "90");
    } else if (!strcmp(a, "gri") && argc >= 3) {
        kart_gri_ters_ayarla(!strcmp(argv[2], "ters"));
        kart_kaydet();
        printf("[kart] gri %s\n", kart_gri_ters() ? "ters" : "duz");
    } else {
        printf("kullanım: kart bilgi | alan <ad|sirket|unvan|tel|eposta|web|etkinlik|alt|yer|qr> \"değer\" | goster |"
               " kurulum | iptal | yon 90|270 | gri duz|ters\n");
        return 1;
    }
    return 0;
}

/* ── wifi komutları (istemci; internet denemesi) ─────────────────────────── */

static int cmd_wifi(int argc, char **argv)
{
    s_etkinlik = simdi_ms();
    const char *a = argc > 1 ? argv[1] : "durum";
    if ((kurulum_acik() || ag_misafir_acik()) && strcmp(a, "durum")) { printf("[wifi] kurulum/misafir acikken kullanilmaz (kart iptal)\n"); return 1; }
    if (!strcmp(a, "tara"))                    ag_tara();
    else if (!strcmp(a, "baglan") && argc >= 3) ag_baglan(argv[2], argc >= 4 ? argv[3] : "");
    else if (!strcmp(a, "denetle"))            ag_internet_denetle();
    else if (!strcmp(a, "kes"))                ag_kes();
    else if (!strcmp(a, "giris"))              { s_istek = IST_MISAFIR; printf("[wifi] misafir girisi istendi\n"); }
    else if (!strcmp(a, "kaydet") && argc >= 3) { ag_kaydet(argv[2], argc >= 4 ? argv[3] : ""); printf("[wifi] kayitli ag: %s\n", argv[2]); }
    else if (!strcmp(a, "durum")) {
        char ss[33], sf[65], s2[33], f2[65]; ag_kayitli(ss, sf); bool y = ag_kayitli_n(1, s2, f2);
        printf("[wifi] durum bagli=%d misafir=%d kurulum=%d kayitli_ag='%s' sifreli=%d yedek='%s'\n", ag_bagli(), ag_misafir_acik(),
               kurulum_acik(), ss, sf[0] != 0, y ? s2 : "-");
        memset(sf, 0, sizeof sf); memset(f2, 0, sizeof f2);
    }
    else { printf("kullanım: wifi tara | baglan \"ağ\" [\"şifre\"] | denetle | kes | giris | kaydet \"ağ\" [\"şifre\"] | durum\n"); return 1; }
    return 0;
}

/* ── takan (ortak kart) komutları ────────────────────────────────────────── */

static int cmd_takan(int argc, char **argv)
{
    s_etkinlik = simdi_ms();
    const char *a = argc > 1 ? argv[1] : "durum";
    if (!strcmp(a, "tara")) {
        int n = argc > 2 ? atoi(argv[2]) : TARAMA_MS;
        s_tara_ms = n < 1000 ? 1000 : n > 30000 ? 30000 : n;
        s_istek = IST_TARA;
        printf("[takan] tarama istendi (%d ms)\n", s_tara_ms);
        return 0;
    }
    if (!strcmp(a, "birak")) { s_istek = IST_BIRAK; printf("[takan] birakma istendi\n"); return 0; }
    return takan_komut(argc, argv);
}

/* ── panel komutları ─────────────────────────────────────────────────────── */

static int cmd_panel(int argc, char **argv)
{
    s_etkinlik = simdi_ms();
    const char *a = argc > 1 ? argv[1] : "durum";
    if (!strcmp(a, "durum"))            panel_durum_yaz();
    else if (!strcmp(a, "esle"))        { s_istek = IST_PANEL_ESLE;   printf("[panel] esleme istendi\n"); }
    else if (!strcmp(a, "esitle"))      { s_istek = (argc > 2 && !strcmp(argv[2], "zorla")) ? IST_PANEL_ZORLA : IST_PANEL_ESITLE;
                                          printf("[panel] esitleme istendi\n"); }
    else if (!strcmp(a, "unut"))        panel_unut();
    else if (!strcmp(a, "url") && argc > 2) {
        nvs_handle_t h;
        if (nvs_open("kart", NVS_READWRITE, &h) == ESP_OK) { nvs_set_str(h, "panel_url", argv[2]); nvs_commit(h); nvs_close(h); }
        printf("[panel] url=%s\n", argv[2]);
    }
    else { printf("kullanım: panel durum | esle | esitle [zorla] | unut | url <adres>\n"); return 1; }
    return 0;
}

/* Kayıtlı ağa bağlan, internet açıksa panel işini yap, Wi-Fi'yi kapat. Ana görevden. */
static void panel_islem(int ist)
{
    char ss[33], sf[65], m[256];
    ag_kayitli(ss, sf);
    bool esle = ist == IST_PANEL_ESLE;
    char ss2[33], sf2[65];
    bool yedek = ag_kayitli_n(1, ss2, sf2);
    if (esle) {
        snprintf(m, sizeof m, "Wi-Fi: %s\n\nBağlanınca eşleme kodu\nbu ekranda görünecek.", ss);
        kart_durum_goster("Panele bağlanıyor", m);
    }
    bool tamam = false;
    s_tus_kesti = false;
    iz("wifi basladi");
    for (int d = 0; d < 4 && !tamam && !ag_iptal_istendi(); d++) {   /* birincil 2 kez, sonra yedek 2 kez */
        bool ilk = d < 2 || !yedek;
        {   pmic_pil_t p; char b[32];                   /* her deneme ize yazılır: pildeki duruşun anı görülsün */
            pmic_pil(&p); snprintf(b, sizeof b, "agdene%d %d%s", d + 1, p.mv, p.usb ? "U" : "P"); iz(b); }
        if (ag_baglan(ilk ? ss : ss2, ilk ? sf : sf2) == ESP_OK && ag_internet_acik()) tamam = true;
        else { ag_kes(); vTaskDelay(pdMS_TO_TICKS(2000)); }
        if (d == 2 && !yedek) break;
    }
    memset(sf2, 0, sizeof sf2);
    iz(tamam ? "wifi bagli" : "wifi yok");
    if (!tamam && s_tus_kesti) { printf("[panel] tusa basildi, guncelleme birakildi\n"); ag_kes(); s_tus_kesti = false; return; }
    if (!tamam) {
        printf("[panel] internet yok (%s)\n", ss);
        ag_kes();
        if (esle) {
            snprintf(m, sizeof m, "Wi-Fi: %s\n\nAğa ya da internete\nbağlanılamadı.\n\nSinyal zayıf olabilir: anteni\nkontrol et ya da erişim\nnoktasına yaklaş.\nMisafir girişi gerekebilir\n(Wi-Fi ekranında BOOT'u 5 sn basılı tut).", ss);
            kart_durum_goster("Bağlanamadı", m);
            vTaskDelay(pdMS_TO_TICKS(15000));
            kart_goster();
        }
        return;
    }
    if (ist == IST_PANEL_ESLE) {
        esp_err_t r = panel_esle();
        if (r == ESP_OK) panel_esitle(true);
        else if (r != ESP_ERR_NOT_FOUND) kart_goster();   /* kod ekranı gösterildiyse kartı geri bas */
    }
    else panel_esitle(ist == IST_PANEL_ZORLA);
    ag_kes();
}

/* ── derin uyku ──────────────────────────────────────────────────────────── */
/* Kart çizildikten sonra UYANIK_MS boyunca işlem yoksa ESP32-S3 derin uykuya geçer; BOOT tuşu (GPIO0, RTC pini)
 * ext0 ile uyandırır. Görüntü e-kağıtta güçsüz kalır. USB bilgisayara bağlıyken (SOF var) uyunmaz.
 * VDDSDIO uykuda AÇIK: NarRTOS'ta kapatınca uyanışta flash okunamadı (invalid header). */

static void uyku_ayar_yaz(bool acik)
{
    nvs_handle_t h;
    if (nvs_open("kart", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "uyku", acik); nvs_commit(h); nvs_close(h); }
}

static uint32_t s_uyanma;               /* tuşla uyanma sayısı (NVS, doğrulama için) */

static void uyku_ayar_oku(bool uyandi)
{
    nvs_handle_t h; uint8_t v;
    if (nvs_open("kart", NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_get_u8(h, "uyku", &v) == ESP_OK) s_uyku_acik = v;
        nvs_get_u32(h, "uyanma", &s_uyanma);
        if (uyandi) { s_uyanma++; nvs_set_u32(h, "uyanma", s_uyanma); nvs_commit(h); }
        nvs_close(h);
    }
}

static void uyku_gir(void)
{
    epd_uyu();
    epd_pinleri_tut();                                    /* RES ve CS yüksekte kalsın */
    rtc_gpio_pullup_en(TUS_GPIO);
    rtc_gpio_pulldown_dis(TUS_GPIO);
    esp_sleep_enable_ext0_wakeup(TUS_GPIO, 0);
    if (panel_eslesik()) esp_sleep_enable_timer_wakeup(PANEL_ARALIK_US);   /* 30 dk'da bir panele bak */
    esp_sleep_pd_config(ESP_PD_DOMAIN_VDDSDIO, ESP_PD_OPTION_ON);
    iz("derin uyku");
    printf("[uyku] derin uyku (BOOT tusu uyandirir)\n");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_deep_sleep_start();
}

/* Güç çipi (güç tuşu) bulunduysa hafif uyku, bulunamadıysa derin uyku (Pulsar 68:70'te PMIC cevap vermiyor). */
static void hafif_uyku(void);
static void uyu(void) { if (pmic_hazir()) hafif_uyku(); else uyku_gir(); }

/* Hafif uyku: CPU durur, RAM ve çevre birimleri korunur; 300 ms'de bir uyanıp güç tuşunu (PMIC kesme biti) yoklar.
 * BOOT (GPIO0) düşük seviye de uyandırır. Görüntü e-kağıtta güçsüz kalır. Uykuda Wi-Fi kapalı. */
static int64_t s_panel_son;

/* Panele bakma aralığı: USB gücü varsa 30 sn (panelden yapılan değişiklik çabuk gelsin), pildeyken 30 dk.
 * usb < 0: PMIC'ten okunur (en çok 2 sn'de bir). Uyku döngüsü uykuya girerken okuduğu durumu verir. 2026-12-25. */
static int64_t panel_araligi_ms(int usb)
{
    static int64_t okuma_t = -10000;
    static bool usb_var;
    if (usb >= 0) usb_var = usb;
    else if (pmic_hazir() && simdi_ms() - okuma_t >= 2000) {
        pmic_pil_t p;
        okuma_t = simdi_ms();
        if (pmic_pil(&p) == ESP_OK) usb_var = p.usb;
    }
    return usb_var ? PANEL_USB_MS : (int64_t)(PANEL_ARALIK_US / 1000);
}
/* ── tuş görevi (çekirdek 1) ─────────────────────────────────────────────
 * 2026-12-24: tuşlar ayrı çekirdekte izlenir. Çekirdek 0 (ana görev) ekran çizimi, Wi-Fi ve panelle uğraşırken
 * basışlar kaçmaz, 5 sn (Wi-Fi ekranı) ve 10 sn (kapatma) anları basılıyken zamanında yakalanır. Görev yalnız olay
 * üretir (kuyruk); ne yapılacağına ana görev ekranın o anki durumuna göre karar verir. PMIC'e erişim kilitli. */
typedef enum { TO_KISA, TO_UZUN, TO_KAPAT } tus_olay_t;
typedef struct { tus_olay_t olay; bool guc; } tus_mesaj_t;     /* guc: güç tuşu, değilse BOOT */
static QueueHandle_t s_tus_kuyruk;
static volatile bool s_tus_aktif;       /* bir tuş şu an basılı (uyunmaz) */

static void tus_gonder(tus_olay_t o, bool guc, int64_t sure)
{
    tus_mesaj_t m = { o, guc };
    s_tus_kesti = true;                          /* süren güncelleme bırakılsın */
    s_etkinlik = simdi_ms();
    xQueueSend(s_tus_kuyruk, &m, 0);
    printf("[tus] %s %s (%lld ms)\n", guc ? "guc" : "BOOT", o == TO_KISA ? "kisa" : o == TO_UZUN ? "5 sn" : "10 sn kapat", sure);
}

static void tus_gorevi(void *arg)
{
    int64_t boot_t = -1, guc_t = -1;             /* basılma anları, -1: basılı değil */
    bool boot_uzun = false, guc_uzun = false, guc_kapat = false;
    int64_t guc_son = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(30));
        int64_t t = simdi_ms();
        /* BOOT (GPIO0, doğrudan) */
        if (gpio_get_level(TUS_GPIO) == 0) {
            if (boot_t < 0) { boot_t = t; boot_uzun = false; s_tus_kesti = true; }
            s_etkinlik = t;
            if (!boot_uzun && t - boot_t >= TUS_UZUN_MS) { boot_uzun = true; tus_gonder(TO_UZUN, false, t - boot_t); }
        } else if (boot_t >= 0) {
            if (!boot_uzun && t - boot_t > 50) tus_gonder(TO_KISA, false, t - boot_t);
            boot_t = -1;
        }
        /* güç tuşu (PMIC kenar kesmeleri, 150 ms'de bir) */
        if (pmic_hazir() && t - guc_son >= 150) {
            guc_son = t;
            int o = pmic_tus_olay();
            if (o & PMIC_TUS_BASILDI) { guc_t = t; guc_uzun = guc_kapat = false; s_tus_kesti = true; }
            if ((o & PMIC_TUS_BIRAKILDI) && guc_t >= 0) {
                if (!guc_uzun) tus_gonder(TO_KISA, true, t - guc_t);
                guc_t = -1;
            }
        }
        s_tus_aktif = boot_t >= 0 || guc_t >= 0;
        if (guc_t >= 0) {
            s_etkinlik = t;
            if (!guc_uzun && t - guc_t >= TUS_UZUN_MS) { guc_uzun = true; tus_gonder(TO_UZUN, true, t - guc_t); }
            if (!guc_kapat && t - guc_t >= TUS_KAPAT_MS) { guc_kapat = true; tus_gonder(TO_KAPAT, true, t - guc_t); }
        }
    }
}

static bool tus_basili(void) { return gpio_get_level(TUS_GPIO) == 0 || s_tus_aktif || uxQueueMessagesWaiting(s_tus_kuyruk); }

static void kapat(void)
{
    iz("kapat (tus)");
    printf("[kart] kapatiliyor (guc tusu %d sn)\n", TUS_KAPAT_MS / 1000);
    if (kurulum_acik()) kurulum_durdur();
    if (ag_misafir_acik()) ag_misafir_durdur();
    ag_kes();
    kart_goster_kapali();
    pmic_kapat();
    vTaskDelay(pdMS_TO_TICKS(3000));
    printf("[kart] kapanmadi (USB gucu olabilir)\n");     /* USB'deyken güç kesilmeyebilir */
    kart_goster();
}

/* Kablo takılınca/çıkınca (ve yüzde PIL_ESIK kadar değişince) yalnız pil köşesini yeniler. Yalnız ana görevden (LVGL).
 * Pil dolarken şarj biti gidip gelir: kablo değişmediyse yeni durum 60 sn sürmeden ekrana basılmaz. */
static TaskHandle_t s_ana_gorev;
static void pil_izle(void)
{
    static int64_t son, usb_t = -60000, aday_t, hata_t = -60000;
    static int usb = -1, aday = -2;
    int64_t t = simdi_ms();
    if (xTaskGetCurrentTaskHandle() != s_ana_gorev || !pmic_hazir() || t - son < 500) return;
    son = t;
    pmic_pil_t p;
    if (pmic_pil(&p) != ESP_OK) return;
    if (usb != p.usb) {
        if (usb >= 0) { usb_t = t; iz(p.usb ? "kablo takildi" : "kablo cikti"); printf("[pil] kablo %s\n", p.usb ? "takildi" : "cikti"); }
        usb = p.usb;
    }
    int d = !p.var ? 0 : p.sarj ? 2 : 1, c = kart_pil_durum_cizilen();
    if (d != aday) { aday = d; aday_t = t; }
    if (kurulum_acik() || ag_misafir_acik() || !kart_cizim_guncel() || t - hata_t < 30000) return;
    int bekle = (t - usb_t < 15000 || c < 0) ? 1500 : 60000;
    int y = kart_pil_yuzde(), yc = kart_pil_cizilen();
    bool yuzde = c >= 0 && y >= 0 && yc >= 0 && abs(y - yc) >= PIL_ESIK;
    if (!yuzde && (d == c || t - aday_t < bekle)) return;
    esp_err_t r = epd_kismi_sayisi() >= 10 ? kart_goster() : kart_pil_yenile();   /* arada bir tam yenileme: iz birikmesin */
    if (r != ESP_OK) hata_t = simdi_ms();
}

/* Wi-Fi bağlanırken (güncelleme) tuşa basılırsa güncelleme bırakılır; basış kuyrukta bekler. */
static bool tus_kesti_mi(void) { pil_izle(); return s_tus_kesti; }

static void hafif_uyku(void)
{
    epd_uyu();
    pmic_pil_t p0 = { 0 };
    pmic_pil(&p0);
    iz("hafif uyku");
    printf("[uyku] hafif uyku (guc tusu / BOOT uyandirir)\n");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(50));
    gpio_wakeup_enable(TUS_GPIO, GPIO_INTR_LOW_LEVEL);
    bool imu_uyandirir = imu_hazir() && !imu_uyari();          /* hat takılı kaldıysa uyandırma kaynağı olmasın */
    if (imu_uyandirir) gpio_wakeup_enable(imu_uyari_gpio(), GPIO_INTR_LOW_LEVEL);   /* düşme */
    esp_sleep_enable_gpio_wakeup();
    const char *neden = "?";
    bool usb_degisti = false;
    for (int n = 1; ; n++) {
        esp_sleep_enable_timer_wakeup(UYKU_YOKLAMA_MS * 1000ULL);
        esp_light_sleep_start();
        if (tus_basili()) { neden = "BOOT"; break; }
        if (imu_uyandirir && imu_uyari()) { neden = "dusme"; break; }   /* ana döngü okuyup ekrana basar */
        if (pmic_tus_bekliyor()) { neden = "guc tusu"; break; }   /* kenarı tuş görevi okuyup işler */
        int64_t t = simdi_ms();
        if (t - s_panel_son > panel_araligi_ms(p0.usb)) {       /* 30 dk (USB'de 30 sn): panel + pil */
            s_panel_son = t;
            if (panel_eslesik()) { s_istek = IST_PANEL_ESITLE; s_zamanli = true; neden = "30 dk panel"; break; }
            int y = kart_pil_yuzde(), c = kart_pil_cizilen();
            if (y >= 0 && c >= 0 && abs(y - c) >= PIL_ESIK) { usb_degisti = true; neden = "pil"; break; }   /* pil_izle yeniler */
        }
        if (takan_ortak() && takan_sayi() && t - s_tarama_son > TARAMA_ARALIK_MS) {   /* ortak kart: 5 dk'da bir tara */
            s_tara_ms = TARAMA_MS; s_istek = IST_TARA; s_zamanli_tarama = true; neden = "saat taramasi"; break;
        }
        pmic_pil_t p;                                          /* kablo: ~3 sn'de bir bakılır */
        if (n % 10 == 0 && pmic_pil(&p) == ESP_OK && p.usb != p0.usb) { usb_degisti = true; neden = "kablo"; break; }
    }
    gpio_wakeup_disable(TUS_GPIO);
    if (imu_uyandirir) gpio_wakeup_disable(imu_uyari_gpio());
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    s_etkinlik = simdi_ms() - (usb_degisti ? UYANIK_MS - 20000 : 0);   /* yalnız pil köşesi için: 20 sn sonra yine uyu */
    { char b[32]; snprintf(b, sizeof b, "uyandi %s", neden); iz(b); }
    printf("[uyku] uyandi (%s)\n", neden);
}

static int cmd_uyku(int argc, char **argv)
{
    s_etkinlik = simdi_ms();
    const char *a = argc > 1 ? argv[1] : "durum";
    if (!strcmp(a, "hemen"))       { s_uyku_hemen = true; printf("[uyku] hemen istendi (USB'de de uyur)\n"); }
    else if (!strcmp(a, "acik"))   { s_uyku_acik = true;  uyku_ayar_yaz(true);  printf("[uyku] acik\n"); }
    else if (!strcmp(a, "kapali")) { s_uyku_acik = false; uyku_ayar_yaz(false); printf("[uyku] kapali\n"); }
    else if (!strcmp(a, "pil"))    pmic_durum_yaz();
    else if (!strcmp(a, "iz"))     iz_yaz();
    else if (!strcmp(a, "pmic"))   pmic_dokum();
    else if (!strcmp(a, "piltest")) pmic_pil_testi();
    else if (!strcmp(a, "kapat"))  { kart_goster_kapali(); pmic_kapat(); }   /* test: güç tuşuyla açılıyor mu */
    else printf("[uyku] durum acik=%d usb_bagli=%d uyanik_sure=%d sn tusla_uyanma=%lu\n", s_uyku_acik,
                usb_serial_jtag_is_connected(), UYANIK_MS / 1000, (unsigned long)s_uyanma);
    return 0;
}

/* Düşme (2026-12-25): sensör düşmede INT1'i (GPIO21) düşürür. Bu yükseklikten (cm, sensörün süreden hesabı) azsa
 * ekrana yansımaz (masaya bırakma vb.); "imu dusme <cm>" ile değişir (yeniden başlayınca varsayılana döner). */
static int s_dusme_esik_cm = 30;
static int64_t s_dusme_bitis;           /* 0: düşme ekranı yok; değilse kartvizite dönüş zamanı */

/* Gerçek düşmede kart çarptıktan sonra hareketsiz kalır; elde sallamada hareket sürer (2026-12-25).
 * Çarpmadan 0,3 sn sonra 2 sn boyunca ivme 25 Hz okunur: bileşke 1 g'den 250 mg'den fazla sapan örnek
 * %10'u geçerse sallama sayılır. */
#define SAKIN_ORNEK      50
#define SAKIN_SAPMA_MG   250
static bool dusme_sonrasi_sakin(void)
{
    vTaskDelay(pdMS_TO_TICKS(300));                           /* sekme / ilk sarsıntı geçsin */
    int kotu = 0, okunan = 0;
    for (int i = 0; i < SAKIN_ORNEK; i++) {
        int x, y, z;
        if (imu_ivme(&x, &y, &z) == ESP_OK) {
            int m = (int)sqrtf((float)x * x + (float)y * y + (float)z * z);
            if (abs(m - 1000) > SAKIN_SAPMA_MG) kotu++;
            okunan++;
        }
        vTaskDelay(pdMS_TO_TICKS(40));
    }
    s_etkinlik = simdi_ms();
    printf("[imu] dusme sonrasi: %d/%d ornek hareketli\n", kotu, okunan);
    return okunan >= SAKIN_ORNEK / 2 && kotu * 10 <= okunan;
}

static void dusme_denetle(bool mesgul)
{
    if (!imu_uyari()) return;
    imu_olay_t o;
    if (imu_olay(&o) != ESP_OK || !o.dusme) return;           /* okuma hattı serbest bırakır */
    char b[32];
    snprintf(b, sizeof b, "dusme %d cm", o.dusme_cm);
    iz(b);
    printf("[imu] *** DUSME: yaklasik %d cm (esik %d cm) ***\n", o.dusme_cm, s_dusme_esik_cm);
    if (o.dusme_cm < s_dusme_esik_cm || mesgul) return;
    if (!dusme_sonrasi_sakin()) { iz("dusme reddedildi"); printf("[imu] dusme reddedildi: hareket suruyor (sallama)\n"); return; }
    kart_dusme_goster();
    s_dusme_bitis = simdi_ms() + DUSME_GOSTER_MS;
}

static int cmd_imu(int argc, char **argv)
{
    s_etkinlik = simdi_ms();
    if (argc > 1 && !strcmp(argv[1], "ac"))         pmic_aldo4(true);
    else if (argc > 1 && !strcmp(argv[1], "kapat")) pmic_aldo4(false);
    else if (argc > 1 && !strcmp(argv[1], "adim")) {
        imu_adim_t a;
        if (imu_adim(&a) == ESP_OK) printf("[imu] adim=%u kadans=%d/dk etkinlik=%s\n", a.adim, a.kadans_dk,
                                           a.etkinlik == 1 ? "yuruyus" : a.etkinlik == 2 ? "kosu" : "-");
        else printf("[imu] sensor hazir degil\n");
    } else if (argc > 1 && !strcmp(argv[1], "izle")) {     /* imu izle [sn]: ivme + olaylar, 5 Hz */
        int sn = argc > 2 ? atoi(argv[2]) : 15;
        if (sn < 1) sn = 1; else if (sn > 120) sn = 120;
        if (!imu_hazir()) { printf("[imu] sensor hazir degil\n"); return 0; }
        imu_olay_t o; imu_olay(&o);                          /* eski olayları temizle */
        for (int i = 0; i < sn * 5; i++) {
            s_etkinlik = simdi_ms();
            int x, y, z; imu_adim_t a;
            imu_ivme(&x, &y, &z); imu_adim(&a); imu_olay(&o);
            printf("[imu] x=%5d y=%5d z=%5d mg  adim=%u%s%s\n", x, y, z, a.adim, o.adim ? "  +ADIM" : "",
                   o.lowg && !o.dusme ? "  (hafiflik)" : "");
            if (o.dusme) printf("[imu] *** DUSME: yaklasik %d cm ***\n", o.dusme_cm);
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        printf("[imu] izleme bitti\n");
    } else if (argc > 1 && !strcmp(argv[1], "baslat")) imu_baslat();
    else if (argc > 1 && !strcmp(argv[1], "dusme")) {       /* imu dusme [cm]: ekrana yansıyan en az düşme */
        if (argc > 2) { int v = atoi(argv[2]); if (v >= 0 && v <= 300) s_dusme_esik_cm = v; }
        printf("[imu] dusme esigi %d cm, hat %s\n", s_dusme_esik_cm, imu_uyari() ? "DUSUK (olay bekliyor)" : "serbest");
    }
    else                                            pmic_imu_tani();
    return 0;
}

/* ── tuş ve kurulum akışı (ana görev) ───────────────────────────────────── */

static void tus_kur(void)
{
    gpio_config_t g = { .pin_bit_mask = 1ULL << TUS_GPIO, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config(&g);
}

static void kurulum_ac(void)
{
    char ssid[33], sifre[16];
    if (kurulum_baslat(ssid, sifre) != ESP_OK) { printf("[kart] kurulum ACILAMADI\n"); kurulum_durdur(); return; }
    kart_kurulum_goster(ssid, sifre);
    printf("[kart] kurulum acik ag=%s\n", ssid);      /* şifre yalnız ekranda */
}

static void kurulum_kapat_ve_goster(const char *neden)
{
    kurulum_durdur();
    printf("[kart] kurulum kapandi (%s)\n", neden);
    kart_goster();
    /* 2026-12-24: kartvizite dönüşte (tuşla, kayıtla ya da zaman aşımıyla) internet varsa panelden güncelleme çek.
     * Ağ yoksa panel_islem sessizce vazgeçer, kartvizit ekranda kalır. */
    if (panel_eslesik()) s_istek = IST_PANEL_ESITLE;
}

static void misafir_ac(void)
{
    char ap[33], sf[16], ust[33];
    if (ag_misafir_baslat(ap, sf, ust) != ESP_OK) { printf("[wifi] misafir ACILAMADI\n"); kart_goster(); return; }
    kart_misafir_goster(ap, sf, ust);
}

static void misafir_kapat(const char *neden)
{
    ag_misafir_durdur();
    printf("[wifi] misafir girisi bitti (%s)\n", neden);
    kart_goster();
}

static void ana_dongu(void)
{
    int64_t kurulum_t0 = 0, misafir_t0 = 0, misafir_son = 0;
    s_panel_son = simdi_ms();
    s_etkinlik = simdi_ms();
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(50));
        int64_t t = simdi_ms();
        if (gpio_get_level(TUS_GPIO) == 0) s_etkinlik = t;

        /* Düşme ekranı açıkken: süre dolunca ya da kısa basışta kartvizite dönülür; başka iş beklemede kalır. */
        if (s_dusme_bitis) {
            s_etkinlik = t;
            tus_mesaj_t dm;
            bool tus = xQueueReceive(s_tus_kuyruk, &dm, 0) == pdTRUE;
            if (tus && dm.olay == TO_KAPAT) { s_dusme_bitis = 0; kapat(); continue; }
            if (tus || t >= s_dusme_bitis) { s_dusme_bitis = 0; kart_goster(); s_etkinlik = simdi_ms(); }
            continue;
        }
        dusme_denetle(kurulum_acik() || ag_misafir_acik());
        if (s_dusme_bitis) continue;

        pil_izle();

        /* tuş olayları (tuş görevi, çekirdek 1) */
        bool mesgul = kurulum_acik() || ag_misafir_acik();
        tus_mesaj_t tm;
        if (s_istek == IST_YOK && xQueueReceive(s_tus_kuyruk, &tm, 0) == pdTRUE) {
            if (tm.olay == TO_KAPAT) kapat();
            else if (tm.olay == TO_KISA) {
                if (mesgul) s_istek = IST_IPTAL;                       /* ekrandayken kısa: kartvizite dön */
                else if (takan_ortak() && takan_sayi()) s_istek = IST_TUS_TARA;   /* ortak kart: önce saatlere bak */
                else if (panel_eslesik()) s_istek = IST_PANEL_ESITLE;  /* kısa: güncelleme çek */
            } else {                                                   /* 5 sn */
                if (kurulum_acik()) s_istek = tm.guc ? IST_IPTAL : IST_MISAFIR;   /* BOOT: misafir, güç: geri */
                else if (ag_misafir_acik()) s_istek = IST_IPTAL;
                else s_istek = IST_KURULUM;
            }
            mesgul = kurulum_acik() || ag_misafir_acik();
        }

        /* istekler */
        int ist = s_istek;
        s_istek = IST_YOK;
        if (ist == IST_KURULUM && !mesgul) { kurulum_ac(); kurulum_t0 = t; }
        else if (ist == IST_MISAFIR && !ag_misafir_acik()) {
            if (kurulum_acik()) { kurulum_durdur(); printf("[kart] kurulum kapandi (misafir girisine gecis)\n"); }
            misafir_ac(); misafir_t0 = misafir_son = simdi_ms();
        }
        else if (ist == IST_IPTAL && kurulum_acik()) kurulum_kapat_ve_goster("iptal");
        else if (ist == IST_IPTAL && ag_misafir_acik()) misafir_kapat("iptal");
        else if (ist == IST_GOSTER && !mesgul) kart_goster();
        else if ((ist == IST_TARA || ist == IST_TUS_TARA) && !mesgul) {
            s_tarama_son = simdi_ms();
            if (takan_tara(ist == IST_TUS_TARA ? TUS_TARAMA_MS : s_tara_ms)) kart_goster();   /* kişi değişti */
            s_tarama_son = simdi_ms();
            if (ist == IST_TUS_TARA && panel_eslesik()) s_istek = IST_PANEL_ESITLE;          /* sonra güncelleme */
            if (s_zamanli_tarama) { s_zamanli_tarama = false; s_etkinlik = simdi_ms() - UYANIK_MS; }   /* hemen uyu */
        }
        else if (ist == IST_BIRAK && !mesgul) { if (takan_birak()) kart_goster(); }
        else if ((ist == IST_PANEL_ESLE || ist == IST_PANEL_ESITLE || ist == IST_PANEL_ZORLA) && !mesgul) {
            panel_islem(ist);
            if (s_zamanli) { s_zamanli = false; s_etkinlik = simdi_ms() - UYANIK_MS; }   /* zamanlı uyanış: hemen uyu */
        }

        if (ag_misafir_acik()) {
            int64_t sm = simdi_ms();
            if (sm - misafir_son > MISAFIR_DENETIM_MS) {           /* giriş yapıldı mı? */
                misafir_son = sm;
                if (ag_internet_denetle() == ESP_OK) misafir_kapat("internet acik");
            }
            if (ag_misafir_acik() && sm - misafir_t0 > KURULUM_AZAMI_MS) misafir_kapat("zaman asimi");
            s_etkinlik = simdi_ms();
        }

        if (kurulum_acik()) {
            if (kurulum_bitti()) {
                vTaskDelay(pdMS_TO_TICKS(500));            /* sayfaya "ok" cevabı gitsin */
                kurulum_kapat_ve_goster("kaydedildi");   /* yeni Wi-Fi ile hemen panele bakar */
            } else if (t - kurulum_t0 > KURULUM_AZAMI_MS) {
                kurulum_kapat_ve_goster("zaman asimi");
            }
            s_etkinlik = simdi_ms();
        }
        if (ist != IST_YOK && ist != IST_TARA) s_etkinlik = simdi_ms();

        /* uyanık kart da panele bakar: USB gücündeyse 30 sn'de, pildeyse 30 dk'da bir */
        if (panel_eslesik() && !kurulum_acik() && !ag_misafir_acik() && simdi_ms() - s_panel_son > panel_araligi_ms(-1)) {
            s_panel_son = simdi_ms();
            s_istek = IST_PANEL_ESITLE;
        }
        if (ist == IST_PANEL_ESITLE || ist == IST_PANEL_ZORLA) s_panel_son = simdi_ms();
        /* ortak kart: uyanıkken de 5 dk'da bir saatlere bakılır */
        if (s_istek == IST_YOK && takan_ortak() && takan_sayi() && !kurulum_acik() && !ag_misafir_acik() &&
            simdi_ms() - s_tarama_son > TARAMA_ARALIK_MS) {
            s_tara_ms = TARAMA_MS;
            s_istek = IST_TARA;
        }

        /* uyku (hafif; güç tuşu çalışsın diye derin uyku kullanılmıyor) */
        if (s_uyku_hemen) { s_uyku_hemen = false; uyu(); continue; }
        if (s_uyku_acik && !kurulum_acik() && !ag_bagli() && !tus_basili() &&
            simdi_ms() - s_etkinlik > UYANIK_MS) {
            if (usb_serial_jtag_is_connected()) s_etkinlik = simdi_ms();   /* bilgisayarda: uyanık kal */
            else uyu();
        }
    }
}

void app_main(void)
{
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    ESP_LOGI(TAG, "Pulsar e-kağıt yaka kartı, MAC %02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    esp_sleep_wakeup_cause_t neden = esp_sleep_get_wakeup_cause();
    bool uyandi = neden == ESP_SLEEP_WAKEUP_EXT0;
    s_zamanli = neden == ESP_SLEEP_WAKEUP_TIMER;
    if (uyandi) rtc_gpio_deinit(TUS_GPIO);
    if (pmic_baslat() != ESP_OK) printf("[pmic] BULUNAMADI: guc tusu ve pil gostergesi calismaz\n");
    if (pmic_hazir()) imu_baslat();                     /* ivme sensörü: ALDO4 + adım/düşme (2026-12-25) */
    ESP_ERROR_CHECK(epd_baslat());
    ESP_ERROR_CHECK(kart_baslat());
    takan_baslat();                                     /* ortak kart: seçili kişi kart çizimine bildirilir */
    iz_yaz();
    {   pmic_pil_t p; char b[32];
        static const char *rn[] = { "?", "guc", "harici", "yazilim", "COKME", "kesme-wdt", "gorev-wdt", "wdt",
                                    "uyku", "GERILIM", "sdio", "usb", "jtag", "efuse", "pwr", "cpu" };
        esp_reset_reason_t r = esp_reset_reason();
        const char *ad = (unsigned)r < sizeof rn / sizeof rn[0] ? rn[r] : "?";
        if (pmic_pil(&p) == ESP_OK) snprintf(b, sizeof b, "ac %s %d", ad, p.mv); else snprintf(b, sizeof b, "ac %s", ad);
        printf("[kart] yeniden baslama nedeni: %s (%d)\n", ad, (int)r);
        if (r == ESP_RST_POWERON) {                     /* güç gerçekten kesilmiş: PMIC'in açılış/kapanış nedeni */
            uint8_t a, k; char c[16];
            pmic_nedenler(&a, &k); snprintf(c, sizeof c, "pmic %02X/%02X", a, k); iz(c);
        }
        iz(b); }
    uyku_ayar_oku(uyandi);
    tus_kur();

    esp_err_t hat = ESP_OK;
    if (uyandi) {
        printf("[uyku] tusla uyandi\n");          /* basılı tutulursa ana döngü uzun basışı görür */
    } else if (s_zamanli) {
        printf("[uyku] zamanlayiciyla uyandi (panel denetimi)\n");
    } else {
        int once, yuksek, toplam;
        hat = epd_hat_denetle(&once, &yuksek, &toplam);
        printf("[epd] acilis hat %s busy_yuksek=%d ms\n", hat == ESP_OK ? "TAMAM" : "TEPKI YOK", yuksek);
    }

    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t rc = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    rc.prompt = "kart>";
    rc.max_cmdline_length = 1100;
    rc.task_stack_size = 8192;
    esp_console_dev_usb_serial_jtag_config_t hw = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&hw, &rc, &repl));
    esp_console_register_help_command();
    const esp_console_cmd_t c1 = { .command = "epd", .help = "e-kağıt testleri", .func = cmd_epd };
    const esp_console_cmd_t c2 = { .command = "kart", .help = "yaka kartı", .func = cmd_kart };
    ESP_ERROR_CHECK(esp_console_cmd_register(&c1));
    ESP_ERROR_CHECK(esp_console_cmd_register(&c2));
    const esp_console_cmd_t c3 = { .command = "wifi", .help = "Wi-Fi istemci (internet)", .func = cmd_wifi };
    ESP_ERROR_CHECK(esp_console_cmd_register(&c3));
    const esp_console_cmd_t c5 = { .command = "panel", .help = "panel: durum|esle|esitle|unut|url", .func = cmd_panel };
    ESP_ERROR_CHECK(esp_console_cmd_register(&c5));
    const esp_console_cmd_t c6 = { .command = "takan", .help = "ortak kart: durum|liste|tara [ms]|esik <dBm>|birak", .func = cmd_takan };
    ESP_ERROR_CHECK(esp_console_cmd_register(&c6));
    const esp_console_cmd_t c4 = { .command = "uyku", .help = "uyku: durum|hemen|acik|kapali|pil", .func = cmd_uyku };
    ESP_ERROR_CHECK(esp_console_cmd_register(&c4));
    const esp_console_cmd_t c7 = { .command = "imu", .help = "ivme sensoru: adim | izle [sn] | dusme [cm] | (bos)=tani | ac | kapat | baslat", .func = cmd_imu };
    ESP_ERROR_CHECK(esp_console_cmd_register(&c7));
    ESP_ERROR_CHECK(esp_console_start_repl(repl));

    if (hat == ESP_OK) {
        if (panel_eslesik() && (uyandi || s_zamanli)) s_istek = IST_PANEL_ESITLE;   /* tuş ya da 30 dk: güncelleme */
        else if (!kart_profil_var() && !panel_eslesik()) s_istek = IST_KURULUM;
        else if (!kart_cizim_guncel()) s_istek = IST_GOSTER;
    }
    s_tarama_son = simdi_ms() - TARAMA_ARALIK_MS + 15000;   /* ortak kart: açılıştan 15 sn sonra ilk tarama */
    s_ana_gorev = xTaskGetCurrentTaskHandle();
    ag_iptal_ayarla(tus_kesti_mi);
    s_tus_kuyruk = xQueueCreate(8, sizeof(tus_mesaj_t));
    xTaskCreatePinnedToCore(tus_gorevi, "tus", 4096, NULL, 6, NULL, 1);   /* çekirdek 1: yalnız tuşlar */
    ana_dongu();
}
