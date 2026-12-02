// Network side of SW Pad on the ESP32: Wi-Fi, saved settings, first-time setup portal,
// and a background task that talks to SW Pad on the PC (same API the phone uses).
#pragma once
#include <Arduino.h>
#include <lvgl.h>
#include <vector>

struct PadAction {
    String id, label, group, icon;
};

struct PadState {
    bool online = false;  // PC answered the last poll
    String mode, doc;     // "sketch", "part", ... / document title
    bool modify = false;  // SolidWorks' Modify dimension box is open
    long inputId = 0;     // which value box has the cursor (0 = none)
    bool multi = false;
    int multiCount = 0;
    int sel = 0;          // items selected (in a sketch)
    String rels;          // relations that fit the selection ("rel_horiz,rel_fix"); empty = all
};

struct PadResult {        // answer to a button press
    bool ok;
    char what[24];        // "run" / "key" / "multi"
    char error[140];
};

struct NetSettings {
    String ssid, pass, link; // link = the "Wi-Fi link" copied from SW Pad's tray
};

// Connecting: joining Wi-Fi / reaching the PC.  Ready: the pad works.
// NeedsSetup: saved settings don't work (retrying).  SetupWifi / SetupPC: on-screen setup.
// SetupPortal: setup from a phone ("SW-Pad-Setup" Wi-Fi).
enum class NetPhase { Connecting, Ready, NeedsSetup, SetupWifi, SetupPC, SetupPortal };

struct WifiNet {
    String ssid;
    int rssi;
    bool secure;
};

struct FoundPC { // SW Pad found on the network
    String ip;
    uint16_t port;
    String name;
};

// Settings saved on the board.
bool settings_load(NetSettings &s);
void settings_clear();

// Starts Wi-Fi and the background network task (or the setup portal if not configured).
void net_start();
NetPhase net_phase();
String net_phase_text();          // for the status line / setup screen
String net_ip();

// Button presses (queued; answered via net_take_result).
void net_run(const String &actionId);
void net_key(const String &key);
void net_multi(bool on);
bool net_take_result(PadResult &out);

// Data from the PC.
bool net_actions_ready();
const std::vector<PadAction> &net_actions();
bool net_state_changed(PadState &out); // true once per new state
// The PC re-orders tabs by how much each tool is used; a changed order arrives here.
bool net_take_new_order(std::vector<PadAction> &out);
const lv_img_dsc_t *net_icon(const String &id); // nullptr until downloaded
uint32_t net_icons_version();              // bumps as icons arrive
int net_icons_loaded();                    // icons downloaded so far
int net_icons_total();                     // icons to download (0 until the list is known)
bool net_icons_finished();                 // nothing left to try (some may have failed)

// Wireless update in progress: 0..100 (%), or -1 when not updating.
int net_ota_progress();

// Runs the "SW-Pad-Setup" Wi-Fi + web form (blocks only the network task).
void net_start_setup_portal();

// ── On-screen setup (all asynchronous; the network task does the work) ──
void net_setup_begin();                              // go to Wi-Fi setup (old settings kept until replaced)
void net_scan();                                     // look for Wi-Fi networks
bool net_scan_results(std::vector<WifiNet> &out);    // true once per new list
void net_join(const String &ssid, const String &pass);
void net_discover();                                 // look for SW Pad on the network
bool net_found_pcs(std::vector<FoundPC> &out);       // true once per new list
void net_pair(const FoundPC &pc, const String &code); // 6-digit code from the PC's tray
String net_setup_ssid();                             // network being set up
