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
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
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
    bool hover_close = false;
    bool hover_panic = false;
    bool hover_gear = false;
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
    g_font_tiny = make_font(scaled(scaled_font(12)), false, false, L"Consolas");
    g_font_small = make_font(scaled(scaled_font(13)), false, false, L"Consolas");
    g_font_body = make_font(scaled(scaled_font(15)), false, false, L"Consolas");
    g_font_bold = make_font(scaled(scaled_font(15)), true, false, L"Consolas");
    g_font_header = make_font(scaled(scaled_font(12)), true, false, L"Consolas");
    g_font_brand = make_font(scaled(scaled_font(42)), true, true, L"Consolas");
    g_font_brand_small = make_font(scaled(scaled_font(17)), true, true, L"Consolas");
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
    RECT settings_view{};
    RECT preview{};
    RECT footer{};
    std::vector<RECT> tabs;
    std::vector<RECT> rows;
    std::vector<int> row_items;
    int section_y = 0;
    int rows_start = 0;
    int row_h = 0;
    int width = 0;
    int height = 0;
    int footer_y = 0;
    int min_w = 0;
    int min_h = 0;
    double max_scroll = 0.0;
};

int row_height() { return mscaled(27); }

MenuLayout compute_layout() {
    MenuLayout layout;
    const int header_h = mscaled(40);
    const int rail_w = mscaled(156);
    const int preview_w = 0;
    const int footer_h = mscaled(34);
    const int min_w = std::max(scaled(600), rail_w + mscaled(340));
    const int min_h = std::max(scaled(400), mscaled(470));
    layout.min_w = min_w;
    layout.min_h = min_h;
    int w = cfg::menu_w.load() > 0 ? cfg::menu_w.load() : mscaled(920);
    int h = cfg::menu_h.load() > 0 ? cfg::menu_h.load() : mscaled(580);
    w = std::max(w, min_w);
    h = std::max(h, min_h);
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
    layout.settings_view = RECT{rail_w + mscaled(8), header_h + mscaled(12),
                                rail_w + mscaled(8) + settings_w, h - footer_h - mscaled(10)};
    layout.footer_y = h - footer_h;
    layout.footer = RECT{rail_w + mscaled(8), layout.footer_y, w - mscaled(10), h};

    layout.row_h = std::max(mscaled(22), mscaled(27));
    layout.rows_start = layout.settings_view.top;
    layout.row_items = cfg::tab_item_indices(cfg::current_tab());
    for (std::size_t i = 0; i < layout.row_items.size(); ++i) {
        const int y = layout.rows_start + static_cast<int>(i) * layout.row_h;
        layout.rows.push_back(RECT{layout.settings_view.left + mscaled(4), y,
                                   layout.settings_view.right - mscaled(14), y + layout.row_h});
    }
    const double content_bottom =
        layout.rows_start + static_cast<double>(layout.row_items.size()) * layout.row_h;
    layout.max_scroll = std::max(0.0, content_bottom - layout.settings_view.bottom + mscaled(8));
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
        if (PtInRect(&layout.rows[i], content)) return static_cast<int>(i);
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

void draw_menu(HDC dc, int width, int height, const OverlayFrame& frame, int row_offset_y) {
    refresh_accent();
    create_fonts();
    const MenuLayout layout = compute_layout();
    const int header_h = mscaled(40);
    const int rail_right = layout.rail.right;
    (void)row_offset_y;
    (void)height;
    (void)width;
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

    // border
    const int border = std::clamp(cfg::border_px(), 1, 4);
    for (int i = 0; i < border; ++i) {
        RECT fr{i, i, layout.width - i, layout.height - i};
        HBRUSH rb = CreateSolidBrush(RGB(kRed.r, kRed.g, kRed.b));
        FrameRect(dc, &fr, rb);
        DeleteObject(rb);
    }
    // header
    fill_solid(dc, 0, header_h - 1, layout.width, 1, kRedLine);
    SetBkMode(dc, TRANSPARENT);
    SelectObject(dc, g_font_small);
    SetTextColor(dc, RGB(179, 58, 58));
    RECT trc{mscaled(14), 0, layout.width - mscaled(130), header_h};
    DrawTextW(dc, L"x3d://cs2  //  esp", -1, &trc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // panic
    {
        RECT pb = layout.panic_rect;
        fill_solid(dc, pb.left, pb.top, pb.right - pb.left, pb.bottom - pb.top,
                   g.hover_panic ? RGB(kRed.r, kRed.g, kRed.b) : RGB(40, 6, 6));
        HBRUSH pbr = CreateSolidBrush(RGB(kRed.r, kRed.g, kRed.b));
        FrameRect(dc, &pb, pbr); DeleteObject(pbr);
        SelectObject(dc, g_font_header);
        SetTextColor(dc, g.hover_panic ? RGB(10, 10, 10) : RGB(kRedBright.r, kRedBright.g, kRedBright.b));
        DrawTextW(dc, L"PANIC", 5, &pb, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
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

    // Left rail section tabs (ESP, VISUAL, MOVEMENT, COMBAT, RAGE, HUD, SKINS, CUSTOM, MISC)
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
                           RGB(30, 8, 8));
                fill_solid(dc, tr.left, tr.top, mscaled(2), tr.bottom - tr.top, kRedLine);
            }
            SelectObject(dc, g_font_header);
            SetTextColor(dc, active ? RGB(kRedBright.r, kRedBright.g, kRedBright.b)
                                    : RGB(120, 52, 52));
            RECT tag{tr.left + mscaled(12), tr.top, tr.left + mscaled(36), tr.bottom};
            DrawTextW(dc, widen(tabs[i].tag).c_str(), -1, &tag,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, g_font_small);
            SetTextColor(dc, active ? RGB(kWhite.r, kWhite.g, kWhite.b) : RGB(179, 58, 58));
            RECT lab{tr.left + mscaled(36), tr.top, tr.right - mscaled(6), tr.bottom};
            DrawTextW(dc, widen(tabs[i].label).c_str(), -1, &lab,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }
        SelectObject(dc, g_font_tiny);
        SetTextColor(dc, RGB(160, 66, 66));
        RECT rail_foot{layout.rail.left + mscaled(12), layout.height - mscaled(30),
                       layout.rail.right - mscaled(8), layout.height - mscaled(6)};
        DrawTextW(dc, L"x3d://cs2 menu", -1, &rail_foot,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE);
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
        for (std::size_t i = 0; i < layout.rows.size(); ++i) {
            RECT row = layout.rows[i];
            row.top -= scroll;
            row.bottom -= scroll;
            if (row.bottom < sv.top || row.top > sv.bottom) continue;
            const int idx = layout.row_items[i];
            if (idx < 0 || idx >= static_cast<int>(items.size())) continue;
            const cfg::MenuItem& item = items[static_cast<std::size_t>(idx)];
            if (item.kind == cfg::ItemKind::Header) {
                SelectObject(dc, g_font_header);
                SetTextColor(dc, RGB(kRedBright.r, kRedBright.g, kRedBright.b));
                RECT hrc{row.left + mscaled(8), row.top, row.right, row.bottom};
                DrawTextW(dc, widen(item.label).c_str(), -1, &hrc,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                fill_solid(dc, row.left, row.bottom - 2, row.right - row.left, 1, kRedLine);
                continue;
            }
            const bool hover = static_cast<int>(i) == g.hover_row;
            const bool on = cfg::row_is_active(item);
            if (hover || on) {
                fill_solid(dc, row.left, row.top, row.right - row.left, row.bottom - row.top,
                           hover ? RGB(42, 8, 8) : RGB(26, 6, 6));
                fill_solid(dc, row.left, row.top, mscaled(2), row.bottom - row.top,
                           on ? RGB(kRed.r, kRed.g, kRed.b) : RGB(kRedLine.r, kRedLine.g, kRedLine.b));
            }
            const bool slider = cfg::row_is_slider(item);
            if (slider) {
                const int row_w = row.right - row.left;
                const int label_gap = std::min(static_cast<int>(row_w * 0.52), mscaled(200));
                const int track_x = row.left + label_gap;
                const int track_w = std::max(mscaled(14), row_w - label_gap - mscaled(74));
                const int ty = (row.top + row.bottom) / 2;
                SelectObject(dc, g_font_small);
                SetTextColor(dc, RGB(kWhite.r, kWhite.g, kWhite.b));
                RECT lr{row.left + mscaled(10), row.top, track_x - mscaled(4), row.bottom};
                DrawTextW(dc, widen(item.label).c_str(), -1, &lr,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                fill_solid(dc, track_x, ty - mscaled(2), track_w, mscaled(4), kRedLine);
                const double fill = cfg::item_slider_fraction(item);
                fill_solid(dc, track_x, ty - mscaled(2), static_cast<int>(track_w * fill),
                           mscaled(4), kRed);
                const int kx = track_x + static_cast<int>(track_w * fill);
                const int kr = std::max(2, mscaled(3));
                fill_solid(dc, kx - kr - 1, ty - kr - 1, kr * 2 + 2, kr * 2 + 2, RGB(90, 8, 8));
                fill_solid(dc, kx - kr, ty - kr, kr * 2, kr * 2, kRedBright);
                SelectObject(dc, g_font_header);
                SetTextColor(dc, RGB(kRedBright.r, kRedBright.g, kRedBright.b));
                RECT orr{row.right - mscaled(72), row.top, row.right - mscaled(6), row.bottom};
                DrawTextW(dc, widen(cfg::item_option_text(item)).c_str(), -1, &orr,
                          DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            } else {
                SelectObject(dc, g_font_bold);
                SetTextColor(dc, on ? RGB(kRedBright.r, kRedBright.g, kRedBright.b) : RGB(120, 52, 52));
                RECT cr{row.left + mscaled(10), row.top, row.left + mscaled(46), row.bottom};
                DrawTextW(dc, widen(cfg::item_check_text(item)).c_str(), -1, &cr,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                SelectObject(dc, g_font_small);
                SetTextColor(dc, on ? RGB(kWhite.r, kWhite.g, kWhite.b) : RGB(150, 110, 110));
                RECT lr{row.left + mscaled(46), row.top, row.right - mscaled(64), row.bottom};
                DrawTextW(dc, widen(item.label).c_str(), -1, &lr,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                if (item.kind == cfg::ItemKind::Choice) {
                    SelectObject(dc, g_font_header);
                    SetTextColor(dc, RGB(kRedBright.r, kRedBright.g, kRedBright.b));
                    RECT orr{row.right - mscaled(86), row.top, row.right - mscaled(6), row.bottom};
                    DrawTextW(dc, widen(cfg::item_option_text(item)).c_str(), -1, &orr,
                              DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
                }
            }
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


    // footer
    fill_solid(dc, rail_right + mscaled(12), layout.footer_y, layout.width - rail_right - mscaled(24), 1, kRedLine);
    SelectObject(dc, g_font_tiny);
    SetTextColor(dc, RGB(160, 66, 66));
    RECT fr{rail_right + mscaled(14), layout.footer_y + 1, layout.width - mscaled(12), layout.height};
    DrawTextW(dc, L"INSERT // menu   ESC // close   END // panic   wheel // scroll", -1, &fr,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    (void)frame;
}

void apply_menu_region(HWND hwnd) {
    const bool shadow = cfg::menu_shadow.load();
    if (g.menu_rgn_valid && g.menu_shadow_rgn == shadow) return;
    const MenuLayout layout = compute_layout();
    const int w = layout.width;
    const int h = layout.height;
    const int m = mscaled(6);
    HRGN rgn = CreateRectRgn(0, 0, w, h);
    if (shadow) {
        // The shadow offset matches the Linux panel and lives in the extra
        // right/bottom margin of the menu window.
        HRGN sr = CreateRectRgn(m, m, w + m, h + m);
        if (sr) {
            CombineRgn(rgn, rgn, sr, RGN_OR);
            DeleteObject(sr);
        }
    }
    SetWindowRgn(hwnd, rgn, TRUE); // system owns rgn after SetWindowRgn
    g.menu_rgn_valid = true;
    g.menu_shadow_rgn = shadow;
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

    // Watermark (same brand line as the desktop app).
    if (cfg::watermark.load()) {
        const int plate_h = scaled(46);
        std::string brand_utf8 = cfg::watermark_text();
        if (brand_utf8.empty()) brand_utf8 = "x3d://cs2";
        const std::wstring brand = widen(brand_utf8);
        std::wstring line;
        auto part = [&line](const std::wstring& text) {
            if (!line.empty()) line += L" // ";
            line += text;
        };
        if (frame.has_local) part(std::to_wstring(frame.local_health) + L" hp");
        if (cfg::show_fps.load()) part(std::to_wstring(frame.fps) + L" fps");
        if (cfg::watermark_ping.load()) {
            part(frame.ping >= 0 ? std::to_wstring(frame.ping) + L" ms" : L"-- ms");
        }
        if (cfg::watermark_speed.load() && cfg::speedometer.load() &&
            frame.speed >= 0.0f) {
            wchar_t sbuf[32];
            std::swprintf(sbuf, 32, L"%.0f u/s", static_cast<double>(frame.speed));
            part(sbuf);
        }
        part(cfg::esp_enabled.load() ? L"esp on" : L"esp off");
        part(L"INSERT // menu");

        const int line_w = canvas.measure_text(line, g_font_tiny);
        const int brand_w = canvas.measure_text(brand, g_font_brand_small);
        const int box_w = std::max(scaled(196), scaled(24) + std::max(line_w, brand_w));
        int pos = cfg::watermark_pos.load();
        if (pos < 0 || pos > 3) pos = 0;
        const int x = (pos == 1 || pos == 3) ? sw - scaled(16) - box_w : scaled(16);
        const int y = (pos >= 2) ? sh - scaled(16) - plate_h : scaled(16);
        const double op = cfg::watermark_opacity();
        auto alpha = [op](unsigned a) {
            return static_cast<unsigned>(std::lround(a * op));
        };

        // Background plate.
        canvas.fill_rect(x, y, box_w, plate_h, Rgb{8, 3, 3}, alpha(173));
        canvas.stroke_rect(x, y, box_w, plate_h, kRed, 1, alpha(194));
        canvas.fill_rect(x, y, std::max(2, scaled(3)), plate_h, kRed, alpha(240));
        const cfg::PaletteColor wmc = cfg::watermark_color();
        const Rgb wm_color{static_cast<unsigned char>(wmc.r), static_cast<unsigned char>(wmc.g),
                           static_cast<unsigned char>(wmc.b)};
        canvas.text(x + scaled(12), y + scaled(2), brand, g_font_brand_small, wm_color,
                    alpha(245));
        canvas.text(x + scaled(12), y + scaled(23), line, g_font_tiny, kWhite, alpha(230));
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
    if (tab < 0 || tab >= cfg::kTabCount || cfg::active_tab.load() == tab) return;
    cfg::active_tab.store(tab);
    g.settings_scroll = 0.0;
    g.hover_row = -1;
    g.hover_tab = tab;
    if (g.menu_wnd) InvalidateRect(g.menu_wnd, nullptr, FALSE);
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
    if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
}

void set_menu_open(bool open) {
    if (g.menu_open == open) return;
    g.menu_open = open;
    if (open) {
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
        ShowWindow(g.menu_wnd, SW_HIDE);
        if (g.cursor_visible) {
            while (ShowCursor(FALSE) >= 0) {}
            g.cursor_visible = false;
        }
        if (g.game_wnd && IsWindow(g.game_wnd)) {
            SetForegroundWindow(g.game_wnd);
        }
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
            if (g.slider_row >= 0) {
                const MenuLayout layout = compute_layout();
                if (g.slider_row < static_cast<int>(layout.rows.size())) {
                    int track_x = 0;
                    int track_w = 0;
                    menu_slider_geometry(layout, static_cast<std::size_t>(g.slider_row),
                                         track_x, track_w);
                    const int before_scale = cfg::menu_scale_percent();
                    const int before_font = cfg::font_size.load();
                    cfg::set_tab_row_fraction(
                        g.slider_tab, g.slider_row,
                        static_cast<double>(pt.x - track_x) / track_w);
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
            const int tab = hit_menu_tab_rects(layout, pt);
            const int row = tab >= 0 ? -1 : hit_menu_row(layout, pt);
            if (hover_close != g.hover_close || hover_panic != g.hover_panic ||
                tab != g.hover_tab || row != g.hover_row || zone != g.hover_zone) {
                g.hover_close = hover_close;
                g.hover_panic = hover_panic;
                g.hover_tab = tab;
                g.hover_row = row;
                g.hover_zone = zone;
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
            if (PtInRect(&layout.panic_rect, pt)) {
                cfg::panic.store(true);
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
                if (item.kind == cfg::ItemKind::Header) return 0;
                if (item.kind == cfg::ItemKind::Action) {
                    cfg::panic.store(true);
                    return 0;
                }
                if (cfg::row_is_slider(item)) {
                    int track_x = 0;
                    int track_w = 0;
                    menu_slider_geometry(layout, static_cast<std::size_t>(row), track_x,
                                         track_w);
                    cfg::set_tab_row_fraction(cfg::current_tab(), row,
                                              static_cast<double>(pt.x - track_x) / track_w);
                    g.slider_row = row;
                    g.slider_tab = cfg::current_tab();
                    SetCapture(hwnd);
                    InvalidateRect(hwnd, nullptr, FALSE);
                } else {
                    cfg::activate_tab_row(cfg::current_tab(), row);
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
                ReleaseCapture();
            }
            return 0;
        case WM_CHAR:
            if (g.editing_text) {
                const wchar_t ch = static_cast<wchar_t>(wp);
                if (ch >= 32 && ch < 127 && g.edit_text.size() < 48) {
                    g.edit_text.push_back(ch);
                    std::string text;
                    for (wchar_t c : g.edit_text) text += static_cast<char>(c);
                    cfg::set_watermark_text(text);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        case WM_KEYDOWN:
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
            return 0;
        case WM_CAPTURECHANGED:
            g.dragging = false;
            g.resizing = false;
            g.slider_row = -1;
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
    auto last_render = std::chrono::steady_clock::now();
    auto last_menu_paint = last_render;
    auto last_clip = last_render;
    auto last_fps_frame = last_render;
    double fps_ema = 0.0;
    OverlayFrame last_frame;
    bool last_menu_open = g.menu_open;

    if (g.ready) SetEvent(g.ready);

    bool prev_end = false;
    while (g.running.load() && !cfg::panic.load()) {
        sync_game_rect();

        // Global hotkeys: INSERT toggles the menu, ESC closes it.
        const bool insert_down = (GetAsyncKeyState(VK_INSERT) & 0x8000) != 0;
        if (insert_down && !prev_insert) set_menu_open(!g.menu_open);
        prev_insert = insert_down;
        const bool esc_down = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
        if (esc_down && !prev_esc && g.menu_open) set_menu_open(false);
        prev_esc = esc_down;
        const bool end_down = (GetAsyncKeyState(VK_END) & 0x8000) != 0;
        if (end_down && !prev_end) cfg::panic.store(true);
        prev_end = end_down;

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
            // Smoothed presentation-rate meter (real frame intervals).
            const double frame_dt =
                std::chrono::duration<double>(now - last_fps_frame).count();
            last_fps_frame = now;
            if (frame_dt > 0.0005) {
                const double instant = std::min(1000.0, 1.0 / frame_dt);
                fps_ema = fps_ema <= 0.0 ? instant : fps_ema * 0.9 + instant * 0.1;
            }
            frame.fps = frame.game_fps >= 0.0f
                            ? static_cast<int>(std::lround(frame.game_fps))
                            : static_cast<int>(std::lround(fps_ema));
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
