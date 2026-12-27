/* İvme sensörü ICM-42670-P (adım sayma + düşme, sensörün kendi APEX motoru). 2026-12-25. Düşmede INT1 (GPIO21) düşük olur. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct { uint16_t adim; int kadans_dk; int etkinlik; } imu_adim_t;   /* etkinlik: 0 ?, 1 yürüme, 2 koşu */
typedef struct { bool adim, dusme, lowg; int dusme_cm; } imu_olay_t;

esp_err_t imu_baslat(void);            /* ALDO4 3,3 V + sensör kurulumu (açılışta, pmic_baslat'tan sonra) */
bool      imu_hazir(void);
bool      imu_uyari(void);              /* düşme hattı düşük mü (düşme var, imu_olay ile okunup temizlenir) */
int       imu_uyari_gpio(void);         /* düşme hattının GPIO numarası (uykudan uyandırma için) */
uint32_t  imu_nesil(void);             /* sensör her kurulduğunda artar (adım sayacı o an sıfırdan başlar) */
esp_err_t imu_adim(imu_adim_t *a);     /* açılıştan beri adım (16 bit) */
esp_err_t imu_ivme(int *x, int *y, int *z);   /* mg */
esp_err_t imu_olay(imu_olay_t *o);     /* son okumadan beri olaylar (okuyunca temizlenir) */
