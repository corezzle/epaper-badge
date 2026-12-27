/* İvme sensörü (ICM-42670-P, I2C 0x68; SiP şeması ICM-42686 diyor ama WHO_AM_I 0x67 = ICM-42670-P). 2026-12-25.
 * Kaynak: NarRTOS embedded-wear-os src/drivers/imu/icm42670_driver.cpp (saatte kartta doğrulanmış sıra ve eşikler),
 * yaka kartına uyarlandı: PMIC ile ortak yazılım I2C (pmic_hat_*). Kesme hattı (INT1 → GPIO21) yalnız düşme için:
 * düşmede hat düşük olur ve durum okunana dek öyle kalır (latched); kart bununla uykudan uyanır (2026-12-25).
 * DMP güç tasarrufu KAPALI (WOM olmadan pedometre/düşme çalışsın diye; saat notu 2026-11-06).
 * Beslemesi ALDO4 (VDDIO, 3,3 V; açılışta açılır). Sensör kart uyurken de kendi başına sayar.
 * 1. adım: yalnız konsol (imu adim / imu izle). Panele gönderim yok. */
#include <stdio.h>
#include <string.h>
#include "imu.h"
#include "pmic.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rom/ets_sys.h"
#include "driver/gpio.h"

#define INT_GPIO            GPIO_NUM_21

#define ADR                 0x68
#define R_MCLK_RDY          0x00
#define R_SIGNAL_PATH_RESET 0x02
#define R_INT_CONFIG        0x06     /* bit2 latched, bit1 push-pull, bit0 polarite (0 = aktif düşük) */
#define R_INT_SOURCE0       0x2B
#define R_INT_SOURCE1       0x2C
#define R_APEX_DATA0        0x31     /* 0x31..0x34: adım (2), kadans, etkinlik */
#define R_APEX_DATA4        0x1D     /* düşme süresi (2) */
#define R_ACCEL_X1          0x0B
#define R_INT_STATUS        0x3A
#define R_INT_STATUS2       0x3B
#define R_INT_STATUS3       0x3C     /* bit5 adım, bit4 adım taşma, bit2 düşme, bit1 low-g */
#define R_PWR_MGMT0         0x1F
#define R_ACCEL_CONFIG0     0x21
#define R_APEX_CONFIG0      0x25
#define R_APEX_CONFIG1      0x26
#define R_WOM_CONFIG        0x27
#define R_WHO_AM_I          0x75
#define R_BLK_SEL_W         0x79
#define R_MADDR_W           0x7A
#define R_M_W               0x7B
#define R_BLK_SEL_R         0x7C
#define R_MADDR_R           0x7D
#define R_M_R               0x7E

#define M1_INT_SOURCE6      0x2F
#define M1_APEX_CONFIG5     0x47
#define M1_APEX_CONFIG9     0x48
#define M1_APEX_CONFIG10    0x49
#define M1_APEX_CONFIG11    0x4A
#define M1_APEX_CONFIG12    0x67

#define PWR_IDLE            (1 << 4)
#define PWR_ACCEL_LP        0x02
#define APEX0_MEM_RESET     (1 << 0)
#define APEX0_INIT_EN       (1 << 2)
#define APEX1_PED           (1 << 3)
#define APEX1_FF            (1 << 5)
#define APEX1_ODR_50HZ      0x02

static bool s_hazir;
static uint32_t s_nesil;                /* her kurulumda +1: sensörün adım sayacı sıfırlandı */

static esp_err_t yaz(uint8_t r, uint8_t v)              { return pmic_hat_yaz(ADR, r, v); }
static esp_err_t oku(uint8_t r, uint8_t *v, size_t n)   { return pmic_hat_oku(ADR, r, v, n); }

/* MREG erişimi için iç saat açık olmalı (PWR_MGMT0.IDLE). Saat notu: saat kapalıyken MREG'e dokunmak çipi kilitler. */
static esp_err_t mclk_ac(uint8_t *eski)
{
    if (oku(R_PWR_MGMT0, eski, 1) != ESP_OK || yaz(R_PWR_MGMT0, *eski | PWR_IDLE) != ESP_OK) return ESP_FAIL;
    for (int i = 0; i < 20; i++) {
        uint8_t r = 0;
        if (oku(R_MCLK_RDY, &r, 1) == ESP_OK && (r & 0x08)) return ESP_OK;
        vTaskDelay(1);
    }
    yaz(R_PWR_MGMT0, *eski);
    return ESP_ERR_TIMEOUT;
}

static esp_err_t m1_yaz(uint8_t a, uint8_t v)
{
    uint8_t p;
    if (mclk_ac(&p) != ESP_OK) return ESP_FAIL;
    esp_err_t e = yaz(R_BLK_SEL_W, 0);
    if (e == ESP_OK) e = yaz(R_MADDR_W, a);
    if (e == ESP_OK) e = yaz(R_M_W, v);
    ets_delay_us(20);
    yaz(R_PWR_MGMT0, p);
    return e;
}

static esp_err_t m1_oku(uint8_t a, uint8_t *v)
{
    uint8_t p;
    if (mclk_ac(&p) != ESP_OK) return ESP_FAIL;
    esp_err_t e = yaz(R_BLK_SEL_R, 0);
    if (e == ESP_OK) e = yaz(R_MADDR_R, a);
    ets_delay_us(20);
    if (e == ESP_OK) e = oku(R_M_R, v, 1);
    ets_delay_us(20);
    yaz(R_PWR_MGMT0, p);
    return e;
}

static esp_err_t dmp_surdur(void);

/* DMP bellek sıfırlama + başlatma (TDK sırası; saat kartında doğrulandı). Güç tasarrufu biti 0. */
static esp_err_t dmp_kur(void)
{
    uint8_t p;
    if (mclk_ac(&p) != ESP_OK) return ESP_FAIL;
    esp_err_t e = yaz(R_APEX_CONFIG0, APEX0_MEM_RESET);
    vTaskDelay(pdMS_TO_TICKS(2));
    bool bitti = false;
    for (int i = 0; e == ESP_OK && i < 50; i++) {
        uint8_t v = 0;
        if (oku(R_APEX_CONFIG0, &v, 1) == ESP_OK && !(v & APEX0_MEM_RESET)) { bitti = true; break; }
        vTaskDelay(1);
    }
    yaz(R_PWR_MGMT0, p);
    if (e != ESP_OK || !bitti) return ESP_ERR_TIMEOUT;
    return dmp_surdur();
}

/* DMP_INIT_EN: özellik değişiminden sonra DMP yeniden başlatılır (TDK inv_imu_resume_dmp), bit temizlenene dek beklenir. */
static esp_err_t dmp_surdur(void)
{
    esp_err_t e = yaz(R_APEX_CONFIG0, APEX0_INIT_EN);
    for (int i = 0; e == ESP_OK && i < 60; i++) {
        uint8_t v = 0;
        if (oku(R_APEX_CONFIG0, &v, 1) == ESP_OK && !(v & APEX0_INIT_EN)) return ESP_OK;
        vTaskDelay(1);
    }
    return ESP_ERR_TIMEOUT;
}

esp_err_t imu_baslat(void)
{
    s_hazir = false;
    if (pmic_aldo4_33() != ESP_OK) { printf("[imu] ALDO4 acilamadi\n"); return ESP_FAIL; }
    vTaskDelay(pdMS_TO_TICKS(20));
    uint8_t kim = 0;
    if (oku(R_WHO_AM_I, &kim, 1) != ESP_OK || kim != 0x67) {
        printf("[imu] sensor yok (WHO_AM_I=0x%02X)\n", kim);
        return ESP_ERR_NOT_FOUND;
    }
    /* Kart her açılışta (uyanış değil, hafif uyku RAM'i korur) sensör sıfırlanır: adım sayısı açılışta 0'dan başlar. */
    if (yaz(R_SIGNAL_PATH_RESET, 0x10) != ESP_OK) return ESP_FAIL;
    vTaskDelay(pdMS_TO_TICKS(5));
    uint8_t st;
    oku(R_INT_STATUS, &st, 1);
    yaz(R_INT_SOURCE0, 0x00);                              /* INT1'e RESET_DONE gitmesin (hat kullanılmıyor) */
    esp_err_t e = yaz(R_ACCEL_CONFIG0, (0x01 << 5) | 0x0A); /* FS_SEL 1 = ±8 g (4096 LSB/g), 50 Hz; saat sürücüsüyle aynı */
    if (e == ESP_OK) e = yaz(R_PWR_MGMT0, PWR_ACCEL_LP);  /* ivme düşük güç, jiroskop kapalı */
    if (e != ESP_OK) { printf("[imu] ivme ayarlanamadi\n"); return e; }
    vTaskDelay(pdMS_TO_TICKS(2));
    e = dmp_kur();
    /* Düşme eşikleri (saat sürücüsü / TDK varsayılanları): low-g 563 mg, high-g 2500 mg, düşme 10-204 cm, 2 sn bekleme. */
    if (e == ESP_OK) e = m1_yaz(M1_APEX_CONFIG10, (17 << 3) | 0);
    if (e == ESP_OK) e = m1_yaz(M1_APEX_CONFIG11, (9 << 3) | 0);
    if (e == ESP_OK) e = m1_yaz(M1_APEX_CONFIG5, (2 << 6) | (4 << 3) | 4);
    if (e == ESP_OK) e = m1_yaz(M1_APEX_CONFIG12, (5 << 4) | 0);
    if (e == ESP_OK) { uint8_t v = 0; e = m1_oku(M1_APEX_CONFIG9, &v); if (e == ESP_OK) e = m1_yaz(M1_APEX_CONFIG9, (v & 0x0F) | (7 << 4)); }
    if (e == ESP_OK) e = yaz(R_INT_CONFIG, 0x06);           /* latched, push-pull, aktif düşük (saat sürücüsüyle aynı) */
    if (e == ESP_OK) e = m1_yaz(M1_INT_SOURCE6, 1 << 7);    /* yalnız düşme → INT1 (adım hattı tetiklemez) */
    if (e == ESP_OK) e = yaz(R_INT_SOURCE1, 0);
    if (e == ESP_OK) e = yaz(R_WOM_CONFIG, 0);
    if (e == ESP_OK) e = yaz(R_APEX_CONFIG1, APEX1_ODR_50HZ | APEX1_PED | APEX1_FF);
    if (e == ESP_OK) e = dmp_surdur();
    if (e != ESP_OK) { printf("[imu] adim/dusme motoru kurulamadi (ivme okunabilir)\n"); }
    gpio_config_t g = { .pin_bit_mask = 1ULL << INT_GPIO, .mode = GPIO_MODE_INPUT };   /* sensör kendisi sürer */
    gpio_config(&g);
    oku(R_INT_STATUS, &st, 1);                             /* bekleyen durumlar temizlensin, hat serbest kalsın */
    { uint8_t s2[2]; oku(R_INT_STATUS2, s2, 2); }
    s_hazir = true;
    s_nesil++;
    printf("[imu] ICM-42670-P hazir (ivme 50 Hz dusuk guc, adim %s, dusme %s)\n",
           e == ESP_OK ? "acik" : "YOK", e == ESP_OK ? "acik" : "YOK");
    return ESP_OK;
}

bool imu_hazir(void) { return s_hazir; }
uint32_t imu_nesil(void) { return s_nesil; }
bool imu_uyari(void) { return s_hazir && gpio_get_level(INT_GPIO) == 0; }
int  imu_uyari_gpio(void) { return INT_GPIO; }

esp_err_t imu_adim(imu_adim_t *a)
{
    uint8_t d[4];
    if (!s_hazir || oku(R_APEX_DATA0, d, 4) != ESP_OK) return ESP_FAIL;
    a->adim = (uint16_t)((d[1] << 8) | d[0]);
    a->kadans_dk = d[2] ? (int)(50 * 60 * 4 / d[2]) : 0;   /* u6.2 örnek periyodu → adım/dk */
    a->etkinlik = d[3] & 0x03;
    return ESP_OK;
}

esp_err_t imu_ivme(int *x, int *y, int *z)
{
    uint8_t d[6];
    if (!s_hazir || oku(R_ACCEL_X1, d, 6) != ESP_OK) return ESP_FAIL;
    *x = (int16_t)((d[0] << 8) | d[1]) * 1000 / 4096;      /* mg (±8 g) — 2026-12-25 kartta: durgunken 465 mg okunuyordu, ölçek yarımdı */
    *y = (int16_t)((d[2] << 8) | d[3]) * 1000 / 4096;
    *z = (int16_t)((d[4] << 8) | d[5]) * 1000 / 4096;
    return ESP_OK;
}

esp_err_t imu_olay(imu_olay_t *o)
{
    memset(o, 0, sizeof *o);
    uint8_t s[2];
    if (!s_hazir || oku(R_INT_STATUS2, s, 2) != ESP_OK) return ESP_FAIL;   /* okuyunca temizlenir */
    o->adim = s[1] & 0x20;
    o->dusme = s[1] & 0x04;
    o->lowg = s[1] & 0x02;
    if (o->dusme) {
        uint8_t f[2] = { 0 };
        if (oku(R_APEX_DATA4, f, 2) == ESP_OK) {
            float t = ((f[1] << 8) | f[0]) / 50.0f;            /* sn */
            o->dusme_cm = (int)(0.5f * 9.81f * t * t * 100.0f);
        }
    }
    return ESP_OK;
}
