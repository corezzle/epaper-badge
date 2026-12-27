/* GDEY0397T81P / SSD1677 sürücüsü. Açıklama: epd_ssd1677.h */
#include "epd_ssd1677.h"

#include <string.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifndef EPD_PIN_SDI
#define EPD_PIN_SDI  4
#endif
#ifndef EPD_PIN_SCK
#define EPD_PIN_SCK  5
#endif
#ifndef EPD_PIN_CS
#define EPD_PIN_CS   6
#endif
#ifndef EPD_PIN_DC
#define EPD_PIN_DC   7
#endif
#ifndef EPD_PIN_RST
#define EPD_PIN_RST  43
#endif
#ifndef EPD_PIN_BUSY
#define EPD_PIN_BUSY 44
#endif
#ifndef EPD_SPI_HZ
#define EPD_SPI_HZ   10000000
#endif

/* Panelin kendi tanımı: "genişlik" 480 gate, "yükseklik" 800 kaynak (örnekteki EPD_WIDTH/EPD_HEIGHT). */
#define GATE   480
#define KAYNAK 800

#define BUSY_TAM_MS    10000   /* tam yenileme ~3 sn; düşük sıcaklıkta uzar */
#define BUSY_KISA_MS   2000
#define PARCA          4000    /* bir SPI aktarımı (bayt) */

static const char *TAG = "epd";
static spi_device_handle_t s_spi;
static bool     s_kurulu;
static bool     s_uyuyor = true;
static bool     s_temel;           /* kısmi yenileme için temel görüntü geçerli mi */
static epd_kip_t s_kip = EPD_KIP_TAM;
static uint32_t s_son_ms;
static int      s_kismi;

/* ── düşük seviye ─────────────────────────────────────────────────────────── */

static void gecikme(int ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }

static esp_err_t gonder(bool veri, const uint8_t *p, size_t n)
{
    gpio_set_level(EPD_PIN_DC, veri ? 1 : 0);
    while (n) {
        size_t k = n > PARCA ? PARCA : n;
        spi_transaction_t t = { .length = k * 8, .tx_buffer = p };
        esp_err_t r = spi_device_polling_transmit(s_spi, &t);
        if (r != ESP_OK) return r;
        p += k; n -= k;
    }
    return ESP_OK;
}

static esp_err_t komut(uint8_t c) { return gonder(false, &c, 1); }

static esp_err_t veri(const uint8_t *p, size_t n) { return gonder(true, p, n); }

#define K(c)       ESP_RETURN_ON_ERROR(komut(c), TAG, "komut 0x%02x", c)
#define D(...)     do { const uint8_t _v[] = { __VA_ARGS__ }; ESP_RETURN_ON_ERROR(veri(_v, sizeof _v), TAG, "veri"); } while (0)

/* Aynı baytı n kez yazar (beyaz/siyah doldurma). */
static esp_err_t doldur(uint8_t b, size_t n)
{
    static uint8_t tampon[PARCA];
    memset(tampon, b, sizeof tampon);
    gpio_set_level(EPD_PIN_DC, 1);
    while (n) {
        size_t k = n > PARCA ? PARCA : n;
        spi_transaction_t t = { .length = k * 8, .tx_buffer = tampon };
        esp_err_t r = spi_device_polling_transmit(s_spi, &t);
        if (r != ESP_OK) return r;
        n -= k;
    }
    return ESP_OK;
}

/* BUSY yüksekken panel meşgul. Örnekte sonsuz döngü; burada zaman aşımı var. */
static esp_err_t busy_bekle(int azami_ms)
{
    int64_t t0 = esp_timer_get_time();
    while (gpio_get_level(EPD_PIN_BUSY)) {
        if ((esp_timer_get_time() - t0) / 1000 > azami_ms) {
            s_son_ms = azami_ms;
            ESP_LOGE(TAG, "BUSY %d ms içinde düşmedi (kablo / panel / RESE?)", azami_ms);
            return ESP_ERR_TIMEOUT;
        }
        gecikme(2);
    }
    s_son_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    return ESP_OK;
}

static void donanim_reset(void)
{
    gpio_set_level(EPD_PIN_RST, 0);
    gecikme(10);                 /* en az 10 ms */
    gpio_set_level(EPD_PIN_RST, 1);
    gecikme(10);
}

/* RAM penceresi + adres sayaçları (veri giriş kipi 0x03: X artar, sonra Y). */
static esp_err_t pencere(int x0, int x1, int y0, int y1)
{
    K(0x44); D(x0 & 0xFF, x0 >> 8, x1 & 0xFF, x1 >> 8);
    K(0x45); D(y0 & 0xFF, y0 >> 8, y1 & 0xFF, y1 >> 8);
    K(0x4E); D(x0 & 0xFF, x0 >> 8);
    K(0x4F); D(y0 & 0xFF, y0 >> 8);
    return ESP_OK;
}

/* ── genel ────────────────────────────────────────────────────────────────── */

esp_err_t epd_baslat(void)
{
    if (s_kurulu) return ESP_OK;

    /* Derin uykudan uyanışta pin tutması kalkar (epd_pinleri_tut). */
    gpio_deep_sleep_hold_dis();
    gpio_hold_dis(EPD_PIN_RST);
    gpio_hold_dis(EPD_PIN_CS);

    /* GPIO43/44 açılışta UART0 işlevinde; önce sıfırlanıp düz GPIO yapılır. */
    gpio_reset_pin(EPD_PIN_RST);
    gpio_reset_pin(EPD_PIN_BUSY);
    gpio_reset_pin(EPD_PIN_DC);

    gpio_config_t cikis = {
        .pin_bit_mask = (1ULL << EPD_PIN_RST) | (1ULL << EPD_PIN_DC),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&cikis), TAG, "çıkış pinleri");
    gpio_set_level(EPD_PIN_RST, 1);
    gpio_set_level(EPD_PIN_DC, 1);

    gpio_config_t giris = {
        .pin_bit_mask = 1ULL << EPD_PIN_BUSY,
        .mode = GPIO_MODE_INPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,   /* kablo kopuksa "meşgul değil" okunur, hat denetimi yakalar */
    };
    ESP_RETURN_ON_ERROR(gpio_config(&giris), TAG, "BUSY pini");

    spi_bus_config_t yol = {
        .mosi_io_num = EPD_PIN_SDI,
        .miso_io_num = -1,
        .sclk_io_num = EPD_PIN_SCK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = PARCA,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &yol, SPI_DMA_CH_AUTO), TAG, "SPI yolu");

    spi_device_interface_config_t aygit = {
        .clock_speed_hz = EPD_SPI_HZ,
        .mode = 0,
        .spics_io_num = EPD_PIN_CS,
        .queue_size = 1,
        .flags = SPI_DEVICE_HALFDUPLEX | SPI_DEVICE_NO_DUMMY,
    };
    ESP_RETURN_ON_ERROR(spi_bus_add_device(SPI2_HOST, &aygit, &s_spi), TAG, "SPI aygıtı");

    s_kurulu = true;
    ESP_LOGI(TAG, "hazır: SDI=%d SCK=%d CS=%d DC=%d RST=%d BUSY=%d, %d Hz",
             EPD_PIN_SDI, EPD_PIN_SCK, EPD_PIN_CS, EPD_PIN_DC, EPD_PIN_RST, EPD_PIN_BUSY, EPD_SPI_HZ);
    return ESP_OK;
}

esp_err_t epd_uyandir(epd_kip_t kip)
{
    ESP_RETURN_ON_FALSE(s_kurulu, ESP_ERR_INVALID_STATE, TAG, "önce epd_baslat");

    donanim_reset();
    ESP_RETURN_ON_ERROR(busy_bekle(BUSY_KISA_MS), TAG, "reset");
    K(0x12);                                         /* yazılım reseti */
    ESP_RETURN_ON_ERROR(busy_bekle(BUSY_KISA_MS), TAG, "SWRESET");

    if (kip == EPD_KIP_TAM) { K(0x18); D(0x80); }    /* dahili sıcaklık sensörü */
    K(0x0C); D(0xAE, 0xC7, 0xC3, 0xC0, 0x80);        /* booster yumuşak başlatma */
    K(0x01); D((GATE - 1) & 0xFF, (GATE - 1) >> 8, 0x02);   /* sürücü çıkış denetimi */
    if (kip == EPD_KIP_TAM) { K(0x3C); D(0x01); }    /* kenar dalga biçimi */
    K(0x11); D(0x03);                                /* veri giriş kipi */
    ESP_RETURN_ON_ERROR(pencere(0, KAYNAK - 1, 0, GATE - 1), TAG, "pencere");
    ESP_RETURN_ON_ERROR(busy_bekle(BUSY_KISA_MS), TAG, "kurulum");

    if (kip != EPD_KIP_TAM) {
        K(0x3C); D(0x01);
        K(0x18); D(0x80);
        K(0x1A); D(kip == EPD_KIP_HIZLI ? 0x6A : 0x5A);   /* sıcaklık yazmacı: hızlı 1,5 sn / 4 gri */
    }

    s_kip = kip;
    s_uyuyor = false;
    s_temel = false;
    return ESP_OK;
}

static esp_err_t guncelle(uint8_t ctrl2, int azami_ms)
{
    K(0x22); D(ctrl2);
    K(0x20);
    return busy_bekle(azami_ms);
}

esp_err_t epd_goster(const uint8_t *kare)
{
    ESP_RETURN_ON_FALSE(!s_uyuyor, ESP_ERR_INVALID_STATE, TAG, "panel uykuda");
    K(0x24); ESP_RETURN_ON_ERROR(veri(kare, EPD_BOYUT), TAG, "RAM 0x24");
    K(0x26); ESP_RETURN_ON_ERROR(doldur(0xFF, EPD_BOYUT), TAG, "RAM 0x26");
    ESP_RETURN_ON_ERROR(guncelle(s_kip == EPD_KIP_TAM ? 0xF7 : 0xD7, BUSY_TAM_MS), TAG, "güncelleme");
    s_kismi = 0;
    return ESP_OK;
}

esp_err_t epd_temel(const uint8_t *kare)
{
    ESP_RETURN_ON_FALSE(!s_uyuyor, ESP_ERR_INVALID_STATE, TAG, "panel uykuda");
    K(0x24); ESP_RETURN_ON_ERROR(veri(kare, EPD_BOYUT), TAG, "RAM 0x24");
    K(0x26); ESP_RETURN_ON_ERROR(veri(kare, EPD_BOYUT), TAG, "RAM 0x26");
    ESP_RETURN_ON_ERROR(guncelle(0xF7, BUSY_TAM_MS), TAG, "güncelleme");
    s_temel = true;
    s_kismi = 0;
    return ESP_OK;
}

esp_err_t epd_kismi(const uint8_t *kare, int x, int y, int w, int h)
{
    ESP_RETURN_ON_FALSE(!s_uyuyor && s_temel, ESP_ERR_INVALID_STATE, TAG, "önce epd_temel (uykudan sonra da)");

    /* 8'in katına genişlet, ekrana kırp */
    int x0 = x & ~7, x1 = (x + w + 7) & ~7;
    if (x0 < 0) x0 = 0;
    if (x1 > EPD_W) x1 = EPD_W;
    int y0 = y < 0 ? 0 : y, y1 = (y + h > EPD_H) ? EPD_H : y + h;
    ESP_RETURN_ON_FALSE(x1 > x0 && y1 > y0, ESP_ERR_INVALID_ARG, TAG, "boş pencere");

    /* Good Display kısmi dizisi: yalnız donanım reseti (yazılım reseti yok), sonra 0x18/0x3C */
    donanim_reset();
    K(0x18); D(0x80);
    K(0x3C); D(0x80);
    ESP_RETURN_ON_ERROR(pencere(x0, x1 - 1, y0, y1 - 1), TAG, "pencere");

    K(0x24);
    int bayt = (x1 - x0) / 8;
    for (int sy = y0; sy < y1; sy++)
        ESP_RETURN_ON_ERROR(veri(kare + sy * EPD_SATIR + x0 / 8, bayt), TAG, "satır");

    ESP_RETURN_ON_ERROR(guncelle(0xFF, BUSY_KISA_MS), TAG, "kısmi güncelleme");
    s_kismi++;
    return ESP_OK;
}

/* Bölgenin eski (0x26) ve yeni (0x24) belleğini yazıp kısmi günceller. yeni NULL: beyaz. */
static esp_err_t bolge_adim(const uint8_t *yeni, uint8_t eski, int x0, int y0, int w, int h)
{
    size_t n = (size_t)(w / 8) * h;
    donanim_reset();
    K(0x18); D(0x80);
    K(0x3C); D(0x80);
    ESP_RETURN_ON_ERROR(pencere(x0, x0 + w - 1, y0, y0 + h - 1), TAG, "pencere");
    K(0x26); ESP_RETURN_ON_ERROR(doldur(eski, n), TAG, "RAM 0x26");
    ESP_RETURN_ON_ERROR(pencere(x0, x0 + w - 1, y0, y0 + h - 1), TAG, "pencere");
    K(0x24); ESP_RETURN_ON_ERROR(yeni ? veri(yeni, n) : doldur(0xFF, n), TAG, "RAM 0x24");
    return guncelle(0xFF, BUSY_KISA_MS);
}

esp_err_t epd_bolge_yenile(const uint8_t *veri1, int x0, int y0, int w, int h)
{
    ESP_RETURN_ON_FALSE(!(x0 & 7) && !(w & 7) && w > 0 && h > 0 && x0 >= 0 && y0 >= 0 && x0 + w <= EPD_W && y0 + h <= EPD_H,
                        ESP_ERR_INVALID_ARG, TAG, "bölge");
    ESP_RETURN_ON_ERROR(epd_uyandir(EPD_KIP_TAM), TAG, "uyandır");
    K(0x24); ESP_RETURN_ON_ERROR(doldur(0xFF, EPD_BOYUT), TAG, "RAM 0x24");
    K(0x26); ESP_RETURN_ON_ERROR(doldur(0xFF, EPD_BOYUT), TAG, "RAM 0x26");
    ESP_RETURN_ON_ERROR(bolge_adim(NULL, 0x00, x0, y0, w, h), TAG, "silme");
    ESP_RETURN_ON_ERROR(bolge_adim(veri1, 0xFF, x0, y0, w, h), TAG, "yazma");
    s_kismi++;
    return ESP_OK;
}

/* Good Display'in 4 gri dönüşümü: 2 bitlik pikselden iki bellek biti (In2bytes_Out1byte_RAM1/2). */
static uint8_t gri_bit(uint8_t a, uint8_t b, bool ikinci)
{
    uint8_t out = 0, t[2] = { a, b };
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < 4; i++) {
            uint8_t p = t[k] & 0xC0;
            bool bir = ikinci ? (p == 0xC0 || p == 0x80) : (p == 0xC0 || p == 0x40);
            out = (uint8_t)((out << 1) | (bir ? 1 : 0));
            t[k] <<= 2;
        }
    return out;
}

esp_err_t epd_gri4_goster(const uint8_t *kare2bit)
{
    ESP_RETURN_ON_FALSE(!s_uyuyor && s_kip == EPD_KIP_GRI4, ESP_ERR_INVALID_STATE, TAG, "önce epd_uyandir(GRI4)");
    static uint8_t satir[EPD_SATIR];
    for (int ram = 0; ram < 2; ram++) {
        K(ram ? 0x26 : 0x24);
        for (int y = 0; y < EPD_H; y++) {
            const uint8_t *s = kare2bit + y * EPD_SATIR * 2;
            for (int i = 0; i < EPD_SATIR; i++)
                satir[i] = (uint8_t)~gri_bit(s[2 * i], s[2 * i + 1], ram == 1);
            ESP_RETURN_ON_ERROR(veri(satir, EPD_SATIR), TAG, "gri satır");
        }
    }
    ESP_RETURN_ON_ERROR(guncelle(0xD7, BUSY_TAM_MS), TAG, "güncelleme");
    s_kismi = 0;
    return ESP_OK;
}

esp_err_t epd_uyu(void)
{
    if (s_uyuyor) return ESP_OK;
    K(0x10); D(0x01);               /* derin uyku kipi 1 */
    gecikme(100);
    s_uyuyor = true;
    s_temel = false;
    return ESP_OK;
}

esp_err_t epd_hat_denetle(int *busy_once, int *yuksek_ms, int *toplam_ms)
{
    ESP_RETURN_ON_FALSE(s_kurulu, ESP_ERR_INVALID_STATE, TAG, "önce epd_baslat");
    *busy_once = gpio_get_level(EPD_PIN_BUSY);
    donanim_reset();
    ESP_ERROR_CHECK_WITHOUT_ABORT(komut(0x12));
    int64_t t0 = esp_timer_get_time(), yukselis = -1, dusus = -1;
    while ((esp_timer_get_time() - t0) < 500000) {          /* 500 ms gözle */
        int b = gpio_get_level(EPD_PIN_BUSY);
        int64_t t = esp_timer_get_time() - t0;
        if (b && yukselis < 0) yukselis = t;
        if (!b && yukselis >= 0) { dusus = t; break; }
        esp_rom_delay_us(100);
    }
    *yuksek_ms = (yukselis >= 0 && dusus >= 0) ? (int)((dusus - yukselis) / 1000) : -1;
    *toplam_ms = (int)((esp_timer_get_time() - t0) / 1000);
    s_uyuyor = false;              /* SWRESET sonrası panel uyanık ama kurulmamış */
    s_temel = false;
    epd_uyu();
    return (yukselis >= 0 && dusus >= 0) ? ESP_OK : ESP_ERR_NOT_FOUND;
}

void epd_pinleri_tut(void)
{
    gpio_set_level(EPD_PIN_RST, 1);
    gpio_set_direction(EPD_PIN_CS, GPIO_MODE_OUTPUT);
    gpio_set_level(EPD_PIN_CS, 1);
    gpio_hold_en(EPD_PIN_RST);
    gpio_hold_en(EPD_PIN_CS);
    gpio_deep_sleep_hold_en();
}

int      epd_busy(void)         { return gpio_get_level(EPD_PIN_BUSY); }
uint32_t epd_son_sure_ms(void)  { return s_son_ms; }
int      epd_kismi_sayisi(void) { return s_kismi; }
bool     epd_uyuyor(void)       { return s_uyuyor; }
