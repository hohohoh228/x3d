#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <windowsx.h>

#include <cmath>
#include <cstddef>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "app_common.h"
#include "async_job.h"
#include "inject_flow.h"
#include "update_flow.h"
#include "x3d_logo_bmp.h"

namespace {

const COLORREF kBg = RGB(5, 5, 5);
const COLORREF kPanelBg = RGB(11, 5, 5);
const COLORREF kTitleBg = RGB(12, 4, 4);
const COLORREF kRed = RGB(255, 36, 36);
const COLORREF kRedMid = RGB(194, 58, 58);
const COLORREF kRedDark = RGB(94, 15, 15);
const COLORREF kRedDeep = RGB(74, 12, 12);
const COLORREF kTextPale = RGB(255, 208, 208);
const COLORREF kTextDim = RGB(122, 36, 36);
const COLORREF kWhite = RGB(238, 238, 238);

float g_scale = 1.0f;

inline int S(int v) {
    return static_cast<int>(v * g_scale + 0.5f);
}

struct Ui {
    x3d::AppState state;
    HFONT fontSub = nullptr;
    HFONT fontSmall = nullptr;
    HFONT fontLog = nullptr;
    HFONT fontProgress = nullptr;
    HFONT fontButton = nullptr;
    int hover = 0; // 1 = minimize, 2 = close, 3 = inject, 4 = update
    bool inject_down = false;
    bool update_down = false;
    bool tracking_mouse = false;
    UINT_PTR anim_timer = 0;
    UINT_PTR cursor_timer = 0;
    UINT_PTR restart_timer = 0;
    bool restart_pending = false;
    bool auto_update_attempted = false;
    std::string local_cheat_version;
    std::shared_ptr<x3d::AsyncJob<updater::MenuUpdateResult>> update_job;
    std::shared_ptr<x3d::AsyncJob<x3d::InjectResult>> inject_job;
    std::shared_ptr<x3d::AsyncJob<x3d::StartupCheckResult>> check_job;
};

Ui g_ui;

RECT rcMinButton() {
    return RECT{S(x3d::kWindowW - 72), 0, S(x3d::kWindowW - 36), S(30)};
}

RECT rcCloseButton() {
    return RECT{S(x3d::kWindowW - 36), 0, S(x3d::kWindowW), S(30)};
}

RECT rcInjectButton() {
    const int right = S(x3d::kWindowW - 28);
    const int update_w = S(190);
    const int gap = S(14);
    return RECT{S(28), S(338), right - update_w - gap, S(392)};
}

RECT rcUpdateButton() {
    const int right = S(x3d::kWindowW - 28);
    const int update_w = S(190);
    return RECT{right - update_w, S(338), right, S(392)};
}

bool in_rect(const RECT& r, POINT p) {
    return PtInRect(&r, p) != FALSE;
}

void fill_rect(HDC dc, const RECT& r, COLORREF color) {
    HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, &r, brush);
    DeleteObject(brush);
}

void frame_rect(HDC dc, RECT r, COLORREF color, int thickness) {
    HBRUSH brush = CreateSolidBrush(color);
    for (int i = 0; i < thickness; ++i) {
        RECT t{r.left + i, r.top + i, r.right - i, r.bottom - i};
        FrameRect(dc, &t, brush);
    }
    DeleteObject(brush);
}

void draw_text(HDC dc, const std::wstring& text, RECT r, COLORREF color, HFONT font, UINT flags, int extra = 0) {
    HFONT old_font = static_cast<HFONT>(SelectObject(dc, font));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    const int old_extra = SetTextCharacterExtra(dc, extra);
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &r, flags);
    SetTextCharacterExtra(dc, old_extra);
    SelectObject(dc, old_font);
}

// Draws the embedded transparent x3d wordmark (premultiplied BGRA) with alpha.
void draw_logo(HDC dc, int x, int y, int w, int h) {
    static_assert(sizeof(x3d_logo_bgra) ==
                      static_cast<std::size_t>(x3d_logo_px_w) * x3d_logo_px_h * 4,
                  "logo pixel buffer size mismatch");
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = x3d_logo_px_w;
    bmi.bmiHeader.biHeight = -x3d_logo_px_h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC mem = CreateCompatibleDC(dc);
    if (!mem) return;
    HBITMAP bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        DeleteDC(mem);
        return;
    }
    std::memcpy(bits, x3d_logo_bgra, sizeof(x3d_logo_bgra));
    HGDIOBJ old = SelectObject(mem, bmp);
    BLENDFUNCTION blend{};
    blend.BlendOp = AC_SRC_OVER;
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat = AC_SRC_ALPHA;
    GdiAlphaBlend(dc, x, y, w, h, mem, 0, 0, x3d_logo_px_w, x3d_logo_px_h, blend);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

int text_width(HDC dc, const std::wstring& text, HFONT font, int extra = 0) {
    HFONT old_font = static_cast<HFONT>(SelectObject(dc, font));
    const int old_extra = SetTextCharacterExtra(dc, extra);
    SIZE size{};
    GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &size);
    SetTextCharacterExtra(dc, old_extra);
    SelectObject(dc, old_font);
    return size.cx;
}

std::wstring widen(const std::string& text) {
    if (text.empty()) return std::wstring();
    const int len = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
    if (len <= 0) return std::wstring();
    std::wstring out(static_cast<std::size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), &out[0], len);
    return out;
}

HFONT make_font(int pixel_height, int weight) {
    return CreateFontW(-S(pixel_height), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
}

void create_fonts() {
    g_ui.fontSub = make_font(12, 600);
    g_ui.fontSmall = make_font(11, 600);
    g_ui.fontLog = make_font(12, 500);
    g_ui.fontProgress = make_font(14, 700);
    g_ui.fontButton = make_font(16, 800);
}

void destroy_fonts() {
    HFONT* fonts[] = {&g_ui.fontSub, &g_ui.fontSmall,
                      &g_ui.fontLog, &g_ui.fontProgress, &g_ui.fontButton};
    for (HFONT* font : fonts) {
        if (*font) {
            DeleteObject(*font);
            *font = nullptr;
        }
    }
}

COLORREF log_color(x3d::LogKind kind) {
    switch (kind) {
        case x3d::LogKind::Ok: return RGB(255, 74, 74);
        case x3d::LogKind::Info: return kRedMid;
        case x3d::LogKind::Warn: return kTextPale;
        case x3d::LogKind::Error: return kWhite;
    }
    return RGB(255, 74, 74);
}

void draw_action_button(HDC dc, const RECT& r, const std::wstring& label, bool enabled,
                        bool hover, bool pressed, bool running, bool secondary) {
    COLORREF border = secondary ? RGB(163, 34, 34) : kRed;
    COLORREF text = secondary ? RGB(212, 59, 59) : RGB(255, 48, 48);
    COLORREF fill = RGB(10, 4, 4);

    if (!enabled) {
        if (running) {
            border = kRed;
            text = RGB(255, 56, 56);
            fill = RGB(14, 4, 4);
        } else {
            border = RGB(90, 20, 20);
            text = RGB(110, 32, 32);
            fill = RGB(8, 4, 4);
        }
    } else if (pressed) {
        fill = RGB(184, 20, 20);
        border = kRed;
        text = kBg;
    } else if (hover) {
        fill = secondary ? RGB(212, 59, 59) : kRed;
        border = secondary ? kRed : RGB(255, 106, 106);
        text = kBg;
    }

    fill_rect(dc, r, fill);
    frame_rect(dc, r, border, S(2));
    draw_text(dc, label, r, text, g_ui.fontButton,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE, S(2));
}

void paint(HDC dc, int width, int height) {
    // Background + subtle CRT scanlines.
    fill_rect(dc, RECT{0, 0, width, height}, kBg);
    const int scan_step = (S(3) > 1) ? S(3) : 3;
    for (int y = 0; y < height; y += scan_step) {
        fill_rect(dc, RECT{0, y, width, y + 1}, RGB(11, 7, 7));
    }
    frame_rect(dc, RECT{0, 0, width, height}, kRed, S(1));

    // Title bar.
    fill_rect(dc, RECT{0, 0, width, S(30)}, kTitleBg);
    fill_rect(dc, RECT{0, S(30) - 1, width, S(30)}, kRedDark);
    draw_text(dc, L"x3d://cs2  //  injector", RECT{S(12), 0, width / 2, S(30)},
              RGB(179, 58, 58), g_ui.fontSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    auto draw_window_button = [&](const RECT& r, const wchar_t* glyph, int id, bool is_close) {
        const bool hover = (g_ui.hover == id);
        if (hover) {
            fill_rect(dc, r, is_close ? kRed : RGB(143, 20, 20));
        }
        const COLORREF color = hover ? (is_close ? kBg : kWhite) : RGB(179, 58, 58);
        draw_text(dc, glyph, r, color, g_ui.fontSmall, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    };
    draw_window_button(rcCloseButton(), L"X", 2, true);
    draw_window_button(rcMinButton(), L"_", 1, false);

    // Brand: transparent x3d wordmark logo below the title bar.
    const int logo_w = S(123);
    const int logo_h = S(72);
    draw_logo(dc, (width - logo_w) / 2, S(33), logo_w, logo_h);

    // Subtitle with blinking terminal cursor.
    const std::wstring subtitle = L"root@x3d:~# cs2 injector";
    const int sub_w = text_width(dc, subtitle, g_ui.fontSub);
    const int cursor_w = S(7);
    const int total_w = sub_w + S(6) + cursor_w;
    const int sub_x = (width - total_w) / 2;
    draw_text(dc, subtitle, RECT{sub_x, S(108), sub_x + sub_w + S(2), S(130)},
              kRedMid, g_ui.fontSub, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    if (g_ui.state.cursor_on) {
        RECT cursor{sub_x + sub_w + S(6), S(118), sub_x + sub_w + S(6) + cursor_w, S(130)};
        fill_rect(dc, cursor, RGB(255, 48, 48));
    }

    // Detected host platform (Windows version or Linux distro + architecture).
    const x3d::PlatformInfo& pinfo = x3d::platform_info();
    const std::wstring host_prefix = L"HOST // ";
    const std::wstring host_text = widen(pinfo.host_line);
    const int host_prefix_w = text_width(dc, host_prefix, g_ui.fontSmall);
    const int host_text_w = text_width(dc, host_text, g_ui.fontSmall);
    const int host_x = (width - (host_prefix_w + host_text_w)) / 2;
    draw_text(dc, host_prefix, RECT{host_x, S(132), host_x + host_prefix_w + S(2), S(150)},
              RGB(156, 44, 44), g_ui.fontSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    draw_text(dc, host_text,
              RECT{host_x + host_prefix_w, S(132), host_x + host_prefix_w + host_text_w + S(2), S(150)},
              RGB(255, 106, 106), g_ui.fontSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // Separator.
    fill_rect(dc, RECT{S(28), S(156), S(x3d::kWindowW - 28), S(156) + S(1)}, kRedDark);

    // Status row.
    const int status_top = S(162);
    const int status_bottom = S(180);
    draw_text(dc, L"STATUS", RECT{S(28), status_top, S(95), status_bottom},
              RGB(138, 42, 42), g_ui.fontSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    const int cap_w = text_width(dc, L"STATUS", g_ui.fontSmall);
    const std::wstring status = g_ui.restart_pending
                                    ? L"RESTARTING"
                                    : widen(g_ui.state.status_text());
    draw_text(dc, status, RECT{S(28) + cap_w + S(8), status_top, S(250), status_bottom},
              (g_ui.state.busy() || g_ui.restart_pending) ? kTextPale : RGB(255, 56, 56),
              g_ui.fontSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    const std::wstring meta = widen(g_ui.state.meta_text());
    draw_text(dc, meta, RECT{S(x3d::kWindowW / 2), status_top, S(x3d::kWindowW - 28), status_bottom},
              g_ui.state.outdated ? kWhite : kTextDim, g_ui.fontSmall,
              DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    // Log panel.
    const RECT panel{S(28), S(186), S(x3d::kWindowW - 28), S(302)};
    fill_rect(dc, panel, kPanelBg);
    frame_rect(dc, panel, kRedDeep, S(1));
    fill_rect(dc, RECT{panel.left, panel.top, panel.left + S(3), panel.bottom}, kRed);

    const int line_height = S(19);
    int line_y = panel.top + S(9);
    for (const x3d::LogLine& line : g_ui.state.logs) {
        const std::wstring text = L"[" + widen(line.tag) + L"] " + widen(line.text);
        const RECT line_rect{panel.left + S(14), line_y, panel.right - S(10), line_y + line_height};
        draw_text(dc, text, line_rect, log_color(line.kind), g_ui.fontLog,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        line_y += line_height;
    }

    // ASCII progress bar.
    const std::wstring bar = widen(g_ui.state.progress_bar());
    draw_text(dc, bar, RECT{S(28), S(308), S(x3d::kWindowW - 28), S(332)},
              RGB(255, 48, 48), g_ui.fontProgress, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // Action buttons.
    const bool busy = g_ui.state.busy() || g_ui.restart_pending;
    const std::wstring inject_label = (g_ui.state.op == x3d::Op::Inject) ? L"INJECTING..." : L"INJECT";
    const std::wstring update_label = (g_ui.state.op == x3d::Op::Update) ? L"UPDATING..." : L"UPDATE";
    draw_action_button(dc, rcInjectButton(), inject_label, !busy, g_ui.hover == 3,
                       g_ui.inject_down, g_ui.state.op == x3d::Op::Inject, false);
    draw_action_button(dc, rcUpdateButton(), update_label, !busy, g_ui.hover == 4,
                       g_ui.update_down, g_ui.state.op == x3d::Op::Update, true);

    // Footer.
    const std::wstring foot_left = widen(std::string(x3d::kVersion) + " // offsets + inject");
    draw_text(dc, foot_left, RECT{S(28), S(408), S(x3d::kWindowW / 2), S(428)},
              RGB(111, 34, 34), g_ui.fontSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    const std::wstring backend = L"backend // " + widen(x3d::runtime_backend_label());
    draw_text(dc, backend, RECT{S(x3d::kWindowW / 2), S(408), S(x3d::kWindowW - 28), S(428)},
              RGB(111, 34, 34), g_ui.fontSmall, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
}

void update_hover(HWND hwnd, int x, int y) {
    POINT p{x, y};
    int hover = 0;
    const bool buttons_blocked = g_ui.state.busy() || g_ui.restart_pending;
    if (in_rect(rcCloseButton(), p)) {
        hover = 2;
    } else if (in_rect(rcMinButton(), p)) {
        hover = 1;
    } else if (!buttons_blocked && in_rect(rcInjectButton(), p)) {
        hover = 3;
    } else if (!buttons_blocked && in_rect(rcUpdateButton(), p)) {
        hover = 4;
    }
    if (hover != g_ui.hover) {
        g_ui.hover = hover;
        InvalidateRect(hwnd, nullptr, FALSE);
    }
    if (!g_ui.tracking_mouse) {
        TRACKMOUSEEVENT track{};
        track.cbSize = sizeof(track);
        track.dwFlags = TME_LEAVE;
        track.hwndTrack = hwnd;
        TrackMouseEvent(&track);
        g_ui.tracking_mouse = true;
    }
}

std::wstring known_folder_w(int csidl) {
    wchar_t path[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, csidl, nullptr, SHGFP_TYPE_CURRENT, path))) {
        return std::wstring();
    }
    return std::wstring(path);
}

HICON load_installed_icon(int metric) {
    const std::wstring icon = widen(updater::icon_path());
    if (!icon.empty()) {
        const int cx = GetSystemMetrics(metric);
        HICON loaded = static_cast<HICON>(LoadImageW(nullptr, icon.c_str(), IMAGE_ICON, cx, cx,
                                                     LR_LOADFROMFILE));
        if (loaded) return loaded;
    }
    return LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
}

void apply_window_icon(HWND hwnd) {
    HICON big = load_installed_icon(SM_CXICON);
    HICON small = load_installed_icon(SM_CXSMICON);
    if (big) {
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(big));
        SetClassLongPtrW(hwnd, GCLP_HICON, reinterpret_cast<LONG_PTR>(big));
    }
    if (small) {
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(small));
        SetClassLongPtrW(hwnd, GCLP_HICONSM, reinterpret_cast<LONG_PTR>(small));
    }
}

bool update_shortcut_icon(const std::wstring& lnk, const std::wstring& target,
                          const std::wstring& workdir, const std::wstring& icon) {
    if (lnk.empty() || GetFileAttributesW(lnk.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    IShellLinkW* link = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IShellLinkW, reinterpret_cast<void**>(&link));
    if (FAILED(hr) || !link) return false;
    bool ok = false;
    IPersistFile* file = nullptr;
    hr = link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file));
    if (SUCCEEDED(hr) && file) {
        if (SUCCEEDED(file->Load(lnk.c_str(), STGM_READWRITE))) {
            link->SetPath(target.c_str());
            link->SetWorkingDirectory(workdir.c_str());
            link->SetDescription(L"x3d - CS2 injector + cheat");
            link->SetIconLocation(icon.c_str(), 0);
            ok = SUCCEEDED(file->Save(lnk.c_str(), TRUE));
        }
        file->Release();
    }
    link->Release();
    return ok;
}

void refresh_icon_shell(HWND hwnd) {
    const std::wstring icon = widen(updater::icon_path());
    const std::wstring exe = widen(updater::app_binary_path());
    const std::size_t slash = exe.find_last_of(L"\\/");
    const std::wstring dir = slash == std::wstring::npos ? std::wstring() : exe.substr(0, slash);

    // Repoint every existing x3d shortcut (Desktop, Start Menu, taskbar pin)
    // to the freshly downloaded x3d.ico, including shortcuts created by old
    // installers that pointed at x3d.exe icon resource index 0.
    std::vector<std::wstring> shortcuts;
    auto add_shortcut = [&](int csidl, const wchar_t* leaf) {
        const std::wstring base = known_folder_w(csidl);
        if (!base.empty()) shortcuts.push_back(base + L"\\" + leaf);
    };
    add_shortcut(CSIDL_DESKTOPDIRECTORY, L"x3d.lnk");
    add_shortcut(CSIDL_PROGRAMS, L"x3d.lnk");
    add_shortcut(CSIDL_COMMON_DESKTOPDIRECTORY, L"x3d.lnk");
    add_shortcut(CSIDL_COMMON_PROGRAMS, L"x3d.lnk");
    wchar_t appdata[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH) > 0) {
        shortcuts.push_back(std::wstring(appdata) +
                            L"\\Microsoft\\Internet Explorer\\Quick Launch\\User Pinned\\TaskBar\\x3d.lnk");
        shortcuts.push_back(std::wstring(appdata) +
                            L"\\Microsoft\\Windows\\Start Menu\\Programs\\x3d.lnk");
    }
    for (const std::wstring& lnk : shortcuts) {
        if (update_shortcut_icon(lnk, exe, dir, icon)) {
            SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, lnk.c_str(), nullptr);
        }
    }

    if (!icon.empty()) {
        SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, icon.c_str(), nullptr);
    }
    if (!exe.empty()) {
        SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, exe.c_str(), nullptr);
    }
    const std::wstring desktop = known_folder_w(CSIDL_DESKTOPDIRECTORY);
    if (!desktop.empty()) SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, desktop.c_str(), nullptr);
    const std::wstring programs = known_folder_w(CSIDL_PROGRAMS);
    if (!programs.empty()) SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, programs.c_str(), nullptr);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);

    if (hwnd) apply_window_icon(hwnd);

    // Rebuild the Explorer icon cache (Windows 10/11) so changed icons show
    // immediately without re-login.
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    wchar_t cmd[] = L"ie4uinit.exe -show";
    if (CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                       nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

void restart_self(HWND hwnd) {
    const std::wstring exe = widen(updater::app_binary_path());
    const std::size_t slash = exe.find_last_of(L"\\/");
    const std::wstring dir = slash == std::wstring::npos ? std::wstring() : exe.substr(0, slash);
    std::wstring cmd = L"\"" + exe + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const BOOL ok = !exe.empty() &&
                    CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr,
                                   dir.empty() ? nullptr : dir.c_str(), &si, &pi);
    if (ok) {
        // New x3d.exe is running as a separate process; close the old one fully.
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        DestroyWindow(hwnd);
    } else {
        g_ui.restart_pending = false;
        g_ui.state.add_log(" !! ", x3d::LogKind::Error, "restart failed: launch x3d.exe");
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

void schedule_restart(HWND hwnd) {
    if (g_ui.restart_pending) return;
    g_ui.restart_pending = true;
    if (g_ui.restart_timer == 0) {
        g_ui.restart_timer = SetTimer(hwnd, 3, 700, nullptr);
    }
    InvalidateRect(hwnd, nullptr, FALSE);
}

void start_operation(HWND hwnd, x3d::Op op, bool auto_mode = false) {
    if (g_ui.state.busy() || g_ui.restart_pending) return;
    g_ui.state.start(op);
    if (op == x3d::Op::Update) {
        const std::string local_app_version = g_ui.state.local_app_version;
        const std::string local_cheat_version = g_ui.local_cheat_version;
        g_ui.update_job = x3d::start_job<updater::MenuUpdateResult>(
            [local_app_version, local_cheat_version, auto_mode]() {
                return updater::update_everything(local_app_version, local_cheat_version,
                                                  !auto_mode);
            });
    } else if (op == x3d::Op::Inject) {
        g_ui.inject_job = x3d::start_job<x3d::InjectResult>([]() {
            return x3d::run_inject();
        });
    }
    if (g_ui.anim_timer == 0) {
        g_ui.anim_timer = SetTimer(hwnd, 1, 28, nullptr);
    }
    InvalidateRect(hwnd, nullptr, FALSE);
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_CREATE:
            create_fonts();
            g_ui.cursor_timer = SetTimer(hwnd, 2, 530, nullptr);
            g_ui.state.local_app_version = x3d::kVersion;
            g_ui.local_cheat_version = updater::local_cheat_version(x3d::kCheatVersion);
            g_ui.check_job = x3d::start_job<x3d::StartupCheckResult>(
                [app_version = std::string(x3d::kVersion),
                 local_version = g_ui.local_cheat_version]() {
                    return x3d::run_startup_check(app_version, local_version);
                });
            return 0;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT client{};
            GetClientRect(hwnd, &client);
            const int w = client.right - client.left;
            const int h = client.bottom - client.top;

            HDC mem_dc = CreateCompatibleDC(hdc);
            HBITMAP bitmap = CreateCompatibleBitmap(hdc, w, h);
            HBITMAP old_bitmap = static_cast<HBITMAP>(SelectObject(mem_dc, bitmap));

            paint(mem_dc, w, h);

            BitBlt(hdc, 0, 0, w, h, mem_dc, 0, 0, SRCCOPY);
            SelectObject(mem_dc, old_bitmap);
            DeleteObject(bitmap);
            DeleteDC(mem_dc);
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_MOUSEMOVE:
            update_hover(hwnd, GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
            return 0;

        case WM_MOUSELEAVE:
            g_ui.tracking_mouse = false;
            if (g_ui.hover != 0) {
                g_ui.hover = 0;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_LBUTTONDOWN: {
            SetFocus(hwnd);
            const int x = GET_X_LPARAM(lparam);
            const int y = GET_Y_LPARAM(lparam);
            POINT p{x, y};
            if (in_rect(rcCloseButton(), p)) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
                return 0;
            }
            if (in_rect(rcMinButton(), p)) {
                ShowWindow(hwnd, SW_MINIMIZE);
                return 0;
            }
            if (y < S(30)) {
                ReleaseCapture();
                SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
                return 0;
            }
            if (!g_ui.state.busy() && !g_ui.restart_pending && in_rect(rcInjectButton(), p)) {
                g_ui.inject_down = true;
                SetCapture(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (!g_ui.state.busy() && !g_ui.restart_pending && in_rect(rcUpdateButton(), p)) {
                g_ui.update_down = true;
                SetCapture(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            const int x = GET_X_LPARAM(lparam);
            const int y = GET_Y_LPARAM(lparam);
            POINT p{x, y};
            const bool was_inject = g_ui.inject_down;
            const bool was_update = g_ui.update_down;
            if (was_inject || was_update) {
                g_ui.inject_down = false;
                g_ui.update_down = false;
                ReleaseCapture();
                if (was_inject && in_rect(rcInjectButton(), p)) {
                    start_operation(hwnd, x3d::Op::Inject);
                } else if (was_update && in_rect(rcUpdateButton(), p)) {
                    start_operation(hwnd, x3d::Op::Update);
                }
                g_ui.tracking_mouse = false;
                update_hover(hwnd, x, y);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        case WM_CAPTURECHANGED:
            if (g_ui.inject_down || g_ui.update_down) {
                g_ui.inject_down = false;
                g_ui.update_down = false;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_SETCURSOR:
            if (LOWORD(lparam) == HTCLIENT) {
                POINT pt{};
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                const bool is_button =
                    in_rect(rcCloseButton(), pt) || in_rect(rcMinButton(), pt) ||
                    (!g_ui.state.busy() && !g_ui.restart_pending &&
                     (in_rect(rcInjectButton(), pt) || in_rect(rcUpdateButton(), pt)));
                if (is_button) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
            }
            break;

        case WM_TIMER:
            if (wparam == 1) {
                if (g_ui.update_job) {
                    updater::MenuUpdateResult result;
                    if (x3d::poll_job(g_ui.update_job, result)) {
                        g_ui.update_job.reset();
                        if (result.cheat.ok) g_ui.local_cheat_version = result.cheat.version;
                        const bool restart = x3d::apply_update_result(g_ui.state, result);
                        if (result.manifest.ok) refresh_icon_shell(hwnd);
                        if (restart) schedule_restart(hwnd);
                    }
                }
                if (g_ui.inject_job) {
                    x3d::InjectResult result;
                    if (x3d::poll_job(g_ui.inject_job, result)) {
                        g_ui.inject_job.reset();
                        x3d::apply_inject_result(g_ui.state, result);
                    }
                }
                if (!g_ui.state.tick()) {
                    KillTimer(hwnd, 1);
                    g_ui.anim_timer = 0;
                }
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wparam == 2) {
                if (g_ui.check_job) {
                    x3d::StartupCheckResult result;
                    if (x3d::poll_job(g_ui.check_job, result)) {
                        g_ui.check_job.reset();
                        const bool release_differs = result.update.ok && result.update.cheat_outdated;
                        x3d::apply_startup_check(g_ui.state, result);
                        if (!g_ui.auto_update_attempted && release_differs &&
                            !g_ui.state.busy() && !g_ui.restart_pending) {
                            g_ui.auto_update_attempted = true;
                            start_operation(hwnd, x3d::Op::Update, true);
                        }
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                }
                g_ui.state.cursor_on = !g_ui.state.cursor_on;
                RECT cursor_area{S(140), S(104), S(x3d::kWindowW - 140), S(134)};
                InvalidateRect(hwnd, &cursor_area, FALSE);
                return 0;
            }
            if (wparam == 3) {
                KillTimer(hwnd, 3);
                g_ui.restart_timer = 0;
                restart_self(hwnd);
                return 0;
            }
            break;

        case WM_KEYDOWN:
            if (wparam == VK_ESCAPE) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
                return 0;
            }
            break;

        case WM_DESTROY:
            if (g_ui.anim_timer != 0) {
                KillTimer(hwnd, 1);
                g_ui.anim_timer = 0;
            }
            if (g_ui.cursor_timer != 0) {
                KillTimer(hwnd, 2);
                g_ui.cursor_timer = 0;
            }
            if (g_ui.restart_timer != 0) {
                KillTimer(hwnd, 3);
                g_ui.restart_timer = 0;
            }
            g_ui.update_job.reset();
            g_ui.inject_job.reset();
            g_ui.check_job.reset();
            destroy_fonts();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

} // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int show_cmd) {
    SetProcessDPIAware();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    // Remove leftovers from a previous self-update (the old running image is
    // renamed to x3d.exe.old before the replacement is moved into place).
    {
        wchar_t self_path[4096] = {};
        if (GetModuleFileNameW(nullptr, self_path,
                               static_cast<DWORD>(sizeof(self_path) / sizeof(self_path[0]))) > 0) {
            const std::wstring exe(self_path);
            DeleteFileW((exe + L".old").c_str());
            DeleteFileW((exe + L".new").c_str());
        }
    }

    HDC screen = GetDC(nullptr);
    const int dpi = GetDeviceCaps(screen, LOGPIXELSX);
    ReleaseDC(nullptr, screen);
    g_scale = static_cast<float>(dpi) / 96.0f;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = window_proc;
    wc.hInstance = instance;
    wc.hIcon = load_installed_icon(SM_CXICON);
    wc.hIconSm = load_installed_icon(SM_CXSMICON);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = L"X3DMainWindow";
    if (!RegisterClassExW(&wc)) {
        CoUninitialize();
        return 1;
    }

    const int w = S(x3d::kWindowW);
    const int h = S(x3d::kWindowH);
    const int screen_w = GetSystemMetrics(SM_CXSCREEN);
    const int screen_h = GetSystemMetrics(SM_CYSCREEN);
    const int x = (screen_w - w) / 2;
    const int y = (screen_h - h) / 2;

    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, wc.lpszClassName, L"x3d", WS_POPUP,
                                x, y, w, h, nullptr, nullptr, instance, nullptr);
    if (!hwnd) {
        CoUninitialize();
        return 1;
    }
    apply_window_icon(hwnd);

    ShowWindow(hwnd, show_cmd == 0 ? SW_SHOWNORMAL : show_cmd);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoUninitialize();
    return static_cast<int>(msg.wParam);
}
