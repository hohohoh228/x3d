#include "render/overlay.h"

#if defined(__linux__)

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/extensions/shape.h>
#include <X11/keysym.h>
#include <cairo/cairo.h>
#include <cairo/cairo-xlib.h>
#include <poll.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <ctime>
#include <cstring>
#include <unistd.h>
#include <dirent.h>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "config.h"

namespace render {

namespace {

// ---------------------------------------------------------------------------
// Palette (same red/black terminal style as the x3d desktop client)
// ---------------------------------------------------------------------------
struct Rgb {
    double r, g, b;
};

Rgb rgb(int r, int g, int b) {
    return Rgb{r / 255.0, g / 255.0, b / 255.0};
}

Rgb kRed = rgb(255, 26, 26); // #FF1A1A neon accent (accent picker updates it)
Rgb kRedBright = rgb(255, 64, 64);
const Rgb kRedLine = rgb(58, 10, 10); // #3A0A0A dim frame
const Rgb kWhite = rgb(232, 222, 222);
const Rgb kDim = rgb(176, 74, 74);
const Rgb kBlack = rgb(10, 10, 10);     // #0A0A0A
const Rgb kTitleText = rgb(179, 58, 58);
const Rgb kRedShadow = rgb(120, 18, 18);
const Rgb kSubLine = rgb(140, 50, 50);
const Rgb kStatusBg = rgb(16, 5, 5);
const Rgb kGroupText = rgb(170, 52, 52);
const Rgb kRowOff = rgb(120, 52, 52);
const Rgb kLabelOff = rgb(150, 110, 110);
const Rgb kSeparator = rgb(28, 8, 8);
const Rgb kFooter = rgb(160, 66, 66);
const Rgb kRowHover = rgb(34, 8, 8);
const Rgb kTeammate = rgb(205, 120, 120);

// Strict red palette used by ACCENT COLOR / WM COLOR.
Rgb accent_color() {
    const cfg::PaletteColor c = cfg::accent_color();
    return rgb(c.r, c.g, c.b);
}

Rgb watermark_accent() {
    const cfg::PaletteColor c = cfg::watermark_color();
    return rgb(c.r, c.g, c.b);
}

void refresh_accent() {
    const Rgb accent = accent_color();
    kRed = accent;
    kRedBright = Rgb{std::min(1.0, accent.r * 1.10 + 0.08),
                     std::min(1.0, accent.g * 1.15 + 0.10),
                     std::min(1.0, accent.b * 1.15 + 0.10)};
}

// FONT SIZE scales glyphs without touching the layout.
double g_text_scale = 1.0;
// Slow breathing of the neon halo on active elements.
double g_pulse = 1.0;

double glow_factor() {
    return cfg::glow_factor() * g_pulse;
}

void set_color(cairo_t* cr, const Rgb& c, double alpha = 1.0) {
    cairo_set_source_rgba(cr, c.r, c.g, c.b, alpha);
}

void set_mono(cairo_t* cr, double px, bool bold) {
    cairo_select_font_face(cr, "DejaVu Sans Mono", CAIRO_FONT_SLANT_NORMAL,
                           bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, px * g_text_scale);
}

void set_brand_font(cairo_t* cr, double px) {
    cairo_select_font_face(cr, "DejaVu Sans", CAIRO_FONT_SLANT_ITALIC,
                           CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, px * g_text_scale);
}

double text_width(cairo_t* cr, const std::string& text) {
    cairo_text_extents_t ext{};
    cairo_text_extents(cr, text.c_str(), &ext);
    return ext.x_advance;
}

void draw_text_at(cairo_t* cr, double x, double baseline, const std::string& text) {
    // Snap to whole pixels so glyphs land on the pixel grid and stay crisp.
    cairo_move_to(cr, std::round(x), std::round(baseline));
    cairo_show_text(cr, text.c_str());
}

void draw_text_mid(cairo_t* cr, double x, double center_y, const std::string& text,
                   double px, bool bold, const Rgb& color, double alpha = 1.0) {
    set_mono(cr, px, bold);
    cairo_font_extents_t fe{};
    cairo_font_extents(cr, &fe);
    const double baseline = center_y + (fe.ascent - fe.descent) * 0.5;
    set_color(cr, color, alpha);
    draw_text_at(cr, x, baseline, text);
}

void draw_text_clipped(cairo_t* cr, double x, double center_y, const std::string& text,
                       double px, bool bold, const Rgb& color, double max_w,
                       double alpha = 1.0) {
    set_mono(cr, px, bold);
    std::string shown = text;
    if (max_w > 4.0 && text_width(cr, shown) > max_w) {
        while (shown.size() > 2 && text_width(cr, shown + "..") > max_w) {
            shown.pop_back();
        }
        shown += "..";
    }
    cairo_font_extents_t fe{};
    cairo_font_extents(cr, &fe);
    const double base = center_y + (fe.ascent - fe.descent) * 0.5;
    set_color(cr, color, alpha);
    draw_text_at(cr, x, base, shown);
}

void draw_text_shadow(cairo_t* cr, double x, double baseline, const std::string& text,
                      double px, bool bold, const Rgb& color, double alpha = 1.0) {
    set_mono(cr, px, bold);
    set_color(cr, rgb(0, 0, 0), 0.82);
    draw_text_at(cr, x + 1.0, baseline + 1.0, text);
    set_color(cr, color, alpha);
    draw_text_at(cr, x, baseline, text);
}


struct Rect {
    double x = 0;
    double y = 0;
    double w = 0;
    double h = 0;

    bool contains(double px, double py) const {
        return px >= x && py >= y && px < x + w && py < y + h;
    }
};

struct MenuLayout {
    double w = 1120;
    double h = 640;
    double ui = 1.0;
    double header_h = 44;
    double rail_w = 172;
    double right_w = 210;
    double footer_h = 32;
    double footer_y = 0;
    double min_w = 660;
    double min_h = 460;
    double max_scroll = 0;
    double content_bottom = 0;
    int tab = 0;

    Rect topbar;
    Rect close;
    Rect panic;
    Rect rail;
    Rect main;
    Rect right_panel;
    Rect footer;
    Rect search;
    Rect section_header;
    Rect content_view;

    std::vector<Rect> tabs;
    std::vector<int> filtered_cards;

    struct CardLayout {
        Rect rect;          // x local window; y relative to content top
        int card_index = -1; // index into cfg::ui_cards()
        int filtered_index = -1;
        bool expanded = false;
        bool enabled = false;
        bool locked = false;
        double height = 0;
    };
    std::vector<CardLayout> cards;
    std::vector<Rect> profile_rows;
    double active_modules_y = 0;
    double profiles_y = 0;
};

std::string lower_copy(const std::string& text) {
    std::string out = text;
    for (char& ch : out) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return out;
}

bool item_matches_search(const cfg::MenuItem& item, const std::string& needle) {
    if (needle.empty()) return true;
    if (item.label && lower_copy(item.label).find(needle) != std::string::npos) return true;
    const std::string option = lower_copy(cfg::item_option_text(item));
    return !option.empty() && option.find(needle) != std::string::npos;
}

bool card_matches_search(const cfg::UiCard& card, const std::string& needle) {
    if (needle.empty()) return true;
    if (card.title && lower_copy(card.title).find(needle) != std::string::npos) return true;
    if (card.desc && lower_copy(card.desc).find(needle) != std::string::npos) return true;
    if (card.id && lower_copy(card.id).find(needle) != std::string::npos) return true;
    for (const cfg::MenuItem& item : card.options) {
        if (item_matches_search(item, needle)) return true;
    }
    return false;
}

MenuLayout compute_layout(double res_ui, double avail_w = 0.0, double avail_h = 0.0,
                          const std::string* search = nullptr) {
    MenuLayout layout;
    const double ui = res_ui * cfg::menu_scale();
    layout.ui = ui;
    layout.header_h = 44.0 * ui;
    layout.rail_w = 172.0 * ui;
    layout.right_w = 210.0 * ui;
    layout.footer_h = 32.0 * ui;
    layout.tab = cfg::current_tab();

    const double min_w = std::max(660.0 * res_ui, 660.0 * ui);
    const double min_h = std::max(460.0 * res_ui, 460.0 * ui);
    layout.min_w = min_w;
    layout.min_h = min_h;

    double w = cfg::menu_w.load() > 0 ? static_cast<double>(cfg::menu_w.load()) : 1120.0 * ui;
    double h = cfg::menu_h.load() > 0 ? static_cast<double>(cfg::menu_h.load()) : 640.0 * ui;
    if (avail_w > 0.0) w = std::min(w, std::max(min_w, avail_w));
    if (avail_h > 0.0) h = std::min(h, std::max(min_h, avail_h));
    w = std::max(w, min_w);
    h = std::max(h, min_h);
    layout.w = w;
    layout.h = h;

    layout.topbar = Rect{0, 0, w, layout.header_h};
    layout.close = Rect{w - 34.0 * ui, 0, 34.0 * ui, layout.header_h};
    layout.panic = Rect{w - 34.0 * ui - 64.0 * ui, 9.0 * ui, 58.0 * ui, layout.header_h - 18.0 * ui};
    layout.footer_y = h - layout.footer_h;
    layout.footer = Rect{0, layout.footer_y, w, layout.footer_h};
    const double body_h = layout.footer_y - layout.header_h;
    layout.rail = Rect{0, layout.header_h, layout.rail_w, body_h};
    layout.main = Rect{layout.rail_w, layout.header_h, std::max(100.0, w - layout.rail_w - layout.right_w), body_h};
    layout.right_panel = Rect{w - layout.right_w, layout.header_h, layout.right_w, body_h};

    const double tab_x = 10.0 * ui, tab_w = layout.rail_w - 20.0 * ui;
    const double tab_h = 38.0 * ui, tab_gap = 5.0 * ui;
    double tab_y = layout.header_h + 34.0 * ui;
    for (int i = 0; i < cfg::kUiTabCount; ++i) {
        layout.tabs.push_back(Rect{tab_x, tab_y, tab_w, tab_h});
        tab_y += tab_h + tab_gap;
    }

    const double pad = 12.0 * ui;
    layout.search = Rect{layout.main.x + pad, layout.header_h + 8.0 * ui,
                         layout.main.w - pad * 2.0, 30.0 * ui};
    layout.section_header = Rect{layout.main.x + pad, layout.search.y + layout.search.h + 6.0 * ui,
                                 layout.main.w - pad * 2.0, 26.0 * ui};
    const double content_y = layout.section_header.y + layout.section_header.h + 6.0 * ui;
    layout.content_view = Rect{layout.main.x + pad, content_y, layout.main.w - pad * 2.0,
                               std::max(40.0 * ui, layout.footer_y - content_y - 8.0 * ui)};

    // Filter cards for the active tab.
    const std::string needle = search != nullptr ? lower_copy(*search) : std::string();
    const std::vector<cfg::UiCard> all_cards = cfg::ui_cards();
    for (std::size_t i = 0; i < all_cards.size(); ++i) {
        const cfg::UiCard& card = all_cards[i];
        if (card.tab != layout.tab) continue;
        if (!card_matches_search(card, needle)) continue;
        layout.filtered_cards.push_back(static_cast<int>(i));
    }

    const double gap = 10.0 * ui;
    const double card_w = std::max(120.0 * ui,
                                   (layout.content_view.w - gap) * 0.5);
    double col_y[2] = {0.0, 0.0};
    const double collapsed_h = 98.0 * ui;
    for (std::size_t fi = 0; fi < layout.filtered_cards.size(); ++fi) {
        const int ci = layout.filtered_cards[fi];
        if (ci < 0 || ci >= static_cast<int>(all_cards.size())) continue;
        const cfg::UiCard& card = all_cards[static_cast<std::size_t>(ci)];
        const bool locked = card.locked_reason != nullptr && *card.locked_reason != '\0';
        const bool enabled = card.toggle != nullptr && card.toggle->load();
        const bool expanded = !locked && !card.options.empty() &&
                              ci < cfg::kMaxUiCards && cfg::ui_card_open[ci].load();
        double ch = collapsed_h;
        if (expanded) {
            ch = 100.0 * ui + static_cast<double>(card.options.size()) * 24.0 * ui + 6.0 * ui;
        }
        const int col = static_cast<int>(fi % 2);
        MenuLayout::CardLayout cl;
        cl.card_index = ci;
        cl.filtered_index = static_cast<int>(fi);
        cl.expanded = expanded;
        cl.enabled = enabled;
        cl.locked = locked;
        cl.height = ch;
        cl.rect = Rect{layout.content_view.x + col * (card_w + gap), col_y[col], card_w, ch};
        layout.cards.push_back(cl);
        col_y[col] += ch + gap;
        layout.content_bottom = std::max(layout.content_bottom, col_y[col] - gap);
    }
    layout.max_scroll = std::max(0.0, layout.content_bottom - layout.content_view.h + 4.0 * ui);

    // Right panel vertical sections (also used for click hit-testing).
    layout.active_modules_y = layout.header_h + 92.0 * ui;
    layout.profiles_y = layout.active_modules_y + 152.0 * ui;
    double py = layout.profiles_y + 20.0 * ui;
    for (int i = 0; i < 5; ++i) {
        layout.profile_rows.push_back(Rect{w - layout.right_w + 12.0 * ui, py,
                                           layout.right_w - 24.0 * ui, 24.0 * ui});
        py += 27.0 * ui;
    }
    return layout;
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------
constexpr double kPi = 3.14159265358979323846;

// Soft neon halo around a rectangle (several widening strokes).
void stroke_glow(cairo_t* cr, double x, double y, double w, double h, const Rgb& color,
                 double strength) {
    strength *= glow_factor();
    if (strength <= 0.01) return;
    for (int i = 3; i >= 1; --i) {
        cairo_set_line_width(cr, i * 2.0);
        set_color(cr, color, 0.065 * strength);
        cairo_rectangle(cr, x, y, w, h);
        cairo_stroke(cr);
    }
}

// Neon text halo: the glyph is stamped around itself at low alpha.
void text_glow(cairo_t* cr, double x, double baseline, const std::string& text,
               const Rgb& color, double strength) {
    strength *= glow_factor();
    if (strength <= 0.01) return;
    for (int i = 2; i >= 1; --i) {
        set_color(cr, color, 0.12 * strength);
        draw_text_at(cr, x - i, baseline, text);
        draw_text_at(cr, x + i, baseline, text);
        draw_text_at(cr, x, baseline - i, text);
        draw_text_at(cr, x, baseline + i, text);
    }
}

// Per-element hover/click animation state.
struct MenuAnim {
    std::vector<double> row_glow;
    std::vector<double> row_flash;
    std::vector<double> tab_glow;

    double row(int index) const {
        return index >= 0 && index < static_cast<int>(row_glow.size())
                   ? row_glow[static_cast<std::size_t>(index)]
                   : 0.0;
    }
    double flash(int index) const {
        return index >= 0 && index < static_cast<int>(row_flash.size())
                   ? row_flash[static_cast<std::size_t>(index)]
                   : 0.0;
    }
    double tab(int index) const {
        return index >= 0 && index < static_cast<int>(tab_glow.size())
                   ? tab_glow[static_cast<std::size_t>(index)]
                   : 0.0;
    }
};

// Rectangle path with an optional corner radius.
void rounded_rect(cairo_t* cr, double x, double y, double w, double h, double radius) {
    const double r = std::min(radius, std::min(w, h) * 0.5);
    if (r <= 0.5) {
        cairo_rectangle(cr, x, y, w, h);
        return;
    }
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -kPi * 0.5, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, kPi * 0.5);
    cairo_arc(cr, x + r, y + h - r, r, kPi * 0.5, kPi);
    cairo_arc(cr, x + r, y + r, r, kPi, kPi * 1.5);
    cairo_close_path(cr);
}

double seconds_now() {
    return std::chrono::duration<double>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

Rgb esp_palette(int index) {
    switch (((index % 6) + 6) % 6) {
        case 1: return rgb(255, 107, 107);
        case 2: return rgb(255, 176, 0);
        case 3: return rgb(232, 232, 232);
        case 4: return rgb(77, 195, 255);
        case 5: return rgb(255, 209, 102);
        default: return rgb(255, 26, 26);
    }
}

double pct01(int v) { return std::clamp(static_cast<double>(v), 0.0, 100.0) / 100.0; }

struct LinuxOverlay {
    Display* dpy = nullptr;
    Window win = 0;
    Window root = 0;
    Visual* visual = nullptr;
    int screen = 0;
    int depth = 32;
    Colormap colormap = 0;
    GC gc = nullptr;
    Cursor cursor = 0;
    Pixmap pixmap = 0;
    cairo_surface_t* surface = nullptr;
    cairo_t* cr = nullptr;
    int width = 0;
    int height = 0;
    double ui = 1.0;
    MenuLayout layout;
    double menu_x = 0;
    double menu_y = 0;
    bool menu_open = true;
    std::string search_query;
    bool editing_search = false;
    int hover_search = 0;
    int hover_tab = -1;
    int hover_card = -1;
    int hover_toggle_card = -1;
    int hover_plus_card = -1;
    int hover_profile = -1;
    int kb_card = 0;
    int hover_row = -1;
    bool hover_close = false;
    bool hover_panic = false;
    double panic_armed_until = 0.0;
    double reset_armed_until = 0.0;
    double settings_scroll = 0.0;
    bool dragging = false;
    double drag_dx = 0;
    double drag_dy = 0;
    int resize_zone = 0;
    double resize_w0 = 0.0;
    double resize_h0 = 0.0;
    double resize_x0 = 0.0;
    double resize_y0 = 0.0;
    double drag_start_x = 0.0;
    double drag_start_y = 0.0;
    int slider_card = -1;
    int slider_option = -1;
    cfg::MenuItem slider_spec{};
    double slider_track_x = 0.0;
    double slider_track_w = 1.0;
    bool menu_pos_user_set = false;
    int scale_index = 1;
    int font_px = 13;
    bool editing_text = false;
    std::string edit_text;
    int editing_row = -1;
    int editing_tab = -1;
    unsigned long long blur_sig = 0;
    MenuAnim anim;
    double anim_last = 0.0;
    int cursor_zone = -1;
    int hover_zone = 0;
    Cursor cur_default = 0;
    Cursor cur_h = 0;
    Cursor cur_v = 0;
    Cursor cur_diag1 = 0;
    Cursor cur_diag2 = 0;
    KeyCode key_insert = 0;
    KeyCode key_escape = 0;
    KeyCode key_end = 0;
    KeyCode key_up = 0;
    KeyCode key_down = 0;
    KeyCode key_left = 0;
    KeyCode key_right = 0;
    KeyCode key_return = 0;
    KeyCode key_w = 0;
    KeyCode key_a = 0;
    KeyCode key_s = 0;
    KeyCode key_d = 0;
    KeyCode key_space = 0;
    KeyCode key_shift_l = 0;
    KeyCode key_shift_r = 0;
    KeyCode key_ctrl_l = 0;
    KeyCode key_ctrl_r = 0;
    unsigned key_mask = 0;
    bool prev_insert = false;
    bool prev_escape = false;
    bool prev_end = false;
    bool prev_up = false;
    bool prev_down = false;
    bool prev_left = false;
    bool prev_right = false;
    bool prev_return = false;
    Window game_win = 0;
    bool embedded = false;
    XErrorHandler prev_error_handler = nullptr;
    std::vector<XRectangle> shape_rects;
    bool pointer_grabbed = false;
    bool keyboard_grabbed = false;
    double grab_retry_at = 0.0;
    double open_anim_until = 0.0;
    double tab_switch_at = -10.0;
    int title_tab = 0;
    int active_profile = -1;
    double mouse_x = 0.0;
    double mouse_y = 0.0;
    double hover_card_since = 0.0;
};

const Rgb kUiBg = rgb(7, 4, 10);
const Rgb kUiPanel = rgb(18, 8, 9);
const Rgb kUiBorder = rgb(58, 15, 18);
const Rgb kUiDeep = rgb(140, 21, 32);
const Rgb kUiText = rgb(255, 217, 219);
const Rgb kUiHint = rgb(176, 140, 144);
const Rgb kUiHintDecor = rgb(122, 74, 78);
const Rgb kUiAmber = rgb(255, 181, 71);
const Rgb kUiWash = rgb(26, 10, 12);

Rect card_toggle_rect(const MenuLayout& layout, const MenuLayout::CardLayout& c) {
    const double w = 56.0 * layout.ui, h = 22.0 * layout.ui;
    return Rect{c.rect.x + c.rect.w - 10.0 * layout.ui - w, c.rect.y + 8.0 * layout.ui, w, h};
}

Rect card_plus_rect(const MenuLayout& layout, const MenuLayout::CardLayout& c) {
    const double s = 22.0 * layout.ui;
    return Rect{c.rect.x + c.rect.w - 10.0 * layout.ui - s,
                c.rect.y + c.rect.h - 10.0 * layout.ui - s, s, s};
}

Rect card_option_rect(const MenuLayout& layout, const MenuLayout::CardLayout& c, int opt_index) {
    const double y0 = c.rect.y + 100.0 * layout.ui;
    return Rect{c.rect.x + 10.0 * layout.ui, y0 + static_cast<double>(opt_index) * 24.0 * layout.ui,
                c.rect.w - 20.0 * layout.ui, 24.0 * layout.ui};
}

void draw_switch_button(cairo_t* cr, const Rect& r, bool on, bool hovered, bool locked,
                        double ui) {
    rounded_rect(cr, r.x, r.y, r.w, r.h, 2.0 * ui);
    if (locked) set_color(cr, rgb(10, 6, 8), 0.95);
    else if (on) set_color(cr, rgb(44, 12, 16), 0.95);
    else set_color(cr, hovered ? kUiWash : kUiPanel, 0.95);
    cairo_fill(cr);
    rounded_rect(cr, r.x, r.y, r.w, r.h, 2.0 * ui);
    const Rgb border = locked ? kUiBorder : (on || hovered ? kRed : kUiDeep);
    set_color(cr, border, 0.95);
    cairo_set_line_width(cr, on ? 1.4 * ui : 1.0 * ui);
    cairo_stroke(cr);
    if (on) stroke_glow(cr, r.x, r.y, r.w, r.h, kRed, 0.55);
    const std::string label = on ? "[ ON ]" : "[OFF]";
    set_mono(cr, std::min(10.0 * ui, r.h * 0.48), true);
    cairo_font_extents_t fe{};
    cairo_font_extents(cr, &fe);
    const double tw = text_width(cr, label);
    set_color(cr, locked ? kUiHint : (on ? kRed : kUiHint));
    draw_text_at(cr, r.x + (r.w - tw) * 0.5,
                 r.y + r.h * 0.5 + (fe.ascent - fe.descent) * 0.5, label);
}

void draw_block_bar(cairo_t* cr, double x, double y, double ui, int filled, int total_blocks) {
    const int blocks = 8;
    const double bw = 7.0 * ui, bh = 11.0 * ui, gap = 2.0 * ui;
    for (int i = 0; i < blocks; ++i) {
        const Rect r{x + i * (bw + gap), y, bw, bh};
        if (i < filled) {
            cairo_rectangle(cr, r.x, r.y, r.w, r.h);
            set_color(cr, kRed, 0.98);
            cairo_fill(cr);
        } else {
            cairo_rectangle(cr, r.x, r.y, r.w, r.h);
            set_color(cr, rgb(40, 18, 22), 0.95);
            cairo_fill_preserve(cr);
            set_color(cr, kUiDeep, 0.55);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
        }
    }
    (void)total_blocks;
}

void draw_ui_card(cairo_t* cr, const LinuxOverlay& o, const MenuLayout::CardLayout& cl,
                  const cfg::UiCard& card, double now) {
    (void)now;
    const MenuLayout& layout = o.layout;
    const double ui = layout.ui;
    const Rect crt = cl.rect;
    const double sy = layout.content_view.y + crt.y - o.settings_scroll;
    const Rect r{crt.x, sy, crt.w, crt.h};
    const bool hovered = o.hover_card == cl.filtered_index;
    const bool expanded = cl.expanded;
    const bool locked = cl.locked;
    const bool enabled = cl.enabled;

    rounded_rect(cr, r.x, r.y, r.w, r.h, 2.0 * ui);
    set_color(cr, locked ? rgb(12, 6, 8) : (hovered ? rgb(26, 10, 12) : kUiPanel), 0.97);
    cairo_fill_preserve(cr);
    if (locked) {
        double dash[2] = {4.0 * ui, 3.0 * ui};
        cairo_set_dash(cr, dash, 2, 0);
        set_color(cr, kUiBorder, 0.95);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke_preserve(cr);
        cairo_set_dash(cr, nullptr, 0, 0);
    } else {
        const Rgb border = expanded ? kRed : (hovered ? kRed : (enabled ? kUiDeep : kUiBorder));
        set_color(cr, border, 0.95);
        cairo_set_line_width(cr, expanded ? 1.4 * ui : 1.0);
        cairo_stroke_preserve(cr);
    }
    cairo_new_path(cr);
    if (enabled && !locked) {
        cairo_rectangle(cr, r.x, r.y + 4.0 * ui, 2.0 * ui, r.h - 8.0 * ui);
        set_color(cr, kRed, expanded ? 1.0 : 0.95);
        cairo_fill(cr);
        if (expanded) stroke_glow(cr, r.x, r.y, r.w, r.h, kRed, 0.35);
    }

    // Header: title + locked badge + toggle.
    const Rect toggle = card_toggle_rect(layout, cl);
    double right_limit = toggle.x - 6.0 * ui;
    if (locked) {
        const double bw = 62.0 * ui;
        const Rect badge{toggle.x - 6.0 * ui - bw, r.y + 10.0 * ui, bw, 18.0 * ui};
        rounded_rect(cr, badge.x, badge.y, badge.w, badge.h, 2.0 * ui);
        set_color(cr, rgb(40, 26, 10), 0.92);
        cairo_fill_preserve(cr);
        set_color(cr, kUiAmber, 0.95);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
        draw_text_mid(cr, badge.x + 5.0 * ui, badge.y + badge.h * 0.5, "[LOCKED]",
                      std::min(9.5 * ui, badge.h * 0.55), true, kUiAmber);
        right_limit = badge.x - 4.0 * ui;
    }
    const double title_x = r.x + 10.0 * ui;
    const double title_max = std::max(10.0 * ui, right_limit - title_x);
    const Rgb title_col = locked ? kUiHint : (enabled ? kRed : kUiText);
    draw_text_clipped(cr, title_x, r.y + 19.0 * ui, card.title ? card.title : "", 13.0 * ui,
                      true, title_col, title_max);
    draw_switch_button(cr, toggle, enabled, o.hover_toggle_card == cl.filtered_index, locked, ui);

    // Description / reason / metadata.
    const double inner_w = r.w - 20.0 * ui;
    if (locked) {
        draw_text_clipped(cr, title_x, r.y + 38.0 * ui, card.desc ? card.desc : "", 10.0 * ui,
                          false, kUiHint, inner_w);
        std::string reason = card.locked_reason ? card.locked_reason : "unavailable";
        draw_text_clipped(cr, title_x, r.y + 55.0 * ui, "[!] " + reason, 9.5 * ui, false,
                          kUiAmber, inner_w);
    } else {
        draw_text_clipped(cr, title_x, r.y + 38.0 * ui, card.desc ? card.desc : "", 10.0 * ui,
                          false, kUiHint, inner_w);
    }

    const Rgb meta_hint = enabled && !locked ? kUiHint : (locked ? rgb(120, 78, 82) : kUiHint);
    const Rgb meta_val = enabled && !locked ? kUiText : (locked ? rgb(130, 88, 92) : kUiText);
    const double meta_y = locked ? r.y + 76.0 * ui : r.y + 72.0 * ui;
    set_mono(cr, 9.5 * ui, false);
    set_color(cr, meta_hint, 0.95);
    draw_text_at(cr, title_x, meta_y + 3.0 * ui, "COST");
    const double w_cost_label = text_width(cr, "COST");
    set_mono(cr, 10.5 * ui, true);
    set_color(cr, meta_val, 0.95);
    const std::string cost_s = std::to_string(card.cost) + " PT";
    draw_text_at(cr, title_x + w_cost_label + 4.0 * ui, meta_y + 3.0 * ui, cost_s);
    const double w_cost = w_cost_label + 4.0 * ui + text_width(cr, cost_s);
    set_mono(cr, 9.5 * ui, false);
    set_color(cr, meta_hint, 0.95);
    draw_text_at(cr, title_x + w_cost + 10.0 * ui, meta_y + 3.0 * ui, "OVERHEAD");
    const double w_over_label = text_width(cr, "OVERHEAD");
    set_mono(cr, 10.5 * ui, true);
    set_color(cr, meta_val, 0.95);
    draw_text_at(cr, title_x + w_cost + 10.0 * ui + w_over_label + 4.0 * ui, meta_y + 3.0 * ui,
                 card.overhead ? card.overhead : "0.1ms");

    // Plus / minus expand control.
    if (!locked && !card.options.empty()) {
        const Rect plus = card_plus_rect(layout, cl);
        const bool plus_hover = o.hover_plus_card == cl.filtered_index;
        rounded_rect(cr, plus.x, plus.y, plus.w, plus.h, 2.0 * ui);
        set_color(cr, expanded ? rgb(44, 12, 16) : (plus_hover ? kUiWash : kUiPanel), 0.95);
        cairo_fill_preserve(cr);
        set_color(cr, expanded || plus_hover ? kRed : kUiDeep, 0.95);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
        const std::string glyph = expanded ? "−" : "+";
        set_mono(cr, 14.0 * ui, true);
        cairo_font_extents_t fe{};
        cairo_font_extents(cr, &fe);
        const double gw = text_width(cr, glyph);
        set_color(cr, expanded ? kRed : (plus_hover ? kRed : kUiText), 0.95);
        draw_text_at(cr, plus.x + (plus.w - gw) * 0.5,
                     plus.y + plus.h * 0.5 + (fe.ascent - fe.descent) * 0.5 - 1.0 * ui, glyph);
    }

    if (!expanded) return;

    // Options block.
    const double sep_y = r.y + 94.0 * ui;
    set_color(cr, kUiBorder, 0.9);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, r.x + 10.0 * ui, sep_y + 0.5);
    cairo_line_to(cr, r.x + r.w - 10.0 * ui, sep_y + 0.5);
    cairo_stroke(cr);

    const bool dimmed = !enabled;
    const Rgb opt_text = dimmed ? rgb(118, 74, 78) : kUiText;
    const Rgb opt_hint = dimmed ? rgb(100, 62, 66) : kUiHint;
    const Rgb opt_accent = dimmed ? rgb(112, 46, 50) : kRed;
    for (std::size_t oi = 0; oi < card.options.size(); ++oi) {
        const cfg::MenuItem& opt = card.options[oi];
        const Rect rr = card_option_rect(layout, cl, static_cast<int>(oi));
        const double ry = layout.content_view.y + rr.y - o.settings_scroll;
        const Rect sr{rr.x, ry, rr.w, rr.h};
        if (sr.y + sr.h < layout.content_view.y || sr.y > layout.content_view.y + layout.content_view.h) {
            continue;
        }
        const double cy = sr.y + sr.h * 0.5;
        const bool row_hover = o.hover_card == cl.filtered_index &&
                               o.hover_toggle_card == -999; // reserved
        (void)row_hover;
        if (opt.kind == cfg::ItemKind::Toggle) {
            const double s = 11.0 * ui;
            const Rect box{sr.x + 1.0 * ui, cy - s * 0.5, s, s};
            const bool on = opt.value != nullptr && opt.value->load();
            rounded_rect(cr, box.x, box.y, box.w, box.h, 2.0 * ui);
            if (on) {
                set_color(cr, opt_accent, 0.95);
                cairo_fill_preserve(cr);
                set_color(cr, dimmed ? rgb(140, 80, 84) : kRed, 0.95);
                cairo_set_line_width(cr, 1.0);
                cairo_stroke(cr);
                set_color(cr, rgb(8, 4, 4), 0.95);
                cairo_set_line_width(cr, 1.6 * ui);
                cairo_move_to(cr, box.x + 2.4 * ui, cy + 0.5 * ui);
                cairo_line_to(cr, box.x + 4.6 * ui, cy + 2.5 * ui);
                cairo_line_to(cr, box.x + 8.6 * ui, cy - 2.4 * ui);
                cairo_stroke(cr);
            } else {
                set_color(cr, rgb(16, 8, 10), 0.95);
                cairo_fill_preserve(cr);
                set_color(cr, kUiDeep, 0.9);
                cairo_set_line_width(cr, 1.0);
                cairo_stroke(cr);
            }
            draw_text_clipped(cr, sr.x + 18.0 * ui, cy, opt.label ? opt.label : "", 10.0 * ui,
                              false, on ? opt_text : opt_hint, sr.w - 20.0 * ui);
        } else if (cfg::row_is_slider(opt)) {
            const double label_gap = std::min(sr.w * 0.46, 128.0 * ui);
            const double val_w = 48.0 * ui;
            const double track_x = sr.x + label_gap;
            const double track_w = std::max(18.0 * ui, sr.w - label_gap - val_w - 8.0 * ui);
            draw_text_clipped(cr, sr.x + 1.0 * ui, cy, opt.label ? opt.label : "", 10.0 * ui,
                              false, opt_hint, label_gap - 6.0 * ui);
            const double th = 2.2 * ui;
            rounded_rect(cr, track_x, cy - th, track_w, th * 2.0, th);
            set_color(cr, rgb(38, 17, 21), 0.95);
            cairo_fill(cr);
            const double fill = cfg::item_slider_fraction(opt);
            if (fill > 0.001) {
                rounded_rect(cr, track_x, cy - th, std::max(th * 2.0, track_w * fill), th * 2.0,
                             th);
                set_color(cr, opt_accent, 0.95);
                cairo_fill(cr);
            }
            const double kx = track_x + track_w * fill;
            if (!dimmed) {
                cairo_arc(cr, kx, cy, 5.4 * ui, 0.0, 2.0 * kPi);
                set_color(cr, kRed, 0.16);
                cairo_fill(cr);
            }
            cairo_arc(cr, kx, cy, 3.6 * ui, 0.0, 2.0 * kPi);
            set_color(cr, dimmed ? rgb(120, 66, 70) : kRed);
            cairo_fill_preserve(cr);
            set_color(cr, dimmed ? rgb(150, 100, 104) : kUiText, 0.95);
            cairo_set_line_width(cr, 1.1 * ui);
            cairo_stroke(cr);
            const std::string opt_s = cfg::item_option_text(opt);
            set_mono(cr, 10.0 * ui, true);
            const double ow = text_width(cr, opt_s);
            set_color(cr, dimmed ? rgb(126, 76, 80) : kRed, 0.95);
            draw_text_at(cr, sr.x + sr.w - 2.0 * ui - ow, cy + 3.5 * ui, opt_s);
        } else {
            // Choice / text option: label on the left, value on the right.
            const bool is_text = opt.kind == cfg::ItemKind::Text;
            const double label_w = sr.w * 0.50;
            const Rgb label_col = dimmed ? opt_hint : kUiHint;
            draw_text_clipped(cr, sr.x + 1.0 * ui, cy, opt.label ? opt.label : "", 10.0 * ui,
                              false, label_col, label_w - 6.0 * ui);
            std::string value = is_text ? cfg::watermark_text() : cfg::item_option_text(opt);
            const Rgb val_col = is_text ? (dimmed ? rgb(118, 76, 80) : kUiText) : opt_accent;
            draw_text_clipped(cr, sr.x + label_w + 4.0 * ui, cy, value, 10.0 * ui, is_text,
                              val_col, sr.w - label_w - 6.0 * ui);
        }
    }
}

std::string search_query_placeholder();

void draw_menu(cairo_t* cr, const LinuxOverlay& o, const OverlayFrame& frame, double now,
               double glitch_dx) {
    const MenuLayout& layout = o.layout;
    const double ui = layout.ui;
    const double mx = o.menu_x + glitch_dx;
    const double my = o.menu_y;
    const double w = layout.w, h = layout.h;
    const double radius = std::min(4.0 * ui, cfg::corner_px() * ui);

    if (cfg::menu_shadow.load()) {
        rounded_rect(cr, mx + 5.0 * ui, my + 5.0 * ui, w, h, radius);
        set_color(cr, rgb(0, 0, 0), 0.45);
        cairo_fill(cr);
    }
    cairo_save(cr);
    cairo_translate(cr, mx, my);
    cairo_save(cr);
    rounded_rect(cr, 0, 0, w, h, radius);
    cairo_clip(cr);

    // Base background + scanlines.
    cairo_rectangle(cr, 0, 0, w, h);
    set_color(cr, kUiBg, 0.985);
    cairo_fill(cr);
    if (cfg::menu_scanlines.load()) {
        const double scan = pct01(cfg::scanline_intensity.load());
        if (scan > 0.0) {
            set_color(cr, rgb(255, 217, 219), 0.04 * scan);
            for (double y = 0.0; y < h; y += 3.0 * ui) {
                cairo_rectangle(cr, 0, std::floor(y), w, 1.0);
                cairo_fill(cr);
            }
        }
    }

    // ---- TOP BAR ----
    cairo_rectangle(cr, 0, 0, w, layout.header_h);
    set_color(cr, kUiPanel, 0.98);
    cairo_fill(cr);
    set_color(cr, kUiBorder, 0.95);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, 0, layout.header_h - 0.5);
    cairo_line_to(cr, w, layout.header_h - 0.5);
    cairo_stroke(cr);

    const double top_cy = layout.header_h * 0.5;
    set_mono(cr, 16.0 * ui, true);
    set_color(cr, kRed, 0.98);
    draw_text_at(cr, 14.0 * ui, top_cy + 5.0 * ui, "x3d://cs2");
    const double brand_w = text_width(cr, "x3d://cs2");

    const bool connected = frame.has_local && frame.pid > 0;
    const std::string status_main = connected ? "CONNECTED" : "WAITING";
    std::string status_line = "STATUS // " + status_main;
    if (!frame.status.empty()) {
        std::string shown = frame.status;
        for (std::size_t p = shown.find(" // "); p != std::string::npos; p = shown.find(" // ")) {
            shown.replace(p, 4, " · ");
        }
        status_line += " · " + shown;
    }
    const double status_x = 14.0 * ui + brand_w + 16.0 * ui;
    const double right_tags_w = 268.0 * ui;
    const double status_max = std::max(20.0 * ui, layout.panic.x - 8.0 * ui - right_tags_w - status_x);
    draw_text_clipped(cr, status_x, top_cy, status_line, 10.0 * ui, false, kUiHint, status_max);

    // Status tags right before PANIC.
    {
        const double tag_h = 22.0 * ui;
        const double tag_y = top_cy - tag_h * 0.5;
        const std::string team_tag = std::string("TEAM ") +
                                     (frame.local_team == 2 ? "T" : (frame.local_team == 3 ? "CT" : "--")) +
                                     " · " + (frame.has_local ? std::to_string(frame.local_health) : "--") + " HP";
        const std::string fps_tag = std::string(connected ? "CONNECTED" : "WAITING") + " · " +
                                    (frame.fps > 0 ? std::to_string(frame.fps) + " FPS" : "N/A FPS") +
                                    " · " + (frame.ping > 0 ? std::to_string(frame.ping) + "ms" : "N/A");
        set_mono(cr, 9.5 * ui, true);
        const double w2 = text_width(cr, fps_tag) + 18.0 * ui;
        const double w1 = text_width(cr, team_tag) + 18.0 * ui;
        double tag_right = layout.panic.x - 8.0 * ui;
        const Rect r2{tag_right - w2, tag_y, w2, tag_h};
        tag_right -= w2 + 6.0 * ui;
        const Rect r1{tag_right - w1, tag_y, w1, tag_h};
        auto draw_tag = [&](const Rect& tr, const std::string& text) {
            rounded_rect(cr, tr.x, tr.y, tr.w, tr.h, 2.0 * ui);
            set_color(cr, rgb(12, 6, 8), 0.95);
            cairo_fill_preserve(cr);
            set_color(cr, kUiDeep, 0.95);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
            cairo_rectangle(cr, tr.x + 6.0 * ui, top_cy - 3.0 * ui, 6.0 * ui, 6.0 * ui);
            set_color(cr, kRed, 0.95);
            cairo_fill(cr);
            draw_text_clipped(cr, tr.x + 16.0 * ui, top_cy, text, 9.5 * ui, true, kUiText,
                              tr.w - 20.0 * ui);
        };
        if (tag_right > status_x + 60.0 * ui) draw_tag(r1, team_tag);
        if (r2.x > status_x + 40.0 * ui) draw_tag(r2, fps_tag);
    }

    // PANIC button.
    {
        const Rect& pb = layout.panic;
        const bool armed = now < o.panic_armed_until;
        rounded_rect(cr, pb.x, pb.y, pb.w, pb.h, 10.0 * ui);
        set_color(cr, o.hover_panic ? kRed : rgb(54, 12, 16), 0.95);
        cairo_fill_preserve(cr);
        set_color(cr, armed ? kRed : kUiDeep, 0.95);
        cairo_set_line_width(cr, armed ? 1.5 * ui : 1.0);
        cairo_stroke(cr);
        if (o.hover_panic || armed) stroke_glow(cr, pb.x, pb.y, pb.w, pb.h, kRed, armed ? 1.2 : 0.8);
        const char* label = armed ? "CONFIRM" : "PANIC";
        set_mono(cr, 10.0 * ui, true);
        cairo_font_extents_t fe{};
        cairo_font_extents(cr, &fe);
        const double lw = text_width(cr, label);
        set_color(cr, o.hover_panic ? rgb(7, 4, 10) : kRed, 0.98);
        draw_text_at(cr, pb.x + (pb.w - lw) * 0.5,
                     pb.y + pb.h * 0.5 + (fe.ascent - fe.descent) * 0.5, label);
    }

    // Close button.
    {
        const Rect& cb = layout.close;
        if (o.hover_close) {
            cairo_rectangle(cr, cb.x, 0, cb.w, layout.header_h - 1.0);
            set_color(cr, kRed, 0.16);
            cairo_fill(cr);
        }
        set_mono(cr, 11.0 * ui, true);
        cairo_font_extents_t fe{};
        cairo_font_extents(cr, &fe);
        const std::string x = "[X]";
        const double xw = text_width(cr, x);
        set_color(cr, o.hover_close ? kRed : kUiText, 0.95);
        draw_text_at(cr, cb.x + (cb.w - xw) * 0.5,
                     cb.y + cb.h * 0.5 + (fe.ascent - fe.descent) * 0.5, x);
    }

    // ---- LEFT RAIL ----
    cairo_rectangle(cr, 0, layout.header_h, layout.rail_w, layout.rail.h);
    set_color(cr, kUiPanel, 0.98);
    cairo_fill(cr);
    set_color(cr, kUiBorder, 0.95);
    cairo_move_to(cr, layout.rail_w - 0.5, layout.header_h);
    cairo_line_to(cr, layout.rail_w - 0.5, layout.header_h + layout.rail.h);
    cairo_stroke(cr);
    draw_text_mid(cr, 14.0 * ui, layout.header_h + 18.0 * ui, "> COMMAND INDEX", 10.0 * ui,
                  true, kUiHint);
    const cfg::MenuTabInfo* tabs = cfg::ui_tabs();
    for (int i = 0; i < cfg::kUiTabCount && i < static_cast<int>(layout.tabs.size()); ++i) {
        const Rect& tr = layout.tabs[static_cast<std::size_t>(i)];
        const bool active = i == layout.tab;
        const bool hover = i == o.hover_tab;
        if (active) {
            cairo_rectangle(cr, 2.0 * ui, tr.y, 3.0 * ui, tr.h);
            set_color(cr, kRed, 0.98);
            cairo_fill(cr);
            rounded_rect(cr, tr.x, tr.y, tr.w, tr.h, 1.5 * ui);
            set_color(cr, kRed, 0.98);
            cairo_fill(cr);
        } else if (hover) {
            rounded_rect(cr, tr.x, tr.y, tr.w, tr.h, 1.5 * ui);
            set_color(cr, kUiWash, 0.95);
            cairo_fill_preserve(cr);
            set_color(cr, kUiDeep, 0.9);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
        }
        const Rgb tag_col = active ? rgb(7, 4, 10) : kUiHint;
        const Rgb lab_col = active ? rgb(7, 4, 10) : (hover ? kUiText : kUiText);
        set_mono(cr, 10.0 * ui, true);
        draw_text_mid(cr, tr.x + 10.0 * ui, tr.y + tr.h * 0.5, tabs[i].tag, 10.0 * ui, true,
                      tag_col);
        set_mono(cr, 12.5 * ui, true);
        draw_text_mid(cr, tr.x + 34.0 * ui, tr.y + tr.h * 0.5, tabs[i].label, 12.5 * ui,
                      active, lab_col);
    }
    {
        const double fy = layout.footer_y - 28.0 * ui;
        cairo_rectangle(cr, 12.0 * ui, fy, 7.0 * ui, 7.0 * ui);
        set_color(cr, kRed, 0.95);
        cairo_fill(cr);
        draw_text_mid(cr, 25.0 * ui, fy + 3.0 * ui, std::string("x3d ") + cfg::kVersion,
                      10.0 * ui, false, kUiHint);
        const std::string off = frame.offsets_time.empty()
                                    ? std::string("OFFSETS N/A")
                                    : "OFFSETS " + frame.offsets_time.substr(0, 10);
        draw_text_mid(cr, 14.0 * ui, fy + 18.0 * ui, off, 9.0 * ui, false, kUiHint);
    }

    // ---- MAIN: search / title / cards ----
    {
        const Rect& sr = layout.search;
        rounded_rect(cr, sr.x, sr.y, sr.w, sr.h, 2.0 * ui);
        set_color(cr, o.editing_search ? rgb(24, 9, 11) : kUiPanel, 0.97);
        cairo_fill_preserve(cr);
        set_color(cr, o.editing_search || o.hover_search ? kRed : kUiDeep,
                  o.editing_search ? 0.98 : 0.9);
        cairo_set_line_width(cr, o.editing_search ? 1.4 * ui : 1.0);
        cairo_stroke(cr);
        if (o.editing_search) stroke_glow(cr, sr.x, sr.y, sr.w, sr.h, kRed, 0.5);
        set_mono(cr, 12.0 * ui, true);
        set_color(cr, kRed, 0.98);
        draw_text_at(cr, sr.x + 10.0 * ui, sr.y + sr.h * 0.5 + 4.0 * ui, ">");
        const std::string shown = o.search_query.empty() ? search_query_placeholder()
                                                         : o.search_query;
        const double text_x = sr.x + 24.0 * ui;
        const Rgb text_col = o.search_query.empty() ? kUiHint : kUiText;
        draw_text_clipped(cr, text_x, sr.y + sr.h * 0.5, shown, 11.5 * ui, false, text_col,
                          sr.w - 40.0 * ui);
        set_mono(cr, 11.5 * ui, false);
        const double tw = text_width(cr, shown);
        if (std::fmod(now, 1.05) < 0.55) {
            const double cx = std::min(sr.x + sr.w - 12.0 * ui, text_x + tw + 2.0 * ui);
            cairo_rectangle(cr, cx, sr.y + sr.h * 0.5 - 7.0 * ui, 7.0 * ui, 14.0 * ui);
            set_color(cr, kRed, 0.95);
            cairo_fill(cr);
        }
        draw_text_clipped(cr, sr.x + sr.w - 190.0 * ui, sr.y + sr.h * 0.5,
                          "↑↓ SELECT · ENTER TOGGLE · + OPTIONS", 9.0 * ui, false, kUiHint,
                          180.0 * ui);
    }
    {
        const Rect& sh = layout.section_header;
        const cfg::MenuTabInfo& tab_info = cfg::ui_tabs()[layout.tab];
        const std::string title_full = tab_info.label;
        std::string title_show = title_full;
        double elapsed = now - o.tab_switch_at;
        if (elapsed >= 0.0 && elapsed < 0.6) {
            const std::size_t n = std::min(title_full.size(),
                                           static_cast<std::size_t>(elapsed * 42.0) + 1);
            title_show = title_full.substr(0, n);
        }
        set_mono(cr, 15.0 * ui, true);
        set_color(cr, kRed, 0.98);
        draw_text_at(cr, sh.x, sh.y + sh.h * 0.5 + 5.0 * ui, ">");
        const double pw = text_width(cr, ">");
        draw_text_at(cr, sh.x + pw + 6.0 * ui, sh.y + sh.h * 0.5 + 5.0 * ui, title_show);
        if (elapsed >= 0.0 && elapsed < 0.6 && std::fmod(now, 0.3) < 0.2) {
            const double tw = text_width(cr, title_show);
            cairo_rectangle(cr, sh.x + pw + 8.0 * ui + tw, sh.y + sh.h * 0.5 - 7.0 * ui,
                            7.0 * ui, 14.0 * ui);
            set_color(cr, kRed, 0.95);
            cairo_fill(cr);
        }
        int active_count = 0;
        const auto all_cards = cfg::ui_cards();
        for (const int ci : layout.filtered_cards) {
            if (ci < 0 || ci >= static_cast<int>(all_cards.size())) continue;
            const cfg::UiCard& c = all_cards[static_cast<std::size_t>(ci)];
            if (c.toggle != nullptr && c.toggle->load()) ++active_count;
        }
        const std::string meta = std::to_string(layout.filtered_cards.size()) +
                                 (layout.filtered_cards.size() == 1 ? " MODULE · " : " MODULES · ") +
                                 std::to_string(active_count) + " ACTIVE";
        set_mono(cr, 9.5 * ui, true);
        const double mw = text_width(cr, meta);
        set_color(cr, kUiHint, 0.95);
        draw_text_at(cr, sh.x + sh.w - mw, sh.y + sh.h * 0.5 + 3.5 * ui, meta);
    }

    // Card content clipped to the scroll viewport.
    {
        const Rect& cv = layout.content_view;
        cairo_save(cr);
        cairo_rectangle(cr, cv.x, cv.y, cv.w, cv.h);
        cairo_clip(cr);
        if (layout.cards.empty()) {
            const std::string msg = o.search_query.empty()
                                        ? "> NO MODULES ON THIS TAB"
                                        : "> NO SIGNAL — no modules match \"" + o.search_query + "\"";
            draw_text_mid(cr, cv.x + 4.0 * ui, cv.y + 30.0 * ui, msg, 11.0 * ui, false, kUiHint);
        }
        const auto all_cards = cfg::ui_cards();
        for (const MenuLayout::CardLayout& cl : layout.cards) {
            if (cl.card_index < 0 || cl.card_index >= static_cast<int>(all_cards.size())) continue;
            const double sy = cv.y + cl.rect.y - o.settings_scroll;
            if (sy + cl.rect.h < cv.y || sy > cv.y + cv.h) continue;
            draw_ui_card(cr, o, cl, all_cards[static_cast<std::size_t>(cl.card_index)], now);
        }
        cairo_restore(cr);
        if (layout.max_scroll > 0.01) {
            const double bar_x = cv.x + cv.w - 5.0 * ui;
            const double bar_h = std::max(24.0 * ui, cv.h * cv.h / (cv.h + layout.max_scroll));
            const double bar_y = cv.y + (cv.h - bar_h) * (o.settings_scroll / layout.max_scroll);
            cairo_rectangle(cr, bar_x, cv.y, 3.0 * ui, cv.h);
            set_color(cr, kUiBorder, 0.6);
            cairo_fill(cr);
            cairo_rectangle(cr, bar_x, bar_y, 3.0 * ui, bar_h);
            set_color(cr, kRed, 0.85);
            cairo_fill(cr);
        }
    }

    // ---- RIGHT PANEL ----
    {
        const Rect& rp = layout.right_panel;
        cairo_rectangle(cr, rp.x, rp.y, rp.w, rp.h);
        set_color(cr, kUiPanel, 0.98);
        cairo_fill(cr);
        set_color(cr, kUiBorder, 0.95);
        cairo_move_to(cr, rp.x + 0.5, rp.y);
        cairo_line_to(cr, rp.x + 0.5, rp.y + rp.h);
        cairo_stroke(cr);

        const auto all_cards = cfg::ui_cards();
        int used = 0, total = 0;
        std::vector<const cfg::UiCard*> active_cards;
        std::vector<const cfg::UiCard*> off_tab_active;
        for (std::size_t i = 0; i < all_cards.size(); ++i) {
            const cfg::UiCard& c = all_cards[i];
            const bool locked = c.locked_reason != nullptr && *c.locked_reason != '\0';
            if (!locked) total += c.cost;
            if (!locked && c.toggle != nullptr && c.toggle->load()) {
                used += c.cost;
                if (c.tab == layout.tab) active_cards.push_back(&c);
                else off_tab_active.push_back(&c);
            }
        }
        for (const cfg::UiCard* c : off_tab_active) active_cards.push_back(c);

        const double px = rp.x + 12.0 * ui;
        const double pw = rp.w - 24.0 * ui;
        double y = rp.y + 14.0 * ui;
        draw_text_mid(cr, px, y + 6.0 * ui, "> PAYLOAD BUDGET", 10.0 * ui, true, kUiHint);
        y += 18.0 * ui;
        const int filled = total > 0 ? std::clamp(static_cast<int>(std::lround(8.0 * used / total)),
                                                  0, 8)
                                     : 0;
        draw_block_bar(cr, px, y + 3.0 * ui, ui, filled, 8);
        const std::string budget_s = std::to_string(used) + "/" + std::to_string(total);
        set_mono(cr, 15.0 * ui, true);
        const double bw = text_width(cr, budget_s);
        set_color(cr, kUiText, 0.98);
        draw_text_at(cr, px + pw - bw, y + 13.0 * ui, budget_s);
        draw_text_clipped(cr, px, y + 23.0 * ui, "MODULE POINTS USED", 9.0 * ui, false,
                          kUiHint, pw);

        // Active modules.
        y = layout.active_modules_y;
        draw_text_mid(cr, px, y + 5.0 * ui, "> ACTIVE MODULES", 10.0 * ui, true, kUiHint);
        y += 17.0 * ui;
        set_mono(cr, 12.0 * ui, true);
        set_color(cr, kUiText, 0.98);
        draw_text_at(cr, px, y + 8.0 * ui, "LOCAL OVERLAY");
        const std::string ac_s = std::to_string(active_cards.size()) + " ACTIVE";
        set_mono(cr, 9.0 * ui, true);
        const double aw = text_width(cr, ac_s);
        set_color(cr, kUiHint, 0.95);
        draw_text_at(cr, px + pw - aw, y + 8.0 * ui, ac_s);
        y += 16.0 * ui;
        const int max_rows = 5;
        const int show_rows = std::min(static_cast<int>(active_cards.size()), max_rows);
        for (int i = 0; i < show_rows; ++i) {
            const cfg::UiCard* c = active_cards[static_cast<std::size_t>(i)];
            set_color(cr, kUiBorder, 0.85);
            cairo_set_line_width(cr, 1.0);
            cairo_move_to(cr, px, y + 20.0 * ui);
            cairo_line_to(cr, px + pw, y + 20.0 * ui);
            cairo_stroke(cr);
            draw_text_clipped(cr, px + 2.0 * ui, y + 10.0 * ui, c->title ? c->title : "",
                              10.0 * ui, false, kUiText, pw - 48.0 * ui);
            set_mono(cr, 9.0 * ui, true);
            const std::string on = "[ ON ]";
            const double ow = text_width(cr, on);
            set_color(cr, kRed, 0.95);
            draw_text_at(cr, px + pw - ow - 2.0 * ui, y + 13.0 * ui, on);
            y += 21.0 * ui;
        }
        if (static_cast<int>(active_cards.size()) > max_rows) {
            draw_text_clipped(cr, px + 2.0 * ui, y + 8.0 * ui,
                              "+" + std::to_string(active_cards.size() - max_rows) + " MORE",
                              9.0 * ui, false, kUiHint, pw);
        }

        // Profiles (5 built-in loadouts).
        y = layout.profiles_y;
        draw_text_mid(cr, px, y + 5.0 * ui, "> PROFILES", 10.0 * ui, true, kUiHint);
        const char* profile_names[5] = {"profile_01", "profile_02", "profile_03",
                                        "profile_04", "profile_05"};
        const char* profile_tags[5] = {"LEGIT", "RAGE", "HVH", "DEFAULT", "STREAM"};
        for (int i = 0; i < 5 && i < static_cast<int>(layout.profile_rows.size()); ++i) {
            const Rect& pr = layout.profile_rows[static_cast<std::size_t>(i)];
            const bool active = o.active_profile == i;
            const bool hover = o.hover_profile == i;
            rounded_rect(cr, pr.x, pr.y, pr.w, pr.h, 2.0 * ui);
            if (active) set_color(cr, rgb(44, 12, 16), 0.95);
            else set_color(cr, hover ? kUiWash : kUiPanel, 0.95);
            cairo_fill_preserve(cr);
            set_color(cr, active ? kRed : (hover ? kUiDeep : kUiBorder), 0.95);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
            draw_text_clipped(cr, pr.x + 8.0 * ui, pr.y + pr.h * 0.5, profile_names[i],
                              10.0 * ui, false, kUiText, pr.w - 60.0 * ui);
            set_mono(cr, 9.0 * ui, true);
            const double tw = text_width(cr, profile_tags[i]);
            set_color(cr, active ? kRed : kUiHint, 0.95);
            draw_text_at(cr, pr.x + pr.w - 7.0 * ui - tw, pr.y + pr.h * 0.5 + 3.0 * ui,
                         profile_tags[i]);
        }

        // Counterplay / input hint at the bottom of the panel.
        const double hint_y = layout.footer_y - 72.0 * ui;
        if (hint_y > y + 70.0 * ui) {
            rounded_rect(cr, px, hint_y, pw, 58.0 * ui, 2.0 * ui);
            set_color(cr, rgb(12, 6, 8), 0.9);
            cairo_fill_preserve(cr);
            double dash[2] = {3.0 * ui, 3.0 * ui};
            cairo_set_dash(cr, dash, 2, 0);
            set_color(cr, kUiBorder, 0.9);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
            cairo_set_dash(cr, nullptr, 0, 0);
            draw_text_mid(cr, px + 8.0 * ui, hint_y + 12.0 * ui, "> COUNTERPLAY",
                          9.5 * ui, true, kUiHint);
            draw_text_clipped(cr, px + 8.0 * ui, hint_y + 28.0 * ui,
                              "Enemy sees nothing client-side.", 9.0 * ui, false, kUiHint,
                              pw - 16.0 * ui);
            draw_text_clipped(cr, px + 8.0 * ui, hint_y + 43.0 * ui,
                              "STREAM_PROOF hides ESP while OBS runs.", 9.0 * ui, false,
                              kUiHint, pw - 16.0 * ui);
        }
    }

    // ---- FOOTER ----
    {
        const Rect& ft = layout.footer;
        cairo_rectangle(cr, 0, ft.y, w, ft.h);
        set_color(cr, kUiPanel, 0.98);
        cairo_fill(cr);
        set_color(cr, kUiBorder, 0.95);
        cairo_set_line_width(cr, 1.0);
        cairo_move_to(cr, 0, ft.y + 0.5);
        cairo_line_to(cr, w, ft.y + 0.5);
        cairo_stroke(cr);
        const double cy = ft.y + ft.h * 0.5;
        double x = 12.0 * ui;
        struct KeyHint { const char* key; const char* label; };
        static const KeyHint hints[] = {
            {"[INSERT]", "menu"}, {"[ESC]", "close"}, {"[END]", "panic"},
            {"[↑↓]", "select"}, {"[ENTER]", "toggle"},
        };
        for (const KeyHint& kh : hints) {
            set_mono(cr, 9.0 * ui, true);
            const double kw = text_width(cr, kh.key) + 8.0 * ui;
            rounded_rect(cr, x, cy - 8.5 * ui, kw, 17.0 * ui, 2.0 * ui);
            set_color(cr, rgb(12, 6, 8), 0.95);
            cairo_fill_preserve(cr);
            set_color(cr, kUiDeep, 0.95);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
            draw_text_mid(cr, x + 4.0 * ui, cy, kh.key, 9.0 * ui, true, kUiText);
            x += kw + 5.0 * ui;
            set_mono(cr, 10.0 * ui, false);
            set_color(cr, kUiText, 0.95);
            draw_text_mid(cr, x, cy, kh.label, 10.0 * ui, false, kUiText);
            x += text_width(cr, kh.label) + 12.0 * ui;
            if (x > w * 0.56) break;
        }
        // Event log with slow marquee.
        const double log_x = std::max(x + 12.0 * ui, w * 0.45);
        const double log_w = w - log_x - 12.0 * ui;
        if (log_w > 30.0 * ui) {
            cairo_save(cr);
            cairo_rectangle(cr, log_x, ft.y + 1.0, log_w, ft.h - 2.0);
            cairo_clip(cr);
            std::string log = cfg::event_line();
            for (std::size_t p = log.find("  <-  "); p != std::string::npos;
                 p = log.find("  <-  ")) {
                log.replace(p, 6, "  ·  ");
            }
            log = "> " + log + "  ·  > " + log + "  ·  ";
            set_mono(cr, 9.5 * ui, false);
            const double lw = text_width(cr, log);
            const double shift = lw > log_w ? std::fmod(now * 28.0 * ui, lw) : 0.0;
            draw_text_clipped(cr, log_x - shift, cy, log, 9.5 * ui, false, kUiHint, lw + 4.0 * ui);
            cairo_restore(cr);
        }
    }

    // Outer border.
    rounded_rect(cr, 0.5, 0.5, w - 1.0, h - 1.0, radius);
    set_color(cr, kUiBorder, 0.95);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
    cairo_restore(cr); // rounded clip
    cairo_restore(cr); // translate
}

std::string search_query_placeholder() { return "search_"; }

std::string watermark_line(const OverlayFrame& frame) {
    std::string line;
    auto part = [&line](const std::string& text) {
        if (!line.empty()) line += " // ";
        line += text;
    };
    if (cfg::show_fps.load()) {
        part(frame.fps > 0 ? std::to_string(frame.fps) + " fps" : "N/A fps");
    }
    if (cfg::watermark_ping.load()) {
        part(frame.ping > 0 ? std::to_string(frame.ping) + " ms" : "N/A ping");
    }
    {
        const std::time_t now = std::time(nullptr);
        std::tm tmv{};
        localtime_r(&now, &tmv);
        char tbuf[16];
        std::snprintf(tbuf, sizeof(tbuf), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
        part(tbuf);
    }
    if (cfg::watermark_speed.load() && cfg::speedometer.load() && frame.speed >= 0.0f) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.0f u/s", static_cast<double>(frame.speed));
        part(buf);
    }
    if (cfg::watermark_version.load()) {
        part(frame.version.empty() ? std::string(cfg::kVersion) : frame.version);
    }
    return line;
}

std::string active_features_line() {
    std::string line;
    auto part = [&line](const char* name, bool on) {
        if (!line.empty()) line += "  |  ";
        line += name;
        line += on ? ": ON" : ": OFF";
    };
    part("ESP", cfg::esp_enabled.load());
    part("WATERMARK", cfg::watermark.load());
    part("KEY PANEL", cfg::key_panel.load());
    part("CROSSHAIR", cfg::esp_crosshair.load());
    if (cfg::stream_proof.load()) line += "  |  STREAM-PROOF";
    return line;
}

constexpr double kFeaturePlateH = 22.0;
constexpr double kKeybindPlateH = 66.0;
constexpr double kKeybindPlateW = 150.0;

void active_features_bounds(cairo_t* cr, double sw, double sh, double ui, double& x,
                            double& y, double& w, double& h) {
    const std::string line = active_features_line();
    set_mono(cr, 10.0 * ui, true);
    w = text_width(cr, line) + 22.0 * ui;
    h = kFeaturePlateH * ui;
    x = std::round((sw - w) * 0.5);
    y = std::round(sh - 12.0 * ui - h);
}

void draw_active_features(cairo_t* cr, double sw, double sh, double ui) {
    if (!cfg::show_active_features.load()) return;
    double x = 0.0, y = 0.0, w = 0.0, h = 0.0;
    active_features_bounds(cr, sw, sh, ui, x, y, w, h);
    const double op = cfg::watermark_opacity();
    rounded_rect(cr, x, y, w, h, 4.0 * ui);
    set_color(cr, rgb(8, 3, 3), 0.72 * op);
    cairo_fill_preserve(cr);
    cairo_set_line_width(cr, 1.0);
    set_color(cr, kRed, 0.70 * op);
    cairo_stroke(cr);
    draw_text_mid(cr, x + 11.0 * ui, y + h * 0.5, active_features_line(), 10.0 * ui, true,
                  kWhite, 0.92 * op);
}

void keybind_bounds(double sw, double ui, double& x, double& y, double& w, double& h) {
    w = kKeybindPlateW * ui;
    h = kKeybindPlateH * ui;
    x = std::round(sw - 14.0 * ui - w);
    y = std::round(14.0 * ui);
}

void draw_keybind_list(cairo_t* cr, double sw, double ui) {
    if (!cfg::show_keybinds.load()) return;
    double x = 0.0, y = 0.0, w = 0.0, h = 0.0;
    keybind_bounds(sw, ui, x, y, w, h);
    const double op = cfg::watermark_opacity();
    rounded_rect(cr, x, y, w, h, 4.0 * ui);
    set_color(cr, rgb(8, 3, 3), 0.72 * op);
    cairo_fill_preserve(cr);
    cairo_set_line_width(cr, 1.0);
    set_color(cr, kRed, 0.70 * op);
    cairo_stroke(cr);
    draw_text_mid(cr, x + 10.0 * ui, y + 12.0 * ui, "// KEYBINDS", 10.0 * ui, true, kRedBright,
                  0.95 * op);
    draw_text_mid(cr, x + 10.0 * ui, y + 27.0 * ui, "INSERT  toggle menu", 10.0 * ui, false,
                  kWhite, 0.88 * op);
    draw_text_mid(cr, x + 10.0 * ui, y + 41.0 * ui, "ESC     close menu", 10.0 * ui, false,
                  kWhite, 0.88 * op);
    draw_text_mid(cr, x + 10.0 * ui, y + 55.0 * ui, "END     panic", 10.0 * ui, false,
                  kRedBright, 0.92 * op);
}

// MOVEMENT tab: on-screen key panel. Bit order: W A S D SPACE SHIFT CTRL.
constexpr double kKeyPanelW = 252.0;
constexpr double kKeyPanelH = 40.0;

void key_panel_bounds(double sw, double sh, double ui, double& x, double& y) {
    (void)sw;
    x = 16.0 * ui;
    y = sh - 16.0 * ui - kKeyPanelH * ui;
}

void draw_key_panel(cairo_t* cr, double sw, double sh, double ui, unsigned mask) {
    double px = 0.0;
    double py = 0.0;
    key_panel_bounds(sw, sh, ui, px, py);
    const double pw = kKeyPanelW * ui;
    const double ph = kKeyPanelH * ui;

    cairo_rectangle(cr, px, py, pw, ph);
    set_color(cr, rgb(8, 3, 3), 0.72);
    cairo_fill(cr);
    cairo_set_line_width(cr, 1.0);
    set_color(cr, kRed, 0.76);
    cairo_rectangle(cr, px + 0.5, py + 0.5, pw - 1.0, ph - 1.0);
    cairo_stroke(cr);
    cairo_rectangle(cr, px, py, 3.0 * ui, ph);
    set_color(cr, kRed, 0.94);
    cairo_fill(cr);

    struct KeyDef {
        const char* label;
        double width;
    };
    static const KeyDef keys[7] = {
        {"W", 22.0}, {"A", 22.0}, {"S", 22.0}, {"D", 22.0},
        {"SPACE", 42.0}, {"SHIFT", 42.0}, {"CTRL", 36.0},
    };
    const double gap = 4.0 * ui;
    const double cap_h = 24.0 * ui;
    double x = px + 10.0 * ui;
    const double y = py + (ph - cap_h) * 0.5;
    for (int i = 0; i < 7; ++i) {
        const double w = keys[i].width * ui;
        const bool on = (mask & (1u << i)) != 0;
        cairo_rectangle(cr, x, y, w, cap_h);
        if (on) {
            set_color(cr, kRed, 0.96);
        } else {
            set_color(cr, rgb(20, 6, 6), 0.92);
        }
        cairo_fill_preserve(cr);
        cairo_set_line_width(cr, 1.0);
        set_color(cr, on ? kRedBright : kRedLine);
        cairo_stroke(cr);
        set_mono(cr, 10.0 * ui, true);
        cairo_font_extents_t fe{};
        cairo_font_extents(cr, &fe);
        const double tw = text_width(cr, keys[i].label);
        set_color(cr, on ? kBlack : kRowOff);
        draw_text_at(cr, x + (w - tw) * 0.5, y + cap_h * 0.5 + (fe.ascent - fe.descent) * 0.5,
                     keys[i].label);
        x += w + gap;
    }
}

void draw_crosshair(cairo_t* cr, double sw, double sh, double ui) {
    const double cx = std::round(sw * 0.5);
    const double cy = std::round(sh * 0.5);
    const double inner = 4.0 * ui;
    const double outer = 13.0 * ui;
    auto stroke_cross = [&](double width, const Rgb& color, double alpha) {
        cairo_set_line_width(cr, width);
        set_color(cr, color, alpha);
        cairo_move_to(cr, cx - outer, cy);
        cairo_line_to(cr, cx - inner, cy);
        cairo_move_to(cr, cx + inner, cy);
        cairo_line_to(cr, cx + outer, cy);
        cairo_move_to(cr, cx, cy - outer);
        cairo_line_to(cr, cx, cy - inner);
        cairo_move_to(cr, cx, cy + inner);
        cairo_line_to(cr, cx, cy + outer);
        cairo_stroke(cr);
    };
    stroke_cross(3.0, rgb(0, 0, 0), 0.62);
    stroke_cross(1.5, kRed, 0.95);
    cairo_rectangle(cr, cx - 1.5, cy - 1.5, 3.0, 3.0);
    set_color(cr, kRed, 0.95);
    cairo_fill(cr);
}

bool esp_stream_active() {
    static double last = 0.0;
    static bool cached = false;
    const double now = seconds_now();
    if (now - last < 1.0) return cached;
    last = now;
    cached = false;
    DIR* dir = opendir("/proc");
    if (!dir) return cached;
    while (dirent* ent = readdir(dir)) {
        if (ent->d_name[0] < '0' || ent->d_name[0] > '9') continue;
        std::ifstream f(std::string("/proc/") + ent->d_name + "/comm");
        std::string comm;
        if (f) std::getline(f, comm);
        for (char& c : comm) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (comm.rfind("obs", 0) == 0 || comm.find("streamlabs") != std::string::npos) {
            cached = true;
            break;
        }
    }
    closedir(dir);
    return cached;
}

double esp_glow_strength() {
    if (!cfg::glow_enabled.load() || cfg::glow_intensity_pct.load() <= 0) return 0.0;
    const double pulse = pct01(cfg::glow_pulse_pct.load());
    const double speed = pct01(cfg::anim_speed_pct.load()) * 1.5 + 0.5;
    return pct01(cfg::glow_intensity_pct.load()) *
           (0.82 + 0.18 * std::sin(seconds_now() * (1.0 + speed * 2.0) * 2.0 + pulse * 3.0));
}

Rgb esp_dim_color(const Rgb& c, bool dim) {
    if (!dim) return c;
    return rgb(static_cast<int>(c.r * 255.0 * 0.45), static_cast<int>(c.g * 255.0 * 0.45),
               static_cast<int>(c.b * 255.0 * 0.45));
}

void esp_glow_path_rect(cairo_t* cr, double x, double y, double w, double h, const Rgb& color,
                        double alpha, double strength, double rounding) {
    if (strength <= 0.01 || alpha <= 0.01) return;
    const int layers = std::clamp(cfg::glow_layers_count.load(), 4, 16);
    const double spread = cfg::glow_spread_px.load() * 0.75;
    if (spread <= 0.0) return;
    const Rgb accent = esp_palette(2);
    for (int i = layers; i >= 1; --i) {
        const double t = static_cast<double>(i) / layers;
        const double exp = spread * t;
        const Rgb gc = cfg::glow_gradient.load() ? (t > 0.55 ? accent : color) : color;
        const double a = 0.20 * strength * alpha * (1.0 - t) * (1.0 - t);
        if (a <= 0.004) continue;
        set_color(cr, gc, a);
        cairo_set_line_width(cr, std::max(1.0, 1.0 + spread * 0.5 * (1.0 - t)));
        rounded_rect(cr, x - exp, y - exp, w + 2.0 * exp, h + 2.0 * exp,
                     std::max(0.0, rounding + exp * 0.3));
        cairo_stroke(cr);
    }
}

void draw_esp(cairo_t* cr, const OverlayFrame& frame, double ui) {
    const double sw = static_cast<double>(frame.screen_w);
    const double sh = static_cast<double>(frame.screen_h);
    if (sw <= 0.0 || sh <= 0.0) return;
    if (cfg::stream_proof.load() && esp_stream_active()) return;

    const double glow = esp_glow_strength();

    if (cfg::esp_enabled.load()) {
        static const int kBoneLinks[][2] = {
            {1, 2}, {2, 3}, {3, 4}, {4, 5}, {5, 6},
            {5, 8}, {8, 9}, {9, 10},
            {5, 12}, {12, 13}, {13, 14},
            {1, 17}, {17, 18}, {18, 19},
            {1, 20}, {20, 21}, {21, 22},
        };
        for (const EspBox& box : frame.boxes) {
            if (box.teammate && cfg::team_check.load()) continue;
            if (box.dormant && cfg::dormant_check.load()) continue;
            if (box.dead && cfg::dead_check.load()) continue;
            const bool dim = cfg::visible_check.load() && !box.visible;
            Rgb team_col = box.teammate ? esp_palette(1) : esp_palette(0);
            if (dim) team_col = esp_dim_color(team_col, true);
            const double bop = pct01(cfg::box_opacity_pct.load());
            const double x = std::round(box.x);
            const double y = std::round(box.y);
            const double w = std::max(3.0, static_cast<double>(std::round(box.w)));
            const double h = std::max(4.0, static_cast<double>(std::round(box.h)));
            const double cx = x + w * 0.5;
            Rgb box_col = esp_palette(cfg::box_color_index.load());
            if (dim) box_col = esp_dim_color(box_col, true);

            if (cfg::esp_snaplines.load()) {
                const Rgb sc = dim ? esp_dim_color(esp_palette(cfg::snapline_color_index.load()), true)
                                   : esp_palette(cfg::snapline_color_index.load());
                const double sa = pct01(cfg::snapline_opacity_pct.load());
                const double sx = sw * 0.5;
                const double sy = cfg::snapline_origin_index.load() == 1 ? sh * 0.5 : sh - 1.0;
                if (glow > 0.01) {
                    for (int i = 6; i >= 1; --i) {
                        set_color(cr, sc, 0.10 * glow * sa * (1.0 - i / 7.0));
                        cairo_set_line_width(cr, 1.0 + i * 0.9 * ui);
                        cairo_move_to(cr, sx, sy);
                        cairo_line_to(cr, cx, y + h);
                        cairo_stroke(cr);
                    }
                }
                set_color(cr, sc, sa * 0.85);
                cairo_set_line_width(cr, 1.0);
                cairo_move_to(cr, sx, sy);
                cairo_line_to(cr, cx, y + h);
                cairo_stroke(cr);
            }

            if (cfg::view_direction_enabled.load() && box.has_view) {
                const Rgb vc = dim ? esp_dim_color(esp_palette(cfg::view_color_index.load()), true)
                                   : esp_palette(cfg::view_color_index.load());
                const double va = pct01(cfg::view_opacity_pct.load());
                if (glow > 0.01) {
                    for (int i = 4; i >= 1; --i) {
                        set_color(cr, vc, 0.12 * glow * va * (1.0 - i / 5.0));
                        cairo_set_line_width(cr, 1.5 + i * 1.2 * ui);
                        cairo_move_to(cr, box.view_x1, box.view_y1);
                        cairo_line_to(cr, box.view_x2, box.view_y2);
                        cairo_stroke(cr);
                    }
                }
                set_color(cr, vc, va);
                cairo_set_line_width(cr, 1.5 * ui);
                cairo_move_to(cr, box.view_x1, box.view_y1);
                cairo_line_to(cr, box.view_x2, box.view_y2);
                cairo_stroke(cr);
            }

            if (cfg::skeleton_enabled.load()) {
                const Rgb sk_base = dim ? esp_dim_color(esp_palette(cfg::skeleton_color_index.load()), true)
                                        : esp_palette(cfg::skeleton_color_index.load());
                const double ska = pct01(cfg::skeleton_opacity_pct.load());
                const double sk_lw = std::max(1.0, cfg::skeleton_thickness_px.load() * ui);
                auto draw_sk_seg = [&](double x1, double y1, double x2, double y2) {
                    if (glow > 0.01) {
                        for (int i = 4; i >= 1; --i) {
                            set_color(cr, sk_base, 0.10 * glow * ska * (1.0 - i / 5.0));
                            cairo_set_line_width(cr, sk_lw + i * 1.1 * ui);
                            cairo_move_to(cr, x1, y1);
                            cairo_line_to(cr, x2, y2);
                            cairo_stroke(cr);
                        }
                    }
                    set_color(cr, rgb(0, 0, 0), 0.55 * ska);
                    cairo_set_line_width(cr, sk_lw + 1.8 * ui);
                    cairo_move_to(cr, x1, y1);
                    cairo_line_to(cr, x2, y2);
                    cairo_stroke(cr);
                    const Rgb seg_col = cfg::glow_gradient.load()
                                            ? (y1 + y2 > y + h * 0.5 ? esp_palette(2) : sk_base)
                                            : sk_base;
                    set_color(cr, seg_col, ska);
                    cairo_set_line_width(cr, sk_lw);
                    cairo_move_to(cr, x1, y1);
                    cairo_line_to(cr, x2, y2);
                    cairo_stroke(cr);
                };
                for (const auto& link : kBoneLinks) {
                    const int a = link[0], b = link[1];
                    if (a < 0 || a >= 24 || b < 0 || b >= 24) continue;
                    if (!box.bone_valid[static_cast<std::size_t>(a)] ||
                        !box.bone_valid[static_cast<std::size_t>(b)]) continue;
                    const BonePoint& pa = box.bones[static_cast<std::size_t>(a)];
                    const BonePoint& pb = box.bones[static_cast<std::size_t>(b)];
                    draw_sk_seg(pa.x, pa.y, pb.x, pb.y);
                }
                if (cfg::skeleton_joints.load()) {
                    set_color(cr, sk_base, ska);
                    for (int i = 1; i < 23; ++i) {
                        if (!box.bone_valid[static_cast<std::size_t>(i)]) continue;
                        const BonePoint& bp = box.bones[static_cast<std::size_t>(i)];
                        cairo_arc(cr, bp.x, bp.y, std::max(1.5, sk_lw * 1.2), 0.0,
                                  6.283185307179586);
                        cairo_fill(cr);
                    }
                }
            }

            if (cfg::esp_boxes.load()) {
                const double bw = std::max(1.0, cfg::box_thickness_px.load() * ui);
                const double radius = cfg::box_radius_px.load() * ui;
                const int style = std::clamp(cfg::box_style_index.load(), 0, 3);
                if (glow > 0.01) {
                    esp_glow_path_rect(cr, x, y, w, h, box_col, bop, glow, radius);
                }
                if (cfg::box_fill_pct.load() > 0) {
                    set_color(cr, box_col, pct01(cfg::box_fill_pct.load()) * bop);
                    rounded_rect(cr, x, y, w, h, radius);
                    cairo_fill(cr);
                }
                if (cfg::box_outline.load()) {
                    set_color(cr, rgb(255, 26, 26), 0.85 * bop);
                    cairo_set_line_width(cr, 1.0);
                    rounded_rect(cr, x - 2.0 * ui, y - 2.0 * ui, w + 4.0 * ui, h + 4.0 * ui,
                                 radius + 2.0 * ui);
                    cairo_stroke(cr);
                }
                const Rgb accent = esp_palette(2);
                if (style == 0 || style == 3) {
                    if (style == 3 || cfg::glow_gradient.load()) {
                        for (int s = 0; s < 4; ++s) {
                            const double x0 = (s == 0 || s == 2) ? x : x + w;
                            const double y0 = (s == 0 || s == 1) ? y : y + h;
                            const double x1 = (s == 0 || s == 2) ? x + w : x;
                            const double y1 = (s == 0 || s == 1) ? y : y + h;
                            set_color(cr, box_col, bop);
                            cairo_set_line_width(cr, bw);
                            cairo_move_to(cr, x0, y0);
                            cairo_line_to(cr, (x0 + x1) * 0.5, (y0 + y1) * 0.5);
                            cairo_stroke(cr);
                            set_color(cr, accent, bop);
                            cairo_move_to(cr, (x0 + x1) * 0.5, (y0 + y1) * 0.5);
                            cairo_line_to(cr, x1, y1);
                            cairo_stroke(cr);
                        }
                    } else {
                        rounded_rect(cr, x, y, w, h, radius);
                        set_color(cr, box_col, bop);
                        cairo_set_line_width(cr, bw);
                        cairo_stroke(cr);
                    }
                } else if (style == 1) {
                    const double len = std::min(10.0 * ui, std::min(w, h) * 0.25);
                    set_color(cr, box_col, bop);
                    cairo_set_line_width(cr, bw);
                    const double xs[2] = {x, x + w};
                    const double ys[2] = {y, y + h};
                    for (int ix = 0; ix < 2; ++ix) {
                        for (int iy = 0; iy < 2; ++iy) {
                            const double sx = ix == 0 ? 1.0 : -1.0;
                            const double sy = iy == 0 ? 1.0 : -1.0;
                            cairo_move_to(cr, xs[ix] + sx * len, ys[iy]);
                            cairo_line_to(cr, xs[ix], ys[iy]);
                            cairo_line_to(cr, xs[ix], ys[iy] + sy * len);
                            cairo_stroke(cr);
                        }
                    }
                } else {
                    set_color(cr, box_col, bop);
                    cairo_set_line_width(cr, bw);
                    auto dashed = [&](double x0, double y0, double x1, double y1) {
                        const double dx = x1 - x0, dy = y1 - y0;
                        const double len = std::sqrt(dx * dx + dy * dy);
                        const double ux = dx / std::max(1e-3, len), uy = dy / std::max(1e-3, len);
                        for (double pos = 0; pos < len; pos += 9.0 * ui) {
                            cairo_move_to(cr, x0 + ux * pos, y0 + uy * pos);
                            cairo_line_to(cr, x0 + ux * std::min(len, pos + 6.0 * ui),
                                          y0 + uy * std::min(len, pos + 6.0 * ui));
                        }
                        cairo_stroke(cr);
                    };
                    dashed(x, y, x + w, y);
                    dashed(x + w, y, x + w, y + h);
                    dashed(x + w, y + h, x, y + h);
                    dashed(x, y + h, x, y);
                }
                if (cfg::esp_scanlines.load()) {
                    cairo_save(cr);
                    cairo_rectangle(cr, x, y, w, h);
                    cairo_clip(cr);
                    set_color(cr, rgb(0, 0, 0), 0.28 * bop);
                    cairo_set_line_width(cr, 1.0);
                    for (double sy = y; sy < y + h; sy += 4.0 * ui) {
                        cairo_move_to(cr, x, std::floor(sy) + 0.5);
                        cairo_line_to(cr, x + w, std::floor(sy) + 0.5);
                    }
                    cairo_stroke(cr);
                    cairo_restore(cr);
                }
                if (cfg::esp_accents.load()) {
                    // subtle corner highlight on top of any style
                    const double c = std::min(7.0 * ui, std::max(3.0, w * 0.25));
                    const double t = std::max(2.0, 2.0 * ui);
                    set_color(cr, box_col, bop);
                    cairo_rectangle(cr, x, y, c, t);
                    cairo_fill(cr);
                    cairo_rectangle(cr, x, y, t, c);
                    cairo_fill(cr);
                    cairo_rectangle(cr, x + w - c, y, c, t);
                    cairo_fill(cr);
                    cairo_rectangle(cr, x + w - t, y, t, c);
                    cairo_fill(cr);
                }
                if (cfg::esp_head_marker.load()) {
                    const double half = 4.0 * ui;
                    const double top = y - 6.0 * ui;
                    set_color(cr, rgb(0, 0, 0), 0.66);
                    cairo_set_line_width(cr, 3.0);
                    cairo_move_to(cr, cx - half, top - 3.0 * ui);
                    cairo_line_to(cr, cx, top);
                    cairo_line_to(cr, cx + half, top - 3.0 * ui);
                    cairo_stroke(cr);
                    set_color(cr, box_col, bop);
                    cairo_set_line_width(cr, 1.8);
                    cairo_move_to(cr, cx - half, top - 3.0 * ui);
                    cairo_line_to(cr, cx, top);
                    cairo_line_to(cr, cx + half, top - 3.0 * ui);
                    cairo_stroke(cr);
                }
            }

            // Health & armor bars.
            if (cfg::esp_health.load()) {
                const int pos = std::clamp(cfg::health_position_index.load(), 0, 3);
                const double bw = std::max(2.0, cfg::health_width_px.load() * ui);
                const double hop = pct01(cfg::health_opacity_pct.load());
                const int hp = std::clamp(box.health, 0, 100);
                const double pct = hp / 100.0;
                Rgb hc;
                if (cfg::health_color_mode_index.load() == 1) {
                    hc = esp_palette(cfg::health_color_index.load());
                } else {
                    const Rgb red = rgb(255, 36, 36), yellow = rgb(255, 214, 40), green = rgb(64, 235, 100);
                    hc = pct <= 0.5 ? rgb(static_cast<int>(red.r * 255 + (yellow.r - red.r) * 255 * (pct / 0.5)),
                                          static_cast<int>(red.g * 255 + (yellow.g - red.g) * 255 * (pct / 0.5)),
                                          static_cast<int>(red.b * 255 + (yellow.b - red.b) * 255 * (pct / 0.5)))
                                    : rgb(static_cast<int>(yellow.r * 255 + (green.r - yellow.r) * 255 * ((pct - 0.5) / 0.5)),
                                          static_cast<int>(yellow.g * 255 + (green.g - yellow.g) * 255 * ((pct - 0.5) / 0.5)),
                                          static_cast<int>(yellow.b * 255 + (green.b - yellow.b) * 255 * ((pct - 0.5) / 0.5)));
                }
                if (dim) hc = esp_dim_color(hc, true);
                auto draw_bar = [&](int p, double width, double pval, const Rgb& col, double op,
                                    double extra) {
                    double rx = x, ry = y, rw = 0, rh = 0, frx = 0, fry = 0, frw = 0, frh = 0;
                    if (p == 0) { rx = x - 8.0 * ui - extra - width; ry = y;
                        rw = width; rh = h; frw = width; frh = h * pval; frx = rx; fry = ry + h - frh; }
                    if (p == 1) { rx = x + w + 8.0 * ui + extra; ry = y;
                        rw = width; rh = h; frw = width; frh = h * pval; frx = rx; fry = ry; }
                    if (p == 2) { rx = x; ry = y - 8.0 * ui - extra - width;
                        rw = w; rh = width; frw = w * pval; frh = width; frx = rx; fry = ry; }
                    if (p == 3) { rx = x; ry = y + h + 8.0 * ui + extra;
                        rw = w; rh = width; frw = w * pval; frh = width; frx = rx + w - frw; fry = ry; }
                    set_color(cr, rgb(0, 0, 0), 0.75 * op);
                    cairo_rectangle(cr, rx - 1.0, ry - 1.0, rw + 2.0, rh + 2.0);
                    cairo_fill(cr);
                    set_color(cr, kRedLine, 0.8 * op);
                    cairo_set_line_width(cr, 1.0);
                    cairo_rectangle(cr, rx - 1.0, ry - 1.0, rw + 2.0, rh + 2.0);
                    cairo_stroke(cr);
                    if (frw > 0 && frh > 0) {
                        if (cfg::health_gradient.load()) {
                            const Rgb top = rgb(static_cast<int>(std::min(255.0, col.r * 255 * 1.25)),
                                                static_cast<int>(std::min(255.0, col.g * 255 * 1.25)),
                                                static_cast<int>(std::min(255.0, col.b * 255 * 1.25)));
                            const Rgb bot = rgb(static_cast<int>(col.r * 255 * 0.65),
                                                static_cast<int>(col.g * 255 * 0.65),
                                                static_cast<int>(col.b * 255 * 0.65));
                            cairo_pattern_t* pat = cairo_pattern_create_linear(frx, fry, frx + frw, fry + frh);
                            cairo_pattern_add_color_stop_rgba(pat, 0.0, top.r, top.g, top.b, op);
                            cairo_pattern_add_color_stop_rgba(pat, 1.0, bot.r, bot.g, bot.b, op);
                            cairo_rectangle(cr, frx, fry, frw, frh);
                            cairo_set_source(cr, pat);
                            cairo_fill(cr);
                            cairo_pattern_destroy(pat);
                        } else {
                            set_color(cr, col, op);
                            cairo_rectangle(cr, frx, fry, frw, frh);
                            cairo_fill(cr);
                        }
                    }
                };
                draw_bar(pos, bw, pct, hc, hop, 0.0);
                if (cfg::health_show_number.load()) {
                    set_mono(cr, 11.0 * ui, false);
                    const std::string hp_s = std::to_string(hp);
                    const double tw = text_width(cr, hp_s);
                    double tx = x - 8.0 * ui - bw - 3.0 * ui - tw;
                    double ty = y + h - h * pct - 2.0 * ui;
                    if (pos == 1) tx = x + w + 8.0 * ui + bw + 3.0 * ui;
                    if (pos == 2) { tx = x + (w - tw) * 0.5; ty = y - 8.0 * ui - bw - 4.0 * ui; }
                    if (pos == 3) { tx = x + (w - tw) * 0.5; ty = y + h + 8.0 * ui + bw + 12.0 * ui; }
                    draw_text_shadow(cr, tx, ty, hp_s, 11.0 * ui, false, hc, 0.95 * hop);
                }
                if (cfg::armor_enabled.load() && box.armor > 0) {
                    const double aw = std::max(2.0, cfg::armor_width_px.load() * ui);
                    const double aop = pct01(cfg::armor_opacity_pct.load());
                    const double extra = bw + 3.0 * ui;
                    const int pos2 = std::clamp(cfg::health_position_index.load(), 0, 3);
                    draw_bar(pos2, aw, std::clamp(box.armor, 0, 100) / 100.0,
                             rgb(77, 195, 255), aop, extra);
                    if (cfg::armor_show_number.load()) {
                        set_mono(cr, 10.0 * ui, false);
                        const std::string ar_s = std::to_string(std::clamp(box.armor, 0, 100));
                        const double tw = text_width(cr, ar_s);
                        double tx = x - 8.0 * ui - extra - aw - 3.0 * ui - tw;
                        double ty = y + 12.0 * ui;
                        if (pos2 == 1) tx = x + w + 8.0 * ui + extra + aw + 3.0 * ui;
                        if (pos2 == 2) { tx = x + (w - tw) * 0.5; ty = y - 8.0 * ui - extra - aw - 4.0 * ui; }
                        if (pos2 == 3) { tx = x + (w - tw) * 0.5; ty = y + h + 8.0 * ui + extra + aw + 12.0 * ui; }
                        draw_text_shadow(cr, tx, ty, ar_s, 10.0 * ui, false, rgb(77, 195, 255),
                                         0.92 * aop);
                    }
                }
            }

            if (cfg::head_circle_enabled.load()) {
                const Rgb hcol_base = esp_palette(cfg::head_color_index.load());
                const Rgb hcol = dim ? esp_dim_color(hcol_base, true) : hcol_base;
                const double hop = pct01(cfg::head_opacity_pct.load());
                const double hr = cfg::head_radius_px.load() * ui;
                const double ht = std::max(1.0, cfg::head_thickness_px.load() * ui);
                double hx = cx, hy = y + hr + 2.0 * ui;
                if (box.bone_valid[6]) {
                    hx = box.bones[6].x;
                    hy = box.bones[6].y;
                }
                if (glow > 0.01) {
                    for (int i = 6; i >= 1; --i) {
                        set_color(cr, hcol, 0.10 * glow * hop * (1.0 - i / 7.0));
                        cairo_set_line_width(cr, ht + i * 1.1 * ui);
                        cairo_arc(cr, hx, hy, hr, 0.0, 6.283185307179586);
                        cairo_stroke(cr);
                    }
                }
                set_color(cr, hcol, hop);
                cairo_set_line_width(cr, ht);
                cairo_arc(cr, hx, hy, hr, 0.0, 6.283185307179586);
                cairo_stroke(cr);
            }

            // Name / weapon / distance text.
            if (cfg::names_enabled.load() && !box.name.empty()) {
                const double font_px = std::max(9.0, cfg::name_font_px.load() * ui);
                set_mono(cr, font_px, false);
                const double nw = text_width(cr, box.name);
                const Rgb nc = esp_palette(cfg::name_color_index.load());
                double ny = y - 6.0 * ui;
                if (cfg::esp_distance.load()) ny -= font_px + 2.0 * ui;
                draw_text_shadow(cr, x + (w - nw) * 0.5, ny, box.name, font_px, false, nc,
                                 0.95 * pct01(cfg::name_opacity_pct.load()));
            }
            if (cfg::weapons_enabled.load() && !box.weapon.empty()) {
                set_mono(cr, 10.0 * ui, false);
                const double ww = text_width(cr, box.weapon);
                const Rgb wc = esp_palette(cfg::weapon_color_index.load());
                draw_text_shadow(cr, x + (w - ww) * 0.5, y + h + 14.0 * ui, box.weapon,
                                 10.0 * ui, false, wc,
                                 0.95 * pct01(cfg::weapon_opacity_pct.load()));
            }
            if (cfg::esp_distance.load()) {
                char buf[32];
                if (cfg::distance_format_index.load() == 1) {
                    std::snprintf(buf, sizeof(buf), "%.0f ft",
                                  static_cast<double>(box.distance_m * 3.2808399f));
                } else {
                    std::snprintf(buf, sizeof(buf), "%.0f m", static_cast<double>(box.distance_m));
                }
                set_mono(cr, 10.0 * ui, false);
                const double dw = text_width(cr, buf);
                const Rgb dc = esp_palette(cfg::distance_color_index.load());
                double dy = y - 6.0 * ui;
                if (!cfg::names_enabled.load() || box.name.empty()) dy = y - 6.0 * ui;
                draw_text_shadow(cr, x + (w - dw) * 0.5, dy, buf, 10.0 * ui, false, dc,
                                 0.95 * pct01(cfg::distance_opacity_pct.load()));
            }
        }

        // Off-screen arrows.
        if (cfg::arrows_enabled.load()) {
            const Rgb ac_base = esp_palette(cfg::arrow_color_index.load());
            const double aop = pct01(cfg::arrows_opacity_pct.load());
            const double size = std::max(4.0, cfg::arrows_size_px.load() * ui);
            for (const OffscreenArrow& arrow : frame.arrows) {
                if (arrow.teammate && cfg::team_check.load()) continue;
                const Rgb ac = arrow.teammate ? esp_palette(1) : ac_base;
                const double len = std::sqrt(arrow.dir_x * arrow.dir_x + arrow.dir_y * arrow.dir_y);
                if (!std::isfinite(len) || len < 1e-4) continue;
                const double dx = arrow.dir_x / len, dy = arrow.dir_y / len;
                const double cx = sw * 0.5, cy = sh * 0.5;
                const double margin = 36.0 * ui;
                const double half_w = std::max(10.0, sw * 0.5 - margin);
                const double half_h = std::max(10.0, sh * 0.5 - margin);
                double dist = 1e9;
                if (std::fabs(dx) > 1e-5) dist = std::min(dist, half_w / std::fabs(dx));
                if (std::fabs(dy) > 1e-5) dist = std::min(dist, half_h / std::fabs(dy));
                const double px = cx + dx * dist, py = cy + dy * dist;
                const double perp_x = -dy, perp_y = dx;
                const double tx = px + dx * size, ty = py + dy * size;
                const double base_x = px - dx * size * 0.35, base_y = py - dy * size * 0.35;
                const double b1x = base_x + perp_x * size * 0.55, b1y = base_y + perp_y * size * 0.55;
                const double b2x = base_x - perp_x * size * 0.55, b2y = base_y - perp_y * size * 0.55;
                auto tri = [&](double grow, const Rgb& c, double a) {
                    const double gx = (tx + b1x + b2x) / 3.0, gy = (ty + b1y + b2y) / 3.0;
                    auto g = [&](double vx, double vy, double& ox, double& oy) {
                        ox = gx + (vx - gx) * grow;
                        oy = gy + (vy - gy) * grow;
                    };
                    double ax, ay, bx2, by2, cx2, cy2;
                    g(tx, ty, ax, ay); g(b1x, b1y, bx2, by2); g(b2x, b2y, cx2, cy2);
                    set_color(cr, c, a);
                    cairo_move_to(cr, ax, ay);
                    cairo_line_to(cr, bx2, by2);
                    cairo_line_to(cr, cx2, cy2);
                    cairo_close_path(cr);
                    cairo_fill(cr);
                };
                if (glow > 0.01) {
                    for (int i = 6; i >= 1; --i) {
                        tri(1.0 + (cfg::glow_spread_px.load() * ui * i) / std::max(6.0, size * 5.0),
                            cfg::glow_gradient.load() && i > 3 ? esp_palette(2) : ac,
                            0.13 * glow * aop * (1.0 - i / 7.0));
                    }
                }
                tri(1.0, ac, 0.96 * aop);
                if (cfg::arrows_show_distance.load()) {
                    char dbuf[32];
                    if (cfg::distance_format_index.load() == 1) {
                        std::snprintf(dbuf, sizeof(dbuf), "%.0f ft",
                                      static_cast<double>(arrow.distance_m * 3.2808399f));
                    } else {
                        std::snprintf(dbuf, sizeof(dbuf), "%.0f m",
                                      static_cast<double>(arrow.distance_m));
                    }
                    set_mono(cr, 11.0 * ui, false);
                    const double tw = text_width(cr, dbuf);
                    draw_text_shadow(cr,
                                     std::clamp(px - dx * (size + 10.0 * ui) - tw * 0.5, 2.0,
                                                sw - tw - 2.0),
                                     std::clamp(py - dy * (size + 10.0 * ui) + 4.0 * ui, 4.0,
                                                sh - 4.0),
                                     dbuf, 11.0 * ui, false, ac, 0.95 * aop);
                }
            }
        }
    }
    if (cfg::esp_crosshair.load()) draw_crosshair(cr, sw, sh, ui);
}

struct WatermarkPlate {
    double x = 0;
    double y = 0;
    double w = 0;
    double h = 0;
    double opacity = 1.0;
};

WatermarkPlate watermark_plate(cairo_t* cr, const OverlayFrame& frame, double sw,
                               double sh, double ui) {
    WatermarkPlate plate;
    const std::string line = watermark_line(frame);
    set_mono(cr, 10.0 * ui, false);
    const double line_w = text_width(cr, line);
    set_brand_font(cr, 13.0 * ui);
    std::string brand = cfg::watermark_text();
    if (brand.empty()) brand = "x3d://cs2";
    const double brand_w = text_width(cr, brand);
    plate.w = std::max(150.0 * ui, 22.0 * ui + std::max(line_w, brand_w));
    plate.h = 36.0 * ui;

    int pos = cfg::watermark_pos.load();
    if (pos < 0 || pos > 3) pos = 0;
    plate.x = (pos == 1 || pos == 3) ? sw - 16.0 * ui - plate.w : 16.0 * ui;
    plate.y = (pos >= 2) ? sh - 16.0 * ui - plate.h : 16.0 * ui;

    plate.opacity = cfg::watermark_opacity();
    return plate;
}

void draw_watermark(cairo_t* cr, const OverlayFrame& frame, double sw, double sh,
                    double ui) {
    if (!cfg::watermark.load()) return;
    const WatermarkPlate plate = watermark_plate(cr, frame, sw, sh, ui);
    const double x = plate.x;
    const double y = plate.y;
    const double plate_w = plate.w;
    const double plate_h = plate.h;
    const double op = plate.opacity;
    const std::string line = watermark_line(frame);

    cairo_rectangle(cr, x, y, plate_w, plate_h);
    set_color(cr, rgb(8, 3, 3), 0.68 * op);
    cairo_fill(cr);
    cairo_set_line_width(cr, 1.0);
    set_color(cr, kRed, 0.76 * op);
    cairo_rectangle(cr, x + 0.5, y + 0.5, plate_w - 1.0, plate_h - 1.0);
    cairo_stroke(cr);
    cairo_rectangle(cr, x, y, 3.0 * ui, plate_h);
    set_color(cr, kRed, 0.94 * op);
    cairo_fill(cr);

    set_brand_font(cr, 13.0 * ui);
    const Rgb wm_accent = watermark_accent();
    std::string brand = cfg::watermark_text();
    if (brand.empty()) brand = "x3d://cs2";
    set_color(cr, wm_accent, 0.96 * op);
    draw_text_at(cr, x + 10.0 * ui, y + 14.0 * ui, brand);
    set_mono(cr, 10.0 * ui, false);
    set_color(cr, kWhite, 0.9 * op);
    draw_text_at(cr, x + 10.0 * ui, y + 28.0 * ui, line);
}

// ---------------------------------------------------------------------------
// X11 overlay
// ---------------------------------------------------------------------------


std::mutex g_mutex;
OverlayFrame g_frame;
std::atomic<bool> g_running{false};
std::atomic<int> g_screen_w{0};
std::atomic<int> g_screen_h{0};
std::atomic<unsigned long> g_target_pid{0};
// Allocated on the heap so process exit while the injected library is still
// loaded cannot run ~thread() on a joinable worker and call terminate().
std::thread* g_worker = nullptr;

int ignore_x_error(Display*, XErrorEvent*) { return 0; }

std::string lower_ascii(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}


std::mutex g_init_mutex;
std::condition_variable g_init_cv;
bool g_init_done = false;
bool g_init_ok = false;

void set_property(Display* dpy, Window win, const char* name, const char* value) {
    const Atom prop = XInternAtom(dpy, name, False);
    const Atom type = XInternAtom(dpy, "UTF8_STRING", False);
    XChangeProperty(dpy, win, prop, type, 8, PropModeReplace,
                    reinterpret_cast<const unsigned char*>(value),
                    static_cast<int>(std::strlen(value)));
}

void destroy_buffers(LinuxOverlay& o) {
    if (o.cr) {
        cairo_destroy(o.cr);
        o.cr = nullptr;
    }
    if (o.surface) {
        cairo_surface_destroy(o.surface);
        o.surface = nullptr;
    }
    if (o.pixmap) {
        XFreePixmap(o.dpy, o.pixmap);
        o.pixmap = 0;
    }
}

bool create_buffers(LinuxOverlay& o) {
    destroy_buffers(o);
    o.pixmap = XCreatePixmap(o.dpy, o.win, static_cast<unsigned int>(o.width),
                             static_cast<unsigned int>(o.height),
                             static_cast<unsigned int>(o.depth));
    if (!o.pixmap) return false;
    o.surface = cairo_xlib_surface_create(o.dpy, o.pixmap, o.visual, o.width, o.height);
    if (cairo_surface_status(o.surface) != CAIRO_STATUS_SUCCESS) {
        destroy_buffers(o);
        return false;
    }
    o.cr = cairo_create(o.surface);
    if (cairo_status(o.cr) != CAIRO_STATUS_SUCCESS) {
        destroy_buffers(o);
        return false;
    }
    // Crisp, grid-fitted text instead of the default fuzzy antialiasing.
    cairo_font_options_t* font_opts = cairo_font_options_create();
    cairo_font_options_set_antialias(font_opts, CAIRO_ANTIALIAS_GRAY);
    cairo_font_options_set_hint_style(font_opts, CAIRO_HINT_STYLE_FULL);
    cairo_font_options_set_hint_metrics(font_opts, CAIRO_HINT_METRICS_ON);
    cairo_set_font_options(o.cr, font_opts);
    cairo_font_options_destroy(font_opts);
    return true;
}

void update_input_shape(LinuxOverlay& o) {
    if (!o.dpy || !o.win) return;
    if (!o.menu_open) {
        XShapeCombineMask(o.dpy, o.win, ShapeInput, 0, 0, None, ShapeSet);
    } else {
        // While the menu is open the overlay accepts pointer input over the
        // whole window; clicks outside the panel are ignored by the menu and
        // never reach CS2.
        XRectangle rect{};
        rect.x = 0;
        rect.y = 0;
        rect.width = static_cast<unsigned short>(std::max(1, o.width));
        rect.height = static_cast<unsigned short>(std::max(1, o.height));
        XShapeCombineRectangles(o.dpy, o.win, ShapeInput, 0, 0, &rect, 1, ShapeSet,
                                Unsorted);
    }
    XFlush(o.dpy);
}

bool menu_buttons_released(LinuxOverlay& o) {
    if (!o.dpy || !o.win) return true;
    Window root_ret = 0, child_ret = 0;
    int rx = 0, ry = 0, wx = 0, wy = 0;
    unsigned int mask = 0;
    if (XQueryPointer(o.dpy, o.win, &root_ret, &child_ret, &rx, &ry, &wx, &wy, &mask)) {
        if (mask & (Button1Mask | Button2Mask | Button3Mask | Button4Mask | Button5Mask)) {
            return false;
        }
    }
    char keys[32] = {};
    XQueryKeymap(o.dpy, keys);
    auto down = [&](KeyCode code) {
        if (code == 0) return false;
        return (keys[code / 8] & (1 << (code % 8))) != 0;
    };
    return !down(o.key_escape) && !down(o.key_insert) && !down(o.key_end);
}

void release_menu_input(LinuxOverlay& o, bool force) {
    if (!o.dpy) return;
    if (!force && !menu_buttons_released(o)) return;
    if (o.pointer_grabbed) {
        XUngrabPointer(o.dpy, CurrentTime);
        o.pointer_grabbed = false;
    }
    if (o.keyboard_grabbed) {
        XUngrabKeyboard(o.dpy, CurrentTime);
        o.keyboard_grabbed = false;
    }
    XFlush(o.dpy);
}

void update_menu_input_grab(LinuxOverlay& o, double now) {
    if (!o.dpy || !o.win) return;
    if (!o.menu_open) {
        // Keep the grab briefly while the mouse button / ESC is still held so
        // the closing click or ESC release never leaks into CS2.
        release_menu_input(o, false);
        return;
    }
    if (o.pointer_grabbed && o.keyboard_grabbed) return;
    if (now < o.grab_retry_at) return;
    if (!o.pointer_grabbed) {
        const int rc = XGrabPointer(o.dpy, o.win, False,
                                    PointerMotionMask | ButtonPressMask | ButtonReleaseMask,
                                    GrabModeAsync, GrabModeAsync, None, o.cur_default,
                                    CurrentTime);
        if (rc == GrabSuccess) o.pointer_grabbed = true;
    }
    if (!o.keyboard_grabbed) {
        const int rc = XGrabKeyboard(o.dpy, o.win, False, GrabModeAsync, GrabModeAsync,
                                     CurrentTime);
        if (rc == GrabSuccess) o.keyboard_grabbed = true;
    }
    if (!o.pointer_grabbed || !o.keyboard_grabbed) o.grab_retry_at = now + 0.15;
    XFlush(o.dpy);
}

void remember_menu_pos(LinuxOverlay& o) {
    cfg::menu_pos_x.store(static_cast<int>(std::lround(o.menu_x)));
    cfg::menu_pos_y.store(static_cast<int>(std::lround(o.menu_y)));
}

void center_menu(LinuxOverlay& o) {
    const int saved_x = cfg::menu_pos_x.load();
    const int saved_y = cfg::menu_pos_y.load();
    if (saved_x >= 0 && saved_y >= 0) {
        o.menu_x = saved_x;
        o.menu_y = saved_y;
        o.menu_pos_user_set = true;
    } else {
        o.menu_x = std::round((o.width - o.layout.w) * 0.5);
        o.menu_y = std::round((o.height - o.layout.h) * 0.5);
        o.menu_pos_user_set = false;
    }
    o.menu_x = std::clamp(o.menu_x, 0.0, std::max(0.0, o.width - o.layout.w));
    o.menu_y = std::clamp(o.menu_y, 0.0, std::max(0.0, o.height - o.layout.h));
    if (o.menu_pos_user_set) remember_menu_pos(o);
}

void finish_text_edit(LinuxOverlay& o);
void end_search_edit(LinuxOverlay& o);

void set_menu_open(LinuxOverlay& o, bool open) {
    if (o.menu_open == open) return;
    o.menu_open = open;
    if (open) {
        center_menu(o);
        XRaiseWindow(o.dpy, o.win);
        o.grab_retry_at = 0.0;
        update_menu_input_grab(o, seconds_now());
    } else {
        if (o.editing_text) finish_text_edit(o);
        if (o.editing_search) end_search_edit(o);
        o.hover_close = false;
        o.hover_panic = false;
        o.hover_search = 0;
        o.hover_tab = -1;
        o.hover_card = -1;
        o.hover_toggle_card = -1;
        o.hover_plus_card = -1;
        o.hover_profile = -1;
        o.dragging = false;
        o.resize_zone = 0;
        o.slider_card = -1;
        o.slider_option = -1;
        o.hover_zone = 0;
        // Pointer/keyboard grab is released by update_menu_input_grab once
        // buttons/keys are up.
    }
    update_input_shape(o);
}

void recompute_layout(LinuxOverlay& o) {
    const double old_w = o.layout.w;
    const double old_h = o.layout.h;
    o.layout = compute_layout(o.ui, o.width, o.height, &o.search_query);
    if (cfg::menu_w.load() > 0 && cfg::menu_h.load() > 0) {
        const int min_w = static_cast<int>(std::ceil(o.layout.min_w));
        const int min_h = static_cast<int>(std::ceil(o.layout.min_h));
        const int max_w = std::max(min_w, o.width);
        const int max_h = std::max(min_h, o.height);
        const int cw = std::clamp(cfg::menu_w.load(), min_w, max_w);
        const int ch = std::clamp(cfg::menu_h.load(), min_h, max_h);
        if (cw != cfg::menu_w.load() || ch != cfg::menu_h.load()) {
            cfg::menu_w.store(cw);
            cfg::menu_h.store(ch);
            o.layout = compute_layout(o.ui, o.width, o.height, &o.search_query);
        }
    }
    if (old_w > 0.0 && old_h > 0.0 && (old_w != o.layout.w || old_h != o.layout.h)) {
        o.menu_x = std::clamp(o.menu_x, 0.0, std::max(0.0, o.width - o.layout.w));
        o.menu_y = std::clamp(o.menu_y, 0.0, std::max(0.0, o.height - o.layout.h));
    }
    o.settings_scroll = std::clamp(o.settings_scroll, 0.0, o.layout.max_scroll);
    if (!o.layout.filtered_cards.empty()) {
        o.kb_card = std::clamp(o.kb_card, 0, static_cast<int>(o.layout.filtered_cards.size()) - 1);
    } else {
        o.kb_card = 0;
    }
}

bool resize_overlay(LinuxOverlay& o, int width, int height) {
    if (width <= 0 || height <= 0) return false;
    if (width == o.width && height == o.height && o.pixmap) return true;
    o.width = width;
    o.height = height;
    o.ui = std::clamp(static_cast<double>(height) / 1080.0, 1.0, 2.5);
    recompute_layout(o);
    XMoveResizeWindow(o.dpy, o.win, 0, 0, static_cast<unsigned int>(width),
                      static_cast<unsigned int>(height));
    if (!create_buffers(o)) return false;
    center_menu(o);
    update_input_shape(o);
    g_screen_w.store(width);
    g_screen_h.store(height);
    return true;
}

unsigned long window_pid(Display* dpy, Window win) {
    Atom pid_atom = XInternAtom(dpy, "_NET_WM_PID", True);
    if (pid_atom == None) return 0;
    Atom actual_type = None;
    int actual_format = 0;
    unsigned long nitems = 0;
    unsigned long bytes_after = 0;
    unsigned char* prop = nullptr;
    if (XGetWindowProperty(dpy, win, pid_atom, 0, 1, False, XA_CARDINAL, &actual_type,
                           &actual_format, &nitems, &bytes_after, &prop) != Success) {
        return 0;
    }
    unsigned long value = 0;
    if (prop && actual_format == 32 && nitems >= 1) {
        value = static_cast<unsigned long*>(static_cast<void*>(prop))[0];
    }
    if (prop) XFree(prop);
    return value;
}

bool window_looks_like_game(Display* dpy, Window win) {
    XClassHint hint{};
    bool match = false;
    if (XGetClassHint(dpy, win, &hint)) {
        std::string combined;
        if (hint.res_name) combined += lower_ascii(hint.res_name) + " ";
        if (hint.res_class) combined += lower_ascii(hint.res_class);
        if (hint.res_name) XFree(hint.res_name);
        if (hint.res_class) XFree(hint.res_class);
        if (combined.find("x3d") == std::string::npos &&
            (combined.find("cs2") != std::string::npos ||
             combined.find("counter-strike") != std::string::npos ||
             combined.find("counterstrike") != std::string::npos)) {
            match = true;
        }
    }
    if (!match) {
        Atom net_name = XInternAtom(dpy, "_NET_WM_NAME", True);
        if (net_name != None) {
            Atom actual_type = None;
            int actual_format = 0;
            unsigned long nitems = 0;
            unsigned long bytes_after = 0;
            unsigned char* prop = nullptr;
            if (XGetWindowProperty(dpy, win, net_name, 0, 128, False, AnyPropertyType,
                                   &actual_type, &actual_format, &nitems, &bytes_after,
                                   &prop) == Success && prop && actual_format == 8) {
                std::string title = lower_ascii(
                    std::string(reinterpret_cast<char*>(prop), static_cast<std::size_t>(nitems)));
                if (title.find("x3d") == std::string::npos &&
                    (title.find("counter-strike") != std::string::npos ||
                     title.find("counterstrike") != std::string::npos ||
                     title.find("cs2") != std::string::npos)) {
                    match = true;
                }
            }
            if (prop) XFree(prop);
        }
    }
    return match;
}

void scan_game_windows(Display* dpy, Window parent, Window exclude, unsigned long target_pid,
                       int depth, Window& best, unsigned long long& best_score) {
    if (depth > 6) return;
    Window root_return = 0;
    Window parent_return = 0;
    Window* children = nullptr;
    unsigned int count = 0;
    if (!XQueryTree(dpy, parent, &root_return, &parent_return, &children, &count) || !children) {
        if (children) XFree(children);
        return;
    }
    for (unsigned int i = 0; i < count; ++i) {
        Window win = children[i];
        if (win == exclude || win == None) continue;
        XWindowAttributes attrs{};
        if (XGetWindowAttributes(dpy, win, &attrs)) {
            if (attrs.width >= 160 && attrs.height >= 120 &&
                attrs.map_state == IsViewable) {
                const unsigned long pid = window_pid(dpy, win);
                const bool pid_match = target_pid != 0 && pid == target_pid;
                const bool game_match = window_looks_like_game(dpy, win);
                if (pid_match || game_match) {
                    const unsigned long long area =
                        static_cast<unsigned long long>(attrs.width) *
                        static_cast<unsigned long long>(attrs.height);
                    // A matching process id always wins over a class/name-only hit;
                    // prefer the biggest surface among equal matches.
                    const unsigned long long score =
                        (pid_match ? (1ULL << 62) : 0ULL) + area;
                    if (score > best_score) {
                        best_score = score;
                        best = win;
                    }
                }
            }
        }
        // Window managers often reparent the game client into a frame window,
        // so look inside the top-level windows as well.
        scan_game_windows(dpy, win, exclude, target_pid, depth + 1, best, best_score);
    }
    XFree(children);
}

Window find_game_window(Display* dpy, Window root, Window exclude, unsigned long target_pid) {
    Window best = 0;
    unsigned long long best_score = 0;
    scan_game_windows(dpy, root, exclude, target_pid, 0, best, best_score);
    return best;
}

bool embed_in_game_window(LinuxOverlay& o, Window game) {
    if (!o.dpy || !o.win || !game) return false;
    o.game_win = game;
    o.embedded = true;
    XReparentWindow(o.dpy, o.win, game, 0, 0);

    XWindowAttributes attrs{};
    if (!XGetWindowAttributes(o.dpy, game, &attrs)) return false;
    if (attrs.width <= 0 || attrs.height <= 0) return false;
    o.width = attrs.width;
    o.height = attrs.height;
    o.ui = std::clamp(static_cast<double>(o.height) / 1080.0, 1.0, 2.5);
    recompute_layout(o);
    XMoveResizeWindow(o.dpy, o.win, 0, 0, static_cast<unsigned int>(o.width),
                      static_cast<unsigned int>(o.height));
    if (!create_buffers(o)) return false;
    center_menu(o);
    update_input_shape(o);
    g_screen_w.store(o.width);
    g_screen_h.store(o.height);
    XMapRaised(o.dpy, o.win);
    XFlush(o.dpy);
    return true;
}

void detach_to_root(LinuxOverlay& o) {
    if (!o.dpy || !o.win) return;
    o.embedded = false;
    o.game_win = 0;
    XReparentWindow(o.dpy, o.win, o.root, 0, 0);
    XWindowAttributes root_attrs{};
    if (XGetWindowAttributes(o.dpy, o.root, &root_attrs) && root_attrs.width > 0 &&
        root_attrs.height > 0) {
        o.width = root_attrs.width;
        o.height = root_attrs.height;
        o.ui = std::clamp(static_cast<double>(o.height) / 1080.0, 1.0, 2.5);
        recompute_layout(o);
        XMoveResizeWindow(o.dpy, o.win, 0, 0, static_cast<unsigned int>(o.width),
                          static_cast<unsigned int>(o.height));
        if (create_buffers(o)) {
            center_menu(o);
            update_input_shape(o);
            g_screen_w.store(o.width);
            g_screen_h.store(o.height);
        }
    }
    XMapRaised(o.dpy, o.win);
    XFlush(o.dpy);
}

bool follow_game_window(LinuxOverlay& o) {
    if (!o.dpy || !o.win) return false;
    const unsigned long target_pid = g_target_pid.load();
    Window current = o.game_win;
    bool valid = false;
    if (current) {
        XWindowAttributes attrs{};
        valid = XGetWindowAttributes(o.dpy, current, &attrs) && attrs.width > 0 && attrs.height > 0;
        if (valid && !o.embedded) valid = false;
    }
    if (!valid) {
        current = find_game_window(o.dpy, o.root, o.win, target_pid);
        if (current) return embed_in_game_window(o, current);
        if (o.embedded) {
            detach_to_root(o);
            return true;
        }
        return false;
    }

    XWindowAttributes attrs{};
    if (!XGetWindowAttributes(o.dpy, current, &attrs)) return false;
    if (attrs.width <= 0 || attrs.height <= 0) return false;
    if (attrs.width != o.width || attrs.height != o.height) {
        return resize_overlay(o, attrs.width, attrs.height);
    }
    return false;
}

bool create_overlay(LinuxOverlay& o) {
    o.dpy = XOpenDisplay(nullptr);
    if (!o.dpy) return false;
    o.prev_error_handler = XSetErrorHandler(ignore_x_error);

    o.screen = DefaultScreen(o.dpy);
    o.root = RootWindow(o.dpy, o.screen);

    int shape_event = 0, shape_error = 0;
    if (!XShapeQueryExtension(o.dpy, &shape_event, &shape_error)) {
        XCloseDisplay(o.dpy);
        o.dpy = nullptr;
        return false;
    }

    XVisualInfo vinfo{};
    if (!XMatchVisualInfo(o.dpy, o.screen, 32, TrueColor, &vinfo)) {
        XCloseDisplay(o.dpy);
        o.dpy = nullptr;
        return false;
    }
    o.visual = vinfo.visual;
    o.depth = vinfo.depth;
    o.colormap = XCreateColormap(o.dpy, o.root, o.visual, AllocNone);

    XWindowAttributes root_attrs{};
    XGetWindowAttributes(o.dpy, o.root, &root_attrs);
    o.width = root_attrs.width;
    o.height = root_attrs.height;
    o.ui = std::clamp(static_cast<double>(o.height) / 1080.0, 1.0, 2.5);
    recompute_layout(o);
    center_menu(o);

    XSetWindowAttributes attrs{};
    attrs.colormap = o.colormap;
    attrs.background_pixel = 0;
    attrs.border_pixel = 0;
    attrs.override_redirect = True;
    attrs.event_mask = ExposureMask | PointerMotionMask | ButtonPressMask |
                       ButtonReleaseMask | LeaveWindowMask | StructureNotifyMask |
                       KeyPressMask;
    o.win = XCreateWindow(o.dpy, o.root, 0, 0, static_cast<unsigned int>(o.width),
                          static_cast<unsigned int>(o.height), 0, o.depth, InputOutput,
                          o.visual,
                          CWColormap | CWBackPixel | CWBorderPixel | CWOverrideRedirect |
                              CWEventMask,
                          &attrs);
    if (!o.win) {
        XCloseDisplay(o.dpy);
        o.dpy = nullptr;
        return false;
    }

    XStoreName(o.dpy, o.win, "x3d://cs2 overlay");
    XClassHint class_hint{};
    class_hint.res_name = const_cast<char*>("x3d-overlay");
    class_hint.res_class = const_cast<char*>("x3d");
    XSetClassHint(o.dpy, o.win, &class_hint);
    set_property(o.dpy, o.win, "_NET_WM_NAME", "x3d://cs2 overlay");
    const unsigned long pid = static_cast<unsigned long>(getpid());
    XChangeProperty(o.dpy, o.win, XInternAtom(o.dpy, "_NET_WM_PID", False), XA_CARDINAL, 32,
                    PropModeReplace, reinterpret_cast<const unsigned char*>(&pid), 1);
    const Atom type_utility = XInternAtom(o.dpy, "_NET_WM_WINDOW_TYPE_UTILITY", False);
    XChangeProperty(o.dpy, o.win, XInternAtom(o.dpy, "_NET_WM_WINDOW_TYPE", False),
                    XA_ATOM, 32, PropModeReplace,
                    reinterpret_cast<const unsigned char*>(&type_utility), 1);
    const Atom state_above = XInternAtom(o.dpy, "_NET_WM_STATE_ABOVE", False);
    XChangeProperty(o.dpy, o.win, XInternAtom(o.dpy, "_NET_WM_STATE", False), XA_ATOM, 32,
                    PropModeReplace, reinterpret_cast<const unsigned char*>(&state_above), 1);

    o.cursor = XCreateFontCursor(o.dpy, XC_left_ptr);
    o.cur_default = o.cursor;
    o.cur_h = XCreateFontCursor(o.dpy, XC_sb_h_double_arrow);
    o.cur_v = XCreateFontCursor(o.dpy, XC_sb_v_double_arrow);
    o.cur_diag1 = XCreateFontCursor(o.dpy, XC_top_left_corner);
    o.cur_diag2 = XCreateFontCursor(o.dpy, XC_top_right_corner);
    XDefineCursor(o.dpy, o.win, o.cursor);

    o.gc = XCreateGC(o.dpy, o.win, 0, nullptr);
    XSetGraphicsExposures(o.dpy, o.gc, False);

    if (!create_buffers(o)) {
        XFreeGC(o.dpy, o.gc);
        XDestroyWindow(o.dpy, o.win);
        XCloseDisplay(o.dpy);
        o.dpy = nullptr;
        return false;
    }

    o.key_insert = XKeysymToKeycode(o.dpy, XK_Insert);
    o.key_escape = XKeysymToKeycode(o.dpy, XK_Escape);
    o.key_end = XKeysymToKeycode(o.dpy, XK_End);
    o.key_up = XKeysymToKeycode(o.dpy, XK_Up);
    o.key_down = XKeysymToKeycode(o.dpy, XK_Down);
    o.key_return = XKeysymToKeycode(o.dpy, XK_Return);
    o.key_w = XKeysymToKeycode(o.dpy, XK_w);
    o.key_a = XKeysymToKeycode(o.dpy, XK_a);
    o.key_s = XKeysymToKeycode(o.dpy, XK_s);
    o.key_d = XKeysymToKeycode(o.dpy, XK_d);
    o.key_space = XKeysymToKeycode(o.dpy, XK_space);
    o.key_shift_l = XKeysymToKeycode(o.dpy, XK_Shift_L);
    o.key_shift_r = XKeysymToKeycode(o.dpy, XK_Shift_R);
    o.key_ctrl_l = XKeysymToKeycode(o.dpy, XK_Control_L);
    o.key_ctrl_r = XKeysymToKeycode(o.dpy, XK_Control_R);

    o.menu_open = true;
    update_input_shape(o);
    XMapRaised(o.dpy, o.win);
    XFlush(o.dpy);
    g_screen_w.store(o.width);
    g_screen_h.store(o.height);

    // If CS2's window already exists, reparent the overlay into it so the
    // menu/ESP render as part of the game window rather than a desktop window.
    const unsigned long target_pid = g_target_pid.load();
    if (Window game = find_game_window(o.dpy, o.root, o.win, target_pid)) {
        embed_in_game_window(o, game);
    }
    return true;
}

void cleanup_overlay(LinuxOverlay& o) {
    if (!o.dpy) return;
    if (o.pointer_grabbed) {
        XUngrabPointer(o.dpy, CurrentTime);
        o.pointer_grabbed = false;
    }
    if (o.keyboard_grabbed || o.editing_text || o.editing_search) {
        XUngrabKeyboard(o.dpy, CurrentTime);
        o.keyboard_grabbed = false;
    }
    destroy_buffers(o);
    if (o.gc) XFreeGC(o.dpy, o.gc);
    // o.cursor aliases o.cur_default: free each cursor resource exactly once.
    Cursor cursors[5] = {o.cur_default, o.cur_h, o.cur_v, o.cur_diag1, o.cur_diag2};
    for (int i = 0; i < 5; ++i) {
        if (!cursors[i]) continue;
        bool duplicate = false;
        for (int j = 0; j < i; ++j) {
            if (cursors[j] == cursors[i]) duplicate = true;
        }
        if (!duplicate) XFreeCursor(o.dpy, cursors[i]);
    }
    if (o.cursor && o.cursor != o.cur_default) XFreeCursor(o.dpy, o.cursor);
    o.cursor = 0;
    o.cur_default = o.cur_h = o.cur_v = o.cur_diag1 = o.cur_diag2 = 0;
    if (o.win) XDestroyWindow(o.dpy, o.win);
    if (o.colormap) XFreeColormap(o.dpy, o.colormap);
    if (o.prev_error_handler) XSetErrorHandler(o.prev_error_handler);
    XCloseDisplay(o.dpy);
    o.dpy = nullptr;
    g_screen_w.store(0);
    g_screen_h.store(0);
}

int hit_tab(const LinuxOverlay& o, double local_x, double local_y) {
    for (std::size_t i = 0; i < o.layout.tabs.size(); ++i) {
        if (o.layout.tabs[i].contains(local_x, local_y)) return static_cast<int>(i);
    }
    return -1;
}

void select_tab(LinuxOverlay& o, int tab) {
    if (tab < 0 || tab >= cfg::kUiTabCount) return;
    if (cfg::current_tab() == tab) return;
    cfg::active_tab.store(tab);
    o.settings_scroll = 0.0;
    o.hover_card = -1;
    o.hover_toggle_card = -1;
    o.hover_plus_card = -1;
    o.hover_row = -1;
    o.kb_card = 0;
    o.hover_tab = tab;
    o.tab_switch_at = seconds_now();
    o.search_query.clear();
    o.editing_search = false;
    recompute_layout(o);
    update_input_shape(o);
}

const MenuLayout::CardLayout* card_layout_at(const LinuxOverlay& o, double lx, double ly,
                                             double* content_y = nullptr) {
    const Rect& cv = o.layout.content_view;
    if (!cv.contains(lx, ly)) return nullptr;
    const double cy = ly - cv.y + o.settings_scroll;
    if (content_y) *content_y = cy;
    for (const MenuLayout::CardLayout& cl : o.layout.cards) {
        const Rect& r = cl.rect;
        if (lx >= r.x && lx < r.x + r.w && cy >= r.y && cy < r.y + r.h) return &cl;
    }
    return nullptr;
}

bool hit_card_option(const LinuxOverlay& o, double lx, double ly, int& out_filtered,
                     int& out_opt, int& out_card_index) {
    const auto all_cards = cfg::ui_cards();
    double cy = 0.0;
    const MenuLayout::CardLayout* cl = card_layout_at(o, lx, ly, &cy);
    if (!cl || !cl->expanded || cl->locked) return false;
    if (cl->card_index < 0 || cl->card_index >= static_cast<int>(all_cards.size())) return false;
    const cfg::UiCard& card = all_cards[static_cast<std::size_t>(cl->card_index)];
    for (std::size_t oi = 0; oi < card.options.size(); ++oi) {
        const Rect rr = card_option_rect(o.layout, *cl, static_cast<int>(oi));
        if (lx >= rr.x && lx < rr.x + rr.w && cy >= rr.y && cy < rr.y + rr.h) {
            out_filtered = cl->filtered_index;
            out_opt = static_cast<int>(oi);
            out_card_index = cl->card_index;
            return true;
        }
    }
    return false;
}

void option_slider_track(const MenuLayout& layout, const MenuLayout::CardLayout& cl,
                         int opt_index, double& track_x, double& track_w) {
    const Rect rr = card_option_rect(layout, cl, opt_index);
    const double label_gap = std::min(rr.w * 0.46, 128.0 * layout.ui);
    const double val_w = 48.0 * layout.ui;
    track_x = rr.x + label_gap;
    track_w = std::max(18.0 * layout.ui, rr.w - label_gap - val_w - 8.0 * layout.ui);
}

int hit_profile(const LinuxOverlay& o, double lx, double ly) {
    for (std::size_t i = 0; i < o.layout.profile_rows.size(); ++i) {
        if (o.layout.profile_rows[i].contains(lx, ly)) return static_cast<int>(i);
    }
    return -1;
}

// Which edge/corner of the panel is under the cursor (0 = none).
int resize_zone_at(const LinuxOverlay& o, double lx, double ly) {
    const double edge = 9.0 * o.layout.ui;
    if (lx < -edge || ly < -edge || lx > o.layout.w + edge || ly > o.layout.h + edge) {
        return 0;
    }
    int zone = 0;
    if (lx <= edge) zone |= 1;
    if (lx >= o.layout.w - edge) zone |= 2;
    if (ly <= edge) zone |= 4;
    if (ly >= o.layout.h - edge) zone |= 8;
    return zone;
}

void update_resize_cursor(LinuxOverlay& o, int zone) {
    if (zone == o.cursor_zone || !o.dpy || !o.win) return;
    o.cursor_zone = zone;
    Cursor cursor = o.cur_default;
    if (zone == 1 || zone == 2) {
        cursor = o.cur_h;
    } else if (zone == 4 || zone == 8) {
        cursor = o.cur_v;
    } else if (zone == (1 | 4) || zone == (2 | 8)) {
        cursor = o.cur_diag1;
    } else if (zone == (2 | 4) || zone == (1 | 8)) {
        cursor = o.cur_diag2;
    }
    if (cursor) XDefineCursor(o.dpy, o.win, cursor);
}

void release_keyboard_if_idle(LinuxOverlay& o) {
    if (!o.menu_open && !o.editing_text && !o.editing_search && !o.keyboard_grabbed &&
        o.dpy) {
        XUngrabKeyboard(o.dpy, CurrentTime);
    }
}

void finish_text_edit(LinuxOverlay& o) {
    if (!o.editing_text) return;
    cfg::set_watermark_text(o.edit_text);
    o.editing_text = false;
    o.editing_row = -1;
    o.editing_tab = -1;
    cfg::push_event("watermark text updated");
    o.prev_escape = true;
    release_keyboard_if_idle(o);
}

void begin_text_edit(LinuxOverlay& o) {
    if (o.editing_search) {
        o.editing_search = false;
    }
    o.editing_text = true;
    o.editing_row = 0;
    o.editing_tab = o.layout.tab;
    o.edit_text = cfg::watermark_text();
    update_menu_input_grab(o, seconds_now());
}

void end_search_edit(LinuxOverlay& o) {
    if (!o.editing_search) return;
    o.editing_search = false;
    o.prev_escape = true;
    release_keyboard_if_idle(o);
}

void begin_search_edit(LinuxOverlay& o) {
    if (o.editing_text) finish_text_edit(o);
    o.editing_search = true;
    o.hover_search = 1;
    update_menu_input_grab(o, seconds_now());
}

// Best-effort compositor blur hint (KDE/KWin reads this property).
void apply_blur_hint(LinuxOverlay& o) {
    if (!o.dpy || !o.win) return;
    const bool blur = o.menu_open && cfg::blur_background.load();
    unsigned long long sig = blur ? 1ull : 0ull;
    if (blur) {
        const double scale = 100.0;
        sig ^= (static_cast<unsigned long long>(o.menu_x * scale) << 1);
        sig ^= (static_cast<unsigned long long>(o.menu_y * scale) << 17);
        sig ^= (static_cast<unsigned long long>(o.layout.w * scale) << 33);
        sig ^= (static_cast<unsigned long long>(o.layout.h * scale) << 47);
    }
    if (sig == o.blur_sig) return;
    o.blur_sig = sig;
    const Atom atom = XInternAtom(o.dpy, "_KDE_NET_WM_BLUR_BEHIND_REGION", False);
    if (!atom) return;
    if (!blur) {
        XDeleteProperty(o.dpy, o.win, atom);
        return;
    }
    const long region[4] = {static_cast<long>(std::lround(o.menu_x)),
                            static_cast<long>(std::lround(o.menu_y)),
                            static_cast<long>(std::lround(o.layout.w)),
                            static_cast<long>(std::lround(o.layout.h))};
    XChangeProperty(o.dpy, o.win, atom, XA_CARDINAL, 32, PropModeReplace,
                    reinterpret_cast<const unsigned char*>(region), 4);
}

void update_hover(LinuxOverlay& o, double px, double py) {
    const double lx = px - o.menu_x;
    const double ly = py - o.menu_y;
    o.hover_zone = resize_zone_at(o, lx, ly);
    update_resize_cursor(o, o.hover_zone);
    o.hover_close = o.layout.close.contains(lx, ly);
    o.hover_panic = o.layout.panic.contains(lx, ly);
    o.hover_search = o.layout.search.contains(lx, ly) ? 1 : 0;
    o.hover_tab = hit_tab(o, lx, ly);
    o.hover_profile = hit_profile(o, lx, ly);
    o.hover_card = -1;
    o.hover_toggle_card = -1;
    o.hover_plus_card = -1;

    double content_y = 0.0;
    const MenuLayout::CardLayout* cl = card_layout_at(o, lx, ly, &content_y);
    if (cl != nullptr) {
        o.hover_card = cl->filtered_index;
        const auto all_cards = cfg::ui_cards();
        if (cl->card_index >= 0 && cl->card_index < static_cast<int>(all_cards.size())) {
            const cfg::UiCard& card = all_cards[static_cast<std::size_t>(cl->card_index)];
            const double cv_y = o.layout.content_view.y;
            Rect toggle = card_toggle_rect(o.layout, *cl);
            toggle.y = cv_y + toggle.y - o.settings_scroll;
            if (toggle.contains(lx, ly)) o.hover_toggle_card = cl->filtered_index;
            if (!cl->locked && !card.options.empty()) {
                Rect plus = card_plus_rect(o.layout, *cl);
                plus.y = cv_y + plus.y - o.settings_scroll;
                if (plus.contains(lx, ly)) o.hover_plus_card = cl->filtered_index;
            }
        }
    }
}

void toggle_card_checked(LinuxOverlay& o, int filtered_index) {
    const auto all_cards = cfg::ui_cards();
    if (filtered_index < 0 ||
        filtered_index >= static_cast<int>(o.layout.filtered_cards.size())) {
        return;
    }
    const int ci = o.layout.filtered_cards[static_cast<std::size_t>(filtered_index)];
    if (ci < 0 || ci >= static_cast<int>(all_cards.size())) return;
    const cfg::UiCard& card = all_cards[static_cast<std::size_t>(ci)];
    if (card.locked_reason != nullptr && *card.locked_reason != '\0') {
        cfg::push_event(std::string(card.title ? card.title : "module") + " locked: " +
                        card.locked_reason);
        return;
    }
    if (card.toggle == nullptr) return;
    const bool next = !card.toggle->load();
    card.toggle->store(next);
    cfg::push_event(std::string(card.title ? card.title : "module") +
                    (next ? " enabled" : " disabled"));
}

void handle_event(LinuxOverlay& o, const XEvent& event) {
    switch (event.type) {
        case MotionNotify: {
            const double px = event.xmotion.x;
            const double py = event.xmotion.y;
            if (o.slider_card >= 0 && o.slider_option >= 0) {
                const auto all_cards = cfg::ui_cards();
                if (o.slider_card < static_cast<int>(all_cards.size())) {
                    const cfg::UiCard& card =
                        all_cards[static_cast<std::size_t>(o.slider_card)];
                    for (const MenuLayout::CardLayout& cl : o.layout.cards) {
                        if (cl.card_index != o.slider_card) continue;
                        if (o.slider_option >= static_cast<int>(card.options.size())) break;
                        double track_x = 0.0;
                        double track_w = 1.0;
                        option_slider_track(o.layout, cl, o.slider_option, track_x, track_w);
                        cfg::set_item_fraction(
                            card.options[static_cast<std::size_t>(o.slider_option)],
                            (px - o.menu_x - track_x) / track_w);
                        break;
                    }
                }
            } else if (o.resize_zone != 0) {
                const int zone = o.resize_zone;
                const double dx = px - o.drag_start_x;
                const double dy = py - o.drag_start_y;
                double nw = o.resize_w0;
                double nh = o.resize_h0;
                if (zone & 2) nw = o.resize_w0 + dx;
                if (zone & 1) nw = o.resize_w0 - dx;
                if (zone & 8) nh = o.resize_h0 + dy;
                if (zone & 4) nh = o.resize_h0 - dy;
                nw = std::clamp(nw, o.layout.min_w,
                                std::max(o.layout.min_w, static_cast<double>(o.width)));
                nh = std::clamp(nh, o.layout.min_h,
                                std::max(o.layout.min_h, static_cast<double>(o.height)));
                double nx = (zone & 1) ? o.resize_x0 + o.resize_w0 - nw : o.resize_x0;
                double ny = (zone & 4) ? o.resize_y0 + o.resize_h0 - nh : o.resize_y0;
                nx = std::clamp(nx, 0.0, std::max(0.0, o.width - nw));
                ny = std::clamp(ny, 0.0, std::max(0.0, o.height - nh));
                cfg::menu_w.store(static_cast<int>(std::lround(nw)));
                cfg::menu_h.store(static_cast<int>(std::lround(nh)));
                recompute_layout(o);
                o.menu_x = nx;
                o.menu_y = ny;
                o.menu_pos_user_set = true;
                o.hover_zone = zone;
                remember_menu_pos(o);
                update_input_shape(o);
            } else if (o.dragging) {
                const double new_x = px - o.drag_dx;
                const double new_y = py - o.drag_dy;
                o.menu_x = std::clamp(new_x, 0.0, std::max(0.0, o.width - o.layout.w));
                o.menu_y = std::clamp(new_y, 0.0, std::max(0.0, o.height - o.layout.h));
                o.menu_pos_user_set = true;
                remember_menu_pos(o);
                update_input_shape(o);
            } else {
                update_hover(o, px, py);
            }
            break;
        }
        case LeaveNotify:
            if (!o.dragging && o.resize_zone == 0 && o.slider_card < 0) {
                o.hover_close = false;
                o.hover_panic = false;
                o.hover_search = 0;
                o.hover_tab = -1;
                o.hover_card = -1;
                o.hover_toggle_card = -1;
                o.hover_plus_card = -1;
                o.hover_profile = -1;
                o.hover_zone = 0;
            }
            break;
        case KeyPress: {
            if (o.editing_search) {
                char buf[32] = {};
                KeySym ks = 0;
                const int len = XLookupString(const_cast<XKeyEvent*>(&event.xkey), buf,
                                              static_cast<int>(sizeof(buf) - 1), &ks, nullptr);
                if (ks == XK_Return || ks == XK_KP_Enter || ks == XK_Tab) {
                    end_search_edit(o);
                } else if (ks == XK_Escape) {
                    o.search_query.clear();
                    o.settings_scroll = 0.0;
                    end_search_edit(o);
                    recompute_layout(o);
                    update_input_shape(o);
                } else if (ks == XK_BackSpace) {
                    if (!o.search_query.empty()) o.search_query.pop_back();
                    o.settings_scroll = 0.0;
                    recompute_layout(o);
                    update_input_shape(o);
                } else if (len > 0) {
                    for (int i = 0; i < len && o.search_query.size() < 32; ++i) {
                        const unsigned char c = static_cast<unsigned char>(buf[i]);
                        if (c >= 0x20 && c < 0x7f) o.search_query += static_cast<char>(c);
                    }
                    o.settings_scroll = 0.0;
                    recompute_layout(o);
                    update_input_shape(o);
                }
                break;
            }
            if (!o.editing_text) break;
            char buf[32] = {};
            KeySym ks = 0;
            const int len = XLookupString(const_cast<XKeyEvent*>(&event.xkey), buf,
                                          static_cast<int>(sizeof(buf) - 1), &ks, nullptr);
            if (ks == XK_Return || ks == XK_KP_Enter || ks == XK_Escape || ks == XK_Tab) {
                finish_text_edit(o);
            } else if (ks == XK_BackSpace) {
                if (!o.edit_text.empty()) o.edit_text.pop_back();
                cfg::set_watermark_text(o.edit_text);
            } else if (len > 0) {
                for (int i = 0; i < len && o.edit_text.size() < 48; ++i) {
                    const unsigned char c = static_cast<unsigned char>(buf[i]);
                    if (c >= 0x20 && c < 0x7f) o.edit_text += static_cast<char>(c);
                }
                cfg::set_watermark_text(o.edit_text);
            }
            break;
        }
        case ButtonPress: {
            if (event.xbutton.button == Button4 || event.xbutton.button == Button5) {
                const double step = 54.0 * o.layout.ui;
                o.settings_scroll = std::clamp(
                    o.settings_scroll + (event.xbutton.button == Button4 ? -step : step),
                    0.0, o.layout.max_scroll);
                break;
            }
            if (event.xbutton.button != Button1) break;
            if (o.editing_text) finish_text_edit(o);
            if (o.editing_search) end_search_edit(o);
            o.panic_armed_until = o.panic_armed_until > 0.0 &&
                                          seconds_now() < o.panic_armed_until
                                      ? o.panic_armed_until
                                      : 0.0;
            const double px = event.xbutton.x;
            const double py = event.xbutton.y;
            const double lx = px - o.menu_x;
            const double ly = py - o.menu_y;
            const int zone = resize_zone_at(o, lx, ly);
            if (zone != 0) {
                o.resize_zone = zone;
                o.resize_w0 = o.layout.w;
                o.resize_h0 = o.layout.h;
                o.resize_x0 = o.menu_x;
                o.resize_y0 = o.menu_y;
                o.drag_start_x = px;
                o.drag_start_y = py;
                o.hover_zone = zone;
                break;
            }
            if (o.layout.search.contains(lx, ly)) {
                begin_search_edit(o);
                break;
            }
            if (o.layout.panic.contains(lx, ly)) {
                const double now = seconds_now();
                if (now < o.panic_armed_until) {
                    cfg::panic.store(true);
                } else {
                    o.panic_armed_until = now + 2.5;
                    cfg::push_event("panic armed - click again to confirm");
                }
                break;
            }
            if (o.layout.close.contains(lx, ly)) {
                set_menu_open(o, false);
                break;
            }
            const int tab_hit = hit_tab(o, lx, ly);
            if (tab_hit >= 0) {
                select_tab(o, tab_hit);
                break;
            }
            const int profile_hit = hit_profile(o, lx, ly);
            if (profile_hit >= 0) {
                cfg::apply_ui_profile(profile_hit);
                o.active_profile = profile_hit;
                cfg::push_event("profile_0" + std::to_string(profile_hit + 1) + " loaded");
                break;
            }
            // Card header controls: toggle / expand.
            double content_y = 0.0;
            const MenuLayout::CardLayout* cl = card_layout_at(o, lx, ly, &content_y);
            if (cl != nullptr) {
                const auto all_cards = cfg::ui_cards();
                if (cl->card_index >= 0 && cl->card_index < static_cast<int>(all_cards.size())) {
                    const cfg::UiCard& card =
                        all_cards[static_cast<std::size_t>(cl->card_index)];
                    const double cv_y = o.layout.content_view.y;
                    Rect toggle = card_toggle_rect(o.layout, *cl);
                    toggle.y = cv_y + toggle.y - o.settings_scroll;
                    if (toggle.contains(lx, ly)) {
                        toggle_card_checked(o, cl->filtered_index);
                        break;
                    }
                    if (cl->locked) {
                        cfg::push_event(std::string(card.title ? card.title : "module") +
                                        " locked: " +
                                        (card.locked_reason ? card.locked_reason : "unavailable"));
                        break;
                    }
                    if (!card.options.empty()) {
                        Rect plus = card_plus_rect(o.layout, *cl);
                        plus.y = cv_y + plus.y - o.settings_scroll;
                        if (plus.contains(lx, ly)) {
                            const int ci = cl->card_index;
                            if (ci >= 0 && ci < cfg::kMaxUiCards) {
                                const bool opening = !cfg::ui_card_open[ci].load();
                                cfg::ui_card_open[ci].store(opening);
                                cfg::push_event(std::string(card.title ? card.title : "module") +
                                                (opening ? " options opened" : " options closed"));
                                recompute_layout(o);
                                update_input_shape(o);
                            }
                            break;
                        }
                    }
                }
            }
            // Expanded option row.
            int opt_filtered = -1, opt_index = -1, opt_card_index = -1;
            if (hit_card_option(o, lx, ly, opt_filtered, opt_index, opt_card_index)) {
                const auto all_cards = cfg::ui_cards();
                if (opt_card_index >= 0 && opt_card_index < static_cast<int>(all_cards.size())) {
                    const cfg::UiCard& card =
                        all_cards[static_cast<std::size_t>(opt_card_index)];
                    if (opt_index >= 0 && opt_index < static_cast<int>(card.options.size())) {
                        const cfg::MenuItem& item =
                            card.options[static_cast<std::size_t>(opt_index)];
                        if (item.kind == cfg::ItemKind::Text) {
                            begin_text_edit(o);
                        } else if (cfg::row_is_slider(item)) {
                            for (const MenuLayout::CardLayout& cl2 : o.layout.cards) {
                                if (cl2.filtered_index != opt_filtered) continue;
                                double track_x = 0.0;
                                double track_w = 1.0;
                                option_slider_track(o.layout, cl2, opt_index, track_x, track_w);
                                cfg::set_item_fraction(item, (lx - track_x) / track_w);
                                o.slider_card = opt_card_index;
                                o.slider_option = opt_index;
                                o.slider_track_x = track_x;
                                o.slider_track_w = track_w;
                                break;
                            }
                        } else {
                            cfg::activate_item(item);
                            cfg::push_event(std::string(item.label ? item.label : "option") +
                                            " -> " +
                                            (item.value != nullptr
                                                 ? (item.value->load() ? "ON" : "OFF")
                                                 : cfg::item_option_text(item)));
                        }
                        break;
                    }
                }
            }
            // Anywhere else on the panel starts a drag.
            o.dragging = true;
            o.drag_dx = px - o.menu_x;
            o.drag_dy = py - o.menu_y;
            break;
        }
        case ButtonRelease:
            if (event.xbutton.button == Button1 &&
                (o.dragging || o.resize_zone != 0 || o.slider_card >= 0)) {
                o.dragging = false;
                o.resize_zone = 0;
                o.slider_card = -1;
                o.slider_option = -1;
            }
            break;
        case Expose:
            break;
        default:
            break;
    }
}

void add_shape_rect(std::vector<XRectangle>& rects, int width, int height,
                    double x, double y, double w, double h) {
    if (w <= 0.0 || h <= 0.0) return;
    int left = static_cast<int>(std::floor(x));
    int top = static_cast<int>(std::floor(y));
    int right = static_cast<int>(std::ceil(x + w));
    int bottom = static_cast<int>(std::ceil(y + h));
    left = std::clamp(left, 0, width);
    top = std::clamp(top, 0, height);
    right = std::clamp(right, 0, width);
    bottom = std::clamp(bottom, 0, height);
    if (right <= left || bottom <= top) return;
    XRectangle rect{};
    rect.x = static_cast<short>(left);
    rect.y = static_cast<short>(top);
    rect.width = static_cast<unsigned short>(right - left);
    rect.height = static_cast<unsigned short>(bottom - top);
    rects.push_back(rect);
}

void add_rounded_shape_rect(std::vector<XRectangle>& rects, int width, int height,
                            double x, double y, double w, double h, double radius) {
    int left = static_cast<int>(std::floor(x));
    int top = static_cast<int>(std::floor(y));
    int right = static_cast<int>(std::ceil(x + w));
    int bottom = static_cast<int>(std::ceil(y + h));
    left = std::clamp(left, 0, width);
    top = std::clamp(top, 0, height);
    right = std::clamp(right, 0, width);
    bottom = std::clamp(bottom, 0, height);
    if (right <= left || bottom <= top) return;
    const int rr = std::clamp(static_cast<int>(std::lround(radius)), 0,
                              std::min((right - left) / 2, (bottom - top) / 2));
    if (rr <= 0) {
        add_shape_rect(rects, width, height, x, y, w, h);
        return;
    }
    auto inset_for_row = [&](int py) -> int {
        double inset = 0.0;
        if (py < top + rr) {
            const double d = static_cast<double>(top + rr) - (static_cast<double>(py) + 0.5);
            const double sq = std::max(0.0, static_cast<double>(rr) * rr - d * d);
            inset = static_cast<double>(rr) - std::sqrt(sq);
        } else if (py >= bottom - rr) {
            const double d = (static_cast<double>(py) + 0.5) - static_cast<double>(bottom - rr);
            const double sq = std::max(0.0, static_cast<double>(rr) * rr - d * d);
            inset = static_cast<double>(rr) - std::sqrt(sq);
        }
        return static_cast<int>(std::ceil(inset - 1e-6));
    };
    int run_y = top;
    int run_inset = inset_for_row(top);
    for (int py = top + 1; py <= bottom; ++py) {
        const int inset = py < bottom ? inset_for_row(py) : -1;
        if (py == bottom || inset != run_inset) {
            const int l = left + run_inset;
            const int r = right - run_inset;
            if (r > l) {
                add_shape_rect(rects, width, height, l, run_y, r - l, py - run_y);
            }
            run_y = py;
            run_inset = inset;
        }
    }
}

bool same_shape_rects(const std::vector<XRectangle>& a, const std::vector<XRectangle>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].x != b[i].x || a[i].y != b[i].y || a[i].width != b[i].width ||
            a[i].height != b[i].height) {
            return false;
        }
    }
    return true;
}

// X11 core rendering does not blend the alpha channel of a 32-bit child window
// into a non-composited game window. To keep the overlay genuinely transparent
// over the game, restrict the window's bounding shape to the exact panels,
// lines and labels we paint (only those rectangles become part of the window).
void update_bounding_shape(LinuxOverlay& o, const OverlayFrame& frame) {
    if (!o.dpy || !o.win) return;
    std::vector<XRectangle> rects;
    const double ui = o.ui;

    if (o.menu_open) {
        add_rounded_shape_rect(rects, o.width, o.height, o.menu_x, o.menu_y, o.layout.w + 0.5,
                               o.layout.h + 0.5, cfg::corner_px() * ui);
    }

    if (cfg::show_watermark_now(o.menu_open)) {
        const WatermarkPlate plate =
            watermark_plate(o.cr, frame, static_cast<double>(o.width),
                            static_cast<double>(o.height), ui);
        add_shape_rect(rects, o.width, o.height, plate.x - 1.0, plate.y - 1.0,
                       plate.w + 2.0, plate.h + 2.0);
    }
    if (cfg::show_active_features.load()) {
        double fx = 0.0, fy = 0.0, fw = 0.0, fh = 0.0;
        active_features_bounds(o.cr, static_cast<double>(o.width),
                               static_cast<double>(o.height), ui, fx, fy, fw, fh);
        add_rounded_shape_rect(rects, o.width, o.height, fx, fy, fw, fh, 4.0 * ui);
    }
    if (cfg::show_keybinds.load()) {
        double kx = 0.0, ky = 0.0, kw = 0.0, kh = 0.0;
        keybind_bounds(static_cast<double>(o.width), ui, kx, ky, kw, kh);
        add_rounded_shape_rect(rects, o.width, o.height, kx, ky, kw, kh, 4.0 * ui);
    }

    if (cfg::esp_enabled.load() && !(cfg::stream_proof.load() && esp_stream_active())) {
        static const int kBoneLinks[][2] = {
            {1, 2}, {2, 3}, {3, 4}, {4, 5}, {5, 6},
            {5, 8}, {8, 9}, {9, 10},
            {5, 12}, {12, 13}, {13, 14},
            {1, 17}, {17, 18}, {18, 19},
            {1, 20}, {20, 21}, {21, 22},
        };
        const double sw = static_cast<double>(o.width);
        const double sh = static_cast<double>(o.height);
        const double glow_pad = cfg::glow_enabled.load() ? cfg::glow_spread_px.load() * ui : 0.0;
        for (const EspBox& box : frame.boxes) {
            if (box.teammate && cfg::team_check.load()) continue;
            if (box.dormant && cfg::dormant_check.load()) continue;
            if (box.dead && cfg::dead_check.load()) continue;
            const double x = std::round(box.x);
            const double y = std::round(box.y);
            const double w = std::max(3.0, static_cast<double>(std::round(box.w)));
            const double h = std::max(4.0, static_cast<double>(std::round(box.h)));
            const double cx = x + w * 0.5;
            if (cfg::esp_snaplines.load()) {
                const double x0 = sw * 0.5;
                const double y0 = cfg::snapline_origin_index.load() == 1 ? sh * 0.5 : sh - 1.0;
                const double x1 = cx;
                const double y1 = y + h;
                const double dx = x1 - x0, dy = y1 - y0;
                const double length = std::max(std::fabs(dx), std::fabs(dy));
                const int steps = std::max(1, static_cast<int>(std::ceil(length / (2.0 * ui))));
                const double r = std::max(1.0, 1.5 * ui);
                for (int s = 0; s <= steps; ++s) {
                    const double tt = static_cast<double>(s) / steps;
                    add_shape_rect(rects, o.width, o.height, x0 + dx * tt - r,
                                   y0 + dy * tt - r, r * 2.0 + 1.0, r * 2.0 + 1.0);
                }
            }
            if (cfg::esp_boxes.load()) {
                const double pad = 3.0 + cfg::box_thickness_px.load() * ui +
                                   std::min(glow_pad, 3.0);
                const double t2 = pad * 2.0;
                add_shape_rect(rects, o.width, o.height, x - pad, y - pad, w + t2, t2);
                add_shape_rect(rects, o.width, o.height, x - pad, y + h - pad, w + t2, t2);
                add_shape_rect(rects, o.width, o.height, x - pad, y - pad, t2, h + t2);
                add_shape_rect(rects, o.width, o.height, x + w - pad, y - pad, t2, h + t2);
            }
            // Health / armor bars & numbers.
            const int pos = std::clamp(cfg::health_position_index.load(), 0, 3);
            auto bar_rects = [&](double width, bool health) {
                const double gap = 8.0 * ui;
                double extra = 0.0;
                if (!health && cfg::esp_health.load()) extra = cfg::health_width_px.load() * ui + 3.0 * ui;
                if (pos == 0) {
                    add_shape_rect(rects, o.width, o.height, x - gap - extra - width - 2.0,
                                   y - 2.0, width + 4.0, h + 4.0);
                } else if (pos == 1) {
                    add_shape_rect(rects, o.width, o.height, x + w + gap + extra - 2.0,
                                   y - 2.0, width + 4.0, h + 4.0);
                } else if (pos == 2) {
                    add_shape_rect(rects, o.width, o.height, x - 2.0,
                                   y - gap - extra - width - 2.0, w + 4.0, width + 4.0);
                } else {
                    add_shape_rect(rects, o.width, o.height, x - 2.0,
                                   y + h + gap + extra - 2.0, w + 4.0, width + 4.0);
                }
            };
            if (cfg::esp_health.load()) {
                const double bw = std::max(2.0, cfg::health_width_px.load() * ui);
                bar_rects(bw, true);
                if (cfg::health_show_number.load()) {
                    set_mono(o.cr, 11.0 * ui, false);
                    cairo_font_extents_t fe{};
                    cairo_font_extents(o.cr, &fe);
                    const std::string hp_s = std::to_string(std::clamp(box.health, 0, 100));
                    const double tw = text_width(o.cr, hp_s);
                    const double pct = std::clamp(box.health, 0, 100) / 100.0;
                    double tx = x - 8.0 * ui - bw - 3.0 * ui - tw;
                    double ty = y + h - h * pct - 2.0 * ui;
                    if (pos == 1) tx = x + w + 8.0 * ui + bw + 3.0 * ui;
                    if (pos == 2) { tx = x + (w - tw) * 0.5; ty = y - 8.0 * ui - bw - 4.0 * ui; }
                    if (pos == 3) { tx = x + (w - tw) * 0.5; ty = y + h + 8.0 * ui + bw + 12.0 * ui; }
                    add_shape_rect(rects, o.width, o.height, tx - 2.0, ty - fe.ascent - 2.0,
                                   tw + 4.0, fe.ascent + fe.descent + 4.0);
                }
                if (cfg::armor_enabled.load() && box.armor > 0) {
                    const double aw = std::max(2.0, cfg::armor_width_px.load() * ui);
                    bar_rects(aw, false);
                }
            }
            // Head circle.
            if (cfg::head_circle_enabled.load()) {
                const double hr = cfg::head_radius_px.load() * ui;
                double hx = cx, hy = y + hr + 2.0 * ui;
                if (box.bone_valid[6]) { hx = box.bones[6].x; hy = box.bones[6].y; }
                const double rr = hr + cfg::head_thickness_px.load() * ui + 2.0;
                for (int i = 0; i < 20; ++i) {
                    const double ang = i * 6.283185307179586 / 20.0;
                    add_shape_rect(rects, o.width, o.height,
                                   hx + std::cos(ang) * rr - 2.0,
                                   hy + std::sin(ang) * rr - 2.0, 4.0, 4.0);
                }
            }
            // Skeleton.
            if (cfg::skeleton_enabled.load()) {
                for (const auto& link : kBoneLinks) {
                    const int a = link[0], b = link[1];
                    if (a < 0 || a >= 24 || b < 0 || b >= 24) continue;
                    if (!box.bone_valid[static_cast<std::size_t>(a)] ||
                        !box.bone_valid[static_cast<std::size_t>(b)]) continue;
                    const BonePoint& pa = box.bones[static_cast<std::size_t>(a)];
                    const BonePoint& pb = box.bones[static_cast<std::size_t>(b)];
                    const double xs = pb.x - pa.x, ys = pb.y - pa.y;
                    const double len = std::sqrt(xs * xs + ys * ys);
                    const int steps = std::max(1, static_cast<int>(std::ceil(len / (2.0 * ui))));
                    const double r = 1.5 + cfg::skeleton_thickness_px.load() * ui * 0.5;
                    for (int s = 0; s <= steps; ++s) {
                        const double tt = static_cast<double>(s) / steps;
                        add_shape_rect(rects, o.width, o.height, pa.x + xs * tt - r,
                                       pa.y + ys * tt - r, r * 2.0, r * 2.0);
                    }
                }
            }
            // View direction.
            if (cfg::view_direction_enabled.load() && box.has_view) {
                const double xs = box.view_x2 - box.view_x1, ys = box.view_y2 - box.view_y1;
                const double len = std::sqrt(xs * xs + ys * ys);
                const int steps = std::max(1, static_cast<int>(std::ceil(len / (2.0 * ui))));
                for (int s = 0; s <= steps; ++s) {
                    const double tt = static_cast<double>(s) / steps;
                    add_shape_rect(rects, o.width, o.height, box.view_x1 + xs * tt - 2.0,
                                   box.view_y1 + ys * tt - 2.0, 4.0, 4.0);
                }
            }
            // Name / weapon / distance text.
            if (cfg::names_enabled.load() && !box.name.empty()) {
                const double font_px = std::max(9.0, cfg::name_font_px.load() * ui);
                set_mono(o.cr, font_px, false);
                cairo_font_extents_t fe{};
                cairo_font_extents(o.cr, &fe);
                const double nw = text_width(o.cr, box.name);
                double ny = y - 6.0 * ui;
                if (cfg::esp_distance.load()) ny -= font_px + 2.0 * ui;
                add_shape_rect(rects, o.width, o.height, x + (w - nw) * 0.5 - 2.0,
                               ny - fe.ascent - 2.0, nw + 4.0, fe.ascent + fe.descent + 4.0);
            }
            if (cfg::weapons_enabled.load() && !box.weapon.empty()) {
                set_mono(o.cr, 10.0 * ui, false);
                cairo_font_extents_t fe{};
                cairo_font_extents(o.cr, &fe);
                const double ww = text_width(o.cr, box.weapon);
                add_shape_rect(rects, o.width, o.height, x + (w - ww) * 0.5 - 2.0,
                               y + h + 14.0 * ui - fe.ascent - 2.0, ww + 4.0,
                               fe.ascent + fe.descent + 4.0);
            }
            if (cfg::esp_distance.load()) {
                char buf[32];
                if (cfg::distance_format_index.load() == 1) {
                    std::snprintf(buf, sizeof(buf), "%.0f ft",
                                  static_cast<double>(box.distance_m * 3.2808399f));
                } else {
                    std::snprintf(buf, sizeof(buf), "%.0f m", static_cast<double>(box.distance_m));
                }
                set_mono(o.cr, 10.0 * ui, false);
                cairo_font_extents_t fe{};
                cairo_font_extents(o.cr, &fe);
                const double dw = text_width(o.cr, buf);
                add_shape_rect(rects, o.width, o.height, x + (w - dw) * 0.5 - 2.0,
                               y - 6.0 * ui - fe.ascent - 2.0, dw + 4.0,
                               fe.ascent + fe.descent + 4.0);
            }
        }
        if (cfg::arrows_enabled.load()) {
            const double cx = sw * 0.5, cy = sh * 0.5;
            const double size = std::max(4.0, cfg::arrows_size_px.load() * ui);
            for (const OffscreenArrow& arrow : frame.arrows) {
                if (arrow.teammate && cfg::team_check.load()) continue;
                const double len = std::sqrt(arrow.dir_x * arrow.dir_x + arrow.dir_y * arrow.dir_y);
                if (!std::isfinite(len) || len < 1e-4) continue;
                const double dx = arrow.dir_x / len, dy = arrow.dir_y / len;
                const double margin = 36.0 * ui;
                const double half_w = std::max(10.0, sw * 0.5 - margin);
                const double half_h = std::max(10.0, sh * 0.5 - margin);
                double dist = 1e9;
                if (std::fabs(dx) > 1e-5) dist = std::min(dist, half_w / std::fabs(dx));
                if (std::fabs(dy) > 1e-5) dist = std::min(dist, half_h / std::fabs(dy));
                const double px = cx + dx * dist, py = cy + dy * dist;
                const double pad = size * 1.2 + glow_pad + 4.0;
                add_shape_rect(rects, o.width, o.height, px - pad, py - pad, pad * 2.0,
                               pad * 2.0);
                if (cfg::arrows_show_distance.load()) {
                    add_shape_rect(rects, o.width, o.height,
                                   std::clamp(px - dx * (size + 10.0 * ui) - 40.0 * ui, 0.0, sw),
                                   std::clamp(py - dy * (size + 10.0 * ui) - 10.0 * ui, 0.0, sh),
                                   90.0 * ui, 26.0 * ui);
                }
            }
        }
    }

    if (cfg::esp_crosshair.load()) {
        const double cx = std::round(static_cast<double>(o.width) * 0.5);
        const double cy = std::round(static_cast<double>(o.height) * 0.5);
        const double outer = 14.0 * ui;
        add_shape_rect(rects, o.width, o.height, cx - outer, cy - outer, outer * 2.0,
                       outer * 2.0);
    }
    if (cfg::key_panel.load()) {
        double px = 0.0;
        double py = 0.0;
        key_panel_bounds(static_cast<double>(o.width), static_cast<double>(o.height), ui, px,
                         py);
        add_shape_rect(rects, o.width, o.height, px - 1.0, py - 1.0,
                       kKeyPanelW * ui + 2.0, kKeyPanelH * ui + 2.0);
    }

    if (same_shape_rects(rects, o.shape_rects)) return;
    o.shape_rects = rects;
    if (rects.empty()) {
        XShapeCombineMask(o.dpy, o.win, ShapeBounding, 0, 0, None, ShapeSet);
    } else {
        XShapeCombineRectangles(o.dpy, o.win, ShapeBounding, 0, 0, rects.data(),
                                static_cast<int>(rects.size()), ShapeSet, Unsorted);
    }
}

void render_overlay(LinuxOverlay& o, const OverlayFrame& frame) {
    if (!o.cr) return;
    g_text_scale = cfg::font_factor();
    g_pulse = 0.85 + 0.15 * std::sin(seconds_now() * 2.2);
    refresh_accent();
    cairo_set_operator(o.cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(o.cr, 0, 0, 0, 0);
    cairo_paint(o.cr);
    cairo_set_operator(o.cr, CAIRO_OPERATOR_OVER);

    draw_esp(o.cr, frame, o.ui);
    if (cfg::show_watermark_now(o.menu_open)) {
        draw_watermark(o.cr, frame, static_cast<double>(o.width),
                       static_cast<double>(o.height), o.ui);
    }
    if (cfg::show_active_features.load()) {
        draw_active_features(o.cr, static_cast<double>(o.width),
                             static_cast<double>(o.height), o.ui);
    }
    if (cfg::show_keybinds.load()) {
        draw_keybind_list(o.cr, static_cast<double>(o.width), o.ui);
    }
    if (cfg::key_panel.load()) {
        draw_key_panel(o.cr, static_cast<double>(o.width), static_cast<double>(o.height),
                       o.ui, o.key_mask);
    }
    if (o.menu_open) {
        o.settings_scroll = std::clamp(o.settings_scroll, 0.0, o.layout.max_scroll);
        draw_menu(o.cr, o, frame, seconds_now(), 0.0);
    }
    cairo_surface_flush(o.surface);
    update_bounding_shape(o, frame);
    XCopyArea(o.dpy, o.pixmap, o.win, o.gc, 0, 0,
              static_cast<unsigned int>(o.width), static_cast<unsigned int>(o.height),
              0, 0);
    XFlush(o.dpy);
}

void poll_keys(LinuxOverlay& o) {
    char keys[32] = {};
    XQueryKeymap(o.dpy, keys);
    auto down = [&](KeyCode code) {
        if (code == 0) return false;
        return (keys[code / 8] & (1 << (code % 8))) != 0;
    };
    const bool editing = o.editing_text || o.editing_search;
    const bool insert = down(o.key_insert);
    if (!editing && insert && !o.prev_insert) set_menu_open(o, !o.menu_open);
    o.prev_insert = insert;

    const bool escape = down(o.key_escape);
    if (!editing && escape && !o.prev_escape && o.menu_open) set_menu_open(o, false);
    o.prev_escape = escape;

    const bool end = down(o.key_end);
    if (!editing && end && !o.prev_end) cfg::panic.store(true);
    o.prev_end = end;

    const bool up = down(o.key_up);
    const bool dn = down(o.key_down);
    const bool ret = down(o.key_return);
    const bool left = down(o.key_left);
    const bool right = down(o.key_right);
    if (!editing && o.menu_open) {
        if (up && !o.prev_up) {
            const int next = (cfg::current_tab() + cfg::kUiTabCount - 1) % cfg::kUiTabCount;
            select_tab(o, next);
        }
        if (dn && !o.prev_down) {
            const int next = (cfg::current_tab() + 1) % cfg::kUiTabCount;
            select_tab(o, next);
        }
        if (ret && !o.prev_return) {
            int fi = o.hover_card;
            if (fi < 0) fi = o.kb_card;
            toggle_card_checked(o, fi);
        }
        if ((left && !o.prev_left) || (right && !o.prev_right)) {
            if (!o.layout.filtered_cards.empty()) {
                const int count = static_cast<int>(o.layout.filtered_cards.size());
                int fi = o.hover_card >= 0 ? o.hover_card : o.kb_card;
                fi += (right && !o.prev_right) ? 1 : -1;
                fi = ((fi % count) + count) % count;
                o.kb_card = fi;
                o.hover_card = fi;
            }
        }
    }
    o.prev_up = up;
    o.prev_down = dn;
    o.prev_return = ret;
    o.prev_left = left;
    o.prev_right = right;

    unsigned mask = 0;
    if (down(o.key_w)) mask |= 1u << 0;
    if (down(o.key_a)) mask |= 1u << 1;
    if (down(o.key_s)) mask |= 1u << 2;
    if (down(o.key_d)) mask |= 1u << 3;
    if (down(o.key_space)) mask |= 1u << 4;
    if (down(o.key_shift_l) || down(o.key_shift_r)) mask |= 1u << 5;
    if (down(o.key_ctrl_l) || down(o.key_ctrl_r)) mask |= 1u << 6;
    o.key_mask = mask;
}

bool tick_animations(LinuxOverlay& o) {
    const double now = seconds_now();
    const double dt = o.anim_last > 0.0 ? std::min(0.1, now - o.anim_last) : 0.016;
    o.anim_last = now;
    if (static_cast<int>(o.anim.tab_glow.size()) != cfg::kUiTabCount) {
        o.anim.tab_glow.assign(cfg::kUiTabCount, 0.0);
    }
    if (o.anim.row_glow.size() != static_cast<std::size_t>(cfg::kMaxUiCards)) {
        o.anim.row_glow.assign(cfg::kMaxUiCards, 0.0);
        o.anim.row_flash.assign(cfg::kMaxUiCards, 0.0);
    }
    const double speed = cfg::animation_speed();
    const double hover_step = std::min(1.0, dt * speed / 0.14);
    for (std::size_t i = 0; i < o.anim.row_glow.size(); ++i) {
        const double target = static_cast<int>(i) == o.hover_card ? 1.0 : 0.0;
        o.anim.row_glow[i] += (target - o.anim.row_glow[i]) * hover_step;
        o.anim.row_flash[i] = std::max(0.0, o.anim.row_flash[i] - dt * speed / 0.28);
    }
    for (int i = 0; i < cfg::kUiTabCount; ++i) {
        const double target = i == o.hover_tab ? 1.0 : 0.0;
        double& glow = o.anim.tab_glow[static_cast<std::size_t>(i)];
        glow += (target - glow) * hover_step;
    }
    return false;
}

void overlay_thread() {
    LinuxOverlay o;
    const bool ok = create_overlay(o);
    {
        std::lock_guard<std::mutex> lock(g_init_mutex);
        g_init_ok = ok;
        g_init_done = true;
    }
    g_init_cv.notify_all();
    if (!ok) {
        cleanup_overlay(o);
        return;
    }

    o.scale_index = cfg::menu_scale_index.load();
    o.font_px = cfg::font_size.load();
    recompute_layout(o);
    update_input_shape(o);

    auto last_render = std::chrono::steady_clock::now() - std::chrono::milliseconds(16);
    auto last_keys = last_render;
    auto last_raise = last_render;
    auto last_geometry = last_render;
    auto last_embed = last_render;
    bool dirty = true;

    while (g_running.load() && !cfg::panic.load()) {
        while (XPending(o.dpy)) {
            XEvent event{};
            XNextEvent(o.dpy, &event);
            if (event.type == ButtonPress || event.type == MotionNotify ||
                event.type == LeaveNotify || event.type == ButtonRelease ||
                event.type == KeyPress) {
                dirty = true;
            }
            handle_event(o, event);
        }
        if (!o.menu_open && o.editing_text) finish_text_edit(o);

        const bool layout_anim = tick_animations(o);
        if (layout_anim) {
            recompute_layout(o);
            dirty = true;
        }
        update_menu_input_grab(o, seconds_now());
        apply_blur_hint(o);

        const int scale_index = cfg::menu_scale_index.load();
        if (scale_index != o.scale_index) {
            const double old_scale = 0.75 + 0.25 * o.scale_index;
            const double new_scale = 0.75 + 0.25 * scale_index;
            o.scale_index = scale_index;
            if (cfg::menu_w.load() > 0 && cfg::menu_h.load() > 0) {
                const double ratio = new_scale / old_scale;
                cfg::menu_w.store(static_cast<int>(
                    std::lround(cfg::menu_w.load() * ratio)));
                cfg::menu_h.store(static_cast<int>(
                    std::lround(cfg::menu_h.load() * ratio)));
            }
            const double cx = o.menu_x + o.layout.w * 0.5;
            const double cy = o.menu_y + o.layout.h * 0.5;
            recompute_layout(o);
            o.menu_x = std::clamp(cx - o.layout.w * 0.5, 0.0,
                                  std::max(0.0, o.width - o.layout.w));
            o.menu_y = std::clamp(cy - o.layout.h * 0.5, 0.0,
                                  std::max(0.0, o.height - o.layout.h));
            if (o.menu_pos_user_set) remember_menu_pos(o);
            update_input_shape(o);
            dirty = true;
        }
        const int font_px = cfg::font_size.load();
        if (font_px != o.font_px) {
            o.font_px = font_px;
            recompute_layout(o);
            update_input_shape(o);
            dirty = true;
        }

        const auto now = std::chrono::steady_clock::now();
        if (now - last_keys >= std::chrono::milliseconds(16)) {
            last_keys = now;
            poll_keys(o);
        }
        if (now - last_embed >= std::chrono::milliseconds(400)) {
            last_embed = now;
            if (follow_game_window(o)) dirty = true;
        }
        if (now - last_geometry >= std::chrono::milliseconds(800)) {
            last_geometry = now;
            if (o.embedded) {
                if (follow_game_window(o)) dirty = true;
            } else {
                XWindowAttributes root_attrs{};
                if (XGetWindowAttributes(o.dpy, o.root, &root_attrs)) {
                    if (root_attrs.width != o.width || root_attrs.height != o.height) {
                        if (resize_overlay(o, root_attrs.width, root_attrs.height)) dirty = true;
                    }
                }
            }
        }
        if (now - last_raise >= std::chrono::milliseconds(500)) {
            last_raise = now;
            XRaiseWindow(o.dpy, o.win);
        }

        if (dirty || now - last_render >= std::chrono::milliseconds(16)) {
            const double elapsed =
                std::chrono::duration<double>(now - last_render).count();
            last_render = now;

            OverlayFrame frame;
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                frame = g_frame;
            }
            frame.screen_w = o.width;
            frame.screen_h = o.height;

            // Real CS2 FPS only (from CGlobalVarsBase frame counter). If the
            // game value is unavailable, fps stays -1 and the HUD shows N/A.
            frame.fps = frame.game_fps > 0.0f
                            ? static_cast<int>(std::lround(frame.game_fps))
                            : -1;
            render_overlay(o, frame);
            dirty = false;
            (void)elapsed;
        }

        pollfd pfd{};
        pfd.fd = ConnectionNumber(o.dpy);
        pfd.events = POLLIN;
        ::poll(&pfd, 1, 4);
    }

    cleanup_overlay(o);
}

} // namespace

bool initialize_overlay() {
    if (g_running.load()) return true;
    {
        std::lock_guard<std::mutex> lock(g_init_mutex);
        g_init_done = false;
        g_init_ok = false;
    }
    g_running.store(true);
    g_worker = new std::thread(overlay_thread);
    bool ok = false;
    {
        std::unique_lock<std::mutex> lock(g_init_mutex);
        g_init_cv.wait_for(lock, std::chrono::milliseconds(4000),
                           [] { return g_init_done; });
        ok = g_init_done && g_init_ok;
    }
    if (!ok && g_worker) {
        if (g_worker->joinable()) {
            g_running.store(false);
            g_worker->join();
        }
        delete g_worker;
        g_worker = nullptr;
    }
    return ok;
}

void render_frame(const OverlayFrame& frame) {
    if (frame.pid > 0) g_target_pid.store(static_cast<unsigned long>(frame.pid));
    std::lock_guard<std::mutex> lock(g_mutex);
    g_frame = frame;
}

void screen_size(int& width, int& height) {
    width = g_screen_w.load();
    height = g_screen_h.load();
}

void shutdown_overlay() {
    if (!g_running.exchange(false)) return;
    if (g_worker) {
        if (g_worker->joinable()) g_worker->join();
        delete g_worker;
        g_worker = nullptr;
    }
}

} // namespace render

#endif // __linux__
