/* Pulsar e-kağıt yaka kartı LVGL ayarı (LVGL 9.2.2). Burada olmayanlar lv_conf_internal.h varsayılanı. */
#ifndef LV_CONF_H
#define LV_CONF_H

#define LV_COLOR_DEPTH 8                    /* L8 gri: 4 gri tona kenar yumuşatmasıyla iner */
#define LV_USE_STDLIB_MALLOC    LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING    LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF   LV_STDLIB_CLIB
#define LV_USE_OS               LV_OS_NONE  /* LVGL yalnız ana görevden çağrılır */
#define LV_DRAW_SW_SUPPORT_L8   1
#define LV_DEF_REFR_PERIOD      1000

#define LV_USE_TINY_TTF          1
#define LV_TINY_TTF_FILE_SUPPORT 0
#define LV_USE_QRCODE            1

#define LV_USE_LOG      1
#define LV_LOG_LEVEL    LV_LOG_LEVEL_WARN
#define LV_LOG_PRINTF   1

#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_DEFAULT &lv_font_montserrat_14

#endif
