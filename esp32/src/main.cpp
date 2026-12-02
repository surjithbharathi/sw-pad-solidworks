// SW Pad on the Waveshare ESP32-S3-Touch-LCD-7: a 7" touch button pad for SolidWorks.
// It talks over Wi-Fi to SW Pad running on the PC (the same app the phone uses).
//
//   core 1 (this loop): LVGL screen + touch
//   core 0 (net task):  Wi-Fi, setup portal, HTTP to the PC
#include <Arduino.h>
#include <lvgl.h>

#include "board.h"
#include "net.h"
#include "ui.h"

void setup() {
    Serial.begin(115200);
    delay(200);
    Serial.println("\n[sw-pad] starting (build " __DATE__ " " __TIME__ ")");
    if (!psramFound()) Serial.println("[sw-pad] WARNING: no PSRAM (check memory_type = qio_opi)");

    if (!board_init()) {
        Serial.println("[sw-pad] screen failed to start");
    }
    ui_create();
    net_start();
}

void loop() {
    ui_loop();
    lv_timer_handler();
    delay(5);
}
