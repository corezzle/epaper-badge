/* AXP2101: güç tuşu + pil. Kayıt adresleri NarRTOS axp2101_driver.cpp ile aynı (veri sayfası V1.4).
 *
 * 2026-12-24: Pulsar 68:70'te ESP-IDF i2c_master sürücüsü her işlemde "transaction timeout" verdi (100 ve 10 kHz),
 * aynı hatlarda yazılımla (bit-bang) yoklamada 0x34 (PMIC), 0x40 ve 0x51 cevap verdi. Bu yüzden PMIC'le yazılım
 * I2C'si (~20 kHz, açık-drenaj öykünmesi, saat uzatma beklenir) konuşulur. Birkaç bayt/sn: maliyeti önemsiz. */
#include <stdio.h>
#include "pmic.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "rom/ets_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define SDA        15
#define SCL        14
#define ADR        0x34

#define R_STAT0    0x00     /* bit5 VBUS iyi */
#define R_STAT1    0x01     /* [6:5] pil akım yönü: 01 şarj */
#define R_GAUGE    0x18     /* bit3 yakıt göstergesi, bit1 şarj etkin */
#define R_ADC_EN   0x30
#define R_VBAT_H   0x34
#define R_IRQ_EN1  0x41     /* bit3 güç tuşu kısa, bit2 uzun */
#define R_IRQ_ST1  0x49
#define R_BATDET   0x68     /* bit0 pil algılama */
#define R_SOC      0xA4

static const char *TAG = "pmic";
static bool s_hazir;
static SemaphoreHandle_t s_kilit;

/* ── yazılım I2C ─────────────────────────────────────────────────────────── */

/* SCL itme-çekme sürülür (tek yönetici biziz; AXP2101 saat uzatmaz): Pulsar'da hatta dış pull-up yok gibi,
 * iç ~45 kΩ ile SCL yeterince yükselmiyordu (i2c_master zaman aşımı, bozuk okumalar). SDA: yazarken itme-çekme,
 * ACK/okuma sırasında bırakılır (iç pull-up); bırakılan SDA'yı örneklemeden önce uzun beklenir. */
static inline void bekle(void) { ets_delay_us(10); }
static inline void uzun(void)  { ets_delay_us(60); }
static inline void scl(int v)     { gpio_set_level(SCL, v); }
static inline void sda_sur(int v) { gpio_set_level(SDA, v); gpio_set_direction(SDA, GPIO_MODE_INPUT_OUTPUT); }
static inline void sda_birak(void){ gpio_set_direction(SDA, GPIO_MODE_INPUT); }

static void basla(void) { sda_sur(1); bekle(); scl(1); bekle(); sda_sur(0); bekle(); scl(0); bekle(); }
static void bitir(void) { sda_sur(0); bekle(); scl(1); bekle(); sda_sur(1); bekle(); sda_birak(); }

static bool bayt_yaz(uint8_t b)
{
    ets_delay_us(2);                                   /* önceki ACK'i tutan cihaz SDA'yı bıraksın */
    for (int i = 7; i >= 0; i--) { sda_sur((b >> i) & 1); bekle(); scl(1); bekle(); scl(0); }
    sda_birak(); uzun(); scl(1); bekle();
    bool ack = gpio_get_level(SDA) == 0;
    scl(0); bekle();
    return ack;
}

static uint8_t bayt_oku(bool son)
{
    uint8_t b = 0;
    sda_birak();
    for (int i = 0; i < 8; i++) { uzun(); scl(1); bekle(); b = (b << 1) | gpio_get_level(SDA); scl(0); }
    ets_delay_us(2);
    sda_sur(son); bekle(); scl(1); bekle(); scl(0); bekle(); sda_birak();   /* son baytta NACK */
    return b;
}

static esp_err_t oku1(uint8_t r, uint8_t *v, size_t n)
{
    xSemaphoreTake(s_kilit, portMAX_DELAY);
    esp_err_t e = ESP_ERR_NOT_FOUND;
    basla();
    if (bayt_yaz(ADR << 1) && bayt_yaz(r)) {
        basla();                                       /* yeniden başlat */
        if (bayt_yaz((ADR << 1) | 1)) {
            for (size_t i = 0; i < n; i++) v[i] = bayt_oku(i == n - 1);
            e = ESP_OK;
        }
    }
    bitir();
    xSemaphoreGive(s_kilit);
    return e;
}

static esp_err_t yaz1(uint8_t r, uint8_t v)
{
    xSemaphoreTake(s_kilit, portMAX_DELAY);
    basla();
    esp_err_t e = bayt_yaz(ADR << 1) && bayt_yaz(r) && bayt_yaz(v) ? ESP_OK : ESP_ERR_NOT_FOUND;
    bitir();
    xSemaphoreGive(s_kilit);
    return e;
}

static uint32_t s_hata;                 /* tekrar gerektiren işlem sayısı (tanı) */
static esp_err_t oku(uint8_t r, uint8_t *v, size_t n)
{
    for (int i = 0; i < 5; i++) { if (oku1(r, v, n) == ESP_OK) return ESP_OK; s_hata++; ets_delay_us(200); }
    return ESP_ERR_NOT_FOUND;
}
static esp_err_t yaz(uint8_t r, uint8_t v)
{
    for (int i = 0; i < 5; i++) { if (yaz1(r, v) == ESP_OK) return ESP_OK; s_hata++; ets_delay_us(200); }
    return ESP_ERR_NOT_FOUND;
}

static esp_err_t bit_ac(uint8_t r, uint8_t m)
{
    uint8_t v; esp_err_t e = oku(r, &v, 1);
    return e == ESP_OK && !(v & m) ? yaz(r, v | m) : e;
}

/* ── genel ───────────────────────────────────────────────────────────────── */

esp_err_t pmic_baslat(void)
{
    if (s_hazir) return ESP_OK;
    if (!s_kilit) s_kilit = xSemaphoreCreateMutex();
    gpio_config_t gc = { .pin_bit_mask = (1ULL << SDA), .mode = GPIO_MODE_INPUT, .pull_up_en = 1 };
    gpio_config(&gc);
    gpio_config_t gk = { .pin_bit_mask = (1ULL << SCL), .mode = GPIO_MODE_INPUT_OUTPUT, .pull_up_en = 1 };
    gpio_config(&gk);
    gpio_set_level(SCL, 1);
    ets_delay_us(100);
    for (int i = 0; i < 9 && !gpio_get_level(SDA); i++) { scl(0); bekle(); scl(1); bekle(); }   /* takılı cihazı kurtar */
    bitir();
    uint8_t id = 0;
    esp_err_t e = oku(0x03, &id, 1);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "0x34 cevap yok (SDA=%d SCL=%d)", gpio_get_level(SDA), gpio_get_level(SCL));
        return e;
    }
    /* Yalnız okuma/kesme ayarı: raylara ve şarj akımına dokunulmaz. */
    bit_ac(R_ADC_EN, 0x01);          /* VBAT ölçümü */
    bit_ac(R_BATDET, 0x01);          /* pil algılama */
    bit_ac(R_GAUGE, 0x08);           /* yakıt göstergesi (yüzde) */
    bit_ac(R_IRQ_EN1, 0x03);         /* güç tuşu basma (bit1, düşen kenar) ve bırakma (bit0, yükselen kenar) */
    /* Uzun basış (5 sn) yazılımda ölçülür. PMIC'in "PWRON > OFFLEVEL ise kapat" süresi varsayılan 6 sn idi (REG27=0x15):
     * 5 sn'ye çok yakın, Wi-Fi'ye girerken kart kapanabilirdi → 10 sn (REG 0x27[3:2] = 11). Diğer bitler aynı. */
    { uint8_t r; if (oku(0x27, &r, 1) == ESP_OK && (r & 0x0C) != 0x0C) yaz(0x27, r | 0x0C); }
    /* PMIC'in kendi uzun basış kapatması KAPALI (REG 0x22 bit1 = 0): kapatma yazılımdan yapılır (10 sn), önce ekrana
     * "Kapandı" yazılır. Çip kendisi keserse ekrana yazacak zaman kalmaz. */
    { uint8_t r; if (oku(0x22, &r, 1) == ESP_OK && (r & 0x02)) yaz(0x22, r & ~0x02); }
    yaz(R_IRQ_ST1, 0x0F);            /* açılıştan kalan tuş bitlerini temizle */
    uint8_t g = 0; oku(R_GAUGE, &g, 1);
    s_hazir = true;
    uint8_t r27 = 0; oku(0x27, &r27, 1);
    uint8_t ac = 0, kp = 0, r22 = 0, r10 = 0;
    oku(0x20, &ac, 1); oku(0x21, &kp, 1); oku(0x22, &r22, 1); oku(0x10, &r10, 1);
    printf("[pmic] acilis 0x%02X:%s%s%s%s%s | kapanis 0x%02X:%s%s%s%s%s | REG22=0x%02X REG10=0x%02X\n",
           ac, ac & 0x01 ? " guc-tusu" : "", ac & 0x02 ? " IRQ" : "", ac & 0x04 ? " USB-takildi" : "",
           ac & 0x10 ? " pil-takildi" : "", ac & 0x20 ? " EN" : "",
           kp, kp & 0x01 ? " guc-tusu-kisa" : "", kp & 0x02 ? " yazilim" : "", kp & 0x04 ? " guc-tusu-uzun" : "",
           kp & 0x08 ? " VSYS-dusuk" : "", kp & 0x20 ? " DCDC-dusuk" : "", r22, r10);
    printf("[pmic] hazir id=0x%02X sarj_etkin=%d REG27=0x%02X (yazilim I2C)\n", id, (g >> 1) & 1, r27);
    pmic_durum_yaz();
    return ESP_OK;
}

bool pmic_hazir(void) { return s_hazir; }

bool pmic_tus_kisa(void)
{
    uint8_t st;
    if (!s_hazir || oku(R_IRQ_ST1, &st, 1) != ESP_OK || !(st & 0x08)) return false;
    yaz(R_IRQ_ST1, 0x08);
    return true;
}

int pmic_tus_olay(void)
{
    uint8_t st;
    if (!s_hazir || oku(R_IRQ_ST1, &st, 1) != ESP_OK || !(st & 0x0F)) return 0;
    yaz(R_IRQ_ST1, st & 0x0F);
    return (st & 0x02 ? PMIC_TUS_BASILDI : 0) | (st & 0x01 ? PMIC_TUS_BIRAKILDI : 0);
}

void pmic_kapat(void)
{
    if (!s_hazir) return;
    uint8_t r = 0;
    oku(0x10, &r, 1);
    printf("[pmic] kapatiliyor (REG10 bit0)\n");
    fflush(stdout);
    yaz(0x10, r | 0x01);                 /* yazılımla kapatma; güç tuşuyla (ONLEVEL) yeniden açılır */
}

bool pmic_tus_bekliyor(void)
{
    uint8_t st;
    return s_hazir && oku(R_IRQ_ST1, &st, 1) == ESP_OK && (st & 0x03);
}

bool pmic_tus_uzun(void)
{
    uint8_t st;
    if (!s_hazir || oku(R_IRQ_ST1, &st, 1) != ESP_OK || !(st & 0x04)) return false;
    yaz(R_IRQ_ST1, 0x04);
    return true;
}

uint8_t pmic_tus_sure_ayari(void) { uint8_t v = 0; if (s_hazir) oku(0x27, &v, 1); return v; }

esp_err_t pmic_pil(pmic_pil_t *p)
{
    *p = (pmic_pil_t){ 0 };
    if (!s_hazir) return ESP_ERR_INVALID_STATE;
    uint8_t soc, v[2], s0, s1;
    esp_err_t e = oku(R_SOC, &soc, 1);
    if (e == ESP_OK) e = oku(R_VBAT_H, v, 2);
    if (e == ESP_OK) e = oku(R_STAT0, &s0, 1);
    if (e == ESP_OK) e = oku(R_STAT1, &s1, 1);
    if (e != ESP_OK) return e;
    p->mv = ((v[0] & 0x1F) << 8) | v[1];
    p->var = p->mv >= 2500;                 /* boş BAT pini ~0,8 V okunur */
    p->yuzde = soc > 100 ? 100 : soc;
    p->usb = (s0 >> 5) & 1;
    p->sarj = p->var && ((s1 >> 5) & 3) == 1;
    return ESP_OK;
}

void pmic_nedenler(uint8_t *a, uint8_t *k) { *a = *k = 0; if (s_hazir) { oku(0x20, a, 1); oku(0x21, k, 1); } }

void pmic_dokum(void)
{
    if (!s_hazir) { printf("[pmic] yok\n"); return; }
    for (int r = 0; r < 0x70; r += 16) {
        printf("[pmic] %02X:", r);
        for (int i = 0; i < 16; i++) { uint8_t v; if (oku(r + i, &v, 1) == ESP_OK) printf(" %02X", v); else printf(" --"); }
        printf("\n");
    }
}

void pmic_pil_testi(void)
{
    uint8_t g, s0, s1, v[2];
    if (!s_hazir || oku(R_GAUGE, &g, 1) != ESP_OK) { printf("[piltest] PMIC yok\n"); return; }
    for (int i = -3; i < 20; i++) {
        if (i == 0)  { yaz(R_GAUGE, g & ~0x02); printf("[piltest] sarj DURDURULDU\n"); }
        if (i == 15) { yaz(R_GAUGE, g);         printf("[piltest] sarj geri acildi\n"); }
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (oku(R_VBAT_H, v, 2) == ESP_OK && oku(R_STAT0, &s0, 1) == ESP_OK && oku(R_STAT1, &s1, 1) == ESP_OK)
            printf("[piltest] %3d sn  %d mV  STAT0=%02X STAT1=%02X\n", i, ((v[0] & 0x1F) << 8) | v[1], s0, s1);
    }
    printf("[piltest] BITTI\n");
}

void pmic_durum_yaz(void)
{
    pmic_pil_t p;
    esp_err_t e = pmic_pil(&p);
    if (e != ESP_OK) { printf("[pmic] durum %s\n", esp_err_to_name(e)); return; }
    printf("[pmic] durum pil=%d yuzde=%d mv=%d sarj=%d usb=%d tekrar=%lu\n", p.var, p.yuzde, p.mv, p.sarj, p.usb, (unsigned long)s_hata);
}

/* ── tanı: aynı hattaki diğer cihazlar (YALNIZ OKUMA) ───────────────────────
 * 2026-12-25: SiP şeması (s.5) aynı ESP32_SCL/SDA hattında ICM-42686-P ivme/jiroskop (AD0=GND → 0x68, VDDIO=ALDO4)
 * ve PCF85063 RTC (0x51) gösteriyor. Bu bölüm hiçbir cihaza ve hiçbir yazmaca YAZMAZ: adres yoklaması okuma
 * yönünde yapılır (tek bayt okunur, NACK), PMIC'ten yalnız ALDO4 açık/gerilim okunur. */
static bool adres_var(uint8_t adr)
{
    xSemaphoreTake(s_kilit, portMAX_DELAY);
    basla();
    bool ack = bayt_yaz((adr << 1) | 1);
    if (ack) (void)bayt_oku(true);
    bitir();
    xSemaphoreGive(s_kilit);
    return ack;
}

static esp_err_t adr_oku(uint8_t adr, uint8_t r, uint8_t *v, size_t n)
{
    xSemaphoreTake(s_kilit, portMAX_DELAY);
    esp_err_t e = ESP_ERR_NOT_FOUND;
    basla();
    if (bayt_yaz(adr << 1) && bayt_yaz(r)) {
        basla();
        if (bayt_yaz((adr << 1) | 1)) {
            for (size_t i = 0; i < n; i++) v[i] = bayt_oku(i == n - 1);
            e = ESP_OK;
        }
    }
    bitir();
    xSemaphoreGive(s_kilit);
    return e;
}

void pmic_imu_tani(void)
{
    if (!s_hazir) { printf("[imu] PMIC/I2C hazir degil\n"); return; }
    uint8_t en = 0, v4 = 0;
    if (oku(0x90, &en, 1) == ESP_OK && oku(0x95, &v4, 1) == ESP_OK)
        printf("[imu] ALDO4 (IMU VDDIO): %s, ayar %d mV (REG90=0x%02X)\n",
               en & 0x08 ? "ACIK" : "KAPALI", 500 + 100 * (v4 & 0x1F), en);
    else printf("[imu] ALDO4 okunamadi\n");
    printf("[imu] hat taramasi:");
    int say = 0;
    for (uint8_t a = 0x08; a <= 0x77; a++) if (adres_var(a)) { printf(" 0x%02X", a); say++; }
    printf("%s\n", say ? "" : " (cevap yok)");
    const uint8_t adresler[2] = { 0x68, 0x69 };
    bool bulundu = false;
    for (int i = 0; i < 2; i++) {
        uint8_t kim = 0;
        if (adr_oku(adresler[i], 0x75, &kim, 1) != ESP_OK) continue;
        bulundu = true;
        printf("[imu] 0x%02X WHO_AM_I=0x%02X %s\n", adresler[i], kim,
               kim == 0x44 ? "(ICM-42686-P)" : "(beklenen 0x44 degil)");
        uint8_t g = 0;
        if (adr_oku(adresler[i], 0x4E, &g, 1) == ESP_OK)
            printf("[imu] PWR_MGMT0=0x%02X (ivme %s)\n", g, (g & 0x03) ? "acik" : "kapali, olcum icin acilmasi gerekir");
    }
    if (!bulundu) printf("[imu] ivme sensoru 0x68/0x69'da cevap vermedi%s\n",
                         (en & 0x08) ? "" : " (ALDO4 kapali: sensorun I/O beslemesi yok olabilir)");
}

/* 2026-12-25 (kullanıcı onayıyla): ALDO4'ü elle aç/kapat. YALNIZ "imu ac" / "imu kapat" komutuyla çalışır, açılışta
 * kendiliğinden çağrılmaz; kart yeniden başlayınca PMIC fabrika durumunda (ALDO4 kapalı, 2,9 V) kalır.
 * ac: önce gerilim 3,3 V (REG95[4:0] = 28; saat yazılımı da 3,3 V kullanır), sonra REG90 bit3. Diğer bitlere dokunulmaz.
 * kapat: REG90 bit3 sıfır, gerilim açmadan önceki değere döner. */
static uint8_t s_aldo4_eski = 0xFF;

void pmic_aldo4(bool ac)
{
    if (!s_hazir) { printf("[imu] PMIC hazir degil\n"); return; }
    uint8_t en, v;
    if (oku(0x90, &en, 1) != ESP_OK || oku(0x95, &v, 1) != ESP_OK) { printf("[imu] PMIC okunamadi\n"); return; }
    if (ac) {
        if (s_aldo4_eski == 0xFF) s_aldo4_eski = v;
        if ((v & 0x1F) != 28) yaz(0x95, (v & ~0x1F) | 28);
        if (!(en & 0x08)) yaz(0x90, en | 0x08);
        vTaskDelay(pdMS_TO_TICKS(50));                 /* sensör açılsın */
    } else {
        if (en & 0x08) yaz(0x90, en & ~0x08);
        if (s_aldo4_eski != 0xFF) { yaz(0x95, s_aldo4_eski); s_aldo4_eski = 0xFF; }
    }
    oku(0x90, &en, 1); oku(0x95, &v, 1);
    printf("[imu] ALDO4 simdi %s, %d mV (REG90=0x%02X)\n", en & 0x08 ? "ACIK" : "KAPALI", 500 + 100 * (v & 0x1F), en);
    if (!ac) return;
    uint8_t k = 0;
    if (adr_oku(0x68, 0x75, &k, 1) == ESP_OK)
        printf("[imu] 0x68 WHO_AM_I=0x%02X %s\n", k, k == 0x44 ? "(ICM-42686-P, beklenen)" : "(beklenen 0x44 degil)");
    else printf("[imu] 0x68 hala cevap vermiyor\n");
    if (adr_oku(0x18, 0x0F, &k, 1) == ESP_OK) printf("[imu] 0x18 kimlik (REG0F)=0x%02X\n", k);
    else printf("[imu] 0x18 kimlik okunamadi\n");
}

/* Aynı hattaki diğer cihazlar için genel okuma/yazma (imu.c). Kilit PMIC ile ortaktır. */
esp_err_t pmic_hat_oku(uint8_t adr, uint8_t r, uint8_t *v, size_t n)
{
    if (!s_hazir) return ESP_ERR_INVALID_STATE;
    for (int i = 0; i < 3; i++) { if (adr_oku(adr, r, v, n) == ESP_OK) return ESP_OK; ets_delay_us(200); }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t pmic_hat_yaz(uint8_t adr, uint8_t r, uint8_t v)
{
    if (!s_hazir) return ESP_ERR_INVALID_STATE;
    for (int i = 0; i < 3; i++) {
        xSemaphoreTake(s_kilit, portMAX_DELAY);
        basla();
        bool ok = bayt_yaz(adr << 1) && bayt_yaz(r) && bayt_yaz(v);
        bitir();
        xSemaphoreGive(s_kilit);
        if (ok) return ESP_OK;
        ets_delay_us(200);
    }
    return ESP_ERR_NOT_FOUND;
}

/* Açılışta (imu_baslat): ALDO4 3,3 V açık. Saat yazılımı da aynı SiP'te ALDO4'ü 3,3 V açar (2026-12-25 onay). */
esp_err_t pmic_aldo4_33(void)
{
    if (!s_hazir) return ESP_ERR_INVALID_STATE;
    uint8_t en, v;
    if (oku(0x90, &en, 1) != ESP_OK || oku(0x95, &v, 1) != ESP_OK) return ESP_ERR_NOT_FOUND;
    if ((v & 0x1F) != 28 && yaz(0x95, (v & ~0x1F) | 28) != ESP_OK) return ESP_ERR_NOT_FOUND;
    if (!(en & 0x08) && yaz(0x90, en | 0x08) != ESP_OK) return ESP_ERR_NOT_FOUND;
    return ESP_OK;
}
