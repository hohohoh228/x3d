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
    double w = 900;
    double h = 560;
    double ui = 1.0;
    double header_h = 40;
    double rail_w = 128;
    double footer_y = 0;
    double rows_start = 0;
    double row_h = 27;
    double min_w = 600;
    double min_h = 400;
    double max_scroll = 0;
    bool collapsed = false;
    int tab = 0;
    Rect title;
    Rect close;
    Rect panic;
    Rect rail;
    Rect esp_tile;
    Rect gear;
    Rect search;
    Rect settings_view;
    Rect preview;
    Rect footer;
    std::vector<Rect> tabs;
    std::vector<Rect> rows;
    std::vector<int> row_items;
    std::vector<int> row_group;
    std::vector<unsigned char> row_header;
    std::vector<unsigned char> row_dimmed;
    std::vector<double> row_clip_top;
    std::vector<double> row_clip_bottom;
    std::vector<Rect> group_blocks;
    std::vector<double> group_ease;
    double group_h = 32;
    double group_pad = 4;
    double group_gap = 6;
    double content_bottom = 0;
};

double ease_out_cubic(double t) {
    t = std::clamp(t, 0.0, 1.0);
    const double inv = 1.0 - t;
    return 1.0 - inv * inv * inv;
}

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

MenuLayout compute_layout(double res_ui, double avail_w = 0.0, double avail_h = 0.0,
                          const std::string* search = nullptr,
                          const double* group_expand = nullptr) {
    MenuLayout layout;
    const double ui = res_ui * cfg::menu_scale();
    layout.ui = ui;
    layout.header_h = 40.0 * ui;
    layout.rail_w = 156.0 * ui;
    layout.tab = cfg::current_tab();
    const double footer_h = 44.0 * ui;
    const double fscale = std::max(1.0, cfg::font_factor());

    const double min_w = std::max(600.0 * res_ui, layout.rail_w + 340.0 * ui);
    const double min_h = std::max(400.0 * res_ui, 470.0 * ui);
    layout.min_w = min_w;
    layout.min_h = min_h;

    double w = cfg::menu_w.load() > 0 ? static_cast<double>(cfg::menu_w.load()) : 920.0 * ui;
    double h = cfg::menu_h.load() > 0 ? static_cast<double>(cfg::menu_h.load()) : 600.0 * ui;
    if (avail_w > 0.0) w = std::min(w, std::max(min_w, avail_w));
    if (avail_h > 0.0) h = std::min(h, std::max(min_h, avail_h));
    w = std::max(w, min_w);
    h = std::max(h, min_h);

    layout.w = w;
    layout.h = h;
    layout.title = Rect{0, 0, w, layout.header_h};
    layout.close = Rect{w - 34.0 * ui, 0, 34.0 * ui, layout.header_h};
    layout.panic = Rect{w - 34.0 * ui - 86.0 * ui, 5.0 * ui, 78.0 * ui,
                        layout.header_h - 10.0 * ui};
    layout.rail = Rect{0, layout.header_h, layout.rail_w, h - layout.header_h};
    layout.preview = Rect{0, 0, 0, 0};
    const double tab_x = 10.0 * ui, tab_w = layout.rail_w - 20.0 * ui, tab_h = 34.0 * ui,
                 tab_gap = 5.0 * ui;
    double tab_y = layout.header_h + 30.0 * ui;
    for (int i = 0; i < cfg::kTabCount; ++i) {
        layout.tabs.push_back(Rect{tab_x, tab_y, tab_w, tab_h});
        tab_y += tab_h + tab_gap;
    }
    const double settings_w = std::max(200.0 * ui, w - layout.rail_w - 20.0 * ui);
    const double search_y = layout.header_h + 8.0 * ui;
    const double search_h = 26.0 * ui;
    layout.search = Rect{layout.rail_w + 8.0 * ui, search_y, settings_w, search_h};
    const double view_y = search_y + search_h + 6.0 * ui;
    layout.footer_y = h - footer_h;
    layout.settings_view = Rect{layout.rail_w + 8.0 * ui, view_y, settings_w,
                                std::max(40.0 * ui, layout.footer_y - view_y - 6.0 * ui)};
    layout.footer = Rect{layout.rail_w + 8.0 * ui, layout.footer_y,
                         w - layout.rail_w - 18.0 * ui, footer_h};

    layout.row_h = std::max(22.0 * ui, 26.0 * ui * fscale);
    layout.group_h = std::max(30.0 * ui, 32.0 * ui * fscale);
    layout.group_pad = 4.0 * ui;
    layout.group_gap = 6.0 * ui;
    layout.rows_start = layout.settings_view.y;
    layout.group_ease.assign(cfg::kMaxMenuGroups, 0.0);
    layout.collapsed = false;

    const std::string needle = search != nullptr ? lower_copy(*search) : std::string();
    const std::vector<cfg::MenuItem> all_items = cfg::menu_items();
    const std::vector<cfg::TabGroupRef> groups = cfg::tab_groups(layout.tab);
    const Rect& sv = layout.settings_view;

    double y = layout.rows_start;
    for (const cfg::TabGroupRef& gref : groups) {
        if (gref.header_index < 0 ||
            gref.header_index >= static_cast<int>(all_items.size())) {
            continue;
        }
        const cfg::MenuItem& header = all_items[static_cast<std::size_t>(gref.header_index)];
        if (header.kind != cfg::ItemKind::Header || !header.is_group_header) continue;
        const int gid = std::clamp(header.group_index, 0, cfg::kMaxMenuGroups - 1);
        std::vector<int> visible;
        bool forced_open = false;
        if (!needle.empty()) {
            const bool header_match =
                header.label != nullptr && lower_copy(header.label).find(needle) != std::string::npos;
            if (header_match) {
                visible = gref.items;
                forced_open = true;
            } else {
                for (const int idx : gref.items) {
                    if (idx < 0 || idx >= static_cast<int>(all_items.size())) continue;
                    if (item_matches_search(all_items[static_cast<std::size_t>(idx)], needle)) {
                        visible.push_back(idx);
                    }
                }
                if (!visible.empty()) forced_open = true;
            }
            if (visible.empty()) continue;
        } else {
            visible = gref.items;
        }

        const bool open = forced_open || cfg::group_open[gid].load();
        const double ease = forced_open
                                ? 1.0
                                : ease_out_cubic(group_expand != nullptr ? group_expand[gid]
                                                                         : (open ? 1.0 : 0.0));
        layout.group_ease[static_cast<std::size_t>(gid)] = ease;

        const double full_content_h =
            layout.group_pad * 2.0 + static_cast<double>(visible.size()) * layout.row_h;
        const double anim_h = full_content_h * ease;

        const Rect header_rect{sv.x + 4.0 * ui, y, sv.w - 18.0 * ui, layout.group_h};
        layout.rows.push_back(header_rect);
        layout.row_items.push_back(gref.header_index);
        layout.row_group.push_back(gid);
        layout.row_header.push_back(1);
        layout.row_dimmed.push_back(0);
        layout.row_clip_top.push_back(header_rect.y);
        layout.row_clip_bottom.push_back(header_rect.y + header_rect.h);

        const double content_y = header_rect.y + header_rect.h;
        if (anim_h > 0.01) {
            layout.group_blocks.push_back(Rect{sv.x + 4.0 * ui, content_y,
                                               sv.w - 18.0 * ui, anim_h});
            double ry = content_y + layout.group_pad;
            const bool dim = header.group_toggle != nullptr && !header.group_toggle->load();
            for (const int idx : visible) {
                layout.rows.push_back(
                    Rect{sv.x + 9.0 * ui, ry, sv.w - 28.0 * ui, layout.row_h});
                layout.row_items.push_back(idx);
                layout.row_group.push_back(gid);
                layout.row_header.push_back(0);
                layout.row_dimmed.push_back(dim ? 1 : 0);
                layout.row_clip_top.push_back(content_y);
                layout.row_clip_bottom.push_back(content_y + anim_h);
                ry += layout.row_h;
            }
        }
        y = content_y + anim_h + layout.group_gap;
    }

    layout.content_bottom = y;
    const double view_bottom = layout.settings_view.y + layout.settings_view.h;
    layout.max_scroll = std::max(0.0, y - view_bottom + 8.0 * ui);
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

void draw_preview_panel(cairo_t* cr, const MenuLayout& layout) {
    const double ui = layout.ui;
    const Rect& pr = layout.preview;
    rounded_rect(cr, pr.x, pr.y, pr.w, pr.h, 4.0 * ui);
    set_color(cr, rgb(8, 4, 4), 0.96);
    cairo_fill_preserve(cr);
    cairo_set_line_width(cr, 1.0);
    set_color(cr, kRedLine);
    cairo_stroke(cr);
    draw_text_mid(cr, pr.x + 12.0 * ui, pr.y + 16.0 * ui, "// PREVIEW // TERRORIST", 11.0 * ui,
                  true, kRedBright);
    cairo_set_line_width(cr, 1.0);
    set_color(cr, kRedLine);
    cairo_move_to(cr, pr.x + 10.0 * ui, pr.y + 30.0 * ui);
    cairo_line_to(cr, pr.x + pr.w - 10.0 * ui, pr.y + 30.0 * ui);
    cairo_stroke(cr);

    const double body_x = pr.x + 8.0 * ui;
    const double body_y = pr.y + 36.0 * ui;
    const double body_w = pr.w - 16.0 * ui;
    const double body_h = pr.h - 44.0 * ui;
    cairo_save(cr);
    cairo_rectangle(cr, body_x, body_y, body_w, body_h);
    cairo_clip(cr);
    // faint preview grid
    set_color(cr, rgb(255, 26, 26), 0.06);
    cairo_set_line_width(cr, 1.0);
    for (double gx = body_x; gx < body_x + body_w; gx += 18.0 * ui) {
        cairo_move_to(cr, gx + 0.5, body_y);
        cairo_line_to(cr, gx + 0.5, body_y + body_h);
    }
    for (double gy = body_y; gy < body_y + body_h; gy += 18.0 * ui) {
        cairo_move_to(cr, body_x, gy + 0.5);
        cairo_line_to(cr, body_x + body_w, gy + 0.5);
    }
    cairo_stroke(cr);

    const double scale = std::min(1.25, std::min(body_w / 210.0, body_h / 270.0)) * ui;
    const double box_w = 92.0 * scale;
    const double box_h = 196.0 * scale;
    const double bx = body_x + (body_w - box_w) * 0.5;
    const double by = body_y + 34.0 * scale;
    const double cx = bx + box_w * 0.5;

    Rgb box_col = esp_palette(cfg::box_color_index.load());
    const double box_op = pct01(cfg::box_opacity_pct.load());
    const double box_lw = std::max(1.0, cfg::box_thickness_px.load() * ui);
    const double base_alpha = box_op;
    const bool glow_on = cfg::glow_enabled.load() && cfg::glow_intensity_pct.load() > 0;
    const double glow_strength = glow_on
        ? pct01(cfg::glow_intensity_pct.load()) *
              (0.85 + 0.15 * std::sin(seconds_now() * (0.5 + 2.0 * pct01(cfg::glow_pulse_pct.load())) * 2.2))
        : 0.0;
    const int glow_layers = std::clamp(cfg::glow_layers_count.load(), 4, 16);
    const double glow_spread = cfg::glow_spread_px.load() * ui;
    Rgb glow_col = cfg::glow_gradient.load() ? esp_palette(2) : box_col;

    // Preview silhouette (terrorist): dark body with red accents.
    const Rgb skin = rgb(52, 34, 30);
    const Rgb cloth = rgb(30, 24, 24);
    const Rgb dark = rgb(60, 12, 12);
    const double head_r = 10.0 * scale;
    const double head_cx = cx;
    const double head_cy = by + 25.0 * scale;
    cairo_arc(cr, head_cx, head_cy, head_r, 0.0, 6.283185307179586);
    set_color(cr, skin, 1.0);
    cairo_fill_preserve(cr);
    set_color(cr, dark, 0.9);
    cairo_set_line_width(cr, 1.5 * ui);
    cairo_stroke(cr);
    // torso
    cairo_rectangle(cr, cx - 17.0 * scale, by + 38.0 * scale, 34.0 * scale, 68.0 * scale);
    set_color(cr, cloth, 1.0);
    cairo_fill_preserve(cr);
    set_color(cr, dark, 0.85);
    cairo_stroke(cr);
    // legs
    cairo_set_line_width(cr, 9.0 * scale);
    set_color(cr, cloth, 1.0);
    cairo_move_to(cr, cx - 8.0 * scale, by + 104.0 * scale);
    cairo_line_to(cr, cx - 14.0 * scale, by + 190.0 * scale);
    cairo_stroke(cr);
    cairo_move_to(cr, cx + 8.0 * scale, by + 104.0 * scale);
    cairo_line_to(cr, cx + 14.0 * scale, by + 190.0 * scale);
    cairo_stroke(cr);
    // arms
    cairo_set_line_width(cr, 7.0 * scale);
    cairo_move_to(cr, cx - 16.0 * scale, by + 48.0 * scale);
    cairo_line_to(cr, cx - 30.0 * scale, by + 86.0 * scale);
    cairo_line_to(cr, cx - 18.0 * scale, by + 108.0 * scale);
    cairo_stroke(cr);
    cairo_move_to(cr, cx + 16.0 * scale, by + 48.0 * scale);
    cairo_line_to(cr, cx + 30.0 * scale, by + 84.0 * scale);
    cairo_line_to(cr, cx + 16.0 * scale, by + 98.0 * scale);
    cairo_stroke(cr);
    // AK silhouette
    cairo_set_line_width(cr, 4.0 * scale);
    set_color(cr, rgb(85, 70, 60), 1.0);
    cairo_move_to(cr, cx - 5.0 * scale, by + 94.0 * scale);
    cairo_line_to(cr, cx + 36.0 * scale, by + 72.0 * scale);
    cairo_stroke(cr);
    cairo_set_line_width(cr, 2.0 * scale);
    cairo_move_to(cr, cx + 8.0 * scale, by + 90.0 * scale);
    cairo_line_to(cr, cx + 10.0 * scale, by + 104.0 * scale);
    cairo_stroke(cr);

    const auto bone_pt = [&](int idx) -> std::pair<double, double> {
        switch (idx) {
            case 1: return {cx, by + 106.0 * scale};
            case 2: return {cx, by + 90.0 * scale};
            case 3: return {cx, by + 74.0 * scale};
            case 4: return {cx, by + 58.0 * scale};
            case 5: return {cx, by + 42.0 * scale};
            case 6: return {cx, by + 25.0 * scale};
            case 8: return {cx - 18.0 * scale, by + 44.0 * scale};
            case 9: return {cx - 30.0 * scale, by + 82.0 * scale};
            case 10: return {cx - 18.0 * scale, by + 106.0 * scale};
            case 12: return {cx + 18.0 * scale, by + 44.0 * scale};
            case 13: return {cx + 30.0 * scale, by + 82.0 * scale};
            case 14: return {cx + 18.0 * scale, by + 100.0 * scale};
            case 17: return {cx - 9.0 * scale, by + 108.0 * scale};
            case 18: return {cx - 12.0 * scale, by + 148.0 * scale};
            case 19: return {cx - 14.0 * scale, by + 190.0 * scale};
            case 20: return {cx + 9.0 * scale, by + 108.0 * scale};
            case 21: return {cx + 12.0 * scale, by + 148.0 * scale};
            case 22: return {cx + 14.0 * scale, by + 190.0 * scale};
            default: return {cx, by + 80.0 * scale};
        }
    };

    // Glow behind preview box.
    if (glow_strength > 0.01) {
        for (int i = glow_layers; i >= 1; --i) {
            const double tt = static_cast<double>(i) / glow_layers;
            const double exp = glow_spread * tt;
            set_color(cr, cfg::glow_gradient.load()
                              ? (tt > 0.55 ? glow_col : box_col)
                              : box_col,
                      0.16 * glow_strength * (1.0 - tt) * (1.0 - tt) * base_alpha);
            cairo_set_line_width(cr, std::max(1.0, 1.0 + glow_spread * 0.45 * (1.0 - tt)));
            rounded_rect(cr, bx - exp, by - exp, box_w + 2.0 * exp, box_h + 2.0 * exp,
                         std::max(0.0, cfg::box_radius_px.load() * ui));
            cairo_stroke(cr);
        }
    }

    // Box fill.
    if (cfg::box_fill_pct.load() > 0) {
        const double fa = pct01(cfg::box_fill_pct.load()) * base_alpha;
        set_color(cr, box_col, fa);
        rounded_rect(cr, bx, by, box_w, box_h, cfg::box_radius_px.load() * ui);
        cairo_fill(cr);
    }
    // Box outline.
    if (cfg::box_outline.load() && cfg::box_opacity_pct.load() > 0) {
        set_color(cr, kRed, 0.85 * base_alpha);
        cairo_set_line_width(cr, 1.0);
        rounded_rect(cr, bx - 2.0 * ui, by - 2.0 * ui, box_w + 4.0 * ui, box_h + 4.0 * ui,
                     cfg::box_radius_px.load() * ui + 2.0 * ui);
        cairo_stroke(cr);
    }
    // Box style.
    const int style = std::clamp(cfg::box_style_index.load(), 0, 3);
    const bool gradient_border = (style == 3) || (style == 0 && cfg::glow_gradient.load());
    if (style == 0 || style == 3) {
        if (gradient_border) {
            for (int s = 0; s < 4; ++s) {
                const double x0 = (s == 0 || s == 2) ? bx : (s == 1 ? bx + box_w : bx);
                const double y0 = s == 0 ? by : (s == 1 ? by : (s == 2 ? by + box_h : by + box_h));
                const double x1 = s == 0 ? bx + box_w : (s == 1 ? bx + box_w : (s == 2 ? bx : bx));
                const double y1 = s == 0 ? by : (s == 1 ? by + box_h : (s == 2 ? by + box_h : by));
                const Rgb c1 = box_col;
                const Rgb c2 = glow_col;
                set_color(cr, c1, base_alpha);
                cairo_set_line_width(cr, box_lw);
                cairo_move_to(cr, x0, y0);
                cairo_line_to(cr, (x0 + x1) * 0.5, (y0 + y1) * 0.5);
                cairo_stroke(cr);
                set_color(cr, c2, base_alpha);
                cairo_move_to(cr, (x0 + x1) * 0.5, (y0 + y1) * 0.5);
                cairo_line_to(cr, x1, y1);
                cairo_stroke(cr);
            }
        } else {
            rounded_rect(cr, bx, by, box_w, box_h, cfg::box_radius_px.load() * ui);
            set_color(cr, box_col, base_alpha);
            cairo_set_line_width(cr, box_lw);
            cairo_stroke(cr);
        }
    } else if (style == 1) {
        const double len = std::min(22.0 * scale, std::min(box_w, box_h) * 0.25);
        set_color(cr, box_col, base_alpha);
        cairo_set_line_width(cr, box_lw);
        const double xs[2] = {bx, bx + box_w};
        const double ys[2] = {by, by + box_h};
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
        set_color(cr, box_col, base_alpha);
        cairo_set_line_width(cr, box_lw);
        const double dash = 8.0 * scale;
        const double gap = 5.0 * scale;
        auto dashed = [&](double x0, double y0, double x1, double y1) {
            const double dx = x1 - x0, dy = y1 - y0;
            const double len = std::sqrt(dx * dx + dy * dy);
            const double ux = dx / std::max(1e-3, len), uy = dy / std::max(1e-3, len);
            for (double pos = 0; pos < len; pos += dash + gap) {
                cairo_move_to(cr, x0 + ux * pos, y0 + uy * pos);
                cairo_line_to(cr, x0 + ux * std::min(len, pos + dash), y0 + uy * std::min(len, pos + dash));
            }
            cairo_stroke(cr);
        };
        dashed(bx, by, bx + box_w, by);
        dashed(bx + box_w, by, bx + box_w, by + box_h);
        dashed(bx + box_w, by + box_h, bx, by + box_h);
        dashed(bx, by + box_h, bx, by);
    }

    if (cfg::esp_scanlines.load()) {
        cairo_save(cr);
        cairo_rectangle(cr, bx, by, box_w, box_h);
        cairo_clip(cr);
        set_color(cr, rgb(0, 0, 0), 0.30);
        cairo_set_line_width(cr, 1.0);
        for (double sy = by; sy < by + box_h; sy += 4.0 * ui) {
            cairo_move_to(cr, bx, std::floor(sy) + 0.5);
            cairo_line_to(cr, bx + box_w, std::floor(sy) + 0.5);
        }
        cairo_stroke(cr);
        cairo_restore(cr);
    }

    // Skeleton preview.
    if (cfg::skeleton_enabled.load()) {
        static const int links[][2] = {
            {1, 2}, {2, 3}, {3, 4}, {4, 5}, {5, 6}, {5, 8}, {8, 9}, {9, 10},
            {5, 12}, {12, 13}, {13, 14}, {1, 17}, {17, 18}, {18, 19},
            {1, 20}, {20, 21}, {21, 22}};
        const Rgb sk = esp_palette(cfg::skeleton_color_index.load());
        const double ska = pct01(cfg::skeleton_opacity_pct.load());
        for (const auto& ln : links) {
            const auto a = bone_pt(ln[0]);
            const auto b = bone_pt(ln[1]);
            cairo_set_line_width(cr, 3.0 * ui);
            set_color(cr, rgb(0, 0, 0), 0.6 * ska);
            cairo_move_to(cr, a.first, a.second);
            cairo_line_to(cr, b.first, b.second);
            cairo_stroke(cr);
            cairo_set_line_width(cr, std::max(1.0, cfg::skeleton_thickness_px.load() * ui));
            set_color(cr, sk, ska);
            cairo_move_to(cr, a.first, a.second);
            cairo_line_to(cr, b.first, b.second);
            cairo_stroke(cr);
        }
        if (cfg::skeleton_joints.load()) {
            set_color(cr, sk, ska);
            for (int i = 1; i < 23; ++i) {
                const auto p = bone_pt(i);
                cairo_arc(cr, p.first, p.second, 2.0 * ui, 0.0, 6.283185307179586);
                cairo_fill(cr);
            }
        }
    }

    // Head circle.
    if (cfg::head_circle_enabled.load()) {
        set_color(cr, esp_palette(cfg::head_color_index.load()),
                  pct01(cfg::head_opacity_pct.load()));
        cairo_set_line_width(cr, std::max(1.0, cfg::head_thickness_px.load() * ui));
        cairo_arc(cr, head_cx, head_cy, cfg::head_radius_px.load() * ui * 1.4, 0.0,
                  6.283185307179586);
        cairo_stroke(cr);
    }

    // Health bar preview according to position.
    const double hp_pct = 64.0 / 100.0;
    const Rgb hp_col = cfg::health_color_mode_index.load() == 1
                           ? esp_palette(cfg::health_color_index.load())
                           : rgb(255, 196, 0);
    if (cfg::esp_health.load()) {
        const int pos = std::clamp(cfg::health_position_index.load(), 0, 3);
        const double bw = std::max(2.0, cfg::health_width_px.load() * ui);
        const double b_op = pct01(cfg::health_opacity_pct.load());
        double rx = bx, ry = by, rw = 0, rh = 0;
        if (pos == 0) { rx = bx - 7.0 * ui - bw; ry = by; rw = bw; rh = box_h * hp_pct; }
        if (pos == 1) { rx = bx + box_w + 7.0 * ui; ry = by; rw = bw; rh = box_h * hp_pct; }
        if (pos == 2) { rx = bx; ry = by - 7.0 * ui - bw; rw = box_w * hp_pct; rh = bw; }
        if (pos == 3) { rx = bx; ry = by + box_h + 7.0 * ui; rw = box_w * hp_pct; rh = bw; }
        set_color(cr, rgb(0, 0, 0), 0.7 * b_op);
        cairo_rectangle(cr, rx - 1.0, ry - 1.0, rw + 2.0, rh + 2.0);
        cairo_fill(cr);
        set_color(cr, hp_col, b_op);
        cairo_rectangle(cr, rx, ry, rw, rh);
        cairo_fill(cr);
        if (cfg::health_show_number.load()) {
            set_mono(cr, 10.0 * ui, false);
            const std::string hp = "64";
            const double tw = text_width(cr, hp);
            draw_text_shadow(cr, rx - 4.0 * ui - tw, ry + rh + 4.0 * ui, hp, 10.0 * ui, false,
                             hp_col, 0.95 * b_op);
        }
    }
    if (cfg::armor_enabled.load()) {
        const int pos = std::clamp(cfg::health_position_index.load(), 0, 3);
        const double bw = std::max(2.0, cfg::armor_width_px.load() * ui);
        const double a_op = pct01(cfg::armor_opacity_pct.load());
        const double apct = 0.73;
        const double extra = (cfg::esp_health.load() ? cfg::health_width_px.load() * ui + 3.0 * ui : 0.0);
        double rx = bx, ry = by, rw = 0, rh = 0;
        if (pos == 0) { rx = bx - 7.0 * ui - extra - bw; ry = by; rw = bw; rh = box_h * apct; }
        if (pos == 1) { rx = bx + box_w + 7.0 * ui + extra; ry = by; rw = bw; rh = box_h * apct; }
        if (pos == 2) { rx = bx; ry = by - 7.0 * ui - extra - bw; rw = box_w * apct; rh = bw; }
        if (pos == 3) { rx = bx; ry = by + box_h + 7.0 * ui + extra; rw = box_w * apct; rh = bw; }
        set_color(cr, rgb(77, 195, 255), a_op);
        cairo_rectangle(cr, rx, ry, rw, rh);
        cairo_fill(cr);
    }

    // Filename labels.
    const double font_px = std::max(9.0, cfg::name_font_px.load() * ui);
    if (cfg::names_enabled.load()) {
        set_mono(cr, font_px, false);
        const std::string nm = "TERRORIST";
        const double nw = text_width(cr, nm);
        const Rgb nc = esp_palette(cfg::name_color_index.load());
        draw_text_shadow(cr, bx + (box_w - nw) * 0.5, by - 8.0 * ui, nm, font_px, false, nc,
                         0.95 * pct01(cfg::name_opacity_pct.load()));
    }
    if (cfg::weapons_enabled.load()) {
        set_mono(cr, 10.0 * ui, false);
        const std::string wp = "AK-47";
        const double ww = text_width(cr, wp);
        const Rgb wc = esp_palette(cfg::weapon_color_index.load());
        draw_text_shadow(cr, bx + (box_w - ww) * 0.5, by + box_h + 15.0 * ui, wp, 10.0 * ui,
                         false, wc, 0.95 * pct01(cfg::weapon_opacity_pct.load()));
    }
    if (cfg::esp_distance.load()) {
        set_mono(cr, 10.0 * ui, false);
        const std::string ds = cfg::distance_format_index.load() == 1 ? "82ft" : "25m";
        const double dw = text_width(cr, ds);
        const Rgb dc = esp_palette(cfg::distance_color_index.load());
        double dy = by + box_h + 34.0 * ui;
        if (!cfg::weapons_enabled.load()) dy -= 12.0 * ui;
        draw_text_shadow(cr, bx + (box_w - dw) * 0.5, dy, ds, 10.0 * ui, false, dc,
                         0.95 * pct01(cfg::distance_opacity_pct.load()));
    }
    if (cfg::esp_snaplines.load()) {
        const Rgb sc = esp_palette(cfg::snapline_color_index.load());
        const double y0 = cfg::snapline_origin_index.load() == 1 ? body_y + body_h * 0.5
                                                                 : body_y + body_h - 2.0 * ui;
        set_color(cr, sc, pct01(cfg::snapline_opacity_pct.load()));
        cairo_set_line_width(cr, 1.2 * ui);
        cairo_move_to(cr, body_x + body_w * 0.5, y0);
        cairo_line_to(cr, bx + box_w * 0.5, by + box_h);
        cairo_stroke(cr);
    }
    if (cfg::view_direction_enabled.load()) {
        const Rgb vc = esp_palette(cfg::view_color_index.load());
        set_color(cr, vc, pct01(cfg::view_opacity_pct.load()));
        cairo_set_line_width(cr, 1.5 * ui);
        cairo_move_to(cr, head_cx, head_cy);
        cairo_line_to(cr, head_cx + 52.0 * ui, head_cy - 22.0 * ui);
        cairo_stroke(cr);
    }

    // Preview corner label.
    draw_text_mid(cr, body_x + 6.0 * ui, body_y + body_h - 12.0 * ui, "LIVE ESP PREVIEW",
                  9.0 * ui, false, kFooter);
    cairo_restore(cr);
}

Rect group_gear_rect(const MenuLayout& layout, const Rect& header_row);

void draw_group_gear(cairo_t* cr, double cx, double cy, double radius, double rotation,
                     const Rgb& color, double alpha, double glow) {
    if (glow > 0.01) {
        for (int i = 2; i >= 1; --i) {
            set_color(cr, color, 0.12 * glow * alpha);
            cairo_arc(cr, cx, cy, radius + i * 2.2, 0.0, 2.0 * kPi);
            cairo_fill(cr);
        }
    }
    set_color(cr, color, alpha);
    cairo_set_line_width(cr, 1.8);
    for (int i = 0; i < 6; ++i) {
        const double ang = rotation + static_cast<double>(i) * (2.0 * kPi / 6.0);
        const double ca = std::cos(ang), sa = std::sin(ang);
        cairo_move_to(cr, cx + ca * radius * 0.76, cy + sa * radius * 0.76);
        cairo_line_to(cr, cx + ca * radius * 1.18, cy + sa * radius * 1.18);
        cairo_stroke(cr);
    }
    cairo_arc(cr, cx, cy, radius * 0.78, 0.0, 2.0 * kPi);
    cairo_stroke(cr);
    cairo_arc(cr, cx, cy, radius * 0.26, 0.0, 2.0 * kPi);
    cairo_fill(cr);
}

void draw_group_switch(cairo_t* cr, double x, double y, double w, double h, bool on,
                       double alpha) {
    const double radius = h * 0.5;
    rounded_rect(cr, x, y, w, h, radius);
    const Rgb bg = on ? kRed : rgb(26, 14, 18);
    set_color(cr, bg, 0.95 * alpha);
    cairo_fill_preserve(cr);
    set_color(cr, on ? kRedBright : rgb(120, 46, 50), alpha);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
    if (on) {
        stroke_glow(cr, x, y, w, h, kRed, 0.8);
    }
    const double kr = h * 0.5 - 2.5;
    const double kx = on ? x + w - radius : x + radius;
    cairo_arc(cr, kx, y + h * 0.5, kr, 0.0, 2.0 * kPi);
    set_color(cr, on ? rgb(255, 236, 238) : rgb(135, 76, 80), alpha);
    cairo_fill(cr);
}

void draw_dotted_leader(cairo_t* cr, double x0, double x1, double y, double alpha) {
    if (x1 <= x0 + 4.0) return;
    set_color(cr, kRedLine, 0.9 * alpha);
    for (double x = x0; x < x1; x += 5.0) {
        cairo_arc(cr, x, y, 1.0, 0.0, 2.0 * kPi);
        cairo_fill(cr);
    }
}

void draw_menu(cairo_t* cr, double mx, double my, const MenuLayout& layout,
               const OverlayFrame& frame, int hover_row, int hover_tab, bool hover_gear,
               bool hover_close, bool hover_panic, bool panic_armed, bool reset_armed,
               bool esp_open, int hover_search, bool search_editing,
               const std::string& search_query, double scroll, const MenuAnim& anim,
               int hover_gear_group,
               const std::array<double, cfg::kMaxMenuGroups>& gear_hover) {
    const double ui = layout.ui;
    const double header_h = layout.header_h;
    const double content_x = layout.rail_w;
    const double content_w = layout.w - layout.rail_w;

    const double radius = cfg::corner_px() * ui;
    if (cfg::menu_shadow.load()) {
        // Rounded drop shadow (no square behind the rounded corners).
        rounded_rect(cr, mx + 6.0 * ui, my + 6.0 * ui, layout.w, layout.h, radius);
        set_color(cr, rgb(0, 0, 0), 0.50);
        cairo_fill(cr);
    }
    cairo_save(cr);
    cairo_translate(cr, mx, my);
    // Everything inside the panel is clipped to the rounded silhouette so
    // scanlines, noise, vignette and fills never leak into the corners.
    cairo_save(cr);
    rounded_rect(cr, 0, 0, layout.w, layout.h, radius);
    cairo_clip(cr);

    const double bg_alpha = cfg::background_opacity() * (0.55 + 0.45 * cfg::window_opacity());
    rounded_rect(cr, 0, 0, layout.w, layout.h, radius);
    set_color(cr, kBlack, bg_alpha);
    cairo_fill(cr);

    const double scan = pct01(cfg::scanline_intensity.load());
    if (cfg::menu_scanlines.load() && scan > 0.0) {
        cairo_set_line_width(cr, 1.0);
        set_color(cr, rgb(32, 8, 8), 0.32 * scan);
        for (double y = 0.0; y < layout.h; y += 3.0 * ui) {
            const double py = std::floor(y) + 0.5;
            cairo_move_to(cr, 0.0, py);
            cairo_line_to(cr, layout.w, py);
        }
        cairo_stroke(cr);
    }
    if (cfg::blur_background.load()) {
        for (double by = 0.0; by < layout.h; by += 6.0 * ui) {
            cairo_rectangle(cr, 0.0, by, layout.w, 3.0 * ui);
            set_color(cr, rgb(60, 26, 26), 0.035);
            cairo_fill(cr);
        }
    }
    if (cfg::vignette.load()) {
        cairo_pattern_t* vg = cairo_pattern_create_radial(
            layout.w * 0.5, layout.h * 0.5, std::min(layout.w, layout.h) * 0.30,
            layout.w * 0.5, layout.h * 0.5, std::max(layout.w, layout.h) * 0.72);
        cairo_pattern_add_color_stop_rgba(vg, 0.0, 0, 0, 0, 0);
        cairo_pattern_add_color_stop_rgba(vg, 1.0, 0, 0, 0, 0.52);
        cairo_set_source(cr, vg);
        cairo_paint(cr);
        cairo_pattern_destroy(vg);
    }
    // Noise
    {
        unsigned int seed = static_cast<unsigned int>(seconds_now() * 1000.0) * 2654435761u;
        for (int i = 0; i < 130; ++i) {
            seed = seed * 1664525u + 1013904223u;
            const double nx = static_cast<double>(seed % 100000u) / 100000.0 * layout.w;
            seed = seed * 1664525u + 1013904223u;
            const double ny = static_cast<double>(seed % 100000u) / 100000.0 * layout.h;
            cairo_rectangle(cr, nx, ny, 1.0, 1.0);
            set_color(cr, kRed, 0.05);
            cairo_fill(cr);
        }
    }

    // rail
    cairo_rectangle(cr, layout.rail.x, layout.rail.y, layout.rail.w, layout.rail.h);
    set_color(cr, rgb(12, 6, 6), 0.96);
    cairo_fill(cr);
    set_color(cr, kRedLine);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, layout.rail.x + layout.rail.w - 0.5, layout.rail.y);
    cairo_line_to(cr, layout.rail.x + layout.rail.w - 0.5, layout.rail.y + layout.rail.h);
    cairo_stroke(cr);

    const double border = 1.5 * cfg::border_px();
    stroke_glow(cr, 1.0, 1.0, layout.w - 2.0, layout.h - 2.0, kRed, 0.55);
    rounded_rect(cr, border * 0.5, border * 0.5, layout.w - border, layout.h - border, radius);
    cairo_set_line_width(cr, border);
    set_color(cr, kRed);
    cairo_stroke(cr);

    // Header
    cairo_rectangle(cr, 1.0, 1.0, layout.w - 2.0, header_h - 1.0);
    set_color(cr, rgb(16, 6, 6));
    cairo_fill(cr);
    set_color(cr, kRedLine);
    cairo_move_to(cr, 0.0, header_h - 0.5);
    cairo_line_to(cr, layout.w, header_h - 0.5);
    cairo_stroke(cr);
    {
        std::string tab_title = cfg::menu_tabs()[layout.tab].label;
        for (char& ch : tab_title) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        const std::string title = "x3d://cs2  //  " + tab_title;
        draw_text_mid(cr, 14.0 * ui, header_h * 0.5, title, 15.0 * ui, true, kRedBright);
        // Connection status + live FPS/ping chip.
        const bool connected = frame.has_local && frame.pid > 0;
        const std::string status =
            std::string(connected ? "CONNECTED" : "DISCONNECTED") + " // " +
            (frame.fps > 0 ? std::to_string(frame.fps) + " fps" : std::string("N/A fps")) +
            " // " +
            (frame.ping > 0 ? std::to_string(frame.ping) + " ms" : std::string("ping N/A"));
        set_mono(cr, 15.0 * ui, true);
        const double title_w = text_width(cr, title);
        set_mono(cr, 10.0 * ui, true);
        const double status_w = text_width(cr, status);
        const double pill_x = 14.0 * ui + title_w + 18.0 * ui;
        const double pill_w = status_w + 22.0 * ui;
        const double pill_right = layout.panic.x - 12.0 * ui;
        if (pill_x + pill_w <= pill_right) {
            rounded_rect(cr, pill_x, header_h * 0.5 - 9.0 * ui, pill_w, 18.0 * ui, 9.0 * ui);
            set_color(cr, rgb(14, 6, 8), 0.92);
            cairo_fill_preserve(cr);
            set_color(cr, connected ? rgb(0, 150, 80) : rgb(130, 30, 30), 0.75);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
            const Rgb st_col = connected ? rgb(0, 230, 118) : rgb(255, 80, 80);
            cairo_arc(cr, pill_x + 9.0 * ui, header_h * 0.5, 2.2 * ui, 0, 2.0 * kPi);
            set_color(cr, st_col, 0.95);
            cairo_fill(cr);
            draw_text_at(cr, pill_x + 16.0 * ui,
                         header_h * 0.5 + 3.5 * ui, status);
            set_color(cr, st_col, 0.92);
        } else {
            // Narrow window: keep only the status text clipped before PANIC.
            const double avail = std::max(0.0, pill_right - pill_x);
            if (avail > 30.0 * ui) {
                draw_text_clipped(cr, pill_x, header_h * 0.5,
                                  (connected ? "● CONNECTED" : "● DISCONNECTED"),
                                  10.0 * ui, true,
                                  connected ? rgb(0, 230, 118) : rgb(255, 80, 80), avail);
            }
        }
    }

    // Panic button
    {
        const Rect& pb = layout.panic;
        rounded_rect(cr, pb.x, pb.y, pb.w, pb.h, 12.0 * ui);
        set_color(cr, hover_panic ? kRed : rgb(44, 7, 10), hover_panic ? 0.95 : 0.95);
        cairo_fill_preserve(cr);
        set_color(cr, panic_armed ? kRedBright : kRed);
        cairo_set_line_width(cr, panic_armed ? 1.8 : 1.0);
        cairo_stroke(cr);
        if (hover_panic || panic_armed) {
            stroke_glow(cr, pb.x, pb.y, pb.w, pb.h, kRed, panic_armed ? 1.8 : 1.3);
        }
        set_mono(cr, 11.0 * ui, true);
        cairo_font_extents_t pfe{};
        cairo_font_extents(cr, &pfe);
        const char* plabel = panic_armed ? "CONFIRM" : "PANIC";
        const double lw = text_width(cr, plabel);
        set_color(cr, hover_panic ? kBlack : kRedBright);
        draw_text_at(cr, pb.x + (pb.w - lw) * 0.5,
                     pb.y + pb.h * 0.5 + (pfe.ascent - pfe.descent) * 0.5, plabel);
    }
    // Close
    if (hover_close) {
        cairo_rectangle(cr, layout.close.x, 1.0, layout.close.w, header_h - 2.0);
        set_color(cr, kRed, 0.18);
        cairo_fill(cr);
        stroke_glow(cr, layout.close.x, 1.0, layout.close.w, header_h - 2.0, kRed, 1.0);
    }
    set_mono(cr, 13.0 * ui, true);
    cairo_font_extents_t fe{};
    cairo_font_extents(cr, &fe);
    const double xw = text_width(cr, "X");
    set_color(cr, hover_close ? kRed : kTitleText);
    draw_text_at(cr, layout.close.x + (layout.close.w - xw) * 0.5,
                 header_h * 0.5 + (fe.ascent - fe.descent) * 0.5, "X");

    // Left rail: section tabs (ESP, VISUAL, MOVEMENT, COMBAT, RAGE, HUD, SKINS, CUSTOM, MISC)
    {
        const cfg::MenuTabInfo* tabs = cfg::menu_tabs();
        draw_text_mid(cr, layout.rail.x + 12.0 * ui, header_h + 12.0 * ui, "// sections",
                      10.0 * ui, true, kDim);
        cairo_set_line_width(cr, 1.0);
        set_color(cr, kRedLine);
        cairo_move_to(cr, layout.rail.x + 12.0 * ui, header_h + 24.0 * ui + 0.5);
        cairo_line_to(cr, layout.rail.x + layout.rail.w - 12.0 * ui,
                      header_h + 24.0 * ui + 0.5);
        cairo_stroke(cr);
        for (int i = 0; i < static_cast<int>(layout.tabs.size()); ++i) {
            const Rect& tr = layout.tabs[static_cast<std::size_t>(i)];
            const bool active = i == layout.tab;
            const bool hover = i == hover_tab;
            if (active) {
                cairo_rectangle(cr, tr.x, tr.y, tr.w, tr.h);
                set_color(cr, rgb(36, 8, 8));
                cairo_fill(cr);
                stroke_glow(cr, tr.x, tr.y, tr.w, tr.h, kRed, 0.9);
                cairo_rectangle(cr, tr.x, tr.y, 3.0 * ui, tr.h);
                set_color(cr, kRed);
                cairo_fill(cr);
                cairo_set_line_width(cr, 1.0);
                set_color(cr, kRed);
                cairo_rectangle(cr, tr.x + 0.5, tr.y + 0.5, tr.w - 1.0, tr.h - 1.0);
                cairo_stroke(cr);
            } else if (hover) {
                cairo_rectangle(cr, tr.x, tr.y, tr.w, tr.h);
                set_color(cr, kRed, 0.08);
                cairo_fill(cr);
                cairo_rectangle(cr, tr.x, tr.y, 2.0 * ui, tr.h);
                set_color(cr, kRedLine);
                cairo_fill(cr);
            }
            const Rgb inactive_label = rgb(255, 59, 59);
            const Rgb inactive_tag = rgb(190, 62, 62);
            draw_text_mid(cr, tr.x + 12.0 * ui, tr.y + tr.h * 0.5, tabs[i].tag, 10.5 * ui,
                          true, active ? kRedBright : inactive_tag);
            draw_text_mid(cr, tr.x + 36.0 * ui, tr.y + tr.h * 0.5, tabs[i].label,
                          12.0 * ui, true, active ? kWhite : inactive_label);
        }
    }
    (void)hover_gear;

    (void)esp_open;
    // Search bar above the scrollable settings area.
    {
        const Rect& sr = layout.search;
        rounded_rect(cr, sr.x, sr.y, sr.w, sr.h, 4.0 * ui);
        set_color(cr, rgb(12, 5, 6), 0.95);
        cairo_fill_preserve(cr);
        set_color(cr, search_editing ? kRedBright
                                     : (hover_search ? kRed : kRedLine),
                      search_editing ? 0.95 : 0.9);
        cairo_set_line_width(cr, search_editing ? 1.5 : 1.0);
        cairo_stroke(cr);
        if (search_editing) {
            stroke_glow(cr, sr.x, sr.y, sr.w, sr.h, kRed, 0.9);
        }
        std::string shown;
        if (search_editing) {
            shown = "> " + search_query;
            if (std::fmod(seconds_now(), 1.0) < 0.55) shown += "_";
        } else if (!search_query.empty()) {
            shown = "> " + search_query;
        } else {
            shown = "> search settings... (click to type, ESC clears)";
        }
        const Rgb col = search_query.empty() && !search_editing ? kDim : kWhite;
        draw_text_clipped(cr, sr.x + 10.0 * ui, sr.y + sr.h * 0.5, shown,
                          std::min(12.0 * ui, sr.h * 0.48), false, col,
                          sr.w - 20.0 * ui);
    }
    {
        const Rect& sv = layout.settings_view;
        rounded_rect(cr, sv.x, sv.y, sv.w, sv.h, 4.0 * ui);
        set_color(cr, rgb(8, 4, 4), 0.94);
        cairo_fill_preserve(cr);
        set_color(cr, kRedLine);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
        cairo_save(cr);
        cairo_rectangle(cr, sv.x + 2.0, sv.y + 2.0, sv.w - 4.0, sv.h - 4.0);
        cairo_clip(cr);
        const auto items = cfg::menu_items();
        const double row_px = std::min(13.0 * ui, layout.row_h * 0.50);
        if (layout.rows.empty()) {
            draw_text_mid(cr, sv.x + 24.0 * ui, sv.y + 40.0 * ui,
                          search_query.empty() ? "// no settings on this tab"
                                               : "// no groups match your search",
                          12.0 * ui, false, kFooter);
        }

        // Soft card background for each expanded group (grows with the animation).
        for (const Rect& block : layout.group_blocks) {
            const Rect b{block.x, block.y - scroll, block.w, block.h};
            if (b.y + b.h < sv.y || b.y > sv.y + sv.h) continue;
            rounded_rect(cr, b.x, b.y, b.w, b.h, 5.0 * ui);
            set_color(cr, rgb(6, 3, 5), 0.90);
            cairo_fill_preserve(cr);
            set_color(cr, kRedLine, 0.75);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
            cairo_rectangle(cr, b.x, b.y + 3.0 * ui, 2.0 * ui, std::max(0.0, b.h - 6.0 * ui));
            set_color(cr, kRedLine, 0.9);
            cairo_fill(cr);
        }

        for (std::size_t i = 0; i < layout.rows.size(); ++i) {
            const Rect base = layout.rows[i];
            const Rect row{base.x, base.y - scroll, base.w, base.h};
            if (row.y + row.h < sv.y || row.y > sv.y + sv.h) continue;
            const int idx = layout.row_items[i];
            if (idx < 0 || idx >= static_cast<int>(items.size())) continue;
            const cfg::MenuItem& item = items[static_cast<std::size_t>(idx)];
            const bool is_group_header =
                i < layout.row_header.size() && layout.row_header[i] != 0;
            const bool hover = static_cast<int>(i) == hover_row;
            if (is_group_header) {
                const int gid = i < layout.row_group.size()
                                    ? layout.row_group[i]
                                    : std::clamp(item.group_index, 0, cfg::kMaxMenuGroups - 1);
                const double ease = gid >= 0 && gid < static_cast<int>(layout.group_ease.size())
                                        ? layout.group_ease[static_cast<std::size_t>(gid)]
                                        : 0.0;
                const bool open = ease > 0.02;
                const bool toggle_on =
                    item.group_toggle != nullptr && item.group_toggle->load();
                const double ghover =
                    gid >= 0 && gid < static_cast<int>(gear_hover.size())
                        ? gear_hover[static_cast<std::size_t>(gid)]
                        : 0.0;
                const bool gear_hovered = hover_gear_group == gid;
                rounded_rect(cr, row.x, row.y, row.w, row.h, 5.0 * ui);
                set_color(cr, open ? rgb(22, 8, 12) : (hover ? rgb(20, 8, 11) : rgb(13, 8, 10)),
                          0.96);
                cairo_fill_preserve(cr);
                if (hover || open) {
                    set_color(cr, open ? kRed : kRedLine, open ? 0.85 : 0.8);
                    cairo_set_line_width(cr, 1.0);
                    cairo_stroke(cr);
                } else {
                    set_color(cr, kRedLine, 0.85);
                    cairo_set_line_width(cr, 1.0);
                    cairo_stroke(cr);
                }
                if (open && cfg::glow_factor() > 0.01) {
                    stroke_glow(cr, row.x, row.y, row.w, row.h, kRed, 0.35 * ease);
                }
                if (ease > 0.01) {
                    cairo_rectangle(cr, row.x, row.y + 5.0 * ui, 3.0 * ui,
                                    row.h - 10.0 * ui);
                    set_color(cr, kRed, 0.95 * ease);
                    cairo_fill(cr);
                }
                // Function toggle.
                draw_group_switch(cr, row.x + 10.0 * ui,
                                  row.y + (row.h - 18.0 * ui) * 0.5, 36.0 * ui, 18.0 * ui,
                                  toggle_on, toggle_on ? 1.0 : 0.88);
                // Title + dotted leader + gear.
                const Rgb title_col = open ? kRedBright
                                           : (item.group_toggle != nullptr && !toggle_on
                                                  ? rgb(196, 132, 136)
                                                  : kWhite);
                const double title_x = row.x + 56.0 * ui;
                const double title_max = std::max(20.0 * ui, row.w - 56.0 * ui - 48.0 * ui);
                draw_text_clipped(cr, title_x, row.y + row.h * 0.5, item.label, row_px + 1.0 * ui,
                                  true, title_col, title_max);
                const Rect gear = group_gear_rect(layout, row);
                set_mono(cr, row_px + 1.0 * ui, true);
                const double title_w = std::min(text_width(cr, item.label), title_max);
                draw_dotted_leader(cr, title_x + title_w + 8.0 * ui, gear.x - 6.0 * ui,
                                   row.y + row.h * 0.5, 0.9);
                const double rotation = ease_out_cubic(ease) * (kPi * 0.5);
                const Rgb gear_col = gear_hovered
                                         ? rgb(255, 104, 118)
                                         : (open ? kRedBright : kTitleText);
                const double glow = (open ? 0.55 * ease : 0.0) + ghover * 0.65;
                draw_group_gear(cr, gear.x + gear.w * 0.5, gear.y + gear.h * 0.5, 7.6 * ui,
                                rotation, gear_col, 0.96, glow);
                continue;
            }

            const double clip_top = i < layout.row_clip_top.size()
                                        ? layout.row_clip_top[i] - scroll
                                        : row.y;
            const double clip_bottom = i < layout.row_clip_bottom.size()
                                           ? layout.row_clip_bottom[i] - scroll
                                           : row.y + row.h;
            const double vis_top = std::max(sv.y + 2.0, clip_top);
            const double vis_bottom = std::min(sv.y + sv.h - 2.0, clip_bottom);
            if (vis_bottom <= vis_top) continue;
            cairo_save(cr);
            cairo_rectangle(cr, sv.x + 2.0, vis_top, sv.w - 4.0, vis_bottom - vis_top);
            cairo_clip(cr);

            const bool dimmed =
                (i < layout.row_dimmed.size() && layout.row_dimmed[i] != 0) ||
                cfg::item_is_dimmed(item);
            const Rgb accent = dimmed ? rgb(104, 43, 47) : kRed;
            const Rgb accent_bright = dimmed ? rgb(136, 62, 66) : kRedBright;
            const Rgb primary_text = dimmed ? rgb(124, 78, 80) : kWhite;
            const Rgb secondary_text = dimmed ? rgb(104, 62, 64) : kLabelOff;
            const double hov = anim.row(static_cast<int>(i));
            const double flash = anim.flash(static_cast<int>(i));
            const bool slider = cfg::row_is_slider(item);
            const bool choice = item.kind == cfg::ItemKind::Choice;
            const bool on = cfg::row_is_active(item);
            const double bg_a = (on ? 0.05 : 0.0) + 0.05 * hov + 0.12 * flash + (hover ? 0.04 : 0.0);
            if (bg_a > 0.005) {
                cairo_rectangle(cr, row.x, row.y, row.w, row.h);
                set_color(cr, accent, bg_a * (dimmed ? 0.55 : 1.0));
                cairo_fill(cr);
            }
            if (on || hover) {
                cairo_rectangle(cr, row.x, row.y, 2.0 * ui, row.h);
                set_color(cr, on ? accent : kRedLine, on ? 0.95 : 0.6);
                cairo_fill(cr);
            }
            if (slider) {
                const double label_gap = std::min(row.w * 0.52, 200.0 * ui);
                const double track_x = row.x + label_gap;
                const double track_w = std::max(14.0, row.w - label_gap - 74.0 * ui);
                const double track_y = row.y + row.h * 0.5;
                draw_text_clipped(cr, row.x + 10.0 * ui, track_y, item.label, row_px, false,
                                  secondary_text, label_gap - 16.0 * ui);
                const double th = 4.0 * ui;
                rounded_rect(cr, track_x, track_y - th, track_w, th * 2.0, th);
                set_color(cr, rgb(28, 14, 16), 0.98);
                cairo_fill(cr);
                const double fill = cfg::item_slider_fraction(item);
                if (fill > 0.001) {
                    const double fw = std::max(th * 2.0, track_w * fill);
                    cairo_pattern_t* grad = cairo_pattern_create_linear(track_x, 0.0,
                                                                        track_x + fw, 0.0);
                    cairo_pattern_add_color_stop_rgba(grad, 0.0, accent.r * 0.55,
                                                      accent.g * 0.55, accent.b * 0.55, 0.95);
                    cairo_pattern_add_color_stop_rgba(grad, 1.0, accent.r, accent.g,
                                                      accent.b, 1.0);
                    cairo_set_source(cr, grad);
                    rounded_rect(cr, track_x, track_y - th, fw, th * 2.0, th);
                    cairo_fill(cr);
                    cairo_pattern_destroy(grad);
                }
                const double kx = track_x + track_w * fill;
                for (int gi = 3; gi >= 1; --gi) {
                    cairo_arc(cr, kx, track_y, (5.0 + gi * 1.8) * ui, 0.0, 6.283185307179586);
                    set_color(cr, accent, (hover ? 0.16 : 0.10) * (dimmed ? 0.3 : 1.0));
                    cairo_fill(cr);
                }
                cairo_arc(cr, kx, track_y, 5.4 * ui, 0.0, 6.283185307179586);
                set_color(cr, accent_bright);
                cairo_fill_preserve(cr);
                set_color(cr, hover && !dimmed ? rgb(255, 150, 150) : accent, 0.95);
                cairo_set_line_width(cr, hover && !dimmed ? 2.0 * ui : 1.5 * ui);
                cairo_stroke(cr);
                cairo_arc(cr, kx, track_y, 2.1 * ui, 0.0, 6.283185307179586);
                set_color(cr, dimmed ? rgb(160, 110, 112) : rgb(255, 226, 230));
                cairo_fill(cr);
                const std::string opt = cfg::item_option_text(item);
                set_mono(cr, std::min(12.0 * ui, row.h * 0.46), true);
                const double ow = text_width(cr, opt);
                set_color(cr, accent_bright);
                draw_text_at(cr, row.x + row.w - 8.0 * ui - ow, track_y + 4.5 * ui, opt);
            } else {
                const double cb_x = row.x + 10.0 * ui;
                const double cb_y = row.y + row.h * 0.5;
                if (item.kind == cfg::ItemKind::Toggle) {
                    const double s = 12.0 * ui;
                    const double bx = cb_x + 1.0 * ui, by = cb_y - s * 0.5;
                    if (on) {
                        if (!dimmed) {
                            for (int gi = 3; gi >= 1; --gi) {
                                rounded_rect(cr, bx - gi * 1.5 * ui, by - gi * 1.5 * ui,
                                             s + gi * 3.0 * ui, s + gi * 3.0 * ui, 3.0 * ui);
                                set_color(cr, accent, 0.10);
                                cairo_fill(cr);
                            }
                        }
                        rounded_rect(cr, bx, by, s, s, 2.5 * ui);
                        set_color(cr, accent);
                        cairo_fill_preserve(cr);
                        set_color(cr, accent_bright);
                        cairo_set_line_width(cr, 1.0);
                        cairo_stroke(cr);
                        cairo_set_line_width(cr, 1.8 * ui);
                        set_color(cr, rgb(8, 4, 4));
                        cairo_move_to(cr, bx + 2.8 * ui, by + s * 0.52);
                        cairo_line_to(cr, bx + s * 0.43, by + s * 0.76);
                        cairo_line_to(cr, bx + s * 0.78, by + s * 0.24);
                        cairo_stroke(cr);
                    } else {
                        rounded_rect(cr, bx, by, s, s, 2.5 * ui);
                        set_color(cr, rgb(16, 8, 10), 0.95);
                        cairo_fill_preserve(cr);
                        set_color(cr, hover && !dimmed ? rgb(255, 90, 90)
                                                       : rgb(125, 48, 48));
                        cairo_set_line_width(cr, 1.2 * ui);
                        cairo_stroke(cr);
                    }
                } else {
                    const char* check = cfg::item_check_text(item);
                    if (check[0] != '\0') {
                        set_mono(cr, row_px, true);
                        cairo_font_extents_t cfe{};
                        cairo_font_extents(cr, &cfe);
                        set_color(cr, on ? accent_bright : rgb(190, 66, 70));
                        draw_text_at(cr, cb_x, cb_y + (cfe.ascent - cfe.descent) * 0.5, check);
                    }
                }
                double label_max = row.w - 70.0 * ui;
                if (choice) label_max = std::max(40.0, row.w * 0.52 - 60.0 * ui);
                std::string row_label = item.label ? item.label : "";
                if (item.kind == cfg::ItemKind::Action) {
                    if (panic_armed && row_label.find("PANIC") != std::string::npos) {
                        row_label = "CONFIRM // PANIC";
                    } else if (reset_armed && row_label.find("RESET") != std::string::npos) {
                        row_label = "CONFIRM // RESET";
                    }
                }
                const Rgb label_col = dimmed ? secondary_text
                                             : (on ? primary_text : kLabelOff);
                draw_text_clipped(cr, row.x + 46.0 * ui, cb_y, row_label, row_px, false,
                                  label_col, label_max);
                if (choice) {
                    const std::string opt = cfg::item_option_text(item);
                    set_mono(cr, std::min(12.0 * ui, row.h * 0.46), true);
                    cairo_font_extents_t ofe{};
                    cairo_font_extents(cr, &ofe);
                    const double ow = text_width(cr, opt);
                    set_color(cr, accent_bright);
                    draw_text_at(cr, row.x + row.w - 8.0 * ui - ow,
                                 cb_y + (ofe.ascent - ofe.descent) * 0.5, opt);
                }
            }
            cairo_restore(cr);
        }
        cairo_restore(cr);
        if (layout.max_scroll > 0.01) {
            const double bar_x = sv.x + sv.w - 6.0 * ui;
            const double bar_h = std::max(24.0 * ui, sv.h * sv.h / (sv.h + layout.max_scroll));
            const double bar_y = sv.y + (sv.h - bar_h) * (scroll / layout.max_scroll);
            cairo_rectangle(cr, bar_x, sv.y + 4.0 * ui, 3.0 * ui, sv.h - 8.0 * ui);
            set_color(cr, kRedLine, 0.5);
            cairo_fill(cr);
            cairo_rectangle(cr, bar_x, bar_y, 3.0 * ui, bar_h);
            set_color(cr, kRed, 0.85);
            cairo_fill(cr);
        }
    }

    // Footer: key hints + brand on the first row, live diagnostics + event log
    // on the second row.
    cairo_set_line_width(cr, 1.0);
    set_color(cr, kRedLine);
    cairo_move_to(cr, content_x + 12.0 * ui, layout.footer_y + 0.5);
    cairo_line_to(cr, layout.w - 12.0 * ui, layout.footer_y + 0.5);
    cairo_stroke(cr);
    draw_text_mid(cr, content_x + 14.0 * ui, layout.footer_y + 12.0 * ui,
                  "INSERT // menu   ESC // close   END // panic", 10.5 * ui, false,
                  kFooter);
    {
        const std::string brand = "x3d://cs2 menu  //  " +
                                  (frame.version.empty() ? std::string(cfg::kVersion)
                                                         : frame.version);
        set_mono(cr, 10.0 * ui, true);
        const double bw = text_width(cr, brand);
        draw_text_at(cr, layout.w - 14.0 * ui - bw, layout.footer_y + 15.5 * ui, brand);
        set_color(cr, kRedBright, 0.9);
    }
    const bool connected = frame.has_local && frame.pid > 0;
    unsigned up_s = static_cast<unsigned>(std::max(0.0, frame.uptime_s));
    std::string off_short = frame.offsets_time.empty() ? std::string("n/a") : frame.offsets_time;
    if (off_short.size() > 10) off_short.resize(10);
    char diag[256];
    std::snprintf(diag, sizeof(diag),
                  "off %s // api %s // up %02u:%02u // ent %d // %s%s",
                  off_short.c_str(),
                  frame.api_ok ? "ok" : (frame.offsets_cached ? "cached" : "down"),
                  (up_s / 60u) % 100u, up_s % 60u, frame.entities,
                  connected ? "connected" : "waiting",
                  cfg::stream_proof.load() ? " // SP" : "");
    const double footer_content_w = layout.w - content_x - 28.0 * ui;
    const double half_w = footer_content_w * 0.5 - 6.0 * ui;
    const std::string ev = "LOG // " + cfg::event_line();
    draw_text_clipped(cr, content_x + 14.0 * ui, layout.footer_y + 29.0 * ui, ev,
                      9.0 * ui, false, kFooter, half_w);
    set_mono(cr, 9.0 * ui, false);
    const double diag_w = std::min(text_width(cr, diag), half_w);
    draw_text_clipped(cr, layout.w - 14.0 * ui - diag_w, layout.footer_y + 29.0 * ui,
                      diag, 9.0 * ui, false,
                      frame.api_ok ? rgb(0, 190, 100) : kDim, diag_w + 4.0 * ui);
    (void)content_w;
    cairo_restore(cr); // rounded clip
    cairo_restore(cr); // translate
}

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
#if defined(_WIN32)
        localtime_s(&tmv, &now);
#else
        localtime_r(&now, &tmv);
#endif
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
    int hover_row = -1;
    int hover_tab = -1;
    int hover_gear_group = -1;
    std::array<double, cfg::kMaxMenuGroups> group_expand{};
    std::array<double, cfg::kMaxMenuGroups> group_gear_hover{};
    bool pointer_grabbed = false;
    bool keyboard_grabbed = false;
    double grab_retry_at = 0.0;
    bool hover_close = false;
    bool hover_panic = false;
    double panic_armed_until = 0.0;
    double reset_armed_until = 0.0;
    bool hover_gear = false;
    bool esp_settings_open = false;
    double settings_scroll = 0.0;
    bool dragging = false;
    double drag_dx = 0;
    double drag_dy = 0;
    int resize_zone = 0; // bitmask: 1 left, 2 right, 4 top, 8 bottom
    double resize_w0 = 0.0;
    double resize_h0 = 0.0;
    double resize_x0 = 0.0;
    double resize_y0 = 0.0;
    double drag_start_x = 0.0;
    double drag_start_y = 0.0;
    int slider_row = -1;
    int slider_tab = -1;
    int slider_item = -1;
    int slider_group = -1;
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
    bool prev_return = false;
    Window game_win = 0;
    bool embedded = false;
    XErrorHandler prev_error_handler = nullptr;
    std::vector<XRectangle> shape_rects;
};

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
        o.hover_row = -1;
        o.hover_tab = -1;
        o.hover_gear_group = -1;
        o.hover_close = false;
        o.dragging = false;
        o.resize_zone = 0;
        o.slider_row = -1;
        o.slider_item = -1;
        // Pointer/keyboard grab is released by update_menu_input_grab once
        // buttons/keys are up.
    }
    update_input_shape(o);
}

void recompute_layout(LinuxOverlay& o) {
    const double old_w = o.layout.w;
    const double old_h = o.layout.h;
    o.layout = compute_layout(o.ui, o.width, o.height, &o.search_query, o.group_expand.data());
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
            o.layout = compute_layout(o.ui, o.width, o.height, &o.search_query, o.group_expand.data());
        }
    }
    if (old_w > 0.0 && old_h > 0.0 && (old_w != o.layout.w || old_h != o.layout.h)) {
        o.menu_x = std::clamp(o.menu_x, 0.0, std::max(0.0, o.width - o.layout.w));
        o.menu_y = std::clamp(o.menu_y, 0.0, std::max(0.0, o.height - o.layout.h));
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
    if (tab < 0 || tab >= cfg::kTabCount) return;
    if (cfg::active_tab.load() == tab) return;
    cfg::active_tab.store(tab);
    o.settings_scroll = 0.0;
    o.hover_row = -1;
    o.hover_gear_group = -1;
    o.hover_tab = tab;
    o.search_query.clear();
    o.editing_search = false;
    recompute_layout(o);
    update_input_shape(o);
}

int hit_row(const LinuxOverlay& o, double local_x, double local_y) {
    const Rect& sv = o.layout.settings_view;
    if (!sv.contains(local_x, local_y)) return -1;
    const double content_y = local_y + o.settings_scroll;
    for (std::size_t i = 0; i < o.layout.rows.size(); ++i) {
        const Rect& r = o.layout.rows[i];
        if (i < o.layout.row_clip_top.size() &&
            (content_y < o.layout.row_clip_top[i] || content_y >= o.layout.row_clip_bottom[i])) {
            continue;
        }
        if (local_x >= r.x && local_x < r.x + r.w && content_y >= r.y &&
            content_y < r.y + r.h) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

Rect group_gear_rect(const MenuLayout& layout, const Rect& header_row) {
    const double size = 26.0 * layout.ui;
    return Rect{header_row.x + header_row.w - size - 8.0 * layout.ui,
                header_row.y + (header_row.h - size) * 0.5, size, size};
}

Rect group_toggle_rect(const MenuLayout& layout, const Rect& header_row) {
    const double w = 44.0 * layout.ui;
    return Rect{header_row.x + 7.0 * layout.ui, header_row.y,
                w, header_row.h};
}

int find_row_for(const MenuLayout& layout, int group, int item_index) {
    for (std::size_t i = 0; i < layout.rows.size(); ++i) {
        if (i < layout.row_header.size() && layout.row_header[i]) continue;
        if (layout.row_group[i] == group && layout.row_items[i] == item_index) {
            return static_cast<int>(i);
        }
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

void begin_text_edit(LinuxOverlay& o, int item_index) {
    if (o.editing_search) {
        o.editing_search = false;
    }
    o.editing_text = true;
    o.editing_row = item_index;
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
    update_menu_input_grab(o, seconds_now());
}

void slider_geometry(const MenuLayout& layout, std::size_t row, double& track_x,
                     double& track_w) {
    const Rect& rr = layout.rows[row];
    const double label_gap = std::min(rr.w * 0.52, 200.0 * layout.ui);
    track_x = rr.x + label_gap;
    track_w = std::max(14.0, rr.w - label_gap - 74.0 * layout.ui);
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

bool handle_action_row(LinuxOverlay& o, const std::string& label) {
    if (label.find("LEGIT") != std::string::npos) {
        cfg::apply_preset(0);
    } else if (label.find("RAGE") != std::string::npos) {
        cfg::apply_preset(1);
    } else if (label.find("HVH") != std::string::npos) {
        cfg::apply_preset(2);
    } else if (label.find("RESET") != std::string::npos) {
        const double now = seconds_now();
        if (now < o.reset_armed_until) {
            cfg::reset_setting_defaults();
            o.reset_armed_until = 0.0;
        } else {
            o.reset_armed_until = now + 2.5;
            cfg::push_event("reset armed - click again to confirm");
        }
    } else if (label.find("PANIC") != std::string::npos) {
        const double now = seconds_now();
        if (now < o.panic_armed_until) {
            cfg::panic.store(true);
            o.panic_armed_until = 0.0;
        } else {
            o.panic_armed_until = now + 2.5;
            cfg::push_event("panic armed - click again to confirm");
        }
    } else {
        return false;
    }
    return true;
}

void handle_event(LinuxOverlay& o, const XEvent& event) {
    switch (event.type) {
        case MotionNotify: {
            const double px = event.xmotion.x;
            const double py = event.xmotion.y;
            if (o.slider_group >= 0 && o.slider_item >= 0) {
                const int srow = find_row_for(o.layout, o.slider_group, o.slider_item);
                if (srow >= 0) {
                    double track_x = 0.0;
                    double track_w = 0.0;
                    slider_geometry(o.layout, static_cast<std::size_t>(srow), track_x,
                                    track_w);
                    std::vector<cfg::MenuItem> items = cfg::menu_items();
                    if (o.slider_item < static_cast<int>(items.size())) {
                        cfg::set_item_fraction(
                            items[static_cast<std::size_t>(o.slider_item)],
                            (px - o.menu_x - track_x) / track_w);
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
                o.layout = compute_layout(o.ui, o.width, o.height, &o.search_query, o.group_expand.data());
                o.menu_x = nx;
                o.menu_y = ny;
                o.menu_pos_user_set = true;
                o.hover_zone = zone;
                remember_menu_pos(o);
                update_input_shape(o);
            } else if (o.dragging) {
                const double new_x = px - o.drag_dx;
                const double new_y = py - o.drag_dy;
                o.menu_x = std::clamp(new_x, 0.0,
                                      std::max(0.0, o.width - o.layout.w));
                o.menu_y = std::clamp(new_y, 0.0,
                                      std::max(0.0, o.height - o.layout.h));
                o.menu_pos_user_set = true;
                remember_menu_pos(o);
                update_input_shape(o);
            } else {
                const double lx = px - o.menu_x;
                const double ly = py - o.menu_y;
                o.hover_zone = resize_zone_at(o, lx, ly);
                update_resize_cursor(o, o.hover_zone);
                o.hover_close = o.layout.close.contains(lx, ly);
                o.hover_panic = o.layout.panic.contains(lx, ly);
                o.hover_search = o.layout.search.contains(lx, ly) ? 1 : 0;
                o.hover_gear = false;
                o.hover_gear_group = -1;
                o.hover_tab = hit_tab(o, lx, ly);
                o.hover_row = (o.hover_tab >= 0 || o.hover_search) ? -1 : hit_row(o, lx, ly);
                if (o.hover_row >= 0 &&
                    o.hover_row < static_cast<int>(o.layout.row_header.size()) &&
                    o.layout.row_header[static_cast<std::size_t>(o.hover_row)]) {
                    Rect hrow = o.layout.rows[static_cast<std::size_t>(o.hover_row)];
                    hrow.y -= o.settings_scroll;
                    if (group_gear_rect(o.layout, hrow).contains(lx, ly)) {
                        o.hover_gear_group =
                            o.layout.row_group[static_cast<std::size_t>(o.hover_row)];
                        o.hover_gear = true;
                    }
                }
            }
            break;
        }
        case LeaveNotify:
            if (!o.dragging && o.resize_zone == 0 && o.slider_row < 0) {
                o.hover_close = false;
                o.hover_panic = false;
                o.hover_search = 0;
                o.hover_gear = false;
                o.hover_gear_group = -1;
                o.hover_tab = -1;
                o.hover_row = -1;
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
        case ButtonPress:
            if (event.xbutton.button == Button4 || event.xbutton.button == Button5) {
                {
                    const double step = o.layout.row_h * 2.0;
                    o.settings_scroll = std::clamp(
                        o.settings_scroll + (event.xbutton.button == Button4 ? -step : step),
                        0.0, o.layout.max_scroll);
                }
                break;
            }
            if (event.xbutton.button != Button1) break;
            {
                if (o.editing_text) finish_text_edit(o);
                if (o.editing_search) end_search_edit(o);
                o.panic_armed_until = o.panic_armed_until > 0.0 &&
                                              seconds_now() < o.panic_armed_until
                                          ? o.panic_armed_until
                                          : 0.0;
                const double lx = event.xbutton.x - o.menu_x;
                const double ly = event.xbutton.y - o.menu_y;
                const int zone = resize_zone_at(o, lx, ly);
                if (zone != 0) {
                    o.resize_zone = zone;
                    o.resize_w0 = o.layout.w;
                    o.resize_h0 = o.layout.h;
                    o.resize_x0 = o.menu_x;
                    o.resize_y0 = o.menu_y;
                    o.drag_start_x = event.xbutton.x;
                    o.drag_start_y = event.xbutton.y;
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
                const int row = hit_row(o, lx, ly);
                if (row >= 0) {
                    const auto items = cfg::menu_items();
                    const int item_index = o.layout.row_items[static_cast<std::size_t>(row)];
                    if (item_index < 0 || item_index >= static_cast<int>(items.size())) break;
                    const cfg::MenuItem& item = items[static_cast<std::size_t>(item_index)];
                    const bool is_header =
                        row < static_cast<int>(o.layout.row_header.size()) &&
                        o.layout.row_header[static_cast<std::size_t>(row)] != 0;
                    if (is_header) {
                        const int gid = o.layout.row_group[static_cast<std::size_t>(row)];
                        Rect hrow = o.layout.rows[static_cast<std::size_t>(row)];
                        hrow.y -= o.settings_scroll;
                        const bool toggle_click =
                            group_toggle_rect(o.layout, hrow).contains(lx, ly);
                        if (toggle_click && item.group_toggle != nullptr) {
                            item.group_toggle->store(!item.group_toggle->load());
                        } else {
                            const bool opening = !cfg::group_open[gid].load();
                            if (opening && cfg::section_collapse.load()) {
                                for (const cfg::TabGroupRef& tref :
                                     cfg::tab_groups(o.layout.tab)) {
                                    if (tref.header_index < 0 ||
                                        tref.header_index >= static_cast<int>(items.size())) {
                                        continue;
                                    }
                                    const int ogid = items[static_cast<std::size_t>(
                                                              tref.header_index)]
                                                         .group_index;
                                    if (ogid >= 0 && ogid != gid) {
                                        cfg::group_open[ogid].store(false);
                                    }
                                }
                            }
                            cfg::group_open[gid].store(opening);
                        }
                        break;
                    }
                    if (row < static_cast<int>(o.anim.row_flash.size())) {
                        o.anim.row_flash[static_cast<std::size_t>(row)] = 1.0;
                    }
                    if (item.kind == cfg::ItemKind::Action) {
                        handle_action_row(o, item.label ? item.label : "");
                        break;
                    }
                    if (item.kind == cfg::ItemKind::Text) {
                        begin_text_edit(o, item_index);
                        break;
                    }
                    if (cfg::row_is_slider(item)) {
                        double track_x = 0.0;
                        double track_w = 0.0;
                        slider_geometry(o.layout, static_cast<std::size_t>(row), track_x,
                                        track_w);
                        cfg::set_item_fraction(item, (lx - track_x) / track_w);
                        o.slider_row = row;
                        o.slider_tab = o.layout.tab;
                        o.slider_item = item_index;
                        o.slider_group = o.layout.row_group[static_cast<std::size_t>(row)];
                    } else {
                        cfg::activate_item(item);
                    }
                    break;
                }
                // Anywhere else on the panel starts a drag.
                o.dragging = true;
                o.drag_dx = event.xbutton.x - o.menu_x;
                o.drag_dy = event.xbutton.y - o.menu_y;
            }
            break;
        case ButtonRelease:
            if (event.xbutton.button == Button1 &&
                (o.dragging || o.resize_zone != 0 || o.slider_row >= 0)) {
                o.dragging = false;
                o.resize_zone = 0;
                o.slider_row = -1;
                o.slider_item = -1;
                o.slider_group = -1;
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
        const double now = seconds_now();
        draw_menu(o.cr, o.menu_x, o.menu_y, o.layout, frame, o.hover_row, o.hover_tab,
                  o.hover_gear, o.hover_close, o.hover_panic,
                  now < o.panic_armed_until, now < o.reset_armed_until,
                  o.esp_settings_open, o.hover_search, o.editing_search, o.search_query,
                  o.settings_scroll, o.anim, o.hover_gear_group, o.group_gear_hover);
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
    if (!editing && o.menu_open) {
        if (up && !o.prev_up) {
            const int next = (cfg::current_tab() + cfg::kTabCount - 1) % cfg::kTabCount;
            select_tab(o, next);
        }
        if (dn && !o.prev_down) {
            const int next = (cfg::current_tab() + 1) % cfg::kTabCount;
            select_tab(o, next);
        }
        if (ret && !o.prev_return && o.hover_row >= 0 &&
            o.hover_row < static_cast<int>(o.layout.row_items.size())) {
            const int row = o.hover_row;
            const int item_index = o.layout.row_items[static_cast<std::size_t>(row)];
            std::vector<cfg::MenuItem> items = cfg::menu_items();
            if (item_index >= 0 && item_index < static_cast<int>(items.size())) {
                const cfg::MenuItem& item = items[static_cast<std::size_t>(item_index)];
                const bool is_header =
                    row < static_cast<int>(o.layout.row_header.size()) &&
                    o.layout.row_header[static_cast<std::size_t>(row)] != 0;
                if (is_header) {
                    const int gid = o.layout.row_group[static_cast<std::size_t>(row)];
                    const bool opening = !cfg::group_open[gid].load();
                    if (opening && cfg::section_collapse.load()) {
                        for (const cfg::TabGroupRef& tref : cfg::tab_groups(o.layout.tab)) {
                            if (tref.header_index < 0 ||
                                tref.header_index >= static_cast<int>(items.size())) {
                                continue;
                            }
                            const int ogid =
                                items[static_cast<std::size_t>(tref.header_index)].group_index;
                            if (ogid >= 0 && ogid != gid) cfg::group_open[ogid].store(false);
                        }
                    }
                    cfg::group_open[gid].store(opening);
                } else if (item.kind == cfg::ItemKind::Action) {
                    handle_action_row(o, item.label ? item.label : "");
                } else if (item.kind == cfg::ItemKind::Text) {
                    begin_text_edit(o, item_index);
                } else if (cfg::row_is_slider(item)) {
                    const double frac = cfg::item_slider_fraction(item);
                    const double step = (item.kind == cfg::ItemKind::Range && item.choice &&
                                         item.max_value > item.min_value)
                                            ? static_cast<double>(std::max(1, item.step)) /
                                                  static_cast<double>(item.max_value - item.min_value)
                                            : (item.option_count > 1
                                                   ? 1.0 / static_cast<double>(item.option_count - 1)
                                                   : 0.0);
                    cfg::set_item_fraction(item, frac + step);
                } else {
                    cfg::activate_item(item);
                }
            }
        }
    }
    o.prev_up = up;
    o.prev_down = dn;
    o.prev_return = ret;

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
    bool layout_changed = false;
    const int groups = std::min(cfg::menu_group_count(), cfg::kMaxMenuGroups);
    const double gspeed = cfg::animation_speed();
    const double expand_step = dt * gspeed / 0.20;
    const double gear_step = dt * gspeed / 0.12;
    for (int g = 0; g < groups; ++g) {
        double& ex = o.group_expand[static_cast<std::size_t>(g)];
        const double target = cfg::group_open[g].load() ? 1.0 : 0.0;
        const double old = ex;
        if (ex < target) ex = std::min(target, ex + expand_step);
        if (ex > target) ex = std::max(target, ex - expand_step);
        if (std::fabs(ex - old) > 1e-7) layout_changed = true;
        double& gh = o.group_gear_hover[static_cast<std::size_t>(g)];
        const double gtarget = (o.hover_gear_group == g) ? 1.0 : 0.0;
        if (gh < gtarget) gh = std::min(gtarget, gh + gear_step);
        if (gh > gtarget) gh = std::max(gtarget, gh - gear_step);
    }

    constexpr std::size_t kSlots = 160;
    if (o.anim.row_glow.size() != kSlots) {
        o.anim.row_glow.assign(kSlots, 0.0);
        o.anim.row_flash.assign(kSlots, 0.0);
    }
    if (static_cast<int>(o.anim.tab_glow.size()) != cfg::kTabCount) {
        o.anim.tab_glow.assign(cfg::kTabCount, 0.0);
    }

    const double speed = cfg::animation_speed();
    const double hover_step = std::min(1.0, dt * speed / 0.14);
    for (std::size_t i = 0; i < kSlots; ++i) {
        const double target = static_cast<int>(i) == o.hover_row ? 1.0 : 0.0;
        double& glow = o.anim.row_glow[i];
        glow += (target - glow) * hover_step;
        double& flash = o.anim.row_flash[i];
        flash = std::max(0.0, flash - dt * speed / 0.28);
    }
    for (int i = 0; i < cfg::kTabCount; ++i) {
        const double target = i == o.hover_tab ? 1.0 : 0.0;
        double& glow = o.anim.tab_glow[static_cast<std::size_t>(i)];
        glow += (target - glow) * hover_step;
    }
    return layout_changed;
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
    for (int g = 0; g < std::min(cfg::menu_group_count(), cfg::kMaxMenuGroups); ++g) {
        o.group_expand[static_cast<std::size_t>(g)] = cfg::group_open[g].load() ? 1.0 : 0.0;
    }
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
