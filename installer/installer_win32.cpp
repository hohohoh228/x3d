#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <windowsx.h>

#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

#include "app_common.h"
#include "x3d_logo_bmp.h"

extern "C" const unsigned char kEmbeddedX3D[];
extern "C" const unsigned char kEmbeddedX3DEnd[];
extern "C" const unsigned char kEmbeddedCheat[];
extern "C" const unsigned char kEmbeddedCheatEnd[];
extern "C" const unsigned char kEmbeddedDll[];
extern "C" const unsigned char kEmbeddedDllEnd[];
extern "C" const unsigned char kEmbeddedIcon[];
extern "C" const unsigned char kEmbeddedIconEnd[];

namespace {

constexpr int kWinW = 560;
constexpr int kWinH = 472;
constexpr std::size_t kMaxLogLines = 8;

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

enum class Phase { Idle, Installing, Done, Failed };

enum class LogKind { Ok, Info, Warn, Error };

struct LogLine {
    std::wstring tag;
    LogKind kind;
    std::wstring text;
};

struct Installer {
    Phase phase = Phase::Idle;
    int progress = 0;
    int step = 0;
    bool cursor_on = true;
    bool button_down = false;
    int hover = 0; // 1 = close, 2 = main button
    bool tracking_mouse = false;
    UINT_PTR anim_timer = 0;
    UINT_PTR cursor_timer = 0;

    std::wstring install_dir;
    std::wstring target_exe;
    std::wstring icon_path;
    std::wstring cheat_dir;
    std::wstring cheat_exe;
    std::wstring cheat_dll;
    std::wstring config_path;
    std::wstring desktop_dir;
    std::wstring programs_dir;

    std::wstring steam_dir;
    std::wstring cs2_dir;
    std::wstring cs2_exe;
    std::wstring client_dll;
    bool steam_found = false;
    bool cs2_found = false;

    std::vector<LogLine> logs;

    HFONT fontSub = nullptr;
    HFONT fontSmall = nullptr;
    HFONT fontLog = nullptr;
    HFONT fontProgress = nullptr;
    HFONT fontButton = nullptr;
};

Installer g_app;

bool in_rect(const RECT& r, POINT p) {
    return PtInRect(&r, p) != FALSE;
}

RECT rcCloseButton() {
    return RECT{S(kWinW - 36), 0, S(kWinW), S(30)};
}

RECT rcMainButton() {
    return RECT{S(28), S(380), S(kWinW - 28), S(434)};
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

HFONT make_font(int pixel_height, int weight) {
    return CreateFontW(-S(pixel_height), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
}

void create_fonts() {
    g_app.fontSub = make_font(12, 600);
    g_app.fontSmall = make_font(11, 600);
    g_app.fontLog = make_font(12, 500);
    g_app.fontProgress = make_font(14, 700);
    g_app.fontButton = make_font(16, 800);
}

void destroy_fonts() {
    HFONT* fonts[] = {&g_app.fontSub, &g_app.fontSmall,
                      &g_app.fontLog, &g_app.fontProgress, &g_app.fontButton};
    for (HFONT* font : fonts) {
        if (*font) {
            DeleteObject(*font);
            *font = nullptr;
        }
    }
}

COLORREF log_color(LogKind kind) {
    switch (kind) {
        case LogKind::Ok: return RGB(255, 74, 74);
        case LogKind::Info: return kRedMid;
        case LogKind::Warn: return kTextPale;
        case LogKind::Error: return kWhite;
    }
    return RGB(255, 74, 74);
}

void add_log(const wchar_t* tag, LogKind kind, const std::wstring& text) {
    g_app.logs.push_back(LogLine{tag, kind, text});
    while (g_app.logs.size() > kMaxLogLines) {
        g_app.logs.erase(g_app.logs.begin());
    }
}

std::wstring known_folder(int csidl) {
    wchar_t path[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, csidl, nullptr, SHGFP_TYPE_CURRENT, path))) {
        return std::wstring();
    }
    return std::wstring(path);
}

// ---------------------------------------------------------------------------
// Small Win32 / text helpers
// ---------------------------------------------------------------------------

std::wstring trim_w(const std::wstring& in) {
    std::size_t a = 0;
    while (a < in.size() && (in[a] == L' ' || in[a] == L'\t' || in[a] == L'\r' || in[a] == L'\n')) ++a;
    std::size_t b = in.size();
    while (b > a && (in[b - 1] == L' ' || in[b - 1] == L'\t' || in[b - 1] == L'\r' || in[b - 1] == L'\n')) --b;
    return in.substr(a, b - a);
}

std::wstring normalize_path(std::wstring path) {
    path = trim_w(path);
    for (wchar_t& c : path) {
        if (c == L'/') c = L'\\';
    }
    while (path.size() > 3 && path.back() == L'\\') path.pop_back();
    if (path.size() == 2 && path[1] == L':') path += L'\\';
    return path;
}

std::wstring join_path(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    std::wstring out = a;
    if (out.back() != L'\\' && out.back() != L'/') out += L'\\';
    out += b;
    return out;
}

bool path_ends_with(const std::wstring& path, const wchar_t* suffix) {
    const std::wstring s(suffix);
    if (path.size() < s.size()) return false;
    const std::wstring tail = path.substr(path.size() - s.size());
    if (tail.size() != s.size()) return false;
    for (std::size_t i = 0; i < s.size(); ++i) {
        wchar_t a = tail[i];
        wchar_t b = s[i];
        if (a >= L'A' && a <= L'Z') a += 32;
        if (b >= L'A' && b <= L'Z') b += 32;
        if (a != b) return false;
    }
    return true;
}

bool dir_exists(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool file_exists(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring get_env_w(const wchar_t* name) {
    wchar_t buf[1024] = {};
    const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf)) return std::wstring();
    return std::wstring(buf, n);
}

std::wstring read_reg_string(HKEY root, const wchar_t* subkey, const wchar_t* value) {
    wchar_t buf[1024] = {};
    DWORD size = sizeof(buf);
    DWORD type = 0;
    const LSTATUS rc = RegGetValueW(root, subkey, value, RRF_RT_REG_SZ, &type, buf, &size);
    if (rc != ERROR_SUCCESS) return std::wstring();
    return trim_w(std::wstring(buf));
}

std::string to_utf8(const std::wstring& text) {
    if (text.empty()) return std::string();
    const int len = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                        nullptr, 0, nullptr, nullptr);
    if (len <= 0) return std::string();
    std::string out(static_cast<std::size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        &out[0], len, nullptr, nullptr);
    return out;
}

std::wstring from_utf8(const std::string& text) {
    if (text.empty()) return std::wstring();
    const int len = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (len <= 0) return std::wstring();
    std::wstring out(static_cast<std::size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &out[0], len);
    return out;
}

std::string read_text_file(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return std::string();
    const DWORD size = GetFileSize(file, nullptr);
    if (size == INVALID_FILE_SIZE || size > 8u * 1024u * 1024u) {
        CloseHandle(file);
        return std::string();
    }
    std::string data(static_cast<std::size_t>(size), '\0');
    DWORD read = 0;
    BOOL ok = TRUE;
    if (size > 0) {
        ok = ReadFile(file, &data[0], size, &read, nullptr);
    }
    CloseHandle(file);
    if (!ok) return std::string();
    data.resize(read);
    return data;
}

bool ensure_dir(const std::wstring& path) {
    if (dir_exists(path)) return true;
    if (CreateDirectoryW(path.c_str(), nullptr)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS && dir_exists(path);
}

bool write_bytes(const std::wstring& path, const unsigned char* data, std::size_t size) {
    if (size > 0xFFFFFFFFu) return false;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const BOOL ok = WriteFile(file, data, static_cast<DWORD>(size), &written, nullptr);
    CloseHandle(file);
    return ok && written == size;
}

bool write_text_file(const std::wstring& path, const std::string& text) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const BOOL ok = text.empty() ? TRUE
                                 : WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(file);
    return ok && (text.empty() || written == text.size());
}

// ---------------------------------------------------------------------------
// Steam / CS2 detection
// ---------------------------------------------------------------------------

std::string unescape_vdf(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '\\' && i + 1 < in.size()) {
            const char next = in[i + 1];
            if (next == '\\' || next == '/' || next == '"') {
                out += next;
                ++i;
                continue;
            }
        }
        out += in[i];
    }
    return out;
}

bool looks_like_path(const std::string& s) {
    if (s.size() < 3) return false;
    if (s.find(":\\") != std::string::npos || s.find(":/") != std::string::npos) return true;
    if (s.rfind("\\\\", 0) == 0) return true;
    if (s.size() >= 2 && s[0] == '/' && s[1] != '/') return true;
    return false;
}

std::vector<std::string> quoted_tokens(const std::string& line) {
    std::vector<std::string> tokens;
    std::size_t i = 0;
    while (i < line.size()) {
        if (line[i] != '"') {
            ++i;
            continue;
        }
        ++i;
        std::string token;
        while (i < line.size() && line[i] != '"') {
            if (line[i] == '\\' && i + 1 < line.size()) {
                token += line[i];
                token += line[i + 1];
                i += 2;
            } else {
                token += line[i];
                ++i;
            }
        }
        if (i < line.size() && line[i] == '"') ++i;
        tokens.push_back(token);
    }
    return tokens;
}

std::vector<std::wstring> read_library_roots(const std::wstring& steam_dir) {
    std::vector<std::wstring> roots;
    const std::string data = read_text_file(join_path(join_path(steam_dir, L"steamapps"), L"libraryfolders.vdf"));
    if (data.empty()) return roots;

    std::size_t start = 0;
    while (start <= data.size()) {
        std::size_t end = data.find('\n', start);
        if (end == std::string::npos) end = data.size();
        std::string line = data.substr(start, end - start);
        start = end + 1;

        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::vector<std::string> tokens = quoted_tokens(line);
        if (tokens.size() < 2) continue;

        const std::string& key = tokens[0];
        const std::string& value = tokens[1];
        bool is_path = false;
        if (key == "path" || key == "Path") {
            is_path = true;
        } else if (!key.empty() && key.find_first_not_of("0123456789") == std::string::npos &&
                   looks_like_path(value)) {
            // Legacy libraryfolders.vdf: "1" "D:\\SteamLibrary"
            is_path = true;
        }
        if (!is_path) continue;

        const std::wstring path = normalize_path(from_utf8(unescape_vdf(value)));
        if (path.empty()) continue;
        bool duplicate = false;
        for (const std::wstring& existing : roots) {
            if (_wcsicmp(existing.c_str(), path.c_str()) == 0) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) roots.push_back(path);
    }
    return roots;
}

std::wstring find_steam_dir() {
    std::vector<std::wstring> candidates;
    auto add = [&](std::wstring p) {
        p = normalize_path(p);
        if (p.empty()) return;
        for (const std::wstring& existing : candidates) {
            if (_wcsicmp(existing.c_str(), p.c_str()) == 0) return;
        }
        candidates.push_back(p);
    };

    add(read_reg_string(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath"));
    add(read_reg_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath"));
    add(read_reg_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath"));

    const wchar_t* env_names[] = {L"ProgramFiles(x86)", L"ProgramFiles", L"ProgramW6432"};
    for (const wchar_t* name : env_names) {
        const std::wstring base = get_env_w(name);
        if (!base.empty()) add(join_path(base, L"Steam"));
    }

    for (wchar_t drive = L'C'; drive <= L'H'; ++drive) {
        const std::wstring root{drive, L':'};
        add(root + L"\\Steam");
        add(root + L"\\Program Files (x86)\\Steam");
        add(root + L"\\Program Files\\Steam");
        add(root + L"\\Games\\Steam");
    }

    for (const std::wstring& cand : candidates) {
        if (dir_exists(cand) && (file_exists(join_path(cand, L"steam.exe")) ||
                                 dir_exists(join_path(cand, L"steamapps")))) {
            return cand;
        }
    }
    for (const std::wstring& cand : candidates) {
        if (dir_exists(cand)) return cand;
    }
    return std::wstring();
}

std::wstring find_cs2_dir(const std::wstring& steam_dir) {
    std::vector<std::wstring> roots;
    auto add = [&](std::wstring p) {
        p = normalize_path(p);
        if (p.empty()) return;
        for (const std::wstring& existing : roots) {
            if (_wcsicmp(existing.c_str(), p.c_str()) == 0) return;
        }
        roots.push_back(p);
    };

    if (!steam_dir.empty()) {
        add(steam_dir);
        for (const std::wstring& lib : read_library_roots(steam_dir)) add(lib);
    }
    for (wchar_t drive = L'C'; drive <= L'H'; ++drive) {
        const std::wstring root{drive, L':'};
        add(root + L"\\SteamLibrary");
        add(root + L"\\Games\\SteamLibrary");
        add(root + L"\\Steam");
    }

    for (const std::wstring& root : roots) {
        std::wstring candidate;
        if (path_ends_with(root, L"\\steamapps")) {
            candidate = join_path(join_path(root, L"common"), L"Counter-Strike Global Offensive");
        } else {
            candidate = join_path(join_path(join_path(root, L"steamapps"), L"common"),
                                  L"Counter-Strike Global Offensive");
        }
        if (dir_exists(candidate)) return candidate;
    }
    return std::wstring();
}

void resolve_cs2_files() {
    g_app.cs2_exe.clear();
    g_app.client_dll.clear();
    if (!g_app.cs2_found) return;

    const wchar_t* exe_candidates[] = {
        L"game\\bin\\win64\\cs2.exe",
        L"cs2.exe",
        L"game\\csgo\\bin\\win64\\cs2.exe",
    };
    for (const wchar_t* rel : exe_candidates) {
        const std::wstring path = join_path(g_app.cs2_dir, rel);
        if (file_exists(path)) {
            g_app.cs2_exe = path;
            break;
        }
    }

    const wchar_t* dll_candidates[] = {
        L"game\\csgo\\bin\\win64\\client.dll",
        L"game\\bin\\win64\\client.dll",
        L"client.dll",
    };
    for (const wchar_t* rel : dll_candidates) {
        const std::wstring path = join_path(g_app.cs2_dir, rel);
        if (file_exists(path)) {
            g_app.client_dll = path;
            break;
        }
    }
}

void detect_game() {
    g_app.steam_dir = find_steam_dir();
    g_app.steam_found = !g_app.steam_dir.empty();
    g_app.cs2_dir = find_cs2_dir(g_app.steam_dir);
    g_app.cs2_found = !g_app.cs2_dir.empty();
    resolve_cs2_files();
}

// ---------------------------------------------------------------------------
// Installer state / paths
// ---------------------------------------------------------------------------

std::wstring progress_bar_text(int progress) {
    constexpr int kCells = 22;
    const int filled = (progress * kCells + 50) / 100;
    std::wstring bar = L"[";
    for (int i = 0; i < kCells; ++i) {
        bar += (i < filled) ? L"\u2588" : L"\u2591";
    }
    bar += L"] ";
    wchar_t pct[8] = {};
    std::swprintf(pct, 8, L"%3d%%", progress);
    bar += pct;
    return bar;
}

std::wstring status_text() {
    switch (g_app.phase) {
        case Phase::Installing: return L"INSTALLING";
        case Phase::Done: return L"INSTALLED";
        case Phase::Failed: return L"FAILED";
        default: return L"READY";
    }
}

std::wstring main_button_text() {
    switch (g_app.phase) {
        case Phase::Installing: return L"INSTALLING...";
        case Phase::Done: return L"LAUNCH x3d";
        case Phase::Failed: return L"RETRY INSTALL";
        default: return L"INSTALL x3d";
    }
}

void init_paths() {
    const std::wstring local = known_folder(CSIDL_LOCAL_APPDATA);
    g_app.install_dir = local.empty() ? L"x3d" : (local + L"\\x3d");
    g_app.target_exe = g_app.install_dir + L"\\x3d.exe";
    g_app.icon_path = g_app.install_dir + L"\\x3d.ico";
    g_app.cheat_dir = g_app.install_dir + L"\\cheat";
    g_app.cheat_exe = g_app.cheat_dir + L"\\cs2-cheat.exe";
    g_app.cheat_dll = g_app.cheat_dir + L"\\cs2-cheat.dll";
    g_app.config_path = g_app.install_dir + L"\\config.ini";
    g_app.desktop_dir = known_folder(CSIDL_DESKTOPDIRECTORY);
    g_app.programs_dir = known_folder(CSIDL_PROGRAMS);
    detect_game();
}

void reset_logs_for_install() {
    g_app.logs.clear();
    const x3d::PlatformInfo& pinfo = x3d::platform_info();
    add_log(L" OK ", LogKind::Ok, L"host: " + from_utf8(pinfo.log_label));

    if (g_app.steam_found) {
        add_log(L" OK ", LogKind::Ok, L"steam: " + g_app.steam_dir);
    } else {
        add_log(L" !! ", LogKind::Warn, L"steam folder not found");
    }

    if (g_app.cs2_found) {
        add_log(L" OK ", LogKind::Ok, L"cs2: " + g_app.cs2_dir);
        if (!g_app.cs2_exe.empty() && !g_app.client_dll.empty()) {
            add_log(L" OK ", LogKind::Ok, L"inject target: cs2.exe + client.dll");
        } else {
            add_log(L" .. ", LogKind::Info, L"inject target: cs2.exe + client.dll (partial)");
        }
    } else {
        add_log(L" !! ", LogKind::Warn, L"cs2 folder not found (steam app 730)");
        add_log(L" .. ", LogKind::Info, L"inject target: not resolved yet");
    }
    add_log(L" .. ", LogKind::Info, L"ready: install x3d + cs2-cheat");
}

void paint(HDC dc, int width, int height) {
    fill_rect(dc, RECT{0, 0, width, height}, kBg);
    const int scan_step = (S(3) > 1) ? S(3) : 3;
    for (int y = 0; y < height; y += scan_step) {
        fill_rect(dc, RECT{0, y, width, y + 1}, RGB(11, 7, 7));
    }
    frame_rect(dc, RECT{0, 0, width, height}, kRed, S(1));

    // Title bar.
    fill_rect(dc, RECT{0, 0, width, S(30)}, kTitleBg);
    fill_rect(dc, RECT{0, S(30) - 1, width, S(30)}, kRedDark);
    draw_text(dc, L"x3d://installer  //  windows x64", RECT{S(12), 0, width - S(50), S(30)},
              RGB(179, 58, 58), g_app.fontSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    if (g_app.hover == 1) {
        fill_rect(dc, rcCloseButton(), kRed);
    }
    draw_text(dc, L"X", rcCloseButton(), g_app.hover == 1 ? kBg : RGB(179, 58, 58),
              g_app.fontSmall, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // Brand: transparent x3d wordmark logo below the title bar.
    const int logo_w = S(120);
    const int logo_h = S(70);
    draw_logo(dc, (width - logo_w) / 2, S(32), logo_w, logo_h);

    // Subtitle with blinking cursor.
    const std::wstring subtitle = L"setup@x3d:~# windows installer";
    const int sub_w = text_width(dc, subtitle, g_app.fontSub);
    const int cursor_w = S(7);
    const int sub_x = (width - (sub_w + S(6) + cursor_w)) / 2;
    draw_text(dc, subtitle, RECT{sub_x, S(106), sub_x + sub_w + S(2), S(126)},
              kRedMid, g_app.fontSub, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    if (g_app.cursor_on) {
        fill_rect(dc, RECT{sub_x + sub_w + S(6), S(114), sub_x + sub_w + S(6) + cursor_w, S(126)},
                  RGB(255, 48, 48));
    }

    // Separator.
    fill_rect(dc, RECT{S(28), S(132), S(kWinW - 28), S(132) + S(1)}, kRedDark);

    // Status row.
    const int status_top = S(140);
    const int status_bottom = S(158);
    draw_text(dc, L"STATUS", RECT{S(28), status_top, S(95), status_bottom},
              RGB(138, 42, 42), g_app.fontSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    const int cap_w = text_width(dc, L"STATUS", g_app.fontSmall);
    COLORREF status_color = RGB(255, 56, 56);
    if (g_app.phase == Phase::Installing) status_color = kTextPale;
    if (g_app.phase == Phase::Failed) status_color = kWhite;
    draw_text(dc, status_text(), RECT{S(28) + cap_w + S(8), status_top, S(260), status_bottom},
              status_color, g_app.fontSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    draw_text(dc, L"SETUP // v0.9.12", RECT{S(kWinW / 2), status_top, S(kWinW - 28), status_bottom},
              kTextDim, g_app.fontSmall, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    // Log panel.
    const RECT panel{S(28), S(164), S(kWinW - 28), S(340)};
    fill_rect(dc, panel, kPanelBg);
    frame_rect(dc, panel, kRedDeep, S(1));
    fill_rect(dc, RECT{panel.left, panel.top, panel.left + S(3), panel.bottom}, kRed);

    const int line_height = S(19);
    int line_y = panel.top + S(9);
    for (const LogLine& line : g_app.logs) {
        const std::wstring text = L"[" + line.tag + L"] " + line.text;
        draw_text(dc, text, RECT{panel.left + S(14), line_y, panel.right - S(10), line_y + line_height},
                  log_color(line.kind), g_app.fontLog,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_PATH_ELLIPSIS);
        line_y += line_height;
    }

    // Progress bar.
    draw_text(dc, progress_bar_text(g_app.progress), RECT{S(28), S(348), S(kWinW - 28), S(372)},
              RGB(255, 48, 48), g_app.fontProgress, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // Main button.
    const RECT button = rcMainButton();
    const bool enabled = (g_app.phase != Phase::Installing);
    const bool hover = enabled && (g_app.hover == 2);
    COLORREF fill = RGB(10, 4, 4);
    COLORREF border = kRed;
    COLORREF text = RGB(255, 48, 48);
    if (!enabled) {
        if (g_app.phase == Phase::Installing) {
            border = kRed;
            text = RGB(255, 56, 56);
            fill = RGB(14, 4, 4);
        } else {
            border = RGB(90, 20, 20);
            text = RGB(110, 32, 32);
            fill = RGB(8, 4, 4);
        }
    } else if (g_app.button_down) {
        fill = RGB(184, 20, 20);
        border = kRed;
        text = kBg;
    } else if (hover) {
        fill = kRed;
        border = RGB(255, 106, 106);
        text = kBg;
    }
    fill_rect(dc, button, fill);
    frame_rect(dc, button, border, S(2));
    draw_text(dc, main_button_text(), button, text, g_app.fontButton,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE, S(2));

    // Footer.
    draw_text(dc, L"v0.9.12 // x3d + cs2-cheat setup", RECT{S(28), S(444), S(kWinW / 2), S(462)},
              RGB(111, 34, 34), g_app.fontSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    draw_text(dc, L"installs to %LOCALAPPDATA%\\x3d", RECT{S(kWinW / 2), S(444), S(kWinW - 28), S(462)},
              RGB(111, 34, 34), g_app.fontSmall, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
}

// ---------------------------------------------------------------------------
// Installation steps
// ---------------------------------------------------------------------------

bool create_shortcut(const std::wstring& lnk_path, const std::wstring& target,
                     const std::wstring& workdir, const std::wstring& description) {
    if (lnk_path.empty()) return false;
    IShellLinkW* link = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IShellLinkW, reinterpret_cast<void**>(&link));
    if (FAILED(hr) || !link) return false;
    link->SetPath(target.c_str());
    link->SetWorkingDirectory(workdir.c_str());
    link->SetDescription(description.c_str());
    const std::wstring& icon = g_app.icon_path.empty() ? target : g_app.icon_path;
    link->SetIconLocation(icon.c_str(), 0);

    IPersistFile* file = nullptr;
    hr = link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file));
    bool ok = false;
    if (SUCCEEDED(hr) && file) {
        ok = SUCCEEDED(file->Save(lnk_path.c_str(), TRUE));
        file->Release();
    }
    link->Release();
    return ok;
}

void refresh_shell_icons() {
    if (!g_app.icon_path.empty()) {
        SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, g_app.icon_path.c_str(), nullptr);
    }
    if (!g_app.target_exe.empty()) {
        SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, g_app.target_exe.c_str(), nullptr);
    }
    if (!g_app.programs_dir.empty()) {
        const std::wstring lnk = g_app.programs_dir + L"\\x3d.lnk";
        SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, lnk.c_str(), nullptr);
    }
    if (!g_app.desktop_dir.empty()) {
        const std::wstring lnk = g_app.desktop_dir + L"\\x3d.lnk";
        SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, lnk.c_str(), nullptr);
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);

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

bool write_payload() {
    if (!ensure_dir(g_app.install_dir) || !ensure_dir(g_app.cheat_dir)) {
        add_log(L" !! ", LogKind::Error, L"failed to create install folder");
        return false;
    }

    const std::size_t x3d_size = static_cast<std::size_t>(kEmbeddedX3DEnd - kEmbeddedX3D);
    if (!write_bytes(g_app.target_exe, kEmbeddedX3D, x3d_size)) {
        add_log(L" !! ", LogKind::Error, L"failed to write x3d.exe");
        return false;
    }

    const std::size_t cheat_size = static_cast<std::size_t>(kEmbeddedCheatEnd - kEmbeddedCheat);
    if (cheat_size == 0 || !write_bytes(g_app.cheat_exe, kEmbeddedCheat, cheat_size)) {
        add_log(L" !! ", LogKind::Error, L"failed to write cs2-cheat.exe");
        return false;
    }

    const std::size_t dll_size = static_cast<std::size_t>(kEmbeddedDllEnd - kEmbeddedDll);
    if (dll_size == 0 || !write_bytes(g_app.cheat_dll, kEmbeddedDll, dll_size)) {
        add_log(L" !! ", LogKind::Error, L"failed to write cs2-cheat.dll");
        return false;
    }

    const std::size_t icon_size = static_cast<std::size_t>(kEmbeddedIconEnd - kEmbeddedIcon);
    if (icon_size == 0 || !write_bytes(g_app.icon_path, kEmbeddedIcon, icon_size)) {
        add_log(L" !! ", LogKind::Error, L"failed to write x3d.ico");
        return false;
    }

    if (!write_text_file(g_app.install_dir + L"\\cheat_version.txt",
                         std::string(x3d::kCheatVersion) + "\n")) {
        add_log(L" !! ", LogKind::Error, L"failed to write cheat_version.txt");
        return false;
    }

    wchar_t msg[128] = {};
    std::swprintf(msg, 128, L"installed x3d.exe + cheat/ (%u KB)",
                  static_cast<unsigned>((x3d_size + cheat_size + dll_size + 1023) / 1024));
    add_log(L" OK ", LogKind::Ok, msg);
    return true;
}

bool write_config() {
    const x3d::PlatformInfo& pinfo = x3d::platform_info();
    std::string cfg;
    cfg += "# x3d configuration - generated by setup\n";
    cfg += "version=" + std::string(x3d::kVersion) + "\n";
    cfg += "os=" + pinfo.os_title + "\n";
    cfg += "os_variant=" + pinfo.variant + "\n";
    cfg += "arch=" + pinfo.arch + "\n";
    cfg += "inject_mode=" + pinfo.inject_mode + "\n";
    cfg += "steam_dir=" + to_utf8(g_app.steam_dir) + "\n";
    cfg += "cs2_dir=" + to_utf8(g_app.cs2_dir) + "\n";
    cfg += "cs2_exe=" + to_utf8(g_app.cs2_exe) + "\n";
    cfg += "client_dll=" + to_utf8(g_app.client_dll) + "\n";
    cfg += "process=cs2.exe\n";
    cfg += "inject_module=client.dll\n";
    cfg += "cheat_exe=" + to_utf8(g_app.cheat_exe) + "\n";
    cfg += "cheat_dll=" + to_utf8(g_app.cheat_dll) + "\n";
    cfg += "cheat_version=" + std::string(x3d::kCheatVersion) + "\n";
    cfg += "offsets_file=" + to_utf8(g_app.install_dir + L"\\offsets.ini") + "\n";

    if (!write_text_file(g_app.config_path, cfg)) {
        add_log(L" !! ", LogKind::Error, L"failed to write config.ini");
        return false;
    }
    if (g_app.cs2_found) {
        add_log(L" OK ", LogKind::Ok, L"inject config saved (config.ini)");
    } else {
        add_log(L" !! ", LogKind::Warn, L"config saved, cs2 paths are empty");
    }
    return true;
}

void start_install(HWND hwnd) {
    if (g_app.phase == Phase::Installing) return;
    detect_game();
    g_app.phase = Phase::Installing;
    g_app.progress = 0;
    g_app.step = 0;
    g_app.logs.clear();
    reset_logs_for_install();
    add_log(L" >> ", LogKind::Info, L"starting installation...");
    if (g_app.anim_timer == 0) {
        g_app.anim_timer = SetTimer(hwnd, 1, 26, nullptr);
    }
    InvalidateRect(hwnd, nullptr, FALSE);
}

void launch_app(HWND hwnd) {
    HINSTANCE result = ShellExecuteW(hwnd, L"open", g_app.target_exe.c_str(), nullptr,
                                     g_app.install_dir.c_str(), SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) > 32) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    } else {
        add_log(L" !! ", LogKind::Error, L"could not launch x3d.exe");
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

void fail_install(HWND hwnd) {
    g_app.phase = Phase::Failed;
    if (g_app.anim_timer != 0) {
        KillTimer(hwnd, 1);
        g_app.anim_timer = 0;
    }
    InvalidateRect(hwnd, nullptr, FALSE);
}

void on_timer_tick(HWND hwnd) {
    if (g_app.phase != Phase::Installing) {
        KillTimer(hwnd, 1);
        g_app.anim_timer = 0;
        return;
    }

    g_app.progress += 3;
    if (g_app.progress > 100) g_app.progress = 100;

    if (g_app.step == 0 && g_app.progress >= 18) {
        if (!write_payload()) {
            fail_install(hwnd);
            return;
        }
        g_app.step = 1;
    } else if (g_app.step == 1 && g_app.progress >= 45) {
        if (!write_config()) {
            fail_install(hwnd);
            return;
        }
        g_app.step = 2;
    } else if (g_app.step == 2 && g_app.progress >= 68) {
        const std::wstring lnk = g_app.programs_dir.empty() ? L"" : (g_app.programs_dir + L"\\x3d.lnk");
        if (create_shortcut(lnk, g_app.target_exe, g_app.install_dir, L"x3d - CS2 injector + cheat")) {
            add_log(L" OK ", LogKind::Ok, L"start menu shortcut created");
        } else {
            add_log(L" !! ", LogKind::Warn, L"start menu shortcut skipped");
        }
        g_app.step = 3;
    } else if (g_app.step == 3 && g_app.progress >= 88) {
        const std::wstring lnk = g_app.desktop_dir.empty() ? L"" : (g_app.desktop_dir + L"\\x3d.lnk");
        if (create_shortcut(lnk, g_app.target_exe, g_app.install_dir, L"x3d - CS2 injector + cheat")) {
            add_log(L" OK ", LogKind::Ok, L"desktop shortcut created");
        } else {
            add_log(L" !! ", LogKind::Warn, L"desktop shortcut skipped");
        }
        refresh_shell_icons();
        g_app.step = 4;
    }

    if (g_app.progress >= 100) {
        g_app.phase = Phase::Done;
        add_log(L" OK ", LogKind::Ok, L"installation complete");
        if (g_app.anim_timer != 0) {
            KillTimer(hwnd, 1);
            g_app.anim_timer = 0;
        }
    }
    InvalidateRect(hwnd, nullptr, FALSE);
}

void update_hover(HWND hwnd, int x, int y) {
    POINT p{x, y};
    int hover = 0;
    if (in_rect(rcCloseButton(), p)) {
        hover = 1;
    } else if (g_app.phase != Phase::Installing && in_rect(rcMainButton(), p)) {
        hover = 2;
    }
    if (hover != g_app.hover) {
        g_app.hover = hover;
        InvalidateRect(hwnd, nullptr, FALSE);
    }
    if (!g_app.tracking_mouse) {
        TRACKMOUSEEVENT track{};
        track.cbSize = sizeof(track);
        track.dwFlags = TME_LEAVE;
        track.hwndTrack = hwnd;
        TrackMouseEvent(&track);
        g_app.tracking_mouse = true;
    }
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_CREATE:
            create_fonts();
            init_paths();
            reset_logs_for_install();
            g_app.anim_timer = 0;
            g_app.cursor_timer = SetTimer(hwnd, 2, 530, nullptr);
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
            g_app.tracking_mouse = false;
            if (g_app.hover != 0) {
                g_app.hover = 0;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_LBUTTONDOWN: {
            SetFocus(hwnd);
            POINT p{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            if (in_rect(rcCloseButton(), p)) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
                return 0;
            }
            if (p.y < S(30)) {
                ReleaseCapture();
                SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
                return 0;
            }
            if (g_app.phase != Phase::Installing && in_rect(rcMainButton(), p)) {
                g_app.button_down = true;
                SetCapture(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            POINT p{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            if (g_app.button_down) {
                g_app.button_down = false;
                ReleaseCapture();
                if (in_rect(rcMainButton(), p)) {
                    if (g_app.phase == Phase::Done) {
                        launch_app(hwnd);
                    } else {
                        start_install(hwnd);
                    }
                }
                g_app.tracking_mouse = false;
                update_hover(hwnd, p.x, p.y);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        case WM_CAPTURECHANGED:
            if (g_app.button_down) {
                g_app.button_down = false;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_SETCURSOR:
            if (LOWORD(lparam) == HTCLIENT) {
                POINT pt{};
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                const bool is_button = in_rect(rcCloseButton(), pt) ||
                    (g_app.phase != Phase::Installing && in_rect(rcMainButton(), pt));
                if (is_button) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
            }
            break;

        case WM_TIMER:
            if (wparam == 1) {
                on_timer_tick(hwnd);
                return 0;
            }
            if (wparam == 2) {
                g_app.cursor_on = !g_app.cursor_on;
                RECT cursor_area{S(130), S(98), S(kWinW - 130), S(128)};
                InvalidateRect(hwnd, &cursor_area, FALSE);
                return 0;
            }
            break;

        case WM_KEYDOWN:
            if (wparam == VK_ESCAPE) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
                return 0;
            }
            if (wparam == VK_RETURN && g_app.phase != Phase::Installing) {
                if (g_app.phase == Phase::Done) {
                    launch_app(hwnd);
                } else {
                    start_install(hwnd);
                }
                return 0;
            }
            break;

        case WM_DESTROY:
            if (g_app.anim_timer != 0) {
                KillTimer(hwnd, 1);
                g_app.anim_timer = 0;
            }
            if (g_app.cursor_timer != 0) {
                KillTimer(hwnd, 2);
                g_app.cursor_timer = 0;
            }
            destroy_fonts();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

// ---------------------------------------------------------------------------
// Rules agreement window (shown first; its INSTALL button installs the
// injector x3d.exe + cs2-cheat.exe)
// ---------------------------------------------------------------------------

constexpr int kAgreeW = 540;
constexpr int kAgreeH = 432;

struct Agreement {
    bool accepted = false;
    bool install_down = false;
    int hover = 0; // 1 = close, 2 = checkbox, 3 = install, 4 = decline
    bool tracking_mouse = false;
    HFONT fontSub = nullptr;
    HFONT fontSmall = nullptr;
    HFONT fontRule = nullptr;
    HFONT fontButton = nullptr;
};

Agreement g_agree;
bool g_install_requested = false;

RECT rcAgreeClose() {
    return RECT{S(kAgreeW - 36), 0, S(kAgreeW), S(30)};
}

RECT rcAgreeCheckRow() {
    return RECT{S(24), S(284), S(kAgreeW - 28), S(316)};
}

RECT rcAgreeDecline() {
    return RECT{S(28), S(350), S(172), S(400)};
}

RECT rcAgreeInstall() {
    return RECT{S(186), S(350), S(kAgreeW - 28), S(400)};
}

void create_agreement_fonts() {
    g_agree.fontSub = make_font(12, 600);
    g_agree.fontSmall = make_font(11, 600);
    g_agree.fontRule = make_font(13, 500);
    g_agree.fontButton = make_font(14, 800);
}

void destroy_agreement_fonts() {
    HFONT* fonts[] = {&g_agree.fontSub, &g_agree.fontSmall,
                      &g_agree.fontRule, &g_agree.fontButton};
    for (HFONT* font : fonts) {
        if (*font) {
            DeleteObject(*font);
            *font = nullptr;
        }
    }
}

void paint_agreement(HDC dc, int width, int height) {
    fill_rect(dc, RECT{0, 0, width, height}, kBg);
    const int scan_step = (S(3) > 1) ? S(3) : 3;
    for (int y = 0; y < height; y += scan_step) {
        fill_rect(dc, RECT{0, y, width, y + 1}, RGB(11, 7, 7));
    }
    frame_rect(dc, RECT{0, 0, width, height}, kRed, S(1));

    // Title bar.
    fill_rect(dc, RECT{0, 0, width, S(30)}, kTitleBg);
    fill_rect(dc, RECT{0, S(30) - 1, width, S(30)}, kRedDark);
    draw_text(dc, L"x3d://setup  //  agreement", RECT{S(12), 0, width - S(50), S(30)},
              RGB(179, 58, 58), g_agree.fontSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    if (g_agree.hover == 1) {
        fill_rect(dc, rcAgreeClose(), kRed);
    }
    draw_text(dc, L"X", rcAgreeClose(), g_agree.hover == 1 ? kBg : RGB(179, 58, 58),
              g_agree.fontSmall, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // Brand: transparent x3d wordmark logo below the title bar.
    const int logo_w = S(86);
    const int logo_h = S(50);
    draw_logo(dc, (width - logo_w) / 2, S(32), logo_w, logo_h);

    // Subtitle.
    const std::wstring subtitle = L"root@x3d:~# terms of use // injector + cheat";
    const int sub_w = text_width(dc, subtitle, g_agree.fontSub);
    const int sub_x = (width - sub_w) / 2;
    draw_text(dc, subtitle, RECT{sub_x, S(86), sub_x + sub_w + S(2), S(104)},
              kRedMid, g_agree.fontSub, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // Separator.
    fill_rect(dc, RECT{S(28), S(108), S(kAgreeW - 28), S(108) + S(1)}, kRedDark);

    // Rules panel.
    const RECT panel{S(28), S(116), S(kAgreeW - 28), S(278)};
    fill_rect(dc, panel, kPanelBg);
    frame_rect(dc, panel, kRedDeep, S(1));
    fill_rect(dc, RECT{panel.left, panel.top, panel.left + S(3), panel.bottom}, kRed);
    draw_text(dc, L"RULES // TERMS OF USE",
              RECT{panel.left + S(14), panel.top + S(8), panel.right - S(10), panel.top + S(26)},
              RGB(138, 42, 42), g_agree.fontSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    const std::wstring rules =
        L"1. x3d - инжектор и чит для CS2.\n"
        L"2. В официальных матчах это нарушает правила Valve.\n"
        L"3. Бан аккаунта и любой ущерб - ваш риск.\n"
        L"4. Чит сам проверяет офсеты дампера при каждом запуске.\n"
        L"5. Нажимая INSTALL, вы принимаете эти правила.";
    draw_text(dc, rules,
              RECT{panel.left + S(14), panel.top + S(32), panel.right - S(10), panel.bottom - S(8)},
              kTextPale, g_agree.fontRule, DT_LEFT | DT_TOP | DT_WORDBREAK);

    // Agreement checkbox.
    const RECT check_row = rcAgreeCheckRow();
    if (g_agree.hover == 2) {
        fill_rect(dc, check_row, RGB(18, 6, 6));
    }
    const RECT box{S(28), S(290), S(46), S(308)};
    fill_rect(dc, box, g_agree.accepted ? kRed : RGB(10, 4, 4));
    frame_rect(dc, box, kRed, S(2));
    if (g_agree.accepted) {
        draw_text(dc, L"X", box, kBg, g_agree.fontSmall, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    draw_text(dc, L"Я принимаю правила и условия",
              RECT{S(56), S(284), S(kAgreeW - 28), S(316)},
              g_agree.accepted ? kWhite : kTextPale, g_agree.fontRule,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // Hint line.
    const std::wstring hint = g_agree.accepted
        ? L"Правила приняты // можно устанавливать x3d + cs2-cheat"
        : L"Отметьте согласие, чтобы установить x3d + cs2-cheat";
    draw_text(dc, hint, RECT{S(28), S(320), S(kAgreeW - 28), S(340)},
              g_agree.accepted ? RGB(255, 74, 74) : kTextDim, g_agree.fontSmall,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // Decline button.
    const RECT decline = rcAgreeDecline();
    const bool decline_hover = (g_agree.hover == 4);
    fill_rect(dc, decline, decline_hover ? RGB(143, 20, 20) : RGB(10, 4, 4));
    frame_rect(dc, decline, decline_hover ? kRed : RGB(163, 34, 34), S(2));
    draw_text(dc, L"DECLINE", decline, decline_hover ? kWhite : RGB(212, 59, 59),
              g_agree.fontButton, DT_CENTER | DT_VCENTER | DT_SINGLELINE, S(2));

    // Install button (enabled after accepting the rules).
    const RECT install = rcAgreeInstall();
    const bool enabled = g_agree.accepted;
    fill_rect(dc, install, RGB(10, 4, 4));
    if (!enabled) {
        frame_rect(dc, install, RGB(90, 20, 20), S(2));
        draw_text(dc, L"ACCEPT & INSTALL x3d + CHEAT", install, RGB(110, 32, 32),
                  g_agree.fontButton, DT_CENTER | DT_VCENTER | DT_SINGLELINE, S(1));
    } else if (g_agree.install_down) {
        fill_rect(dc, install, RGB(184, 20, 20));
        frame_rect(dc, install, kRed, S(2));
        draw_text(dc, L"ACCEPT & INSTALL x3d + CHEAT", install, kBg,
                  g_agree.fontButton, DT_CENTER | DT_VCENTER | DT_SINGLELINE, S(1));
    } else if (g_agree.hover == 3) {
        fill_rect(dc, install, kRed);
        frame_rect(dc, install, RGB(255, 106, 106), S(2));
        draw_text(dc, L"ACCEPT & INSTALL x3d + CHEAT", install, kBg,
                  g_agree.fontButton, DT_CENTER | DT_VCENTER | DT_SINGLELINE, S(1));
    } else {
        frame_rect(dc, install, kRed, S(2));
        draw_text(dc, L"ACCEPT & INSTALL x3d + CHEAT", install, RGB(255, 48, 48),
                  g_agree.fontButton, DT_CENTER | DT_VCENTER | DT_SINGLELINE, S(1));
    }
}

HINSTANCE g_instance = nullptr;
HWND g_agree_hwnd = nullptr;
HWND g_installer_hwnd = nullptr;

HWND open_installer_window() {
    const int w = S(kWinW);
    const int h = S(kWinH);
    const int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    const int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;
    g_installer_hwnd = CreateWindowExW(WS_EX_APPWINDOW, L"X3DInstallerWindow", L"x3d installer",
                                       WS_POPUP, x, y, w, h, nullptr, nullptr, g_instance, nullptr);
    if (!g_installer_hwnd) return nullptr;
    ShowWindow(g_installer_hwnd, SW_SHOWNORMAL);
    UpdateWindow(g_installer_hwnd);
    start_install(g_installer_hwnd);
    return g_installer_hwnd;
}

void agreement_update_hover(HWND hwnd, int x, int y) {
    POINT p{x, y};
    int hover = 0;
    if (in_rect(rcAgreeClose(), p)) {
        hover = 1;
    } else if (in_rect(rcAgreeCheckRow(), p)) {
        hover = 2;
    } else if (in_rect(rcAgreeDecline(), p)) {
        hover = 4;
    } else if (g_agree.accepted && in_rect(rcAgreeInstall(), p)) {
        hover = 3;
    }
    if (hover != g_agree.hover) {
        g_agree.hover = hover;
        InvalidateRect(hwnd, nullptr, FALSE);
    }
    if (!g_agree.tracking_mouse) {
        TRACKMOUSEEVENT track{};
        track.cbSize = sizeof(track);
        track.dwFlags = TME_LEAVE;
        track.hwndTrack = hwnd;
        TrackMouseEvent(&track);
        g_agree.tracking_mouse = true;
    }
}

void agreement_accept(HWND hwnd) {
    if (g_install_requested || !g_agree.accepted) return;
    g_install_requested = true;
    if (!open_installer_window()) {
        g_install_requested = false;
        return;
    }
    DestroyWindow(hwnd);
}

LRESULT CALLBACK agreement_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_CREATE:
            create_agreement_fonts();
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
            paint_agreement(mem_dc, w, h);
            BitBlt(hdc, 0, 0, w, h, mem_dc, 0, 0, SRCCOPY);
            SelectObject(mem_dc, old_bitmap);
            DeleteObject(bitmap);
            DeleteDC(mem_dc);
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_MOUSEMOVE:
            agreement_update_hover(hwnd, GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
            return 0;

        case WM_MOUSELEAVE:
            g_agree.tracking_mouse = false;
            if (g_agree.hover != 0) {
                g_agree.hover = 0;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_LBUTTONDOWN: {
            SetFocus(hwnd);
            POINT p{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            if (in_rect(rcAgreeClose(), p)) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
                return 0;
            }
            if (p.y < S(30)) {
                ReleaseCapture();
                SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
                return 0;
            }
            if (in_rect(rcAgreeCheckRow(), p)) {
                g_agree.accepted = !g_agree.accepted;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (in_rect(rcAgreeDecline(), p)) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
                return 0;
            }
            if (g_agree.accepted && in_rect(rcAgreeInstall(), p)) {
                g_agree.install_down = true;
                SetCapture(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            POINT p{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            if (g_agree.install_down) {
                g_agree.install_down = false;
                ReleaseCapture();
                if (g_agree.accepted && in_rect(rcAgreeInstall(), p)) {
                    agreement_accept(hwnd);
                    return 0;
                }
                g_agree.tracking_mouse = false;
                agreement_update_hover(hwnd, p.x, p.y);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        case WM_CAPTURECHANGED:
            if (g_agree.install_down) {
                g_agree.install_down = false;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_SETCURSOR:
            if (LOWORD(lparam) == HTCLIENT) {
                POINT pt{};
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                const bool clickable =
                    in_rect(rcAgreeClose(), pt) || in_rect(rcAgreeCheckRow(), pt) ||
                    in_rect(rcAgreeDecline(), pt) || (g_agree.accepted && in_rect(rcAgreeInstall(), pt));
                if (clickable) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
            }
            break;

        case WM_KEYDOWN:
            if (wparam == VK_ESCAPE) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
                return 0;
            }
            if (wparam == VK_SPACE) {
                g_agree.accepted = !g_agree.accepted;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wparam == VK_RETURN && g_agree.accepted) {
                agreement_accept(hwnd);
                return 0;
            }
            break;

        case WM_DESTROY:
            destroy_agreement_fonts();
            if (!g_install_requested) {
                PostQuitMessage(0);
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

} // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int show_cmd) {
    SetProcessDPIAware();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    HDC screen = GetDC(nullptr);
    const int dpi = GetDeviceCaps(screen, LOGPIXELSX);
    ReleaseDC(nullptr, screen);
    g_scale = static_cast<float>(dpi) / 96.0f;
    g_instance = instance;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = window_proc;
    wc.hInstance = instance;
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = L"X3DInstallerWindow";
    if (!RegisterClassExW(&wc)) {
        CoUninitialize();
        return 1;
    }

    WNDCLASSEXW agree_wc{};
    agree_wc.cbSize = sizeof(agree_wc);
    agree_wc.style = CS_HREDRAW | CS_VREDRAW;
    agree_wc.lpfnWndProc = agreement_proc;
    agree_wc.hInstance = instance;
    agree_wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    agree_wc.hIconSm = agree_wc.hIcon;
    agree_wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    agree_wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    agree_wc.lpszClassName = L"X3DAgreementWindow";
    if (!RegisterClassExW(&agree_wc)) {
        CoUninitialize();
        return 1;
    }

    // Step 1: rules agreement window. The installer main window is created
    // only after the user accepts the rules and presses INSTALL.
    const int aw = S(kAgreeW);
    const int ah = S(kAgreeH);
    const int ax = (GetSystemMetrics(SM_CXSCREEN) - aw) / 2;
    const int ay = (GetSystemMetrics(SM_CYSCREEN) - ah) / 2;
    g_agree_hwnd = CreateWindowExW(WS_EX_APPWINDOW, agree_wc.lpszClassName,
                                   L"x3d setup - agreement", WS_POPUP, ax, ay, aw, ah,
                                   nullptr, nullptr, instance, nullptr);
    if (!g_agree_hwnd) {
        CoUninitialize();
        return 1;
    }
    ShowWindow(g_agree_hwnd, show_cmd == 0 ? SW_SHOWNORMAL : show_cmd);
    UpdateWindow(g_agree_hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    return static_cast<int>(msg.wParam);
}
