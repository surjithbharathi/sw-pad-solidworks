// Board drivers: 16-bit RGB screen (esp_lcd RGB panel, frame buffer in PSRAM), GT911
// capacitive touch, backlight, hooked into LVGL. Two boards:
//   Waveshare ESP32-S3-Touch-LCD-7: resets + backlight through a CH422G IO expander.
//   BIGTREETECH Panda Touch:        resets on GPIOs, PWM backlight, DE-only RGB timing.
#include "board.h"

#include <Arduino.h>
#include <Preferences.h>
#include <Wire.h>
#include <esp_heap_caps.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_rgb.h>
#include <lvgl.h>

// Screen orientation (0 landscape, 1 portrait, 2 landscape flipped, 3 portrait flipped),
// read from the board's settings at start. Used by the flush and touch code below.
static int g_rotation = 0;
static uint32_t g_last_touch = 0;
uint32_t board_last_touch_ms() { return g_last_touch; }

// ── Resets and backlight (board-specific) ──────────────────────────────────────
#if defined(BOARD_PANDATOUCH)

static void touch_reset(bool hold) { digitalWrite(PIN_TOUCH_RST, hold ? LOW : HIGH); }

// PWM backlight set up exactly like BTT's firmware: LEDC timer 1, 30 kHz, 11-bit, APB clock
// (the Arduino ledcAttach() helper can't pick the APB clock, so ESP-IDF's LEDC API directly).
// Full on = duty 2047. If PWM fails, plain on/off.
#include <driver/ledc.h>
static bool bl_pwm = false;

static bool backlight_pwm_init() {
    ledc_timer_config_t t = {};
    t.speed_mode = LEDC_LOW_SPEED_MODE;
    t.duty_resolution = LEDC_TIMER_11_BIT;
    t.timer_num = LEDC_TIMER_1;
    t.freq_hz = 30000;
    t.clk_cfg = LEDC_USE_APB_CLK;
    if (ledc_timer_config(&t) != ESP_OK) return false;
    ledc_channel_config_t c = {};
    c.gpio_num = PIN_BACKLIGHT;
    c.speed_mode = LEDC_LOW_SPEED_MODE;
    c.channel = LEDC_CHANNEL_0;
    c.intr_type = LEDC_INTR_DISABLE;
    c.timer_sel = LEDC_TIMER_1;
    c.duty = 0;
    c.hpoint = 0;
    return ledc_channel_config(&c) == ESP_OK;
}

static int g_bright = -1; // % (5..100), loaded from settings on first use
static bool g_bl_on = false;

static int brightness_saved() {
    Preferences p;
    p.begin("swpad-ui", true);
    int v = p.getInt("bright", 100);
    p.end();
    return v < 5 ? 5 : v > 100 ? 100 : v;
}

static void backlight_apply() {
    if (g_bright < 0) g_bright = brightness_saved();
    if (bl_pwm) {
        // Eyes see brightness roughly as the square of the PWM duty: square the % so the
        // slider feels even. Never darker than 8 % duty: the lowest setting must still be
        // clearly readable (a near-zero duty looks like a dead, black screen).
        float f = g_bright / 100.0f;
        float level = 0.08f + 0.92f * f * f;
        uint32_t duty = g_bl_on ? (uint32_t)(2047 * level) : 0;
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
    } else {
        digitalWrite(PIN_BACKLIGHT, g_bl_on ? HIGH : LOW);
    }
}

void board_backlight(bool on) {
    g_bl_on = on;
    backlight_apply();
    if (on) Serial.printf("[board] backlight on, brightness %d%%\n", g_bright);
}

bool board_has_brightness() { return bl_pwm; }

int board_brightness() {
    if (g_bright < 0) g_bright = brightness_saved();
    return g_bright;
}

void board_set_brightness(int pct, bool save) {
    g_bright = pct < 5 ? 5 : pct > 100 ? 100 : pct;
    backlight_apply();
    if (save) {
        Preferences p;
        p.begin("swpad-ui", false);
        p.putInt("bright", g_bright);
        p.end();
    }
}

static void board_power_up() {
    pinMode(PIN_TOUCH_RST, OUTPUT);
    touch_reset(false);
    // LCD reset pulse, as BTT's firmware does.
    pinMode(PIN_LCD_RST, OUTPUT);
    digitalWrite(PIN_LCD_RST, LOW);
    delay(100);
    digitalWrite(PIN_LCD_RST, HIGH);
    delay(10);
    bl_pwm = backlight_pwm_init();
    if (!bl_pwm) pinMode(PIN_BACKLIGHT, OUTPUT);
    board_backlight(false);
    Serial.printf("[board] backlight: %s\n", bl_pwm ? "PWM 30 kHz 11-bit (APB)" : "on/off");
}

#else // Waveshare ESP32-S3-Touch-LCD-7

// CH422G IO expander. Its "registers" are I2C addresses: 0x24 = mode (bit0: EXIO pins
// are outputs), 0x38 = output levels of EXIO0..7.
//   EXIO1 = touch reset, EXIO2 = backlight, EXIO3 = LCD reset, EXIO4 = SD card CS,
//   EXIO5 = USB/CAN select (low = USB).
static uint8_t exio = 0;

static void ch422g_cmd(uint8_t addr, uint8_t value) {
    Wire.beginTransmission(addr);
    Wire.write(value);
    Wire.endTransmission();
}

static void exio_set(uint8_t bit, bool high) {
    if (high) exio |= (1 << bit);
    else exio &= ~(1 << bit);
    ch422g_cmd(0x38, exio);
}

static void touch_reset(bool hold) { exio_set(1, !hold); }

void board_backlight(bool on) { exio_set(2, on); }
// The Waveshare's backlight is switched by the IO expander: on/off only.
bool board_has_brightness() { return false; }
int board_brightness() { return 100; }
void board_set_brightness(int, bool) {}

static void board_power_up() {
    ch422g_cmd(0x24, 0x01);
    exio = (1 << 1) | (1 << 3) | (1 << 4); // touch + LCD out of reset, SD deselected, backlight off, USB
    ch422g_cmd(0x38, exio);
    delay(20);
}

#endif

// ── GT911 touch ────────────────────────────────────────────────────────────────
static uint8_t gt911_addr = 0;

static bool gt911_read(uint16_t reg, uint8_t *buf, uint8_t len) {
    Wire.beginTransmission(gt911_addr);
    Wire.write(reg >> 8);
    Wire.write(reg & 0xFF);
    if (Wire.endTransmission() != 0) return false;
    if (Wire.requestFrom(gt911_addr, len) != len) return false;
    for (uint8_t i = 0; i < len; i++) buf[i] = Wire.read();
    return true;
}

static void gt911_write8(uint16_t reg, uint8_t v) {
    Wire.beginTransmission(gt911_addr);
    Wire.write(reg >> 8);
    Wire.write(reg & 0xFF);
    Wire.write(v);
    Wire.endTransmission();
}

static bool i2c_present(uint8_t addr) {
    Wire.beginTransmission(addr);
    return Wire.endTransmission() == 0;
}

static void gt911_init() {
    // The INT level during reset picks the I2C address; both are probed afterwards.
    pinMode(PIN_TOUCH_INT, OUTPUT);
    digitalWrite(PIN_TOUCH_INT, LOW);
    touch_reset(true);
    delay(10);
    touch_reset(false);
    delay(10);
    pinMode(PIN_TOUCH_INT, INPUT);
    delay(110);
    if (i2c_present(0x5D)) gt911_addr = 0x5D;
    else if (i2c_present(0x14)) gt911_addr = 0x14;
    Serial.printf("[touch] GT911 %s (0x%02X)\n", gt911_addr ? "found" : "NOT found", gt911_addr);
}

static void touch_read(lv_indev_drv_t *, lv_indev_data_t *data) {
    static int16_t last_x = 0, last_y = 0;
    data->state = LV_INDEV_STATE_REL;
    if (gt911_addr) {
        uint8_t status = 0;
        if (gt911_read(0x814E, &status, 1) && (status & 0x80)) {
            uint8_t points = status & 0x0F;
            if (points > 0) {
                uint8_t p[4];
                if (gt911_read(0x8150, p, 4)) {
                    last_x = p[0] | (p[1] << 8);
                    last_y = p[2] | (p[3] << 8);
                    if (last_x >= LCD_W) last_x = LCD_W - 1;
                    if (last_y >= LCD_H) last_y = LCD_H - 1;
                    data->state = LV_INDEV_STATE_PR;
                    g_last_touch = millis();
                }
            }
            gt911_write8(0x814E, 0); // tell the chip we read it
        }
    }
    // Physical touch (800x480) -> the rotated screen's coordinates (inverse of lvgl_flush).
    int16_t x = last_x, y = last_y;
    switch (g_rotation) {
    case 1: x = LCD_H - 1 - last_y; y = last_x; break;
    case 2: x = LCD_W - 1 - last_x; y = LCD_H - 1 - last_y; break;
    case 3: x = last_y; y = LCD_W - 1 - last_x; break;
    default: break;
    }
    data->point.x = x;
    data->point.y = y;
}

// ── RGB screen ─────────────────────────────────────────────────────────────────
static esp_lcd_panel_handle_t panel = nullptr;

static bool lcd_init() {
    esp_lcd_rgb_panel_config_t cfg = {};
    cfg.clk_src = LCD_CLK_SRC_DEFAULT;
    cfg.timings.h_res = LCD_W;
    cfg.timings.v_res = LCD_H;
    cfg.timings.hsync_pulse_width = 4;
    cfg.timings.hsync_back_porch = 8;
    cfg.timings.hsync_front_porch = 8;
    cfg.timings.vsync_pulse_width = 4;
    cfg.timings.flags.pclk_active_neg = 1;
    cfg.data_width = 16;
    cfg.num_fbs = 1;
    // Bounce buffers in internal RAM keep the picture steady while Wi-Fi uses PSRAM bandwidth.
    cfg.bounce_buffer_size_px = 10 * LCD_W; // 2 x 16 KB internal RAM (BTT's default)
    cfg.disp_gpio_num = GPIO_NUM_NC;
    cfg.flags.fb_in_psram = 1;

#if defined(BOARD_PANDATOUCH)
    // BTT runs 23 MHz with PSRAM at 120 MHz (raw ESP-IDF). Arduino's PSRAM runs at 80 MHz, so
    // 23 MHz starves the screen while Wi-Fi is busy (flicker). 18 MHz = ~43 Hz refresh, steady.
    cfg.timings.pclk_hz = 18 * 1000 * 1000;
    cfg.timings.vsync_back_porch = 16;
    cfg.timings.vsync_front_porch = 16;
    cfg.hsync_gpio_num = GPIO_NUM_NC; // DE mode: no HSYNC/VSYNC lines
    cfg.vsync_gpio_num = GPIO_NUM_NC;
    cfg.de_gpio_num = (gpio_num_t)38;
    cfg.pclk_gpio_num = (gpio_num_t)5;
    // D0..D15 = B3..B7, G2..G7, R3..R7
    const int data_pins[16] = {17, 18, 48, 47, 39, 11, 12, 13, 14, 15, 16, 6, 7, 8, 9, 10};
#else
    cfg.timings.pclk_hz = 16 * 1000 * 1000;
    cfg.timings.vsync_back_porch = 8;
    cfg.timings.vsync_front_porch = 8;
    cfg.hsync_gpio_num = (gpio_num_t)46;
    cfg.vsync_gpio_num = (gpio_num_t)3;
    cfg.de_gpio_num = (gpio_num_t)5;
    cfg.pclk_gpio_num = (gpio_num_t)7;
    // D0..D15 = B0..B4, G0..G5, R0..R4
    const int data_pins[16] = {14, 38, 18, 17, 10, 39, 0, 45, 48, 47, 21, 1, 2, 42, 41, 40};
#endif
    for (int i = 0; i < 16; i++) cfg.data_gpio_nums[i] = (gpio_num_t)data_pins[i];

    if (esp_lcd_new_rgb_panel(&cfg, &panel) != ESP_OK) return false;
    esp_lcd_panel_reset(panel);
    esp_lcd_panel_init(panel);
    return true;
}

// Frame-time readout on the serial log while the screen is busy (scrolling, animations):
// "[fps] 24 frames/s, 38 ms per frame". Quiet when nothing changes.
static void lvgl_monitor(lv_disp_drv_t *, uint32_t ms, uint32_t px) {
    static uint32_t frames = 0, total_ms = 0, t0 = 0;
    if (!t0) t0 = millis();
    frames++;
    total_ms += ms;
    uint32_t span = millis() - t0;
    if (span >= 2000) {
        if (frames >= 10) Serial.printf("[fps] %u frames/s, %u ms per frame\n", (unsigned)(frames * 1000 / span), (unsigned)(total_ms / frames));
        frames = total_ms = 0;
        t0 = millis();
    }
    (void)px;
}

// Copies LVGL's finished pixels straight into the panel's frame buffer (PSRAM), rotating on
// the way for portrait / flipped. One pass: the frame buffer is written in order (fast for
// PSRAM), the draw buffer is read out of order (cheap: it is in internal RAM). Replaces
// LVGL's own software rotation, which rotated into a temporary buffer and then copied again.
//   rotation 0: landscape        p = (lx, ly)
//   rotation 1: portrait         p = (ly, 479 - lx)
//   rotation 2: landscape flip   p = (799 - lx, 479 - ly)
//   rotation 3: portrait flip    p = (799 - ly, lx)
static uint16_t *fb = nullptr;

static void lvgl_flush(lv_disp_drv_t *drv, const lv_area_t *a, lv_color_t *px) {
    const int w = a->x2 - a->x1 + 1;
    const uint16_t *src = (const uint16_t *)px;
    switch (g_rotation) {
    case 0:
        for (int ly = a->y1; ly <= a->y2; ly++)
            memcpy(fb + ly * LCD_W + a->x1, src + (ly - a->y1) * w, w * 2);
        break;
    case 2:
        for (int ly = a->y1; ly <= a->y2; ly++) {
            uint16_t *d = fb + (LCD_H - 1 - ly) * LCD_W + (LCD_W - 1 - a->x2);
            const uint16_t *s = src + (ly - a->y1) * w + (w - 1);
            for (int i = 0; i < w; i++) *d++ = *s--;
        }
        break;
    case 1: // each physical row py comes from logical column lx = 479 - py
        for (int lx = a->x2; lx >= a->x1; lx--) {
            uint16_t *d = fb + (LCD_H - 1 - lx) * LCD_W + a->y1;
            const uint16_t *s = src + (lx - a->x1);
            for (int ly = a->y1; ly <= a->y2; ly++, s += w) *d++ = *s;
        }
        break;
    case 3: // each physical row py comes from logical column lx = py
        for (int lx = a->x1; lx <= a->x2; lx++) {
            uint16_t *d = fb + lx * LCD_W + (LCD_W - 1 - a->y2);
            const uint16_t *s = src + (a->y2 - a->y1) * w + (lx - a->x1);
            for (int ly = a->y2; ly >= a->y1; ly--, s -= w) *d++ = *s;
        }
        break;
    }
    lv_disp_flush_ready(drv);
}

int board_rotation() { return g_rotation; }

void board_set_rotation(int rot) {
    Preferences p;
    p.begin("swpad-ui", false);
    p.putUChar("rot", (uint8_t)(rot & 3));
    p.end();
    delay(100);
    ESP.restart(); // the whole layout is built for one orientation
}

bool board_init() {
    Serial.printf("[board] %s\n", BOARD_NAME);
    {
        Preferences p;
        p.begin("swpad-ui", true);
        g_rotation = p.getUChar("rot", 0) & 3;
        p.end();
    }
    Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL, 400000);
    board_power_up();

    if (!lcd_init()) {
        Serial.println("[lcd] RGB panel init FAILED");
        return false;
    }
    gt911_init();

    lv_init();
    static lv_disp_draw_buf_t draw_buf;
    // One draw buffer in fast internal RAM (64 KB): LVGL renders much faster there than in
    // PSRAM, which also carries the frame buffer. The flush is a synchronous copy, so a second
    // buffer wouldn't help; one bigger buffer = fewer chunks per frame. Wi-Fi starts later and
    // needs ~100 KB of internal RAM, so it only goes there if that much stays free.
    const size_t buf_px = LCD_W * 40;
    auto alloc = [](size_t bytes) {
        const size_t keep_for_wifi = 110 * 1024;
        if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) > bytes + keep_for_wifi) {
            void *p = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            if (p) return p;
        }
        return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
    };
    auto *b1 = (lv_color_t *)alloc(buf_px * sizeof(lv_color_t));
    lv_color_t *b2 = nullptr;
    Serial.printf("[lvgl] draw buffers %s, internal RAM left %u KB\n",
                  ((uintptr_t)b1 >= 0x3FC80000 && (uintptr_t)b1 < 0x3FD00000) ? "in internal RAM" : "in PSRAM",
                  (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    lv_disp_draw_buf_init(&draw_buf, b1, b2, buf_px);

    // The panel's own frame buffer: lvgl_flush writes into it directly (rotating if needed).
    esp_lcd_rgb_panel_get_frame_buffer(panel, 1, (void **)&fb);
    memset(fb, 0, LCD_W * LCD_H * 2);

    static lv_disp_drv_t disp;
    lv_disp_drv_init(&disp);
    // LVGL works in the rotated size (480x800 in portrait); lvgl_flush and touch_read do the
    // rotation, so LVGL's own (slower, double-copy) software rotation stays off.
    disp.hor_res = (g_rotation & 1) ? LCD_H : LCD_W;
    disp.ver_res = (g_rotation & 1) ? LCD_W : LCD_H;
    disp.flush_cb = lvgl_flush;
    disp.monitor_cb = lvgl_monitor;
    disp.draw_buf = &draw_buf;
    lv_disp_drv_register(&disp);
    Serial.printf("[board] orientation %d (%s)\n", g_rotation, (g_rotation & 1) ? "portrait" : "landscape");

    static lv_indev_drv_t touch;
    lv_indev_drv_init(&touch);
    touch.type = LV_INDEV_TYPE_POINTER;
    touch.read_cb = touch_read;
    lv_indev_drv_register(&touch);

    board_backlight(true);
    return true;
}
