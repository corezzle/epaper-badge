/* Açıklama: cizim.h */
#include "cizim.h"
#include <string.h>
#include "epd_ssd1677.h"

static bool s_ters, s_ayna = true;   /* panel X yönü ters (kart.c gri_yaz ile aynı bulgu) */

void cizim_yon(bool ters180, bool ayna) { s_ters = ters180; s_ayna = ayna; }

void cizim_temizle(uint8_t *k, bool siyah) { memset(k, siyah ? 0x00 : 0xFF, EPD_BOYUT); }

void cizim_piksel(uint8_t *k, int x, int y, bool siyah)
{
    if (x < 0 || y < 0 || x >= EPD_W || y >= EPD_H) return;
    if (s_ayna) x = EPD_W - 1 - x;
    if (s_ters) { x = EPD_W - 1 - x; y = EPD_H - 1 - y; }
    uint8_t *b = &k[y * EPD_SATIR + (x >> 3)];
    uint8_t m = (uint8_t)(0x80 >> (x & 7));
    if (siyah) *b &= (uint8_t)~m; else *b |= m;
}

void cizim_kutu(uint8_t *k, int x, int y, int w, int h, bool siyah)
{
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++)
            cizim_piksel(k, i, j, siyah);
}

void cizim_cerceve(uint8_t *k, int x, int y, int w, int h, int t)
{
    cizim_kutu(k, x, y, w, t, true);
    cizim_kutu(k, x, y + h - t, w, t, true);
    cizim_kutu(k, x, y, t, h, true);
    cizim_kutu(k, x + w - t, y, t, h, true);
}

void cizim_dama(uint8_t *k, int kare)
{
    for (int y = 0; y < EPD_H; y++)
        for (int x = 0; x < EPD_W; x++)
            cizim_piksel(k, x, y, ((x / kare) + (y / kare)) & 1);
}

void cizim_seritler(uint8_t *k, int g)
{
    for (int y = 0; y < EPD_H; y++)
        for (int x = 0; x < EPD_W; x++)
            cizim_piksel(k, x, y, (x / g) & 1);
}

/* bit0=a(üst) b(sağ üst) c(sağ alt) d(alt) e(sol alt) f(sol üst) g(orta) */
static const uint8_t SEG[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };

static void rakam(uint8_t *k, int x, int y, int boy, uint8_t s)
{
    int w = boy / 2, t = boy / 8 < 2 ? 2 : boy / 8, yarim = boy / 2;
    int ust = yarim - t - t / 2;                 /* dikey parça boyu */
    if (s & 0x01) cizim_kutu(k, x + t, y, w - 2 * t, t, true);
    if (s & 0x02) cizim_kutu(k, x + w - t, y + t, t, ust, true);
    if (s & 0x04) cizim_kutu(k, x + w - t, y + yarim + t / 2, t, ust, true);
    if (s & 0x08) cizim_kutu(k, x + t, y + boy - t, w - 2 * t, t, true);
    if (s & 0x10) cizim_kutu(k, x, y + yarim + t / 2, t, ust, true);
    if (s & 0x20) cizim_kutu(k, x, y + t, t, ust, true);
    if (s & 0x40) cizim_kutu(k, x + t, y + yarim - t / 2, w - 2 * t, t, true);
}

int cizim_metin7(uint8_t *k, int x, int y, int boy, const char *s)
{
    int w = boy / 2, t = boy / 8 < 2 ? 2 : boy / 8, x0 = x;
    for (; *s; s++) {
        if (*s >= '0' && *s <= '9') { rakam(k, x, y, boy, SEG[*s - '0']); x += w + 2 * t; }
        else if (*s == '-')         { rakam(k, x, y, boy, 0x40);          x += w + 2 * t; }
        else if (*s == ':') {
            cizim_kutu(k, x, y + boy / 3 - t / 2, t, t, true);
            cizim_kutu(k, x, y + 2 * boy / 3 - t / 2, t, t, true);
            x += 3 * t;
        }
        else x += w + 2 * t;
    }
    return x - x0;
}

void cizim_yon_deseni(uint8_t *k)
{
    cizim_temizle(k, false);
    cizim_cerceve(k, 0, 0, EPD_W, EPD_H, 6);
    cizim_kutu(k, 20, 20, 60, 60, true);                    /* sol üst: dolu kare */
    cizim_metin7(k, 100, 20, 80, "1");                      /* köşe numaraları */
    cizim_metin7(k, EPD_W - 80, 20, 80, "2");
    cizim_metin7(k, 20, EPD_H - 100, 80, "3");
    cizim_metin7(k, EPD_W - 80, EPD_H - 100, 80, "4");
    cizim_metin7(k, 170, 160, 160, "1234");                 /* ortada büyük rakamlar */
    for (int i = 0; i < 8; i++)                             /* altta incelen çizgiler: keskinlik */
        cizim_kutu(k, 200 + i * 50, 380, 8 - i, 60, true);
}

void cizim_gri4_seritler(uint8_t *k2)
{
    const int satir = EPD_SATIR * 2;              /* 200 bayt, 4 piksel/bayt */
    for (int y = 0; y < EPD_H; y++)
        for (int bx = 0; bx < satir; bx++) {
            int ton = (bx * 4) / satir;           /* 0 siyah … 3 beyaz */
            uint8_t v = (uint8_t)(ton & 3);
            k2[y * satir + bx] = (uint8_t)((v << 6) | (v << 4) | (v << 2) | v);
        }
}
