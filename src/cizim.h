/* 1 bitlik kare tamponuna basit çizim (test desenleri, 7 parçalı rakamlar). 2026-12-23.
 * Yazı tipi yok: metin ikinci aşamada LVGL ile gelecek. Koordinatlar mantıksal (yon/ayna uygulanır). */
#pragma once
#include <stdint.h>
#include <stdbool.h>

void cizim_yon(bool ters180, bool ayna);         /* panel takılış yönüne göre */
void cizim_temizle(uint8_t *k, bool siyah);
void cizim_piksel(uint8_t *k, int x, int y, bool siyah);
void cizim_kutu(uint8_t *k, int x, int y, int w, int h, bool siyah);
void cizim_cerceve(uint8_t *k, int x, int y, int w, int h, int kalinlik);
void cizim_dama(uint8_t *k, int kare);
void cizim_seritler(uint8_t *k, int genislik);
/* 7 parçalı rakam/metin: '0'-'9', ':', '-', ' '. boy = yükseklik (px). Döner: çizilen genişlik. */
int  cizim_metin7(uint8_t *k, int x, int y, int boy, const char *s);
/* Yön deseni: kalın çerçeve, köşelerde 1-2-3-4 ve sol üstte dolu kare. Ayna/ters takılışı gösterir. */
void cizim_yon_deseni(uint8_t *k);
/* 4 gri: 2 bit/piksel tampon (96 000 bayt), dört dikey şerit siyah→beyaz. */
void cizim_gri4_seritler(uint8_t *k2);
