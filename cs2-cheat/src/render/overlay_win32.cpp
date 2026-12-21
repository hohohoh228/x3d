#include "render/overlay.h"

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "config.h"

namespace render {

namespace {

// ---------------------------------------------------------------------------
// Palette (matches the x3d desktop menu: strict red / black terminal style)
// ---------------------------------------------------------------------------
struct Rgb {
    unsigned char r, g, b;
};
Rgb kRed{255, 26, 26};
Rgb kRedBright{255, 64, 64};
constexpr Rgb kRedDark{140, 26, 26};
constexpr Rgb kRedLine{58, 10, 10};
constexpr Rgb kWhite{232, 222, 222};
constexpr Rgb kDim{176, 74, 74};
constexpr Rgb kBlack{10, 10, 10};
constexpr Rgb kBlackSoft{12, 4, 4};
constexpr Rgb kFooter{160, 66, 66};
constexpr int kMenuW = 800;

std::wstring widen(const std::string& text) {
    if (text.empty()) return std::wstring();
    const int len = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                        nullptr, 0);
    if (len <= 0) return std::wstring();
    std::wstring out(static_cast<std::size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &out[0], len);
    return out;
}

int scaled(int px) {
    static int dpi = 0;
    if (dpi == 0) {
        HDC dc = GetDC(nullptr);
        dpi = dc ? GetDeviceCaps(dc, LOGPIXELSY) : 96;
        if (dc) ReleaseDC(nullptr, dc);
        if (dpi <= 0) dpi = 96;
    }
    return MulDiv(px, dpi, 96);
}

// DPI scale combined with the user-selected menu scale from the HUD tab.
int mscaled(int px) {
    return MulDiv(scaled(px), cfg::menu_scale_percent(), 100);
}

// Accent color from the CUSTOM tab (#FF1A1A by default).
void refresh_accent() {
    const cfg::PaletteColor c = cfg::accent_color();
    kRed = Rgb{static_cast<unsigned char>(c.r), static_cast<unsigned char>(c.g),
               static_cast<unsigned char>(c.b)};
    kRedBright = Rgb{static_cast<unsigned char>(std::min(255, c.r + 38)),
                     static_cast<unsigned char>(std::min(255, c.g + 38)),
                     static_cast<unsigned char>(std::min(255, c.b + 38))};
}

// GDI has no alpha, so the neon halo is approximated with dark red frames.
void frame_glow(HDC dc, const RECT& rc, int strength) {
    const double gf = cfg::glow_factor() * (0.85 + 0.15 * std::sin(GetTickCount64() * 0.0022));
    if (strength <= 0 || gf <= 0.01) return;
    for (int i = 3; i >= 1; --i) {
        const int level = static_cast<int>((24 + i * 7) * gf);
        RECT glow{rc.left - i, rc.top - i, rc.right + i, rc.bottom + i};
        HBRUSH brush = CreateSolidBrush(RGB(std::min(255, level), 3, 3));
        FrameRect(dc, &glow, brush);
        DeleteObject(brush);
    }
}

// ---------------------------------------------------------------------------
// Shared state between the cheat loop, the overlay window and the menu window
// ---------------------------------------------------------------------------
struct Shared {
    std::mutex mutex;
    OverlayFrame frame;
    bool frame_dirty = false;

    HWND overlay_wnd = nullptr;
    HWND menu_wnd = nullptr;
    HWND game_wnd = nullptr;
    bool menu_open = true; // auto-opens right after injection
    bool cursor_visible = false;
    bool minimized_hidden = false;
    RECT client_rect{0, 0, 0, 0}; // game client area in screen coordinates
    POINT menu_rel{0, 0};         // menu offset inside the game client area
    bool embedded_child = false;  // overlay/menu are WS_CHILD of the game window
    bool menu_rgn_valid = false;
    bool menu_shadow_rgn = false;
    int menu_rgn_radius = -1;
    int menu_rgn_w = -1;
    int menu_rgn_h = -1;
    bool hover_close = false;
    bool hover_panic = false;
    bool hover_search = false;
    bool editing_search = false;
    std::wstring search_query;
    std::uint64_t panic_armed_until = 0;
    std::uint64_t reset_armed_until = 0;
    bool hover_gear = false;
    int hover_gear_group = -1;
    std::array<double, cfg::kMaxMenuGroups> group_expand{};
    std::array<double, cfg::kMaxMenuGroups> group_gear_hover{};
    bool esp_settings_open = false;
    double settings_scroll = 0.0;
    int hover_row = -1;
    int hover_tab = -1;
    bool dragging = false;
    bool resizing = false;
    int resize_zone = 0; // bitmask: 1 left, 2 right, 4 top, 8 bottom
    int resize_w0 = 0;
    int resize_h0 = 0;
    int resize_x0 = 0;
    int resize_y0 = 0;
    int slider_row = -1;
    int slider_tab = -1;
    int slider_item = -1;
    int slider_group = -1;
    int hover_zone = 0;
    POINT drag_start{0, 0};
    bool editing_text = false;
    std::wstring edit_text;
    int editing_row = -1;
    int editing_tab = -1;
    bool blur_applied = false;
    bool input_ready = false;
    POINT drag_offset{0, 0};
    std::uint64_t started_tick = 0;
    // Windows input blocking while the menu is open (game thread message hook
    // for the in-process DLL build, low-level hooks for the helper fallback).
    HHOOK input_hook = nullptr;
    HHOOK mouse_ll_hook = nullptr;
    HHOOK keyboard_ll_hook = nullptr;
    bool hooks_installed = false;
    std::atomic<bool> input_blocked{false};
    bool editing_focus_menu = false;

    std::atomic<bool> running{false};
    HANDLE ready = nullptr;
    std::thread* worker = nullptr;
};

Shared g;
std::atomic<int> g_screen_w{0};
std::atomic<int> g_screen_h{0};

// GDI resources owned by the overlay thread.
HDC g_scratch_dc = nullptr;
uint32_t* g_scratch_bits = nullptr;
int g_scratch_w = 2048;
int g_scratch_h = 160;
HFONT g_font_tiny = nullptr;
HFONT g_font_small = nullptr;
HFONT g_font_body = nullptr;
HFONT g_font_bold = nullptr;
HFONT g_font_header = nullptr;
HFONT g_font_brand = nullptr;
HFONT g_font_brand_small = nullptr;

HFONT make_font(int px, bool bold, bool italic, const wchar_t* face) {
    return CreateFontW(-px, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, italic ? TRUE : FALSE, FALSE,
                       FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, face);
}

int g_font_px_applied = 0;

void create_fonts() {
    const int px = cfg::font_size.load();
    if (px == g_font_px_applied && g_font_tiny) return;
    g_font_px_applied = px;
    const double f = cfg::font_factor();
    auto scaled_font = [f](int base) { return std::max(8, static_cast<int>(std::lround(base * f))); };
    HFONT* fonts[] = {&g_font_tiny, &g_font_small, &g_font_body, &g_font_bold,
                      &g_font_header, &g_font_brand, &g_font_brand_small};
    for (HFONT* font : fonts) {
        if (*font) {
            DeleteObject(*font);
            *font = nullptr;
        }
    }
    // Explicit hierarchy: title 16px, sections 12px, parameters 13px.
    g_font_tiny = make_font(scaled(scaled_font(11)), false, false, L"Consolas");
    g_font_small = make_font(scaled(scaled_font(13)), false, false, L"Consolas");
    g_font_body = make_font(scaled(scaled_font(16)), false, false, L"Consolas");
    g_font_bold = make_font(scaled(scaled_font(15)), true, false, L"Consolas");
    g_font_header = make_font(scaled(scaled_font(12)), true, false, L"Consolas");
    g_font_brand = make_font(scaled(scaled_font(42)), true, true, L"Consolas");
    g_font_brand_small = make_font(scaled(scaled_font(13)), true, true, L"Consolas");
}

void init_gdi() {
    HDC screen = GetDC(nullptr);
    g_scratch_dc = CreateCompatibleDC(screen);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = g_scratch_w;
    bmi.bmiHeader.biHeight = -g_scratch_h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp) SelectObject(g_scratch_dc, bmp);
    g_scratch_bits = static_cast<uint32_t*>(bits);
    if (screen) ReleaseDC(nullptr, screen);

    create_fonts();
}

void release_gdi() {
    HFONT fonts[] = {g_font_tiny, g_font_small, g_font_body, g_font_bold,
                     g_font_header, g_font_brand, g_font_brand_small};
    for (HFONT f : fonts) {
        if (f) DeleteObject(f);
    }
    if (g_scratch_dc) DeleteDC(g_scratch_dc);
}

// ---------------------------------------------------------------------------
// Software alpha canvas for the layered ESP/watermark overlay
// ---------------------------------------------------------------------------
class Canvas {
public:
    Canvas(int w, int h) : w_(w), h_(h), px_(static_cast<std::size_t>(w) * h, 0) {}

    int width() const { return w_; }
    int height() const { return h_; }
    const uint32_t* data() const { return px_.data(); }

    void resize(int w, int h) {
        w_ = w;
        h_ = h;
        px_.assign(static_cast<std::size_t>(w) * h, 0);
    }

    void clear() { std::fill(px_.begin(), px_.end(), 0); }

    void blend(int x, int y, Rgb c, unsigned alpha) {
        if (x < 0 || y < 0 || x >= w_ || y >= h_ || alpha == 0) return;
        uint32_t& dst = px_[static_cast<std::size_t>(y) * w_ + x];
        const uint32_t sa = alpha;
        const uint32_t sr = (static_cast<uint32_t>(c.r) * sa) / 255;
        const uint32_t sg = (static_cast<uint32_t>(c.g) * sa) / 255;
        const uint32_t sb = (static_cast<uint32_t>(c.b) * sa) / 255;
        const uint32_t dr = dst & 0xFF;
        const uint32_t dg = (dst >> 8) & 0xFF;
        const uint32_t db = (dst >> 16) & 0xFF;
        const uint32_t da = (dst >> 24) & 0xFF;
        const uint32_t inv = 255 - sa;
        const uint32_t nr = std::min<uint32_t>(255, sr + dr * inv / 255);
        const uint32_t ng = std::min<uint32_t>(255, sg + dg * inv / 255);
        const uint32_t nb = std::min<uint32_t>(255, sb + db * inv / 255);
        const uint32_t na = std::min<uint32_t>(255, sa + da * inv / 255);
        dst = nr | (ng << 8) | (nb << 16) | (na << 24);
    }

    void fill_rect(int x, int y, int w, int h, Rgb c, unsigned alpha = 255) {
        for (int yy = y; yy < y + h; ++yy) {
            for (int xx = x; xx < x + w; ++xx) blend(xx, yy, c, alpha);
        }
    }

    void stroke_rect(int x, int y, int w, int h, Rgb c, int thickness = 1,
                     unsigned alpha = 255) {
        fill_rect(x, y, w, thickness, c, alpha);
        fill_rect(x, y + h - thickness, w, thickness, c, alpha);
        fill_rect(x, y, thickness, h, c, alpha);
        fill_rect(x + w - thickness, y, thickness, h, c, alpha);
    }

    void line(int x0, int y0, int x1, int y1, Rgb c, unsigned alpha = 255) {
        int dx = std::abs(x1 - x0);
        int sx = x0 < x1 ? 1 : -1;
        int dy = -std::abs(y1 - y0);
        int sy = y0 < y1 ? 1 : -1;
        int err = dx + dy;
        while (true) {
            blend(x0, y0, c, alpha);
            if (x0 == x1 && y0 == y1) break;
            const int e2 = 2 * err;
            if (e2 >= dy) {
                err += dy;
                x0 += sx;
            }
            if (e2 <= dx) {
                err += dx;
                y0 += sy;
            }
        }
    }

    void triangle_filled(int x0, int y0, int x1, int y1, int x2, int y2, Rgb c,
                         unsigned alpha = 255) {
        const int min_x = std::min({x0, x1, x2});
        const int max_x = std::max({x0, x1, x2});
        const int min_y = std::min({y0, y1, y2});
        const int max_y = std::max({y0, y1, y2});
        auto edge = [](int ax, int ay, int bx, int by, int px, int py) {
            return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
        };
        for (int y = min_y; y <= max_y; ++y) {
            for (int x = min_x; x <= max_x; ++x) {
                const int e0 = edge(x0, y0, x1, y1, x, y);
                const int e1 = edge(x1, y1, x2, y2, x, y);
                const int e2 = edge(x2, y2, x0, y0, x, y);
                const bool neg = e0 < 0 || e1 < 0 || e2 < 0;
                const bool pos = e0 > 0 || e1 > 0 || e2 > 0;
                if (neg && pos) continue;
                blend(x, y, c, alpha);
            }
        }
    }

    void text(int x, int y, const std::wstring& text, HFONT font, Rgb c,
              unsigned alpha = 255) {
        if (text.empty() || !g_scratch_dc || !g_scratch_bits) return;
        HFONT old = static_cast<HFONT>(SelectObject(g_scratch_dc, font));
        SIZE size{};
        GetTextExtentPoint32W(g_scratch_dc, text.c_str(), static_cast<int>(text.size()), &size);
        const int tw = std::min<int>(size.cx + 4, g_scratch_w);
        const int th = std::min<int>(size.cy + 4, g_scratch_h);
        if (tw <= 0 || th <= 0) {
            SelectObject(g_scratch_dc, old);
            return;
        }
        std::memset(g_scratch_bits, 0, static_cast<std::size_t>(g_scratch_w) * g_scratch_h * 4);
        SetBkMode(g_scratch_dc, OPAQUE);
        SetBkColor(g_scratch_dc, RGB(0, 0, 0));
        SetTextColor(g_scratch_dc, RGB(255, 255, 255));
        SetTextAlign(g_scratch_dc, TA_TOP | TA_LEFT);
        TextOutW(g_scratch_dc, 0, 0, text.c_str(), static_cast<int>(text.size()));
        SelectObject(g_scratch_dc, old);
        GdiFlush();

        for (int yy = 0; yy < th; ++yy) {
            const uint32_t* row = g_scratch_bits + static_cast<std::size_t>(yy) * g_scratch_w;
            for (int xx = 0; xx < tw; ++xx) {
                const uint32_t p = row[xx];
                const unsigned r = p & 0xFF;
                const unsigned g = (p >> 8) & 0xFF;
                const unsigned b = (p >> 16) & 0xFF;
                const unsigned cov = std::max({r, g, b});
                if (cov == 0) continue;
                blend(x + xx, y + yy, c, cov * alpha / 255);
            }
        }
    }

    // Convenience: text with a 1px black shadow for readability in-game.
    void text_shadow(int x, int y, const std::wstring& t, HFONT font, Rgb c,
                     unsigned alpha = 255) {
        text(x + 1, y + 1, t, font, Rgb{0, 0, 0}, 210);
        text(x, y, t, font, c, alpha);
    }

    int measure_text(const std::wstring& t, HFONT font) {
        if (t.empty() || !g_scratch_dc) return 0;
        HFONT old = static_cast<HFONT>(SelectObject(g_scratch_dc, font));
        SIZE size{};
        GetTextExtentPoint32W(g_scratch_dc, t.c_str(), static_cast<int>(t.size()), &size);
        SelectObject(g_scratch_dc, old);
        return size.cx;
    }

private:
    int w_;
    int h_;
    std::vector<uint32_t> px_;
};

// ---------------------------------------------------------------------------
// Menu layout
// ---------------------------------------------------------------------------
struct MenuLayout {
    RECT close_rect{};
    RECT title_rect{};
    RECT panic_rect{};
    RECT rail{};
    RECT esp_tile{};
    RECT gear{};
    RECT search{};
    RECT settings_view{};
    RECT preview{};
    RECT footer{};
    std::vector<RECT> tabs;
    std::vector<RECT> rows;
    std::vector<int> row_items;
    std::vector<int> row_group;
    std::vector<unsigned char> row_header;
    std::vector<unsigned char> row_dimmed;
    std::vector<int> row_clip_top;
    std::vector<int> row_clip_bottom;
    std::vector<RECT> group_blocks;
    std::vector<double> group_ease;
    int section_y = 0;
    int rows_start = 0;
    int row_h = 0;
    int group_h = 0;
    int group_pad = 0;
    int group_gap = 0;
    int content_bottom = 0;
    int width = 0;
    int height = 0;
    int footer_y = 0;
    int min_w = 0;
    int min_h = 0;
    double max_scroll = 0.0;
    bool collapsed = false;
};

double ease_out_cubic(double t) {
    t = std::clamp(t, 0.0, 1.0);
    const double inv = 1.0 - t;
    return 1.0 - inv * inv * inv;
}

int row_height() { return mscaled(27); }

std::string narrow_ascii(const std::wstring& text) {
    std::string out;
    out.reserve(text.size());
    for (wchar_t ch : text) {
        if (ch >= 32 && ch < 127) out.push_back(static_cast<char>(ch));
    }
    return out;
}

std::string lower_ascii(std::string text) {
    for (char& ch : text) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return text;
}

bool item_matches_search(const cfg::MenuItem& item, const std::string& needle) {
    if (needle.empty()) return true;
    if (item.label && lower_ascii(item.label).find(needle) != std::string::npos) return true;
    const std::string option = lower_ascii(cfg::item_option_text(item));
    return !option.empty() && option.find(needle) != std::string::npos;
}

MenuLayout compute_layout() {
    MenuLayout layout;
    const int header_h = mscaled(40);
    const int rail_w = mscaled(156);
    const int preview_w = 0;
    const int footer_h = mscaled(44);
    const int min_w = std::max(scaled(600), rail_w + mscaled(340));
    const int min_h = std::max(scaled(400), mscaled(470));
    layout.min_w = min_w;
    layout.min_h = min_h;
    int w = cfg::menu_w.load() > 0 ? cfg::menu_w.load() : mscaled(920);
    int h = cfg::menu_h.load() > 0 ? cfg::menu_h.load() : mscaled(580);
    w = std::max(w, min_w);
    h = std::max(h, min_h);
    const int client_w = g.client_rect.right - g.client_rect.left;
    const int client_h = g.client_rect.bottom - g.client_rect.top;
    if (client_w > 0) w = std::min(w, std::max(min_w, client_w));
    if (client_h > 0) h = std::min(h, std::max(min_h, client_h));
    layout.width = w;
    layout.height = h;
    layout.title_rect = RECT{0, 0, w, header_h};
    layout.close_rect = RECT{w - mscaled(34), 0, w, header_h};
    layout.panic_rect = RECT{w - mscaled(34) - mscaled(86), mscaled(5),
                             w - mscaled(34) - mscaled(8), header_h - mscaled(5)};
    layout.rail = RECT{0, header_h, rail_w, h};
    layout.esp_tile = RECT{0, 0, 0, 0};
    layout.gear = RECT{0, 0, 0, 0};
    layout.preview = RECT{0, 0, 0, 0};
    const int tab_x = mscaled(10), tab_w = rail_w - mscaled(20), tab_h = mscaled(34),
              tab_gap = mscaled(5);
    int tab_y = header_h + mscaled(30);
    for (int i = 0; i < cfg::kTabCount; ++i) {
        layout.tabs.push_back(RECT{tab_x, tab_y, tab_x + tab_w, tab_y + tab_h});
        tab_y += tab_h + tab_gap;
    }
    const int settings_w = w - rail_w - mscaled(20);
    const int search_y = header_h + mscaled(8);
    const int search_h = mscaled(26);
    const int sx = rail_w + mscaled(8);
    layout.search = RECT{sx, search_y, sx + settings_w, search_y + search_h};
    const int view_y = search_y + search_h + mscaled(6);
    layout.footer_y = h - footer_h;
    layout.settings_view = RECT{sx, view_y, sx + settings_w,
                                std::max(view_y + mscaled(40), layout.footer_y - mscaled(6))};
    layout.footer = RECT{rail_w + mscaled(8), layout.footer_y, w - mscaled(10), h};

    layout.row_h = std::max(mscaled(22), mscaled(26));
    layout.group_h = std::max(mscaled(30), mscaled(32));
    layout.group_pad = mscaled(4);
    layout.group_gap = mscaled(6);
    layout.rows_start = layout.settings_view.top;
    layout.group_ease.assign(cfg::kMaxMenuGroups, 0.0);
    layout.collapsed = false;

    const std::string needle = lower_ascii(narrow_ascii(g.search_query));
    const std::vector<cfg::MenuItem> all_items = cfg::menu_items();
    const std::vector<cfg::TabGroupRef> groups = cfg::tab_groups(cfg::current_tab());
    const RECT& sv = layout.settings_view;

    int y = layout.rows_start;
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
                header.label != nullptr && lower_ascii(header.label).find(needle) != std::string::npos;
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
        const double ease = forced_open ? 1.0 : ease_out_cubic(g.group_expand[gid]);
        layout.group_ease[static_cast<std::size_t>(gid)] = ease;
        const int full_content_h =
            layout.group_pad * 2 + static_cast<int>(visible.size()) * layout.row_h;
        const int anim_h = static_cast<int>(std::lround(full_content_h * ease));

        const RECT header_rect{sv.left + mscaled(4), y, sv.right - mscaled(14), y + layout.group_h};
        layout.rows.push_back(header_rect);
        layout.row_items.push_back(gref.header_index);
        layout.row_group.push_back(gid);
        layout.row_header.push_back(1);
        layout.row_dimmed.push_back(0);
        layout.row_clip_top.push_back(header_rect.top);
        layout.row_clip_bottom.push_back(header_rect.bottom);

        const int content_y = header_rect.bottom;
        if (anim_h > 0) {
            layout.group_blocks.push_back(
                RECT{sv.left + mscaled(4), content_y, sv.right - mscaled(14), content_y + anim_h});
            int ry = content_y + layout.group_pad;
            const bool dim = header.group_toggle != nullptr && !header.group_toggle->load();
            for (const int idx : visible) {
                layout.rows.push_back(
                    RECT{sv.left + mscaled(9), ry, sv.right - mscaled(19), ry + layout.row_h});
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
    layout.max_scroll = std::max(0.0, static_cast<double>(y - layout.settings_view.bottom) +
                                          mscaled(8));
    return layout;
}

RECT close_rect() {
    const int w = scaled(kMenuW);
    return RECT{w - scaled(34), 0, w, scaled(40)};
}

int hit_menu_row(const MenuLayout& layout, POINT pt) {
    if (!PtInRect(&layout.settings_view, pt)) return -1;
    POINT content{pt.x, pt.y + static_cast<int>(std::lround(g.settings_scroll))};
    for (std::size_t i = 0; i < layout.rows.size(); ++i) {
        if (i < layout.row_clip_top.size() &&
            (content.y < layout.row_clip_top[i] || content.y >= layout.row_clip_bottom[i])) {
            continue;
        }
        if (PtInRect(&layout.rows[i], content)) return static_cast<int>(i);
    }
    return -1;
}

RECT group_gear_rect(const MenuLayout& layout, const RECT& header_row) {
    const int size = mscaled(26);
    const int top = (header_row.top + header_row.bottom - size) / 2;
    return RECT{header_row.right - size - mscaled(8), top,
                header_row.right - mscaled(8), top + size};
}

RECT group_toggle_rect(const MenuLayout& layout, const RECT& header_row) {
    (void)layout;
    return RECT{header_row.left + mscaled(7), header_row.top,
                header_row.left + mscaled(51), header_row.bottom};
}

int find_menu_row_for(const MenuLayout& layout, int group, int item_index) {
    for (std::size_t i = 0; i < layout.rows.size(); ++i) {
        if (i < layout.row_header.size() && layout.row_header[i]) continue;
        if (layout.row_group[i] == group && layout.row_items[i] == item_index) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int hit_menu_tab_rects(const MenuLayout& layout, POINT pt) {
    for (std::size_t i = 0; i < layout.tabs.size(); ++i) {
        if (PtInRect(&layout.tabs[i], pt)) return static_cast<int>(i);
    }
    return -1;
}

// ---------------------------------------------------------------------------
// Menu window drawing (GDI, double buffered)
// ---------------------------------------------------------------------------
void fill_solid(HDC dc, int x, int y, int w, int h, Rgb c) {
    if (w <= 0 || h <= 0) return;
    RECT rc{x, y, x + w, y + h};
    HBRUSH b = CreateSolidBrush(RGB(c.r, c.g, c.b));
    FillRect(dc, &rc, b);
    DeleteObject(b);
}

void fill_solid(HDC dc, int x, int y, int w, int h, COLORREF c) {
    if (w <= 0 || h <= 0) return;
    RECT rc{x, y, x + w, y + h};
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, &rc, b);
    DeleteObject(b);
}

Rgb esp_palette_gdi(int index) {
    switch (((index % 6) + 6) % 6) {
        case 1: return Rgb{255, 107, 107};
        case 2: return Rgb{255, 176, 0};
        case 3: return Rgb{232, 232, 232};
        case 4: return Rgb{77, 195, 255};
        case 5: return Rgb{255, 209, 102};
        default: return Rgb{255, 26, 26};
    }
}

int pct_int(int v) { return std::clamp(v, 0, 100); }

void draw_preview_gdi(HDC dc, const MenuLayout& layout) {
    const RECT pr = layout.preview;
    fill_solid(dc, pr.left, pr.top, pr.right - pr.left, pr.bottom - pr.top, RGB(8, 4, 4));
    HBRUSH prb = CreateSolidBrush(RGB(kRedLine.r, kRedLine.g, kRedLine.b));
    FrameRect(dc, &pr, prb);
    DeleteObject(prb);
    SetBkMode(dc, TRANSPARENT);
    SelectObject(dc, g_font_header);
    SetTextColor(dc, RGB(kRedBright.r, kRedBright.g, kRedBright.b));
    RECT hdr{pr.left + mscaled(10), pr.top, pr.right - mscaled(8), pr.top + mscaled(28)};
    DrawTextW(dc, L"// PREVIEW // TERRORIST", -1, &hdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    const int bx0 = pr.left + mscaled(10), by0 = pr.top + mscaled(34);
    const int bw = pr.right - pr.left - mscaled(20), bh = pr.bottom - by0 - mscaled(8);
    // grid
    for (int gx = bx0; gx < bx0 + bw; gx += mscaled(18))
        fill_solid(dc, gx, by0, 1, bh, RGB(28, 8, 8));
    for (int gy = by0; gy < by0 + bh; gy += mscaled(18))
        fill_solid(dc, bx0, gy, bw, 1, RGB(28, 8, 8));
    const int scale = std::max(1, mscaled(1));
    const int box_w = 92 * scale, box_h = 196 * scale;
    const int bx = bx0 + (bw - box_w) / 2;
    const int by = by0 + 34 * scale;
    const int cx = bx + box_w / 2;
    // silhouette
    fill_solid(dc, cx - 17 * scale, by + 38 * scale, 34 * scale, 68 * scale, RGB(30, 24, 24));
    HPEN pen_body = CreatePen(PS_SOLID, 8 * scale, RGB(30, 24, 24));
    HGDIOBJ old_pen = SelectObject(dc, pen_body);
    MoveToEx(dc, cx - 8 * scale, by + 104 * scale, nullptr);
    LineTo(dc, cx - 14 * scale, by + 190 * scale);
    MoveToEx(dc, cx + 8 * scale, by + 104 * scale, nullptr);
    LineTo(dc, cx + 14 * scale, by + 190 * scale);
    MoveToEx(dc, cx - 16 * scale, by + 48 * scale, nullptr);
    LineTo(dc, cx - 30 * scale, by + 86 * scale);
    LineTo(dc, cx - 18 * scale, by + 108 * scale);
    MoveToEx(dc, cx + 16 * scale, by + 48 * scale, nullptr);
    LineTo(dc, cx + 30 * scale, by + 84 * scale);
    LineTo(dc, cx + 16 * scale, by + 98 * scale);
    SelectObject(dc, old_pen);
    DeleteObject(pen_body);
    HBRUSH skin = CreateSolidBrush(RGB(52, 34, 30));
    HGDIOBJ old_brush = SelectObject(dc, skin);
    HGDIOBJ old_pen2 = SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, cx - 10 * scale, by + 15 * scale, cx + 10 * scale, by + 35 * scale);
    SelectObject(dc, old_pen2);
    SelectObject(dc, old_brush);
    DeleteObject(skin);
    // box
    const Rgb box_col = esp_palette_gdi(cfg::box_color_index.load());
    const int box_op = pct_int(cfg::box_opacity_pct.load());
    auto gdi_alpha = [&](int alpha) {
        return static_cast<unsigned>(std::clamp(alpha * box_op / 100, 0, 255));
    };
    if (cfg::glow_enabled.load() && cfg::glow_intensity_pct.load() > 0) {
        const int layers = std::clamp(cfg::glow_layers_count.load(), 4, 16);
        for (int i = layers; i >= 1; --i) {
            const int exp = cfg::glow_spread_px.load() * i / layers * scaled(1);
            if (exp <= 0) continue;
            Rgb gc = cfg::glow_gradient.load() && i > layers / 2 ? esp_palette_gdi(2) : box_col;
            RECT r{bx - exp, by - exp, bx + box_w + exp, by + box_h + exp};
            HBRUSH gb = CreateSolidBrush(RGB(gc.r, gc.g, gc.b));
            FrameRect(dc, &r, gb);
            DeleteObject(gb);
        }
    }
    if (cfg::box_fill_pct.load() > 0) {
        HBRUSH fb = CreateSolidBrush(RGB(box_col.r, box_col.g, box_col.b));
        RECT r{bx, by, bx + box_w, by + box_h};
        // fill with low alpha look via dark blended color
        SetBkColor(dc, RGB(box_col.r, box_col.g, box_col.b));
        fill_solid(dc, bx, by, box_w, box_h, RGB(36, 10, 10));
        DeleteObject(fb);
    }
    const int style = std::clamp(cfg::box_style_index.load(), 0, 3);
    const int lw = std::max(1, cfg::box_thickness_px.load() * scaled(1));
    HPEN pen_box = CreatePen(PS_SOLID, lw, RGB(box_col.r, box_col.g, box_col.b));
    old_pen = SelectObject(dc, pen_box);
    if (style == 0 || style == 3) {
        if (style == 3) {
            // vertical gradient-ish two-tone border
            RECT top{bx, by, bx + box_w, by + lw};
            HBRUSH tb = CreateSolidBrush(RGB(box_col.r, box_col.g, box_col.b));
            FillRect(dc, &top, tb); DeleteObject(tb);
            RECT bot{bx, by + box_h - lw, bx + box_w, by + box_h};
            HBRUSH bb = CreateSolidBrush(RGB(255, 176, 0));
            FillRect(dc, &bot, bb); DeleteObject(bb);
            MoveToEx(dc, bx, by, nullptr); LineTo(dc, bx, by + box_h);
            MoveToEx(dc, bx + box_w, by, nullptr); LineTo(dc, bx + box_w, by + box_h);
        } else {
            HBRUSH nb = (HBRUSH)GetStockObject(NULL_BRUSH);
            HGDIOBJ ob = SelectObject(dc, nb);
            Rectangle(dc, bx, by, bx + box_w, by + box_h);
            SelectObject(dc, ob);
        }
    } else if (style == 1) {
        const int len = 22 * scale;
        MoveToEx(dc, bx, by + len, nullptr); LineTo(dc, bx, by); LineTo(dc, bx + len, by);
        MoveToEx(dc, bx + box_w - len, by, nullptr); LineTo(dc, bx + box_w, by); LineTo(dc, bx + box_w, by + len);
        MoveToEx(dc, bx, by + box_h - len, nullptr); LineTo(dc, bx, by + box_h); LineTo(dc, bx + len, by + box_h);
        MoveToEx(dc, bx + box_w - len, by + box_h, nullptr); LineTo(dc, bx + box_w, by + box_h); LineTo(dc, bx + box_w, by + box_h - len);
    } else {
        for (int x = bx; x < bx + box_w; x += 14 * scale) {
            MoveToEx(dc, x, by, nullptr); LineTo(dc, std::min(bx + box_w, x + 8 * scale), by);
            MoveToEx(dc, x, by + box_h, nullptr); LineTo(dc, std::min(bx + box_w, x + 8 * scale), by + box_h);
        }
        for (int y = by; y < by + box_h; y += 14 * scale) {
            MoveToEx(dc, bx, y, nullptr); LineTo(dc, bx, std::min(by + box_h, y + 8 * scale));
            MoveToEx(dc, bx + box_w, y, nullptr); LineTo(dc, bx + box_w, std::min(by + box_h, y + 8 * scale));
        }
    }
    SelectObject(dc, old_pen);
    DeleteObject(pen_box);

    // skeleton preview
    if (cfg::skeleton_enabled.load()) {
        auto bp = [&](int idx, int& px, int& py) {
            px = cx; py = by + 80 * scale;
            switch (idx) {
                case 1: px = cx; py = by + 106 * scale; break;
                case 2: px = cx; py = by + 90 * scale; break;
                case 3: px = cx; py = by + 74 * scale; break;
                case 4: px = cx; py = by + 58 * scale; break;
                case 5: px = cx; py = by + 42 * scale; break;
                case 6: px = cx; py = by + 25 * scale; break;
                case 8: px = cx - 18 * scale; py = by + 44 * scale; break;
                case 9: px = cx - 30 * scale; py = by + 82 * scale; break;
                case 10: px = cx - 18 * scale; py = by + 106 * scale; break;
                case 12: px = cx + 18 * scale; py = by + 44 * scale; break;
                case 13: px = cx + 30 * scale; py = by + 82 * scale; break;
                case 14: px = cx + 18 * scale; py = by + 100 * scale; break;
                case 17: px = cx - 9 * scale; py = by + 108 * scale; break;
                case 18: px = cx - 12 * scale; py = by + 148 * scale; break;
                case 19: px = cx - 14 * scale; py = by + 190 * scale; break;
                case 20: px = cx + 9 * scale; py = by + 108 * scale; break;
                case 21: px = cx + 12 * scale; py = by + 148 * scale; break;
                case 22: px = cx + 14 * scale; py = by + 190 * scale; break;
                default: break;
            }
        };
        static const int links[][2] = {{1,2},{2,3},{3,4},{4,5},{5,6},{5,8},{8,9},{9,10},
            {5,12},{12,13},{13,14},{1,17},{17,18},{18,19},{1,20},{20,21},{21,22}};
        const Rgb sk = esp_palette_gdi(cfg::skeleton_color_index.load());
        HPEN sp = CreatePen(PS_SOLID, std::max(1, cfg::skeleton_thickness_px.load() * scale),
                            RGB(sk.r, sk.g, sk.b));
        HGDIOBJ op = SelectObject(dc, sp);
        for (const auto& l : links) {
            int ax, ay, bx2, by2;
            bp(l[0], ax, ay); bp(l[1], bx2, by2);
            MoveToEx(dc, ax, ay, nullptr); LineTo(dc, bx2, by2);
        }
        SelectObject(dc, op);
        DeleteObject(sp);
    }
    if (cfg::head_circle_enabled.load()) {
        const Rgb hc = esp_palette_gdi(cfg::head_color_index.load());
        HPEN hp = CreatePen(PS_SOLID, std::max(1, cfg::head_thickness_px.load() * scale),
                            RGB(hc.r, hc.g, hc.b));
        HGDIOBJ op = SelectObject(dc, hp);
        HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        const int r = cfg::head_radius_px.load() * scale;
        Ellipse(dc, cx - r, by + 25 * scale - r, cx + r, by + 25 * scale + r);
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(hp);
    }
    // bars preview
    auto bar = [&](int pos, int width, int pct, Rgb col, int extra) {
        const int bwid = std::max(2, width * scale);
        int rx = bx, ry = by, rw = 0, rh = 0;
        if (pos == 0) { rx = bx - 8 * scale - extra - bwid; ry = by; rw = bwid; rh = box_h * pct / 100; }
        if (pos == 1) { rx = bx + box_w + 8 * scale + extra; ry = by; rw = bwid; rh = box_h * pct / 100; }
        if (pos == 2) { rx = bx; ry = by - 8 * scale - extra - bwid; rw = box_w * pct / 100; rh = bwid; }
        if (pos == 3) { rx = bx; ry = by + box_h + 8 * scale + extra; rw = box_w * pct / 100; rh = bwid; }
        fill_solid(dc, rx, ry, rw, rh, RGB(col.r, col.g, col.b));
    };
    if (cfg::esp_health.load()) {
        bar(cfg::health_position_index.load(), cfg::health_width_px.load(), 64, esp_palette_gdi(cfg::health_color_index.load()), 0);
        SelectObject(dc, g_font_tiny);
        SetTextColor(dc, RGB(255, 214, 40));
        RECT hp_rc{bx - mscaled(44), by + mscaled(90), bx - mscaled(6), by + mscaled(108)};
        DrawTextW(dc, L"64", -1, &hp_rc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }
    if (cfg::armor_enabled.load()) {
        bar(cfg::health_position_index.load(), cfg::armor_width_px.load(), 73, Rgb{77, 195, 255},
            cfg::esp_health.load() ? cfg::health_width_px.load() * scale + 3 * scale : 0);
    }
    // labels
    SelectObject(dc, g_font_small);
    if (cfg::names_enabled.load()) {
        Rgb nc = esp_palette_gdi(cfg::name_color_index.load());
        SetTextColor(dc, RGB(nc.r, nc.g, nc.b));
        RECT nr{bx - mscaled(30), by - mscaled(22), bx + box_w + mscaled(30), by - mscaled(4)};
        DrawTextW(dc, L"TERRORIST", -1, &nr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    if (cfg::weapons_enabled.load()) {
        Rgb wc = esp_palette_gdi(cfg::weapon_color_index.load());
        SetTextColor(dc, RGB(wc.r, wc.g, wc.b));
        RECT wr{bx - mscaled(20), by + box_h + mscaled(2), bx + box_w + mscaled(20), by + box_h + mscaled(18)};
        DrawTextW(dc, L"AK-47", -1, &wr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    if (cfg::esp_distance.load()) {
        Rgb dc2 = esp_palette_gdi(cfg::distance_color_index.load());
        SetTextColor(dc, RGB(dc2.r, dc2.g, dc2.b));
        RECT dr{bx - mscaled(20), by + box_h + mscaled(18), bx + box_w + mscaled(20), by + box_h + mscaled(34)};
        DrawTextW(dc, cfg::distance_format_index.load() == 1 ? L"82ft" : L"25m", -1, &dr,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    if (cfg::esp_snaplines.load()) {
        Rgb sc = esp_palette_gdi(cfg::snapline_color_index.load());
        HPEN sp = CreatePen(PS_SOLID, 1, RGB(sc.r, sc.g, sc.b));
        HGDIOBJ op = SelectObject(dc, sp);
        MoveToEx(dc, bx0 + bw / 2, by0 + bh - 4, nullptr);
        LineTo(dc, bx + box_w / 2, by + box_h);
        SelectObject(dc, op);
        DeleteObject(sp);
    }
    if (cfg::view_direction_enabled.load()) {
        Rgb vc = esp_palette_gdi(cfg::view_color_index.load());
        HPEN vp = CreatePen(PS_SOLID, 2, RGB(vc.r, vc.g, vc.b));
        HGDIOBJ op = SelectObject(dc, vp);
        MoveToEx(dc, cx, by + 25 * scale, nullptr);
        LineTo(dc, cx + 52 * scale, by + 3 * scale);
        SelectObject(dc, op);
        DeleteObject(vp);
    }
}

void fill_round_rect(HDC dc, const RECT& r, int radius, COLORREF fill, COLORREF border) {
    HBRUSH brush = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ old_brush = SelectObject(dc, brush);
    HGDIOBJ old_pen = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius * 2, radius * 2);
    SelectObject(dc, old_pen);
    SelectObject(dc, old_brush);
    DeleteObject(pen);
    DeleteObject(brush);
}

std::string lower_ascii_copy(std::string text) {
    for (char& ch : text) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return text;
}

void draw_gdi_switch(HDC dc, const RECT& r, bool on) {
    const int h = r.bottom - r.top;
    HBRUSH bg = CreateSolidBrush(on ? RGB(kRed.r, kRed.g, kRed.b) : RGB(26, 14, 18));
    HPEN pen = CreatePen(PS_SOLID, 1, on ? RGB(kRedBright.r, kRedBright.g, kRedBright.b)
                                         : RGB(120, 46, 50));
    HGDIOBJ ob = SelectObject(dc, bg);
    HGDIOBJ op = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, h, h);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(pen);
    DeleteObject(bg);
    const int rad = h / 2;
    const int cy = (r.top + r.bottom) / 2;
    const int cx = on ? r.right - rad : r.left + rad;
    const int kr = std::max(1, rad - mscaled(3));
    HBRUSH kb = CreateSolidBrush(on ? RGB(255, 236, 238) : RGB(135, 76, 80));
    HGDIOBJ okb = SelectObject(dc, kb);
    HGDIOBJ okp = SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, cx - kr, cy - kr, cx + kr + 1, cy + kr + 1);
    SelectObject(dc, okp);
    SelectObject(dc, okb);
    DeleteObject(kb);
}

void draw_gdi_gear(HDC dc, int cx, int cy, int radius, double rotation, Rgb color,
                   double glow) {
    if (glow > 0.01) {
        const int level = static_cast<int>(std::min(90.0, 25.0 + 55.0 * glow));
        HPEN gp = CreatePen(PS_SOLID, std::max(2, mscaled(2)), RGB(level, 8, 12));
        HGDIOBJ ogp = SelectObject(dc, gp);
        HGDIOBJ ogb = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Ellipse(dc, cx - radius - mscaled(5), cy - radius - mscaled(5),
                cx + radius + mscaled(5), cy + radius + mscaled(5));
        SelectObject(dc, ogb);
        SelectObject(dc, ogp);
        DeleteObject(gp);
    }
    HPEN pen = CreatePen(PS_SOLID, std::max(1, mscaled(2)), RGB(color.r, color.g, color.b));
    HGDIOBJ old_pen = SelectObject(dc, pen);
    HGDIOBJ old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    const int tooth_in = radius * 3 / 4;
    const int tooth_out = radius * 6 / 5;
    for (int i = 0; i < 6; ++i) {
        const double ang = rotation + static_cast<double>(i) * (3.14159265358979323846 / 3.0);
        const int x0 = cx + static_cast<int>(std::lround(std::cos(ang) * tooth_in));
        const int y0 = cy + static_cast<int>(std::lround(std::sin(ang) * tooth_in));
        const int x1 = cx + static_cast<int>(std::lround(std::cos(ang) * tooth_out));
        const int y1 = cy + static_cast<int>(std::lround(std::sin(ang) * tooth_out));
        MoveToEx(dc, x0, y0, nullptr);
        LineTo(dc, x1, y1);
    }
    const int rr = radius * 4 / 5;
    Ellipse(dc, cx - rr, cy - rr, cx + rr + 1, cy + rr + 1);
    SelectObject(dc, old_brush);
    SelectObject(dc, old_pen);
    DeleteObject(pen);
    const int dot = std::max(1, radius / 4);
    HBRUSH db = CreateSolidBrush(RGB(color.r, color.g, color.b));
    HGDIOBJ odb = SelectObject(dc, db);
    HGDIOBJ odp = SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, cx - dot, cy - dot, cx + dot + 1, cy + dot + 1);
    SelectObject(dc, odp);
    SelectObject(dc, odb);
    DeleteObject(db);
}

void draw_gdi_dotted(HDC dc, int x0, int x1, int y) {
    for (int x = x0; x < x1; x += mscaled(5)) {
        fill_solid(dc, x, y, std::max(1, mscaled(1)), std::max(1, mscaled(1)),
                   RGB(kRedLine.r, kRedLine.g, kRedLine.b));
    }
}

void draw_menu(HDC dc, int width, int height, const OverlayFrame& frame, int row_offset_y) {
    refresh_accent();
    create_fonts();
    const MenuLayout layout = compute_layout();
    const int header_h = mscaled(40);
    const int rail_right = layout.rail.right;
    (void)row_offset_y;
    (void)height;
    (void)width;
    const std::uint64_t now_ms = GetTickCount64();
    const bool panic_armed = g.panic_armed_until > now_ms;
    const bool reset_armed = g.reset_armed_until > now_ms;

    RECT full{0, 0, layout.width, layout.height};
    HBRUSH bg = CreateSolidBrush(RGB(kBlack.r, kBlack.g, kBlack.b));
    FillRect(dc, &full, bg);
    DeleteObject(bg);
    const int scan = std::clamp(cfg::scanline_intensity.load(), 0, 100);
    if (cfg::menu_scanlines.load() && scan > 0) {
        HBRUSH sb = CreateSolidBrush(RGB(10 + scan * 20 / 100, 5, 5));
        for (int y = 0; y < layout.height; y += 3) {
            RECT line{0, y, layout.width, y + 1};
            FillRect(dc, &line, sb);
        }
        DeleteObject(sb);
    }
    // rail
    HBRUSH rail_bg = CreateSolidBrush(RGB(12, 6, 6));
    FillRect(dc, &layout.rail, rail_bg);
    DeleteObject(rail_bg);
    fill_solid(dc, layout.rail.right - 1, header_h, 1, layout.height - header_h, kRedLine);

    // rounded border (window region is rounded too, so corners stay clean)
    const int corner_r = std::max(0, mscaled(cfg::corner_px()));
    const int border = std::clamp(cfg::border_px(), 1, 4);
    {
        HGDIOBJ old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
        for (int i = 0; i < border; ++i) {
            HPEN pen = CreatePen(PS_SOLID, 1, RGB(kRed.r, kRed.g, kRed.b));
            HGDIOBJ old_pen = SelectObject(dc, pen);
            const int rr = std::max(0, corner_r - i);
            RoundRect(dc, i, i, layout.width - i, layout.height - i, rr * 2 + 1, rr * 2 + 1);
            SelectObject(dc, old_pen);
            DeleteObject(pen);
        }
        SelectObject(dc, old_brush);
    }
    // header
    fill_solid(dc, 0, 0, layout.width, header_h, RGB(16, 6, 6));
    fill_solid(dc, 0, header_h - 1, layout.width, 1, kRedLine);
    SetBkMode(dc, TRANSPARENT);

    // Dynamic title: x3d://cs2 // <active section>
    std::string tab_label = cfg::menu_tabs()[cfg::current_tab()].label;
    tab_label = lower_ascii_copy(tab_label);
    const std::wstring title = L"x3d://cs2  //  " + widen(tab_label);
    SelectObject(dc, g_font_body);
    SetTextColor(dc, RGB(kRedBright.r, kRedBright.g, kRedBright.b));
    RECT trc{mscaled(14), 0, layout.panic_rect.left - mscaled(12), header_h};
    DrawTextW(dc, title.c_str(), -1, &trc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SIZE title_sz{};
    GetTextExtentPoint32W(dc, title.c_str(), static_cast<int>(title.size()), &title_sz);

    // Connection status + live FPS/ping chip before PANIC.
    {
        const bool connected = frame.has_local && frame.pid > 0;
        std::wstring status = connected ? L"CONNECTED" : L"DISCONNECTED";
        status += frame.fps > 0 ? L" // " + std::to_wstring(frame.fps) + L" fps"
                                : L" // N/A fps";
        status += frame.ping > 0 ? L" // " + std::to_wstring(frame.ping) + L" ms"
                                 : L" // ping N/A";
        SelectObject(dc, g_font_header);
        SIZE st_sz{};
        GetTextExtentPoint32W(dc, status.c_str(), static_cast<int>(status.size()), &st_sz);
        const int pill_x = mscaled(14) + title_sz.cx + mscaled(18);
        const int pill_w = st_sz.cx + mscaled(24);
        const int pill_right = layout.panic_rect.left - mscaled(10);
        const Rgb st_col = connected ? Rgb{0, 230, 118} : Rgb{255, 80, 80};
        if (pill_x + pill_w <= pill_right) {
            RECT pill{pill_x, header_h / 2 - mscaled(9), pill_x + pill_w,
                      header_h / 2 + mscaled(9)};
            fill_round_rect(dc, pill, mscaled(9), RGB(14, 6, 8),
                            connected ? RGB(0, 130, 70) : RGB(120, 30, 30));
            HBRUSH dot = CreateSolidBrush(RGB(st_col.r, st_col.g, st_col.b));
            HGDIOBJ od = SelectObject(dc, dot);
            HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
            Ellipse(dc, pill.left + mscaled(6), header_h / 2 - mscaled(3),
                    pill.left + mscaled(12), header_h / 2 + mscaled(3));
            SelectObject(dc, op);
            SelectObject(dc, od);
            DeleteObject(dot);
            RECT st_r{pill.left + mscaled(16), pill.top, pill.right - mscaled(6), pill.bottom};
            SetTextColor(dc, RGB(st_col.r, st_col.g, st_col.b));
            DrawTextW(dc, status.c_str(), -1, &st_r,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        } else if (pill_right - pill_x > mscaled(40)) {
            const std::wstring short_st = connected ? L"CONNECTED" : L"DISCONNECTED";
            RECT st_r{pill_x, 0, pill_right, header_h};
            SetTextColor(dc, RGB(st_col.r, st_col.g, st_col.b));
            DrawTextW(dc, short_st.c_str(), -1, &st_r,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
    }

    // panic capsule with hover/armed glow and two-click confirm
    {
        RECT pb = layout.panic_rect;
        if (g.hover_panic || panic_armed) frame_glow(dc, pb, panic_armed ? 3 : 2);
        fill_round_rect(dc, pb, mscaled(11),
                        g.hover_panic ? RGB(kRed.r, kRed.g, kRed.b) : RGB(44, 7, 10),
                        panic_armed ? RGB(kRedBright.r, kRedBright.g, kRedBright.b)
                                    : RGB(kRed.r, kRed.g, kRed.b));
        SelectObject(dc, g_font_header);
        SetTextColor(dc, g.hover_panic ? RGB(10, 10, 10)
                                       : RGB(kRedBright.r, kRedBright.g, kRedBright.b));
        DrawTextW(dc, panic_armed ? L"CONFIRM" : L"PANIC", -1, &pb,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    // close
    RECT close = layout.close_rect;
    if (g.hover_close) {
        fill_solid(dc, close.left, 1, close.right - close.left, header_h - 2, RGB(46, 8, 8));
        HBRUSH hb = CreateSolidBrush(RGB(kRed.r, kRed.g, kRed.b));
        FillRect(dc, &close, hb); DeleteObject(hb);
    }
    SelectObject(dc, g_font_bold);
    SetTextColor(dc, g.hover_close ? RGB(10, 10, 10) : RGB(179, 58, 58));
    DrawTextW(dc, L"X", 1, &close, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // Left rail section tabs (01 ESP .. 09 MISC)
    {
        const cfg::MenuTabInfo* tabs = cfg::menu_tabs();
        SelectObject(dc, g_font_header);
        SetTextColor(dc, RGB(kDim.r, kDim.g, kDim.b));
        RECT srh{layout.rail.left + mscaled(12), header_h, layout.rail.right - mscaled(10),
                 header_h + mscaled(24)};
        DrawTextW(dc, L"// sections", -1, &srh, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        fill_solid(dc, layout.rail.left + mscaled(12), header_h + mscaled(24),
                   layout.rail.right - layout.rail.left - mscaled(24), 1, kRedLine);
        for (int i = 0; i < static_cast<int>(layout.tabs.size()); ++i) {
            const RECT tr = layout.tabs[static_cast<std::size_t>(i)];
            const bool active = i == cfg::current_tab();
            const bool hover = i == g.hover_tab;
            if (active) {
                fill_solid(dc, tr.left, tr.top, tr.right - tr.left, tr.bottom - tr.top,
                           RGB(36, 8, 8));
                frame_glow(dc, tr, 2);
                fill_solid(dc, tr.left, tr.top, mscaled(3), tr.bottom - tr.top, kRed);
                HBRUSH fr = CreateSolidBrush(RGB(kRed.r, kRed.g, kRed.b));
                FrameRect(dc, &tr, fr);
                DeleteObject(fr);
            } else if (hover) {
                fill_solid(dc, tr.left, tr.top, tr.right - tr.left, tr.bottom - tr.top,
                           RGB(34, 8, 8));
                fill_solid(dc, tr.left, tr.top, mscaled(2), tr.bottom - tr.top, kRed);
            }
            SelectObject(dc, g_font_header);
            // Brighter inactive tags/labels for contrast on black (#FF3B3B family).
            SetTextColor(dc, active ? RGB(kRedBright.r, kRedBright.g, kRedBright.b)
                                    : RGB(200, 66, 66));
            RECT tag{tr.left + mscaled(12), tr.top, tr.left + mscaled(36), tr.bottom};
            DrawTextW(dc, widen(tabs[i].tag).c_str(), -1, &tag,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, g_font_small);
            SetTextColor(dc, active ? RGB(kWhite.r, kWhite.g, kWhite.b)
                                    : RGB(255, 59, 59));
            RECT lab{tr.left + mscaled(36), tr.top, tr.right - mscaled(4), tr.bottom};
            DrawTextW(dc, widen(tabs[i].label).c_str(), -1, &lab,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            if (hover) frame_glow(dc, tr, 1);
        }
    }

    // Search bar above the scroll area.
    {
        const RECT sr = layout.search;
        fill_round_rect(dc, sr, mscaled(4), RGB(12, 5, 6),
                        g.editing_search ? RGB(kRedBright.r, kRedBright.g, kRedBright.b)
                                         : (g.hover_search ? RGB(kRed.r, kRed.g, kRed.b)
                                                           : RGB(kRedLine.r, kRedLine.g, kRedLine.b)));
        if (g.editing_search) frame_glow(dc, sr, 2);
        std::wstring shown;
        bool placeholder = false;
        if (g.editing_search) {
            shown = L"> " + g.search_query;
            if (std::fmod(GetTickCount64() * 0.001, 1.0) < 0.55) shown += L"_";
        } else if (!g.search_query.empty()) {
            shown = L"> " + g.search_query;
        } else {
            shown = L"> search settings... (click to type, ESC clears)";
            placeholder = true;
        }
        SelectObject(dc, g_font_small);
        SetTextColor(dc, placeholder ? RGB(kDim.r, kDim.g, kDim.b)
                                     : RGB(kWhite.r, kWhite.g, kWhite.b));
        RECT txt{sr.left + mscaled(10), sr.top, sr.right - mscaled(8), sr.bottom};
        DrawTextW(dc, shown.c_str(), -1, &txt,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    const RECT sv = layout.settings_view;
    fill_solid(dc, sv.left, sv.top, sv.right - sv.left, sv.bottom - sv.top, RGB(8, 4, 4));
    HBRUSH svb = CreateSolidBrush(RGB(kRedLine.r, kRedLine.g, kRedLine.b));
    FrameRect(dc, &sv, svb); DeleteObject(svb);

    {
        const int saved = SaveDC(dc);
        IntersectClipRect(dc, sv.left + 2, sv.top + 2, sv.right - 2, sv.bottom - 2);
        const auto items = cfg::menu_items();
        const int scroll = static_cast<int>(std::lround(g.settings_scroll));
        if (layout.rows.empty()) {
            SelectObject(dc, g_font_small);
            SetTextColor(dc, RGB(kFooter.r, kFooter.g, kFooter.b));
            const wchar_t* msg = g.search_query.empty()
                                     ? L"// no settings on this tab"
                                     : L"// no groups match your search";
            RECT mr{sv.left + mscaled(24), sv.top + mscaled(22),
                    sv.right - mscaled(12), sv.top + mscaled(52)};
            DrawTextW(dc, msg, -1, &mr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }

        // Soft card background for expanded groups (grows with animation).
        for (const RECT& block : layout.group_blocks) {
            RECT b = block;
            b.top -= scroll;
            b.bottom -= scroll;
            if (b.bottom < sv.top || b.top > sv.bottom) continue;
            fill_round_rect(dc, b, mscaled(5), RGB(6, 3, 5), RGB(kRedLine.r, kRedLine.g, kRedLine.b));
            fill_solid(dc, b.left, b.top + mscaled(3), std::max(1, mscaled(2)),
                       std::max(0, static_cast<int>(b.bottom - b.top) - mscaled(6)),
                       RGB(kRedLine.r, kRedLine.g, kRedLine.b));
        }

        for (std::size_t i = 0; i < layout.rows.size(); ++i) {
            RECT row = layout.rows[i];
            row.top -= scroll;
            row.bottom -= scroll;
            if (row.bottom < sv.top || row.top > sv.bottom) continue;
            const int idx = layout.row_items[i];
            if (idx < 0 || idx >= static_cast<int>(items.size())) continue;
            const cfg::MenuItem& item = items[static_cast<std::size_t>(idx)];
            const bool is_group_header =
                i < layout.row_header.size() && layout.row_header[i] != 0;
            const bool hover = static_cast<int>(i) == g.hover_row;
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
                    gid >= 0 && gid < static_cast<int>(g.group_gear_hover.size())
                        ? g.group_gear_hover[static_cast<std::size_t>(gid)]
                        : 0.0;
                const bool gear_hovered = g.hover_gear_group == gid;
                fill_round_rect(dc, row, mscaled(5),
                                open ? RGB(22, 8, 12) : (hover ? RGB(20, 8, 11) : RGB(13, 8, 10)),
                                open ? RGB(kRed.r, kRed.g, kRed.b)
                                     : RGB(kRedLine.r, kRedLine.g, kRedLine.b));
                if (open || hover || gear_hovered) frame_glow(dc, row, open ? 2 : 1);
                if (ease > 0.01) {
                    fill_solid(dc, row.left, row.top + mscaled(5), std::max(1, mscaled(3)),
                               (row.bottom - row.top) - mscaled(10),
                               RGB(kRed.r, kRed.g, kRed.b));
                }
                // Function toggle.
                RECT sw{row.left + mscaled(10), (row.top + row.bottom) / 2 - mscaled(9),
                        row.left + mscaled(46), (row.top + row.bottom) / 2 + mscaled(9)};
                draw_gdi_switch(dc, sw, toggle_on);
                // Title + dotted leader + gear.
                SelectObject(dc, g_font_header);
                const Rgb title_col =
                    open ? kRedBright
                         : ((item.group_toggle != nullptr && !toggle_on) ? Rgb{196, 132, 136}
                                                                        : kWhite);
                SetTextColor(dc, RGB(title_col.r, title_col.g, title_col.b));
                const RECT gear = group_gear_rect(layout, row);
                RECT tr{row.left + mscaled(56), row.top, gear.left - mscaled(6), row.bottom};
                const std::wstring wtitle = widen(item.label);
                DrawTextW(dc, wtitle.c_str(), -1, &tr,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                SIZE tsz{};
                GetTextExtentPoint32W(dc, wtitle.c_str(), static_cast<int>(wtitle.size()), &tsz);
                const int title_w = std::min<int>(tsz.cx, std::max(0, static_cast<int>(tr.right - tr.left)));
                draw_gdi_dotted(dc, row.left + mscaled(56) + title_w + mscaled(8),
                                gear.left - mscaled(6), (row.top + row.bottom) / 2);
                const double rotation = ease_out_cubic(ease) * 1.5707963267948966;
                const Rgb gear_col = gear_hovered ? Rgb{255, 104, 118}
                                                  : (open ? kRedBright : Rgb{179, 58, 58});
                const double glow = (open ? 0.55 * ease : 0.0) + ghover * 0.65;
                const int gcx = (gear.left + gear.right) / 2;
                const int gcy = (gear.top + gear.bottom) / 2;
                draw_gdi_gear(dc, gcx, gcy, std::max(4, mscaled(7)), rotation, gear_col, glow);
                continue;
            }

            const int clip_top = i < layout.row_clip_top.size()
                                     ? layout.row_clip_top[i] - scroll
                                     : row.top;
            const int clip_bottom = i < layout.row_clip_bottom.size()
                                        ? layout.row_clip_bottom[i] - scroll
                                        : row.bottom;
            const int vis_top = std::max<int>(sv.top + 2, clip_top);
            const int vis_bottom = std::min<int>(sv.bottom - 2, clip_bottom);
            if (vis_bottom <= vis_top) continue;
            const int row_saved = SaveDC(dc);
            IntersectClipRect(dc, sv.left + 2, vis_top, sv.right - 2, vis_bottom);

            const bool dimmed =
                (i < layout.row_dimmed.size() && layout.row_dimmed[i] != 0) ||
                cfg::item_is_dimmed(item);
            const COLORREF accent = dimmed ? RGB(104, 43, 47) : RGB(kRed.r, kRed.g, kRed.b);
            const COLORREF accent_bright =
                dimmed ? RGB(136, 62, 66) : RGB(kRedBright.r, kRedBright.g, kRedBright.b);
            const COLORREF primary_text =
                dimmed ? RGB(124, 78, 80) : RGB(kWhite.r, kWhite.g, kWhite.b);
            const COLORREF secondary_text =
                dimmed ? RGB(104, 62, 64) : RGB(196, 160, 160);
            const bool on = cfg::row_is_active(item);
            if (hover || on) {
                fill_solid(dc, row.left, row.top, row.right - row.left, row.bottom - row.top,
                           hover ? RGB(42, 8, 8) : RGB(26, 6, 6));
                fill_solid(dc, row.left, row.top, mscaled(2), row.bottom - row.top,
                           on ? accent : RGB(kRedLine.r, kRedLine.g, kRedLine.b));
            }
            const bool slider = cfg::row_is_slider(item);
            if (slider) {
                const int row_w = row.right - row.left;
                const int label_gap = std::min(static_cast<int>(row_w * 0.52), mscaled(200));
                const int track_x = row.left + label_gap;
                const int track_w = std::max(mscaled(14), row_w - label_gap - mscaled(74));
                const int ty = (row.top + row.bottom) / 2;
                SelectObject(dc, g_font_small);
                SetTextColor(dc, secondary_text);
                RECT lr{row.left + mscaled(10), row.top, track_x - mscaled(4), row.bottom};
                DrawTextW(dc, widen(item.label).c_str(), -1, &lr,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                const int th = mscaled(4);
                RECT track{track_x, ty - th, track_x + track_w, ty + th};
                fill_round_rect(dc, track, th, RGB(28, 14, 16), RGB(40, 18, 20));
                const double fill = cfg::item_slider_fraction(item);
                const int fill_w = std::max(th * 2, static_cast<int>(track_w * fill));
                if (fill > 0.001) {
                    RECT fill_r{track_x, ty - th, track_x + fill_w, ty + th};
                    fill_round_rect(dc, fill_r, th, accent, accent_bright);
                }
                const int kx = track_x + static_cast<int>(track_w * fill);
                const int kr = mscaled(6);
                HGDIOBJ old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
                HGDIOBJ old_pen = SelectObject(dc, GetStockObject(NULL_PEN));
                auto glow_disc = [&](int radius, COLORREF col) {
                    HBRUSH b = CreateSolidBrush(col);
                    HGDIOBJ ob = SelectObject(dc, b);
                    Ellipse(dc, kx - radius, ty - radius, kx + radius, ty + radius);
                    SelectObject(dc, ob);
                    DeleteObject(b);
                };
                if (!dimmed) {
                    glow_disc(kr + mscaled(6), RGB(40, 8, 8));
                    glow_disc(kr + mscaled(3), RGB(80, 12, 12));
                }
                glow_disc(kr, dimmed ? RGB(110, 34, 34)
                                     : (hover ? accent_bright : accent));
                glow_disc(mscaled(2), dimmed ? RGB(150, 80, 80) : RGB(255, 224, 228));
                SelectObject(dc, old_pen);
                SelectObject(dc, old_brush);
                SelectObject(dc, g_font_header);
                SetTextColor(dc, accent_bright);
                RECT orr{row.right - mscaled(72), row.top, row.right - mscaled(6), row.bottom};
                DrawTextW(dc, widen(cfg::item_option_text(item)).c_str(), -1, &orr,
                          DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            } else {
                const int cb_x = row.left + mscaled(10);
                const int cb_y = (row.top + row.bottom) / 2;
                if (item.kind == cfg::ItemKind::Toggle) {
                    const int s = mscaled(13);
                    RECT cb{cb_x, cb_y - s / 2, cb_x + s, cb_y - s / 2 + s};
                    if (on) {
                        if (!dimmed) frame_glow(dc, cb, 2);
                        HBRUSH b = CreateSolidBrush(accent);
                        HPEN p = CreatePen(PS_SOLID, 1, accent_bright);
                        HGDIOBJ ob = SelectObject(dc, b);
                        HGDIOBJ op = SelectObject(dc, p);
                        RoundRect(dc, cb.left, cb.top, cb.right, cb.bottom, mscaled(5), mscaled(5));
                        SelectObject(dc, op);
                        SelectObject(dc, ob);
                        DeleteObject(p);
                        DeleteObject(b);
                        HPEN check = CreatePen(PS_SOLID, std::max(1, mscaled(2)), RGB(8, 4, 4));
                        HGDIOBJ oc = SelectObject(dc, check);
                        MoveToEx(dc, cb.left + mscaled(3), cb.top + mscaled(7), nullptr);
                        LineTo(dc, cb.left + mscaled(5), cb.top + mscaled(9));
                        LineTo(dc, cb.left + mscaled(10), cb.top + mscaled(3));
                        SelectObject(dc, oc);
                        DeleteObject(check);
                    } else {
                        fill_round_rect(dc, cb, mscaled(3), RGB(16, 8, 10),
                                        (hover && !dimmed) ? RGB(255, 90, 90) : RGB(140, 52, 52));
                    }
                } else {
                    SelectObject(dc, g_font_bold);
                    SetTextColor(dc, on ? accent_bright : RGB(200, 70, 70));
                    RECT cr{row.left + mscaled(10), row.top, row.left + mscaled(46), row.bottom};
                    DrawTextW(dc, widen(cfg::item_check_text(item)).c_str(), -1, &cr,
                              DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                }
                std::string label = item.label ? item.label : "";
                if (item.kind == cfg::ItemKind::Action) {
                    if (panic_armed && label.find("PANIC") != std::string::npos) {
                        label = "CONFIRM // PANIC";
                    } else if (reset_armed && label.find("RESET") != std::string::npos) {
                        label = "CONFIRM // RESET";
                    }
                }
                SelectObject(dc, g_font_small);
                SetTextColor(dc, dimmed ? secondary_text : (on ? primary_text : secondary_text));
                RECT lr{row.left + mscaled(46), row.top, row.right - mscaled(64), row.bottom};
                DrawTextW(dc, widen(label).c_str(), -1, &lr,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                if (item.kind == cfg::ItemKind::Choice) {
                    SelectObject(dc, g_font_header);
                    SetTextColor(dc, accent_bright);
                    RECT orr{row.right - mscaled(86), row.top, row.right - mscaled(6), row.bottom};
                    DrawTextW(dc, widen(cfg::item_option_text(item)).c_str(), -1, &orr,
                              DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
                }
            }
            RestoreDC(dc, row_saved);
        }
        RestoreDC(dc, saved);
        if (layout.max_scroll > 0.01) {
            const int bar_x = sv.right - mscaled(7);
            const int bar_h = std::max(mscaled(24),
                static_cast<int>((sv.bottom - sv.top) * (sv.bottom - sv.top) /
                                 ((sv.bottom - sv.top) + layout.max_scroll)));
            const int bar_y = sv.top + static_cast<int>((sv.bottom - sv.top - bar_h) *
                                                        (g.settings_scroll / layout.max_scroll));
            fill_solid(dc, bar_x, sv.top + mscaled(4), mscaled(3), sv.bottom - sv.top - mscaled(8),
                       RGB(40, 10, 10));
            fill_solid(dc, bar_x, bar_y, mscaled(3), bar_h, kRed);
        }
    }

    // Footer: hints + brand, then live diagnostics + event log.
    fill_solid(dc, rail_right + mscaled(12), layout.footer_y,
               layout.width - rail_right - mscaled(24), 1, kRedLine);
    const int footer_h = layout.height - layout.footer_y;
    const int row1_mid = layout.footer_y + footer_h / 3;
    const int row2_mid = layout.footer_y + (footer_h * 2) / 3;
    SelectObject(dc, g_font_tiny);
    SetTextColor(dc, RGB(kFooter.r, kFooter.g, kFooter.b));
    RECT fr1{rail_right + mscaled(14), row1_mid - mscaled(9), layout.width - mscaled(180),
             row1_mid + mscaled(9)};
    DrawTextW(dc, L"INSERT // menu   ESC // close   END // panic", -1, &fr1,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    const std::wstring brand = L"x3d://cs2 menu  //  " +
                               widen(frame.version.empty() ? std::string(cfg::kVersion)
                                                           : frame.version);
    SelectObject(dc, g_font_header);
    SetTextColor(dc, RGB(kRedBright.r, kRedBright.g, kRedBright.b));
    RECT br{layout.width - mscaled(190), row1_mid - mscaled(9), layout.width - mscaled(14),
            row1_mid + mscaled(9)};
    DrawTextW(dc, brand.c_str(), -1, &br, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    const std::wstring ev = L"LOG // " + widen(cfg::event_line());
    SelectObject(dc, g_font_tiny);
    SetTextColor(dc, RGB(kFooter.r, kFooter.g, kFooter.b));
    RECT ev_r{rail_right + mscaled(14), row2_mid - mscaled(9),
              rail_right + (layout.width - rail_right) / 2, row2_mid + mscaled(9)};
    DrawTextW(dc, ev.c_str(), -1, &ev_r,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    const bool connected = frame.has_local && frame.pid > 0;
    unsigned up_s = static_cast<unsigned>(std::max(0.0, frame.uptime_s));
    std::string off_short = frame.offsets_time.empty() ? std::string("n/a") : frame.offsets_time;
    if (off_short.size() > 10) off_short.resize(10);
    wchar_t diag[256];
    std::swprintf(diag, 256, L"off %hs // api %hs // up %02u:%02u // ent %d // %hs%hs",
                  off_short.c_str(),
                  frame.api_ok ? "ok" : (frame.offsets_cached ? "cached" : "down"),
                  (up_s / 60u) % 100u, up_s % 60u, frame.entities,
                  connected ? "connected" : "waiting",
                  cfg::stream_proof.load() ? " // SP" : "");
    SetTextColor(dc, frame.api_ok ? RGB(0, 190, 100) : RGB(kDim.r, kDim.g, kDim.b));
    RECT dg_r{rail_right + (layout.width - rail_right) / 2, row2_mid - mscaled(9),
              layout.width - mscaled(14), row2_mid + mscaled(9)};
    DrawTextW(dc, diag, -1, &dg_r, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

void apply_menu_region(HWND hwnd) {
    const MenuLayout layout = compute_layout();
    const int w = layout.width;
    const int h = layout.height;
    const int radius = std::max(0, mscaled(cfg::corner_px()));
    if (g.menu_rgn_valid && g.menu_rgn_radius == radius && g.menu_rgn_w == w &&
        g.menu_rgn_h == h) {
        return;
    }
    // Rounded window region: pixels outside the rounded silhouette are not
    // part of the window at all, so no black square appears in the corners.
    HRGN rgn = CreateRoundRectRgn(0, 0, w + 1, h + 1, radius * 2 + 1, radius * 2 + 1);
    if (!rgn) rgn = CreateRectRgn(0, 0, w, h);
    SetWindowRgn(hwnd, rgn, TRUE); // system owns rgn after SetWindowRgn
    g.menu_rgn_valid = true;
    g.menu_shadow_rgn = cfg::menu_shadow.load();
    g.menu_rgn_radius = radius;
    g.menu_rgn_w = w;
    g.menu_rgn_h = h;
}

void paint_menu(HWND hwnd, const OverlayFrame& frame) {
    apply_menu_region(hwnd);
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    const MenuLayout layout = compute_layout();
    const int pw = layout.width;
    const int ph = layout.height;
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, w, h);
    HBITMAP old = static_cast<HBITMAP>(SelectObject(mem, bmp));
    RECT full{0, 0, w, h};
    HBRUSH black = CreateSolidBrush(RGB(0, 0, 0));
    FillRect(mem, &full, black);
    DeleteObject(black);
    draw_menu(mem, pw, ph, frame, 0);
    BitBlt(dc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    const int bg_pct = std::clamp(cfg::bg_opacity.load(), 5, 100);
    const BYTE alpha = static_cast<BYTE>(std::clamp(255 * (35 + bg_pct * 65 / 100) / 100, 40, 255));
    SetLayeredWindowAttributes(hwnd, 0, alpha, LWA_ALPHA);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hwnd, &ps);
}

// ---------------------------------------------------------------------------
// ESP + watermark layer (UpdateLayeredWindow with premultiplied BGRA)
// ---------------------------------------------------------------------------
bool win_key_down(int vk) {
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

void draw_key_panel(Canvas& canvas, int sw, int sh) {
    const int pw = scaled(252);
    const int ph = scaled(40);
    const int px = scaled(16);
    const int py = sh - scaled(16) - ph;

    canvas.fill_rect(px, py, pw, ph, Rgb{8, 3, 3}, 184);
    canvas.stroke_rect(px, py, pw, ph, kRed, 1, 194);
    canvas.fill_rect(px, py, std::max(2, scaled(3)), ph, kRed, 240);

    struct KeyDef {
        const wchar_t* label;
        int width;
        int vk;
    };
    const KeyDef keys[7] = {
        {L"W", 22, 'W'},         {L"A", 22, 'A'},         {L"S", 22, 'S'},
        {L"D", 22, 'D'},         {L"SPACE", 42, VK_SPACE}, {L"SHIFT", 42, VK_SHIFT},
        {L"CTRL", 36, VK_CONTROL},
    };
    const int gap = scaled(4);
    const int cap_h = scaled(24);
    int x = px + scaled(10);
    const int y = py + (ph - cap_h) / 2;
    for (int i = 0; i < 7; ++i) {
        const int w = scaled(keys[i].width);
        const bool on = win_key_down(keys[i].vk);
        if (on) {
            canvas.fill_rect(x, y, w, cap_h, kRed, 245);
            canvas.stroke_rect(x, y, w, cap_h, kRedBright, 1, 255);
        } else {
            canvas.fill_rect(x, y, w, cap_h, Rgb{20, 6, 6}, 235);
            canvas.stroke_rect(x, y, w, cap_h, kRedLine, 1, 255);
        }
        const int tw = canvas.measure_text(keys[i].label, g_font_header);
        const int th = scaled(11);
        canvas.text(x + (w - tw) / 2, y + (cap_h - th) / 2, keys[i].label, g_font_header,
                    on ? Rgb{6, 3, 3} : Rgb{120, 52, 52}, 255);
        x += w + gap;
    }
    (void)sw;
}

void draw_crosshair(Canvas& canvas, int sw, int sh) {
    const int cx = sw / 2;
    const int cy = sh / 2;
    const int inner = scaled(4);
    const int outer = scaled(13);
    auto arms = [&](Rgb col, unsigned alpha, int offset) {
        for (int o = -offset; o <= offset; ++o) {
            canvas.line(cx - outer, cy + o, cx - inner, cy + o, col, alpha);
            canvas.line(cx + inner, cy + o, cx + outer, cy + o, col, alpha);
            canvas.line(cx + o, cy - outer, cx + o, cy - inner, col, alpha);
            canvas.line(cx + o, cy + inner, cx + o, cy + outer, col, alpha);
        }
    };
    arms(Rgb{0, 0, 0}, 158, 1);
    arms(kRed, 242, 0);
    const int dot = std::max(2, scaled(3));
    canvas.fill_rect(cx - dot / 2, cy - dot / 2, dot, dot, kRed, 242);
}

void draw_head_marker(Canvas& canvas, int x, int y, int w, Rgb color) {
    const int cx = x + w / 2;
    const int half = scaled(4);
    const int top = y - scaled(7);
    const int drop = scaled(3);
    for (int o = -1; o <= 1; ++o) {
        canvas.line(cx - half + o, top - drop, cx + o, top, Rgb{0, 0, 0}, 170);
        canvas.line(cx + o, top, cx + half + o, top - drop, Rgb{0, 0, 0}, 170);
    }
    for (int o = 0; o <= 1; ++o) {
        canvas.line(cx - half + o, top - drop + 1, cx + o, top + 1, color, 245);
        canvas.line(cx + o, top + 1, cx + half + o, top - drop + 1, color, 245);
    }
}

bool win_stream_active() {
    static ULONGLONG last = 0;
    static bool cached = false;
    const ULONGLONG now = GetTickCount64();
    if (now - last < 1000) return cached;
    last = now;
    cached = false;
    struct Ctx { bool found; } ctx{false};
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        if (c->found || !IsWindowVisible(hwnd)) return c->found ? FALSE : TRUE;
        wchar_t title[256] = {};
        wchar_t cls[256] = {};
        GetWindowTextW(hwnd, title, 255);
        GetClassNameW(hwnd, cls, 255);
        std::wstring s(title);
        s += L" ";
        s += cls;
        for (wchar_t& ch : s) ch = static_cast<wchar_t>(towlower(ch));
        if (s.find(L"obs") != std::wstring::npos ||
            s.find(L"streamlabs") != std::wstring::npos) {
            c->found = true;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    cached = ctx.found;
    return cached;
}

void draw_overlay_canvas(Canvas& canvas, const OverlayFrame& frame) {
    const int sw = canvas.width();
    const int sh = canvas.height();
    if (sw <= 0 || sh <= 0) return;
    if (cfg::stream_proof.load() && win_stream_active()) return;

    if (cfg::esp_enabled.load()) {
        if (cfg::esp_snaplines.load()) {
            for (const EspBox& b : frame.boxes) {
                if (b.teammate && cfg::team_check.load()) continue;
                if (b.dormant && cfg::dormant_check.load()) continue;
                if (b.dead && cfg::dead_check.load()) continue;
                canvas.line(sw / 2, sh - 1, static_cast<int>(b.x + b.w * 0.5f),
                            static_cast<int>(b.y + b.h), Rgb{255, 42, 42}, 105);
            }
        }
        if (cfg::esp_boxes.load()) {
            const bool accents = cfg::esp_accents.load();
            const bool head = cfg::esp_head_marker.load();
            const int lw = std::max(1, scaled(cfg::esp_thick.load() ? 2 : 1));
            for (const EspBox& b : frame.boxes) {
                if (b.teammate && cfg::team_check.load()) continue;
                if (b.dormant && cfg::dormant_check.load()) continue;
                if (b.dead && cfg::dead_check.load()) continue;
                Rgb color = b.teammate ? Rgb{205, 120, 120}
                                       : esp_palette_gdi(cfg::box_color_index.load());
                if (cfg::visible_check.load() && !b.visible) {
                    color = b.teammate ? Rgb{130, 80, 80} : Rgb{125, 45, 45};
                }
                const int x = static_cast<int>(std::lround(b.x));
                const int y = static_cast<int>(std::lround(b.y));
                const int w = std::max(3, static_cast<int>(std::lround(b.w)));
                const int h = std::max(4, static_cast<int>(std::lround(b.h)));

                // Black backing makes the red frame readable on any map.
                canvas.stroke_rect(x - lw, y - lw, w + 2 * lw, h + 2 * lw, Rgb{0, 0, 0}, lw,
                                   170);
                canvas.stroke_rect(x, y, w, h, color, lw, 245);

                if (accents) {
                    const int c = std::min(scaled(7), std::max(3, w / 4));
                    const int t = std::max(2, scaled(2));
                    canvas.fill_rect(x, y, c, t, color, 255);
                    canvas.fill_rect(x, y, t, c, color, 255);
                    canvas.fill_rect(x + w - c, y, c, t, color, 255);
                    canvas.fill_rect(x + w - t, y, t, c, color, 255);
                    canvas.fill_rect(x, y + h - t, c, t, color, 255);
                    canvas.fill_rect(x, y + h - c, t, c, color, 255);
                    canvas.fill_rect(x + w - c, y + h - t, c, t, color, 255);
                    canvas.fill_rect(x + w - t, y + h - c, t, c, color, 255);
                }

                if (head) draw_head_marker(canvas, x, y, w, color);

                if (cfg::esp_health.load()) {
                    const int bar_w = scaled(4);
                    const int bar_x = x - scaled(8);
                    const int pct = std::clamp(b.health, 0, 100);
                    const int fill_h = h * pct / 100;
                    canvas.fill_rect(bar_x - 1, y - 1, bar_w + 2, h + 2, Rgb{0, 0, 0}, 200);
                    canvas.stroke_rect(bar_x - 1, y - 1, bar_w + 2, h + 2, kRedLine, 1, 220);
                    if (fill_h > 0) canvas.fill_rect(bar_x, y + h - fill_h, bar_w, fill_h, color, 245);

                    std::wstring hp = std::to_wstring(pct);
                    const int hp_x = bar_x - scaled(3) - canvas.measure_text(hp, g_font_tiny);
                    canvas.text_shadow(hp_x, y + h - fill_h - scaled(14),
                                       hp, g_font_tiny, color, 235);
                }

                if (cfg::esp_distance.load() && b.distance_m >= 0.0f) {
                    wchar_t dist[32];
                    std::swprintf(dist, 32, L"%.0fm", static_cast<double>(b.distance_m));
                    const int dist_w = canvas.measure_text(dist, g_font_tiny);
                    canvas.text_shadow(x + (w - dist_w) / 2, y - scaled(16), dist,
                                       g_font_tiny, color, 235);
                }
            }
        }
    }

    if (cfg::esp_enabled.load()) {
        static const int kBoneLinks[][2] = {
            {1, 2}, {2, 3}, {3, 4}, {4, 5}, {5, 6},
            {5, 8}, {8, 9}, {9, 10},
            {5, 12}, {12, 13}, {13, 14},
            {1, 17}, {17, 18}, {18, 19},
            {1, 20}, {20, 21}, {21, 22},
        };
        const int tiny_h = scaled(12);
        for (const EspBox& b : frame.boxes) {
            if (b.teammate && cfg::team_check.load()) continue;
            Rgb color = b.teammate ? Rgb{205, 120, 120} : Rgb{255, 42, 42};
            if (cfg::visible_check.load() && !b.visible) {
                color = b.teammate ? Rgb{130, 80, 80} : Rgb{125, 45, 45};
            }
            const int x = static_cast<int>(std::lround(b.x));
            const int y = static_cast<int>(std::lround(b.y));
            const int w = std::max(3, static_cast<int>(std::lround(b.w)));
            const int h = std::max(4, static_cast<int>(std::lround(b.h)));

            if (cfg::armor_enabled.load() && b.armor > 0) {
                const int bar_w = scaled(4);
                const int bar_x = x - scaled(8) - bar_w - scaled(4);
                const int pct = std::clamp(b.armor, 0, 100);
                const int fill_h = h * pct / 100;
                canvas.fill_rect(bar_x - 1, y - 1, bar_w + 2, h + 2, Rgb{0, 0, 0}, 200);
                canvas.stroke_rect(bar_x - 1, y - 1, bar_w + 2, h + 2, kRedLine, 1, 220);
                if (fill_h > 0) {
                    canvas.fill_rect(bar_x, y + h - fill_h, bar_w, fill_h, Rgb{77, 195, 255},
                                     245);
                }
                std::wstring ar = std::to_wstring(pct);
                const int aw = canvas.measure_text(ar, g_font_tiny);
                canvas.text_shadow(bar_x - scaled(3) - aw, y + h - fill_h - scaled(13), ar,
                                   g_font_tiny, Rgb{77, 195, 255}, 230);
            }

            if (cfg::names_enabled.load() && !b.name.empty()) {
                const std::wstring name = widen(b.name);
                const int nw = canvas.measure_text(name, g_font_tiny);
                int ny = y - scaled(16);
                if (cfg::esp_distance.load() && b.distance_m >= 0.0f) ny -= scaled(13);
                const Rgb nc = b.teammate ? Rgb{205, 120, 120} : Rgb{232, 222, 222};
                canvas.text_shadow(x + (w - nw) / 2, ny, name, g_font_tiny, nc, 240);
            }
            if (cfg::weapons_enabled.load() && !b.weapon.empty()) {
                const std::wstring weapon = widen(b.weapon);
                const int ww = canvas.measure_text(weapon, g_font_tiny);
                const Rgb wc = b.teammate ? Rgb{205, 120, 120} : Rgb{232, 222, 222};
                canvas.text_shadow(x + (w - ww) / 2, y + h + scaled(4), weapon, g_font_tiny, wc,
                                   225);
            }

            if (cfg::skeleton_enabled.load()) {
                for (const auto& link : kBoneLinks) {
                    const int a = link[0], bb = link[1];
                    if (a < 0 || a >= 24 || bb < 0 || bb >= 24) continue;
                    if (!b.bone_valid[static_cast<std::size_t>(a)] ||
                        !b.bone_valid[static_cast<std::size_t>(bb)]) continue;
                    const BonePoint& pa = b.bones[static_cast<std::size_t>(a)];
                    const BonePoint& pb = b.bones[static_cast<std::size_t>(bb)];
                    for (int oy = -1; oy <= 1; ++oy) {
                        for (int ox = -1; ox <= 1; ++ox) {
                            canvas.line(static_cast<int>(pa.x) + ox,
                                        static_cast<int>(pa.y) + oy,
                                        static_cast<int>(pb.x) + ox,
                                        static_cast<int>(pb.y) + oy, Rgb{0, 0, 0}, 120);
                        }
                    }
                    canvas.line(static_cast<int>(pa.x), static_cast<int>(pa.y),
                                static_cast<int>(pb.x), static_cast<int>(pb.y), color, 235);
                }
                if (cfg::skeleton_joints.load()) {
                    for (int i = 1; i < 23; ++i) {
                        if (!b.bone_valid[static_cast<std::size_t>(i)]) continue;
                        const BonePoint& bp = b.bones[static_cast<std::size_t>(i)];
                        canvas.fill_rect(static_cast<int>(bp.x) - 1,
                                         static_cast<int>(bp.y) - 1, 3, 3, color, 245);
                    }
                }
            }

            if (cfg::view_direction_enabled.load() && b.has_view) {
                canvas.line(static_cast<int>(b.view_x1), static_cast<int>(b.view_y1),
                            static_cast<int>(b.view_x2), static_cast<int>(b.view_y2), color,
                            190);
            }
            (void)tiny_h;
        }

        if (cfg::arrows_enabled.load()) {
            for (const OffscreenArrow& arrow : frame.arrows) {
                if (arrow.teammate) continue;
                const double len = std::sqrt(arrow.dir_x * arrow.dir_x +
                                             arrow.dir_y * arrow.dir_y);
                if (!std::isfinite(len) || len < 1e-4) continue;
                const double dx = arrow.dir_x / len;
                const double dy = arrow.dir_y / len;
                const double cx = sw * 0.5;
                const double cy = sh * 0.5;
                const double margin = 36.0 * scaled(1);
                const double half_w = std::max(10.0, sw * 0.5 - margin);
                const double half_h = std::max(10.0, sh * 0.5 - margin);
                double dist = 1e9;
                if (std::fabs(dx) > 1e-5) dist = std::min(dist, half_w / std::fabs(dx));
                if (std::fabs(dy) > 1e-5) dist = std::min(dist, half_h / std::fabs(dy));
                const double px = cx + dx * dist;
                const double py = cy + dy * dist;
                const double size = 12.0 * scaled(1);
                const double perp_x = -dy;
                const double perp_y = dx;
                const int tip_x = static_cast<int>(px + dx * size);
                const int tip_y = static_cast<int>(py + dy * size);
                const int b1x = static_cast<int>(px - dx * size * 0.35 + perp_x * size * 0.55);
                const int b1y = static_cast<int>(py - dy * size * 0.35 + perp_y * size * 0.55);
                const int b2x = static_cast<int>(px - dx * size * 0.35 - perp_x * size * 0.55);
                const int b2y = static_cast<int>(py - dy * size * 0.35 - perp_y * size * 0.55);
                canvas.triangle_filled(tip_x, tip_y, b1x, b1y, b2x, b2y, Rgb{255, 42, 42}, 70);
                canvas.triangle_filled(tip_x, tip_y, b1x, b1y, b2x, b2y, Rgb{255, 42, 42}, 245);
                wchar_t dbuf[32];
                std::swprintf(dbuf, 32, L"%.0fm", static_cast<double>(arrow.distance_m));
                const int tw = canvas.measure_text(dbuf, g_font_tiny);
                const int tx = static_cast<int>(
                    std::clamp<double>(px - dx * (size + 10.0) - tw * 0.5, 2.0,
                                       static_cast<double>(sw - tw - 2)));
                const int ty = static_cast<int>(
                    std::clamp<double>(py - dy * (size + 10.0) - scaled(6), 2.0,
                                       static_cast<double>(sh - scaled(16))));
                canvas.text_shadow(tx, ty, dbuf, g_font_tiny, Rgb{255, 72, 72}, 240);
            }
        }


    }

    if (cfg::esp_crosshair.load()) draw_crosshair(canvas, sw, sh);

    // Compact watermark plate (brand + fps/ping/time/version/speed).
    if (cfg::show_watermark_now(g.menu_open)) {
        const int plate_h = scaled(36);
        std::string brand_utf8 = cfg::watermark_text();
        if (brand_utf8.empty()) brand_utf8 = "x3d://cs2";
        const std::wstring brand = widen(brand_utf8);
        std::wstring line;
        auto part = [&line](const std::wstring& text) {
            if (!line.empty()) line += L" // ";
            line += text;
        };
        if (cfg::show_fps.load()) {
            part(frame.fps > 0 ? std::to_wstring(frame.fps) + L" fps" : L"N/A fps");
        }
        if (cfg::watermark_ping.load()) {
            part(frame.ping > 0 ? std::to_wstring(frame.ping) + L" ms" : L"N/A ping");
        }
        if (cfg::watermark_time.load()) {
            const std::time_t now_t = std::time(nullptr);
            std::tm tmv{};
            localtime_s(&tmv, &now_t);
            wchar_t tbuf[16];
            std::swprintf(tbuf, 16, L"%02d:%02d", tmv.tm_hour, tmv.tm_min);
            part(tbuf);
        }
        if (cfg::watermark_speed.load() && cfg::speedometer.load() &&
            frame.speed >= 0.0f) {
            wchar_t sbuf[32];
            std::swprintf(sbuf, 32, L"%.0f u/s", static_cast<double>(frame.speed));
            part(sbuf);
        }
        if (cfg::watermark_version.load()) {
            part(widen(frame.version.empty() ? std::string(cfg::kVersion) : frame.version));
        }

        const int line_w = canvas.measure_text(line, g_font_tiny);
        const int brand_w = canvas.measure_text(brand, g_font_brand_small);
        const int box_w = std::max(scaled(150), scaled(22) + std::max(line_w, brand_w));
        int pos = cfg::watermark_pos.load();
        if (pos < 0 || pos > 3) pos = 0;
        const int x = (pos == 1 || pos == 3) ? sw - scaled(16) - box_w : scaled(16);
        const int y = (pos >= 2) ? sh - scaled(16) - plate_h : scaled(16);
        const double op = cfg::watermark_opacity();
        auto alpha = [op](unsigned a) {
            return static_cast<unsigned>(std::lround(a * op));
        };

        canvas.fill_rect(x, y, box_w, plate_h, Rgb{8, 3, 3}, alpha(173));
        canvas.stroke_rect(x, y, box_w, plate_h, kRed, 1, alpha(194));
        canvas.fill_rect(x, y, std::max(2, scaled(3)), plate_h, kRed, alpha(240));
        const cfg::PaletteColor wmc = cfg::watermark_color();
        const Rgb wm_color{static_cast<unsigned char>(wmc.r), static_cast<unsigned char>(wmc.g),
                           static_cast<unsigned char>(wmc.b)};
        canvas.text(x + scaled(10), y + scaled(2), brand, g_font_brand_small, wm_color,
                    alpha(245));
        canvas.text(x + scaled(10), y + scaled(18), line, g_font_tiny, kWhite, alpha(230));
    }

    // Active feature strip (HUD) with stream-proof badge.
    if (cfg::show_active_features.load()) {
        std::wstring line;
        auto part = [&line](const wchar_t* name, bool on) {
            if (!line.empty()) line += L"  |  ";
            line += name;
            line += on ? L": ON" : L": OFF";
        };
        part(L"ESP", cfg::esp_enabled.load());
        part(L"WATERMARK", cfg::watermark.load());
        part(L"KEY PANEL", cfg::key_panel.load());
        part(L"CROSSHAIR", cfg::esp_crosshair.load());
        if (cfg::stream_proof.load()) line += L"  |  STREAM-PROOF";
        const int tw = canvas.measure_text(line, g_font_header);
        const int plate_w = tw + scaled(22);
        const int plate_h2 = scaled(22);
        const int x = std::round((sw - plate_w) * 0.5);
        const int y = sh - scaled(12) - plate_h2;
        const double op = cfg::watermark_opacity();
        auto alpha = [op](unsigned a) {
            return static_cast<unsigned>(std::lround(a * op));
        };
        canvas.fill_rect(x, y, plate_w, plate_h2, Rgb{8, 3, 3}, alpha(184));
        canvas.stroke_rect(x, y, plate_w, plate_h2, kRed, 1, alpha(180));
        canvas.text(x + scaled(11), y + scaled(4), line, g_font_header, kWhite, alpha(235));
    }

    // Keybind list (SHOW KEYBINDS in CUSTOM tab).
    if (cfg::show_keybinds.load()) {
        const int kw = scaled(150);
        const int kh = scaled(66);
        const int kx = sw - scaled(14) - kw;
        const int ky = scaled(14);
        const double op = cfg::watermark_opacity();
        auto alpha = [op](unsigned a) {
            return static_cast<unsigned>(std::lround(a * op));
        };
        canvas.fill_rect(kx, ky, kw, kh, Rgb{8, 3, 3}, alpha(184));
        canvas.stroke_rect(kx, ky, kw, kh, kRed, 1, alpha(180));
        canvas.fill_rect(kx, ky, std::max(2, scaled(3)), kh, kRed, alpha(240));
        canvas.text(kx + scaled(10), ky + scaled(3), L"// KEYBINDS", g_font_header, kRedBright,
                    alpha(242));
        canvas.text(kx + scaled(10), ky + scaled(17), L"INSERT  toggle menu", g_font_tiny,
                    kWhite, alpha(225));
        canvas.text(kx + scaled(10), ky + scaled(31), L"ESC     close menu", g_font_tiny,
                    kWhite, alpha(225));
        canvas.text(kx + scaled(10), ky + scaled(45), L"END     panic", g_font_tiny,
                    kRedBright, alpha(235));
    }

    if (cfg::key_panel.load()) draw_key_panel(canvas, sw, sh);
}

// ---------------------------------------------------------------------------
// Window helpers
// ---------------------------------------------------------------------------
HWND find_game_window() {
    struct EnumData {
        DWORD pid;
        HWND best;
        long long best_area;
    } data{GetCurrentProcessId(), nullptr, 0};

    EnumWindows(
        [](HWND hwnd, LPARAM lparam) -> BOOL {
            EnumData* d = reinterpret_cast<EnumData*>(lparam);
            if (!IsWindowVisible(hwnd)) return TRUE;
            if (hwnd == g.overlay_wnd || hwnd == g.menu_wnd) return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid != d->pid) return TRUE;
            RECT rc{};
            if (!GetClientRect(hwnd, &rc)) return TRUE;
            const long long area = static_cast<long long>(rc.right - rc.left) *
                                   static_cast<long long>(rc.bottom - rc.top);
            if (area > d->best_area) {
                d->best_area = area;
                d->best = hwnd;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&data));
    return data.best;
}

bool game_client_rect(RECT& out) {
    if (!g.game_wnd || !IsWindow(g.game_wnd)) return false;
    RECT client{};
    if (!GetClientRect(g.game_wnd, &client)) return false;
    POINT tl{0, 0};
    if (!ClientToScreen(g.game_wnd, &tl)) return false;
    const int w = client.right - client.left;
    const int h = client.bottom - client.top;
    if (w <= 0 || h <= 0) return false;
    out.left = tl.x;
    out.top = tl.y;
    out.right = tl.x + w;
    out.bottom = tl.y + h;
    return true;
}

RECT fallback_screen_rect() {
    return RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
}

void clamp_menu_to_client() {
    const MenuLayout layout = compute_layout();
    const int cw = g.client_rect.right - g.client_rect.left;
    const int ch = g.client_rect.bottom - g.client_rect.top;
    g.menu_rel.x = std::clamp<int>(g.menu_rel.x, 0, std::max(0, cw - layout.width));
    g.menu_rel.y = std::clamp<int>(g.menu_rel.y, 0, std::max(0, ch - layout.height));
}

// Moves the menu to g.menu_rel inside the game client area. Child windows use
// parent-client coordinates; popup fallbacks use screen coordinates.
void position_menu(bool show) {
    if (!g.menu_wnd) return;
    int sx = g.client_rect.left + g.menu_rel.x;
    int sy = g.client_rect.top + g.menu_rel.y;
    if (g.embedded_child && g.game_wnd && IsWindow(g.game_wnd)) {
        POINT p{sx, sy};
        ScreenToClient(g.game_wnd, &p);
        sx = p.x;
        sy = p.y;
    }
    SetWindowPos(g.menu_wnd, g.embedded_child ? HWND_TOP : HWND_TOPMOST, sx, sy, 0, 0,
                 SWP_NOSIZE | SWP_NOACTIVATE | (show ? SWP_SHOWWINDOW : 0u));
}

// Applies the current layout size + position to the menu window.
void apply_menu_geometry(bool show) {
    if (!g.menu_wnd) return;
    const MenuLayout layout = compute_layout();
    int sx = g.client_rect.left + g.menu_rel.x;
    int sy = g.client_rect.top + g.menu_rel.y;
    if (g.embedded_child && g.game_wnd && IsWindow(g.game_wnd)) {
        POINT p{sx, sy};
        ScreenToClient(g.game_wnd, &p);
        sx = p.x;
        sy = p.y;
    }
    SetWindowPos(g.menu_wnd, g.embedded_child ? HWND_TOP : HWND_TOPMOST, sx, sy,
                 layout.width + mscaled(6), layout.height + mscaled(6),
                 SWP_NOACTIVATE | (show ? SWP_SHOWWINDOW : 0u));
    g.menu_rgn_valid = false;
}

// Applies a new HUD scale to the menu window (size, region and position).
void resize_menu_window() {
    if (!g.menu_wnd) return;
    clamp_menu_to_client();
    apply_menu_geometry(g.menu_open);
    InvalidateRect(g.menu_wnd, nullptr, FALSE);
}

void select_menu_tab(int tab) {
    if (tab < 0 || tab >= cfg::kTabCount) return;
    if (cfg::active_tab.load() == tab) return;
    cfg::active_tab.store(tab);
    g.settings_scroll = 0.0;
    g.hover_row = -1;
    g.hover_gear_group = -1;
    g.hover_tab = tab;
    g.search_query.clear();
    g.editing_search = false;
    if (g.menu_wnd) InvalidateRect(g.menu_wnd, nullptr, FALSE);
}

void focus_menu_window(HWND hwnd) {
    if (!hwnd) return;
    const DWORD fg = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
    const DWORD cur = GetCurrentThreadId();
    const bool attached = fg != 0 && fg != cur && AttachThreadInput(cur, fg, TRUE) != 0;
    SetFocus(hwnd);
    if (attached) AttachThreadInput(cur, fg, FALSE);
    g.editing_focus_menu = true;
}

// ---------------------------------------------------------------------------
// Windows input blocking while the menu is open
// ---------------------------------------------------------------------------
bool menu_input_buttons_released() {
    static const int kKeys[] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1,
                                VK_XBUTTON2, VK_ESCAPE, VK_INSERT, VK_END};
    for (int key : kKeys) {
        if ((GetAsyncKeyState(key) & 0x8000) != 0) return false;
    }
    return true;
}

static bool is_blocked_game_input_message(UINT msg) {
    switch (msg) {
        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_CHAR:
        case WM_SYSKEYDOWN:
        case WM_SYSKEYUP:
        case WM_SYSCHAR:
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
        case WM_MBUTTONDBLCLK:
        case WM_XBUTTONDOWN:
        case WM_XBUTTONUP:
        case WM_XBUTTONDBLCLK:
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
        case WM_INPUT:
            return true;
        default:
            return false;
    }
}

static LRESULT CALLBACK x3d_getmsg_hook(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION && wParam == PM_REMOVE && g.input_blocked.load()) {
        MSG* msg = reinterpret_cast<MSG*>(lParam);
        if (msg != nullptr && msg->hwnd != nullptr && g.game_wnd != nullptr &&
            (msg->hwnd == g.game_wnd || IsChild(g.game_wnd, msg->hwnd)) &&
            is_blocked_game_input_message(msg->message)) {
            msg->message = WM_NULL;
            msg->wParam = 0;
            msg->lParam = 0;
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

static LRESULT CALLBACK x3d_mouse_ll_hook(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION && g.input_blocked.load()) {
        if (g.dragging || g.resizing || g.slider_row >= 0 ||
            (g.menu_wnd && GetCapture() == g.menu_wnd)) {
            return CallNextHookEx(nullptr, code, wParam, lParam);
        }
        const MSLLHOOKSTRUCT* info = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
        bool over_menu = false;
        if (info != nullptr && g.menu_wnd && IsWindow(g.menu_wnd)) {
            RECT wr{};
            GetWindowRect(g.menu_wnd, &wr);
            over_menu = PtInRect(&wr, info->pt) != FALSE;
        }
        if (!over_menu) return 1; // swallow mouse input outside the menu
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

static LRESULT CALLBACK x3d_keyboard_ll_hook(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION && g.input_blocked.load() && !g.editing_focus_menu) {
        return 1; // swallow keyboard input while the menu owns the cursor
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

void install_input_hooks() {
    if (g.hooks_installed) return;
    g.input_blocked.store(true);
    DWORD pid = 0;
    DWORD tid = 0;
    if (g.game_wnd && IsWindow(g.game_wnd)) {
        tid = GetWindowThreadProcessId(g.game_wnd, &pid);
    }
    if (tid != 0 && pid == GetCurrentProcessId()) {
        HMODULE self = nullptr;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&x3d_getmsg_hook), &self)) {
            g.input_hook = SetWindowsHookExW(WH_GETMESSAGE, x3d_getmsg_hook, self, tid);
        }
    }
    if (g.input_hook == nullptr) {
        HMODULE self = GetModuleHandleW(nullptr);
        g.mouse_ll_hook = SetWindowsHookExW(WH_MOUSE_LL, x3d_mouse_ll_hook, self, 0);
        g.keyboard_ll_hook =
            SetWindowsHookExW(WH_KEYBOARD_LL, x3d_keyboard_ll_hook, self, 0);
    }
    g.hooks_installed = (g.input_hook != nullptr || g.mouse_ll_hook != nullptr ||
                         g.keyboard_ll_hook != nullptr);
}

void uninstall_input_hooks() {
    g.input_blocked.store(false);
    if (g.input_hook) {
        UnhookWindowsHookEx(g.input_hook);
        g.input_hook = nullptr;
    }
    if (g.mouse_ll_hook) {
        UnhookWindowsHookEx(g.mouse_ll_hook);
        g.mouse_ll_hook = nullptr;
    }
    if (g.keyboard_ll_hook) {
        UnhookWindowsHookEx(g.keyboard_ll_hook);
        g.keyboard_ll_hook = nullptr;
    }
    if (g.menu_wnd && GetCapture() == g.menu_wnd) ReleaseCapture();
    g.hooks_installed = false;
    g.editing_focus_menu = false;
}

void update_input_hooks() {
    if (g.menu_open) {
        if (!g.hooks_installed) install_input_hooks();
        g.input_blocked.store(true);
    } else if (g.hooks_installed) {
        if (!g.dragging && !g.resizing && g.slider_row < 0 && menu_input_buttons_released()) {
            uninstall_input_hooks();
        }
    }
}

void update_group_animations(double dt) {
    const double dt_c = std::clamp(dt, 0.0, 0.1);
    const int groups = std::min(cfg::menu_group_count(), cfg::kMaxMenuGroups);
    const double gspeed = cfg::animation_speed();
    const double expand_step = dt_c * gspeed / 0.20;
    const double gear_step = dt_c * gspeed / 0.12;
    for (int i = 0; i < groups; ++i) {
        double& ex = g.group_expand[static_cast<std::size_t>(i)];
        const double target = cfg::group_open[i].load() ? 1.0 : 0.0;
        if (ex < target) ex = std::min(target, ex + expand_step);
        if (ex > target) ex = std::max(target, ex - expand_step);
        double& gh = g.group_gear_hover[static_cast<std::size_t>(i)];
        const double gtarget = g.hover_gear_group == i ? 1.0 : 0.0;
        if (gh < gtarget) gh = std::min(gtarget, gh + gear_step);
        if (gh > gtarget) gh = std::max(gtarget, gh - gear_step);
    }
}

bool handle_action_row(const std::string& label) {
    const std::uint64_t now = GetTickCount64();
    if (label.find("LEGIT") != std::string::npos) {
        cfg::apply_preset(0);
    } else if (label.find("RAGE") != std::string::npos) {
        cfg::apply_preset(1);
    } else if (label.find("HVH") != std::string::npos) {
        cfg::apply_preset(2);
    } else if (label.find("RESET") != std::string::npos) {
        if (now < g.reset_armed_until) {
            cfg::reset_setting_defaults();
            g.reset_armed_until = 0;
        } else {
            g.reset_armed_until = now + 2500;
            cfg::push_event("reset armed - click again to confirm");
        }
    } else if (label.find("PANIC") != std::string::npos) {
        if (now < g.panic_armed_until) {
            cfg::panic.store(true);
            g.panic_armed_until = 0;
        } else {
            g.panic_armed_until = now + 2500;
            cfg::push_event("panic armed - click again to confirm");
        }
    } else {
        return false;
    }
    return true;
}

void finish_text_edit(HWND hwnd) {
    if (!g.editing_text) return;
    std::string text;
    for (wchar_t ch : g.edit_text) {
        if (ch >= 32 && ch < 127) text += static_cast<char>(ch);
    }
    cfg::set_watermark_text(text);
    g.editing_text = false;
    g.editing_row = -1;
    g.editing_tab = -1;
    cfg::push_event("watermark text updated");
    g.editing_focus_menu = false;
    if (g.game_wnd && IsWindow(g.game_wnd) && !g.menu_open) SetFocus(g.game_wnd);
    if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
}

void begin_text_edit(HWND hwnd, int item_index) {
    if (g.editing_search) {
        g.editing_search = false;
        g.search_query.clear();
    }
    g.editing_text = true;
    g.editing_row = item_index;
    g.editing_tab = cfg::current_tab();
    g.edit_text.clear();
    for (char ch : cfg::watermark_text()) g.edit_text.push_back(static_cast<wchar_t>(ch));
    focus_menu_window(hwnd);
    if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
}

void end_search_edit(HWND hwnd) {
    if (!g.editing_search) return;
    g.editing_search = false;
    g.editing_focus_menu = false;
    if (g.game_wnd && IsWindow(g.game_wnd) && !g.menu_open) SetFocus(g.game_wnd);
    if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
}

void begin_search_edit(HWND hwnd) {
    if (g.editing_text) finish_text_edit(hwnd);
    g.editing_search = true;
    focus_menu_window(hwnd);
    if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
}

void set_menu_open(bool open) {
    if (g.menu_open == open) return;
    g.menu_open = open;
    if (open) {
        install_input_hooks();
        RECT area{};
        if (!game_client_rect(area)) area = g.client_rect;
        if (area.right - area.left <= 0 || area.bottom - area.top <= 0) {
            area = fallback_screen_rect();
        }
        g.client_rect = area;
        const MenuLayout layout = compute_layout();
        const int cw = area.right - area.left;
        const int ch = area.bottom - area.top;
        const int saved_x = cfg::menu_pos_x.load();
        const int saved_y = cfg::menu_pos_y.load();
        if (saved_x >= 0 && saved_y >= 0) {
            g.menu_rel.x = saved_x;
            g.menu_rel.y = saved_y;
        } else {
            g.menu_rel.x = std::max(0, (cw - layout.width) / 2);
            g.menu_rel.y = std::max(0, (ch - layout.height) / 2);
        }
        clamp_menu_to_client();
        cfg::menu_pos_x.store(g.menu_rel.x);
        cfg::menu_pos_y.store(g.menu_rel.y);
        apply_menu_geometry(true);
        BringWindowToTop(g.menu_wnd);
        ClipCursor(nullptr);
        if (!g.cursor_visible) {
            while (ShowCursor(TRUE) < 0) {}
            g.cursor_visible = true;
        }
        InvalidateRect(g.menu_wnd, nullptr, FALSE);
    } else {
        finish_text_edit(nullptr);
        end_search_edit(nullptr);
        g.editing_focus_menu = false;
        g.dragging = false;
        g.resizing = false;
        g.slider_row = -1;
        g.slider_item = -1;
        g.slider_group = -1;
        ShowWindow(g.menu_wnd, SW_HIDE);
        if (g.cursor_visible) {
            while (ShowCursor(FALSE) >= 0) {}
            g.cursor_visible = false;
        }
        if (g.game_wnd && IsWindow(g.game_wnd)) {
            SetForegroundWindow(g.game_wnd);
        }
        // Hooks stay active until mouse buttons/ESC are released (see
        // update_input_hooks in overlay_thread), then input returns to CS2.
    }
}

LRESULT CALLBACK overlay_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_DESTROY:
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

int menu_resize_zone(const MenuLayout& layout, POINT pt) {
    const int edge = mscaled(9);
    const int w = layout.width;
    const int h = layout.height;
    if (pt.x < -edge || pt.y < -edge || pt.x > w + edge || pt.y > h + edge) return 0;
    int zone = 0;
    if (pt.x <= edge) zone |= 1;
    if (pt.x >= w - edge) zone |= 2;
    if (pt.y <= edge) zone |= 4;
    if (pt.y >= h - edge) zone |= 8;
    return zone;
}

void set_zone_cursor(int zone) {
    int id = 32512; // IDC_ARROW
    if (zone == 1 || zone == 2) {
        id = 32644; // IDC_SIZEWE
    } else if (zone == 4 || zone == 8) {
        id = 32645; // IDC_SIZENS
    } else if (zone == (1 | 4) || zone == (2 | 8)) {
        id = 32642; // IDC_SIZENWSE
    } else if (zone == (2 | 4) || zone == (1 | 8)) {
        id = 32643; // IDC_SIZENESW
    }
    SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(id)));
}

void menu_slider_geometry(const MenuLayout& layout, std::size_t row, int& track_x,
                          int& track_w) {
    const RECT rr = layout.rows[row];
    const int row_w = static_cast<int>(rr.right - rr.left);
    const int label_gap = std::min(static_cast<int>(row_w * 0.52), mscaled(200));
    track_x = rr.left + label_gap;
    track_w = std::max(mscaled(14), row_w - label_gap - mscaled(74));
}

// Changes the HUD scale (MENU SCALE slider).
void apply_menu_scale(int index) {
    if (index == cfg::menu_scale_index.load()) return;
    const double old_scale = cfg::menu_scale();
    cfg::menu_scale_index.store(index);
    const double new_scale = cfg::menu_scale();
    if (cfg::menu_w.load() > 0 && cfg::menu_h.load() > 0 && old_scale > 0.0) {
        const double ratio = new_scale / old_scale;
        cfg::menu_w.store(std::max(1, static_cast<int>(std::lround(cfg::menu_w.load() * ratio))));
        cfg::menu_h.store(std::max(1, static_cast<int>(std::lround(cfg::menu_h.load() * ratio))));
    }
    resize_menu_window();
    cfg::menu_pos_x.store(g.menu_rel.x);
    cfg::menu_pos_y.store(g.menu_rel.y);
}

// Best-effort DWM blur behind the menu window.
void apply_blur_windows() {
    const bool want = g.menu_open && cfg::blur_background.load();
    if (want == g.blur_applied || !g.menu_wnd) return;
    g.blur_applied = want;
    struct DWM_BLURBEHIND {
        DWORD dwFlags;
        BOOL fEnable;
        HRGN hRgnBlur;
        BOOL fTransitionOnMaximized;
    };
    using Fn = LONG(WINAPI*)(HWND, const DWM_BLURBEHIND*);
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (!dwm) return;
    auto fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(dwm, "DwmEnableBlurBehindWindow")));
    if (fn) {
        DWM_BLURBEHIND bb{};
        bb.dwFlags = 0x00000001; // DWM_BB_ENABLE
        bb.fEnable = want ? TRUE : FALSE;
        bb.hRgnBlur = nullptr;
        fn(g.menu_wnd, &bb);
    }
    FreeLibrary(dwm);
}

LRESULT CALLBACK menu_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                POINT cursor{};
                GetCursorPos(&cursor);
                ScreenToClient(hwnd, &cursor);
                const MenuLayout layout = compute_layout();
                const int zone = menu_resize_zone(layout, cursor);
                if (zone != g.hover_zone) {
                    g.hover_zone = zone;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                set_zone_cursor(zone);
                return TRUE;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        case WM_PAINT: {
            OverlayFrame frame;
            {
                std::lock_guard<std::mutex> lock(g.mutex);
                frame = g.frame;
            }
            paint_menu(hwnd, frame);
            return 0;
        }
        case WM_MOUSEMOVE: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (g.slider_row >= 0 && g.slider_item >= 0) {
                const MenuLayout layout = compute_layout();
                const int srow = find_menu_row_for(layout, g.slider_group, g.slider_item);
                if (srow >= 0) {
                    int track_x = 0;
                    int track_w = 0;
                    menu_slider_geometry(layout, static_cast<std::size_t>(srow), track_x,
                                         track_w);
                    const int before_scale = cfg::menu_scale_percent();
                    const int before_font = cfg::font_size.load();
                    std::vector<cfg::MenuItem> items = cfg::menu_items();
                    if (g.slider_item < static_cast<int>(items.size())) {
                        cfg::set_item_fraction(
                            items[static_cast<std::size_t>(g.slider_item)],
                            static_cast<double>(pt.x - track_x) / track_w);
                    }
                    if (cfg::menu_scale_percent() != before_scale) {
                        apply_menu_scale(cfg::menu_scale_index.load());
                    } else if (cfg::font_size.load() != before_font) {
                        resize_menu_window();
                    } else {
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                }
                return 0;
            }
            if (g.resizing) {
                POINT cursor{};
                GetCursorPos(&cursor);
                const int zone = g.resize_zone;
                const int dx = cursor.x - g.drag_start.x;
                const int dy = cursor.y - g.drag_start.y;
                const MenuLayout base = compute_layout();
                int nw = g.resize_w0;
                int nh = g.resize_h0;
                if (zone & 2) nw = g.resize_w0 + dx;
                if (zone & 1) nw = g.resize_w0 - dx;
                if (zone & 8) nh = g.resize_h0 + dy;
                if (zone & 4) nh = g.resize_h0 - dy;
                const int cw = g.client_rect.right - g.client_rect.left;
                const int ch = g.client_rect.bottom - g.client_rect.top;
                nw = std::clamp(nw, base.min_w, std::max(base.min_w, cw));
                nh = std::clamp(nh, base.min_h, std::max(base.min_h, ch));
                int nx = (zone & 1) ? g.resize_x0 + g.resize_w0 - nw : g.resize_x0;
                int ny = (zone & 4) ? g.resize_y0 + g.resize_h0 - nh : g.resize_y0;
                nx = std::clamp(nx, static_cast<int>(g.client_rect.left),
                                std::max(static_cast<int>(g.client_rect.left),
                                         static_cast<int>(g.client_rect.right) - nw));
                ny = std::clamp(ny, static_cast<int>(g.client_rect.top),
                                std::max(static_cast<int>(g.client_rect.top),
                                         static_cast<int>(g.client_rect.bottom) - nh));
                cfg::menu_w.store(nw);
                cfg::menu_h.store(nh);
                g.menu_rel.x = nx - g.client_rect.left;
                g.menu_rel.y = ny - g.client_rect.top;
                cfg::menu_pos_x.store(g.menu_rel.x);
                cfg::menu_pos_y.store(g.menu_rel.y);
                g.hover_zone = zone;
                apply_menu_geometry(true);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (g.dragging) {
                POINT cursor{};
                GetCursorPos(&cursor);
                RECT mr{};
                GetWindowRect(hwnd, &mr);
                const int mw = mr.right - mr.left;
                const int mh = mr.bottom - mr.top;
                const int cw = g.client_rect.right - g.client_rect.left;
                const int ch = g.client_rect.bottom - g.client_rect.top;
                int nx = cursor.x - g.drag_offset.x;
                int ny = cursor.y - g.drag_offset.y;
                if (cw >= mw) {
                    nx = std::clamp<int>(nx, static_cast<int>(g.client_rect.left),
                                         static_cast<int>(g.client_rect.right) - mw);
                }
                if (ch >= mh) {
                    ny = std::clamp<int>(ny, static_cast<int>(g.client_rect.top),
                                         static_cast<int>(g.client_rect.bottom) - mh);
                }
                g.menu_rel.x = nx - g.client_rect.left;
                g.menu_rel.y = ny - g.client_rect.top;
                position_menu(false);
                cfg::menu_pos_x.store(g.menu_rel.x);
                cfg::menu_pos_y.store(g.menu_rel.y);
                return 0;
            }
            const MenuLayout layout = compute_layout();
            const int zone = menu_resize_zone(layout, pt);
            const bool hover_close = PtInRect(&layout.close_rect, pt) != FALSE;
            const bool hover_panic = PtInRect(&layout.panic_rect, pt) != FALSE;
            const bool hover_search = PtInRect(&layout.search, pt) != FALSE;
            const int tab = hit_menu_tab_rects(layout, pt);
            const int row = (tab >= 0 || hover_search) ? -1 : hit_menu_row(layout, pt);
            int hover_gear_group = -1;
            if (row >= 0 && row < static_cast<int>(layout.row_header.size()) &&
                layout.row_header[static_cast<std::size_t>(row)]) {
                RECT hrow = layout.rows[static_cast<std::size_t>(row)];
                const int scroll = static_cast<int>(std::lround(g.settings_scroll));
                hrow.top -= scroll;
                hrow.bottom -= scroll;
                const RECT gear = group_gear_rect(layout, hrow);
                if (PtInRect(&gear, pt)) {
                    hover_gear_group = layout.row_group[static_cast<std::size_t>(row)];
                }
            }
            if (hover_close != g.hover_close || hover_panic != g.hover_panic ||
                hover_search != g.hover_search || tab != g.hover_tab || row != g.hover_row ||
                zone != g.hover_zone || hover_gear_group != g.hover_gear_group) {
                g.hover_close = hover_close;
                g.hover_panic = hover_panic;
                g.hover_search = hover_search;
                g.hover_tab = tab;
                g.hover_row = row;
                g.hover_zone = zone;
                g.hover_gear_group = hover_gear_group;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            set_zone_cursor(zone);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            const MenuLayout layout = compute_layout();
            const int delta = GET_WHEEL_DELTA_WPARAM(wp);
            const double step = layout.row_h * 2.0;
            g.settings_scroll = std::clamp(g.settings_scroll + (delta > 0 ? -step : step),
                                           0.0, layout.max_scroll);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_LBUTTONDOWN: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (g.editing_text) finish_text_edit(hwnd);
            if (g.editing_search) end_search_edit(hwnd);
            const MenuLayout layout = compute_layout();
            const int zone = menu_resize_zone(layout, pt);
            if (zone != 0) {
                POINT cursor{};
                GetCursorPos(&cursor);
                g.resizing = true;
                g.resize_zone = zone;
                g.resize_w0 = layout.width;
                g.resize_h0 = layout.height;
                g.resize_x0 = g.client_rect.left + g.menu_rel.x;
                g.resize_y0 = g.client_rect.top + g.menu_rel.y;
                g.drag_start = cursor;
                g.hover_zone = zone;
                SetCapture(hwnd);
                return 0;
            }
            if (PtInRect(&layout.search, pt)) {
                begin_search_edit(hwnd);
                return 0;
            }
            if (PtInRect(&layout.panic_rect, pt)) {
                const std::uint64_t now = GetTickCount64();
                if (now < g.panic_armed_until) {
                    cfg::panic.store(true);
                    g.panic_armed_until = 0;
                } else {
                    g.panic_armed_until = now + 2500;
                    cfg::push_event("panic armed - click again to confirm");
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }
            if (PtInRect(&layout.close_rect, pt)) {
                set_menu_open(false);
                return 0;
            }
            const int tab_click = hit_menu_tab_rects(layout, pt);
            if (tab_click >= 0) {
                select_menu_tab(tab_click);
                return 0;
            }
            const int row = hit_menu_row(layout, pt);
            if (row >= 0) {
                const auto items = cfg::menu_items();
                const int item_index = layout.row_items[static_cast<std::size_t>(row)];
                if (item_index < 0 || item_index >= static_cast<int>(items.size())) return 0;
                const cfg::MenuItem& item = items[static_cast<std::size_t>(item_index)];
                const bool is_header =
                    row < static_cast<int>(layout.row_header.size()) &&
                    layout.row_header[static_cast<std::size_t>(row)] != 0;
                if (is_header) {
                    const int gid = layout.row_group[static_cast<std::size_t>(row)];
                    RECT hrow = layout.rows[static_cast<std::size_t>(row)];
                    const int scroll = static_cast<int>(std::lround(g.settings_scroll));
                    hrow.top -= scroll;
                    hrow.bottom -= scroll;
                    const RECT toggle = group_toggle_rect(layout, hrow);
                    if (PtInRect(&toggle, pt) && item.group_toggle != nullptr) {
                        item.group_toggle->store(!item.group_toggle->load());
                    } else {
                        const bool opening = !cfg::group_open[gid].load();
                        if (opening && cfg::section_collapse.load()) {
                            for (const cfg::TabGroupRef& tref :
                                 cfg::tab_groups(cfg::current_tab())) {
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
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
                if (item.kind == cfg::ItemKind::Action) {
                    handle_action_row(item.label ? item.label : "");
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
                if (item.kind == cfg::ItemKind::Text) {
                    begin_text_edit(hwnd, item_index);
                    return 0;
                }
                if (cfg::row_is_slider(item)) {
                    int track_x = 0;
                    int track_w = 0;
                    menu_slider_geometry(layout, static_cast<std::size_t>(row), track_x,
                                         track_w);
                    cfg::set_item_fraction(item,
                                           static_cast<double>(pt.x - track_x) / track_w);
                    g.slider_row = row;
                    g.slider_tab = cfg::current_tab();
                    g.slider_item = item_index;
                    g.slider_group = layout.row_group[static_cast<std::size_t>(row)];
                    SetCapture(hwnd);
                    InvalidateRect(hwnd, nullptr, FALSE);
                } else {
                    cfg::activate_item(item);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }
            POINT cursor{};
            GetCursorPos(&cursor);
            RECT wr{};
            GetWindowRect(hwnd, &wr);
            g.dragging = true;
            g.drag_offset.x = cursor.x - wr.left;
            g.drag_offset.y = cursor.y - wr.top;
            SetCapture(hwnd);
            return 0;
        }
        case WM_LBUTTONUP:
            if (g.dragging || g.resizing || g.slider_row >= 0) {
                g.dragging = false;
                g.resizing = false;
                g.slider_row = -1;
                g.slider_item = -1;
                g.slider_group = -1;
                ReleaseCapture();
            }
            return 0;
        case WM_CHAR:
            if (g.editing_search) {
                const wchar_t ch = static_cast<wchar_t>(wp);
                if (ch >= 32 && ch < 127 && g.search_query.size() < 32) {
                    g.search_query.push_back(ch);
                    g.settings_scroll = 0.0;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }
            if (g.editing_text) {
                const wchar_t ch = static_cast<wchar_t>(wp);
                if (ch >= 32 && ch < 127 && g.edit_text.size() < 48) {
                    g.edit_text.push_back(ch);
                    std::string text;
                    for (wchar_t c : g.edit_text) text += static_cast<char>(c);
                    cfg::set_watermark_text(text);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }
            return 0;
        case WM_KEYDOWN:
            if (g.editing_search) {
                if (wp == VK_BACK) {
                    if (!g.search_query.empty()) g.search_query.pop_back();
                    g.settings_scroll = 0.0;
                    InvalidateRect(hwnd, nullptr, FALSE);
                } else if (wp == VK_RETURN || wp == VK_TAB) {
                    end_search_edit(hwnd);
                } else if (wp == VK_ESCAPE) {
                    g.search_query.clear();
                    g.settings_scroll = 0.0;
                    end_search_edit(hwnd);
                }
                return 0;
            }
            if (g.editing_text) {
                if (wp == VK_BACK) {
                    if (!g.edit_text.empty()) g.edit_text.pop_back();
                    std::string text;
                    for (wchar_t c : g.edit_text) text += static_cast<char>(c);
                    cfg::set_watermark_text(text);
                    InvalidateRect(hwnd, nullptr, FALSE);
                } else if (wp == VK_RETURN || wp == VK_ESCAPE) {
                    finish_text_edit(hwnd);
                }
                return 0;
            }
            break;
        case WM_KILLFOCUS:
            if (g.editing_text) finish_text_edit(hwnd);
            if (g.editing_search) end_search_edit(hwnd);
            return 0;
        case WM_CAPTURECHANGED:
            g.dragging = false;
            g.resizing = false;
            g.slider_row = -1;
            g.slider_item = -1;
            g.slider_group = -1;
            return 0;
        case WM_CLOSE:
            set_menu_open(false);
            return 0;
        case WM_DESTROY:
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool create_overlay_windows() {
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = overlay_proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"X3DInGameOverlay";
    if (!RegisterClassExW(&wc)) return false;

    WNDCLASSEXW mc{};
    mc.cbSize = sizeof(mc);
    mc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    mc.lpfnWndProc = menu_proc;
    mc.hInstance = instance;
    mc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    mc.hbrBackground = nullptr;
    mc.lpszClassName = L"X3DInGameMenu";
    if (!RegisterClassExW(&mc)) return false;

    // CS2 may still be creating its window right after injection; give it a
    // moment so the overlay can be created as a real child of the game window.
    for (int attempt = 0; attempt < 40 && !g.game_wnd; ++attempt) {
        g.game_wnd = find_game_window();
        if (g.game_wnd) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    RECT target{};
    const bool have_game = game_client_rect(target);
    if (!have_game) target = fallback_screen_rect();
    g.client_rect = target;
    g.embedded_child = have_game && g.game_wnd && IsWindow(g.game_wnd);
    const int cw = target.right - target.left;
    const int ch = target.bottom - target.top;
    g_screen_w.store(cw);
    g_screen_h.store(ch);

    // Preferred: overlay and menu are WS_CHILD windows of CS2's own window,
    // exactly like XReparentWindow on Linux, so they are literally part of the
    // game window (clipped to it, move/resize/minimize with it, never appear
    // as independent desktop windows). If no game window is available yet we
    // fall back to owned top-level popup windows.
    const DWORD overlay_style = g.embedded_child ? WS_CHILD : WS_POPUP;
    DWORD overlay_ex = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE;
    if (!g.embedded_child) overlay_ex |= WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
    const int ox = g.embedded_child ? 0 : target.left;
    const int oy = g.embedded_child ? 0 : target.top;
    g.overlay_wnd = CreateWindowExW(overlay_ex, L"X3DInGameOverlay", L"x3d overlay",
                                    overlay_style, ox, oy, cw, ch, g.game_wnd, nullptr,
                                    instance, nullptr);
    if (!g.overlay_wnd) return false;

    const MenuLayout layout = compute_layout();
    const int mw = layout.width;
    const int mh = layout.height;
    const int saved_x = cfg::menu_pos_x.load();
    const int saved_y = cfg::menu_pos_y.load();
    if (saved_x >= 0 && saved_y >= 0) {
        g.menu_rel.x = saved_x;
        g.menu_rel.y = saved_y;
    } else {
        g.menu_rel.x = std::max(0, (cw - mw) / 2);
        g.menu_rel.y = std::max(0, (ch - mh) / 2);
    }
    g.menu_rel.x = std::clamp<int>(g.menu_rel.x, 0, std::max(0, cw - mw));
    g.menu_rel.y = std::clamp<int>(g.menu_rel.y, 0, std::max(0, ch - mh));
    cfg::menu_pos_x.store(g.menu_rel.x);
    cfg::menu_pos_y.store(g.menu_rel.y);
    const DWORD menu_style = g.embedded_child ? WS_CHILD : WS_POPUP;
    DWORD menu_ex = WS_EX_NOACTIVATE | WS_EX_LAYERED;
    if (!g.embedded_child) menu_ex |= WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
    const int mx = g.embedded_child ? g.menu_rel.x : target.left + g.menu_rel.x;
    const int my = g.embedded_child ? g.menu_rel.y : target.top + g.menu_rel.y;
    const int shadow_margin = mscaled(6);
    g.menu_wnd = CreateWindowExW(menu_ex, L"X3DInGameMenu", L"x3d menu", menu_style, mx, my,
                                 mw + shadow_margin, mh + shadow_margin, g.game_wnd, nullptr,
                                 instance, nullptr);
    if (!g.menu_wnd) return false;

    ShowWindow(g.overlay_wnd, SW_SHOWNOACTIVATE);
    SetWindowPos(g.overlay_wnd, g.embedded_child ? HWND_TOP : HWND_TOPMOST, ox, oy, cw, ch,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    g.started_tick = GetTickCount64();
    if (g.menu_open) {
        while (ShowCursor(TRUE) < 0) {}
        g.cursor_visible = true;
        ClipCursor(nullptr);
        ShowWindow(g.menu_wnd, SW_SHOWNOACTIVATE);
        position_menu(true);
        BringWindowToTop(g.menu_wnd);
    }
    return true;
}
void overlay_thread() {
    init_gdi();
    for (int i = 0; i < std::min(cfg::menu_group_count(), cfg::kMaxMenuGroups); ++i) {
        g.group_expand[static_cast<std::size_t>(i)] = cfg::group_open[i].load() ? 1.0 : 0.0;
    }
    if (!create_overlay_windows()) {
        if (g.ready) SetEvent(g.ready);
        release_gdi();
        return;
    }

    Canvas canvas(1, 1);
    int fb_w = 0;
    int fb_h = 0;
    HDC screen = GetDC(nullptr);
    HDC memdc = CreateCompatibleDC(screen);
    HBITMAP dib = nullptr;
    HBITMAP old_bmp = nullptr;
    void* dib_bits = nullptr;

    auto ensure_framebuffer = [&](int w, int h) -> bool {
        if (w <= 0 || h <= 0) return false;
        if (dib && w == fb_w && h == fb_h) return true;
        if (dib) {
            if (old_bmp) SelectObject(memdc, old_bmp);
            DeleteObject(dib);
            dib = nullptr;
            old_bmp = nullptr;
            dib_bits = nullptr;
        }
        fb_w = w;
        fb_h = h;
        canvas.resize(w, h);
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        dib_bits = nullptr;
        dib = CreateDIBSection(memdc, &bmi, DIB_RGB_COLORS, &dib_bits, nullptr, 0);
        if (!dib) return false;
        old_bmp = static_cast<HBITMAP>(SelectObject(memdc, dib));
        return true;
    };

    ensure_framebuffer(g.client_rect.right - g.client_rect.left,
                       g.client_rect.bottom - g.client_rect.top);
    RECT active_rect = g.client_rect;
    HWND owner_set = nullptr;

    auto sync_game_rect = [&]() {
        if (!g.game_wnd || !IsWindow(g.game_wnd)) {
            g.game_wnd = find_game_window();
        }
        if (!g.embedded_child && g.game_wnd && IsWindow(g.game_wnd) && g.overlay_wnd &&
            g.menu_wnd) {
            // The game window showed up after injection: convert the popup
            // fallbacks into real WS_CHILD windows of the game window.
            auto make_child = [](HWND hwnd, bool remove_topmost) {
                LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
                style = (style & ~static_cast<LONG_PTR>(WS_POPUP)) | WS_CHILD;
                SetWindowLongPtrW(hwnd, GWL_STYLE, style);
                if (remove_topmost) {
                    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
                    ex &= ~static_cast<LONG_PTR>(WS_EX_TOPMOST | WS_EX_TOOLWINDOW);
                    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex);
                }
                SetParent(hwnd, g.game_wnd);
                SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
            };
            make_child(g.overlay_wnd, true);
            make_child(g.menu_wnd, true);
            g.embedded_child = true;
            owner_set = nullptr;
            g.menu_rgn_valid = false;
            active_rect = RECT{0, 0, 0, 0};
        }
        if (!g.game_wnd || !IsWindow(g.game_wnd)) {
            // The game window is gone: never leave an independent fullscreen
            // overlay behind on the desktop.
            if (!g.minimized_hidden) {
                g.minimized_hidden = true;
                ShowWindow(g.menu_wnd, SW_HIDE);
                ShowWindow(g.overlay_wnd, SW_HIDE);
            }
            return;
        }
        if (owner_set != g.game_wnd) {
            if (g.embedded_child) {
                SetParent(g.overlay_wnd, g.game_wnd);
                SetParent(g.menu_wnd, g.game_wnd);
            } else {
                SetWindowLongPtrW(g.overlay_wnd, GWLP_HWNDPARENT,
                                  reinterpret_cast<LONG_PTR>(g.game_wnd));
                SetWindowLongPtrW(g.menu_wnd, GWLP_HWNDPARENT,
                                  reinterpret_cast<LONG_PTR>(g.game_wnd));
            }
            owner_set = g.game_wnd;
        }
        if (IsIconic(g.game_wnd) || !IsWindowVisible(g.game_wnd)) {
            if (!g.minimized_hidden) {
                g.minimized_hidden = true;
                ShowWindow(g.menu_wnd, SW_HIDE);
                ShowWindow(g.overlay_wnd, SW_HIDE);
            }
            return;
        }
        if (g.minimized_hidden) {
            g.minimized_hidden = false;
            ShowWindow(g.overlay_wnd, SW_SHOWNOACTIVATE);
            if (g.menu_open) ShowWindow(g.menu_wnd, SW_SHOWNOACTIVATE);
        }
        RECT target{};
        if (!game_client_rect(target)) return;
        const int w = target.right - target.left;
        const int h = target.bottom - target.top;
        if (w <= 0 || h <= 0) return;
        const bool changed = target.left != active_rect.left || target.top != active_rect.top ||
                             target.right != active_rect.right ||
                             target.bottom != active_rect.bottom ||
                             w != fb_w || h != fb_h;
        if (!changed) return;
        active_rect = target;
        g.client_rect = target;
        g_screen_w.store(w);
        g_screen_h.store(h);
        ensure_framebuffer(w, h);
        const int ox = g.embedded_child ? 0 : target.left;
        const int oy = g.embedded_child ? 0 : target.top;
        SetWindowPos(g.overlay_wnd, g.embedded_child ? HWND_TOP : HWND_TOPMOST, ox, oy, w, h,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        if (g.menu_wnd) {
            clamp_menu_to_client();
            position_menu(g.menu_open);
        }
    };

    bool prev_insert = false;
    bool prev_esc = false;
    bool prev_down = false;
    bool prev_up = false;
    bool prev_enter = false;
    auto last_render = std::chrono::steady_clock::now();
    auto last_menu_paint = last_render;
    auto last_clip = last_render;
    auto last_anim = last_render;
    OverlayFrame last_frame;
    bool last_menu_open = g.menu_open;

    if (g.ready) SetEvent(g.ready);

    bool prev_end = false;
    while (g.running.load() && !cfg::panic.load()) {
        sync_game_rect();
        const auto loop_now = std::chrono::steady_clock::now();
        const double anim_dt = std::chrono::duration<double>(loop_now - last_anim).count();
        last_anim = loop_now;
        update_group_animations(anim_dt);
        update_input_hooks();

        // Global hotkeys: INSERT toggles the menu, ESC closes it. Suppressed
        // while typing in the search field or the watermark text editor.
        const bool editing = g.editing_text || g.editing_search;
        const bool insert_down = (GetAsyncKeyState(VK_INSERT) & 0x8000) != 0;
        if (!editing && insert_down && !prev_insert) set_menu_open(!g.menu_open);
        prev_insert = insert_down;
        const bool esc_down = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
        if (!editing && esc_down && !prev_esc && g.menu_open) set_menu_open(false);
        prev_esc = esc_down;
        const bool end_down = (GetAsyncKeyState(VK_END) & 0x8000) != 0;
        if (!editing && end_down && !prev_end) cfg::panic.store(true);
        prev_end = end_down;

        // Menu navigation: Up/Down switch sections, Enter activates hovered row.
        const bool up_down_key = (GetAsyncKeyState(VK_UP) & 0x8000) != 0;
        const bool down_down_key = (GetAsyncKeyState(VK_DOWN) & 0x8000) != 0;
        const bool enter_down = (GetAsyncKeyState(VK_RETURN) & 0x8000) != 0;
        if (!editing && g.menu_open) {
            if (up_down_key && !prev_up) {
                select_menu_tab((cfg::current_tab() + cfg::kTabCount - 1) % cfg::kTabCount);
            }
            if (down_down_key && !prev_down) {
                select_menu_tab((cfg::current_tab() + 1) % cfg::kTabCount);
            }
            if (enter_down && !prev_enter && g.hover_row >= 0) {
                const MenuLayout layout = compute_layout();
                const int row = g.hover_row;
                if (row < static_cast<int>(layout.row_items.size())) {
                    const int item_index = layout.row_items[static_cast<std::size_t>(row)];
                    std::vector<cfg::MenuItem> items = cfg::menu_items();
                    if (item_index >= 0 && item_index < static_cast<int>(items.size())) {
                        const cfg::MenuItem& item =
                            items[static_cast<std::size_t>(item_index)];
                        const bool is_header =
                            row < static_cast<int>(layout.row_header.size()) &&
                            layout.row_header[static_cast<std::size_t>(row)] != 0;
                        if (is_header) {
                            const int gid = layout.row_group[static_cast<std::size_t>(row)];
                            const bool opening = !cfg::group_open[gid].load();
                            if (opening && cfg::section_collapse.load()) {
                                for (const cfg::TabGroupRef& tref :
                                     cfg::tab_groups(cfg::current_tab())) {
                                    if (tref.header_index < 0 ||
                                        tref.header_index >= static_cast<int>(items.size())) {
                                        continue;
                                    }
                                    const int ogid =
                                        items[static_cast<std::size_t>(tref.header_index)]
                                            .group_index;
                                    if (ogid >= 0 && ogid != gid) {
                                        cfg::group_open[ogid].store(false);
                                    }
                                }
                            }
                            cfg::group_open[gid].store(opening);
                        } else if (item.kind == cfg::ItemKind::Action) {
                            handle_action_row(item.label ? item.label : "");
                        } else if (item.kind == cfg::ItemKind::Text) {
                            begin_text_edit(g.menu_wnd, item_index);
                        } else if (cfg::row_is_slider(item)) {
                            const double frac = cfg::item_slider_fraction(item);
                            const double step =
                                (item.kind == cfg::ItemKind::Range && item.choice &&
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
                        if (g.menu_wnd) InvalidateRect(g.menu_wnd, nullptr, FALSE);
                    }
                }
            }
        }
        prev_up = up_down_key;
        prev_down = down_down_key;
        prev_enter = enter_down;

        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                g.running.store(false);
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        const auto now = std::chrono::steady_clock::now();
        if (g.menu_open && now - last_clip >= std::chrono::milliseconds(100)) {
            last_clip = now;
            ClipCursor(nullptr);
        }
        if (now - last_render >= std::chrono::milliseconds(16)) {
            last_render = now;
            OverlayFrame frame;
            {
                std::lock_guard<std::mutex> lock(g.mutex);
                frame = g.frame;
            }
            // Real CS2 FPS only (CGlobalVarsBase frame counter); when the game
            // value is unavailable fps stays -1 and HUD shows N/A.
            frame.fps = frame.game_fps > 0.0f
                            ? static_cast<int>(std::lround(frame.game_fps))
                            : -1;
            last_frame = frame;

            if (dib && dib_bits && memdc && screen && fb_w > 0 && fb_h > 0) {
                canvas.clear();
                draw_overlay_canvas(canvas, frame);
                std::memcpy(dib_bits, canvas.data(),
                            static_cast<std::size_t>(fb_w) * fb_h * sizeof(uint32_t));
                GdiFlush();
                POINT src{0, 0};
                POINT dst{active_rect.left, active_rect.top};
                POINT* dst_ptr = g.embedded_child ? nullptr : &dst;
                SIZE size{fb_w, fb_h};
                BLENDFUNCTION blend{};
                blend.BlendOp = AC_SRC_OVER;
                blend.SourceConstantAlpha = 255;
                blend.AlphaFormat = AC_SRC_ALPHA;
                UpdateLayeredWindow(g.overlay_wnd, screen, dst_ptr, &size, memdc, &src, 0,
                                    &blend, ULW_ALPHA);
            }

            if (g.menu_open) {
                InvalidateRect(g.menu_wnd, nullptr, FALSE);
            }
        }

        // Keep both windows glued to the game client area above CS2.
        if (now - last_menu_paint >= std::chrono::milliseconds(500)) {
            last_menu_paint = now;
            apply_blur_windows();
            if (g.overlay_wnd && IsWindow(g.overlay_wnd) && !g.minimized_hidden) {
                const int w = active_rect.right - active_rect.left;
                const int h = active_rect.bottom - active_rect.top;
                const int ox = g.embedded_child ? 0 : active_rect.left;
                const int oy = g.embedded_child ? 0 : active_rect.top;
                SetWindowPos(g.overlay_wnd, g.embedded_child ? HWND_TOP : HWND_TOPMOST, ox, oy,
                             w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
            }
            if (g.menu_open && g.menu_wnd && !g.minimized_hidden) {
                position_menu(true);
            }
            if (g.menu_open != last_menu_open) {
                last_menu_open = g.menu_open;
                InvalidateRect(g.menu_wnd, nullptr, FALSE);
            }
        }

        (void)last_frame;
        (void)prev_down;
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }

    uninstall_input_hooks();
    g.input_blocked.store(false);
    if (g.menu_wnd && GetCapture() == g.menu_wnd) ReleaseCapture();
    if (g.cursor_visible) {
        while (ShowCursor(FALSE) >= 0) {}
        g.cursor_visible = false;
    }
    if (dib) {
        if (old_bmp) SelectObject(memdc, old_bmp);
        DeleteObject(dib);
    }
    if (memdc) DeleteDC(memdc);
    if (screen) ReleaseDC(nullptr, screen);
    if (g.menu_wnd) DestroyWindow(g.menu_wnd);
    if (g.overlay_wnd) DestroyWindow(g.overlay_wnd);
    release_gdi();
}
} // namespace

bool initialize_overlay() {
    if (g.running.load()) return true;
    g.running.store(true);
    g.menu_open = true;
    g.frame_dirty = false;
    g.ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g.worker = new std::thread(overlay_thread);
    if (g.ready) {
        WaitForSingleObject(g.ready, 4000);
        CloseHandle(g.ready);
        g.ready = nullptr;
    }
    const bool ok = g.overlay_wnd != nullptr;
    if (!ok && g.worker) {
        if (g.worker->joinable()) {
            g.running.store(false);
            g.worker->join();
        }
        delete g.worker;
        g.worker = nullptr;
    }
    return ok;
}

void render_frame(const OverlayFrame& frame) {
    std::lock_guard<std::mutex> lock(g.mutex);
    g.frame = frame;
    g.frame_dirty = true;
}

void screen_size(int& width, int& height) {
    width = g_screen_w.load();
    height = g_screen_h.load();
}

void shutdown_overlay() {
    if (!g.running.exchange(false)) return;
    if (g.worker) {
        if (g.worker->joinable()) g.worker->join();
        delete g.worker;
        g.worker = nullptr;
    }
    g.overlay_wnd = nullptr;
    g.menu_wnd = nullptr;
    g_screen_w.store(0);
    g_screen_h.store(0);
}

} // namespace render

#endif // _WIN32
