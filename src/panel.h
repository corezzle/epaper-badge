/* Panel (sunucu) ile eşleme ve eşitleme (2026-12-23). Sözleşme: docs/panel-api.md.
 * Kartın anahtarı (token) eşlemenin sonunda sunucudan doğrudan gelir, NVS'te (kart/panel_tok) saklanır;
 * hiçbir zaman günlüğe basılmaz. Kayıtlı Wi-Fi'ye bağlı ve internet açıkken çağrılır. */
#pragma once
#include <stdbool.h>
#include "esp_err.h"

bool      panel_eslesik(void);
void      panel_unut(void);                 /* anahtarı siler (yeniden eşleme için) */
esp_err_t panel_esle(void);                 /* kodu e-kağıtta gösterir, onay bekler (en çok 10 dk), anahtarı saklar */
esp_err_t panel_esitle(bool zorla);         /* değişiklik varsa profili + fotoğrafı alır, kartı basar, "shown" bildirir */
void      panel_durum_yaz(void);            /* [panel] durum ... (anahtarın kendisi yazılmaz) */
