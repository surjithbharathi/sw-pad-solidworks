// SW Pad screen for the 800x480 display. Mirrors the phone pad (src/page.html on the PC):
//   - tabs follow SolidWorks (Features / Sheet Metal / Weldments / Sketch / View / Assembly / Drawing)
//   - tools with types (Rectangle, Circle, Arc, ...) open a strip of their types
//   - Relations pop up by themselves when things are selected in a sketch
//   - Multi-select toggle, Esc, and a number pad whenever SolidWorks asks for a value
#include "ui.h"

#include <Arduino.h>
#include <lvgl.h>
#include <algorithm>
#include <map>

#include "board.h"
#include <esp_system.h>
#include "net.h"
#include <Preferences.h>

// ── Look ──────────────────────────────────────────────────────────────────────
// Dark by default; Settings > Light switches (saved on the board, the screen restarts to apply).
static const uint32_t C_BLUE = 0x3d8bfd, C_RED = 0xff5a5f, C_GREEN = 0x34c77b;
static uint32_t C_BG = 0x0e0f12, C_PANEL = 0x17191e, C_TILE = 0x1f2228, C_LINE = 0x2b2f37;
static uint32_t C_TEXT = 0xe9ebef, C_MUTED = 0x8b919c;
static uint32_t C_PRESSED = 0x2a2e36, C_SEL = 0x1d2a40, C_ESC_BG = 0x2a1416, C_ESC_TEXT = 0xffd6d7;
static uint32_t C_STRIP_TITLE = 0xcfe0ff, C_DISP = 0x0a0b0d;
static bool g_light = false;

static void theme_load() {
    Preferences p;
    p.begin("swpad-ui", true);
    g_light = p.getBool("light", false);
    p.end();
    if (!g_light) return;
    C_BG = 0xe9ecf1; C_PANEL = 0xf7f8fa; C_TILE = 0xffffff; C_LINE = 0xd2d7df;
    C_TEXT = 0x1c1f24; C_MUTED = 0x5f6672;
    C_PRESSED = 0xe3e7ee; C_SEL = 0xdce9ff; C_ESC_BG = 0xffe5e6; C_ESC_TEXT = 0xb3261e;
    C_STRIP_TITLE = 0x1f4fa0; C_DISP = 0xffffff;
}

static void theme_save(bool light) {
    Preferences p;
    p.begin("swpad-ui", false);
    p.putBool("light", light);
    p.end();
    delay(100);
    ESP.restart();
}

static uint32_t group_color(const String &g) {
    if (g == "Features") return 0xe8473c;
    if (g == "Sheet Metal") return 0x4cc46a;
    if (g == "Weldments") return 0xf07c2a;
    if (g == "Sketch") return 0x3d8bfd;
    if (g == "View") return 0x20b2a5;
    if (g == "Assembly") return 0xa970ff;
    if (g == "Drawing") return 0xe0a030;
    return 0xaeb4bf;
}

static String mode_tab(const String &m) {
    if (m == "part") return "Features";
    if (m == "sheetmetal") return "Sheet Metal";
    if (m == "weldment") return "Weldments";
    if (m == "sketch") return "Sketch";
    if (m == "assembly") return "Assembly";
    if (m == "drawing") return "Drawing";
    return "";
}

static String mode_name(const String &m) {
    if (m == "part") return "Part";
    if (m == "sheetmetal") return "Sheet Metal";
    if (m == "weldment") return "Weldment";
    if (m == "sketch") return "Sketch";
    if (m == "assembly") return "Assembly";
    if (m == "drawing") return "Drawing";
    if (m == "none") return "No document";
    if (m == "off") return "SolidWorks closed";
    if (m == "busy") return "SolidWorks busy (dialog open?)";
    return m;
}

// Tapping these doesn't hide the types strip (they don't change the sketch tool).
static const char *KEEPS_TYPES[] = {"undo", "redo", "fit", "zin", "zout", "normal", "front", "back",
                                    "left", "right", "top", "bottom", "iso", "viewsel", "redraw", "dim"};
static bool keeps_types(const String &id) {
    for (auto k : KEEPS_TYPES)
        if (id == k) return true;
    return false;
}
// Tiles that only open their strip (nothing runs until you pick).
static bool pick_only(const String &id) { return id == "relation"; }
// SolidWorks' relation symbols are dark: show them on a light badge.
static bool light_badge(const String &id) { return id.startsWith("rel_") && id != "rel_add" && id != "rel_show"; }

// ── Widgets & state ───────────────────────────────────────────────────────────
static lv_obj_t *scr, *top, *btn_esc, *btn_multi, *lbl_multi, *lbl_status, *dot, *btn_setup, *img_logo;
static lv_obj_t *tabs, *content, *strip, *strip_title, *chips, *grid, *bar, *pad, *pad_disp, *pad_hint, *toast, *overlay, *overlay_lbl, *overlay_btn, *overlay_bar;

// Screen size in the current orientation (800x480 landscape, 480x800 portrait).
static int SW_ = 800, SH_ = 480;
static bool portrait() { return SH_ > SW_; }

static String current_tab;
static PadState st;
static String last_mode;
static String open_family;                 // tile id whose types strip is open
static std::map<String, String> chosen;    // tool -> type used last
static bool rel_auto = false, rel_suppressed = false;
static long active_id = 0, dismissed_id = 0;
static String pad_buf;
static uint32_t toast_until = 0, last_icons = 0, last_render = 0;

// The screen's own copy of the button list (the network side may replace its list when the
// usage order changes; tiles keep indexes into this copy until the screen swaps it).
static std::vector<PadAction> ui_acts;
static bool ui_acts_loaded = false;
static const std::vector<PadAction> &acts() { return ui_acts; }

static int action_index(const String &id) {
    auto &a = acts();
    for (size_t i = 0; i < a.size(); i++)
        if (a[i].id == id) return (int)i;
    return -1;
}

static std::vector<int> types_of(const String &id) {
    std::vector<int> v;
    auto &a = acts();
    String g = "@" + id;
    for (size_t i = 0; i < a.size(); i++)
        if (a[i].group == g) v.push_back((int)i);
    return v;
}

static int chosen_type(const String &id) {
    auto t = types_of(id);
    if (t.empty()) return -1;
    auto it = chosen.find(id);
    if (it != chosen.end()) {
        int i = action_index(it->second);
        if (i >= 0) return i;
    }
    return t[0];
}

static void style_box(lv_obj_t *o, uint32_t bg, int radius) {
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(o, lv_color_hex(C_LINE), 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_shadow_width(o, 0, 0);
    lv_obj_set_style_text_color(o, lv_color_hex(C_TEXT), 0);
}

// Key grids (number pad, Wi-Fi keyboard): LVGL's built-in dark theme paints the keys with white
// text, which vanishes on light-mode keys, so set the key colours from the current theme.
static void style_keys(lv_obj_t *k) {
    lv_obj_set_style_bg_color(k, lv_color_hex(C_TILE), LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(k, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_text_color(k, lv_color_hex(C_TEXT), LV_PART_ITEMS);
    lv_obj_set_style_border_color(k, lv_color_hex(C_LINE), LV_PART_ITEMS);
    lv_obj_set_style_border_width(k, 1, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(k, 0, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(k, lv_color_hex(C_PRESSED), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(k, lv_color_hex(C_SEL), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(k, lv_color_hex(C_TEXT), LV_PART_ITEMS | LV_STATE_CHECKED);
}

static lv_obj_t *plain(lv_obj_t *parent) {
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_radius(o, 0, 0);
    return o;
}

static void show_toast(const String &msg) {
    lv_label_set_text(toast, msg.c_str());
    lv_obj_clear_flag(toast, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(toast);
    toast_until = millis() + 3500;
}

// ── Number pad ────────────────────────────────────────────────────────────────
static void pad_open() {
    pad_buf = "";
    lv_label_set_text(pad_disp, "");
    lv_obj_clear_flag(pad, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(pad);
}
static void pad_close() { lv_obj_add_flag(pad, LV_OBJ_FLAG_HIDDEN); }
static bool pad_is_open() { return !lv_obj_has_flag(pad, LV_OBJ_FLAG_HIDDEN); }
// You finished/closed it: don't reopen for the box that still has the cursor.
static void pad_dismiss() {
    dismissed_id = active_id;
    pad_close();
}

static void pad_follow(long id, bool modify) {
    if (id != active_id) {
        if (id == 0) {
            dismissed_id = 0;
            if (pad_is_open()) pad_close();
        } else if (id != dismissed_id) {
            pad_open();
        }
        active_id = id;
    }
    lv_label_set_text(pad_hint, modify ? "Dimension box open" : id ? "Value box active - Clear to replace" : "Click a value box in SolidWorks");
}

static const char *PAD_MAP[] = {"7", "8", "9", LV_SYMBOL_BACKSPACE, "\n",
                                "4", "5", "6", "-", "\n",
                                "1", "2", "3", "+", "\n",
                                "0", ".", "*", "/", "\n",
                                "Clear", "Tab", "Esc", LV_SYMBOL_OK, ""};
static const char *PAD_KEYS[] = {"7", "8", "9", "back", "4", "5", "6", "minus", "1", "2", "3", "plus",
                                 "0", "dot", "mul", "div", "clear", "tab", "esc", "enter"};

static void pad_key_cb(lv_event_t *e) {
    lv_obj_t *m = lv_event_get_target(e);
    uint16_t i = lv_btnmatrix_get_selected_btn(m);
    if (i >= 20) return;
    String k = PAD_KEYS[i];
    net_key(k);
    if (k == "enter" || k == "esc") {
        pad_dismiss();
        return;
    }
    if (k == "back") pad_buf.remove(pad_buf.length() ? pad_buf.length() - 1 : 0);
    else if (k == "clear" || k == "tab") pad_buf = "";
    else if (k == "dot") pad_buf += ".";
    else if (k == "minus") pad_buf += "-";
    else if (k == "plus") pad_buf += "+";
    else if (k == "mul") pad_buf += "*";
    else if (k == "div") pad_buf += "/";
    else pad_buf += k;
    lv_label_set_text(pad_disp, pad_buf.c_str());
}

// ── Tiles, tabs and the types strip ───────────────────────────────────────────
// Redraws happen on the next frame (ui_loop), never inside a touch callback: rebuilding
// would delete the very button whose callback is running.
static bool need_render = false;
static void render_all() { need_render = true; }
static void render_now();
static void run_action(int idx, bool keep_types);

static void hide_types() {
    if (open_family.length()) {
        open_family = "";
        render_all();
    }
}

static void show_types(const String &id) {
    open_family = id;
    render_all();
}

// Tiles still waiting for their icon: (placeholder, action index, size). When the icon
// arrives the placeholder is swapped in place, so the screen is never rebuilt for it.
struct PendingIcon {
    lv_obj_t *placeholder;
    int idx;
    int size;
};
static std::vector<PendingIcon> pending_icons;

static lv_obj_t *make_icon(lv_obj_t *parent, int idx, int size_hint, const lv_img_dsc_t *icon) {
    auto &a = acts()[idx];
    if (light_badge(a.id)) {
        lv_obj_t *holder = lv_obj_create(parent);
        lv_obj_set_size(holder, size_hint + 8, size_hint + 8);
        lv_obj_set_style_bg_color(holder, lv_color_hex(0xe9ebef), 0);
        lv_obj_set_style_radius(holder, 8, 0);
        lv_obj_set_style_border_width(holder, 0, 0);
        lv_obj_set_style_pad_all(holder, 0, 0);
        lv_obj_clear_flag(holder, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(holder, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *img = lv_img_create(holder);
        lv_img_set_src(img, icon);
        lv_obj_center(img);
        return holder;
    }
    lv_obj_t *img = lv_img_create(parent);
    lv_img_set_src(img, icon);
    return img;
}

static void set_icon_or_text(lv_obj_t *parent, int idx, int size_hint) {
    auto &a = acts()[idx];
    const lv_img_dsc_t *icon = net_icon(a.id);
    if (icon) {
        make_icon(parent, idx, size_hint, icon);
    } else {
        lv_obj_t *l = lv_label_create(parent);
        lv_label_set_text(l, a.label.substring(0, 2).c_str());
        lv_obj_set_style_text_font(l, &lv_font_montserrat_24, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(group_color(a.group)), 0);
        pending_icons.push_back({l, idx, size_hint});
    }
}

// Swap placeholders for icons that have arrived (no full redraw = no flicker).
static void fill_pending_icons() {
    for (size_t i = 0; i < pending_icons.size();) {
        auto &p = pending_icons[i];
        const lv_img_dsc_t *icon = net_icon(acts()[p.idx].id);
        if (!icon) {
            i++;
            continue;
        }
        lv_obj_t *parent = lv_obj_get_parent(p.placeholder);
        uint32_t pos = lv_obj_get_index(p.placeholder);
        lv_obj_del(p.placeholder);
        lv_obj_t *made = make_icon(parent, p.idx, p.size, icon);
        lv_obj_move_to_index(made, pos);
        pending_icons.erase(pending_icons.begin() + i);
    }
}

static void tile_cb(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    auto &a = acts()[idx];
    if (!types_of(a.id).empty()) {
        if (pick_only(a.id)) {
            open_family == a.id ? hide_types() : show_types(a.id);
            return;
        }
        run_action(chosen_type(a.id), true);
        show_types(a.id);
        return;
    }
    run_action(idx, false);
}

// Tabs are built once and kept (switching = show/hide, instant). Tiles by action id, so the
// "strip open" highlight can be changed in place.
static std::map<String, lv_obj_t *> pages;
static std::map<String, lv_obj_t *> tile_of;

// Tile border: group colour on top normally, blue all round while its types strip is open.
static void style_tile_border(lv_obj_t *b, const PadAction &a, bool open) {
    if (open) {
        lv_obj_set_style_border_side(b, LV_BORDER_SIDE_FULL, 0);
        lv_obj_set_style_border_width(b, 2, 0);
        lv_obj_set_style_border_color(b, lv_color_hex(C_BLUE), 0);
    } else {
        lv_obj_set_style_border_side(b, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(b, 3, 0);
        lv_obj_set_style_border_color(b, lv_color_hex(group_color(a.group)), 0);
    }
}

static bool is_inside(lv_obj_t *obj, lv_obj_t *root) {
    for (lv_obj_t *p = obj; p; p = lv_obj_get_parent(p))
        if (p == root) return true;
    return false;
}

// Forget icon placeholders that are about to be deleted with `root`.
static void forget_pending_in(lv_obj_t *root) {
    pending_icons.erase(std::remove_if(pending_icons.begin(), pending_icons.end(),
                                       [&](const PendingIcon &p) { return is_inside(p.placeholder, root); }),
                        pending_icons.end());
}

// A tab's tiles must be rebuilt (e.g. a tool's type changed, so its icon did).
static void invalidate_page(const String &tab) {
    auto it = pages.find(tab);
    if (it == pages.end()) return;
    forget_pending_in(it->second);
    for (auto t = tile_of.begin(); t != tile_of.end();)
        t = is_inside(t->second, it->second) ? tile_of.erase(t) : std::next(t);
    lv_obj_del(it->second);
    pages.erase(it);
}

static lv_obj_t *make_tile(lv_obj_t *parent, int idx, int w, int h, bool small) {
    auto &a = acts()[idx];
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b, w, h);
    style_box(b, C_TILE, 12);
    if (!small) {
        style_tile_border(b, a, false);
        tile_of[a.id] = b;
    }
    lv_obj_set_style_bg_color(b, lv_color_hex(C_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_style_pad_all(b, 4, 0);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(b, small ? 2 : 6, 0);

    // A tool with types shows the type in use.
    int shown = (!types_of(a.id).empty() && !pick_only(a.id)) ? chosen_type(a.id) : idx;
    set_icon_or_text(b, shown, 40);
    lv_obj_t *l = lv_label_create(b);
    // Bottom bar buttons are narrow: "OK / Enter" -> "OK".
    String text = a.label;
    int slash = text.indexOf(" / ");
    if (small && slash > 0) text = text.substring(0, slash);
    lv_label_set_text(l, text.c_str());
    // Portrait fits 8 bar buttons of ~53 px: "Rebuild" in 14 px would wrap.
    lv_obj_set_style_text_font(l, small ? (w < 60 ? &lv_font_montserrat_12 : &lv_font_montserrat_14) : &lv_font_montserrat_16, 0);
    if (small) lv_obj_set_style_pad_hor(b, 1, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(small ? C_MUTED : C_TEXT), 0);
    if (!types_of(a.id).empty()) {
        lv_obj_t *more = lv_label_create(b);
        lv_label_set_text(more, LV_SYMBOL_DOWN);
        lv_obj_set_style_text_font(more, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(more, lv_color_hex(C_MUTED), 0);
        lv_obj_add_flag(more, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_align(more, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    }
    lv_obj_add_flag(b, LV_OBJ_FLAG_GESTURE_BUBBLE); // a swipe starting on a tile changes tab
    lv_obj_add_event_cb(b, tile_cb, LV_EVENT_CLICKED, (void *)(intptr_t)idx);
    return b;
}

static void chip_cb(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    auto &t = acts()[idx];
    String fam = t.group.substring(1);
    run_action(idx, true);
    if (!pick_only(fam) && chosen[fam] != t.id) {
        chosen[fam] = t.id;
        int fi = action_index(fam);
        if (fi >= 0) invalidate_page(acts()[fi].group); // the tool's tile now shows this type
        render_all();
    }
}

static void tab_cb(lv_event_t *e) {
    auto *name = (String *)lv_event_get_user_data(e);
    current_tab = *name;
    open_family = "";
    render_all();
}

static std::vector<String> tab_names();

// Swipe left / right on the tiles: next / previous tab (the page slides in, see render_now).
// Pages only scroll up/down, so a sideways swipe is free to be a gesture.
static void swipe_cb(lv_event_t *) {
    lv_indev_t *indev = lv_indev_get_act();
    if (!indev) return;
    lv_dir_t dir = lv_indev_get_gesture_dir(indev);
    if (dir != LV_DIR_LEFT && dir != LV_DIR_RIGHT) return;
    auto tabs_list = tab_names();
    int i = 0;
    for (size_t k = 0; k < tabs_list.size(); k++)
        if (tabs_list[k] == current_tab) i = (int)k;
    int next = dir == LV_DIR_LEFT ? i + 1 : i - 1;
    if (next < 0 || next >= (int)tabs_list.size()) return; // no wrap-around
    current_tab = tabs_list[next];
    open_family = "";
    lv_indev_wait_release(indev); // the swipe must not also press the button it started on
    render_all();
}

static std::vector<String> tab_names() {
    std::vector<String> g;
    for (auto &a : acts()) {
        if (a.group == "Edit" || a.group.startsWith("@")) continue;
        bool seen = false;
        for (auto &x : g) seen |= (x == a.group);
        if (!seen) g.push_back(a.group);
    }
    return g;
}

// One tab's page of tiles (hidden until shown). Tile sizes fit the width: 6 per row in
// landscape, 3 in portrait.
static void build_page(const String &tab) {
    if (pages.count(tab)) return;
    const int inner = SW_ - 20;
    int cols = (inner + 8) / 130;
    if (cols < 2) cols = 2;
    const int tile_w = (inner - (cols - 1) * 8) / cols;
    auto &a = acts();
    lv_obj_t *page = plain(grid);
    lv_obj_set_size(page, lv_pct(100), lv_pct(100));
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_row(page, 8, 0);
    lv_obj_set_style_pad_column(page, 8, 0);
    lv_obj_set_style_pad_bottom(page, 8, 0);
    lv_obj_set_scroll_dir(page, LV_DIR_VER);
    // Scrollbar only while scrolling, thin, kept off the tiles.
    lv_obj_set_scrollbar_mode(page, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_set_style_width(page, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(page, 1, LV_PART_SCROLLBAR);
    lv_obj_add_flag(page, LV_OBJ_FLAG_GESTURE_BUBBLE); // swipes reach swipe_cb
    lv_obj_add_flag(page, LV_OBJ_FLAG_HIDDEN);
    for (size_t i = 0; i < a.size(); i++)
        if (a[i].group == tab) make_tile(page, (int)i, tile_w, 96, false);
    pages[tab] = page;
}

static void render_now() {
    if (!ui_acts_loaded) return;
    last_render = millis();
    auto groups = tab_names();
    if (current_tab.isEmpty() && !groups.empty()) current_tab = groups[0];

    // Tabs
    static std::vector<String> tab_store; // keeps the names alive for the callbacks
    tab_store = groups;
    lv_obj_clean(tabs);
    lv_obj_t *active_tab_btn = nullptr;
    for (size_t i = 0; i < tab_store.size(); i++) {
        auto &g = tab_store[i];
        lv_obj_t *b = lv_btn_create(tabs);
        lv_obj_set_height(b, 38);
        style_box(b, g == current_tab ? group_color(g) : C_PANEL, 19);
        lv_obj_set_style_pad_hor(b, 14, 0);
        lv_obj_t *l = lv_label_create(b);
        String txt = (g == mode_tab(st.mode) ? String(LV_SYMBOL_BULLET " ") : String("")) + g;
        lv_label_set_text(l, txt.c_str());
        lv_obj_set_style_text_color(l, lv_color_hex(g == current_tab ? 0xffffff : C_MUTED), 0);
        lv_obj_center(l);
        lv_obj_add_event_cb(b, tab_cb, LV_EVENT_CLICKED, &tab_store[i]);
        if (g == current_tab) active_tab_btn = b;
    }
    // The tab row is wider than the screen (always in portrait): keep the active tab visible.
    if (active_tab_btn) {
        lv_obj_update_layout(tabs);
        lv_obj_scroll_to_view(active_tab_btn, LV_ANIM_ON);
    }

    // Types strip
    forget_pending_in(chips);
    lv_obj_clean(chips);
    int fam_idx = open_family.length() ? action_index(open_family) : -1;
    if (fam_idx >= 0 && acts()[fam_idx].group == current_tab) {
        bool po = pick_only(open_family);
        int cur = po ? -1 : chosen_type(open_family);
        String title = po ? (st.sel ? String("Relations - ") + st.sel + " selected" : String("Relations - select the entities first"))
                          : acts()[fam_idx].label + " type";
        lv_label_set_text(strip_title, title.c_str());
        // Relations: only the ones SolidWorks offers for what is selected.
        String allowed = (open_family == "relation" && st.sel && st.rels.length()) ? "," + st.rels + "," : "";
        for (int t : types_of(open_family)) {
            const String &tid = acts()[t].id;
            bool is_rel = tid.startsWith("rel_") && tid != "rel_add" && tid != "rel_show";
            if (allowed.length() && is_rel && allowed.indexOf("," + tid + ",") < 0) continue;
            lv_obj_t *c = lv_btn_create(chips);
            lv_obj_set_size(c, 104, 74);
            style_box(c, t == cur ? C_SEL : C_TILE, 10);
            if (t == cur) lv_obj_set_style_border_color(c, lv_color_hex(C_BLUE), 0);
            lv_obj_set_style_pad_all(c, 3, 0);
            lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_flex_align(c, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_row(c, 3, 0);
            set_icon_or_text(c, t, 36);
            lv_obj_t *l = lv_label_create(c);
            lv_label_set_text(l, acts()[t].label.c_str());
            lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
            lv_obj_add_event_cb(c, chip_cb, LV_EVENT_CLICKED, (void *)(intptr_t)t);
        }
        lv_obj_clear_flag(strip, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(strip, LV_OBJ_FLAG_HIDDEN);
    }

    // Grid of the current tab, and the always-visible bottom bar
    int n_bar = 0;
    for (auto &x : acts()) if (x.group == "Edit") n_bar++;
    if (n_bar < 1) n_bar = 1;
    int bar_w = (SW_ - 12 - 6 * (n_bar - 1)) / n_bar;
    if (bar_w > 104) bar_w = 104;
    auto &a = acts();
    // Build the current tab's page the first time (the boot screen pre-builds them all);
    // afterwards just show it.
    build_page(current_tab);
    for (auto &p : pages) {
        if (p.first == current_tab) lv_obj_clear_flag(p.second, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(p.second, LV_OBJ_FLAG_HIDDEN);
    }
    // Switching tabs: the new page slides in a little from the side it comes from.
    static String shown_tab;
    if (shown_tab.length() && shown_tab != current_tab) {
        int from = 0, to = 0;
        for (size_t i = 0; i < groups.size(); i++) {
            if (groups[i] == shown_tab) from = (int)i;
            if (groups[i] == current_tab) to = (int)i;
        }
        lv_anim_t an;
        lv_anim_init(&an);
        lv_anim_set_var(&an, pages[current_tab]);
        lv_anim_set_values(&an, to > from ? 60 : -60, 0);
        lv_anim_set_time(&an, 160);
        lv_anim_set_path_cb(&an, lv_anim_path_ease_out);
        lv_anim_set_exec_cb(&an, [](void *obj, int32_t v) { lv_obj_set_style_translate_x((lv_obj_t *)obj, v, 0); });
        lv_anim_start(&an);
    }
    shown_tab = current_tab;
    // "Strip open" highlight, changed in place.
    for (auto &t : tile_of) {
        int i = action_index(t.first);
        if (i >= 0) style_tile_border(t.second, a[i], t.first == open_family);
    }
    // The bottom bar never changes: build it once.
    if (lv_obj_get_child_cnt(bar) == 0) {
        for (size_t i = 0; i < a.size(); i++)
            if (a[i].group == "Edit") make_tile(bar, (int)i, bar_w, 60, true);
    }
}

static void run_action(int idx, bool keep_types) {
    if (idx < 0) return;
    auto &a = acts()[idx];
    if (a.id == "ok" || a.id == "esc") pad_dismiss();
    if (!keep_types && !keeps_types(a.id) && open_family.length()) {
        open_family = "";
        render_all();
    }
    net_run(a.id);
}

// ── Top bar ───────────────────────────────────────────────────────────────────
static void esc_cb(lv_event_t *) { run_action(action_index("esc"), false); }
static void multi_cb(lv_event_t *) { net_multi(!st.multi); }

// ── Settings panel (⚙): screen orientation, Wi-Fi setup ──────────────────────
static lv_obj_t *settings = nullptr;

static void settings_close() {
    if (settings) lv_obj_del_async(settings); // never inside its own button's callback
    settings = nullptr;
}

enum { S_LANDSCAPE, S_PORTRAIT, S_FLIP, S_WIFI, S_PHONE, S_CLOSE, S_DARK, S_LIGHT };

static void settings_btn_cb(lv_event_t *e) {
    int which = (int)(intptr_t)lv_event_get_user_data(e);
    int rot = board_rotation();
    bool flipped = rot >= 2;
    switch (which) {
    case S_LANDSCAPE: if (rot & 1) board_set_rotation(flipped ? 2 : 0); break; // restarts
    case S_PORTRAIT: if (!(rot & 1)) board_set_rotation(flipped ? 3 : 1); break;
    case S_FLIP: board_set_rotation(rot ^ 2); break;
    case S_WIFI: settings_close(); net_setup_begin(); break;
    case S_PHONE: settings_close(); net_start_setup_portal(); break;
    case S_DARK: if (g_light) theme_save(false); break; // restarts
    case S_LIGHT: if (!g_light) theme_save(true); break;
    default: settings_close(); break;
    }
}

static lv_obj_t *settings_button(lv_obj_t *row, const char *text, int which, bool selected) {
    lv_obj_t *b = lv_btn_create(row);
    lv_obj_set_height(b, 52);
    lv_obj_set_flex_grow(b, 1);
    style_box(b, selected ? C_BLUE : C_TILE, 12);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, settings_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)which);
    return b;
}

static lv_obj_t *settings_row(lv_obj_t *card, const char *title) {
    lv_obj_t *t = lv_label_create(card);
    lv_label_set_text(t, title);
    lv_obj_set_style_text_color(t, lv_color_hex(C_MUTED), 0);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_14, 0);
    lv_obj_t *row = plain(card);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 8, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    return row;
}

static void setup_cb(lv_event_t *) {
    settings_close();
    // Dimmed full-screen backdrop with a centred card.
    settings = lv_obj_create(scr);
    lv_obj_set_size(settings, SW_, SH_);
    lv_obj_set_pos(settings, 0, 0);
    lv_obj_set_style_bg_color(settings, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(settings, LV_OPA_70, 0);
    lv_obj_set_style_border_width(settings, 0, 0);
    lv_obj_set_style_radius(settings, 0, 0);
    lv_obj_clear_flag(settings, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *card = lv_obj_create(settings);
    lv_obj_set_width(card, SW_ - 40 < 600 ? SW_ - 40 : 600);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_center(card);
    style_box(card, C_PANEL, 18);
    lv_obj_set_style_pad_all(card, 18, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 10, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(card);
    lv_label_set_text(title, LV_SYMBOL_SETTINGS "  Settings");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_t *info = lv_label_create(card);
    String msg = String(BOARD_NAME) + "  -  IP " + net_ip() + "\n" + net_phase_text();
    lv_label_set_text(info, msg.c_str());
    lv_obj_set_width(info, lv_pct(100));
    lv_label_set_long_mode(info, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(info, lv_color_hex(C_MUTED), 0);
    lv_obj_set_style_text_font(info, &lv_font_montserrat_14, 0);

    int rot = board_rotation();
    lv_obj_t *row = settings_row(card, "SCREEN  (the display restarts to apply)");
    settings_button(row, LV_SYMBOL_IMAGE " Landscape", S_LANDSCAPE, !(rot & 1));
    settings_button(row, LV_SYMBOL_IMAGE " Portrait", S_PORTRAIT, rot & 1);
    settings_button(row, LV_SYMBOL_REFRESH " Flip 180", S_FLIP, rot >= 2);

    row = settings_row(card, "LOOK  (the display restarts to apply)");
    settings_button(row, LV_SYMBOL_EYE_CLOSE " Dark", S_DARK, !g_light);
    settings_button(row, LV_SYMBOL_EYE_OPEN " Light", S_LIGHT, g_light);

    if (board_has_brightness()) {
        row = settings_row(card, "BRIGHTNESS");
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, 16, 0);
        lv_obj_set_style_pad_ver(row, 10, 0);
        lv_obj_t *sun = lv_label_create(row);
        lv_label_set_text(sun, LV_SYMBOL_IMAGE);
        lv_obj_t *s = lv_slider_create(row);
        lv_obj_set_flex_grow(s, 1);
        lv_obj_set_height(s, 14);
        lv_slider_set_range(s, 5, 100);
        lv_slider_set_value(s, board_brightness(), LV_ANIM_OFF);
        lv_obj_set_style_bg_color(s, lv_color_hex(C_LINE), LV_PART_MAIN);
        lv_obj_set_style_bg_color(s, lv_color_hex(C_BLUE), LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(s, lv_color_hex(C_BLUE), LV_PART_KNOB);
        lv_obj_set_style_pad_all(s, 8, LV_PART_KNOB); // big knob, easy to grab
        lv_obj_set_ext_click_area(s, 16);
        lv_obj_t *pct = lv_label_create(row);
        lv_obj_set_width(pct, 56);
        lv_label_set_text_fmt(pct, "%d%%", board_brightness());
        // Changes as you drag; saved when you let go.
        lv_obj_add_event_cb(s, [](lv_event_t *e) {
            lv_event_code_t code = lv_event_get_code(e);
            if (code != LV_EVENT_VALUE_CHANGED && code != LV_EVENT_RELEASED) return;
            lv_obj_t *sl = lv_event_get_target(e);
            int v = lv_slider_get_value(sl);
            bool done = code == LV_EVENT_RELEASED;
            board_set_brightness(v, done);
            lv_label_set_text_fmt((lv_obj_t *)lv_event_get_user_data(e), "%d%%", v);
        }, LV_EVENT_ALL, pct);
    }

    row = settings_row(card, "CONNECTION");
    settings_button(row, LV_SYMBOL_WIFI " Wi-Fi setup", S_WIFI, false);
    settings_button(row, "Set up from phone", S_PHONE, false);

    row = settings_row(card, "");
    settings_button(row, LV_SYMBOL_CLOSE " Close", S_CLOSE, false);
}

static void apply_multi() {
    String t = st.multi ? (st.multiCount ? String("Multi - ") + st.multiCount : String("Multi")) : String("Multi");
    lv_label_set_text(lbl_multi, t.c_str());
    lv_obj_set_style_bg_color(btn_multi, lv_color_hex(st.multi ? C_BLUE : C_PANEL), 0);
}

// Relations pop up by themselves when several things are selected in a sketch.
static void auto_relations() {
    bool want = st.mode == "sketch" && (st.sel >= 2 || (st.multi && st.sel >= 1));
    if (st.sel == 0) rel_suppressed = false;
    if (want && !rel_suppressed && open_family != "relation") {
        current_tab = "Sketch";
        open_family = "relation";
        rel_auto = true;
        render_all();
    } else if (!want && rel_auto && open_family == "relation") {
        open_family = "";
        rel_auto = false;
        render_all();
    }
    if (open_family != "relation") rel_auto = false;
}

static void strip_close_cb(lv_event_t *) {
    if (open_family == "relation" && rel_auto) rel_suppressed = true;
    hide_types();
}

// ── On-screen setup: Wi-Fi list, password keyboard, found PCs, pair code ──────
static lv_obj_t *setup_box, *setup_title, *setup_msg, *setup_list, *setup_btn1, *setup_btn2, *setup_btn3;
static std::vector<WifiNet> nets;
static std::vector<FoundPC> pcs;
static bool setup_dirty = true;
static NetPhase setup_shown = NetPhase::Connecting;

// A full-screen dialog with a text box and LVGL's keyboard (password or 6-digit code).
static lv_obj_t *dlg = nullptr, *dlg_ta = nullptr;
static String dlg_ssid;
static int dlg_pc = -1;

static void dlg_close() {
    if (dlg) lv_obj_del_async(dlg); // never delete inside the keyboard's own callback
    dlg = nullptr;
    dlg_ta = nullptr;
}

static void dlg_kb_cb(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CANCEL) {
        dlg_close();
        return;
    }
    if (code != LV_EVENT_READY || !dlg_ta) return;
    String text = lv_textarea_get_text(dlg_ta);
    if (dlg_pc >= 0) {
        text.replace(" ", "");
        if (text.length() != 6) return; // keep the dialog open until 6 digits
        net_pair(pcs[dlg_pc], text);
    } else {
        net_join(dlg_ssid, text);
    }
    dlg_close();
}

static void dlg_open(const String &title, const String &hint, bool password, bool digits) {
    dlg_close();
    dlg = lv_obj_create(scr);
    lv_obj_set_size(dlg, SW_, SH_);
    lv_obj_set_pos(dlg, 0, 0);
    style_box(dlg, C_BG, 0);
    lv_obj_set_style_border_width(dlg, 0, 0);
    lv_obj_clear_flag(dlg, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *t = lv_label_create(dlg);
    lv_label_set_text(t, title.c_str());
    lv_obj_set_style_text_font(t, &lv_font_montserrat_24, 0);
    lv_obj_set_pos(t, 10, 6);
    lv_obj_t *h = lv_label_create(dlg);
    lv_label_set_text(h, hint.c_str());
    lv_obj_set_style_text_color(h, lv_color_hex(C_MUTED), 0);
    lv_obj_set_style_text_font(h, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(h, 10, 40);
    dlg_ta = lv_textarea_create(dlg);
    lv_textarea_set_one_line(dlg_ta, true);
    lv_textarea_set_password_mode(dlg_ta, password);
    if (digits) {
        lv_textarea_set_accepted_chars(dlg_ta, "0123456789");
        lv_textarea_set_max_length(dlg_ta, 6);
    }
    lv_obj_set_size(dlg_ta, SW_ - 20, 56);
    lv_obj_set_pos(dlg_ta, 10, 66);
    lv_obj_set_style_text_font(dlg_ta, &lv_font_montserrat_28, 0);
    style_box(dlg_ta, C_DISP, 10);
    lv_obj_add_state(dlg_ta, LV_STATE_FOCUSED);
    lv_obj_t *kb = lv_keyboard_create(dlg);
    lv_obj_set_size(kb, SW_, SH_ - 136);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_mode(kb, digits ? LV_KEYBOARD_MODE_NUMBER : LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_keyboard_set_textarea(kb, dlg_ta);
    lv_obj_set_style_text_font(kb, &lv_font_montserrat_20, LV_PART_ITEMS);
    style_box(kb, C_PANEL, 0);
    style_keys(kb);
    lv_obj_add_event_cb(kb, dlg_kb_cb, LV_EVENT_ALL, nullptr);
}

static void net_item_cb(lv_event_t *e) {
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i < 0 || i >= (int)nets.size()) return;
    dlg_ssid = nets[i].ssid;
    dlg_pc = -1;
    if (!nets[i].secure) {
        net_join(dlg_ssid, "");
        return;
    }
    dlg_open("Password for \"" + dlg_ssid + "\"", LV_SYMBOL_OK " to connect, " LV_SYMBOL_CLOSE " to go back", true, false);
}

static void pc_item_cb(lv_event_t *e) {
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i < 0 || i >= (int)pcs.size()) return;
    dlg_pc = i;
    dlg_open("Pair code for " + pcs[i].name,
             "On the PC: click the SW Pad icon next to the clock. The menu shows \"Pair a display - code ...\"", false, true);
}

static void setup_btn_cb(lv_event_t *e) {
    int which = (int)(intptr_t)lv_event_get_user_data(e);
    NetPhase ph = net_phase();
    if (which == 1) {
        ph == NetPhase::SetupPC ? net_discover() : net_scan(); // Rescan / Search again
    } else if (which == 2) {
        ph == NetPhase::SetupPC ? net_setup_begin() : net_start_setup_portal(); // Other Wi-Fi / phone setup
    } else if (which == 3) {
        ESP.restart(); // Cancel: back to the saved settings
    }
}

static lv_obj_t *setup_button(const char *text, int which) {
    lv_obj_t *b = lv_btn_create(setup_box);
    lv_obj_set_height(b, 46);
    style_box(b, which == 1 ? C_BLUE : C_PANEL, 12);
    lv_obj_set_style_pad_hor(b, 18, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, setup_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)which);
    return b;
}

static void setup_create() {
    setup_box = lv_obj_create(scr);
    lv_obj_set_size(setup_box, SW_, SH_);
    lv_obj_set_pos(setup_box, 0, 0);
    style_box(setup_box, C_BG, 0);
    lv_obj_set_style_border_width(setup_box, 0, 0);
    lv_obj_clear_flag(setup_box, LV_OBJ_FLAG_SCROLLABLE);
    setup_title = lv_label_create(setup_box);
    lv_obj_set_style_text_font(setup_title, &lv_font_montserrat_24, 0);
    lv_obj_set_pos(setup_title, 16, 12);
    setup_msg = lv_label_create(setup_box);
    lv_obj_set_width(setup_msg, SW_ - 32);
    lv_label_set_long_mode(setup_msg, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(setup_msg, lv_color_hex(C_MUTED), 0);
    lv_obj_set_pos(setup_msg, 16, 46);
    setup_list = lv_list_create(setup_box);
    lv_obj_set_size(setup_list, SW_ - 32, SH_ - 160);
    lv_obj_set_pos(setup_list, 16, 92);
    style_box(setup_list, C_PANEL, 12);
    setup_btn1 = setup_button(LV_SYMBOL_REFRESH " Rescan", 1);
    lv_obj_align(setup_btn1, LV_ALIGN_BOTTOM_LEFT, 16, -10);
    setup_btn2 = setup_button("Set up from phone", 2);
    lv_obj_align(setup_btn2, LV_ALIGN_BOTTOM_MID, 0, -10);
    setup_btn3 = setup_button(LV_SYMBOL_CLOSE " Cancel", 3);
    lv_obj_align(setup_btn3, LV_ALIGN_BOTTOM_RIGHT, -16, -10);
    lv_obj_add_flag(setup_box, LV_OBJ_FLAG_HIDDEN);
}

static void setup_render(NetPhase ph) {
    bool pc = ph == NetPhase::SetupPC;
    lv_label_set_text(setup_title, pc ? LV_SYMBOL_HOME " Connect to SW Pad on your PC" : LV_SYMBOL_WIFI " Connect to Wi-Fi");
    lv_label_set_text(lv_obj_get_child(setup_btn1, 0), pc ? LV_SYMBOL_REFRESH " Search again" : LV_SYMBOL_REFRESH " Rescan");
    lv_label_set_text(lv_obj_get_child(setup_btn2, 0), pc ? LV_SYMBOL_WIFI " Other Wi-Fi" : "Set up from phone");
    // Cancel only makes sense when there are working settings to go back to.
    NetSettings saved;
    settings_load(saved) ? lv_obj_clear_flag(setup_btn3, LV_OBJ_FLAG_HIDDEN) : lv_obj_add_flag(setup_btn3, LV_OBJ_FLAG_HIDDEN);

    lv_obj_clean(setup_list);
    if (pc) {
        for (size_t i = 0; i < pcs.size(); i++) {
            String t = pcs[i].name + "   (" + pcs[i].ip + ")";
            lv_obj_t *b = lv_list_add_btn(setup_list, LV_SYMBOL_HOME, t.c_str());
            style_box(b, C_TILE, 8);
            lv_obj_set_height(b, 56);
            lv_obj_add_event_cb(b, pc_item_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        }
    } else {
        for (size_t i = 0; i < nets.size(); i++) {
            int bars = nets[i].rssi > -60 ? 3 : nets[i].rssi > -75 ? 2 : 1;
            String t = nets[i].ssid + "   " + String(bars == 3 ? "(strong)" : bars == 2 ? "(ok)" : "(weak)") + (nets[i].secure ? "" : "  open");
            lv_obj_t *b = lv_list_add_btn(setup_list, LV_SYMBOL_WIFI, t.c_str());
            style_box(b, C_TILE, 8);
            lv_obj_set_height(b, 56);
            lv_obj_add_event_cb(b, net_item_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        }
    }
}

// ── Battery ───────────────────────────────────────────────────────────────────
// A warning card that stays until you tap OK (battery almost empty).
static lv_obj_t *alert = nullptr;
static void show_alert(const char *title, const String &text) {
    if (alert) lv_obj_del(alert);
    alert = lv_obj_create(lv_layer_top()); // above everything, even the boot screen
    lv_obj_set_size(alert, SW_, SH_);
    lv_obj_set_style_bg_color(alert, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(alert, LV_OPA_60, 0);
    lv_obj_set_style_border_width(alert, 0, 0);
    lv_obj_set_style_radius(alert, 0, 0);
    lv_obj_clear_flag(alert, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *card = lv_obj_create(alert);
    lv_obj_set_width(card, SW_ - 60 < 460 ? SW_ - 60 : 460);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_center(card);
    style_box(card, C_PANEL, 18);
    lv_obj_set_style_border_color(card, lv_color_hex(C_RED), 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_pad_all(card, 20, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 12, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *t = lv_label_create(card);
    lv_label_set_text_fmt(t, LV_SYMBOL_WARNING "  %s", title);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(C_RED), 0);
    lv_obj_t *m = lv_label_create(card);
    lv_label_set_text(m, text.c_str());
    lv_obj_set_width(m, lv_pct(100));
    lv_label_set_long_mode(m, LV_LABEL_LONG_WRAP);
    lv_obj_t *ok = lv_btn_create(card);
    lv_obj_set_size(ok, lv_pct(100), 52);
    style_box(ok, C_BLUE, 12);
    lv_obj_t *l = lv_label_create(ok);
    lv_label_set_text(l, "OK");
    lv_obj_set_style_text_color(l, lv_color_hex(0xffffff), 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(ok, [](lv_event_t *) { lv_obj_del_async(alert); alert = nullptr; }, LV_EVENT_CLICKED, nullptr);
}

// ── Build ─────────────────────────────────────────────────────────────────────
void ui_create() {
    SW_ = lv_disp_get_hor_res(nullptr);
    SH_ = lv_disp_get_ver_res(nullptr);
    theme_load();
    scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_text_color(scr, lv_color_hex(C_TEXT), 0); // labels inherit it
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    // Top bar: Esc - Multi - status - setup
    top = plain(scr);
    lv_obj_set_size(top, SW_, 56);
    lv_obj_set_pos(top, 0, 0);
    lv_obj_set_style_pad_hor(top, 10, 0);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(top, 10, 0);
    lv_obj_clear_flag(top, LV_OBJ_FLAG_SCROLLABLE);

    btn_esc = lv_btn_create(top);
    lv_obj_set_size(btn_esc, 100, 42);
    style_box(btn_esc, C_ESC_BG, 12);
    lv_obj_set_style_border_color(btn_esc, lv_color_hex(C_RED), 0);
    lv_obj_t *l = lv_label_create(btn_esc);
    lv_label_set_text(l, LV_SYMBOL_CLOSE " Esc");
    lv_obj_set_style_text_color(l, lv_color_hex(C_ESC_TEXT), 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(btn_esc, esc_cb, LV_EVENT_CLICKED, nullptr);

    btn_multi = lv_btn_create(top);
    lv_obj_set_size(btn_multi, portrait() ? 110 : 130, 42);
    style_box(btn_multi, C_PANEL, 12);
    lbl_multi = lv_label_create(btn_multi);
    lv_label_set_text(lbl_multi, "Multi");
    lv_obj_center(lbl_multi);
    lv_obj_add_event_cb(btn_multi, multi_cb, LV_EVENT_CLICKED, nullptr);

    // SolidWorks logo (arrives with the icons from the PC; filled in by ui_loop).
    img_logo = lv_img_create(top);
    lv_obj_set_size(img_logo, 34, 34);

    dot = lv_obj_create(top);
    lv_obj_set_size(dot, 12, 12);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(dot, 0, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(C_MUTED), 0);
    lbl_status = lv_label_create(top);
    lv_obj_set_flex_grow(lbl_status, 1);
    lv_label_set_long_mode(lbl_status, LV_LABEL_LONG_DOT);
    lv_label_set_text(lbl_status, "Connecting...");
    lv_obj_set_style_text_color(lbl_status, lv_color_hex(C_MUTED), 0);

    btn_setup = lv_btn_create(top);
    lv_obj_set_size(btn_setup, 52, 42);
    style_box(btn_setup, C_PANEL, 12);
    l = lv_label_create(btn_setup);
    lv_label_set_text(l, LV_SYMBOL_SETTINGS);
    lv_obj_center(l);
    lv_obj_add_event_cb(btn_setup, setup_cb, LV_EVENT_CLICKED, nullptr);

    // Tabs
    tabs = plain(scr);
    lv_obj_set_size(tabs, SW_, 48);
    lv_obj_set_pos(tabs, 0, 56);
    lv_obj_set_style_pad_hor(tabs, 10, 0);
    lv_obj_set_flex_flow(tabs, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tabs, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(tabs, 8, 0);
    lv_obj_set_scroll_dir(tabs, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(tabs, LV_SCROLLBAR_MODE_OFF); // it ran across the tabs

    // Middle: types strip on top of the scrolling grid
    content = plain(scr);
    lv_obj_set_size(content, SW_, SH_ - 104 - 72);
    lv_obj_set_pos(content, 0, 104);
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(content, 6, 0);
    lv_obj_set_style_pad_hor(content, 10, 0);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_SCROLLABLE);

    strip = lv_obj_create(content);
    lv_obj_set_size(strip, lv_pct(100), 112);
    lv_obj_set_style_pad_all(strip, 6, 0);
    style_box(strip, C_PANEL, 14);
    lv_obj_set_style_border_color(strip, lv_color_hex(C_BLUE), 0);
    lv_obj_clear_flag(strip, LV_OBJ_FLAG_SCROLLABLE);
    strip_title = lv_label_create(strip);
    lv_obj_set_style_text_font(strip_title, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(strip_title, lv_color_hex(C_STRIP_TITLE), 0);
    lv_obj_set_pos(strip_title, 4, 0);
    lv_obj_t *x = lv_btn_create(strip);
    lv_obj_set_size(x, 40, 24);
    style_box(x, C_TILE, 8);
    lv_obj_align(x, LV_ALIGN_TOP_RIGHT, 0, -2);
    l = lv_label_create(x);
    lv_label_set_text(l, LV_SYMBOL_CLOSE);
    lv_obj_center(l);
    lv_obj_add_event_cb(x, strip_close_cb, LV_EVENT_CLICKED, nullptr);
    chips = plain(strip);
    lv_obj_set_size(chips, lv_pct(100), 78);
    lv_obj_set_pos(chips, 0, 22);
    lv_obj_set_flex_flow(chips, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(chips, 6, 0);
    lv_obj_set_scroll_dir(chips, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(chips, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(strip, LV_OBJ_FLAG_HIDDEN);

    // Holds one page per tab (each page scrolls by itself).
    grid = plain(content);
    lv_obj_set_width(grid, lv_pct(100));
    lv_obj_set_flex_grow(grid, 1);
    lv_obj_clear_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
    // Swipes bubble up from tiles and pages and must STOP here (LVGL hands a gesture to the
    // first parent without GESTURE_BUBBLE; with it set, the screen got it and nothing happened).
    lv_obj_clear_flag(grid, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(grid, swipe_cb, LV_EVENT_GESTURE, nullptr);

    // Bottom bar: Undo, Redo, Rebuild, Open, Save, OK, Esc, Delete
    bar = lv_obj_create(scr);
    lv_obj_set_size(bar, SW_, 72);
    lv_obj_set_pos(bar, 0, SH_ - 72);
    style_box(bar, C_PANEL, 0);
    lv_obj_set_style_pad_all(bar, 6, 0);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

    // Number pad: right side in landscape, bottom sheet in portrait.
    const int pad_w = portrait() ? SW_ : 340;
    const int pad_h = portrait() ? 480 : SH_ - 56;
    pad = lv_obj_create(scr);
    lv_obj_set_size(pad, pad_w, pad_h);
    lv_obj_set_pos(pad, SW_ - pad_w, SH_ - pad_h);
    style_box(pad, C_PANEL, 16);
    lv_obj_set_style_border_color(pad, lv_color_hex(C_BLUE), 0);
    lv_obj_set_style_border_width(pad, 2, 0);
    lv_obj_set_style_pad_all(pad, 10, 0);
    lv_obj_clear_flag(pad, LV_OBJ_FLAG_SCROLLABLE);
    l = lv_label_create(pad);
    lv_label_set_text(l, LV_SYMBOL_KEYBOARD " Value");
    lv_obj_set_pos(l, 0, 0);
    pad_hint = lv_label_create(pad);
    lv_obj_set_style_text_font(pad_hint, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(pad_hint, lv_color_hex(C_GREEN), 0);
    lv_obj_set_pos(pad_hint, 0, 24);
    lv_obj_t *pclose = lv_btn_create(pad);
    lv_obj_set_size(pclose, 44, 32);
    style_box(pclose, C_TILE, 8);
    lv_obj_align(pclose, LV_ALIGN_TOP_RIGHT, 0, 0);
    l = lv_label_create(pclose);
    lv_label_set_text(l, LV_SYMBOL_DOWN);
    lv_obj_center(l);
    lv_obj_add_event_cb(pclose, [](lv_event_t *) { pad_dismiss(); }, LV_EVENT_CLICKED, nullptr);
    pad_disp = lv_label_create(pad);
    lv_obj_set_size(pad_disp, pad_w - 24, 46);
    lv_obj_set_pos(pad_disp, 0, 48);
    lv_obj_set_style_bg_color(pad_disp, lv_color_hex(C_DISP), 0);
    lv_obj_set_style_bg_opa(pad_disp, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(pad_disp, 10, 0);
    lv_obj_set_style_border_color(pad_disp, lv_color_hex(C_LINE), 0);
    lv_obj_set_style_border_width(pad_disp, 1, 0);
    lv_obj_set_style_pad_all(pad_disp, 8, 0);
    lv_obj_set_style_text_align(pad_disp, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_font(pad_disp, &lv_font_montserrat_28, 0);
    lv_obj_t *keys = lv_btnmatrix_create(pad);
    lv_btnmatrix_set_map(keys, PAD_MAP);
    lv_obj_set_size(keys, pad_w - 24, pad_h - 20 - 102);
    lv_obj_set_pos(keys, 0, 100);
    lv_obj_set_style_bg_opa(keys, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(keys, 0, 0);
    lv_obj_set_style_pad_all(keys, 0, 0);
    lv_obj_set_style_text_font(keys, &lv_font_montserrat_24, LV_PART_ITEMS);
    style_keys(keys);
    lv_obj_add_event_cb(keys, pad_key_cb, LV_EVENT_VALUE_CHANGED, nullptr);
    lv_obj_add_flag(pad, LV_OBJ_FLAG_HIDDEN);

    // Toast (errors from the PC)
    toast = lv_label_create(scr);
    lv_obj_set_width(toast, SW_ - 40 < 560 ? SW_ - 40 : 560);
    lv_label_set_long_mode(toast, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_bg_color(toast, lv_color_hex(C_ESC_BG), 0);
    lv_obj_set_style_bg_opa(toast, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(toast, lv_color_hex(C_RED), 0);
    lv_obj_set_style_border_width(toast, 1, 0);
    lv_obj_set_style_radius(toast, 10, 0);
    lv_obj_set_style_pad_all(toast, 10, 0);
    lv_obj_set_style_text_color(toast, lv_color_hex(C_ESC_TEXT), 0);
    lv_obj_align(toast, LV_ALIGN_BOTTOM_MID, 0, -82);
    lv_obj_add_flag(toast, LV_OBJ_FLAG_HIDDEN);

    // Boot screen: shown from power-on until everything is connected, downloaded and built.
    // Also used for "can't connect" messages (with a Wi-Fi setup button) and phone setup.
    overlay = lv_obj_create(scr);
    lv_obj_set_size(overlay, SW_, SH_);
    lv_obj_set_pos(overlay, 0, 0);
    style_box(overlay, C_BG, 0);
    lv_obj_set_style_border_width(overlay, 0, 0);
    lv_obj_clear_flag(overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(overlay, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(overlay, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(overlay, 14, 0);

    // Logo: the SW Pad keypad (3x3 coloured keys), like the app icon.
    static const uint32_t KEY_COLORS[9] = {0xe8473c, 0x3d8bfd, 0x20b2a5, 0x4cc46a, 0xe9ebef, 0xa970ff, 0xe0a030, 0x3d8bfd, 0xe8473c};
    lv_obj_t *logo = lv_obj_create(overlay);
    lv_obj_set_size(logo, 132, 132);
    style_box(logo, C_PANEL, 30);
    lv_obj_set_style_pad_all(logo, 14, 0);
    lv_obj_set_style_pad_row(logo, 8, 0);
    lv_obj_set_style_pad_column(logo, 8, 0);
    lv_obj_set_flex_flow(logo, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_clear_flag(logo, LV_OBJ_FLAG_SCROLLABLE);
    for (uint32_t c : KEY_COLORS) {
        lv_obj_t *k = lv_obj_create(logo);
        lv_obj_set_size(k, 29, 29);
        lv_obj_set_style_radius(k, 7, 0);
        lv_obj_set_style_border_width(k, 0, 0);
        lv_obj_set_style_bg_color(k, lv_color_hex(c), 0);
        lv_obj_clear_flag(k, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_t *title = lv_label_create(overlay);
    lv_label_set_text(title, "SW Pad");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
    lv_obj_t *sub = lv_label_create(overlay);
    lv_label_set_text(sub, "for SolidWorks");
    lv_obj_set_style_text_color(sub, lv_color_hex(C_MUTED), 0);
    overlay_bar = lv_bar_create(overlay);
    lv_obj_set_size(overlay_bar, SW_ - 80 < 420 ? SW_ - 80 : 420, 8);
    lv_bar_set_range(overlay_bar, 0, 100);
    lv_obj_set_style_bg_color(overlay_bar, lv_color_hex(C_LINE), LV_PART_MAIN);
    lv_obj_set_style_bg_color(overlay_bar, lv_color_hex(C_BLUE), LV_PART_INDICATOR);
    lv_obj_set_style_anim_time(overlay_bar, 300, 0);
    overlay_lbl = lv_label_create(overlay);
    lv_obj_set_width(overlay_lbl, SW_ - 60 < 640 ? SW_ - 60 : 640);
    lv_label_set_long_mode(overlay_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(overlay_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(overlay_lbl, lv_color_hex(C_MUTED), 0);
    lv_label_set_text(overlay_lbl, "Starting...");
    overlay_btn = lv_btn_create(overlay);
    lv_obj_set_size(overlay_btn, 220, 54);
    style_box(overlay_btn, C_BLUE, 14);
    l = lv_label_create(overlay_btn);
    lv_label_set_text(l, LV_SYMBOL_WIFI " Wi-Fi setup");
    lv_obj_center(l);
    lv_obj_add_event_cb(overlay_btn, [](lv_event_t *) { net_setup_begin(); }, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_flag(overlay_btn, LV_OBJ_FLAG_HIDDEN);

    setup_create();
}

// ── Per-frame updates ─────────────────────────────────────────────────────────
void ui_loop() {
    // The Panda can't measure its battery; the only sign of an empty battery: the board restarted because its
    // supply voltage dropped (brownout). Say so once after such a start.
    static bool dip_checked = false;
    if (!dip_checked) {
        dip_checked = true;
        if (esp_reset_reason() == ESP_RST_BROWNOUT)
            show_alert("Battery almost empty",
                       "The display restarted because its power dropped. On battery this means it is "
                       "nearly empty: plug in the charger (or set the switch on the back to DC 5V).");
    }

    // Connecting / setup screen until the PC answers.
    static NetPhase shown_phase = (NetPhase)-1;
    static String shown_text;
    NetPhase ph = net_phase();
    String txt = net_phase_text();

    // On-screen setup (Wi-Fi list / found PCs).
    if (ph == NetPhase::SetupWifi || ph == NetPhase::SetupPC) {
        bool fresh = net_scan_results(nets) | net_found_pcs(pcs);
        bool entering = lv_obj_has_flag(setup_box, LV_OBJ_FLAG_HIDDEN);
        if (ph != setup_shown || fresh || setup_dirty) {
            setup_shown = ph;
            setup_dirty = false;
            setup_render(ph);
        }
        if (txt != shown_text) lv_label_set_text(setup_msg, txt.c_str());
        if (entering) {
            lv_obj_add_flag(overlay, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(setup_box, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(setup_box);
        }
        shown_phase = ph;
        shown_text = txt;
        return;
    }
    if (!lv_obj_has_flag(setup_box, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(setup_box, LV_OBJ_FLAG_HIDDEN);
        dlg_close();
        setup_shown = NetPhase::Connecting;
        shown_phase = (NetPhase)-1; // redraw the connecting screen
    }

    // Boot screen: stays up from power-on until Wi-Fi + PC are connected, the first SolidWorks
    // state has arrived, the icons are downloaded (or 25 s passed) and every tab is built.
    static bool boot_done = false;
    static uint32_t ready_since = 0;
    static uint32_t last_boot_ui = 0;
    if (ph != shown_phase || txt != shown_text) {
        shown_phase = ph;
        shown_text = txt;
        if (ph == NetPhase::Ready) {
            if (!ui_acts_loaded) {
                ui_acts = net_actions(); // the screen's own copy (see acts())
                ui_acts_loaded = true;
            }
            if (!ready_since) ready_since = millis();
            lv_obj_add_flag(overlay_btn, LV_OBJ_FLAG_HIDDEN);
            if (boot_done) lv_obj_add_flag(overlay, LV_OBJ_FLAG_HIDDEN);
            render_all();
        } else {
            String msg = txt;
            if (ph == NetPhase::SetupPortal)
                msg = "Setup from your phone\n\n1. On your phone, join the Wi-Fi \"SW-Pad-Setup\"\n2. Open http://192.168.4.1\n"
                      "3. Pick your Wi-Fi, type its password, and paste the\n\"Copy Wi-Fi link\" from SW Pad's tray icon on the PC";
            lv_label_set_text(overlay_lbl, msg.c_str());
            lv_bar_set_value(overlay_bar, ph == NetPhase::Connecting && txt.indexOf("SW Pad") >= 0 ? 35 : 15, LV_ANIM_ON);
            lv_obj_clear_flag(overlay, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(overlay);
            // The Wi-Fi setup button only when something is actually wrong.
            ph == NetPhase::NeedsSetup ? lv_obj_clear_flag(overlay_btn, LV_OBJ_FLAG_HIDDEN) : lv_obj_add_flag(overlay_btn, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (ph != NetPhase::Ready) return;

    // Wireless update running: the boot screen shows its progress (and blocks touches).
    static int shown_ota = -1;
    int ota = net_ota_progress();
    if (ota != shown_ota && (ota < 0 || ota == 100 || ota - shown_ota >= 2 || shown_ota < 0)) {
        if (ota >= 0) {
            String t = ota >= 100 ? String("Update installed. Restarting...")
                                  : "Updating SW Pad over Wi-Fi... " + String(ota) + "%\nKeep the display powered on.";
            lv_label_set_text(overlay_lbl, t.c_str());
            lv_bar_set_value(overlay_bar, ota, LV_ANIM_OFF);
            lv_obj_add_flag(overlay_btn, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_opa(overlay, LV_OPA_COVER, 0);
            lv_obj_clear_flag(overlay, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(overlay);
        } else if (boot_done) {
            lv_obj_add_flag(overlay, LV_OBJ_FLAG_HIDDEN); // update failed: back to the pad
        }
        shown_ota = ota;
    }
    if (ota >= 0) return;

    if (!boot_done && millis() - last_boot_ui > 200) {
        last_boot_ui = millis();
        int total = net_icons_total(), loaded = net_icons_loaded();
        bool icons_ready = net_icons_finished() || millis() - ready_since > 25000;
        if (!st.online || last_mode.isEmpty()) {
            lv_label_set_text(overlay_lbl, "Connected. Reading SolidWorks...");
            lv_bar_set_value(overlay_bar, 50, LV_ANIM_ON);
        } else if (!icons_ready) {
            String t = "Loading icons " + String(loaded) + " / " + String(total) + "...";
            lv_label_set_text(overlay_lbl, t.c_str());
            lv_bar_set_value(overlay_bar, 55 + (total ? 40 * loaded / total : 0), LV_ANIM_ON);
        } else {
            // Everything is here: build every tab now (behind the boot screen), then open.
            lv_label_set_text(overlay_lbl, "Getting the pad ready...");
            lv_bar_set_value(overlay_bar, 100, LV_ANIM_ON);
            for (auto &tab : tab_names()) build_page(tab);
            fill_pending_icons();
            render_now();
            boot_done = true;
            // Fade the boot screen out, then hide it (a transparent screen would still eat touches).
            lv_anim_t an;
            lv_anim_init(&an);
            lv_anim_set_var(&an, overlay);
            lv_anim_set_values(&an, LV_OPA_COVER, LV_OPA_TRANSP);
            lv_anim_set_time(&an, 300);
            lv_anim_set_delay(&an, 150);
            lv_anim_set_exec_cb(&an, [](void *o, int32_t v) { lv_obj_set_style_opa((lv_obj_t *)o, (lv_opa_t)v, 0); });
            lv_anim_set_ready_cb(&an, [](lv_anim_t *a) {
                lv_obj_add_flag((lv_obj_t *)a->var, LV_OBJ_FLAG_HIDDEN);
                lv_obj_set_style_opa((lv_obj_t *)a->var, LV_OPA_COVER, 0); // ready if it's needed again
            });
            lv_anim_start(&an);
            Serial.printf("[boot] ready in %lu ms (%d/%d icons), internal RAM left %u KB\n", (unsigned long)millis(), loaded, total, (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
        }
    }

    // Most-used tools first: take a new order from the PC only after 30 s without a touch,
    // so tiles never move under your finger. Every tile is rebuilt (they hold list indexes).
    static std::vector<PadAction> waiting_order;
    static bool order_waiting = false;
    if (net_take_new_order(waiting_order)) order_waiting = true;
    if (order_waiting && millis() - board_last_touch_ms() > 30000 && !pad_is_open() && !settings && !dlg) {
        order_waiting = false;
        ui_acts = waiting_order;
        for (auto it = pages.begin(); it != pages.end();) {
            forget_pending_in(it->second);
            lv_obj_del(it->second);
            it = pages.erase(it);
        }
        tile_of.clear();
        forget_pending_in(bar);
        lv_obj_clean(bar);
        forget_pending_in(chips);
        lv_obj_clean(chips);
        render_all();
    }

    // New state from the PC
    PadState s;
    if (net_state_changed(s)) {
        bool mode_changed = s.mode != last_mode;
        bool sel_changed = s.sel != st.sel || s.rels != st.rels;
        st = s;
        // Only repaint what changed (each repaint costs screen bandwidth).
        static String shown_status;
        static uint32_t shown_dot = 0;
        static int shown_multi = -1;
        String t;
        uint32_t dot_color;
        if (!s.online) {
            t = "PC not reachable - is SW Pad running?";
            dot_color = C_RED;
        } else {
            String d = s.doc;
            int dotpos = d.lastIndexOf('.');
            if (dotpos > 0) d = d.substring(0, dotpos);
            t = mode_name(s.mode) + (d.length() ? " - " + d : "");
            dot_color = (s.mode == "off" || s.mode == "busy") ? C_RED : C_GREEN;
        }
        if (t != shown_status) {
            shown_status = t;
            lv_label_set_text(lbl_status, t.c_str());
        }
        if (dot_color != shown_dot) {
            shown_dot = dot_color;
            lv_obj_set_style_bg_color(dot, lv_color_hex(dot_color), 0);
        }
        int multi_key = s.multi ? 1000 + s.multiCount : 0;
        if (multi_key != shown_multi) {
            shown_multi = multi_key;
            apply_multi();
        }
        pad_follow(s.inputId, s.modify);
        if (mode_changed) {
            if (last_mode == "sketch") open_family = "";
            last_mode = s.mode;
            String tab = mode_tab(s.mode);
            if (tab.length()) current_tab = tab;
            render_all();
        }
        auto_relations();
        if (sel_changed && open_family == "relation") render_all(); // update "N selected"
    }

    // Answers to button presses
    PadResult r;
    while (net_take_result(r)) {
        if (!r.ok && r.error[0]) show_toast(r.error);
    }
    if (toast_until && millis() > toast_until) {
        toast_until = 0;
        lv_obj_add_flag(toast, LV_OBJ_FLAG_HIDDEN);
    }

    // Icons arriving: drop them into their tiles (no redraw of the whole screen).
    uint32_t iv = net_icons_version();
    if (iv != last_icons) {
        last_icons = iv;
        static bool logo_set = false;
        if (!logo_set) {
            if (auto *lg = net_icon("__logo")) { lv_img_set_src(img_logo, lg); logo_set = true; }
        }
        fill_pending_icons();
    }

    if (need_render) {
        need_render = false;
        render_now();
    }
}
