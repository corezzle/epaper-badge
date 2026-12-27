/* Kalıcı olay izi (NVS, son 16 olay): pildeyken kapanmaların nedenini USB'ye takınca görmek için. 2026-12-24. */
#pragma once
void iz(const char *olay);       /* "uyku", "uyandi:guc" … (en çok 15 karakter) */
void iz_yaz(void);               /* konsola: [iz] ... (açılışta da yazılır) */
