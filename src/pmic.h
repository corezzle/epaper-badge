/* Pulsar güç çipi (AXP2101, I2C 0x34, SDA GPIO15 / SCL GPIO14; paketin içinde). 2026-12-24.
 * Yaka kartı yalnız şunları kullanır: güç tuşu kısa basış (REG 0x49 bit3, yoklanır; PMIC_IRQ hattı bağlı değil)
 * ve pil (REG 0xA4 yüzde, 0x34/0x35 gerilim). Raylara (DCDC/LDO) DOKUNULMAZ. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    bool var;        /* pil takılı mı (gerilim >= 2,5 V) */
    int  yuzde;      /* 0-100 (yakıt göstergesi) */
    int  mv;         /* pil gerilimi */
    bool sarj;       /* şarj oluyor */
    bool usb;        /* USB gücü var */
} pmic_pil_t;

esp_err_t pmic_baslat(void);
bool      pmic_hazir(void);
bool      pmic_tus_kisa(void);           /* güç tuşuna kısa basıldı mı (okur ve temizler) */
#define PMIC_TUS_BASILDI   1
#define PMIC_TUS_BIRAKILDI 2
int       pmic_tus_olay(void);           /* güç tuşu kenarları (okur ve temizler): PMIC_TUS_* bit maskesi, tek okuma */
bool      pmic_tus_bekliyor(void);       /* kenar biti var mı (temizlemeden) */
bool      pmic_tus_uzun(void);           /* uzun basış (PMIC IRQLEVEL süresi, REG 0x27[5:4]) */
uint8_t   pmic_tus_sure_ayari(void);
void      pmic_kapat(void);              /* kartı kapatır (PMIC yazılım kapatması) */
esp_err_t pmic_pil(pmic_pil_t *p);
void      pmic_nedenler(uint8_t *acilis, uint8_t *kapanis);   /* REG 0x20 / 0x21 */
void      pmic_dokum(void);              /* tanı: 0x00-0x6F yazmaçları */
void      pmic_pil_testi(void);          /* tanı: şarj 15 sn durdurulur, pil gerilimi izlenir, sonra geri açılır */
void      pmic_durum_yaz(void);          /* konsol: [pmic] ... */
void      pmic_imu_tani(void);           /* tanı: ALDO4 durumu, I2C hat taraması, ICM-42686 kimliği (YALNIZ OKUMA) */
void      pmic_aldo4(bool ac);           /* "imu ac": ALDO4 3,3 V açık; "imu kapat": kapalı, eski gerilim (yalnız komutla) */
#include <stddef.h>
esp_err_t pmic_hat_oku(uint8_t adr, uint8_t r, uint8_t *v, size_t n);   /* aynı I2C hattındaki cihazlar (imu.c) */
esp_err_t pmic_hat_yaz(uint8_t adr, uint8_t r, uint8_t v);
esp_err_t pmic_aldo4_33(void);           /* ALDO4 3,3 V açık (ivme sensörü beslemesi), açılışta imu_baslat çağırır */
