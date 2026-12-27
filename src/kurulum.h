/* Kurulum kipi: kartın kendi Wi-Fi'si (WPA2, şifre her seferinde rastgele) + DNS (tüm adlar 192.168.4.1)
 * + web sayfası (src/sayfa.html). Telefon bağlanınca sayfa açılır; profil ve fotoğraf yüklenir. 2026-12-23. */
#pragma once
#include <stdbool.h>
#include "esp_err.h"

esp_err_t kurulum_baslat(char ssid[33], char sifre[16]);
void      kurulum_durdur(void);
bool      kurulum_acik(void);
bool      kurulum_bitti(void);       /* sayfa "Kaydet ve karta bas" dedi */
