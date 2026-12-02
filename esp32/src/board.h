// Display boards SW Pad runs on: screen, touch and backlight, wired into LVGL.
//   Waveshare ESP32-S3-Touch-LCD-7       (default)
//   BIGTREETECH Panda Touch              (build with -DBOARD_PANDATOUCH)
// Both are 800x480 RGB with GT911 touch, so the pad screen is identical.
#pragma once
#include <stdint.h>

#define LCD_W 800
#define LCD_H 480

#if defined(BOARD_PANDATOUCH)
// Pins and timings from BIGTREETECH's PandaTouch_IDF (include/pandatouch_board.h,
// src/pandatouch_display.c, src/pandatouch_touch.c).
#define BOARD_NAME "BIGTREETECH Panda Touch"
#define BOARD_ID "pandatouch" // firmware file name for wireless updates (firmware/pandatouch.bin next to sw-pad.exe)
#define PIN_I2C_SDA 2
#define PIN_I2C_SCL 1
#define PIN_TOUCH_INT 40
#define PIN_TOUCH_RST 41
#define PIN_BACKLIGHT 21 // PWM (LEDC)
#define PIN_LCD_RST 46
#else
// Waveshare ESP32-S3-Touch-LCD-7 (the 7B is 1024x600: change LCD_W/LCD_H for it).
#define BOARD_NAME "Waveshare ESP32-S3-Touch-LCD-7"
#define BOARD_ID "waveshare"
#define PIN_I2C_SDA 8
#define PIN_I2C_SCL 9
#define PIN_TOUCH_INT 4
// Touch reset, LCD reset and backlight go through the CH422G IO expander.
#endif

// Starts the screen, touch and LVGL. Returns false if the screen failed.
bool board_init();

// Screen backlight on/off.
void board_backlight(bool on);

// Backlight brightness in % (5..100), saved on the board when `save` (not while dragging).
bool board_has_brightness();
int board_brightness();
void board_set_brightness(int pct, bool save);

// millis() of the last touch (0 = never), so the pad can rearrange only while untouched.
uint32_t board_last_touch_ms();

// Screen orientation, saved on the board: 0 landscape, 1 portrait, 2 landscape flipped,
// 3 portrait flipped. Changing it saves and restarts.
int board_rotation();
void board_set_rotation(int rot);
