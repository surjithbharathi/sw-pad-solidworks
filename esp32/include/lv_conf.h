// LVGL 8.3 settings for SW Pad on the Waveshare ESP32-S3-Touch-LCD-7.
// Anything not set here keeps LVGL's default (lv_conf_internal.h).
#ifndef LV_CONF_H
#define LV_CONF_H

#define LV_COLOR_DEPTH 16
#define LV_COLOR_16_SWAP 0

// Use the system heap (large blocks land in PSRAM automatically).
#define LV_MEM_CUSTOM 1
#define LV_MEM_CUSTOM_INCLUDE "lv_mem_psram.h"
#define LV_MEM_CUSTOM_ALLOC lv_psram_alloc
#define LV_MEM_CUSTOM_FREE lv_psram_free
#define LV_MEM_CUSTOM_REALLOC lv_psram_realloc

#define LV_TICK_CUSTOM 1
#define LV_TICK_CUSTOM_INCLUDE "Arduino.h"
#define LV_TICK_CUSTOM_SYS_TIME_EXPR (millis())

#define LV_DISP_DEF_REFR_PERIOD 16

// The ESP32's newlib memcpy/memset are optimized; LVGL's own versions are generic.
#define LV_MEMCPY_MEMSET_STD 1

// Portrait is drawn by rotating in software; bigger chunks = fewer hand-offs to the screen.
#define LV_DISP_ROT_MAX_BUF (32 * 1024)
#define LV_INDEV_DEF_READ_PERIOD 15
#define LV_DPI_DEF 130

// SolidWorks icons arrive from the PC as PNG.
#define LV_USE_PNG 1
#define LV_IMG_CACHE_DEF_SIZE 160

#define LV_FONT_MONTSERRAT_12 1 // bottom bar labels in portrait (8 narrow buttons)
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_16 1
#define LV_FONT_MONTSERRAT_20 1
#define LV_FONT_MONTSERRAT_24 1
#define LV_FONT_MONTSERRAT_28 1
#define LV_FONT_DEFAULT &lv_font_montserrat_16

#define LV_USE_FLEX 1
#define LV_USE_GRID 1
#define LV_USE_LOG 0
#define LV_USE_THEME_DEFAULT 1
#define LV_THEME_DEFAULT_DARK 1

#endif
