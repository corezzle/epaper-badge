#include <stdio.h>
#include <string.h>
#include "iz.h"
#include "nvs.h"
#include "esp_timer.h"

#define IZ_N 40
typedef struct { uint32_t ms; uint32_t acilis; char k[16]; } iz_t;
typedef struct { uint32_t acilis; uint8_t i; iz_t o[IZ_N]; } iz_kayit_t;
static iz_kayit_t s;
static bool s_yuklu;

static void yukle(void)
{
    if (s_yuklu) return;
    nvs_handle_t h; size_t n = sizeof s;
    if (nvs_open("iz", NVS_READWRITE, &h) == ESP_OK) {      /* NVS hazır değilse sonra yeniden denenir */
        s_yuklu = true;
        if (nvs_get_blob(h, "k", &s, &n) != ESP_OK || n != sizeof s) memset(&s, 0, sizeof s);
        s.acilis++;
        nvs_close(h);
    }
}

void iz(const char *olay)
{
    yukle();
    iz_t *o = &s.o[s.i % IZ_N];
    o->ms = (uint32_t)(esp_timer_get_time() / 1000);
    o->acilis = s.acilis;
    snprintf(o->k, sizeof o->k, "%s", olay);
    s.i = (s.i + 1) % IZ_N;
    nvs_handle_t h;
    if (nvs_open("iz", NVS_READWRITE, &h) == ESP_OK) { nvs_set_blob(h, "k", &s, sizeof s); nvs_commit(h); nvs_close(h); }
}

void iz_yaz(void)
{
    yukle();
    printf("[iz] son olaylar (acilis no / sure sn / olay), bu acilis=%lu:\n", (unsigned long)s.acilis);
    for (int j = 0; j < IZ_N; j++) {
        iz_t *o = &s.o[(s.i + j) % IZ_N];
        if (o->k[0]) printf("[iz]   #%lu %7.1f %s\n", (unsigned long)o->acilis, o->ms / 1000.0, o->k);
    }
}
