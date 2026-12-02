// Network side of SW Pad on the ESP32. Everything here runs on its own FreeRTOS task
// (core 0) so a slow PC answer never freezes the touch screen (LVGL runs on core 1).
#include "net.h"
#include "board.h"

#include <Update.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_timer.h>

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <esp_heap_caps.h>
#include <algorithm>
#include <map>

// LVGL's bundled PNG decoder (lvgl/src/extra/libs/png/lodepng.c, C code). Its output is
// allocated with LVGL's allocator (= malloc here), so free() releases it.
extern "C" unsigned lodepng_decode32(unsigned char **out, unsigned *w, unsigned *h, const unsigned char *in, size_t insize);

// ── Settings (saved in flash) ──────────────────────────────────────────────────
bool settings_load(NetSettings &s) {
    Preferences p;
    p.begin("swpad", true);
    s.ssid = p.getString("ssid", "");
    s.pass = p.getString("pass", "");
    s.link = p.getString("link", "");
    p.end();
    return s.ssid.length() && s.link.length();
}

static void settings_save(const NetSettings &s) {
    Preferences p;
    p.begin("swpad", false);
    p.putString("ssid", s.ssid);
    p.putString("pass", s.pass);
    p.putString("link", s.link);
    p.end();
}

void settings_clear() {
    Preferences p;
    p.begin("swpad", false);
    p.clear();
    p.end();
}

// "http://192.168.1.20:8765/?t=abc..." -> base "http://192.168.1.20:8765", token "abc..."
static bool parse_link(const String &link, String &base, String &token) {
    if (!link.startsWith("http://")) return false;
    int t = link.indexOf("t=");
    if (t < 0) return false;
    token = link.substring(t + 2);
    int amp = token.indexOf('&');
    if (amp >= 0) token = token.substring(0, amp);
    token.trim();
    int slash = link.indexOf('/', 7);
    base = slash > 0 ? link.substring(0, slash) : link;
    return token.length() >= 16;
}

// ── Shared state (guarded by g_lock) ───────────────────────────────────────────
static SemaphoreHandle_t g_lock;
static volatile NetPhase g_phase = NetPhase::Connecting;
static String g_phase_text = "Starting...";
static NetSettings g_settings;
static String g_base, g_token;

static std::vector<PadAction> g_actions;
static volatile bool g_actions_ready = false;
static PadState g_state;
static volatile bool g_state_new = false;
static std::map<String, lv_img_dsc_t *> g_icons;
static std::vector<String> g_icon_todo;
static volatile uint32_t g_icons_version = 0;
static volatile bool g_portal_requested = false;

struct Cmd {
    uint8_t type; // 0 run, 1 key, 2 multi
    char arg[40];
};
static QueueHandle_t g_cmds, g_results;

struct Lock {
    Lock() { xSemaphoreTake(g_lock, portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(g_lock); }
};

static void set_phase(NetPhase p, const String &text) {
    Lock l;
    g_phase = p;
    g_phase_text = text;
}

NetPhase net_phase() { return g_phase; }
String net_phase_text() {
    Lock l;
    return g_phase_text;
}
String net_ip() { return WiFi.isConnected() ? WiFi.localIP().toString() : String("-"); }

bool net_actions_ready() { return g_actions_ready; }
const std::vector<PadAction> &net_actions() { return g_actions; } // written once, before ready

bool net_state_changed(PadState &out) {
    if (!g_state_new) return false;
    Lock l;
    out = g_state;
    g_state_new = false;
    return true;
}

const lv_img_dsc_t *net_icon(const String &id) {
    Lock l;
    auto it = g_icons.find(id);
    return it == g_icons.end() ? nullptr : it->second;
}
uint32_t net_icons_version() { return g_icons_version; }

static volatile int g_icons_total = 0;
int net_icons_total() { return g_icons_total; }
int net_icons_loaded() {
    Lock l;
    return (int)g_icons.size();
}
bool net_icons_finished() {
    Lock l;
    return g_icons_total > 0 && g_icon_todo.empty();
}

static void push_cmd(uint8_t type, const String &arg) {
    Cmd c{};
    c.type = type;
    strlcpy(c.arg, arg.c_str(), sizeof(c.arg));
    xQueueSend(g_cmds, &c, 0);
}
void net_run(const String &id) { push_cmd(0, id); }
void net_key(const String &k) { push_cmd(1, k); }
void net_multi(bool on) { push_cmd(2, on ? "on" : "off"); }
bool net_take_result(PadResult &out) { return xQueueReceive(g_results, &out, 0) == pdTRUE; }
void net_start_setup_portal() { g_portal_requested = true; }

// ── HTTP to SW Pad on the PC ───────────────────────────────────────────────────
static String url(const String &path, const String &extra = "") {
    return g_base + path + "?t=" + g_token + extra;
}

// Why the last request to the PC failed (kept across a restart, reported to sw-pad.log once the
// PC answers again), so a drop-out can be explained afterwards.
static int g_last_http_code = 0;
RTC_NOINIT_ATTR static char g_drop_note[120];
RTC_NOINIT_ATTR static uint32_t g_drop_magic;

static bool http_get(const String &u, String &body, int timeout_ms = 2500) {
    HTTPClient h;
    h.setTimeout(timeout_ms);
    if (!h.begin(u)) return false;
    int code = h.GET();
    g_last_http_code = code;
    bool ok = code == 200;
    if (ok) body = h.getString();
    h.end();
    if (!ok) { // why the PC didn't answer, at most every 5 s on the serial log
        static uint32_t last_log = 0;
        if (millis() - last_log > 5000) {
            last_log = millis();
            Serial.printf("[net] GET failed: %d %s (Wi-Fi %s, internal RAM %u KB)\n", code, code < 0 ? HTTPClient::errorToString(code).c_str() : "",
                          WiFi.isConnected() ? "up" : "DOWN", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
        }
    }
    return ok;
}

static bool http_post(const String &u, String &body) {
    HTTPClient h;
    h.setTimeout(4000);
    if (!h.begin(u)) return false;
    int code = h.POST((uint8_t *)nullptr, 0);
    if (code > 0) body = h.getString();
    h.end();
    return code > 0;
}

static bool get_action_list(std::vector<PadAction> &list) {
    String body;
    if (!http_get(url("/api/actions"), body, 5000)) return false;
    JsonDocument doc;
    if (deserializeJson(doc, body)) return false;
    list.clear();
    for (JsonObject a : doc.as<JsonArray>()) {
        list.push_back({a["id"].as<String>(), a["label"].as<String>(), a["group"].as<String>(), a["icon"].as<String>()});
    }
    return !list.empty();
}

// Order by usage: re-checked every 10 minutes; handed to the screen only when it changed.
static std::vector<PadAction> g_next_order;
static volatile bool g_next_order_ready = false;

bool net_take_new_order(std::vector<PadAction> &out) {
    if (!g_next_order_ready) return false;
    Lock l;
    out = g_next_order;
    g_next_order_ready = false;
    return true;
}

static void check_new_order() {
    std::vector<PadAction> list;
    if (!get_action_list(list)) return;
    Lock l;
    bool same = list.size() == g_actions.size();
    for (size_t i = 0; same && i < list.size(); i++) same = list[i].id == g_actions[i].id;
    if (same) return;
    g_actions = list;
    // New buttons (e.g. a new tab on the PC) need their icons; ones already loaded are skipped.
    for (auto &a : g_actions) g_icon_todo.push_back(a.id);
    g_next_order = list;
    g_next_order_ready = true;
}

static bool fetch_actions() {
    std::vector<PadAction> list;
    if (!get_action_list(list)) return false;
    Lock l;
    g_actions = list;
    // Icons to download: the SolidWorks logo and the always-visible bar first, then the rest.
    g_icon_todo.push_back("__logo");
    for (auto &a : g_actions)
        if (a.group == "Edit") g_icon_todo.push_back(a.id);
    for (auto &a : g_actions)
        if (a.group != "Edit") g_icon_todo.push_back(a.id);
    g_icons_total = (int)g_icon_todo.size();
    g_actions_ready = true;
    return true;
}

static bool poll_state() {
    String body;
    PadState s;
    static uint32_t last_good = 0;
    if (http_get(url("/api/state"), body, 3000)) {
        JsonDocument doc;
        if (!deserializeJson(doc, body)) {
            s.online = true;
            s.mode = doc["mode"].as<String>();
            s.doc = doc["doc"].as<String>();
            s.modify = doc["modify"] | false;
            s.inputId = doc["inputId"] | 0L;
            s.multi = doc["multi"] | false;
            s.multiCount = doc["multiCount"] | 0;
            s.sel = doc["sel"] | 0;
            s.rels = (const char *)(doc["rels"] | "");
        }
    }
    if (s.online) {
        last_good = millis();
    } else if (last_good && millis() - last_good < 6000) {
        // One missed answer (Wi-Fi hiccup, PC briefly busy): keep showing the last state
        // instead of flashing "PC not reachable". Only a real outage shows it.
        return true;
    }
    Lock l;
    g_state = s;
    g_state_new = true;
    return s.online;
}

static void do_cmd(const Cmd &c) {
    static const char *kinds[] = {"run", "key", "multi"};
    String u = c.type == 0   ? url("/api/run", String("&a=") + c.arg)
               : c.type == 1 ? url("/api/key", String("&k=") + c.arg)
                             : url("/api/multi", String("&k=") + c.arg);
    PadResult r{};
    strlcpy(r.what, kinds[c.type], sizeof(r.what));
    String body;
    if (!http_post(u, body)) {
        r.ok = false;
        strlcpy(r.error, "Can't reach the PC. Is SW Pad running?", sizeof(r.error));
    } else {
        JsonDocument doc;
        if (deserializeJson(doc, body)) {
            r.ok = false;
            strlcpy(r.error, "Unexpected answer from the PC", sizeof(r.error));
        } else {
            r.ok = doc["ok"] | false;
            strlcpy(r.error, doc["error"] | "", sizeof(r.error));
        }
    }
    xQueueSend(g_results, &r, 0);
}

// One SolidWorks icon (PNG) into PSRAM, wrapped for LVGL's PNG decoder.
static void fetch_one_icon() {
    String id;
    {
        Lock l;
        if (g_icon_todo.empty()) return;
        id = g_icon_todo.front();
        g_icon_todo.erase(g_icon_todo.begin());
        if (g_icons.count(id)) return;
    }
    HTTPClient h;
    h.setTimeout(3000);
    if (!h.begin(id == "__logo" ? g_base + "/logo34.png" : g_base + "/icon40/" + id + ".png")) return;
    if (h.GET() == 200) {
        int len = h.getSize();
        if (len > 24 && len < 64 * 1024) {
            auto *data = (uint8_t *)heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
            WiFiClient *s = h.getStreamPtr();
            int got = 0;
            uint32_t t0 = millis();
            while (data && got < len && millis() - t0 < 3000) {
                int n = s->read(data + got, len - got);
                if (n > 0) got += n;
                else delay(2);
            }
            if (data && got == len && data[1] == 'P' && data[2] == 'N' && data[3] == 'G') {
                // Decode once, here on the network core, into LVGL's own pixel format
                // (RGB565 + alpha): drawing is then a plain copy, no PNG decoding on screen.
                unsigned char *rgba = nullptr;
                unsigned w = 0, h = 0;
                if (lodepng_decode32(&rgba, &w, &h, data, len) == 0 && rgba && w && h) {
                    size_t n = (size_t)w * h;
                    auto *px = (uint8_t *)heap_caps_malloc(n * 3, MALLOC_CAP_SPIRAM);
                    if (px) {
                        for (size_t i = 0; i < n; i++) {
                            lv_color_t c = lv_color_make(rgba[i * 4], rgba[i * 4 + 1], rgba[i * 4 + 2]);
                            px[i * 3] = c.full & 0xFF;
                            px[i * 3 + 1] = c.full >> 8;
                            px[i * 3 + 2] = rgba[i * 4 + 3];
                        }
                        auto *d = (lv_img_dsc_t *)heap_caps_calloc(1, sizeof(lv_img_dsc_t), MALLOC_CAP_SPIRAM);
                        d->header.cf = LV_IMG_CF_TRUE_COLOR_ALPHA;
                        d->header.w = w;
                        d->header.h = h;
                        d->data_size = n * 3;
                        d->data = px;
                        Lock l;
                        g_icons[id] = d;
                        g_icons_version = g_icons_version + 1;
                    }
                }
                if (rgba) free(rgba);
            }
            if (data) heap_caps_free(data);
        }
    }
    h.end();
}

// ── First-time setup: the board's own Wi-Fi + a web form ─────────────────────
static void run_setup_portal() {
    set_phase(NetPhase::SetupPortal, "Setup: join Wi-Fi \"SW-Pad-Setup\", open 192.168.4.1");
    WiFi.mode(WIFI_AP_STA);
    WiFi.disconnect();
    delay(200);
    int n = WiFi.scanNetworks();
    String options;
    for (int i = 0; i < n; i++) options += "<option value=\"" + WiFi.SSID(i) + "\">";
    WiFi.softAP("SW-Pad-Setup");

    WebServer server(80);
    server.on("/", HTTP_GET, [&]() {
        String page = R"(<!doctype html><html><head><meta name=viewport content="width=device-width,initial-scale=1">
<title>SW Pad setup</title><style>body{font:16px system-ui;background:#0e0f12;color:#e9ebef;margin:0;padding:22px}
h1{font-size:22px}label{display:block;margin:16px 0 6px;color:#8b919c}input{width:100%;box-sizing:border-box;padding:12px;
border-radius:10px;border:1px solid #2b2f37;background:#17191e;color:#fff;font-size:16px}button{margin-top:22px;width:100%;padding:14px;
border:0;border-radius:12px;background:#3d8bfd;color:#fff;font-size:17px;font-weight:600}p{color:#8b919c;font-size:14px}</style></head>
<body><h1>SW Pad · 7" display setup</h1><form method=post action=/save>
<label>Wi-Fi name (same network as the SolidWorks PC)</label><input name=ssid list=nets required><datalist id=nets>)";
        page += options;
        page += R"(</datalist><label>Wi-Fi password</label><input name=pass type=password>
<label>SW Pad link: on the PC, click the SW Pad icon next to the clock → "Copy Wi-Fi link", then paste it here</label>
<input name=link placeholder="http://192.168.x.x:8767/?t=..." required>
<button>Save and restart</button></form><p>Use the Wi-Fi link (http://...), not the Tailscale one: the display joins your Wi-Fi directly.</p></body></html>)";
        server.send(200, "text/html", page);
    });
    server.on("/save", HTTP_POST, [&]() {
        NetSettings s{server.arg("ssid"), server.arg("pass"), server.arg("link")};
        s.ssid.trim();
        s.link.trim();
        String b, t;
        if (!s.ssid.length() || !parse_link(s.link, b, t)) {
            server.send(400, "text/html",
                        "<meta name=viewport content='width=device-width'><p style='font:18px system-ui'>That link doesn't look right. "
                        "Use <b>Copy Wi-Fi link</b> from SW Pad's tray icon (it starts with http:// and contains ?t=). "
                        "<a href='/'>Back</a></p>");
            return;
        }
        settings_save(s);
        server.send(200, "text/html",
                    "<meta name=viewport content='width=device-width'><p style='font:18px system-ui'>Saved. The display restarts and joins your Wi-Fi.</p>");
        delay(1500);
        ESP.restart();
    });
    server.begin();
    for (;;) {
        server.handleClient();
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

// ── On-screen setup: pick Wi-Fi, find SW Pad, pair with the tray's code ───────
struct SetupCmd {
    uint8_t type; // 0 scan, 1 join (a=ssid, b=pass), 2 discover, 3 pair (a=ip, b=code, port)
    char a[65];
    char b[65];
    uint16_t port;
};
static QueueHandle_t g_setup;
static volatile bool g_setup_requested = false;
static std::vector<WifiNet> g_nets;
static volatile bool g_nets_new = false;
static std::vector<FoundPC> g_pcs;
static volatile bool g_pcs_new = false;
static String g_setup_ssid, g_setup_pass;

static const uint16_t DISCOVERY_PORT = 8766; // SW Pad answers "SWPAD?" here

static void push_setup(uint8_t type, const String &a = "", const String &b = "", uint16_t port = 0) {
    SetupCmd c{};
    c.type = type;
    strlcpy(c.a, a.c_str(), sizeof(c.a));
    strlcpy(c.b, b.c_str(), sizeof(c.b));
    c.port = port;
    xQueueSend(g_setup, &c, 0);
}

void net_setup_begin() { g_setup_requested = true; }
void net_scan() { push_setup(0); }
void net_join(const String &ssid, const String &pass) { push_setup(1, ssid, pass); }
void net_discover() { push_setup(2); }
void net_pair(const FoundPC &pc, const String &code) { push_setup(3, pc.ip, code, pc.port); }
String net_setup_ssid() {
    Lock l;
    return g_setup_ssid;
}

bool net_scan_results(std::vector<WifiNet> &out) {
    if (!g_nets_new) return false;
    Lock l;
    out = g_nets;
    g_nets_new = false;
    return true;
}

bool net_found_pcs(std::vector<FoundPC> &out) {
    if (!g_pcs_new) return false;
    Lock l;
    out = g_pcs;
    g_pcs_new = false;
    return true;
}

static void do_scan() {
    set_phase(NetPhase::SetupWifi, "Looking for Wi-Fi networks...");
    int n = WiFi.scanNetworks();
    std::vector<WifiNet> list;
    for (int i = 0; i < n; i++) {
        String s = WiFi.SSID(i);
        if (!s.length()) continue;
        bool dup = false;
        for (auto &x : list) dup |= (x.ssid == s); // same network on several access points
        if (!dup) list.push_back({s, WiFi.RSSI(i), WiFi.encryptionType(i) != WIFI_AUTH_OPEN});
    }
    std::sort(list.begin(), list.end(), [](const WifiNet &x, const WifiNet &y) { return x.rssi > y.rssi; });
    WiFi.scanDelete();
    {
        Lock l;
        g_nets = list;
        g_nets_new = true;
    }
    set_phase(NetPhase::SetupWifi, list.empty() ? "No Wi-Fi networks found. Tap Rescan." : "Pick your Wi-Fi (the same network as the SolidWorks PC)");
}

static void do_discover() {
    set_phase(NetPhase::SetupPC, "Looking for SW Pad on the network...");
    std::vector<FoundPC> found;
    WiFiUDP udp;
    udp.begin(50766);
    for (int round = 0; round < 3 && found.empty(); round++) {
        for (IPAddress to : {IPAddress(255, 255, 255, 255), WiFi.broadcastIP()}) {
            udp.beginPacket(to, DISCOVERY_PORT);
            udp.print("SWPAD?");
            udp.endPacket();
        }
        uint32_t t0 = millis();
        while (millis() - t0 < 1200) {
            int len = udp.parsePacket();
            if (len > 0) {
                char buf[96] = {};
                udp.read(buf, sizeof(buf) - 1);
                String reply(buf); // "SWPAD <port> <PC name>"
                if (reply.startsWith("SWPAD ")) {
                    String rest = reply.substring(6);
                    int sp = rest.indexOf(' ');
                    uint16_t port = rest.substring(0, sp < 0 ? rest.length() : sp).toInt();
                    String name = sp < 0 ? String("PC") : rest.substring(sp + 1);
                    String ip = udp.remoteIP().toString();
                    bool dup = false;
                    for (auto &f : found) dup |= (f.ip == ip);
                    if (!dup && port) found.push_back({ip, port, name});
                }
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
    udp.stop();
    {
        Lock l;
        g_pcs = found;
        g_pcs_new = true;
    }
    set_phase(NetPhase::SetupPC, found.empty() ? "SW Pad not found. Is it running on the PC, on this same Wi-Fi? Tap Search again."
                                               : "Tap your PC, then type the pair code from its SW Pad tray menu");
}

static void do_join(const String &ssid, const String &pass) {
    set_phase(NetPhase::Connecting, "Joining \"" + ssid + "\"...");
    WiFi.disconnect();
    vTaskDelay(pdMS_TO_TICKS(200));
    WiFi.begin(ssid.c_str(), pass.c_str());
    uint32_t t0 = millis();
    while (!WiFi.isConnected() && millis() - t0 < 15000) vTaskDelay(pdMS_TO_TICKS(200));
    if (!WiFi.isConnected()) {
        WiFi.disconnect();
        set_phase(NetPhase::SetupWifi, "Couldn't join \"" + ssid + "\". Wrong password? Tap it to try again.");
        return;
    }
    {
        Lock l;
        g_setup_ssid = ssid;
        g_setup_pass = pass;
    }
    do_discover();
}

static void do_pair(const String &ip, uint16_t port, const String &code) {
    set_phase(NetPhase::SetupPC, "Pairing with " + ip + "...");
    String base = "http://" + ip + ":" + String(port);
    HTTPClient h;
    h.setTimeout(5000);
    String body;
    int status = 0;
    if (h.begin(base + "/api/pair?code=" + code)) {
        status = h.GET();
        if (status > 0) body = h.getString();
        h.end();
    }
    JsonDocument doc;
    if (status <= 0 || deserializeJson(doc, body)) {
        set_phase(NetPhase::SetupPC, "Couldn't reach SW Pad at " + ip + ". Tap Search again.");
        return;
    }
    if (!(doc["ok"] | false)) {
        set_phase(NetPhase::SetupPC, String(doc["error"] | "Pairing failed"));
        return;
    }
    String token = doc["token"] | "";
    String name = doc["name"] | "PC";
    NetSettings s{g_setup_ssid, g_setup_pass, base + "/?t=" + token};
    settings_save(s);
    set_phase(NetPhase::Connecting, "Paired with " + name + ". Starting the pad...");
    vTaskDelay(pdMS_TO_TICKS(1200));
    ESP.restart();
}

static void run_setup_portal();

// Never returns: ends in a restart after pairing (or in the phone portal).
static void run_onscreen_setup() {
    g_setup_requested = false;
    WiFi.mode(WIFI_STA);
    WiFi.disconnect();
    vTaskDelay(pdMS_TO_TICKS(200));
    do_scan();
    for (;;) {
        if (g_portal_requested) run_setup_portal();
        SetupCmd c;
        if (xQueueReceive(g_setup, &c, pdMS_TO_TICKS(50)) != pdTRUE) continue;
        switch (c.type) {
        case 0: do_scan(); break;
        case 1: do_join(c.a, c.b); break;
        case 2: do_discover(); break;
        case 3: do_pair(c.a, c.port, c.b); break;
        }
    }
}

// ── The network task ───────────────────────────────────────────────────────────
static bool join_wifi(uint32_t timeout_ms) {
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false); // snappier answers
    WiFi.setAutoReconnect(true);
    WiFi.begin(g_settings.ssid.c_str(), g_settings.pass.c_str());
    uint32_t t0 = millis();
    while (!WiFi.isConnected() && millis() - t0 < timeout_ms) {
        if (g_portal_requested || g_setup_requested) return false;
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    return WiFi.isConnected();
}

// ── Wireless updates (OTA) ────────────────────────────────────────────────────
// SW Pad on the PC offers firmware\<board>.bin. We compare its SHA-256 (the digest esptool
// appends to the image) with the image we are running; if it differs, we download it into
// the other app slot and restart into it.
// Safety: a new image starts "on trial". It is kept only once it reaches SW Pad on the PC;
// if it can't within 3 minutes (or crashes before), the board goes back to the old one.
static volatile int g_ota_pct = -1;
int net_ota_progress() { return g_ota_pct; }

// A line into sw-pad.log on the PC (and the serial log): lets problems be checked without
// a USB cable. Network task only.
static void remote_log(const String &msg) {
    Serial.println("[log] " + msg);
    String enc;
    for (size_t i = 0; i < msg.length(); i++) {
        char c = msg[i];
        if (isalnum((unsigned char)c) || c == '-' || c == '.' || c == '_') enc += c;
        else if (c == ' ') enc += '+';
        else { char b[4]; snprintf(b, sizeof(b), "%%%02X", (unsigned char)c); enc += b; }
    }
    HTTPClient h;
    h.setTimeout(2000);
    if (h.begin(url("/api/log", "&m=" + enc))) { h.GET(); h.end(); }
}

static const char *reset_reason() {
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power on";
    case ESP_RST_SW: return "restart by firmware";
    case ESP_RST_PANIC: return "CRASH (panic)";
    case ESP_RST_INT_WDT: return "CRASH (interrupt watchdog)";
    case ESP_RST_TASK_WDT: return "CRASH (task watchdog)";
    case ESP_RST_WDT: return "CRASH (watchdog)";
    case ESP_RST_BROWNOUT: return "POWER DIP (brownout)";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    case ESP_RST_EXT: return "reset pin";
    default: return "unknown";
    }
}

static String hex(const uint8_t *b, int n) {
    static const char *d = "0123456789abcdef";
    String s;
    for (int i = 0; i < n; i++) { s += d[b[i] >> 4]; s += d[b[i] & 15]; }
    return s;
}

static String running_sha() {
    uint8_t sha[32];
    if (esp_partition_get_sha256(esp_ota_get_running_partition(), sha) != ESP_OK) return "";
    return hex(sha, 32);
}

static bool on_trial() {
    esp_ota_img_states_t st;
    return esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
}

// Arduino core: don't accept a new image at boot by itself; we decide (ota_keep / watchdog).
extern "C" bool verifyRollbackLater() { return true; }

static void ota_keep() {
    bool trial = on_trial();
    if (trial) {
        esp_ota_mark_app_valid_cancel_rollback();
        Serial.println("[ota] new firmware works: kept");
    }
    // Tell the PC how this start went.
    String sha = running_sha();
    Preferences p;
    p.begin("swpad-ota", true);
    String tried = p.getString("tried", "");
    p.end();
    String m = String("started: ") + reset_reason() + ", brightness " + String(board_brightness()) + "%, firmware " + sha.substring(0, 12) +
               (trial ? " (new update, kept)" : "");
    if (tried.length() && tried != sha) m += ", update " + tried.substring(0, 12) + " was rolled back";
    m += ", free RAM " + String(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024) + " KB";
    remote_log(m);
}

static void ota_watchdog(void *) {
    if (on_trial()) {
        Serial.println("[ota] new firmware never reached the PC: going back to the previous one");
        esp_ota_mark_app_invalid_rollback_and_reboot();
    }
}

static void ota_install(const String &sha, int size) {
    Serial.printf("[ota] installing %d bytes (%s)\n", size, sha.substring(0, 12).c_str());
    remote_log("update " + sha.substring(0, 12) + ": starting, " + String(size / 1024) + " KB");
    // Wi-Fi + flash writing draw a lot of current: dim the backlight meanwhile.
    int bright = board_brightness();
    if (bright > 30) board_set_brightness(30, false);
    g_ota_pct = 0;
    int logged = 0;
    HTTPClient h;
    h.setTimeout(10000);
    h.useHTTP10(true); // plain body with a length (no chunks)
    bool ok = false;
    int code = h.begin(url("/fw/" BOARD_ID ".bin")) ? h.GET() : -1;
    if (code != 200 || h.getSize() != size) {
        Serial.printf("[ota] download didn't start: HTTP %d, size %d (expected %d)\n", code, h.getSize(), size);
    } else if (!Update.begin(size, U_FLASH)) {
        Serial.printf("[ota] can't prepare the update slot: %s\n", Update.errorString());
    } else {
        WiFiClient *s = h.getStreamPtr();
        static uint8_t buf[4096];
        int got = 0;
        uint32_t last_data = millis();
        while (got < size && millis() - last_data < 15000) {
            int n = s->available() ? s->read(buf, std::min((int)sizeof(buf), size - got)) : 0;
            if (n > 0) {
                if (Update.write(buf, n) != (size_t)n) break;
                got += n;
                last_data = millis();
                g_ota_pct = (int)((int64_t)got * 100 / size);
                if (g_ota_pct >= logged + 25 && g_ota_pct < 100) { // where it got to, if it dies
                    logged = g_ota_pct / 25 * 25;
                    remote_log("update: " + String(logged) + "%");
                }
            } else {
                vTaskDelay(pdMS_TO_TICKS(2));
            }
        }
        ok = got == size && Update.end(true); // checks the image before switching slots
        if (!ok) {
            Serial.printf("[ota] failed after %d of %d bytes: %s\n", got, size, Update.errorString());
            Update.abort();
        }
    }
    h.end();
    if (!ok) {
        board_set_brightness(bright, false);
        remote_log("update FAILED at " + String(g_ota_pct) + "%: " + Update.errorString());
    } else {
        remote_log("update: 100%, checked, restarting into it");
    }
    if (ok) {
        // Remember it: if this image gets rolled back, it isn't installed again and again.
        Preferences p;
        p.begin("swpad-ota", false);
        p.putString("tried", sha);
        p.end();
        Serial.println("[ota] done, restarting into the new firmware");
        g_ota_pct = 100;
        vTaskDelay(pdMS_TO_TICKS(800));
        ESP.restart();
    }
    g_ota_pct = -1;
}

// Asks the PC whether there is different firmware for this board; installs it when the
// screen hasn't been touched for a while (never in the middle of your work).
static void check_update() {
    String body;
    HTTPClient h;
    h.setTimeout(3000);
    if (!h.begin(url("/api/fw", "&board=" BOARD_ID))) return;
    int code = h.GET();
    if (code == 200) body = h.getString();
    h.end();
    if (code != 200) return; // no firmware waiting (or an older SW Pad on the PC)
    JsonDocument doc;
    if (deserializeJson(doc, body)) return;
    String sha = doc["sha"] | "";
    int size = doc["size"] | 0;
    if (sha.length() != 64 || size <= 0) return;
    if (sha == running_sha()) return; // already running it
    Preferences p;
    p.begin("swpad-ota", true);
    String tried = p.getString("tried", "");
    p.end();
    if (tried == sha) return; // tried this one already and it didn't stick
    if (millis() - board_last_touch_ms() < 20000) return; // you're using it: next time
    ota_install(sha, size);
}

// The PC's address can change (the router hands out a new IP after a restart). The saved
// link then points nowhere, so ask the network where SW Pad is now, the same way setup does.
// The token stays the same (it is kept in sw-pad-token.txt on the PC), so no new pairing is
// needed. Returns true when SW Pad answered from a different address and the link was updated.
// g_pc_seen tells whether SW Pad answered at all (the PC is on and reachable).
static bool g_pc_seen = false;
static bool find_pc_again() {
    g_pc_seen = false;
    if (!WiFi.isConnected()) return false;
    String ip;
    uint16_t port = 0;
    WiFiUDP udp;
    udp.begin(50766);
    for (int round = 0; round < 2 && !port; round++) {
        for (IPAddress to : {IPAddress(255, 255, 255, 255), WiFi.broadcastIP()}) {
            udp.beginPacket(to, DISCOVERY_PORT);
            udp.print("SWPAD?");
            udp.endPacket();
        }
        uint32_t t0 = millis();
        while (millis() - t0 < 1000 && !port) {
            int len = udp.parsePacket();
            if (len > 0) {
                char buf[96] = {};
                udp.read(buf, sizeof(buf) - 1);
                String reply(buf); // "SWPAD <port> <PC name>"
                if (reply.startsWith("SWPAD ")) {
                    String rest = reply.substring(6);
                    int sp = rest.indexOf(' ');
                    port = rest.substring(0, sp < 0 ? rest.length() : sp).toInt();
                    ip = udp.remoteIP().toString();
                }
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
    udp.stop();
    if (!port) return false;
    g_pc_seen = true;
    String base = "http://" + ip + ":" + String(port);
    if (base == g_base) return false; // same place: SW Pad is just slow or restarting
    String old = g_base;
    g_base = base;
    g_settings.link = base + "/?t=" + g_token;
    settings_save(g_settings);
    Serial.println("[net] SW Pad moved: " + old + " -> " + base);
    remote_log("PC address changed: " + old + " -> " + base + ", link updated");
    return true;
}

static void net_task(void *) {
    // Not set up yet: on-screen setup (pick Wi-Fi, find the PC, type the pair code).
    if (!settings_load(g_settings) || !parse_link(g_settings.link, g_base, g_token)) {
        run_onscreen_setup(); // never returns (restarts after pairing)
    }
    for (;;) {
        set_phase(NetPhase::Connecting, "Joining Wi-Fi \"" + g_settings.ssid + "\"...");
        if (join_wifi(20000)) break;
        if (g_portal_requested) run_setup_portal();
        if (g_setup_requested) run_onscreen_setup();
        set_phase(NetPhase::NeedsSetup, "Can't join Wi-Fi \"" + g_settings.ssid + "\". Retrying... (tap Wi-Fi setup to change)");
        for (int i = 0; i < 25 && !g_setup_requested && !g_portal_requested; i++) vTaskDelay(pdMS_TO_TICKS(200));
    }

    set_phase(NetPhase::Connecting, "Connecting to SW Pad on the PC...");
    // Heals itself the way "Wi-Fi setup" did by hand: try the PC's new address, then rejoin
    // Wi-Fi, then (only if SW Pad does answer on the network but not over HTTP) restart.
    const uint32_t t_fail = millis();
    bool rejoined = false;
    uint32_t pc_seen_since = 0;
    while (!fetch_actions()) {
        if (g_portal_requested) run_setup_portal();
        if (g_setup_requested) run_onscreen_setup();
        int http = g_last_http_code;
        if (find_pc_again()) continue; // the PC got a new IP: try the new address right away
        if (g_pc_seen && !pc_seen_since) pc_seen_since = millis();
        if (!g_pc_seen) pc_seen_since = 0;
        uint32_t waited = (millis() - t_fail) / 1000;
        if (http == 403) {
            set_phase(NetPhase::NeedsSetup, "SW Pad on the PC has a new key (another copy of sw-pad.exe started?). Tap Wi-Fi setup to pair again.");
        } else {
            set_phase(NetPhase::NeedsSetup, "Waiting for SW Pad on the PC (" + g_base + ")... reconnecting by itself (" + String(waited) +
                                                " s). Is SW Pad running?");
        }
        if (!rejoined && waited > 30) {
            rejoined = true;
            Serial.println("[net] PC not answering at start: rejoining Wi-Fi");
            WiFi.disconnect();
            vTaskDelay(pdMS_TO_TICKS(500));
            join_wifi(15000);
        } else if (pc_seen_since && millis() - pc_seen_since > 60000UL && http != 403) {
            // SW Pad answers the broadcast, yet its HTTP doesn't: the board's network is stuck.
            snprintf(g_drop_note, sizeof(g_drop_note), "restarted itself: PC answered discovery but HTTP failed (%d %s) for 60 s", http,
                     http < 0 ? HTTPClient::errorToString(http).c_str() : "");
            g_drop_magic = 0x5157AD;
            delay(200);
            ESP.restart();
        }
        for (int i = 0; i < 15 && !g_setup_requested && !g_portal_requested; i++) vTaskDelay(pdMS_TO_TICKS(200));
    }
    set_phase(NetPhase::Ready, "Connected");
    ota_keep(); // reached the PC: a freshly installed update is good
    if (millis() - t_fail > 5000) remote_log("reached the PC after " + String((millis() - t_fail) / 1000) + " s of trying (last error " + String(g_last_http_code) + ")");
    if (g_drop_magic == 0x5157AD) {
        g_drop_note[sizeof(g_drop_note) - 1] = 0;
        remote_log(String("earlier drop: ") + g_drop_note);
        g_drop_magic = 0;
    }

    uint32_t last_poll = 0, last_order = millis();
    uint32_t last_fw_check = millis() - 50000; // first check ~10 s after connecting
    for (;;) {
        if (millis() - last_fw_check > 60000UL) {
            last_fw_check = millis();
            check_update();
        }
        if (millis() - last_order > 10 * 60 * 1000UL) {
            last_order = millis();
            check_new_order();
        }
        if (g_portal_requested) run_setup_portal();
        if (g_setup_requested) run_onscreen_setup();
        Cmd c;
        while (xQueueReceive(g_cmds, &c, 0) == pdTRUE) {
            do_cmd(c);
            last_poll = 0; // see the effect right away
        }
        if (millis() - last_poll > 700) {
            last_poll = millis();
            // Recover by itself if the PC stops answering (e.g. SW Pad restarted, router hiccup):
            // reconnect Wi-Fi after 30 s, restart the board after 2 min.
            static uint32_t last_ok = millis();
            static bool reconnected = false;
            static uint32_t last_find = 0;
            if (poll_state()) {
                last_ok = millis();
                reconnected = false;
            } else if (millis() - last_ok > 8000UL && millis() - last_find > 10000UL && (last_find = millis(), find_pc_again())) {
                last_ok = millis(); // found SW Pad at its new address
                reconnected = false;
            } else if (millis() - last_ok > 120000UL) {
                Serial.println("[net] PC not answering for 2 min: restarting");
                snprintf(g_drop_note, sizeof(g_drop_note), "restarted itself: PC not answering for 2 min (last error %d %s, Wi-Fi %s)", g_last_http_code,
                         g_last_http_code < 0 ? HTTPClient::errorToString(g_last_http_code).c_str() : "", WiFi.isConnected() ? "up" : "down");
                g_drop_magic = 0x5157AD;
                delay(200);
                ESP.restart();
            } else if (millis() - last_ok > 30000UL && !reconnected) {
                Serial.println("[net] PC not answering for 30 s: reconnecting Wi-Fi");
                reconnected = true;
                WiFi.disconnect();
                vTaskDelay(pdMS_TO_TICKS(300));
                WiFi.begin(g_settings.ssid.c_str(), g_settings.pass.c_str());
            }
        } else {
            fetch_one_icon();
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void net_start() {
    g_lock = xSemaphoreCreateMutex();
    g_cmds = xQueueCreate(16, sizeof(Cmd));
    g_results = xQueueCreate(16, sizeof(PadResult));
    g_setup = xQueueCreate(8, sizeof(SetupCmd));
    Serial.printf("[ota] running %s%s\n", running_sha().substring(0, 12).c_str(), on_trial() ? " (on trial)" : "");
    if (on_trial()) { // new firmware: it has 3 minutes to reach SW Pad on the PC
        esp_timer_create_args_t a = {};
        a.callback = ota_watchdog;
        a.name = "ota-trial";
        esp_timer_handle_t t;
        if (esp_timer_create(&a, &t) == ESP_OK) esp_timer_start_once(t, 180ULL * 1000000ULL);
    }
    xTaskCreatePinnedToCore(net_task, "net", 12288, nullptr, 3, nullptr, 0);
}
