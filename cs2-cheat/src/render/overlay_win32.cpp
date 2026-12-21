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
    std::array<double, cfg::kMaxUiCards> card_ease{};
    int hover_card = -1;
    int hover_toggle_card = -1;
    int hover_plus_card = -1;
    int slider_card = -1;
    int slider_option = -1;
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
    RECT search{};
    RECT section_header{};
    RECT settings_view{}; // scrolling card viewport
    RECT footer{};
    std::vector<RECT> tabs;
    std::vector<int> filtered_cards;

    struct CardLayout {
        RECT rect{};          // window x, content-relative y
        int card_index = -1;
        int filtered_index = -1;
        bool expanded = false;
        double ease = 0.0;
        bool enabled = false;
        bool locked = false;
        double options_h = 0.0;
    };
    std::vector<CardLayout> cards;

    int width = 0;
    int height = 0;
    int footer_y = 0;
    int min_w = 0;
    int min_h = 0;
    int row_h = 0;
    double max_scroll = 0.0;
};

double ease_out_cubic(double t) {
    t = std::clamp(t, 0.0, 1.0);
    const double inv = 1.0 - t;
    return 1.0 - inv * inv * inv;
}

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

bool card_matches_search(const cfg::UiCard& card, const std::string& needle) {
    if (needle.empty()) return true;
    if (card.title && lower_ascii(card.title).find(needle) != std::string::npos) return true;
    if (card.desc && lower_ascii(card.desc).find(needle) != std::string::npos) return true;
    if (card.id && lower_ascii(card.id).find(needle) != std::string::npos) return true;
    for (const cfg::MenuItem& item : card.options) {
        if (item_matches_search(item, needle)) return true;
    }
    return false;
}

constexpr int kWinCardRowH = 38;
constexpr int kWinCardOptH = 24;
constexpr int kWinCardOptTop = 6;
constexpr int kWinCardGap = 4;

MenuLayout compute_layout() {
    MenuLayout layout;
    const int header_h = mscaled(40);
    const int rail_w = mscaled(136);
    const int footer_h = mscaled(30);
    const int min_w = std::max(scaled(520), mscaled(520));
    const int min_h = std::max(scaled(380), mscaled(380));
    layout.min_w = min_w;
    layout.min_h = min_h;
    int w = cfg::menu_w.load() > 0 ? cfg::menu_w.load() : mscaled(860);
    int h = cfg::menu_h.load() > 0 ? cfg::menu_h.load() : mscaled(560);
    w = std::max(w, min_w);
    h = std::max(h, min_h);
    const int client_w = g.client_rect.right - g.client_rect.left;
    const int client_h = g.client_rect.bottom - g.client_rect.top;
    if (client_w > 0) w = std::min(w, std::max(min_w, client_w));
    if (client_h > 0) h = std::min(h, std::max(min_h, client_h));
    layout.width = w;
    layout.height = h;
    layout.title_rect = RECT{0, 0, w, header_h};
    layout.close_rect = RECT{w - mscaled(32), 0, w, header_h};
    layout.panic_rect = RECT{w - mscaled(32) - mscaled(72), (header_h - mscaled(24)) / 2,
                             w - mscaled(32) - mscaled(8),
                             (header_h - mscaled(24)) / 2 + mscaled(24)};
    layout.rail = RECT{0, header_h, rail_w, h};
    layout.footer_y = h - footer_h;
    layout.footer = RECT{0, layout.footer_y, w, h};

    const int tab_x = mscaled(8), tab_w = rail_w - mscaled(16), tab_h = mscaled(34),
              tab_gap = mscaled(3);
    int tab_y = header_h + mscaled(12);
    for (int i = 0; i < cfg::kUiTabCount; ++i) {
        layout.tabs.push_back(RECT{tab_x, tab_y, tab_x + tab_w, tab_y + tab_h});
        tab_y += tab_h + tab_gap;
    }

    const int pad = mscaled(12);
    const int main_x = rail_w;
    layout.search = RECT{main_x + pad, header_h + mscaled(8), w - pad, header_h + mscaled(36)};
    layout.section_header = RECT{main_x + pad, layout.search.bottom + mscaled(4), w - pad,
                                 layout.search.bottom + mscaled(4) + mscaled(22)};
    const int content_y = layout.section_header.bottom + mscaled(4);
    layout.settings_view = RECT{main_x + pad, content_y, w - pad,
                                std::max(content_y + mscaled(40), layout.footer_y - mscaled(6))};
    layout.row_h = mscaled(kWinCardRowH);
    layout.cards.clear();
    layout.filtered_cards.clear();

    const std::string needle = lower_ascii(narrow_ascii(g.search_query));
    const std::vector<cfg::UiCard> all_cards = cfg::ui_cards();
    for (std::size_t i = 0; i < all_cards.size(); ++i) {
        if (all_cards[i].tab != cfg::current_tab()) continue;
        if (!card_matches_search(all_cards[i], needle)) continue;
        layout.filtered_cards.push_back(static_cast<int>(i));
    }

    double y = 0.0;
    for (std::size_t fi = 0; fi < layout.filtered_cards.size(); ++fi) {
        const int ci = layout.filtered_cards[fi];
        if (ci < 0 || ci >= static_cast<int>(all_cards.size())) continue;
        const cfg::UiCard& card = all_cards[static_cast<std::size_t>(ci)];
        const bool locked = card.locked_reason != nullptr && *card.locked_reason != '\0';
        const bool enabled = card.toggle != nullptr && card.toggle->load();
        const bool target_open = !locked && !card.options.empty() &&
                                 ci < cfg::kMaxUiCards && cfg::ui_card_open[ci].load();
        const double e = target_open
                             ? (ci < cfg::kMaxUiCards ? std::clamp(g.card_ease[static_cast<std::size_t>(ci)], 0.0, 1.0) : 1.0)
                             : 0.0;
        const double options_h = mscaled(kWinCardOptTop) +
                                 static_cast<double>(card.options.size()) * mscaled(kWinCardOptH) +
                                 mscaled(4);
        const double card_h = static_cast<double>(layout.row_h) + e * options_h;
        MenuLayout::CardLayout cl;
        cl.card_index = ci;
        cl.filtered_index = static_cast<int>(fi);
        cl.expanded = target_open;
        cl.ease = e;
        cl.enabled = enabled;
        cl.locked = locked;
        cl.options_h = options_h;
        cl.rect = RECT{layout.settings_view.left, static_cast<LONG>(std::lround(y)),
                       layout.settings_view.right, static_cast<LONG>(std::lround(y + card_h))};
        layout.cards.push_back(cl);
        y += card_h + mscaled(kWinCardGap);
    }
    const double content_bottom = layout.cards.empty() ? 0.0 : y - mscaled(kWinCardGap);
    layout.max_scroll = std::max(0.0, content_bottom - (layout.settings_view.bottom - layout.settings_view.top) + mscaled(4));
    return layout;
}

RECT close_rect() {
    const int w = scaled(kMenuW);
    return RECT{w - scaled(32), 0, w, scaled(40)};
}

int hit_menu_tab_rects(const MenuLayout& layout, POINT pt) {
    for (std::size_t i = 0; i < layout.tabs.size(); ++i) {
        if (PtInRect(&layout.tabs[i], pt)) return static_cast<int>(i);
    }
    return -1;
}

// Card geometry (window coordinates; y already scrolled).
RECT win_card_row_rect(const MenuLayout& layout, const MenuLayout::CardLayout& cl) {
    const int scroll = static_cast<int>(std::lround(g.settings_scroll));
    const int top = layout.settings_view.top + cl.rect.top - scroll;
    return RECT{cl.rect.left, top, cl.rect.right, top + layout.row_h};
}

RECT win_card_toggle_rect(const MenuLayout& layout, const MenuLayout::CardLayout& cl) {
    const RECT row = win_card_row_rect(layout, cl);
    const int w = mscaled(48), h = mscaled(20);
    const int cy = (row.top + row.bottom) / 2;
    return RECT{row.left + mscaled(10), cy - h / 2, row.left + mscaled(10) + w, cy - h / 2 + h};
}

RECT win_card_plus_rect(const MenuLayout& layout, const MenuLayout::CardLayout& cl) {
    const RECT row = win_card_row_rect(layout, cl);
    const int s = mscaled(22);
    const int cy = (row.top + row.bottom) / 2;
    return RECT{row.right - mscaled(10) - s, cy - s / 2, row.right - mscaled(10), cy - s / 2 + s};
}

RECT win_card_option_rect(const MenuLayout& layout, const MenuLayout::CardLayout& cl, int oi) {
    const int scroll = static_cast<int>(std::lround(g.settings_scroll));
    const int top = layout.settings_view.top + cl.rect.top - scroll + layout.row_h +
                    mscaled(kWinCardOptTop) + oi * mscaled(kWinCardOptH);
    return RECT{cl.rect.left + mscaled(12), top, cl.rect.right - mscaled(12),
                top + mscaled(kWinCardOptH)};
}

bool win_card_option_slider_geometry(const MenuLayout& layout, const MenuLayout::CardLayout& cl,
                                     int oi, int& track_x, int& track_w) {
    const RECT rr = win_card_option_rect(layout, cl, oi);
    const int row_w = rr.right - rr.left;
    const int label_gap = std::min(static_cast<int>(row_w * 0.46), mscaled(128));
    const int val_w = mscaled(48);
    track_x = rr.left + label_gap;
    track_w = std::max(mscaled(18), row_w - label_gap - val_w - mscaled(8));
    return track_w > 1;
}

const MenuLayout::CardLayout* win_card_at(const MenuLayout& layout, POINT pt) {
    if (!PtInRect(&layout.settings_view, pt)) return nullptr;
    const double cy = static_cast<double>(pt.y - layout.settings_view.top) + g.settings_scroll;
    for (const MenuLayout::CardLayout& cl : layout.cards) {
        if (pt.x >= cl.rect.left && pt.x < cl.rect.right && cy >= cl.rect.top &&
            cy < cl.rect.bottom) {
            return &cl;
        }
    }
    return nullptr;
}

bool win_option_at(const MenuLayout& layout, POINT pt, const MenuLayout::CardLayout*& out_card,
                   int& out_opt) {
    const MenuLayout::CardLayout* cl = win_card_at(layout, pt);
    if (!cl || cl->locked || cl->ease <= 0.01) return false;
    const auto all_cards = cfg::ui_cards();
    if (cl->card_index < 0 || cl->card_index >= static_cast<int>(all_cards.size())) return false;
    const cfg::UiCard& card = all_cards[static_cast<std::size_t>(cl->card_index)];
    for (int oi = 0; oi < static_cast<int>(card.options.size()); ++oi) {
        const RECT rr = win_card_option_rect(layout, *cl, oi);
        if (PtInRect(&rr, pt)) {
            out_card = cl;
            out_opt = oi;
            return true;
        }
    }
    return false;
}

void win_toggle_card_checked(int card_index) {
    const auto all_cards = cfg::ui_cards();
    if (card_index < 0 || card_index >= static_cast<int>(all_cards.size())) return;
    const cfg::UiCard& card = all_cards[static_cast<std::size_t>(card_index)];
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

std::wstring win_dash_or(const std::string& value) {
    return value.empty() ? std::wstring(L"—") : widen(value);
}

void draw_menu(HDC dc, int width, int height, const OverlayFrame& frame, int row_offset_y) {
    refresh_accent();
    create_fonts();
    const MenuLayout layout = compute_layout();
    const int header_h = mscaled(40);
    (void)row_offset_y;
    (void)width;
    (void)height;
    const std::uint64_t now_ms = GetTickCount64();
    const bool panic_armed = g.panic_armed_until > now_ms;

    RECT full{0, 0, layout.width, layout.height};
    fill_solid(dc, 0, 0, layout.width, layout.height, RGB(7, 4, 10));
    if (cfg::menu_scanlines.load()) {
        const int scan = std::clamp(cfg::scanline_intensity.load(), 0, 100);
        if (scan > 0) {
            HBRUSH sb = CreateSolidBrush(RGB(8 + scan * 14 / 100, 5, 8));
            for (int y = 0; y < layout.height; y += 3) {
                RECT line{0, y, layout.width, y + 1};
                FillRect(dc, &line, sb);
            }
            DeleteObject(sb);
        }
    }

    // Narrow rail.
    fill_solid(dc, layout.rail.left, layout.rail.top, layout.rail.right - layout.rail.left,
               layout.rail.bottom - layout.rail.top, RGB(14, 8, 10));
    fill_solid(dc, layout.rail.right - 1, header_h, 1, layout.height - header_h,
               RGB(58, 15, 18));

    // Rounded outer border (4-6 px radius look).
    {
        const int rr = std::clamp(mscaled(5), mscaled(4), mscaled(6));
        HGDIOBJ old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(kRed.r, kRed.g, kRed.b));
        HGDIOBJ old_pen = SelectObject(dc, pen);
        RoundRect(dc, 0, 0, layout.width, layout.height, rr * 2, rr * 2);
        SelectObject(dc, old_pen);
        SelectObject(dc, old_brush);
        DeleteObject(pen);
    }

    // Top bar: one line status.
    fill_solid(dc, 0, 0, layout.width, header_h, RGB(16, 8, 10));
    fill_solid(dc, 0, header_h - 1, layout.width, 1, RGB(58, 15, 18));
    SetBkMode(dc, TRANSPARENT);
    {
        const bool connected = frame.has_local && frame.pid > 0;
        std::string fps = frame.fps > 0 ? std::to_string(frame.fps) : std::string();
        std::string ping = frame.ping > 0 ? std::to_string(frame.ping) + "ms" : std::string();
        std::string build = cfg::kVersion;
        if (!build.empty() && (build[0] == 'v' || build[0] == 'V')) build.erase(0, 1);
        const std::wstring brand = L"x3d://cs2";
        std::wstring tail = L" | ";
        tail += connected ? L"CONNECTED" : L"WAITING";
        tail += L" | FPS: " + win_dash_or(fps);
        tail += L" | PING: " + win_dash_or(ping);
        tail += L" | BUILD " + widen(build);
        SelectObject(dc, g_font_bold);
        SetTextColor(dc, RGB(kRedBright.r, kRedBright.g, kRedBright.b));
        RECT br{mscaled(12), 0, layout.panic_rect.left - mscaled(8), header_h};
        DrawTextW(dc, brand.c_str(), -1, &br, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SIZE bs{};
        GetTextExtentPoint32W(dc, brand.c_str(), static_cast<int>(brand.size()), &bs);
        SelectObject(dc, g_font_header);
        SetTextColor(dc, connected ? RGB(kWhite.r, kWhite.g, kWhite.b) : RGB(kDim.r, kDim.g, kDim.b));
        RECT tr{br.left + bs.cx + mscaled(2), 0, layout.panic_rect.left - mscaled(8), header_h};
        DrawTextW(dc, tail.c_str(), -1, &tr,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    // PANIC + [X].
    {
        RECT pb = layout.panic_rect;
        if (g.hover_panic || panic_armed) frame_glow(dc, pb, 1);
        fill_round_rect(dc, pb, mscaled(4),
                        g.hover_panic ? RGB(kRed.r, kRed.g, kRed.b) : RGB(44, 10, 14),
                        RGB(kRed.r, kRed.g, kRed.b));
        SelectObject(dc, g_font_header);
        SetTextColor(dc, g.hover_panic ? RGB(7, 4, 10)
                                       : RGB(kRedBright.r, kRedBright.g, kRedBright.b));
        DrawTextW(dc, panic_armed ? L"CONFIRM" : L"PANIC", -1, &pb,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    {
        RECT cb = layout.close_rect;
        if (g.hover_close) {
            fill_round_rect(dc, cb, mscaled(4), RGB(kRed.r, kRed.g, kRed.b),
                            RGB(kRed.r, kRed.g, kRed.b));
        }
        SelectObject(dc, g_font_header);
        SetTextColor(dc, g.hover_close ? RGB(7, 4, 10)
                                       : RGB(kWhite.r, kWhite.g, kWhite.b));
        DrawTextW(dc, L"[X]", -1, &cb, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // Rail tabs (01 VISION .. 06 CUSTOM).
    {
        const cfg::MenuTabInfo* tabs = cfg::ui_tabs();
        for (int i = 0; i < static_cast<int>(layout.tabs.size()); ++i) {
            const RECT tr = layout.tabs[static_cast<std::size_t>(i)];
            const bool active = i == cfg::current_tab();
            const bool hover = i == g.hover_tab;
            if (active) {
                fill_round_rect(dc, tr, mscaled(4), RGB(kRed.r, kRed.g, kRed.b),
                                RGB(kRed.r, kRed.g, kRed.b));
            } else if (hover) {
                fill_round_rect(dc, tr, mscaled(4), RGB(26, 10, 12), RGB(58, 15, 18));
            }
            RECT tag{tr.left + mscaled(10), tr.top, tr.left + mscaled(30), tr.bottom};
            SelectObject(dc, g_font_tiny);
            SetTextColor(dc, active ? RGB(7, 4, 10) : RGB(kDim.r, kDim.g, kDim.b));
            DrawTextW(dc, widen(tabs[i].tag).c_str(), -1, &tag,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            RECT lab{tr.left + mscaled(30), tr.top, tr.right - mscaled(4), tr.bottom};
            SelectObject(dc, g_font_header);
            SetTextColor(dc, active ? RGB(7, 4, 10) : RGB(kWhite.r, kWhite.g, kWhite.b));
            DrawTextW(dc, widen(tabs[i].label).c_str(), -1, &lab,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }
        std::string ver = cfg::kVersion;
        if (!ver.empty() && (ver[0] == 'v' || ver[0] == 'V')) ver.erase(0, 1);
        SelectObject(dc, g_font_tiny);
        SetTextColor(dc, RGB(kDim.r, kDim.g, kDim.b));
        RECT vr{layout.rail.left + mscaled(10), layout.footer_y - mscaled(34),
                layout.rail.right - mscaled(6), layout.footer_y - mscaled(20)};
        DrawTextW(dc, (L"x3d " + widen(ver)).c_str(), -1, &vr,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        std::string off = frame.offsets_time.empty() ? std::string("offsets —")
                                                     : "offsets " + frame.offsets_time.substr(0, 10);
        RECT orr{layout.rail.left + mscaled(10), layout.footer_y - mscaled(20),
                 layout.rail.right - mscaled(6), layout.footer_y - mscaled(6)};
        DrawTextW(dc, widen(off).c_str(), -1, &orr,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    // Search bar.
    {
        const RECT sr = layout.search;
        fill_round_rect(dc, sr, mscaled(4), g.editing_search ? RGB(22, 9, 11) : RGB(14, 7, 9),
                        g.editing_search ? RGB(kRedBright.r, kRedBright.g, kRedBright.b)
                                         : RGB(58, 15, 18));
        std::wstring shown;
        bool placeholder = false;
        if (g.editing_search) {
            shown = L"> " + g.search_query;
            if (std::fmod(GetTickCount64() * 0.001, 1.05) < 0.55) shown += L"_";
        } else if (!g.search_query.empty()) {
            shown = L"> " + g.search_query;
        } else {
            shown = L"> search...";
            placeholder = true;
        }
        SelectObject(dc, g_font_small);
        SetTextColor(dc, placeholder ? RGB(kDim.r, kDim.g, kDim.b)
                                     : RGB(kWhite.r, kWhite.g, kWhite.b));
        RECT txt{sr.left + mscaled(10), sr.top, sr.right - mscaled(8), sr.bottom};
        DrawTextW(dc, shown.c_str(), -1, &txt, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }

    // Section line: > VISION    N MODULES · M ACTIVE
    {
        const RECT sh = layout.section_header;
        const cfg::MenuTabInfo& tab_info = cfg::ui_tabs()[cfg::current_tab()];
        SelectObject(dc, g_font_header);
        SetTextColor(dc, RGB(kRedBright.r, kRedBright.g, kRedBright.b));
        RECT lr{sh.left, sh.top, sh.right - mscaled(150), sh.bottom};
        DrawTextW(dc, (L"> " + widen(tab_info.label)).c_str(), -1, &lr,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        const auto all_cards = cfg::ui_cards();
        int active_count = 0;
        for (const int ci : layout.filtered_cards) {
            if (ci < 0 || ci >= static_cast<int>(all_cards.size())) continue;
            const cfg::UiCard& c = all_cards[static_cast<std::size_t>(ci)];
            if (c.toggle != nullptr && c.toggle->load()) ++active_count;
        }
        const std::wstring meta = widen(
            std::to_string(layout.filtered_cards.size()) +
            (layout.filtered_cards.size() == 1 ? " MODULE · " : " MODULES · ") +
            std::to_string(active_count) + " ACTIVE");
        SelectObject(dc, g_font_tiny);
        SetTextColor(dc, RGB(kDim.r, kDim.g, kDim.b));
        RECT mr{sh.right - mscaled(190), sh.top, sh.right, sh.bottom};
        DrawTextW(dc, meta.c_str(), -1, &mr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }

    // Card list.
    const RECT sv = layout.settings_view;
    {
        const int saved = SaveDC(dc);
        IntersectClipRect(dc, sv.left, sv.top, sv.right, sv.bottom);
        const auto all_cards = cfg::ui_cards();
        const int scroll = static_cast<int>(std::lround(g.settings_scroll));
        if (layout.cards.empty()) {
            SelectObject(dc, g_font_small);
            SetTextColor(dc, RGB(kDim.r, kDim.g, kDim.b));
            const std::wstring msg = g.search_query.empty()
                                         ? L"> NO MODULES ON THIS TAB"
                                         : L"> NO SIGNAL — no modules match";
            RECT mr{sv.left + mscaled(4), sv.top + mscaled(12), sv.right, sv.top + mscaled(36)};
            DrawTextW(dc, msg.c_str(), -1, &mr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }
        for (const MenuLayout::CardLayout& cl : layout.cards) {
            if (cl.card_index < 0 || cl.card_index >= static_cast<int>(all_cards.size())) continue;
            const cfg::UiCard& card = all_cards[static_cast<std::size_t>(cl.card_index)];
            const int scroll_i = scroll;
            const int top = sv.top + cl.rect.top - scroll_i;
            const int bottom = top + static_cast<int>(cl.rect.bottom - cl.rect.top);
            if (bottom < sv.top || top > sv.bottom) continue;
            const bool hovered = g.hover_card == cl.filtered_index;
            const bool open = cl.ease > 0.01;
            const RECT row{cl.rect.left, top, cl.rect.right, top + layout.row_h};
            if (open) {
                const RECT card_rc{cl.rect.left, top, cl.rect.right, bottom};
                fill_round_rect(dc, card_rc, mscaled(4), RGB(12, 6, 8), RGB(26, 10, 14));
            }
            if (hovered) {
                fill_round_rect(dc, row, mscaled(4), RGB(26, 10, 12), RGB(26, 10, 12));
            }
            if (cl.enabled && !cl.locked) {
                fill_solid(dc, row.left, row.top + mscaled(8), mscaled(2),
                           std::max(1, layout.row_h - mscaled(16)), RGB(kRed.r, kRed.g, kRed.b));
            }
            const RECT toggle = win_card_toggle_rect(layout, cl);
            {
                const bool on = cl.enabled;
                fill_round_rect(dc, toggle, mscaled(3),
                                on ? RGB(44, 12, 16) : RGB(14, 7, 9),
                                on ? RGB(kRed.r, kRed.g, kRed.b) : RGB(90, 24, 30));
                SelectObject(dc, g_font_tiny);
                SetTextColor(dc, on ? RGB(kRedBright.r, kRedBright.g, kRedBright.b)
                                    : RGB(kDim.r, kDim.g, kDim.b));
                DrawTextW(dc, on ? L"[ ON ]" : L"[OFF]", -1, const_cast<RECT*>(&toggle),
                          DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }
            const RECT plus = win_card_plus_rect(layout, cl);
            const Rgb title_col = cl.locked ? Rgb{176, 140, 144}
                                            : (cl.enabled
                                                   ? (open ? kRedBright
                                                           : Rgb{255, 217, 219})
                                                   : Rgb{176, 140, 144});
            SelectObject(dc, g_font_header);
            SetTextColor(dc, RGB(title_col.r, title_col.g, title_col.b));
            RECT trc{toggle.right + mscaled(10), row.top,
                     (cl.locked || card.options.empty()) ? row.right - mscaled(10)
                                                         : plus.left - mscaled(8),
                     row.bottom};
            DrawTextW(dc, widen(card.title ? card.title : "").c_str(), -1, &trc,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            if (!cl.locked && !card.options.empty()) {
                const bool plus_hover = g.hover_plus_card == cl.filtered_index;
                fill_round_rect(dc, plus, mscaled(3),
                                open ? RGB(44, 12, 16)
                                     : (plus_hover ? RGB(26, 10, 12) : RGB(14, 7, 9)),
                                (open || plus_hover) ? RGB(kRed.r, kRed.g, kRed.b)
                                                     : RGB(90, 24, 30));
                SelectObject(dc, g_font_header);
                SetTextColor(dc, (open || plus_hover) ? RGB(kRedBright.r, kRedBright.g, kRedBright.b)
                                                      : RGB(kWhite.r, kWhite.g, kWhite.b));
                DrawTextW(dc, open ? L"−" : L"+", -1, const_cast<RECT*>(&plus),
                          DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }
            fill_solid(dc, row.left + mscaled(10), row.bottom - 1,
                       std::max(1, static_cast<int>(row.right - row.left) - mscaled(20)), 1,
                       RGB(40, 14, 18));
            if (cl.ease <= 0.01) continue;

            const int clip_top = std::max<int>(static_cast<int>(sv.top) + 2, row.bottom);
            const int clip_bottom = std::min<int>(static_cast<int>(sv.bottom) - 2, bottom);
            if (clip_bottom <= clip_top) continue;
            const int card_saved = SaveDC(dc);
            IntersectClipRect(dc, sv.left + 2, clip_top, sv.right - 2, clip_bottom);
            const bool dimmed = !cl.enabled;
            for (int oi = 0; oi < static_cast<int>(card.options.size()); ++oi) {
                const cfg::MenuItem& opt = card.options[static_cast<std::size_t>(oi)];
                const RECT rr = win_card_option_rect(layout, cl, oi);
                if (rr.bottom < clip_top || rr.top > clip_bottom) continue;
                const int cy = (rr.top + rr.bottom) / 2;
                const COLORREF accent = dimmed ? RGB(110, 50, 54) : RGB(kRed.r, kRed.g, kRed.b);
                const COLORREF accent_hi =
                    dimmed ? RGB(140, 70, 74) : RGB(kRedBright.r, kRedBright.g, kRedBright.b);
                const COLORREF text = dimmed ? RGB(120, 76, 78) : RGB(kWhite.r, kWhite.g, kWhite.b);
                const COLORREF hint = dimmed ? RGB(102, 64, 66) : RGB(176, 140, 144);
                if (opt.kind == cfg::ItemKind::Toggle) {
                    const int s = mscaled(11);
                    const RECT cb{rr.left + mscaled(1), cy - s / 2, rr.left + mscaled(1) + s,
                                  cy - s / 2 + s};
                    const bool on = opt.value != nullptr && opt.value->load();
                    if (on) {
                        fill_round_rect(dc, cb, mscaled(2), accent, accent_hi);
                    } else {
                        fill_round_rect(dc, cb, mscaled(2), RGB(16, 8, 10), RGB(90, 24, 30));
                    }
                    SelectObject(dc, g_font_small);
                    SetTextColor(dc, on ? text : hint);
                    RECT lr{rr.left + mscaled(18), rr.top, rr.right, rr.bottom};
                    DrawTextW(dc, widen(opt.label ? opt.label : "").c_str(), -1, &lr,
                              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                } else if (cfg::row_is_slider(opt)) {
                    int track_x = 0, track_w = 1;
                    win_card_option_slider_geometry(layout, cl, oi, track_x, track_w);
                    SelectObject(dc, g_font_small);
                    SetTextColor(dc, hint);
                    RECT lr{rr.left, rr.top, track_x - mscaled(6), rr.bottom};
                    DrawTextW(dc, widen(opt.label ? opt.label : "").c_str(), -1, &lr,
                              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                    const int th = std::max(1, mscaled(2));
                    fill_round_rect(dc, RECT{track_x, cy - th, track_x + track_w, cy + th}, th,
                                    RGB(38, 17, 21), RGB(38, 17, 21));
                    const double frac = cfg::item_slider_fraction(opt);
                    const int fill_w = std::max(th * 2, static_cast<int>(track_w * frac));
                    if (frac > 0.001) {
                        fill_round_rect(dc, RECT{track_x, cy - th, track_x + fill_w, cy + th}, th,
                                        accent, accent);
                    }
                    const int kx = track_x + static_cast<int>(track_w * frac);
                    const int kr = mscaled(4);
                    HBRUSH kb = CreateSolidBrush(accent_hi);
                    HGDIOBJ okb = SelectObject(dc, kb);
                    HGDIOBJ okp = SelectObject(dc, GetStockObject(NULL_PEN));
                    Ellipse(dc, kx - kr, cy - kr, kx + kr + 1, cy + kr + 1);
                    SelectObject(dc, okp);
                    SelectObject(dc, okb);
                    DeleteObject(kb);
                    SelectObject(dc, g_font_tiny);
                    SetTextColor(dc, accent_hi);
                    RECT vr{rr.right - mscaled(52), rr.top, rr.right, rr.bottom};
                    DrawTextW(dc, widen(cfg::item_option_text(opt)).c_str(), -1, &vr,
                              DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
                } else {
                    const bool is_text = opt.kind == cfg::ItemKind::Text;
                    const int label_w = static_cast<int>((rr.right - rr.left) * 0.50);
                    SelectObject(dc, g_font_small);
                    SetTextColor(dc, hint);
                    RECT lr{rr.left, rr.top, rr.left + label_w - mscaled(6), rr.bottom};
                    DrawTextW(dc, widen(opt.label ? opt.label : "").c_str(), -1, &lr,
                              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                    const std::string val = is_text ? cfg::watermark_text()
                                                    : cfg::item_option_text(opt);
                    SetTextColor(dc, is_text ? text : accent_hi);
                    RECT vr{rr.left + label_w + mscaled(4), rr.top, rr.right, rr.bottom};
                    DrawTextW(dc, widen(val).c_str(), -1, &vr,
                              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                }
            }
            RestoreDC(dc, card_saved);
        }
        RestoreDC(dc, saved);

        if (layout.max_scroll > 0.01) {
            const int bar_x = sv.right - mscaled(5);
            const int view_h = sv.bottom - sv.top;
            const int bar_h = std::max(mscaled(24), static_cast<int>(view_h * view_h /
                                                                     (view_h + layout.max_scroll)));
            const int bar_y = sv.top + static_cast<int>((view_h - bar_h) *
                                                        (g.settings_scroll / layout.max_scroll));
            fill_solid(dc, bar_x, sv.top, mscaled(3), view_h, RGB(40, 14, 18));
            fill_solid(dc, bar_x, bar_y, mscaled(3), bar_h, RGB(kRed.r, kRed.g, kRed.b));
        }
    }

    // Footer: key hints only.
    fill_solid(dc, 0, layout.footer_y, layout.width, 1, RGB(58, 15, 18));
    fill_solid(dc, 0, layout.footer_y + 1, layout.width, layout.height - layout.footer_y - 1,
               RGB(16, 8, 10));
    {
        const int cy = layout.footer_y + (layout.height - layout.footer_y) / 2;
        const wchar_t* keys[] = {L"[INSERT]", L"[ESC]", L"[END]"};
        const wchar_t* labels[] = {L"menu", L"close", L"panic"};
        int x = mscaled(12);
        for (int i = 0; i < 3; ++i) {
            SelectObject(dc, g_font_tiny);
            SIZE ks{};
            GetTextExtentPoint32W(dc, keys[i], static_cast<int>(wcslen(keys[i])), &ks);
            const int kw = ks.cx + mscaled(8);
            RECT kr{x, cy - mscaled(8), x + kw, cy + mscaled(8)};
            fill_round_rect(dc, kr, mscaled(3), RGB(12, 6, 8), RGB(90, 24, 30));
            SetTextColor(dc, RGB(kWhite.r, kWhite.g, kWhite.b));
            DrawTextW(dc, keys[i], -1, &kr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            x += kw + mscaled(5);
            SelectObject(dc, g_font_small);
            SIZE ls{};
            GetTextExtentPoint32W(dc, labels[i], static_cast<int>(wcslen(labels[i])), &ls);
            RECT lr{x, cy - mscaled(10), x + ls.cx + mscaled(4), cy + mscaled(10)};
            SetTextColor(dc, RGB(kWhite.r, kWhite.g, kWhite.b));
            DrawTextW(dc, labels[i], -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            x += ls.cx + mscaled(16);
        }
    }
    (void)full;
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
    if (tab < 0 || tab >= cfg::kUiTabCount) return;
    if (cfg::current_tab() == tab) return;
    cfg::active_tab.store(tab);
    g.settings_scroll = 0.0;
    g.hover_card = -1;
    g.hover_toggle_card = -1;
    g.hover_plus_card = -1;
    g.hover_tab = tab;
    g.slider_card = -1;
    g.slider_option = -1;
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
    const auto all_cards = cfg::ui_cards();
    const double step = dt_c * cfg::animation_speed() / 0.20; // ~0.2s accordion
    for (int ci = 0; ci < cfg::kMaxUiCards; ++ci) {
        bool open = false;
        if (ci < static_cast<int>(all_cards.size())) {
            const cfg::UiCard& card = all_cards[static_cast<std::size_t>(ci)];
            const bool locked = card.locked_reason != nullptr && *card.locked_reason != '\0';
            open = !locked && !card.options.empty() && cfg::ui_card_open[ci].load();
        }
        double& e = g.card_ease[static_cast<std::size_t>(ci)];
        const double target = open ? 1.0 : 0.0;
        if (e < target) e = std::min(target, e + step);
        if (e > target) e = std::max(target, e - step);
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
        g.slider_card = -1;
        g.slider_option = -1;
        g.hover_card = -1;
        g.hover_toggle_card = -1;
        g.hover_plus_card = -1;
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
            if (g.slider_card >= 0 && g.slider_option >= 0) {
                const MenuLayout layout = compute_layout();
                const auto all_cards = cfg::ui_cards();
                for (const MenuLayout::CardLayout& cl : layout.cards) {
                    if (cl.card_index != g.slider_card) continue;
                    if (g.slider_card >= static_cast<int>(all_cards.size())) break;
                    const cfg::UiCard& card = all_cards[static_cast<std::size_t>(g.slider_card)];
                    if (g.slider_option >= static_cast<int>(card.options.size())) break;
                    int track_x = 0, track_w = 1;
                    win_card_option_slider_geometry(layout, cl, g.slider_option, track_x, track_w);
                    const int before_scale = cfg::menu_scale_percent();
                    const int before_font = cfg::font_size.load();
                    cfg::set_item_fraction(card.options[static_cast<std::size_t>(g.slider_option)],
                                           static_cast<double>(pt.x - track_x) / track_w);
                    if (cfg::menu_scale_percent() != before_scale) {
                        apply_menu_scale(cfg::menu_scale_index.load());
                    } else if (cfg::font_size.load() != before_font) {
                        resize_menu_window();
                    } else {
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                    break;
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
            int hover_card = -1, hover_toggle = -1, hover_plus = -1;
            if (tab < 0 && !hover_search) {
                const MenuLayout::CardLayout* cl = win_card_at(layout, pt);
                if (cl != nullptr) {
                    hover_card = cl->filtered_index;
                    const RECT tog = win_card_toggle_rect(layout, *cl);
                    if (PtInRect(&tog, pt)) hover_toggle = cl->filtered_index;
                    const auto all_cards = cfg::ui_cards();
                    if (!cl->locked && cl->card_index >= 0 &&
                        cl->card_index < static_cast<int>(all_cards.size()) &&
                        !all_cards[static_cast<std::size_t>(cl->card_index)].options.empty()) {
                        const RECT plus = win_card_plus_rect(layout, *cl);
                        if (PtInRect(&plus, pt)) hover_plus = cl->filtered_index;
                    }
                }
            }
            if (hover_close != g.hover_close || hover_panic != g.hover_panic ||
                hover_search != g.hover_search || tab != g.hover_tab ||
                hover_card != g.hover_card || hover_toggle != g.hover_toggle_card ||
                hover_plus != g.hover_plus_card || zone != g.hover_zone) {
                g.hover_close = hover_close;
                g.hover_panic = hover_panic;
                g.hover_search = hover_search;
                g.hover_tab = tab;
                g.hover_card = hover_card;
                g.hover_toggle_card = hover_toggle;
                g.hover_plus_card = hover_plus;
                g.hover_zone = zone;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            set_zone_cursor(zone);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            const MenuLayout layout = compute_layout();
            const int delta = GET_WHEEL_DELTA_WPARAM(wp);
            const double step = mscaled(54);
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
            const MenuLayout::CardLayout* cl = win_card_at(layout, pt);
            if (cl != nullptr) {
                const auto all_cards = cfg::ui_cards();
                if (cl->card_index >= 0 && cl->card_index < static_cast<int>(all_cards.size())) {
                    const cfg::UiCard& card = all_cards[static_cast<std::size_t>(cl->card_index)];
                    const RECT tog = win_card_toggle_rect(layout, *cl);
                    if (PtInRect(&tog, pt)) {
                        win_toggle_card_checked(cl->card_index);
                        InvalidateRect(hwnd, nullptr, FALSE);
                        return 0;
                    }
                    if (cl->locked) {
                        cfg::push_event(std::string(card.title ? card.title : "module") +
                                        " locked: " +
                                        (card.locked_reason ? card.locked_reason : "unavailable"));
                        return 0;
                    }
                    if (!card.options.empty()) {
                        const RECT plus = win_card_plus_rect(layout, *cl);
                        const RECT row = win_card_row_rect(layout, *cl);
                        if (PtInRect(&plus, pt) || PtInRect(&row, pt)) {
                            cfg::toggle_ui_card(cl->card_index);
                            cfg::push_event(std::string(card.title ? card.title : "module") +
                                            (cfg::ui_card_open[cl->card_index].load()
                                                 ? " options opened"
                                                 : " options closed"));
                            InvalidateRect(hwnd, nullptr, FALSE);
                            return 0;
                        }
                    }
                    const MenuLayout::CardLayout* opt_cl = nullptr;
                    int opt_index = -1;
                    if ((!card.options.empty() || cl->locked) &&
                        win_option_at(layout, pt, opt_cl, opt_index) && opt_cl != nullptr) {
                        const cfg::MenuItem& item =
                            card.options[static_cast<std::size_t>(opt_index)];
                        if (item.kind == cfg::ItemKind::Text) {
                            begin_text_edit(hwnd, opt_index);
                        } else if (cfg::row_is_slider(item)) {
                            int track_x = 0, track_w = 1;
                            win_card_option_slider_geometry(layout, *opt_cl, opt_index, track_x,
                                                            track_w);
                            cfg::set_item_fraction(
                                item, static_cast<double>(pt.x - track_x) / track_w);
                            g.slider_card = cl->card_index;
                            g.slider_option = opt_index;
                            SetCapture(hwnd);
                        } else {
                            cfg::activate_item(item);
                            cfg::push_event(std::string(item.label ? item.label : "option") +
                                            " -> " +
                                            (item.value != nullptr
                                                 ? (item.value->load() ? "ON" : "OFF")
                                                 : cfg::item_option_text(item)));
                        }
                        InvalidateRect(hwnd, nullptr, FALSE);
                        return 0;
                    }
                    // Click on expanded card body (non-control) -> keep open, no drag.
                    if (cl->ease > 0.01) return 0;
                }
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
            if (g.dragging || g.resizing || g.slider_row >= 0 || g.slider_card >= 0) {
                g.dragging = false;
                g.resizing = false;
                g.slider_row = -1;
                g.slider_item = -1;
                g.slider_group = -1;
                g.slider_card = -1;
                g.slider_option = -1;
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
            g.slider_card = -1;
            g.slider_option = -1;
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
    {
        const auto all_cards = cfg::ui_cards();
        for (int ci = 0; ci < cfg::kMaxUiCards; ++ci) {
            bool open = false;
            if (ci < static_cast<int>(all_cards.size())) {
                const cfg::UiCard& card = all_cards[static_cast<std::size_t>(ci)];
                const bool locked = card.locked_reason != nullptr && *card.locked_reason != '\0';
                open = !locked && !card.options.empty() && cfg::ui_card_open[ci].load();
            }
            g.card_ease[static_cast<std::size_t>(ci)] = open ? 1.0 : 0.0;
        }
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

        // Menu navigation: Up/Down switch sections, Enter toggles hovered feature.
        const bool up_down_key = (GetAsyncKeyState(VK_UP) & 0x8000) != 0;
        const bool down_down_key = (GetAsyncKeyState(VK_DOWN) & 0x8000) != 0;
        const bool enter_down = (GetAsyncKeyState(VK_RETURN) & 0x8000) != 0;
        if (!editing && g.menu_open) {
            if (up_down_key && !prev_up) {
                select_menu_tab((cfg::current_tab() + cfg::kUiTabCount - 1) % cfg::kUiTabCount);
            }
            if (down_down_key && !prev_down) {
                select_menu_tab((cfg::current_tab() + 1) % cfg::kUiTabCount);
            }
            if (enter_down && !prev_enter && g.hover_card >= 0) {
                const MenuLayout layout = compute_layout();
                for (const MenuLayout::CardLayout& cl : layout.cards) {
                    if (cl.filtered_index == g.hover_card) {
                        win_toggle_card_checked(cl.card_index);
                        if (g.menu_wnd) InvalidateRect(g.menu_wnd, nullptr, FALSE);
                        break;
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
